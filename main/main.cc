#if defined(RODAKOS_HEADLESS) && RODAKOS_HEADLESS
#include "headless_runtime.h"

extern "C" void app_main(void) {
    (void)rodakos::RunHeadlessRodakOs();
}
#else
#include "rodakos_adapters/backlight_adapter.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"
#include "rodakos_adapters/file_service.h"
#include "rodakos_adapters/audio_codec_input.h"
#include "rodakos_adapters/qmi8658_motion_sensor.h"
#include "apps/built_in_apps.h"
#include "phone_os/phone_system.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/crash_record.h"
#include "phone_os/product_stage_runner.h"
#include "phone_os/rodakos_platform.h"
#include "phone_os/task-retirement.h"
#include "phone_os/phone_services.h"
#include "phone_os/appearance_service.h"
#include "phone_os/input_router.h"
#include "phone_os/audio_focus_service.h"
#include "phone_os/audio_output_service.h"
#include "phone_os/audio_service.h"
#include "phone_os/music_player_service.h"
#include "phone_os/recording_service.h"
#include "phone_os/light_service.h"
#include "phone_os/motion_service.h"
#include "phone_os/button_binding_service.h"
#include "phone_os/time_service.h"
#include "phone_os/battery_monitor.h"
#include "phone_os/cloud_binding_coordinator.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/inbox_service.h"
#include "phone_os/serial_provisioning_service.h"
#include "phone_os/internal_work_slot.h"
#include "phone_os/setup_qr_scan_service.h"
#include "phone_os/ota_sd_recovery.h"
#include "phone_os/ota_direct_ab.h"
#include "phone_os/ota_update_service.h"
#include "phone_os/unified_mqtt_service.h"
#include "phone_os/camera_service.h"
#include "phone_os/webrtc_camera_service.h"
#include "phone_os/display_service.h"
#include "phone_os/jpeg_encode_gate.h"
#include "phone_os/webrtc_display_service.h"
#include "phone_os/busy_gate_policy.h"
#include "phone_os/voice_audio_frontend.h"
#include "phone_os/voice_announce_admission.h"
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_assistant_transport.h"
#include "phone_os/voice_wake_service.h"
#include "phone_os/voice_status_light_service.h"
#ifdef RODAKOS_RELEASE_TESTS
#include "phone_os/release_test_wiring.h"
#endif
#include <esp_timer.h>
#include <atomic>
#include "phone_os/wake_on_lan_service.h"
#include "phone_os/web_file_system_service.h"
#include "phone_os/realtime_voice_transport.h"
#include "phone_ui/phone_ui.h"
#include "phone_ui/boot_animation.h"
#include "phone_ui/rodakos_theme.h"
#include "phone_ui/phone_fonts.h"
#include "settings.h"
#include "usb_msc_mode.h"
#include "sdkconfig.h"

// ESP-IDF omits a disabled bool from sdkconfig.h (#undef), never 0.
#if defined(CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING) && CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING
#define RODAKOS_BIGSMART_HAS_LAN_ONBOARDING 1
#include "phone_os/lan_onboarding_service.h"
#else
#define RODAKOS_BIGSMART_HAS_LAN_ONBOARDING 0
#endif
#if defined(CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING) && CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING
#define RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING 1
#else
#define RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING 0
#endif
#if defined(ESP_PLATFORM)
#if defined(CONFIG_RODAKOS_APP_MESSAGES) && CONFIG_RODAKOS_APP_MESSAGES
#define RODAKOS_BIGSMART_HAS_MESSAGES 1
#else
#define RODAKOS_BIGSMART_HAS_MESSAGES 0
#endif
#if defined(CONFIG_RODAKOS_APP_WOL) && CONFIG_RODAKOS_APP_WOL
#define RODAKOS_BIGSMART_HAS_WOL 1
#else
#define RODAKOS_BIGSMART_HAS_WOL 0
#endif
#if defined(CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER) && CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER
#define RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER 1
#else
#define RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER 0
#endif
#if defined(CONFIG_RODAKOS_AUDIO_RECORDER) && CONFIG_RODAKOS_AUDIO_RECORDER
#define RODAKOS_BIGSMART_HAS_AUDIO_RECORDER 1
#else
#define RODAKOS_BIGSMART_HAS_AUDIO_RECORDER 0
#endif
#if defined(CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY) && CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY
#define RODAKOS_BIGSMART_HAS_STORAGE_OTA_SD_RECOVERY 1
#else
#define RODAKOS_BIGSMART_HAS_STORAGE_OTA_SD_RECOVERY 0
#endif
#if defined(CONFIG_RODAKOS_STORAGE_WEB_FILES) && CONFIG_RODAKOS_STORAGE_WEB_FILES
#define RODAKOS_BIGSMART_HAS_STORAGE_WEB_FILES 1
#else
#define RODAKOS_BIGSMART_HAS_STORAGE_WEB_FILES 0
#endif
#if defined(CONFIG_RODAKOS_CAMERA_SETUP_QR) && CONFIG_RODAKOS_CAMERA_SETUP_QR
#define RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR 1
#else
#define RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR 0
#endif
#if defined(CONFIG_RODAKOS_VOICE_LOCAL_WAKE) && CONFIG_RODAKOS_VOICE_LOCAL_WAKE
#define RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE 1
#else
#define RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE 0
#endif
#if defined(CONFIG_RODAKOS_VOICE_DIAGNOSTICS) && CONFIG_RODAKOS_VOICE_DIAGNOSTICS
#define RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS 1
#else
#define RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS 0
#endif
#else
#if !defined(CONFIG_RODAKOS_APP_MESSAGES) || CONFIG_RODAKOS_APP_MESSAGES
#define RODAKOS_BIGSMART_HAS_MESSAGES 1
#else
#define RODAKOS_BIGSMART_HAS_MESSAGES 0
#endif
#if !defined(CONFIG_RODAKOS_APP_WOL) || CONFIG_RODAKOS_APP_WOL
#define RODAKOS_BIGSMART_HAS_WOL 1
#else
#define RODAKOS_BIGSMART_HAS_WOL 0
#endif
#if !defined(CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER) || CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER
#define RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER 1
#else
#define RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER 0
#endif
#if !defined(CONFIG_RODAKOS_AUDIO_RECORDER) || CONFIG_RODAKOS_AUDIO_RECORDER
#define RODAKOS_BIGSMART_HAS_AUDIO_RECORDER 1
#else
#define RODAKOS_BIGSMART_HAS_AUDIO_RECORDER 0
#endif
#if !defined(CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY) || CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY
#define RODAKOS_BIGSMART_HAS_STORAGE_OTA_SD_RECOVERY 1
#else
#define RODAKOS_BIGSMART_HAS_STORAGE_OTA_SD_RECOVERY 0
#endif
#if !defined(CONFIG_RODAKOS_STORAGE_WEB_FILES) || CONFIG_RODAKOS_STORAGE_WEB_FILES
#define RODAKOS_BIGSMART_HAS_STORAGE_WEB_FILES 1
#else
#define RODAKOS_BIGSMART_HAS_STORAGE_WEB_FILES 0
#endif
#if !defined(CONFIG_RODAKOS_CAMERA_SETUP_QR) || CONFIG_RODAKOS_CAMERA_SETUP_QR
#define RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR 1
#else
#define RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR 0
#endif
#if !defined(CONFIG_RODAKOS_VOICE_LOCAL_WAKE) || CONFIG_RODAKOS_VOICE_LOCAL_WAKE
#define RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE 1
#else
#define RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE 0
#endif
#if !defined(CONFIG_RODAKOS_VOICE_DIAGNOSTICS) || CONFIG_RODAKOS_VOICE_DIAGNOSTICS
#define RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS 1
#else
#define RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS 0
#endif
#endif

#if RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS
#include "phone_os/voice_serial_diagnostics.h"
#include "phone_os/voice_wake_echo_diagnostic.h"
#endif

#include <driver/gpio.h>
#include <esp_board_manager.h>
#include <dev_display_lcd.h>
#include <esp_lvgl_port.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_log_level.h>
#include <esp_heap_caps.h>
#include <esp_intr_alloc.h>
#include <esp_ipc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <inttypes.h>
#include <soc/interrupts.h>
#include <cJSON.h>
#include <lvgl.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace {
constexpr const char* TAG = "RodakOS";
// Two RGB565 DMA buffers cost four internal bytes per pixel row. Keep the
// persistent display budget below the wake-audio and authenticated MQTT needs.
constexpr uint32_t kDisplayDrawBufferRows = 24;

#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
void CompleteSerialLaunch(void*, bool launched) {
    std::fprintf(stdout, "RODAK_APP_LAUNCH_COMPLETE {\"ok\":%s}\n",
                 launched ? "true" : "false");
    std::fflush(stdout);
}
#endif

// ESP-IDF creates a 16-byte vector descriptor the first time it uses a CPU interrupt line, and
// it never frees that descriptor. On the first STREAMON, the DVP camera allocates its non-shared
// GDMA RX interrupt on the CPU of the caller. If that line has no descriptor yet, the descriptor
// goes into the largest free internal block and stays there after the camera stops.
// At boot, allocate every free low/medium-priority line on each CPU one time, then free them
// all. The descriptors stay, and later drivers use them instead of new allocations.
// No BigSmart driver uses these sources: Bluetooth is off, and the firmware does not use the
// SDIO slave, UHCI, MCPWM, TWAI or the eFuse interrupt.
constexpr int kUnusedInterruptSources[] = {
    ETS_BT_MAC_INTR_SOURCE, ETS_BT_BB_INTR_SOURCE,  ETS_BT_BB_NMI_SOURCE,  ETS_RWBT_INTR_SOURCE,
    ETS_RWBLE_INTR_SOURCE,  ETS_RWBT_NMI_SOURCE,    ETS_RWBLE_NMI_SOURCE,  ETS_SLC0_INTR_SOURCE,
    ETS_SLC1_INTR_SOURCE,   ETS_UHCI0_INTR_SOURCE,  ETS_UHCI1_INTR_SOURCE, ETS_PWM0_INTR_SOURCE,
    ETS_PWM1_INTR_SOURCE,   ETS_TWAI_INTR_SOURCE,   ETS_EFUSE_INTR_SOURCE,
};
constexpr size_t kUnusedInterruptSourceCount =
    sizeof(kUnusedInterruptSources) / sizeof(kUnusedInterruptSources[0]);
// esp_ipc_call_blocking runs one CPU at a time, so the two calls can share this storage.
intr_handle_t g_interrupt_warmup_handles[kUnusedInterruptSourceCount];

void WarmInterruptLinesOnThisCpu(void* lines) {
    size_t count = 0;
    while (count < kUnusedInterruptSourceCount &&
           esp_intr_alloc(kUnusedInterruptSources[count],
                          ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_INTRDISABLED, nullptr, nullptr,
                          &g_interrupt_warmup_handles[count]) == ESP_OK) {
        ++count;
    }
    for (size_t index = 0; index < count; ++index) {
        esp_intr_free(g_interrupt_warmup_handles[index]);
        g_interrupt_warmup_handles[index] = nullptr;
    }
    *static_cast<size_t*>(lines) = count;
}

void WarmInterruptLines() {
    // The last allocation fails when no free line is left. That error is expected here.
    constexpr const char* kIntrAllocLogTag = "intr_alloc";
    const esp_log_level_t previous_level = esp_log_level_get(kIntrAllocLogTag);
    esp_log_level_set(kIntrAllocLogTag, ESP_LOG_NONE);
    size_t lines[portNUM_PROCESSORS] = {};
    esp_err_t ipc_ret[portNUM_PROCESSORS] = {};
    for (uint32_t cpu = 0; cpu < portNUM_PROCESSORS; ++cpu) {
        ipc_ret[cpu] = esp_ipc_call_blocking(cpu, WarmInterruptLinesOnThisCpu, &lines[cpu]);
    }
    esp_log_level_set(kIntrAllocLogTag, previous_level);
    for (uint32_t cpu = 0; cpu < portNUM_PROCESSORS; ++cpu) {
        if (ipc_ret[cpu] != ESP_OK) {
            ESP_LOGW(TAG, "Interrupt line warm-up on CPU %" PRIu32 " failed: %s", cpu,
                     esp_err_to_name(ipc_ret[cpu]));
        } else {
            ESP_LOGI(TAG, "Interrupt lines prepared on CPU %" PRIu32 ": %u", cpu,
                     static_cast<unsigned>(lines[cpu]));
        }
    }
}

struct BigSmartBootState {
    rodakos::FileService* file_service = nullptr;
    rodakos::DeviceCloudConfigService* device_cloud_config_service = nullptr;
    rodakos::AppearanceService* appearance_service = nullptr;
    PhoneUi* ui = nullptr;
    lv_display_t* disp = nullptr;
    rodakos::InputRouter* input_router = nullptr;
    BacklightAdapter* backlight = nullptr;
    std::optional<BootAnimation> boot_animation;
    bool appearance_confirm_pending = false;
    bool animation_started = false;

    rodakos::ButtonBindingService* button_binding_service = nullptr;
    rodakos::OtaUpdateService* ota_update_service = nullptr;
    rodakos::UnifiedMqttService* unified_mqtt_service = nullptr;
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
    rodakos::VoiceWakeService* voice_wake_service = nullptr;
#endif
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
    rodakos::LanOnboardingService* lan_onboarding_service = nullptr;
#endif
#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
    rodakos::SerialProvisioningService* serial_provisioning_service = nullptr;
#endif
#if RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR
    rodakos::SetupQrScanService* setup_qr_scan_service = nullptr;
#else
    rodakos::DisabledInternalWorkService disabled_setup_qr_scan_service;
    rodakos::DisabledInternalWorkService* setup_qr_scan_service = &disabled_setup_qr_scan_service;
#endif
    rodakos::DisplayService* display_service = nullptr;
#if RODAKOS_BIGSMART_HAS_MESSAGES
    rodakos::InboxService* inbox_service = nullptr;
#endif
    PhoneSystem* system = nullptr;
};

rodak::EarlyGateOutcome EarlyGateBigSmart(void*) {
    const bool enter_msc_by_flag = ConsumeUsbMscModeBootRequest();
    const bool enter_msc_by_button = CheckMscButtonAtStartup();
    if (enter_msc_by_flag || enter_msc_by_button) {
        ESP_LOGI(TAG, "Entering USB MSC mode before normal RodakOS startup");
        EnterUsbMscMode();
        return rodak::EarlyGateOutcome::kHalted;
    }
    return rodak::EarlyGateOutcome::kContinue;
}

void ShapeBigSmartHeap(void*) {
    ESP_LOGI(TAG, "Starting RodakOS with Board Manager HAL");

    WarmInterruptLines();

    // Install the shared GPIO ISR service while internal RAM is still contiguous. Its
    // 392-byte handler table (GPIO_NUM_MAX entries) stays allocated for the whole uptime.
    // Otherwise the DVP camera installs it on the first STREAMON, in the middle of the
    // largest free block, and later Camera sessions can never get 8 KiB contiguous again.
    // Use the same flags as the DVP driver, so its own install call returns
    // ESP_ERR_INVALID_STATE and keeps this service.
    const esp_err_t gpio_isr_ret =
        gpio_install_isr_service(ESP_INTR_FLAG_LOWMED | ESP_INTR_FLAG_IRAM);
    if (gpio_isr_ret != ESP_OK && gpio_isr_ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "GPIO ISR service install failed: %s", esp_err_to_name(gpio_isr_ret));
    }
}

bool DisplayBigSmart(rodak::ProductContext& ctx) {
    auto& state = *static_cast<BigSmartBootState*>(ctx.user_state);

    static rodakos::FileService* file_service = rodakos::CreateFileService();
    static rodakos::DeviceCloudConfigService device_cloud_config_service;
    RODAK_EXT_BSS static rodakos::AppearanceService appearance_service(
        device_cloud_config_service, file_service);
    appearance_service.BeginBootLoad();

    // Get LCD configuration for resolution
    dev_display_lcd_config_t* lcd_cfg = nullptr;
    ESP_ERROR_CHECK(esp_board_manager_get_device_config("display_lcd",
                                                        reinterpret_cast<void**>(&lcd_cfg)));

    Settings display_settings("display", false);
    const std::string theme_name = display_settings.GetString("theme", "dark");
    rodakos_theme_init_from_name(theme_name.c_str());
    static PhoneUi ui(lcd_cfg->lcd_width, lcd_cfg->lcd_height);
    ui.SetThemeName(theme_name);

    // Initialize LVGL adapter with LCD and touch
    void* lcd_handle = nullptr;
    ESP_ERROR_CHECK(esp_board_manager_get_device_handle("display_lcd", &lcd_handle));
    auto* lcd_handles = static_cast<dev_display_lcd_handles_t*>(lcd_handle);

    // Keep the LVGL task stack in internal RAM. App creation can read NVS from
    // LVGL async callbacks, and ESP-IDF asserts if a flash operation runs while
    // the current task stack lives in PSRAM.
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_priority = 1;  // 低优先级，避免阻塞其他任务
    lvgl_cfg.task_stack = 16384;  // PNG/JPG decoders need more stack than the port default.
    ESP_LOGI(TAG, "LVGL task stack: internal RAM");

#if CONFIG_SOC_CPU_CORES_NUM > 1
    lvgl_cfg.task_affinity = 1;  // 绑定到 CPU1
#endif

    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = lcd_handles->io_handle,
        .panel_handle = lcd_handles->panel_handle,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(lcd_cfg->lcd_width) * kDisplayDrawBufferRows,
        .double_buffer = true,
        .trans_size = 0,
        .hres = lcd_cfg->lcd_width,
        .vres = lcd_cfg->lcd_height,
        .monochrome = false,
        .rotation = {
            .swap_xy = static_cast<bool>(lcd_cfg->swap_xy),
            .mirror_x = static_cast<bool>(lcd_cfg->mirror_x),
            .mirror_y = static_cast<bool>(lcd_cfg->mirror_y),
        },
        .rounder_cb = nullptr,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = true,
            .buff_spiram = false,
            .sw_rotate = false,
            .swap_bytes = true,  // RGB565 字节序交换
            .full_refresh = false,
            .direct_mode = false,
        },
    };
    ESP_LOGI(TAG, "Display DMA draw buffers: rows=%u buffers=2 bytes=%u",
             static_cast<unsigned>(kDisplayDrawBufferRows),
             static_cast<unsigned>(disp_cfg.buffer_size * sizeof(uint16_t) * 2));
    lv_display_t* disp = lvgl_port_add_disp(&disp_cfg);
    if (disp == nullptr) {
        ESP_LOGE(TAG, "Failed to add LVGL display");
        return false;
    }

    static rodakos::InputRouter input_router;
    if (input_router.InitTouchInput(disp) != nullptr) {
        ESP_LOGI(TAG, "Touch input registered with cached polling");
    }
    input_router.BindUi(ui);

    ESP_LOGI(TAG, "LVGL port initialized");

    // 初始化字体系统（普惠体中文 + Font Awesome 图标回退），必须在创建界面之前。
    PhoneFontsInit();

    static BacklightAdapter backlight;
    if (!backlight.Initialize()) {
        ESP_LOGE(TAG, "Backlight adapter initialization failed");
        return false;
    }

    // 立即打开背光，避免用户看到黑屏
    backlight.RestoreBrightness();
    ESP_LOGI(TAG, "Backlight initialized and turned on");

    auto boot_assets = appearance_service.WaitBootAssets();
    std::string local_theme;
    uint32_t local_primary = 0;
    if (boot_assets) {
        rodakos_theme_apply_preset_primary(boot_assets->metadata.theme_preset.c_str(),
                                          boot_assets->metadata.theme_primary);
        ui.SyncThemeName(boot_assets->metadata.theme_preset);
        if (const auto* wallpaper = boot_assets->metadata.FindResource(
                boot_assets->metadata.wallpaper_resource_id); wallpaper != nullptr) {
            ui.SetWallpaper(boot_assets->WallpaperBuffer(), wallpaper->width, wallpaper->height);
        }
    }
    if (appearance_service.GetLocalTheme(local_theme, local_primary)) {
        rodakos_theme_apply_preset_primary(local_theme.c_str(), local_primary);
        ui.SyncThemeName(local_theme);
    }
    state.boot_animation.emplace(ui);
    state.appearance_confirm_pending = boot_assets != nullptr;
    state.animation_started = state.boot_animation->Start(boot_assets);
    if (!state.animation_started && boot_assets) {
        appearance_service.RejectBootCandidate("animation_surface_unavailable");
        state.appearance_confirm_pending = false;
        ui.SetWallpaper({}, 0, 0);
        ui.SetThemeName(theme_name);
        state.animation_started = state.boot_animation->Start();
    }
    boot_assets.reset();

    state.file_service = file_service;
    state.device_cloud_config_service = &device_cloud_config_service;
    state.appearance_service = &appearance_service;
    state.ui = &ui;
    state.disp = disp;
    state.input_router = &input_router;
    state.backlight = &backlight;
    return true;
}

void RunBigSmartMainLoop(void* raw_state) {
    auto& state = *static_cast<BigSmartBootState*>(raw_state);
    auto& ota_update_service = *state.ota_update_service;
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
    auto& lan_onboarding_service = *state.lan_onboarding_service;
#endif
    auto& setup_qr_scan_service = *state.setup_qr_scan_service;

    // The only pump for the three internal work slots, in a fixed OTA -> LAN -> QR order with at
    // most one hand-over each, so a busy slot cannot starve the others.
    const auto PumpInternalWork = [&]() {
        ota_update_service.PumpInternalStackWork();
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
        lan_onboarding_service.PumpInternalStackWork();
#endif
        setup_qr_scan_service.PumpInternalStackWork();
    };
    uint32_t appearance_retry_ticks = 0;
    uint32_t main_health_ticks = 0;
    while (true) {
#ifdef RODAKOS_RELEASE_TESTS
        // Outside all service/UI/serial locks, on the permanent internal-stack task.
        rodakos::PumpReleaseTestDiagnostics();
#endif
        rodakos::PumpTaskRetirements();
        PumpInternalWork();
        if (state.animation_started && state.boot_animation->HasCompleted()) {
            state.appearance_service->RecordAnimationMs(state.boot_animation->duration_ms());
            state.appearance_service->ReleaseBootAssets();
            state.animation_started = false;
        }
        if (!state.animation_started && state.appearance_confirm_pending &&
            state.appearance_service->ConfirmBootHealthy()) {
            state.appearance_confirm_pending = false;
        }
        if (++appearance_retry_ticks >= 5) {
            appearance_retry_ticks = 0;
            if (state.unified_mqtt_service->IsConnected()) {
                state.appearance_service->OnNetworkReady();
            }
        }
        if (++main_health_ticks >= 30) {
            main_health_ticks = 0;
            const uint32_t internal_free =
                static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            const uint32_t internal_largest =
                static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            rodak::RecordCrashHealthWatermark(internal_free, internal_largest);
            ESP_LOGI(TAG, "Main health: stack_min_free=%u internal_free=%u internal_largest=%u dma_free=%u dma_largest=%u",
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                     static_cast<unsigned>(internal_free),
                     static_cast<unsigned>(internal_largest),
                     static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        }
        // Keep the 1 s tick for the work above. A hand-over notification from any slot ends each
        // wait early, so its flash and NVS steps run at once rather than at the next tick.
        const TickType_t tick_start = xTaskGetTickCount();
        const TickType_t tick_period = pdMS_TO_TICKS(1000);
        while (true) {
            const TickType_t remaining =
                rodakos::RemainingWaitTicks(tick_start, xTaskGetTickCount(), tick_period);
            if (remaining == 0) break;
            TickType_t wait_ticks = remaining;
#ifdef RODAKOS_RELEASE_TESTS
            const uint32_t diag_wait_ms = rodakos::ReleaseTestDiagnosticWaitMs();
            if (diag_wait_ms < 1000) {
                wait_ticks =
                    std::min(wait_ticks, std::max<TickType_t>(1, pdMS_TO_TICKS(diag_wait_ms)));
            }
#endif
            if (ulTaskNotifyTake(pdTRUE, wait_ticks) != 0) PumpInternalWork();
#ifdef RODAKOS_RELEASE_TESTS
            rodakos::PumpReleaseTestDiagnostics();
#endif
        }
    }
}

bool ComposeBigSmart(rodak::ProductContext& ctx) {
    auto& state = *static_cast<BigSmartBootState*>(ctx.user_state);
    rodakos::FileService* file_service = state.file_service;
    auto& device_cloud_config_service = *state.device_cloud_config_service;
    auto& appearance_service = *state.appearance_service;

    static WiFiAdapter* wifi = CreateWiFiAdapter();
    if (!wifi->Init()) {
        ESP_LOGE(TAG, "WiFi adapter initialization failed");
        // WiFi 失败不影响系统启动，继续运行
    }

    ESP_LOGI(TAG, "File service ready - SD card will mount on demand");

    static rodakos::AudioOutputService audio_output_service;
    static rodakos::AudioService audio_service(audio_output_service);
#if RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER
    static rodakos::MusicPlayerService music_player_service(audio_service, file_service);
#endif
    static rodakos::LightService light_service;
    light_service.Init();
    RODAK_EXT_BSS static rodakos::Qmi8658MotionSensor qmi8658_motion_sensor;
    static rodakos::MotionService motion_service(&qmi8658_motion_sensor);
    static rodakos::ButtonBindingService button_binding_service;
#if RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER
    static rodakos::AudioFocusService audio_focus_service(
        music_player_service, audio_output_service);
#else
    static rodakos::AudioFocusService audio_focus_service(
        audio_output_service, nullptr);
#endif
    static rodakos::AudioCodecInput audio_input;
#if RODAKOS_BIGSMART_HAS_AUDIO_RECORDER
    RODAK_EXT_BSS static rodakos::RecordingService recording_service(
        audio_input, file_service, &audio_focus_service);
#endif
#if RODAKOS_BIGSMART_HAS_STORAGE_OTA_SD_RECOVERY
    static rodakos::SdRecoveryOtaStagingBackend sd_recovery_ota_backend(file_service);
    static rodakos::OtaUpdateService ota_update_service(
        device_cloud_config_service, sd_recovery_ota_backend);
#else
    static rodakos::DirectAbOtaStagingBackend direct_ab_ota_backend;
    static rodakos::OtaUpdateService ota_update_service(
        device_cloud_config_service, direct_ab_ota_backend);
#endif
    static rodakos::BatteryMonitor battery_monitor;
    RODAK_EXT_BSS static rodakos::UnifiedMqttService unified_mqtt_service(
        device_cloud_config_service, ota_update_service, &audio_output_service,
        &battery_monitor, &light_service);
    unified_mqtt_service.SetAppearanceService(&appearance_service);
    RODAK_EXT_BSS static rodakos::RodakRealtimeVoiceTransport voice_assistant_transport(
        device_cloud_config_service);
    RODAK_EXT_BSS static rodakos::VoiceAudioFrontend voice_audio_frontend(
        audio_input, +[]() { return audio_output_service.volume(); },
        +[]() {
            return rodakos::VoiceAudioFrontend::DuckVolume{
                audio_output_service.duck_ineligible_epoch(), audio_output_service.effective_volume()};
        });
    RODAK_EXT_BSS static rodakos::VoiceAssistantService voice_assistant_service(
        audio_focus_service,
        voice_assistant_transport,
        voice_audio_frontend,
        audio_output_service);
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
    RODAK_EXT_BSS static rodakos::VoiceWakeService voice_wake_service(
        voice_assistant_service, voice_audio_frontend);
#endif
    static rodakos::VoiceStatusLightService voice_status_light_service(
        light_service, [] { return voice_assistant_service.GetStatusLightSnapshot(); });
    voice_status_light_service.Start();
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
    unified_mqtt_service.SetVoiceWakeService(&voice_wake_service);
    voice_wake_service.SetMediaPlaybackProbe([] {
        const auto status = audio_service.GetState().status;
        return status == rodakos::AudioPlaybackStatus::kLoading ||
               status == rodakos::AudioPlaybackStatus::kPlaying ||
               audio_output_service.IsOpenForOwner("audio-playback");
    });
    audio_service.SetBeforeOutputOpen([] { voice_wake_service.ReleaseInputForMedia(); });
#endif
    // 交互收尾后（已释放服务锁）只登记整条记录并启动一次性定时器，真正排队放到 esp_timer
    // 任务里，唤醒通知任务暂时占用时重试。每次排队只带一个票号：被唤醒任务丢弃或已被新记录
    // 替换的调用什么都不运行。记录自带本地准入时刻（30 s 后在占用会话前丢弃）与准入时的设备
    // 绑定，换绑后的旧记录不会拿新凭据建连。
    using AnnounceAdmission = rodakos::VoiceAnnounceAdmission<rodakos::VoiceAssistantService>;
    RODAK_EXT_BSS static AnnounceAdmission announce_admission(voice_assistant_service);
    static esp_timer_handle_t deferred_announce_timer = nullptr;
    const esp_timer_create_args_t deferred_announce_timer_args = {
        .callback = [](void*) { announce_admission.OnTimer(); },
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "announce_defer",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&deferred_announce_timer_args, &deferred_announce_timer));
    announce_admission.SetHooks({
        .now_us = [] { return esp_timer_get_time(); },
        .music_playing = [] {
#if RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER
            return music_player_service.GetState().audio.status ==
                   rodakos::AudioPlaybackStatus::kPlaying;
#else
            return audio_service.GetState().status ==
                   rodakos::AudioPlaybackStatus::kPlaying;
#endif
        },
        .binding_epoch = [&device_cloud_config_service] {
            return device_cloud_config_service.BindingEpoch();
        },
        .commit_if_binding = [&device_cloud_config_service](uint32_t epoch,
                                                            void (*commit)(void*),
                                                            void* context) {
            return device_cloud_config_service.RunIfBindingCurrent(epoch, commit, context);
        },
        // 会话建立要等网络，放到 wake_notify 任务上做，MQTT 线程只排队。
        .queue_immediate = [](uint32_t ticket) {
            return voice_audio_frontend.SubmitAnnounceWork(
                [ticket] { announce_admission.RunImmediate(ticket); });
        },
        .queue_deferred = [](uint32_t ticket) {
            return voice_audio_frontend.SubmitAnnounceWork(
                [ticket] { announce_admission.RunDeferred(ticket); });
        },
        .arm_timer = [](uint32_t delay_ms) {
            esp_timer_stop(deferred_announce_timer);
            esp_timer_start_once(deferred_announce_timer, static_cast<uint64_t>(delay_ms) * 1000);
        },
    });
    voice_assistant_service.SetDeferredAnnounceCallback([](const rodakos::VoiceAnnounceRecord& record) {
        announce_admission.OnAssistantIdle(record);
    });
    // 服务端发起播报：不打断正在进行的交互；放音乐时只有 urgent 才插播（焦点会暂停并恢复音乐）。
    unified_mqtt_service.SetVoiceAnnounceHandler(
        [](uint32_t announce_seq, bool urgent, uint32_t binding_epoch) -> std::string {
            return announce_admission.Admit(announce_seq, urgent, binding_epoch);
        });
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
    RODAK_EXT_BSS static rodakos::LanOnboardingService lan_onboarding_service(
        device_cloud_config_service);
#endif
#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
    static rodakos::SerialProvisioningService serial_provisioning_service(
        wifi, device_cloud_config_service,
        []() { unified_mqtt_service.RequestCredentialRefresh(); }
#if RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS
        ,
        [](const std::string& command) {
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
            return rodakos::HandleVoiceSerialDiagnosticCommand(
                {voice_audio_frontend, audio_output_service, voice_assistant_service,
                 voice_wake_service},
                command);
#else
            return rodakos::HandleVoiceSerialDiagnosticCommand(
                {voice_audio_frontend, audio_output_service, voice_assistant_service,
                 static_cast<rodakos::VoiceWakeService*>(nullptr)},
                command);
#endif
        }
#endif
        );
#endif
#if RODAKOS_BIGSMART_HAS_WOL
    static rodakos::WakeOnLanService wake_on_lan_service(wifi);
#endif
    // Runs with the serial channel off too: setup QR shares the marker, and a marker left by an
    // earlier firmware must still be recovered.
    if (!rodakos::SerialProvisioningService::RecoverPendingTransaction(
            device_cloud_config_service)) {
        ESP_LOGW(TAG, "Pending serial provisioning recovery did not complete");
    }
    ESP_LOGI(TAG, "Audio services ready - focus, assistant, and playback open codec on demand");
    ESP_LOGI(TAG, "Recording service ready - audio ADC opens on demand");

#if RODAKOS_BIGSMART_HAS_STORAGE_WEB_FILES
    RODAK_EXT_BSS static rodakos::WebFileSystemService web_files_service(file_service);
    ESP_LOGI(TAG, "Web file system ready - start from Settings when needed");
#endif

    static rodakos::JpegEncodeGate jpeg_encode_gate;
    RODAK_EXT_BSS static rodakos::CameraService camera_service(file_service, &jpeg_encode_gate);
    ESP_LOGI(TAG, "Camera service ready - camera opens on demand");
    static rodakos::WebRtcCameraService web_rtc_camera_service(&camera_service);
#if RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR
    struct SetupQrAudioFocusBridge final : rodakos::SetupQrAudioFocus {
        explicit SetupQrAudioFocusBridge(rodakos::AudioFocusService& focus) : focus_(focus) {}
        bool AcquireExclusiveFocus(uint32_t& token) override {
            rodakos::AudioFocusRequest request;
            request.owner = "setup_qr";
            request.gain = rodakos::AudioFocusGain::kExclusive;
            request.resume_on_release = false;
            request.release_playback_hardware = true;
            return focus_.RequestFocus(request, token);
        }
        void ReleaseFocus(uint32_t token) override { focus_.ReleaseFocus(token); }
        rodakos::AudioFocusService& focus_;
    };
    static SetupQrAudioFocusBridge setup_qr_audio_focus(audio_focus_service);
    RODAK_EXT_BSS static rodakos::SetupQrScanService setup_qr_scan_service(
        &camera_service, &setup_qr_audio_focus, wifi, device_cloud_config_service);
    // A new bootstrap URL cleared the cached credentials; restart cloud like USB provisioning.
    setup_qr_scan_service.SetServerChangedCallback([]() {
        unified_mqtt_service.RequestCredentialRefresh();
    });
#endif
    // Bind before diagnostics, PhoneServices, the UI, serial and MQTT can reach these services:
    // an unbound OTA hand-over fails rather than run flash, NVS or TLS on a PSRAM stack. The
    // main loop below pumps the work; a hand-over posted earlier waits until it starts.
    ota_update_service.SetInternalWorkTask(xTaskGetCurrentTaskHandle());
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
    lan_onboarding_service.SetInternalWorkTask(xTaskGetCurrentTaskHandle());
#endif
#if RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR
    setup_qr_scan_service.SetInternalWorkTask(xTaskGetCurrentTaskHandle());
#endif
    unified_mqtt_service.SetWebRtcCameraService(&web_rtc_camera_service);
    // While Camera streams, the largest internal block is about 1.6 KB, too small for the
    // voice WebSocket task. Voice takes priority, so a new session stops the remote stream.
    voice_assistant_service.SetBeforeTransportCallback([]() {
#if RODAKOS_BIGSMART_HAS_VOICE_DIAGNOSTICS
        // Diagnostic echo holds the speaker without focus; a real session takes it back.
        rodakos::StopWakeEchoDiagnostic(audio_output_service);
#endif
        if (!web_rtc_camera_service.IsRunning()) return;
        ESP_LOGW(TAG, "Stopping remote Camera stream for voice: internal_free=%u internal_largest=%u",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                 static_cast<unsigned>(
                     heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        unified_mqtt_service.StopWebRtcCameraStream();
        ESP_LOGI(TAG, "Remote Camera stream stopped for voice: internal_free=%u internal_largest=%u",
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                 static_cast<unsigned>(
                     heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    });
    ESP_LOGI(TAG, "WebRTC camera service ready - starts on MQTT camera.stream.start");
    static rodakos::DisplayService display_service(state.disp, &jpeg_encode_gate);
    if (lvgl_port_lock(1000)) {
        if (!display_service.Attach()) {
            ESP_LOGW(TAG, "Display capture listener unavailable");
        }
        lvgl_port_unlock();
    }
    RODAK_EXT_BSS static rodakos::WebRtcDisplayService web_rtc_display_service(&display_service);
    unified_mqtt_service.SetWebRtcDisplayService(&web_rtc_display_service);
    appearance_service.SetBusyGate([]() {
        return rodakos::AppearanceBusyGate(ota_update_service, voice_assistant_service,
                                           web_rtc_display_service, web_rtc_camera_service);
    });
#if RODAKOS_BIGSMART_HAS_MESSAGES
    // 消息中心同步只要很小的 TLS 连接，但同样让出内部 SRAM 和 DMA 给语音、视频流和 OTA。
    RODAK_EXT_BSS static rodakos::InboxService inbox_service(device_cloud_config_service);
    inbox_service.SetBusyGate([&appearance_service]() {
        return rodakos::InboxBusyGate(ota_update_service, voice_assistant_service,
                                      web_rtc_display_service, web_rtc_camera_service,
                                      appearance_service);
    });
    // devices/<key>/inbox/changed (AIoT contract section 7.6) and each successful connect only
    // wake the inbox task, so they run on the MQTT worker without network or storage work.
    if (!unified_mqtt_service.RegisterTopicRoute({
            .topic = &rodakos::DeviceCloudConfig::mqtt_topic_inbox_changed,
            .device_suffix = "/inbox/changed",
            .handle = [](void*, const std::string& payload) { inbox_service.OnChangedSignal(payload); },
        })) {
        ESP_LOGE(TAG, "Inbox changed MQTT route was not registered");
    }
    if (!unified_mqtt_service.RegisterConnectedHook({
            .handle = [](void*) { inbox_service.RequestSync(); },
        })) {
        ESP_LOGE(TAG, "Inbox MQTT connect hook was not registered");
    }
#endif
    wifi->SetTrialRequiresCloudCheck([&device_cloud_config_service]() {
        return device_cloud_config_service.WiFiTrialRequiresCloudConfirmation();
    });
    if (!unified_mqtt_service.SetWiFiTrialObserver(wifi)) {
        ESP_LOGE(TAG, "WiFi trial MQTT observer was not registered");
        return false;
    }
    ESP_LOGI(TAG, "WebRTC display service ready - starts on MQTT display.stream.start");

#ifdef RODAKOS_RELEASE_TESTS
    rodakos::InstallReleaseTestDiagnostics({
        .ota = ota_update_service,
        .camera = camera_service,
        .webrtc_camera = web_rtc_camera_service,
        .webrtc_display = web_rtc_display_service,
#if RODAKOS_BIGSMART_HAS_AUDIO_RECORDER
        .recording = &recording_service,
#else
        .recording = nullptr,
#endif
        .audio = audio_service,
        .audio_focus = audio_focus_service,
        .voice_assistant = voice_assistant_service,
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
        .voice_wake = &voice_wake_service,
#else
        .voice_wake = nullptr,
#endif
        .mqtt = unified_mqtt_service,
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
        .lan_onboarding = &lan_onboarding_service,
#else
        .lan_onboarding = nullptr,
#endif
#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
        .serial_provisioning = &serial_provisioning_service,
#else
        .serial_provisioning = nullptr,
#endif
        .display_service = &display_service,
        .ui = state.ui,
        .lvgl_display = state.disp,
        .wake_main_loop = [](void* task) {
            if (task != nullptr) {
                xTaskNotifyGive(static_cast<TaskHandle_t>(task));
            }
        },
        .wake_main_loop_context = xTaskGetCurrentTaskHandle(),
    });
#endif

    static PhoneServices services;
    services.SetAppearance(&appearance_service);
    services.SetBacklight(state.backlight);
    services.SetWiFi(wifi);
    services.SetBattery(&battery_monitor);
    services.SetFileService(file_service);
    services.SetAudio(&audio_service);
    services.SetAudioOutput(&audio_output_service);
#if RODAKOS_BIGSMART_HAS_AUDIO_MUSIC_PLAYER
    services.SetMusicPlayer(&music_player_service);
#endif
#if RODAKOS_BIGSMART_HAS_AUDIO_RECORDER
    services.SetRecording(&recording_service);
#endif
    services.SetLights(&light_service);
    services.SetMotion(&motion_service);
    services.SetButtons(&button_binding_service);
    services.SetAudioFocus(&audio_focus_service);
    static rodakos::CloudBindingCoordinator cloud_binding_coordinator;
    cloud_binding_coordinator.SetHooks({
#if RODAKOS_BIGSMART_HAS_MESSAGES
        .on_inbox_unbound = []() { inbox_service.OnBindingChanged(false); },
        .on_inbox_bound = []() { inbox_service.OnBindingChanged(true); },
#endif
        .on_appearance_forget = [&appearance_service]() { appearance_service.ForgetPublisher(); },
        .on_stop_camera_stream = []() { unified_mqtt_service.StopWebRtcCameraStream(); },
        .on_stop_display_stream = []() { unified_mqtt_service.StopWebRtcDisplayStream(); },
        .on_stop_voice = []() { voice_assistant_service.StopInteraction(); },
        .on_stop_mqtt = []() { unified_mqtt_service.Stop(); },
        .on_mqtt_reconnect = []() { unified_mqtt_service.ReconnectAfterCredentialChange(); },
    });
    services.SetDeviceCloud(&device_cloud_config_service);
    services.SetCloudBindingCoordinator(&cloud_binding_coordinator);
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
    // 首次接入只固定了服务器证书；凭据由现有的 status → token 流程取得，再通知 MQTT 重连
    lan_onboarding_service.SetCompletedCallback([]() {
        unified_mqtt_service.RequestCredentialRefresh();
    });
    services.SetLanOnboarding(&lan_onboarding_service);
#endif
    services.SetVoiceAssistant(&voice_assistant_service);
    services.SetVoiceTurnProgress(&voice_assistant_service);
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
    services.SetVoiceWake(&voice_wake_service);
#endif
    services.SetVoiceStatusLight(&voice_status_light_service);
#if RODAKOS_BIGSMART_HAS_WOL
    services.SetWakeOnLan(&wake_on_lan_service);
#endif
#if RODAKOS_BIGSMART_HAS_STORAGE_WEB_FILES
    services.SetWebFiles(&web_files_service);
#endif
    services.SetCamera(&camera_service);
#if RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR
    services.SetSetupQrScan(&setup_qr_scan_service);
#endif
#if RODAKOS_BIGSMART_HAS_MESSAGES
    services.SetInbox(&inbox_service);
    services.SetInboxSummary(&inbox_service);
#endif
    // Lock-free: the Shell and Messages read it on LVGL timers, and the WebRTC display Start
    // holds its own mutex while it waits for the LVGL lock.
    services.SetScreenShareProbe([]() { return display_service.IsCapturePublishing(); });
    services.SetRemoteControlProbe(
        [input_router = state.input_router]() { return input_router->IsRemoteControlEnabled(); });

    RODAK_EXT_BSS static PhoneSystem system(*state.ui, services, RegisterRodakBuiltInApps);

    state.button_binding_service = &button_binding_service;
    state.ota_update_service = &ota_update_service;
    state.unified_mqtt_service = &unified_mqtt_service;
#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
    state.voice_wake_service = &voice_wake_service;
#endif
#if RODAKOS_BIGSMART_HAS_LAN_ONBOARDING
    state.lan_onboarding_service = &lan_onboarding_service;
#endif
#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
    state.serial_provisioning_service = &serial_provisioning_service;
#endif
#if RODAKOS_BIGSMART_HAS_CAMERA_SETUP_QR
    state.setup_qr_scan_service = &setup_qr_scan_service;
#endif
    state.display_service = &display_service;
#if RODAKOS_BIGSMART_HAS_MESSAGES
    state.inbox_service = &inbox_service;
#endif
    state.system = &system;

    ctx.wifi_adapter = wifi;
#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
    ctx.serial_provisioning_ctx = &serial_provisioning_service;
    ctx.start_serial_provisioning = [](void* svc) {
        return static_cast<rodakos::SerialProvisioningService*>(svc)->Start();
    };
#endif
    ctx.mqtt_ctx = &unified_mqtt_service;
    ctx.start_mqtt = [](void* svc) {
        return static_cast<rodakos::UnifiedMqttService*>(svc)->Start();
    };
    ctx.ota_ctx = &ota_update_service;
    ctx.confirm_running_image = [](void* svc) {
        return static_cast<rodakos::OtaUpdateService*>(svc)->ConfirmRunningImage();
    };
    ctx.main_loop_ctx = &state;
    ctx.run_main_loop = RunBigSmartMainLoop;
    return true;
}

bool StartBigSmart(rodak::ProductContext& ctx) {
    auto& state = *static_cast<BigSmartBootState*>(ctx.user_state);

    // Runs on the LVGL task before the first frame of a display share is captured.
    state.display_service->SetBeforeFirstFrameHook(
        [](void* target) { static_cast<PhoneSystem*>(target)->HidePrivateContentNow(); },
        state.system);
    if (!state.system->Start()) {
        ESP_LOGE(TAG, "PhoneSystem start failed");
        state.boot_animation->Stop();
        return false;
    }
#if RODAKOS_BIGSMART_HAS_SERIAL_PROVISIONING
    state.serial_provisioning_service->SetAppLaunchCallback(
        [system = state.system](const std::string& requested_id) {
            return system->navigation().RequestLaunch(requested_id, CompleteSerialLaunch);
        });
#endif

    state.input_router->AttachNavigation(&state.system->navigation());
    state.input_router->SetRemoteIndicatorCallback(
        [](void* target, bool visible) {
            static_cast<PhoneSystem*>(target)->SetRemoteControlIndicatorVisible(visible);
        },
        state.system);
    state.unified_mqtt_service->SetWebRtcDisplayControlCallback(
        [input_router = state.input_router](const rodakos::StreamLeasePtr& lease,
                                            const std::string& payload,
                                            rodakos::UnifiedMqttService::DisplayControlReply reply) {
            input_router->HandleRemoteControlPayload(lease, payload, std::move(reply));
        });

    state.boot_animation->Finish();
    state.button_binding_service->Init(state.system->navigation(), *state.ui);
    return true;
}

bool PostTransportBigSmart(rodak::ProductContext& ctx) {
    auto& state = *static_cast<BigSmartBootState*>(ctx.user_state);
    static_cast<void>(state);
#if RODAKOS_BIGSMART_HAS_MESSAGES
    if (!state.inbox_service->Start()) {
        ESP_LOGW(TAG, "Inbox service failed to start");
    }
#endif

#if RODAKOS_BIGSMART_HAS_VOICE_LOCAL_WAKE
    WiFiConfig boot_wifi_config;
    std::string boot_ssid;
    std::string boot_password;
    const bool has_saved_wifi = boot_wifi_config.LoadCredentials(boot_ssid, boot_password);
    const bool voice_wake_started = has_saved_wifi && state.voice_wake_service->Start();
    const auto voice_wake_state = has_saved_wifi ? state.voice_wake_service->GetState()
                                                 : rodakos::VoiceWakeState{};
    if (!has_saved_wifi) {
        ESP_LOGI(TAG, "Voice wake deferred until serial WiFi provisioning completes");
    } else if (!voice_wake_started) {
        ESP_LOGW(TAG, "Voice wake service failed to start: %s",
                 voice_wake_state.message.c_str());
    } else {
        ESP_LOGI(TAG, "Voice wake service %s: %s",
                 voice_wake_state.enabled ? "enabled" : "disabled",
                 voice_wake_state.message.c_str());
    }
#endif
    return true;
}

}  // namespace

extern "C" void app_main(void) {
    static BigSmartBootState boot_state{};
    const rodak::ProductHooks kBigSmartHooks{
        .user_state = &boot_state,
        .early_gate = EarlyGateBigSmart,
        .shape_heap = ShapeBigSmartHeap,
        .display = DisplayBigSmart,
        .compose = ComposeBigSmart,
        .start = StartBigSmart,
        .post_transport = PostTransportBigSmart,
    };
    (void)rodak::Run(kBigSmartHooks);
}
#endif
