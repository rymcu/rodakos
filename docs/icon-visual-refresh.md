# 桌面图标视觉焕新

> 语言：**简体中文** | [English](en/icon-visual-refresh.md)

状态：已在源码实现并通过宿主测试，已在 `COM3` 真机核验配色、圆角矩形轮廓、按压反馈与编排页头预览（媒体珊瑚色在 RGB565 下存在轻微色带，经评审确认按现状接受；25 应用测试集的三页滑动流畅度待单独实测，见[验证状态](#验证状态)）。

目标：用统一的语义化图标视觉系统取代早期按 ID 哈希随机配色的圆形色块——采用按应用类别稳定的调色板、46 px 圆角方形底板、柔和垂直双色渐变与内缩变暗按压反馈；桌面图标继续在既有绘制事件（draw event）内直接渲染，不增加任何额外 LVGL 子对象。

## 覆盖范围

- 桌面主网格应用图标、`All Apps` 溢出聚合图标、文件夹瓦片及其 2×2 缩略预览色块。
- `All Apps` 与文件夹展开列表中的行首小图标。
- 桌面编排页顶栏预览图标（`rodakos_modules/rodakos_apps/apps/home/home_app.cc`，由早期 40 px 圆形同步升级为圆角方形）。
- 第一批次保留了 Font Awesome 字形；第二批次将全界面图标统一替换为 MIT 许可的 Ionicons 线性图标集（见[图标字形体系](#图标字形体系)）。
- 不引入 PNG 位图资源、不耦合签名外观包（Appearance）、不增加第三方固件依赖。

## 已核验的 LVGL 9.3 机制事实

项目在 `dependencies.lock` 中锁定 `lvgl/lvgl 9.3.0`，对照上游 `v9.3.0` 源码核实了以下渲染行为：

- **无运行期渐变抖动（Dithering）**：LVGL v8 的 `LV_DITHER_GRADIENT` 与 `dither_mode` 已在 v9 移除（`lvgl/lvgl#6013`），软件渲染器的 RGB565 路径直接截断低位（`& 0xF8` / `& 0xFC`），不做四舍五入。
- **当前配置原生支持带圆角的垂直双色渐变**：`LV_GRAD_DIR_VER` 属基础渐变，无需开启 `LV_USE_DRAW_SW_COMPLEX_GRADIENTS`（仅斜向、径向与锥形渐变需要），只需圆角遮罩依赖的 `LV_DRAW_SW_COMPLEX=1`（`sdkconfig` 与宿主 `lv_conf.h` 均已默认启用）且 `LV_GRADIENT_MAX_STOPS=2` 即足够。
- **绘制描述符内嵌**：`lv_draw_rect_dsc_t::bg_grad` 是内嵌的 `lv_grad_dsc_t` 值成员（含 `stops[]`、`stops_count` 与 `dir`），非外部指针。
- **常规控件样式路径**：列表行与编排页头直接调用 `lv_obj_set_style_bg_grad_color` 加 `lv_obj_set_style_bg_grad_dir(LV_GRAD_DIR_VER)` 即可，无需管理静态 `bg_grad` 描述符生命周期。
- **颜色变暗函数**：`lv_color_darken(c, lvl)` 等价于 `lv_color_mix(black, c, lvl)`，其中 `lvl = 31` 约变暗 12%，`lvl = 26` 约变暗 10%。
- **单次渐变绘制的瞬态分配**：软件渲染器每次填充渐变矩形会调用 `lv_malloc` 申请一行颜色映射表（约 `h * 4` 字节加头部，46 px 图标约 200 字节）并在绘制返回前立即释放。现行 `rodakos_ui` 启用 `CONFIG_LV_USE_CUSTOM_MALLOC=y`（`rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`），优先从 PSRAM 分配（不足时回退内部 RAM），常驻对象数与常驻堆占用保持零增长。
- **无按压样式差异的对象不会自动触发重绘**：桌面瓦片调用了 `lv_obj_remove_style_all` 且未挂载独立 `LV_STATE_PRESSED` 样式，`update_obj_state` 判定 `LV_STYLE_STATE_CMP_SAME` 后会提前返回而不标记脏区，因此必须在事件回调中显式调用 `lv_obj_invalidate`。
- **按下转为翻页滚动时不会发送 `PRESS_LOST`**：手指滑动触发 `tileview` 滚动时，`lv_indev_scroll_handler` 直接剥离对象的 `LV_STATE_PRESSED` 状态而不派发 `PRESS_LOST`，因此绘制回调必须直接读取 `lv_obj_has_state(obj, LV_STATE_PRESSED)`，绝不能在自定义 `TilePayload` 中单独维护布尔按压位。
- **输入设备重置同样静默清除按压态**：`rodakos_modules/rodakos_ui/phone_os/input_router.cc`、`rodakos_modules/rodakos_ui/phone_os/phone_shell.cc` 与 `rodakos_modules/rodakos_ui/phone_ui/phone_ui.cc` 调用 `lv_indev_reset` 时，基类处理函数清除 `LV_STATE_PRESSED` 但不触发重绘，因此瓦片还须在 `LV_EVENT_INDEV_RESET` 上显式触发 `lv_obj_invalidate`。
- **宿主帧缓冲为 `XRGB8888`**（见 `tests/home_ui/framebuffer_test_helpers.h` 静态断言），因此宿主测试用于锁定几何、对比度与事件状态，RGB565 色带以真机屏幕观察为准。

## 视觉设计

- 尺寸与圆角：桌面瓦片 `46×46`（圆角 `14`）；编排页头图标 `40×40`（圆角 `12`）；列表行图标 `28×28`（圆角 `8`）。
- 底板填充：垂直双色渐变，顶色取调色板槽位原色，底色取 `lv_color_darken(top, 31)`。
- 图标字形：纯白居中渲染；桌面瓦片使用 30 px `PhoneIconFontLarge()`，列表行与编排页头使用 20 px `PhoneIconFont()`。
- 文件夹微缩预览块（桌面 16 px、编排页头 12 px）：保持纯色平涂（16 行像素内的微弱渐变只会产生 RGB565 量化噪点）。
- 文件夹外框：圆角 `14`、平涂主题 `bg_tertiary`，内部 2×2 预览格圆角分别为 `5`（桌面）与 `3`（编排页头）。
- `All Apps` 溢出瓦片：圆角 `14`、主题主色渐变，字形与数字采用主题 `accent_text`（避免浅色自定义主色下纯白文字对比度不足）。

### 语义调色板槽位

8 槽语义常量定义在 `rodakos_modules/rodakos_ui/phone_ui/rodakos_theme.h`（如 `RODAKOS_ICON_SLOT_SYSTEM`），保持固定 8 元素数组结构以便 `rodakos_theme_set_custom` 与 `rodakos_theme_apply_preset_primary` 原样拷贝：

| 槽位 | 语义角色 | `dark` | `light` | `blue` | `green` |
| --- | --- | --- | --- | --- | --- |
| 0 | 系统（石板蓝灰） | `5A6E8C` | `52637E` | `667A98` | `62759A` |
| 1 | 媒体（珊瑚橙红） | `D0644E` | `C4553E` | `D46A52` | `D2674F` |
| 2 | 工具（明快蓝） | `3D7DD3` | `2F6CC2` | `4A8BE6` | `4082D8` |
| 3 | 游戏（翠绿） | `3A9A5F` | `2E8550` | `3E9E63` | `2F9C86` |
| 4 | 中性（暖灰） | `7A7068` | `6E645C` | `857A71` | `847970` |
| 5 | 暖色（琥珀金） | `B87A22` | `A86C17` | `BC7E26` | `BA7C24` |
| 6 | 冷色（青绿） | `23919F` | `1C7F8C` | `2496A0` | `2A8FB0` |
| 7 | 提醒（玫红） | `C23A6E` | `B2305F` | `C8406F` | `C63E6E` |

`green` 预设特意将游戏槽偏向青绿、冷色槽偏向青蓝以拉开与深绿背景的层次。离线按 LVGL 混色公式叠加 RGB565 截断验算表明：四套预设下白色字形与顶色对比度均 `>= 3.35:1`，最暗底色与 `bg_primary` 对比度在深色预设下 `>= 2.49:1`、浅色预设下 `>= 4.35:1`，同一预设内任意两槽的 RGB 欧氏距离 `>= 44`。

### 内置应用配色映射

`PhoneAppDescriptor`（`rodakos_modules/rodakos_ui/phone_os/phone_app.h`）在 `category` 旁定义 `PhoneAppIconTint`（`kDefault / kNeutral / kWarm / kCool / kAlert`），`kDefault` 自动映射至所属类别槽位，其余显式色调用于打散工具与媒体大类，使完整 BigSmart 的 15 个可见应用在桌面上色彩均衡分布（Stage A 裁剪规则见 `rodakos_modules/rodakos_apps/apps/app_features.h`）：

| 配色槽位 | 关联内置应用 ID |
| --- | --- |
| 系统石板蓝灰（System） | `settings`、`system` |
| 媒体珊瑚橙红（Media） | `music`、`camera`、`recorder` |
| 工具明快蓝（Tools） | `calendar`、`gyro` |
| 冷色青绿（Cool） | `assistant`、`smart` |
| 暖色琥珀金（Warm） | `clock`、`photos`、`themes` |
| 提醒玫红（Alert） | `wol`、`messages` |
| 中性暖灰（Neutral） | `files`、25 应用硬件测试填充项、未注册残留预览回退 |
| 游戏翠绿（Games） | 当前无内置应用占用 |

### 按压视觉反馈

当瓦片处于 `LV_STATE_PRESSED` 时，底板居中内缩 1 px 绘制为 `44×44`，顶底两色同时叠加 `lv_color_darken(..., 26)`；下方应用名称标签保持静止不动，不启动任何定时器、动画或 `transform_scale`（避免连带缩放文字）。

## 实现要点

- `rodakos_modules/rodakos_apps/apps/home/home_app.cc` 中的单一内部辅助函数将 `PhoneAppDescriptor*`（或空指针）解析为语义槽位并返回 `{top, bottom}` 颜色对（可选叠加按压变暗）：桌面绘制事件直接填充 `lv_draw_rect_dsc_t::bg_grad`；列表行、编排页头与 `All Apps` 使用局部渐变样式；文件夹 2×2 预览仅取 `top` 平涂。
- 彻底删除旧的 `IconColorIndex` 哈希函数，文件夹预览通过 `registry().FindById` 走同一套类别加色调映射。
- `AppButtonEvent` 在 `LV_EVENT_PRESSED`、`LV_EVENT_RELEASED`、`LV_EVENT_PRESS_LOST` 与 `LV_EVENT_INDEV_RESET` 四个事件上均调用 `lv_obj_invalidate(target)`，绘制阶段直接查询 `lv_obj_has_state(obj, LV_STATE_PRESSED)`。
- 保留 `rodakos_theme_icon_color(int)` 访问接口，仅将下标升级为语义槽位。

## 测试方案

宿主 `tests/home_ui` 套件覆盖：

- **渐变与圆角**：瓦片顶下 4 px 像素亮于底上 4 px 像素且底行匹配 `lv_color_darken(top, 31)`；四角像素等于页面背景色且圆角第 4 行宽度 `>= 36 px`（排除纯圆）。
- **映射一致性**：`settings` 与 `system` 同色、`music` 与 `camera` 同色、`assistant`（`kCool`）异于 `calendar`（默认工具蓝）；两个同类别无特殊色调但 ID 不同的应用颜色严格相等（证明哈希随机已移除）。
- **按压与状态清理**：按下缩至 44 px 且变暗，释放、转入双向翻页滑动以及按下中途触发 `lv_indev_reset` 后均精确恢复 46 px 原色。
- **调色板与溢出瓦片**：四套预设全槽位满足最低对比度与两两色差阈值；浅色自定义主色下 `All Apps` 前景严格采用 `accent_text`。

构建命令：先激活 ESP-IDF 6.0.2 环境（`activate_idf.ps1`），再执行 `idf.py build`。

真机核验重点：四套预设在 `320×240` ST7789 面板上的圆角、字形居中、按压反馈、珊瑚色 RGB565 色带观感以及 25 应用多页滑动帧率。

## 验证状态

宿主验证（2026-10-15，`tests/home_ui`）：首批 53 项（43 项基线 + 10 项图标测试，次日补齐真字库居中校验后达 55 项）与 `tests/app_model` 278 项在 Debug 及 ASan/UBSan（含泄漏检测）下全部零失败通过；人为回退“漏加按压重绘、漏加重置重绘、改回圆形、改回纯色平涂、写死白色 `All Apps` 前景、改回 ID 哈希槽位”六类缺陷均能稳定触发对应单测红例。

### 2026-10-15 COM3 真机核验

开发签名测试包 `build/packages/ota/20261015-163959`（主镜像 SHA-256 `6c0952a0…`）在只读核对引导程序、分区表与不可变 Recovery 一致后，仅增量刷写 `otadata` 与 `ota_0`，顺利打印 `Phone desktop ready with 13 apps on 2 page(s)` 与本地启动确认。

面板目视与 11 分钟连续串口记录（`build/logs/icon-visual-refresh-20261015-com3.log`，SHA-256 `d4e4518059fbe1ca…`，覆盖 30 次打开应用、15 次桌面重建及蓝/浅/绿三套主题切换）：槽位配色、圆角方形轮廓、按压反馈与编排页头均符合设计；媒体珊瑚色色带轻微且无需回退纯色加高光方案；全程零 Panic、零看门狗超时，末尾 `Main health` 记录 `internal_free=23747`、`internal_largest=10240`。

## 图标字形体系

首批次沿用了 Font Awesome Light 300（30 px 桌面字库）与 Regular 400（20 px 界面字库）：Light 300 属商业授权字重，且 2 px 极细笔画在实机色块内偏弱。第二批次将两套字库整体替换为 MIT 许可的 Ionicons `8.0.13` 线性图标集。

### 字形选型与预览工具

`tools/icon_preview/` 在 PC 上直接运行真实 LVGL 9.3（RGB565、`HomeApp` 与生产主题），横向渲染对比了 Phosphor、Material Symbols Rounded、Carbon、Ionicons 填充/线性与 Font Awesome Light，最终选定保持原始笔宽（`32 / 512` 单位）的 Ionicons 线性集（日历采用 `ion:calendar-number-outline`）。`tools/icon_preview/iconify_font.py` 将 [Iconify](https://icon-sets.iconify.design/) SVG 路径转换为 TrueType 轮廓：借助 Skia 展开描边并在合并前应用各图元填充规则（拒绝遮罩、裁剪、半透明与渐变）。

### 生产字库生成与 Stage B 裁剪

`rodakos_modules/rodakos_fonts/icons.json` 作为图标语义映射的唯一权威配置，记录每个语义名对应的 Iconify 标识及所属字号子集；运行 `tools/generate_icon_fonts.py` 自动生成三份产物：

- `rodakos_modules/rodakos_fonts/include/rodakos_icons.h`：导出 `ICON_*` UTF-8 宏（全面取代已移除的 `font_awesome.h` 与散落的音乐/录音机 `LV_SYMBOL_*`）。
- `rodakos_modules/rodakos_fonts/src/rodakos_icons_20_4.c`：供 `PhoneIconFont()` 使用，并挂载为 `phone_font_12/14/18` 的回退字库（当前 `main` 包含 58 个语义名对应的 57 个唯一字形）。
- `rodakos_modules/rodakos_fonts/src/rodakos_icons_30_4.c`：供 `PhoneIconFontLarge()` 使用（当前 `main` 包含 19 个桌面与媒体大图标字形）。

码位统一分配在 `U+F0000`（补充私人使用区 A），绝不与 Montserrat、内置 `LV_SYMBOL_*` 或中文字库冲突。按需裁剪后，20 px 与 30 px 图标位图体积在初始切换时即分别从 25,835 B 降至 6,095 B、从 56,086 B 降至 4,415 B（整机 `rodakos.bin` 缩减 75,248 B）。

此外，Stage B Kconfig 选项 `CONFIG_RODAKOS_UI_CJK_FONT`（`rodakos_modules/rodakos_ui/Kconfig.projbuild`，默认 `y`）在 `rodakos_modules/rodakos_fonts/CMakeLists.txt` 与 `rodakos_modules/rodakos_ui/phone_ui/phone_fonts.cc` 中门控中文字库 `src/font_puhui_16_4.c`：在 4 MiB Flash 的 Direct A/B 紧凑带屏产品上关闭该项可节省约 1.2 MiB Flash，同时完整保留 Montserrat 与 `ICON_*` 图标字库。

部分旧图标在 Ionicons 中无同名项，统一采用以下语义图标：

| 旧图标语义 | Ionicons 新图标 | 界面表现 |
| --- | --- | --- |
| Wi-Fi 断开斜杠 | `cloud-offline-outline` | 断网显示带斜杠离线云朵 |
| 电池 3/4、1/4 | `battery-full`、`battery-half` | 状态栏收敛为三档填充，15% 低电变色阈值不变 |
| 电池不可用斜杠 | `battery-dead-outline` | 无电池信息时以次级色显示空电池框 |
| 四档 Wi-Fi 信号格 | `cellular-outline` | 统一字形，继续以绿/蓝/琥珀/红四色区分信号强度 |
| SD 存储卡 | `save-outline` | 存储行显示磁盘图标，文件管理器桌面图标采用 `folder-outline` |
| AI 芯片 | `hardware-chip-outline` | 系统信息页的内存与运行态行 |
| 机器人头像 | `chatbubble-ellipses-outline` | 语音助手桌面瓦片与会话头像 |
| 智能家居（旧电源键） | `bulb-outline` | 智能家居改为灯泡图标，与网络唤醒（电源图标）彻底区分 |

### 字形居中修正与验证（2026-10-16）

- 全部引用图标头的宿主套件（`home_ui`、`assistant_ui`、`camera_ui`、`file_manager_ui`、`music_ui`、`navigation_ui`、`photos_ui`、`recorder_ui`、`app_model`）在 ASan/UBSan + 泄漏检测下零报错通过。
- 首个 Ionicons 真机包（`20261016-011501`）在 `COM3` 上曾出现图标整体偏左 1–5 px：原因是 `iconify_font.py` 将 `hmtx` 左侧轴承（left side bearing）固定写为 `0`，导致 FreeType 将轮廓左边缘对齐到原点、`lv_font_conv` 输出 `ofs_x = 0`。修复后将左侧轴承设为各字形真实 `xMin`，并在 `tools/generate_icon_fonts.py` 中强制校验每个字形的 `ofs_x` 与设计左留白误差不超过 `1 px`；`tests/home_ui` 同步新增链接真实字库的 `icon_font_test.cc`（总计 55 项全绿），修复包 `20261016-043851`（SHA-256 `e48fb825…`）在真机上完全居中。

## 设计假设

- 桌面图标不使用位图资源，也不随签名外观包动态替换图标形状。
- 维持 8 槽调色板定长数组，使自定义主题拷贝保持最小改动面。
- 宿主帧缓冲测试锁定几何、配色映射、字形留白与输入状态机，RGB565 面板色带观感以真机屏幕为准。

## 参考资料

- LVGL v9.3.0 源码：`lv_conf_template.h`、`src/misc/lv_grad.h`、`src/draw/lv_draw_rect.h`、`src/draw/sw/lv_draw_sw_fill.c`、`src/draw/sw/lv_draw_sw_grad.c`、`src/core/lv_obj.c`（`update_obj_state`）、`src/core/lv_obj_style.c`（`lv_obj_style_state_compare`）、`src/indev/lv_indev_scroll.c`、`src/misc/lv_color.c`。
- LVGL v9 移除渐变抖动记录：https://github.com/lvgl/lvgl/issues/6013
- LVGL v8 渐变抖动引入记录：https://github.com/lvgl/lvgl/pull/2872
