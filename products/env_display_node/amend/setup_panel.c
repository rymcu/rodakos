/*
 * env_display_node panel factory.
 *
 * esp_board_manager's SPI display_lcd driver delegates panel creation to a board-supplied
 * lcd_panel_factory_entry_t(). The rymcu_esp32s3_devkitc_1 core board is headless and must not
 * own a display factory, so this product amend supplies it alongside the display_lcd device it
 * adds. Panel reset/init/invert/mirror and the LEDC backlight stay in the generic board-manager
 * flow driven by devices_amend.yaml.
 */

#include "esp_err.h"
#include "esp_log.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"

static const char *TAG = "env_display_panel";

esp_err_t lcd_panel_factory_entry_t(esp_lcd_panel_io_handle_t io,
                                    const esp_lcd_panel_dev_config_t *panel_dev_config,
                                    esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = esp_lcd_new_panel_st7789(io, panel_dev_config, ret_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "New ST7789 panel failed: %s", esp_err_to_name(ret));
    }
    return ret;
}
