// Fake Board Manager and ESP-IDF ADC calibration surface for the battery leaf test. It models
// only what battery_monitor.cc calls; the ADC types match the shapes of periph_adc.h and
// esp_adc/adc_cali.h that the production file reads through.
#pragma once

#include <esp_err.h>

#include <cstdint>

using adc_unit_t = int;
using adc_channel_t = int;
using adc_atten_t = int;
using adc_bitwidth_t = int;
struct adc_oneshot_unit_ctx_t;
using adc_oneshot_unit_handle_t = adc_oneshot_unit_ctx_t*;
struct adc_cali_scheme_t;
using adc_cali_handle_t = adc_cali_scheme_t*;

#define ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED 1
#define ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED 0

struct adc_cali_curve_fitting_config_t {
    adc_unit_t unit_id;
    adc_channel_t chan;
    adc_atten_t atten;
    adc_bitwidth_t bitwidth;
};

enum esp_board_periph_role_t { ESP_BOARD_PERIPH_ROLE_ONESHOT = 1, ESP_BOARD_PERIPH_ROLE_CONTINUOUS };

union periph_adc_handle_t {
    void* continuous;
    adc_oneshot_unit_handle_t oneshot;
};

struct periph_adc_config_t {
    esp_board_periph_role_t role;
    struct {
        struct {
            struct { adc_unit_t unit_id; } unit_cfg;
            adc_channel_t channel_id;
            struct { adc_atten_t atten; adc_bitwidth_t bitwidth; } chan_cfg;
        } oneshot;
    } cfg;
};

namespace battery_fake {
// Millivolts a calibrated read returns for each peripheral; a negative value fails the read.
void Reset();
void SetPeripheral(const char* name, int millivolts);
int CalibrationsCreated();
int CalibrationsDeleted();
int Reads();
}  // namespace battery_fake

bool esp_board_manager_check_name(const char* name);
esp_err_t esp_board_manager_get_periph_handle(const char* name, void** handle);
esp_err_t esp_board_manager_get_periph_config(const char* name, void** config);
esp_err_t adc_cali_create_scheme_curve_fitting(const adc_cali_curve_fitting_config_t* config,
                                               adc_cali_handle_t* handle);
esp_err_t adc_cali_delete_scheme_curve_fitting(adc_cali_handle_t handle);
esp_err_t adc_oneshot_get_calibrated_result(adc_oneshot_unit_handle_t handle,
                                            adc_cali_handle_t calibration, adc_channel_t channel,
                                            int* millivolts);
