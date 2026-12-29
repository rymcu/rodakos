# BigSmart LVGL Simulator

[简体中文](../../../tools/simulator/README.md)

The device firmware and the host simulator compile the same RodakOS app sources. The website compiles the host target to WebAssembly and runs it directly in the browser. Blender reads the frame-by-frame display textures and LED timeline exported by the simulator. After UI updates, you can replay a saved gesture track while keeping the original camera motion, lighting, and assembly animation.

## Run the Website First

Run these commands from the repository root with Node.js 24 and pnpm 12. Install the site dependencies before the first run.

```powershell
pnpm --dir site install --frozen-lockfile
pnpm --dir site dev
```

Open `/simulator/` or `/#bigsmart` at the printed local URL. The site includes the prebuilt [simulator assets](../../../site/public/simulator/) and [V6 assembly](../../../site/public/hardware/bigsmart-v6.glb), so previews need no physical board and no local Blender installation. When WebGL is unavailable, the viewer switches to a flat 2D screen.

- **Touch and orbit**. Click, swipe, or hold inside the display, drag the shell to rotate the model, and scroll or pinch to zoom. Zoom LCD enlarges the display on small screens. Swipe left on Home to view page two, and swipe down from the top edge to open Control Center.
- **Hardware keys**. From left to right, the three buttons are Power, BOOT, and IO10. Power toggles simulated display sleep. By default, a BOOT single click returns to Home, while IO10 toggles Control Center on single click, opens Smart on double click, and locks the screen on long press. BOOT and IO10 use the bindings for the current session. The 3D model and the 2D view both use a 300 ms double-click interval. A long press takes effect after 2 seconds, before you release the key.
- **Internal parts**. Inside hides the rear shell and its M3 fasteners. Explode separates the assembly layers along their promo offsets. Tap an exposed main board, keypad board, camera, battery, or speaker, or select its button below to inspect it individually. Switching views preserves the running app state.
- **Recording and replay**. Camera demo replays a [browser recording](../../../tools/simulator/examples/camera-gallery.json). You can also choose a duration, record a new session, and download a Blender ZIP archive or `gestures.json`. Starting a recording creates a clean session on Home while keeping the current theme, LED color, and model pose. Recordings capture the LCD, input events, and RGB LED state, while the Blender scene controls the external camera path.
- **Factory reset**. In Settings, select Factory reset, select Continue, and hold IO10 for 2 seconds. The simulator clears Wi-Fi settings and key bindings and restores the default theme and LED state. The virtual SD card keeps photos, recording entries, and other files across the restart. Browser recording and command-line replay continue on the same timeline.

## Export an Offline HTML Page

Run `pnpm --dir site pack:simulator`, then open `build/simulator/BigSmart-LVGL.html` directly in a browser. The script bundles the Vue viewer component, 3D model, WASM binary, icons, and demo track into one self-contained file for offline interaction and recording. Rebuild this snapshot after updating the model or firmware UI.

## Rebuild the C++ UI

The website reads `site/public/simulator/version.json` to locate the matching module and WASM binary. `--check` checks the SHA-256 digest of the UI sources, port layer, fonts, sample photos, LVGL lock entry, overlays, and static output without an embedded toolchain.

```powershell
.\tools\simulator\build.ps1 -Check
```

Compilation requires `managed_components/lvgl__lvgl` (version 9.3.0) from the BigSmart build. If that directory is absent, configure BigSmart with ESP-IDF 6.0.2 as described in the [root README](../README.md#build) and run `idf.py reconfigure`. Do not substitute another global LVGL version.

On Windows, run the PowerShell wrapper from the repository root. It uses WSL Debian by default, or another distribution via `-Distro`. WSL requires Python 3.10+, CMake 3.20+, Ninja, a C++20 GCC or Clang compiler, Emscripten, and Node.js. The builder prefers an active `emcmake` on `PATH` and also detects `~/emsdk` or `~/.cache/rodakos-simulator/compiler`. Tested environments use Emscripten 4.0.21, GCC 14, Node.js 22.14+ (`--experimental-strip-types`), and Node.js 24 for the site.

```powershell
# Build both native and web targets and compare app states and framebuffers
.\tools\simulator\build.ps1 -Native
# Watch firmware UI files alongside pnpm dev during local development
.\tools\simulator\build.ps1 -Watch
```

On Linux or inside WSL, activate Emscripten and run `tools/simulator/build.py` directly. With `--cache`, each checkout gets a separate build directory based on its root path. You can also specify a directory with `--out`. The build stops if the directory contains a CMake configuration from another checkout. Both `--watch` and `--check` include `.inc` files such as the lunar calendar table.

```bash
python3 tools/simulator/build.py --cache --native
python3 tools/simulator/build.py --cache --watch
python3 tools/simulator/build.py --check
```

The build script replaces the site bundle and updates `version.json` only after all tests pass. During `nuxt dev`, a visible tab detects the new build, restarts the simulator, and reopens the active app. Hot reloads keep the theme and LED state while resetting virtual storage, forms, and navigation history. Active recordings and replays defer hot reloads until idle. Redeploy the static site to publish updated WASM assets.

## Application and Peripheral Boundaries

`tools/simulator/CMakeLists.txt` compiles the built-in apps from `rodakos_modules/rodakos_apps/apps` through `RegisterRodakBuiltInApps`. Both native and browser targets share `PhoneSystem`, `PhoneShell`, navigation, widgets, and fonts, rendering 320 × 240 pixels in RGB565. `tools/simulator/port/` provides a single-threaded virtual clock and simulated peripherals. The web page requests no camera, microphone, serial, or local disk permissions.

| Applications | Simulated Behavior and Boundaries |
| --- | --- |
| Home, Settings, Themes | Swipes, paging, theme presets, button bindings, brightness, factory reset, and Control Center. Reset, OTA, and USB actions never touch physical hardware. |
| Clock, Calendar | Recordings start from a fixed timestamp and advance on the virtual clock for deterministic time and calendar views. |
| Camera, Photos, Files | Camera cycles through three sample renders from the V6 scene. The shutter writes JPEGs into virtual session storage for Photos and Files. |
| Gyro, System | Orbiting the 3D model updates the virtual IMU attitude. Battery, chip, and storage figures report simulated constants rather than hardware measurements. |
| Music, Recorder | Simulates track entries, playback progress, and recording timers without opening audio hardware or real audio streams. |
| Assistant, Messages | Demonstrates turn phases, reply captions, LED effects, and local inbox actions without speech recognition, cloud accounts, or push transport. |
| Smart, Wake | Synchronizes the board RGB LED with the 3D shell and landing controls. Network actions run against local adapters and send no LAN packets. |

When adding a new built-in app, register it in the production app directory and registry first. Add any missing service stubs under `tools/simulator/port/`, update the expected app list and interaction assertions in `tools/simulator/test.mjs`, and run the dual-target build. Compile only portable host services and keep ESP-IDF drivers and permanent RTOS workers out of the browser bundle.

## Attach Recordings to Blender

`tools/simulator/blender/attach.py` looks for the V6 promo scenes in `../BigSmart-Open/enclosure/v6_parametric/out/promo` by default and locates the Blender binary automatically (tested with Blender 5.3.1). Override those paths with `--promo` and `--blender`. `--out` must name a new directory so the original promo scenes remain untouched.

```powershell
# Keep the original PNG frames from a downloaded ZIP archive
python tools/simulator/blender/attach.py "$HOME\Downloads\RodakOS-LCD-150f.zip" --out build/simulator/take-01

# Replay an example track with the current WASM build and create a Blender project
python tools/simulator/blender/attach.py tools/simulator/examples/camera-gallery.json --out build/simulator/camera

# Render only the LCD PNG sequence without installing Blender
node tools/simulator/replay.mjs tools/simulator/examples/camera-gallery.json build/simulator/lcd-only

# Attach the 24-second Assistant, Smart, and Clock demo to the vertical exploded scene
python tools/simulator/blender/attach.py tools/simulator/examples/vertical-24s.json --out build/simulator/vertical
```

Open `BigSmart-LVGL.blend` in the output directory and play the timeline in Material Preview or Rendered mode. Keep `lcd/` and `gestures.json` alongside the `.blend` file when copying the folder. Display textures use relative paths and preserve the original promo lighting keyframes. Tracks containing `cues` add app-switch timeline markers and drive the front-shell and LED-chip emission nodes.

Run `tools/simulator/blender/verify.py` in Blender in background mode. The script checks relative paths, frame indices, app markers, and LED colors for each frame.

```powershell
blender -b --factory-startup -noaudio -Y --python-exit-code 1 -P tools/simulator/blender/verify.py -- build/simulator/camera/BigSmart-LVGL.blend
```

| Duration | Frames at 30 fps | Blender Template and Frame Range |
| --- | ---: | --- |
| 5 s | 150 | Frames 30–179 of `bigsmart_v6_vertical_24s.blend`, 1080 × 1080 close-up |
| 14 s | 420 | `bigsmart_v6_vertical_9x16.blend`, full vertical cut |
| 16 s | 480 | `bigsmart_v6_promo.blend`, full horizontal cut |
| 24 s | 720 | `bigsmart_v6_vertical_24s.blend`, full vertical cut with exploded view |

Importing a JSON or ZIP file in the browser always replays the input events on the current WASM build. Passing a ZIP or PNG directory on the command line keeps its stored PNG frames by default unless you pass `--replay`. The parser also accepts legacy `BigSmart-LCD/1` tracks. If you still touch the screen at the end of a recording, the simulator releases the last contact in the final frame. Replay also releases the contact on older tracks that omit this event. Review replays after UI layout changes because recorded coordinates can hit different widgets. Never type real passwords or account secrets while recording because gesture tracks store every touch and key press.

You can also import the [24-second vertical track](../../../tools/simulator/examples/vertical-24s.json) in the browser. It demonstrates Assistant states and Smart LED colors first, holds during the side, rear, and exploded camera cuts, and finishes on Clock and Home. Recordings contain no audio track.

`RodakOS-LCD/2` stores an array of `[x, y, op]` events per frame. `tools/simulator/web/player.ts` defines the operation codes and value bounds. When you open an app, the player uses `apps` to map its recorded index to a stable app ID. `cues` records `[zero_based_frame, app_id, rgb_int]` transitions generated during replay, and PNG files start at `lcd/scr_0001.png`.

## Update the 3D Assembly

Run these commands from the repository root after adjusting `$blender` and `$promo` for your machine. Blender exports the model in a separate process and leaves open scenes unchanged.

```powershell
$blender = "C:\Program Files\Blender Foundation\Blender 5.3\blender.exe"
$promo = "..\BigSmart-Open\enclosure\v6_parametric\out\promo"
& $blender -b --factory-startup -noaudio -Y --python-exit-code 1 "$promo\bigsmart_v6_vertical_24s.blend" -P tools/simulator/blender/export_assembly.py
pnpm --dir site pack:assembly
pnpm --dir site test:simulator
```

The exporter reads assembled transforms, LCD UVs, materials, and evaluated meshes at frame 45, and reads exploded layer offsets at frame 529. The current V6 assembly contains 16 layer groups, 81 meshes, and 339,550 triangles. `site/tests/assembly.test.mjs` checks the camera lens, speaker cone, three switches, and nine LCD UV sample points. If `build/simulator/assembly/assembly.json` is present, the test also checks the bounds, materials, triangle counts, and offsets of each mesh.

To refresh the virtual camera sample photos, run background Blender on `bigsmart_v6_promo.blend` with `tools/simulator/blender/render_samples.py`. That script updates the three JPEGs under `tools/simulator/samples/`, after which you can rebuild the simulator to refresh `site/public/simulator/`.
