#include "iot_kit/ssd1306_i2c_oled.h"

#include "rodakos_adapters/i2c_bus_guard.h"

#include <esp_board_manager.h>
#include <esp_board_manager_defs.h>
#include <esp_board_periph.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <array>
#include <cstring>

namespace rodakos {
namespace {

constexpr const char* TAG = "Ssd1306I2cOled";
constexpr int kI2cTimeoutMs = 60;
constexpr int kI2cRemoveMaxAttempts = 5;
constexpr int kI2cRemoveRetryDelayMs = 5;

}  // namespace

Ssd1306I2cOled::~Ssd1306I2cOled() {
    ReleaseHardware();
}

bool Ssd1306I2cOled::Configure(const Ssd1306I2cConfig& config) noexcept {
    if (config.height != kSsd1306MaxHeight && config.height != kSsd1306MinHeight) {
        return false;
    }
    if (config.i2c_address < 0x08u || config.i2c_address > 0x77u || config.scl_speed_hz == 0) {
        return false;
    }
    ReleaseHardware();
    config_ = config;
    if (config_.i2c_peripheral_name == nullptr || config_.i2c_peripheral_name[0] == '\0') {
        config_.i2c_peripheral_name = ESP_BOARD_PERIPH_NAME_I2C_MASTER;
    }
    logged_offline_ = false;
    display_enabled_ = true;
    last_probe_ms_ = -1;
    last_sync_ms_ = -1;
    return true;
}

void Ssd1306I2cOled::ReleaseHardware() {
    DetachDevice();
    if (i2c_bus_ != nullptr) {
        if (holds_periph_ref_ && bound_periph_name_ != nullptr) {
            const esp_err_t ret = esp_board_periph_unref_handle(bound_periph_name_);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "Failed to unref I2C peripheral '%s': %s",
                         bound_periph_name_, esp_err_to_name(ret));
            }
            holds_periph_ref_ = false;
        }
        bound_periph_name_ = nullptr;
        i2c_bus_ = nullptr;
    }
}

bool Ssd1306I2cOled::EnsureBus() {
    if (i2c_bus_ != nullptr) {
        return true;
    }
    const char* periph_name = EffectivePeriphName();
    if (!esp_board_manager_check_name(periph_name)) {
        return false;
    }

    void* periph_handle = nullptr;
    esp_err_t ret = esp_board_periph_ref_handle(periph_name, &periph_handle);
    if (ret == ESP_OK && periph_handle != nullptr) {
        i2c_bus_ = static_cast<i2c_master_bus_handle_t>(periph_handle);
        bound_periph_name_ = periph_name;
        holds_periph_ref_ = true;
        return true;
    }

    periph_handle = nullptr;
    ret = esp_board_manager_get_periph_handle(periph_name, &periph_handle);
    if (ret == ESP_OK && periph_handle != nullptr) {
        i2c_bus_ = static_cast<i2c_master_bus_handle_t>(periph_handle);
        bound_periph_name_ = periph_name;
        holds_periph_ref_ = false;
        return true;
    }
    return false;
}

bool Ssd1306I2cOled::AttachDevice() {
    if (i2c_bus_ == nullptr) {
        return false;
    }
    if (i2c_dev_ != nullptr) {
        DetachDevice();
        if (i2c_dev_ != nullptr) {
            return false;
        }
    }
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = config_.i2c_address,
        .scl_speed_hz = config_.scl_speed_hz,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = false,
        },
    };
    const esp_err_t ret = i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &i2c_dev_);
    if (ret != ESP_OK || i2c_dev_ == nullptr) {
        i2c_dev_ = nullptr;
        return false;
    }
    return true;
}

void Ssd1306I2cOled::DetachDevice() {
    if (i2c_dev_ != nullptr) {
        esp_err_t ret = ESP_OK;
        {
            I2cBusAccessLock i2c_lock;
            for (int attempt = 0; attempt < kI2cRemoveMaxAttempts; ++attempt) {
                ret = i2c_master_bus_rm_device(i2c_dev_);
                if (ret != ESP_ERR_INVALID_STATE) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(kI2cRemoveRetryDelayMs));
            }
        }
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Failed to remove SSD1306 I2C device 0x%02x: %s",
                     static_cast<unsigned>(config_.i2c_address), esp_err_to_name(ret));
            return;
        }
        i2c_dev_ = nullptr;
    }
    online_ = false;
    last_sync_ms_ = -1;
}

bool Ssd1306I2cOled::TransmitBytes(const uint8_t* data, size_t len) {
    if (i2c_dev_ == nullptr || data == nullptr || len == 0) {
        return false;
    }
    I2cBusAccessLock i2c_lock;
    return i2c_master_transmit(i2c_dev_, data, len, kI2cTimeoutMs) == ESP_OK;
}

bool Ssd1306I2cOled::FlushAllZeroPages() {
    std::array<uint8_t, 1 + kSsd1306Width> packet{};
    packet[0] = kSsd1306ControlDataStream;
    const uint8_t pages = config_.height / kSsd1306PageHeight;
    for (uint8_t page = 0; page < pages; ++page) {
        const auto select_cmd = BuildSsd1306PageSelectCommand(page, config_.column_offset);
        if (!TransmitBytes(select_cmd.data(), select_cmd.size()) ||
            !TransmitBytes(packet.data(), packet.size())) {
            return false;
        }
    }
    return true;
}

bool Ssd1306I2cOled::ProbeAndInit(int64_t now_ms) {
    last_probe_ms_ = now_ms;
    if (!EnsureBus()) {
        if (!logged_offline_) {
            logged_offline_ = true;
            ESP_LOGW(TAG, "Board Manager I2C peripheral '%s' unavailable; continuing headless",
                     EffectivePeriphName());
        }
        return false;
    }

    {
        I2cBusAccessLock i2c_lock;
        if (i2c_master_probe(i2c_bus_, config_.i2c_address, kI2cTimeoutMs) != ESP_OK) {
            if (!logged_offline_) {
                logged_offline_ = true;
                ESP_LOGI(TAG,
                         "No SSD1306 OLED detected on '%s' at 0x%02x; continuing headless with re-probe",
                         EffectivePeriphName(),
                         static_cast<unsigned>(config_.i2c_address));
            }
            return false;
        }
    }

    if (!AttachDevice()) {
        return false;
    }

    std::array<uint8_t, kSsd1306InitSequenceMaxBytes> init_stream{};
    const size_t init_len = BuildSsd1306InitCommandStream(
        config_.height, config_.contrast, config_.flip_horizontal, config_.flip_vertical,
        init_stream);
    if (init_len == 0 || !TransmitBytes(init_stream.data(), init_len) || !FlushAllZeroPages()) {
        ESP_LOGW(TAG, "SSD1306 init transfer failed at 0x%02x",
                 static_cast<unsigned>(config_.i2c_address));
        DetachDevice();
        return false;
    }

    online_ = true;
    display_enabled_ = true;
    logged_offline_ = false;
    last_sync_ms_ = now_ms;
    ESP_LOGI(TAG, "SSD1306 OLED online on '%s' at 0x%02x (%ux%u, %u Hz)",
             EffectivePeriphName(),
             static_cast<unsigned>(config_.i2c_address),
             static_cast<unsigned>(kSsd1306Width),
             static_cast<unsigned>(config_.height),
             static_cast<unsigned>(config_.scl_speed_hz));
    return true;
}

bool Ssd1306I2cOled::NeedsPeriodicSync(int64_t now_ms) const noexcept {
    if (!online_ || config_.panel_sync_interval_ms == 0) {
        return false;
    }
    if (last_sync_ms_ < 0) {
        return true;
    }
    return now_ms >= last_sync_ms_ &&
           static_cast<uint64_t>(now_ms - last_sync_ms_) >= config_.panel_sync_interval_ms;
}

bool Ssd1306I2cOled::Flush(Ssd1306OledCanvas& canvas, int64_t now_ms) {
    if (!online_) {
        if (last_probe_ms_ >= 0 && config_.reprobe_interval_ms > 0 &&
            now_ms >= last_probe_ms_ &&
            static_cast<uint64_t>(now_ms - last_probe_ms_) < config_.reprobe_interval_ms) {
            return false;
        }
        if (!ProbeAndInit(now_ms)) {
            return false;
        }
        canvas.MarkAllDirty();
    }

    const bool do_periodic_sync = NeedsPeriodicSync(now_ms);
    if (do_periodic_sync) {
        // Re-assert non-destructive controller settings without 0xAE so a healthy panel never
        // flickers, while a silently-reset panel restores geometry and charge-pump enable before
        // full GDDRAM rewrite and a trailing 0xAF/0xAE assertion.
        std::array<uint8_t, kSsd1306InitSequenceMaxBytes> cfg_stream{};
        const size_t cfg_len = BuildSsd1306ConfigCommandStream(
            config_.height, config_.contrast, config_.flip_horizontal, config_.flip_vertical,
            cfg_stream);
        if (cfg_len == 0 || !TransmitBytes(cfg_stream.data(), cfg_len)) {
            ESP_LOGW(TAG, "SSD1306 periodic sync failed at 0x%02x; entering offline re-probe mode",
                     static_cast<unsigned>(config_.i2c_address));
            DetachDevice();
            return false;
        }
        canvas.MarkAllDirty();
    }

    if (canvas.dirty_pages() == 0 && !do_periodic_sync) {
        return true;
    }

    std::array<uint8_t, 1 + kSsd1306Width> packet{};
    packet[0] = kSsd1306ControlDataStream;
    const uint8_t pages = canvas.page_count();
    for (uint8_t page = 0; page < pages; ++page) {
        if (!canvas.IsPageDirty(page)) {
            continue;
        }
        const auto page_data = canvas.PageBytes(page);
        if (page_data.size() != kSsd1306Width) {
            continue;
        }
        const auto select_cmd = BuildSsd1306PageSelectCommand(page, config_.column_offset);
        std::memcpy(packet.data() + 1, page_data.data(), kSsd1306Width);
        if (!TransmitBytes(select_cmd.data(), select_cmd.size()) ||
            !TransmitBytes(packet.data(), packet.size())) {
            ESP_LOGW(TAG, "SSD1306 I2C write failed at 0x%02x; entering offline re-probe mode",
                     static_cast<unsigned>(config_.i2c_address));
            DetachDevice();
            return false;
        }
        canvas.ClearDirtyPage(page);
    }

    if (do_periodic_sync) {
        const uint8_t power_cmd[2] = {
            kSsd1306ControlCommandStream,
            static_cast<uint8_t>(display_enabled_ ? 0xAFu : 0xAEu),
        };
        if (!TransmitBytes(power_cmd, sizeof(power_cmd))) {
            ESP_LOGW(TAG, "SSD1306 periodic display-enable failed at 0x%02x; entering offline re-probe mode",
                     static_cast<unsigned>(config_.i2c_address));
            DetachDevice();
            return false;
        }
        last_sync_ms_ = now_ms;
    }
    return true;
}

bool Ssd1306I2cOled::SetDisplayEnabled(bool enabled) {
    if (!online_ || i2c_dev_ == nullptr) {
        return false;
    }
    const uint8_t cmd[2] = {
        kSsd1306ControlCommandStream,
        static_cast<uint8_t>(enabled ? 0xAFu : 0xAEu),
    };
    if (!TransmitBytes(cmd, sizeof(cmd))) {
        return false;
    }
    display_enabled_ = enabled;
    return true;
}

bool Ssd1306I2cOled::SetContrast(uint8_t contrast) {
    config_.contrast = contrast;
    if (!online_ || i2c_dev_ == nullptr) {
        return false;
    }
    const uint8_t cmd[3] = {kSsd1306ControlCommandStream, 0x81u, contrast};
    return TransmitBytes(cmd, sizeof(cmd));
}

Ssd1306DisplaySession::Ssd1306DisplaySession(const Ssd1306I2cConfig& config,
                                             void* user_context,
                                             ReadRevisionFn read_revision,
                                             RenderCanvasFn render_canvas) noexcept
    : canvas_(config.height),
      user_context_(user_context),
      read_revision_(read_revision),
      render_canvas_(render_canvas) {
    (void)oled_.Configure(config);
}

Ssd1306DisplaySession::Ssd1306DisplaySession(ConfigResolverFn config_resolver,
                                             void* user_context,
                                             ReadRevisionFn read_revision,
                                             RenderCanvasFn render_canvas) noexcept
    : canvas_(kSsd1306MaxHeight),
      config_resolver_(config_resolver),
      user_context_(user_context),
      read_revision_(read_revision),
      render_canvas_(render_canvas) {}

bool Ssd1306DisplaySession::InitOnBoot(int64_t now_ms) {
    if (config_resolver_ != nullptr) {
        const Ssd1306I2cConfig resolved = config_resolver_();
        canvas_.SetHeight(resolved.height);
        (void)oled_.Configure(resolved);
    }
    const bool attached = oled_.ProbeAndInit(now_ms);
    if (render_canvas_ != nullptr) {
        render_canvas_(user_context_, canvas_);
        if (read_revision_ != nullptr) {
            rendered_revision_ = read_revision_(user_context_);
        }
        has_rendered_once_ = true;
        force_render_ = false;
    }
    if (attached) {
        canvas_.MarkAllDirty();
        (void)oled_.Flush(canvas_, now_ms);
    }
    // Always succeed so an unplugged breadboard OLED never blocks headless boot, Wi-Fi, or OTA.
    return true;
}

void Ssd1306DisplaySession::Tick(int64_t now_us) {
    const int64_t now_ms = now_us / 1000;
    const uint32_t current_rev =
        read_revision_ != nullptr ? read_revision_(user_context_) : rendered_revision_;
    const bool need_render =
        force_render_ || !has_rendered_once_ || (current_rev != rendered_revision_);
    if (need_render && render_canvas_ != nullptr) {
        render_canvas_(user_context_, canvas_);
        rendered_revision_ = current_rev;
        has_rendered_once_ = true;
        force_render_ = false;
    }
    if (need_render || canvas_.dirty_pages() != 0 || !oled_.is_online() ||
        oled_.NeedsPeriodicSync(now_ms)) {
        (void)oled_.Flush(canvas_, now_ms);
    }
}

bool Ssd1306DisplaySession::InitDisplayThunk(void* session_ctx, rodak::ProductContext&) {
    if (session_ctx == nullptr) {
        return true;
    }
    return static_cast<Ssd1306DisplaySession*>(session_ctx)->InitOnBoot(esp_timer_get_time() / 1000);
}

void Ssd1306DisplaySession::OnTickThunk(void* session_ctx, int64_t now_us) {
    if (session_ctx == nullptr) {
        return;
    }
    static_cast<Ssd1306DisplaySession*>(session_ctx)->Tick(now_us);
}

}  // namespace rodakos
