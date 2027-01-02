# Home Bento V2 App-Declared Widget Architecture Design

[简体中文](../home-bento-widget-design.md)

Status: **Phase 0 freezes this architecture contract ([#137](https://github.com/rymcu/rodakos/issues/137)).** C++ runtime code and built-in widgets land across Phase 1–3, and hardware gates stay open. This specification extends `HomeApp` from a `1×1` icon grid into a multi-span (`1×1 / 2×1 / 2×2`) Bento V2 widget desktop. It preserves static app lifecycles and two-stage compile-time trimming. For the `v:1` paging baseline, see [Home Layout and Folder Design](home-layout-design.md). For trimming and icon rules, see [System Architecture](architecture.md), [Architecture V2 Blueprint](architecture-v2-blueprint.md), and [Home Icon Visual Refresh](icon-visual-refresh.md).

```mermaid
flowchart TD
  PWT["phone_widget_types.h (Pure C++17 Stdlib, Zero LVGL / ESP-IDF Headers)"] --> PWR["phone_widget_registry.h/.cc (Fixed-Capacity Deep-Copy Table)"]
  PWR --> HLM["home_layout_model.h (Document / Projection / RenderPlan / 12-bit Mask)"]
  PWT --> PW["phone_widget.h + phone_widget_alloc.cc (Stage A apps + LVGL 9.3)"]
  HLM --> TEST["tests/app_model (Strict C++17 + RODAKOS_WIDGET_MODEL_TEST=1)"]
  PW --> HOME["HomeApp SPIRAM Slot Table + SyncPrivacyMask + Three-Barrier Unmount"]
```

## 1. Header Decoupling, App-Owned Trimming, and C++17 Descriptor Contract

Widgets are neither background processes nor dynamic script plug-ins. Each `PhoneWidgetDescriptor` lives alongside its owning `PhoneApp` inside `rodakos_modules/rodakos_apps/apps/*` under the same Stage A feature and Stage B `CONFIG_RODAKOS_APP_*` guard. Disabling an app removes its widget source files from `rodakos_modules/rodakos_apps/CMakeLists.txt` with zero dead code. Mounting a widget card instantiates only a lightweight `PhoneWidget` view reading fixed-size POD snapshots from `PhoneServices`. Widget mount callbacks must not instantiate the owning `PhoneApp` and must not power on camera, microphone, or audio codec hardware.

To let `tests/app_model/CMakeLists.txt` compile the production registry without LVGL or ESP-IDF headers, `rodakos_modules/rodakos_ui/phone_os/*` splits pure C++17 types from LVGL view interfaces:

```cpp
// phone_widget_types.h (pure C++17 stdlib, zero lvgl.h or esp_heap_caps.h includes)
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace rodakos {

inline constexpr size_t kHomeGridCols = 4;
inline constexpr size_t kHomeGridRows = 3;
inline constexpr size_t kHomeCellsPerPage = kHomeGridCols * kHomeGridRows;  // 12
inline constexpr uint16_t kHomeValidCellMask = 0x0FFFu;
inline constexpr size_t kHomeMaxPages = 8;
inline constexpr size_t kHomeMaxManagedSlots = kHomeMaxPages * kHomeCellsPerPage;  // 96

inline constexpr size_t kHomeMaxRegisteredWidgets = 16;
inline constexpr size_t kHomeAppIdMaxBytes = 32;
inline constexpr size_t kHomeWidgetIdMaxBytes = 32;
inline constexpr size_t kHomeWidgetTitleMaxBytes = 32;
inline constexpr size_t kHomeWidgetIconMaxBytes = 7;
inline constexpr size_t kHomeWidgetParamMaxBytes = 40;
inline constexpr size_t kHomeWidgetIidBytes = 10;  // "w_" + 8 lowercase hex

enum class PhoneWidgetSpan : uint8_t {
    k1x1 = 1u << 0,  // 73 x 60 px (F = 1)
    k2x1 = 1u << 1,  // 150 x 60 px (F = 2)
    k2x2 = 1u << 2,  // 150 x 126 px (F = 4)
};

enum PhoneWidgetFlags : uint8_t {
    kWidgetFlagNone          = 0u,
    kWidgetFlagPsramOnly     = 1u << 0,
    kWidgetFlagParameterized = 1u << 1,
    kWidgetFlagPrivacyMask   = 1u << 2,
    kWidgetFlagClockProvider = 1u << 3,
    kWidgetFlagAnimated      = 1u << 4,
};

class PhoneWidget;
class PhoneWidgetDescriptor;

struct PhoneWidgetDeleter {
    void* raw_block = nullptr;
    void (*destroy)(PhoneWidget* widget, void* raw) noexcept = nullptr;

    void operator()(PhoneWidget* widget) const noexcept {
        if (widget != nullptr && destroy != nullptr) {
            destroy(widget, raw_block);
        }
    }
};

using PhoneWidgetPtr = std::unique_ptr<PhoneWidget, PhoneWidgetDeleter>;

template <typename T, bool kPsramOnly>
constexpr PhoneWidgetDescriptor MakePhoneWidgetDescriptor(
    const char* id,
    const char* owner_app_id,
    const char* title,
    const char* icon,
    uint8_t supported_spans,
    PhoneWidgetSpan default_span,
    uint8_t max_instances,
    uint8_t non_psram_flags,
    uint32_t refresh_period_ms,
    bool (*validate_param)(std::string_view) = nullptr);

struct ShellInteractionState {
    bool locked = false;
    bool control_center_open = false;
    bool mode_change_queued = false;
    bool navigation_queued = false;

    constexpr bool blocks_widget_interaction() const {
        return locked || control_center_open || mode_change_queued || navigation_queued;
    }
};

class PhoneWidgetDescriptor {
public:
    constexpr const char* id() const { return id_; }
    constexpr const char* owner_app_id() const { return owner_app_id_; }
    constexpr const char* title() const { return title_; }
    constexpr const char* icon() const { return icon_; }
    constexpr uint8_t supported_spans() const { return supported_spans_; }
    constexpr PhoneWidgetSpan default_span() const { return default_span_; }
    constexpr uint8_t max_instances() const { return max_instances_; }
    constexpr uint8_t flags() const { return flags_; }
    constexpr uint32_t refresh_period_ms() const { return refresh_period_ms_; }
    constexpr PhoneWidgetPtr (*create() const)() { return create_; }
    constexpr bool (*validate_param() const)(std::string_view) { return validate_param_; }

#if defined(RODAKOS_WIDGET_MODEL_TEST)
    static constexpr PhoneWidgetDescriptor MakeForModelTest(
        const char* id,
        const char* owner_app_id,
        const char* title,
        const char* icon,
        uint8_t supported_spans,
        PhoneWidgetSpan default_span,
        uint8_t max_instances,
        uint8_t flags,
        uint32_t refresh_period_ms,
        bool (*validate_param)(std::string_view) = nullptr) {
        return PhoneWidgetDescriptor(
            id, owner_app_id, title, icon, supported_spans, default_span, max_instances, flags,
            refresh_period_ms, &NullTestFactory, validate_param);
    }
#endif

private:
    template <typename T, bool kPsramOnly>
    friend constexpr PhoneWidgetDescriptor MakePhoneWidgetDescriptor(
        const char* id,
        const char* owner_app_id,
        const char* title,
        const char* icon,
        uint8_t supported_spans,
        PhoneWidgetSpan default_span,
        uint8_t max_instances,
        uint8_t non_psram_flags,
        uint32_t refresh_period_ms,
        bool (*validate_param)(std::string_view));

#if defined(RODAKOS_WIDGET_MODEL_TEST)
    static PhoneWidgetPtr NullTestFactory() {
        return PhoneWidgetPtr(nullptr, PhoneWidgetDeleter{nullptr, nullptr});
    }
#endif

    constexpr PhoneWidgetDescriptor(const char* id,
                                    const char* owner_app_id,
                                    const char* title,
                                    const char* icon,
                                    uint8_t supported_spans,
                                    PhoneWidgetSpan default_span,
                                    uint8_t max_instances,
                                    uint8_t flags,
                                    uint32_t refresh_period_ms,
                                    PhoneWidgetPtr (*create)(),
                                    bool (*validate_param)(std::string_view))
        : id_(id),
          owner_app_id_(owner_app_id),
          title_(title),
          icon_(icon),
          supported_spans_(supported_spans),
          default_span_(default_span),
          max_instances_(max_instances),
          flags_(flags),
          refresh_period_ms_(refresh_period_ms),
          create_(create),
          validate_param_(validate_param) {}

    const char* id_ = nullptr;
    const char* owner_app_id_ = nullptr;
    const char* title_ = nullptr;
    const char* icon_ = nullptr;
    uint8_t supported_spans_ = 0;
    PhoneWidgetSpan default_span_ = PhoneWidgetSpan::k1x1;
    uint8_t max_instances_ = 1;
    uint8_t flags_ = kWidgetFlagNone;
    uint32_t refresh_period_ms_ = 0;
    PhoneWidgetPtr (*create_)() = nullptr;
    bool (*validate_param_)(std::string_view) = nullptr;
};

}  // namespace rodakos
```

The namespace-scope primary template declaration owns the single `= nullptr` default argument. Both the friend declaration and the template definition omit default arguments under C++17 `[dcl.fct.default] p4`. `PhoneWidgetRegistry` stores 16 fixed-size `StoredDescriptor` entries and deep-copies all strings during `Register()`. It verifies `create != nullptr`, `max_instances ∈ [1, 12]`, and `refresh_period_ms ∈ {0} ∪ [500, ∞)`, then computes `available_on_target` during `Finalize(app_registry, has_spiram)`. In `phone_widget.h`, one `kPsramOnly` boolean template argument derives both `kWidgetFlagPsramOnly` and the allocator fallback policy:

```cpp
// phone_widget.h (compiled only when Stage A includes 'apps')
#pragma once

#include "phone_os/phone_widget_types.h"
#include <lvgl.h>
#include <new>
#include <type_traits>

class PhoneServices;
class PhoneUi;

namespace rodakos {

void* AllocatePhoneWidgetStorage(size_t size, size_t alignment, bool allow_internal_fallback) noexcept;
void FreePhoneWidgetStorage(void* block) noexcept;

template <typename T, bool kPsramOnly>
PhoneWidgetPtr CreateBoundPhoneWidget() noexcept {
    static_assert(std::is_base_of<PhoneWidget, T>::value, "T must derive from PhoneWidget");
    static_assert(std::is_default_constructible<T>::value, "T must be default constructible");
    void* raw = AllocatePhoneWidgetStorage(sizeof(T), alignof(T), !kPsramOnly);
    if (raw == nullptr) {
        return PhoneWidgetPtr(nullptr, PhoneWidgetDeleter{nullptr, nullptr});
    }
    T* obj = new (raw) T();
    return PhoneWidgetPtr(obj, PhoneWidgetDeleter{
        raw,
        [](PhoneWidget* base, void* block) noexcept {
            static_cast<T*>(base)->~T();
            FreePhoneWidgetStorage(block);
        }});
}

template <typename T, bool kPsramOnly>
constexpr PhoneWidgetDescriptor MakePhoneWidgetDescriptor(
    const char* id,
    const char* owner_app_id,
    const char* title,
    const char* icon,
    uint8_t supported_spans,
    PhoneWidgetSpan default_span,
    uint8_t max_instances,
    uint8_t non_psram_flags,
    uint32_t refresh_period_ms,
    bool (*validate_param)(std::string_view)) {
    const uint8_t clean = static_cast<uint8_t>(non_psram_flags & ~kWidgetFlagPsramOnly);
    const uint8_t flags = static_cast<uint8_t>(clean | (kPsramOnly ? kWidgetFlagPsramOnly : 0u));
    return PhoneWidgetDescriptor(
        id, owner_app_id, title, icon, supported_spans, default_span, max_instances,
        flags, refresh_period_ms, &CreateBoundPhoneWidget<T, kPsramOnly>, validate_param);
}

struct WidgetVisibilityState {
    bool mounted = false;
    bool active_page = false;
    bool home_foreground = false;
    bool shell_blocked = false;
    bool home_modal = false;
    bool privacy_masked = false;

    constexpr bool can_animate() const {
        return mounted && active_page && home_foreground &&
               !shell_blocked && !home_modal && !privacy_masked;
    }
};

class PhoneWidgetContext {
public:
    virtual ~PhoneWidgetContext() = default;
    virtual PhoneUi& ui() = 0;
    virtual PhoneServices& services() = 0;
    virtual WidgetVisibilityState visibility() const = 0;
    virtual bool IsPrivacyMasked() const = 0;
    virtual bool IsRemoteControlActive() const = 0;
    virtual void RequestLaunchApp(std::string_view app_id) = 0;
    virtual void RequestOpenSheet() = 0;
    virtual void RequestCloseSheet() = 0;
    virtual void ShowToast(std::string_view text) = 0;
};

class PhoneWidget {
public:
    virtual ~PhoneWidget() = default;
    virtual bool OnMount(PhoneWidgetContext& ctx, lv_obj_t* card_root,
                         PhoneWidgetSpan span, std::string_view param) = 0;
    virtual void OnRefresh(PhoneWidgetContext& ctx) = 0;
    virtual void OnAnimateTick(uint32_t /*now_ms*/) {}
    virtual bool ApplyPrivacyMask(PhoneWidgetContext& /*ctx*/, bool /*masked*/) { return false; }
    virtual void OnPrimaryTap(PhoneWidgetContext& ctx) = 0;
    virtual void OnQuickActionTap(PhoneWidgetContext& /*ctx*/) {}
    virtual bool BuildSheet(PhoneWidgetContext& /*ctx*/, lv_obj_t* /*sheet_body*/) { return false; }
    virtual void OnSheetClosed() {}
    virtual void OnVisibilityChanged(PhoneWidgetContext& /*ctx*/,
                                     const WidgetVisibilityState& /*state*/) {}
    virtual void OnUnmount() {}
};

}  // namespace rodakos
```

Build and isolation gates enforce three rules:

- `rodakos_modules/rodakos_ui/CMakeLists.txt` adds `phone_widget_registry.cc` and `phone_widget_alloc.cc` inside `_rodak_ui_shell` only when Stage A includes `apps`.
- `tests/display_service/run_stage_a_gate.py` updates `BASELINE_UI_SOURCES`, `SHELL_SOURCES`, and per-app leaf source lists in lockstep.
- `tests/mqtt_cloud_integration/test_header_isolation.py` verifies zero `<lvgl.h>` or `<esp_heap_caps.h>` includes in `phone_widget_types.h` and `phone_widget_registry.h`. It allows `#if defined(RODAKOS_WIDGET_MODEL_TEST)` only in `phone_widget_types.h`, forbids defining that macro in production CMake or source files, and pairs positive and negative compile probes for `MakeForModelTest()`.

## 2. NVS v:2 Compact Tuple Schema, Six-Class Pre-Scan, and Persistence State Machine

ESP-IDF 6.0.2 caps a single NVS string at `3,999 B` excluding the trailing NUL (`NVS_CONST_CHUNK_MAX_SIZE = 4,000 B`). Home keeps `kHomeLayoutMaxJsonBytes = 3072` and encodes up to eight `4×3` pages (`cell = row * 4 + col ∈ [0..11]`) plus an optional `overflow` app list in compact tuple Schema `v:2`:

```json
{
  "v": 2,
  "rev": 7,
  "pages": [
    [
      ["w", "clock.digital", "w_00000001", 0, 2, 1],
      ["w", "dak.companion", "w_00000002", 2, 2, 2],
      ["w", "smart.light", "w_a83f10c2", 4, 2, 1, "desk_main"]
    ],
    [
      ["a", "settings", 0],
      ["f", "f_7a31c4e2", "Tools", 1, ["files", "system"]]
    ]
  ],
  "overflow": ["gyro"]
}
```

For seven-character canonical app IDs, exact encoded byte lengths across `rev = 0` and `rev = UINT32_MAX` appear below. In `v:2`, 96 apps take `1,785 B` or `1,794 B`, while `cJSON` nodes rise from `292` to `396` under Section 6 heap floors:

| 7-Char Root Apps | `v:1` (`rev=0`) | `v:2` (`rev=0`) | `v:1` (`rev=UINT32_MAX`) | `v:2` (`rev=UINT32_MAX`) |
| ---: | ---: | ---: | ---: | ---: |
| `0` | `26 B` | `28 B` | `35 B` | `37 B` |
| `1` | `55 B` | `45 B` | `64 B` | `54 B` |
| `84` | `2,545 B` | `1,565 B` | `2,554 B` | `1,574 B` |
| `85` | `2,575 B` | `1,585 B` | `2,584 B` | `1,594 B` |
| `96` | `2,905 B` | `1,785 B` | `2,914 B` | `1,794 B` |
| `97` | `2,935 B` | `1,814 B` | `2,944 B` | `1,823 B` |

**Unified worst-case revision budget**: every persistence path verifies `FitsSustainableBudget(doc) := FitsEncodedLimit(doc, UINT32_MAX) <= 3,072 B`. This single budget governs `kMissing` defaults, existing-layout reconciliation, Arrange edits, `Save()`, and `Reset()`. Conditional `v:1 -> v:2` Page-0 widget prepend runs only when `source_version == 1 && original_root_count <= 84 && reconciled_root_count <= 84` (`reconciled_root_count = retained + folder_overflow + new_apps`). When an existing layout exceeds this budget after reconciliation (even with zero new apps) or after appending new apps, Home preserves all reconciled items in RAM. It also leaves raw NVS untouched, routes unplaced new apps into `ephemeral_overflow_apps`, and sets `reconciled_over_budget = true` with `write_allowed = false`.

**Two-stage zero-allocation root version scanner and `cJSON` OOM isolation**: before calling `cJSON` in `rodakos_modules/rodakos_apps/apps/home/home_layout_codec.cc`, `ScanRootSchemaVersion(json)` scans the full buffer (`<= 3,072 B`) linearly with zero recursion and zero heap allocations:

1. Skip an optional three-byte leading UTF-8 BOM (`\xEF\xBB\xBF`) to match `cJSON`.
2. Verify strict RFC 8259 container pairing and token grammar for `1 <= depth <= 8` with a fixed eight-byte `uint8_t container_stack[8]`. Reaching `depth > 8` latches `depth_exceeded_8 = true`, never indexes `container_stack` out of range, and never returns `kMalformed` early. The scanner continues with a bounded integer `depth` and lexical string/escape tracking to identify `depth == 1` root keys.
3. Latch `root_boundary_unreliable = true` permanently on either condition. Condition (1) triggers when `depth_exceeded_8 == true` and final `depth != 0`, on closing-bracket mismatches at `depth <= 8`, or on unclosed strings or invalid escapes. Condition (2) triggers regardless of `depth_exceeded_8` when a syntax error at `depth <= 8` precedes a decoded `"v"` token followed by `:`. Pure trailing truncations such as `"{\"v\":1,\"items\":["` have no trailing `"v":` token and leave `root_boundary_unreliable` false.
4. Unescape each reliable root key under RFC 8259 (`"\u0076"` equals `"v"`), latch integer overflow before each multiply-add when `acc > (UINT32_MAX - digit) / 10`, and classify after scanning the full input:

| Exclusive Class (First Match Wins) | Representative Input or Fault | `DecodeStatus` | Store Class | `Reset` Allowed |
| --- | --- | --- | --- | :---: |
| **1. Any reliable root `"v"` is `0`, `>= 3`, or overflowed** | `{"v":3}`, `{"\u0076":3}`, `{"v":1,"x":[[[[[[[[[0]]]]]]]]],"v":3}` | `kUnsupportedVersion` | P2 Read-Only | **No** |
| **2. Duplicate root `"v"` or non-uint32 token** | `{"v":1,"v":2}`, `{"v":"3"}`, `{"v":-1}` | `kUnsafeToDecode` | P2 Read-Only | **No** |
| **3. Missing root `"v"` or `root_boundary_unreliable`** | `""`, `"{`, `"{}"`, `{"v":1,"x":[[[[[[[[0]]]]]]]],"y":[0 @,"v":3]}` | `kUnsafeToDecode` | P2 Read-Only | **No** |
| **4. Unique reliable `v ∈ {1, 2}` with proven syntax, `>8` depth, or NUL defect** | `{"v":1,"items":[`, `{"v":2,"pages":[[[[[[[[0]]]]]]]]}` (9 levels) | `kMalformed` | P4 `kCorrupt` | **Yes** |
| **5. Unique reliable `v ∈ {1, 2}`, valid syntax, `cJSON`/container OOM or mismatch** | Valid layout hitting `cJSON_New_Item`, `cJSON_strdup`, or container OOM | `kResourceError` / `kUnsafeToDecode` | **P2 Read-Only** | **No** |
| **6. Unique reliable `v ∈ {1, 2}`, `cJSON` tree built and matched** | Schema error returns `kMalformed` (P4). Valid document returns `kOk`. | `kMalformed` or `kOk` | P4 `kCorrupt` or P5/P7 `kLoaded` | **Yes** |

**Top-down P1–P7 permission matrix and post-commit recomputation** (`rodakos_modules/rodakos_apps/apps/home/home_layout_store.cc`):

- **P1 (`FreezeWrites()` active)**, **P2 (`kUnsupportedVersion`, `kUnsafeToDecode`, `kResourceError`, wrong NVS type, `> 3,072 B`, or read I/O error)**, and **P3 (`kMissing` default exceeding `FitsSustainableBudget`)** keep `write_allowed = false` and `reset_allowed = false`.
- **P4 (proven `v ∈ {1, 2}` corruption excluding OOM)** sets `write_allowed = false` and `reset_allowed = true`, writing `next_revision = 1` on `Reset`.
- **P5 (loaded valid `v:1/v:2` with `current_revision == UINT32_MAX` or `reconciled_over_budget == true`)** sets `write_allowed = false` and `reset_allowed = true`. Direct `Save()` at `UINT32_MAX` returns `kRevisionOverflow`, while `Reset()` writes `next_revision = 0` at `UINT32_MAX` and `current_revision + 1` otherwise.
- **P6 (healthy `kMissing` initializing `has_editable_source_ = true, current_revision_ = 0`)** and **P7 (healthy `v:1/v:2`)** set `write_allowed = true` and `reset_allowed = true`.
- Both `Save` and `Reset` run `CheckSource()` CAS first, calling `FreezeWrites()` into P1 on conflict before any budget tests. Next, they verify the model and `FitsSustainableBudget` without freezing on `kTooLarge`. After `Commit()`, `RecomputePermissions()` updates write access immediately so `UINT32_MAX - 1 -> UINT32_MAX` enters P5 right away. Phase 1 updates the five legacy assertions in `tests/app_model/home_layout_test.cc` (`L123–139`, `L158–163`, `L1209`, `L1219–1223`, and `L1318–1322`).

## 3. Three-Layer Projection, Whole-Card Folding, and Four-Origin Atomic Editing

To prevent `All Apps` from slicing multi-cell widgets and preserve trimmed widgets across saves, Home separates three pure layers:

1. **`HomeLayoutDocument` (persisted state)**: retains all valid page items and `overflow` apps. Widgets unavailable in the current build stay in place as `kUnavailable` in RAM and survive saves intact.
2. **`HomeLayoutProjection` (2D grid projection)**:
   - **Stage A (empty `1×1` backfill first)**: fills unoccupied `1×1` cells across `page 0..7`, `cell 0..11` from the `doc.overflow` prefix. Remaining unplaced items total `K = remaining_doc_overflow + ephemeral_overflow_apps.size()`.
   - **Stage B (whole-card `All Apps` folding)**: when `K > 0`, Page 7 `cell = 11` becomes `All Apps`. If `cell = 11` is empty, `All Apps` takes it directly. If a `1×1` app occupies `cell = 11`, Stage B pushes it into `All Apps` (`F = 1`). If a folder or widget with area `F = w * h ∈ {1, 2, 4}` covers `cell = 11`, Stage B **folds the entire item** intact. It then backfills `F - 1` newly freed cells, leaving `R = max(0, 1 + K - F)` overflow apps inside `All Apps`.
3. **`HomePageRenderPlan` (three-page residency plan)**: preserves the active-previous-next three-page LVGL child window and extends page anchors with unique widget `iid` keys.

Arrange transactions enforce atomic rules across all four `HomeItemOrigin` classes:

- **`kVirtualAllApps`**: virtual read-only entry that forbids selection, movement, resizing, or folder insertion.
- **`kEphemeralOverflow`**: appears only when `reconciled_over_budget == true`, keeping Arrange saves disabled.
- **`kDocOverflow` (backfilled onto a grid cell) and `kDocPageCell`**: every edit transaction copies `candidate` and runs `MaterializeBackfilledOverflow(candidate)` first so backfilled items acquire real page coordinates and `12-bit` occupancy masks. The edit then releases old masks, verifies `(col + w <= 4, row + h <= 3)` with zero mask overlap, and verifies `FitsSustainableBudget(candidate)` before replacing the draft.

## 4. SPIRAM Slot Table, LVGL Serial Async Ownership, Three-Barrier Unmount, and Privacy Sync

**Strict SPIRAM slot table and non-destructive fallback**: `HomeApp` (`rodakos_modules/rodakos_apps/apps/home/home_app.cc`) allocates the `8×12` `HomeWidgetPageTable` strictly in SPIRAM via `AllocatePhoneWidgetStorage(sizeof(HomeWidgetPageTable), alignof(HomeWidgetPageTable), false)` with placement `new` and explicit destruction. The table body uses `0 B` of internal SRAM and keeps all 96 slot addresses stable. When SPIRAM allocation returns `nullptr`, `HomeApp` must not fall back to internal SRAM. Instead, it enters Widget-Placeholder Safe Mode (apps, folders, `All Apps`, and swipes stay active while preserving the NVS layout untouched).

**LVGL serial execution domain and async ownership conservation**: up to four independently heap-allocated `PendingWidgetAction` payloads (`{owner, ui_gen, page, cell, mount_gen, iid, kind, arg}`) obey five `PhoneUiLock` invariants. Submission, table registration, cancellation, callback takeover, and UI teardown all run inside the single `PhoneUiLock` serial domain. Each payload submits at most once, and external modules never remove its LVGL timer. No re-entrancy gap exists between `lv_async_call` success and table registration. Callback entry claims RAII ownership and clears its table slot before any business call:

| Path | Event | Slot Detach Timing | Final Free Owner | Free Count |
| :---: | --- | --- | --- | :---: |
| **1** | 4-slot table full or allocation returns `nullptr` | Never registered | No payload allocated | `0` |
| **2** | `lv_async_call` fails | Never registered | Submitter frees immediately | `1` |
| **3** | `CancelPendingWidgetActions` receives `LV_RESULT_OK` | Canceller clears slot and `owner = nullptr` | Canceller frees immediately (repeat cancel is a no-op) | `1` |
| **4A -> 4B** | Harness simulates popped timer with `in_flight_dispatched == true` | Stage 4A clears slot and `owner = nullptr` | Stage 4B callback RAII frees once (two stages of one lifecycle) | `1` |
| **4C** | Non-null slot receives `LV_RESULT_INVALID` with `in_flight_dispatched == false` | Canceller clears slot and logs `ESP_LOGE` | Canceller reclaims deterministically under serial lock | `1` |
| **5 / 6** | Callback hits generation/gate mismatch or runs business action | Callback clears slot and copies args before action | Callback never touches `owner` after action and frees via RAII | `1` |

**Three-barrier page unmount `UnmountPageWidgets(page)`**: far-page eviction, theme rebuilds, and teardown must not call `lv_obj_clean` inside per-slot loops. Barrier 1 marks all `kMounted` slots on `page` as `kUnmounting`, increments `mount_gen`, and closes any `kWidgetSheet` owned by `page` (`OnSheetClosed` once). Barrier 2 calls `OnVisibilityChanged` and `OnUnmount` across `kUnmounting` slots while the LVGL tree remains intact (skipping `kFailedPlaceholder` slots). Barrier 3 calls `lv_obj_clean(page_tiles_[page])` once and resets slot instances.

**`SyncPrivacyMask(bool force_active)` state machine**: `applied_privacy_mask_` represents the state already applied uniformly across all mounted resident widgets. Except during zero-widget `CreateUi / DestroyUi` initialization, no code path may overwrite `applied_privacy_mask_` directly:

- `OnScreenShareStarting()` runs synchronously under lock after `rodakos_modules/rodakos_ui/phone_os/display_service.cc` sets `capture_publishing_ = true` and before frame 1. It calls `SyncPrivacyMask(true)` unconditionally, closes private Sheets, and masks all resident private widgets (`ApplyPrivacyMask(ctx, true) == false` hides `content_box` fail-closed).
- `PopulateHomePage(page)` calls `SyncPrivacyMask(false)` first to synchronize existing resident pages. This closes `< 500 ms` transient shares followed by immediate swipes as well as pre-hook swipes, and masks newly mounted private widgets before first visibility.
- `OnResume()` and every `500 ms` tick call `SyncPrivacyMask(false)`. Periodic `OnRefresh` calls during active masking must keep redacted text. Unmasking keeps `content_box` hidden, runs `ApplyPrivacyMask(ctx, false)` and `OnRefresh(ctx)` first, and clears `LV_OBJ_FLAG_HIDDEN` last.
- `rodakos_modules/rodakos_ui/phone_os/phone_shell.h` exposes `interaction_state()` and `RefreshVoiceOverlayNow()` so Home modals hide or restore the voice caption bar on the same frame.

## 5. Gesture Arbitration, Monotonic Scheduling, Initial Widget Gating, and Desktop Geometry

- **Unified press arbitration and monotonic deadlines**: primary cards and the single right-side `>= 44×40 px` quick-action target share `HomePressArbitrator`. Pointer travel squared `>= 100` (`10 px`) or active scrolling cancels short and long presses. `LV_EVENT_PRESS_LOST` and `LV_EVENT_INDEV_RESET` clear press flags, and dispatch verifies non-remote state and `!shell_state.blocks_widget_interaction()`. Monotonic `static_cast<uint32_t>(now_ms - last_due_ms) >= period_ms` deadlines drive the `500 ms` inbox dot, `1,000 ms` header clock/Wi-Fi, `30,000 ms` battery poll, and lock-free `83 ms` `OnAnimateTick(now_ms)` without catch-up bursts.
- **Isolated Home geometry and `38×38 px` icon box**: global `rodakos_layout_config` stays `28 / 192 / 20` for all other apps. `HomeApp` uses dedicated constants for a `24 px` header, `198 px` grid (`1×1 = 73×60 px`, `2×1 = 150×60 px`, `2×2 = 150×126 px`), and `18 px` page bar. Each `1×1` cell renders a `38×38 px` squircle (`11 px` radius), `2 px` gap, and `20 px` single-line title box matching `font_puhui_16_4` via zero-child draw events, updating [Home Icon Visual Refresh](icon-visual-refresh.md) assertions.
- **Initial eight built-in widgets and three-factor lunar gating**:

| Widget ID | Owner App and Compile Guard | `kPsramOnly` | Supported Spans (Default) | Flags and Live `PhoneServices` Snapshot Source |
| --- | --- | :---: | --- | --- |
| `dak.companion` | `assistant` (`RODAKOS_APP_ASSISTANT`) | `false` | `2×1, 2×2` (`2×2`) | `kWidgetFlagAnimated`, `500 ms` `VoiceTurnProgressProvider`, `83 ms` local phase step |
| `clock.digital` | `clock` (`RODAKOS_APP_CLOCK`) | `false` | `2×1, 2×2` (`2×1`) | `kWidgetFlagClockProvider`, `TimeService`, three-factor lunar compile guard |
| `clock.focus` | `clock` (`RODAKOS_APP_CLOCK`) | `false` | `1×1, 2×1` (`1×1`) | Session-scoped Pomodoro countdown state and Bottom Sheet start/stop/reset |
| `inbox.summary` | `messages` (`RODAKOS_APP_MESSAGES`) | `false` | `2×1, 2×2` (`2×1`) | `kWidgetFlagPrivacyMask`, `InboxSummaryProvider::GetInboxSummary()` |
| `music.player` | `music` (`RODAKOS_APP_MUSIC`) | `true` | `2×1, 2×2` (`2×1`) | `MusicPlayerService` playback snapshot and Bottom Sheet track controls |
| `camera.guard` | `camera` (`RODAKOS_APP_CAMERA`) | `true` | `1×1, 2×1` (`1×1`) | Static lens privacy badge (zero sensor power on mount, tap opens `CameraApp`) |
| `system.health` | `system` (`RODAKOS_APP_SYSTEM_INFO`) | `false` | `1×1, 2×1` (`2×1`) | `BatteryStateProvider` and `heap_caps_get_largest_free_block` |
| `smart.light` | `smart` (`RODAKOS_APP_SMART`) | `false` | `1×1, 2×1` (`2×1`) | `kWidgetFlagParameterized \| kWidgetFlagPrivacyMask`, stable-ID `LightService` dimmer Sheet |

`clock.digital` declares `LV_FONT_DECLARE(font_puhui_lunar_12_4)` and calls `lunar_calendar` only when `RODAKOS_APP_CLOCK`, `RODAKOS_APP_CALENDAR`, and `CONFIG_RODAKOS_UI_LUNAR_FONT` are all active. Disabling calendar or the lunar font selects Gregorian weekday text and omits lunar symbols across all 10 font link-map variants in `tests/home_ui/CMakeLists.txt`.

## 6. Phased Delivery Scope, Ten-Point Memory Floors, and 21-Sample Leak Gate

All 10 hardware sampling points require **`internal_largest >= 8,192 B` and `dma_largest >= 8,192 B`**. Point 6 splits `Save()` into sequential `save_cas_read_peak` (`CheckSource()`) and `save_encode_tree_peak` (`Persist()`). The 10 points cover `(1) cold boot`, `(2) migration candidate`, `(3) window_3pages_ready`, `(4) page transition`, `(5) Arrange peak`, `(6) dual Save peaks`, `(7) theme rebuild`, `(8) Sheet commit/close`, `(9) screen-share mask/unmask`, and `(10) all eight widgets with camera and voice`.

- **Phase 2 production firmware** (`clock.digital` only) verifies hardware points `1..7`, baseline screen-share path `9`, and `esp_ptr_external_ram(widget_table_.get()) == true`.
- **Phase 2 isolated host fixtures** (`tests/home_ui` only, never linked into firmware) verify point `8` slider Sheet and point `9` fail-closed privacy plus short-share swipe recovery. They also verify `widget_table_ == nullptr` safe fallback under ASan/LSan.
- **Phase 3 production firmware** (all eight real widgets enabled) verifies hardware points `1..10` end to end.

In offline idle mode, 22 symmetric round-trip cycles run `Page 1 -> 2 -> 0 -> 1`, Sheet open/close, Arrange enter/cancel, and `Theme A -> B -> A`. After draining all LVGL async queues back to `window_3pages_ready`, cycles `2..22` record 21 post-warmup samples `S[2..22]` (`internal_min_free` stays historical watermark telemetry). Both host ASan/LSan reports and on-device serial logs must satisfy all four equations independently:

```text
M = {internal_free, internal_largest, dma_free, dma_largest, psram_free, stack_hwm}

1. Hard Floor (for all k in [2..22]):
   internal_largest[k] >= 8192 && dma_largest[k] >= 8192 && stack_hwm[k] >= 1024

2. Zero Steady-State Net Loss:
   internal_free[22] >= internal_free[2] && psram_free[22] >= psram_free[2]

3. Zero Sustained Downward Drift (H1 = [3..12], H2 = [13..22]):
   min(internal_free[13..22]) >= min(internal_free[3..12])
   min(psram_free[13..22])    >= min(psram_free[3..12])
   for all m in M, for all k in [5..22]:
     NOT (m[k] < m[k-1] && m[k-1] < m[k-2] && m[k-2] < m[k-3])

4. Zero Fragmentation Degradation:
   internal_largest[22] >= internal_largest[2] && dma_largest[22] >= dma_largest[2]
```
