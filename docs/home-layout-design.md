# Home Layout And Folder Design

Status: active-plus-neighbors residency is implemented in source
(`rodakos_modules/rodakos_apps/apps/home/`). Pure policy tests and a production-HomeApp host LVGL
suite pass. Multi-page hardware, physical interaction/readability, and true out-of-memory recovery
gates remain open.

Home resolves a stable layout into 4x3 LVGL tileview pages, supports non-nested folder browsing, and
provides draft-only root and folder editing without moving Home into a dynamic runtime or weakening
the native app model.

## Data Contract

Persist one versioned JSON document in NVS namespace `home`, key `layout`:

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

- Root items are dense and ordered. Home derives page and slot from index and never persists them.
- `rev` starts at zero. A user save serializes the next revision, and the live in-memory revision
  advances only when the store returns a confirmed `kSaved` result. Registry reconciliation and
  app-ID migration do not increment `rev` or write NVS. An explicit reset of an exhausted
  `UINT32_MAX` revision starts a new baseline at zero.
- App entries store the exact canonical descriptor ID, not title, alias, icon, or color.
- Folders cannot nest and hold at most 12 apps.
- Folder IDs use `f_` plus eight random hexadecimal digits and are unique within the document.
- Folder names are valid UTF-8 and at most 24 bytes. Rendering may elide text, and must not split
  UTF-8 sequences.
- Home removes empty folders. Home retains a one-item folder because it can represent user intent.

## Storage Rules

- Reject input larger than 3072 bytes before JSON parsing. NVS remains a small settings store, not
  an app database.
- Use a short-lived `Settings("home", true)` and require both `SetString()` and explicit `Commit()`
  to succeed.
- Confirm and serialize a candidate model before writing. Replace the live in-memory model only
  after a confirmed `kSaved` result.
- Before saving, compare the current NVS value with the exact value observed at load time and
  require the candidate revision to match the current session revision. A conflict freezes normal
  writes for that Home session instead of overwriting a newer document.
- ESP-IDF may persist during `nvs_set_str()` even though callers must still invoke `Commit()`. If a
  write/remove or commit result is uncertain, NVS may already contain the complete next-revision
  candidate while the live model still holds the previous revision. Freeze the session and resolve
  it on the next load. Never report that state as a rollback to the previous Flash value.
- Do not write while editing or paging. Root moves, folder create/rename/member moves/dissolve, and
  nested editor navigation change one draft. The outermost Done performs at most one guarded save.
  Cancel or a repeated Home request discards the entire draft without writing.
- A newer unknown schema stays read-only. Older firmware must not overwrite it after an OTA
  rollback.
- Malformed current-schema data requires an explicit reset. A wrong-type NVS value stays read-only
  because it cannot participate in the exact-value compare-and-swap guard. Oversized,
  unknown-version, and storage-I/O failures also stay read-only because they may contain data an
  older firmware cannot interpret safely.

## Registry Reconciliation

At Home startup, resolve the saved model against `ListHomeApps()` using exact descriptor IDs:

1. Keep the first occurrence of each currently visible app ID.
2. Remove missing, duplicate, and no-longer-visible app IDs.
3. Remove empty folders and dissolve duplicate folder IDs without losing valid members.
4. Move members beyond a folder's 12-item limit back to the root. Never discard them.
5. Append newly registered apps in registry order.
6. Keep reconciliation in RAM until the user edits the layout, avoiding flash writes on every
   upgrade.

Under Architecture V2.1 (`rodakos_modules/rodakos_apps/apps/app_features.h` and
`built_in_apps.cc`), Stage A features decide which optional apps compile and register. Home,
Settings, Clock, Calendar, System Info, Smart, WOL, and Messages always compile. Photos, Files,
Camera, Gyro, Music, Recorder, Assistant, and Themes compile only when their required module
features are present. Full BigSmart builds register 15 visible built-in apps (plus hidden `home`).
On trimmed `apps` builds, registry reconciliation removes absent app IDs in RAM without writing NVS.

The first folder ID wins. Reconciliation dissolves members from a later duplicate folder into root
entries at that folder's position. It inserts folder members beyond the 12-item limit immediately
after the folder in member order. Both rules run through the same global first-occurrence app-ID
filter.

Aliases are not automatic migrations for persisted IDs. App ID changes use the versioned
`kHomeAppIdMigrations` graph before deduplication. The resolver follows the full graph to a
terminal ID so repeated boots are idempotent. It ignores conflicting sources and cycles together
with their dependent chains. With no valid explicit entry, reconciliation removes the old ID and
appends the new app in Registry order.

## Capacity And UI

- The first managed layout supports eight pages of 12 root items.
- If more than 96 items exist, slot 96 becomes `All Apps` and exposes items 96 onward with a count.
- Folder views live inside the Home body, not on `lv_layer_top()`, so the system Shell stays
  authoritative.
- Long-pressing a real root App or Folder opens Arrange. Previous/next changes only the draft order.
  Done performs one guarded save, and Cancel or a repeated Home request discards the draft.
- Root Apps can create or join a Folder. Folders can be renamed or dissolved, and members can be
  reordered, moved Home, or moved to another non-full Folder. These commands stay in the same draft
  until the outermost Done.
- `All Apps` is a read-only overflow view. Users cannot edit items beyond the managed boundary
  there.
- Save failure keeps the previous live layout. Conflict, stale revision, revision overflow, or an
  indeterminate write freezes further layout writes for that Home session.
- Root items cannot move across the synthetic `All Apps` boundary. Free drag waits until tileview
  paging and the 20 ms touch bridge prove stable together.
- Tile actions record the pointer origin and cancel both tap open and long-press Arrange after
  10 pixels of movement, even when a one-page or edge-bound tileview has no valid scroll target.
- A long press suppresses app open until the finger releases.
- The current page anchor is module-level session state in RAM. It survives Home instance changes
  and theme rebuilding, clamps after layout changes, and resets after a device reboot. Home never
  stores it in NVS.
- Every projected page keeps a stable tile shell so LVGL tileview geometry and page indices do not
  change during a swipe. Only the active page and its existing immediate neighbors retain their
  grid, buttons, icons, and labels. The resident window is therefore one to three page child trees.
- The render plan populates the active page first, then the previous page, then the next page. On
  scroll end, an LVGL async refresh releases far-page child trees before populating the new window.
- While that async refresh stays pending, the tileview enables only directions whose adjacent page
  is already populated. This prevents a second swipe into an empty page. Teardown cancels the
  pending callback before navigation destruction or theme rebuilding invalidates Home or its LVGL
  objects.
- Each window refresh logs resident/total pages, internal-SRAM free space, and largest free internal
  block. Home also logs final free/largest values after creating the remaining UI overlays.
- Icon colors derive from `PhoneAppCategory` and `PhoneAppIconTint` palette slots (see
  [Home Icon Visual Refresh](icon-visual-refresh.md)). Battery information is not part of the
  persisted native Home layout. The Home status bar and device cloud expose the shared board-backed
  battery/charging telemetry instead.

## Implementation Record

The original phases below are completed implementation history. The
[current roadmap](roadmap.md) tracks open acceptance work. Do not recreate these phases as a new
delivery plan.

1. Done in source: pure model types, strict cJSON codec, reconciliation, guarded NVS store, boundary
   tests, resolved rendering, read-only folder access, and the eight-page `All Apps` projection.
2. Done in source and host tests: RAM page-anchor restoration, typed root-item keys, adjacent
   reordering, one-shot save/cancel, and explicit save failure handling. Hardware interaction
   remains to be confirmed.
3. Done in source and host tests: folder create/rename/dissolve, root-to-folder moves, member
   reordering, move-to-Home, cross-folder moves, and single-save draft semantics. Hardware
   interaction remains to be confirmed.
4. Done in source: stable tile shells, active-plus-neighbors child-tree residency, asynchronous
   far-page release, active/previous/next population order, guarded scroll directions,
   pending-refresh cancellation during teardown, and final SRAM metrics. Pure model tests cover the
   page-window and render-plan policy, while host LVGL tests execute the production Home UI.
   Multi-page device behavior and true embedded OOM recovery remain open.

## Validation Boundary

- Pure model tests pass across one through eight pages, including empty/clamped inputs, a maximum
  three-page resident window, and active/previous/next population order.
- The host LVGL 9.3 target (`tests/home_ui`) compiles the production `HomeApp`, Home model/store,
  Registry, `PhoneUi`, layout, theme, components, and `SoftKeyboard`. Its in-memory 320x240 display
  and LVGL test pointer execute the real widget/event tree. The baseline suite reported 43 tests and
  0 failures for tap slop, one-page and multi-page drag suppression, bidirectional boundaries/page
  swipes, long-press Arrange, Cancel/Done semantics, repeated Home, theme rebuild, keyboard
  geometry, the 96/97-app `All Apps` boundary, and async active-plus-neighbors residency. The normal
  suite also passed 20 consecutive runs. ASan/UBSan with leak detection passed. The
  [icon visual refresh](icon-visual-refresh.md#verification-status) added 12 icon tests (55 total).
- The recorded protected COM3 refresh reached Home with 13 visible apps and a `2/2` resident-page
  window. This proves the multi-page population boots, not page swipes, Arrange, page-anchor
  restoration, or three-page far-page release. A production-off 25-app population remains available
  for that hardware gate.
- GT911 touch interaction and ST7789 screen readability require manual observation or an external
  fixture. The host display and test pointer cannot close that gate.
- True out-of-memory recovery remains unproven. Current `rodakos_ui` uses
  `CONFIG_LV_USE_CUSTOM_MALLOC=y` (`rodakos_modules/rodakos_ui/phone_ui/lvgl_psram_alloc.c`,
  PSRAM-preferred with internal fallback) and disables `CONFIG_LV_USE_ASSERT_MALLOC`
  (`rodakos_modules/rodakos_ui/sdkconfig.defaults`). Unchecked NULL returns in LVGL 9.3.0 core
  still trigger a panic reboot rather than graceful Home recovery (see
  [Camera teardown diagnostics](camera-teardown-diagnostics.md)). The SRAM logs are measurements,
  not a recovery test. Host sanitizer and leak runs do not reproduce that embedded allocation path.

Host coverage includes round trips, malformed JSON, unknown versions, duplicate/missing/hidden IDs,
new app append, folder overflow, the 3072-byte limit, commit failure, population boundaries, OTA
reconciliation, and long-press open suppression. Real reboot persistence and physical interaction
remain part of the device acceptance boundary above.
