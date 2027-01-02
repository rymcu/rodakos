# 桌面 Bento V2 应用声明式微件架构设计

[English](en/home-bento-widget-design.md)

状态：**架构契约已在 Phase 0 冻结（[#137](https://github.com/rymcu/rodakos/issues/137)），C++ 运行时与内置微件按 Phase 1–3 分阶段落地，尚未声明真机门禁通过。** 本规范在不削弱既有静态应用生命周期与两级编译期裁剪的前提下，将 `HomeApp` 从一维 `1×1` 图标网格扩展为支持 `1×1 / 2×1 / 2×2` 多尺寸卡片混排的应用声明式微件桌面。现行 `v:1` 分页与文件夹基线见 [桌面布局与文件夹设计](home-layout-design.md)，系统分层与裁剪规则见 [系统架构](architecture.md)、[架构 V2 蓝图](architecture-v2-blueprint.md) 与 [桌面图标视觉焕新](icon-visual-refresh.md)。

```mermaid
flowchart TD
  PWT["phone_widget_types.h (Pure C++17 Stdlib, Zero LVGL / ESP-IDF Headers)"] --> PWR["phone_widget_registry.h/.cc (Fixed-Capacity Deep-Copy Table)"]
  PWR --> HLM["home_layout_model.h (Document / Projection / RenderPlan / 12-bit Mask)"]
  PWT --> PW["phone_widget.h + phone_widget_alloc.cc (Stage A apps + LVGL 9.3)"]
  HLM --> TEST["tests/app_model (Strict C++17 + RODAKOS_WIDGET_MODEL_TEST=1)"]
  PW --> HOME["HomeApp SPIRAM Slot Table + SyncPrivacyMask + Three-Barrier Unmount"]
```

## 1. 头文件解耦、应用归属裁剪与 C++17 描述符契约

微件不属于独立后台进程或动态脚本插件。每个微件描述符 `PhoneWidgetDescriptor` 紧邻归属 `PhoneApp` 声明在同一目录（`rodakos_modules/rodakos_apps/apps/*`），共用同一组 Stage A 特性与 Stage B `CONFIG_RODAKOS_APP_*` 编译宏。当某个内置应用在编译期关闭时，所属微件源文件同步从 `rodakos_modules/rodakos_apps/CMakeLists.txt` 的编译列表中剔除，不注册描述符且不残留死代码。运行期挂载微件卡片时，宿主只构造轻量 `PhoneWidget` 视图实例并读取 `PhoneServices` 定长 POD 快照，**不得**实例化归属 `PhoneApp`，也**不得**在挂载回调内开启摄像头、麦克风或编解码器硬件。

为确保纯模型单测 `tests/app_model/CMakeLists.txt` 在无 LVGL 与无 ESP-IDF 头文件的环境下直接编译真实注册表，微件头文件在 `rodakos_modules/rodakos_ui/phone_os/*` 下拆分为纯标准库类型头与 LVGL 视图头：

```cpp
// phone_widget_types.h (pure C++17 stdlib; zero lvgl.h or esp_heap_caps.h includes)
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

命名空间级前置声明唯一持有默认函数实参 `= nullptr`，类内友元声明与后续模板定义均省略默认实参，严格符合 C++17 `[dcl.fct.default] p4`。`PhoneWidgetRegistry` 内嵌 16 槽位定长 `StoredDescriptor` 数组，在 `Register()` 时深拷贝全部字符串并校验 `create != nullptr`、ID 字符集、唯一 `default_span`、`max_instances ∈ [1, 12]` 与 `refresh_period_ms ∈ {0} ∪ [500, ∞)`，在 `Finalize(app_registry, has_spiram)` 时结合目标 PSRAM 状态计算 `available_on_target`。生产微件视图头 `phone_widget.h` 从单一布尔模板实参 `kPsramOnly` 同时生成 `kWidgetFlagPsramOnly` 标志与分配器回退策略：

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

构建与门禁同步规则：

- `rodakos_modules/rodakos_ui/CMakeLists.txt` 仅在 Stage A 启用 `apps` 时将 `phone_widget_registry.cc` 与 `phone_widget_alloc.cc` 加入 `_rodak_ui_shell`。
- `tests/display_service/run_stage_a_gate.py` 同步更新 `BASELINE_UI_SOURCES`、`SHELL_SOURCES` 与应用叶子源文件清单。
- `tests/mqtt_cloud_integration/test_header_isolation.py` 断言 `phone_widget_types.h` 与 `phone_widget_registry.h` 零 `<lvgl.h>` / `<esp_heap_caps.h>` 依赖；仅允许 `phone_widget_types.h` 保留 `#if defined(RODAKOS_WIDGET_MODEL_TEST)` 保护，禁止任何生产 CMake 或生产源码定义该宏，禁止 `tests/app_model` 以外调用 `MakeForModelTest()`，并由配对的正向与负向编译探针校验。

## 2. NVS v:2 紧凑元组 Schema、六分类零分配预验与持久化状态机

ESP-IDF 6.0.2 NVS 单字符串值上限为 `3,999 B`（不含末尾 `\0`，`NVS_CONST_CHUNK_MAX_SIZE = 4,000 B`）。桌面继续维持 `kHomeLayoutMaxJsonBytes = 3072` 上限，采用紧凑数组元组 Schema `v:2` 保存最多 8 页 `4×3` 二维网格（`cell = row * 4 + col ∈ [0..11]`）与超出 8 页的应用溢出队列（`overflow` 为空时省略该键）：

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

对于 7 字符规范应用 ID 基准集合，`v:1` 与 `v:2` 在 `rev = 0` 与 `rev = UINT32_MAX` 下的精确编码字节数如下（96 应用在 `v:2` 下仅 `1,785 B` / `1,794 B`，`cJSON` 节点数从 `292` 增至 `396`，须由第 6 节真机连续内存门禁兜底）：

| 7 字符根应用数 | `v:1` (`rev=0`) | `v:2` (`rev=0`) | `v:1` (`rev=UINT32_MAX`) | `v:2` (`rev=UINT32_MAX`) |
| ---: | ---: | ---: | ---: | ---: |
| `0` | `26 B` | `28 B` | `35 B` | `37 B` |
| `1` | `55 B` | `45 B` | `64 B` | `54 B` |
| `84` | `2,545 B` | `1,565 B` | `2,554 B` | `1,574 B` |
| `85` | `2,575 B` | `1,585 B` | `2,584 B` | `1,594 B` |
| `96` | `2,905 B` | `1,785 B` | `2,914 B` | `1,794 B` |
| `97` | `2,935 B` | `1,814 B` | `2,944 B` | `1,823 B` |

**全路径统一最坏修订号预算**：定义 `FitsSustainableBudget(doc) := FitsEncodedLimit(doc, UINT32_MAX) <= 3,072 B`。`kMissing` 默认布局生成、`v:1 -> v:2` 条件前插（仅在 `source_version == 1 && original_root_count <= 84 && reconciled_root_count <= 84` 且完整候选满足 `FitsSustainableBudget` 时前插默认微件第 0 页，其中 `reconciled_root_count = retained_root_count + pending_folder_overflow.size() + pending_new_apps.size()`）、已存在布局对账、编排候选编辑、`Save()` 与 `Reset()` 一律统一按 `FitsSustainableBudget` 校验。当既有布局对账后自身超出该预算（哪怕无新增应用）或追加新注册应用后超限时，完整保留 RAM 对账结果与原始 NVS，将装不下的新应用分流至只读 `ephemeral_overflow_apps`，独立置 `reconciled_over_budget = true` 与 `write_allowed = false`。

**两段式零分配根版本扫描器与 `cJSON` OOM 隔离**：在 `rodakos_modules/rodakos_apps/apps/home/home_layout_codec.cc` 调用 `cJSON` 之前，先运行零递归、零堆分配线性扫描器 `ScanRootSchemaVersion(json)`：

1. 对齐 `cJSON` 行为跳过可选的 3 字节前导 UTF-8 BOM（`\xEF\xBB\xBF`）。
2. 在 `1 <= depth <= 8` 范围内使用栈上 8 字节 `uint8_t container_stack[8]` 校验严格 RFC 8259 括号配对与语法；首次遇到 `depth > 8` 时永久锁存 `depth_exceeded_8 = true`，**不得**越界索引 `container_stack` 且**不得**提前返回 `kMalformed`，继续以有界整数 `depth` 与字符串/转义词法状态扫完全串识别 `depth == 1` 根成员。
3. 若发生以下任一破坏根边界可证性的损坏，立即永久锁存 `root_boundary_unreliable = true`：① `depth_exceeded_8 == true` 且全文结束时 `depth != 0`、或回落至 `depth <= 8` 时闭括号类型失配/下溢、或任意位置出现未闭合字符串/非法转义；② 无论 `depth_exceeded_8` 是否曾被锁存，凡在 `depth <= 8` 范围内发生语法错误且自错误点起的剩余字节中出现解码为 `"v"` 后接 `:` 的疑似键 Token（单纯浅层末尾截断 `"{\"v\":1,\"items\":["` 后无剩余 `"v":` Token，不触发锁存）。
4. 解码每个可靠根成员键的完整 RFC 8259 转义（`"\u0076"` 等价于 `"v"`），在版本整数每次乘加前检查 `acc > (UINT32_MAX - digit) / 10` 并永久锁存溢出标志，扫完全文后按互斥六分类表裁决：

| 互斥分类（自上而下首条命中） | 典型输入或故障场景 | `DecodeStatus` | 存储优先级与状态 | 允许 `Reset` |
| --- | --- | --- | --- | :---: |
| **1. 任一可靠根 `"v"` 为 `0`、`>= 3` 或锁存溢出** | `{"v":3}`、`{"\u0076":3}`、`{"v":1,"x":[[[[[[[[[0]]]]]]]]],"v":3}` | `kUnsupportedVersion` | P2 只读保护 | **禁止** |
| **2. 根 `"v"` 重复或值非合法非负整数** | `{"v":1,"v":2}`、`{"v":"3"}`、`{"v":-1}` | `kUnsafeToDecode` | P2 只读保护 | **禁止** |
| **3. 未能确认根 `"v"` 或 `root_boundary_unreliable`** | `""`、`"{`、`"{}"`、`{"v":1,"x":[[[[[[[[0]]]]]]]],"y":[0 @,"v":3]}` | `kUnsafeToDecode` | P2 只读保护 | **禁止** |
| **4. 唯一可靠确认 `v ∈ {1, 2}` 且零分配阶段已证明语法/超 8 层/NUL 损坏** | `{"v":1,"items":[`、`{"v":2,"pages":[[[[[[[[0]]]]]]]]}`（9 层） | `kMalformed` | P4 `kCorrupt` | **允许** |
| **5. 唯一可靠确认 `v ∈ {1, 2}` 且零分配语法合规，但 `cJSON`/容器分配失败或复核分歧** | 合法布局遭遇 `cJSON_New_Item` / `cJSON_strdup` / 容器 OOM | `kResourceError` / `kUnsafeToDecode` | **P2 只读保护** | **禁止** |
| **6. 唯一可靠确认 `v ∈ {1, 2}`，`cJSON` 建树成功且根 `"v"` 交叉复核一致** | 字段/元组/重复子键/`iid` 违规返 `kMalformed`（P4）；全量合规返 `kOk` | `kMalformed` 或 `kOk` | P4 `kCorrupt` 或 P5/P7 `kLoaded` | **允许** |

**`HomeLayoutStore` 自顶向下 P1–P7 权限矩阵与写后重算**（`rodakos_modules/rodakos_apps/apps/home/home_layout_store.cc`）：

- **P1（会话已调用 `FreezeWrites()`）**、**P2（`kUnsupportedVersion` / `kUnsafeToDecode` / `kResourceError` / 类型错误 / 超 `3,072 B` / 读取 I/O 错误）** 与 **P3（`kMissing` 默认布局自身超 `FitsSustainableBudget`）**：`write_allowed = false, reset_allowed = false`。
- **P4（已排除 OOM 的确定性已知版本损坏 `kCorrupt`）**：`write_allowed = false, reset_allowed = true`，`Reset` 写 `next_revision = 1`。
- **P5（已加载合法 `v:1/v:2`，但 `current_revision == UINT32_MAX` 或 `reconciled_over_budget == true`）**：`write_allowed = false, reset_allowed = true`；`current_revision == UINT32_MAX` 时直接调用 `Save()` 仍返回 `kRevisionOverflow`，调用 `Reset()` 恒写 `next_revision = 0`（其余 P5 情况写 `current_revision + 1`）。
- **P6（常规 `kMissing`，显式置 `has_editable_source_ = true, current_revision_ = 0`）** 与 **P7（常规已加载合法 `v:1/v:2`）**：`write_allowed = true, reset_allowed = true`。
- `Save` 与 `Reset` 固定先执行 `CheckSource()` CAS 比对（冲突或读取错误立即 `FreezeWrites()` 入 P1，无论候选是否超预算），CAS 通过后再校验模型与 `FitsSustainableBudget`（超限返 `kTooLarge` 且不冻结会话）；`Commit()` 成功后立即重算权限，使 `UINT32_MAX - 1 -> UINT32_MAX` 保存成功后当场转入 P5 只读态。Phase 1 同步更新 `tests/app_model/home_layout_test.cc` 中 `L123–139`、`L158–163`、`L1209`、`L1219–1223` 与 `L1318–1322` 共 5 处既有版本与损坏断言。

## 3. 三层投影模型、整卡折叠数学与四类来源原子编辑

为彻底消除 `All Apps` 末格入口裁断跨格微件以及裁剪构建下丢失微件配置的问题，桌面数据流拆分为三层纯函数结构：

1. **`HomeLayoutDocument`（持久化真值层）**：原位保留所有合法页条目与 `overflow` 应用队列；当前构建被裁剪或因无 PSRAM 暂不可用的微件在 RAM 中标记 `kUnavailable` 原位保留，跨保存周期绝不静默丢弃。
2. **`HomeLayoutProjection`（二维网格投影层）**：
   - **阶段 A（普通空位优先回填）**：按 `page 0..7`、`cell 0..11` 顺序将 `doc.overflow` 前缀填入未被占用的 `1×1` 空位，剩余未上屏项记为 `K = remaining_doc_overflow + ephemeral_overflow_apps.size()`。
   - **阶段 B（末格整卡折叠）**：仅当 `K > 0` 时，在第 7 页末格 `cell = 11` 生成只读 `All Apps` 入口：若 `cell = 11` 为空则直接放置；若被 `1×1` 应用或已回填项占用则下推该项（`F = 1`）；若被文件夹或跨度面积 `F = w * h ∈ {1, 2, 4}` 的微件覆盖，则**整卡折叠移除该条目**（将文件夹内成员或微件折叠提示送入 `All Apps`，决不撕裂 `2×1` / `2×2` 矩形），并在新腾出的 `F - 1` 个前序 `1×1` 空格（`F = 2` 腾出 1 格，`F = 4` 腾出 3 格）中按序回填剩余溢出应用，使最终 `All Apps` 容纳数恒满足 `R = max(0, 1 + K - F)`（微件折叠时不计入应用数但展示折叠提示行）。
3. **`HomePageRenderPlan`（三页驻留窗口计划）**：沿用“当前页 -> 上一页 -> 下一页”最多 3 页常驻 LVGL 子树策略，页锚点扩展为支持微件唯一 `iid` 的强类型键。

编排器针对四类投影条目来源 `HomeItemOrigin` 执行原子候选事务：

- **`kVirtualAllApps`**：纯虚拟聚合入口，禁止选中、移动、缩放或移入文件夹。
- **`kEphemeralOverflow`**：仅在 `reconciled_over_budget == true` 时出现，此时整机桌面只读，禁止常规编排保存。
- **`kDocOverflow`（阶段 A 回填上屏项）与 `kDocPageCell`**：任何编排事务复制出候选 `candidate` 后，首步调用 `MaterializeBackfilledOverflow(candidate)` 将当前已回填上屏的前缀显式写入对应页格位，使回填项获得真实 `12-bit` 占用掩码；随后释放旧掩码、校验目标矩形 `(col + w <= 4, row + h <= 3)` 与剩余掩码零重叠、校验 `FitsSustainableBudget(candidate)`，失败时原草稿与原 `overflow` 顺序保持不变。

## 4. SPIRAM 槽位表、LVGL 串行异步所有权、三栅栏卸载与同传隐私状态机

**严格 SPIRAM 槽位表与无损降级**：`HomeApp`（`rodakos_modules/rodakos_apps/apps/home/home_app.cc`）通过 `AllocatePhoneWidgetStorage(sizeof(HomeWidgetPageTable), alignof(HomeWidgetPageTable), false)` + placement `new` 将 `8×12` 固定槽位表强制分配于 SPIRAM，析构时显式调用表析构函数后释放，表本体消耗 `0 B` 内部 SRAM 且 96 个槽位地址恒定。若 SPIRAM 分配返回 `nullptr`，**不得**回退侵占内部 SRAM，桌面进入微件静态占位安全模式（应用、文件夹、`All Apps` 与翻页照常可用，且**不得**改写或剔除 NVS 用户布局）。

**LVGL 串行执行域与异步载荷所有权守恒**：`PendingWidgetAction`（上限 4 个并发，每个独立堆分配并携带 `{owner, ui_gen, page, cell, mount_gen, iid, kind, arg}`）严格遵守五大 `PhoneUiLock` 串行执行域不变量——全部提交、入表、取消、回调接管摘表与宿主销毁均在同一 `PhoneUiLock` 串行域内执行；单实例至多提交一次；禁止外部模块删除其 LVGL 定时器；提交成功与入表同一临界区无重入窗口；回调入口首条语句先接管 RAII 所有权并从 `owner->pending_widget_actions_` 清零自身槽位。所有路径满足恰好一次释放：

| 路径 | 触发事件 | 摘表时机 | 最终释放责任方 | 释放次数 |
| :---: | --- | --- | --- | :---: |
| **1** | 并发槽满或分配返回 `nullptr` | 未入表 | 无已分配载荷 | `0` |
| **2** | `lv_async_call` 返回非 `LV_RESULT_OK` | 未入表 | 提交者立即释放 | `1` |
| **3** | `CancelPendingWidgetActions` 中 `lv_async_call_cancel == LV_RESULT_OK` | 取消者先清零表项并置 `owner = nullptr` | 取消者立即释放（重复取消幂等跳过） | `1` |
| **4A -> 4B** | 测试夹具模拟定时器已出队且 `in_flight_dispatched == true` 证明回调必达 | 阶段 4A 清零表项并置 `owner = nullptr` | 阶段 4B 迟到回调首行 RAII 释放（同一生命周期两阶段） | `1` |
| **4C** | 表项非空、取消返 `LV_RESULT_INVALID` 且 `in_flight_dispatched == false` | 取消者清零表项并记录 `ESP_LOGE` 不变量异常 | 串行锁内确认无定时器且无在途回调，取消者立即确定性回收 | `1` |
| **5 / 6** | 回调到达后代际/门禁失配，或全量复核通过执行业务动作 | 回调进入任何业务逻辑前先清零表项并拷贝局部参数 | 业务动作后**不得**再访问 `owner`，函数末尾由入口 RAII 释放 | `1` |

**三栅栏整页卸载 `UnmountPageWidgets(page)`**：远端页淘汰、主题重建与界面销毁**不得**在槽位循环内逐个调用 `lv_obj_clean`——栅栏 1 先将该页全部 `kMounted` 槽置为 `kUnmounting`、递增 `mount_gen` 并先行关闭归属该页的 `kWidgetSheet`（触发唯一一次 `OnSheetClosed`）；栅栏 2 在 LVGL 子树完整存活期遍历 `kUnmounting` 槽调用 `OnVisibilityChanged` 与 `OnUnmount`（跳过已在挂载失败当下完成清理的 `kFailedPlaceholder` 槽）；栅栏 3 执行**单次** `lv_obj_clean(page_tiles_[page])` 并重置全部实例指针。

**`SyncPrivacyMask(bool force_active)` 统一隐私状态机**：`applied_privacy_mask_` 严格定义为**已向当前全部已挂载驻留微件同步生效的隐私状态**（除 `0` 挂载槽位的 `CreateUi / DestroyUi` 初始化外，任何路径**不得**未同步驻留槽位便直接覆写该字段）：

- `OnScreenShareStarting()`（在 `rodakos_modules/rodakos_ui/phone_os/display_service.cc` 置 `capture_publishing_ = true` 后、首帧刷新前持锁同步触发）无条件调用 `SyncPrivacyMask(true)`，立即关闭隐私微件 Sheet 并幂等强刷全部驻留隐私微件遮罩（`ApplyPrivacyMask(ctx, true)` 返回 `false` 时宿主隐藏 `content_box` Fail-Closed）。
- `PopulateHomePage(page)` 首步先调用 `SyncPrivacyMask(false)` 将既有驻留旧页同步至最新状态（彻底消除 `< 500 ms` 短同传停止后立即翻页导致旧页卡死遮罩，以及首帧钩子前翻页漏遮罩两类反例），新挂载隐私微件在同一 LVGL 锁帧首次可见前同步完成遮罩。
- `OnResume()` 与每次 `500 ms` 调度节拍均调用 `SyncPrivacyMask(false)`；遮罩生效期间自定义微件的定时 `OnRefresh` **必须**维持脱敏文本；解除遮罩时严格保持 `content_box` 隐藏，先执行 `ApplyPrivacyMask(ctx, false)` 与 `OnRefresh(ctx)`，完成后最后一步才清除 `LV_OBJ_FLAG_HIDDEN`。
- `rodakos_modules/rodakos_ui/phone_os/phone_shell.h` 公开只读 `interaction_state()` 与持锁 `RefreshVoiceOverlayNow()`，使桌面模态框开关同帧联动收放底部语音字幕条。

## 5. 手势仲裁、单调调度、首批 8 款微件门控与桌面几何

- **统一按压仲裁与单调截止时间调度**：主卡与右侧单个 `>= 44×40 px` 快捷子热区共用 `HomePressArbitrator`（位移平方 `>= 100` 即 `10 px` 或滚动激活时立即取消短按与长按，在 `LV_EVENT_PRESS_LOST` 与 `LV_EVENT_INDEV_RESET` 上清空按压标志，动作触发点复核非远控与 `!shell_state.blocks_widget_interaction()`）。废除计数分频，全部改用 `static_cast<uint32_t>(now_ms - last_due_ms) >= period_ms`：消息红点 `500 ms`、顶栏时钟与 Wi-Fi `1,000 ms`、电池采样保持 `30,000 ms` 不变；`83 ms` `OnAnimateTick(now_ms)` 仅在 `visibility.can_animate()` 为真且活跃页含动画微件时开启，回调内**不得**访问任何带锁 `PhoneServices` 接口；恢复前台时单次刷新并重置截止时间，绝不追帧。
- **独立桌面几何与普惠体图标盒**：不修改全局 `rodakos_layout_config`（保留其他内置应用的 `28 / 192 / 20` 布局）；`HomeApp` 独立采用 `24 px` 顶栏 + `198 px` 网格区（`1×1 = 73×60 px`、`2×1 = 150×60 px`、`2×2 = 150×126 px`）+ `18 px` 页码栏，`1×1` 格子采用 `38×38 px` 底板（圆角 `11 px`）+ `2 px` 间距 + `20 px` 单行标题盒（匹配 `font_puhui_16_4` 真实 `20 px` 行高），继续使用零额外子对象的绘制事件渲染并同步更新 [桌面图标视觉焕新](icon-visual-refresh.md) 像素断言。
- **首批 8 款内置应用微件与农历三因子门控**：

| 微件 ID | 归属应用与编译门控宏 | `kPsramOnly` | 支持跨度（默认） | 特殊标志与现行真实数据源 |
| --- | --- | :---: | --- | --- |
| `dak.companion` | `assistant`（`RODAKOS_APP_ASSISTANT`） | `false` | `2×1, 2×2`（`2×2`） | `kWidgetFlagAnimated`；`500 ms` 采样 `VoiceTurnProgressProvider`，`83 ms` 纯内存推进帧相位 |
| `clock.digital` | `clock`（`RODAKOS_APP_CLOCK`） | `false` | `2×1, 2×2`（`2×1`） | `kWidgetFlagClockProvider`；`TimeService` + `CLOCK × CALENDAR × CONFIG_RODAKOS_UI_LUNAR_FONT` 三因子门控 |
| `clock.focus` | `clock`（`RODAKOS_APP_CLOCK`） | `false` | `1×1, 2×1`（`1×1`） | 桌面会话级定长番茄倒计时状态 + 二级 Sheet 启停/重置 |
| `inbox.summary` | `messages`（`RODAKOS_APP_MESSAGES`） | `false` | `2×1, 2×2`（`2×1`） | `kWidgetFlagPrivacyMask`；`InboxSummaryProvider::GetInboxSummary()` |
| `music.player` | `music`（`RODAKOS_APP_MUSIC`） | `true` | `2×1, 2×2`（`2×1`） | `MusicPlayerService` 播放状态快照 + 二级 Sheet 曲目控制 |
| `camera.guard` | `camera`（`RODAKOS_APP_CAMERA`） | `true` | `1×1, 2×1`（`1×1`） | 纯静态镜头隐私占位，挂载期严禁给摄像头上电，点击进入独占 `CameraApp` |
| `system.health` | `system`（`RODAKOS_APP_SYSTEM_INFO`） | `false` | `1×1, 2×1`（`2×1`） | `BatteryStateProvider` + `heap_caps_get_largest_free_block` |
| `smart.light` | `smart`（`RODAKOS_APP_SMART`） | `false` | `1×1, 2×1`（`2×1`） | `kWidgetFlagParameterized \| kWidgetFlagPrivacyMask`；绑定稳定灯 ID 的 `LightService` + 调光滑杆 Sheet |

其中 `clock.digital` 仅在 `RODAKOS_APP_CLOCK`、`RODAKOS_APP_CALENDAR` 与 `CONFIG_RODAKOS_UI_LUNAR_FONT` 三者同时启用时声明 `LV_FONT_DECLARE(font_puhui_lunar_12_4)` 并调用 `lunar_calendar`，任一条件缺失时自动降级为公历星期且不引用农历字库符号，确保 `tests/home_ui/CMakeLists.txt` 全部 10 套字库链接图校验通过。

## 6. 分阶段交付边界、10 点内存门禁与 21 样本对称防漏方程

10 个标准资源采样点每个均要求真机满足 **`internal_largest >= 8,192 B` 且 `dma_largest >= 8,192 B`**，其中 `Save()` 按真实生命周期拆分为 `CheckSource()` 回读峰值（`save_cas_read_peak`）与 `Persist()` 编码树加输出串峰值（`save_encode_tree_peak`）：`1. 冷启动三子点`、`2. v:1->v:2 迁移候选峰值`、`3. 三页驻留就绪 (window_3pages_ready)`、`4. 跨页淘汰挂载过渡`、`5. 编排三模型并存峰值`、`6. Save 双顺序子峰值`、`7. 主题重建三子点`、`8. Bottom Sheet 打开/滑杆提交/关闭`、`9. 屏幕同传首帧遮罩/翻页/恢复`、`10. 全 8 款微件 + 相机启停 + 实时语音多轮并发`。

- **Phase 2 生产固件**（仅含只读 `clock.digital`）：真机执行采样点 `1..7`、点 `9` 基础同传链路及 `esp_ptr_external_ram(widget_table_.get()) == true` 断言。
- **Phase 2 宿主隔离测试夹具**（仅存于 `tests/home_ui`，不链入生产固件）：使用 `test.sheet_slider` 与 `test.private_failclosed` / `test.private_custom` 在 ASan/LSan 下完整覆盖点 `8` 滑杆 Sheet、点 `9` 隐私首帧遮罩与短同传翻页恢复，以及 `widget_table_ == nullptr` 安全降级桌面。
- **Phase 3 生产固件**（全部 8 款真实微件启用）：真机完整执行全部采样点 `1..10`。

在离线静默条件下连续运行 22 轮完整对称往返（`Page 1 -> 2 -> 0 -> 1`、开关 Sheet、进退编排、`Theme A -> B -> A` 双切换归位，排空全部 LVGL 异步队列后回到 `window_3pages_ready` 规范态），前 2 轮热身后完整归档第 `2..22` 轮共 21 个样本 `S[2..22]`（`internal_min_free` 仅作历史水位记录），**必须**同时满足以下机械判定方程，并由宿主 ASan/LSan 零泄漏报告与真机串口日志分别独立出证：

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
