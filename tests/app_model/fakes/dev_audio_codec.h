#pragma once

#include <cstdint>

#include "esp_codec_dev.h"

struct dev_audio_codec_config_t {
    uint8_t adc_max_channel;
};

struct dev_audio_codec_handles_t {
    esp_codec_dev_handle_t codec_dev;
};
