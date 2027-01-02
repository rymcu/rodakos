#pragma once

#include "phone_os/phone_widget_types.h"

#include <array>
#include <cstddef>
#include <string_view>

class PhoneAppRegistry;

namespace rodakos {

class PhoneWidgetRegistry {
public:
    struct StoredDescriptor {
        char id[kHomeWidgetIdMaxBytes + 1] = {};
        char owner_app_id[kHomeAppIdMaxBytes + 1] = {};
        char title[kHomeWidgetTitleMaxBytes + 1] = {};
        char icon[kHomeWidgetIconMaxBytes + 1] = {};
        PhoneWidgetDescriptor descriptor{};
        bool available_on_target = false;

        StoredDescriptor() noexcept = default;
        StoredDescriptor(const StoredDescriptor& other) noexcept;
        StoredDescriptor& operator=(const StoredDescriptor& other) noexcept;
        StoredDescriptor(StoredDescriptor&& other) noexcept;
        StoredDescriptor& operator=(StoredDescriptor&& other) noexcept;
    };

    class EntryView {
    public:
        constexpr EntryView() noexcept = default;
        constexpr EntryView(const StoredDescriptor* data, size_t size) noexcept
            : data_(data), size_(size) {}

        constexpr const StoredDescriptor* data() const noexcept { return data_; }
        constexpr size_t size() const noexcept { return size_; }
        constexpr bool empty() const noexcept { return size_ == 0; }
        constexpr const StoredDescriptor* begin() const noexcept { return data_; }
        constexpr const StoredDescriptor* end() const noexcept {
            return data_ == nullptr ? nullptr : data_ + size_;
        }
        constexpr const StoredDescriptor& operator[](size_t index) const noexcept {
            return data_[index];
        }

    private:
        const StoredDescriptor* data_ = nullptr;
        size_t size_ = 0;
    };

    PhoneWidgetRegistry() noexcept = default;

    bool Register(const PhoneWidgetDescriptor& desc);
    bool Finalize(const PhoneAppRegistry& app_registry, bool has_spiram);

    const StoredDescriptor* Find(std::string_view id) const noexcept;
    const PhoneWidgetDescriptor* FindDescriptor(std::string_view id) const noexcept;
    bool IsAvailableOnTarget(std::string_view id) const noexcept;
    bool ValidateWidgetParam(std::string_view id, std::string_view param) const;

    EntryView entries() const noexcept { return EntryView(entries_.data(), count_); }
    size_t size() const noexcept { return count_; }
    bool finalized() const noexcept { return finalized_; }
    bool valid() const noexcept { return valid_; }
    bool has_spiram() const noexcept { return has_spiram_; }

private:
    static PhoneWidgetDescriptor MakeBoundView(const StoredDescriptor& slot,
                                               const PhoneWidgetDescriptor& source) noexcept;

    std::array<StoredDescriptor, kHomeMaxRegisteredWidgets> entries_{};
    size_t count_ = 0;
    bool finalized_ = false;
    bool valid_ = true;
    bool has_spiram_ = false;
};

}  // namespace rodakos
