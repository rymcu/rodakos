# Appearance Verification

> [简体中文](../appearance-verification.md)

As of 2026-10-02, firmware implementation, host gates, and COM3 wireless custom-resource acceptance all pass. The device remains on revision 14 with a remote Dark theme and its retained custom wallpaper.

## Software evidence

| Gate | Result |
| --- | --- |
| Appearance codec / RSA / policy / allocator host suite | 26 tests, 0 failures |
| App-model host suite | 221 tests, 0 failures |
| Production Home / animation LVGL suite | 43 tests, 0 failures, Debug and ASan/UBSan with leak checks |
| Real desktop package contract | 5 packages accepted by the latest production codec |
| ESP-IDF 6.0.2 build | Passed, `build/logs/appearance-idf-budget.log` |

Cross-repository fixtures came from real desktop compilation. The default EDIX package measures 5306 wire bytes and 8008 decoded bytes, while four preset wallpaper packages decode to 161608 bytes each. Evidence lives in `build/logs/appearance-contract-check-384k-1790868599392-0595ffbe.jsonl`.

The decoder caps pixels at 384 KiB and caps the private JSON parser at 96 KiB. Those counters bound appearance resources only, while shared MQTT, STL/LVGL, and SDK allocations sit outside them. Existing tests establish no hard bound on total system PSRAM, so custom-resource peak RAM still requires live device measurement.

## Latest COM3 package and boot

Test package `build/packages/ota/20261001-234748` used development signing and the production Home app list. The guarded non-erasing refresh wrote only `otadata` and `ota_0`, preserving NVS, the OTA journal, the partition table, the bootloader, and the matched immutable Recovery from `20261001-062518`.

| Artifact | Size / SHA-256 |
| --- | --- |
| Main | 6897584 bytes, `ec7f8d726f34d3a1a75681fa365304c407f9aeec0fda906f8d80e1daafc304d0` |
| Recovery | `ffa412ebe30c714c691bba73c8ab6e4efcaaab14fce5229f595707a8a08f75fd` |
| Main slot | `0xd50000` bytes, 51% free |

Flash and first-boot gates passed in `build/logs/appearance-flash-final.log` and `build/logs/first-boot-20261001-234802.log`. Serial logs confirmed Board Manager, cached touch, LVGL, backlight, PhoneSystem, Home, local OTA boot confirmation, and `RodakOS started successfully`.

Ten consecutive controlled reboots ran over one persistent USB serial session. Every boot rendered built-in EDIX, reached Home, completed playback, and restored touch input. Playback lasted 2505–2605 ms (mean 2563 ms), and startup free PSRAM sampled at 2982424–2983444 bytes. Those numbers represent built-in baseline samples rather than custom-resource peak usage. Logs live in `build/logs/appearance-builtin-ten-boots.json` and `appearance-builtin-ten-boots.log`.

On Windows, `usbser.sys` requires updating DTR after changing RTS before sending the new USB control-line state. Both the repeated-reset collector and the desktop hardware runner follow that sequence. Opening a serial port can also reset the board, so never describe port open as reset-free.

## COM3 wireless acceptance

The real-device desktop runner completed with `hardwareVerified=true`, recorded on the desktop host at `build/logs/appearance-hardware/1790897257641/result.json`. The session reused trusted publisher fingerprint `23bc b548 aa3e cb68 31f6 0253 62fb bc62`.

- Ten online EDIX boots ran revision 10 with 2.52–2.61 s animation duration and 105–108 ms appearance load time, restoring Home and touch input on every boot.
- Revision 11 applied a 320×240 wallpaper and the Blue theme with native `#1976d2` primary. The captured device frame measured 22,726 blue wallpaper pixels, 16,370 green wallpaper pixels, and 75 primary-blue pixels.
- Two boots with Rodak offline kept revision 11 active and healthy. After reconnecting, revision 12 restored built-in EDIX while leaving the firmware version unchanged.
- Captured frames show the Home desktop rather than a lock screen. The runner validates the decoded image before checking color thresholds and accounts for Home's 50% wallpaper dimmer overlay.

## Fresh live desktop acceptance

On 2026-10-02, an independent live session captured the initial decoded frame without sending a Home shortcut first. Six captures produced three distinct browser `blob:` URLs, confirming live frame updates in the renderer, and a subsequent Settings-to-Home transition verified dynamic screen changes. Every capture measured 320×240 and showed all twelve Home icons. Raw frames and metrics live on the desktop host at `build/logs/live-display-verification-frame.png` and `build/logs/live-display-verification.json`.

The matching status report showed `activeRevision=12`, `status=applied`, `pendingRevision=0`, and `themeSource=local`. Pixel analysis measured `bg=[8,24,40]`, 10,791 blue-dominant pixels, zero magenta pixels, and 3,184 purple-classified pixels from the fixed multicolor Home icon palette. The Settings capture showed the Blue (`B`) preset active with no magenta primary, confirming both a blue live display and a local theme override atop revision 12.

The final cleanup pass returned to Home and saved `build/logs/live-home-final.png` on the desktop host, showing the status bar and twelve Home icons with no Lock Screen overlay. `PhoneShell` defaults `lock_boot` to `false`, so startup locking occurs only when **Settings → System Shell → Lock after startup** is enabled. The unlocked Home screen matches that default setting rather than indicating a boot-animation failure.

## Theme and wallpaper editor recheck

On 2026-10-02 between 08:29 and 08:33 CST, the paired COM3 device updated again through the live Rodak appearance editor. The workflow imported a 320×240 PNG, reset crop and scale, selected Blue with primary `#1976d2`, compiled the wallpaper preview, and published it. Automation supplied only the desktop file-picker path, while compilation, storage, signing, publication, device download, reboot adoption, and shadow reporting ran end to end with existing publisher trust.

Revision 13 published under deployment `e74c5cfa-9d70-4617-9e52-4ac670ad1f39`. Before reboot, the device reported `activeRevision=12`, `pendingRevision=13`, and `status=pending_reboot`. After the controlled reboot, it reported `activeRevision=13`, `pendingRevision=0`, `status=applied`, and `themeSource=remote`, clearing the earlier local theme override. Firmware remained on `0.1.2-dev.1` with zero flash writes to firmware partitions.

Both the compiled preview and live device frames showed matching left-blue, right-green, and bottom-gold regions. Six consecutive 320×240 frames produced six distinct JPEG ObjectURLs with an identical Home body hash, measuring 22,724 blue and 16,357 green wallpaper pixels. Opening Settings over remote control sampled `[25,117,216]` on the brightness slider, matching RGB565/JPEG rendering of the Blue primary. Returning to Home restored the original body hash before remote control closed. The final boot loaded assets in 182 ms and finished its animation in 2545 ms.

Initial publication logs live on the desktop host at `build/logs/appearance-recheck/1790900963872/result.json`. That initial run failed an extra Settings assertion because its global green-pixel ceiling counted the green theme swatch. A whole-frame magenta check also counted JPEG chroma bleed from the red remote-control banner. Both failures came from harness predicates rather than firmware rendering. A follow-up pass checked the slider color directly and verified the Home return frame, recording `status=passed` and `hardwareVerified=true` with full server, app, and serial cleanup in `build/logs/appearance-recheck-followup/1790901200050/result.json`. Its `07-settings-remote-theme.png` and `08-final-home-readonly.png` provide the final visual records while keeping revision 13 and its wallpaper active.

## Dark theme switch

At 08:56 CST, the editor published revision 14 with `preset=dark` and default primary `#79cbff`, keeping the custom wallpaper and 2500 ms EDIX animation. The device reported active 13, pending 14, and `pending_reboot` before a controlled restart, then reported active 14, pending 0, `applied`, and `themeSource=remote`. Asset loading took 182 ms, and animation playback took 2520 ms.

Six fresh Home frames verified wallpaper retention, while an independent Settings frame sampled black background `[0,0,0]`, dark-gray card `[24,24,24]`, and light-blue slider `[115,205,255]`. Returning from Settings to Home restored the baseline Home body hash before stopping remote control. Black describes the theme surface background while the custom wallpaper and preset swatches stay colorful.

Desktop host log `build/logs/appearance-dark-test/1790902564325/result.json` records `status=passed`, `hardwareVerified=true`, and completed test cleanup. `07-settings-remote-theme.png` captures the Dark theme Settings view, and `08-final-home-readonly.png` captures the final Home screen. The device remains on revision 14 with unchanged firmware `0.1.2-dev.1`.

## Remaining physical limits

During inspection, the device held IP `192.168.1.59` with persisted cloud endpoint `http://192.168.1.5:9080`. Memory inspection read only endpoint strings from NVS in RAM without printing or saving private credentials. Rodak listened on HTTP 9080 and MQTT 1883. Early connection attempts timed out after automatic firewall-rule creation failed, whereas the wireless acceptance and editor recheck sessions reached both ports cleanly.

Mid-write power loss, missing or slow SD cards, and abnormal-boot trial rollback remain outside this run. The COM3 wireless sessions verify signed downloads, next-boot adoption, offline retention, wallpaper and theme rendering, and built-in EDIX restoration, without replacing dedicated hardware fault-injection gates.
