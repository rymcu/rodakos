# 依赖维护

> [English](en/dependency-maintenance.md)

各归属组件清单（`components/*/idf_component.yml` 与 `rodakos_modules/*/idf_component.yml`）声明直接依赖固定版本，`dependencies.lock` 记录完整解析依赖图。`tools/check_dependency_pins.py` 强制校验 21 项单归属托管依赖版本，拒绝重复声明、空版本或任何用本地 `path`/`override_path`/`git` 顶替 26 个受管 Registry 包的写法。该脚本同时核对板级层 `components/rodakos_hal_boards/idf_component.yml` 锁定的 `espressif/esp_lcd_touch_gt911`（`1.2.0~3`），在剔除 `idf` 与 3 项由 Board Manager 独占声明的条目（`esp_io_expander_pca9557`、`espressif/esp_io_expander` 与 `espressif/esp_lcd_touch`）后与 `dependencies.lock` 比对一致，并强制核验 7 项受检源码补丁依赖的精确版本：`espressif/mqtt`（`1.0.0`）、`espressif/cjson`（`1.7.19~2`）、`lvgl/lvgl`（`9.3.0`）、`espressif/esp_new_jpeg`（`0.6.1`）、`espressif/esp_codec_dev`（`1.5.7`）、`espressif/esp_websocket_client`（`1.8.0`）与 `espressif/esp_video`（`2.3.0`）。

2026-10-09 的板级组件迁移将 BigSmart 及其 PCA9557 驱动移入 `components/rodakos_hal_boards/boards/rymcu/rymcu_bigsmart/`。依赖解析仅变更该本地驱动路径与跨平台顶层 `manifest_hash`，其余组件版本与包哈希全部保持不变；Camera 补丁同步更新了已审核依赖图摘要并维持全图漂移拒绝策略。迁移保留原有板级源码与许可证，冷启动生成仍经 `sdkconfig.defaults` 保持 `CONFIG_LV_USE_IMGFONT=y`。

迁移核验通过了[板级生成回归](../tests/board_generation/README.md)（当时 4 项）、Board Manager 生成器测试（55 项）与 Camera 补丁测试（11 项）。两遍冷生成保持生成的 C 表与最终 `sdkconfig` 不变，仅生成的默认配置源路径注释更新。`build/hal-boards-rename/` 下的 ESP-IDF 6.0.2 隔离构建产出 7,157,216 字节主镜像（SHA-256 `866e97e38a42b4c1027057a3c06c3d0088ab45dca01680e974af6f2416204d4c`），分区表、单一 BigSmart 初始化源与三项强工厂符号未变，JPEG 与 Camera 链接审计均通过。该记录仅属本地构建证据，非签名 OTA 包或实机验收。未经专门评审，请保持 ESP-IDF 6.0.2 与既有 SDK 版本不变；`managed_components/` 归组件管理器所有，切勿在其中直接手工改码。

## 按需启用模块、锁隔离与跟踪副本 cJSON

- **按需启用特性模块（`rodakos_modules/*`）**：`esp_peer`、`quirc`、`rodakos_fonts`、`rodak_appearance`、`rodakos_iot_kit`、`rodakos_storage`、`rodakos_usb_msc`、`rodakos_jpeg_alloc`、`rodakos_ui`、`rodakos_audio`、`rodakos_voice`、`rodakos_camera`、`rodakos_rtc`、`rodakos_apps`、`rodakos_miniapp` 与 `rodakos_release_diag` 集中存放在 `rodakos_modules/` 下。根 `CMakeLists.txt` 仅在 Stage A `features` 启用对应特性时，于 `project()` 之前将其加入 `EXTRA_COMPONENT_DIRS`。
- **`DEPENDENCIES_LOCK` 锁隔离**：4 MiB 无屏板型与声明式产品隔离构建传入 `-DRODAKOS_DEPENDENCIES_LOCK=build/<target>/dependencies.lock`。根 `CMakeLists.txt` 将该值映射至 `DEPENDENCIES_LOCK`，并经 `LOCK_FILE` 转发给 `rodak_apply_cjson_patch`，使裁剪构建在各自目录内独立解析依赖，绝不改动受跟踪的根目录 `dependencies.lock`。
- **受跟踪的 cJSON 副本（`third_party/cjson/`）**：`third_party/cjson/cJSON.c`、`third_party/cjson/cJSON.h` 与 `third_party/cjson/LICENSE` 镜像打补丁后的 `espressif/cjson` `1.7.19~2`，供主机 `app_model` 测试与 `rodakos_modules/rodak_appearance/rodak_appearance_json.c` 直接编译。固件配置阶段与 `tests/cjson_patch` 均传入 `--vendored` 逐字节校验 `third_party/cjson/cJSON.c` 与生成补丁完全一致。
- **内置 CC0 MP3 解码器（`rodakos_modules/rodakos_audio/third_party/minimp3/`）**：以单头文件公有领域（CC0-1.0）`minimp3` 替代外部 `chmorgan/esp-libhelix-mp3`，消除 RPSL/RCSL 许可证风险。仅在启用 Stage A `audio` 且 `CONFIG_RODAKOS_AUDIO_MUSIC_PLAYER=y` 时编译，并附 8 kHz 混合块越界修复、外部 PSRAM 暂存区接口与单精度浮点裁剪字面量。
- **内置 WAMR 纯解释器子集（`rodakos_modules/rodakos_miniapp/third_party/wamr/`）**：内置精简版 WAMR `2.4.6`（Apache-2.0 WITH LLVM-exception），保留上游 `LICENSE` 与 `NOTICE`，仅在勾选 Stage A `miniapp` 时编译，不改动 `dependencies.lock`。本仓修改包括批量内存指令（`memory.init`/`memory.copy`/`memory.fill`）分片计量与原子终止接口 `wasm_runtime_terminate_exec_env()`。

## ESP-IDF 6.0.2 构建门禁与 4 MiB CA 包

三块 4 MiB DevKit 与 `esp32_oled_button_node`、`env_display_node`、`esp32s3_devkitc_psram_node`
共用 [ConfigureServerTrustHttp](../components/rodakos_cloud/phone_os/server_trust_transport.cc)。
未设置私有 `server_trust` 且未覆盖连接地址时，公网 HTTPS 使用 `esp_crt_bundle_attach`。
保留完整 CA 包。ESP-IDF 低于 6.0.3 时，根 CMake 禁止打开交叉签名验证。

`env_display_node` 在 ESP-IDF 6.0.2 下构建得到 1,718,800 字节主镜像，单个 1,900,544 字节槽位剩余
181,744 字节。链接图中 `_binary_x509_crt_bundle_start` 到 `_binary_x509_crt_bundle_end`
相差 67,532 字节，与 `build/env_display_node/esp-idf/mbedtls/x509_crt_bundle` 文件大小一致。
该数字只计证书数据，未测量关闭验证后的镜像差值。其他目标共享验证策略，镜像大小需分别测量。

当 `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` 大于零时，ESP-IDF 已在 FreeRTOS 启动阶段预留内部
DMA 池。链接检查会拒绝对 `esp_psram_extram_reserve_dma_pool` 的额外调用方。
启用 LVGL TJpgDec 时，门禁还会检查产品目录、编译器依赖和链接图，避免间接引用 ROM 头文件。

## esp_lvgl_port 2.8.0~1 部分 DMA 分配边界

`rodakos_modules/rodakos_ui/idf_component.yml` 将 `espressif/esp_lvgl_port` 锁定在 `2.8.0~1`。在该版本中，若第二块显示 DMA 缓冲区申请失败，第一块已申请缓冲区可能保持未释放，其大小取决于显示配置（例如 `env_display_node` 在 240 x 12 RGB565 双缓冲共 11,520 B 配置下，单块 5,760 B 缓冲区可能驻留）。Architecture V2.1 已如实记录该上游 SDK 边界且不打补丁；实机观测仍保留在[路线图](roadmap.md)待办项中。

## 局域网发现依赖

`components/rodakos_core/idf_component.yml` 将 `espressif/mdns` 锁定在 `1.14.0`（Registry 组件哈希 `b5b30022c46302eab89c1d2e3b6fb5918a627563a7462f0ee284b22b9a934967`），其唯一上游依赖为既有 ESP-IDF 基线（`>=5.0`，解析为 `6.0.2`）。该受审锁文件变更仅新增此组件并更新 `manifest_hash`，未升级任何其他组件。DNS-SD 响应仅提供有界路由提示，设备发起连接前仍以已安装的 TLS 证书指纹鉴权为准，详见[可信服务端发现](trusted-server-discovery.md)。

<a id="lvgl-lodepng-decode-overlay"></a>
## LVGL LodePNG 解码补丁

RodakOS 在 `rodakos_modules/rodakos_ui/idf_component.yml` 中将 `lvgl/lvgl` 锁定在 `9.3.0`。上游内置的 LodePNG 集成在执行 PNG 逆滤波前按最终 ARGB8888 行宽申请缓冲区；然而 16 位 RGB 或 RGBA 源图在逆滤波阶段每像素需要 6 或 8 字节，导致上游缓冲区不足。项目受检补丁取原始行跨度与最终行跨度的较大值申请内存，拒绝超出 LVGL 16 位图像字段上限的尺寸或跨度，并保持紧凑 ARGB8888 输出。遇到非隔行 RGBA8 输入且原始输出布局匹配时，补丁直接在解压缓冲区内原地完成逆滤波与紧凑化，并将该内存块移交为 LVGL 绘制缓冲区；普通与 Adam7 隔行 PNG 均保持兼容。

预测解压预留容量同时计入该锁定版本 Huffman 循环所需的 260 字节尾部余量（上游循环在读到结束符号后仍会检查该余量）。缺少该余量时，合法的 471 x 423 RGBA8 主机夹具在接近解压完成时会从 797,355 字节扩容至 1,196,213 字节。补丁一次性预留 797,615 字节，检查两次加法溢出，预留失败时立即返回错误码 `83`，不改变像素格式也不缩窄受支持 PNG 变体。

该解码器缺陷独立于历史 013 包的 `A3.PNG` 故障：013 包的 Retry 中止源于 `DisplayService` JPEG 路径抛出 `std::bad_alloc`；014 包复测确认 `A3.PNG` 为 69,200 字节、471 x 423、8 位颜色类型 6（RGBA）图像，首次打开与两次重试均返回 LodePNG 错误码 `83` 且设备继续正常运行；015 包启用 RGBA8 原地路径后成功显示 `A3.PNG`，但驻留大图令旧版显示流峰值无法连续编码；016 包在保留该解码路径的同时收敛了独立的显示流内存峰值。

`patches/lvgl/9.3.0/provenance.json` 记录了 11 个上游审核文件的 LF 归一化 SHA-256：

- `managed_components/lvgl__lvgl/CMakeLists.txt` 与 `managed_components/lvgl__lvgl/env_support/cmake/esp.cmake`
- `managed_components/lvgl__lvgl/src/draw/lv_draw_buf.c`、`managed_components/lvgl__lvgl/src/draw/lv_draw_buf.h` 与 `managed_components/lvgl__lvgl/src/draw/lv_image_dsc.h`
- `managed_components/lvgl__lvgl/src/libs/lodepng/lodepng.c`、`managed_components/lvgl__lvgl/src/libs/lodepng/lodepng.h` 与 `managed_components/lvgl__lvgl/src/libs/lodepng/lv_lodepng.c`
- `managed_components/lvgl__lvgl/src/lv_api_map_v9_0.h`、`managed_components/lvgl__lvgl/idf_component.yml` 与 `managed_components/lvgl__lvgl/LICENCE.txt`

`tools/prepare_lodepng_patch.py` 逐一核对上述文件集合、全部摘要、`rodakos_modules/rodakos_ui/idf_component.yml` 中的 `9.3.0` 版本、锁文件版本、Registry 来源、组件哈希及 `.component_hash`，并定位精确的分配、尺寸校验与 260 字节解压余量边界后再写出 `<build>/rodak_patches/lvgl/lodepng.c`。`cmake/lodepng_patch.cmake` 仅在解析后的 LVGL 目标上替换这一份源文件，保持 `managed_components/` 与其余 LVGL 源文件、头文件及编译选项不变；任何版本、摘要或目标结构漂移都会直接终止配置。

专项主机测试在 Debug 与 ASan/UBSan（含泄漏检查）下全部通过，覆盖 `tests/lodepng_decode` 的 11 种合法 PNG 变体与 2 项几何尺寸拒绝、24 项相册/图库用例、43 项主屏幕/LVGL 用例及 24 项 `DisplayService` 用例。471 x 423 合成夹具在 1,081,344 字节上限下验证了 IDAT 聚合、解压预留与缓冲区描述符三处拒绝点：每处均返回 `83`、释放全部已跟踪分配，并在下一次解码时精确恢复像素；回退旧预留逻辑的负对照则会申请 1,196,213 字节并在同一上限处失败。新路径最大单次申请降至 797,615 字节（9,673 字节合成夹具的解码账本峰值为 818,804 字节，不含调用方输入与其他服务，不得直接折算为真实 69,200 字节 `A3.PNG` 的整机峰值）。

`DisplayService` 不再额外申请 153,600 字节的 `DisplayFrame` 副本，而是只申请一块 230,400 字节缓冲区：持锁期间将 RGB565 快照拷入前 153,600 字节，释锁后自后向前原地展开为 RGB888；JPEG 输出暂存区固定为 100 KiB 上限，超限帧安全丢弃以便后续帧恢复，使应用侧峰值从约 614,400 字节降至 332,800 字节（底层编码器另占用约 46,080 字节 PSRAM）。016 包冷启动实机测试中，5 次 `A3.PNG` 解码耗时 186、180、202、191 与 184 ms，显示流累计编码 34/34 帧零失败、零重启；图片常驻期间空闲 PSRAM 约 532 KiB，最大连续块通常为 360–426 KiB（替换前曾有单次样本低至 229,376 字节，低于 230,400 字节 RGB888 需求）。该有界实测不关闭任意内存压力、相机/语音/MQTT 并发或长时浸泡门禁。

如需主动升级 LVGL 版本：

1. 修改 `rodakos_modules/rodakos_ui/idf_component.yml`，重新解析 `dependencies.lock`，确认组件管理器选中经评审的 Registry 包。
2. 重新审查新版解码器分配与转换逻辑以及全部 11 份溯源文件，同步更新包哈希、上游提交与归一化源码哈希，严禁沿用旧哈希。
3. 定位新版唯一源码变换边界后再迁移或移除补丁，生成文件必须保持在 `managed_components/` 之外且仅替换单一目标源文件。
4. 在 Debug 与 ASan/UBSan 下运行 `tests/lodepng_decode`、`tests/photos_ui`、`tests/home_ui` 与 `tests/display_service`，再跑全量主机检查与 ESP-IDF 6.0.2 固件构建，记录镜像体积与哈希，并在具名固件包上复测首次打开、重试显示与屏幕 JPEG 采集共存。

仅当经评审的上游 LVGL 版本原生保留同等原始行宽安全与几何尺寸拒绝语义时，方可移除该补丁，并保留主机回归测试。

## 编解码器音量与 I2S 故障补丁

RodakOS 在 `rodakos_modules/rodakos_audio/idf_component.yml` 中将 `espressif/esp_codec_dev` 锁定在 `1.5.7`。上游 `esp_codec_dev_set_out_vol` 会丢弃硬件与软件 `set_vol` 的返回值，并在调用底层驱动前提前提交缓存音量。项目在 `patches/esp_codec_dev/1.5.7/` 下维护保留 Apache-2.0 署名的受检替换片段：保持软件音量优先级、无硬件编解码器时的自动软件增益、音量曲线与就绪检查不变，原样返回底层驱动错误码（含负值），且仅在返回 `ESP_CODEC_DEV_OK` 时提交缓存音量；选中的软件处理器失败时不会回退到硬件，未支持路径保留原缓存。

同一补丁还传递 `esp_codec_dev_open` 中的数据格式、数据使能、编解码器格式、编解码器使能与软件音量打开错误：仅在全部步骤成功后置位打开标志，失败时回滚本次尝试已使能的资源并保留首个错误码。`20261007-004058` 实机运行曾暴露出一条 I2S 故障路径：配对 TX 标准槽位重配置因 DMA 内存不足失败后，上游 `set_fs` 仍继续使能 TX；而 ESP-IDF 6.0.2 已释放其 DMA 描述符却保留了请求缓冲区大小，导致同格式重试可能跳过分配并启用空 DMA 链。补丁核验配对重配置结果并在双工初始化中保留首错；一旦底层驱动格式配置失败，即原子锁存整个硬件 I2S 端口并关闭已知通道，后续所有格式变更、使能、读写请求一律拒绝，直至**系统重启**（仅关闭或重建编解码器接口不会清除该锁存）。端口边界使用 ESP-IDF 6.0.2 HAL `I2S_LL_GET(INST_NUM)`，主机替身不得恢复已废弃的 `SOC_I2S_NUM` 宏。

当 Stage A 包含 `audio` 时，`cmake/codec_volume_patch.cmake` 在根 `project()` 解析依赖后调用 `tools/prepare_codec_volume_patch.py`，先核对以下全部条件再写出文件：

- `rodakos_modules/rodakos_audio/idf_component.yml` 中的 `1.5.7` 锁定版本，以及锁文件版本、Registry 来源与组件哈希。
- 解析目录内的 `.component_hash` 与组件清单（含上游仓库提交）。
- 原始 `esp_codec_dev.c`、`platform/audio_codec_data_i2s.c` 与 `device/es7210/es7210.c` 三份完整源码的 LF 归一化 SHA-256（对照 `patches/esp_codec_dev/1.5.7/provenance.json`）。

生成文件输出至 `<build>/rodak_patches/esp_codec_dev/esp_codec_dev.c`、`platform/audio_codec_data_i2s.c` 与 `device/es7210/es7210.c`，CMake 精确替换编解码器目标上的这三项源文件。同时，`esp_codec_dev_set_in_gain` 与 `esp_codec_dev_set_in_channel_gain` 保留小数 dB 精度并向上传递驱动错误，`es7210_update_reg_bit` 与 ES7210 格式读改写路径在寄存器读取失败时立即中止，避免写入清零控制位。重复运行保持输出内容与时间戳幂等，任何未评审漂移都会令配置直接失败。

<a id="mqtt-custom-event-queue-overlay"></a>
## MQTT 自定义事件队列补丁

`components/rodakos_cloud/idf_component.yml` 锁定的 `espressif/mqtt` `1.0.0` 将原生生命周期事件与自定义事件共用同一个默认单槽事件队列：排队中的自定义事件可能占满断开通知所需的槽位，而其同步派发分支又忽略投递失败，导致应用层连接状态停留在陈旧在线态；单纯调大队列容量并不能为生命周期事件建立保留额度。

`cmake/mqtt_event_patch.cmake` 与 `tools/prepare_mqtt_event_patch.py` 从 `patches/esp_mqtt/1.0.0/` 生成受检构建副本，不改动 `managed_components/`。补丁为自定义事件建立独立的有界队列：SDK 事件循环在 API 锁内每次取出一条自定义事件，经原本专供原生事件的队列立即派发，使自定义生产者无法抢占原生生命周期槽位。生成器先核验源文件与私有头摘要及组件溯源，再由 CMake 替换生成的实现文件与私有头。

RodakOS 在命令结果与设备效果回执之间复用单条待处理唤醒通知；结果负载保留各自的队列上限与连接代次校验，旧唤醒通知无权发布过期结果。命令 ACK 直接走 QoS 0 发布，效果回执保留原有发件箱与服务端关联规则。

独立主机套件 `tests/mqtt_event_patch` 从生成副本中提取原生/自定义派发与事件泵函数编译测试：7 个场景覆盖上游故障对照、双队列隔离、嵌套断连与分配失败重试，另有 9 项 Python 测试校验源码漂移拒绝、生成幂等与任务存储钩子；服务层替身保留在 `tests/mqtt_volume_service` 中：

```powershell
$env:RODAKOS_IDF_PATH = 'C:/esp/v6.0.2/esp-idf'
python -m unittest discover -s tests/mqtt_event_patch -p 'test_*.py'
wsl -d Debian -- cmake -S /mnt/d/workspace/rodakos/tests/mqtt_event_patch `
  -B /home/ronger/.cache/rodakos-mqtt-event-patch -G Ninja `
  -DRODAKOS_IDF_PATH=/mnt/c/esp/v6.0.2/esp-idf
wsl -d Debian -- cmake --build /home/ronger/.cache/rodakos-mqtt-event-patch
wsl -d Debian -- ctest --test-dir /home/ronger/.cache/rodakos-mqtt-event-patch --output-on-failure
```

`tools/run_release_host_checks.sh` 在启用 sanitizer 的环境下自动运行该套件与 Python 校验（WSL 下需传入 Linux 可见的 `RODAKOS_IDF_PATH` 或 `IDF_PATH`，源码树缺失时直接报错拒绝而非跳过）。升级 MQTT 或 ESP-IDF 时必须保留版本锁定、重新审查事件循环语义并重跑上述测试与固件编译。

### 任务栈布局与生命周期

上游 `esp_mqtt_client_start` 动态申请 6 KiB 任务栈并在任务退出时自行删除，交由空闲任务延后回收。Wi-Fi 路由切换时，RodakOS 会在空闲任务运行前创建新客户端，导致新任务栈落入最大空闲内部 SRAM 块，而刚退役的旧栈仍未释放，随后的碎片被长生命周期邻居切碎；实机曾因此将最大连续内部块压低至 5,888 B，导致需要 6,144 B 的语音 WebSocket 任务每次唤醒均报内存不足。

`patches/esp_mqtt/1.0.0/task_storage.c` 重构了任务栈生命周期：

- `esp_mqtt_client_init` 在紧随客户端结构体之后率先申请任务栈与 TCB，`destroy` 最后释放二者，使替换客户端稳定复用原退役区段。
- 任务改为静态创建，退出时自行挂起；仅由外部任务在 `start` 或 `destroy` 中将其移除后才复用或释放存储，空闲任务不再参与回收该栈。
- `start` 在创建任务前先置位 `run` 并清除 `STOPPED_BIT`，防止任务首次运行前的 `stop` 或 `destroy` 丢失；旧任务未停妥前 `start` 直接拒绝。
- 在 MQTT 任务自身内部调用 `destroy` 会直接返回 `ESP_FAIL` 且不释放任何内存；超出预留栈大小的栈配置会被补丁直接拒绝。

`tests/mqtt_event_patch/task_storage_layout_test.cc` 在未修改的 ESP-IDF 6.0.2 TLSF 堆（`multi_heap.c`、`tlsf.c`）上按固件堆跟踪实测尺寸回放 6 轮客户端替换：上游顺序负对照下最大连续块从 11,776 B 跌至 6,144 B，而预留存储方案每次均回到同一栈地址，最大连续块稳定保持 11,776 B。实机验证证据见[可信服务端发现](trusted-server-discovery.md)。

## WebSocket 重定向拦截补丁

`rodakos_modules/rodakos_voice/idf_component.yml` 锁定的 `espressif/esp_websocket_client` `1.8.0` 受检补丁在 SDK 改写目标 URI 并携带原 `Authorization` 头重连前，拦截所有 `3xx` 握手响应，并在底层传输返回成功时复核 HTTP 状态码（仅关闭自动重连无法屏蔽上游重定向分支），以守护固定逻辑源与数值路由安全契约。

生成器校验解析包、完整上游源码与头元数据及 ESP-IDF 6.0.2 传输层身份后，仅替换目标上的单一生成源文件，不改动 `managed_components/`。主机测试套件包含 3 项未打补丁负对照，并随 `tools/run_release_host_checks.sh` 执行漂移与 sanitizer 检查，详见[补丁契约与命令](../patches/esp_websocket_client/1.8.0/README.md)。

## 屏幕 JPEG 分配边界

`DisplayService::EncodeJpeg`、`CameraService::CaptureJpeg` 与 `ImageLibrary::LoadMemoryImage` 在调用 `rodakos_modules/rodakos_jpeg_alloc/idf_component.yml` 锁定的 `espressif/esp_new_jpeg` `0.6.1` 前后均构造 `ScreenJpegAllocationScope`。链接器 `--wrap` 拦截 `jpeg_calloc`、`jpeg_calloc_inner`、`jpeg_calloc_align` 与 `jpeg_calloc_align_inner` 四个分配入口：在作用域内强制要求 `PSRAM/8BIT`，失败时返回空指针，绝不回退至内部 SRAM（编译期与预检均拒绝开启 heap-abort 的配置）；在作用域外原样转发参数与分配策略，释放函数保持上游权威实现且调用方固定 `task_enable=false`。

该边界仅约束上述四个编解码器入口；`DisplayService` 的 RGB888 与输出暂存区、紧凑 JPEG 向量、Camera 帧缓冲及其他任务保持原有分配策略。每个调用方均在编解码器对象构造前开启作用域并在清理后退出，其轻量原生 TLS 标志位于各任务对齐的 TLS 区。

`cmake/screen_jpeg_allocator.cmake` 执行 ABI 预检与强制最终 ELF/map 审计（`tools/check_screen_jpeg_allocator.py`），核对目标芯片、ESP-IDF 版本、静态库、头文件、组件清单、锁身份、分配器签名、保留调用点、`--wrap` 包装器与原生 TLS。所有生产与板卡构建均运行在 `scope_context=full`（要求全部三个调用方同时在场）；仅不含 `camera` 与 `apps` 的 CI 纯显示 RTC 探针（`tests/product_compose/fixtures/rtc_display_probe/product.json` 下的 `ci_rtc_display_probe`）在自身 ELF 上使用 `scope_context=display-encoder`，绝不放宽任何生产构建的 `full` 门禁。主机测试与变异负对照见[屏幕 JPEG 测试](../tests/screen_jpeg_allocator/README.md)，实机编解码与内存恢复证据见[媒体浏览](media-browsing.md)。

<a id="cjson-parse-error-overlay"></a>
## cJSON 解析错误补丁

`components/rodakos_cloud/idf_component.yml` 锁定的 `espressif/cjson` `1.7.19~2` 在每次 `cJSON_Parse*` 调用时都会写文件级静态全局变量 `global_error`，导致不同任务或核心即使解析互不相关的输入也会触发数据竞争。`cmake/cjson_patch.cmake` 与 `tools/prepare_cjson_patch.py` 生成 `<build>/rodak_patches/cjson/cJSON.c` 并在组件目标上替换原文件，绝不修改 `managed_components/`。调用方改经 `return_parse_end` 获取错误位置，`cJSON_GetErrorPtr()` 保留原有 ABI 并固定返回 `NULL`，解析语法、BOM、`require_null_terminated` 与 AST 输出保持不变。

生成器对照 `patches/cjson/1.7.19~2/provenance.json` 核验 `dependencies.lock`（隔离构建经 `LOCK_FILE` 核验 `RODAKOS_DEPENDENCIES_LOCK`）、`components/rodakos_cloud/idf_component.yml`、`.component_hash`、上游源码 LF 归一化 SHA-256 以及受跟踪副本 `third_party/cjson/cJSON.c`，任何漂移在配置期直接报错。`tests/cjson_patch` 覆盖生成器测试、并发成功/失败解析压测与未打补丁竞态负对照；`tools/run_release_host_checks.sh` 的 `cjson-tsan` 阶段要求两项具名 TSan 测试在 `setarch -R` 下同时注册并通过。升级或移除流程见[更新或移除补丁](#updating-or-removing-the-overlay)。

## AES DMA 分配失败清理补丁

ESP-IDF 6.0.2 的 AES DMA 路径在输入需拷入 DMA 弹跳缓冲区且输出需对齐缓冲区时，先申请输入缓冲区，再申请输出缓冲区；若第二次申请失败，上游代码清零输出后直接返回 `-1`，泄漏已申请的输入缓冲区。项目补丁将该失败分支导向既有 `cleanup` 标签以释放输入缓冲区并返回相同错误码，输出清零、外层硬件锁与时钟释放、正常分块处理与 1,600 字节分块上限均保持不变。

溯源清单记录于 [`patches/aes_dma_cleanup/6.0.2/provenance.json`](../patches/aes_dma_cleanup/6.0.2/provenance.json)。[`tools/prepare_aes_dma_cleanup_patch.py`](../tools/prepare_aes_dma_cleanup_patch.py) 先核对 9 份 ESP-IDF 文件（完整 AES 源文件、接口头、版本头、ESP32-S3 能力头与 mbedTLS CMake 脚本）的 LF 归一化 SHA-256，再校验唯一变换锚点与输出摘要，写出 `<build>/rodak_patches/aes_dma_cleanup/esp_aes_dma_core.c`，并拒绝写入 ESP-IDF 安装目录或 `managed_components/`。[`cmake/aes_dma_cleanup_patch.cmake`](../cmake/aes_dma_cleanup_patch.cmake) 在依赖解析后仅替换 ESP32-S3 `tfpsacrypto` 静态库中的这一份源文件。

[`tests/aes_dma_cleanup`](../tests/aes_dma_cleanup/README.md) 编译 `esp_aes_dma_core.c`、`esp_aes.c` 与 `esp_aes_common.c` 三个完整生产翻译单元，在 Debug、Release 与 ASan/UBSan 下各通过 6 项 CTest（含上游泄漏负对照、正常路径差分、分配失败清理与生成器漂移校验），并已纳入 `tools/run_release_host_checks.sh`。升级 ESP-IDF 时必须重新审查分配失败清理语义与目标归属；仅当上游版本保留同等清理行为时方可移除补丁并保留回归用例。

## 相机卸载诊断与 DVP 补丁

`rodakos_modules/rodakos_camera/idf_component.yml` 锁定的 `espressif/esp_video` 与 `espressif/esp_cam_sensor` `2.3.0` 受检补丁将停流与扩展 DVP 卸载边界写入单次启动期内部 DRAM 表，同时加固 DVP 传感器先于控制器的启动顺序、VSYNC 中断使能竞态、自旋锁保护的 `stream_generation` 与 IRAM 队列投递。两份生成翻译单元均要求通过上游源码、元数据、ESP-IDF 版本与完整锁定依赖图核验（仅豁免顶层 `manifest_hash`），不改动 `managed_components/`。

仅诊断记录器自身为固定内部 DRAM 对象开启原生原子指令，全局 ESP-IDF SPIRAM 原子指令绕过保持开启，并由强制最终 ELF 审计核对存储区间、机器码与单条有界原生 CAS 指令，详见[相机卸载诊断](camera-teardown-diagnostics.md)与[补丁契约](../patches/camera_teardown/2.3.0/README.md)。

当 Stage A 启用 `camera` 时，根 `CMakeLists.txt` 还会应用两项 DVP 构建期补丁（同样不改动 `managed_components/` 或 ESP-IDF）：

- [DVP 分阶段反初始化](../patches/dvp_deinit/2.3.0/README.md)（`cmake/dvp_deinit_patch.cmake`）：在 `esp_video_init.c` 中先注销 video/VFS 节点，再依次释放 SCCB、传感器与 DVP 端口。
- [DVP RCC 引用计数](../patches/dvp_rcc/2.3.0/README.md)（`cmake/dvp_rcc_patch.cmake`）：将 `esp_cam_ctlr_dvp_deinit()` 中失配的 `PERIPH_RCC_ACQUIRE_ATOMIC` 修正为 `PERIPH_RCC_RELEASE_ATOMIC`。

## 编解码器主机验证

先按常规[固件构建](firmware-download.md)解析锁定依赖。专用主机目标 `tests/codec_volume` 编译生成的完整 `esp_codec_dev.c` 与 `platform/audio_codec_data_i2s.c`，以及真实 `audio_codec_sw_vol.c` 与 `esp_codec_dev_if.c`，由主机替身提供 I2S/RTOS 与硬件回调。无硬件编解码器用例走真实软件 PCM 增益；I2S 夹具复现 DMA 耗尽与同格式重试假成功，核验双工首错保留、重使能拦截、读写拒绝及接口重建后锁存不丢失；另一用例验证 `AudioCodecOutput` 采集形态播放帧在采集与放音切换间保持共享 TX 环形缓冲尺寸。

当前 20 项 C/C++ 用例在 Debug 与 ASan/UBSan（含泄漏检查）下全部通过，另有 15 项 Python 测试核验源码漂移拒绝与生成幂等；在未打补丁的上游原文件上运行同一组用例会触发 11 项预期失败（含两项 I2S 故障用例）：

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/codec_volume \
        -B ~/.cache/rodakos-codec-volume -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-codec-volume &&
  ctest --test-dir ~/.cache/rodakos-codec-volume --output-on-failure
'
python -m unittest discover -s tests/codec_volume -p 'test_*.py'
```

`tools/run_release_host_checks.sh` 默认包含该目标的 sanitizer 测试与生成器测试；诊断时可在主机测试工程中单独传入 `-DRODAKOS_CODEC_VOLUME_USE_UPSTREAM=ON` 复现上游回归（固件工程不提供该开关）。应用层服务与适配器夹具保留在 `tests/app_model/` 中。

<a id="updating-or-removing-the-overlay"></a>
## 更新或移除补丁

当任一补丁生成器拒绝配置构建时，请阅读其报错诊断，逐项核对归属组件清单、`dependencies.lock`、解析组件元数据、上游源文件与 `provenance.json`。若属误改依赖，请用组件管理器恢复锁定版本；严禁禁用 CMake 钩子、篡改校验和文件或拷贝旧生成文件绕过门禁。

如需主动升级依赖版本，请先审查新版上游源码及全部调用点，同步更新归属组件清单、`dependencies.lock` 与对应 `provenance.json`，随后运行专项主机套件、全量 sanitizer 检查与 ESP-IDF 6.0.2 固件构建，并确认 `compile_commands.json` 仍实际编译生成的补丁源文件。仅当经评审的上游版本确证原生保留全部受测语义时，方可移除补丁并保留运行时回归测试。软件驱动返回成功不等同于实机 I2C 寄存器状态、扬声器放音或关联 MQTT 效果回执，硬件故障重试与声学验收仍见[路线图](roadmap.md)。
