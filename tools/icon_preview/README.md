# 桌面图标预览工具

[English](../../docs/en/tools/icon_preview.md)

本工具在 PC 端使用候选桌面图标字体渲染生产环境的 Home 桌面，便于在替换生产字库 `rodakos_icons_30_4` 之前横向对比多套字形。`tools/icon_preview/iconsets.json` 中名为 `current` 的字形集对应当前生产字体，其余条目为候选方案。选定候选集后，修改 `rodakos_modules/rodakos_fonts/icons.json` 并运行 `tools/generate_icon_fonts.py` 即可更新固件图标字库。

预览程序将真实的 `HomeApp`、主题、布局与生产字体源码直接编译到 LVGL 9.3 内存显示驱动上。`tools/icon_preview/lv_conf.h` 与设备端影响图标像素的关键配置保持一致：RGB565 输出、复杂软件绘制、双渐变色标、混合舍入偏移 `128` 以及大字号文本字体格式。不同候选集之间仅切换 `PhoneIconFontLarge()`。

## 文件说明

- `tools/icon_preview/iconsets.json`：定义候选图标集。每个图标集指定字体来源并为每个内置应用映射一个图标：
  - 锁定版本 npm 包内的字体文件（可变字体同时指定轴实例），图标以十六进制码位表示。
  - [Iconify](https://icon-sets.iconify.design/) 图标集（`"iconify": true`，包名 `@iconify-json/<prefix>`），图标使用 Iconify 网站显示的名称（例如 `information-filled`）。
- `tools/icon_preview/iconify_font.py`：从 Iconify SVG 主体构建 TrueType 字体。脚本转换路径与几何变换、展开描边，并在布尔并集前应用各元素的填充规则（TrueType 仅按非零环绕规则渲染）。遇到遮罩、裁剪、透明度、渐变或虚线时脚本直接拒绝，避免渲染出失真图形。
- `tools/icon_preview/generate_fonts.py`：下载锁定版本的 npm 包、预处理字体、调用 `lv_font_conv` 生成 30px 4bpp LVGL 字体，并将解析后的码位写入 `generated/glyphs.json`。所有产物仅写入 `--work-dir`。
- `tools/icon_preview/icon_preview.cc`：为每套候选集渲染四套主题预设下的 Home 首页、前 8 个图标磁贴的 4 倍放大图、每个应用的 3 倍裁切图、按下态 Music 磁贴的 6 倍放大图以及第 2 页桌面，输出为 PPM 图像。

## 运行步骤

生成字体需要安装带 `fonttools`、`brotli` 与 `skia-pathops` 的 Python 环境，以及提供 `npm` 与 `npx` 的 Node.js。预览可执行文件在 WSL 或 Linux 下编译，无需完整的 ESP-IDF 源码树。

```bash
python tools/icon_preview/generate_fonts.py --work-dir /tmp/icon-preview
cmake -S tools/icon_preview -B ~/.cache/rodakos-icon-preview -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DRODAKOS_ICON_PREVIEW_FONT_DIR=/tmp/icon-preview/generated
cmake --build ~/.cache/rodakos-icon-preview
~/.cache/rodakos-icon-preview/rodakos_icon_preview /tmp/icon-preview/generated/glyphs.json /tmp/icon-preview/out
```

如需试用新的 Iconify 图标集，可在 `packages` 下登记对应的 `@iconify-json/<prefix>` 包，新增 `"source": {"package": "<name>", "iconify": true}` 条目并列出各应用图标名。

## 验证边界

输出图像虽然与面板输入一样按 RGB565 量化，但未模拟 ST7789 伽马曲线、可视角度与 GT911 盖板玻璃光学特性。本工具用于筛选字形集，最终选型仍须在真实硬件屏幕上确认。预览环境未挂载 WiFi 与电池服务，因此顶部状态栏不显示对应图标。
