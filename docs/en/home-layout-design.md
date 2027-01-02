# Home Layout and Folder Design

> Language: [简体中文](../home-layout-design.md) | **English**

Status: active-plus-neighbors page residency is implemented in `rodakos_modules/rodakos_apps/apps/home/`. Pure policy unit tests and the production `HomeApp` host LVGL suite pass. Multi-page hardware swipes, physical touch readability, and embedded out-of-memory recovery remain open hardware gates.

Home projects a persisted layout onto `4×3` LVGL `tileview` pages and supports single-level folder browsing. It provides draft-based root and folder editing without a dynamic script runtime or weakened app lifecycle. For the `1×1 / 2×1 / 2×2` app-declared widget runtime and compact `v:2` tuple layout specification, see [Home Bento V2 App-Declared Widget Architecture Design](home-bento-widget-design.md).

## Data Contract

Home stores one versioned JSON document in NVS namespace `home` under key `layout`:

```json
{
  "v": 1,
  "rev": 4,
  "items": [
    { "type": "app", "id": "settings" },
    {
      "type": "folder",
      "id": "f_7a31c4e2",
      "name": "Tools",
      "apps": ["files", "gyro", "system"]
    }
  ]
}
```

- Root items stay dense and ordered. Home computes page and slot indices on the fly and never persists coordinates.
- `rev` starts at zero. User saves serialize the next revision, advancing the live RAM revision only after NVS returns `kSaved`. Registry reconciliation and app-ID migration neither bump `rev` nor write NVS. Explicitly resetting an exhausted `UINT32_MAX` counter starts a new baseline at zero.
- App entries store canonical descriptor IDs only—never titles, aliases, glyph codes, or colors.
- Folders cannot nest and hold at most 12 apps.
- Folder IDs combine `f_` with eight random lowercase hex digits and stay unique per document.
- Folder names use valid UTF-8 up to 24 bytes. Label elision never splits multi-byte UTF-8 sequences.
- Home prunes empty folders automatically while preserving single-app folders created intentionally by the user.

## Storage Rules

- Reject payloads larger than 3,072 B before JSON parsing so NVS stays a compact settings store.
- Open a short-lived `Settings("home", true)` handle and require both `SetString()` and explicit `Commit()` to succeed.
- Validate and serialize candidate layouts before writing, swapping the live RAM model only after `kSaved`.
- Compare current NVS contents against the exact load-time snapshot before writing (compare-and-swap) and verify matching session revisions. Any conflict freezes further writes for that Home session rather than overwriting newer data.
- `nvs_set_str()` may write flash even when `Commit()` returns an indeterminate error. Uncertain write or commit results therefore freeze the session for next-load reconciliation instead of claiming rollback.
- Editing and paging never write flash: root moves, folder create/rename/dissolve, and member moves mutate one shared RAM draft. Only the outermost **Done** triggers a single guarded save, while **Cancel** or a repeated Home press discards the draft with zero writes.
- Unknown future schema versions stay read-only so OTA rollbacks cannot overwrite newer layouts.
- Malformed current-schema JSON requires an explicit reset, while wrong-type NVS keys, oversized blobs, unknown versions, and storage I/O failures stay read-only.

## Registry Reconciliation

At Home startup, reconciliation aligns the loaded layout against `ListHomeApps()` by exact descriptor ID:

1. Keep the first occurrence of each currently visible app ID.
2. Drop missing, duplicate, and currently hidden app IDs.
3. Prune empty folders and dissolve duplicate folder IDs in place without losing valid member apps.
4. Spill folder members past the 12-app cap back to the root immediately after that folder in member order.
5. Append newly registered visible apps in registry order.
6. Hold reconciled layouts in RAM until the user saves an edit, avoiding flash writes on firmware upgrades.

Under Architecture V2.1–V2.3 (`rodakos_modules/rodakos_apps/apps/app_features.h` and `rodakos_modules/rodakos_apps/apps/built_in_apps.cc`), Stage A features and Stage B `CONFIG_RODAKOS_APP_*` Kconfig leaves decide which optional apps compile and register. Hidden `home` and `settings` always compile. The 14 visible apps (`clock`, `calendar`, `system`, `smart`, `wol`, `messages`, `photos`, `files`, `camera`, `gyro`, `music`, `recorder`, `assistant`, and `themes`) compile when their required features and Kconfig leaves are enabled. Full BigSmart builds register 15 visible built-in apps, while trimmed builds prune absent app IDs in RAM without writing NVS.

App aliases never trigger implicit NVS migrations. Explicit renames follow the acyclic `kHomeAppIdMigrations` graph to terminal IDs before deduplication, ignoring cycles or conflicting sources.

## Capacity and UI

- Managed layouts span up to eight pages of 12 root slots (96 slots total).
- When more than 96 root items exist, slot 96 turns into a read-only `All Apps` tile exposing items 96 onward with an overflow count.
- Open folder views mount inside the Home body container rather than `lv_layer_top()`, keeping Shell overlays authoritative.
- Long-pressing a root app or folder enters Arrange mode: previous/next buttons reorder the draft, **Done** commits once, and **Cancel** or Home discards changes.
- Arrange mode supports creating, renaming, and dissolving folders plus moving apps between root and non-full folders within one draft.
- `All Apps` stays read-only, and root items cannot cross the synthetic overflow boundary.
- Tile touch handlers record press origin and cancel both tap-open and long-press Arrange after 10 px of pointer travel, even on single-page or edge tiles. Long-presses suppress app launch on finger release.
- Active page index lives in module-level RAM across `HomeApp` recreations and theme rebuilds, clamps on layout shrink, and resets on reboot without writing NVS.
- Every projected page keeps an empty LVGL tile shell so `tileview` geometry and page indices never shift mid-swipe. Only the active page and its immediate left and right neighbors populate child grids, buttons, icons, and labels (one to three resident child trees).
- Population runs active page first, then previous, then next. On scroll end, an async LVGL refresh frees far-page child trees before populating incoming neighbors.
- While async refresh is pending, `tileview` enables swipe directions only toward already populated neighbors, and teardown cancels pending callbacks before widget destruction.
- Window refreshes and final overlay setup log resident/total pages plus internal SRAM `free` and `largest` blocks.
- Tile colors come from `PhoneAppCategory` and `PhoneAppIconTint` palette slots (see [Home Icon Visual Refresh](icon-visual-refresh.md)). Battery state stays in the Shell status bar and Device Cloud telemetry rather than NVS layout JSON.

## Implementation Record

All four original delivery stages are complete in source (remaining hardware qualification lives in the [Roadmap](roadmap.md)):

1. Pure model types, strict `cJSON` codec, registry reconciliation, guarded NVS store, read-only folders, and eight-page `All Apps` overflow.
2. RAM page-anchor restoration, typed root keys, adjacent draft reordering, and guarded save/cancel flows.
3. Folder create/rename/dissolve and cross-container member moves under single-save draft semantics.
4. Persistent tile shells, active-plus-neighbors widget residency, async far-page release, direction locking, teardown cancellation, and SRAM telemetry.

## Validation Boundary

- Pure model tests cover one to eight pages, clamped inputs, the three-page residency cap, and active/previous/next population order.
- The host LVGL 9.3 suite (`tests/home_ui`) compiles production `HomeApp`, layout store, Registry, `PhoneUi`, themes, and `SoftKeyboard` on a `320×240` memory display. Its 43 baseline tests plus 12 icon tests ([Home Icon Visual Refresh](icon-visual-refresh.md#verification-status), 55 total) pass Debug, 20 consecutive runs, and ASan/UBSan with leak detection.
- Guarded `COM3` flashing booted Home cleanly with 13 visible apps across a `2/2` resident-page window, while physical three-page turnover with the 25-app test flavor remains an open hardware gate.
- GT911 touch feel and ST7789 legibility require manual bench inspection beyond host pointer simulation.
- `rodakos_ui` sets `CONFIG_LV_USE_CUSTOM_MALLOC=y` (`rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`, PSRAM-preferred with internal fallback) and disables `CONFIG_LV_USE_ASSERT_MALLOC` (`rodakos_modules/rodakos_ui/sdkconfig.defaults`). Exhausting all RAM inside unguarded LVGL 9.3.0 core paths triggers panic-reboot recovery rather than graceful UI fallback (see [Camera Teardown Stage Diagnostics](camera-teardown-diagnostics.md), candidate 097).
