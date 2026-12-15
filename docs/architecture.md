# RodakOS Architecture

RodakOS separates a mandatory multi-target system core (`components/rodakos_core`,
`components/rodakos_cloud`), opt-in feature modules (`rodakos_modules/*`), and a declarative
product layer (`products/<product>/` and `main/`). Root `CMakeLists.txt` selects Stage A modules
before `project()`, and Stage B Kconfig trims leaf drivers inside enabled modules. See
[Architecture V2 Blueprint](architecture-v2-blueprint.md) and
[Modular AIoT Design](modular-aiot-design.md). Both Tier 2 flagship devices (`rymcu_bigsmart`
Phone OS) and Tier 1 standard AIoT nodes (`rodak::RunStandardProduct`) run through the fixed
12-stage runner `rodak::Run(...)`.

```mermaid
flowchart TD
  "app_main (rodak::Run / RunStandardProduct)" --> "NVS + Factory reset gate"
  "app_main (rodak::Run / RunStandardProduct)" --> "Optional USB MSC boot gate (rodakos_usb_msc)"
  "app_main (rodak::Run / RunStandardProduct)" --> "esp_board_manager (rodakos_hal_boards)"
  "esp_board_manager (rodakos_hal_boards)" --> "display_lcd / lcd_touch / board_rgb / buttons / i2c_master"
  "esp_board_manager (rodakos_hal_boards)" --> "audio_dac / audio_adc / fs_sdcard / camera"
  "app_main (rodak::Run / RunStandardProduct)" --> "Tier 2 Phone OS (rodakos_ui + rodakos_apps)"
  "app_main (rodak::Run / RunStandardProduct)" --> "Tier 1 Standard Product (UserApp + AppActorLoop + rodakos_iot_kit)"
  "Tier 2 Phone OS (rodakos_ui + rodakos_apps)" --> "PhoneUi / PhoneSystem / PhoneShell / Built-in Apps"
  "Tier 2 Phone OS (rodakos_ui + rodakos_apps)" --> "PhoneServices (Audio/Voice/Camera/WebRTC/Storage/Inbox)"
  "Tier 1 Standard Product (UserApp + AppActorLoop + rodakos_iot_kit)" --> "SensorHubService / ActuatorHub / HeadlessStatusLed"
  "PhoneServices (Audio/Voice/Camera/WebRTC/Storage/Inbox)" --> "rodakos_cloud (UnifiedMqtt + Provisioning + OTA)"
  "Tier 1 Standard Product (UserApp + AppActorLoop + rodakos_iot_kit)" --> "rodakos_cloud (UnifiedMqtt + Provisioning + OTA)"
  "rodakos_cloud (UnifiedMqtt + Provisioning + OTA)" --> "SD Recovery (ota_0) or Direct A/B (ota_ab)"
```

## Board, HAL, And Product Layer

The board layer combines the RodakOS-owned `rodakos_hal_boards` component with Espressif Board
Manager and its generated code. Board definitions and setup hooks stay in the board component.
Runtime adaptation lives in `components/rodakos_core/rodakos_adapters/` and domain modules under
`rodakos_modules/*/rodakos_adapters/`. There is no parallel `main/board/` implementation.

Two orthogonal concepts govern how targets are organized and built:

1. **`Board` (physical hardware base) vs. `Product` (declarative product assembly)**:
   - A **`Board`** under `components/rodakos_hal_boards/boards/<vendor>/<board>/` models an
     immutable PCB baseline (SoC architecture, flash/PSRAM capacity, partition layout, OTA mode,
     and hardwired buses/peripherals) via `board.json`, board YAML files, and
     `sdkconfig.defaults.board`. One board base serves many products without being mutated or
     duplicated (for example, `rymcu_esp32s3_devkitc_1` backs both `env_display_node` and
     `esp32s3_devkitc_psram_node`, and `rymcu_esp32_devkitc` backs `esp32_oled_button_node`).
   - A **`Product`** under `products/<product>/` layers Stage A `features`, optional native Board
     Manager hardware amendments (`amend/board_amend.yaml` via `-a/--amend`), Stage B
     `sdkconfig.defaults.user`, and `UserApp` logic on top of a base board, always building into an
     isolated `build/<product>/` directory with its own `sdkconfig` and `dependencies.lock`.
2. **Tier 1 Standard vs. Tier 2 Advanced runtime models** (both sharing the fixed 12-stage runner
   `rodak::Run(...)`; see [Architecture V2 Blueprint §4.2](architecture-v2-blueprint.md#42-two-tier-product-integration)):
   - **Tier 1 Standard (`rodak::RunStandardProduct`)** serves headless AIoT nodes and compact
     hybrid displays on the zero-extra-stack `app_main` `AppActorLoop` with 4 MiB Direct A/B OTA.
     Both declarative `-Product <product>` targets (using configure-generated
     `ComposeStandard(StandardCtx&)` from `tools/generate_product_compose.py`) and standalone core
     board `-Board <board>` targets (`RunHeadlessRodakOs()` in `main/headless_runtime.cc`, which
     wraps an empty default `kHeadlessDefaultApp` for bare-board bring-up and cross-SoC trimming
     baselines) converge onto this same runtime.
   - **Tier 2 Advanced (`rodak::Run(kBigSmartHooks)`)** serves multi-subsystem interactive devices
     requiring explicit 11-step boot orchestration, internal DMA SRAM shaping, cross-domain resource
     arbitration, LVGL `PhoneSystem` / built-in `PhoneApp`s, voice/camera/WebRTC, and 16 MiB SD +
     immutable `recovery/` OTA. `rymcu_bigsmart` is the default root target anchoring `build/`,
     tracked root `dependencies.lock`, and the Recovery bundle/flash scripts;
     `generate_product_compose.py` also reserves `tier: "advanced"` for future multi-subsystem
     products.

Concrete layout and tooling boundaries:

- Four boards are supported under `components/rodakos_hal_boards/boards/rymcu/`: the default
  flagship `rymcu_bigsmart` (`esp32s3`, 16 MiB Flash, 8 MiB PSRAM, `phone-os`) and three 4 MiB
  Direct A/B DevKit targets (`rymcu_esp32_devkitc`, `rymcu_esp32c3_devkitm_1`,
  `rymcu_esp32s3_devkitc_1`).
- Declarative products live under `products/<product>/` (`esp32s3_devkitc_psram_node`,
  `env_display_node`, `esp32_oled_button_node`), each with `product.json`, optional `amend/` and
  `sdkconfig.defaults.user`, and a minimal `main/app_main.cc` calling `rodak::RunStandardProduct(...)`.
- `generate_board_config.ps1` and `build_rodakos.ps1` own Board Manager generation (`-Board` and
  `-Product`), amend-hash dirty detection, per-target `build/<target>/` + `SDKCONFIG` +
  `DEPENDENCIES_LOCK` isolation, and generated-path normalization.
- `rodakos_hal_boards` compiles BigSmart `setup_device.c` once. The generated component depends on
  it and compiles only generated tables. Recovery has its own standalone build depending only on
  `rodak_ota_state`.

## Phone OS

`phone_os` owns app metadata, lifecycle, navigation, and system services.

Important pieces:

- `PhoneAppDescriptor`: static metadata, role, aliases, category, descriptive requirements, and app factory.
- `PhoneAppRegistry`: checks app identities and the unique Home role, then freezes before start.
- `PhoneAppHost`: is the sole lifecycle owner and calls `OnCreate`, `OnResume`, `OnPause`, and
  `OnDestroy`. It also dispatches the optional repeated-Home request hook without exposing app
  instances to navigation policy.
- `PhoneNavigation`: app start, return-home, theme, lock, Control Center, and Shell-preference routing.
- `PhoneShell`: owns Lock Screen, Control Center, and the remote-control indicator on `lv_layer_top()` without replacing or destroying the current app.
  It also owns the bottom voice bar (turn progress and reply captions), which yields to the Shell
  modals, a soft keyboard, an app that asks for the bottom area, a toast and any display share.
- `PhoneServices`: dependency container for hardware and system services.
- `DeviceCloudConfigService` and `CloudBindingCoordinator`: binding, credential refresh, and optional
  USB-installed TLS authority. Bounded JSON decoding (`device_cloud_json`), stateful HTTP transport
  (`device_cloud_http`), stateless 3-namespace NVS primitives (`device_cloud_nvs`), and multi-namespace
  commit/rollback transactions (`device_cloud_transactions`) stay separated behind the service lock
  without extra locks or cached shadow state. `CloudBindingCoordinator` serializes background
  Settings Bound/Unbound system transitions outside Settings UI lifetime. A single active/pending
  record guards trusted endpoint promotion. Bounded DNS-SD results only suggest routes for TLS
  verification. HTTPS, MQTT, voice, OTA and Appearance share the installed server trust. See
  [trusted server discovery](trusted-server-discovery.md) for the remaining address and recovery gates.
- `AppearanceService`: publisher pinning, signed SD resources, bounded boot loading, revision trials
  and local theme overrides. It is independent of firmware OTA and exposed through `PhoneServices`.

RodakOS still uses statically linked apps. "Pluggable" means apps are modular at firmware architecture level: a new app registers a descriptor and factory, and Home discovers it from the registry.

Native app capabilities are descriptive metadata, not a security boundary. A future untrusted MiniApp runtime must use a separate capability broker, per-app storage, resource limits, and signed packages instead of receiving `PhoneServices` directly.

Home layout is app-owned state under `rodakos_modules/rodakos_apps/apps/home/`: a strict versioned JSON codec, pure exact-ID
model, Registry reconciliation, eight-page projection, guarded short-lived NVS store, discrete root
reordering, non-nested folder commands, single-save draft sessions (`HomeArrangeController`),
folder/`All Apps` modal ownership (`HomeCollectionModal`), a single merged header timer, and a
factory-injected `HomePageSession` anchor.
Only a completed store save advances the live revision. Uncertain writes freeze editing for that Home
session. Descriptor metadata remains static. User order and folders never mutate `PhoneAppDescriptor`
or Registry order.

Home creates one stable tile shell per projected page, but retains each page's grid, buttons, and
labels only for the active page and its existing immediate neighbors. The pure
`HomePageRenderWindow` and `HomePageRenderPlan` policy selects that window and fixes population order
as active, previous, then next. After `LV_EVENT_SCROLL_END`, `HomeApp` queues an LVGL async refresh
that releases far-page child trees before populating the new window. The tileview exposes a scroll
direction only when that adjacent page is already populated. UI teardown cancels the queued refresh
before navigation destruction or a theme rebuild can invalidate its `HomeApp` or LVGL objects.
Per-window and final-ready logs report resident page count, internal-SRAM free space, and the largest
free internal block.

`tests/app_model/` compiles the production Home codec, model, store, Registry, Host, and Navigation
sources against small host fakes. It checks layout boundaries and persistence failures, identity
checks, transactional lifecycle order, theme recreation, re-entrancy guards, and navigation
forwarding without entering the firmware image. Its pure-model page-window tests pass for one through
eight pages, including boundary clamping and active/previous/next order. This target isolates policy.

The same target compiles production `AudioOutputService`, `AudioService`, and
`AudioCodecOutput` with fake lower-level board/codec APIs. It checks volume API error propagation,
configuration-cache retention, atomic relative updates, and initial-open cleanup/retry, plus the
fixed four-slot playback frame and its sample expansion. `tests/codec_volume/` runs the patched
`esp_codec_dev` I2S negotiation and checks that capture and playback opens keep the shared TX DMA ring size. `tests/voice_volume_service/` compiles the real
`VoiceAssistantService`, inbound queue, I/O loop, playback task, and reconnect coordinator with host
dependencies. It covers early initialize, Stop cancellation, stale generations, session ledger
reset, and playback that blocks on the speaker while the uplink continues.
`tests/codec_volume/` separately
compiles the real dependency source with the project's volume correction and real software-volume
implementation, injecting failures at the lower-level driver callbacks. See
[dependency maintenance](dependency-maintenance.md) for source identity and build integration,
and [local audio validation](ota-release-readiness.md#2026-10-06-local-audio-volume-validation)
for the earlier service fixture's results and hardware limits. Current wire behavior and
software-receipt boundaries live in [MQTT volume effects](mqtt-volume-effects.md).

`tests/home_ui/` complements the model suite by compiling the production `HomeApp`, Home
model/store, Registry, `PhoneUi`, layout, theme, components, `BootAnimation`, appearance metadata
codec, and `SoftKeyboard` against LVGL 9.3's
in-memory 320x240 LCD buffer. LVGL's test pointer drives the real widget/event tree while platform
services, Settings, navigation, and fonts use host fakes. The suite covers tap slop,
one-page and multi-page drag suppression, boundary and bidirectional page swipes, long-press Arrange,
Cancel/Done persistence, repeated Home, theme rebuilding, keyboard geometry, 96/97-app `All Apps`,
asynchronous active-plus-neighbors residency, boot-image formats/timing/lifetime, touch recovery,
Home wallpaper, unified theme colors, and the category-based icon gradients, radius, and press
feedback ([icon visual refresh](icon-visual-refresh.md)). The recorded WSL run reports 55 tests and
0 failures in Debug and ASan/UBSan with leak detection. The logo font fake does not check built-in EDIX typography.

The 2026-10-01/02 COM3 evidence also covers the integrated media peers: six screen-share sessions
(320x240, four rounds, 283 JPEG samples), camera/screen mutual exclusion, and clean stop/navigation
cleanup. That run tested remote text and explicit screen-control authorization against the real LVGL
widget tree. This proves the WebRTC peer path on the tested device. It does not provide an HTTP
camera snapshot/MJPEG endpoint or establish sustained high-frame-rate video. The 13-app/two-page
Home population still proves boot only. Page gestures, Arrange, page restoration, GT911/ST7789
interaction, three-page far-page release, and graceful LVGL out-of-memory recovery remain physical
gates. The host suite checks Home behavior and object lifetime, and it cannot replace those gates.

## Phone UI

`phone_ui` wraps LVGL conventions for this 320x240 screen:

- `PhoneUi` and `PhoneUiLock` centralize LVGL access.
- `rodakos_theme` defines dark/light/blue/green theme tokens.
- `rodakos_layout` provides fixed-screen helpers for header/body/footer, grids, and flex rows.
- `phone_fonts` initializes the RodakOS-owned CJK (`CONFIG_RODAKOS_UI_CJK_FONT`, Stage B trimmable
  for 4 MiB compact displays) and icon font subset. UI icons are `ICON_*` macros from
  `rodakos_icons.h`, generated from `rodakos_modules/rodakos_fonts/icons.json` by
  `tools/generate_icon_fonts.py`.
- `BootAnimation` renders the built-in EDIX fallback or compiled appearance units with elapsed LVGL
  ticks. `PhoneUi` retains a shared RGB565 Home wallpaper and follows the global theme colors.
- `image_library` scans and loads JPG/PNG/BMP images from FileService-backed storage, preferring SPIRAM.

`InputRouter` (`rodakos_modules/rodakos_ui/phone_os/input_router.{h,cc}`) compiles with Stage A
`apps`. When `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_SUPPORT` is present, it owns the GT911 cached polling
bridge (PSRAM stack, I2C outside the LVGL lock). On touchless compact LCDs, it returns `nullptr`.
It merges `RemoteInputController` events into LVGL and delegates the `"远程控制中"` status
indicator to `PhoneShell`. `PhoneUi` keeps the primary LVGL input device so system gestures can
observe LVGL events without touching GT911 or I2C. `voice_serial_diagnostics.{h,cc}`
(`rodakos_voice`) handles USB voice diagnostics. `release_test_wiring.{h,cc}`
(`rodakos_release_diag`) compiles only under `RODAKOS_RELEASE_TESTS=ON`.

## Built-In Apps

`rodakos_modules/rodakos_apps/apps/built_in_apps.cc` registers up to 16 built-in apps on BigSmart.
Stage A feature macros in `rodakos_modules/rodakos_apps/apps/app_features.h` trim optional apps and
Settings/System Info rows when their owning modules are absent. A minimal `ui` + `apps` build keeps
the 8 base apps: Calendar, Clock, Home, Messages, Settings, Smart, System, and Wake.

- Home: phone desktop, status area, paged app grid, folders and page indicators.
- Settings: WiFi, brightness, USB disk mode, web/cloud file tools, time sync, factory reset, and
  an entry row that opens Themes. Factory reset needs an IO10 long press, which remote input cannot
  inject. It tries a server unbind, then clears the default `nvs` partition at the next boot,
  before any service opens it. The device keeps `ota_state`, the app images, and the SD card.
- Themes (`themes`): appearance preview, local color presets, appearance package status, and the
  physical-touch publisher trust page. See [theme store design](theme-store-design.md#phase-1-themes-app).
- Photos: scans `/photos`, `/DCIM`, and fallback roots for images, with separate storage/read
  failure and empty-library states, explicit retry, and owned image/thumbnail cleanup.
- Camera: opens camera service on demand, previews, and captures to storage. Capture completion is
  published only after exclusive `WriteNewFile` creation, complete output, flush, and close. The
  short `FileService` I/O lock protects the write. A UI teardown can revoke the shared result guard
  while an already admitted capture finishes independently. See [media save boundaries](media-save.md).
- Clock: local clock and network time sync entry points.
- Calendar: whole-month grid with lunar dates, solar terms, and festivals in each cell (offline
  `lunar_calendar`, 1900–2100), a day page, swipe or ‹ › to change month, and an in-app SNTP
  sync when the clock is not set.
- Files (`file_manager`): browses `FileService`-backed storage, clears stale or partial lists after
  read failures, and retries the attempted folder or image. Images open full screen. The info page
  offers a user-approved remove action that calls `DeleteFile` directly (never under `/rodakos`). A
  short task reads free space. See [media browsing](media-browsing.md) for error propagation
  and the synchronous I/O boundary.
- Gyro: bubble level (154×154 RGB565 canvas) with roll, pitch, and yaw, 归零 (relative zero), and
  定格 (freeze), plus a six-axis page with centered bars. A sensor failure presents a 重试 page.
- System (`system_info`): firmware, WiFi, memory, and storage status. Without Stage A `storage`,
  the build omits the SD card probe slot and task.
- Music: scans `/music` and plays supported audio through the music and audio services. [Music playback](music-playback.md)
  describes separate library/error snapshots, worker-backed retry, revision-bound selection, and
  asynchronous playback results.
- Recorder: a recording page (timer, 20-bar live input level, shutter-style record button, speaker
  test, replay of the newest recording) and a list page (play with progress, user-approved remove).
  `RecordingState::input_level` carries the last chunk peak on a 48 dB scale. It captures microphone
  audio through the recording service and stores it through `FileService`.
  Start admission is separate from Saved. Final WAV header, flush, and close failures remain errors,
  and `library_error` does not overwrite a completed save. Path leases cover creation, data, final
  header, and cleanup without holding the entire storage I/O lock. See [media save boundaries](media-save.md).
- Assistant: status card (wake word, session phase, turn progress, cloud diagnosis with a fix
  button) and rows for wake, the voice status light, and 连接服务. Interaction runs as a system
  service rather than an app-owned Talk/Stop session. See [voice assistant](voice-assistant.md).
- Smart: light control. One light opens its control page. Two or more open an overview. Every
  write is a one-field `ApplyLightPatch` by light ID. Brightness commits on release. Choosing a
  color while the light is off saves it without switching the light on. A 500 ms poll updates MQTT
  changes and the voice status light overlay.
- Wake: persists up to 8 network devices and sends checked Wake-on-LAN magic packets over UDP
  broadcast. Cards open a grouped form on the left and send on a separate power button on the right
  (2 s notice). Each field edits on a full-screen input page above the soft keyboard.
  Offline, the Wi-Fi strip links to Settings > Wi-Fi. A corrupt list resets only after user approval.
  A newer-schema list stays read-only.
- Messages (`messages`): notices and todo reminders from `InboxService`, a RAM-only copy of the
  server records synced over pinned HTTPS after an `inbox/changed` signal. Todos can complete or
  snooze 10/30/60 minutes with an idempotent `opId`. Text hides during any screen share.
  Home displays only a red status dot after the clock while something is unread. The dot opens the app.
  See [AIoT contract §7.6](rodak-aiot-contract-v1.md).

## Service Notes

- Standard AIoT products (`UserApp` and `AppActorLoop` in `components/rodakos_cloud/phone_os/`)
  run callbacks serially on `app_main` with zero extra task stacks. Headless defaults give
  `app_main` a `10,240 B` internal stack (`sdkconfig.defaults.headless`, PR #96), while BigSmart
  keeps `8,192 B`. `AppActorLoop` drains `PumpInternalWork()` first on every wakeup. Commands return
  `CmdResult::kDone` or move-only `DeferredReply` backed by `MqttCommandLedger` `in-flight`
  tracking. `CompactDisplaySession` (`main/standard_product_runtime.h`) handles single-open,
  publish-once, bounded-lock rendering for hybrid products such as `env_display_node`.
- Optional `rodakos_modules/rodakos_iot_kit/` provides hot-plug `SensorHubService`
  (`AHT20`/`SHT3x`), zero-heap `ActuatorHub` with pre-latched `GpioRelayDriver` (chatter cooldown,
  timed auto-off pulses, emergency shutoff), `HeadlessStatusLed`, and Stage B Kconfig switches
  (`CONFIG_RODAKOS_IOT_DRIVER_AHT20`, `CONFIG_RODAKOS_IOT_DRIVER_SHT3X`,
  `CONFIG_RODAKOS_IOT_DRIVER_RELAY`).
- `rodakos_core` gates `battery_level_model.cc` and the ADC reader behind Stage B
  `CONFIG_RODAKOS_BATTERY_ADC`, while keeping `BatteryMonitor` and `BatteryStateProvider` available.
- `rodakos_cloud` selects leaf units from `RODAKOS_FEATURES_CSV`: `inbox_*` and `wake_on_lan_*`
  compile with `apps`, `voice_assistant_transport.cc` compiles with `voice`, and
  `mqtt_stream_peer_commands.cc` (`RODAKOS_CLOUD_STREAM_PEERS=1`) compiles with `rtc` (or BigSmart
  full wiring).
- Camera capture and remote screen control share PSRAM tightly on BigSmart (PR #97).
  `rodakos_modules/rodakos_rtc/phone_os/webrtc-peer-config.h` lowers `esp_peer` SCTP send/recv
  cache config from `800 KiB` (`400 KiB` / `400 KiB`) to `224 KiB` (`160 KiB` send and `64 KiB`
  recv). The actual change in the largest contiguous PSRAM block awaits COM6 measurement.
  `CameraService::PreviewTask` reuses `latest_frame_.rgb565` and rotates 180 degrees in place.
  `JpegEncodeGate` (`rodakos_modules/rodakos_jpeg_alloc/phone_os/jpeg_encode_gate.h`) shares one
  aligned JPEG output scratch buffer across `DisplayService` and `CameraService::CaptureJpeg`.
- Appearance resources use `rodakos_modules/rodak_appearance` for metadata/signature/revision policy and
  `/rodakos/appearance/` on SD for two verified slots. A background loader overlaps display setup.
  Only results accepted within the total 1500 ms budget may enter the boot UI. The device requires
  physical touch to pin a publisher key/origin. Runtime downloads defer during media/voice/OTA and
  activate through a next-boot trial. See [Appearance resources](appearance-customization.md) for
  the RAP1 layout, HTTP limitations, limits and still-required hardware evidence.

- SD storage mounts on demand through FileService. USB MSC mode is an early-boot path and does not start normal UI/services.
- FileService write leases normalize paths, reject NUL/parent traversal and conflicting mutations
  on the same, parent or child path. Unrelated reads and writes remain available. FileService and
  CameraService are static services in `main.cc`. Callers must keep them alive until workers and
  leases exit. FileService unmount does not drain active leases.
- `main.cc` initializes audio, music, voice assistant, camera, web file server, and cloud services as services. They open heavy hardware paths only when needed.
- `AudioOutputService` owns the shared output configuration. With an open codec it commits a new
  volume only after `AudioCodecOutput::SetVolume` succeeds. `AudioService` reads that shared value
  for playback/UI, and atomic set/up/down operations serialize calculation, hardware application,
  revision and receipt under the output mutex. With the codec closed, a setter accepts configuration
  for the next open. Failure of the initial codec volume API call closes that open attempt and
  clears its format state so a later request can retry. This preserves on-demand hardware ownership.
  `AudioCodecOutput` applies a three-point volume curve (1→-40 dB, 50→-12 dB, 100→0 dB) so
  mid-range settings are audible on the BigSmart speaker. Volume 100 still maps to 0 dB, keeping
  maximum output and clipping headroom unchanged. It converts each user volume to the matching
  value on esp_codec_dev's default linear -50..0 dB curve before writing it, rather than calling
  `esp_codec_dev_set_vol_curve()`. That call keeps a small internal-RAM allocation for the device
  lifetime. When the first playback made that call, it split a free block and left too little
  contiguous RAM for the voice WebSocket task. The stored and reported volume remains the user's 0–100 value.
- ES8311 playback and ES7210 capture share I2S0. `AudioCodecOutput` opens every playback stream in
  capture's four-slot 16-bit frame with slot mask `0x3`, expanding each mono or stereo 16-bit sample
  into both halves of the two 32-bit TX slots. esp_codec_dev reprograms the TX channel for
  whichever side opens. A mono 16-bit playback frame shrank the TX DMA ring from 6 × 1,920 B to
  6 × 480 B, and the next capture open regrew it. Each size change frees and reallocates the ring
  in internal RAM. After a spoken reply, the regrown buffers split the contiguous block the voice
  WebSocket task needs, so the next wake failed with "Device memory low". Playback accepts only
  1–2 channel 16-bit PCM. It stages conversions in a reusable PSRAM buffer. Both sides must also
  share one sample rate, so media playback releases wake capture before it opens the bus. See
  [music playback](music-playback.md).
- MQTT desired-volume application checks the setter result and reports the retained configuration
  on failure. A source-verified build overlay for esp_codec_dev 1.5.7 propagates the selected
  codec/software-volume driver's exact error and only commits the dependency cache on success.
  It preserves software priority and no-codec software output. Other dependency API error paths
  remain outside this focused correction. Success does not establish hardware or acoustic success.
  Ordinary shadow reports contain no volume effect ID or applied desired version. See the
  [AIoT shadow contract](rodak-aiot-contract-v1.md#9-shadow-and-telemetry).
  Correlated MQTT volume effects use a separate `effects/receipt` publication and a bounded
  authority-scoped ledger. Real connection epochs travel through fragment assembly and the
  worker queue. The scope check and `ApplyVolume` share the MQTT service lock with cancellation.
  Receipt enqueue runs in the SDK custom-event callback to preserve SDK/service lock order.
  See [MQTT volume effects](mqtt-volume-effects.md) for the contract and host service tests.
- `LightService` shares one atomic patch path between Smart UI setters and MQTT. A driver error
  retains accepted configuration/revision, updates availability/error, and leaves hardware
  application unverified. Correlated MQTT light patches carry actual discovered IDs, reuse the
  authenticated epoch/SDK receipt boundary, and keep 64 recent outcomes plus a monotonic
  authority version watermark. Only requested fields execute. `tests/light_service` and the
  extended real MQTT service target compile production light/board adapter code with SDK fakes.
  See [MQTT light effects](mqtt-light-effects.md). LCD backlight remains a separate local service.
- Voice wake monitoring uses local MultiNet without a cloud connection. A wake match takes exclusive
  audio focus and opens one Rodak WebSocket session. Every non-terminal reply drains TTS and starts
  the next input turn on that same session. When the user says “再见”, the session receives
  `session.end`. Thirty seconds of follow-up silence, errors, or a connection/listening watchdog
  disconnect the session and re-arm local monitoring. That watchdog does not stop active TTS
  playback. See [Voice assistant integration](voice-assistant.md) and the
  [realtime voice v1 contract](rodak-realtime-voice-contract-v1.md).
- The `assistant_io` task decodes TTS frames into `VoicePlaybackQueue` (at most 50 frames, about
  3 s). A separate `assistant_play` task (core 1, priority 5, 6 KiB PSRAM stack) writes them to the
  codec. The I/O task thus never blocks on the speaker, and uplink frames stay fresh for barge-in.
  Wake monitoring runs a synchronous ESP-SR AEC and AGC in front of MultiNet and plays a short
  chime after a match. See [wake word evaluation](voice-wake-evaluation.md).
- `VoiceAssistantService` keeps its three header-only, lock-free value collaborators:
  `voice_assistant_audio_codec.h` (audio codec), `voice_playback_buffer.h` (playback queue,
  drain deadline, end-pending and clear fence) and `voice_display_state.h` (display and caption
  state). They add no lock, no heap allocation and no source file. The service still owns every
  lock and task.
- `RodakRealtimeVoiceTransport` holds three `SemaphoreHandle_t` locks: the leaf `mutex_` (state and
  the frame path), `client_mutex_`, and `open_mutex_`. Earlier cleanup folded `frame_mutex_` into
  `mutex_` after checking the locked `esp_websocket_client` 1.8.0 synchronous callback lock edges.
  `client_mutex_` and `open_mutex_` stay separate to avoid an AB-BA deadlock with the SDK client
  lock. Pure transport state lives in the header-only `realtime_voice_transport_state.h`.
- The MQTT command `voice.announce` asks for a playback-only voice session.
  [Announce admission](#server-initiated-announce-admission) describes local admission and the
  session start. The firmware registers no MCP tools. See
  [realtime voice §8](rodak-realtime-voice-contract-v1.md#8-server-initiated-announce).
- `WiFiConfig` stores WiFi credentials in NVS. Auto-connect starts after PhoneSystem is up, so it does not block UI boot.
- MotionService exposes a stable app-facing motion API. The BigSmart QMI8658 adapter samples over the shared Board Manager I2C peripheral in a background task. Thus apps never perform I2C work in the LVGL thread.
- UnifiedMqttService consumes Rodak bootstrap credentials, reports device state, and routes OTA
  notifications. OtaUpdateService stages and verifies the main image on SD. The separate factory
  Recovery project is the only runtime allowed to rewrite `ota_0`.
  With USB server trust, MQTT uses MQTTS with the fixed expected server name, and OTA Bearer
  requests remain on the pinned HTTPS origin. The separate Appearance publisher signature/origin
  approval is never granted or rewritten by network discovery.
- Ordinary command ACKs and camera/display sidebands retain the original MQTT generation, epoch
  and ACK topic. Their bounded queue drains in the SDK user-event callback with direct QoS 0
  publish, without storing an outbox item. Epoch changes discard queued results and late callbacks.
  A separate operation mutex serializes stream Start/Stop/signaling, while connection changes
  revoke instance leases and defer peer cleanup outside MQTT callbacks. A latest-64 authority
  cache replays immutable command results. `RemoteInputController` owns bounded input queues and
  stream/control grants checked at final LVGL execution. `DisplayControlAckTracker` binds replies
  to an opaque peer instance. Admitted actions may finish. Eviction/reboot are outside the replay
  guarantee. See the [command result boundary](mqtt-command-semantics.md#command-results-and-replay-boundary).
- Shell preferences use the short-lived `shell` NVS namespace. Settings exposes explicit commit results so a failed save cannot be reported as successful.
- ButtonBindingService encodes Lock and Control Center as stable actions. Persisted `btnbind` values override compiled defaults.
- WakeOnLanService creates a UDP socket only for a user-requested wake, requires active WiFi, and
  leaves device-list persistence to the Wake app's versioned `wol/devices` NVS document.

### System work queue foundation

`SystemWorkQueue` (`components/rodakos_core/phone_os/system_work_queue.{h,cc}`) is a fixed-capacity background
queue. It has an internal lane with an internal-SRAM stack for work that touches NVS, flash, or
LwIP. It can also have an ordinary lane with a PSRAM stack for work that touches none of them.
It holds 16 pending items. The queue itself allocates nothing after `Start()`. Its lane tasks
are WithCaps tasks that `task-retirement` retires.

`Start()` creates the lane tasks only and does not prepare LwIP. A lane's first netconn or socket
call allocates its LwIP per-thread semaphore from internal RAM, and that call can fail on OOM.
The pinned ESP-IDF 6.0.2 `sys_thread_sem_init()` ignores a `pthread_setspecific()` failure, so
the semaphore can stay unregistered and LwIP leaks it. The queue does not fix that SDK behavior.
When a lane exits, it frees its registered semaphore on its own task with
`LWIP_NETCONN_THREAD_SEM_FREE()`, which does not allocate.

The queue never owns `WorkItem::context`. A rejected `Post` calls neither `run` nor `discard`,
so the caller keeps the context. After an accepted `Post`, the queue calls exactly one of `run`
or `discard` for the item. `Stop(kDrain)` runs the pending items that are due and discards the
delayed items that are not yet due. `Stop(kCancel)` discards every pending item. After `Stop`,
the queue cannot restart. A `Stop` that returns true fences the lanes and the `run` and
`discard` callbacks only. It does not fence calls that other tasks still have in progress.
Before the destructor runs, the owner must stop new calls from every task and wait until every
call in progress returns.

The default firmware does not compile this unit: `components/rodakos_core/CMakeLists.txt` leaves
`system_work_queue.cc` out of its sources, no production code includes the header, and `main.cc`
creates no queue. The queue never started a lane in production, so removing the registration frees
no task stack and no internal SRAM. Restoring the registration requires a new ESP-IDF build and
the internal SRAM gate. Moving an existing service onto a lane is a separate, unapproved
migration. Such a migration needs its own task stack, internal SRAM, and device evidence. `tests/system_work_queue/` covers the queue on the host. See its
[README](../tests/system_work_queue/README.md) for the scenarios, the negative controls, and the
limits of the host model.

### Background busy gates

Appearance downloads and Inbox sync are background cloud work. They yield to the owners of
internal DMA SRAM and exclusive hardware. `resource_arbiter.h` defines these owners and the
one-way yield policy. Appearance yields to OTA, the voice session (focus, transport, and
recorder), the remote screen stream, and the remote Camera stream. Inbox yields to the same
owners and also to an Appearance update. Appearance never yields to Inbox.

The shared `components/rodakos_core/phone_os/busy_gate_policy.h` header builds the two gates, and `main.cc` wires
them directly into `AppearanceService` and `InboxService`. Each gate polls the owners on the
consumer's own worker. It reads `OtaUpdateService::IsBusy()`,
`VoiceAssistantService::ObserveResources()`, and `ObserveLifecycle()` from the WebRTC Display
and Camera services. The Inbox gate also reads `AppearanceService::IsBusy()`. The Voice, Camera,
and Display snapshots are lock-free atomic loads, so a poll never waits on a lock that an owner
holds during its start, stop, or cleanup. An owner in transition, or an owner that reports an
unknown value, defers the consumer like an active owner.

These snapshots are observations only. Owners are sampled one after another, so the result is
not an atomic view across owners. A clear result reserves nothing, proves no task retirement or
SRAM recovery, and does not let any caller start a voice transport or a stream. Only the
Appearance and Inbox gates read the snapshots. No other operation is arbitrated through them.
`tests/resource_arbiter/` co-compiles `resource_arbiter.h` and `busy_gate_policy.h` against fake
owners and checks `main.cc`'s wiring. See its [README](../tests/resource_arbiter/README.md).

### Server-initiated announce admission

`voice.announce` uses local admission. The MQTT worker calls `VoiceAnnounceAdmission::Admit`.
It does not wait for credentials, TLS, the codec or the session. The command gets one ACK. The
ACK is `ok` when the `wake_notify` task accepts the record, or when the single latest-wins
deferred slot stores it while voice is busy. Otherwise the ACK reports `busy`. The existing
music rule, the urgent priority, `invalid_payload` and `voice_unavailable` are unchanged.

Admission stamps each record once with its announce sequence, its device monotonic time and the
binding epoch of the MQTT client that authenticated the command. The immediate, deferred and
retry paths carry that record unchanged. The record is discarded 30 s after admission if no
session has claimed it. The session start runs on `wake_notify`. It rechecks the 30 s claim
window and the binding at claim, during and after preparation, and before the open. The final
commit runs inside the cloud configuration lock, and only while the record's binding is still the
live, eligible binding. A rebind, an unbind or a token rejection of the current identity
therefore prevents a stale record from opening a session. Committed playback is not stopped
later because time passes.

A replayed `voice.announce` ACK goes only to the binding that admitted it. A replay across a
rebind fails closed with `command_result_unavailable`. Host tests in
`tests/voice_volume_service/` drive this admission against the real `VoiceAssistantService`.
The service state machine, admission and binding fence are host-verified. No device run of
the announce path has been recorded.

### MQTT dispatch and handlers

`UnifiedMqttService` remains the MQTT transport and authority owner. It owns the ESP-MQTT
client, the client generation, the connection epoch, the effect authority, the command ledger,
the binding-scoped replay table, topic selection and publication. Fragment reassembly and the
eight-item worker queue are unchanged. The outbound queue and the credential refresh backoff are
header-only, lock-free C++17 value types (`mqtt_outbound_queue.h`,
`mqtt_credential_refresh_backoff.h`) that the service drives under its existing locks. The domain
logic lives in a dispatch table and three handlers:

- `MqttDispatchTable` (`mqtt_dispatch_handler.{h,cc}`) holds up to two topic routes, four
  command routes and two connected hooks. Registration fails after the first `Start()`, so the
  worker reads the table without a lock. `ping` and `voice.announce` are built-in command routes
  that keep their literal request parsing. `main.cc` registers the Inbox `inbox/changed` topic
  route and a connected hook that requests an Inbox sync.
- `MqttOtaAppearanceHandler` holds the deferred OTA notification slot, the OTA progress binding
  and the Appearance desired and reported state.
- `MqttShadowEffectsHandler` holds the desired shadow domains (volume, light and voice
  identity), the volume and light effect ledgers, and the reported shadow and telemetry fields.
- `MqttStreamHandler` holds the Camera and screen-share stream leases, the `*.stream.*` commands,
  peer signaling, the remote-control gate, and the PC status sideband. Native peer commands live in
  `components/rodakos_cloud/phone_os/mqtt_stream_peer_commands.cc` (`RODAKOS_CLOUD_STREAM_PEERS=1`),
  compiled only when `rtc` is enabled (or BigSmart full wiring). Without it,
  `mqtt_stream_handler.cc` keeps the same class layout, runs scope/ledger/replay checks, and
  replies `*_stream_unavailable`.

Each entry path has its own gates:

- A topic route runs on the worker after the message matches the current client generation and
  connection epoch. It does not enter the command ledger, and the effect authority does not gate
  it. The built-in OTA and PC status topics use the same gate.
- A connected hook runs in `OnConnected()` after the client generation check and the topic
  subscription. It does not enter the command ledger or check the effect authority.
- Only command routes and stream commands pass the command context check (client generation and
  connection epoch), the effect authority check and command ledger admission before they run.
  Stream commands are matched before any route, so a route cannot shadow them.

The desired shadow is also checked against the generation, epoch and effect authority. It uses
the volume and light effect ledgers, not the command ledger.

Each module has its own lock boundary:

- `MqttDispatchTable` has no lock. Registration runs under the service's `lifecycle_mutex_`,
  and the first `Start()` seals the table. After that, the worker and the SDK callbacks read it
  without a lock.
- `MqttOtaAppearanceHandler` borrows `mqtt_mutex_` only for the deferred OTA slot. Its shadow
  report flag is an atomic, and the Appearance pointer is set before `Start()`.
- `MqttShadowEffectsHandler` holds no mutex reference. Desired parsing, the desired domains, the
  shadow report and telemetry run on the worker without a lock. The service holds `mqtt_mutex_`
  while it calls the effect apply and the effect authority reset.
- `MqttStreamHandler` borrows `mqtt_mutex_` as its state lock for the leases and the control
  gate samples. It also owns `stream_operation_mutex_`, which moved from `UnifiedMqttService`.

The split therefore adds no lock, task or outbox, and it does not change the lock order, task
stacks or boot order. `mqtt_stream_handler.h` documents the lock-order edges.
`tests/mqtt_dispatch/` links the complete service, the dispatch table and the three handlers
against the shared MQTT host fakes. Its [README](../tests/mqtt_dispatch/README.md) states which
modules it tests directly and which suites cover the others. The split is a host-verified
refactor. It is not new device evidence for MQTT, OTA, streams or effects.

### Video and voice task retirement

The five Camera Preview/JPEG, Display JPEG and Camera/Display peer task paths use
`task-retirement.{h,cc}`. A bounded, lazily allocated PSRAM registry owns numeric
owner/generation records. Each Start reserves a record before creating its WithCaps
task. The common entry waits for handle publication before entering the service.
Business cleanup and the complete return of callbacks/local destructors are separate
states. Stop captures one exact generation and joins outside service locks, allowing
a callback destructor to start a replacement without making the old Stop wait for it.
Creation failure preserves the previous ticket. Shutdown closes admission and drains
all generations before releasing service state.

The external reaper calls the pinned IDF `vTaskDeleteWithCaps` path, which suspends the
worker, waits for all cores to leave it, then frees its TCB/stack. A periodic call in
the permanent main loop also reclaims autonomous peer failures. It does not create
an exit-time cleanup task or allocate a retirement record at exit. This is not a
deadline, zero-cost or whole-device OOM guarantee. The 031 source also uses this registry
for Assistant I/O, frontend Capture and wake supervisor. Ordinary voice Deinit remains
restartable. Only service destruction closes and drains its owner. Capture returns through
its vector destructors before retirement, Assistant closes its transport before joining,
and Wake coalesces Stop/Disable/Deinit completion by operation epoch. AFE `fetch` keeps its
existing external task removal, and wake notification keeps its ordinary internal stack.
See [030 video contract](task-retirement.md) and [031 voice contract](voice-task-retirement.md).
The 032 diagnostic is compiled only with `RODAKOS_RELEASE_TESTS=ON`. It admits a canonical
request ID into one accepting/pending/executing slot. The permanent internal-stack main task
calls Wake Deinit, observes task-name absence without reinitializing Wake, then attempts one
Wake Start. Listening with all three workers and idle cycles have different result categories.
Callbacks run outside the slot mutex. Busy checks and serial-write blocking do not arbitrate
UI/MQTT operations globally. The ordinary OFF ELF excludes the TU, hooks, command and fault
markers. Test-flavor device observations and ordinary restoration have separate identities in
[032 evidence](ota-release-readiness.md#2026-10-08-voice-lifecycle-diagnostic-and-restoration-032).
Independent review records one idle and three Listening cycles on the test image, followed by
ordinary OFF guarded boot and one voice-session stop/rearm window. The latter does not execute
the absent lifecycle diagnostic. Physical full-resource recovery and production gates remain open.

033 keeps that retirement and diagnostic contract. The audited `mn5q8_cn` model alone owns
its command registry. AFE classifies post-`fetch` cancellation under the lifecycle mutex and
continues draining outstanding feed before exit. Current errors still invalidate continuity.
Credential refresh runs sequential noinline exchange/parse/persist stages (and pairing only
under the existing gate), with shorter NVS-key temporary lifetimes on the same internal
`wake_notify` task. Final ELF frame reductions are separate from runtime headroom. See
[033 evidence](ota-release-readiness.md#2026-10-08-voice-health-and-credential-refresh-033).

034 gates current AFE `fetch` on one complete output frame using successful SDK output
bytes. Credits remain a conservative lower bound after a transient read failure. A
ledger of four uncertain frames, a zero feed with uncertain inventory, or a malformed
nonzero feed/credit overflow triggers quiescent buffer/VAD resynchronization while
outstanding feed leases can still drain. Input epochs fence old reads and local tails.
Raw and AFE diagnostic gaps stay distinct. DSP residual state stays intact.
Only terminal recorder failure ends Running, and Assistant cleanup rechecks both
interaction and transport generations. The locked phase-only getter is observational.
Existing admission and wake-generation checks remain authoritative. See
[034 evidence](ota-release-readiness.md#2026-10-08-afe-output-readiness-and-voice-recovery-034).

`VoiceAudioFrontend` exposes `SubmitAnnounceWork` for production `voice.announce` tickets on its
single `wake_notify` internal-stack worker. On-demand PSRAM diagnostic clip storage
(`VoiceDiagnosticAudioBuffer`) and wake-evaluation stats (`VoiceWakeEvaluator`) stay in dedicated
collaborators.

`OtaUpdateService` runs one report attempt per task and exits immediately. It drives 2 s–30 s
exponential backoff through its static FreeRTOS timer (`ota_state_retry` executes inline without
spawning a nested `ota_report` task), so no 6 KiB internal stack stays allocated across weak-network
sleeps. Deep TLS `RefreshCloudConfig()` calls route through `RunOnInternalWorkTask()` to the
`app_main` stack.

### Internal work slots

Flash and NVS access disables the cache, so a task with a PSRAM stack must not run it.
`components/rodakos_core/phone_os/internal_work_slot.{h,cc}` hands such work to `app_main` through one slot per
service. `app_main` binds all three slots before the UI, serial, or MQTT can reach these
services. A submission borrows the caller's function and context and allocates nothing. The
caller waits until `app_main` runs the work. If a PSRAM-stack caller finds no bound task,
the hand-over returns false and runs nothing. The work never runs on the PSRAM stack.

- `OtaUpdateService` owns an `InternalWorkSlot`. Several OTA tasks can submit, so the slot
  has a submit lock and a slot lock and stays 20 bytes.
- `LanOnboardingService` and `SetupQrScanService` each own a `SingleSubmitterWorkSlot`. Their
  `busy_` single-flight already admits one worker, so the slot keeps the one hand-over mutex
  the service had before. Every `std::mutex` is a FreeRTOS mutex that the constructor
  allocates in internal RAM. The slot is 16 bytes. A submission that finds a hand-over
  pending or running is refused: it runs nothing, changes nothing and sends no notification.
  The target marks completion in the submitter's stack request and notifies under the same
  lock. The waiter accepts only that mark, so a stray wake-up is ignored. A later request in
  the free slot cannot hide or take an earlier completion.

- The LAN first-setup worker hands over its identity preparation and its trust save. A refused
  hand-over displays "设备内部任务未就绪，请稍后重试". It does not count toward the entry lockout.
- The setup-QR worker hands over the configuration read that sets `will_restart` and the save
  transaction. A refused hand-over writes nothing and reports `qr_storage_failed`.
- `busy_` single-flight and the cancel generation are unchanged. A cancelled job still finishes
  a hand-over that has started, but it publishes nothing to the snapshot.
- A hand-over that is posted but not yet pumped when its job is cancelled still completes, so
  the borrowed request lives until the same ticket marks it done. The work checks the generation
  first: a cancelled LAN job prepares no identity and does not probe the server, and a
  cancelled QR preview skips the configuration read. LAN failure counting, `locked_until_ms`
  and the failure snapshot are decided under the service lock in one generation check, and
  `Cancel()` advances the generation under the same lock, so a cancelled attempt never counts
  toward the lockout of the next one.
- An approved QR save and a LAN trust save after Rodak accepted `/trust` still complete when
  cancelled before they pump. Cancel only suppresses the old result. A storage transaction that
  started is never partly undone, and a changed bootstrap URL still restarts once.
- The settings overlay starts a scan once when it opens. If the service refuses that start because
  a cancelled scan is still retiring, it publishes the generic `kFailed` state with its "重新扫码"
  button after the old job exits, unless another scan or Cancel came first. The service wipes raw
  QR text right after parsing. It wipes a discarded password explicitly.
- The main loop has one `PumpInternalWork()`. It runs at most one hand-over per slot, in the
  fixed order OTA, LAN, QR. It runs once per 1 s tick and again on each notification that ends
  the tick wait early. Idle waiting and local OTA confirmation are unchanged.

`tests/ota_security` covers `InternalWorkSlot`. `tests/lan_trust_setup` covers
`SingleSubmitterWorkSlot`: refusal while unbound, pending or running, stray wake-ups, a waiter
destroyed as soon as it returns, and a new request admitted before an earlier waiter has seen its
completion. It also runs the real LAN and QR services over WithCaps PSRAM-stack tasks. These
tests cover an unbound slot, a cancel during a hand-over, and a cancel after the hand-over is
posted but before it is pumped. They also cover three slots posting together and the pump order
in `main.cc` for LF and CRLF checkouts. These are host results only.

### Deferred serial and Camera navigation

`PhoneNavigation` owns one `DeferredNavigation` ring: four pending canonical IDs in
PSRAM and a permanent 30 ms LVGL timer created during `PhoneSystem::Start()`. Serial
app-start registration follows successful startup. Serial `RequestLaunch` resolves
aliases without a temporary normalized string and enqueues without taking the LVGL
lock or allocating a per-request async object. Camera Back/Home uses `RequestHome`
and displays a retry toast on rejection. Other apps and async paths are unchanged.

The timer executes at most one request per callback. Admission is distinct from app
completion, and the timer period is not a completion deadline. Shutdown revokes
admission, cancels pending callbacks once and synchronizes with LVGL before app state
is destroyed. The app host restores its transition flag with RAII and reports
factory/preallocation or successfully cleaned partial `OnCreate` failures. Unknown
lifecycle exceptions and teardown failures abort rather than continue with possibly
dangling timer userdata. Completion-notification exceptions are isolated without
replay. Startup timer allocation still has LVGL's configured malloc-assert boundary.
Arbitrary app rollback or UI OOM recovery is not established.

`tests/navigation_ui` compiles the actual System, Navigation, Registry, Host,
CameraApp and PhoneUi against real LVGL. Its 12 cases include three child-process
marker/SIGABRT checks for unsafe lifecycle failures. Current run identities and results
are recorded in the test README and 030 contract.
Camera hardware, audio focus, Shell and Home content remain fixtures. These cases
do not establish the cause of the earlier 028 Home enqueue failure or a 030 device
result. See [serial app start](serial-provisioning.md#030-bounded-navigation-admission)
and [navigation host coverage](../tests/navigation_ui/README.md).

## Related Docs

- [Firmware build and flash](firmware-download.md)
- [BigSmart WebRTC peer integration](esp-peer-integration.md)
- [Appearance verification](appearance-verification.md)
- [Theme store design](theme-store-design.md)
- [Project roadmap](roadmap.md)
- [OpenOS comparison and design decisions](openos-comparison.md)
- [Home layout and folder design](home-layout-design.md)
- [Rodak AIoT v1 contract](rodak-aiot-contract-v1.md), [MQTT command semantics](mqtt-command-semantics.md),
  [AIoT implementation notes](aiot-implementation-notes.md), [machine-readable contract](../contracts/rodak-aiot/v1/README.md)
- [Rodak realtime voice v1 contract](rodak-realtime-voice-contract-v1.md), [machine-readable contract](../contracts/rodak-realtime-voice/v1/README.md)
- [Voice assistant integration](voice-assistant.md)
- [Voice task retirement and software evidence](voice-task-retirement.md)
- [Serial provisioning](serial-provisioning.md)
- [LAN first setup without USB](lan-onboarding-design.md)
- [Wake word evaluation](voice-wake-evaluation.md)
- [Video task retirement and deferred navigation](task-retirement.md)
- [Rodak MQTT and SD Recovery OTA](mqtt-ota-sd-recovery.md)
- [Troubleshooting](../TROUBLESHOOTING.md)
