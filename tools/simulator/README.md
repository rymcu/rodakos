# BigSmart LVGL 模拟器

[English](../../docs/en/tools/simulator.md)

同一套 RodakOS 应用代码同时构建设备固件与主机模拟器。官网将主机目标编译为 WebAssembly，直接在浏览器中运行。Blender 读取模拟器生成的逐帧纹理和灯光记录。修改应用后可以用原来的手势重拍宣传片，保留原有的机位、灯光和装配动画。

## 先运行官网

从仓库根目录执行以下命令。需要 Node.js 24 和 pnpm 12，首次运行需安装站点依赖。

```powershell
pnpm --dir site install --frozen-lockfile
pnpm --dir site dev
```

打开终端显示的地址，进入 `/simulator/` 或首页 `/#bigsmart`。站点带有已编译的 [模拟器](../../site/public/simulator/)和 [V6 装配体](../../site/public/hardware/bigsmart-v6.glb)，预览时无需连接开发板，也无需启动 Blender。WebGL 不可用时可以继续操作二维屏幕。

- **操作**。在屏幕内点击、滑动、长按，拖动外壳旋转模型，滚轮或双指缩放。「放大屏幕」适合小屏设备。首页向左滑动可查看第二页，从上沿下拉进入控制中心。
- **按键**。从左到右分别为电源、BOOT、IO10。电源切换模拟息屏。默认 BOOT 单击返回桌面，IO10 单击进入控制中心、双击打开智能家居、长按锁屏。BOOT 和 IO10 使用当前会话的按键绑定。在 3D 模型或二维视图中，松开按键后 300 毫秒内再按一次即可双击。按满 2 秒即可触发长按，无需松开。
- **内部零件**。「开盖」移除后盖和对应固定螺丝。「爆炸」按原动画各层的偏移量分解。可以直接点暴露的主板、按键板、摄像头、电池、喇叭，也可用下方按钮单独查看。切换机位保留应用状态。
- **录制与重放**。「拍照示例」会执行[一次真实的网页录制](examples/camera-gallery.json)。也可选择时长并开始录制，重放后下载 Blender ZIP 或单独下载 `gestures.json`。开始录制会新建会话，从桌面开始，保留当前主题、灯光和机身姿态。录制的是 LCD、操作和 RGB 灯状态，外部相机路径由 Blender 工程决定。
- **恢复出厂设置**。在「设置」中选择「恢复出厂设置」和「继续」，按住 IO10 键 2 秒。模拟器清除 Wi-Fi 配置和按键绑定，恢复默认主题和灯光。重启后，虚拟 SD 卡仍保留照片、录音条目和其他文件。网页录制和命令行重放都会按原时间轴继续。

## 导出离线网页

运行 `pnpm --dir site pack:simulator`，然后双击 `build/simulator/BigSmart-LVGL.html`。它打包官网同一份 Vue 组件、模型、WASM、图标和示例，支持断网操作及录制。这个文件是打包时的快照，更新模型或程序后需再次运行打包命令。它不会自动连接本机开发服务器。

## 更新 C++ 界面

站点读取 `site/public/simulator/version.json` 定位对应的模块和 WASM。`--check` 核对仓库内界面、适配层、字体、样片、LVGL 依赖锁和静态产物的摘要。它不要求安装嵌入式工具链。

```powershell
.\tools\simulator\build.ps1 -Check
```

编译需要 BigSmart 工程的 `managed_components/lvgl__lvgl`（当前为 9.3.0）。如果缺少该目录，先按主仓库的 [ESP-IDF 6.0.2 构建说明](../../README.md#build)配置 BigSmart，执行 `idf.py reconfigure` 以取得依赖。不要用其他版本的全局 LVGL 替换。

在 Windows 上，从仓库根目录运行。默认使用 WSL Debian，其他发行版可指定 `-Distro`。WSL 内需有 Python 3.10+、CMake 3.20+、Ninja、支持 C++20 的 GCC 或 Clang、Emscripten 和 Node.js。优先使用已激活的 `emcmake`，也支持 `~/emsdk` 或 `~/.cache/rodakos-simulator/compiler` 下的本地工具链。验证环境使用 Emscripten 4.0.21、GCC 14，命令行工具支持 Node 22.14 加 `--experimental-strip-types`，站点使用 Node 24。

```powershell
# 构建主机和网页两个目标，并比较应用状态和显存
.\tools\simulator\build.ps1 -Native
# 日常开发时，和上面的 pnpm dev 分别运行
.\tools\simulator\build.ps1 -Watch
```

在 Linux 或已经进入 WSL 的终端中，激活 Emscripten 后执行等价命令。`--cache` 按仓库根目录为每个工作区分配独立的编译目录。也可以用 `--out` 指定目录。如果目录中已有其他工作区的 CMake 配置，编译脚本会停止并提示更换目录。`--watch` 和 `--check` 都会检查农历数据等 `.inc` 文件。

```bash
python3 tools/simulator/build.py --cache --native
python3 tools/simulator/build.py --cache --watch
python3 tools/simulator/build.py --check
```

编译器只在测试通过后替换站点模块，最后更新版本文件。Nuxt 开发页可见时会检测新构建，重新启动模拟器并尝试打开之前的应用。切换保留主题和灯光，模拟存储、表单和导航历史会重置。录制和重放期间延后切换。已经发布的静态网站需要重新构建、发布才能使用新模块。

## 应用和外设边界

`CMakeLists.txt` 从 `rodakos_modules/rodakos_apps/apps` 编译应用，实现入口为 `RegisterRodakBuiltInApps`。主机和浏览器共用 `PhoneSystem`、`PhoneShell`、导航、控件和字体，LVGL 按 RGB565 输出 320 × 240 像素。`port/` 提供单线程虚拟时钟与外设接口。网页不申请相机、麦克风、串口或本地磁盘权限。

| 应用 | 可验证的行为和限制 |
| --- | --- |
| 桌面、设置、主题 | 滑动、页面导航、换肤、按键绑定、亮度和控制中心。重置、升级、USB 等设备操作不会作用到真实硬件。 |
| 时钟、日历 | 录制从固定的演示时间开始，以虚拟时钟推进。可重复验证时间和日历界面。 |
| 相机、相册、文件 | 摄像头使用 V6 场景渲染的样片。快门将图片写入本次会话的虚拟存储，相册和文件可以读取。 |
| 陀螺仪、系统 | 旋转模型会传给虚拟 IMU。电池、芯片、容量等为模拟值，不能用于实机测量。 |
| 音乐、录音 | 使用虚拟条目、播放时序和录音状态，未接入音频硬件或真实音轨。 |
| 助手、消息 | 可演示对话阶段、灯效和本地消息。未连接语音识别、云端账号或推送服务。 |
| 智能家居、WOL | 板载灯可与机身和首页灯控联动。网络操作使用本地适配器，不向局域网设备发包。 |

增加应用时，在产品的应用目录和注册表中正常实现。为新依赖补齐 `port/` 接口，在 `test.mjs` 中更新期望注册表和操作测试，再运行双目标构建。仅编译主机端需要的服务，不将 ESP-IDF 驱动和永久运行的 RTOS 工作线程链接进浏览器。

## 把网页录制交给 Blender

`blender/attach.py` 默认在同级仓库 `../BigSmart-Open/enclosure/v6_parametric/out/promo` 寻找 V6 宣传片，自动查找 Blender 可执行文件。已在 Blender 5.3.1 上验证。可用 `--promo` 和 `--blender` 覆盖位置。输出目录必须是新目录，源场景保持不变。

```powershell
# 使用 ZIP 内的原始 PNG，即使后续界面已经改动也能还原
python tools/simulator/blender/attach.py "$HOME\Downloads\RodakOS-LCD-150f.zip" --out build/simulator/take-01

# 用当前站点的 WASM 重跑示例，导出独立的 Blender 工程
python tools/simulator/blender/attach.py tools/simulator/examples/camera-gallery.json --out build/simulator/camera

# 仅重新计算 LCD，无需安装 Blender
node tools/simulator/replay.mjs tools/simulator/examples/camera-gallery.json build/simulator/lcd-only

# 使用助手、智能家居和时钟的 24 秒演示，配合竖版拆解镜头
python tools/simulator/blender/attach.py tools/simulator/examples/vertical-24s.json --out build/simulator/vertical
```

打开输出目录中的 `BigSmart-LVGL.blend`，在材质预览或渲染模式下播放。复制工程时同时携带 `lcd/` 和 `gestures.json`。屏幕贴图使用相对路径，灯光保留原宣传片的强度动画。带 `cues` 的录制会为应用切换添加时间线标记，并驱动前壳和 LED 芯片颜色。

如需检查复制后的工程，可用 Blender 后台逐帧验证相对路径、屏幕序号、应用标记和灯光。把下面的 `blender` 替换为本机的 Blender 可执行文件路径。

```powershell
blender -b --factory-startup -noaudio -Y --python-exit-code 1 -P tools/simulator/blender/verify.py -- build/simulator/camera/BigSmart-LVGL.blend
```

| 时长 | 30 fps 帧数 | Blender 模板和时间轴 |
| --- | ---: | --- |
| 5 秒 | 150 | `bigsmart_v6_vertical_24s.blend` 的第 30–179 帧，1080 × 1080 特写 |
| 14 秒 | 420 | `bigsmart_v6_vertical_9x16.blend`，完整竖版 |
| 16 秒 | 480 | `bigsmart_v6_promo.blend`，完整横版 |
| 24 秒 | 720 | `bigsmart_v6_vertical_24s.blend`，完整竖版，含拆解段 |

网页导入 JSON 或 ZIP 时始终使用当前 WASM 重放操作。命令行导入 ZIP 或含 PNG 的目录时默认保留原始帧，加 `--replay` 可改用当前 WASM 重算。支持旧 `BigSmart-LCD/1` 录制。如果录制结束时仍按着屏幕，模拟器会在最后一帧按原坐标补上抬起事件。重放时也会处理缺少抬起事件的旧文件。界面布局改动后，旧坐标可能点到别处，交付前请回看。真实账号、密码等敏感信息不应用于演示，手势文件记录按键和触点。

[24 秒竖版示例](examples/vertical-24s.json)也能在网页中直接导入。前半段演示助手状态和灯控颜色，中间保留侧面、背面和爆炸视角，末段恢复屏幕并显示时钟与桌面。录制本身不包含音频。

`RodakOS-LCD/2` 每一帧保存若干 `[x, y, op]` 事件。`web/player.ts` 是操作编号和取值范围的定义。应用跳转按记录时的注册表映射到稳定的应用 ID。`cues` 是重放产生的 `[从零开始的帧号, 应用 ID, RGB 整数]`。PNG 命名从 `lcd/scr_0001.png` 开始。

## 更新 3D 装配体

在仓库根目录运行以下命令。将 `$blender` 和 `$promo` 按本机路径调整。导出使用后台进程，无需改动当前打开的 Blender 工程。

```powershell
$blender = "C:\Program Files\Blender Foundation\Blender 5.3\blender.exe"
$promo = "..\BigSmart-Open\enclosure\v6_parametric\out\promo"
& $blender -b --factory-startup -noaudio -Y --python-exit-code 1 "$promo\bigsmart_v6_vertical_24s.blend" -P tools/simulator/blender/export_assembly.py
pnpm --dir site pack:assembly
pnpm --dir site test:simulator
```

导出器在第 45 帧读取装配位置、屏幕 UV、材质和应用修改器后的几何，在第 529 帧读取拆解位移。当前模型有 16 组、81 个网格、339,550 个三角形。`site/tests/assembly.test.mjs` 检查摄像头、喇叭、三个开关和九个屏幕采样点。如果存在 `build/simulator/assembly/assembly.json`，还会比对每个网格的包围盒、材质名、三角形数量和拆解偏移。网页使用实时 PBR 灯光，简化了离线渲染的打印层纹与光照。

如需更新虚拟相机素材，使用同一命令加载 `bigsmart_v6_promo.blend` 并将脚本换成 `tools/simulator/blender/render_samples.py`。它会更新 `samples/` 下的三张 JPEG。随后重建模拟器，将源码和 `site/public/simulator/` 下的模块、WASM、版本文件一起更新。
