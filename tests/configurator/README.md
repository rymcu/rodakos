# Configurator Host Tests

`tests/configurator/test_configurator.py` exercises `tools/configurator/` (`model.py`, `product_io.py`, `builder.py`, and `server.py`).

## What This Suite Proves

- Board, declarative product, partition CSV hex slot capacity, and single-owner managed dependency pin discovery match the live repository manifests.
- Stage A prerequisite rules, chip hardware/manifest restrictions (`esp32`, `esp32c3`, `esp32s3`), Stage B Kconfig owner rules, capability gates (including `battery=true`), and the 16 built-in `PhoneApp` trimming matrix match `CMakeLists.txt`, `tools/generate_product_compose.py`, and `rodakos_modules/rodakos_apps/apps/app_features.h`.
- Saving a declarative product writes a `product.json` accepted by `tools/generate_product_compose.py`, preserves existing C++ user sources, and blocks path traversal.
- The localhost HTTP + SSE server serves static workbench assets (including the vendored `Three.js` ES module graph and 3D `.glb` models without `node_modules`), enforces same-origin protection on `POST` endpoints, blocks static path traversal, streams real `ValidateOnly` PowerShell checks, and parses compiled `rodakos.bin` / `project_description.json` build artifacts.

## What This Suite Does Not Prove

- It does not flash hardware or replace a full ESP-IDF 6.0.2 target firmware compilation and physical boot verification on ESP32 / ESP32-C3 / ESP32-S3 hardware.

## Running the regression checks

Run the Python tests from the repository root with `python -m unittest discover -s tests/configurator`.
These include checks for preview and validation without product writes, build metadata, and stale firmware rejection.

For browser checks, start a local Studio with the example products and open its printed URL in a fresh Playwright CLI session.
The example assumes the default port is available.

```powershell
playwright-cli open http://127.0.0.1:8765/
playwright-cli run-code --filename=tests/configurator/ui_smoke.js
playwright-cli close
```

The browser script intercepts save, build and device requests. It exercises the actual evaluation and
product preview endpoints, simulates delayed responses and an old image, and checks keyboard navigation,
GPIO errors and step markers, draft restore after reload (including multi-draft isolation and write-failure recovery), the single PSRAM source, the dependency graph, and a 390 px viewport. Playwright is only needed for this check.
