#pragma once

#include "iot_kit/ssd1306_oled_canvas.h"
#include "phone_os/standard_product_runner.h"

#include <driver/i2c_master.h>
#include <esp_board_manager.h>
#include <esp_err.h>

#if __has_include("gen_board_device_custom.h")
#include "gen_board_device_custom.h"
#endif

#include <cstdint>

namespace rodakos {

struct Ssd1306I2cConfig {
    const char* i2c_peripheral_name = "i2c_master";
    uint8_t i2c_address = kSsd1306PrimaryI2cAddress;
    uint8_t height = kSsd1306MaxHeight;
    uint8_t column_offset = 0;  // 0 for SSD1306, 2 for 1.3" SH1106 panels
    uint8_t contrast = 0xCF;
    bool flip_horizontal = false;
    bool flip_vertical = false;
    uint32_t scl_speed_hz = 400000;
    uint32_t reprobe_interval_ms = 5000;
    // Periodic non-destructive register + full-GDDRAM sync interval (0 disables). Because SSD1306
    // I2C is write-only, this recovers panels that reset silently between writes while still ACKing.
    uint32_t panel_sync_interval_ms = 30000;
};

// Extracts an Ssd1306I2cConfig from any Board Manager `dev_custom_<name>_config_t` C struct
// generated from `devices_amend.yaml` / `board_devices.yaml`. Uses C++20 field detection so users
// may omit optional YAML fields or use any integer ranges without breaking struct layout offsets.
template <typename CustomConfigT>
constexpr Ssd1306I2cConfig ExtractSsd1306ConfigFromBoardCustom(
    const CustomConfigT& raw,
    const Ssd1306I2cConfig& defaults = {}) noexcept {
    Ssd1306I2cConfig out = defaults;
    if constexpr (requires { raw.peripheral_name; }) {
        if (raw.peripheral_name != nullptr && raw.peripheral_name[0] != '\0') {
            out.i2c_peripheral_name = raw.peripheral_name;
        }
    } else if constexpr (requires { raw.peripheral_count; raw.peripheral_names[0]; }) {
        if (raw.peripheral_count > 0 && raw.peripheral_names[0] != nullptr &&
            raw.peripheral_names[0][0] != '\0') {
            out.i2c_peripheral_name = raw.peripheral_names[0];
        }
    }
    if constexpr (requires { raw.i2c_addr; }) {
        out.i2c_address = static_cast<uint8_t>(raw.i2c_addr);
    } else if constexpr (requires { raw.i2c_address; }) {
        out.i2c_address = static_cast<uint8_t>(raw.i2c_address);
    }
    if constexpr (requires { raw.height; }) {
        out.height = static_cast<uint8_t>(raw.height);
    }
    if constexpr (requires { raw.column_offset; }) {
        out.column_offset = static_cast<uint8_t>(raw.column_offset);
    }
    if constexpr (requires { raw.contrast; }) {
        out.contrast = static_cast<uint8_t>(raw.contrast);
    }
    if constexpr (requires { raw.flip_horizontal; }) {
        out.flip_horizontal = static_cast<bool>(raw.flip_horizontal);
    }
    if constexpr (requires { raw.flip_vertical; }) {
        out.flip_vertical = static_cast<bool>(raw.flip_vertical);
    }
    if constexpr (requires { raw.scl_speed_hz; }) {
        if (raw.scl_speed_hz > 0) {
            out.scl_speed_hz = static_cast<uint32_t>(raw.scl_speed_hz);
        }
    }
    if constexpr (requires { raw.reprobe_interval_ms; }) {
        if (raw.reprobe_interval_ms >= 0) {
            out.reprobe_interval_ms = static_cast<uint32_t>(raw.reprobe_interval_ms);
        }
    }
    if constexpr (requires { raw.panel_sync_interval_ms; }) {
        if (raw.panel_sync_interval_ms >= 0) {
            out.panel_sync_interval_ms = static_cast<uint32_t>(raw.panel_sync_interval_ms);
        }
    }
    return out;
}

template <typename CustomConfigT>
inline Ssd1306I2cConfig LoadSsd1306BoardDeviceConfig(
    const char* device_name,
    const Ssd1306I2cConfig& fallback = {}) noexcept {
    if (device_name == nullptr || device_name[0] == '\0') {
        return fallback;
    }
    void* raw_cfg = nullptr;
    if (esp_board_manager_get_device_config(device_name, &raw_cfg) != ESP_OK ||
        raw_cfg == nullptr) {
        return fallback;
    }
    return ExtractSsd1306ConfigFromBoardCustom(
        *static_cast<const CustomConfigT*>(raw_cfg), fallback);
}

// Binds a `type: custom` SSD1306/SH1106 device declared in `devices_amend.yaml` (e.g.
// `name: oled_display`) to Ssd1306DisplaySession with zero C++ hardware constants.
#define RODAK_SSD1306_BOARD_DEVICE(device_ident)                                        \
    (+[]() noexcept -> ::rodakos::Ssd1306I2cConfig {                                    \
        return ::rodakos::LoadSsd1306BoardDeviceConfig<                                 \
            dev_custom_##device_ident##_config_t>(#device_ident);                       \
    })

// Lightweight I2C SSD1306 / SH1106 driver sharing a Board Manager I2C master peripheral without
// LVGL. Missing or unplugged panels degrade gracefully to offline mode and recover on boot probe,
// after observed I2C write failures (`reprobe_interval_ms`), or after silent panel resets via
// non-destructive periodic register + GDDRAM sync (`panel_sync_interval_ms`).
class Ssd1306I2cOled {
public:
    Ssd1306I2cOled() = default;
    ~Ssd1306I2cOled();

    Ssd1306I2cOled(const Ssd1306I2cOled&) = delete;
    Ssd1306I2cOled& operator=(const Ssd1306I2cOled&) = delete;

    bool Configure(const Ssd1306I2cConfig& config = {}) noexcept;
    bool ProbeAndInit(int64_t now_ms);
    bool NeedsPeriodicSync(int64_t now_ms) const noexcept;
    bool Flush(Ssd1306OledCanvas& canvas, int64_t now_ms);
    bool SetDisplayEnabled(bool enabled);
    bool SetContrast(uint8_t contrast);
    void ReleaseHardware();

    bool is_online() const noexcept { return online_; }
    uint8_t i2c_address() const noexcept { return config_.i2c_address; }
    const char* i2c_peripheral_name() const noexcept { return EffectivePeriphName(); }
    const Ssd1306I2cConfig& config() const noexcept { return config_; }

private:
    const char* EffectivePeriphName() const noexcept {
        return (config_.i2c_peripheral_name != nullptr && config_.i2c_peripheral_name[0] != '\0')
                   ? config_.i2c_peripheral_name
                   : "i2c_master";
    }
    bool EnsureBus();
    bool AttachDevice();
    void DetachDevice();
    bool TransmitBytes(const uint8_t* data, size_t len);
    bool FlushAllZeroPages();

    Ssd1306I2cConfig config_{};
    const char* bound_periph_name_ = nullptr;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_dev_handle_t i2c_dev_ = nullptr;
    bool holds_periph_ref_ = false;
    bool online_ = false;
    bool display_enabled_ = true;
    bool logged_offline_ = false;
    int64_t last_probe_ms_ = -1;
    int64_t last_sync_ms_ = -1;
};

// Zero-glue StandardDisplayHooks binder for Tier 1 declarative products (`RunStandardProduct`).
// Accepts either a Board Manager device binding (`RODAK_SSD1306_BOARD_DEVICE(oled_display)`) or an
// explicit `Ssd1306I2cConfig`. Renders into its owned 1 KiB Ssd1306OledCanvas only when
// `read_revision(context)` changes so idle 100 ms ticks perform zero drawing and zero I2C traffic.
class Ssd1306DisplaySession {
public:
    using ConfigResolverFn = Ssd1306I2cConfig (*)() noexcept;
    using ReadRevisionFn = uint32_t (*)(void* user_context);
    using RenderCanvasFn = void (*)(void* user_context, Ssd1306OledCanvas& canvas);

    Ssd1306DisplaySession(const Ssd1306I2cConfig& config,
                          void* user_context,
                          ReadRevisionFn read_revision,
                          RenderCanvasFn render_canvas) noexcept;

    Ssd1306DisplaySession(ConfigResolverFn config_resolver,
                          void* user_context,
                          ReadRevisionFn read_revision,
                          RenderCanvasFn render_canvas) noexcept;

    Ssd1306DisplaySession(const Ssd1306DisplaySession&) = delete;
    Ssd1306DisplaySession& operator=(const Ssd1306DisplaySession&) = delete;

    rodak::StandardDisplayHooks MakeStandardDisplayHooks() noexcept {
        return rodak::StandardDisplayHooks{
            .context = this,
            .init_display = InitDisplayThunk,
            .on_tick = OnTickThunk,
        };
    }

    bool InitOnBoot(int64_t now_ms);
    void Tick(int64_t now_us);
    void ForceRefresh() noexcept { force_render_ = true; }

    bool is_online() const noexcept { return oled_.is_online(); }
    Ssd1306I2cOled& driver() noexcept { return oled_; }
    const Ssd1306I2cOled& driver() const noexcept { return oled_; }
    Ssd1306OledCanvas& canvas() noexcept { return canvas_; }
    const Ssd1306OledCanvas& canvas() const noexcept { return canvas_; }

    static bool InitDisplayThunk(void* session_ctx, rodak::ProductContext& boot_ctx);
    static void OnTickThunk(void* session_ctx, int64_t now_us);

private:
    Ssd1306I2cOled oled_{};
    Ssd1306OledCanvas canvas_;
    ConfigResolverFn config_resolver_ = nullptr;
    void* user_context_ = nullptr;
    ReadRevisionFn read_revision_ = nullptr;
    RenderCanvasFn render_canvas_ = nullptr;
    uint32_t rendered_revision_ = 0;
    bool has_rendered_once_ = false;
    bool force_render_ = true;
};

}  // namespace rodakos
