"""Board Manager peripheral configuration, chip GPIO DRC, pinout map, and amend YAML generator."""

from __future__ import annotations

from pathlib import Path
import re
from typing import Any

IDENTIFIER_RE = re.compile(r"^[a-z][a-z0-9_]{0,31}$")
SAFE_FILENAME_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]{0,63}$")

CHIP_GPIO_SPECS: dict[str, dict[str, Any]] = {
    "esp32": {
        "chip_label": "ESP32 (Xtensa Dual-Core)",
        "valid_pins": (
            *range(0, 20),
            21,
            22,
            23,
            25,
            26,
            27,
            *range(32, 40),
        ),
        "flash_forbidden": frozenset({6, 7, 8, 9, 10, 11}),
        "octal_psram_pins": frozenset(),
        "quad_psram_pins": frozenset({16, 17}),
        "input_only": frozenset({34, 35, 36, 37, 38, 39}),
        "max_uart_ports": 3,
        "max_i2c_ports": 2,
        "valid_spi_hosts": ("SPI2_HOST", "SPI3_HOST"),
        "max_ledc_channels": 8,
        "adc_map": {
            36: ("ADC_UNIT_1", 0),
            37: ("ADC_UNIT_1", 1),
            38: ("ADC_UNIT_1", 2),
            39: ("ADC_UNIT_1", 3),
            32: ("ADC_UNIT_1", 4),
            33: ("ADC_UNIT_1", 5),
            34: ("ADC_UNIT_1", 6),
            35: ("ADC_UNIT_1", 7),
            4: ("ADC_UNIT_2", 0),
            0: ("ADC_UNIT_2", 1),
            2: ("ADC_UNIT_2", 2),
            15: ("ADC_UNIT_2", 3),
            13: ("ADC_UNIT_2", 4),
            12: ("ADC_UNIT_2", 5),
            14: ("ADC_UNIT_2", 6),
            27: ("ADC_UNIT_2", 7),
            25: ("ADC_UNIT_2", 8),
            26: ("ADC_UNIT_2", 9),
        },
        "special_notes": {
            0: "Boot strapping pin (LOW enters ROM download)",
            1: "UART0 TXD (CH343P serial console)",
            2: "Boot strapping pin",
            3: "UART0 RXD (CH343P serial console)",
            12: "MTDI flash voltage strapping pin (avoid external pull-up)",
            15: "MTDO boot log strapping pin",
            34: "Input-only (no output driver, no internal pull-up/down)",
            35: "Input-only (no output driver, no internal pull-up/down)",
            36: "Input-only (no output driver, no internal pull-up/down)",
            37: "Input-only (no output driver, no internal pull-up/down)",
            38: "Input-only (no output driver, no internal pull-up/down)",
            39: "Input-only (no output driver, no internal pull-up/down)",
        },
    },
    "esp32c3": {
        "chip_label": "ESP32-C3 (RISC-V Single-Core)",
        "valid_pins": tuple(range(0, 22)),
        "flash_forbidden": frozenset({12, 13, 14, 15, 16, 17}),
        "octal_psram_pins": frozenset(),
        "quad_psram_pins": frozenset(),
        "input_only": frozenset(),
        "max_uart_ports": 2,
        "max_i2c_ports": 1,
        "valid_spi_hosts": ("SPI2_HOST",),
        "max_ledc_channels": 6,
        "adc_map": {
            0: ("ADC_UNIT_1", 0),
            1: ("ADC_UNIT_1", 1),
            2: ("ADC_UNIT_1", 2),
            3: ("ADC_UNIT_1", 3),
            4: ("ADC_UNIT_1", 4),
            5: ("ADC_UNIT_2", 0),
        },
        "special_notes": {
            2: "Boot strapping pin (recommend high at reset)",
            8: "Boot strapping pin (must be high for download mode)",
            9: "Boot strapping pin (internal pull-up)",
            18: "Native USB Serial/JTAG D-",
            19: "Native USB Serial/JTAG D+",
            20: "UART0 RXD",
            21: "UART0 TXD",
        },
    },
    "esp32s3": {
        "chip_label": "ESP32-S3 (Xtensa Dual-Core + Vector)",
        "valid_pins": (*range(0, 22), *range(26, 49)),
        "flash_forbidden": frozenset({26, 27, 28, 29, 30, 31, 32}),
        "octal_psram_pins": frozenset({33, 34, 35, 36, 37}),
        "quad_psram_pins": frozenset(),
        "input_only": frozenset(),
        "max_uart_ports": 3,
        "max_i2c_ports": 2,
        "valid_spi_hosts": ("SPI2_HOST", "SPI3_HOST"),
        "max_ledc_channels": 8,
        "adc_map": {
            **{g: ("ADC_UNIT_1", g - 1) for g in range(1, 11)},
            **{g: ("ADC_UNIT_2", g - 11) for g in range(11, 21)},
        },
        "special_notes": {
            0: "Boot strapping pin",
            3: "JTAG source strapping pin",
            19: "Native USB OTG / Serial-JTAG D-",
            20: "Native USB OTG / Serial-JTAG D+",
            33: "Reserved when Octal SPI PSRAM/Flash (N8R8/BigSmart) is active",
            34: "Reserved when Octal SPI PSRAM/Flash (N8R8/BigSmart) is active",
            35: "Reserved when Octal SPI PSRAM/Flash (N8R8/BigSmart) is active",
            36: "Reserved when Octal SPI PSRAM/Flash (N8R8/BigSmart) is active",
            37: "Reserved when Octal SPI PSRAM/Flash (N8R8/BigSmart) is active",
            43: "UART0 TXD",
            44: "UART0 RXD",
            45: "VDD_SPI voltage strapping pin",
            46: "ROM log / boot strapping pin",
        },
    },
}

VALID_ADC_ATTENS = (
    "ADC_ATTEN_DB_12",
    "ADC_ATTEN_DB_6",
    "ADC_ATTEN_DB_2_5",
    "ADC_ATTEN_DB_0",
)
VALID_UART_MODES = (
    "UART_MODE_UART",
    "UART_MODE_RS485_HALF_DUPLEX",
)
VALID_LEDC_RESOLUTIONS = (
    "LEDC_TIMER_10_BIT",
    "LEDC_TIMER_12_BIT",
    "LEDC_TIMER_13_BIT",
    "LEDC_TIMER_14_BIT",
)
VALID_CUSTOM_PARAM_TYPES = ("int", "hex", "float", "bool", "string")

SETUP_PANEL_ST7789_C = """/*
 * Generated by RodakOS Visual Configurator for SPI ST7789 compact display amendment.
 *
 * Supplies lcd_panel_factory_entry_t() for headless core boards when display_lcd is added via
 * Board Manager -a/--amend.
 */

#include "esp_err.h"
#include "esp_log.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"

static const char *TAG = "rodak_amend_panel";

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
"""


def default_spi_lcd_for_chip(chip: str) -> dict[str, Any]:
    """Return conflict-free default SPI ST7789 LCD wiring for the target ESP32 family chip."""
    if chip == "esp32c3":
        return {
            "spi_host": "SPI2_HOST",
            "width": 240,
            "height": 240,
            "mosi": 7,
            "sclk": 6,
            "cs": 10,
            "dc": 2,
            "rst": 3,
            "pclk_mhz": 40,
            "invert_color": True,
            "mirror_x": False,
            "mirror_y": False,
            "swap_xy": False,
            "backlight_enabled": True,
            "backlight_pin": 1,
            "backlight_percent": 85,
            "backlight_invert": False,
        }
    if chip == "esp32":
        return {
            "spi_host": "SPI3_HOST",
            "width": 240,
            "height": 240,
            "mosi": 23,
            "sclk": 18,
            "cs": 5,
            "dc": 19,
            "rst": 4,
            "pclk_mhz": 40,
            "invert_color": True,
            "mirror_x": False,
            "mirror_y": False,
            "swap_xy": False,
            "backlight_enabled": True,
            "backlight_pin": 25,
            "backlight_percent": 85,
            "backlight_invert": False,
        }
    return {
        "spi_host": "SPI3_HOST",
        "width": 240,
        "height": 240,
        "mosi": 11,
        "sclk": 12,
        "cs": 10,
        "dc": 13,
        "rst": 14,
        "pclk_mhz": 40,
        "invert_color": True,
        "mirror_x": False,
        "mirror_y": False,
        "swap_xy": False,
        "backlight_enabled": True,
        "backlight_pin": 15,
        "backlight_percent": 85,
        "backlight_invert": False,
    }


def default_peripherals_draft(base_hw: dict[str, Any] | None = None) -> dict[str, Any]:
    """Return a clean no-amend default peripheral configuration for a base board."""
    chip = str((base_hw or {}).get("chip", "esp32s3"))
    i2c_def = (base_hw or {}).get("i2c_master") or {"port": 0, "sda": 8, "scl": 9, "pullup": True}
    rgb_pin = (base_hw or {}).get("rgb_pin", 38)
    return {
        "i2c_bus": {
            "override_pins": False,
            "port": int(i2c_def.get("port", 0)),
            "sda": int(i2c_def.get("sda", 8)),
            "scl": int(i2c_def.get("scl", 9)),
            "enable_internal_pullup": bool(i2c_def.get("pullup", True)),
        },
        "display": {
            "kind": "none",  # "none" | "ssd1306_oled" | "spi_lcd"
            "oled": {
                "name": "oled_display",
                "controller": "ssd1306",
                "i2c_addr": "0x3C",
                "width": 128,
                "height": 64,
                "column_offset": 0,
                "scl_speed_hz": 400000,
                "flip_horizontal": False,
                "flip_vertical": False,
            },
            "spi_lcd": default_spi_lcd_for_chip(chip),
        },
        "buttons": [],
        "relays": [],
        "rgb_override": {
            "enabled": False,
            "pin": int(rgb_pin if rgb_pin is not None and rgb_pin >= 0 else 38),
            "max_leds": 1,
        },
        "custom_gpios": [],
        "custom_buses": [],
        "custom_devices": [],
        "extra_peripherals_yaml": "",
        "extra_devices_yaml": "",
        "extra_apply_files": [],
    }


def _split_yaml_list_blocks(text: str, root_key: str) -> list[str]:
    """Split top-level `- name: ...` item blocks under `peripherals:` or `devices:`."""
    lines = text.replace("\r\n", "\n").splitlines()
    in_root = False
    blocks: list[list[str]] = []
    current: list[str] = []
    for raw in lines:
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if re.match(rf"^{re.escape(root_key)}:\s*$", raw):
            in_root = True
            continue
        if in_root and re.match(r"^\S", raw):
            break
        if not in_root:
            continue
        if re.match(r"^  -\s+name:\s*", raw):
            if current:
                blocks.append(current)
            current = [raw]
        elif current:
            current.append(raw)
    if current:
        blocks.append(current)
    return ["\n".join(b) for b in blocks]


def _normalize_raw_yaml_items(raw_yaml: str, root_key: str) -> list[str]:
    """Normalize user-authored raw YAML list blocks into 2-space indented `- name: ...` blocks."""
    cleaned = raw_yaml.replace("\r\n", "\n").strip()
    if not cleaned:
        return []
    lines = cleaned.splitlines()
    first_non_comment = next(
        (ln for ln in lines if ln.strip() and not ln.strip().startswith("#")), ""
    )
    if re.match(rf"^{re.escape(root_key)}:\s*$", first_non_comment.strip()):
        if not first_non_comment.startswith(" "):
            return _split_yaml_list_blocks(cleaned, root_key)
    # Determine minimum leading spaces across `- name:` item headers
    item_indents = [
        len(ln) - len(ln.lstrip(" "))
        for ln in lines
        if re.match(r"^\s*-\s+name:\s*", ln)
    ]
    if not item_indents:
        return []
    base_indent = min(item_indents)
    normalized_lines: list[str] = [f"{root_key}:"]
    for ln in lines:
        s = ln.strip()
        if not s or s.startswith("#"):
            continue
        cur_indent = len(ln) - len(ln.lstrip(" "))
        rel = max(0, cur_indent - base_indent)
        normalized_lines.append(" " * (2 + rel) + ln.lstrip(" "))
    return _split_yaml_list_blocks("\n".join(normalized_lines), root_key)


def _re_int(block: str, pattern: str, default: int | None = None) -> int | None:
    m = re.search(pattern, block, re.M)
    if not m:
        return default
    try:
        return int(m.group(1), 0)
    except ValueError:
        return default


def _re_bool(block: str, pattern: str, default: bool = False) -> bool:
    m = re.search(pattern, block, re.M)
    if not m:
        return default
    return m.group(1).strip().lower() == "true"


def _re_str(block: str, pattern: str, default: str = "") -> str:
    m = re.search(pattern, block, re.M)
    if not m:
        return default
    return m.group(1).strip().strip("\"'")


def _adc_pin_from_unit_channel(chip: str, unit_id: str, channel_id: int | None) -> int | None:
    if channel_id is None:
        return None
    adc_map: dict[int, tuple[str, int]] = CHIP_GPIO_SPECS.get(chip, {}).get("adc_map", {})
    for pin, (u, ch) in adc_map.items():
        if u == unit_id and ch == channel_id:
            return pin
    return None


def get_chip_adc_catalog(chip: str) -> list[dict[str, Any]]:
    """Return ordered list of valid ADC GPIO options for a target chip."""
    spec = CHIP_GPIO_SPECS.get(chip, CHIP_GPIO_SPECS["esp32s3"])
    adc_map: dict[int, tuple[str, int]] = spec.get("adc_map", {})
    items: list[dict[str, Any]] = []
    for pin, (unit, ch) in sorted(adc_map.items(), key=lambda kv: (kv[1][0], kv[1][1])):
        unit_short = "ADC1" if unit == "ADC_UNIT_1" else "ADC2"
        note = "推荐 (不与 Wi-Fi 冲突)" if unit == "ADC_UNIT_1" else "与 Wi-Fi 共用仲裁器"
        items.append(
            {
                "pin": pin,
                "unit_id": unit,
                "channel_id": ch,
                "label": f"GPIO{pin} · {unit_short}_CH{ch} ({note})",
            }
        )
    return items


def _sanitize_c_ident(name: str) -> str:
    s = re.sub(r"[^a-zA-Z0-9_]", "_", name.strip())
    if s and not s[0].isalpha() and s[0] != "_":
        s = "_" + s
    return s or "field"


def _infer_c_type_for_param(ptype: str, raw_val: Any) -> str:
    if ptype == "bool":
        return "bool"
    if ptype == "float":
        return "float"
    if ptype == "string":
        return "const char *"
    try:
        ival = int(str(raw_val).strip(), 0)
    except (TypeError, ValueError):
        return "int32_t"
    if -128 <= ival <= 127:
        return "int8_t"
    if 0 <= ival <= 255:
        return "uint8_t"
    if -32768 <= ival <= 32767:
        return "int16_t"
    if 0 <= ival <= 65535:
        return "uint16_t"
    if -2147483648 <= ival <= 2147483647:
        return "int32_t"
    return "uint32_t"


def inspect_base_board_hardware(board_dir: Path, chip: str) -> dict[str, Any]:
    """Extract built-in buses, devices, occupied pins, and I2C addresses from a base board."""
    periph_path = board_dir / "board_peripherals.yaml"
    dev_path = board_dir / "board_devices.yaml"
    periph_text = periph_path.read_text(encoding="utf-8") if periph_path.is_file() else ""
    dev_text = dev_path.read_text(encoding="utf-8") if dev_path.is_file() else ""

    base_pins: list[dict[str, Any]] = []
    base_peripherals: list[dict[str, str]] = []
    i2c_info = {"port": 0, "sda": -1, "scl": -1, "pullup": True}
    rgb_pin: int | None = None
    has_builtin_display = False
    base_i2c_devices: list[dict[str, str]] = []

    for block in _split_yaml_list_blocks(periph_text, "peripherals"):
        name = _re_str(block, r"^\s*-\s*name:\s*(\S+)")
        ptype = _re_str(block, r"^\s*type:\s*(\S+)")
        if name and ptype:
            base_peripherals.append({"name": name, "type": ptype})
        if ptype == "i2c" and name == "i2c_master":
            port = _re_int(block, r"^\s*port:\s*(\d+)", 0) or 0
            sda = _re_int(block, r"^\s*sda:\s*(-?\d+)", -1)
            scl = _re_int(block, r"^\s*scl:\s*(-?\d+)", -1)
            pullup = _re_bool(block, r"^\s*enable_internal_pullup:\s*(true|false)", True)
            i2c_info = {"port": port, "sda": sda, "scl": scl, "pullup": pullup}
            if sda is not None and sda >= 0:
                base_pins.append({"pin": sda, "owner": "i2c_master.SDA", "overridable": "i2c_master"})
            if scl is not None and scl >= 0:
                base_pins.append({"pin": scl, "owner": "i2c_master.SCL", "overridable": "i2c_master"})
        elif ptype == "gpio":
            pin = _re_int(block, r"^\s*pin:\s*(-?\d+)")
            if pin is not None and pin >= 0:
                base_pins.append({"pin": pin, "owner": name, "overridable": None})
        elif ptype == "spi":
            mosi = _re_int(block, r"^\s*mosi_io_num:\s*(-?\d+)")
            sclk = _re_int(block, r"^\s*sclk_io_num:\s*(-?\d+)")
            miso = _re_int(block, r"^\s*miso_io_num:\s*(-?\d+)")
            for label, val in (("MOSI", mosi), ("SCLK", sclk), ("MISO", miso)):
                if val is not None and val >= 0:
                    base_pins.append({"pin": val, "owner": f"{name}.{label}", "overridable": None})
        elif ptype == "ledc":
            gnum = _re_int(block, r"^\s*gpio_num:\s*(-?\d+)")
            if gnum is not None and gnum >= 0:
                base_pins.append({"pin": gnum, "owner": name, "overridable": None})
        elif ptype == "i2s":
            for sig in ("mclk", "bclk", "ws", "dout", "din"):
                p = _re_int(block, rf"^\s*{sig}:\s*(-?\d+)")
                if p is not None and p >= 0 and not any(
                    x["pin"] == p and x["owner"].startswith("i2s_") for x in base_pins
                ):
                    base_pins.append({"pin": p, "owner": f"i2s_audio.{sig.upper()}", "overridable": None})
        elif ptype == "adc":
            unit = _re_str(block, r"^\s*unit_id:\s*(\S+)")
            ch = _re_int(block, r"^\s*channel_id:\s*(\d+)")
            adc_pin = _adc_pin_from_unit_channel(chip, unit, ch)
            if adc_pin is not None:
                base_pins.append({"pin": adc_pin, "owner": name, "overridable": None})
        elif ptype == "uart":
            for sig, key in (("TX", "tx_io_num"), ("RX", "rx_io_num"), ("RTS", "rts_io_num"), ("CTS", "cts_io_num")):
                p = _re_int(block, rf"^\s*{key}:\s*(-?\d+)")
                if p is not None and p >= 0:
                    base_pins.append({"pin": p, "owner": f"{name}.{sig}", "overridable": None})

    for block in _split_yaml_list_blocks(dev_text, "devices"):
        dname = _re_str(block, r"^\s*-\s*name:\s*(\S+)")
        dtype = _re_str(block, r"^\s*type:\s*(\S+)")
        if dtype == "led_strip":
            sp = _re_int(block, r"^\s*strip_gpio_num:\s*(-?\d+)")
            if sp is not None and sp >= 0:
                rgb_pin = sp
                base_pins.append({"pin": sp, "owner": f"{dname} (WS2812)", "overridable": "rgb_light"})
        elif dtype == "display_lcd":
            has_builtin_display = True
            for key, label in (
                ("cs_gpio_num", "LCD_CS"),
                ("dc_gpio_num", "LCD_DC"),
                ("reset_gpio_num", "LCD_RST"),
            ):
                p = _re_int(block, rf"^\s*{key}:\s*(-?\d+)")
                if p is not None and p >= 0:
                    base_pins.append({"pin": p, "owner": label, "overridable": None})
        elif dtype == "fs_fat":
            for sig in ("clk", "cmd", "d0"):
                p = _re_int(block, rf"^\s*{sig}:\s*(-?\d+)")
                if p is not None and p >= 0:
                    base_pins.append({"pin": p, "owner": f"sdcard.{sig.upper()}", "overridable": None})
        elif dtype == "camera":
            for key in (
                "vsync_io",
                "de_io",
                "pclk_io",
                "xclk_io",
                *(f"data_io_{i}" for i in range(8)),
            ):
                p = _re_int(block, rf"^\s*{key}:\s*(-?\d+)")
                if p is not None and p >= 0:
                    base_pins.append({"pin": p, "owner": f"camera.{key}", "overridable": None})
            base_i2c_devices.append({"name": "GC0308 Camera", "addr": "0x21"})
        elif dtype == "audio_codec":
            dchip = _re_str(block, r"^\s*chip:\s*(\S+)")
            raw_addr = _re_int(block, r"^\s*address:\s*(0x[0-9a-fA-F]+|\d+)")
            if raw_addr is not None:
                addr7 = raw_addr >> 1 if raw_addr > 0x7F or dchip in ("es8311", "es7210") else raw_addr
                base_i2c_devices.append({"name": f"{dname} ({dchip})", "addr": f"0x{addr7:02X}"})
        elif dtype == "gpio_expander":
            base_i2c_devices.append({"name": "PCA9557 IO Expander", "addr": "0x19"})
        elif dtype == "lcd_touch":
            base_i2c_devices.append({"name": "GT911 Touch", "addr": "0x5D"})

    return {
        "chip": chip,
        "i2c_master": i2c_info,
        "rgb_pin": rgb_pin,
        "has_builtin_display": has_builtin_display,
        "base_pins": base_pins,
        "base_peripherals": base_peripherals,
        "base_i2c_devices": base_i2c_devices,
    }


def _parse_custom_device_block(block: str, dname: str, dchip: str) -> dict[str, Any] | None:
    """Parse a scalar `type: custom` YAML device block into a visual custom_device dict.

    Returns None if `config:` uses nested objects/lists so the caller preserves the raw YAML block losslessly.
    """
    init_skip = _re_bool(block, r"^\s*init_skip:\s*(true|false)", False)
    lines = block.splitlines()
    in_config = False
    in_periphs = False
    periphs: list[str] = []
    params: list[dict[str, Any]] = []
    i2c_addr_str = ""

    for raw in lines[1:]:
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if indent == 4:
            in_config = stripped == "config:"
            in_periphs = stripped == "peripherals:"
            continue
        if in_periphs and indent >= 6:
            m_p = re.match(r"^\s*-\s*name:\s*(\S+)", raw)
            if m_p:
                periphs.append(m_p.group(1).strip().strip("\"'"))
        elif in_config:
            if indent != 6 or stripped.startswith("-"):
                return None
            m_kv = re.match(r"^\s*([A-Za-z0-9_.-]+):\s*(.*)$", raw)
            if not m_kv:
                return None
            key = m_kv.group(1).strip()
            val_raw = m_kv.group(2).split("#", 1)[0].strip()
            if not val_raw:
                # Nested mapping starts on next line -> preserve as raw YAML
                return None
            if key in ("i2c_addr", "i2c_address") and re.match(r"^(0x[0-9a-fA-F]+|\d+)$", val_raw):
                addr_int = int(val_raw, 0)
                i2c_addr_str = f"0x{addr_int:02X}"
                continue
            if val_raw.lower() in ("true", "false"):
                params.append({"key": key, "type": "bool", "value": val_raw.lower() == "true"})
            elif re.match(r"^0x[0-9a-fA-F]+$", val_raw):
                params.append({"key": key, "type": "hex", "value": val_raw})
            elif re.match(r"^-?\d+$", val_raw):
                params.append({"key": key, "type": "int", "value": int(val_raw, 10)})
            elif re.match(r"^-?\d+\.\d+$", val_raw):
                params.append({"key": key, "type": "float", "value": float(val_raw)})
            else:
                params.append({"key": key, "type": "string", "value": val_raw.strip("\"'")})

    return {
        "name": dname,
        "chip": dchip or "custom",
        "init_skip": init_skip,
        "i2c_addr": i2c_addr_str,
        "peripherals": periphs,
        "params": params,
    }


def parse_existing_amend_dir(amend_dir: Path, base_hw: dict[str, Any]) -> dict[str, Any]:
    """Reconstruct visual peripheral draft fields from an existing product's amend/ directory."""
    draft = default_peripherals_draft(base_hw)
    if not amend_dir.is_dir():
        return draft

    chip = str(base_hw.get("chip", "esp32s3"))
    manifest_file = amend_dir / "board_amend.yaml"
    periph_file = amend_dir / "peripherals_amend.yaml"
    dev_file = amend_dir / "devices_amend.yaml"
    manifest_text = manifest_file.read_text(encoding="utf-8") if manifest_file.is_file() else ""
    periph_text = periph_file.read_text(encoding="utf-8") if periph_file.is_file() else ""
    dev_text = dev_file.read_text(encoding="utf-8") if dev_file.is_file() else ""

    # Preserve extra apply files in board_amend.yaml (e.g. custom C factory hooks)
    standard_apply = {"peripherals_amend.yaml", "devices_amend.yaml", "setup_panel.c"}
    in_apply = False
    for raw in manifest_text.splitlines():
        s = raw.strip()
        if not s or s.startswith("#"):
            continue
        if re.match(r"^apply:\s*$", s):
            in_apply = True
            continue
        if in_apply:
            if not raw.startswith(" ") and not s.startswith("-"):
                break
            m_item = re.match(r"^\s*-\s*(\S+)", raw)
            if m_item:
                fname = m_item.group(1).strip().strip("\"'")
                if fname and fname not in standard_apply and fname not in draft["extra_apply_files"]:
                    draft["extra_apply_files"].append(fname)

    has_display_lcd_dev = any(
        _re_str(b, r"^\s*type:\s*(\S+)") == "display_lcd"
        for b in _split_yaml_list_blocks(dev_text, "devices")
    )

    gpio_periphs: dict[str, dict[str, Any]] = {}
    spi_bus_cfg: dict[str, Any] = {}
    ledc_cfg: dict[str, Any] = {}
    extra_periph_blocks: list[str] = []
    extra_device_blocks: list[str] = []

    for block in _split_yaml_list_blocks(periph_text, "peripherals"):
        name = _re_str(block, r"^\s*-\s*name:\s*(\S+)")
        ptype = _re_str(block, r"^\s*type:\s*(\S+)")
        role = _re_str(block, r"^\s*role:\s*(\S+)")
        if ptype == "i2c" and name == "i2c_master":
            sda = _re_int(block, r"^\s*sda:\s*(-?\d+)", draft["i2c_bus"]["sda"])
            scl = _re_int(block, r"^\s*scl:\s*(-?\d+)", draft["i2c_bus"]["scl"])
            port = _re_int(block, r"^\s*port:\s*(\d+)", draft["i2c_bus"]["port"])
            pull = _re_bool(block, r"^\s*enable_internal_pullup:\s*(true|false)", True)
            draft["i2c_bus"] = {
                "override_pins": True,
                "port": port if port is not None else 0,
                "sda": sda if sda is not None else 8,
                "scl": scl if scl is not None else 9,
                "enable_internal_pullup": pull,
            }
        elif ptype == "i2c":
            draft["custom_buses"].append(
                {
                    "kind": "i2c",
                    "name": name or "i2c_ext",
                    "port": _re_int(block, r"^\s*port:\s*(\d+)", 1) or 0,
                    "sda": _re_int(block, r"^\s*sda:\s*(-?\d+)", 4),
                    "scl": _re_int(block, r"^\s*scl:\s*(-?\d+)", 5),
                    "enable_internal_pullup": _re_bool(
                        block, r"^\s*enable_internal_pullup:\s*(true|false)", True
                    ),
                }
            )
        elif ptype == "gpio":
            pin = _re_int(block, r"^\s*pin:\s*(-?\d+)", 4)
            mode_raw = _re_str(block, r"^\s*mode:\s*(\S+)", "GPIO_MODE_INPUT")
            pull_up = _re_bool(block, r"^\s*pull_up:\s*(true|false)", True)
            pull_down = _re_bool(block, r"^\s*pull_down:\s*(true|false)", False)
            def_lvl = _re_int(block, r"^\s*default_level:\s*(\d+)", 0)
            gpio_periphs[name] = {
                "name": name,
                "pin": pin if pin is not None else 4,
                "mode": "OUTPUT" if "OUTPUT" in mode_raw else "INPUT",
                "pull_up": pull_up,
                "pull_down": pull_down,
                "default_level": def_lvl if def_lvl is not None else 0,
            }
        elif ptype == "spi" and name == "spi_display" and has_display_lcd_dev:
            spi_bus_cfg = {
                "spi_host": _re_str(block, r"^\s*spi_port:\s*(\S+)", "SPI3_HOST"),
                "mosi": _re_int(block, r"^\s*mosi_io_num:\s*(-?\d+)", 11),
                "sclk": _re_int(block, r"^\s*sclk_io_num:\s*(-?\d+)", 12),
            }
        elif ptype == "spi":
            draft["custom_buses"].append(
                {
                    "kind": "spi",
                    "name": name or "spi_ext",
                    "spi_host": _re_str(block, r"^\s*spi_port:\s*(\S+)", "SPI2_HOST"),
                    "mosi": _re_int(block, r"^\s*mosi_io_num:\s*(-?\d+)", -1),
                    "miso": _re_int(block, r"^\s*miso_io_num:\s*(-?\d+)", -1),
                    "sclk": _re_int(block, r"^\s*sclk_io_num:\s*(-?\d+)", 6),
                    "max_transfer_sz": _re_int(block, r"^\s*max_transfer_sz:\s*(\d+)", 4092) or 4092,
                }
            )
        elif ptype == "ledc" and name == "ledc_backlight" and has_display_lcd_dev:
            ledc_cfg = {
                "backlight_pin": _re_int(block, r"^\s*gpio_num:\s*(-?\d+)", 15),
                "backlight_invert": _re_bool(block, r"^\s*output_invert:\s*(true|false)", False),
            }
        elif ptype == "ledc":
            ch_raw = _re_str(block, r"^\s*channel:\s*(\S+)", "LEDC_CHANNEL_1")
            tm_raw = _re_str(block, r"^\s*timer_sel:\s*(\S+)", "LEDC_TIMER_1")
            ch_m = re.search(r"(\d+)$", ch_raw)
            tm_m = re.search(r"(\d+)$", tm_raw)
            draft["custom_buses"].append(
                {
                    "kind": "ledc",
                    "name": name or "pwm_out",
                    "pin": _re_int(block, r"^\s*gpio_num:\s*(-?\d+)", 6),
                    "freq_hz": _re_int(block, r"^\s*freq_hz:\s*(\d+)", 5000) or 5000,
                    "channel": int(ch_m.group(1)) if ch_m else 1,
                    "timer": int(tm_m.group(1)) if tm_m else 1,
                    "duty_resolution": _re_str(
                        block, r"^\s*duty_resolution:\s*(\S+)", "LEDC_TIMER_10_BIT"
                    ),
                    "duty": _re_int(block, r"^\s*duty:\s*(\d+)", 0) or 0,
                    "output_invert": _re_bool(block, r"^\s*output_invert:\s*(true|false)", False),
                }
            )
        elif ptype == "uart":
            unum_raw = _re_str(block, r"^\s*uart_num:\s*(\S+)", "UART_NUM_1")
            um = re.search(r"(\d+)$", unum_raw)
            draft["custom_buses"].append(
                {
                    "kind": "uart",
                    "name": name or "uart_ext",
                    "uart_num": int(um.group(1)) if um else 1,
                    "tx_pin": _re_int(block, r"^\s*tx_io_num:\s*(-?\d+)", -1),
                    "rx_pin": _re_int(block, r"^\s*rx_io_num:\s*(-?\d+)", -1),
                    "rts_pin": _re_int(block, r"^\s*rts_io_num:\s*(-?\d+)", -1),
                    "cts_pin": _re_int(block, r"^\s*cts_io_num:\s*(-?\d+)", -1),
                    "baud_rate": _re_int(block, r"^\s*baud_rate:\s*(\d+)", 115200) or 115200,
                    "uart_mode": _re_str(block, r"^\s*uart_mode:\s*(\S+)", "UART_MODE_UART"),
                    "rx_buffer_size": _re_int(block, r"^\s*rx_buffer_size:\s*(\d+)", 1024) or 1024,
                    "tx_buffer_size": _re_int(block, r"^\s*tx_buffer_size:\s*(\d+)", 256) or 256,
                }
            )
        elif ptype == "adc" and role == "oneshot":
            unit = _re_str(block, r"^\s*unit_id:\s*(\S+)", "ADC_UNIT_1")
            ch = _re_int(block, r"^\s*channel_id:\s*(\d+)", 0)
            adc_pin = _adc_pin_from_unit_channel(chip, unit, ch)
            if adc_pin is not None:
                draft["custom_buses"].append(
                    {
                        "kind": "adc",
                        "name": name or "adc_sensor",
                        "pin": adc_pin,
                        "atten": _re_str(block, r"^\s*atten:\s*(\S+)", "ADC_ATTEN_DB_12"),
                        "bit_width": _re_str(
                            block, r"^\s*bit_width:\s*(\S+)", "ADC_BITWIDTH_DEFAULT"
                        ),
                    }
                )
            else:
                extra_periph_blocks.append(block)
        else:
            extra_periph_blocks.append(block)

    consumed_gpios: set[str] = set()
    for block in _split_yaml_list_blocks(dev_text, "devices"):
        dname = _re_str(block, r"^\s*-\s*name:\s*(\S+)")
        dtype = _re_str(block, r"^\s*type:\s*(\S+)")
        dchip = _re_str(block, r"^\s*chip:\s*(\S+)")
        if dtype == "custom" and dchip in ("ssd1306", "sh1106") and draft["display"]["kind"] == "none":
            addr = _re_int(block, r"^\s*i2c_addr:\s*(0x[0-9a-fA-F]+|\d+)", 0x3C) or 0x3C
            col_off = _re_int(block, r"^\s*column_offset:\s*(\d+)", 0) or 0
            draft["display"]["kind"] = "ssd1306_oled"
            draft["display"]["oled"] = {
                "name": dname or "oled_display",
                "controller": "sh1106" if (dchip == "sh1106" or col_off == 2) else "ssd1306",
                "i2c_addr": f"0x{addr:02X}",
                "width": _re_int(block, r"^\s*width:\s*(\d+)", 128) or 128,
                "height": _re_int(block, r"^\s*height:\s*(\d+)", 64) or 64,
                "column_offset": col_off,
                "scl_speed_hz": _re_int(block, r"^\s*scl_speed_hz:\s*(\d+)", 400000) or 400000,
                "flip_horizontal": _re_bool(block, r"^\s*flip_horizontal:\s*(true|false)", False),
                "flip_vertical": _re_bool(block, r"^\s*flip_vertical:\s*(true|false)", False),
            }
        elif dtype == "display_lcd":
            pclk_hz = _re_int(block, r"^\s*pclk_hz:\s*(\d+)", 40_000_000) or 40_000_000
            draft["display"]["kind"] = "spi_lcd"
            draft["display"]["spi_lcd"].update(
                {
                    "spi_host": spi_bus_cfg.get("spi_host", "SPI3_HOST"),
                    "mosi": spi_bus_cfg.get("mosi", 11),
                    "sclk": spi_bus_cfg.get("sclk", 12),
                    "width": _re_int(block, r"^\s*x_max:\s*(\d+)", 240) or 240,
                    "height": _re_int(block, r"^\s*y_max:\s*(\d+)", 240) or 240,
                    "cs": _re_int(block, r"^\s*cs_gpio_num:\s*(-?\d+)", 10),
                    "dc": _re_int(block, r"^\s*dc_gpio_num:\s*(-?\d+)", 13),
                    "rst": _re_int(block, r"^\s*reset_gpio_num:\s*(-?\d+)", 14),
                    "pclk_mhz": max(1, pclk_hz // 1_000_000),
                    "invert_color": _re_bool(block, r"^\s*invert_color:\s*(true|false)", True),
                    "mirror_x": _re_bool(block, r"^\s*mirror_x:\s*(true|false)", False),
                    "mirror_y": _re_bool(block, r"^\s*mirror_y:\s*(true|false)", False),
                    "swap_xy": _re_bool(block, r"^\s*swap_xy:\s*(true|false)", False),
                    "backlight_enabled": bool(ledc_cfg),
                    "backlight_pin": ledc_cfg.get("backlight_pin", 15),
                    "backlight_invert": ledc_cfg.get("backlight_invert", False),
                }
            )
        elif dtype == "ledc_ctrl" and dname == "lcd_brightness" and has_display_lcd_dev:
            pct = _re_int(block, r"^\s*default_percent:\s*(\d+)", 85) or 85
            draft["display"]["spi_lcd"]["backlight_enabled"] = True
            draft["display"]["spi_lcd"]["backlight_percent"] = pct
        elif dtype == "button":
            periph_sec = block[block.find("peripherals:") :] if "peripherals:" in block else ""
            ref_gpio = _re_str(periph_sec, r"^\s*-\s*name:\s*(\S+)")
            ginfo = gpio_periphs.get(ref_gpio, {"pin": 4, "pull_up": True})
            if ref_gpio:
                consumed_gpios.add(ref_gpio)
            draft["buttons"].append(
                {
                    "name": dname or "user_button",
                    "pin": ginfo["pin"],
                    "active_level": _re_int(block, r"^\s*active_level:\s*(\d+)", 0) or 0,
                    "pull_up": ginfo.get("pull_up", True),
                    "short_press_ms": _re_int(block, r"^\s*short_press_time:\s*(\d+)", 180) or 180,
                    "long_press_ms": _re_int(block, r"^\s*long_press_time:\s*(\d+)", 1500) or 1500,
                }
            )
        elif dtype == "led_strip" and dname == "rgb_light":
            sp = _re_int(block, r"^\s*strip_gpio_num:\s*(-?\d+)", 38)
            mleds = _re_int(block, r"^\s*max_leds:\s*(\d+)", 1) or 1
            draft["rgb_override"] = {
                "enabled": True,
                "pin": sp if sp is not None else 38,
                "max_leds": mleds,
            }
        elif dtype == "custom":
            parsed_cdev = _parse_custom_device_block(block, dname or "custom_dev", dchip)
            if parsed_cdev is not None:
                draft["custom_devices"].append(parsed_cdev)
            else:
                extra_device_blocks.append(block)
        else:
            extra_device_blocks.append(block)

    for gname, ginfo in gpio_periphs.items():
        if gname in consumed_gpios:
            continue
        if gname.startswith("gpio_relay_"):
            rname = gname[len("gpio_relay_") :]
            draft["relays"].append(
                {
                    "name": rname or "relay_1",
                    "pin": ginfo["pin"],
                    "active_high": ginfo["default_level"] == 0,
                    "initial_on": False,
                }
            )
        else:
            draft["custom_gpios"].append(ginfo)

    if extra_periph_blocks:
        draft["extra_peripherals_yaml"] = "\n\n".join(extra_periph_blocks)
    if extra_device_blocks:
        draft["extra_devices_yaml"] = "\n\n".join(extra_device_blocks)

    return draft


def render_custom_peripherals_cpp_snippet(
    p: dict[str, Any],
    periph_types: dict[str, str],
) -> str:
    """Render ready-to-paste C++20 Board Manager accessor code for configured custom buses and devices."""
    custom_buses: list[dict[str, Any]] = p.get("custom_buses", [])
    custom_devices: list[dict[str, Any]] = p.get("custom_devices", [])
    custom_gpios: list[dict[str, Any]] = p.get("custom_gpios", [])
    if not custom_buses and not custom_devices and not custom_gpios:
        return ""

    used_types = {str(b.get("kind", "")) for b in custom_buses}
    if custom_gpios:
        used_types.add("gpio")
    for cdev in custom_devices:
        for pname in cdev.get("peripherals", []):
            if pname in periph_types:
                used_types.add(periph_types[pname])

    headers = ['#include "esp_board_manager.h"']
    if custom_devices:
        headers.append('#include "gen_board_device_custom.h"')
    if "i2c" in used_types:
        headers.append('#include "driver/i2c_master.h"')
    if "uart" in used_types:
        headers.append('#include "periph_uart.h"')
    if "adc" in used_types:
        headers.append('#include "periph_adc.h"')
    if "ledc" in used_types:
        headers.append('#include "periph_ledc.h"')
    if "spi" in used_types:
        headers.append('#include "periph_spi.h"')
    if "gpio" in used_types:
        headers.append('#include "periph_gpio.h"')

    lines: list[str] = [
        "// Auto-generated C++20 Board Manager binding helpers for custom peripherals.",
        *headers,
        "",
        "namespace rodak::custom_hw {",
        "",
    ]

    for cdev in custom_devices:
        dname = str(cdev.get("name", "custom_device")).strip()
        c_ident = _sanitize_c_ident(dname)
        struct_name = f"dev_custom_{c_ident}_config_t"
        lines.extend(
            [
                f"// Generated struct `{struct_name}` from amend/devices_amend.yaml:",
                f"inline const {struct_name}* Get{_to_pascal(c_ident)}Config() noexcept {{",
                "    void* raw_cfg = nullptr;",
                f'    if (esp_board_manager_get_device_config("{dname}", &raw_cfg) != ESP_OK) {{',
                "        return nullptr;",
                "    }",
                f"    return static_cast<const {struct_name}*>(raw_cfg);",
                "}",
                "",
            ]
        )

    handle_type_map = {
        "uart": ("const periph_uart_handle_t*", "raw_handle"),
        "adc": ("const periph_adc_handle_t*", "raw_handle"),
        "ledc": ("const periph_ledc_handle_t*", "raw_handle"),
        "spi": ("const periph_spi_handle_t*", "raw_handle"),
        "gpio": ("const periph_gpio_handle_t*", "raw_handle"),
        "i2c": ("i2c_master_bus_handle_t", "raw_handle"),
    }
    emitted_handles: set[str] = set()
    all_bus_entries = [
        *[(str(b.get("name", "")).strip(), str(b.get("kind", ""))) for b in custom_buses],
        *[(str(g.get("name", "")).strip(), "gpio") for g in custom_gpios],
    ]
    for cdev in custom_devices:
        for pname in cdev.get("peripherals", []):
            if pname in periph_types:
                all_bus_entries.append((pname, periph_types[pname]))

    for pname, pkind in all_bus_entries:
        if not pname or pname in emitted_handles or pkind not in handle_type_map:
            continue
        emitted_handles.add(pname)
        ret_type, _ = handle_type_map[pkind]
        fn_name = f"Get{_to_pascal(_sanitize_c_ident(pname))}Handle"
        lines.extend(
            [
                f"inline {ret_type} {fn_name}() noexcept {{",
                "    void* raw_handle = nullptr;",
                f'    if (esp_board_manager_get_periph_handle("{pname}", &raw_handle) != ESP_OK) {{',
                "        return nullptr;",
                "    }",
                f"    return static_cast<{ret_type}>(raw_handle);",
                "}",
                "",
            ]
        )

    lines.append("}  // namespace rodak::custom_hw")
    return "\n".join(lines)


def _to_pascal(snake: str) -> str:
    parts = [seg for seg in re.split(r"[^a-zA-Z0-9]+", snake) if seg]
    return "".join(seg[:1].upper() + seg[1:] for seg in parts) or "Device"


def evaluate_and_render_peripherals(
    raw_peripherals: dict[str, Any] | None,
    *,
    board_info: dict[str, Any],
    base_hw: dict[str, Any],
    features: list[str],
    stage_b: dict[str, Any],
    mode: str,
) -> dict[str, Any]:
    """Validate peripheral pinout & bus rules, build chip GPIO matrix, and render amend/ files."""
    chip = str(board_info["chip"])
    chip_spec = CHIP_GPIO_SPECS.get(chip, CHIP_GPIO_SPECS["esp32s3"])
    valid_pin_set = set(chip_spec["valid_pins"])
    adc_map: dict[int, tuple[str, int]] = chip_spec.get("adc_map", {})
    octal_psram_active = chip == "esp32s3" and (
        board_info["board"] == "rymcu_bigsmart"
        or (bool(stage_b.get("CONFIG_SPIRAM")) and bool(stage_b.get("CONFIG_SPIRAM_MODE_OCT")))
    )
    quad_psram_active = chip == "esp32" and bool(stage_b.get("CONFIG_SPIRAM"))

    p = default_peripherals_draft(base_hw)
    if isinstance(raw_peripherals, dict) and mode != "board":
        if isinstance(raw_peripherals.get("i2c_bus"), dict):
            p["i2c_bus"].update(raw_peripherals["i2c_bus"])
        if isinstance(raw_peripherals.get("display"), dict):
            disp_in = raw_peripherals["display"]
            if disp_in.get("kind") in ("none", "ssd1306_oled", "spi_lcd"):
                p["display"]["kind"] = disp_in["kind"]
            if isinstance(disp_in.get("oled"), dict):
                p["display"]["oled"].update(disp_in["oled"])
            if isinstance(disp_in.get("spi_lcd"), dict):
                p["display"]["spi_lcd"].update(disp_in["spi_lcd"])
        if isinstance(raw_peripherals.get("buttons"), list):
            p["buttons"] = [dict(b) for b in raw_peripherals["buttons"] if isinstance(b, dict)]
        if isinstance(raw_peripherals.get("relays"), list):
            p["relays"] = [dict(r) for r in raw_peripherals["relays"] if isinstance(r, dict)]
        if isinstance(raw_peripherals.get("rgb_override"), dict):
            p["rgb_override"].update(raw_peripherals["rgb_override"])
        if isinstance(raw_peripherals.get("custom_gpios"), list):
            p["custom_gpios"] = [
                dict(g) for g in raw_peripherals["custom_gpios"] if isinstance(g, dict)
            ]
        if isinstance(raw_peripherals.get("custom_buses"), list):
            p["custom_buses"] = [
                dict(b) for b in raw_peripherals["custom_buses"] if isinstance(b, dict)
            ]
        if isinstance(raw_peripherals.get("custom_devices"), list):
            norm_cdevs: list[dict[str, Any]] = []
            for cd in raw_peripherals["custom_devices"]:
                if not isinstance(cd, dict):
                    continue
                cd_copy = dict(cd)
                cd_copy["peripherals"] = [
                    str(x).strip()
                    for x in (cd.get("peripherals") or [])
                    if isinstance(x, str) and str(x).strip()
                ]
                cd_copy["params"] = [
                    dict(pr) for pr in (cd.get("params") or []) if isinstance(pr, dict)
                ]
                norm_cdevs.append(cd_copy)
            p["custom_devices"] = norm_cdevs
        if isinstance(raw_peripherals.get("extra_peripherals_yaml"), str):
            p["extra_peripherals_yaml"] = raw_peripherals["extra_peripherals_yaml"]
        if isinstance(raw_peripherals.get("extra_devices_yaml"), str):
            p["extra_devices_yaml"] = raw_peripherals["extra_devices_yaml"]
        if isinstance(raw_peripherals.get("extra_apply_files"), list):
            p["extra_apply_files"] = [
                str(f).strip()
                for f in raw_peripherals["extra_apply_files"]
                if isinstance(f, str) and SAFE_FILENAME_RE.match(str(f).strip())
            ]

    errors: list[dict[str, str]] = []
    warnings: list[dict[str, str]] = []

    i2c_overridden = bool(p["i2c_bus"].get("override_pins"))
    rgb_overridden = bool(p["rgb_override"].get("enabled"))
    disp_kind = str(p["display"]["kind"])
    extra_periph_blocks = _normalize_raw_yaml_items(p["extra_peripherals_yaml"], "peripherals")
    extra_device_blocks = _normalize_raw_yaml_items(p["extra_devices_yaml"], "devices")

    if p["extra_peripherals_yaml"].strip() and not extra_periph_blocks:
        errors.append(
            {
                "stage": "Extra Peripherals YAML",
                "message": "Raw peripherals_amend.yaml pass-through must start each entry with '- name: <periph_name>'",
            }
        )
    if p["extra_devices_yaml"].strip() and not extra_device_blocks:
        errors.append(
            {
                "stage": "Extra Devices YAML",
                "message": "Raw devices_amend.yaml pass-through must start each entry with '- name: <device_name>'",
            }
        )

    has_amend = (
        mode != "board"
        and (
            i2c_overridden
            or disp_kind != "none"
            or len(p["buttons"]) > 0
            or len(p["relays"]) > 0
            or rgb_overridden
            or len(p["custom_gpios"]) > 0
            or len(p["custom_buses"]) > 0
            or len(p["custom_devices"]) > 0
            or len(extra_periph_blocks) > 0
            or len(extra_device_blocks) > 0
        )
    )

    pin_claims: dict[int, list[dict[str, Any]]] = {}

    def claim_pin(
        pin_raw: Any,
        label: str,
        *,
        source: str = "custom",
        is_output: bool = True,
        needs_internal_pull: bool = False,
        allow_neg_one: bool = False,
    ) -> int:
        try:
            pin = int(pin_raw)
        except (TypeError, ValueError):
            errors.append(
                {"stage": "Peripheral GPIO", "message": f"{label}: invalid GPIO number {pin_raw!r}"}
            )
            return -1
        if allow_neg_one and pin == -1:
            return -1
        if pin not in valid_pin_set:
            errors.append(
                {
                    "stage": "Peripheral GPIO",
                    "message": f"{label}: GPIO{pin} does not exist on {chip_spec['chip_label']}",
                }
            )
            return pin
        if source == "custom":
            if pin in chip_spec["flash_forbidden"]:
                errors.append(
                    {
                        "stage": "Chip Reserved Pin",
                        "message": f"{label}: GPIO{pin} is wired to internal SPI Flash on {chip} and cannot be used",
                    }
                )
            elif octal_psram_active and pin in chip_spec["octal_psram_pins"]:
                errors.append(
                    {
                        "stage": "Octal PSRAM Pin",
                        "message": f"{label}: GPIO{pin} is occupied by Octal SPI PSRAM on {chip}",
                    }
                )
            elif quad_psram_active and pin in chip_spec["quad_psram_pins"]:
                errors.append(
                    {
                        "stage": "PSRAM Pin",
                        "message": f"{label}: GPIO{pin} is occupied by SPI PSRAM on {chip}",
                    }
                )
            if pin in chip_spec["input_only"]:
                if is_output:
                    errors.append(
                        {
                            "stage": "Electrical DRC",
                            "message": f"{label}: GPIO{pin} on {chip} is input-only and cannot drive outputs",
                        }
                    )
                elif needs_internal_pull:
                    warnings.append(
                        {
                            "stage": "Electrical Pull-up Note",
                            "message": (
                                f"{label}: GPIO{pin} on {chip} has no internal pull-up/down resistor; "
                                "connect an external 4.7k~10kΩ resistor on the PCB/breadboard."
                            ),
                        }
                    )
        pin_claims.setdefault(pin, []).append(
            {"source": source, "label": label, "is_output": is_output}
        )
        return pin

    # Track all declared peripheral names & types for custom_device binding checks
    periph_registry: dict[str, dict[str, str]] = {}
    for bp_meta in base_hw.get("base_peripherals", []):
        periph_registry[bp_meta["name"]] = {
            "name": bp_meta["name"],
            "type": bp_meta["type"],
            "source": "base",
        }
    if "i2c_master" not in periph_registry and base_hw.get("i2c_master", {}).get("sda", -1) >= 0:
        periph_registry["i2c_master"] = {"name": "i2c_master", "type": "i2c", "source": "base"}

    amend_periph_names: set[str] = set()

    def register_amend_periph(pname: str, ptype: str, stage_label: str, allow_override: set[str] = frozenset()) -> None:
        if pname in amend_periph_names or (
            pname in periph_registry and pname not in allow_override
        ):
            errors.append(
                {
                    "stage": stage_label,
                    "message": f"Duplicate or colliding peripheral name '{pname}'",
                }
            )
        amend_periph_names.add(pname)
        periph_registry[pname] = {"name": pname, "type": ptype, "source": "amend"}

    # Track bus hardware resource ports/channels to catch port collisions
    used_i2c_ports: dict[int, str] = {}
    base_i2c = base_hw.get("i2c_master") or {}
    if not i2c_overridden and int(base_i2c.get("sda", -1)) >= 0:
        used_i2c_ports[int(base_i2c.get("port", 0))] = "i2c_master"

    used_spi_hosts: dict[str, str] = {}
    used_ledc_channels: dict[int, str] = {}
    used_uart_ports: dict[int, str] = {}

    # 1. Seed base board pins (skipping any base peripheral explicitly overridden by user)
    for bp in base_hw.get("base_pins", []):
        if bp.get("overridable") == "i2c_master" and i2c_overridden:
            continue
        if bp.get("overridable") == "rgb_light" and rgb_overridden:
            continue
        claim_pin(bp["pin"], f"板载:{bp['owner']}", source="base", is_output=False)

    # 2. Custom I2C bus pins
    max_i2c_ports = int(chip_spec.get("max_i2c_ports", 2))
    if i2c_overridden:
        register_amend_periph("i2c_master", "i2c", "I2C Bus", allow_override={"i2c_master"})
        claim_pin(p["i2c_bus"].get("sda"), "i2c_master.SDA", is_output=True)
        claim_pin(p["i2c_bus"].get("scl"), "i2c_master.SCL", is_output=True)
        port_num = int(p["i2c_bus"].get("port", 0))
        if not (0 <= port_num < max_i2c_ports):
            errors.append(
                {
                    "stage": "I2C Bus",
                    "message": f"I2C port {port_num} is invalid on {chip} (valid: 0..{max_i2c_ports - 1})",
                }
            )
        else:
            used_i2c_ports[port_num] = "i2c_master"

    # 3. Display peripheral validation
    seen_device_names: set[str] = {"boot_button"}
    if disp_kind == "ssd1306_oled":
        oled = p["display"]["oled"]
        oname = str(oled.get("name", "oled_display")).strip()
        if not IDENTIFIER_RE.match(oname):
            errors.append(
                {
                    "stage": "OLED Device",
                    "message": f"OLED device name {oname!r} must be lowercase snake_case",
                }
            )
        seen_device_names.add(oname)
        if "iot_kit" not in features:
            errors.append(
                {
                    "stage": "OLED Module Gate",
                    "message": "SSD1306/SH1106 OLED display requires Stage A feature 'iot_kit'",
                }
            )
        elif not bool(stage_b.get("CONFIG_RODAKOS_IOT_DRIVER_SSD1306", True)):
            errors.append(
                {
                    "stage": "OLED Driver Gate",
                    "message": "SSD1306/SH1106 OLED display requires Stage B CONFIG_RODAKOS_IOT_DRIVER_SSD1306=y",
                }
            )
    elif disp_kind == "spi_lcd":
        lcd = p["display"]["spi_lcd"]
        seen_device_names.add("display_lcd")
        spi_host = str(lcd.get("spi_host", "SPI3_HOST"))
        if spi_host not in chip_spec["valid_spi_hosts"]:
            errors.append(
                {
                    "stage": "SPI LCD Host",
                    "message": f"SPI host '{spi_host}' is not supported on {chip} (valid: {list(chip_spec['valid_spi_hosts'])})",
                }
            )
        else:
            used_spi_hosts[spi_host] = "spi_display"
        register_amend_periph("spi_display", "spi", "SPI LCD", allow_override={"spi_display"})
        if base_hw.get("has_builtin_display"):
            warnings.append(
                {
                    "stage": "Display Override",
                    "message": f"Board '{board_info['board']}' already declares a built-in display_lcd; amendment will override its parameters.",
                }
            )
        if "ui" not in features:
            errors.append(
                {
                    "stage": "SPI LCD Module Gate",
                    "message": "SPI ST7789 color LCD requires Stage A feature 'ui' (LVGL)",
                }
            )
        claim_pin(lcd.get("mosi"), "spi_display.MOSI", is_output=True)
        claim_pin(lcd.get("sclk"), "spi_display.SCLK", is_output=True)
        claim_pin(lcd.get("cs"), "display_lcd.CS", is_output=True, allow_neg_one=True)
        claim_pin(lcd.get("dc"), "display_lcd.DC", is_output=True)
        claim_pin(lcd.get("rst"), "display_lcd.RST", is_output=True, allow_neg_one=True)
        if bool(lcd.get("backlight_enabled", True)):
            seen_device_names.add("lcd_brightness")
            register_amend_periph(
                "ledc_backlight", "ledc", "SPI LCD Backlight", allow_override={"ledc_backlight"}
            )
            used_ledc_channels[0] = "ledc_backlight"
            claim_pin(lcd.get("backlight_pin"), "ledc_backlight", is_output=True)

    # 4. External GPIO Buttons
    for idx, btn in enumerate(p["buttons"], start=1):
        bname = str(btn.get("name", f"user_button_{idx}")).strip()
        if not IDENTIFIER_RE.match(bname):
            errors.append(
                {
                    "stage": "Button Peripheral",
                    "message": f"Button #{idx} name {bname!r} must be lowercase snake_case",
                }
            )
        elif bname in seen_device_names:
            errors.append(
                {
                    "stage": "Button Peripheral",
                    "message": f"Duplicate button/device name '{bname}'",
                }
            )
        seen_device_names.add(bname)
        register_amend_periph(f"gpio_{bname}", "gpio", "Button Peripheral")
        claim_pin(
            btn.get("pin"),
            f"按键:{bname} (source_id={idx})",
            is_output=False,
            needs_internal_pull=bool(btn.get("pull_up", True)),
        )

    # 5. GPIO Relays
    if p["relays"]:
        if "iot_kit" not in features:
            errors.append(
                {
                    "stage": "Relay Module Gate",
                    "message": "GPIO Relay channels require Stage A feature 'iot_kit'",
                }
            )
        elif not bool(stage_b.get("CONFIG_RODAKOS_IOT_DRIVER_RELAY", True)):
            errors.append(
                {
                    "stage": "Relay Driver Gate",
                    "message": "GPIO Relay channels require Stage B CONFIG_RODAKOS_IOT_DRIVER_RELAY=y",
                }
            )
    seen_relay_names: set[str] = set()
    for idx, rel in enumerate(p["relays"], start=1):
        rname = str(rel.get("name", f"relay_{idx}")).strip()
        if not IDENTIFIER_RE.match(rname):
            errors.append(
                {
                    "stage": "Relay Peripheral",
                    "message": f"Relay #{idx} name {rname!r} must be lowercase snake_case",
                }
            )
        elif rname in seen_relay_names:
            errors.append({"stage": "Relay Peripheral", "message": f"Duplicate relay name '{rname}'"})
        seen_relay_names.add(rname)
        register_amend_periph(f"gpio_relay_{rname}", "gpio", "Relay Peripheral")
        claim_pin(rel.get("pin"), f"继电器:{rname}", is_output=True)

    # 6. WS2812 RGB Override
    if rgb_overridden:
        claim_pin(p["rgb_override"].get("pin"), "rgb_light (WS2812)", is_output=True)

    # 7. Custom GPIOs
    for idx, cg in enumerate(p["custom_gpios"], start=1):
        gname = str(cg.get("name", f"gpio_ext_{idx}")).strip()
        if not IDENTIFIER_RE.match(gname):
            errors.append(
                {
                    "stage": "Custom GPIO",
                    "message": f"Custom GPIO #{idx} name {gname!r} must be lowercase snake_case",
                }
            )
        else:
            register_amend_periph(gname, "gpio", "Custom GPIO")
        is_out = str(cg.get("mode", "OUTPUT")).upper() == "OUTPUT"
        claim_pin(
            cg.get("pin"),
            f"自定义:{gname}",
            is_output=is_out,
            needs_internal_pull=bool(cg.get("pull_up") or cg.get("pull_down")),
        )

    # 8. Generic Custom Buses (UART / ADC / LEDC PWM / extra I2C / extra SPI)
    for idx, bus in enumerate(p["custom_buses"], start=1):
        bkind = str(bus.get("kind", "uart")).strip().lower()
        bname = str(bus.get("name", f"{bkind}_{idx}")).strip()
        if bkind not in ("uart", "adc", "ledc", "i2c", "spi"):
            errors.append(
                {
                    "stage": "Custom Bus",
                    "message": f"Custom bus #{idx} has unsupported kind {bkind!r}",
                }
            )
            continue
        if not IDENTIFIER_RE.match(bname):
            errors.append(
                {
                    "stage": "Custom Bus",
                    "message": f"Custom {bkind.upper()} bus #{idx} name {bname!r} must be lowercase snake_case",
                }
            )
        else:
            register_amend_periph(bname, bkind, f"Custom {bkind.upper()} Bus")

        if bkind == "uart":
            try:
                unum = int(bus.get("uart_num", 1))
            except (TypeError, ValueError):
                unum = -1
            max_uarts = int(chip_spec.get("max_uart_ports", 3))
            if not (0 <= unum < max_uarts):
                errors.append(
                    {
                        "stage": "Custom UART Bus",
                        "message": f"{bname}: UART_NUM_{unum} does not exist on {chip} (valid: 0..{max_uarts - 1})",
                    }
                )
            elif unum in used_uart_ports:
                errors.append(
                    {
                        "stage": "Custom UART Bus",
                        "message": f"UART_NUM_{unum} is shared by multiple UART peripherals: {used_uart_ports[unum]} vs {bname}",
                    }
                )
            else:
                used_uart_ports[unum] = bname
                if unum == 0:
                    warnings.append(
                        {
                            "stage": "UART0 Console Note",
                            "message": f"{bname} uses UART_NUM_0, which is normally shared with the ESP-IDF serial log console.",
                        }
                    )
            tx_p = claim_pin(bus.get("tx_pin", -1), f"UART:{bname}.TX", is_output=True, allow_neg_one=True)
            rx_p = claim_pin(bus.get("rx_pin", -1), f"UART:{bname}.RX", is_output=False, allow_neg_one=True)
            claim_pin(bus.get("rts_pin", -1), f"UART:{bname}.RTS", is_output=True, allow_neg_one=True)
            claim_pin(bus.get("cts_pin", -1), f"UART:{bname}.CTS", is_output=False, allow_neg_one=True)
            if tx_p == -1 and rx_p == -1:
                errors.append(
                    {
                        "stage": "Custom UART Bus",
                        "message": f"{bname}: at least one of TX or RX pin must be assigned (>= 0)",
                    }
                )
            umode = str(bus.get("uart_mode", "UART_MODE_UART"))
            if umode not in VALID_UART_MODES:
                errors.append(
                    {
                        "stage": "Custom UART Bus",
                        "message": f"{bname}: invalid uart_mode {umode!r}",
                    }
                )
        elif bkind == "adc":
            apin = claim_pin(bus.get("pin", -1), f"ADC:{bname}", is_output=False)
            if apin in adc_map:
                unit_id, ch_id = adc_map[apin]
                bus["resolved_unit_id"] = unit_id
                bus["resolved_channel_id"] = ch_id
                if unit_id == "ADC_UNIT_2":
                    warnings.append(
                        {
                            "stage": "ADC2 Wi-Fi Arbiter Note",
                            "message": (
                                f"{bname}: GPIO{apin} maps to {unit_id}_CH{ch_id} on {chip}, which shares "
                                "hardware arbiter with Wi-Fi RF. Prefer ADC_UNIT_1 pins while Wi-Fi is active."
                            ),
                        }
                    )
            elif apin in valid_pin_set:
                valid_adc1 = [f"GPIO{gp}" for gp, (u, _) in sorted(adc_map.items()) if u == "ADC_UNIT_1"]
                errors.append(
                    {
                        "stage": "Custom ADC Channel",
                        "message": (
                            f"{bname}: GPIO{apin} is not an ADC-capable analog pin on {chip} "
                            f"(recommended ADC1 pins: {', '.join(valid_adc1)})"
                        ),
                    }
                )
            atten = str(bus.get("atten", "ADC_ATTEN_DB_12"))
            if atten not in VALID_ADC_ATTENS:
                errors.append(
                    {
                        "stage": "Custom ADC Channel",
                        "message": f"{bname}: invalid ADC attenuation {atten!r}",
                    }
                )
        elif bkind == "ledc":
            claim_pin(bus.get("pin", -1), f"PWM:{bname}", is_output=True)
            try:
                lch = int(bus.get("channel", 1))
                ltm = int(bus.get("timer", 1))
            except (TypeError, ValueError):
                lch, ltm = -1, -1
            max_lch = int(chip_spec.get("max_ledc_channels", 8))
            if not (0 <= lch < max_lch):
                errors.append(
                    {
                        "stage": "Custom LEDC PWM",
                        "message": f"{bname}: LEDC_CHANNEL_{lch} is out of range on {chip} (valid: 0..{max_lch - 1})",
                    }
                )
            elif lch in used_ledc_channels:
                errors.append(
                    {
                        "stage": "Custom LEDC PWM",
                        "message": f"LEDC_CHANNEL_{lch} is used by both {used_ledc_channels[lch]} and {bname}",
                    }
                )
            else:
                used_ledc_channels[lch] = bname
            if not (0 <= ltm <= 3):
                errors.append(
                    {
                        "stage": "Custom LEDC PWM",
                        "message": f"{bname}: LEDC_TIMER_{ltm} must be between 0 and 3",
                    }
                )
            res = str(bus.get("duty_resolution", "LEDC_TIMER_10_BIT"))
            if res not in VALID_LEDC_RESOLUTIONS:
                errors.append(
                    {
                        "stage": "Custom LEDC PWM",
                        "message": f"{bname}: unsupported duty_resolution {res!r}",
                    }
                )
        elif bkind == "i2c":
            if bname == "i2c_master":
                errors.append(
                    {
                        "stage": "Custom I2C Bus",
                        "message": "To remap onboard 'i2c_master', enable the 'i2c_master 引脚重映射' toggle instead of adding a duplicate bus.",
                    }
                )
            claim_pin(bus.get("sda", -1), f"I2C:{bname}.SDA", is_output=True)
            claim_pin(bus.get("scl", -1), f"I2C:{bname}.SCL", is_output=True)
            try:
                iport = int(bus.get("port", 1))
            except (TypeError, ValueError):
                iport = -1
            if not (0 <= iport < max_i2c_ports):
                errors.append(
                    {
                        "stage": "Custom I2C Bus",
                        "message": f"{bname}: I2C port {iport} does not exist on {chip} (valid: 0..{max_i2c_ports - 1})",
                    }
                )
            elif iport in used_i2c_ports:
                errors.append(
                    {
                        "stage": "Custom I2C Bus",
                        "message": f"I2C port {iport} is already used by '{used_i2c_ports[iport]}'; choose another port or share '{used_i2c_ports[iport]}'",
                    }
                )
            else:
                used_i2c_ports[iport] = bname
        elif bkind == "spi":
            shost = str(bus.get("spi_host", "SPI2_HOST"))
            if shost not in chip_spec["valid_spi_hosts"]:
                errors.append(
                    {
                        "stage": "Custom SPI Bus",
                        "message": f"{bname}: SPI host '{shost}' is not supported on {chip} (valid: {list(chip_spec['valid_spi_hosts'])})",
                    }
                )
            elif shost in used_spi_hosts:
                errors.append(
                    {
                        "stage": "Custom SPI Bus",
                        "message": f"SPI host '{shost}' is already assigned to '{used_spi_hosts[shost]}'",
                    }
                )
            else:
                used_spi_hosts[shost] = bname
            mosi_p = claim_pin(bus.get("mosi", -1), f"SPI:{bname}.MOSI", is_output=True, allow_neg_one=True)
            miso_p = claim_pin(bus.get("miso", -1), f"SPI:{bname}.MISO", is_output=False, allow_neg_one=True)
            claim_pin(bus.get("sclk", -1), f"SPI:{bname}.SCLK", is_output=True)
            if mosi_p == -1 and miso_p == -1:
                errors.append(
                    {
                        "stage": "Custom SPI Bus",
                        "message": f"{bname}: at least one of MOSI or MISO must be assigned (>= 0)",
                    }
                )

    # 9. Scan Raw Extra Peripherals YAML for peripheral names & pin claims
    for block in extra_periph_blocks:
        ename = _re_str(block, r"^\s*-\s*name:\s*(\S+)")
        etype = _re_str(block, r"^\s*type:\s*(\S+)", "raw")
        if ename:
            register_amend_periph(ename, etype, "Extra Peripherals YAML", allow_override=set(periph_registry))
        for pin_key in ("pin", "gpio_num", "tx_io_num", "rx_io_num", "sda", "scl", "mosi_io_num", "miso_io_num", "sclk_io_num"):
            pval = _re_int(block, rf"^\s*{pin_key}:\s*(-?\d+)")
            if pval is not None and pval >= 0:
                claim_pin(pval, f"YAML:{ename or 'raw'}.{pin_key}", is_output=(pin_key not in ("rx_io_num", "miso_io_num")))

    # 10. Generic `type: custom` Devices Validation
    custom_dev_summaries: list[dict[str, Any]] = []
    for idx, cdev in enumerate(p["custom_devices"], start=1):
        dname = str(cdev.get("name", f"custom_dev_{idx}")).strip()
        dchip = str(cdev.get("chip", "custom")).strip() or "custom"
        if not IDENTIFIER_RE.match(dname):
            errors.append(
                {
                    "stage": "Custom Device",
                    "message": f"Custom device #{idx} name {dname!r} must be lowercase snake_case",
                }
            )
        elif dname in seen_device_names:
            errors.append(
                {
                    "stage": "Custom Device",
                    "message": f"Duplicate device name '{dname}'",
                }
            )
        seen_device_names.add(dname)

        bound_periphs = [str(x).strip() for x in (cdev.get("peripherals") or []) if str(x).strip()]
        for bp_name in bound_periphs:
            if bp_name not in periph_registry:
                errors.append(
                    {
                        "stage": "Custom Device Binding",
                        "message": (
                            f"Custom device '{dname}' references unknown peripheral '{bp_name}' "
                            f"(available: {', '.join(sorted(periph_registry))})"
                        ),
                    }
                )

        seen_pkeys: set[str] = set()
        c_fields_preview: list[str] = []
        addr_raw = str(cdev.get("i2c_addr", "")).strip()
        if addr_raw:
            c_fields_preview.append("uint8_t i2c_addr;")
        for pidx, prm in enumerate(cdev.get("params") or [], start=1):
            pkey = str(prm.get("key", "")).strip()
            ptype = str(prm.get("type", "int")).strip().lower()
            pval = prm.get("value", 0)
            if not IDENTIFIER_RE.match(pkey):
                errors.append(
                    {
                        "stage": "Custom Device Config",
                        "message": f"Custom device '{dname}' param #{pidx} key {pkey!r} must be lowercase snake_case",
                    }
                )
                continue
            if pkey in seen_pkeys or (addr_raw and pkey == "i2c_addr"):
                errors.append(
                    {
                        "stage": "Custom Device Config",
                        "message": f"Custom device '{dname}' repeats config key '{pkey}'",
                    }
                )
                continue
            seen_pkeys.add(pkey)
            if ptype not in VALID_CUSTOM_PARAM_TYPES:
                errors.append(
                    {
                        "stage": "Custom Device Config",
                        "message": f"Custom device '{dname}' key '{pkey}' has invalid type {ptype!r}",
                    }
                )
                continue
            if ptype == "int":
                try:
                    int(str(pval).strip(), 10)
                except (TypeError, ValueError):
                    errors.append(
                        {
                            "stage": "Custom Device Config",
                            "message": f"Custom device '{dname}.{pkey}': invalid integer value {pval!r}",
                        }
                    )
            elif ptype == "hex":
                if not re.match(r"^0x[0-9a-fA-F]+$", str(pval).strip()):
                    errors.append(
                        {
                            "stage": "Custom Device Config",
                            "message": f"Custom device '{dname}.{pkey}': hex value {pval!r} must match 0x...",
                        }
                    )
            elif ptype == "float":
                try:
                    float(str(pval).strip())
                except (TypeError, ValueError):
                    errors.append(
                        {
                            "stage": "Custom Device Config",
                            "message": f"Custom device '{dname}.{pkey}': invalid float value {pval!r}",
                        }
                    )
            c_fields_preview.append(f"{_infer_c_type_for_param(ptype, pval)} {_sanitize_c_ident(pkey)};")

        custom_dev_summaries.append(
            {
                "name": dname,
                "chip": dchip,
                "c_struct_name": f"dev_custom_{_sanitize_c_ident(dname)}_config_t",
                "c_fields": c_fields_preview,
            }
        )

    # 11. Detect multi-owner GPIO pin collisions!
    for pin_num, claims in sorted(pin_claims.items()):
        if len(claims) > 1 and any(c["source"] == "custom" for c in claims):
            owners_str = " vs ".join(c["label"] for c in claims)
            errors.append(
                {
                    "stage": "GPIO Pin Conflict",
                    "message": f"GPIO{pin_num} is assigned to multiple peripherals: {owners_str}",
                }
            )

    # 12. Build I2C Bus Address Map & Check Collisions (per I2C bus, defaulting to i2c_master)
    i2c_devices: list[dict[str, str]] = list(base_hw.get("base_i2c_devices", []))
    if "iot_kit" in features:
        if bool(stage_b.get("CONFIG_RODAKOS_IOT_DRIVER_AHT20", True)):
            i2c_devices.append({"name": "AHT20 温湿度 (自动探测)", "addr": "0x38", "bus": "i2c_master"})
        if bool(stage_b.get("CONFIG_RODAKOS_IOT_DRIVER_SHT3X", True)):
            i2c_devices.append({"name": "SHT3x 温湿度 (自动探测)", "addr": "0x44", "bus": "i2c_master"})
    if "motion" in features:
        i2c_devices.append({"name": "QMI8658 六轴 IMU", "addr": "0x6B", "bus": "i2c_master"})
    if disp_kind == "ssd1306_oled":
        addr_raw = str(p["display"]["oled"].get("i2c_addr", "0x3C")).strip()
        try:
            addr_val = int(addr_raw, 0)
            addr_norm = f"0x{addr_val:02X}"
            if not (0x08 <= addr_val <= 0x77):
                errors.append(
                    {
                        "stage": "I2C Address",
                        "message": f"OLED I2C 7-bit address {addr_norm} is outside valid range 0x08..0x77",
                    }
                )
        except ValueError:
            addr_norm = addr_raw
            errors.append({"stage": "I2C Address", "message": f"Invalid OLED I2C address {addr_raw!r}"})
        i2c_devices.append(
            {
                "name": f"{p['display']['oled'].get('name', 'oled_display')} ({p['display']['oled'].get('controller', 'ssd1306')})",
                "addr": addr_norm,
                "bus": "i2c_master",
            }
        )

    for cdev in p["custom_devices"]:
        addr_raw = str(cdev.get("i2c_addr", "")).strip()
        if not addr_raw:
            continue
        dname = str(cdev.get("name", "custom_dev")).strip()
        dchip = str(cdev.get("chip", "custom")).strip() or "custom"
        bound_i2c_buses = [
            bp for bp in (cdev.get("peripherals") or [])
            if periph_registry.get(bp, {}).get("type") == "i2c"
        ]
        target_bus = bound_i2c_buses[0] if bound_i2c_buses else "i2c_master"
        if not bound_i2c_buses:
            warnings.append(
                {
                    "stage": "Custom I2C Binding",
                    "message": f"Custom device '{dname}' declares I2C address {addr_raw} but has not bound an I2C bus in 'peripherals' (e.g. 'i2c_master').",
                }
            )
        try:
            addr_val = int(addr_raw, 0)
            addr_norm = f"0x{addr_val:02X}"
            if not (0x08 <= addr_val <= 0x77):
                errors.append(
                    {
                        "stage": "I2C Address",
                        "message": f"Custom device '{dname}' I2C 7-bit address {addr_norm} is outside valid range 0x08..0x77",
                    }
                )
        except ValueError:
            addr_norm = addr_raw
            errors.append(
                {
                    "stage": "I2C Address",
                    "message": f"Custom device '{dname}' has invalid I2C address {addr_raw!r}",
                }
            )
        label_bus = "" if target_bus == "i2c_master" else f" [{target_bus}]"
        i2c_devices.append(
            {
                "name": f"{dname} ({dchip}){label_bus}",
                "addr": addr_norm,
                "bus": target_bus,
            }
        )

    for block in extra_device_blocks:
        ed_name = _re_str(block, r"^\s*-\s*name:\s*(\S+)", "raw_dev")
        ed_addr = _re_int(block, r"^\s*i2c_addr(?:ess)?:\s*(0x[0-9a-fA-F]+|\d+)")
        if ed_addr is not None:
            i2c_devices.append({"name": f"{ed_name} (YAML)", "addr": f"0x{ed_addr:02X}", "bus": "i2c_master"})

    by_bus_addr: dict[tuple[str, str], list[str]] = {}
    for idev in i2c_devices:
        bus_key = idev.get("bus", "i2c_master")
        by_bus_addr.setdefault((bus_key, idev["addr"].upper()), []).append(idev["name"])
    for (bus_k, addr_k), names in sorted(by_bus_addr.items()):
        if len(names) > 1:
            errors.append(
                {
                    "stage": "I2C Address Conflict",
                    "message": f"I2C 7-bit address {addr_k} on '{bus_k}' is shared by multiple devices: {' & '.join(names)}",
                }
            )

    # 13. Build Visual Chip GPIO Matrix
    pin_matrix: list[dict[str, Any]] = []
    for g in chip_spec["valid_pins"]:
        claims = pin_claims.get(g, [])
        note = chip_spec["special_notes"].get(g, "")
        if g in adc_map:
            u_str, ch_num = adc_map[g]
            adc_tag = f"{'ADC1' if u_str == 'ADC_UNIT_1' else 'ADC2'}_CH{ch_num}"
            note = f"{adc_tag} · {note}" if note else adc_tag
        if (
            g in chip_spec["flash_forbidden"]
            or (octal_psram_active and g in chip_spec["octal_psram_pins"])
            or (quad_psram_active and g in chip_spec["quad_psram_pins"])
        ):
            pstate = "conflict" if any(c["source"] == "custom" for c in claims) else "forbidden"
            owners = [c["label"] for c in claims] or ["SPI Flash / PSRAM 保留"]
        elif len(claims) > 1 and any(c["source"] == "custom" for c in claims):
            pstate = "conflict"
            owners = [c["label"] for c in claims]
        elif any(c["source"] == "custom" for c in claims):
            pstate = "custom"
            owners = [c["label"] for c in claims]
        elif claims:
            pstate = "base"
            owners = [c["label"] for c in claims]
        elif g in chip_spec["input_only"]:
            pstate = "input_only"
            owners = []
        else:
            pstate = "free"
            owners = []
        pin_matrix.append(
            {
                "pin": g,
                "state": pstate,
                "owners": owners,
                "note": note,
            }
        )

    amend_files = (
        render_amend_files(
            p,
            board_name=str(board_info["board"]),
            chip=chip,
            base_has_display=bool(base_hw.get("has_builtin_display")),
        )
        if has_amend
        else {}
    )

    periph_type_lookup = {k: v["type"] for k, v in periph_registry.items()}
    custom_cpp_preview = render_custom_peripherals_cpp_snippet(p, periph_type_lookup) if mode != "board" else ""

    effective_i2c = (
        {
            "port": int(p["i2c_bus"]["port"]),
            "sda": int(p["i2c_bus"]["sda"]),
            "scl": int(p["i2c_bus"]["scl"]),
            "pullup": bool(p["i2c_bus"]["enable_internal_pullup"]),
            "overridden": True,
        }
        if i2c_overridden
        else {**base_hw.get("i2c_master", {}), "overridden": False}
    )

    return {
        "normalized": p,
        "has_amend": has_amend,
        "chip_label": chip_spec["chip_label"],
        "adc_pins": get_chip_adc_catalog(chip),
        "available_peripherals": sorted(
            periph_registry.values(), key=lambda x: (0 if x["source"] == "amend" else 1, x["name"])
        ),
        "custom_device_summaries": custom_dev_summaries,
        "custom_cpp_preview": custom_cpp_preview,
        "effective_i2c": effective_i2c,
        "i2c_devices": i2c_devices,
        "pin_matrix": pin_matrix,
        "amend_files": amend_files,
        "errors": errors,
        "warnings": warnings,
    }


def _format_yaml_param_value(ptype: str, raw_val: Any) -> str:
    if ptype == "bool":
        if isinstance(raw_val, str):
            return "true" if raw_val.strip().lower() in ("true", "1", "yes") else "false"
        return "true" if bool(raw_val) else "false"
    if ptype == "hex":
        s = str(raw_val).strip()
        try:
            return f"0x{int(s, 0):X}"
        except ValueError:
            return s or "0x00"
    if ptype == "int":
        try:
            return str(int(str(raw_val).strip(), 0))
        except ValueError:
            return "0"
    if ptype == "float":
        try:
            fval = float(str(raw_val).strip())
            s = str(fval)
            return s if "." in s else f"{s}.0"
        except ValueError:
            return "0.0"
    escaped = str(raw_val).replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def render_amend_files(
    p: dict[str, Any],
    *,
    board_name: str,
    chip: str = "esp32s3",
    base_has_display: bool = False,
) -> dict[str, str]:
    """Render Board Manager -a/--amend files (board_amend.yaml, peripherals_amend.yaml, devices_amend.yaml, setup_panel.c)."""
    periph_blocks: list[str] = []
    device_blocks: list[str] = []
    need_setup_panel = False
    adc_map: dict[int, tuple[str, int]] = CHIP_GPIO_SPECS.get(
        chip, CHIP_GPIO_SPECS["esp32s3"]
    ).get("adc_map", {})

    # 1. I2C Bus Pin Override
    if p["i2c_bus"].get("override_pins"):
        ib = p["i2c_bus"]
        pull_s = "true" if ib.get("enable_internal_pullup", True) else "false"
        periph_blocks.append(
            "\n".join(
                [
                    "  - name: i2c_master",
                    "    type: i2c",
                    "    role: master",
                    "    config:",
                    f"      port: {int(ib.get('port', 0))}",
                    "      clk_source: I2C_CLK_SRC_DEFAULT",
                    "      pins:",
                    f"        sda: {int(ib.get('sda', 8))}",
                    f"        scl: {int(ib.get('scl', 9))}",
                    f"      enable_internal_pullup: {pull_s}",
                ]
            )
        )

    # 2. Display Peripherals & Devices
    disp_kind = p["display"]["kind"]
    if disp_kind == "ssd1306_oled":
        oled = p["display"]["oled"]
        oname = str(oled.get("name", "oled_display")).strip()
        ctrl = str(oled.get("controller", "ssd1306")).strip()
        try:
            addr_val = int(str(oled.get("i2c_addr", "0x3C")), 0)
        except ValueError:
            addr_val = 0x3C
        col_off = int(oled.get("column_offset", 2 if ctrl == "sh1106" else 0))
        fh = "true" if oled.get("flip_horizontal") else "false"
        fv = "true" if oled.get("flip_vertical") else "false"
        device_blocks.append(
            "\n".join(
                [
                    f"  - name: {oname}",
                    f"    chip: {ctrl}",
                    "    type: custom",
                    "    init_skip: true",
                    "    config:",
                    f"      i2c_addr: 0x{addr_val:02X}",
                    f"      width: {int(oled.get('width', 128))}",
                    f"      height: {int(oled.get('height', 64))}",
                    f"      column_offset: {col_off}",
                    "      contrast: 0xCF",
                    f"      flip_horizontal: {fh}",
                    f"      flip_vertical: {fv}",
                    f"      scl_speed_hz: {int(oled.get('scl_speed_hz', 400000))}",
                    "      reprobe_interval_ms: 5000",
                    "    peripherals:",
                    "      - name: i2c_master",
                ]
            )
        )
    elif disp_kind == "spi_lcd":
        lcd = p["display"]["spi_lcd"]
        w = int(lcd.get("width", 240))
        h = int(lcd.get("height", 240))
        max_xfer = max(4800, w * 20 * 2)
        periph_blocks.append(
            "\n".join(
                [
                    "  - name: spi_display",
                    "    type: spi",
                    "    role: master",
                    "    config:",
                    "      spi_bus_config:",
                    f"        spi_port: {lcd.get('spi_host', 'SPI3_HOST')}",
                    f"        mosi_io_num: {int(lcd.get('mosi', 11))}",
                    f"        sclk_io_num: {int(lcd.get('sclk', 12))}",
                    f"        max_transfer_sz: {max_xfer}",
                ]
            )
        )
        rst_pin = int(lcd.get("rst", 14))
        need_rst = "true" if rst_pin >= 0 else "false"
        inv_c = "true" if lcd.get("invert_color", True) else "false"
        mx = "true" if lcd.get("mirror_x", False) else "false"
        my = "true" if lcd.get("mirror_y", False) else "false"
        sxy = "true" if lcd.get("swap_xy", False) else "false"
        pclk_hz = int(lcd.get("pclk_mhz", 40)) * 1_000_000
        device_blocks.append(
            "\n".join(
                [
                    "  - name: display_lcd",
                    "    chip: st7789",
                    "    type: display_lcd",
                    "    sub_type: spi",
                    "    version: default",
                    "    config:",
                    f"      invert_color: {inv_c}",
                    f"      need_reset: {need_rst}",
                    f"      mirror_x: {mx}",
                    f"      mirror_y: {my}",
                    f"      swap_xy: {sxy}",
                    f"      x_max: {w}",
                    f"      y_max: {h}",
                    "      io_spi_config:",
                    f"        cs_gpio_num: {int(lcd.get('cs', 10))}",
                    f"        dc_gpio_num: {int(lcd.get('dc', 13))}",
                    "        spi_mode: 0",
                    f"        pclk_hz: {pclk_hz}",
                    "        trans_queue_depth: 4",
                    "        lcd_cmd_bits: 8",
                    "        lcd_param_bits: 8",
                    "        flags:",
                    "          sio_mode: false",
                    "      lcd_panel_config:",
                    f"        reset_gpio_num: {rst_pin}",
                    '        rgb_ele_order: "LCD_RGB_ELEMENT_ORDER_RGB"',
                    "        bits_per_pixel: 16",
                    "        vendor_config: NULL",
                    "    peripherals:",
                    "      - name: spi_display",
                ]
            )
        )
        if not base_has_display:
            need_setup_panel = True

        if bool(lcd.get("backlight_enabled", True)):
            bl_inv = "true" if lcd.get("backlight_invert", False) else "false"
            bl_pct = min(100, max(1, int(lcd.get("backlight_percent", 85))))
            periph_blocks.append(
                "\n".join(
                    [
                        "  - name: ledc_backlight",
                        "    type: ledc",
                        "    role: none",
                        "    config:",
                        f"      gpio_num: {int(lcd.get('backlight_pin', 15))}",
                        "      freq_hz: 25000",
                        "      duty: 0",
                        "      duty_resolution: LEDC_TIMER_10_BIT",
                        f"      output_invert: {bl_inv}",
                    ]
                )
            )
            device_blocks.append(
                "\n".join(
                    [
                        "  - name: lcd_brightness",
                        "    type: ledc_ctrl",
                        "    version: default",
                        "    config:",
                        f"      default_percent: {bl_pct}",
                        "    peripherals:",
                        "      - name: ledc_backlight",
                    ]
                )
            )

    # 3. External GPIO Buttons
    for idx, btn in enumerate(p["buttons"], start=1):
        bname = str(btn.get("name", f"user_button_{idx}")).strip()
        gperiph = f"gpio_{bname}"
        act_lvl = 1 if int(btn.get("active_level", 0)) == 1 else 0
        pull_up_b = bool(btn.get("pull_up", act_lvl == 0))
        pull_down_b = not pull_up_b and act_lvl == 1
        def_lvl = 0 if act_lvl == 1 else 1
        periph_blocks.append(
            "\n".join(
                [
                    f"  - name: {gperiph}",
                    "    type: gpio",
                    "    role: io",
                    "    config:",
                    f"      pin: {int(btn.get('pin', 4))}",
                    "      mode: GPIO_MODE_INPUT",
                    f"      pull_up: {'true' if pull_up_b else 'false'}",
                    f"      pull_down: {'true' if pull_down_b else 'false'}",
                    "      intr_type: GPIO_INTR_DISABLE",
                    f"      default_level: {def_lvl}",
                ]
            )
        )
        device_blocks.append(
            "\n".join(
                [
                    f"  - name: {bname}",
                    "    type: button",
                    "    sub_type: gpio",
                    "    config:",
                    f"      active_level: {act_lvl}",
                    f"      long_press_time: {int(btn.get('long_press_ms', 1500))}",
                    f"      short_press_time: {int(btn.get('short_press_ms', 180))}",
                    "      events_cfg:",
                    "        press_down: true",
                    "        press_up: true",
                    "        single_click: true",
                    "        double_click: true",
                    "        multi_click: false",
                    "        long_press_start: true",
                    "        long_press_up: true",
                    "        long_press_hold: false",
                    "        press_repeat: false",
                    "        press_repeat_done: false",
                    "        press_end: false",
                    "    peripherals:",
                    f"      - name: {gperiph}",
                ]
            )
        )

    # 4. GPIO Relays (pre-latched output GPIOs)
    for idx, rel in enumerate(p["relays"], start=1):
        rname = str(rel.get("name", f"relay_{idx}")).strip()
        active_high = bool(rel.get("active_high", True))
        init_on = bool(rel.get("initial_on", False))
        level = (1 if active_high else 0) if init_on else (0 if active_high else 1)
        periph_blocks.append(
            "\n".join(
                [
                    f"  - name: gpio_relay_{rname}",
                    "    type: gpio",
                    "    role: io",
                    "    config:",
                    f"      pin: {int(rel.get('pin', 5))}",
                    "      mode: GPIO_MODE_OUTPUT",
                    "      pull_up: false",
                    "      pull_down: false",
                    "      intr_type: GPIO_INTR_DISABLE",
                    f"      default_level: {level}",
                ]
            )
        )

    # 5. WS2812 RGB Light Override
    if p["rgb_override"].get("enabled"):
        rgb = p["rgb_override"]
        mleds = max(1, int(rgb.get("max_leds", 1)))
        device_blocks.append(
            "\n".join(
                [
                    "  - name: rgb_light",
                    "    chip: ws2812",
                    "    type: led_strip",
                    "    sub_type: rmt",
                    "    version: default",
                    "    config:",
                    f"      strip_gpio_num: {int(rgb.get('pin', 38))}",
                    f"      max_leds: {mleds}",
                    "      led_model: LED_MODEL_WS2812",
                    "      color_component_format: LED_STRIP_COLOR_COMPONENT_FMT_GRB",
                    "      invert_out: false",
                    "      logical_lights:",
                    "        - id: board_rgb",
                    "          title: Board RGB",
                    "          first_led: 0",
                    f"          led_count: {mleds}",
                    "      rmt:",
                    "        clk_src: RMT_CLK_SRC_DEFAULT",
                    "        resolution_hz: 10000000",
                    "        mem_block_symbols: 0",
                    "        with_dma: false",
                ]
            )
        )

    # 6. Custom GPIOs
    for idx, cg in enumerate(p["custom_gpios"], start=1):
        gname = str(cg.get("name", f"gpio_ext_{idx}")).strip()
        gmode = (
            "GPIO_MODE_OUTPUT"
            if str(cg.get("mode", "OUTPUT")).upper() == "OUTPUT"
            else "GPIO_MODE_INPUT"
        )
        periph_blocks.append(
            "\n".join(
                [
                    f"  - name: {gname}",
                    "    type: gpio",
                    "    role: io",
                    "    config:",
                    f"      pin: {int(cg.get('pin', 4))}",
                    f"      mode: {gmode}",
                    f"      pull_up: {'true' if cg.get('pull_up') else 'false'}",
                    f"      pull_down: {'true' if cg.get('pull_down') else 'false'}",
                    "      intr_type: GPIO_INTR_DISABLE",
                    f"      default_level: {1 if int(cg.get('default_level', 0)) == 1 else 0}",
                ]
            )
        )

    # 7. Generic Custom Buses (UART / ADC / LEDC / extra I2C / extra SPI)
    for idx, bus in enumerate(p.get("custom_buses", []), start=1):
        bkind = str(bus.get("kind", "uart")).strip().lower()
        bname = str(bus.get("name", f"{bkind}_{idx}")).strip()
        if bkind == "uart":
            unum = int(bus.get("uart_num", 1))
            umode = str(bus.get("uart_mode", "UART_MODE_UART"))
            if umode not in VALID_UART_MODES:
                umode = "UART_MODE_UART"
            periph_blocks.append(
                "\n".join(
                    [
                        f"  - name: {bname}",
                        "    type: uart",
                        "    role: master",
                        "    config:",
                        f"      uart_num: UART_NUM_{unum}",
                        f"      rx_buffer_size: {max(129, int(bus.get('rx_buffer_size', 1024)))}",
                        f"      tx_buffer_size: {max(0, int(bus.get('tx_buffer_size', 256)))}",
                        f"      tx_io_num: {int(bus.get('tx_pin', -1))}",
                        f"      rx_io_num: {int(bus.get('rx_pin', -1))}",
                        f"      rts_io_num: {int(bus.get('rts_pin', -1))}",
                        f"      cts_io_num: {int(bus.get('cts_pin', -1))}",
                        f"      uart_mode: {umode}",
                        "      use_queue: false",
                        "      intr_alloc_flags: 0",
                        "      uart_config:",
                        f"        baud_rate: {max(300, int(bus.get('baud_rate', 115200)))}",
                        "        data_bits: UART_DATA_8_BITS",
                        "        parity: UART_PARITY_DISABLE",
                        "        stop_bits: UART_STOP_BITS_1",
                        "        flow_ctrl: UART_HW_FLOWCTRL_DISABLE",
                    ]
                )
            )
        elif bkind == "adc":
            apin = int(bus.get("pin", 1))
            unit_id, ch_id = adc_map.get(apin, ("ADC_UNIT_1", 0))
            atten = str(bus.get("atten", "ADC_ATTEN_DB_12"))
            if atten not in VALID_ADC_ATTENS:
                atten = "ADC_ATTEN_DB_12"
            periph_blocks.append(
                "\n".join(
                    [
                        f"  - name: {bname}",
                        "    type: adc",
                        "    role: oneshot",
                        "    config:",
                        f"      unit_id: {unit_id}",
                        f"      atten: {atten}",
                        f"      bit_width: {bus.get('bit_width', 'ADC_BITWIDTH_DEFAULT')}",
                        f"      channel_id: {ch_id}  # GPIO{apin}",
                        "      clk_src: ADC_RTC_CLK_SRC_DEFAULT",
                        "      ulp_mode: ADC_ULP_MODE_DISABLE",
                    ]
                )
            )
        elif bkind == "ledc":
            lch = max(0, int(bus.get("channel", 1)))
            ltm = max(0, min(3, int(bus.get("timer", 1))))
            res = str(bus.get("duty_resolution", "LEDC_TIMER_10_BIT"))
            if res not in VALID_LEDC_RESOLUTIONS:
                res = "LEDC_TIMER_10_BIT"
            inv_s = "true" if bus.get("output_invert") else "false"
            periph_blocks.append(
                "\n".join(
                    [
                        f"  - name: {bname}",
                        "    type: ledc",
                        "    role: none",
                        "    config:",
                        f"      gpio_num: {int(bus.get('pin', 6))}",
                        f"      channel: LEDC_CHANNEL_{lch}",
                        f"      timer_sel: LEDC_TIMER_{ltm}",
                        f"      freq_hz: {max(1, int(bus.get('freq_hz', 5000)))}",
                        f"      duty: {max(0, int(bus.get('duty', 0)))}",
                        f"      duty_resolution: {res}",
                        f"      output_invert: {inv_s}",
                    ]
                )
            )
        elif bkind == "i2c":
            pull_s = "true" if bus.get("enable_internal_pullup", True) else "false"
            periph_blocks.append(
                "\n".join(
                    [
                        f"  - name: {bname}",
                        "    type: i2c",
                        "    role: master",
                        "    config:",
                        f"      port: {int(bus.get('port', 1))}",
                        "      clk_source: I2C_CLK_SRC_DEFAULT",
                        "      pins:",
                        f"        sda: {int(bus.get('sda', 4))}",
                        f"        scl: {int(bus.get('scl', 5))}",
                        f"      enable_internal_pullup: {pull_s}",
                    ]
                )
            )
        elif bkind == "spi":
            periph_blocks.append(
                "\n".join(
                    [
                        f"  - name: {bname}",
                        "    type: spi",
                        "    role: master",
                        "    config:",
                        "      spi_bus_config:",
                        f"        spi_port: {bus.get('spi_host', 'SPI2_HOST')}",
                        f"        mosi_io_num: {int(bus.get('mosi', -1))}",
                        f"        miso_io_num: {int(bus.get('miso', -1))}",
                        f"        sclk_io_num: {int(bus.get('sclk', 6))}",
                        f"        max_transfer_sz: {max(64, int(bus.get('max_transfer_sz', 4092)))}",
                    ]
                )
            )

    # 8. Raw Extra Peripherals YAML Pass-Through
    periph_blocks.extend(_normalize_raw_yaml_items(p.get("extra_peripherals_yaml", ""), "peripherals"))

    # 9. Generic `type: custom` Devices
    for idx, cdev in enumerate(p.get("custom_devices", []), start=1):
        dname = str(cdev.get("name", f"custom_dev_{idx}")).strip()
        dchip = str(cdev.get("chip", "custom")).strip() or "custom"
        init_skip = bool(cdev.get("init_skip", True))
        dev_lines = [
            f"  - name: {dname}",
            f"    chip: {dchip}",
            "    type: custom",
        ]
        if init_skip:
            dev_lines.append("    init_skip: true")

        cfg_lines: list[str] = []
        addr_raw = str(cdev.get("i2c_addr", "")).strip()
        if addr_raw:
            try:
                cfg_lines.append(f"      i2c_addr: 0x{int(addr_raw, 0):02X}")
            except ValueError:
                cfg_lines.append(f"      i2c_addr: {addr_raw}")
        for prm in cdev.get("params") or []:
            pkey = str(prm.get("key", "")).strip()
            if not pkey or (addr_raw and pkey == "i2c_addr"):
                continue
            ptype = str(prm.get("type", "int")).strip().lower()
            cfg_lines.append(f"      {pkey}: {_format_yaml_param_value(ptype, prm.get('value', 0))}")

        if cfg_lines:
            dev_lines.append("    config:")
            dev_lines.extend(cfg_lines)
        else:
            dev_lines.extend(["    config:", "      enabled: true"])

        bound_periphs = [str(x).strip() for x in (cdev.get("peripherals") or []) if str(x).strip()]
        if bound_periphs:
            dev_lines.append("    peripherals:")
            for bp_name in bound_periphs:
                dev_lines.append(f"      - name: {bp_name}")
        device_blocks.append("\n".join(dev_lines))

    # 10. Raw Extra Devices YAML Pass-Through
    device_blocks.extend(_normalize_raw_yaml_items(p.get("extra_devices_yaml", ""), "devices"))

    files: dict[str, str] = {}
    apply_entries: list[str] = []
    if periph_blocks:
        files["peripherals_amend.yaml"] = "peripherals:\n" + "\n\n".join(periph_blocks) + "\n"
        apply_entries.append("peripherals_amend.yaml")
    if device_blocks:
        files["devices_amend.yaml"] = "devices:\n" + "\n\n".join(device_blocks) + "\n"
        apply_entries.append("devices_amend.yaml")
    if need_setup_panel:
        files["setup_panel.c"] = SETUP_PANEL_ST7789_C
        apply_entries.append("setup_panel.c")
    for extra_file in p.get("extra_apply_files", []):
        if extra_file not in apply_entries:
            apply_entries.append(extra_file)

    if apply_entries:
        apply_yaml = "\n".join(f"  - {entry}" for entry in apply_entries)
        files["board_amend.yaml"] = (
            'version: "1.0"\n'
            f'description: "RodakOS Visual Configurator hardware amendment on {board_name}"\n'
            f"apply:\n{apply_yaml}\n"
        )

    return files
