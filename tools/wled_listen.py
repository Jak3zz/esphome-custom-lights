"""Print WLED UDP realtime packets arriving on this computer.

Point the sender (e.g. TizenAmbilight wledIp) at this computer's IP and run:
    python3 tools/wled_listen.py [port]
"""

import socket
import sys
import time

PROTOCOLS = {0: "NOTIFIER", 1: "WARLS", 2: "DRGB", 3: "DRGBW", 4: "DNRGB"}
BYTES_PER_LED = {1: 4, 2: 3, 3: 4}

port = int(sys.argv[1]) if len(sys.argv) > 1 else 21324
sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.bind(("0.0.0.0", port))
sock.settimeout(1.0)
print(f"Listening on UDP port {port}, Ctrl+C to stop", flush=True)

count = 0
last_report = time.time()
last = None
while True:
    try:
        data, (addr, _) = sock.recvfrom(2048)
        count += 1
        last = (addr, data)
    except socket.timeout:
        pass

    if time.time() - last_report >= 1.0:
        if last is None:
            print("no packets", flush=True)
        else:
            addr, data = last
            protocol = PROTOCOLS.get(data[0], f"unknown 0x{data[0]:02x}")
            timeout = data[1] if len(data) > 1 else None
            if data[0] == 4:
                leds = (len(data) - 4) // 3
            else:
                leds = (len(data) - 2) // BYTES_PER_LED.get(data[0], 3)
            first = data[2:11].hex(" ")
            print(
                f"{count} packets/s from {addr}: {protocol}, timeout {timeout}, "
                f"{len(data)} bytes = {leds} leds, first bytes {first}",
                flush=True,
            )
        count = 0
        last = None
        last_report = time.time()
