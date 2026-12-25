# Home Icon Visual Refresh

> Language: [简体中文](../icon-visual-refresh.md) | **English**

Status: implemented, host-verified, and checked on `COM3` hardware for palette colors, rounded-square shapes, press feedback, and the Arrange header. Media coral shows minor RGB565 banding, accepted as is. Swipe smoothness with the 25-app test population remains open (see [Verification Status](#verification-status)).

Goal: replace hash-randomized circular icon tiles with a unified icon system featuring category-stable colors, 46 px rounded-square tiles, vertical two-stop gradients, and inset press feedback. Desktop tiles still render inside the existing draw-event callback, adding zero extra LVGL child objects.

## Scope

- Desktop Home grid icons, the `All Apps` overflow tile, folder tiles, and `2×2` folder mini-previews.
- `All Apps` and open-folder collection row icons.
- The Arrange editor header preview (`rodakos_modules/rodakos_apps/apps/home/home_app.cc`, upgraded from its earlier 40 px circle).
- Batch 1 retained Font Awesome glyphs, while Batch 2 replaced all UI icons with MIT-licensed Ionicons outline glyphs (see [Icon Glyphs](#icon-glyphs)).
- Zero PNG assets, zero Appearance package coupling, and zero new third-party runtime libraries.

## Verified LVGL 9.3 Facts

RodakOS pins `lvgl/lvgl 9.3.0` in `dependencies.lock`. Auditing upstream `v9.3.0` confirmed these behaviors:

- **No runtime gradient dithering**: LVGL v9 removed v8's `LV_DITHER_GRADIENT` and `dither_mode` (`lvgl/lvgl#6013`), truncating RGB565 channels directly (`& 0xF8` / `& 0xFC`) without rounding.
- **Rounded vertical two-stop gradients work without complex-gradient flags**: `LV_GRAD_DIR_VER` is a basic gradient and does not require `LV_USE_DRAW_SW_COMPLEX_GRADIENTS` (needed only for angled, radial, or conical fills). It requires only `LV_DRAW_SW_COMPLEX=1` for radius masking (already enabled in `sdkconfig` and host `lv_conf.h`) with `LV_GRADIENT_MAX_STOPS=2`.
- **Embedded draw descriptor**: `lv_draw_rect_dsc_t::bg_grad` embeds an `lv_grad_dsc_t` struct (`stops[]`, `stops_count`, `dir`) by value rather than by pointer.
- **Widget style path**: `lv_obj_set_style_bg_grad_color` paired with `lv_obj_set_style_bg_grad_dir(LV_GRAD_DIR_VER)` needs no external static gradient descriptor.
- **Color darkening math**: `lv_color_darken(c, lvl)` calls `lv_color_mix(black, c, lvl)`, where `lvl = 31` darkens by ~12% and `lvl = 26` darkens by ~10%.
- **Short-lived per-draw allocation**: software gradient fills allocate a temporary row map (~`h * 4` bytes plus header, ~200 B for a 46 px tile) via `lv_malloc` and free it before returning. Current `rodakos_ui` enables `CONFIG_LV_USE_CUSTOM_MALLOC=y` (`rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`), routing LVGL allocations to PSRAM first with internal fallback while keeping persistent widget and heap counts unchanged.
- **State changes without distinct styles skip invalidation**: desktop tiles call `lv_obj_remove_style_all`, so `update_obj_state` sees `LV_STYLE_STATE_CMP_SAME` and skips redraw unless event handlers call `lv_obj_invalidate` explicitly.
- **Scroll takeover clears `LV_STATE_PRESSED` without `PRESS_LOST`**: when a press turns into a page swipe, `lv_indev_scroll_handler` strips `LV_STATE_PRESSED` directly. Draw callbacks must therefore query `lv_obj_has_state(obj, LV_STATE_PRESSED)` rather than storing a separate pressed bit in `TilePayload`.
- **Input resets also clear `LV_STATE_PRESSED` silently**: `lv_indev_reset` (called in `rodakos_modules/rodakos_ui/phone_os/input_router.cc`, `rodakos_modules/rodakos_ui/phone_os/phone_shell.cc`, and `rodakos_modules/rodakos_ui/phone_ui/phone_ui.cc`) removes `LV_STATE_PRESSED` without invalidating, so tiles must also invalidate on `LV_EVENT_INDEV_RESET`.
- **Host framebuffers use `XRGB8888`** (`tests/home_ui/framebuffer_test_helpers.h`), meaning RGB565 banding requires on-device panel inspection.

## Design

- Dimensions: desktop tile `46×46` (radius `14`), Arrange header `40×40` (radius `12`), collection row icon `28×28` (radius `8`).
- Fill: vertical two-stop gradient from the palette slot color at top to `lv_color_darken(top, 31)` at bottom.
- Glyph: centered white glyph using `PhoneIconFontLarge()` (30 px) on desktop tiles and `PhoneIconFont()` (20 px) on rows and Arrange headers.
- Folder mini-previews (`16 px` on desktop, `12 px` in Arrange): flat slot colors to avoid 16-row RGB565 quantization noise.
- Folder outer tile: radius `14`, flat `bg_tertiary`, `2×2` mini-previews with radius `5` (desktop) or `3` (Arrange).
- `All Apps` overflow tile: radius `14`, theme primary gradient, foreground glyph and count rendered in theme `accent_text` for legibility on light custom primaries.

### Palette Slots

Named slot constants live in `rodakos_modules/rodakos_ui/phone_ui/rodakos_theme.h` (such as `RODAKOS_ICON_SLOT_SYSTEM`), keeping an 8-entry array so `rodakos_theme_set_custom` and `rodakos_theme_apply_preset_primary` copy it unchanged:

| Slot | Role | `dark` | `light` | `blue` | `green` |
| --- | --- | --- | --- | --- | --- |
| 0 | System, slate | `5A6E8C` | `52637E` | `667A98` | `62759A` |
| 1 | Media, coral | `D0644E` | `C4553E` | `D46A52` | `D2674F` |
| 2 | Tools, blue | `3D7DD3` | `2F6CC2` | `4A8BE6` | `4082D8` |
| 3 | Games, green | `3A9A5F` | `2E8550` | `3E9E63` | `2F9C86` |
| 4 | Neutral, warm gray | `7A7068` | `6E645C` | `857A71` | `847970` |
| 5 | Warm, amber | `B87A22` | `A86C17` | `BC7E26` | `BA7C24` |
| 6 | Cool, teal | `23919F` | `1C7F8C` | `2496A0` | `2A8FB0` |
| 7 | Alert, rose | `C23A6E` | `B2305F` | `C8406F` | `C63E6E` |

The `green` preset shifts Games toward teal-green and Cool toward cyan for background separation. Offline contrast checks with RGB565 truncation verified at least `3.35:1` white-glyph contrast on top stops. Bottom-stop contrast against `bg_primary` reaches at least `2.49:1` (dark) and `4.35:1` (light), with `>= 44` Euclidean RGB distance between slots.

### App Mapping

`PhoneAppDescriptor` (`rodakos_modules/rodakos_ui/phone_os/phone_app.h`) adds `PhoneAppIconTint` (`kDefault`, `kNeutral`, `kWarm`, `kCool`, `kAlert`) after `category`. `kDefault` uses the category slot while explicit tints spread the 15 visible BigSmart apps evenly across the palette (Stage A trimming rules live in `rodakos_modules/rodakos_apps/apps/app_features.h`):

| Palette slot | Built-in app IDs |
| --- | --- |
| System slate | `settings`, `system` |
| Media coral | `music`, `camera`, `recorder` |
| Tools blue | `calendar`, `gyro` |
| Cool teal | `assistant`, `smart` |
| Warm amber | `clock`, `photos`, `themes` |
| Alert rose | `wol`, `messages` |
| Neutral warm gray | `files`, 25-app hardware test items, unregistered preview fallback |
| Games green | (no built-in app assigned) |

### Press Feedback

While `LV_STATE_PRESSED` is active, the desktop tile draws centered at `44×44` (1 px inset) and darkens both gradient stops with `lv_color_darken(..., 26)`. The title label never shifts or scales, and zero timers or animations run.

## Implementation Notes

- One helper in `rodakos_modules/rodakos_apps/apps/home/home_app.cc` maps `PhoneAppDescriptor*` (or `nullptr`) to `{top, bottom}` colors with optional pressed darkening. Desktop draw events populate `lv_draw_rect_dsc_t::bg_grad`, rows/headers/`All Apps` apply local gradient styles, and folder mini-previews apply flat `bg_color`.
- Removing `IconColorIndex` routes folder mini-previews through `registry().FindById` for consistent category and tint resolution.
- `AppButtonEvent` calls `lv_obj_invalidate(target)` on `LV_EVENT_PRESSED`, `LV_EVENT_RELEASED`, `LV_EVENT_PRESS_LOST`, and `LV_EVENT_INDEV_RESET`, while `LV_EVENT_DRAW_MAIN_END` reads `lv_obj_has_state(obj, LV_STATE_PRESSED)`.
- `rodakos_theme_icon_color(int)` keeps its signature with semantic slot indices.

## Test Plan

Host suite (`tests/home_ui`) checks:

- **Gradient and radius**: pixel 4 px below top is brighter than 4 px above bottom (matching `lv_color_darken(top, 31)`). Corner pixels match page background, and row 4 width is at least 36 px.
- **Deterministic mapping**: `settings` matches `system`, `music` matches `camera`, `assistant` (`kCool`) differs from `calendar` (`kDefault`), and same-category untinted apps match regardless of ID string.
- **Press lifecycle**: 46 px idle shrinks to 44 px darkened on press and restores 46 px idle color after release, scroll takeover, or `lv_indev_reset`.
- **Palette and overflow contrast**: all four presets meet contrast and RGB-distance bounds, and light custom primaries render `All Apps` foreground in `accent_text`.

Firmware build: run `activate_idf.ps1` for ESP-IDF 6.0.2, then run `idf.py build`.

Hardware inspection covers corner smoothness, glyph centering, press feel, RGB565 coral banding on the `320×240` ST7789 panel, and 25-app page-swipe smoothness.

## Verification Status

Host suites (2026-10-15, `tests/home_ui` 53 cases—expanded to 55 after adding real-font bearing checks—and `tests/app_model` 278 cases) passed Debug and ASan/UBSan with leak detection. Reverting press invalidation, reset invalidation, square radius, gradient fill, `accent_text` foreground, or semantic slot lookup each fails at least one dedicated test.

### 2026-10-15 COM3 Hardware Check

Development-signed release-test package `build/packages/ota/20261015-163959` (SHA-256 `6c0952a0…`) verified matching bootloader, partition table, and immutable Recovery before flashing `otadata` and `ota_0`, booting cleanly to `Phone desktop ready with 13 apps on 2 page(s)` and `Local boot confirmation complete`.

An 11-minute UART run (`build/logs/icon-visual-refresh-20261015-com3.log`, SHA-256 `d4e4518059fbe1ca…`) covered 30 app opens, 15 Home rebuilds, and Blue/Light/Green switches. Panel inspection confirmed accurate slot colors, rounded squares, crisp press feedback, and slight acceptable banding on Media coral. Final health logged `internal_free=23747` and `internal_largest=10240` with zero panics or watchdog trips.

## Icon Glyphs

Batch 1 retained Font Awesome Light 300 (30 px desktop) and Regular 400 (20 px UI), whose thin 2 px Pro strokes looked faint inside filled tiles. Batch 2 replaced both fonts with MIT-licensed Ionicons `8.0.13` outline glyphs.

### Choosing the Set

`tools/icon_preview/` rendered production `HomeApp` in RGB565 LVGL 9.3 on PC across Phosphor, Material Symbols, Carbon, Ionicons, and Font Awesome. The review selected Ionicons outline at native stroke width (`32 / 512` units, `ion:calendar-number-outline` for Calendar). `tools/icon_preview/iconify_font.py` compiles [Iconify](https://icon-sets.iconify.design/) SVG paths into TrueType outlines via Skia stroke expansion and per-element fill rules. It rejects masks, clips, opacity, and gradients.

### Production Fonts and Stage B Trimming

`rodakos_modules/rodakos_fonts/icons.json` defines every semantic icon name, its Iconify source, and its target size subsets. `tools/generate_icon_fonts.py` generates:

- `rodakos_modules/rodakos_fonts/include/rodakos_icons.h`: `ICON_*` UTF-8 macros replacing removed `font_awesome.h` and scattered `LV_SYMBOL_*` media controls.
- `rodakos_modules/rodakos_fonts/src/rodakos_icons_20_4.c`: `PhoneIconFont()` and fallback for `phone_font_12/14/18` (57 unique glyphs across 58 names on current `main`).
- `rodakos_modules/rodakos_fonts/src/rodakos_icons_30_4.c`: `PhoneIconFontLarge()` (19 desktop and media glyphs on current `main`).

Codepoints start at `U+F0000` (Private Use Area-A) with zero overlap against Montserrat, `LV_SYMBOL_*`, or CJK glyphs. Subsetting shrank initial 20 px bitmaps from 25,835 B to 6,095 B and 30 px bitmaps from 56,086 B to 4,415 B. Total `rodakos.bin` size dropped by 75,248 B.

Stage B Kconfig `CONFIG_RODAKOS_UI_CJK_FONT` (`rodakos_modules/rodakos_ui/Kconfig.projbuild`, default `y`) gates `src/font_puhui_16_4.c` in `rodakos_modules/rodakos_fonts/CMakeLists.txt` and `rodakos_modules/rodakos_ui/phone_ui/phone_fonts.cc`. Disabling it on 4 MiB Direct A/B compact screen products saves ~1.2 MiB of flash while keeping Montserrat and `ICON_*` fonts intact.

Nearest-match Ionicons replacements for retired Font Awesome icons:

| Legacy icon | Ionicons glyph | UI behavior |
| --- | --- | --- |
| Wi-Fi slash | `cloud-offline-outline` | Disconnected Wi-Fi shows a crossed-out cloud |
| Battery 3/4 and 1/4 | `battery-full`, `battery-half` | Status bar uses three fill steps while keeping the 15% low-battery color |
| Battery unavailable | `battery-dead-outline` | Missing battery telemetry renders an empty outline in tertiary color |
| Four Wi-Fi signal bars | `cellular-outline` | Single glyph paired with existing green/blue/amber/red signal colors |
| SD card | `save-outline` | Storage rows show a disk icon, while Files uses `folder-outline` |
| AI microchip | `hardware-chip-outline` | System Info memory and runtime rows |
| Robot avatar | `chatbubble-ellipses-outline` | Assistant desktop tile and session avatar |
| Smart Home (legacy power) | `bulb-outline` | Separates Smart Home from Wake-on-LAN's power glyph |

### Centering Fix and Verification (2026-10-16)

- All nine host suites compiling `rodakos_icons.h` (`home_ui`, `assistant_ui`, `camera_ui`, `file_manager_ui`, `music_ui`, `navigation_ui`, `photos_ui`, `recorder_ui`, `app_model`) passed ASan/UBSan with leak detection.
- Initial Ionicons package `20261016-011501` shifted 30 px icons 1–5 px left on `COM3` because `iconify_font.py` wrote `0` for `hmtx` left side bearings (`ofs_x = 0`). Setting bearings to true `xMin` and enforcing `<= 1 px` margin error in `tools/generate_icon_fonts.py` fixed alignment. Linking real fonts in `tests/home_ui`'s `icon_font_test.cc` (55/55 passing) verified package `20261016-043851` (SHA-256 `e48fb825…`).

## Assumptions

- Desktop icons remain vector font glyphs without bitmap assets or Appearance package overrides.
- Keeping an 8-entry palette array preserves custom theme copying with minimal surface area.
- Host `XRGB8888` tests verify geometry, mapping, bearings, and state transitions, while hardware verifies RGB565 panel shading.

## References

- LVGL v9.3.0 sources: `lv_conf_template.h`, `src/misc/lv_grad.h`, `src/draw/lv_draw_rect.h`, `src/draw/sw/lv_draw_sw_fill.c`, `src/draw/sw/lv_draw_sw_grad.c`, `src/core/lv_obj.c` (`update_obj_state`), `src/core/lv_obj_style.c` (`lv_obj_style_state_compare`), `src/indev/lv_indev_scroll.c`, `src/misc/lv_color.c`.
- Dithering removal in LVGL v9: https://github.com/lvgl/lvgl/issues/6013
- Dithering origin in LVGL v8: https://github.com/lvgl/lvgl/pull/2872
