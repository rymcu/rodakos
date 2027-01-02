#include "phone_os/phone_widget_registry.h"

#include "phone_os/phone_app_registry.h"

#include <cstring>

#if __has_include(<esp_log.h>)
#include <esp_log.h>
#define RODAKOS_WIDGET_LOGE(...) ESP_LOGE(__VA_ARGS__)
#define RODAKOS_WIDGET_LOGI(...) ESP_LOGI(__VA_ARGS__)
#else
namespace rodakos::detail {
template <typename... Args>
inline void IgnoreWidgetLog(const char*, const char*, const Args&...) noexcept {}
}  // namespace rodakos::detail
#define RODAKOS_WIDGET_LOGE(...) ::rodakos::detail::IgnoreWidgetLog(__VA_ARGS__)
#define RODAKOS_WIDGET_LOGI(...) ::rodakos::detail::IgnoreWidgetLog(__VA_ARGS__)
#endif

namespace rodakos {
namespace {

[[maybe_unused]] constexpr const char* TAG = "PhoneWidgetRegistry";
constexpr uint8_t kAllWidgetSpansMask = 0x07u;
constexpr uint8_t kAllWidgetFlagsMask = 0x1Fu;

constexpr bool IsLowerAsciiAlnum(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
}

constexpr bool IsUtf8Continuation(unsigned char byte) noexcept {
    return byte >= 0x80u && byte <= 0xBFu;
}

bool BoundedStringView(const char* raw, size_t max_bytes, std::string_view& out) noexcept {
    if (raw == nullptr) {
        return false;
    }
    for (size_t i = 0; i <= max_bytes; ++i) {
        if (raw[i] == '\0') {
            out = std::string_view(raw, i);
            return true;
        }
    }
    return false;
}

bool IsValidWidgetId(std::string_view id) noexcept {
    if (id.empty() || id.size() > kHomeWidgetIdMaxBytes) {
        return false;
    }
    if (!IsLowerAsciiAlnum(id.front()) || !IsLowerAsciiAlnum(id.back())) {
        return false;
    }
    char prev = '\0';
    for (char ch : id) {
        if (!IsLowerAsciiAlnum(ch) && ch != '_' && ch != '.') {
            return false;
        }
        if (prev == '.' && ch == '.') {
            return false;
        }
        prev = ch;
    }
    return true;
}

bool IsValidOwnerAppId(std::string_view owner_app_id) noexcept {
    if (owner_app_id.empty() || owner_app_id.size() > kHomeAppIdMaxBytes ||
        owner_app_id == "home") {
        return false;
    }
    for (char ch : owner_app_id) {
        if (!IsLowerAsciiAlnum(ch) && ch != '_') {
            return false;
        }
    }
    return true;
}

bool IsValidUtf8(std::string_view value, bool reject_ascii_controls) noexcept {
    size_t index = 0;
    while (index < value.size()) {
        const auto first = static_cast<unsigned char>(value[index]);
        if (first == 0u) {
            return false;
        }
        if (first <= 0x7Fu) {
            if (reject_ascii_controls && (first < 0x20u || first == 0x7Fu)) {
                return false;
            }
            ++index;
            continue;
        }
        if (first >= 0xC2u && first <= 0xDFu) {
            if (index + 1 >= value.size() ||
                !IsUtf8Continuation(static_cast<unsigned char>(value[index + 1]))) {
                return false;
            }
            index += 2;
            continue;
        }
        if (first >= 0xE0u && first <= 0xEFu) {
            if (index + 2 >= value.size()) {
                return false;
            }
            const auto second = static_cast<unsigned char>(value[index + 1]);
            const auto third = static_cast<unsigned char>(value[index + 2]);
            const bool valid_second = first == 0xE0u
                                          ? (second >= 0xA0u && second <= 0xBFu)
                                      : first == 0xEDu
                                          ? (second >= 0x80u && second <= 0x9Fu)
                                          : IsUtf8Continuation(second);
            if (!valid_second || !IsUtf8Continuation(third)) {
                return false;
            }
            index += 3;
            continue;
        }
        if (first >= 0xF0u && first <= 0xF4u) {
            if (index + 3 >= value.size()) {
                return false;
            }
            const auto second = static_cast<unsigned char>(value[index + 1]);
            const auto third = static_cast<unsigned char>(value[index + 2]);
            const auto fourth = static_cast<unsigned char>(value[index + 3]);
            const bool valid_second = first == 0xF0u
                                          ? (second >= 0x90u && second <= 0xBFu)
                                      : first == 0xF4u
                                          ? (second >= 0x80u && second <= 0x8Fu)
                                          : IsUtf8Continuation(second);
            if (!valid_second || !IsUtf8Continuation(third) || !IsUtf8Continuation(fourth)) {
                return false;
            }
            index += 4;
            continue;
        }
        return false;
    }
    return true;
}

constexpr bool IsSingleValidSpan(PhoneWidgetSpan span) noexcept {
    return span == PhoneWidgetSpan::k1x1 ||
           span == PhoneWidgetSpan::k2x1 ||
           span == PhoneWidgetSpan::k2x2;
}

}  // namespace

PhoneWidgetRegistry::StoredDescriptor::StoredDescriptor(
    const StoredDescriptor& other) noexcept
    : available_on_target(other.available_on_target) {
    std::memcpy(id, other.id, sizeof(id));
    std::memcpy(owner_app_id, other.owner_app_id, sizeof(owner_app_id));
    std::memcpy(title, other.title, sizeof(title));
    std::memcpy(icon, other.icon, sizeof(icon));
    descriptor = MakeBoundView(*this, other.descriptor);
}

PhoneWidgetRegistry::StoredDescriptor& PhoneWidgetRegistry::StoredDescriptor::operator=(
    const StoredDescriptor& other) noexcept {
    if (this != &other) {
        std::memcpy(id, other.id, sizeof(id));
        std::memcpy(owner_app_id, other.owner_app_id, sizeof(owner_app_id));
        std::memcpy(title, other.title, sizeof(title));
        std::memcpy(icon, other.icon, sizeof(icon));
        available_on_target = other.available_on_target;
        descriptor = MakeBoundView(*this, other.descriptor);
    }
    return *this;
}

PhoneWidgetRegistry::StoredDescriptor::StoredDescriptor(
    StoredDescriptor&& other) noexcept
    : StoredDescriptor(static_cast<const StoredDescriptor&>(other)) {}

PhoneWidgetRegistry::StoredDescriptor& PhoneWidgetRegistry::StoredDescriptor::operator=(
    StoredDescriptor&& other) noexcept {
    return *this = static_cast<const StoredDescriptor&>(other);
}

PhoneWidgetDescriptor PhoneWidgetRegistry::MakeBoundView(
    const StoredDescriptor& slot,
    const PhoneWidgetDescriptor& source) noexcept {
    if (source.id() == nullptr) {
        return PhoneWidgetDescriptor{};
    }
    return PhoneWidgetDescriptor(
        slot.id,
        slot.owner_app_id,
        slot.title,
        slot.icon,
        source.supported_spans(),
        source.default_span(),
        source.max_instances(),
        source.flags(),
        source.refresh_period_ms(),
        source.create(),
        source.validate_param());
}

bool PhoneWidgetRegistry::Register(const PhoneWidgetDescriptor& desc) {
    auto reject = [&](const char* reason) {
        RODAKOS_WIDGET_LOGE(TAG, "Rejected widget registration: %s", reason);
        valid_ = false;
        return false;
    };

    if (finalized_) {
        return reject("registry already finalized");
    }
    if (count_ >= kHomeMaxRegisteredWidgets) {
        return reject("registry full");
    }
    if (desc.create() == nullptr) {
        return reject("null widget factory");
    }

    std::string_view id_sv;
    if (!BoundedStringView(desc.id(), kHomeWidgetIdMaxBytes, id_sv) ||
        !IsValidWidgetId(id_sv)) {
        return reject("invalid widget id");
    }
    for (size_t i = 0; i < count_; ++i) {
        if (std::string_view(entries_[i].id) == id_sv) {
            return reject("duplicate widget id");
        }
    }

    std::string_view owner_sv;
    if (!BoundedStringView(desc.owner_app_id(), kHomeAppIdMaxBytes, owner_sv) ||
        !IsValidOwnerAppId(owner_sv)) {
        return reject("invalid owner_app_id");
    }

    std::string_view title_sv;
    if (!BoundedStringView(desc.title(), kHomeWidgetTitleMaxBytes, title_sv) ||
        title_sv.empty() || !IsValidUtf8(title_sv, true)) {
        return reject("invalid widget title");
    }

    std::string_view icon_sv;
    if (!BoundedStringView(desc.icon(), kHomeWidgetIconMaxBytes, icon_sv) ||
        !IsValidUtf8(icon_sv, false)) {
        return reject("invalid widget icon");
    }

    const uint8_t spans = desc.supported_spans();
    const uint8_t default_bit = static_cast<uint8_t>(desc.default_span());
    if (spans == 0u || (spans & ~kAllWidgetSpansMask) != 0u ||
        !IsSingleValidSpan(desc.default_span()) || (spans & default_bit) == 0u) {
        return reject("invalid widget span mask");
    }

    if (desc.max_instances() < 1u || desc.max_instances() > kHomeCellsPerPage) {
        return reject("max_instances out of [1, 12]");
    }

    const uint8_t flags = desc.flags();
    if ((flags & ~kAllWidgetFlagsMask) != 0u) {
        return reject("unknown widget flags");
    }
    const bool parameterized = (flags & kWidgetFlagParameterized) != 0u;
    if (parameterized ? (desc.validate_param() == nullptr)
                      : (desc.validate_param() != nullptr)) {
        return reject("parameterized flag and validate_param mismatch");
    }

    if (desc.refresh_period_ms() != 0u && desc.refresh_period_ms() < 500u) {
        return reject("refresh_period_ms in (0, 500)");
    }

    StoredDescriptor& slot = entries_[count_];
    slot = StoredDescriptor{};
    std::memcpy(slot.id, id_sv.data(), id_sv.size());
    slot.id[id_sv.size()] = '\0';
    std::memcpy(slot.owner_app_id, owner_sv.data(), owner_sv.size());
    slot.owner_app_id[owner_sv.size()] = '\0';
    std::memcpy(slot.title, title_sv.data(), title_sv.size());
    slot.title[title_sv.size()] = '\0';
    if (!icon_sv.empty()) {
        std::memcpy(slot.icon, icon_sv.data(), icon_sv.size());
    }
    slot.icon[icon_sv.size()] = '\0';
    slot.available_on_target = false;
    slot.descriptor = MakeBoundView(slot, desc);
    ++count_;
    return true;
}

bool PhoneWidgetRegistry::Finalize(const PhoneAppRegistry& app_registry, bool has_spiram) {
    if (finalized_) {
        return valid_;
    }

    finalized_ = true;
    has_spiram_ = has_spiram;

    const auto& apps = app_registry.apps();
    for (size_t i = 0; i < count_; ++i) {
        StoredDescriptor& entry = entries_[i];
        const std::string_view owner_id(entry.owner_app_id);
        bool owner_available = false;
        for (const auto& app : apps) {
            if (app.id == owner_id && app.show_on_home) {
                owner_available = true;
                break;
            }
        }
        const bool psram_ok =
            (entry.descriptor.flags() & kWidgetFlagPsramOnly) == 0u || has_spiram;
        entry.available_on_target = owner_available && psram_ok;
    }

    RODAKOS_WIDGET_LOGI(TAG, "Widget registry finalized with %u widgets (spiram=%d, valid=%d)",
                        static_cast<unsigned>(count_), has_spiram ? 1 : 0, valid_ ? 1 : 0);
    return valid_;
}

const PhoneWidgetRegistry::StoredDescriptor* PhoneWidgetRegistry::Find(
    std::string_view id) const noexcept {
    for (size_t i = 0; i < count_; ++i) {
        if (std::string_view(entries_[i].id) == id) {
            return &entries_[i];
        }
    }
    return nullptr;
}

const PhoneWidgetDescriptor* PhoneWidgetRegistry::FindDescriptor(
    std::string_view id) const noexcept {
    const StoredDescriptor* entry = Find(id);
    return entry != nullptr ? &entry->descriptor : nullptr;
}

bool PhoneWidgetRegistry::IsAvailableOnTarget(std::string_view id) const noexcept {
    const StoredDescriptor* entry = Find(id);
    return entry != nullptr && entry->available_on_target;
}

bool PhoneWidgetRegistry::ValidateWidgetParam(std::string_view id,
                                              std::string_view param) const {
    const StoredDescriptor* entry = Find(id);
    if (entry == nullptr) {
        return false;
    }
    if ((entry->descriptor.flags() & kWidgetFlagParameterized) != 0u) {
        const auto validate_fn = entry->descriptor.validate_param();
        return validate_fn != nullptr &&
               param.size() <= kHomeWidgetParamMaxBytes &&
               validate_fn(param);
    }
    return param.empty();
}

}  // namespace rodakos
