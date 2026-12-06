# Native light service host target

The target compiles production `LightService` and the entire production `board_device_adapter`.
Fake Board Manager descriptors expose `board_rgb` on LEDs 0–2 and `accent` on LED 3. Only SDK
discovery/LED/button calls are replaced; merge logic, setters, scaling and result creation are real.

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/light_service \
    -B ~/.cache/rodakos-light-service -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-light-service &&
  ctest --test-dir ~/.cache/rodakos-light-service --output-on-failure
'
```

For a separate ASan/UBSan build, add
`-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"` and
`-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"`; run CTest with
`ASAN_OPTIONS=detect_leaks=1`. The test timeout is 30 seconds.

The fake driver can reject an exact pixel write, refresh, discovery clear, or missing handle, and
block discovery clear or refresh to exercise concurrent operations. A mid-pixel failure
intentionally leaves a partially changed fake driver buffer. Tests assert unchanged accepted
service configuration and `unverified` application, not a fictitious hardware rollback. The test
binary also replaces global `operator new` to fail one armed thread's N-th allocation.

`LightService::mutex_` is a plain `std::mutex`, so owner re-entry deadlocks instead of nesting.
The first case drives every lazy public path on a fresh service and then again once initialized,
each on a worker bounded to 2 seconds; a hang prints
`LIGHT_LOCK_REENTRY_TIMEOUT path=<path>` and exits 3. Keep that case first.

`run_lock_controls.py` rebuilds the suite against mutated copies of `light_service.cc`
(`-DLIGHT_SERVICE_SOURCE=`) and requires each to fail in its named way: the recorded
recursive-mutex source compiled with `std::mutex`, six public or locked paths re-entering
`Init`/`IsAvailable`, repeated discovery, and a partially published light table. Pass the
recursive source exported from commit `0a8a096d`; the script checks its LF SHA-256.

```bash
git show 0a8a096d27c76f59970ffb716db92523eaaebcaa:main/phone_os/light_service.cc > "$OUT/recursive.cc"
python3 tests/light_service/run_lock_controls.py --idf-path "$RODAKOS_IDF_PATH" \
  --recursive-baseline "$OUT/recursive.cc" --output "$OUT/lock-controls"
```

The 23 cases (including 5 for the voice status overlay) are software evidence;
they do not test RMT timing, physical RGB output, persistence or board task scheduling.
