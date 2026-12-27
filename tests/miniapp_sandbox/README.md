# MiniApp Sandbox Host Adversarial Suite

Host sanitizer suite compiling the vendored WAMR 2.4.6 pure bytecode interpreter, production
`rodakos_modules/rodakos_miniapp/` sources, `PhoneSystem` / `PhoneAppHost`, and LVGL 9.3 memory
framebuffers under ASan, UBSan, and LSan.

## Run

```bash
cmake -S tests/miniapp_sandbox -B ~/.cache/rodakos-123/asan-miniapp_sandbox -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer' \
  '-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build ~/.cache/rodakos-123/asan-miniapp_sandbox -j 6
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir ~/.cache/rodakos-123/asan-miniapp_sandbox --output-on-failure
```
