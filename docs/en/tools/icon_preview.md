# Desktop Icon Preview

[简体中文](../../../tools/icon_preview/README.md)

This tool renders the production Home desktop on a PC with candidate desktop icon fonts. You can compare glyph sets before replacing the production `rodakos_icons_30_4` font. The set named `current` in `tools/icon_preview/iconsets.json` is the production font. The remaining entries are candidates. To adopt a candidate, update `rodakos_modules/rodakos_fonts/icons.json` and run `tools/generate_icon_fonts.py`.

The program compiles the real `HomeApp`, theme, layout, and production font sources against the LVGL 9.3 in-memory display. `tools/icon_preview/lv_conf.h` matches the device options that affect icon pixels: RGB565 output, complex software drawing, two gradient stops, mix rounding offset `128`, and the large text-font format. Only `PhoneIconFontLarge()` changes between candidates.

## Files

- `tools/icon_preview/iconsets.json`: candidate sets. Each set names its source and maps one icon to each built-in app:
  - A font file in a pinned npm package (including the axis instance for variable fonts). Icons use hexadecimal codepoints.
  - An [Iconify](https://icon-sets.iconify.design/) set (`"iconify": true`, package `@iconify-json/<prefix>`). Icons use the Iconify glyph names, such as `information-filled`.
- `tools/icon_preview/iconify_font.py`: builds a TrueType font from Iconify SVG bodies. It converts shapes and transforms, expands strokes, and applies each element's fill rule before the union. TrueType renders only with the nonzero winding rule. The script rejects masks, clips, opacity, gradients, and dashes instead of drawing an altered shape.
- `tools/icon_preview/generate_fonts.py`: downloads pinned packages, prepares each font, converts each set to a 30px 4bpp LVGL font with `lv_font_conv`, and writes `generated/glyphs.json`. It writes only inside `--work-dir`.
- `tools/icon_preview/icon_preview.cc`: renders the Home page in all four theme presets and page 2 in PPM format. Also exports 4x crops of the first eight tiles, 3x crops per app, and a 6x pressed Music tile.

## Run

Font generation requires Python with `fonttools`, `brotli`, and `skia-pathops`, plus Node.js for `npm` and `npx`. The preview executable builds under WSL or Linux without the ESP-IDF source tree.

```bash
python tools/icon_preview/generate_fonts.py --work-dir /tmp/icon-preview
cmake -S tools/icon_preview -B ~/.cache/rodakos-icon-preview -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DRODAKOS_ICON_PREVIEW_FONT_DIR=/tmp/icon-preview/generated
cmake --build ~/.cache/rodakos-icon-preview
~/.cache/rodakos-icon-preview/rodakos_icon_preview /tmp/icon-preview/generated/glyphs.json /tmp/icon-preview/out
```

To test another Iconify set, add its `@iconify-json/<prefix>` package under `packages` in `tools/icon_preview/iconsets.json`. Then add a set entry with `"source": {"package": "<name>", "iconify": true}` and list the icon names.

## Limits

The output uses RGB565 quantization like the panel input. It does not model ST7789 gamma, viewing angles, or the GT911 cover glass. Use this preview to select a glyph set, then confirm the final choice on hardware. The status bar omits WiFi and battery icons because those services do not run in the preview build.
