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
class PhoneWidgetRegistry;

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
    constexpr PhoneWidgetDescriptor() = default;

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
        bool (*validate_param)(std::string_view) = nullptr,
        PhoneWidgetPtr (*create)() = &NullTestFactory) {
        return PhoneWidgetDescriptor(
            id, owner_app_id, title, icon, supported_spans, default_span, max_instances, flags,
            refresh_period_ms, create, validate_param);
    }
#endif

private:
    friend class PhoneWidgetRegistry;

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
