# cJSON 无全局错误状态补丁

上游 `espressif/cjson` 1.7.19~2（MIT，idf-extra-components 提交
`1387cec28a9b40654be7892114bd7d26fcd3869c`，路径 `cjson`）的 `cJSON_ParseWithLengthOpts`
每次调用都会写文件静态变量 `global_error`：入口处清零（原源第 1153–1154 行），失败时
写入错误位置（第 1220 行）。所有 `cJSON_Parse*` 入口都经过这里，因此不同线程或不同核心上
的解析即使输入互不相关也会发生写写数据竞争。

生成副本只删除这个变量及其三处写入，`cJSON_GetErrorPtr()` 保留原 ABI，固定返回 `NULL`。
仓库内没有该函数的调用者（Appearance 只做了重命名映射）。错误位置仍由 `return_parse_end`
返回，与原实现指向同一字节。解析语法、BOM、`return_parse_end`、长度、
`require_null_terminated`、AST、Hooks 分配和 locale 行为不变。没有新增锁、TLS、堆分配
或静态状态。

`tools/prepare_cjson_patch.py` 依次核对项目 pin、锁文件的版本 / registry / package hash、
managed package hash、组件 metadata 的 repository / commit / path、`provenance.json` 中
7 个文件的 LF 归一化 SHA-256，以及三处替换边界各恰好出现一次。之后要求生成结果不含
`global_error`，且其 SHA-256 等于已审阅值。任一不符即停止配置，不会回退编译未打补丁的源。
`cmake/cjson_patch.cmake` 只把生成副本写到 `<build>/rodak_patches/cjson/cJSON.c`，并要求在
目标中恰好替换一个 managed `cJSON.c`；`cJSON_Utils.c`、头文件和编译选项保持不变，
不修改 managed sources。

`components/rodak_appearance/rodak_appearance_json.c` 直接 include 受跟踪的
`tests/app_model/third_party/cjson/cJSON.c`，用 `appearance_` 前缀和独立 allocator 隔离。
该副本与生成结果逐字节相同；固件根 CMake 及 `tests/cjson_patch` 在配置时用 `--vendored`
做机械比对，不一致即拒绝。

主机回归 `tests/cjson_patch/` 把未修改的上游源以 `upstream_` 前缀编进同一测试程序作为参照。
它在默认和自定义 Hooks 下差分比较成功 / 失败、AST、BOM、parse end、长度、strict NUL，
以及每个分配失败点（OOM）。另做 8 线程成功 / 失败混合并发压测。TSan 构建下，同一压测
对上游原源运行的负控必须报告位于原源 1153/1154/1220 行、地址为 `global_error` 的写写
竞态。Python 测试覆盖版本、锁、hash、metadata、边界、vendored 漂移、目标映射缺失或重复，
以及未覆盖的 managed 入口。

```sh
export RODAKOS_IDF_PATH=/path/to/esp-idf-v6.0.2
cmake -S tests/cjson_patch -B build/cjson-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-fsanitize=thread -g" -DCMAKE_CXX_FLAGS="-fsanitize=thread -g" \
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread
cmake --build build/cjson-tsan
setarch "$(uname -m)" -R ctest --test-dir build/cjson-tsan --output-on-failure
python3 -m unittest discover -s tests/cjson_patch -p 'test_*.py'
```

升级 cJSON 时须重新审阅上游错误状态与解析入口，同步更新全部 hash 和生成摘要，并刷新
vendored 副本；不得沿用旧 hash。
