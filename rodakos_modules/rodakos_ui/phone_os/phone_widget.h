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

#if !defined(ESP_PLATFORM)
using PhoneWidgetAllocFailHook =
    bool (*)(size_t size, size_t alignment, bool allow_internal_fallback) noexcept;
void SetPhoneWidgetAllocFailHookForHostTest(PhoneWidgetAllocFailHook hook) noexcept;
#endif

template <typename T, bool kPsramOnly>
PhoneWidgetPtr CreateBoundPhoneWidget() noexcept {
    static_assert(std::is_base_of<PhoneWidget, T>::value, "T must derive from PhoneWidget");
    static_assert(std::is_default_constructible<T>::value, "T must be default constructible");
    void* raw = AllocatePhoneWidgetStorage(sizeof(T), alignof(T), !kPsramOnly);
    if (raw == nullptr) {
        return PhoneWidgetPtr(nullptr, PhoneWidgetDeleter{nullptr, nullptr});
    }
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    T* obj = nullptr;
    try {
        obj = ::new (raw) T();
    } catch (...) {
        FreePhoneWidgetStorage(raw);
        return PhoneWidgetPtr(nullptr, PhoneWidgetDeleter{nullptr, nullptr});
    }
#else
    T* obj = ::new (raw) T();
#endif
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
    const uint8_t psram_bit =
        static_cast<uint8_t>(kPsramOnly ? kWidgetFlagPsramOnly : kWidgetFlagNone);
    const uint8_t flags = static_cast<uint8_t>(clean | psram_bit);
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
