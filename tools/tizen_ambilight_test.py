"""Pretend to be the Tizen ambilight TV app (github.com/exzos28/tizen-os-ambilight).

Broadcasts discovery like the TV does, lists the receivers that answer, checks
their HTTP API like the TV app does and sends them test frames: a red/green/blue
pattern that moves along the top edge.

    python3 tools/tizen_ambilight_test.py [esp-ip]

With esp-ip the discovery is also sent directly to that address, useful when
broadcasts do not pass between this computer and the ESP.
"""

import json
import socket
import sys
import time
import urllib.request

DISCOVERY_PORT = 9003
FRAME_PORT = 9001
H_COUNT = 4  # samples per horizontal edge, same as the TV default
V_COUNT = 3  # samples per vertical edge

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
sock.settimeout(0.2)

targets = [("255.255.255.255", DISCOVERY_PORT)]
if len(sys.argv) > 1:
    targets.append((sys.argv[1], DISCOVERY_PORT))
for target in targets:
    sock.sendto(b"AMBILIGHT_DISCOVER", target)
print("Discovery sent, waiting 2 s for answers", flush=True)

hosts = set()
end = time.time() + 2
while time.time() < end:
    try:
        data, (addr, _) = sock.recvfrom(256)
    except socket.timeout:
        continue
    print(f"  {addr} answered: {data.decode(errors='replace')}", flush=True)
    hosts.add(addr)

if not hosts:
    print("No receiver answered. Is the new firmware flashed and is tizen_ambilight enabled?")
    sys.exit(1)

# The TV app reads these before it shows the controller as connected
for host in sorted(hosts):
    for path in ("/status", "/metrics", "/config"):
        try:
            with urllib.request.urlopen(f"http://{host}{path}", timeout=3) as response:
                body = json.loads(response.read())
            print(f"  GET {path}: OK {body}", flush=True)
        except Exception as e:  # noqa: BLE001
            print(f"  GET {path}: FAILED {e}", flush=True)

colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (0, 0, 0)]
print(f"Sending frames to {', '.join(sorted(hosts))} for 15 s", flush=True)
end = time.time() + 15
step = 0
while time.time() < end:
    # Top edge left -> right, the other edges dark
    top = [colors[(step + i) % len(colors)] for i in range(H_COUNT)]
    samples = top + [(0, 0, 0)] * (V_COUNT + H_COUNT + V_COUNT)
    frame = bytes([H_COUNT, V_COUNT]) + b"".join(bytes(c) for c in samples)
    for host in hosts:
        sock.sendto(frame, (host, FRAME_PORT))
    step += 1
    time.sleep(0.5)
print("Done, the strip returns to normal after the timeout", flush=True)
