"""Linux CI orchestration for the existing Board Manager and signed OTA contracts."""

import argparse
import contextlib
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import traceback


ROOT = Path(__file__).resolve().parents[3]
IDF_COMMIT = "7101770dc6db2667b3c477cc31365dd1acd6db4e"
BOARD_COMPONENT = "components/rodakos_hal_boards"
REVIEWED_REGISTRY_URLS = ("https://components.espressif.com", "https://components.espressif.com/")
LAYOUT = {"app": (0x2A0000, 0xD50000), "recovery": (0x20000, 0x280000), "otadata": (0xF000, 0x2000)}
HOME_MARKER = b"RODAKOS_HOME_HARDWARE_TEST_POPULATION_ACTIVE"
FAULT_MARKER = b"RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE"
QEMU_SMOKE_MARKER = b"RODAKOS_QEMU_SMOKE_METRICS"
MIRROR_MARKERS = (b"RODAK_SCREEN_MIRROR", b"<<RSM1:")
FORBIDDEN_RELEASE_DIAG_COMPONENT = "rodakos_release_diag"
FORBIDDEN_RELEASE_DIAG_UNITS = (
    "screen_mirror_codec.cc",
    "screen_mirror_diagnostic.cc",
    "release_test_wiring.cc",
    "lvgl_alloc_failure.cc",
    "voice_lifecycle_diagnostic.cc",
)
FORBIDDEN_RELEASE_DIAG_HEADERS = (
    "screen_mirror_codec.h",
    "screen_mirror_diagnostic.h",
    "release_test_wiring.h",
    "lvgl_alloc_failure.h",
    "voice_lifecycle_diagnostic.h",
)
FORBIDDEN_RELEASE_DIAG_SYMBOLS = (
    r"\brodakos::ScreenMirrorDiagnostic::",
    r"\brodakos::ScreenMirrorStreamParser::",
    r"\brodakos::Rle565StreamEncoder::",
    r"\brodakos::(?:Encode|Decode|Finalize|Format)ScreenMirror",
    r"\brodakos::(?:InstallReleaseTestDiagnostics|InstallCompactReleaseScreenMirror|"
    r"PumpReleaseTestDiagnostics|ReleaseTestDiagnosticWaitMs)\b",
)


def has_non_production_marker(data):
    return (
        HOME_MARKER in data
        or FAULT_MARKER in data
        or QEMU_SMOKE_MARKER in data
        or any(marker in data for marker in MIRROR_MARKERS)
    )


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(*args, cwd=ROOT, capture=False):
    command = [str(arg) for arg in args]
    print("+ " + " ".join(command), flush=True)
    result = subprocess.run(command, cwd=cwd, check=True, text=True,
                            stdout=subprocess.PIPE if capture else None)
    return result.stdout.strip() if capture else None


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def write_json(path, value):
    Path(path).write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def environment(idf):
    require(run("git", "-C", idf, "rev-parse", "HEAD", capture=True) == IDF_COMMIT,
            "Official image does not contain the reviewed ESP-IDF 6.0.2 commit")
    run("git", "-C", idf, "diff", "--exit-code", "HEAD")
    version_cmake = (idf / "tools/cmake/version.cmake").read_text()
    parts = [re.search(rf"set\(IDF_VERSION_{part}\s+(\d+)\)", version_cmake).group(1)
             for part in ("MAJOR", "MINOR", "PATCH")]
    require(".".join(parts) == "6.0.2", "ESP-IDF version differs")
    tools = json.loads((idf / "tools/tools.json").read_text())["tools"]
    tool = next(item for item in tools if item["name"] == "xtensa-esp-elf")
    recommended = [item["name"] for item in tool["versions"] if item["status"] == "recommended"]
    require(len(recommended) == 1, "Ambiguous recommended Xtensa toolchain")
    compiler = Path(shutil.which(tool["version_cmd"][0]) or "missing").resolve()
    expected = Path(os.environ["IDF_TOOLS_PATH"]) / "tools/xtensa-esp-elf" / recommended[0]
    require(compiler.is_relative_to(expected.resolve()), "Compiler is outside the recommended IDF tool directory")
    output = run(*tool["version_cmd"], capture=True)
    match = re.search(tool["version_regex"], output)
    require(match is not None and match.group(1) == recommended[0], "Xtensa compiler version differs")
    return {"idfCommit": IDF_COMMIT, "idfVersion": "6.0.2", "compiler": str(compiler),
            "compilerVersion": output, "recommendedToolchain": recommended[0],
            "sourceCommit": run("git", "rev-parse", "HEAD", capture=True)}


def validate_registry_source(name, source):
    require(isinstance(source, dict) and source.get("registry_url") in REVIEWED_REGISTRY_URLS,
            f"Unreviewed component Registry: {name}")


def locked_component_constraints(original_lock):
    constraints = []
    for name, entry in sorted(original_lock["dependencies"].items()):
        if entry["source"]["type"] == "service":
            validate_registry_source(name, entry["source"])
            constraints.append(f"{name}=={entry['version']}")
    require(constraints, "No locked Registry versions to constrain")
    return "\n".join(constraints) + "\n"


def verify_dependency_graph(original_lock, current_lock, output):
    # Preserve diagnostics before rejecting drift, including failed cold resolutions.
    write_json(output / "source-lock.json", original_lock)
    write_json(output / "resolved-lock.json", current_lock)
    original = {k: v for k, v in original_lock.items() if k != "manifest_hash"}
    current = {k: v for k, v in current_lock.items() if k != "manifest_hash"}
    if original != current:
        difference = "\n".join(difflib.unified_diff(
            json.dumps(original, sort_keys=True, indent=2).splitlines(),
            json.dumps(current, sort_keys=True, indent=2).splitlines(),
            fromfile="source-lock", tofile="resolved-lock", lineterm="")) + "\n"
        (output / "dependency-diff.txt").write_text(difference, encoding="utf-8")
        print(difference, flush=True)
        raise RuntimeError("Dependency graph drifted; see dependency-diff.txt")


def locked_components(original_lock, *, download=True):
    from idf_component_tools.hash_tools.validate import validate_hash_eq_hashdir
    from idf_component_tools.manifest import SolvedComponent
    from idf_component_tools.sources.fetcher import ComponentFetcher
    for name, entry in original_lock["dependencies"].items():
        if entry["source"]["type"] != "service":
            continue
        validate_registry_source(name, entry["source"])
        component = SolvedComponent(name=name, **entry)
        fetcher = ComponentFetcher(component, ROOT / "managed_components")
        downloaded = fetcher.download() if download else fetcher.component_path
        require(downloaded is not None, f"Missing component download: {name}")
        validate_hash_eq_hashdir(downloaded, component.component_hash)
        print(f"Verified {name}@{component.version}: {component.component_hash}", flush=True)


HEADLESS_CI_BOARDS = (
    ("rymcu_esp32_devkitc", "esp32"),
    ("rymcu_esp32c3_devkitm_1", "esp32c3"),
    ("rymcu_esp32s3_devkitc_1", "esp32s3"),
)
# Board devices whose drivers only the board's own Board Manager generation may pull in: BigSmart's
# board_devices.yaml declares both, so they follow the board, never a Stage A feature such as ui.
BOARD_DEVICE_COMPONENTS = ("esp_io_expander_pca9557", "espressif__esp_lcd_touch_gt911")
BOARDS_WITH_DEVICE_COMPONENTS = {"rymcu_bigsmart": BOARD_DEVICE_COMPONENTS}
# BigSmart's PCA9557 is a local override; the same-named Registry package resolves under these forms,
# and it is still that board device, never a replacement for the board's local edge.
BOARD_DEVICE_REGISTRY_SUBSTITUTES = {
    "esp_io_expander_pca9557": ("espressif/esp_io_expander_pca9557", "espressif__esp_io_expander_pca9557",
                                "idf::espressif__esp_io_expander_pca9557"),
}
HEADLESS_FORBIDDEN_COMPONENT_TOKENS = (
    "lvgl",
    "esp-sr",
    "esp_peer",
    "esp_video",
    "tinyusb",
)
HYBRID_CI_PRODUCTS = (
    ("env_display_node", "rymcu_esp32s3_devkitc_1", "esp32s3"),
)
HEADLESS_CI_PRODUCTS = (
    ("esp32s3_devkitc_psram_node", "rymcu_esp32s3_devkitc_1", "esp32s3"),
    ("esp32_oled_button_node", "rymcu_esp32_devkitc", "esp32"),
)
HEADLESS_PRODUCT_AUDITS = {
    "esp32s3_devkitc_psram_node": {
        "amend_dir": None,
        "config_on": {
            "CONFIG_SPIRAM": "y",
            "CONFIG_SPIRAM_MODE_OCT": "y",
            "CONFIG_ESP_BOARD_NAME": '"rymcu_esp32s3_devkitc_1"',
            "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME": '"partitions_4m_ab.csv"',
        },
        "config_off": (),
        "generated_bindings": (),
    },
    "esp32_oled_button_node": {
        "amend_dir": "products/esp32_oled_button_node/amend",
        "config_on": {
            "CONFIG_ESP_BOARD_NAME": '"rymcu_esp32_devkitc"',
            "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME": '"partitions_4m_ab.csv"',
        },
        "config_off": ("CONFIG_SPIRAM", "CONFIG_RODAKOS_IOT_DRIVER_RELAY",
                       "CONFIG_RODAKOS_IOT_ACTUATOR_HUB"),
        "generated_bindings": (
            ("gen_board_device_custom.h", ("dev_custom_oled_display_config_t",)),
            ("gen_board_device_config.c", ("esp_bmgr_oled_display_cfg", "esp_bmgr_user_button_cfg")),
        ),
    },
}
HYBRID_ENV_DISPLAY_REQUIRED_COMPONENTS = (
    "rodakos_core",
    "rodakos_cloud",
    "rodakos_iot_kit",
    "rodakos_ui",
    "lvgl__lvgl",
    "main",
)
PARTITION_4M_OTA0_MAX_BYTES = 0x1D0000
# The complete app-partition set of partitions_4m_ab.csv: exactly these two slots, nothing else.
APPROVED_4M_APP_SLOTS = (("ota_0", 0x20000, 0x1D0000), ("ota_1", 0x1F0000, 0x1D0000))

# Trimmed-target audit. Every rule names complete ESP-IDF component names (managed components in
# their resolved `namespace__name` form), never substrings: SDK transitive members such as fatfs or
# esp_driver_jpeg are not RodakOS Stage A modules. A rule's members are allowed while any of its
# features is enabled, mirroring the root CMakeLists.txt forbidden table.
STAGE_A_COMPONENT_RULES = (
    (("iot_kit",), ("rodakos_iot_kit",)),
    (("ui",), ("lvgl__lvgl", "espressif__esp_lvgl_port", "rodakos_ui", "rodakos_fonts")),
    (("appearance",), ("rodak_appearance",)),
    (("jpeg_alloc",), ("espressif__esp_new_jpeg", "rodakos_jpeg_alloc")),
    (("voice",), ("espressif__esp-sr", "rodakos_voice", "espressif__esp_websocket_client")),
    (("camera",), ("espressif__esp_video", "rodakos_camera", "quirc", "espressif__esp_cam_sensor",
                   "espressif__esp_sccb_intf", "espressif__usb_host_uvc")),
    (("rtc",), ("esp_peer", "espressif__esp_libsrtp", "rodakos_rtc")),
    (("usb_msc",), ("espressif__esp_tinyusb", "espressif__tinyusb", "rodakos_usb_msc")),
    (("camera", "usb_msc"), ("espressif__usb",)),
    (("apps",), ("rodakos_apps",)),
    (("miniapp",), ("rodakos_miniapp",)),
    (("audio",), ("78__esp-opus", "78__esp-opus-encoder")),
    (("audio", "voice"), ("rodakos_audio", "espressif__esp_codec_dev")),
    (("storage", "usb_msc"), ("rodakos_storage",)),
)
TRIM_CORE_COMPONENTS = ("rodakos_core", "rodakos_cloud", "rodak_ota_state", "rodakos_hal_boards",
                        "esp_board_manager", "gen_bmgr_codes", "main")
TRIM_REQUIRED_COMPONENTS = {
    "iot_kit": ("rodakos_iot_kit",),
    "ui": ("rodakos_ui", "rodakos_fonts", "lvgl__lvgl", "espressif__esp_lvgl_port"),
    "jpeg_alloc": ("rodakos_jpeg_alloc", "espressif__esp_new_jpeg"),
    "rtc": ("rodakos_rtc", "esp_peer"),
    "apps": ("rodakos_apps",),
    "miniapp": ("rodakos_miniapp",),
}
# Stage A module directories, matched as path components of compiled sources and header deps.
STAGE_A_MODULE_DIRS = {
    "iot_kit": ("rodakos_iot_kit",), "storage": ("rodakos_storage",), "usb_msc": ("rodakos_usb_msc",),
    "jpeg_alloc": ("rodakos_jpeg_alloc",), "ui": ("rodakos_fonts", "rodakos_ui"),
    "appearance": ("rodak_appearance",), "motion": (), "audio": ("rodakos_audio",),
    "voice": ("rodakos_voice",), "camera": ("quirc", "rodakos_camera"), "rtc": ("esp_peer", "rodakos_rtc"),
    "apps": ("rodakos_apps",), "miniapp": ("rodakos_miniapp",),
}
# Sources a recipe adds inside an enabled module, from the rodakos_ui and rodakos_rtc
# CMakeLists.txt gates: (features that must all be on, translation units, header basenames).
# A unit's exact basename identifies it under any directory: it must compile exactly once, at its
# canonical path, when the gate is on and nowhere when it is off. The header list is every header
# only that gate's files include; header and unit basenames of a disabled gate are matched exactly
# (case-insensitively) on every dependency path, so a copy behind another include root or alias
# directory is reported too.
GATED_TRANSLATION_UNITS = (
    (("ui", "appearance"), ("rodakos_modules/rodakos_ui/phone_ui/boot_animation.cc",
                            "rodakos_modules/rodakos_ui/phone_ui/theme_presets.cc",
                            "rodakos_modules/rodakos_ui/phone_os/appearance_service.cc"),
     ("boot_animation.h", "theme_presets.h", "appearance_service.h")),
    (("ui", "motion"), ("rodakos_modules/rodakos_ui/rodakos_adapters/qmi8658_motion_sensor.cc",
                        "rodakos_modules/rodakos_ui/phone_os/motion_service.cc"),
     ("qmi8658_motion_sensor.h", "motion_service.h")),
    (("ui", "apps"), tuple("rodakos_modules/rodakos_ui/phone_os/" + name for name in (
        "button_binding_service.cc", "deferred_navigation.cc", "input_router.cc",
        "phone_app_host.cc", "phone_app_registry.cc", "phone_navigation.cc", "phone_shell.cc",
        "phone_system.cc", "phone_widget_alloc.cc", "phone_widget_registry.cc",
        "remote_input_controller.cc", "voice_overlay_model.cc"))
     + ("rodakos_modules/rodakos_ui/phone_ui/soft_keyboard.cc",),
     ("button_binding_service.h", "deferred_navigation.h", "input_router.h", "lunar_calendar.h",
      "lunar_calendar_data.inc", "phone_app_host.h", "phone_app_registry.h", "phone_navigation.h",
      "phone_shell.h", "phone_system.h", "phone_widget.h", "phone_widget_registry.h",
      "phone_widget_types.h", "remote_input_controller.h", "voice_overlay_model.h",
      "phone_app.h", "phone_app_context.h", "phone_services.h", "touch_pointer_state.h",
      "remote_text_input.h", "soft_keyboard.h")),
    (("ui", "jpeg_alloc"), ("rodakos_modules/rodakos_ui/phone_ui/image_library.cc",
                            "rodakos_modules/rodakos_ui/phone_ui/jpg/jpeg_to_image.c",
                            "rodakos_modules/rodakos_ui/phone_os/display_service.cc"),
     ("display_service.h", "image_library.h", "jpeg_to_image.h")),
    (("rtc", "ui", "jpeg_alloc"), ("rodakos_modules/rodakos_rtc/phone_os/webrtc_display_service.cc",),
     ("webrtc_display_service.h",)),
    (("rtc", "camera"), ("rodakos_modules/rodakos_rtc/phone_os/webrtc_camera_service.cc",),
     ("webrtc_camera_service.h",)),
    (("camera",), (), ("camera_service.h",)),
)
# Problems that only restate a target's identity; a cross-recipe negative control must also fail
# on content (graph, sources, headers, ELF), so these alone never count.
TRIM_IDENTITY_PROBLEMS = ("manifest identity", "CMakeCache ", "Board Manager generated", "last sdkconfig defaults")
# Demangled definitions that only a feature's own module provides.
FORBIDDEN_FEATURE_SYMBOLS = {
    "appearance": (r"\brodakos::AppearanceService::", r"\bDecodeAppearancePackage\b", r"\bRegisterThemesApp\b"),
    "motion": (r"\brodakos::MotionService::", r"\brodakos::Qmi8658MotionSensor::", r"\bRegisterGyroApp\b"),
    "apps": (r"\bPhoneShell::", r"\bPhoneSystem::", r"\bPhoneAppRegistry::", r"\bRegisterRodakBuiltInApps\b"),
    "jpeg_alloc": (r"^jpeg_enc_open$", r"^__wrap_jpeg_calloc", r"\brodakos::DisplayService::",
                   r"\brodakos::ImageLibrary"),
    "rtc": (r"\brodakos::WebRtcDisplayService::", r"\brodakos::WebRtcCameraService::", r"^esp_peer_"),
    "camera": (r"\brodakos::CameraService::", r"\brodakos::WebRtcCameraService::", r"^quirc_"),
    "audio": (r"\brodakos::AudioService::", r"\brodakos::AudioOutputService::"),
    "voice": (r"\brodakos::VoiceAssistantService::", r"\brodakos::VoiceWakeService::"),
    "storage": (r"\brodakos::FileService::", r"\brodakos::WebFileSystemService::"),
    "usb_msc": (r"^EnterUsbMscMode\b", r"^CheckMscButtonAtStartup\b"),
    "miniapp": (r"\brodakos::MiniAppSandbox::", r"\brodakos::VerifyMiniAppPackage\b",
                r"^wasm_runtime_full_init$"),
}
FORBIDDEN_FEATURE_SYMBOLS["apps"] += (
    r"^SoftKeyboard::",
    r"\brodakos::PhoneWidgetRegistry::",
    r"\brodakos::(?:Allocate|Free)PhoneWidgetStorage\b",
)
STAGE_A_FEATURES = tuple(STAGE_A_MODULE_DIRS)
APP_REGISTRATION = re.compile(r"^Register(\w+)App\(PhoneAppRegistry&\)$")
RETAINED_MID_APPS = ("Calendar", "Clock", "Home", "Messages", "Settings", "Smart", "SystemInfo", "Wol")
# Every app the default BigSmart recipe registers (16): the six Stage B base apps stay default y.
BIGSMART_DEFAULT_APPS = ("Assistant", "Calendar", "Camera", "Clock", "FileManager", "Gyro", "Home", "Messages",
                         "Music", "Photos", "Recorder", "Settings", "Smart", "SystemInfo", "Themes", "Wol")


def app_class_patterns(app):
    """Every definition a built-in `<app>App` class or its registration leaves in an ELF, bounded at
    the class name: demangled members, vtables, typeinfo, thunks and lambdas (`nm -C`), and the
    mangled local symbols nm cannot demangle (`_ZN7HomeApp…$part$0`, `_GLOBAL__sub_I__ZN7HomeApp…`),
    where the length prefix bounds the name. A longer identifier (`ListHomeApps`, `HomeAppIdMigration`)
    or a namespaced class never matches."""
    name = app + "App"
    return (rf"(?<![\w:]){name}(?!\w)", rf"(?<![\w:])Register{name}\(",
            rf"_Z(?:T[hv]n?\d+_(?:n\d+_)?)?(?:T[VIST]|Z?NK?){len(name)}{name}")


BUILT_IN_APP_SYMBOLS = {app: app_class_patterns(app) for app in BIGSMART_DEFAULT_APPS}

# Stage B audit, an independent CI copy of the root post-project owner table: (symbol prefix, owning
# component, leaves the owner must resolve). A RodakOS symbol is resolved only while its owner
# builds; a built owner resolves every listed leaf, and a symbol under no prefix is an orphan.
# Board Manager owns its ADC switch, which every recipe resolves explicitly as y or n.
BOARD_ADC = "CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT"
BATTERY_ADC = "CONFIG_RODAKOS_BATTERY_ADC"
STAGE_B_OWNERS = (
    ("CONFIG_RODAKOS_IOT_", "rodakos_iot_kit", (
        *(f"CONFIG_RODAKOS_IOT_DRIVER_{name}" for name in ("AHT20", "SHT3X", "RELAY", "SSD1306")),
        "CONFIG_RODAKOS_IOT_ACTUATOR_HUB", "CONFIG_RODAKOS_IOT_STATUS_LED")),
    ("CONFIG_RODAKOS_STORAGE_", "rodakos_storage", (
        "CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY", "CONFIG_RODAKOS_STORAGE_WEB_FILES")),
    ("CONFIG_RODAKOS_UI_", "rodakos_ui", (
        "CONFIG_RODAKOS_UI_CJK_FONT", "CONFIG_RODAKOS_UI_LUNAR_FONT",
        "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT", "CONFIG_RODAKOS_UI_ICON_FONT",
        "CONFIG_RODAKOS_UI_LARGE_ICON_FONT")),
    ("CONFIG_RODAKOS_AUDIO_", "rodakos_audio", (
        "CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER", "CONFIG_RODAKOS_AUDIO_RECORDER")),
    ("CONFIG_RODAKOS_CAMERA_", "rodakos_camera", (
        "CONFIG_RODAKOS_CAMERA_SETUP_QR", "CONFIG_RODAKOS_CAMERA_CALIBRATION")),
    ("CONFIG_RODAKOS_BATTERY_", "rodakos_core", ()),
    ("CONFIG_RODAKOS_CLOUD_", "rodakos_cloud", (
        "CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING", "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING")),
    ("CONFIG_RODAKOS_WAKE_", "rodakos_voice", (
        "CONFIG_RODAKOS_WAKE_AEC", "CONFIG_RODAKOS_WAKE_AGC", "CONFIG_RODAKOS_WAKE_CHIME")),
    ("CONFIG_RODAKOS_VOICE_", "rodakos_voice", (
        "CONFIG_RODAKOS_VOICE_LOCAL_WAKE", "CONFIG_RODAKOS_VOICE_DIAGNOSTICS")),
    ("CONFIG_RODAKOS_APP_", "rodakos_apps", tuple(f"CONFIG_RODAKOS_APP_{name}" for name in (
        "ASSISTANT", "CALENDAR", "CAMERA", "CLOCK", "FILES", "GYRO", "MESSAGES", "MUSIC",
        "PHOTOS", "RECORDER", "SMART", "SYSTEM_INFO", "THEMES", "WOL"))),
    (BOARD_ADC, "esp_board_manager", (BOARD_ADC,)),
)
# The registered app each rodakos_apps base-app leaf keeps; Home and Settings have no leaf.
APP_LEAF_APPS = {"CONFIG_RODAKOS_APP_CALENDAR": "Calendar", "CONFIG_RODAKOS_APP_CLOCK": "Clock",
                 "CONFIG_RODAKOS_APP_MESSAGES": "Messages", "CONFIG_RODAKOS_APP_SMART": "Smart",
                 "CONFIG_RODAKOS_APP_SYSTEM_INFO": "SystemInfo", "CONFIG_RODAKOS_APP_WOL": "Wol"}
FEATURE_APP_LEAF_APPS = {
    "CONFIG_RODAKOS_APP_ASSISTANT": "Assistant", "CONFIG_RODAKOS_APP_CAMERA": "Camera",
    "CONFIG_RODAKOS_APP_FILES": "FileManager", "CONFIG_RODAKOS_APP_GYRO": "Gyro",
    "CONFIG_RODAKOS_APP_MUSIC": "Music", "CONFIG_RODAKOS_APP_PHOTOS": "Photos",
    "CONFIG_RODAKOS_APP_RECORDER": "Recorder", "CONFIG_RODAKOS_APP_THEMES": "Themes",
}
ALL_APP_LEAF_APPS = {**APP_LEAF_APPS, **FEATURE_APP_LEAF_APPS}
ALWAYS_REGISTERED_APPS = ("Home", "Settings")
_APPS = "rodakos_modules/rodakos_apps/apps/"
_CLOUD = "components/rodakos_cloud/phone_os/"
_VOICE = "rodakos_modules/rodakos_voice/phone_os/"
_CAM = "rodakos_modules/rodakos_camera/phone_os/"
# Extra Stage A feature and cross-module Stage B leaf prerequisites for feature-derived app leaves.
STAGE_B_LEAF_PREREQUISITES = {
    "CONFIG_RODAKOS_WAKE_AEC": (("voice",), ("CONFIG_RODAKOS_VOICE_LOCAL_WAKE",)),
    "CONFIG_RODAKOS_APP_ASSISTANT": (("ui", "apps", "audio", "voice"), ()),
    "CONFIG_RODAKOS_APP_CAMERA": (("ui", "apps", "storage", "jpeg_alloc", "camera"), ()),
    "CONFIG_RODAKOS_APP_FILES": (("ui", "apps", "storage", "jpeg_alloc"), ()),
    "CONFIG_RODAKOS_APP_GYRO": (("ui", "apps", "motion"), ()),
    "CONFIG_RODAKOS_APP_MUSIC": (("ui", "apps", "storage", "audio"), ("CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER",)),
    "CONFIG_RODAKOS_APP_PHOTOS": (("ui", "apps", "storage", "jpeg_alloc"), ()),
    "CONFIG_RODAKOS_APP_RECORDER": (("ui", "apps", "storage", "audio"), ("CONFIG_RODAKOS_AUDIO_RECORDER",)),
    "CONFIG_RODAKOS_APP_THEMES": (("ui", "apps", "appearance"), ()),
}
# Stage B leaves that select translation units inside their owner, from the owners' CMakeLists.txt:
# {leaf: (units compiled exactly once when the leaf is y, definitions the ELF may not hold when it is
# n or its owner is absent)}. Nothing is required of the ELF when a leaf is on, because the linker may
# legitimately collect an unused unit; the measured definitions a target must keep are in its recipe.
STAGE_B_LEAF_UNITS = {
    "CONFIG_RODAKOS_IOT_DRIVER_RELAY": (("rodakos_modules/rodakos_iot_kit/iot_kit/relay_gpio_driver.cc",),
                                        (r"\brodakos::GpioRelayDriver::",)),
    "CONFIG_RODAKOS_IOT_DRIVER_SSD1306": (("rodakos_modules/rodakos_iot_kit/iot_kit/ssd1306_oled_canvas.cc",
                                           "rodakos_modules/rodakos_iot_kit/iot_kit/ssd1306_i2c_oled.cc"),
                                          (r"\brodakos::Ssd1306(?:I2cOled|OledCanvas|DisplaySession)::",)),
    "CONFIG_RODAKOS_IOT_ACTUATOR_HUB": (("rodakos_modules/rodakos_iot_kit/iot_kit/actuator_hub.cc",),
                                        (r"\brodakos::ActuatorHub::",)),
    "CONFIG_RODAKOS_IOT_STATUS_LED": (("rodakos_modules/rodakos_iot_kit/iot_kit/headless_status_led.cc",),
                                      (r"\brodakos::HeadlessStatusLed::",)),
    "CONFIG_RODAKOS_STORAGE_OTA_SD_RECOVERY": (("rodakos_modules/rodakos_storage/phone_os/ota_sd_recovery.cc",),
                                               (r"\brodakos::SdRecoveryOtaStagingBackend::",)),
    "CONFIG_RODAKOS_STORAGE_WEB_FILES": (("rodakos_modules/rodakos_storage/phone_os/web_file_system_service.cc",
                                          "rodakos_modules/rodakos_storage/phone_os/web_access_guard.cc"),
                                         (r"\brodakos::WebFileSystemService::",)),
    "CONFIG_RODAKOS_UI_CJK_FONT": (("rodakos_modules/rodakos_fonts/src/font_puhui_16_4.c",), (r"^font_puhui_16_4$",)),
    "CONFIG_RODAKOS_UI_LUNAR_FONT": (("rodakos_modules/rodakos_fonts/src/font_puhui_lunar_12_4.c",),
                                     (r"^font_puhui_lunar_12_4$",)),
    "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT": (("rodakos_modules/rodakos_fonts/src/font_edix_36_4.c",),
                                         (r"^font_edix_36_4$",)),
    "CONFIG_RODAKOS_UI_ICON_FONT": (("rodakos_modules/rodakos_fonts/src/rodakos_icons_20_4.c",),
                                    (r"^rodakos_icons_20_4$",)),
    "CONFIG_RODAKOS_UI_LARGE_ICON_FONT": (("rodakos_modules/rodakos_fonts/src/rodakos_icons_30_4.c",),
                                          (r"^rodakos_icons_30_4$",)),
    "CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER": (("rodakos_modules/rodakos_audio/phone_os/audio_service.cc",
                                           "rodakos_modules/rodakos_audio/phone_os/music_player_service.cc",
                                           "rodakos_modules/rodakos_audio/third_party/minimp3/minimp3.c"),
                                          (r"\brodakos::MusicPlayerService::", r"\brodakos::AudioService::",
                                           r"^mp3dec_decode_frame_with_scratch$")),
    "CONFIG_RODAKOS_AUDIO_RECORDER": (("rodakos_modules/rodakos_audio/phone_os/recording_service.cc",),
                                      (r"\brodakos::RecordingService::",)),
    "CONFIG_RODAKOS_CAMERA_SETUP_QR": ((_CAM + "setup_qr_decoder.cc", _CAM + "setup_qr_payload.cc",
                                        _CAM + "setup_qr_provisioning.cc", _CAM + "setup_qr_provisioning_store.cc",
                                        _CAM + "setup_qr_scan_service.cc"),
                                       (r"\brodakos::SetupQrScanService::",)),
    "CONFIG_RODAKOS_CAMERA_CALIBRATION": ((_CAM + "camera_calibration.cc", _CAM + "camera_calibration_service.cc"),
                                          (r"\brodakos::CameraCalibrationService::",)),
    "CONFIG_RODAKOS_WAKE_AEC": ((_VOICE + "wake_echo_filter.cc",),
                                (r"\brodakos::WakeEchoFilter::", r"\brodakos::wake_echo_mask::")),
    "CONFIG_RODAKOS_VOICE_LOCAL_WAKE": ((_VOICE + "voice_wake_frontend.cc", _VOICE + "voice_wake_service.cc",
                                         _VOICE + "voice_wake_settings.cc"),
                                        (r"\brodakos::VoiceWakeService::", r"\brodakos::VoiceWakeFrontend::",
                                         r"^_binary_rodakos_voice_models_start$")),
    "CONFIG_RODAKOS_VOICE_DIAGNOSTICS": ((_VOICE + "voice_aec_diagnostic_capture.cc",
                                          _VOICE + "voice_aec_diagnostic_console.cc",
                                          _VOICE + "voice_diagnostic_audio_buffer.cc",
                                          _VOICE + "voice_serial_diagnostics.cc",
                                          _VOICE + "voice_wake_echo_diagnostic.cc",
                                          _VOICE + "voice_wake_evaluator.cc"),
                                         (r"\brodakos::VoiceWakeEvaluator::",
                                          r"\brodakos::VoiceAecDiagnosticConsole::",
                                          r"\brodakos::HandleVoiceSerialDiagnosticCommand\b",
                                          r"\brodakos::VoiceAssistantService::(?:StartPlaybackDiagnostic|"
                                          r"RunPlaybackDiagnostic|GetPlaybackDiagnostic|ReplayDiagnosticFrames|"
                                          r"RequestPlaybackDiagnosticStop|ReplayCurrentLocked)\b",
                                          r"\brodakos::VoiceReplay(?:Schedule|Stats)::",
                                          r"\brodakos::(?:Start|Stop|Is)WakeEchoDiagnostic\b")),
    # A trimmed app leaf leaves no member, vtable, typeinfo, thunk or registration of its class.
    "CONFIG_RODAKOS_APP_ASSISTANT": ((_APPS + "assistant/assistant_app.cc",),
                                     (r"^AssistantApp::", r"^RegisterAssistantApp\(",
                                      *BUILT_IN_APP_SYMBOLS["Assistant"])),
    "CONFIG_RODAKOS_APP_CALENDAR": ((_APPS + "calendar/calendar_app.cc",),
                                    (r"^CalendarApp::", r"^RegisterCalendarApp\(", *BUILT_IN_APP_SYMBOLS["Calendar"])),
    "CONFIG_RODAKOS_APP_CAMERA": ((_APPS + "camera/camera_app.cc",),
                                  (r"^CameraApp::", r"^RegisterCameraApp\(", *BUILT_IN_APP_SYMBOLS["Camera"])),
    "CONFIG_RODAKOS_APP_CLOCK": ((_APPS + "clock/clock_app.cc",),
                                 (r"^ClockApp::", r"^RegisterClockApp\(", *BUILT_IN_APP_SYMBOLS["Clock"])),
    "CONFIG_RODAKOS_APP_FILES": ((_APPS + "file_manager/file_manager_app.cc",),
                                 (r"^FileManagerApp::", r"^RegisterFileManagerApp\(",
                                  *BUILT_IN_APP_SYMBOLS["FileManager"])),
    "CONFIG_RODAKOS_APP_GYRO": ((_APPS + "gyro/gyro_app.cc",),
                                (r"^GyroApp::", r"^RegisterGyroApp\(", *BUILT_IN_APP_SYMBOLS["Gyro"])),
    "CONFIG_RODAKOS_APP_MESSAGES": ((_APPS + "messages/messages_app.cc",),
                                    (r"^MessagesApp::", r"^RegisterMessagesApp\(", *BUILT_IN_APP_SYMBOLS["Messages"])),
    "CONFIG_RODAKOS_APP_MUSIC": ((_APPS + "music/music_app.cc",),
                                 (r"^MusicApp::", r"^RegisterMusicApp\(", *BUILT_IN_APP_SYMBOLS["Music"])),
    "CONFIG_RODAKOS_APP_PHOTOS": ((_APPS + "photos/photos_app.cc",),
                                  (r"^PhotosApp::", r"^RegisterPhotosApp\(", *BUILT_IN_APP_SYMBOLS["Photos"])),
    "CONFIG_RODAKOS_APP_RECORDER": ((_APPS + "recorder/recorder_app.cc",),
                                    (r"^RecorderApp::", r"^RegisterRecorderApp\(", *BUILT_IN_APP_SYMBOLS["Recorder"])),
    "CONFIG_RODAKOS_APP_SMART": ((_APPS + "smart/smart_app.cc",),
                                 (r"^SmartApp::", r"^RegisterSmartApp\(", *BUILT_IN_APP_SYMBOLS["Smart"])),
    "CONFIG_RODAKOS_APP_SYSTEM_INFO": ((_APPS + "system_info/system_info_app.cc",),
                                       (r"^SystemInfoApp::", r"^RegisterSystemInfoApp\(",
                                        *BUILT_IN_APP_SYMBOLS["SystemInfo"])),
    "CONFIG_RODAKOS_APP_THEMES": ((_APPS + "themes/themes_app.cc",),
                                  (r"^ThemesApp::", r"^RegisterThemesApp\(", *BUILT_IN_APP_SYMBOLS["Themes"])),
    "CONFIG_RODAKOS_APP_WOL": ((_APPS + "wol/wol_app.cc", _APPS + "wol/wol_device_codec.cc",
                                _APPS + "wol/wol_device_store.cc"),
                               (r"^WolApp::", r"\brodakos::WolDeviceStore::", r"^RegisterWolApp\(",
                                *BUILT_IN_APP_SYMBOLS["Wol"])),
    "CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING": ((_CLOUD + "lan_onboarding_service.cc", _CLOUD + "trust_setup_protocol.cc",
                                             _CLOUD + "trust_setup_transport.cc"),
                                            (r"\brodakos::LanOnboardingService::",
                                             r"^rodakos::(?:ComputeTrustSetupBinding|DeriveTrustSetupKeys)\(")),
    "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING": ((_CLOUD + "serial_console_transport.cc",),
                                                 (r"\brodakos::SerialConsoleTransport::",)),
}
# Cross-component units gated jointly by Stage A features and Stage B leaves:
# (label, required_features, required_leaves, units, forbidden_patterns).
CROSS_COMPONENT_STAGE_B_UNITS = (
    ("local wake AEC diagnostics", ("voice",),
     ("CONFIG_RODAKOS_VOICE_LOCAL_WAKE", "CONFIG_RODAKOS_WAKE_AEC", "CONFIG_RODAKOS_VOICE_DIAGNOSTICS"),
     (_VOICE + "wake_echo_onset.cc",),
     (r"\brodakos::WakeEchoOnset::", r"\brodakos::WakeEchoDuckController::", r"\brodakos::wake_echo_transfer::")),
    ("ui+apps+CONFIG_RODAKOS_APP_CALENDAR", ("ui", "apps"), ("CONFIG_RODAKOS_APP_CALENDAR",),
     ("rodakos_modules/rodakos_ui/phone_os/lunar_calendar.cc",),
     (r"\brodakos::SolarToLunar\(", r"\brodakos::FormatLunarDate\(")),
    ("rodakos_cloud apps+CONFIG_RODAKOS_APP_MESSAGES", ("apps",), ("CONFIG_RODAKOS_APP_MESSAGES",),
     (_CLOUD + "inbox_model.cc", _CLOUD + "inbox_service.cc"),
     (r"\brodakos::(?:InboxService|InboxModel)::",)),
    ("rodakos_cloud apps+CONFIG_RODAKOS_APP_WOL", ("apps",), ("CONFIG_RODAKOS_APP_WOL",),
     (_CLOUD + "wake_on_lan_packet.cc", _CLOUD + "wake_on_lan_service.cc"),
     (r"\brodakos::WakeOnLanService::", r"^rodakos::BuildWakeOnLanPacket\(")),
    ("apps+storage+CONFIG_RODAKOS_STORAGE_WEB_FILES", ("ui", "apps", "storage"),
     ("CONFIG_RODAKOS_STORAGE_WEB_FILES",),
     (_APPS + "settings/settings_web_files_page.cc",), ()),
    ("apps+camera+CONFIG_RODAKOS_CAMERA_SETUP_QR", ("ui", "apps", "camera"),
     ("CONFIG_RODAKOS_CAMERA_SETUP_QR",),
     (_APPS + "settings/settings_setup_qr_page.cc",), ()),
    ("apps+camera+CONFIG_RODAKOS_CAMERA_CALIBRATION",
     ("ui", "apps", "storage", "jpeg_alloc", "camera"),
     ("CONFIG_RODAKOS_APP_CAMERA", "CONFIG_RODAKOS_CAMERA_CALIBRATION"),
     (_APPS + "camera/camera_calibration_page.cc",), ()),
)
# rodakos_cloud leaf units a declarative or headless recipe selects from its Stage A features (the
# full BigSmart wiring builds them all): (features of which any selects them, units, definitions the
# ELF may not hold without them). The shared units serve every recipe and compile exactly once.
CLOUD_FEATURE_UNITS = (
    (("voice",), (_CLOUD + "realtime_voice_only.cc", _CLOUD + "voice_assistant_transport.cc"),
     # GCC demangles std::string returns with ABI tags, e.g. Message[abi:cxx11](...).
     (r"^rodakos::BuildRealtimeVoice(?:SessionOpen|Input|Wake|PlaybackAbort|Vad|Mcp)Message"
      r"(?:\[abi:[A-Za-z_][A-Za-z0-9_]*\])*\(",
      r"\brodakos::(?:VoiceTransportFailureArbiter|NoopVoiceAssistantTransport)::")),
    (("rtc",), (_CLOUD + "mqtt_stream_peer_commands.cc",),
     (r"^rodakos::MqttStreamHandler::(?:ExecutePeerCommand|SetCameraPeer|SetDisplayPeer)\(",)),
)
CLOUD_SHARED_UNITS = tuple(_CLOUD + name for name in ("realtime_voice_contract.cc", "serial_provisioning_service.cc",
                                                      "mqtt_stream_handler.cc", "mqtt_dispatch_handler.cc"))
# What the default BigSmart recipe resolves for every RodakOS Stage B symbol (all default y).
BIGSMART_STAGE_B = {**{leaf: "y" for _, _, leaves in STAGE_B_OWNERS for leaf in leaves
                       if not leaf.startswith("CONFIG_RODAKOS_IOT_")}, "CONFIG_RODAKOS_BATTERY_ADC": "y"}
BIGSMART_FEATURES = ("storage", "usb_msc", "jpeg_alloc", "ui", "appearance", "motion", "audio", "voice", "camera",
                     "rtc", "apps")
# Definitions the default BigSmart ELF keeps for its owned Stage B leaves, measured on its linked ELF.
BIGSMART_STAGE_B_SYMBOLS = (r"^rodakos::VoiceWakeService::Start\(", r"^font_puhui_16_4$", r"^font_puhui_lunar_12_4$",
                            r"^font_edix_36_4$", r"^SoftKeyboard::Hide\(\)$")
RTC_MBEDTLS_OPTIONS = ("CONFIG_MBEDTLS_SSL_PROTO_DTLS", "CONFIG_MBEDTLS_SSL_DTLS_SRTP",
                       "CONFIG_MBEDTLS_X509_CREATE_C")
PROBE_BOARD = "rymcu_esp32s3_devkitc_1"
PROBE_FIXTURES = "tests/product_compose/fixtures"
ENV_USER_DEFAULTS = "products/env_display_node/sdkconfig.defaults.user"
# Both Stage B cloud channels default y in every recipe; only an explicit n trims them.
DEFAULT_CLOUD_CHANNELS = {"CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING": "y", "CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING": "y"}
ENV_OFF_FONTS = ("CONFIG_RODAKOS_UI_LUNAR_FONT", "CONFIG_RODAKOS_UI_BOOT_LOGO_FONT",
                 "CONFIG_RODAKOS_UI_ICON_FONT", "CONFIG_RODAKOS_UI_LARGE_ICON_FONT")
COMPACT_4M_CONFIG = {
    "CONFIG_IDF_TARGET": '"esp32s3"', "CONFIG_ESP_BOARD_NAME": f'"{PROBE_BOARD}"',
    "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME": '"partitions_4m_ab.csv"',
    "CONFIG_COMPILER_OPTIMIZATION_SIZE": "y", "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "y",
    # The probe board declares no ADC peripheral: Kconfig writes "# ... is not set" and hides the battery leaf.
    BOARD_ADC: "n",
}
TRIM_TARGETS = {
    "env_display_node": {
        "manifest": "products/env_display_node/product.json", "features": ("iot_kit", "ui"),
        "amend": "products/env_display_node/amend", "user_defaults": ENV_USER_DEFAULTS,
        "source": "products/env_display_node/main/app_main.cc",
        "config_on": {**COMPACT_4M_CONFIG, **DEFAULT_CLOUD_CHANNELS, "CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT": "y",
                      "CONFIG_RODAKOS_IOT_DRIVER_AHT20": "y", "CONFIG_RODAKOS_IOT_DRIVER_SHT3X": "y",
                      "CONFIG_RODAKOS_IOT_STATUS_LED": "y"},
        # The Env user defaults drop the SSD1306 pair, ActuatorHub, the relay and the four extra fonts.
        "config_off": ("CONFIG_SPIRAM", "CONFIG_RODAKOS_UI_CJK_FONT", "CONFIG_RODAKOS_IOT_DRIVER_RELAY",
                       "CONFIG_RODAKOS_IOT_DRIVER_SSD1306", "CONFIG_RODAKOS_IOT_ACTUATOR_HUB", *ENV_OFF_FONTS),
        "symbols": (r"^lv_init$", r"^rodakos::ParseAht20Frame\(", r"^rodakos::ParseSht3xFrame\("),
        "apps": (), "jpeg_context": None,
    },
    "ci_mid_ui_apps_probe": {
        "manifest": f"{PROBE_FIXTURES}/mid_ui_apps_probe/product.json", "features": ("ui", "apps"),
        "amend": None, "user_defaults": ENV_USER_DEFAULTS,
        "source": f"{PROBE_FIXTURES}/mid_ui_apps_probe/main/app_main.cc",
        # All fourteen app leaves keep their default y; the shared Env defaults drop the four extra fonts.
        "config_on": {**COMPACT_4M_CONFIG, **DEFAULT_CLOUD_CHANNELS, **{leaf: "y" for leaf in ALL_APP_LEAF_APPS}},
        "config_off": ("CONFIG_SPIRAM", "CONFIG_RODAKOS_UI_CJK_FONT", *ENV_OFF_FONTS, *RTC_MBEDTLS_OPTIONS),
        "symbols": (r"^RegisterRodakBuiltInApps\(PhoneAppRegistry&\)$", r"^PhoneAppRegistry::Finalize\(\)$"),
        "apps": RETAINED_MID_APPS, "jpeg_context": None,
    },
    "ci_rtc_display_probe": {
        "manifest": f"{PROBE_FIXTURES}/rtc_display_probe/product.json", "features": ("jpeg_alloc", "rtc", "ui"),
        "amend": None, "user_defaults": f"{PROBE_FIXTURES}/rtc_display_probe/sdkconfig.defaults.user",
        "source": f"{PROBE_FIXTURES}/rtc_display_probe/main/app_main.cc",
        # The RTC probe's own defaults only drop CJK, so the lunar and logo fonts keep their default y.
        "config_on": {**COMPACT_4M_CONFIG, **DEFAULT_CLOUD_CHANNELS, **{option: "y" for option in RTC_MBEDTLS_OPTIONS},
                      **{font: "y" for font in ENV_OFF_FONTS}},
        "config_off": ("CONFIG_SPIRAM", "CONFIG_RODAKOS_UI_CJK_FONT"),
        "symbols": (
            r"^rodakos::DisplayService::DisplayService\(", r"^rodakos::DisplayService::~DisplayService\(\)$",
            r"^rodakos::DisplayService::CaptureJpeg\(", r"^rodakos::DisplayService::EncodeJpeg\(",
            r"^jpeg_enc_open$",
            r"^rodakos::WebRtcDisplayService::WebRtcDisplayService\(rodakos::DisplayService\*\)$",
            r"^rodakos::WebRtcDisplayService::~WebRtcDisplayService\(\)$",
            r"^rodakos::WebRtcDisplayService::HandleRemoteMessage\(",
            *(rf"^{prefix}jpeg_calloc{suffix}$" for prefix in ("", "__wrap_")
              for suffix in ("", "_inner", "_align", "_align_inner")),
        ),
        "apps": (), "jpeg_context": ("display-encoder", ["DisplayService::EncodeJpeg"]),
    },
    "ci_miniapp_sandbox_probe": {
        "manifest": "tests/miniapp_sandbox/idf_probe/product.json", "features": ("ui", "apps", "miniapp"),
        "amend": None, "user_defaults": "tests/miniapp_sandbox/idf_probe/sdkconfig.defaults.user",
        "source": "tests/miniapp_sandbox/idf_probe/main/app_main.cc",
        "config_on": {**COMPACT_4M_CONFIG, **DEFAULT_CLOUD_CHANNELS,
                      "CONFIG_SPIRAM": "y", "CONFIG_SPIRAM_MODE_OCT": "y",
                      **{leaf: "y" for leaf in ALL_APP_LEAF_APPS}},
        "config_off": ("CONFIG_RODAKOS_UI_CJK_FONT", *ENV_OFF_FONTS, *RTC_MBEDTLS_OPTIONS),
        "symbols": (
            r"^RegisterRodakBuiltInApps\(PhoneAppRegistry&\)$",
            r"^PhoneAppRegistry::Finalize\(\)$",
            r"^rodakos::MiniAppSandbox::LaunchFromSignedBundle\(",
            r"^rodakos::MiniAppSandbox::RequestEscapeTerminate\(\)$",
            r"^rodakos::MiniAppPhoneApp::OnCreate\(",
            r"^rodakos::VerifyMiniAppPackage\(",
            r"^wasm_runtime_full_init$",
            r"^wasm_runtime_terminate_exec_env$",
        ),
        "forbidden_symbols": (r"^aot_load_from_sections$", r"^jit_compile_module$"),
        "apps": RETAINED_MID_APPS, "jpeg_context": None,
    },
}
CI_PROBES = (
    ("ci_mid_ui_apps_probe", f"{PROBE_FIXTURES}/mid_ui_apps_probe"),
    ("ci_rtc_display_probe", f"{PROBE_FIXTURES}/rtc_display_probe"),
    ("ci_miniapp_sandbox_probe", "tests/miniapp_sandbox/idf_probe"),
)
# Root-gate recipes the real root CMakeLists.txt refuses before project(); each must still be in
# the D2 fixture with its stable root_gate text.
PRE_PROJECT_NEGATIVE_CASES = ("apps_without_ui", "appearance_without_ui", "motion_without_ui",
                              "rtc_display_without_jpeg", "rtc_without_transport", "unknown_feature")
# Root-gate recipes this CI keeps in its own table, independent of the D2 fixture (whose module
# prerequisite cases deliberately carry no root_gate): each names the board whose chip the rule
# reads, the IDF_TARGET the environment holds, and the exact root diagnostic. Every recipe satisfies
# all rules before the one it violates, so a different first failure cannot stand in for it; the
# two priority cases hold two violations and expect the earlier rule's text.
CHIP_BOARDS = {"rymcu_esp32_devkitc": "esp32", "rymcu_esp32c3_devkitm_1": "esp32c3",
               "rymcu_esp32s3_devkitc_1": "esp32s3", "rymcu_bigsmart": "esp32s3"}
STAGE_A_CI_NEGATIVE_CASES = (
    {"name": "voice_without_audio", "board": PROBE_BOARD, "features": ["voice"],
     "root_gate": "RodakOS Stage A feature 'voice' requires 'audio'"},
    {"name": "camera_without_jpeg", "board": PROBE_BOARD, "features": ["camera"],
     "root_gate": "RodakOS Stage A feature 'camera' requires 'jpeg_alloc'"},
    {"name": "camera_with_audio_without_jpeg", "board": PROBE_BOARD, "features": ["audio", "camera"],
     "root_gate": "RodakOS Stage A feature 'camera' requires 'jpeg_alloc'"},
    {"name": "usb_msc_without_storage", "board": PROBE_BOARD, "features": ["usb_msc"],
     "root_gate": "RodakOS Stage A feature 'usb_msc' requires 'storage'"},
    {"name": "usb_msc_without_otg_c3", "board": "rymcu_esp32c3_devkitm_1", "features": ["storage", "usb_msc"],
     "root_gate": "RodakOS Stage A feature 'usb_msc' requires a chip with USB OTG; 'esp32c3' has none"},
    {"name": "usb_msc_without_otg_esp32", "board": "rymcu_esp32_devkitc", "features": ["storage", "usb_msc"],
     "root_gate": "RodakOS Stage A feature 'usb_msc' requires a chip with USB OTG; 'esp32' has none"},
    {"name": "audio_without_psram_c3", "board": "rymcu_esp32c3_devkitm_1", "features": ["audio"],
     "root_gate": "RodakOS Stage A feature 'audio' requires a chip that supports PSRAM; 'esp32c3' has none"},
    {"name": "appearance_without_psram_c3", "board": "rymcu_esp32c3_devkitm_1", "features": ["ui", "appearance"],
     "root_gate": "RodakOS Stage A feature 'appearance' requires a chip that supports PSRAM; 'esp32c3' has none"},
    {"name": "jpeg_alloc_not_esp32s3", "board": "rymcu_esp32_devkitc", "features": ["jpeg_alloc"],
     "root_gate": "RodakOS Stage A feature 'jpeg_alloc' is restricted to esp32s3, the only target its managed "
                  "components and ABI resolve for; board 'rymcu_esp32_devkitc' chip 'esp32' is not supported"},
    {"name": "environment_target_mismatch", "board": "rymcu_esp32_devkitc", "features": ["iot_kit"],
     "idf_target": "esp32s3",
     "root_gate": "IDF_TARGET 'esp32s3' from the environment does not match board 'rymcu_esp32_devkitc' chip "
                  "'esp32'; unset it or select the board's chip"},
    {"name": "priority_prerequisite_before_chip", "board": "rymcu_esp32c3_devkitm_1", "features": ["voice"],
     "root_gate": "RodakOS Stage A feature 'voice' requires 'audio'"},
    {"name": "priority_chip_before_environment_target", "board": "rymcu_esp32_devkitc", "features": ["jpeg_alloc"],
     "idf_target": "esp32s3",
     "root_gate": "RodakOS Stage A feature 'jpeg_alloc' is restricted to esp32s3, the only target its managed "
                  "components and ABI resolve for; board 'rymcu_esp32_devkitc' chip 'esp32' is not supported"},
    {"name": "miniapp_without_ui_and_apps", "board": PROBE_BOARD, "features": ["miniapp"],
     "root_gate": "RodakOS Stage A feature 'miniapp' requires 'ui' and 'apps'"},
    {"name": "miniapp_without_apps", "board": PROBE_BOARD, "features": ["ui", "miniapp"],
     "root_gate": "RodakOS Stage A feature 'miniapp' requires 'apps'"},
    {"name": "miniapp_without_psram_c3", "board": "rymcu_esp32c3_devkitm_1",
     "features": ["ui", "apps", "miniapp"],
     "root_gate": "RodakOS Stage A feature 'miniapp' requires a chip that supports PSRAM; 'esp32c3' has none"},
)
# Paths a CI build may leave changed: the tracked configs are moved to evidence and regenerated,
# and the root lock may only change its manifest_hash (checked separately).
HYGIENE_REGENERATED = ("sdkconfig", "recovery/sdkconfig", "dependencies.lock")
HYGIENE_UNTRACKED_PREFIXES = ("firmware-ci-results/",)


def trim_fail(target, problems):
    require(not problems, f"Trim audit {target}: " + "; ".join(problems))


def forbidden_components(features):
    names = []
    for owners, members in STAGE_A_COMPONENT_RULES:
        if not any(feature in features for feature in owners):
            names.extend(members)
    return tuple(sorted(set(names)))


def component_spellings(name):
    """Every exact spelling under which the build graph or lock can name a component."""
    spellings = {name, f"idf::{name}"}
    if "__" in name:
        namespace, short = name.split("__", 1)
        spellings |= {f"{namespace}/{short}", short, f"idf::{short}"}
    return spellings


def board_device_spellings(name):
    """Every exact spelling of a board device, its Registry substitutes included."""
    return component_spellings(name) | set(BOARD_DEVICE_REGISTRY_SUBSTITUTES.get(name, ()))


def board_device_problems(board, names):
    """Board devices the selected board must keep, and those it must not resolve under any spelling."""
    names = set(names)
    kept = BOARDS_WITH_DEVICE_COMPONENTS.get(board, ())
    problems = [f"board {board} lacks board device component {name}" for name in kept if name not in names]
    problems.extend(f"board {board} resolved a Registry substitute for local board device component {name} as {hits}"
                    for name in kept
                    if (hits := sorted(set(BOARD_DEVICE_REGISTRY_SUBSTITUTES.get(name, ())) & names)))
    problems.extend(f"board {board} resolved board device component {name} as {hits}"
                    for name in BOARD_DEVICE_COMPONENTS
                    if name not in kept and (hits := sorted(board_device_spellings(name) & names)))
    return problems


def locked_component_names(lock_path):
    """Lock keys plus the build-component names the component manager gives them."""
    keys = set((_load_yaml(lock_path) or {}).get("dependencies") or {})
    return keys | {key.replace("/", "__") for key in keys}


def forbidden_component_hits(features, names):
    """Map each component a recipe forbids to its exact spellings among `names`."""
    names = set(names)
    return {name: hits for name in forbidden_components(features)
            if (hits := sorted(component_spellings(name) & names))}


def is_c_family_source(path):
    return Path(str(path)).suffix.lower() in (".c", ".cc", ".cpp", ".cxx", ".c++")


def basename(path):
    return path_parts(path)[-1] if path_parts(path) else ""


def parse_sdkconfig(text):
    values = {}
    for line in text.splitlines():
        if match := re.fullmatch(r"(CONFIG_[A-Za-z0-9_]+)=(.*)", line):
            values[match.group(1)] = match.group(2)
        elif match := re.fullmatch(r"# (CONFIG_[A-Za-z0-9_]+) is not set", line):
            values[match.group(1)] = "n"
    return values


def parse_cmake_cache(text):
    return {match.group(1): match.group(2)
            for match in re.finditer(r"^([A-Za-z0-9_]+):[A-Z]+=(.*)$", text, re.M)}


def parse_defined_symbols(text):
    symbols = {}
    for line in text.splitlines():
        parts = line.split(maxsplit=2)
        if len(parts) == 3 and re.fullmatch(r"[0-9a-fA-F]+", parts[0]) and parts[1] != "U":
            symbols.setdefault(parts[2], parts[1])
    return symbols


NINJA_DEPS_HEADER = re.compile(r"^(\S.*?): #deps (\d+)\b(?:.*\((VALID|STALE)\)\s*$)?")


def parse_ninja_dep_records(text):
    """`ninja -t deps` as {object: [dependencies]}, plus records whose listing disagrees with #deps."""
    records, declared, current, malformed = {}, {}, None, []
    for line in text.splitlines():
        if not line.strip():
            continue
        if line[0].isspace():
            if current is None:
                malformed.append(f"dependency line outside a record: {line.strip()}")
            else:
                records[current].append(line.strip())
        elif match := NINJA_DEPS_HEADER.match(line):
            current = match.group(1).replace("\\", "/")
            if current in records:
                malformed.append(f"duplicate record {current}")
            records[current], declared[current] = [], int(match.group(2))
        else:
            current = None
            malformed.append(f"unrecognised record header: {line.strip()}")
    malformed += [f"{name} lists {len(deps)} of #deps {declared[name]}"
                  for name, deps in records.items() if len(deps) != declared[name]]
    return records, malformed


def parse_ninja_deps(text):
    return [dep for deps in parse_ninja_dep_records(text)[0].values() for dep in deps]


def parse_ninja_dep_states(text):
    """Ninja's own verdict per record: VALID only while the object exists and is no newer than the
    dependencies it recorded; a deleted or rebuilt-elsewhere object keeps its old listing as STALE."""
    return {match.group(1).replace("\\", "/"): match.group(3)
            for line in text.splitlines() if (match := NINJA_DEPS_HEADER.match(line))}


def _redirects(status):
    """A symlink, or any Windows reparse point such as a junction or mount point."""
    return stat.S_ISLNK(status.st_mode) or bool(getattr(status, "st_file_attributes", 0)
                                                & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def build_member(path, base, builds, directory=False):
    """Place `path` (relative to `base` unless absolute) inside the target build, walking its raw
    components as the OS resolves them, before any `..` is folded away.

    `builds` are the build directory's own spellings; only their components may be links. Any other
    link or junction on the way, `..` stepping back over a link, a missing entry or a non-directory,
    a non-directory in the middle, or a final path outside the build makes the path unusable. The
    final entry must be a directory when `directory` is set or when the raw text itself ends in a
    separator, `.` or `..`. Returns (key, problem): `key` is the path relative to the build with `/`
    separators ("" for the build itself), and `problem` is None, "missing" (the path or a directory
    on it does not exist) or why there is no key.
    """
    separators = os.sep + (os.altsep or "")
    directory = directory or re.split(f"[{re.escape(separators)}]", str(path))[-1] in ("", ".", "..")
    path = Path(path)
    if not path.is_absolute() and base is not None:
        path = Path(base) / path
    if not path.is_absolute():
        return None, "outside build"
    trusted = [tuple(os.path.normcase(part) for part in build.parts) for build in builds]
    current, absent = [path.parts[0]], False
    for part in path.parts[1:]:
        if part == "..":
            if absent or len(current) == 1:
                return None, "unresolvable"
            try:
                status = os.lstat(Path(*current))
            except OSError:
                return None, "unresolvable"
            if _redirects(status):
                return None, "redirected"
            if not stat.S_ISDIR(status.st_mode):
                return None, "not a directory"
            current.pop()
            continue
        if absent:
            current.append(part)
            continue
        # Every component already walked is a trusted build spelling or no link, so follow it here.
        if not os.path.isdir(Path(*current)):
            return None, "not a directory"
        current.append(part)
        spelled = tuple(os.path.normcase(part) for part in current)
        if any(build[:len(spelled)] == spelled for build in trusted):
            continue
        try:
            if _redirects(os.lstat(Path(*current))):
                return None, "redirected"
        except FileNotFoundError:
            absent = True
        except OSError:
            return None, "unresolvable"
    if directory and not absent and not os.path.isdir(Path(*current)):
        return None, "not a directory"
    spelled = tuple(os.path.normcase(part) for part in current)
    for build in trusted:
        if spelled[:len(build)] == build:
            return "/".join(current[len(build):]), "missing" if absent else None
    return None, "outside build"


def object_identity(key, status):
    """What one object of this build is, whichever legal spelling names it, once `key` has passed
    build_member: the (st_dev, st_ino) of an existing regular, unlinked file, or its build-relative
    path while it does not exist (`status` None). None when the entry exists but is not such a file
    or the OS reports no usable identity for it, so no spelling of it can be keyed at all."""
    if status is None:
        return ("path", os.path.normcase(key))
    if _redirects(status) or not stat.S_ISREG(status.st_mode):
        return None
    identity = (status.st_dev, status.st_ino)
    return ("file", *identity) if all(identity) else None


def compiled_object_facts(build_dir, commands, deps_text, root):
    """Tie every compile_commands entry to its own object file in this build and to the one Ninja
    record of that object, whichever relative or absolute spelling either side uses."""
    builds = list(dict.fromkeys((Path(build_dir).absolute(), Path(os.path.realpath(build_dir)))))
    build_dir = builds[-1]

    def rooted(path, base):
        path = Path(path) if Path(path).is_absolute() else Path(base) / path
        return relative_to_root(Path(os.path.normpath(path)), root)

    def member_status(key, problem):
        """(lstat or None, problem) of a build member that build_member placed."""
        if problem:
            return None, problem
        try:
            return os.lstat(Path(builds[0], key)), None
        except FileNotFoundError:
            return None, "missing"
        except OSError:
            return None, "unresolvable"

    raw_records, malformed = parse_ninja_dep_records(deps_text)
    raw_states = parse_ninja_dep_states(deps_text)
    # Ninja keys a record by its node path, relative to the directory it ran in or absolute; fold both
    # to the physical object in this build, and refuse several records folding onto one object.
    spellings = {}
    for name in raw_records:
        key, problem = build_member(name, builds[0], builds)
        if key and problem in (None, "missing"):
            status, problem = member_status(key, problem)
            identity = object_identity(key, status) if problem in (None, "missing") else None
            if identity is None:
                malformed.append(f"ninja record {name} names no confirmable object file")
            else:
                spellings.setdefault(identity, []).append(name)
    malformed += [f"{len(names)} ninja records name one object: {sorted(names)}"
                  for names in spellings.values() if len(names) > 1]
    keyed = {identity: names[0] for identity, names in spellings.items() if len(names) == 1}
    records = {name: [rooted(dep, build_dir) for dep in deps] for name, deps in raw_records.items()}
    sources, objects, claimed = [], [], {}
    for command in commands:
        source = Path(command["file"])
        source = source if source.is_absolute() else Path(command["directory"]) / source
        sources.append(relative_to_root(source.resolve(), root))
        output, located, record = command.get("output"), "unassociated", None
        # The compile directory is checked in its own right, even when the output is absolute.
        directory, problem = build_member(command["directory"], None, builds, directory=True)
        if directory is None or problem:
            located = f"directory {problem}"
        elif output:
            output, problem = build_member(output, command["directory"], builds)
            if not output:
                located, output = problem or "not a file", command["output"]
            else:
                status, problem = member_status(output, problem)
                # The object must be this build's own regular file: no link, and no second name
                # that another build or a copied tree could share.
                located = (problem or ("redirected" if _redirects(status) else "not a file"
                                       if not stat.S_ISREG(status.st_mode) else "hard-linked"
                                       if status.st_nlink > 1 else "present"))
                identity = object_identity(output, status) if problem in (None, "missing") else None
                if identity is None:
                    located = "identity unconfirmed" if located in ("present", "hard-linked") else located
                else:
                    claimed.setdefault(identity, (output, []))[1].append(rooted(source, command["directory"]))
                    record = keyed.get(identity)
        deps = records[record] if record else []
        # Ninja records the compiler's own spelling of the source, so compare it unresolved.
        objects.append({"output": output, "source": rooted(source, command["directory"]), "deps": len(deps),
                        "first_dep": deps[0] if deps else None, "object": located,
                        "dep_state": raw_states.get(record) if deps else None})
    return {"sources": sources, "objects": objects, "header_deps": [dep for deps in records.values() for dep in deps],
            "dep_record_count": len(records), "dep_malformed": malformed,
            "duplicate_objects": sorted(f"{output} <- {sorted(names)}"
                                        for output, names in claimed.values() if len(names) > 1)}


def app_partition_records(table):
    """Every app-type entry of a binary ESP partition table, in table order, never merged."""
    records = []
    for index in range(0, len(table) - 31, 32):
        magic, kind, subtype, offset, size, label = struct.unpack_from("<HBBII16s", table, index)
        if magic != 0x50AA:
            break
        if kind != 0:
            continue
        name = ("factory" if subtype == 0x00 else f"ota_{subtype - 0x10}" if 0x10 <= subtype <= 0x1F
                else "test" if subtype == 0x20 else f"app_{subtype:#04x}")
        records.append({"subtype": name, "label": label.split(b"\0", 1)[0].decode("ascii", "replace"),
                        "offset": offset, "size": size})
    return records


def app_partition_problems(records, image_bytes):
    """The app set must be exactly the approved ota_0/ota_1 pair; the image must fit each slot."""
    problems = []
    approved = {name: (offset, size) for name, offset, size in APPROVED_4M_APP_SLOTS}
    by_subtype = {}
    for record in records:
        by_subtype.setdefault(record["subtype"], []).append(record)
    for name, found in sorted(by_subtype.items()):
        if name not in approved:
            problems.append(f"unapproved app partition {name} at {[hex(r['offset']) for r in found]}")
        elif len(found) > 1:
            problems.append(f"app partition {name} appears {len(found)} times")
    for name, (offset, size) in approved.items():
        found = by_subtype.get(name, [])
        if not found:
            problems.append(f"partition {name} is missing, not the approved {offset:#x}/{size:#x} slot")
            continue
        for record in found:
            if (record["offset"], record["size"], record["label"]) != (offset, size, name):
                problems.append(f"partition {name} is {record['label']}@{record['offset']:#x}/{record['size']:#x}, "
                                f"not {name}@{offset:#x}/{size:#x}")
            elif image_bytes > record["size"]:
                problems.append(f"image {image_bytes} B exceeds {name} {record['size']} B")
    return problems


def path_parts(path):
    return [part.lower() for part in re.split(r"[\\/]+", str(path)) if part]


def relative_to_root(path, root):
    text = str(path).replace("\\", "/")
    base = str(root).replace("\\", "/").rstrip("/") + "/"
    return text[len(base):] if text.lower().startswith(base.lower()) else text


def amend_hash(directory):
    """generate_board_config.ps1 Get-AmendDirectoryHash, with this host's line terminator."""
    if directory is None:
        return "none"
    directory = Path(directory).resolve()
    files = sorted((path for path in directory.rglob("*") if path.is_file()), key=lambda p: str(p).casefold())
    listing = "".join(f"{path.relative_to(directory).as_posix()}:{digest(path)}{os.linesep}" for path in files)
    return hashlib.sha256(listing.encode("utf-8")).hexdigest()


def dependency_coverage_problems(facts):
    """Ninja's deps log must hold a non-empty VALID record, led by its own source, for every compiled
    C/C++ object, and that object must exist inside this target's build directory; assembly objects
    may legitimately have no depfile and are not required."""
    problems = []
    if facts["dep_malformed"]:
        problems.append(f"ninja deps log is malformed: {facts['dep_malformed'][:4]}")
    if not facts["dep_record_count"] or not facts["header_deps"]:
        problems.append("ninja deps log has no dependency records")
    objects = [obj for obj in facts["objects"] if is_c_family_source(obj["source"])]
    if not objects:
        problems.append("compile_commands.json has no C/C++ objects")
    missing = sorted(obj["output"] or obj["source"] for obj in objects if not obj["deps"])
    if missing:
        problems.append(f"{len(missing)} C/C++ objects have no ninja deps record: {missing[:6]}")
    absent = sorted(f"{obj['output'] or obj['source']} ({obj.get('object')})" for obj in objects
                    if obj.get("object") != "present")
    if absent:
        problems.append(f"{len(absent)} C/C++ objects are not files of this build directory: {absent[:6]}")
    stale = sorted(f"{obj['output']} ({obj.get('dep_state')})" for obj in objects
                   if obj["deps"] and obj.get("dep_state") != "VALID")
    if stale:
        problems.append(f"{len(stale)} C/C++ ninja deps records are not VALID for this build: {stale[:6]}")
    if facts["duplicate_objects"]:
        problems.append(f"compile_commands.json compiles several sources into one object: "
                        f"{facts['duplicate_objects'][:4]}")
    foreign = sorted(f"{obj['output']} <- {obj['first_dep']}" for obj in objects
                     if obj["deps"] and path_parts(obj["first_dep"]) != path_parts(obj["source"]))
    if foreign:
        problems.append(f"ninja deps records do not start at their compiled source: {foreign[:4]}")
    return problems


def unit_count_problems(label, unit, enabled, sources):
    """A unit compiles exactly once at its canonical path while enabled and nowhere otherwise; its
    basename identifies it under any directory."""
    hits = [source for source in sources if basename(source) == basename(unit)]
    expected = 1 if enabled else 0
    if len(hits) != expected:
        return [f"{label} translation unit {unit} compiled {len(hits)} times, expected {expected}"
                + (f" (at {sorted(hits)[:4]})" if hits else "")]
    if hits and path_parts(hits[0]) != path_parts(unit):
        return [f"{label} translation unit {unit} compiled from {hits[0]}"]
    return []


def registered_apps(symbols):
    return sorted(match.group(1) for name, kind in symbols.items()
                  if kind in "TtWw" and (match := APP_REGISTRATION.match(name)))


def stage_b_leaf_active(leaf, features, components, config, owners):
    if config.get(leaf) != "y" or owners[leaf] not in components:
        return False
    req_features, req_leaves = STAGE_B_LEAF_PREREQUISITES.get(leaf, ((), ()))
    return (all(feature in features for feature in req_features)
            and all(config.get(other) == "y" and owners[other] in components for other in req_leaves))


def stage_b_problems(features, components, config, sources, symbols):
    """Stage B as resolved: owners, orphans and the ADC pairing in the actual sdkconfig, then the leaf
    and cloud translation units each resolved leaf or Stage A feature selects, and the ELF definitions
    a trimmed leaf may not leave behind. A leaf that is on requires no definition, because the linker
    may legitimately collect an unused unit."""
    components, problems, owned, owners = set(components), [], set(), {}
    for prefix, owner, leaves in STAGE_B_OWNERS:
        names = sorted(name for name in config if name.startswith(prefix))
        owned.update(names)
        owners.update({leaf: owner for leaf in leaves})
        if owner in components:
            missing = [leaf for leaf in leaves if leaf not in config]
            if missing:
                problems.append(f"Stage B owner {owner} is built but {missing} are not in the resolved sdkconfig")
        elif names:
            problems.append(f"Stage B symbols {names[:4]} are resolved without their owner {owner}")
    orphans = sorted(name for name in config if name.startswith("CONFIG_RODAKOS_") and name not in owned)
    if orphans:
        problems.append(f"resolved {orphans[:4]} have no Stage B owner")
    # Every owned switch is a Kconfig bool, written as y or as "# ... is not set" (parsed as n).
    invalid = sorted(f"{leaf}={config[leaf]!r}" for leaf in [*owners, BATTERY_ADC]
                     if leaf in config and config[leaf] not in ("y", "n"))
    if invalid:
        problems.append(f"Stage B switches {invalid[:4]} are not resolved as y or n")
    # The battery leaf depends on Board Manager ADC: Kconfig resolves it, y or n, exactly while ADC is y.
    adc = config.get(BOARD_ADC)
    if adc == "y" and BATTERY_ADC not in config:
        problems.append("Board Manager ADC is on but CONFIG_RODAKOS_BATTERY_ADC is not resolved")
    if config.get(BATTERY_ADC) == "y" and adc != "y":
        problems.append("CONFIG_RODAKOS_BATTERY_ADC is on without CONFIG_ESP_BOARD_PERIPH_ADC_SUPPORT")
    elif BATTERY_ADC in config and adc == "n":
        problems.append(f"{BATTERY_ADC}={config[BATTERY_ADC]!r} is resolved although Board Manager ADC is n")

    def forbid(label, patterns):
        for pattern in patterns:
            hits = sorted(name for name in symbols if re.search(pattern, name))
            if hits:
                problems.append(f"ELF defines {pattern} without {label}: {hits[:4]}")

    leaf_on = {leaf: stage_b_leaf_active(leaf, features, components, config, owners)
               for leaf in STAGE_B_LEAF_UNITS}
    for leaf, (units, patterns) in STAGE_B_LEAF_UNITS.items():
        for unit in units:
            problems.extend(unit_count_problems(f"Stage B {leaf}", unit, leaf_on[leaf], sources))
        if not leaf_on[leaf]:
            forbid(leaf, patterns)
    for label, req_features, req_leaves, units, patterns in CROSS_COMPONENT_STAGE_B_UNITS:
        enabled = (all(feature in features for feature in req_features)
                   and all(config.get(leaf) == "y" and owners[leaf] in components for leaf in req_leaves))
        for unit in units:
            problems.extend(unit_count_problems(label, unit, enabled, sources))
        if not enabled:
            forbid(label, patterns)
    for owners_of_unit, units, patterns in CLOUD_FEATURE_UNITS:
        enabled = any(feature in features for feature in owners_of_unit)
        label = "|".join(owners_of_unit)
        for unit in units:
            problems.extend(unit_count_problems(f"rodakos_cloud {label}", unit, enabled, sources))
        if not enabled:
            forbid(label, patterns)
    for unit in CLOUD_SHARED_UNITS:
        problems.extend(unit_count_problems("rodakos_cloud shared", unit, True, sources))
    if "rodakos_apps" in components:
        known = set(ALL_APP_LEAF_APPS.values()) | set(ALWAYS_REGISTERED_APPS)
        expected = sorted([*ALWAYS_REGISTERED_APPS,
                           *(app for leaf, app in ALL_APP_LEAF_APPS.items() if leaf_on[leaf])])
        found = [app for app in registered_apps(symbols) if app in known]
        if found != expected:
            problems.append(f"registered base apps {found} do not follow the resolved app leaves {expected}")
    return problems


def release_diag_problems(components, sources, symbols, header_deps=()):
    """Production OFF (`RODAKOS_RELEASE_TESTS=OFF`) builds must keep zero release-diagnostic or
    serial screen mirror components, translation units, header dependencies, or ELF definitions."""
    problems = []
    comp_hits = sorted(component_spellings(FORBIDDEN_RELEASE_DIAG_COMPONENT) & set(components))
    if comp_hits:
        problems.append(f"forbidden diagnostic component {FORBIDDEN_RELEASE_DIAG_COMPONENT} resolved as {comp_hits}")
    leaked_units = sorted({
        source for source in sources
        if FORBIDDEN_RELEASE_DIAG_COMPONENT in path_parts(source)
        or basename(source) in FORBIDDEN_RELEASE_DIAG_UNITS
    })
    if leaked_units:
        problems.append(f"release diagnostic sources compiled in production flavor: {leaked_units[:6]}")
    leaked_headers = sorted({
        dep for dep in header_deps
        if FORBIDDEN_RELEASE_DIAG_COMPONENT in path_parts(dep)
        or basename(dep) in FORBIDDEN_RELEASE_DIAG_HEADERS
    })
    if leaked_headers:
        problems.append(f"release diagnostic headers in production dependencies: {leaked_headers[:6]}")
    for pattern in FORBIDDEN_RELEASE_DIAG_SYMBOLS:
        hits = sorted(name for name in symbols if re.search(pattern, name))
        if hits:
            problems.append(f"ELF defines forbidden diagnostic symbol {pattern}: {hits[:4]}")
    return problems


def verify_trim_facts(target, spec, facts):
    """Check one trimmed build's collected facts against its recipe; report every violation."""
    features = set(spec["features"])
    disabled = [feature for feature in STAGE_A_FEATURES if feature not in features]
    problems = []
    manifest = facts["manifest"]
    if manifest.get("product") != target or sorted(manifest.get("features", [])) != sorted(features):
        problems.append(f"manifest identity {manifest.get('product')}/{manifest.get('features')} "
                        f"is not {target}/{sorted(features)}")
    for key, expected in facts["expected_cache"].items():
        if facts["cache"].get(key) != expected:
            problems.append(f"CMakeCache {key}={facts['cache'].get(key)!r}, expected {expected!r}")
    if facts["gen_board"] != PROBE_BOARD or facts["amend_stamp"] != facts["expected_cache"]["RODAKOS_AMEND_HASH"]:
        problems.append(f"Board Manager generated {facts['gen_board']!r} with amend stamp "
                        f"{facts['amend_stamp']!r}, not {PROBE_BOARD!r}/"
                        f"{facts['expected_cache']['RODAKOS_AMEND_HASH']!r}")
    defaults = facts["config_defaults"]
    if not defaults or not defaults[-1].lower().endswith(spec["user_defaults"].lower()):
        problems.append(f"last sdkconfig defaults layer {defaults[-1] if defaults else None!r} "
                        f"is not {spec['user_defaults']}")

    components = facts["components"]
    present = set(components) | {alias.removeprefix("idf::") for alias in facts["aliases"].values()}
    lock_names = set(facts["lock_names"])
    required = set(TRIM_CORE_COMPONENTS)
    for feature in features:
        required.update(TRIM_REQUIRED_COMPONENTS.get(feature, ()))
    missing = sorted(required - set(components))
    if missing:
        problems.append(f"BUILD_COMPONENTS lacks {missing}")
    for name, hits in forbidden_component_hits(features, present | lock_names).items():
        problems.append(f"forbidden component {name} resolved as {hits}")
    problems.extend(board_device_problems(PROBE_BOARD, present | lock_names))
    bad_aliases = sorted(name for name, alias in facts["aliases"].items() if alias != f"idf::{name}")
    if bad_aliases:
        problems.append(f"components with unexpected aliases {bad_aliases}")
    for name, (version, component_hash) in facts["lock_services"].items():
        if facts["root_lock_services"].get(name) != (version, component_hash):
            problems.append(f"isolated lock {name}@{version} differs from the tracked lock")

    config = facts["sdkconfig"]
    for key, expected in spec["config_on"].items():
        if config.get(key) != expected:
            problems.append(f"sdkconfig {key}={config.get(key)!r}, expected {expected!r}")
    for key in spec["config_off"]:
        if config.get(key, "n") != "n":
            problems.append(f"sdkconfig {key}={config[key]!r} must be off")

    sources = facts["sources"]
    if sources.count(spec["source"]) != 1:
        problems.append(f"{spec['source']} compiled {sources.count(spec['source'])} times, expected once")
    forbidden_dirs = {module for feature in disabled for module in STAGE_A_MODULE_DIRS[feature]}
    forbidden_names = set()
    for gate, units, headers in GATED_TRANSLATION_UNITS:
        enabled = all(feature in features for feature in gate)
        for unit in units:
            hits = [source for source in sources if basename(source) == basename(unit)]
            if len(hits) != (1 if enabled else 0):
                problems.append(f"{'+'.join(gate)} translation unit {unit} compiled {len(hits)} times, "
                                f"expected {1 if enabled else 0}" + (f" (at {sorted(hits)[:4]})" if hits else ""))
            elif hits and path_parts(hits[0]) != path_parts(unit):
                problems.append(f"{'+'.join(gate)} translation unit {unit} compiled from {hits[0]}")
        if not enabled:
            forbidden_names.update(basename(unit) for unit in units)
            forbidden_names.update(header.lower() for header in headers)
    leaked_units = sorted({source for source in sources if set(path_parts(source)) & forbidden_dirs})
    if leaked_units:
        problems.append(f"sources from disabled modules compiled: {leaked_units[:8]}")
    problems.extend(dependency_coverage_problems(facts))
    leaked_headers = sorted({dep for dep in facts["header_deps"]
                             if basename(dep) in forbidden_names or set(path_parts(dep)) & forbidden_dirs})
    if leaked_headers:
        problems.append(f"disabled headers in compiled dependencies: {leaked_headers[:8]}")

    symbols = facts["symbols"]
    for pattern in spec["symbols"]:
        if not any(re.search(pattern, name) for name in symbols):
            problems.append(f"ELF lacks a definition matching {pattern}")
    patterns = [pattern for feature in disabled for pattern in FORBIDDEN_FEATURE_SYMBOLS.get(feature, ())]
    if "CONFIG_SPIRAM" in spec["config_off"]:
        patterns.append(r"^esp_psram_get_size$")
    patterns.extend(spec.get("forbidden_symbols", ()))
    for pattern in patterns:
        hits = sorted(name for name in symbols if re.search(pattern, name))
        if hits:
            problems.append(f"ELF defines forbidden {pattern}: {hits[:4]}")
    # A built-in app the recipe does not register leaves no class definition, whether or not apps builds.
    for app, app_patterns in BUILT_IN_APP_SYMBOLS.items():
        if app not in spec["apps"]:
            hits = sorted(name for name in symbols if any(re.search(pattern, name) for pattern in app_patterns))
            if hits:
                problems.append(f"ELF defines built-in {app}App, which {target} does not register: {hits[:4]}")
    apps = registered_apps(symbols)
    if apps != sorted(spec["apps"]):
        problems.append(f"registered apps {apps} are not {sorted(spec['apps'])}")
    problems.extend(stage_b_problems(features, components, config, sources, symbols))
    problems.extend(release_diag_problems(present | lock_names, sources, symbols, facts["header_deps"]))

    problems.extend(app_partition_problems(facts["app_partitions"], facts["image_bytes"]))

    receipt = facts["jpeg_receipt"]
    if spec["jpeg_context"] is None:
        if receipt is not None:
            problems.append("screen-jpeg-linked.json exists without jpeg_alloc")
    else:
        context, callers = spec["jpeg_context"]
        receipt = receipt or {}
        retained = receipt.get("retained_callers")
        if not (receipt.get("success") is True and receipt.get("allocator_link_verified") is True
                and receipt.get("mode") == "linked-elf" and receipt.get("target") == "esp32s3"
                and receipt.get("idf_version_assertion") == "6.0.2"
                and receipt.get("scope_context") == context and receipt.get("scope_callers") == callers
                and receipt.get("elf_sha256") == facts["elf_sha256"]
                and isinstance(retained, dict) and "jpeg_enc_open" in retained):
            problems.append(f"POST_BUILD JPEG receipt is not a verified {context} audit of this ELF: "
                            f"{ {key: receipt.get(key) for key in ('success', 'scope_context', 'scope_callers', 'error')} }")
    trim_fail(target, problems)


def verify_bigsmart_stage_b(components, config, sources, symbols):
    """The default BigSmart recipe keeps every Stage B leaf at its default: all sixteen apps, the
    three fonts, the wake front end, both cloud channels and the battery leaf, under the same
    resolved-configuration, unit and ELF rules as the trimmed targets, and compiles every gated unit
    of its features (the shell and soft keyboard included) exactly once."""
    problems = stage_b_problems(BIGSMART_FEATURES, components, config, sources, symbols)
    problems.extend(release_diag_problems(components, sources, symbols))
    for gate, units, _ in GATED_TRANSLATION_UNITS:
        for unit in units:
            problems.extend(unit_count_problems("+".join(gate), unit,
                                                all(feature in BIGSMART_FEATURES for feature in gate), sources))
    problems.extend(f"sdkconfig {key}={config.get(key)!r}, expected {value!r}"
                    for key, value in BIGSMART_STAGE_B.items() if config.get(key) != value)
    apps = registered_apps(symbols)
    if apps != sorted(BIGSMART_DEFAULT_APPS):
        problems.append(f"registered apps {apps} are not the {len(BIGSMART_DEFAULT_APPS)} default apps")
    problems.extend(f"ELF lacks a definition matching {pattern}" for pattern in BIGSMART_STAGE_B_SYMBOLS
                    if not any(re.search(pattern, name) for name in symbols))
    require(not problems, "BigSmart Stage B: " + "; ".join(problems))
    return {"registeredApps": apps, "stageB": {key: config.get(key) for key in sorted(BIGSMART_STAGE_B)}}


def collect_trim_facts(build_dir, target, spec, *, iso_lock, root_lock):
    build_dir = Path(build_dir).resolve()
    project = json.loads((build_dir / "project_description.json").read_text(encoding="utf-8"))
    info = project.get("build_component_info", {})
    components = [name for name in project.get("build_components", []) if name]
    commands = json.loads((build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    ninja = shutil.which("ninja")
    require(ninja is not None, "ninja is required for the header-dependency audit")
    compiled = compiled_object_facts(build_dir, commands, run(ninja, "-C", build_dir, "-t", "deps", capture=True),
                                     ROOT.resolve())
    elf = build_dir / "rodakos.elf"
    nm_text = run(project["monitor_toolprefix"] + "nm", "-C", "--defined-only", elf, capture=True)
    lock = json.loads(json.dumps(_load_yaml(iso_lock)))
    services = {name: (entry["version"], entry["component_hash"])
                for name, entry in lock["dependencies"].items() if entry["source"]["type"] == "service"}
    for name, entry in lock["dependencies"].items():
        if entry["source"]["type"] == "service":
            validate_registry_source(name, entry["source"])
    receipt_path = build_dir / "screen-jpeg-linked.json"
    generated = ROOT / "components/gen_bmgr_codes"
    stamp = generated / ".rodakos_amend_hash"
    board_info = generated / "gen_board_info.c"
    board_match = re.search(r'\.name\s*=\s*"([^"]+)"', board_info.read_text(encoding="utf-8")) \
        if board_info.is_file() else None
    manifest_path = (ROOT / spec["manifest"]).resolve()
    expected_cache = {
        "RODAKOS_BOARD": PROBE_BOARD, "IDF_TARGET": "esp32s3", "RODAKOS_PRODUCT": target,
        "RODAKOS_AMEND_HASH": amend_hash(ROOT / spec["amend"] if spec["amend"] else None),
        "RODAKOS_DEPENDENCIES_LOCK": Path(iso_lock).as_posix(),
        "RODAKOS_HOME_HARDWARE_TEST_POPULATION": "OFF", "RODAKOS_RELEASE_TESTS": "OFF",
        "RODAKOS_CAMERA_TEST_PATTERN": "OFF", "RODAKOS_CAMERA_SENSOR_DIAGNOSTICS": "OFF",
        "RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS": "OFF", "RODAK_OTA_FAULT_INJECTION_PHASE": "",
    }
    cache = parse_cmake_cache((build_dir / "CMakeCache.txt").read_text(encoding="utf-8"))
    if "RODAKOS_PRODUCT_JSON" in cache or spec["manifest"].startswith((PROBE_FIXTURES + "/", "tests/")):
        expected_cache["RODAKOS_PRODUCT_JSON"] = manifest_path.as_posix()
        if "RODAKOS_PRODUCT_JSON" in cache:
            cache["RODAKOS_PRODUCT_JSON"] = Path(cache["RODAKOS_PRODUCT_JSON"]).resolve().as_posix()
    image = build_dir / "rodakos.bin"
    return {
        "manifest": json.loads(manifest_path.read_text(encoding="utf-8")),
        "cache": cache, "expected_cache": expected_cache,
        "gen_board": board_match.group(1) if board_match else None,
        "amend_stamp": stamp.read_text(encoding="utf-8").strip() if stamp.is_file() else None,
        "config_defaults": [entry.replace("\\", "/") for entry in project.get("config_defaults", "").split(";") if entry],
        "components": components, "empty_component_entries": project.get("build_components", []).count(""),
        "aliases": {name: info.get(name, {}).get("alias") for name in components},
        "lock_names": list(lock["dependencies"]), "lock_services": services,
        "root_lock_services": {name: (entry["version"], entry["component_hash"])
                               for name, entry in root_lock["dependencies"].items()
                               if entry["source"]["type"] == "service"},
        "sdkconfig": parse_sdkconfig((build_dir / "sdkconfig").read_text(encoding="utf-8")),
        **compiled,
        "symbols": parse_defined_symbols(nm_text), "symbols_text": nm_text,
        "app_partitions": app_partition_records((build_dir / "partition_table/partition-table.bin").read_bytes()),
        "image_bytes": image.stat().st_size, "image_sha256": digest(image), "elf_sha256": digest(elf),
        "jpeg_receipt": json.loads(receipt_path.read_text(encoding="utf-8")) if receipt_path.is_file() else None,
    }


def _load_yaml(path):
    from ruamel.yaml import YAML
    return YAML(typ="safe").load(Path(path).read_text(encoding="utf-8"))


def audit_trimmed_target(build_dir, target, *, iso_lock, root_lock, output):
    spec = TRIM_TARGETS[target]
    facts = collect_trim_facts(build_dir, target, spec, iso_lock=iso_lock, root_lock=root_lock)
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    (output / f"{target}-symbols.txt").write_text(facts["symbols_text"] + "\n", encoding="utf-8")
    if facts["jpeg_receipt"] is not None:
        shutil.copy2(Path(build_dir) / "screen-jpeg-linked.json", output / f"{target}-screen-jpeg-linked.json")
    verify_trim_facts(target, spec, facts)
    evidence = {
        # Facts collected from this run's own build directory; there is no replay or exemption path.
        "evidenceMode": "candidate-build",
        "target": target, "features": sorted(spec["features"]), "board": PROBE_BOARD,
        "amendHash": facts["expected_cache"]["RODAKOS_AMEND_HASH"],
        "buildComponentCount": len(facts["components"]), "emptyComponentEntries": facts["empty_component_entries"],
        "checkedForbiddenComponents": list(forbidden_components(spec["features"])),
        "sdkTransitiveKept": sorted(name for name in ("fatfs", "esp_driver_jpeg", "esp_hal_jpeg")
                                    if name in facts["components"]),
        "compiledSources": len(facts["sources"]), "headerDependencies": len(facts["header_deps"]),
        "ninjaDepRecords": facts["dep_record_count"],
        "validCompiledObjects": sum(1 for obj in facts["objects"]
                                    if obj["object"] == "present" and obj["dep_state"] == "VALID"),
        "objectsWithoutDeps": sorted(obj["source"] for obj in facts["objects"] if not obj["deps"]),
        "registeredApps": sorted(spec["apps"]), "imageBytes": facts["image_bytes"],
        "imageSha256": facts["image_sha256"], "elfSha256": facts["elf_sha256"],
        "appPartitions": [{**record, "free": record["size"] - facts["image_bytes"]}
                          for record in facts["app_partitions"]],
        "jpegContext": spec["jpeg_context"][0] if spec["jpeg_context"] else None,
    }
    write_json(output / f"{target}-trim-audit.json", evidence)
    return evidence, facts


def cross_negative_controls(facts_by_target):
    """Each target's real artifacts must fail every other recipe's audit on content, not identity."""
    results = {}
    for spec_name, spec in TRIM_TARGETS.items():
        for facts_name, facts in facts_by_target.items():
            if spec_name == facts_name:
                continue
            try:
                verify_trim_facts(spec_name, spec, facts)
            except RuntimeError as error:
                message = str(error)
                require(message.startswith(f"Trim audit {spec_name}: "), f"Unstable negative error: {message}")
                content = [problem for problem in message.split(": ", 1)[1].split("; ")
                           if not problem.startswith(TRIM_IDENTITY_PROBLEMS)]
                require(content, f"Negative control {facts_name} as {spec_name} failed only on identity")
                results[f"{spec_name}<-{facts_name}"] = content[:6]
                continue
            raise RuntimeError(f"Negative control: {facts_name} artifacts passed the {spec_name} audit")
    require(results, "No cross-target negative control ran")
    return results


def stage_a_negative_recipes():
    """The D2 fixture's six stable root recipes, then this CI's own dependency, chip and target table."""
    cases = {case["name"]: case for case in json.loads(
        (ROOT / PROBE_FIXTURES / "invalid_recipes.json").read_text(encoding="utf-8"))}
    recipes = []
    for name in PRE_PROJECT_NEGATIVE_CASES:
        require(name in cases and cases[name].get("root_gate"), f"D2 invalid recipe {name} lost its root_gate")
        recipes.append({"name": name, "board": PROBE_BOARD, "features": cases[name]["features"],
                        "root_gate": cases[name]["root_gate"], "exact": False})
    recipes.extend({**case, "exact": True} for case in STAGE_A_CI_NEGATIVE_CASES)
    names = [recipe["name"] for recipe in recipes]
    require(len(names) == len(set(names)), f"Duplicate Stage A negative recipe names: {names}")
    return recipes


CMAKE_ERROR_HEADER = re.compile(r"^CMake Error\b")
CMAKE_ERROR_AT = re.compile(r"^CMake Error at (?P<file>.+):(?P<line>\d+) \((?P<command>\w+)\):$")


def cmake_errors(output):
    """Each `CMake Error` block in configure output as (file, command, body): CMake indents a
    message body by two spaces, wraps it, and separates its paragraphs with blank lines. The body
    keeps every indented paragraph and ends only at an unindented line: its call stack, the next
    diagnostic or trailing context. A header without a location keeps file None."""
    errors, lines = [], output.splitlines()
    for index, line in enumerate(lines):
        if not CMAKE_ERROR_HEADER.match(line):
            continue
        located = CMAKE_ERROR_AT.match(line.rstrip())
        body = []
        for follow in lines[index + 1:]:
            if not follow.strip():
                continue
            if not follow.startswith("  "):
                break
            body.append(follow)
        errors.append((located["file"] if located else None, located["command"] if located else None,
                       " ".join(" ".join(body).split())))
    return errors


def root_gate_problem(returncode, output, root_gate, *, exact):
    """Why a Stage A negative recipe's configure output is not the root CMakeLists.txt refusing it
    with `root_gate`, or None. The run must fail with exactly one CMake error, raised by message()
    in the root CMakeLists.txt itself; its whitespace-normalized body must equal `root_gate`, or for
    the D2 fixture's stable fragments contain it. Text elsewhere (status lines, logs) never counts."""
    if returncode == 0:
        return "configure exited 0"
    errors = cmake_errors(output)
    if len(errors) != 1:
        return f"configure printed {len(errors)} CMake errors, expected exactly one"
    file, command, body = errors[0]
    if file != "CMakeLists.txt" or command != "message":
        return f"the CMake error is from {file!r} ({command}), not message() in the root CMakeLists.txt"
    expected = " ".join(root_gate.split())
    if (body != expected) if exact else (expected not in body):
        return f"the root CMake error is '{body}'"
    return None


def stage_a_negative_controls(output):
    """The real root CMakeLists.txt refuses each illegal recipe with its own stable message, before
    project(). Each recipe is a disposable manifest under build/stage-a-negative/, with IDF_TARGET
    set to its board's chip unless the case itself tests a mismatching environment target."""
    results = {}
    previous_target = os.environ.get("IDF_TARGET")
    try:
        for case in stage_a_negative_recipes():
            name = case["name"]
            work = ROOT / "build/stage-a-negative" / name
            if work.exists():
                shutil.rmtree(work)
            (work / "build").mkdir(parents=True)
            manifest = work / "product.json"
            write_json(manifest, {"product": "ci_invalid_recipe", "board": case["board"],
                                  "features": case["features"], "sources": ["main/app_main.cc"]})
            target = case.get("idf_target", CHIP_BOARDS[case["board"]])
            os.environ["IDF_TARGET"] = target
            build_dir = (work / "build").as_posix()
            command = ["idf.py", "-B", build_dir, f"-DSDKCONFIG={build_dir}/sdkconfig",
                       f"-DRODAKOS_DEPENDENCIES_LOCK={build_dir}/dependencies.lock",
                       f"-DRODAKOS_PRODUCT_JSON={manifest.as_posix()}", "reconfigure"]
            print(f"+ IDF_TARGET={target} " + " ".join(command), flush=True)
            result = subprocess.run(command, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (output / f"stage-a-negative-{name}.log").write_text(result.stdout, encoding="utf-8")
            problem = root_gate_problem(result.returncode, result.stdout, case["root_gate"], exact=case["exact"])
            require(problem is None,
                    f"Stage A negative {name} did not fail with '{case['root_gate']}' (exit {result.returncode}): "
                    f"{problem}; see stage-a-negative-{name}.log")
            results[name] = {"board": case["board"], "idfTarget": target, "features": case["features"],
                             "exit": result.returncode, "rootGate": case["root_gate"],
                             "match": "exact" if case["exact"] else "fragment"}
    finally:
        if previous_target is None:
            os.environ.pop("IDF_TARGET", None)
        else:
            os.environ["IDF_TARGET"] = previous_target
    return results


def classify_worktree_status(entries):
    """Split `git status --porcelain=v1 -z` entries into allowed and unexpected changes."""
    allowed, unexpected = [], []
    for entry in entries:
        code, path = entry[:2], entry[3:]
        if code == "??":
            (allowed if path.startswith(HYGIENE_UNTRACKED_PREFIXES) else unexpected).append(entry)
        elif code.strip() in ("M", "D") and path in HYGIENE_REGENERATED:
            allowed.append(entry)
        else:
            unexpected.append(entry)
    return allowed, unexpected


def worktree_hygiene(original_lock, output):
    raw = subprocess.run(["git", "status", "--porcelain=v1", "-z", "--untracked-files=all"], cwd=ROOT,
                         check=True, stdout=subprocess.PIPE).stdout.decode("utf-8", "replace")
    entries = [entry for entry in raw.split("\0") if entry]
    allowed, unexpected = classify_worktree_status(entries)
    lock_path = ROOT / "dependencies.lock"
    if any(entry[3:] == "dependencies.lock" for entry in allowed):
        current = _load_yaml(lock_path) if lock_path.is_file() else {}
        if {k: v for k, v in current.items() if k != "manifest_hash"} != \
                {k: v for k, v in original_lock.items() if k != "manifest_hash"}:
            unexpected.append(" M dependencies.lock (graph changed beyond manifest_hash)")
    report = {"allowed": allowed, "unexpected": unexpected,
              "regeneratedPolicy": list(HYGIENE_REGENERATED), "untrackedPolicy": list(HYGIENE_UNTRACKED_PREFIXES)}
    write_json(output / "worktree-hygiene.json", report)
    for entry in allowed:
        if entry[3:] in ("sdkconfig", "recovery/sdkconfig") and entry[:2].strip() == "M":
            diff = subprocess.run(["git", "diff", "--", entry[3:]], cwd=ROOT, check=True, text=True,
                                  stdout=subprocess.PIPE).stdout
            (output / ("transient-" + entry[3:].replace("/", "-") + ".diff")).write_text(diff, encoding="utf-8")
    print("Worktree hygiene: allowed=" + json.dumps(allowed) + " unexpected=" + json.dumps(unexpected), flush=True)
    require(not unexpected, f"Worktree hygiene failed; unexpected changes: {unexpected}")
    return report


def generate_board(board_name, chip, amend_dir=None):
    """Regenerate the checkout-shared gen_bmgr_codes for one target, as generate_board_config.ps1."""
    board_dir = ROOT / BOARD_COMPONENT / "boards/rymcu" / board_name
    gen_dir = ROOT / "components/gen_bmgr_codes"
    if gen_dir.exists():
        shutil.rmtree(gen_dir)
    os.environ["IDF_EXTRA_ACTIONS_PATH"] = str(ROOT / "components/esp_board_manager")
    os.environ["IDF_TARGET"] = chip
    command = ["idf.py", "bmgr", "-b", board_name, "-c", board_dir]
    if amend_dir:
        command.extend(["-a", ROOT / amend_dir])
    for _ in range(2):
        run(*command)
        normalize_board_paths(ROOT, expected_board=board_name)
    stamp = amend_hash(ROOT / amend_dir if amend_dir else None)
    (gen_dir / ".rodakos_amend_hash").write_text(stamp + "\n", encoding="utf-8", newline="\n")
    return stamp


def verify_headless_build_components(build_components, board_name):
    require(isinstance(build_components, list) and len(build_components) > 0,
            f"Missing build_components for headless board {board_name}")
    offending = [
        comp for comp in build_components
        if any(token in comp.lower() for token in HEADLESS_FORBIDDEN_COMPONENT_TOKENS)
    ]
    require(not offending,
            f"Headless board {board_name} pulled forbidden heavy UI/media components: {offending}")
    leaked = [name for name in BOARD_DEVICE_COMPONENTS if board_device_spellings(name) & set(build_components)]
    require(not leaked, f"Headless board {board_name} pulled board device components: {leaked}")
    diag_leaked = sorted(component_spellings(FORBIDDEN_RELEASE_DIAG_COMPONENT) & set(build_components))
    require(not diag_leaked,
            f"Headless board {board_name} pulled release diagnostic component: {diag_leaked}")
    for required in ("rodakos_core", "rodakos_cloud", "rodakos_iot_kit", "main"):
        require(required in build_components,
                f"Headless board {board_name} is missing mandatory component {required}")


def inspect_headless_build(build_dir, board_name, expected_chip, idf, output):
    build_dir, output = Path(build_dir).resolve(), Path(output)
    desc_path = build_dir / "project_description.json"
    require(desc_path.is_file(), f"Headless project_description.json missing for {board_name}")
    project = json.loads(desc_path.read_text(encoding="utf-8"))
    require(project.get("target") == expected_chip,
            f"Headless target mismatch for {board_name}: {project.get('target')} != {expected_chip}")
    normal_flavor(build_dir, main=True)
    verify_headless_build_components(project.get("build_components"), board_name)
    partition = build_dir / "partition_table/partition-table.bin"
    image = build_dir / "rodakos.bin"
    require(partition.is_file() and image.is_file(), f"Headless binary missing for {board_name}")
    run(sys.executable, idf / "components/partition_table/check_sizes.py", "partition",
        "--type", "app", "--subtype", "ota_0", partition, image)
    image_size = image.stat().st_size
    require(image_size <= PARTITION_4M_OTA0_MAX_BYTES,
            f"Headless image {board_name} exceeds 4 MiB ota_0 slot: {image_size} > {PARTITION_4M_OTA0_MAX_BYTES}")
    verify_normal_image(image)
    iso_lock = build_dir / "dependencies.lock"
    require(iso_lock.is_file(), f"Headless isolated dependencies.lock missing for {board_name}")
    locked = locked_component_names(iso_lock)
    leaked = sorted(hit for name in BOARD_DEVICE_COMPONENTS for hit in board_device_spellings(name) & locked)
    require(not leaked, f"Headless board {board_name} locked board device components: {leaked}")
    output.mkdir(parents=True, exist_ok=True)
    shutil.copy2(desc_path, output / f"{board_name}-project_description.json")
    return {
        "board": board_name,
        "target": expected_chip,
        "buildComponentCount": len(project["build_components"]),
        "bytes": image_size,
        "ota0MaxBytes": PARTITION_4M_OTA0_MAX_BYTES,
        "sha256": digest(image),
    }


def verify_generated_product_bindings(product_name, bindings, output):
    if not bindings:
        return []
    gen_dir = ROOT / "components/gen_bmgr_codes"
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    verified = []
    for filename, tokens in bindings:
        path = gen_dir / filename
        require(path.is_file(),
                f"Product {product_name} missing generated Board Manager file: {filename}")
        text = path.read_text(encoding="utf-8")
        missing = [token for token in tokens if token not in text]
        require(not missing,
                f"Product {product_name} generated {filename} missing expected bindings: {missing}")
        verified.append(filename)
        if filename.endswith(".h"):
            shutil.copy2(path, output / f"{product_name}-{path.stem}.txt")
    return verified


def audit_headless_product_sdkconfig(product_name, sdkconfig_path, spec):
    config = parse_sdkconfig(Path(sdkconfig_path).read_text(encoding="utf-8"))
    for key, expected in spec.get("config_on", {}).items():
        require(config.get(key) == expected,
                f"Headless product {product_name} expected {key}={expected}, got {config.get(key)!r}")
    for key in spec.get("config_off", ()):
        require(config.get(key) != "y",
                f"Headless product {product_name} unexpectedly enabled {key}=y")


def inspect_hybrid_product_build(build_dir, product_name, board_name, expected_chip, idf, output):
    build_dir, output = Path(build_dir).resolve(), Path(output)
    desc_path = build_dir / "project_description.json"
    sdkconfig_path = build_dir / "sdkconfig"
    require(desc_path.is_file() and sdkconfig_path.is_file(),
            f"Hybrid product project_description.json/sdkconfig missing for {product_name}")
    project = json.loads(desc_path.read_text(encoding="utf-8"))
    require(project.get("target") == expected_chip,
            f"Hybrid target mismatch for {product_name}: {project.get('target')} != {expected_chip}")
    normal_flavor(build_dir, main=True)
    sdkconfig_text = sdkconfig_path.read_text(encoding="utf-8")
    require("CONFIG_SPIRAM=y" not in sdkconfig_text.splitlines(),
            f"Hybrid 4 MiB no-PSRAM product {product_name} unexpectedly enabled CONFIG_SPIRAM")
    require("CONFIG_RODAKOS_UI_CJK_FONT=y" not in sdkconfig_text.splitlines(),
            f"Hybrid 4 MiB product {product_name} unexpectedly enabled CONFIG_RODAKOS_UI_CJK_FONT")

    build_components = project.get("build_components")
    require(isinstance(build_components, list) and len(build_components) > 0,
            f"Missing build_components for hybrid product {product_name}")
    for required in HYBRID_ENV_DISPLAY_REQUIRED_COMPONENTS:
        require(required in build_components,
                f"Hybrid product {product_name} is missing required component {required}")
    # Same exact-name rules as the trim audit: an SDK member or an unrelated name that merely
    # contains a module's text is not that module.
    info = project.get("build_component_info", {})
    names = set(build_components) | {info.get(name, {}).get("alias") for name in build_components} - {None}
    offending = forbidden_component_hits(TRIM_TARGETS[product_name]["features"], names)
    require(not offending,
            f"Hybrid product {product_name} pulled forbidden media/voice/storage components: {offending}")
    devices = board_device_problems(board_name, names)
    require(not devices, f"Hybrid product {product_name}: " + "; ".join(devices))

    partition = build_dir / "partition_table/partition-table.bin"
    image = build_dir / "rodakos.bin"
    require(partition.is_file() and image.is_file(), f"Hybrid binary missing for {product_name}")
    run(sys.executable, idf / "components/partition_table/check_sizes.py", "partition",
        "--type", "app", "--subtype", "ota_0", partition, image)
    image_size = image.stat().st_size
    require(image_size <= PARTITION_4M_OTA0_MAX_BYTES,
            f"Hybrid product {product_name} exceeds 4 MiB ota_0 slot: {image_size} > {PARTITION_4M_OTA0_MAX_BYTES}")
    verify_normal_image(image)
    output.mkdir(parents=True, exist_ok=True)
    shutil.copy2(desc_path, output / f"{product_name}-project_description.json")
    shutil.copy2(sdkconfig_path, output / f"{product_name}-sdkconfig.txt")
    return {
        "product": product_name,
        "board": board_name,
        "target": expected_chip,
        "buildComponentCount": len(build_components),
        "bytes": image_size,
        "ota0MaxBytes": PARTITION_4M_OTA0_MAX_BYTES,
        "sha256": digest(image),
    }


def normalize_board_paths(root, expected_board="rymcu_bigsmart"):
    # Same substitutions as fix_gen_paths.ps1; only generated files are changed.
    generated = root / "components/gen_bmgr_codes"
    root_posix = root.as_posix()
    board = (root / BOARD_COMPONENT).as_posix()
    for name in ("idf_component.yml", "CMakeLists.txt"):
        path = generated / name
        text = path.read_text(encoding="utf-8-sig")
        if name.endswith(".yml"):
            text = text.replace(board, "../rodakos_hal_boards")
            text = text.replace(root_posix, "../..")
        else:
            text = text.replace(board, "${CMAKE_SOURCE_DIR}/components/rodakos_hal_boards")
            text = text.replace(root_posix, "${CMAKE_SOURCE_DIR}")
            text = re.sub(
                r'(?m)^(\s*SRC_DIRS\s+"\.")(?:\s+"(?:\.\./rodakos_hal_boards|\$\{CMAKE_SOURCE_DIR\}/components/rodakos_hal_boards)/boards/[^"]+")+\s*$',
                r"\1",
                text,
            )
        require(root_posix not in text and "brookesia_hal_boards" not in text,
                f"Generated Board Manager path is not portable: {name}")
        path.write_text(text, encoding="utf-8", newline="\n")
    for aux_name in ("Kconfig.projbuild", "board_manager.defaults"):
        aux_path = generated / aux_name
        if aux_path.is_file():
            aux_text = aux_path.read_text(encoding="utf-8-sig").replace(root_posix, ".")
            aux_path.write_text(aux_text, encoding="utf-8", newline="\n")
    require(f"Selected Board: {expected_board}" in (generated / "CMakeLists.txt").read_text(),
            f"Generated Board Manager target is not {expected_board}")


def verify_normal_image(image):
    data = image.read_bytes()
    for marker in (HOME_MARKER, FAULT_MARKER, QEMU_SMOKE_MARKER, *MIRROR_MARKERS):
        require(marker not in data, f"Test marker {marker.decode()} in normal image {image}")


def normal_flavor(build, *, main):
    cache = (build / "CMakeCache.txt").read_text()
    options = ("RODAKOS_HOME_HARDWARE_TEST_POPULATION", "RODAKOS_RELEASE_TESTS", "RODAKOS_QEMU_SMOKE") if main else ()
    for option in options:
        require(re.search(rf"^{option}:BOOL=OFF$", cache, re.M), f"Unexpected build flavor: {option}")
    require(re.search(r"^RODAK_OTA_FAULT_INJECTION_PHASE:STRING=$", cache, re.M),
            "Fault injection is not explicitly disabled")


def inspect_camera_teardown(build, config, commands, output):
    """Retain this feature's actual compile inputs alongside the linked-ELF gate."""
    build, config, output = Path(build).resolve(), Path(config).resolve(), Path(output)
    require(config.is_file(), "Camera diagnostics sdkconfig is missing")
    config_text = config.read_text()
    for setting in ('CONFIG_IDF_TARGET="esp32s3"', 'CONFIG_IDF_TARGET_ESP32S3=y',
                    'CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND=y'):
        require(setting in config_text.splitlines(), f"Camera diagnostics configuration missing {setting}")
    original_sources = [
        ROOT / "managed_components/espressif__esp_video/src/device/esp_video_device_common.c",
        ROOT / "managed_components/espressif__esp_cam_sensor/src/driver_dvp/esp_cam_ctlr_dvp_cam.c",
    ]
    paths = [ROOT / "rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc",
             ROOT / "rodakos_modules/rodakos_camera/phone_os/camera_service.cc",
             build / "rodak_patches/camera_teardown/esp_video_device_common.c",
             build / "rodak_patches/camera_teardown/esp_cam_ctlr_dvp_cam.c"]

    def source_path(command):
        source = Path(command["file"])
        return (source if source.is_absolute() else Path(command["directory"]) / source).resolve()

    compiled = [source_path(command) for command in commands]
    require(all(path.resolve() not in compiled for path in original_sources),
            "Camera managed source compiled instead of the reviewed overlay")
    responses = {}

    def expand(arguments, directory, stack=()):
        expanded = []
        for argument in arguments:
            if not argument.startswith("@"):
                expanded.append(argument)
                continue
            response = Path(argument[1:])
            response = (response if response.is_absolute() else directory / response).resolve()
            require(response.is_relative_to(build) and response.is_file(),
                    "Camera response file must exist within this build directory")
            require(response not in stack and len(stack) < 4, "Camera response cycle/depth refused")
            require(response.stat().st_size <= 65536, "Camera response file is unexpectedly large")
            text = response.read_text(encoding="utf-8")
            responses[response.relative_to(ROOT.resolve()).as_posix()] = {
                "sha256": digest(response), "text": text}
            expanded.extend(expand(shlex.split(text), directory, (*stack, response)))
        return expanded

    selected, source_hashes = [], {}
    native_flag, disabled_flag = "-mno-disable-hardware-atomics", "-mdisable-hardware-atomics"
    for index, path in enumerate(paths):
        path = path.resolve()
        require(compiled.count(path) == 1, f"Camera source must be compiled exactly once: {path.name}")
        require(path.is_file(), f"Camera compile source is missing: {path.name}")
        command = commands[compiled.index(path)]
        arguments = command.get("arguments") or shlex.split(command["command"])
        arguments = expand(arguments, Path(command["directory"]).resolve())
        atomics = [argument for argument in arguments if argument in (native_flag, disabled_flag)]
        if index == 0:
            require(atomics and atomics[-1] == native_flag, "Camera recorder needs final native-atomic override")
        else:
            require(atomics and atomics[-1] == disabled_flag and native_flag not in atomics,
                    "Camera non-recorder translation unit must retain the global atomic workaround")
        relative = path.relative_to(ROOT.resolve()).as_posix()
        selected.append({**command, "sourceRelative": relative, "expandedArguments": arguments})
        source_hashes[relative] = digest(path)

    linked_path, elf = build / "camera-teardown-linked.json", build / "rodakos.elf"
    require(linked_path.is_file() and elf.is_file(), "Camera final ELF evidence is missing")
    linked = json.loads(linked_path.read_text())
    require(linked.get("success") is True and linked.get("camera_teardown_link_verified") is True
            and linked.get("target") == "esp32s3" and linked.get("idf_version") == "6.0.2",
            "Camera linked gate identity/status mismatch")
    require(linked.get("elf_sha256") == digest(elf) and linked.get("sdkconfig_sha256") == digest(config),
            "Camera linked gate does not identify this ELF/sdkconfig")
    storage, recorder, code = (linked.get(key, {}) for key in ("storage", "recorder", "generated_code"))
    require(storage.get("size") == 536 and isinstance(storage.get("address"), int)
            and storage["address"] % 4 == 0 and 0x3FC88000 <= storage["address"]
            and storage["address"] + 536 <= 0x3FD00000, "Camera storage is not fixed internal DRAM")
    require(isinstance(recorder.get("address"), int) and isinstance(recorder.get("size"), int)
            and recorder["size"] > 0 and 0x40370000 <= recorder["address"]
            and recorder["address"] + recorder["size"] <= 0x403E0000,
            "Camera recorder is not internal IRAM")
    require(code.get("native_cas_count") == 1 and code.get("calls") == []
            and code.get("backward_branches") == [], "Camera recorder lost its bounded native-CAS contract")
    inputs = ["rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc", "rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.h",
              "rodakos_modules/rodakos_camera/phone_os/camera_service.cc", "tools/check_camera_teardown_diagnostics.py",
              "tools/check_screen_jpeg_allocator.py", "tools/prepare_camera_teardown_patch.py",
              "patches/camera_teardown/2.3.0/provenance.json"]
    require(all((ROOT / name).is_file() for name in inputs), "Camera feature source evidence is missing")
    output.mkdir(parents=True, exist_ok=True)
    compile_path = output / "selected-camera-compile-commands.json"
    write_json(compile_path, {"schemaVersion": 1, "entries": selected, "responseFiles": responses})
    generated = {}
    for source in paths[2:]:
        destination = output / "camera-generated" / source.name
        destination.parent.mkdir(exist_ok=True)
        shutil.copyfile(source, destination)
        generated["camera_teardown/" + source.name] = digest(destination)
    evidence = {"schemaVersion": 1, "elfSha256": digest(elf), "sdkconfigSha256": digest(config),
                "linkedReportSha256": digest(linked_path), "compiledSources": source_hashes,
                "sourceHashes": {name: digest(ROOT / name) for name in inputs},
                "generatedSources": generated, "selectedCompileCommandsSha256": digest(compile_path),
                "nativeAtomicTranslationUnit": "rodakos_modules/rodakos_camera/phone_os/camera-teardown-diagnostics.cc",
                "managedSourcesNotCompiled": [path.relative_to(ROOT).as_posix() for path in original_sources]}
    write_json(output / "camera-teardown-build.json", evidence)
    return evidence


def inspect_builds(idf, output):
    main, recovery = ROOT / "build", ROOT / "recovery/build"
    journal = (ROOT / "components/rodak_ota_state/include/rodak_ota_state.h").read_text()
    schema = re.search(r"kOtaJournalSchemaVersion\s*=\s*(\d+)", journal)
    require(schema is not None and schema.group(1) == "1", "Recovery journal ABI is no longer v1")
    projects = [json.loads((path / "project_description.json").read_text()) for path in (main, recovery)]
    flash = [json.loads((path / "flasher_args.json").read_text()) for path in (main, recovery)]
    require(all(project["target"] == "esp32s3" for project in projects), "Unexpected firmware target")
    devices = board_device_problems("rymcu_bigsmart", projects[0].get("build_components", []))
    require(not devices, "BigSmart: " + "; ".join(devices))
    locked = board_device_problems("rymcu_bigsmart", locked_component_names(ROOT / "dependencies.lock"))
    require(not locked, "BigSmart dependencies.lock: " + "; ".join(locked))
    require(flash[0]["flash_settings"] == flash[1]["flash_settings"], "Main/Recovery flash settings differ")
    require(flash[0]["flash_settings"]["flash_size"] == "16MB", "Flash size must be 16MB")
    for key, expected in (("bootloader", "0x0"), ("partition-table", "0x8000")):
        require(all(item[key]["offset"] == expected for item in flash), f"Wrong {key} offset")
    for build, project in zip((main, recovery), projects):
        normal_flavor(build, main=build == main)
        config = Path(project["config_file"]).read_text()
        require("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y" in config, "Rollback support missing")
        (output / (project["project_name"] + "-sdkconfig.txt")).write_text(config)
    partition = recovery / "partition_table/partition-table.bin"
    require(digest(partition) == digest(main / "partition_table/partition-table.bin"), "Partition tables differ")
    for name, expected in LAYOUT.items():
        values = run(sys.executable, idf / "components/partition_table/parttool.py",
                     "--partition-table-file", partition, "get_partition_info", "--partition-name", name,
                     "--info", "offset", "size", capture=True).split()
        require(tuple(int(value, 16) for value in values) == expected, f"Wrong {name} partition layout")
    for subtype, image in (("ota_0", main / "rodakos.bin"), ("factory", recovery / "rodakos_recovery.bin")):
        run(sys.executable, idf / "components/partition_table/check_sizes.py", "partition",
            "--type", "app", "--subtype", subtype, partition, image)
        verify_normal_image(image)
    symbols = run("xtensa-esp32s3-elf-nm", "--defined-only", main / "rodakos.elf", capture=True)
    (output / "main-symbols.txt").write_text(symbols + "\n")
    addresses = {parts[-1]: int(parts[0], 16) for line in symbols.splitlines()
                 if len(parts := line.split()) == 3 and re.fullmatch(r"[0-9a-fA-F]+", parts[0])}
    for name in ("g_esp_board_devices", "g_esp_board_peripherals",
                 "_binary_rodakos_voice_models_start", "_binary_rodakos_voice_models_end"):
        require(name in addresses, f"Missing linked board/voice symbol: {name}")
    model = main / "srmodels/srmodels.bin"
    require(model.stat().st_size > 0 and addresses["_binary_rodakos_voice_models_end"] -
            addresses["_binary_rodakos_voice_models_start"] == model.stat().st_size,
            "Linked voice model bounds disagree with generated model bundle")
    commands = json.loads((main / "compile_commands.json").read_text())
    compiled = {Path(entry["file"]).resolve() for entry in commands}
    demangled = run("xtensa-esp32s3-elf-nm", "-C", "--defined-only", main / "rodakos.elf", capture=True)
    stage_b = verify_bigsmart_stage_b(
        projects[0].get("build_components", []), parse_sdkconfig(Path(projects[0]["config_file"]).read_text()),
        [relative_to_root((Path(entry["directory"]) / entry["file"]).resolve(), ROOT.resolve()) for entry in commands],
        parse_defined_symbols(demangled))
    write_json(output / "bigsmart-stage-b.json", stage_b)
    generated = ROOT / "components/gen_bmgr_codes"
    for name in ("gen_board_device_config.c", "gen_board_periph_config.c"):
        require((generated / name).resolve() in compiled, f"Generated board source was not compiled: {name}")
    setup = ROOT / BOARD_COMPONENT / "boards/rymcu/rymcu_bigsmart/setup_device.c"
    require(setup.resolve() in compiled, "Local BigSmart setup_device.c was not compiled")
    overlays = {
        "esp_codec_dev/esp_codec_dev.c": "espressif__esp_codec_dev/esp_codec_dev.c",
        "esp_codec_dev/platform/audio_codec_data_i2s.c": "espressif__esp_codec_dev/platform/audio_codec_data_i2s.c",
        "esp_mqtt/mqtt_client.c": "espressif__mqtt/mqtt_client.c",
        "esp_websocket_client/esp_websocket_client.c": "espressif__esp_websocket_client/esp_websocket_client.c",
        "camera_teardown/esp_video_device_common.c": "espressif__esp_video/src/device/esp_video_device_common.c",
        "camera_teardown/esp_cam_ctlr_dvp_cam.c": "espressif__esp_cam_sensor/src/driver_dvp/esp_cam_ctlr_dvp_cam.c",
    }
    patch_evidence = {}
    for generated_name, original_name in overlays.items():
        generated_path = main / "rodak_patches" / generated_name
        original_path = ROOT / "managed_components" / original_name
        require(generated_path.resolve() in compiled and original_path.resolve() not in compiled,
                f"Reviewed overlay is not the actual compiled source: {generated_name}")
        patch_evidence[generated_name] = digest(generated_path)
    write_json(output / "compiled-overlays.json", patch_evidence)
    inspect_camera_teardown(main, Path(projects[0]["config_file"]), commands, output)
    shutil.copytree(generated, output / "generated-board")
    for build, label in ((main, "main"), (recovery, "recovery")):
        for name in ("project_description.json", "flasher_args.json", "CMakeCache.txt"):
            shutil.copy2(build / name, output / f"{label}-{name}")
    return projects[0]["project_version"]


def metadata(path):
    return {"fileName": path.name, "fileSize": path.stat().st_size,
            "checksumType": "sha256", "checksumValue": digest(path)}


def verify_package(directory):
    directory = Path(directory).resolve()
    run(sys.executable, ROOT / "tools/ota_security.py", "verify-package", "--directory", directory)
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8-sig"))
    require(manifest["developmentPackage"] is True and manifest["buildFlavor"] == "production" and
            manifest["imageType"] == "app" and manifest["homeHardwareTestPopulation"] is False and
            manifest["releaseFaultInjection"] is False and manifest["protocolVersion"] == 2,
            "CI package must be development-signed normal flavor")
    for name, (offset, size) in LAYOUT.items():
        entry = manifest[{"app": "appPartition", "recovery": "recoveryPartition", "otadata": "otaDataPartition"}[name]]
        require(entry == {"label": name, "offset": hex(offset), "size": hex(size)}, "Flash schema layout differs")
    require(manifest["fileName"] == "rodakos.bin", "Unexpected OTA application name")
    require(manifest["bootloaderImage"].get("offset") == "0x0", "Bootloader offset differs")
    regions = (("bootloaderImage", "bootloader.bin", 0),
               ("recoveryImage", "rodakos_recovery.bin", LAYOUT["recovery"][0]),
               ("otaDataImage", "ota_data_initial.bin", LAYOUT["otadata"][0]))
    merged = directory / "rodakos_sd_recovery_merged.bin"
    require(manifest["firstFlashImage"] == metadata(merged) and merged.stat().st_size == 16 * 1024 * 1024,
            "Merged image identity or size differs")
    data = merged.read_bytes()
    for field, name, offset in regions:
        expected = metadata(directory / name)
        actual = {key: value for key, value in manifest[field].items() if key != "offset"}
        require(expected == actual, f"Package asset identity differs: {name}")
        image = (directory / name).read_bytes()
        require(data[offset:offset + len(image)] == image, f"Merged region differs: {name}")
    for name, offset in (("partition-table.bin", 0x8000), ("rodakos.bin", LAYOUT["app"][0])):
        image = (directory / name).read_bytes()
        require(data[offset:offset + len(image)] == image, f"Merged region differs: {name}")
    require(manifest["partitionTableChecksum"] == {
        "checksumType": "sha256", "checksumValue": digest(directory / "partition-table.bin")},
        "Partition-table identity differs")
    require((directory / "rodakos.bin").stat().st_size <= LAYOUT["app"][1] and
            (directory / "rodakos_recovery.bin").stat().st_size <= LAYOUT["recovery"][1] and
            (directory / "ota_data_initial.bin").stat().st_size == LAYOUT["otadata"][1], "Package capacity differs")
    for path in directory.rglob("*"):
        if path.is_file() and path.suffix in (".pem", ".key"):
            require(b"PRIVATE KEY" not in path.read_bytes(), "Private key entered a package")
    for name in ("rodakos.bin", "rodakos_recovery.bin"):
        verify_normal_image(directory / name)
    return manifest


def package(output, keys, version, suffix, baseline=None):
    directory = output / ("development-" + suffix)
    directory.mkdir()
    recovery = ROOT / "recovery/build"
    assets = {"rodakos.bin": ROOT / "build/rodakos.bin",
              "rodakos_recovery.bin": recovery / "rodakos_recovery.bin",
              "bootloader.bin": recovery / "bootloader/bootloader.bin",
              "partition-table.bin": recovery / "partition_table/partition-table.bin",
              "ota_data_initial.bin": recovery / "ota_data_initial.bin"}
    if baseline is not None:
        verify_package(baseline)
        assets.update({name: baseline / name for name in assets if name != "rodakos.bin"})
    for name, source in assets.items():
        shutil.copy2(source, directory / name)
    shutil.copy2(keys / "ota-public.pem", directory / "ota-public.pem")
    merged = directory / "rodakos_sd_recovery_merged.bin"
    run(sys.executable, "-m", "esptool", "--chip", "esp32s3", "merge-bin",
        "--flash-mode", "keep", "--flash-freq", "keep", "--flash-size", "keep", "--pad-to-size", "16MB",
        "-o", merged, "0x0", directory / "bootloader.bin", "0x8000", directory / "partition-table.bin",
        "0xf000", directory / "ota_data_initial.bin", "0x20000", directory / "rodakos_recovery.bin",
        "0x2a0000", directory / "rodakos.bin")
    manifest = {"protocolVersion": 2, "manifestVersion": 2, "developmentPackage": True,
                "releaseFaultInjection": False, "otaJournalSchemaVersion": 1, "buildFlavor": "production",
                "homeHardwareTestPopulation": False, "imageType": "app", **metadata(directory / "rodakos.bin"),
                "bootloaderImage": {**metadata(directory / "bootloader.bin"), "offset": "0x0"},
                "recoveryImage": metadata(directory / "rodakos_recovery.bin"),
                "otaDataImage": metadata(directory / "ota_data_initial.bin"),
                "firstFlashImage": metadata(merged),
                "partitionTableChecksum": {"checksumType": "sha256", "checksumValue": digest(directory / "partition-table.bin")}}
    for name, (offset, size) in LAYOUT.items():
        manifest[{"app": "appPartition", "recovery": "recoveryPartition", "otadata": "otaDataPartition"}[name]] = {
            "label": name, "offset": hex(offset), "size": hex(size)}
    write_json(directory / "manifest.json", manifest)
    task = f"ci-{os.environ['GITHUB_RUN_ID']}-{os.environ['GITHUB_RUN_ATTEMPT']}-{suffix}"
    run(sys.executable, ROOT / "tools/ota_security.py", "sign", "--manifest", directory / "manifest.json",
        "--private-key", keys / "ota-private.pem", "--public-key", keys / "ota-public.pem",
        "--task", task, "--version", version, "--image", directory / "rodakos.bin")
    verified = verify_package(directory)
    if baseline is not None:
        for name in assets:
            if name != "rodakos.bin":
                require(digest(directory / name) == digest(baseline / name), f"Immutable asset changed: {name}")
    (directory / "CI-DEVELOPMENT-ONLY.txt").write_text(
        "Ephemeral CI trust root. Not a production release or an installed-device Recovery baseline.\n"
        "Never deploy automatically. Hardware and production-key gates remain open.\n")
    return directory, verified


class StageRecorder:
    """Track the running CI stage and the build directory it writes, for failure evidence."""

    def __init__(self, output):
        self.output = Path(output)
        self.current = None
        self.target = None

    @contextlib.contextmanager
    def __call__(self, name, target=None):
        self.current, self.target = name, target
        with stage(self.output, name):
            yield
        self.current = self.target = None


# Public diagnostics a failed target may already have produced: project description, resolved
# sdkconfig and the JPEG/camera POST_BUILD receipts, plus a CMakeCache identity summary. Never
# images, packages, signing inputs or the full cache. Each source is a fixed path of the target
# chosen by the stage, never one named inside a build output such as `config_file`.
JPEG_RECEIPTS = ("screen-jpeg-preflight.json", "screen-jpeg-linked.json")
FAILURE_CACHE_KEYS = ("RODAKOS_BOARD", "RODAKOS_PRODUCT", "RODAKOS_PRODUCT_JSON", "IDF_TARGET",
                      "RODAKOS_AMEND_HASH", "RODAKOS_DEPENDENCIES_LOCK", "SDKCONFIG",
                      "RODAKOS_HOME_HARDWARE_TEST_POPULATION", "RODAKOS_RELEASE_TESTS",
                      "RODAK_OTA_FAULT_INJECTION_PHASE")


def failure_evidence_schema(build_dir):
    """The fixed evidence sources of a CI target, as {evidence name: path relative to ROOT}, or None
    for a directory that is not one of this pipeline's targets."""
    try:
        relative = Path(build_dir).relative_to(ROOT).as_posix()
    except ValueError:
        return None
    if relative == "build":
        # BigSmart: IDF resolves its sdkconfig beside the project; jpeg_alloc and camera are selected.
        return {"project_description.json": "build/project_description.json", "sdkconfig.txt": "sdkconfig",
                **{name: f"build/{name}" for name in (*JPEG_RECEIPTS, "camera-teardown-linked.json")}}
    if relative == "recovery/build":
        return {"project_description.json": "recovery/build/project_description.json",
                "sdkconfig.txt": "recovery/sdkconfig"}
    isolated = {name for name, _ in HEADLESS_CI_BOARDS} | {name for name, *_ in HEADLESS_CI_PRODUCTS} | {
        name for name, *_ in HYBRID_CI_PRODUCTS} | {name for name, _ in CI_PROBES}
    name = relative.removeprefix("build/")
    if relative.startswith("build/") and name in isolated:
        schema = {"project_description.json": f"{relative}/project_description.json",
                  "sdkconfig.txt": f"{relative}/sdkconfig"}
        if "jpeg_alloc" in TRIM_TARGETS.get(name, {}).get("features", ()):
            schema.update({receipt: f"{relative}/{receipt}" for receipt in JPEG_RECEIPTS})
        return schema
    return None


def fixed_evidence_file(relative):
    """The regular file at ROOT/relative, or None when absent; a symlink, junction or other
    redirection anywhere below ROOT is refused rather than followed."""
    root = Path(os.path.realpath(ROOT))
    expected = root.joinpath(*relative.split("/"))
    if not os.path.lexists(expected):
        return None
    if os.path.islink(expected) or os.path.normcase(os.path.realpath(expected)) != os.path.normcase(expected):
        raise PermissionError(f"{relative} resolves to {os.path.realpath(expected)}, outside its fixed path")
    if not expected.is_file():
        raise PermissionError(f"{relative} is not a regular file")
    if os.stat(expected).st_nlink != 1:
        raise PermissionError(f"{relative} is a hard link shared with another path")
    return expected


def collect_failure_evidence(output, stage_name, target, error, original_lock):
    """Best-effort evidence after a failed stage. Never raises, so the original failure stays the
    reported one; problems collecting evidence are recorded beside it."""
    output = Path(output)
    report = {"stage": stage_name, "error": f"{type(error).__name__}: {error}", "target": None,
              "targetEvidence": [], "evidenceErrors": []}
    if target is not None:
        build_dir = Path(target)
        label = build_dir.relative_to(ROOT).as_posix().replace("/", "-") if build_dir.is_relative_to(ROOT) \
            else build_dir.name
        report["target"] = label
        schema = failure_evidence_schema(build_dir)
        if schema is None:
            report["evidenceErrors"].append(f"{label} has no fixed failure evidence schema")
            schema = {}
        for destination_name, relative in schema.items():
            try:
                source = fixed_evidence_file(relative)
                if source is not None:
                    destination = output / f"failed-{label}-{destination_name}"
                    shutil.copyfile(source, destination)
                    report["targetEvidence"].append(destination.name)
            except Exception as problem:  # noqa: BLE001 - evidence must not replace the failure
                report["evidenceErrors"].append(f"{relative}: {type(problem).__name__}: {problem}")
        try:
            cache_path = fixed_evidence_file(f"{build_dir.relative_to(ROOT).as_posix()}/CMakeCache.txt") \
                if schema else None
            if cache_path is not None:
                cache = parse_cmake_cache(cache_path.read_text(encoding="utf-8", errors="replace"))
                report["cache"] = {key: cache[key] for key in FAILURE_CACHE_KEYS if key in cache}
        except Exception as problem:  # noqa: BLE001
            report["evidenceErrors"].append(f"cache summary: {type(problem).__name__}: {problem}")
    try:
        if stage_name == "worktree hygiene":
            report["worktreeHygiene"] = "failed in its own stage; see worktree-hygiene.json"
        elif original_lock is not None:
            worktree_hygiene(original_lock, output)
            report["worktreeHygiene"] = "clean"
        else:
            report["worktreeHygiene"] = "not checked: tracked lock not loaded"
    except Exception as problem:  # noqa: BLE001
        report["worktreeHygiene"] = f"{type(problem).__name__}: {problem}"
    try:
        write_json(output / "failure-evidence.json", report)
    except Exception as problem:  # noqa: BLE001
        print(f"=== failure evidence could not be written: {problem}", flush=True)
    print("=== failure evidence: " + json.dumps(report, ensure_ascii=False), flush=True)
    return report


def build():
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    from ruamel.yaml import YAML
    require(os.environ.get("GITHUB_ACTIONS") == "true", "Build mode is restricted to an ephemeral Actions checkout")
    require(ROOT == Path.cwd().resolve(), "Run from the checked-out RodakOS root")
    output = ROOT / "firmware-ci-results"
    output.mkdir(exist_ok=True)
    stages = StageRecorder(output)
    state = {"original_lock": None}
    try:
        with stages("fresh checkout"):
            state["original_lock"] = YAML(typ="safe").load((ROOT / "dependencies.lock").read_text())
            for path in ("build", "recovery/build", "components/gen_bmgr_codes"):
                require(not (ROOT / path).exists(), f"Fresh build required; refusing existing {path}")
        build_stages(stages, state, output, serialization, rsa, YAML)
    except BaseException as error:
        collect_failure_evidence(output, stages.current or "unstaged", stages.target, error,
                                 state["original_lock"])
        raise


def build_stages(stage_at, state, output, serialization, rsa, YAML):
    with stage_at("environment"):
        idf = Path(os.environ["IDF_PATH"]).resolve()
        identity = environment(idf)
        identity["pythonPackages"] = run(sys.executable, "-m", "pip", "freeze", capture=True)
        write_json(output / "identity.json", identity)
    with stage_at("locked components"):
        original_lock = state["original_lock"]
        constraints = output / "component-constraints.txt"
        constraints.write_text(locked_component_constraints(original_lock), encoding="utf-8")
        os.environ["IDF_COMPONENT_CONSTRAINT_FILES"] = str(constraints)
        os.environ.pop("IDF_COMPONENT_CONSTRAINTS", None)
        locked_components(original_lock)
        # Board Manager owns regeneration; saved tracked configs are evidence, never build inputs.
        for path, name in ((ROOT / "sdkconfig", "source-main-sdkconfig.txt"),
                           (ROOT / "recovery/sdkconfig", "source-recovery-sdkconfig.txt")):
            if path.exists():
                path.replace(output / name)
    os.environ["IDF_EXTRA_ACTIONS_PATH"] = str(ROOT / "components/esp_board_manager")
    os.environ["IDF_TARGET"] = "esp32s3"
    with tempfile.TemporaryDirectory(prefix="rodakos-ci-keys-", dir=os.environ["RUNNER_TEMP"]) as temporary:
        keys = Path(temporary)
        with stage_at("development signing key"):
            key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
            private = keys / "ota-private.pem"
            with os.fdopen(os.open(private, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as secret:
                secret.write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                               serialization.NoEncryption()))
            public = keys / "ota-public.pem"
            public.write_bytes(key.public_key().public_bytes(serialization.Encoding.PEM,
                                                            serialization.PublicFormat.SubjectPublicKeyInfo))
        main_build, recovery_build = ROOT / "build", ROOT / "recovery/build"
        with stage_at("BigSmart: Board Manager"):
            for _ in range(2):
                run("idf.py", "bmgr", "-b", "rymcu_bigsmart", "-c",
                    ROOT / BOARD_COMPONENT / "boards/rymcu/rymcu_bigsmart")
                normalize_board_paths(ROOT)
        flags = [f"-DRODAK_OTA_PUBLIC_KEY={public}", "-DRODAK_OTA_FAULT_INJECTION_PHASE="]
        with stage_at("BigSmart: reconfigure", main_build):
            run("idf.py", *flags, "-DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF", "-DRODAKOS_RELEASE_TESTS=OFF",
                "reconfigure")
            verify_dependency_graph(original_lock,
                YAML(typ="safe").load((ROOT / "dependencies.lock").read_text()), output)
        with stage_at("BigSmart: build", main_build):
            run("idf.py", "build")
        # Do not inject the main application's board extension into minimal Recovery.
        del os.environ["IDF_EXTRA_ACTIONS_PATH"]
        with stage_at("Recovery: build", recovery_build):
            run("idf.py", "-C", "recovery", *flags, "build")
        with stage_at("BigSmart/Recovery: dependency graph"):
            current_lock = YAML(typ="safe").load((ROOT / "dependencies.lock").read_text())
            verify_dependency_graph(original_lock, current_lock, output)
            locked_components(current_lock, download=False)
        with stage_at("BigSmart/Recovery: audit", main_build):
            version = inspect_builds(idf, output)
        with stage_at("development packages"):
            baseline, _ = package(output, keys, version, "baseline")
            _, manifest = package(output, keys, version, "refresh", baseline)
        headless_evidence = {}
        tracked_lock_bytes = (ROOT / "dependencies.lock").read_bytes()
        for board_name, chip in HEADLESS_CI_BOARDS:
            board_dir = ROOT / BOARD_COMPONENT / "boards/rymcu" / board_name
            headless_build = ROOT / "build" / board_name
            with stage_at(f"headless {board_name}: Board Manager"):
                board_meta = json.loads((board_dir / "board.json").read_text(encoding="utf-8"))
                gen_dir = ROOT / "components/gen_bmgr_codes"
                if gen_dir.exists():
                    shutil.rmtree(gen_dir)
                os.environ["IDF_EXTRA_ACTIONS_PATH"] = str(ROOT / "components/esp_board_manager")
                os.environ["IDF_TARGET"] = chip
                for _ in range(2):
                    run("idf.py", "bmgr", "-b", board_name, "-c", board_dir)
                    normalize_board_paths(ROOT, expected_board=board_name)
            with stage_at(f"headless {board_name}: build", headless_build):
                headless_build.mkdir(parents=True, exist_ok=True)
                iso_lock = (headless_build / "dependencies.lock").as_posix()
                iso_sdkconfig = (headless_build / "sdkconfig").as_posix()
                defaults_cmake = "\n".join(
                    f'    "${{CMAKE_SOURCE_DIR}}/{rel}"' for rel in board_meta["sdkconfig_defaults"]
                )
                (headless_build / "rodakos_selected_board.cmake").write_text(
                    f'set(RODAKOS_BOARD "{board_name}" CACHE STRING "" FORCE)\n'
                    f'set(IDF_TARGET "{chip}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_DEPENDENCIES_LOCK "{iso_lock}" CACHE FILEPATH "" FORCE)\n'
                    f"set(RODAKOS_SELECTED_SDKCONFIG_DEFAULTS\n{defaults_cmake}\n)\n",
                    encoding="utf-8",
                )
                run("idf.py", "-B", headless_build,
                    f"-DSDKCONFIG={iso_sdkconfig}",
                    f"-DRODAKOS_BOARD={board_name}",
                    f"-DRODAKOS_DEPENDENCIES_LOCK={iso_lock}",
                    *flags,
                    "-DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF",
                    "-DRODAKOS_RELEASE_TESTS=OFF",
                    "build")
                require((ROOT / "dependencies.lock").read_bytes() == tracked_lock_bytes,
                        f"Headless build {board_name} mutated tracked root dependencies.lock")
            with stage_at(f"headless {board_name}: audit", headless_build):
                headless_evidence[board_name] = inspect_headless_build(
                    headless_build, board_name, chip, idf, output)

        for product_name, board_name, chip in HEADLESS_CI_PRODUCTS:
            product_build = ROOT / "build" / product_name
            audit_spec = HEADLESS_PRODUCT_AUDITS[product_name]
            expected_amend = audit_spec["amend_dir"]
            with stage_at(f"headless product {product_name}: Board Manager"):
                product_meta = json.loads((ROOT / "products" / product_name / "product.json").read_text(
                    encoding="utf-8"))
                actual_amend = product_meta.get("amend_dir") or None
                require(product_meta.get("board") == board_name and actual_amend == expected_amend,
                        f"Headless product {product_name} drifted from board={board_name} amend={expected_amend!r}")
                amend = generate_board(board_name, chip, expected_amend)
                verified_bindings = verify_generated_product_bindings(
                    product_name, audit_spec["generated_bindings"], output)
            with stage_at(f"headless product {product_name}: build", product_build):
                product_build.mkdir(parents=True, exist_ok=True)
                iso_lock = (product_build / "dependencies.lock").as_posix()
                iso_sdkconfig = (product_build / "sdkconfig").as_posix()
                (product_build / "rodakos_selected_board.cmake").write_text(
                    f'set(RODAKOS_PRODUCT "{product_name}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_BOARD "{board_name}" CACHE STRING "" FORCE)\n'
                    f'set(IDF_TARGET "{chip}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_AMEND_HASH "{amend}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_DEPENDENCIES_LOCK "{iso_lock}" CACHE FILEPATH "" FORCE)\n',
                    encoding="utf-8",
                )
                run("idf.py", "-B", product_build,
                    f"-DSDKCONFIG={iso_sdkconfig}",
                    f"-DRODAKOS_PRODUCT={product_name}",
                    f"-DRODAKOS_DEPENDENCIES_LOCK={iso_lock}",
                    *flags,
                    "-DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF",
                    "-DRODAKOS_RELEASE_TESTS=OFF",
                    "build")
                require((ROOT / "dependencies.lock").read_bytes() == tracked_lock_bytes,
                        f"Headless product build {product_name} mutated tracked root dependencies.lock")
            with stage_at(f"headless product {product_name}: audit", product_build):
                evidence = inspect_headless_build(product_build, product_name, chip, idf, output)
                audit_headless_product_sdkconfig(product_name, product_build / "sdkconfig", audit_spec)
                shutil.copy2(product_build / "sdkconfig", output / f"{product_name}-sdkconfig.txt")
                headless_evidence[product_name] = {
                    **evidence,
                    "product": product_name,
                    "board": board_name,
                    "amendHash": amend,
                    "verifiedBindings": verified_bindings,
                }

        hybrid_evidence = {}
        trim_evidence, trim_facts = {}, {}
        for product_name, board_name, chip in HYBRID_CI_PRODUCTS:
            hybrid_build = ROOT / "build" / product_name
            with stage_at(f"hybrid {product_name}: Board Manager"):
                product_meta = json.loads((ROOT / "products" / product_name / "product.json").read_text(
                    encoding="utf-8"))
                amend = generate_board(board_name, chip, product_meta.get("amend_dir") or None)
            with stage_at(f"hybrid {product_name}: build", hybrid_build):
                hybrid_build.mkdir(parents=True, exist_ok=True)
                iso_lock = (hybrid_build / "dependencies.lock").as_posix()
                iso_sdkconfig = (hybrid_build / "sdkconfig").as_posix()
                (hybrid_build / "rodakos_selected_board.cmake").write_text(
                    f'set(RODAKOS_PRODUCT "{product_name}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_BOARD "{board_name}" CACHE STRING "" FORCE)\n'
                    f'set(IDF_TARGET "{chip}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_AMEND_HASH "{amend}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_DEPENDENCIES_LOCK "{iso_lock}" CACHE FILEPATH "" FORCE)\n',
                    encoding="utf-8",
                )
                run("idf.py", "-B", hybrid_build,
                    f"-DSDKCONFIG={iso_sdkconfig}",
                    f"-DRODAKOS_PRODUCT={product_name}",
                    f"-DRODAKOS_DEPENDENCIES_LOCK={iso_lock}",
                    *flags,
                    "-DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF",
                    "-DRODAKOS_RELEASE_TESTS=OFF",
                    "build")
                require((ROOT / "dependencies.lock").read_bytes() == tracked_lock_bytes,
                        f"Hybrid product build {product_name} mutated tracked root dependencies.lock")
            with stage_at(f"hybrid {product_name}: audit", hybrid_build):
                hybrid_evidence[product_name] = inspect_hybrid_product_build(
                    hybrid_build, product_name, board_name, chip, idf, output)
                trim_evidence[product_name], trim_facts[product_name] = audit_trimmed_target(
                    hybrid_build, product_name, iso_lock=iso_lock, root_lock=original_lock, output=output)

        # CI-only D2 link probes: canonical fixture manifests through the real root CMake, each
        # with its own Board Manager selection, amend stamp, sdkconfig, lock and build directory.
        for product_name, fixture in CI_PROBES:
            spec = TRIM_TARGETS[product_name]
            probe_manifest = (ROOT / spec["manifest"]).resolve()
            probe_build = ROOT / "build" / product_name
            with stage_at(f"probe {product_name}: Board Manager"):
                meta = json.loads(probe_manifest.read_text(encoding="utf-8"))
                require(meta.get("product") == product_name and meta.get("board") == PROBE_BOARD
                        and "amend_dir" not in meta
                        and spec["manifest"].startswith(fixture + "/"),
                        f"CI probe manifest {spec['manifest']} drifted from {product_name} on {PROBE_BOARD}")
                require(not probe_build.exists(), f"Fresh probe build required; refusing existing {probe_build}")
                amend = generate_board(PROBE_BOARD, "esp32s3")
            with stage_at(f"probe {product_name}: build", probe_build):
                probe_build.mkdir(parents=True)
                iso_lock = (probe_build / "dependencies.lock").as_posix()
                iso_sdkconfig = (probe_build / "sdkconfig").as_posix()
                (probe_build / "rodakos_selected_board.cmake").write_text(
                    f'set(RODAKOS_BOARD "{PROBE_BOARD}" CACHE STRING "" FORCE)\n'
                    f'set(IDF_TARGET "esp32s3" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_AMEND_HASH "{amend}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_PRODUCT "{product_name}" CACHE STRING "" FORCE)\n'
                    f'set(RODAKOS_PRODUCT_JSON "{probe_manifest.as_posix()}" CACHE FILEPATH "" FORCE)\n'
                    f'set(RODAKOS_DEPENDENCIES_LOCK "{iso_lock}" CACHE FILEPATH "" FORCE)\n',
                    encoding="utf-8",
                )
                run("idf.py", "-B", probe_build,
                    f"-DSDKCONFIG={iso_sdkconfig}",
                    f"-DRODAKOS_PRODUCT_JSON={probe_manifest.as_posix()}",
                    f"-DRODAKOS_DEPENDENCIES_LOCK={iso_lock}",
                    *flags,
                    "-DRODAKOS_HOME_HARDWARE_TEST_POPULATION=OFF",
                    "-DRODAKOS_RELEASE_TESTS=OFF",
                    "-DRODAKOS_CAMERA_TEST_PATTERN=OFF",
                    "-DRODAKOS_CAMERA_SENSOR_DIAGNOSTICS=OFF",
                    "-DRODAKOS_CAMERA_SIGNAL_DIAGNOSTICS=OFF",
                    "build")
                require((ROOT / "dependencies.lock").read_bytes() == tracked_lock_bytes,
                        f"Probe build {product_name} mutated tracked root dependencies.lock")
            with stage_at(f"probe {product_name}: audit", probe_build):
                normal_flavor(probe_build, main=True)
                verify_normal_image(probe_build / "rodakos.bin")
                trim_evidence[product_name], trim_facts[product_name] = audit_trimmed_target(
                    probe_build, product_name, iso_lock=iso_lock, root_lock=original_lock, output=output)
                shutil.copy2(probe_build / "project_description.json",
                             output / f"{product_name}-project_description.json")
                shutil.copy2(probe_build / "sdkconfig", output / f"{product_name}-sdkconfig.txt")

        del os.environ["IDF_EXTRA_ACTIONS_PATH"]
        with stage_at("negative controls"):
            negatives = {"crossRecipe": cross_negative_controls(trim_facts),
                         "stageA": stage_a_negative_controls(output)}
            write_json(output / "negative-controls.json", negatives)
        with stage_at("worktree hygiene"):
            worktree_hygiene(original_lock, output)
        write_json(output / "result.json", {"sourceCommit": identity["sourceCommit"], "version": version,
                   "developmentPackage": True, "immutableRecoveryPreserved": True,
                   "main": {"bytes": manifest["fileSize"], "sha256": manifest["checksumValue"]},
                   "headless": headless_evidence,
                   "hybridProducts": hybrid_evidence,
                   "trimmedTargets": trim_evidence,
                   "negativeControls": {"crossRecipe": sorted(negatives["crossRecipe"]),
                                        "stageA": sorted(negatives["stageA"])}})


@contextlib.contextmanager
def stage(output, name):
    """Name the failing CI stage in failure.json and the log instead of only a traceback."""
    print(f"=== CI stage: {name}", flush=True)
    try:
        yield
    except BaseException as error:
        try:
            write_json(Path(output) / "failure.json", {
                "stage": name, "error": f"{type(error).__name__}: {error}",
                "traceback": traceback.format_exc().splitlines()[-12:]})
        except Exception as problem:  # noqa: BLE001 - never replace the stage's own failure
            print(f"=== failure.json could not be written: {problem}", flush=True)
        print(f"=== CI stage failed: {name}: {error}", flush=True)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("build")
    verify = sub.add_parser("verify-package")
    verify.add_argument("directory", type=Path)
    args = parser.parse_args()
    if args.command == "build":
        build()
    else:
        verify_package(args.directory)


if __name__ == "__main__":
    main()
