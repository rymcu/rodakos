# MQTT dispatch host target

This target links the complete production `UnifiedMqttService` and `mqtt_dispatch_handler`
translation units against the shared MQTT host SDK fakes from `tests/mqtt_volume_service/`.
Messages pass through the real registered ESP-MQTT callback, fragment reassembly, the eight-item
worker queue, the generation/epoch check and the command ledger before they reach a route.

Cases cover:

- fixed table capacity, duplicate and empty registrations, and sealing at the first `Start()`;
- device-key-scoped subscription of optional topic routes (the inbox signal);
- topic and command routes dropped before entry for a stale connection epoch or a replaced
  client generation;
- connected hooks running in registration order after each connect;
- raw-byte ledger replay and conflict for routed commands, exact name matching, and stream
  commands that a route cannot shadow;
- binding-scoped replay that fails closed across a same-identity rebind;
- the built-in `ping` and `voice.announce` routes keeping their literal request shapes.

```powershell
wsl -d Debian -- bash -lc '
  cmake -S /mnt/d/workspace/rodakos/tests/mqtt_dispatch \
        -B ~/.cache/rodakos-mqtt-dispatch -G Ninja -DCMAKE_BUILD_TYPE=Debug &&
  cmake --build ~/.cache/rodakos-mqtt-dispatch &&
  ctest --test-dir ~/.cache/rodakos-mqtt-dispatch --output-on-failure
'
```

For ASan/UBSan pass `-fsanitize=address,undefined -fno-omit-frame-pointer` as C, C++ and linker
flags and run with `ASAN_OPTIONS=detect_leaks=1`. For TSan pass `-fsanitize=thread` and run CTest
under `setarch $(uname -m) -R` so WSL address randomization does not abort TSan at startup.
