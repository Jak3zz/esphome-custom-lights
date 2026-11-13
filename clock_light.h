#include <NeoPixelBus.h>

class NeopixelClock : public Component, public LightOutput {

private:

// G R B 
RgbColor color_1 = RgbColor(0, 0, 255); //blue
RgbColor color_2 = RgbColor(255, 0, 0); //green
RgbColor color_3 = RgbColor(255, 255, 0); //yellow
RgbColor color_4 = RgbColor(0, 255, 0); //red
RgbColor missing = RgbColor(80); //darkgrey
RgbColor off = RgbColor(0); //black

struct HourlyData {
    int Rank;
    float PriceNoTax;
    float PriceWithTax;
    float Timestamp;
};

std::vector<float> filterNext12Hours(std::vector<HourlyData> raw_data, float now){
    std::vector<float> filtered_data;
    uint8_t count = 0;

    for (const auto& hour : raw_data) {
        if(count == 12){
        break;
        }
        if(hour.Timestamp >= (now-(3600-5))){
        ++count;
        filtered_data.push_back(hour.PriceWithTax);
        //ESP_LOGD("datafilter", "Hour %d, price %f)", count, static_cast<float>(hour.PriceWithTax));
        continue;
        }
    }
    while(count < 12){
        filtered_data.push_back(-99);
        ++count;
    }

    return filtered_data;
}

std::vector<HourlyData> parseHourlyData(const std::string& str)
{
    std::vector<HourlyData> hourlyData;
    std::string cleanedStr = str;
    std::replace(cleanedStr.begin(), cleanedStr.end(), '\'', '\"');

    size_t pos = 0;
    while ((pos = cleanedStr.find('{', pos)) != std::string::npos)
    {
        size_t endPos = cleanedStr.find('}', pos);
        std::string item = cleanedStr.substr(pos + 1, endPos - pos - 1);
        pos = endPos + 1;

        HourlyData data;
        size_t keyPos = 0;
        while ((keyPos = item.find(':')) != std::string::npos)
        {
            std::string key = item.substr(0, keyPos);
            item.erase(0, keyPos + 1);
            size_t valuePos = item.find(',');
            if (valuePos == std::string::npos)
                valuePos = item.length();
            std::string value = item.substr(0, valuePos);
            item.erase(0, valuePos + 1);

            key.erase(std::remove(key.begin(), key.end(), '\"'), key.end());
            key.erase(std::remove(key.begin(), key.end(), ' '), key.end());
            value.erase(std::remove(value.begin(), value.end(), '\"'), value.end());
            value.erase(std::remove(value.begin(), value.end(), ' '), value.end());

            if (key == "Rank")
                data.Rank = std::stoi(value);
            else if (key == "PriceNoTax")
                data.PriceNoTax = std::stof(value);
            else if (key == "PriceWithTax")
                data.PriceWithTax = std::stof(value);
            else if (key == "Timestamp")
                data.Timestamp = std::stof(value);
        }
        hourlyData.push_back(data);
    }

    return hourlyData;
}


void displayColor(uint8_t segment, uint8_t brightness, RgbColor color, uint8_t minutes, bool current_hour){
    // Calculate brightness color value
    RgbColor calibrated_color = color.Dim(brightness);
    calibrated_color = colorGamma.Correct(calibrated_color);
    //current time
    uint8_t current_time = (minutes * 7) / 60;
    //color all if segment 0
    if(segment == 0){
        for (int i = 0; i <= 83; ++i) {
            pixels.SetPixelColor(83-i, calibrated_color);
        }
    }

    //color the segment 1-12
    else {
        uint8_t starting_index = (49 + (segment-1)*7) % 84; //0-83
        for (int i = 0; i <= 6; ++i){
            if(current_hour && i == current_time){
                pixels.SetPixelColor(83-(starting_index+i), colorGamma.Correct((RgbColor(255)).Dim(brightness)));
            }
            else{
                pixels.SetPixelColor(83-(starting_index+i), calibrated_color);
            }
        }

    }

    //pixels.Show();
    return;
}

NeoPixelBus<NeoRgbFeature, NeoEsp32Rmt0Ws2812xMethod> pixels;
NeoGamma<NeoGammaCieLabEquationMethod> colorGamma;


void setup() override {
    pixels.Begin();
    pixels.Show();
}

public:

NeopixelClock() 
    : pixels(84, 13)
    {}

LightTraits get_traits() override {
    auto traits = LightTraits();
    traits.set_supported_color_modes({ColorMode::BRIGHTNESS});
    return traits;
}

void write_state(LightState *state) override {

    if(!state->current_values.is_on()){
    // turn all leds off
        displayColor(0, 0, off, 0, false);
        pixels.Show();
    }
    
    else {
        // get brightness and calibrate
        uint8_t raw_brightness = static_cast<uint8_t>(((state->current_values.get_brightness())*225) + 30);
        //ESP_LOGD("state", "Brightness %d", raw_brightness);
        //get current time
        auto time = id(home_time).now();

        float now = time.timestamp;
        uint8_t hour =  time.hour;
        uint8_t minutes = time.minute;

        //get thresholds
        float threshold_1 = id(threshold1).state;
        float threshold_2 = id(threshold2).state;
        float threshold_3 = id(threshold3).state;
        float threshold_4 = id(threshold4).state;

        float fade_multiplier = id(fade_factor).state;

        //get switchs
        bool hourmarker = id(hour_marker).state;
        bool fade = id(fadeaway).state;

        if(!(threshold_1<threshold_2<threshold_3<threshold_4)){
            threshold_1 = -10;
            threshold_2 = -10;
            threshold_3 = -10;
            threshold_4 = -10;
        }
        
        //parse electricity price data to vector 
        std::basic_string<char> data = id(price_data).state;
        std::vector<HourlyData> hourlyData = parseHourlyData(data);
        
        //Filter price data to have only next 12 hours
        std::vector<float> prices = filterNext12Hours(hourlyData, now);
        //ESP_LOGD("state", "Hour %d", hour);

        //ESP_LOGD("state", "Thresholds 1:%f 2:%f 3:%f 4:%f", threshold_1, threshold_2,threshold_3,threshold_4);

        for (uint8_t segment = 1; segment <= 12; ++segment){
            //ESP_LOGD("state", "Segment %d", segment);

            float price = prices[((11 - (hour % 12)+ (segment)) % 12)];
            ESP_LOGD("state", "segment %d, Price %f", segment, price);
            uint8_t brightness;
            if(fade){
                brightness = raw_brightness-((((raw_brightness/3)*fade_multiplier))*(((11 - (hour % 12)+ (segment)) % 12)));
            }
            else{brightness = raw_brightness;}
            
            RgbColor color;
            float gradient;
            bool current_hour = false;


            if(hourmarker && segment == ((hour % 12)+1)){
                //Current hour segment
                current_hour = true;
                //ESP_LOGD("state", "Current hour");
            }

            //check null
            if (price <= -10){
                color = missing;
            }

            // thresholds
            else if (price <= threshold_1) {
                color = color_1;
                //ESP_LOGD("state", "Price 1");
            }
            else if (price <= threshold_2) {
                gradient = (price - threshold_1) / (threshold_2 - threshold_1);
                color = RgbColor::LinearBlend(color_1, color_2, gradient);
                //ESP_LOGD("state", "Price 2");
            }
            else if (price <= threshold_3) {
                gradient = (price - threshold_2) / (threshold_3 - threshold_2);
                color = RgbColor::LinearBlend(color_2, color_3, gradient);
                //ESP_LOGD("state", "Price 3");
            } 
            else if (price <= threshold_4) {
                gradient = (price - threshold_3) / (threshold_4 - threshold_3);
                color = RgbColor::LinearBlend(color_3, color_4, gradient);
                //ESP_LOGD("state", "Price 4");
            }
            else {
                color = color_4;
            }
            displayColor(segment, brightness, color, minutes, current_hour);

        }
        pixels.Show();

    }
}
};