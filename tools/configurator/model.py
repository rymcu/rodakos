"""Two-stage compile-time trimming model, dependency DAG resolver, and size budget estimator."""

from __future__ import annotations

import json
from pathlib import Path
import re
import sys
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import check_dependency_pins  # noqa: E402
import generate_product_compose  # noqa: E402
import rodak_paths  # noqa: E402

from . import peripherals  # noqa: E402

BIGSMART_LEGACY_BOARD_RECIPE = (
    "storage",
    "usb_msc",
    "jpeg_alloc",
    "ui",
    "audio",
    "voice",
    "camera",
    "rtc",
    "apps",
)
BIGSMART_EXPANDED_BOARD_RECIPE = (
    "storage",
    "usb_msc",
    "jpeg_alloc",
    "ui",
    "appearance",
    "motion",
    "audio",
    "voice",
    "camera",
    "rtc",
    "apps",
)

CORE_COMPONENTS: tuple[dict[str, Any], ...] = (
    {
        "id": "rodakos_core",
        "title": "rodakos_core",
        "zh_title": "系统底座核心",
        "location": "components/rodakos_core",
        "tier": "core",
        "description": "12-stage runner, WiFi, NVS settings, factory reset, BoardAdapter, time, light, battery.",
        "requires_components": ("rodakos_hal_boards", "esp_board_manager"),
        "managed_packages": ("espressif/led_strip", "espressif/button", "espressif/mdns"),
    },
    {
        "id": "rodakos_cloud",
        "title": "rodakos_cloud",
        "zh_title": "云端与 OTA 核心",
        "location": "components/rodakos_cloud",
        "tier": "core",
        "description": "UnifiedMqtt, server trust, LAN/serial provisioning, OTA + Direct A/B, UserAppActorLoop.",
        "requires_components": ("rodakos_core", "rodak_ota_state"),
        "managed_packages": ("espressif/mqtt", "espressif/cjson"),
    },
    {
        "id": "rodak_ota_state",
        "title": "rodak_ota_state",
        "zh_title": "OTA 状态与验签",
        "location": "components/rodak_ota_state",
        "tier": "hal",
        "description": "Isolated OTA journal, RSA-2048 & SHA-256 manifest verification (shared with recovery/).",
        "requires_components": (),
        "managed_packages": (),
    },
    {
        "id": "rodakos_hal_boards",
        "title": "rodakos_hal_boards",
        "zh_title": "板级硬件定义 + Board Manager",
        "location": "components/rodakos_hal_boards",
        "tier": "hal",
        "description": "Board JSON/YAML definitions, Espressif Board Manager, generated peripheral & device tables.",
        "requires_components": (),
        "managed_packages": ("espressif/esp_lcd_touch_gt911",),
    },
)

STAGE_A_CATALOG: tuple[dict[str, Any], ...] = (
    {
        "id": "iot_kit",
        "title": "IoT Sensor & Actuator Kit",
        "zh_title": "传感与执行器套件 (iot_kit)",
        "category": "iot",
        "modules": ("rodakos_iot_kit",),
        "requires_features": (),
        "core_edges": ("rodakos_cloud", "rodakos_core"),
        "managed_packages": (),
        "cloud_leaves": (),
        "chip_only": None,
        "est_flash_bytes": 42_000,
        "est_sram_bytes": 1_200,
        "summary": "SensorHub (AHT20/SHT3x), zero-heap ActuatorHub (Relay), SSD1306 OLED, HeadlessStatusLed.",
    },
    {
        "id": "storage",
        "title": "SD Storage & Web File System",
        "zh_title": "SD 存储与文件系统 (storage)",
        "category": "storage",
        "modules": ("rodakos_storage",),
        "requires_features": (),
        "core_edges": ("rodakos_cloud", "rodakos_core"),
        "managed_packages": (),
        "cloud_leaves": (),
        "chip_only": None,
        "est_flash_bytes": 125_000,
        "est_sram_bytes": 2_400,
        "summary": "FileService, path-scoped write leases, SD-staged OTA backend, WebFileSystemService.",
    },
    {
        "id": "usb_msc",
        "title": "USB Mass Storage Gate",
        "zh_title": "早期启动 U 盘模式 (usb_msc)",
        "category": "storage",
        "modules": ("rodakos_usb_msc",),
        "requires_features": ("storage",),
        "core_edges": ("rodakos_core",),
        "managed_packages": ("espressif/esp_tinyusb", "espressif/tinyusb"),
        "cloud_leaves": (),
        "chip_only": "esp32s3",
        "est_flash_bytes": 96_000,
        "est_sram_bytes": 1_600,
        "summary": "One-shot early-boot TinyUSB mass-storage mode exporting SD card before services start.",
    },
    {
        "id": "jpeg_alloc",
        "title": "Shared JPEG Allocator Shim",
        "zh_title": "JPEG 编码器内存底座 (jpeg_alloc)",
        "category": "media",
        "modules": ("rodakos_jpeg_alloc",),
        "requires_features": (),
        "core_edges": ("rodakos_core",),
        "managed_packages": ("espressif/esp_new_jpeg",),
        "cloud_leaves": (),
        "chip_only": "esp32s3",
        "est_flash_bytes": 68_000,
        "est_sram_bytes": 512,
        "summary": "Linker --wrap=jpeg_calloc* shim and JpegEncodeGate shared by screen & camera JPEG encoders.",
    },
    {
        "id": "ui",
        "title": "LVGL 9.3 UI Foundation",
        "zh_title": "LVGL 图形界面底座 (ui)",
        "category": "ui",
        "modules": ("rodakos_ui", "rodakos_fonts"),
        "requires_features": (),
        "core_edges": ("rodakos_cloud", "rodakos_core"),
        "managed_packages": ("lvgl/lvgl", "espressif/esp_lvgl_port"),
        "cloud_leaves": (),
        "chip_only": None,
        "chips_allowed": None,
        "est_flash_bytes": 1_694_679,
        "est_sram_bytes": 14_000,
        "summary": "Cross-chip PhoneUi / CompactDisplaySession, LVGL 9.3, theme/layout widgets, font & icon engine.",
    },
    {
        "id": "appearance",
        "title": "Signed Appearance Packages",
        "zh_title": "签名主题与外观包 (appearance)",
        "category": "ui",
        "modules": ("rodak_appearance",),
        "requires_features": ("ui",),
        "core_edges": ("rodakos_cloud",),
        "managed_packages": (),
        "cloud_leaves": ("appearance shadow/OTA JSON",),
        "chip_only": None,
        "chips_allowed": ("esp32", "esp32s3"),
        "est_flash_bytes": 46_000,
        "est_sram_bytes": 800,
        "summary": "BootAnimation, theme presets, publisher pinning, and signed RAP1 SD appearance trials (PSRAM targets).",
    },
    {
        "id": "motion",
        "title": "QMI8658 6-Axis Motion IMU",
        "zh_title": "六轴姿态传感服务 (motion)",
        "category": "ui",
        "modules": (),
        "requires_features": ("ui",),
        "core_edges": ("rodakos_core",),
        "managed_packages": (),
        "cloud_leaves": (),
        "chip_only": None,
        "chips_allowed": None,
        "est_flash_bytes": 24_000,
        "est_sram_bytes": 640,
        "summary": "Compiles QMI8658 background I2C sampling adapter and MotionService inside rodakos_ui.",
    },
    {
        "id": "audio",
        "title": "Audio Codec & Media Playback",
        "zh_title": "音频编解码与录放音 (audio)",
        "category": "media",
        "modules": ("rodakos_audio",),
        "requires_features": (),
        "core_edges": ("rodakos_cloud", "rodakos_core"),
        "managed_packages": ("espressif/esp_codec_dev",),
        "cloud_leaves": (),
        "chip_only": "esp32s3",
        "est_flash_bytes": 195_000,
        "est_sram_bytes": 3_200,
        "summary": "ES8311/ES7210 I2S codec adapters, AudioFocus, MusicPlayer (WAV/MP3), Recorder, volume shadow.",
    },
    {
        "id": "voice",
        "title": "Wake Word & Realtime Voice AI",
        "zh_title": "本地唤醒与实时语音助手 (voice)",
        "category": "media",
        "modules": ("rodakos_voice",),
        "requires_features": ("audio",),
        "core_edges": ("rodakos_cloud", "rodakos_core"),
        "managed_packages": (
            "espressif/esp-sr",
            "78/esp-opus",
            "78/esp-opus-encoder",
            "espressif/esp_websocket_client",
        ),
        "cloud_leaves": ("voice_assistant_transport.cc", "realtime_voice_only.cc"),
        "chip_only": "esp32s3",
        "est_flash_bytes": 3_350_000,
        "est_sram_bytes": 18_500,
        "summary": "MultiNet5 embedded wake model (srmodels.bin), AEC/AGC, Opus WSS realtime voice & barge-in.",
    },
    {
        "id": "camera",
        "title": "DVP Camera & QR Onboarding",
        "zh_title": "摄像头与扫码配网 (camera)",
        "category": "media",
        "modules": ("rodakos_camera", "quirc"),
        "requires_features": ("jpeg_alloc",),
        "core_edges": ("rodakos_cloud", "rodakos_core"),
        "managed_packages": (
            "espressif/esp_video",
            "espressif/esp_sccb_intf",
            "espressif/usb_host_uvc",
            "espressif/usb",
        ),
        "cloud_leaves": (),
        "chip_only": "esp32s3",
        "est_flash_bytes": 310_000,
        "est_sram_bytes": 4_200,
        "summary": "GC0308 DVP camera stream, JPEG capture, QR setup scanner & calibration (decoupled from audio).",
    },
    {
        "id": "rtc",
        "title": "WebRTC Camera & Screen Peers",
        "zh_title": "WebRTC 实时音视频图传 (rtc)",
        "category": "media",
        "modules": ("rodakos_rtc", "esp_peer"),
        "requires_features": (),
        "core_edges": ("rodakos_cloud",),
        "managed_packages": ("espressif/esp_libsrtp",),
        "cloud_leaves": ("mqtt_stream_peer_commands.cc",),
        "chip_only": "esp32s3",
        "est_flash_bytes": 460_000,
        "est_sram_bytes": 6_400,
        "summary": "WebRTC camera peer (with camera) and remote screen-share/control peer (with ui + jpeg_alloc).",
    },
    {
        "id": "apps",
        "title": "Phone OS Shell & Built-in Apps",
        "zh_title": "手机桌面 Shell 与内置应用集 (apps)",
        "category": "apps",
        "modules": ("rodakos_apps",),
        "requires_features": ("ui",),
        "core_edges": ("rodakos_cloud",),
        "managed_packages": (),
        "cloud_leaves": ("inbox_service.cc", "wake_on_lan_service.cc"),
        "chip_only": None,
        "chips_allowed": None,
        "est_flash_bytes": 240_000,
        "est_sram_bytes": 5_600,
        "summary": "PhoneShell (Lock Screen, Control Center), InputRouter, SoftKeyboard, and 16 independently trimmable PhoneApps.",
    },
    {
        "id": "miniapp",
        "title": "Signed WAMR MiniApp Sandbox",
        "zh_title": "签名 WAMR 小程序沙箱 (miniapp)",
        "category": "apps",
        "modules": ("rodakos_miniapp",),
        "requires_features": ("ui", "apps"),
        "core_edges": ("rodakos_core", "rodak_ota_state"),
        "managed_packages": (),
        "cloud_leaves": (),
        "chip_only": None,
        "chips_allowed": ("esp32", "esp32s3"),
        "est_flash_bytes": 150_000,
        "est_sram_bytes": 2_048,
        "summary": "Opt-in pure-interpreter WAMR >= 2.4.5 sandbox with RSA-2048 .rmini verification, PSRAM quota ledger, and instruction metering.",
    },
)

STAGE_A_BY_ID: dict[str, dict[str, Any]] = {item["id"]: item for item in STAGE_A_CATALOG}

STAGE_B_CATALOG: tuple[dict[str, Any], ...] = (
    # rodakos_iot_kit
    {
        "key": "CONFIG_RODAKOS_IOT_DRIVER_AHT20",
        "title": "AHT20 Temperature/Humidity Driver (0x38)",
        "zh_title": "AHT20 温湿度驱动 (0x38)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 4_096,
        "help": "Compiles AHT20 I2C auto-probe and measurement into TempHumidityI2cSensor.",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_DRIVER_SHT3X",
        "title": "SHT3x Temperature/Humidity Driver (0x44/0x45)",
        "zh_title": "SHT3x 温湿度驱动 (0x44/0x45)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 4_096,
        "help": "Compiles SHT30/SHT31/SHT35 I2C auto-probe and measurement into TempHumidityI2cSensor.",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_DRIVER_RELAY",
        "title": "GPIO Relay Actuator Driver",
        "zh_title": "GPIO 继电器执行器驱动",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 6_144,
        "help": "Compiles GpioRelayDriver into rodakos_iot_kit. Required if capability relay_actuator=true.",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_DRIVER_SSD1306",
        "title": "SSD1306 I2C OLED Driver & Canvas",
        "zh_title": "SSD1306 OLED 屏幕与画布驱动",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 14_336,
        "help": "Compiles 1 KiB framebuffer Ssd1306OledCanvas and Ssd1306DisplaySession without LVGL.",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_ACTUATOR_HUB",
        "title": "ActuatorHub State Machine & Command Router",
        "zh_title": "ActuatorHub 执行器状态机与指令路由",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 8_192,
        "help": "Compiles ActuatorHub timed actuator channels & command routing (disable on sensor/display-only nodes).",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_STATUS_LED",
        "title": "HeadlessStatusLed Indicator Helper",
        "zh_title": "HeadlessStatusLed 状态指示灯服务",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 4_096,
        "help": "Compiles HeadlessStatusLed patterns for network, pairing, OTA, and factory reset. Required if status_led=true.",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_SENSOR_POLL_INTERVAL_MS",
        "title": "SensorHub Polling Interval (ms)",
        "zh_title": "SensorHub 默认轮询周期 (ms)",
        "type": "int",
        "default": 10000,
        "min": 500,
        "max": 3600000,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 0,
        "help": "Default periodic polling interval in milliseconds (500..3600000).",
    },
    {
        "key": "CONFIG_RODAKOS_IOT_SENSOR_MIN_NOTIFY_INTERVAL_MS",
        "title": "SensorHub Min Notify Interval (ms)",
        "zh_title": "SensorHub 最小变化通知间隔 (ms)",
        "type": "int",
        "default": 2000,
        "min": 100,
        "max": 600000,
        "owner_component": "rodakos_iot_kit",
        "owner_feature": "iot_kit",
        "flash_delta_bytes": 0,
        "help": "Rate-limit window between consecutive significant-change sensor events.",
    },
    # rodakos_storage
    {
        "key": "CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY",
        "title": "SD-Card Recovery OTA Staging Backend",
        "zh_title": "SD 卡暂存 Recovery OTA 升级后端",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_storage",
        "owner_feature": "storage",
        "flash_delta_bytes": 18_432,
        "help": "Compiles SdRecoveryOtaStagingBackend for 16 MiB Recovery layout. Disable on 4 MiB Direct A/B SD nodes.",
    },
    {
        "key": "CONFIG_RODAKOS_STORAGE_WEB_FILES",
        "title": "LAN HTTP Web File Manager Server",
        "zh_title": "局域网 HTTP 网页文件管理服务",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_storage",
        "owner_feature": "storage",
        "flash_delta_bytes": 24_576,
        "help": "Compiles WebFileSystemService, WebAccessGuard, embedded HTML page, and Settings Web Files entry.",
    },
    # rodakos_ui
    {
        "key": "CONFIG_RODAKOS_UI_CJK_FONT",
        "title": "Full CJK Bitmap Font (font_puhui_16_4)",
        "zh_title": "完整中文字库 (font_puhui_16_4, ~1.2 MiB)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_ui",
        "owner_feature": "ui",
        "flash_delta_bytes": 1_228_800,
        "help": "Disable on 4 MiB Direct A/B display products to save ~1.2 MiB Flash while keeping ASCII & icons.",
    },
    {
        "key": "CONFIG_RODAKOS_UI_LUNAR_FONT",
        "title": "Calendar Lunar 12px Font Subset",
        "zh_title": "日历农历 12px 字库子集",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_ui",
        "owner_feature": "ui",
        "flash_delta_bytes": 49_152,
        "help": "12 px PuHui subset for lunar dates in Calendar month cells.",
    },
    {
        "key": "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT",
        "title": "EDIX 36px Boot Wordmark Font",
        "zh_title": "EDIX 36px 开机标识字库",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_ui",
        "owner_feature": "ui",
        "flash_delta_bytes": 22_528,
        "help": "36 px EDIX boot animation wordmark font (falls back to 18 px Montserrat when off).",
    },
    {
        "key": "CONFIG_RODAKOS_UI_ICON_FONT",
        "title": "20px RodakOS Vector Icon Font",
        "zh_title": "20px 系统图标字库 (rodakos_icons_20_4)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_ui",
        "owner_feature": "ui",
        "flash_delta_bytes": 5_632,
        "help": "Links 20 px icon glyph subset (falls back cleanly to Montserrat 14 on ASCII-only compact screens).",
    },
    {
        "key": "CONFIG_RODAKOS_UI_LARGE_ICON_FONT",
        "title": "30px RodakOS Large Icon Font",
        "zh_title": "30px 大号桌面图标字库 (rodakos_icons_30_4)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_ui",
        "owner_feature": "ui",
        "flash_delta_bytes": 3_891,
        "help": "Links 30 px large icon glyph subset (falls back to 20 px icon font when disabled).",
    },
    # rodakos_audio
    {
        "key": "CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER",
        "title": "WAV/MP3 File Playback & Music Library",
        "zh_title": "WAV/MP3 音乐播放引擎与 minimp3 解码",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_audio",
        "owner_feature": "audio",
        "flash_delta_bytes": 65_536,
        "help": "Compiles AudioService, MusicPlayerService, and vendored minimp3 (disabling trims MP3/WAV playback and Music app).",
    },
    {
        "key": "CONFIG_RODAKOS_AUDIO_RECORDER",
        "title": "Microphone WAV Recording Service",
        "zh_title": "麦克风 WAV 录音服务",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_audio",
        "owner_feature": "audio",
        "flash_delta_bytes": 14_336,
        "help": "Compiles RecordingService into rodakos_audio (also gates Recorder app).",
    },
    # rodakos_camera
    {
        "key": "CONFIG_RODAKOS_CAMERA_SETUP_QR",
        "title": "Setup QR Code Provisioning Scanner",
        "zh_title": "相机二维码扫描配网服务 (SETUP_QR)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_camera",
        "owner_feature": "camera",
        "flash_delta_bytes": 20_480,
        "help": "Compiles SetupQrDecoder, provisioning store, and SetupQrScanService (required if CAMERA_CALIBRATION=y).",
    },
    {
        "key": "CONFIG_RODAKOS_CAMERA_CALIBRATION",
        "title": "Camera Optical Calibration & Printable Chart",
        "zh_title": "相机光学标定服务与标定板页 (CALIBRATION)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_camera",
        "owner_feature": "camera",
        "flash_delta_bytes": 22_528,
        "help": "Compiles CameraCalibrationService and embedded /calibration-chart HTML (requires CONFIG_RODAKOS_CAMERA_SETUP_QR=y).",
    },
    # rodakos_core
    {
        "key": "CONFIG_RODAKOS_BATTERY_ADC",
        "title": "Board Battery Voltage & Charge ADC Reader",
        "zh_title": "电池分压与充电检测 ADC 驱动",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_core",
        "owner_feature": None,
        "requires_board_adc": True,
        "flash_delta_bytes": 8_192,
        "help": "Visible only when the board declares Board Manager ADC support. Required for battery=true.",
    },
    # rodakos_cloud
    {
        "key": "CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING",
        "title": "LAN First-Time Onboarding (mDNS + SRP6a)",
        "zh_title": "局域网首次免线配网 (mDNS + SRP6a)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_cloud",
        "owner_feature": None,
        "flash_delta_bytes": 38_912,
        "help": "Compiles LanOnboardingService. Disable only if device is provisioned strictly via USB or QR.",
    },
    {
        "key": "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING",
        "title": "USB/UART Serial Provisioning & Console",
        "zh_title": "串口配网与诊断控制台服务",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_cloud",
        "owner_feature": None,
        "flash_delta_bytes": 32_768,
        "help": "Compiles SerialProvisioningService (8 KiB internal task stack) and serial console commands.",
    },
    # rodakos_voice
    {
        "key": "CONFIG_RODAKOS_VOICE_LOCAL_WAKE",
        "title": "Embed Local MultiNet Wake-Word Model (~2.1 MiB)",
        "zh_title": "嵌入本地唤醒词模型 (srmodels.bin, ~2.1 MiB)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_voice",
        "owner_feature": "voice",
        "flash_delta_bytes": 2_203_819,
        "help": "Packs MultiNet5 srmodels.bin (~2.1 MiB) and VoiceWakeService. Disable for push-to-talk cloud voice.",
    },
    {
        "key": "CONFIG_RODAKOS_VOICE_DIAGNOSTICS",
        "title": "USB Serial Voice, Wake-Eval & AEC Diagnostics",
        "zh_title": "USB 串口语音/AEC 采集与唤醒评测诊断",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_voice",
        "owner_feature": "voice",
        "flash_delta_bytes": 28_672,
        "help": "Compiles USB serial voice diagnostic commands, AEC capture, and synthetic wake evaluation.",
    },
    {
        "key": "CONFIG_RODAKOS_VOICE_DUAL_MIC_DUCK",
        "title": "Dual-Mic Spatial Playback Ducking",
        "zh_title": "播报期双麦空间残差压低 (DUAL_MIC_DUCK)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_voice",
        "owner_feature": "voice",
        "flash_delta_bytes": 6_144,
        "help": "Compiles VoiceDualMicSidechannel for four-slot TDM high-volume far-field double-talk ducking.",
    },
    {
        "key": "CONFIG_RODAKOS_WAKE_AEC",
        "title": "Wake-Time Speaker Echo Cancellation (AEC)",
        "zh_title": "本地唤醒回声消除 (WAKE_AEC)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_voice",
        "owner_feature": "voice",
        "flash_delta_bytes": 2_048,
        "help": "Runs ESP-SR AEC against speaker loopback before MultiNet wake detection.",
    },
    {
        "key": "CONFIG_RODAKOS_WAKE_AGC",
        "title": "Wake-Time Automatic Gain Control (AGC)",
        "zh_title": "本地唤醒自动增益 (WAKE_AGC)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_voice",
        "owner_feature": "voice",
        "flash_delta_bytes": 1_536,
        "help": "Runs WebRTC AGC in front of MultiNet for distant speech.",
    },
    {
        "key": "CONFIG_RODAKOS_WAKE_CHIME",
        "title": "Local Wake Confirmation Chime",
        "zh_title": "唤醒成功本地提示音 (WAKE_CHIME)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_voice",
        "owner_feature": "voice",
        "flash_delta_bytes": 4_096,
        "help": "Plays immediate local confirmation chime upon wake match.",
    },
    # rodakos_apps
    {
        "key": "CONFIG_RODAKOS_APP_CALENDAR",
        "title": "Calendar App",
        "zh_title": "日历应用 (Calendar)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 16_384,
        "help": "Compiles and registers built-in Calendar app (Home and Settings are always registered).",
    },
    {
        "key": "CONFIG_RODAKOS_APP_CLOCK",
        "title": "Clock App",
        "zh_title": "时钟应用 (Clock)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 10_240,
        "help": "Compiles and registers built-in Clock app.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_MESSAGES",
        "title": "Messages (Inbox & Todo) App",
        "zh_title": "消息中心应用 (Messages)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 16_384,
        "help": "Compiles and registers Messages app and Home unread dot.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_SMART",
        "title": "Smart Light Control App",
        "zh_title": "智控灯光应用 (Smart)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 14_336,
        "help": "Compiles and registers Smart app (also default IO10 double-click target).",
    },
    {
        "key": "CONFIG_RODAKOS_APP_SYSTEM_INFO",
        "title": "System Info Diagnostics App",
        "zh_title": "系统信息诊断应用 (System Info)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 24_576,
        "help": "Compiles and registers System Info app (saves 24,576 B measured on BigSmart when off).",
    },
    {
        "key": "CONFIG_RODAKOS_APP_WOL",
        "title": "Wake-on-LAN App",
        "zh_title": "局域网唤醒应用 (Wake-on-LAN)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 13_312,
        "help": "Compiles Wake-on-LAN app and cloud WakeOnLanService (disabling trims wake_on_lan_*.cc from rodakos_cloud).",
    },
    {
        "key": "CONFIG_RODAKOS_APP_THEMES",
        "title": "Themes App",
        "zh_title": "主题与外观应用 (Themes)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 14_336,
        "help": "Compiles Themes app and Settings Themes entry when Stage A 'appearance' is enabled.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_GYRO",
        "title": "Gyro Level App",
        "zh_title": "水平仪应用 (Gyro)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 11_264,
        "help": "Compiles Gyro app when Stage A 'motion' is enabled.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_PHOTOS",
        "title": "Photos Gallery App",
        "zh_title": "相册应用 (Photos)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 18_432,
        "help": "Compiles Photos app when Stage A 'storage' and 'jpeg_alloc' are enabled.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_FILES",
        "title": "File Manager App",
        "zh_title": "文件管理应用 (Files)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 19_456,
        "help": "Compiles File Manager app when Stage A 'storage' and 'jpeg_alloc' are enabled.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_MUSIC",
        "title": "Music Player App",
        "zh_title": "音乐播放器应用 (Music)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 22_528,
        "help": "Compiles Music app when Stage A 'audio' + 'storage' and CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER=y.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_RECORDER",
        "title": "Voice Recorder App",
        "zh_title": "录音机应用 (Recorder)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 16_384,
        "help": "Compiles Recorder app when Stage A 'audio' + 'storage' and CONFIG_RODAKOS_AUDIO_RECORDER=y.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_ASSISTANT",
        "title": "AI Voice Assistant App",
        "zh_title": "语音助手应用 (Assistant)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 26_624,
        "help": "Compiles Assistant app when Stage A 'voice' and 'audio' are enabled.",
    },
    {
        "key": "CONFIG_RODAKOS_APP_CAMERA",
        "title": "Camera App",
        "zh_title": "相机应用 (Camera)",
        "type": "bool",
        "default": True,
        "owner_component": "rodakos_apps",
        "owner_feature": "apps",
        "flash_delta_bytes": 28_672,
        "help": "Compiles Camera app when Stage A 'camera', 'storage', and 'jpeg_alloc' are enabled (audio optional).",
    },
    # Build & hardware tuning layer
    {
        "key": "CONFIG_COMPILER_OPTIMIZATION_SIZE",
        "title": "Optimize Compiler for Size (-Os)",
        "zh_title": "编译器体积优化 (-Os)",
        "type": "bool",
        "default": False,
        "owner_component": "toolchain",
        "owner_feature": None,
        "flash_delta_bytes": -122_500,
        "help": "Recommended on 4 MiB LVGL hybrid products (e.g. env_display_node) so image fits ota_0.",
    },
    {
        "key": "CONFIG_SPIRAM",
        "title": "Enable External SPI PSRAM",
        "zh_title": "启用外部 PSRAM 扩展内存",
        "type": "bool",
        "default": False,
        "owner_component": "toolchain",
        "owner_feature": None,
        "flash_delta_bytes": 11_216,
        "help": "Enable on boards/modules fitted with PSRAM (BigSmart enables Octal 8 MiB PSRAM by default).",
    },
    {
        "key": "CONFIG_SPIRAM_MODE_OCT",
        "title": "Octal PSRAM Mode (N8R8 / N16R8 only; uncheck for N8R2 Quad)",
        "zh_title": "八线 Octal PSRAM 模式 (仅 N8R8/N16R8；N8R2 四线勿勾)",
        "type": "bool",
        "default": False,
        "owner_component": "toolchain",
        "owner_feature": None,
        "flash_delta_bytes": 0,
        "help": "Select 8-line Octal PSRAM on N8R8/N16R8. Leave unchecked on N8R2 (2 MiB 4-line Quad PSRAM -> emits CONFIG_SPIRAM_MODE_QUAD=y).",
    },
)

STAGE_B_BY_KEY: dict[str, dict[str, Any]] = {item["key"]: item for item in STAGE_B_CATALOG}

CAPABILITY_CATALOG: tuple[dict[str, Any], ...] = (
    {
        "key": "status_led",
        "title": "Headless Status RGB/LED",
        "zh_title": "状态指示灯 (status_led)",
        "required_feature": "iot_kit",
        "required_stage_b": ("CONFIG_RODAKOS_IOT_STATUS_LED",),
        "stage_b_mode": "all",
        "description": "Initializes HeadlessStatusLed in StandardProductRuntime (requires iot_kit + CONFIG_RODAKOS_IOT_STATUS_LED=y).",
    },
    {
        "key": "temp_humidity_sensor",
        "title": "I2C Temp/Humidity SensorHub",
        "zh_title": "温湿度传感器中心 (temp_humidity_sensor)",
        "required_feature": "iot_kit",
        "required_stage_b": ("CONFIG_RODAKOS_IOT_DRIVER_AHT20", "CONFIG_RODAKOS_IOT_DRIVER_SHT3X"),
        "stage_b_mode": "any",
        "description": "Requires iot_kit and at least one of AHT20 or SHT3x Stage B driver enabled.",
    },
    {
        "key": "board_buttons",
        "title": "Board GPIO Buttons",
        "zh_title": "板载按键输入 (board_buttons)",
        "required_feature": None,
        "required_stage_b": (),
        "stage_b_mode": "all",
        "description": "Routes Board Manager button events + 5 s factory reset into StandardProductRuntime.",
    },
    {
        "key": "compact_display",
        "title": "LVGL Compact Display Session",
        "zh_title": "紧凑型 LVGL 屏幕会话 (compact_display)",
        "required_feature": "ui",
        "required_stage_b": (),
        "stage_b_mode": "all",
        "description": "Enables CompactDisplaySession (LVGL without Phone desktop; omit for SSD1306 OLED).",
    },
    {
        "key": "relay_actuator",
        "title": "GPIO Relay ActuatorHub",
        "zh_title": "继电器执行器中心 (relay_actuator)",
        "required_feature": "iot_kit",
        "required_stage_b": ("CONFIG_RODAKOS_IOT_ACTUATOR_HUB", "CONFIG_RODAKOS_IOT_DRIVER_RELAY"),
        "stage_b_mode": "all",
        "description": "Requires iot_kit, CONFIG_RODAKOS_IOT_ACTUATOR_HUB=y, and CONFIG_RODAKOS_IOT_DRIVER_RELAY=y.",
    },
    {
        "key": "battery",
        "title": "Oneshot ADC Battery Monitor",
        "zh_title": "电池电压与充电检测 (battery)",
        "required_feature": None,
        "required_stage_b": ("CONFIG_RODAKOS_BATTERY_ADC",),
        "stage_b_mode": "all",
        "description": "Supported across headless-aiot / hybrid-aiot / phone-os with base or amend adc_battery_voltage.",
    },
    {
        "key": "sd_storage",
        "title": "SD Card FileService & Storage",
        "zh_title": "SD 卡存储能力 (sd_storage)",
        "required_feature": "storage",
        "required_stage_b": (),
        "stage_b_mode": "all",
        "description": "Initializes FileService SD card mounting in StandardProductRuntime (requires storage).",
    },
    {
        "key": "audio_output",
        "title": "Audio Output & Volume Shadow",
        "zh_title": "音频输出与音量控制 (audio_output)",
        "required_feature": "audio",
        "required_stage_b": (),
        "stage_b_mode": "all",
        "description": "Initializes AudioOutputService and volume cloud shadow in StandardProductRuntime.",
    },
    {
        "key": "motion_sensor",
        "title": "QMI8658 6-Axis Motion IMU",
        "zh_title": "六轴姿态传感能力 (motion_sensor)",
        "required_feature": "motion",
        "required_stage_b": (),
        "stage_b_mode": "all",
        "description": "Initializes QMI8658 MotionService in StandardProductRuntime (requires motion).",
    },
)

PHONE_APPS_SPEC: tuple[dict[str, Any], ...] = (
    {"id": "home", "title": "Home", "zh_title": "桌面", "stage_a": (), "stage_b": None, "extra_stage_b": ()},
    {"id": "settings", "title": "Settings", "zh_title": "设置", "stage_a": (), "stage_b": None, "extra_stage_b": ()},
    {
        "id": "calendar",
        "title": "Calendar",
        "zh_title": "日历",
        "stage_a": (),
        "stage_b": "CONFIG_RODAKOS_APP_CALENDAR",
        "extra_stage_b": (),
    },
    {
        "id": "clock",
        "title": "Clock",
        "zh_title": "时钟",
        "stage_a": (),
        "stage_b": "CONFIG_RODAKOS_APP_CLOCK",
        "extra_stage_b": (),
    },
    {
        "id": "messages",
        "title": "Messages",
        "zh_title": "消息",
        "stage_a": (),
        "stage_b": "CONFIG_RODAKOS_APP_MESSAGES",
        "extra_stage_b": (),
    },
    {
        "id": "smart",
        "title": "Smart",
        "zh_title": "智控",
        "stage_a": (),
        "stage_b": "CONFIG_RODAKOS_APP_SMART",
        "extra_stage_b": (),
    },
    {
        "id": "system_info",
        "title": "System",
        "zh_title": "系统信息",
        "stage_a": (),
        "stage_b": "CONFIG_RODAKOS_APP_SYSTEM_INFO",
        "extra_stage_b": (),
    },
    {
        "id": "wol",
        "title": "Wake",
        "zh_title": "远程唤醒",
        "stage_a": (),
        "stage_b": "CONFIG_RODAKOS_APP_WOL",
        "extra_stage_b": (),
    },
    {
        "id": "themes",
        "title": "Themes",
        "zh_title": "主题",
        "stage_a": ("appearance",),
        "stage_b": "CONFIG_RODAKOS_APP_THEMES",
        "extra_stage_b": (),
    },
    {
        "id": "gyro",
        "title": "Gyro",
        "zh_title": "水平仪",
        "stage_a": ("motion",),
        "stage_b": "CONFIG_RODAKOS_APP_GYRO",
        "extra_stage_b": (),
    },
    {
        "id": "photos",
        "title": "Photos",
        "zh_title": "相册",
        "stage_a": ("storage", "jpeg_alloc"),
        "stage_b": "CONFIG_RODAKOS_APP_PHOTOS",
        "extra_stage_b": (),
    },
    {
        "id": "files",
        "title": "Files",
        "zh_title": "文件",
        "stage_a": ("storage", "jpeg_alloc"),
        "stage_b": "CONFIG_RODAKOS_APP_FILES",
        "extra_stage_b": (),
    },
    {
        "id": "music",
        "title": "Music",
        "zh_title": "音乐",
        "stage_a": ("audio", "storage"),
        "stage_b": "CONFIG_RODAKOS_APP_MUSIC",
        "extra_stage_b": ("CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER",),
    },
    {
        "id": "recorder",
        "title": "Recorder",
        "zh_title": "录音机",
        "stage_a": ("audio", "storage"),
        "stage_b": "CONFIG_RODAKOS_APP_RECORDER",
        "extra_stage_b": ("CONFIG_RODAKOS_AUDIO_RECORDER",),
    },
    {
        "id": "assistant",
        "title": "Assistant",
        "zh_title": "语音助手",
        "stage_a": ("voice", "audio"),
        "stage_b": "CONFIG_RODAKOS_APP_ASSISTANT",
        "extra_stage_b": (),
    },
    {
        "id": "camera",
        "title": "Camera",
        "zh_title": "相机",
        "stage_a": ("camera", "storage", "jpeg_alloc"),
        "stage_b": "CONFIG_RODAKOS_APP_CAMERA",
        "extra_stage_b": (),
    },
)

CHIP_BASE_FLASH_BYTES: dict[str, int] = {
    "esp32": 1_439_024,
    "esp32c3": 1_574_304,
    "esp32s3": 1_451_376,
}
CHIP_BASE_SRAM_BYTES: dict[str, int] = {
    "esp32": 130_000,
    "esp32c3": 118_000,
    "esp32s3": 135_000,
}

DIRECT_AB_PARTITIONS_BY_FLASH_MB: dict[int, str] = {
    4: "partitions_4m_ab.csv",
    8: "partitions_8m_ab.csv",
    16: "partitions_16m_ab.csv",
}
FALLBACK_SLOT_CAPACITY_BY_PARTITION: dict[str, int] = {
    "partitions_4m_ab.csv": 0x1D0000,
    "partitions_8m_ab.csv": 0x3D0000,
    "partitions_16m_ab.csv": 0x7D0000,
    "partitions_16m.csv": 0xD50000,
}

CHIP_MODULE_CAPABILITIES: dict[str, dict[str, Any]] = {
    "esp32s3": {
        "flash_mb_options": (4, 8, 16),
        "psram_modes": ("none", "quad", "octal"),
        "default_variant": "n4",
        "presets": (
            {
                "id": "n4",
                "code": "N4",
                "zh_label": "N4 (4M · 无PSRAM)",
                "flash_mb": 4,
                "psram_mode": "none",
                "note": "ESP32-S3-WROOM-1-N4：4MB Flash (双 1.81 MiB A/B 槽位)，无外部 PSRAM",
            },
            {
                "id": "n4r2",
                "code": "N4R2",
                "zh_label": "N4R2 (4M · 2M四线)",
                "flash_mb": 4,
                "psram_mode": "quad",
                "note": "ESP32-S3-WROOM-1-N4R2：4MB Flash + 2MB 四线 Quad PSRAM (GPIO33..37 保持可用)",
            },
            {
                "id": "n8",
                "code": "N8",
                "zh_label": "N8 (8M · 无PSRAM)",
                "flash_mb": 8,
                "psram_mode": "none",
                "note": "ESP32-S3-WROOM-1-N8：8MB Flash (双 3.81 MiB A/B 槽位)，无外部 PSRAM",
            },
            {
                "id": "n8r2",
                "code": "N8R2",
                "badge": "主流",
                "zh_label": "N8R2 (8M · 2M四线)",
                "flash_mb": 8,
                "psram_mode": "quad",
                "note": "主流标配 ESP32-S3-WROOM-1-N8R2：8MB Flash (双 3.81 MiB A/B 槽位) + 2MB 四线 Quad PSRAM",
            },
            {
                "id": "n8r8",
                "code": "N8R8",
                "zh_label": "N8R8 (8M · 8M八线)",
                "flash_mb": 8,
                "psram_mode": "octal",
                "note": "ESP32-S3-WROOM-1-N8R8：8MB Flash (双 3.81 MiB A/B 槽位) + 8MB 八线 Octal PSRAM (锁定 GPIO33..37)",
            },
            {
                "id": "n16r8",
                "code": "N16R8",
                "zh_label": "N16R8 (16M · 8M八线)",
                "flash_mb": 16,
                "psram_mode": "octal",
                "note": "ESP32-S3-WROOM-1-N16R8：16MB Flash (双 7.81 MiB A/B 槽位) + 8MB 八线 Octal PSRAM (锁定 GPIO33..37)",
            },
        ),
    },
    "esp32": {
        "flash_mb_options": (4, 8, 16),
        "psram_modes": ("none", "quad"),
        "default_variant": "wroom_n4",
        "presets": (
            {
                "id": "wroom_n4",
                "code": "WROOM-32 (N4)",
                "zh_label": "WROOM-32 (4M · 无PSRAM)",
                "flash_mb": 4,
                "psram_mode": "none",
                "note": "经典 ESP32-WROOM-32：4MB Flash (双 1.81 MiB A/B 槽位)，无外部 PSRAM",
            },
            {
                "id": "wroom_n8",
                "code": "WROOM-32 (N8)",
                "zh_label": "WROOM-32E (8M · 无PSRAM)",
                "flash_mb": 8,
                "psram_mode": "none",
                "note": "ESP32-WROOM-32E-N8：8MB Flash (双 3.81 MiB A/B 槽位)，无外部 PSRAM",
            },
            {
                "id": "wrover_n4r8",
                "code": "WROVER (4M+PSRAM)",
                "zh_label": "WROVER (4M · 四线PSRAM)",
                "flash_mb": 4,
                "psram_mode": "quad",
                "note": "ESP32-WROVER：4MB Flash + 四线 Quad PSRAM (占用 GPIO16/17)",
            },
            {
                "id": "wrover_n8r8",
                "code": "WROVER (8M+PSRAM)",
                "zh_label": "WROVER-E (8M · 四线PSRAM)",
                "flash_mb": 8,
                "psram_mode": "quad",
                "note": "ESP32-WROVER-E-N8R8：8MB Flash (双 3.81 MiB A/B 槽位) + 四线 Quad PSRAM (占用 GPIO16/17)",
            },
            {
                "id": "wrover_n16r8",
                "code": "WROVER (16M+PSRAM)",
                "zh_label": "WROVER-E (16M · 四线PSRAM)",
                "flash_mb": 16,
                "psram_mode": "quad",
                "note": "ESP32-WROVER-E-N16R8：16MB Flash (双 7.81 MiB A/B 槽位) + 四线 Quad PSRAM (占用 GPIO16/17)",
            },
        ),
    },
    "esp32c3": {
        "flash_mb_options": (4, 8),
        "psram_modes": ("none",),
        "default_variant": "c3_n4",
        "presets": (
            {
                "id": "c3_n4",
                "code": "MINI-1 (N4)",
                "zh_label": "MINI-1 / WROOM (4M)",
                "flash_mb": 4,
                "psram_mode": "none",
                "note": "标准 ESP32-C3 4MB Flash 模组 (双 1.81 MiB A/B 槽位，芯片不支持外部 PSRAM)",
            },
            {
                "id": "c3_n8",
                "code": "WROOM-02 (N8)",
                "zh_label": "WROOM-02-N8 (8M)",
                "flash_mb": 8,
                "psram_mode": "none",
                "note": "大容量 ESP32-C3 8MB Flash 模组 (双 3.81 MiB A/B 槽位)",
            },
        ),
    },
}


def parse_kconfig_file(path: Path) -> dict[str, Any]:
    """Parse CONFIG_X=y/n/int/str and '# CONFIG_X is not set' lines from a defaults file."""
    result: dict[str, Any] = {}
    if not path.is_file():
        return result
    not_set_re = re.compile(r"^#\s*(CONFIG_[A-Z0-9_]+)\s+is\s+not\s+set\s*$")
    assign_re = re.compile(r"^(CONFIG_[A-Z0-9_]+)=(.+)$")
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line:
            continue
        not_set = not_set_re.match(line)
        if not_set:
            result[not_set.group(1)] = False
            continue
        if line.startswith("#"):
            continue
        assigned = assign_re.match(line)
        if not assigned:
            continue
        key, raw_val = assigned.group(1), assigned.group(2).strip()
        if raw_val == "y":
            result[key] = True
        elif raw_val == "n":
            result[key] = False
        elif re.fullmatch(r"-?\d+", raw_val):
            result[key] = int(raw_val)
        elif len(raw_val) >= 2 and raw_val[0] == '"' and raw_val[-1] == '"':
            result[key] = raw_val[1:-1]
        else:
            result[key] = raw_val
    return result


def parse_partition_app_slot(partition_csv_path: Path) -> dict[str, Any]:
    """Parse the primary app slot (ota_0) size and partition summary from a partition CSV."""
    fallback_cap = FALLBACK_SLOT_CAPACITY_BY_PARTITION.get(partition_csv_path.name, 0x1D0000)
    fallback_slot = "ota_0" if partition_csv_path.name == "partitions_16m.csv" else "ota_0 / ota_1"
    if not partition_csv_path.is_file():
        return {"slot_name": fallback_slot, "slot_capacity_bytes": fallback_cap, "partitions": []}
    partitions: list[dict[str, Any]] = []
    ota_slots: list[tuple[str, int]] = []
    for raw_line in partition_csv_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 5:
            continue
        name, ptype, subtype, offset_s, size_s = parts[:5]
        try:
            offset = int(offset_s, 0)
            size = int(size_s, 0)
        except ValueError:
            continue
        partitions.append(
            {
                "name": name,
                "type": ptype,
                "subtype": subtype,
                "offset": offset,
                "size": size,
            }
        )
        if ptype == "app" and subtype.startswith("ota_"):
            ota_slots.append((subtype, size))
    if not ota_slots:
        return {"slot_name": "ota_0", "slot_capacity_bytes": 1_900_544, "partitions": partitions}
    slot_names = " / ".join(name for name, _ in ota_slots)
    return {
        "slot_name": slot_names,
        "slot_capacity_bytes": ota_slots[0][1],
        "partitions": partitions,
    }


def _board_peripherals_info(board_dir: Path) -> dict[str, bool]:
    periph_yaml = board_dir / "board_peripherals.yaml"
    devices_yaml = board_dir / "board_devices.yaml"
    periph_text = periph_yaml.read_text(encoding="utf-8") if periph_yaml.is_file() else ""
    devices_text = devices_yaml.read_text(encoding="utf-8") if devices_yaml.is_file() else ""
    has_any_adc = bool(re.search(r"^\s*type:\s*adc\b", periph_text, re.M))
    has_battery_adc = "name: adc_battery_voltage" in periph_text
    has_touch = "lcd_touch" in devices_text
    has_sdcard = "fs_sdcard" in devices_text
    return {
        "has_adc": has_any_adc,
        "has_battery_voltage_adc": has_battery_adc,
        "has_touch": has_touch,
        "has_sdcard": has_sdcard,
    }


def discover_boards(repo_root: Path = REPO_ROOT) -> list[dict[str, Any]]:
    """Return enriched board descriptors for all boards in rodakos_hal_boards."""
    boards_root = repo_root / "components" / "rodakos_hal_boards" / "boards"
    discovered = rodak_paths.discover_board_manifests(boards_root)
    items: list[dict[str, Any]] = []
    for board_name, (board_dir, raw) in sorted(discovered.items()):
        raw_features = tuple(raw.get("features", []))
        if board_name == "rymcu_bigsmart" and raw_features == BIGSMART_LEGACY_BOARD_RECIPE:
            effective_features = list(BIGSMART_EXPANDED_BOARD_RECIPE)
        else:
            effective_features = [
                f for f in generate_product_compose.CANONICAL_STAGE_A_FEATURES if f in raw_features
            ]
        partition_rel = str(raw.get("partition_file", "partitions_4m_ab.csv"))
        slot_info = parse_partition_app_slot(repo_root / partition_rel)
        periph_info = _board_peripherals_info(board_dir)
        base_hw = peripherals.inspect_base_board_hardware(board_dir, str(raw["chip"]))
        defaults_rel = [str(p) for p in raw.get("sdkconfig_defaults", [])]
        merged_defaults: dict[str, Any] = {}
        for rel in defaults_rel:
            merged_defaults.update(parse_kconfig_file(repo_root / rel))
        items.append(
            {
                "board": board_name,
                "vendor": raw.get("vendor", "rymcu"),
                "chip": str(raw["chip"]),
                "compiler": str(raw.get("compiler", "")),
                "profile": str(raw.get("profile", "headless-aiot")),
                "headless": bool(raw.get("headless", True)),
                "device_name": str(raw.get("device_name", board_name)),
                "product_key": str(raw.get("product_key", board_name)),
                "ota_mode": str(raw.get("ota_mode", "direct_ab")),
                "partition_file": partition_rel,
                "slot_name": slot_info["slot_name"],
                "slot_capacity_bytes": slot_info["slot_capacity_bytes"],
                "partitions": slot_info["partitions"],
                "sdkconfig_defaults": defaults_rel,
                "board_kconfig_defaults": merged_defaults,
                "raw_features": list(raw_features),
                "effective_features": effective_features,
                "board_dir": board_dir.relative_to(repo_root).as_posix(),
                "base_hardware": base_hw,
                "fixed_module_spec": not bool(raw.get("headless", True)),
                **periph_info,
            }
        )
    return items


def discover_managed_pins(repo_root: Path = REPO_ROOT) -> dict[str, dict[str, str]]:
    """Inspect all RodakOS component manifests and dependencies.lock for pinned versions."""
    pins: dict[str, dict[str, str]] = {}
    for manifest in rodak_paths.iter_rodakos_manifests(repo_root=repo_root):
        owner_rel = manifest.relative_to(repo_root).as_posix()
        owner_comp = manifest.parent.name
        deps = rodak_paths.parse_manifest_dependencies(manifest)
        for dep_name, version in deps.items():
            if dep_name == "idf":
                continue
            canonical = check_dependency_pins.canonical_registry_name(dep_name, version)
            pins[canonical] = {
                "name": canonical,
                "declared_as": dep_name,
                "version": version,
                "owner_component": owner_comp,
                "manifest": owner_rel,
            }
    lock_path = repo_root / "dependencies.lock"
    if lock_path.is_file():
        try:
            locked = check_dependency_pins.parse_lock_versions(lock_path)
            for canonical, version in locked.items():
                if canonical == "idf":
                    continue
                if canonical in pins:
                    pins[canonical]["locked_version"] = version
                else:
                    pins[canonical] = {
                        "name": canonical,
                        "declared_as": canonical,
                        "version": version,
                        "locked_version": version,
                        "owner_component": "transitive / board_manager",
                        "manifest": "dependencies.lock",
                    }
        except ValueError:
            pass
    return pins


def compute_base_stage_b_defaults(
    board_info: dict[str, Any],
    features: list[str],
    repo_root: Path = REPO_ROOT,
) -> dict[str, Any]:
    """Compute layers 1..3 of Stage B Kconfig values before Layer 4 user overrides."""
    resolved: dict[str, Any] = {}
    for item in STAGE_B_CATALOG:
        if item.get("requires_board_adc"):
            resolved[item["key"]] = bool(board_info.get("has_adc", False))
        else:
            resolved[item["key"]] = item["default"]

    # Layer 1 & 3: board sdkconfig_defaults + Layer 2: module sdkconfig.defaults
    defaults_files = [str(p) for p in board_info.get("sdkconfig_defaults", [])]
    ordered_layers: list[Path] = []
    if defaults_files:
        ordered_layers.append(repo_root / defaults_files[0])
    for feat in features:
        feat_meta = STAGE_A_BY_ID.get(feat)
        if not feat_meta:
            continue
        for mod in feat_meta["modules"]:
            mod_def = repo_root / "rodakos_modules" / mod / "sdkconfig.defaults"
            if mod_def.is_file():
                ordered_layers.append(mod_def)
    for extra_rel in defaults_files[1:]:
        ordered_layers.append(repo_root / extra_rel)

    for layer_path in ordered_layers:
        parsed = parse_kconfig_file(layer_path)
        for key, val in parsed.items():
            if key in STAGE_B_BY_KEY:
                resolved[key] = val
    return resolved


def discover_products(repo_root: Path = REPO_ROOT) -> list[dict[str, Any]]:
    """Discover all declarative products under products/*/product.json."""
    products_dir = repo_root / "products"
    boards_by_name = {b["board"]: b for b in discover_boards(repo_root)}
    items: list[dict[str, Any]] = []
    if not products_dir.is_dir():
        return items
    for pjson in sorted(products_dir.glob("*/product.json")):
        spec = generate_product_compose.load_and_validate_product(pjson, repo_root=repo_root)
        board_info = boards_by_name[spec["board"]]
        stage_b = compute_base_stage_b_defaults(board_info, spec["features"], repo_root=repo_root)
        periph_draft = peripherals.default_peripherals_draft(board_info["base_hardware"])
        if spec.get("amend_dir"):
            amend_cand = Path(spec["amend_dir"])
            resolved_amend = amend_cand if amend_cand.is_absolute() else (repo_root / amend_cand)
            if not resolved_amend.is_dir():
                resolved_amend = pjson.parent / amend_cand
            if resolved_amend.is_dir():
                periph_draft = peripherals.parse_existing_amend_dir(
                    resolved_amend, board_info["base_hardware"]
                )
        user_overrides: dict[str, Any] = {}
        raw_extra_lines: list[str] = []
        inferred_flash_mb = 16 if not board_info["headless"] else 4
        if spec["sdkconfig_defaults_user"]:
            cand = Path(spec["sdkconfig_defaults_user"])
            user_path = cand if cand.is_absolute() else (repo_root / cand)
            if not user_path.is_file():
                user_path = pjson.parent / cand
            if user_path.is_file():
                parsed_user = parse_kconfig_file(user_path)
                managed_spiram_extras = {
                    "CONFIG_SPIRAM_SPEED_80M": True,
                    "CONFIG_SPIRAM_USE_MALLOC": True,
                    "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL": 512,
                    "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL": 65536,
                    "CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM": True,
                }
                managed_flash_keys = {
                    "CONFIG_ESPTOOLPY_FLASHSIZE_4MB": 4,
                    "CONFIG_ESPTOOLPY_FLASHSIZE_8MB": 8,
                    "CONFIG_ESPTOOLPY_FLASHSIZE_16MB": 16,
                }
                managed_part_files = {
                    "partitions_4m_ab.csv": 4,
                    "partitions_8m_ab.csv": 8,
                    "partitions_16m_ab.csv": 16,
                }
                for key, val in parsed_user.items():
                    if key in managed_flash_keys:
                        if val is True and board_info["headless"]:
                            inferred_flash_mb = managed_flash_keys[key]
                        continue
                    if (
                        key == "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME"
                        and isinstance(val, str)
                        and val in managed_part_files
                        and board_info["headless"]
                    ):
                        inferred_flash_mb = managed_part_files[val]
                        continue
                    if key == "CONFIG_SPIRAM_MODE_QUAD" and val is True:
                        stage_b["CONFIG_SPIRAM_MODE_OCT"] = False
                        user_overrides["CONFIG_SPIRAM_MODE_OCT"] = False
                    elif key in managed_spiram_extras and managed_spiram_extras[key] == val:
                        continue
                    elif key in STAGE_B_BY_KEY:
                        stage_b[key] = val
                        user_overrides[key] = val
                    else:
                        if val is True:
                            raw_extra_lines.append(f"{key}=y")
                        elif val is False:
                            raw_extra_lines.append(f"# {key} is not set")
                        elif isinstance(val, int):
                            raw_extra_lines.append(f"{key}={val}")
                        else:
                            raw_extra_lines.append(f'{key}="{val}"')
        if not board_info["headless"]:
            inferred_psram_mode = "octal"
        elif bool(stage_b.get("CONFIG_SPIRAM", False)):
            inferred_psram_mode = (
                "octal"
                if board_info["chip"] == "esp32s3" and bool(stage_b.get("CONFIG_SPIRAM_MODE_OCT", False))
                else "quad"
            )
        else:
            inferred_psram_mode = "none"
        items.append(
            {
                **spec,
                "manifest_path": pjson.relative_to(repo_root).as_posix(),
                "stage_b": stage_b,
                "module_spec": {
                    "flash_mb": inferred_flash_mb,
                    "psram_mode": inferred_psram_mode,
                },
                "user_overrides": user_overrides,
                "extra_kconfig_lines": raw_extra_lines,
                "peripherals": periph_draft,
            }
        )
    return items


def resolve_phone_apps(features: list[str], stage_b: dict[str, Any]) -> dict[str, Any]:
    """Compute which of the 16 built-in PhoneApps compile & register under current trim."""
    apps_enabled = "apps" in features and "ui" in features
    resolved_apps: list[dict[str, Any]] = []
    active_count = 0
    for app in PHONE_APPS_SPEC:
        if not apps_enabled:
            resolved_apps.append(
                {
                    **app,
                    "active": False,
                    "reason": "Requires Stage A 'ui' + 'apps'",
                }
            )
            continue
        missing_a = [feat for feat in app["stage_a"] if feat not in features]
        if missing_a:
            resolved_apps.append(
                {
                    **app,
                    "active": False,
                    "reason": f"Trimmed by Stage A (needs {', '.join(missing_a)})",
                }
            )
            continue
        missing_extra_sb = [
            ek for ek in app.get("extra_stage_b", ()) if not bool(stage_b.get(ek, True))
        ]
        if missing_extra_sb:
            resolved_apps.append(
                {
                    **app,
                    "active": False,
                    "reason": f"Trimmed by Stage B ({', '.join(missing_extra_sb)}=n)",
                }
            )
            continue
        sb_key = app["stage_b"]
        if sb_key and not bool(stage_b.get(sb_key, True)):
            resolved_apps.append(
                {
                    **app,
                    "active": False,
                    "reason": f"Trimmed by Stage B ({sb_key}=n)",
                }
            )
            continue
        active_count += 1
        resolved_apps.append(
            {
                **app,
                "active": True,
                "reason": "Core desktop app" if not app["stage_a"] and not sb_key else "Compiled & registered",
            }
        )
    return {
        "enabled": apps_enabled,
        "active_count": active_count,
        "total_count": len(PHONE_APPS_SPEC),
        "apps": resolved_apps,
    }


def infer_profile_for_features(features: list[str]) -> str:
    """Infer canonical RodakOS runtime profile from selected Stage A features."""
    if "ui" in features and "apps" in features:
        return "phone-os"
    if "ui" in features:
        return "hybrid-aiot"
    return "headless-aiot"


def _default_capabilities_for_features(features: list[str]) -> dict[str, bool]:
    has_iot = "iot_kit" in features
    base = {key: False for key in generate_product_compose.CAPABILITY_KEYS}
    base.update(
        {
            "status_led": has_iot,
            "temp_humidity_sensor": has_iot,
            "board_buttons": True,
            "compact_display": False,
            "battery": False,
            "relay_actuator": False,
            "sd_storage": False,
            "audio_output": False,
            "motion_sensor": False,
        }
    )
    return base


def _build_dag(
    mode: str,
    target_label: str,
    board_info: dict[str, Any],
    features: list[str],
    pins: dict[str, dict[str, str]],
) -> dict[str, Any]:
    """Construct layered DAG nodes & directed edges for interactive visual rendering."""
    nodes: list[dict[str, Any]] = []
    edges: list[dict[str, Any]] = []
    chip = board_info["chip"]

    entry_id = f"entry:{target_label}"
    nodes.append(
        {
            "id": entry_id,
            "label": target_label,
            "sublabel": f"{mode.upper()} · {chip}",
            "layer": 0,
            "kind": "entry",
            "active": True,
            "locked": True,
            "reason": f"Target on board {board_info['board']} ({board_info['partition_file']})",
        }
    )

    # Layer 1: 13 Stage A feature modules
    for feat_meta in STAGE_A_CATALOG:
        fid = feat_meta["id"]
        active = fid in features
        chips_allowed = feat_meta.get("chips_allowed")
        chip_blocked = (
            (feat_meta["chip_only"] is not None and chip != feat_meta["chip_only"])
            or (chips_allowed is not None and chip not in chips_allowed)
        )
        allowed_label = feat_meta["chip_only"] or ("/".join(chips_allowed) if chips_allowed else "")
        node_id = f"feat:{fid}"
        nodes.append(
            {
                "id": node_id,
                "feature_id": fid,
                "label": fid,
                "sublabel": feat_meta["zh_title"].split(" (")[0],
                "layer": 1,
                "kind": "stage_a",
                "category": feat_meta["category"],
                "active": active,
                "blocked": chip_blocked,
                "modules": list(feat_meta["modules"]),
                "est_flash_bytes": feat_meta["est_flash_bytes"],
                "reason": (
                    f"Restricted to {allowed_label} (board is {chip})"
                    if chip_blocked
                    else ("Selected in Stage A" if active else "Trimmed before project()")
                ),
            }
        )
        edges.append(
            {
                "source": entry_id,
                "target": node_id,
                "kind": "selects",
                "active": active,
            }
        )
        for req_feat in feat_meta["requires_features"]:
            edges.append(
                {
                    "source": node_id,
                    "target": f"feat:{req_feat}",
                    "kind": "prerequisite",
                    "active": active and (req_feat in features),
                }
            )
        if fid == "rtc":
            if "camera" in features or not active:
                edges.append(
                    {
                        "source": node_id,
                        "target": "feat:camera",
                        "kind": "transport_peer",
                        "active": active and ("camera" in features),
                    }
                )
            if "ui" in features or not active:
                edges.append(
                    {
                        "source": node_id,
                        "target": "feat:ui",
                        "kind": "transport_peer",
                        "active": active and ("ui" in features),
                    }
                )
                edges.append(
                    {
                        "source": node_id,
                        "target": "feat:jpeg_alloc",
                        "kind": "transport_peer",
                        "active": active and ("ui" in features) and ("jpeg_alloc" in features),
                    }
                )

    # Layer 2: Mandatory Core & HAL Foundation
    for core_meta in CORE_COMPONENTS:
        cid = f"core:{core_meta['id']}"
        nodes.append(
            {
                "id": cid,
                "label": core_meta["id"],
                "sublabel": core_meta["zh_title"],
                "layer": 2,
                "kind": core_meta["tier"],
                "active": True,
                "locked": True,
                "reason": core_meta["description"],
            }
        )
    edges.append({"source": entry_id, "target": "core:rodakos_cloud", "kind": "core", "active": True})
    edges.append({"source": entry_id, "target": "core:rodakos_core", "kind": "core", "active": True})
    for core_meta in CORE_COMPONENTS:
        for dep_core in core_meta["requires_components"]:
            if dep_core == "esp_board_manager":
                continue
            edges.append(
                {
                    "source": f"core:{core_meta['id']}",
                    "target": f"core:{dep_core}",
                    "kind": "core_dep",
                    "active": True,
                }
            )
    for feat_meta in STAGE_A_CATALOG:
        fid = feat_meta["id"]
        active = fid in features
        for core_target in feat_meta["core_edges"]:
            edges.append(
                {
                    "source": f"feat:{fid}",
                    "target": f"core:{core_target}",
                    "kind": "requires_core",
                    "active": active,
                }
            )

    # Layer 3: Key Managed Registry Packages
    seen_pkgs: dict[str, bool] = {}
    pkg_sources: list[tuple[str, str, bool]] = []
    for core_meta in CORE_COMPONENTS:
        for pkg in core_meta["managed_packages"]:
            if pkg == "espressif/esp_lcd_touch_gt911" and not board_info.get("has_touch", False):
                pkg_active = False
            else:
                pkg_active = True
            seen_pkgs[pkg] = seen_pkgs.get(pkg, False) or pkg_active
            pkg_sources.append((f"core:{core_meta['id']}", pkg, pkg_active))
    for feat_meta in STAGE_A_CATALOG:
        fid = feat_meta["id"]
        active = fid in features
        for pkg in feat_meta["managed_packages"]:
            seen_pkgs[pkg] = seen_pkgs.get(pkg, False) or active
            pkg_sources.append((f"feat:{fid}", pkg, active))

    for pkg_name, pkg_active in seen_pkgs.items():
        pin_info = pins.get(pkg_name, {})
        ver = pin_info.get("locked_version") or pin_info.get("version") or "pinned"
        short_name = pkg_name.split("/", 1)[-1]
        nodes.append(
            {
                "id": f"pkg:{pkg_name}",
                "label": short_name,
                "sublabel": f"{pkg_name} @ {ver}",
                "version": ver,
                "layer": 3,
                "kind": "managed",
                "active": pkg_active,
                "locked": False,
                "reason": (
                    f"Pulled & pinned ({ver}) via {pin_info.get('manifest', 'idf_component.yml')}"
                    if pkg_active
                    else "Not downloaded / excluded from BUILD_COMPONENTS"
                ),
            }
        )
    for src_node, pkg_name, edge_active in pkg_sources:
        edges.append(
            {
                "source": src_node,
                "target": f"pkg:{pkg_name}",
                "kind": "managed_pin",
                "active": edge_active,
            }
        )

    return {"nodes": nodes, "edges": edges}


def resolve_module_spec(
    board_info: dict[str, Any],
    raw_module_spec: Any,
    stage_b: dict[str, Any],
    errors: list[dict[str, str]],
    repo_root: Path = REPO_ROOT,
) -> dict[str, Any]:
    """Resolve Flash capacity, partition table, and PSRAM bus mode for a board + module variant."""
    chip = str(board_info["chip"])
    if not board_info.get("headless", True):
        slot_info = parse_partition_app_slot(repo_root / str(board_info["partition_file"]))
        return {
            "fixed": True,
            "overridden": False,
            "preset_id": "bigsmart_fixed",
            "code": "16MB + 8MB Octal",
            "zh_summary": "成品整机固定规格：16 MiB Flash (Recovery) + 8 MiB 八线 Octal PSRAM",
            "flash_mb": 16,
            "psram_mode": "octal",
            "partition_file": str(board_info["partition_file"]),
            "slot_name": slot_info["slot_name"],
            "slot_capacity_bytes": slot_info["slot_capacity_bytes"],
            "partitions": slot_info["partitions"],
        }

    cap = CHIP_MODULE_CAPABILITIES.get(chip, CHIP_MODULE_CAPABILITIES["esp32s3"])
    allowed_flash: tuple[int, ...] = cap["flash_mb_options"]
    allowed_psram: tuple[str, ...] = cap["psram_modes"]

    flash_mb = 4
    if isinstance(raw_module_spec, dict) and "flash_mb" in raw_module_spec:
        try:
            cand_flash = int(raw_module_spec["flash_mb"])
        except (TypeError, ValueError):
            cand_flash = -1
        if cand_flash not in allowed_flash:
            errors.append(
                {
                    "stage": "Module Flash Spec",
                    "message": (
                        f"Flash size {raw_module_spec['flash_mb']!r} MB is not supported on {chip} "
                        f"(supported: {list(allowed_flash)} MB)"
                    ),
                }
            )
        else:
            flash_mb = cand_flash

    if isinstance(raw_module_spec, dict) and "psram_mode" in raw_module_spec:
        cand_psram = str(raw_module_spec["psram_mode"]).strip().lower()
        if cand_psram not in allowed_psram:
            errors.append(
                {
                    "stage": "Module PSRAM Spec",
                    "message": (
                        f"PSRAM mode {cand_psram!r} is not supported on {chip} "
                        f"(supported: {list(allowed_psram)})"
                    ),
                }
            )
            psram_mode = "none"
        else:
            psram_mode = cand_psram
        stage_b["CONFIG_SPIRAM"] = psram_mode != "none"
        stage_b["CONFIG_SPIRAM_MODE_OCT"] = psram_mode == "octal"
    else:
        if bool(stage_b.get("CONFIG_SPIRAM", False)) and chip in generate_product_compose.PSRAM_TARGETS:
            psram_mode = (
                "octal"
                if chip == "esp32s3" and bool(stage_b.get("CONFIG_SPIRAM_MODE_OCT", False))
                else "quad"
            )
        else:
            psram_mode = "none"

    matched_preset = next(
        (
            pr
            for pr in cap["presets"]
            if pr["flash_mb"] == flash_mb and pr["psram_mode"] == psram_mode
        ),
        None,
    )
    if matched_preset:
        preset_id = matched_preset["id"]
        code = matched_preset["code"]
        zh_summary = matched_preset["note"]
    else:
        preset_id = "custom"
        psram_short = (
            "无 PSRAM"
            if psram_mode == "none"
            else ("四线 Quad PSRAM" if psram_mode == "quad" else "八线 Octal PSRAM")
        )
        if chip == "esp32s3":
            suffix = "R2" if psram_mode == "quad" else ("R8" if psram_mode == "octal" else "")
            code = f"N{flash_mb}{suffix}"
        else:
            code = f"{flash_mb}MB + {psram_short}"
        zh_summary = f"自定义模组规格：{flash_mb} MiB Flash (Direct A/B) · {psram_short}"

    partition_file = DIRECT_AB_PARTITIONS_BY_FLASH_MB.get(flash_mb, "partitions_4m_ab.csv")
    slot_info = parse_partition_app_slot(repo_root / partition_file)
    return {
        "fixed": False,
        "overridden": (flash_mb != 4) or (psram_mode != "none"),
        "preset_id": preset_id,
        "code": code,
        "zh_summary": zh_summary,
        "flash_mb": flash_mb,
        "psram_mode": psram_mode,
        "partition_file": partition_file,
        "slot_name": slot_info["slot_name"],
        "slot_capacity_bytes": slot_info["slot_capacity_bytes"],
        "partitions": slot_info["partitions"],
    }


def render_sdkconfig_defaults_user(
    board_info: dict[str, Any],
    features: list[str],
    stage_b: dict[str, Any],
    extra_lines: list[str] | None = None,
    effective_has_adc: bool | None = None,
    module_spec: dict[str, Any] | None = None,
) -> str:
    """Render deterministic Layer 4 sdkconfig.defaults.user text for the current recipe."""
    has_adc = bool(board_info.get("has_adc", False)) if effective_has_adc is None else effective_has_adc
    effective_board = {**board_info, "has_adc": has_adc}
    base_defaults = compute_base_stage_b_defaults(effective_board, features)
    lines: list[str] = [
        "# Generated by RodakOS Visual Configurator (Stage B & product defaults).",
    ]
    if module_spec and not module_spec.get("fixed", False) and int(module_spec.get("flash_mb", 4)) != 4:
        f_mb = int(module_spec["flash_mb"])
        part_name = str(module_spec["partition_file"])
        lines.extend(
            [
                f"# Module Flash capacity & Direct A/B partition table override ({module_spec['code']}: {f_mb} MiB).",
                "# CONFIG_ESPTOOLPY_FLASHSIZE_4MB is not set",
                f"CONFIG_ESPTOOLPY_FLASHSIZE_{f_mb}MB=y",
                f'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="{part_name}"',
            ]
        )
    active_owners = {"rodakos_core", "rodakos_cloud", "toolchain"}
    for feat in features:
        feat_meta = STAGE_A_BY_ID.get(feat)
        if feat_meta:
            active_owners.update(feat_meta["modules"])

    for item in STAGE_B_CATALOG:
        key = item["key"]
        owner = item["owner_component"]
        if owner not in active_owners:
            continue
        if item.get("requires_board_adc") and not has_adc:
            continue
        if key == "CONFIG_SPIRAM" and board_info["chip"] not in generate_product_compose.PSRAM_TARGETS:
            continue
        if key == "CONFIG_SPIRAM_MODE_OCT":
            if not bool(stage_b.get("CONFIG_SPIRAM", False)) or board_info["chip"] != "esp32s3":
                continue
            want_oct = bool(stage_b.get("CONFIG_SPIRAM_MODE_OCT", False))
            base_oct = bool(base_defaults.get("CONFIG_SPIRAM_MODE_OCT", False))
            if want_oct:
                if not base_oct:
                    lines.append("CONFIG_SPIRAM_MODE_OCT=y")
            else:
                lines.append("CONFIG_SPIRAM_MODE_QUAD=y")
            continue
        if key in (
            "CONFIG_RODAKOS_WAKE_AEC",
            "CONFIG_RODAKOS_WAKE_AGC",
            "CONFIG_RODAKOS_WAKE_CHIME",
        ) and not bool(stage_b.get("CONFIG_RODAKOS_VOICE_LOCAL_WAKE", True)):
            continue
        if key == "CONFIG_RODAKOS_CAMERA_CALIBRATION" and not bool(
            stage_b.get("CONFIG_RODAKOS_CAMERA_SETUP_QR", True)
        ):
            continue
        if key not in stage_b:
            continue
        val = stage_b[key]
        base_val = base_defaults.get(key)
        if val == base_val:
            continue
        if item["type"] == "bool":
            if key == "CONFIG_SPIRAM" and not val:
                lines.append("# CONFIG_SPIRAM is not set")
            else:
                lines.append(f"{key}={'y' if val else 'n'}")
        elif item["type"] == "int":
            lines.append(f"{key}={int(val)}")

    # Ensure required SDK subsystem symbols exist when building rich Stage A features on headless defaults.
    board_kconfig = board_info.get("board_kconfig_defaults", {})
    if "rtc" in features and not board_kconfig.get("CONFIG_MBEDTLS_SSL_DTLS_SRTP"):
        lines.extend(
            [
                "# Required by esp_peer DTLS-SRTP transport when building rodakos_rtc.",
                "CONFIG_MBEDTLS_SSL_PROTO_DTLS=y",
                "CONFIG_MBEDTLS_SSL_DTLS_SRTP=y",
                "CONFIG_MBEDTLS_X509_CREATE_C=y",
            ]
        )
    if "usb_msc" in features and not board_kconfig.get("CONFIG_TINYUSB_MSC_ENABLED"):
        lines.extend(
            [
                "# Required by rodakos_usb_msc TinyUSB gate.",
                "CONFIG_TINYUSB_MSC_ENABLED=y",
                "CONFIG_TINYUSB_MSC_BUFSIZE=8192",
            ]
        )
    if "storage" in features and not board_kconfig.get("CONFIG_FATFS_LFN_HEAP"):
        lines.extend(
            [
                "# Long filename support for FileService & media paths.",
                "CONFIG_FATFS_LFN_HEAP=y",
                "CONFIG_FATFS_MAX_LFN=255",
                "CONFIG_FATFS_API_ENCODING_UTF_8=y",
            ]
        )
    if (
        "voice" in features
        and bool(stage_b.get("CONFIG_RODAKOS_VOICE_LOCAL_WAKE", True))
        and not board_kconfig.get("CONFIG_MODEL_IN_FLASH")
    ):
        lines.extend(
            [
                "# Embedded MultiNet5 wake word model packed by rodakos_voice.",
                "CONFIG_MODEL_IN_FLASH=y",
                "# CONFIG_SR_MN_CN_NONE is not set",
                "CONFIG_SR_MN_CN_MULTINET5_RECOGNITION_QUANT8=y",
                "CONFIG_SR_MN_EN_NONE=y",
            ]
        )
    if bool(stage_b.get("CONFIG_SPIRAM", False)) and not board_kconfig.get("CONFIG_SPIRAM"):
        lines.extend(
            [
                "CONFIG_SPIRAM_SPEED_80M=y",
                "CONFIG_SPIRAM_USE_MALLOC=y",
                "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512",
                "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=65536",
                "CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y",
            ]
        )

    if extra_lines:
        for extra in extra_lines:
            cleaned = extra.strip()
            if cleaned and cleaned not in lines:
                lines.append(cleaned)

    return "\n".join(lines) + "\n"


def render_starter_app_main(
    product_id: str,
    periph_eval: dict[str, Any] | None = None,
    *,
    features: list[str] | None = None,
    compact_display: bool = False,
) -> str:
    """Render minimal zero-extra-stack Tier 1 StandardProduct app_main.cc."""
    safe_name = re.sub(r"[^a-zA-Z0-9_]", "_", product_id)
    feat_set = set(features or ())
    pnorm = (periph_eval or {}).get("normalized") or {}
    disp_kind = (pnorm.get("display") or {}).get("kind", "none")
    relays = pnorm.get("relays") or []
    custom_devices = pnorm.get("custom_devices") or []

    includes = [
        '#include "rodakos_compose_generated.h"',
        '#include "standard_product_runtime.h"',
    ]
    if "apps" in feat_set and "ui" in feat_set:
        includes.insert(0, '#include "apps/built_in_apps.h"')
        includes.insert(1, '#include "phone_os/phone_app_registry.h"')
    if custom_devices:
        includes.insert(0, '#include "esp_board_manager.h"')
        includes.insert(1, '#include "gen_board_device_custom.h"')
    if disp_kind == "ssd1306_oled" and not ("apps" in feat_set and "ui" in feat_set):
        includes.insert(0, '#include "iot_kit/ssd1306_i2c_oled.h"')
        includes.insert(1, '#include "phone_os/rodakos_platform.h"')
    if relays:
        includes.insert(0, '#include "iot_kit/relay_gpio_driver.h"')

    extra_globals: list[str] = []
    for idx, rel in enumerate(relays, start=1):
        rname = re.sub(r"[^a-zA-Z0-9_]", "_", str(rel.get("name", f"relay_{idx}")))
        rpin = int(rel.get("pin", 5))
        ah = "true" if rel.get("active_high", True) else "false"
        extra_globals.append(
            f"// Pre-latched GPIO relay channel '{rname}' (register with ActuatorHub in OnSystemReady)"
        )
        extra_globals.append(f"rodakos::GpioRelayDriver g_relay_{rname}({rpin}, {ah});")
    for idx, cdev in enumerate(custom_devices, start=1):
        raw_dname = str(cdev.get("name", f"custom_dev_{idx}")).strip()
        c_ident = re.sub(r"[^a-zA-Z0-9_]", "_", raw_dname) or f"custom_dev_{idx}"
        if not c_ident[0].isalpha() and c_ident[0] != "_":
            c_ident = "_" + c_ident
        fn_suffix = "".join(seg[:1].upper() + seg[1:] for seg in c_ident.split("_") if seg)
        struct_t = f"dev_custom_{c_ident}_config_t"
        extra_globals.extend(
            [
                f"const {struct_t}* Get{fn_suffix}Config() noexcept {{",
                "    void* raw_cfg = nullptr;",
                f'    if (esp_board_manager_get_device_config("{raw_dname}", &raw_cfg) != ESP_OK) {{',
                "        return nullptr;",
                "    }",
                f"    return static_cast<const {struct_t}*>(raw_cfg);",
                "}",
            ]
        )

    if "apps" in feat_set and "ui" in feat_set:
        return "\n".join(
            [
                *includes,
                "",
                "namespace {",
                *extra_globals,
                "constexpr rodak::UserAppDescriptor kProductApp{",
                f'    .app_name = "{safe_name}",',
                "};",
                "}  // namespace",
                "",
                'extern "C" void app_main(void) {',
                "    PhoneAppRegistry registry;",
                "    RegisterRodakBuiltInApps(registry);",
                "    (void)registry.Finalize();",
                "    (void)rodak::RunStandardProduct(kProductApp, nullptr,",
                "                                    rodak::generated::ComposeStandard,",
                "                                    rodak::generated::GetProductSpec());",
                "}",
                "",
            ]
        )

    if disp_kind == "ssd1306_oled":
        oled_name = re.sub(
            r"[^a-zA-Z0-9_]",
            "_",
            str((pnorm.get("display") or {}).get("oled", {}).get("name", "oled_display")),
        )
        return "\n".join(
            [
                *includes,
                "",
                "namespace {",
                "struct ProductUiState {",
                "    uint32_t revision = 1;",
                "};",
                "",
                "RODAK_EXT_BSS ProductUiState g_ui_state{};",
                *extra_globals,
                "",
                "uint32_t ReadUiRevision(void* ctx) noexcept {",
                "    return static_cast<const ProductUiState*>(ctx)->revision;",
                "}",
                "",
                "void RenderOledScreen(void*, rodakos::Ssd1306OledCanvas& canvas) noexcept {",
                "    canvas.Clear();",
                f'    canvas.DrawText(4, 8, "{safe_name}");',
                '    canvas.DrawText(4, 26, "RodakOS Ready");',
                "}",
                "",
                "RODAK_EXT_BSS rodakos::Ssd1306DisplaySession g_oled_session(",
                f"    RODAK_SSD1306_BOARD_DEVICE({oled_name}),",
                "    &g_ui_state,",
                "    ReadUiRevision,",
                "    RenderOledScreen);",
                "",
                "constexpr rodak::UserAppDescriptor kProductApp{",
                f'    .app_name = "{safe_name}",',
                "};",
                "}  // namespace",
                "",
                'extern "C" void app_main(void) {',
                "    const rodak::StandardDisplayHooks hooks = g_oled_session.MakeStandardDisplayHooks();",
                "    (void)rodak::RunStandardProduct(kProductApp, &g_ui_state,",
                "                                    rodak::generated::ComposeStandard,",
                "                                    rodak::generated::GetProductSpec(),",
                "                                    &hooks);",
                "}",
                "",
            ]
        )

    if disp_kind == "spi_lcd" or ("ui" in feat_set and compact_display):
        return "\n".join(
            [
                *includes,
                "",
                "namespace {",
                "constexpr rodak::CompactDisplayConfig kCompactDisplayConfig{};",
                "rodak::CompactDisplaySession g_compact_display{};",
                *extra_globals,
                "",
                "bool BuildCompactScreen(void*, void* display) {",
                "    return display != nullptr;",
                "}",
                "",
                "bool InitCompactDisplayStage(void*, rodak::ProductContext&) {",
                "#if RODAK_STANDARD_HAS_COMPACT_DISPLAY",
                "    const rodak::CompactDisplayPortOps& port = rodak::EspLvglCompactDisplayPortOps();",
                "    void* display = g_compact_display.Open(port, kCompactDisplayConfig);",
                "    if (display != nullptr) {",
                "        (void)g_compact_display.Publish(port, kCompactDisplayConfig, display,",
                "                                        BuildCompactScreen, nullptr);",
                "    }",
                "#endif",
                "    return true;",
                "}",
                "",
                "const rodak::StandardDisplayHooks kDisplayHooks{",
                "    .context = &g_compact_display,",
                "    .init_display = InitCompactDisplayStage,",
                "};",
                "",
                "constexpr rodak::UserAppDescriptor kProductApp{",
                f'    .app_name = "{safe_name}",',
                "};",
                "}  // namespace",
                "",
                'extern "C" void app_main(void) {',
                "    (void)rodak::RunStandardProduct(kProductApp, nullptr,",
                "                                    rodak::generated::ComposeStandard,",
                "                                    rodak::generated::GetProductSpec(),",
                "                                    &kDisplayHooks);",
                "}",
                "",
            ]
        )

    return "\n".join(
        [
            *includes,
            "",
            "namespace {",
            *extra_globals,
            "constexpr rodak::UserAppDescriptor kProductApp{",
            f'    .app_name = "{safe_name}",',
            "};",
            "}  // namespace",
            "",
            'extern "C" void app_main(void) {',
            "    (void)rodak::RunStandardProduct(kProductApp, nullptr,",
            "                                    rodak::generated::ComposeStandard,",
            "                                    rodak::generated::GetProductSpec());",
            "}",
            "",
        ]
    )


def evaluate_recipe(draft: dict[str, Any], repo_root: Path = REPO_ROOT) -> dict[str, Any]:
    """Validate a draft configuration, resolve its dependency DAG, apps, and flash budget."""
    boards = {b["board"]: b for b in discover_boards(repo_root)}
    pins = discover_managed_pins(repo_root)

    mode = str(draft.get("mode", "product"))
    if mode not in ("product", "ephemeral", "board"):
        mode = "product"

    board_name = str(draft.get("board", "rymcu_esp32s3_devkitc_1"))
    if board_name not in boards:
        return {
            "valid": False,
            "errors": [
                {
                    "stage": "Board",
                    "message": f"Unsupported board '{board_name}'. Supported: {sorted(boards)}",
                }
            ],
            "warnings": [],
        }
    board_info = boards[board_name]
    chip = board_info["chip"]

    errors: list[dict[str, str]] = []
    warnings: list[dict[str, str]] = []

    raw_features = draft.get("features")
    if mode == "board":
        ordered_features = list(board_info["effective_features"])
    else:
        if not isinstance(raw_features, list):
            raw_features = list(board_info["effective_features"])
        unknown = [f for f in raw_features if f not in STAGE_A_BY_ID]
        for unk in unknown:
            errors.append(
                {
                    "stage": "Stage A",
                    "message": f"Unknown RodakOS Stage A feature '{unk}'",
                }
            )
        ordered_features = [
            f for f in generate_product_compose.CANONICAL_STAGE_A_FEATURES if f in raw_features
        ]
        if not ordered_features:
            errors.append(
                {
                    "stage": "Stage A",
                    "message": "At least one Stage A feature must be selected.",
                }
            )

    # Check Stage A prerequisites in canonical root CMakeLists.txt order
    for ui_child in ("appearance", "motion", "apps"):
        if ui_child in ordered_features and "ui" not in ordered_features:
            errors.append(
                {
                    "stage": "Stage A Prerequisite",
                    "message": f"RodakOS Stage A feature '{ui_child}' requires 'ui'",
                }
            )
    if "rtc" in ordered_features:
        if "ui" in ordered_features and "jpeg_alloc" not in ordered_features:
            errors.append(
                {
                    "stage": "Stage A WebRTC Peer",
                    "message": (
                        "Stage A features 'ui' and 'rtc' select the display peer, "
                        "which requires 'jpeg_alloc'"
                    ),
                }
            )
        if "camera" not in ordered_features and "ui" not in ordered_features:
            errors.append(
                {
                    "stage": "Stage A WebRTC Peer",
                    "message": (
                        "Stage A feature 'rtc' has no transport: add 'camera' for camera peer "
                        "or 'ui' + 'jpeg_alloc' for display peer"
                    ),
                }
            )
    for owner_feat, needed in (
        ("usb_msc", ("storage",)),
        ("voice", ("audio",)),
        ("camera", ("jpeg_alloc",)),
        ("miniapp", ("ui", "apps")),
    ):
        if owner_feat in ordered_features:
            missing = [req for req in needed if req not in ordered_features]
            if missing:
                joined = " and ".join(f"'{m}'" for m in missing)
                errors.append(
                    {
                        "stage": "Stage A Prerequisite",
                        "message": f"RodakOS Stage A feature '{owner_feat}' requires {joined}",
                    }
                )

    # Chip limits (matching root CMakeLists.txt V2.3 rules: cross-chip ui, PSRAM-target appearance)
    for chip_feat in ("usb_msc", "jpeg_alloc", "audio", "voice", "camera", "rtc"):
        if chip_feat not in ordered_features:
            continue
        if chip_feat == "usb_msc" and chip not in generate_product_compose.USB_OTG_TARGETS:
            errors.append(
                {
                    "stage": "Chip Hardware Gate",
                    "message": f"Stage A feature 'usb_msc' requires USB OTG; '{chip}' has none",
                }
            )
        elif chip_feat != "usb_msc" and chip not in generate_product_compose.PSRAM_TARGETS:
            errors.append(
                {
                    "stage": "Chip Hardware Gate",
                    "message": f"Stage A feature '{chip_feat}' requires PSRAM support; '{chip}' has none",
                }
            )
        elif chip != "esp32s3":
            errors.append(
                {
                    "stage": "Chip ABI / Manifest Gate",
                    "message": (
                        f"Stage A feature '{chip_feat}' is restricted to esp32s3; "
                        f"board '{board_name}' chip '{chip}' is not supported"
                    ),
                }
            )
    for psram_hw_feat in ("appearance", "miniapp"):
        if psram_hw_feat in ordered_features and chip not in generate_product_compose.PSRAM_TARGETS:
            errors.append(
                {
                    "stage": "Chip Hardware Gate",
                    "message": (
                        f"Stage A feature '{psram_hw_feat}' requires a chip that supports PSRAM; "
                        f"'{chip}' has none"
                    ),
                }
            )

    # Check if amend peripherals declare any ADC channels (including adc_battery_voltage)
    amend_adc_names: set[str] = set()
    raw_periph_in = draft.get("peripherals") if isinstance(draft.get("peripherals"), dict) else None
    if raw_periph_in and mode != "board":
        for cb in raw_periph_in.get("custom_buses") or []:
            if isinstance(cb, dict) and str(cb.get("kind", "")).lower() == "adc":
                amend_adc_names.add(str(cb.get("name", "")).strip())
        raw_extra_p = str(raw_periph_in.get("extra_peripherals_yaml") or "")
        for m_adc in re.finditer(
            r"-\s*name:\s*(\S+)[\s\S]*?type:\s*adc\b", raw_extra_p
        ):
            amend_adc_names.add(m_adc.group(1).strip())

    effective_has_adc = bool(board_info.get("has_adc", False)) or len(amend_adc_names) > 0
    effective_has_battery_adc = (
        bool(board_info.get("has_battery_voltage_adc", False))
        or ("adc_battery_voltage" in amend_adc_names)
    )

    # Stage B effective resolution
    effective_board_for_sb = {**board_info, "has_adc": effective_has_adc}
    stage_b = compute_base_stage_b_defaults(
        effective_board_for_sb, ordered_features, repo_root=repo_root
    )
    draft_stage_b = draft.get("stage_b") or {}
    if isinstance(draft_stage_b, dict):
        for key, meta in STAGE_B_BY_KEY.items():
            if key not in draft_stage_b:
                continue
            raw_val = draft_stage_b[key]
            if meta["type"] == "bool":
                stage_b[key] = bool(raw_val)
            elif meta["type"] == "int":
                try:
                    ival = int(raw_val)
                except (TypeError, ValueError):
                    errors.append(
                        {"stage": "Stage B Kconfig", "message": f"{key} must be an integer"}
                    )
                    continue
                min_v, max_v = meta.get("min", 0), meta.get("max", 10_000_000)
                if not (min_v <= ival <= max_v):
                    errors.append(
                        {
                            "stage": "Stage B Kconfig",
                            "message": f"{key}={ival} is out of range [{min_v}, {max_v}]",
                        }
                    )
                stage_b[key] = ival
    if not effective_has_adc:
        stage_b["CONFIG_RODAKOS_BATTERY_ADC"] = False
    if chip not in generate_product_compose.PSRAM_TARGETS:
        stage_b["CONFIG_SPIRAM"] = False
    if chip != "esp32s3" or not bool(stage_b.get("CONFIG_SPIRAM", False)):
        stage_b["CONFIG_SPIRAM_MODE_OCT"] = False

    module_spec = resolve_module_spec(
        board_info,
        draft.get("module_spec"),
        stage_b,
        errors,
        repo_root=repo_root,
    )
    if "voice" in ordered_features and not bool(
        stage_b.get("CONFIG_RODAKOS_VOICE_LOCAL_WAKE", True)
    ):
        # Kconfig 'depends on RODAKOS_VOICE_LOCAL_WAKE' hides WAKE_AEC/AGC/CHIME when local wake is off.
        for wake_leaf in (
            "CONFIG_RODAKOS_WAKE_AEC",
            "CONFIG_RODAKOS_WAKE_AGC",
            "CONFIG_RODAKOS_WAKE_CHIME",
        ):
            stage_b[wake_leaf] = False

    # Intra-module Stage B cross-leaf rules (rodakos_camera/CMakeLists.txt:38-42)
    if (
        "camera" in ordered_features
        and bool(stage_b.get("CONFIG_RODAKOS_CAMERA_CALIBRATION", True))
        and not bool(stage_b.get("CONFIG_RODAKOS_CAMERA_SETUP_QR", True))
    ):
        errors.append(
            {
                "stage": "Stage B Camera Gate",
                "message": (
                    "rodakos_camera: CONFIG_RODAKOS_CAMERA_CALIBRATION=y requires "
                    "CONFIG_RODAKOS_CAMERA_SETUP_QR=y"
                ),
            }
        )

    # Product metadata & Capabilities
    product_id = str(draft.get("product", "custom_aiot_node") or "").strip()
    recommended_profile = infer_profile_for_features(ordered_features)
    raw_profile = str(draft.get("profile") or "").strip()
    profile = raw_profile or recommended_profile
    device_name = str(draft.get("device_name") or f"RodakOS {product_id}").strip()
    product_key = str(draft.get("product_key") or product_id.replace("_", "-")).strip()
    raw_amend_dir = str(draft.get("amend_dir") or "").strip()
    sources = draft.get("sources") or ["main/app_main.cc"]
    raw_requires = draft.get("requires") if isinstance(draft.get("requires"), list) else []
    requires = [str(r).strip() for r in raw_requires if isinstance(r, str) and str(r).strip()]
    raw_extra_dirs = (
        draft.get("extra_component_dirs")
        if isinstance(draft.get("extra_component_dirs"), list)
        else []
    )
    extra_component_dirs = [
        str(d).strip().replace("\\", "/")
        for d in raw_extra_dirs
        if isinstance(d, str) and str(d).strip()
    ]
    extra_kconfig_lines = draft.get("extra_kconfig_lines") or []

    if mode in ("product", "ephemeral"):
        invalid_reqs = [
            r for r in requires if not generate_product_compose.COMPONENT_NAME_RE.match(r)
        ]
        if invalid_reqs:
            errors.append(
                {
                    "stage": "External Driver Requires",
                    "message": f"Invalid ESP-IDF component names in 'requires': {invalid_reqs}",
                }
            )
        if len(set(requires)) != len(requires):
            errors.append(
                {
                    "stage": "External Driver Requires",
                    "message": f"Duplicate component names in 'requires': {requires}",
                }
            )
        if "rodakos_release_diag" in requires:
            errors.append(
                {
                    "stage": "External Driver Requires",
                    "message": "'rodakos_release_diag' is test-only and cannot be listed in 'requires'",
                }
            )
        for owner_features, guarded_components in generate_product_compose.STAGE_A_GUARDED_REQUIRES:
            if not any(feat in ordered_features for feat in owner_features):
                for req_comp in requires:
                    if req_comp in guarded_components:
                        owners_text = " or ".join(f"'{f}'" for f in owner_features)
                        errors.append(
                            {
                                "stage": "Stage A Guarded Requires",
                                "message": (
                                    f"Component '{req_comp}' in 'requires' requires Stage A feature "
                                    f"{owners_text} to be enabled"
                                ),
                            }
                        )
        for cdir in extra_component_dirs:
            cpath = Path(cdir)
            if cdir.startswith("~") or cpath.is_absolute() or ".." in cpath.parts:
                errors.append(
                    {
                        "stage": "Extra Component Dirs",
                        "message": f"extra_component_dirs entry '{cdir}' must be a clean repository-relative path without '..'",
                    }
                )

    # Evaluate peripherals, GPIO pinout DRC, I2C address map, and Board Manager amend YAML
    periph_eval = peripherals.evaluate_and_render_peripherals(
        draft.get("peripherals") if isinstance(draft.get("peripherals"), dict) else None,
        board_info=board_info,
        base_hw=board_info["base_hardware"],
        features=ordered_features,
        stage_b=stage_b,
        mode=mode,
    )
    errors.extend(periph_eval["errors"])
    warnings.extend(periph_eval["warnings"])

    if periph_eval["has_amend"]:
        amend_dir = (
            f"products/{product_id}/amend"
            if mode == "product"
            else f"build/_studio_recipes/{product_id}/amend"
        )
    elif isinstance(draft.get("peripherals"), dict):
        amend_dir = ""
    else:
        amend_dir = raw_amend_dir

    if mode in ("product", "ephemeral"):
        if not generate_product_compose.PRODUCT_ID_RE.match(product_id):
            errors.append(
                {
                    "stage": "Product Manifest",
                    "message": (
                        f"Product ID '{product_id}' must match "
                        f"{generate_product_compose.PRODUCT_ID_RE.pattern} (lowercase snake_case)"
                    ),
                }
            )
        default_caps = _default_capabilities_for_features(ordered_features)
        raw_caps = draft.get("capabilities") if isinstance(draft.get("capabilities"), dict) else {}
        capabilities = {
            key: bool(raw_caps.get(key, default_caps.get(key, False)))
            for key in generate_product_compose.CAPABILITY_KEYS
        }
    elif board_info["headless"]:
        profile = "headless-aiot"
        capabilities = {key: False for key in generate_product_compose.CAPABILITY_KEYS}
        capabilities.update(
            {
                "status_led": True,
                "temp_humidity_sensor": True,
                "board_buttons": True,
            }
        )
    else:
        profile = board_info["profile"]
        capabilities = {key: False for key in generate_product_compose.CAPABILITY_KEYS}
        capabilities["battery"] = True

    # Post-project capability & Stage B consistency checks (CMakeLists.txt lines 726-900)
    for cap_meta in CAPABILITY_CATALOG:
        cap_key = cap_meta["key"]
        if not capabilities.get(cap_key, False):
            continue
        req_feat = cap_meta["required_feature"]
        if req_feat and req_feat not in ordered_features:
            errors.append(
                {
                    "stage": "Capability Gate",
                    "message": f"Capability '{cap_key}' requires Stage A feature '{req_feat}'",
                }
            )
        req_sb = cap_meta["required_stage_b"]
        if req_sb:
            if cap_meta["stage_b_mode"] == "all":
                for sb_sym in req_sb:
                    if not bool(stage_b.get(sb_sym, False)):
                        errors.append(
                            {
                                "stage": "Post-Project Stage B Gate",
                                "message": f"Capability '{cap_key}' requires resolved {sb_sym}=y",
                            }
                        )
            elif cap_meta["stage_b_mode"] == "any":
                if not any(bool(stage_b.get(sb_sym, False)) for sb_sym in req_sb):
                    joined_sb = " or ".join(req_sb)
                    errors.append(
                        {
                            "stage": "Post-Project Stage B Gate",
                            "message": f"Capability '{cap_key}' requires at least one of {joined_sb}=y",
                        }
                    )

    if capabilities.get("battery", False):
        if not effective_has_battery_adc:
            errors.append(
                {
                    "stage": "Battery Gate",
                    "message": (
                        f"Board '{board_name}' lacks oneshot ADC peripheral 'adc_battery_voltage' "
                        "required by BatteryMonitor (add an ADC bus named 'adc_battery_voltage' in amend/ or select an ADC-equipped board)"
                    ),
                }
            )

    # Resolve active & excluded components and managed packages
    active_rodakos = [c["id"] for c in CORE_COMPONENTS]
    excluded_rodakos: list[str] = []
    for feat_meta in STAGE_A_CATALOG:
        if feat_meta["id"] in ordered_features:
            for mod in feat_meta["modules"]:
                if mod not in active_rodakos:
                    active_rodakos.append(mod)
        else:
            for mod in feat_meta["modules"]:
                if mod not in excluded_rodakos and mod not in active_rodakos:
                    excluded_rodakos.append(mod)

    target_label = board_name if mode == "board" else product_id
    dag = _build_dag(mode, target_label, board_info, ordered_features, pins)
    active_managed = sorted(
        n["sublabel"].split(" @ ")[0]
        for n in dag["nodes"]
        if n["kind"] == "managed" and n["active"]
    )
    excluded_managed = sorted(
        n["sublabel"].split(" @ ")[0]
        for n in dag["nodes"]
        if n["kind"] == "managed" and not n["active"]
    )

    cloud_units = [
        {
            "unit": "inbox_model.cc + inbox_service.cc (7 KiB SRAM inbox_sync)",
            "gate_feature": "apps + CONFIG_RODAKOS_APP_MESSAGES",
            "active": "apps" in ordered_features
            and bool(stage_b.get("CONFIG_RODAKOS_APP_MESSAGES", True)),
        },
        {
            "unit": "wake_on_lan_packet.cc + wake_on_lan_service.cc",
            "gate_feature": "apps + CONFIG_RODAKOS_APP_WOL",
            "active": "apps" in ordered_features
            and bool(stage_b.get("CONFIG_RODAKOS_APP_WOL", True)),
        },
        {
            "unit": "voice_assistant_transport.cc + realtime_voice_only.cc + voice_identity JSON",
            "gate_feature": "voice",
            "active": "voice" in ordered_features,
        },
        {
            "unit": "appearance shadow & OTA JSON handlers",
            "gate_feature": "appearance",
            "active": "appearance" in ordered_features,
        },
        {
            "unit": "mqtt_stream_peer_commands.cc (RODAKOS_CLOUD_STREAM_PEERS)",
            "gate_feature": "rtc",
            "active": "rtc" in ordered_features,
        },
        {
            "unit": "lan_onboarding_service.cc + trust_setup_{protocol,transport}.cc",
            "gate_feature": "CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING",
            "active": bool(stage_b.get("CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", True)),
        },
        {
            "unit": "serial_console_transport.cc",
            "gate_feature": "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING",
            "active": bool(stage_b.get("CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING", True)),
        },
    ]

    phone_apps = resolve_phone_apps(ordered_features, stage_b)

    # Estimate Flash & Internal SRAM budget calibrated to V2.3 empirical baselines
    est_flash = CHIP_BASE_FLASH_BYTES.get(chip, 1_445_000)
    est_sram = CHIP_BASE_SRAM_BYTES.get(chip, 130_000)
    for feat in ordered_features:
        fmeta = STAGE_A_BY_ID[feat]
        est_flash += int(fmeta["est_flash_bytes"])
        est_sram += int(fmeta["est_sram_bytes"])

    # Stage B delta adjustments relative to default=y
    active_owner_set = set(active_rodakos) | {"toolchain"}
    local_wake_off = "voice" in ordered_features and not bool(
        stage_b.get("CONFIG_RODAKOS_VOICE_LOCAL_WAKE", True)
    )
    wake_subleaves = {
        "CONFIG_RODAKOS_WAKE_AEC",
        "CONFIG_RODAKOS_WAKE_AGC",
        "CONFIG_RODAKOS_WAKE_CHIME",
    }
    for item in STAGE_B_CATALOG:
        key = item["key"]
        if item["owner_component"] not in active_owner_set or item["type"] != "bool":
            continue
        if local_wake_off and key in wake_subleaves:
            continue
        val = bool(stage_b.get(key, item["default"]))
        if item["default"] is True and not val:
            est_flash -= int(item["flash_delta_bytes"])
        elif item["default"] is False and val:
            est_flash += int(item["flash_delta_bytes"])

    if "apps" in ordered_features and not bool(stage_b.get("CONFIG_RODAKOS_APP_MESSAGES", True)):
        est_sram = max(80_000, est_sram - 7_168)

    # Calibrate flagship BigSmart recipe to exact V2.3 static measurement (7,616,112 B)
    if board_name == "rymcu_bigsmart" and set(ordered_features) == set(BIGSMART_EXPANDED_BOARD_RECIPE):
        default_off_savings = sum(
            int(item["flash_delta_bytes"])
            for item in STAGE_B_CATALOG
            if item["default"] is True
            and item["type"] == "bool"
            and item["owner_component"] in active_owner_set
            and not (local_wake_off and item["key"] in wake_subleaves)
            and not bool(stage_b.get(item["key"], True))
        )
        est_flash = max(1_000_000, 7_616_112 - default_off_savings)
        est_sram = 186_565 - (0 if bool(stage_b.get("CONFIG_RODAKOS_APP_MESSAGES", True)) else 7_168)

    slot_capacity = int(module_spec["slot_capacity_bytes"])
    effective_slot_name = str(module_spec["slot_name"])
    effective_partition_file = str(module_spec["partition_file"])
    remaining_bytes = slot_capacity - est_flash
    usage_pct = round((est_flash / slot_capacity) * 100.0, 1) if slot_capacity > 0 else 0.0

    # Engineering warnings
    if mode in ("product", "ephemeral") and raw_profile and profile != recommended_profile:
        if profile == "headless-aiot" and "ui" in ordered_features:
            warnings.append(
                {
                    "stage": "Profile Mismatch",
                    "message": (
                        f"Profile is 'headless-aiot', but Stage A 'ui' (LVGL) is enabled. "
                        f"Recommended profile is '{recommended_profile}' (or trim 'ui')."
                    ),
                }
            )
        elif profile == "hybrid-aiot" and "ui" not in ordered_features:
            warnings.append(
                {
                    "stage": "Profile Mismatch",
                    "message": (
                        "Profile 'hybrid-aiot' expects Stage A feature 'ui' (LVGL compact display), "
                        "which is currently trimmed."
                    ),
                }
            )
        elif profile == "hybrid-aiot" and "apps" in ordered_features:
            warnings.append(
                {
                    "stage": "Profile Mismatch",
                    "message": (
                        "Profile 'hybrid-aiot' also compiles Stage A 'apps' (full Phone desktop apps). "
                        "Consider switching Profile to 'phone-os' or trimming 'apps'."
                    ),
                }
            )
        elif profile == "phone-os" and (
            "ui" not in ordered_features or "apps" not in ordered_features
        ):
            warnings.append(
                {
                    "stage": "Profile Mismatch",
                    "message": (
                        "Profile 'phone-os' expects Stage A features 'ui' + 'apps' "
                        "(Phone desktop shell & built-in apps), which are not both enabled."
                    ),
                }
            )

    if remaining_bytes < 0:
        warnings.append(
            {
                "stage": "Flash Slot Overflow Risk",
                "message": (
                    f"Estimated image ({est_flash:,} B) exceeds {effective_slot_name} capacity "
                    f"({slot_capacity:,} B in {effective_partition_file}) by {-remaining_bytes:,} B. "
                    "Consider selecting an 8MB/16MB module variant, disabling CONFIG_RODAKOS_UI_CJK_FONT, or enabling -Os."
                ),
            }
        )
    elif usage_pct >= 92.0:
        warnings.append(
            {
                "stage": "Tight Flash Headroom",
                "message": (
                    f"Estimated slot usage is {usage_pct}% ({remaining_bytes:,} B free in {effective_partition_file}). "
                    "Enable CONFIG_COMPILER_OPTIMIZATION_SIZE (-Os) to preserve OTA margin."
                ),
            }
        )

    if (
        board_name == "rymcu_esp32_devkitc"
        and module_spec["psram_mode"] == "quad"
        and not bool(periph_eval["normalized"]["rgb_override"].get("enabled"))
    ):
        warnings.append(
            {
                "stage": "WROVER PSRAM Pin Note",
                "message": (
                    "ESP32 WROVER Quad PSRAM uses GPIO16/GPIO17, sharing GPIO17 with DevKitC default "
                    "rgb_light. Remap rgb_light in Peripherals or disable status_led on WROVER hardware."
                ),
            }
        )

    if (
        "ui" in ordered_features
        and slot_capacity <= 2_000_000
        and bool(stage_b.get("CONFIG_RODAKOS_UI_CJK_FONT", True))
    ):
        warnings.append(
            {
                "stage": "4 MiB UI Recommendation",
                "message": (
                    "CONFIG_RODAKOS_UI_CJK_FONT=y links ~1.2 MiB font_puhui_16_4.c, which typically "
                    "overflows 4 MiB Direct A/B ota_0 slots. Turn it off for 4 MiB compact displays."
                ),
            }
        )

    if not bool(stage_b.get("CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", True)) and not bool(
        stage_b.get("CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING", True)
    ):
        warnings.append(
            {
                "stage": "Provisioning Channel Warning",
                "message": (
                    "Both LAN onboarding and Serial provisioning are disabled. "
                    "Ensure the device has pre-flashed NVS credentials or QR camera onboarding."
                ),
            }
        )

    if (
        any(f in ordered_features for f in ("audio", "voice", "camera", "rtc"))
        and not bool(board_info.get("board_kconfig_defaults", {}).get("CONFIG_SPIRAM", False))
        and not bool(stage_b.get("CONFIG_SPIRAM", False))
    ):
        warnings.append(
            {
                "stage": "PSRAM Runtime Warning",
                "message": (
                    "Selected media modules allocate MALLOC_CAP_SPIRAM buffers at runtime without "
                    "internal-RAM fallback. Enable CONFIG_SPIRAM=y on PSRAM-fitted hardware."
                ),
            }
        )

    sdkconfig_user_text = render_sdkconfig_defaults_user(
        board_info,
        ordered_features,
        stage_b,
        extra_lines=extra_kconfig_lines if isinstance(extra_kconfig_lines, list) else None,
        effective_has_adc=effective_has_adc,
        module_spec=module_spec,
    )

    if mode == "product":
        defaults_rel_path = f"products/{product_id}/sdkconfig.defaults.user"
        build_dir_rel = f"build/{product_id}"
        cli_cmd = (
            "powershell -NoProfile -ExecutionPolicy Bypass -Command "
            f'". .\\activate_idf.ps1 -Version v6.0.2; .\\build_rodakos.ps1 -Product {product_id}"'
        )
    elif mode == "ephemeral":
        defaults_rel_path = "sdkconfig.defaults.user"
        build_dir_rel = f"build/studio_{product_id}"
        cli_cmd = (
            "powershell -NoProfile -ExecutionPolicy Bypass -Command "
            '". .\\activate_idf.ps1 -Version v6.0.2; '
            f'.\\generate_board_config.ps1 -Product "$PWD/build/_studio_recipes/{product_id}" '
            f"-BuildDir {build_dir_rel} -Isolated; "
            f"idf.py -B {build_dir_rel} -DSDKCONFIG={build_dir_rel}/sdkconfig "
            f"-DRODAKOS_DEPENDENCIES_LOCK={build_dir_rel}/dependencies.lock "
            f'-DRODAKOS_PRODUCT_JSON="$PWD/build/_studio_recipes/{product_id}/product.json" build"'
        )
    else:
        defaults_rel_path = f"build/_studio_defaults/{board_name}/sdkconfig.defaults.studio"
        build_dir_rel = f"build/{board_name}"
        base_sb_for_cli = compute_base_stage_b_defaults(
            effective_board_for_sb, ordered_features, repo_root=repo_root
        )
        has_board_stage_b_diff = any(
            stage_b.get(k) != base_sb_for_cli.get(k) for k in base_sb_for_cli
        ) or bool(module_spec.get("overridden"))
        if has_board_stage_b_diff:
            cli_cmd = (
                "powershell -NoProfile -ExecutionPolicy Bypass -Command "
                '". .\\activate_idf.ps1 -Version v6.0.2; '
                f"if (Test-Path {build_dir_rel}/sdkconfig) {{ Remove-Item -Force {build_dir_rel}/sdkconfig }}; "
                f".\\generate_board_config.ps1 -Board {board_name} -BuildDir {build_dir_rel} "
                f"-UserDefaults {defaults_rel_path} -Isolated; "
                f"idf.py -B {build_dir_rel} -DSDKCONFIG={build_dir_rel}/sdkconfig "
                f'-DRODAKOS_DEPENDENCIES_LOCK={build_dir_rel}/dependencies.lock build"'
            )
        else:
            cli_cmd = (
                "powershell -NoProfile -ExecutionPolicy Bypass -Command "
                f'". .\\activate_idf.ps1 -Version v6.0.2; .\\build_rodakos.ps1 -Board {board_name} -Isolated"'
            )

    manifest_obj: dict[str, Any] = {
        "product": product_id,
        "tier": "standard",
        "board": board_name,
        "profile": profile,
        "product_key": product_key,
        "device_name": device_name,
        "features": ordered_features,
    }
    if amend_dir:
        manifest_obj["amend_dir"] = amend_dir
    manifest_obj["sdkconfig_defaults_user"] = defaults_rel_path
    manifest_obj["sources"] = sources if isinstance(sources, list) and sources else ["main/app_main.cc"]
    if extra_component_dirs:
        manifest_obj["extra_component_dirs"] = extra_component_dirs
    if requires:
        manifest_obj["requires"] = requires
    manifest_obj["capabilities"] = capabilities

    return {
        "valid": len(errors) == 0,
        "mode": mode,
        "board": {**board_info, "effective_has_adc": effective_has_adc},
        "module_spec": module_spec,
        "product": product_id,
        "profile": profile,
        "recommended_profile": recommended_profile,
        "features": ordered_features,
        "stage_b": stage_b,
        "capabilities": capabilities,
        "errors": errors,
        "warnings": warnings,
        "dag": dag,
        "components": {
            "active_rodakos": active_rodakos,
            "excluded_rodakos": excluded_rodakos,
            "active_managed": active_managed,
            "excluded_managed": excluded_managed,
            "cloud_conditional_units": cloud_units,
        },
        "phone_apps": phone_apps,
        "peripherals": periph_eval,
        "budget": {
            "partition_file": effective_partition_file,
            "ota_mode": board_info["ota_mode"],
            "slot_name": effective_slot_name,
            "slot_capacity_bytes": slot_capacity,
            "estimated_image_bytes": est_flash,
            "estimated_remaining_bytes": remaining_bytes,
            "usage_percent": usage_pct,
            "estimated_sram_bytes": est_sram,
        },
        "preview": {
            "build_dir": build_dir_rel,
            "product_json": json.dumps(manifest_obj, ensure_ascii=False, indent=2) + "\n",
            "sdkconfig_defaults_user": sdkconfig_user_text,
            "app_main_cc": render_starter_app_main(
                product_id,
                periph_eval=periph_eval,
                features=ordered_features,
                compact_display=bool(capabilities.get("compact_display", False)),
            ),
            "custom_cpp_preview": periph_eval.get("custom_cpp_preview", ""),
            "amend_files": periph_eval["amend_files"],
            "cli_command": cli_cmd,
            "manifest_object": manifest_obj,
        },
    }


def build_bootstrap_payload(repo_root: Path = REPO_ROOT) -> dict[str, Any]:
    """Assemble full initial metadata catalog for the visual workbench UI."""
    return {
        "boards": discover_boards(repo_root),
        "products": discover_products(repo_root),
        "module_capabilities": {
            chip: {
                "flash_mb_options": list(spec["flash_mb_options"]),
                "psram_modes": list(spec["psram_modes"]),
                "default_variant": spec["default_variant"],
                "presets": [dict(pr) for pr in spec["presets"]],
            }
            for chip, spec in CHIP_MODULE_CAPABILITIES.items()
        },
        "stage_a_catalog": list(STAGE_A_CATALOG),
        "stage_b_catalog": list(STAGE_B_CATALOG),
        "capability_catalog": list(CAPABILITY_CATALOG),
        "core_components": list(CORE_COMPONENTS),
        "managed_pins": discover_managed_pins(repo_root),
    }
