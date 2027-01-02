#include "apps/home/home_layout_model.h"

#include <algorithm>
#include <cstdio>
#include <inttypes.h>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace rodakos {
namespace {

bool IsContinuation(unsigned char value) {
    return value >= 0x80 && value <= 0xBF;
}

bool IsLowerAsciiAlnum(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
}

bool IsLowerHex(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
}

bool IsValidAppId(std::string_view value) {
    return !value.empty() && IsValidHomeUtf8(value);
}

bool IsValidMoveDirection(HomeMoveDirection direction) {
    return direction == HomeMoveDirection::kPrevious ||
           direction == HomeMoveDirection::kNext;
}

bool AddBoundedSize(size_t& total, size_t amount) {
    if (amount > std::numeric_limits<size_t>::max() - total) {
        return false;
    }
    total += amount;
    return true;
}

size_t DecimalDigits(uint32_t value) {
    size_t digits = 1;
    while (value >= 10u) {
        value /= 10u;
        ++digits;
    }
    return digits;
}

bool AddEncodedJsonStringBytes(size_t& total, std::string_view value) {
    if (!AddBoundedSize(total, 2)) {
        return false;
    }
    for (const char raw : value) {
        const auto ch = static_cast<unsigned char>(raw);
        size_t encoded_bytes = 1;
        if (ch == '"' || ch == '\\' || ch == '\b' || ch == '\f' || ch == '\n' || ch == '\r' ||
            ch == '\t') {
            encoded_bytes = 2;
        } else if (ch < 0x20u) {
            encoded_bytes = 6;
        }
        if (!AddBoundedSize(total, encoded_bytes)) {
            return false;
        }
    }
    return true;
}

struct MigrationResolver {
    std::unordered_map<std::string, std::string> mapping;
    std::unordered_set<std::string> ambiguous_sources;

    bool empty() const { return mapping.empty() && ambiguous_sources.empty(); }

    void Resolve(std::string& app_id) const {
        if (empty()) {
            return;
        }
        const std::string original = app_id;
        std::unordered_set<std::string> visited;
        while (true) {
            if (ambiguous_sources.find(app_id) != ambiguous_sources.end()) {
                app_id = original;
                return;
            }
            const auto next = mapping.find(app_id);
            if (next == mapping.end()) {
                return;
            }
            if (!visited.insert(app_id).second) {
                app_id = original;
                return;
            }
            app_id = next->second;
        }
    }
};

MigrationResolver BuildMigrationResolver(const std::vector<HomeAppIdMigration>& migrations) {
    MigrationResolver resolver;
    for (const auto& migration : migrations) {
        if (migration.version == 0 || !IsValidAppId(migration.old_id) ||
            !IsValidAppId(migration.new_id) || migration.old_id == migration.new_id) {
            continue;
        }
        const auto inserted = resolver.mapping.emplace(migration.old_id, migration.new_id);
        if (!inserted.second && inserted.first->second != migration.new_id) {
            resolver.ambiguous_sources.insert(migration.old_id);
        }
    }
    for (const auto& source : resolver.ambiguous_sources) {
        resolver.mapping.erase(source);
    }
    return resolver;
}

void SortPageEntriesByCell(std::vector<HomePageEntry>& entries) {
    std::sort(entries.begin(), entries.end(),
              [](const HomePageEntry& lhs, const HomePageEntry& rhs) {
                  return lhs.cell < rhs.cell;
              });
}

void SortProjectedSlotsByCell(std::vector<HomeProjectedSlot>& slots) {
    std::sort(slots.begin(), slots.end(),
              [](const HomeProjectedSlot& lhs, const HomeProjectedSlot& rhs) {
                  return lhs.entry.cell < rhs.entry.cell;
              });
}

struct DefaultWidgetSpec {
    const char* widget_id;
    uint8_t preferred_cell;
    PhoneWidgetSpan preferred_span;
};

constexpr std::array<DefaultWidgetSpec, 7> kDefaultPage0WidgetSpecs = {{
    {"clock.digital", 0, PhoneWidgetSpan::k2x1},
    {"dak.companion", 2, PhoneWidgetSpan::k2x2},
    {"inbox.summary", 4, PhoneWidgetSpan::k2x1},
    {"system.health", 8, PhoneWidgetSpan::k2x1},
    {"music.player", 10, PhoneWidgetSpan::k2x1},
    {"clock.focus", 10, PhoneWidgetSpan::k1x1},
    {"camera.guard", 11, PhoneWidgetSpan::k1x1},
}};

HomePageEntry NormalizePersistedEntry(HomePageEntry entry) {
    entry.availability = HomeWidgetAvailability::kAvailable;
    return entry;
}

HomeLayoutDocument NormalizePersistedDocument(HomeLayoutDocument doc) {
    doc.version = kHomeLayoutSchemaVersionV2;
    for (auto& page : doc.pages) {
        for (auto& entry : page.entries) {
            entry = NormalizePersistedEntry(std::move(entry));
        }
        SortPageEntriesByCell(page.entries);
    }
    return doc;
}

std::string NextSequentialWidgetIid(uint32_t& counter,
                                    const std::unordered_set<std::string>& existing_iids) {
    while (true) {
        ++counter;
        char buf[11] = {};
        std::snprintf(buf, sizeof(buf), "w_%08" PRIx32, counter);
        std::string candidate(buf);
        if (existing_iids.find(candidate) == existing_iids.end()) {
            return candidate;
        }
    }
}

HomeLayoutPage BuildDefaultWidgetPageWithIids(
    const PhoneWidgetRegistry& widget_registry,
    const std::unordered_set<std::string>& existing_iids) {
    HomeLayoutPage page;
    uint16_t occupied_mask = 0;
    uint32_t iid_counter = 0;
    std::unordered_set<std::string> used_iids = existing_iids;

    for (const auto& spec : kDefaultPage0WidgetSpecs) {
        const PhoneWidgetDescriptor* desc = widget_registry.FindDescriptor(spec.widget_id);
        if (desc == nullptr || !widget_registry.IsAvailableOnTarget(spec.widget_id)) {
            continue;
        }
        if ((desc->flags() & kWidgetFlagParameterized) != 0u || desc->max_instances() < 1u) {
            continue;
        }

        PhoneWidgetSpan chosen_span = spec.preferred_span;
        if ((desc->supported_spans() & static_cast<uint8_t>(chosen_span)) == 0u) {
            chosen_span = desc->default_span();
            if ((desc->supported_spans() & static_cast<uint8_t>(chosen_span)) == 0u) {
                continue;
            }
        }

        uint8_t width = 1;
        uint8_t height = 1;
        if (!HomeWidgetDimensionsFromSpan(chosen_span, width, height)) {
            continue;
        }

        uint8_t placed_cell = kHomeCellsPerPage;
        uint16_t placed_mask = 0;
        if (ComputeHomeCellMask(spec.preferred_cell, width, height, placed_mask) &&
            (occupied_mask & placed_mask) == 0u) {
            placed_cell = spec.preferred_cell;
        } else {
            for (uint8_t c = 0; c < kHomeCellsPerPage; ++c) {
                uint16_t candidate_mask = 0;
                if (ComputeHomeCellMask(c, width, height, candidate_mask) &&
                    (occupied_mask & candidate_mask) == 0u) {
                    placed_cell = c;
                    placed_mask = candidate_mask;
                    break;
                }
            }
        }

        if (placed_cell >= kHomeCellsPerPage) {
            continue;
        }

        std::string iid = NextSequentialWidgetIid(iid_counter, used_iids);
        used_iids.insert(iid);
        occupied_mask = static_cast<uint16_t>(occupied_mask | placed_mask);
        page.entries.push_back(HomePageEntry::Widget(
            spec.widget_id, std::move(iid), placed_cell, width, height, {},
            HomeWidgetAvailability::kAvailable));
    }

    SortPageEntriesByCell(page.entries);
    return page;
}

bool TryPlaceAppFromCursor(HomeLayoutDocument& doc,
                           std::array<uint16_t, kHomeMaxPages>& page_masks,
                           size_t start_linear_slot,
                           const std::string& app_id,
                           size_t* placed_linear_slot_out = nullptr) {
    for (size_t linear = start_linear_slot; linear < kHomeMaxManagedSlots; ++linear) {
        const size_t page = linear / kHomeCellsPerPage;
        const auto cell = static_cast<uint8_t>(linear % kHomeCellsPerPage);
        const auto bit = static_cast<uint16_t>(1u << cell);
        if ((page_masks[page] & bit) == 0u) {
            if (doc.pages.size() <= page) {
                doc.pages.resize(page + 1);
            }
            doc.pages[page].entries.push_back(HomePageEntry::App(app_id, cell));
            SortPageEntriesByCell(doc.pages[page].entries);
            page_masks[page] = static_cast<uint16_t>(page_masks[page] | bit);
            if (placed_linear_slot_out != nullptr) {
                *placed_linear_slot_out = linear;
            }
            return true;
        }
    }
    return false;
}

HomeLayoutEditResult EditFailure(HomeLayoutEditStatus status,
                                 size_t destination_index = 0) {
    HomeLayoutEditResult result;
    result.status = status;
    result.destination_index = destination_index;
    return result;
}

HomeLayoutEditResult AppliedEdit(HomeLayout candidate, size_t destination_index) {
    if (ValidateHomeLayout(candidate) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    HomeLayoutEditResult result;
    result.status = HomeLayoutEditStatus::kApplied;
    result.candidate = std::move(candidate);
    result.destination_index = destination_index;
    return result;
}

HomeBentoEditResult BentoEditFailure(HomeBentoEditStatus status) {
    HomeBentoEditResult result;
    result.status = status;
    return result;
}

}  // namespace

HomeLayoutItem HomeLayoutItem::App(std::string app_id) {
    HomeLayoutItem item;
    item.type = HomeLayoutItemType::kApp;
    item.id = std::move(app_id);
    return item;
}

HomeLayoutItem HomeLayoutItem::Folder(std::string folder_id,
                                      std::string folder_name,
                                      std::vector<std::string> app_ids) {
    HomeLayoutItem item;
    item.type = HomeLayoutItemType::kFolder;
    item.id = std::move(folder_id);
    item.name = std::move(folder_name);
    item.apps = std::move(app_ids);
    return item;
}

bool operator==(const HomeLayoutItem& lhs, const HomeLayoutItem& rhs) {
    return lhs.type == rhs.type && lhs.id == rhs.id && lhs.name == rhs.name && lhs.apps == rhs.apps;
}

bool operator!=(const HomeLayoutItem& lhs, const HomeLayoutItem& rhs) {
    return !(lhs == rhs);
}

bool operator==(const HomeLayout& lhs, const HomeLayout& rhs) {
    return lhs.version == rhs.version && lhs.revision == rhs.revision && lhs.items == rhs.items;
}

bool operator!=(const HomeLayout& lhs, const HomeLayout& rhs) {
    return !(lhs == rhs);
}

HomeRootItemKey HomeRootItemKey::App(std::string app_id) {
    return HomeRootItemKey{HomeLayoutItemType::kApp, std::move(app_id)};
}

HomeRootItemKey HomeRootItemKey::Folder(std::string folder_id) {
    return HomeRootItemKey{HomeLayoutItemType::kFolder, std::move(folder_id)};
}

HomeRootItemKey HomeRootItemKey::Widget(std::string widget_iid) {
    return HomeRootItemKey{HomeLayoutItemType::kWidget, std::move(widget_iid)};
}

bool operator==(const HomeRootItemKey& lhs, const HomeRootItemKey& rhs) {
    return lhs.type == rhs.type && lhs.id == rhs.id;
}

bool operator!=(const HomeRootItemKey& lhs, const HomeRootItemKey& rhs) {
    return !(lhs == rhs);
}

HomePageEntry HomePageEntry::App(std::string app_id, uint8_t cell) {
    HomePageEntry entry;
    entry.type = HomeLayoutItemType::kApp;
    entry.cell = cell;
    entry.width = 1;
    entry.height = 1;
    entry.id = std::move(app_id);
    return entry;
}

HomePageEntry HomePageEntry::Folder(std::string folder_id,
                                    std::string folder_name,
                                    uint8_t cell,
                                    std::vector<std::string> app_ids) {
    HomePageEntry entry;
    entry.type = HomeLayoutItemType::kFolder;
    entry.cell = cell;
    entry.width = 1;
    entry.height = 1;
    entry.id = std::move(folder_id);
    entry.name = std::move(folder_name);
    entry.apps = std::move(app_ids);
    return entry;
}

HomePageEntry HomePageEntry::Widget(std::string widget_id,
                                    std::string widget_iid,
                                    uint8_t cell,
                                    uint8_t width,
                                    uint8_t height,
                                    std::string param,
                                    HomeWidgetAvailability availability) {
    HomePageEntry entry;
    entry.type = HomeLayoutItemType::kWidget;
    entry.cell = cell;
    entry.width = width;
    entry.height = height;
    entry.id = std::move(widget_id);
    entry.iid = std::move(widget_iid);
    entry.param = std::move(param);
    entry.availability = availability;
    return entry;
}

HomeRootItemKey HomePageEntry::RootKey() const {
    if (type == HomeLayoutItemType::kWidget) {
        return HomeRootItemKey::Widget(iid);
    }
    if (type == HomeLayoutItemType::kFolder) {
        return HomeRootItemKey::Folder(id);
    }
    return HomeRootItemKey::App(id);
}

bool operator==(const HomePageEntry& lhs, const HomePageEntry& rhs) {
    return lhs.type == rhs.type && lhs.cell == rhs.cell && lhs.width == rhs.width &&
           lhs.height == rhs.height && lhs.id == rhs.id && lhs.iid == rhs.iid &&
           lhs.name == rhs.name && lhs.param == rhs.param && lhs.apps == rhs.apps &&
           lhs.availability == rhs.availability;
}

bool operator!=(const HomePageEntry& lhs, const HomePageEntry& rhs) {
    return !(lhs == rhs);
}

uint16_t HomeLayoutPage::ComputeOccupiedMask(bool* valid_out) const {
    uint16_t mask = 0;
    bool ok = true;
    for (const auto& entry : entries) {
        uint16_t entry_mask = 0;
        if (!ComputeHomeCellMask(entry.cell, entry.width, entry.height, entry_mask) ||
            (mask & entry_mask) != 0u) {
            ok = false;
            continue;
        }
        mask = static_cast<uint16_t>(mask | entry_mask);
    }
    if (valid_out != nullptr) {
        *valid_out = ok;
    }
    return mask;
}

bool operator==(const HomeLayoutPage& lhs, const HomeLayoutPage& rhs) {
    return lhs.entries == rhs.entries;
}

bool operator!=(const HomeLayoutPage& lhs, const HomeLayoutPage& rhs) {
    return !(lhs == rhs);
}

bool operator==(const HomeLayoutDocument& lhs, const HomeLayoutDocument& rhs) {
    return lhs.version == rhs.version && lhs.revision == rhs.revision && lhs.pages == rhs.pages &&
           lhs.overflow == rhs.overflow;
}

bool operator!=(const HomeLayoutDocument& lhs, const HomeLayoutDocument& rhs) {
    return !(lhs == rhs);
}

bool SamePersistedHomeLayoutDocument(const HomeLayoutDocument& lhs,
                                     const HomeLayoutDocument& rhs) {
    return NormalizePersistedDocument(lhs) == NormalizePersistedDocument(rhs);
}

bool operator==(const HomeFoldedWidgetNotice& lhs, const HomeFoldedWidgetNotice& rhs) {
    return lhs.widget_id == rhs.widget_id && lhs.widget_iid == rhs.widget_iid &&
           lhs.original_cell == rhs.original_cell && lhs.width == rhs.width &&
           lhs.height == rhs.height && lhs.param == rhs.param &&
           lhs.availability == rhs.availability;
}

bool operator!=(const HomeFoldedWidgetNotice& lhs, const HomeFoldedWidgetNotice& rhs) {
    return !(lhs == rhs);
}

bool operator==(const HomeOverflowAppEntry& lhs, const HomeOverflowAppEntry& rhs) {
    return lhs.app_id == rhs.app_id && lhs.origin == rhs.origin;
}

bool operator!=(const HomeOverflowAppEntry& lhs, const HomeOverflowAppEntry& rhs) {
    return !(lhs == rhs);
}

bool operator==(const HomeProjectedSlot& lhs, const HomeProjectedSlot& rhs) {
    return lhs.origin == rhs.origin && lhs.entry == rhs.entry;
}

bool operator!=(const HomeProjectedSlot& lhs, const HomeProjectedSlot& rhs) {
    return !(lhs == rhs);
}

bool operator==(const HomeProjectedPage& lhs, const HomeProjectedPage& rhs) {
    return lhs.slots == rhs.slots && lhs.occupied_mask == rhs.occupied_mask;
}

bool operator!=(const HomeProjectedPage& lhs, const HomeProjectedPage& rhs) {
    return !(lhs == rhs);
}

bool IsValidHomeUtf8(std::string_view value) {
    size_t index = 0;
    while (index < value.size()) {
        const auto first = static_cast<unsigned char>(value[index]);
        if (first == 0) {
            return false;
        }
        if (first <= 0x7F) {
            ++index;
            continue;
        }

        if (first >= 0xC2 && first <= 0xDF) {
            if (index + 1 >= value.size() ||
                !IsContinuation(static_cast<unsigned char>(value[index + 1]))) {
                return false;
            }
            index += 2;
            continue;
        }

        if (first >= 0xE0 && first <= 0xEF) {
            if (index + 2 >= value.size()) {
                return false;
            }
            const auto second = static_cast<unsigned char>(value[index + 1]);
            const auto third = static_cast<unsigned char>(value[index + 2]);
            const bool valid_second = first == 0xE0
                                          ? second >= 0xA0 && second <= 0xBF
                                      : first == 0xED
                                          ? second >= 0x80 && second <= 0x9F
                                          : IsContinuation(second);
            if (!valid_second || !IsContinuation(third)) {
                return false;
            }
            index += 3;
            continue;
        }

        if (first >= 0xF0 && first <= 0xF4) {
            if (index + 3 >= value.size()) {
                return false;
            }
            const auto second = static_cast<unsigned char>(value[index + 1]);
            const auto third = static_cast<unsigned char>(value[index + 2]);
            const auto fourth = static_cast<unsigned char>(value[index + 3]);
            const bool valid_second = first == 0xF0
                                          ? second >= 0x90 && second <= 0xBF
                                      : first == 0xF4
                                          ? second >= 0x80 && second <= 0x8F
                                          : IsContinuation(second);
            if (!valid_second || !IsContinuation(third) || !IsContinuation(fourth)) {
                return false;
            }
            index += 4;
            continue;
        }

        return false;
    }
    return true;
}

bool IsValidHomeFolderId(std::string_view value) {
    if (value.size() != 10 || value[0] != 'f' || value[1] != '_') {
        return false;
    }
    return std::all_of(value.begin() + 2, value.end(), IsLowerHex);
}

bool IsValidHomeFolderName(std::string_view value) {
    return value.size() <= kHomeFolderNameMaxBytes && IsValidHomeUtf8(value);
}

bool IsValidHomeWidgetId(std::string_view value) {
    if (value.empty() || value.size() > kHomeWidgetIdMaxBytes) {
        return false;
    }
    if (!IsLowerAsciiAlnum(value.front()) || !IsLowerAsciiAlnum(value.back())) {
        return false;
    }
    char prev = '\0';
    for (const char ch : value) {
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

bool IsValidHomeWidgetIid(std::string_view value) {
    if (value.size() != kHomeWidgetIidBytes || value[0] != 'w' || value[1] != '_') {
        return false;
    }
    return std::all_of(value.begin() + 2, value.end(), IsLowerHex);
}

bool IsValidHomeWidgetDimensions(uint8_t width, uint8_t height) {
    return (width == 1 && height == 1) ||
           (width == 2 && height == 1) ||
           (width == 2 && height == 2);
}

bool HomeWidgetSpanFromDimensions(uint8_t width, uint8_t height, PhoneWidgetSpan& out) {
    if (width == 1 && height == 1) {
        out = PhoneWidgetSpan::k1x1;
        return true;
    }
    if (width == 2 && height == 1) {
        out = PhoneWidgetSpan::k2x1;
        return true;
    }
    if (width == 2 && height == 2) {
        out = PhoneWidgetSpan::k2x2;
        return true;
    }
    return false;
}

bool HomeWidgetDimensionsFromSpan(PhoneWidgetSpan span, uint8_t& width, uint8_t& height) {
    switch (span) {
        case PhoneWidgetSpan::k1x1:
            width = 1;
            height = 1;
            return true;
        case PhoneWidgetSpan::k2x1:
            width = 2;
            height = 1;
            return true;
        case PhoneWidgetSpan::k2x2:
            width = 2;
            height = 2;
            return true;
    }
    return false;
}

bool ComputeHomeCellMask(uint8_t cell, uint8_t width, uint8_t height, uint16_t& mask_out) {
    mask_out = 0;
    if (cell >= kHomeCellsPerPage || width == 0 || height == 0) {
        return false;
    }
    const size_t row = static_cast<size_t>(cell) / kHomeGridCols;
    const size_t col = static_cast<size_t>(cell) % kHomeGridCols;
    if (col + static_cast<size_t>(width) > kHomeGridCols ||
        row + static_cast<size_t>(height) > kHomeGridRows) {
        return false;
    }
    uint16_t mask = 0;
    for (size_t dy = 0; dy < static_cast<size_t>(height); ++dy) {
        for (size_t dx = 0; dx < static_cast<size_t>(width); ++dx) {
            const size_t bit = (row + dy) * kHomeGridCols + (col + dx);
            mask = static_cast<uint16_t>(mask | static_cast<uint16_t>(1u << bit));
        }
    }
    mask_out = mask;
    return (mask_out & ~kHomeValidCellMask) == 0u;
}

HomeLayoutValidationStatus ValidateHomeLayout(const HomeLayout& layout) {
    if (layout.version != kHomeLayoutSchemaVersionV1 &&
        layout.version != kHomeLayoutSchemaVersionV2) {
        return HomeLayoutValidationStatus::kUnsupportedVersion;
    }

    std::unordered_set<std::string> app_ids;
    std::unordered_set<std::string> folder_ids;
    for (const auto& item : layout.items) {
        switch (item.type) {
            case HomeLayoutItemType::kApp:
                if (!IsValidAppId(item.id)) {
                    return HomeLayoutValidationStatus::kInvalidAppId;
                }
                if (!item.name.empty() || !item.apps.empty()) {
                    return HomeLayoutValidationStatus::kInvalidAppShape;
                }
                if (!app_ids.insert(item.id).second) {
                    return HomeLayoutValidationStatus::kDuplicateApp;
                }
                break;

            case HomeLayoutItemType::kFolder:
                if (!IsValidHomeFolderId(item.id)) {
                    return HomeLayoutValidationStatus::kInvalidFolderId;
                }
                if (!IsValidHomeFolderName(item.name)) {
                    return HomeLayoutValidationStatus::kInvalidFolderName;
                }
                if (item.apps.empty()) {
                    return HomeLayoutValidationStatus::kEmptyFolder;
                }
                if (item.apps.size() > kHomeFolderMaxApps) {
                    return HomeLayoutValidationStatus::kFolderOverflow;
                }
                if (!folder_ids.insert(item.id).second) {
                    return HomeLayoutValidationStatus::kDuplicateFolder;
                }
                for (const auto& app_id : item.apps) {
                    if (!IsValidAppId(app_id)) {
                        return HomeLayoutValidationStatus::kInvalidAppId;
                    }
                    if (!app_ids.insert(app_id).second) {
                        return HomeLayoutValidationStatus::kDuplicateApp;
                    }
                }
                break;

            case HomeLayoutItemType::kWidget:
            default:
                return HomeLayoutValidationStatus::kInvalidItemType;
        }
    }
    return HomeLayoutValidationStatus::kOk;
}

HomeLayoutValidationStatus ValidateHomeLayoutDocument(
    const HomeLayoutDocument& doc,
    const PhoneWidgetRegistry* widget_registry) {
    if (doc.version != kHomeLayoutSchemaVersionV2) {
        return HomeLayoutValidationStatus::kUnsupportedVersion;
    }
    if (doc.pages.empty()) {
        return HomeLayoutValidationStatus::kEmptyPages;
    }
    if (doc.pages.size() > kHomeMaxPages) {
        return HomeLayoutValidationStatus::kTooManyPages;
    }

    std::unordered_set<std::string> app_ids;
    std::unordered_set<std::string> folder_ids;
    std::unordered_set<std::string> widget_iids;
    std::unordered_map<std::string, size_t> widget_instance_counts;

    for (const auto& page : doc.pages) {
        uint16_t page_mask = 0;
        for (const auto& entry : page.entries) {
            if (entry.cell >= kHomeCellsPerPage) {
                return HomeLayoutValidationStatus::kInvalidCell;
            }
            switch (entry.type) {
                case HomeLayoutItemType::kApp: {
                    if (!IsValidAppId(entry.id)) {
                        return HomeLayoutValidationStatus::kInvalidAppId;
                    }
                    if (entry.width != 1 || entry.height != 1 || !entry.iid.empty() ||
                        !entry.name.empty() || !entry.param.empty() || !entry.apps.empty()) {
                        return HomeLayoutValidationStatus::kInvalidAppShape;
                    }
                    uint16_t mask = 0;
                    if (!ComputeHomeCellMask(entry.cell, 1, 1, mask)) {
                        return HomeLayoutValidationStatus::kInvalidCell;
                    }
                    if ((page_mask & mask) != 0u) {
                        return HomeLayoutValidationStatus::kCellOverlap;
                    }
                    page_mask = static_cast<uint16_t>(page_mask | mask);
                    if (!app_ids.insert(entry.id).second) {
                        return HomeLayoutValidationStatus::kDuplicateApp;
                    }
                    break;
                }

                case HomeLayoutItemType::kFolder: {
                    if (!IsValidHomeFolderId(entry.id)) {
                        return HomeLayoutValidationStatus::kInvalidFolderId;
                    }
                    if (!IsValidHomeFolderName(entry.name)) {
                        return HomeLayoutValidationStatus::kInvalidFolderName;
                    }
                    if (entry.width != 1 || entry.height != 1 || !entry.iid.empty() ||
                        !entry.param.empty()) {
                        return HomeLayoutValidationStatus::kInvalidFolderShape;
                    }
                    if (entry.apps.empty()) {
                        return HomeLayoutValidationStatus::kEmptyFolder;
                    }
                    if (entry.apps.size() > kHomeFolderMaxApps) {
                        return HomeLayoutValidationStatus::kFolderOverflow;
                    }
                    uint16_t mask = 0;
                    if (!ComputeHomeCellMask(entry.cell, 1, 1, mask)) {
                        return HomeLayoutValidationStatus::kInvalidCell;
                    }
                    if ((page_mask & mask) != 0u) {
                        return HomeLayoutValidationStatus::kCellOverlap;
                    }
                    page_mask = static_cast<uint16_t>(page_mask | mask);
                    if (!folder_ids.insert(entry.id).second) {
                        return HomeLayoutValidationStatus::kDuplicateFolder;
                    }
                    for (const auto& app_id : entry.apps) {
                        if (!IsValidAppId(app_id)) {
                            return HomeLayoutValidationStatus::kInvalidAppId;
                        }
                        if (!app_ids.insert(app_id).second) {
                            return HomeLayoutValidationStatus::kDuplicateApp;
                        }
                    }
                    break;
                }

                case HomeLayoutItemType::kWidget: {
                    if (!IsValidHomeWidgetId(entry.id)) {
                        return HomeLayoutValidationStatus::kInvalidWidgetId;
                    }
                    if (!IsValidHomeWidgetIid(entry.iid)) {
                        return HomeLayoutValidationStatus::kInvalidWidgetIid;
                    }
                    if (!entry.name.empty() || !entry.apps.empty()) {
                        return HomeLayoutValidationStatus::kInvalidWidgetShape;
                    }
                    PhoneWidgetSpan span = PhoneWidgetSpan::k1x1;
                    if (!HomeWidgetSpanFromDimensions(entry.width, entry.height, span)) {
                        return HomeLayoutValidationStatus::kInvalidWidgetSpan;
                    }
                    if (entry.param.size() > kHomeWidgetParamMaxBytes ||
                        !IsValidHomeUtf8(entry.param)) {
                        return HomeLayoutValidationStatus::kInvalidWidgetParam;
                    }
                    uint16_t mask = 0;
                    if (!ComputeHomeCellMask(entry.cell, entry.width, entry.height, mask)) {
                        return HomeLayoutValidationStatus::kWidgetOutOfBounds;
                    }
                    if ((page_mask & mask) != 0u) {
                        return HomeLayoutValidationStatus::kCellOverlap;
                    }
                    page_mask = static_cast<uint16_t>(page_mask | mask);
                    if (!widget_iids.insert(entry.iid).second) {
                        return HomeLayoutValidationStatus::kDuplicateWidgetIid;
                    }
                    const size_t instances = ++widget_instance_counts[entry.id];
                    if (widget_registry != nullptr) {
                        const PhoneWidgetDescriptor* desc =
                            widget_registry->FindDescriptor(entry.id);
                        if (desc != nullptr) {
                            if ((desc->supported_spans() & static_cast<uint8_t>(span)) == 0u) {
                                return HomeLayoutValidationStatus::kUnsupportedWidgetSpan;
                            }
                            if (!widget_registry->ValidateWidgetParam(entry.id, entry.param)) {
                                return HomeLayoutValidationStatus::kInvalidWidgetParam;
                            }
                            if (instances > static_cast<size_t>(desc->max_instances())) {
                                return HomeLayoutValidationStatus::kWidgetInstanceLimitExceeded;
                            }
                        }
                    }
                    break;
                }

                default:
                    return HomeLayoutValidationStatus::kInvalidItemType;
            }
        }
    }

    for (const auto& overflow_app : doc.overflow) {
        if (!IsValidAppId(overflow_app)) {
            return HomeLayoutValidationStatus::kInvalidAppId;
        }
        if (!app_ids.insert(overflow_app).second) {
            return HomeLayoutValidationStatus::kDuplicateApp;
        }
    }

    return HomeLayoutValidationStatus::kOk;
}

bool ComputeHomeLayoutEncodedBytes(const HomeLayoutDocument& doc,
                                   uint32_t revision,
                                   size_t& out_bytes) {
    out_bytes = 0;
    if (doc.pages.empty() || doc.pages.size() > kHomeMaxPages) {
        return false;
    }

    size_t total = 0;
    if (!AddBoundedSize(total, std::string_view("{\"v\":").size()) ||
        !AddBoundedSize(total, DecimalDigits(kHomeLayoutSchemaVersionV2)) ||
        !AddBoundedSize(total, std::string_view(",\"rev\":").size()) ||
        !AddBoundedSize(total, DecimalDigits(revision)) ||
        !AddBoundedSize(total, std::string_view(",\"pages\":[").size())) {
        return false;
    }

    for (size_t page_idx = 0; page_idx < doc.pages.size(); ++page_idx) {
        if (page_idx != 0 && !AddBoundedSize(total, 1)) {
            return false;
        }
        if (!AddBoundedSize(total, 2)) {
            return false;
        }
        const auto& entries = doc.pages[page_idx].entries;
        for (size_t entry_idx = 0; entry_idx < entries.size(); ++entry_idx) {
            if (entry_idx != 0 && !AddBoundedSize(total, 1)) {
                return false;
            }
            const auto& entry = entries[entry_idx];
            switch (entry.type) {
                case HomeLayoutItemType::kApp:
                    if (!AddBoundedSize(total, std::string_view("[\"a\",").size()) ||
                        !AddEncodedJsonStringBytes(total, entry.id) ||
                        !AddBoundedSize(total, 1) ||
                        !AddBoundedSize(total, DecimalDigits(entry.cell)) ||
                        !AddBoundedSize(total, 1)) {
                        return false;
                    }
                    break;

                case HomeLayoutItemType::kFolder:
                    if (!AddBoundedSize(total, std::string_view("[\"f\",").size()) ||
                        !AddEncodedJsonStringBytes(total, entry.id) ||
                        !AddBoundedSize(total, 1) ||
                        !AddEncodedJsonStringBytes(total, entry.name) ||
                        !AddBoundedSize(total, 1) ||
                        !AddBoundedSize(total, DecimalDigits(entry.cell)) ||
                        !AddBoundedSize(total, std::string_view(",[").size())) {
                        return false;
                    }
                    for (size_t app_idx = 0; app_idx < entry.apps.size(); ++app_idx) {
                        if ((app_idx != 0 && !AddBoundedSize(total, 1)) ||
                            !AddEncodedJsonStringBytes(total, entry.apps[app_idx])) {
                            return false;
                        }
                    }
                    if (!AddBoundedSize(total, std::string_view("]]").size())) {
                        return false;
                    }
                    break;

                case HomeLayoutItemType::kWidget:
                    if (!AddBoundedSize(total, std::string_view("[\"w\",").size()) ||
                        !AddEncodedJsonStringBytes(total, entry.id) ||
                        !AddBoundedSize(total, 1) ||
                        !AddEncodedJsonStringBytes(total, entry.iid) ||
                        !AddBoundedSize(total, 1) ||
                        !AddBoundedSize(total, DecimalDigits(entry.cell)) ||
                        !AddBoundedSize(total, 1) ||
                        !AddBoundedSize(total, DecimalDigits(entry.width)) ||
                        !AddBoundedSize(total, 1) ||
                        !AddBoundedSize(total, DecimalDigits(entry.height))) {
                        return false;
                    }
                    if (!entry.param.empty()) {
                        if (!AddBoundedSize(total, 1) ||
                            !AddEncodedJsonStringBytes(total, entry.param)) {
                            return false;
                        }
                    }
                    if (!AddBoundedSize(total, 1)) {
                        return false;
                    }
                    break;

                default:
                    return false;
            }
        }
    }

    if (!AddBoundedSize(total, 1)) {
        return false;
    }

    if (!doc.overflow.empty()) {
        if (!AddBoundedSize(total, std::string_view(",\"overflow\":[").size())) {
            return false;
        }
        for (size_t idx = 0; idx < doc.overflow.size(); ++idx) {
            if ((idx != 0 && !AddBoundedSize(total, 1)) ||
                !AddEncodedJsonStringBytes(total, doc.overflow[idx])) {
                return false;
            }
        }
        if (!AddBoundedSize(total, 1)) {
            return false;
        }
    }

    if (!AddBoundedSize(total, 1)) {
        return false;
    }

    out_bytes = total;
    return true;
}

bool FitsEncodedLimit(const HomeLayoutDocument& doc, uint32_t revision) {
    size_t bytes = 0;
    return ComputeHomeLayoutEncodedBytes(doc, revision, bytes) &&
           bytes <= kHomeLayoutMaxJsonBytes;
}

bool FitsSustainableBudget(const HomeLayoutDocument& doc) {
    return FitsEncodedLimit(doc, std::numeric_limits<uint32_t>::max());
}

std::optional<HomeLayoutDocument> HomeLayoutToDocument(const HomeLayout& layout) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return std::nullopt;
    }

    HomeLayoutDocument doc;
    doc.version = kHomeLayoutSchemaVersionV2;
    doc.revision = layout.revision;

    if (layout.items.empty()) {
        doc.pages.resize(1);
        return doc;
    }

    for (size_t index = 0; index < layout.items.size(); ++index) {
        const auto& item = layout.items[index];
        if (index < kHomeMaxManagedSlots) {
            const size_t page = index / kHomeCellsPerPage;
            const auto cell = static_cast<uint8_t>(index % kHomeCellsPerPage);
            if (doc.pages.size() <= page) {
                doc.pages.resize(page + 1);
            }
            if (item.type == HomeLayoutItemType::kApp) {
                doc.pages[page].entries.push_back(HomePageEntry::App(item.id, cell));
            } else if (item.type == HomeLayoutItemType::kFolder) {
                doc.pages[page].entries.push_back(
                    HomePageEntry::Folder(item.id, item.name, cell, item.apps));
            } else {
                return std::nullopt;
            }
        } else if (item.type == HomeLayoutItemType::kApp) {
            doc.overflow.push_back(item.id);
        } else if (item.type == HomeLayoutItemType::kFolder) {
            for (const auto& folder_app : item.apps) {
                doc.overflow.push_back(folder_app);
            }
        } else {
            return std::nullopt;
        }
    }

    if (doc.pages.empty()) {
        doc.pages.resize(1);
    }
    return doc;
}

HomeLayout DocumentToHomeLayout(const HomeLayoutDocument& doc) {
    HomeLayout layout;
    layout.version = kHomeLayoutSchemaVersion;
    layout.revision = doc.revision;

    for (const auto& page : doc.pages) {
        std::vector<HomePageEntry> sorted = page.entries;
        SortPageEntriesByCell(sorted);
        for (const auto& entry : sorted) {
            if (entry.type == HomeLayoutItemType::kApp) {
                layout.items.push_back(HomeLayoutItem::App(entry.id));
            } else if (entry.type == HomeLayoutItemType::kFolder) {
                layout.items.push_back(
                    HomeLayoutItem::Folder(entry.id, entry.name, entry.apps));
            }
        }
    }
    for (const auto& app_id : doc.overflow) {
        layout.items.push_back(HomeLayoutItem::App(app_id));
    }
    return layout;
}

HomeLayout MakeDefaultHomeLayout(const std::vector<std::string>& visible_app_ids) {
    HomeLayout layout;
    std::unordered_set<std::string> seen;
    for (const auto& app_id : visible_app_ids) {
        if (IsValidAppId(app_id) && seen.insert(app_id).second) {
            layout.items.push_back(HomeLayoutItem::App(app_id));
        }
    }
    return layout;
}

HomeLayoutPage MakeDefaultHomeWidgetPage(const PhoneWidgetRegistry& widget_registry) {
    return BuildDefaultWidgetPageWithIids(widget_registry, {});
}

HomeLayoutDocument MakeDefaultHomeLayoutDocument(
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry) {
    std::vector<std::string> unique_apps;
    unique_apps.reserve(visible_app_ids.size());
    std::unordered_set<std::string> seen;
    for (const auto& app_id : visible_app_ids) {
        if (IsValidAppId(app_id) && seen.insert(app_id).second) {
            unique_apps.push_back(app_id);
        }
    }

    auto build_with_optional_widget_page = [&](bool include_widget_page) {
        HomeLayoutDocument doc;
        doc.version = kHomeLayoutSchemaVersionV2;
        doc.revision = 0;

        size_t first_app_page = 0;
        if (include_widget_page) {
            HomeLayoutPage widget_page = MakeDefaultHomeWidgetPage(widget_registry);
            if (!widget_page.entries.empty()) {
                doc.pages.push_back(std::move(widget_page));
                first_app_page = 1;
            }
        }

        const size_t available_app_pages = kHomeMaxPages - first_app_page;
        const size_t page_app_capacity = available_app_pages * kHomeCellsPerPage;
        for (size_t idx = 0; idx < unique_apps.size(); ++idx) {
            if (idx < page_app_capacity) {
                const size_t page = first_app_page + (idx / kHomeCellsPerPage);
                const auto cell = static_cast<uint8_t>(idx % kHomeCellsPerPage);
                if (doc.pages.size() <= page) {
                    doc.pages.resize(page + 1);
                }
                doc.pages[page].entries.push_back(HomePageEntry::App(unique_apps[idx], cell));
            } else {
                doc.overflow.push_back(unique_apps[idx]);
            }
        }
        if (doc.pages.empty()) {
            doc.pages.resize(1);
        }
        return doc;
    };

    HomeLayoutDocument with_widgets = build_with_optional_widget_page(true);
    if (FitsSustainableBudget(with_widgets)) {
        return with_widgets;
    }
    HomeLayoutDocument apps_only = build_with_optional_widget_page(false);
    if (FitsSustainableBudget(apps_only)) {
        return apps_only;
    }
    return with_widgets;
}

HomeLayout ApplyHomeAppIdMigrations(
    const HomeLayout& saved,
    const std::vector<HomeAppIdMigration>& migrations) {
    HomeLayout migrated = saved;
    const MigrationResolver resolver = BuildMigrationResolver(migrations);
    if (resolver.empty()) {
        return migrated;
    }

    for (auto& item : migrated.items) {
        if (item.type == HomeLayoutItemType::kApp) {
            resolver.Resolve(item.id);
        } else if (item.type == HomeLayoutItemType::kFolder) {
            for (auto& app_id : item.apps) {
                resolver.Resolve(app_id);
            }
        }
    }
    return migrated;
}

HomeLayoutDocument ApplyHomeAppIdMigrationsToDocument(
    const HomeLayoutDocument& saved,
    const std::vector<HomeAppIdMigration>& migrations) {
    HomeLayoutDocument migrated = saved;
    const MigrationResolver resolver = BuildMigrationResolver(migrations);
    if (resolver.empty()) {
        return migrated;
    }

    for (auto& page : migrated.pages) {
        for (auto& entry : page.entries) {
            if (entry.type == HomeLayoutItemType::kApp) {
                resolver.Resolve(entry.id);
            } else if (entry.type == HomeLayoutItemType::kFolder) {
                for (auto& app_id : entry.apps) {
                    resolver.Resolve(app_id);
                }
            }
        }
    }
    for (auto& app_id : migrated.overflow) {
        resolver.Resolve(app_id);
    }
    return migrated;
}

HomeDocumentReconcileResult ReconcileHomeLayoutFromV1(
    const HomeLayout& saved_v1,
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry,
    const std::vector<HomeAppIdMigration>& migrations) {
    const size_t original_root_count = saved_v1.items.size();
    const HomeLayout migrated = ApplyHomeAppIdMigrations(saved_v1, migrations);

    std::unordered_set<std::string> visible;
    for (const auto& app_id : visible_app_ids) {
        if (IsValidAppId(app_id)) {
            visible.insert(app_id);
        }
    }

    std::unordered_set<std::string> seen_apps;
    std::unordered_set<std::string> seen_folders;
    std::vector<HomeLayoutItem> retained_and_folder_overflow;
    size_t retained_root_count = 0;
    size_t folder_overflow_count = 0;

    auto accept_retained_app = [&](const std::string& app_id, bool is_folder_overflow) {
        if (IsValidAppId(app_id) && visible.find(app_id) != visible.end() &&
            seen_apps.insert(app_id).second) {
            retained_and_folder_overflow.push_back(HomeLayoutItem::App(app_id));
            if (is_folder_overflow) {
                ++folder_overflow_count;
            } else {
                ++retained_root_count;
            }
        }
    };

    for (const auto& item : migrated.items) {
        if (item.type == HomeLayoutItemType::kApp) {
            accept_retained_app(item.id, false);
            continue;
        }
        if (item.type != HomeLayoutItemType::kFolder) {
            continue;
        }

        const bool folder_shape_valid =
            IsValidHomeFolderId(item.id) && IsValidHomeFolderName(item.name);
        const bool keep_folder = folder_shape_valid && seen_folders.insert(item.id).second;
        if (!keep_folder) {
            for (const auto& app_id : item.apps) {
                accept_retained_app(app_id, false);
            }
            continue;
        }

        std::vector<std::string> folder_apps;
        std::vector<std::string> overflow_apps;
        for (const auto& app_id : item.apps) {
            if (visible.find(app_id) == visible.end() || !seen_apps.insert(app_id).second) {
                continue;
            }
            if (folder_apps.size() < kHomeFolderMaxApps) {
                folder_apps.push_back(app_id);
            } else {
                overflow_apps.push_back(app_id);
            }
        }

        if (!folder_apps.empty()) {
            retained_and_folder_overflow.push_back(
                HomeLayoutItem::Folder(item.id, item.name, std::move(folder_apps)));
            ++retained_root_count;
        }
        for (const auto& app_id : overflow_apps) {
            retained_and_folder_overflow.push_back(HomeLayoutItem::App(app_id));
            ++folder_overflow_count;
        }
    }

    std::vector<std::string> pending_new_apps;
    for (const auto& app_id : visible_app_ids) {
        if (IsValidAppId(app_id) && visible.find(app_id) != visible.end() &&
            seen_apps.insert(app_id).second) {
            pending_new_apps.push_back(app_id);
        }
    }

    const size_t reconciled_root_count =
        retained_root_count + folder_overflow_count + pending_new_apps.size();

    auto place_1d_items = [](HomeLayoutDocument& doc,
                             size_t start_page,
                             const std::vector<HomeLayoutItem>& items) {
        const size_t capacity = (kHomeMaxPages - start_page) * kHomeCellsPerPage;
        for (size_t idx = 0; idx < items.size(); ++idx) {
            const auto& item = items[idx];
            if (idx < capacity) {
                const size_t page = start_page + (idx / kHomeCellsPerPage);
                const auto cell = static_cast<uint8_t>(idx % kHomeCellsPerPage);
                if (doc.pages.size() <= page) {
                    doc.pages.resize(page + 1);
                }
                if (item.type == HomeLayoutItemType::kApp) {
                    doc.pages[page].entries.push_back(HomePageEntry::App(item.id, cell));
                } else {
                    doc.pages[page].entries.push_back(
                        HomePageEntry::Folder(item.id, item.name, cell, item.apps));
                }
            } else {
                if (item.type == HomeLayoutItemType::kApp) {
                    doc.overflow.push_back(item.id);
                } else {
                    for (const auto& folder_app : item.apps) {
                        doc.overflow.push_back(folder_app);
                    }
                }
            }
        }
        if (doc.pages.empty()) {
            doc.pages.resize(1);
        }
    };

    HomeDocumentReconcileResult result;
    HomeLayoutPage default_page0 = MakeDefaultHomeWidgetPage(widget_registry);
    if (!default_page0.entries.empty() &&
        original_root_count <= 84u &&
        reconciled_root_count <= 84u) {
        std::vector<HomeLayoutItem> all_items = retained_and_folder_overflow;
        for (const auto& new_app : pending_new_apps) {
            all_items.push_back(HomeLayoutItem::App(new_app));
        }

        HomeLayoutDocument prepended;
        prepended.version = kHomeLayoutSchemaVersionV2;
        prepended.revision = saved_v1.revision;
        prepended.pages.push_back(std::move(default_page0));
        place_1d_items(prepended, 1, all_items);
        if (FitsSustainableBudget(prepended)) {
            result.document = std::move(prepended);
            result.changed = true;
            result.prepended_default_widgets = true;
            result.reconciled_over_budget = false;
            return result;
        }
    }

    HomeLayoutDocument base_doc;
    base_doc.version = kHomeLayoutSchemaVersionV2;
    base_doc.revision = saved_v1.revision;
    place_1d_items(base_doc, 0, retained_and_folder_overflow);

    if (!FitsSustainableBudget(base_doc)) {
        result.document = std::move(base_doc);
        result.ephemeral_overflow_apps = std::move(pending_new_apps);
        result.reconciled_over_budget = true;
        result.changed = true;
        return result;
    }

    std::array<uint16_t, kHomeMaxPages> page_masks{};
    size_t next_cursor = 0;
    for (size_t p = 0; p < base_doc.pages.size(); ++p) {
        page_masks[p] = base_doc.pages[p].ComputeOccupiedMask();
        for (const auto& entry : base_doc.pages[p].entries) {
            next_cursor = std::max(next_cursor, p * kHomeCellsPerPage + entry.cell + 1);
        }
    }
    if (!base_doc.overflow.empty()) {
        next_cursor = kHomeMaxManagedSlots;
    }

    for (const auto& new_app : pending_new_apps) {
        if (result.reconciled_over_budget) {
            result.ephemeral_overflow_apps.push_back(new_app);
            continue;
        }
        HomeLayoutDocument candidate = base_doc;
        std::array<uint16_t, kHomeMaxPages> candidate_masks = page_masks;
        size_t placed_slot = next_cursor;
        if (next_cursor < kHomeMaxManagedSlots &&
            TryPlaceAppFromCursor(candidate, candidate_masks, next_cursor, new_app, &placed_slot)) {
            if (FitsSustainableBudget(candidate)) {
                base_doc = std::move(candidate);
                page_masks = candidate_masks;
                next_cursor = placed_slot + 1;
                continue;
            }
        } else {
            candidate = base_doc;
            candidate.overflow.push_back(new_app);
            if (FitsSustainableBudget(candidate)) {
                base_doc = std::move(candidate);
                next_cursor = kHomeMaxManagedSlots;
                continue;
            }
        }

        result.ephemeral_overflow_apps.push_back(new_app);
        result.reconciled_over_budget = true;
    }

    HomeLayout normalized_saved = saved_v1;
    normalized_saved.version = kHomeLayoutSchemaVersion;
    const bool same_1d =
        !result.reconciled_over_budget && DocumentToHomeLayout(base_doc) == normalized_saved;
    result.document = std::move(base_doc);
    result.changed = !same_1d;
    return result;
}

HomeDocumentReconcileResult ReconcileHomeLayoutDocument(
    const HomeLayoutDocument& saved,
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry,
    const std::vector<HomeAppIdMigration>& migrations) {
    const HomeLayoutDocument migrated = ApplyHomeAppIdMigrationsToDocument(saved, migrations);

    std::unordered_set<std::string> visible;
    for (const auto& app_id : visible_app_ids) {
        if (IsValidAppId(app_id)) {
            visible.insert(app_id);
        }
    }

    HomeLayoutDocument resolved;
    resolved.version = kHomeLayoutSchemaVersionV2;
    resolved.revision = migrated.revision;
    const size_t input_pages =
        std::min<size_t>(std::max<size_t>(1, migrated.pages.size()), kHomeMaxPages);
    resolved.pages.resize(input_pages);

    std::unordered_set<std::string> seen_apps;
    std::unordered_set<std::string> seen_folders;
    std::unordered_set<std::string> seen_widget_iids;
    std::array<uint16_t, kHomeMaxPages> page_masks{};

    struct DeferredUnplacedApp {
        size_t preferred_linear_start = 0;
        std::string app_id;
    };
    std::vector<DeferredUnplacedApp> unplaced_retained_apps;

    for (size_t p = 0; p < migrated.pages.size() && p < kHomeMaxPages; ++p) {
        std::vector<HomePageEntry> sorted_entries = migrated.pages[p].entries;
        SortPageEntriesByCell(sorted_entries);

        for (const auto& entry : sorted_entries) {
            if (entry.type == HomeLayoutItemType::kWidget) {
                uint16_t mask = 0;
                if (!IsValidHomeWidgetId(entry.id) || !IsValidHomeWidgetIid(entry.iid) ||
                    !IsValidHomeWidgetDimensions(entry.width, entry.height) ||
                    entry.param.size() > kHomeWidgetParamMaxBytes ||
                    !IsValidHomeUtf8(entry.param) ||
                    !ComputeHomeCellMask(entry.cell, entry.width, entry.height, mask) ||
                    (page_masks[p] & mask) != 0u ||
                    !seen_widget_iids.insert(entry.iid).second) {
                    continue;
                }
                HomePageEntry kept = entry;
                kept.availability = widget_registry.IsAvailableOnTarget(kept.id)
                                        ? HomeWidgetAvailability::kAvailable
                                        : HomeWidgetAvailability::kUnavailable;
                resolved.pages[p].entries.push_back(std::move(kept));
                page_masks[p] = static_cast<uint16_t>(page_masks[p] | mask);
                continue;
            }

            if (entry.cell >= kHomeCellsPerPage) {
                continue;
            }
            const auto cell_bit = static_cast<uint16_t>(1u << entry.cell);

            if (entry.type == HomeLayoutItemType::kApp) {
                if ((page_masks[p] & cell_bit) == 0u && IsValidAppId(entry.id) &&
                    visible.find(entry.id) != visible.end() &&
                    seen_apps.insert(entry.id).second) {
                    resolved.pages[p].entries.push_back(HomePageEntry::App(entry.id, entry.cell));
                    page_masks[p] = static_cast<uint16_t>(page_masks[p] | cell_bit);
                }
                continue;
            }

            if (entry.type == HomeLayoutItemType::kFolder) {
                const bool shape_valid =
                    IsValidHomeFolderId(entry.id) && IsValidHomeFolderName(entry.name) &&
                    (page_masks[p] & cell_bit) == 0u;
                const bool keep_folder = shape_valid && seen_folders.insert(entry.id).second;
                if (!keep_folder) {
                    bool placed_first_in_place = false;
                    for (const auto& app_id : entry.apps) {
                        if (!IsValidAppId(app_id) || visible.find(app_id) == visible.end() ||
                            !seen_apps.insert(app_id).second) {
                            continue;
                        }
                        if (!placed_first_in_place && (page_masks[p] & cell_bit) == 0u) {
                            resolved.pages[p].entries.push_back(
                                HomePageEntry::App(app_id, entry.cell));
                            page_masks[p] = static_cast<uint16_t>(page_masks[p] | cell_bit);
                            placed_first_in_place = true;
                        } else {
                            unplaced_retained_apps.push_back(
                                DeferredUnplacedApp{p * kHomeCellsPerPage + entry.cell + 1, app_id});
                        }
                    }
                    continue;
                }

                std::vector<std::string> folder_apps;
                for (const auto& app_id : entry.apps) {
                    if (!IsValidAppId(app_id) || visible.find(app_id) == visible.end() ||
                        !seen_apps.insert(app_id).second) {
                        continue;
                    }
                    if (folder_apps.size() < kHomeFolderMaxApps) {
                        folder_apps.push_back(app_id);
                    } else {
                        unplaced_retained_apps.push_back(
                            DeferredUnplacedApp{p * kHomeCellsPerPage + entry.cell + 1, app_id});
                    }
                }
                if (!folder_apps.empty()) {
                    resolved.pages[p].entries.push_back(
                        HomePageEntry::Folder(entry.id, entry.name, entry.cell,
                                              std::move(folder_apps)));
                    page_masks[p] = static_cast<uint16_t>(page_masks[p] | cell_bit);
                }
            }
        }
        SortPageEntriesByCell(resolved.pages[p].entries);
    }

    for (const auto& deferred : unplaced_retained_apps) {
        if (!TryPlaceAppFromCursor(resolved, page_masks, deferred.preferred_linear_start,
                                   deferred.app_id)) {
            resolved.overflow.push_back(deferred.app_id);
        }
    }

    for (const auto& overflow_app : migrated.overflow) {
        if (IsValidAppId(overflow_app) && visible.find(overflow_app) != visible.end() &&
            seen_apps.insert(overflow_app).second) {
            resolved.overflow.push_back(overflow_app);
        }
    }

    std::vector<std::string> pending_new_apps;
    for (const auto& app_id : visible_app_ids) {
        if (IsValidAppId(app_id) && visible.find(app_id) != visible.end() &&
            seen_apps.insert(app_id).second) {
            pending_new_apps.push_back(app_id);
        }
    }

    HomeDocumentReconcileResult result;
    if (!FitsSustainableBudget(resolved)) {
        result.reconciled_over_budget = true;
        result.ephemeral_overflow_apps = std::move(pending_new_apps);
        result.changed = !SamePersistedHomeLayoutDocument(resolved, saved) ||
                         !result.ephemeral_overflow_apps.empty();
        result.document = std::move(resolved);
        return result;
    }

    size_t tail_cursor = 0;
    for (size_t p = 0; p < resolved.pages.size(); ++p) {
        for (const auto& entry : resolved.pages[p].entries) {
            uint16_t mask = 0;
            if (ComputeHomeCellMask(entry.cell, entry.width, entry.height, mask)) {
                for (uint8_t c = 0; c < kHomeCellsPerPage; ++c) {
                    if ((mask & (1u << c)) != 0u) {
                        tail_cursor = std::max(tail_cursor, p * kHomeCellsPerPage + c + 1);
                    }
                }
            }
        }
    }
    if (!resolved.overflow.empty()) {
        tail_cursor = kHomeMaxManagedSlots;
    }

    for (const auto& new_app : pending_new_apps) {
        if (result.reconciled_over_budget) {
            result.ephemeral_overflow_apps.push_back(new_app);
            continue;
        }
        bool placed = false;
        if (tail_cursor < kHomeMaxManagedSlots) {
            HomeLayoutDocument candidate = resolved;
            std::array<uint16_t, kHomeMaxPages> candidate_masks = page_masks;
            size_t placed_slot = tail_cursor;
            if (TryPlaceAppFromCursor(candidate, candidate_masks, tail_cursor, new_app,
                                      &placed_slot)) {
                if (FitsSustainableBudget(candidate)) {
                    resolved = std::move(candidate);
                    page_masks = candidate_masks;
                    tail_cursor = placed_slot + 1;
                    placed = true;
                } else {
                    HomeLayoutDocument overflow_candidate = resolved;
                    overflow_candidate.overflow.push_back(new_app);
                    if (FitsSustainableBudget(overflow_candidate)) {
                        resolved = std::move(overflow_candidate);
                        tail_cursor = kHomeMaxManagedSlots;
                        placed = true;
                    }
                }
            } else {
                tail_cursor = kHomeMaxManagedSlots;
            }
        }

        if (!placed && tail_cursor >= kHomeMaxManagedSlots) {
            HomeLayoutDocument overflow_candidate = resolved;
            overflow_candidate.overflow.push_back(new_app);
            if (FitsSustainableBudget(overflow_candidate)) {
                resolved = std::move(overflow_candidate);
                placed = true;
            }
        }

        if (!placed) {
            result.ephemeral_overflow_apps.push_back(new_app);
            result.reconciled_over_budget = true;
        }
    }

    result.changed = !SamePersistedHomeLayoutDocument(resolved, saved) ||
                     !result.ephemeral_overflow_apps.empty();
    result.document = std::move(resolved);
    return result;
}

HomeBentoProjection ProjectHomeLayoutDocument(
    const HomeLayoutDocument& doc,
    const std::vector<std::string>& ephemeral_overflow_apps) {
    HomeBentoProjection result;
    std::array<HomeProjectedPage, kHomeMaxPages> work_pages{};
    size_t active_page_count =
        std::min<size_t>(std::max<size_t>(1, doc.pages.size()), kHomeMaxPages);

    for (size_t p = 0; p < doc.pages.size() && p < kHomeMaxPages; ++p) {
        std::vector<HomePageEntry> sorted = doc.pages[p].entries;
        SortPageEntriesByCell(sorted);
        for (auto& entry : sorted) {
            uint16_t mask = 0;
            if (!ComputeHomeCellMask(entry.cell, entry.width, entry.height, mask) ||
                (work_pages[p].occupied_mask & mask) != 0u) {
                continue;
            }
            work_pages[p].occupied_mask =
                static_cast<uint16_t>(work_pages[p].occupied_mask | mask);
            work_pages[p].slots.push_back(
                HomeProjectedSlot{HomeItemOrigin::kDocPageCell, std::move(entry)});
        }
    }

    size_t doc_overflow_cursor = 0;
    for (size_t p = 0; p < kHomeMaxPages && doc_overflow_cursor < doc.overflow.size(); ++p) {
        bool page_modified = false;
        for (uint8_t c = 0;
             c < kHomeCellsPerPage && doc_overflow_cursor < doc.overflow.size();
             ++c) {
            const auto bit = static_cast<uint16_t>(1u << c);
            if ((work_pages[p].occupied_mask & bit) == 0u) {
                work_pages[p].slots.push_back(HomeProjectedSlot{
                    HomeItemOrigin::kDocOverflow,
                    HomePageEntry::App(doc.overflow[doc_overflow_cursor], c)});
                work_pages[p].occupied_mask =
                    static_cast<uint16_t>(work_pages[p].occupied_mask | bit);
                ++doc_overflow_cursor;
                ++result.stage_a_backfilled_count;
                active_page_count = std::max(active_page_count, p + 1);
                page_modified = true;
            }
        }
        if (page_modified) {
            SortProjectedSlotsByCell(work_pages[p].slots);
        }
    }

    const size_t remaining_doc_overflow = doc.overflow.size() - doc_overflow_cursor;
    const size_t remaining_total = remaining_doc_overflow + ephemeral_overflow_apps.size();
    if (remaining_total == 0) {
        result.pages.assign(work_pages.begin(), work_pages.begin() + active_page_count);
        return result;
    }

    active_page_count = kHomeMaxPages;
    result.has_all_apps = true;
    size_t ephemeral_cursor = 0;
    auto has_more_overflow = [&]() {
        return doc_overflow_cursor < doc.overflow.size() ||
               ephemeral_cursor < ephemeral_overflow_apps.size();
    };
    auto pop_next_overflow = [&]() -> HomeOverflowAppEntry {
        if (doc_overflow_cursor < doc.overflow.size()) {
            return HomeOverflowAppEntry{doc.overflow[doc_overflow_cursor++],
                                        HomeItemOrigin::kDocOverflow};
        }
        return HomeOverflowAppEntry{ephemeral_overflow_apps[ephemeral_cursor++],
                                    HomeItemOrigin::kEphemeralOverflow};
    };

    constexpr size_t kLastPage = kHomeMaxPages - 1;
    constexpr uint8_t kLastCell = static_cast<uint8_t>(kHomeCellsPerPage - 1);
    constexpr uint16_t kLastCellBit = static_cast<uint16_t>(1u << kLastCell);

    HomeProjectedPage& page7 = work_pages[kLastPage];
    auto covering_it = page7.slots.end();
    uint16_t covering_mask = 0;
    for (auto it = page7.slots.begin(); it != page7.slots.end(); ++it) {
        uint16_t mask = 0;
        if (ComputeHomeCellMask(it->entry.cell, it->entry.width, it->entry.height, mask) &&
            (mask & kLastCellBit) != 0u) {
            covering_it = it;
            covering_mask = mask;
            break;
        }
    }

    if (covering_it == page7.slots.end()) {
        page7.slots.push_back(HomeProjectedSlot{
            HomeItemOrigin::kVirtualAllApps, HomePageEntry::App("all_apps", kLastCell)});
        page7.occupied_mask = static_cast<uint16_t>(page7.occupied_mask | kLastCellBit);
        while (has_more_overflow()) {
            result.all_apps_items.push_back(pop_next_overflow());
        }
    } else if (covering_it->entry.type == HomeLayoutItemType::kApp) {
        result.all_apps_items.push_back(
            HomeOverflowAppEntry{covering_it->entry.id, covering_it->origin});
        covering_it->origin = HomeItemOrigin::kVirtualAllApps;
        covering_it->entry = HomePageEntry::App("all_apps", kLastCell);
        while (has_more_overflow()) {
            result.all_apps_items.push_back(pop_next_overflow());
        }
    } else if (covering_it->entry.type == HomeLayoutItemType::kFolder) {
        result.displaced_folder_id = covering_it->entry.id;
        for (const auto& member_id : covering_it->entry.apps) {
            result.all_apps_items.push_back(
                HomeOverflowAppEntry{member_id, HomeItemOrigin::kDocPageCell});
        }
        covering_it->origin = HomeItemOrigin::kVirtualAllApps;
        covering_it->entry = HomePageEntry::App("all_apps", kLastCell);
        while (has_more_overflow()) {
            result.all_apps_items.push_back(pop_next_overflow());
        }
    } else if (covering_it->entry.type == HomeLayoutItemType::kWidget) {
        HomeFoldedWidgetNotice notice;
        notice.widget_id = covering_it->entry.id;
        notice.widget_iid = covering_it->entry.iid;
        notice.original_cell = covering_it->entry.cell;
        notice.width = covering_it->entry.width;
        notice.height = covering_it->entry.height;
        notice.param = covering_it->entry.param;
        notice.availability = covering_it->entry.availability;
        result.folded_widget_notice = std::move(notice);

        page7.slots.erase(covering_it);
        page7.occupied_mask =
            static_cast<uint16_t>(page7.occupied_mask & static_cast<uint16_t>(~covering_mask));

        for (uint8_t c = 0; c < kLastCell; ++c) {
            const auto bit = static_cast<uint16_t>(1u << c);
            if ((covering_mask & bit) != 0u && has_more_overflow()) {
                HomeOverflowAppEntry backfilled = pop_next_overflow();
                page7.slots.push_back(HomeProjectedSlot{
                    backfilled.origin, HomePageEntry::App(std::move(backfilled.app_id), c)});
                page7.occupied_mask = static_cast<uint16_t>(page7.occupied_mask | bit);
                ++result.stage_b_backfilled_count;
            }
        }

        page7.slots.push_back(HomeProjectedSlot{
            HomeItemOrigin::kVirtualAllApps, HomePageEntry::App("all_apps", kLastCell)});
        page7.occupied_mask = static_cast<uint16_t>(page7.occupied_mask | kLastCellBit);
        while (has_more_overflow()) {
            result.all_apps_items.push_back(pop_next_overflow());
        }
    }

    SortProjectedSlotsByCell(page7.slots);
    result.pages.assign(work_pages.begin(), work_pages.begin() + active_page_count);
    return result;
}

bool MaterializeBackfilledOverflow(HomeLayoutDocument& candidate,
                                   bool require_sustainable_budget) {
    if (ValidateHomeLayoutDocument(candidate) != HomeLayoutValidationStatus::kOk) {
        return false;
    }
    if (candidate.overflow.empty()) {
        return !require_sustainable_budget || FitsSustainableBudget(candidate);
    }

    HomeLayoutDocument work = candidate;
    std::array<uint16_t, kHomeMaxPages> masks{};
    for (size_t p = 0; p < work.pages.size(); ++p) {
        bool ok = false;
        masks[p] = work.pages[p].ComputeOccupiedMask(&ok);
        if (!ok) {
            return false;
        }
    }

    size_t materialized = 0;
    for (size_t p = 0; p < kHomeMaxPages && materialized < work.overflow.size(); ++p) {
        bool page_changed = false;
        for (uint8_t c = 0; c < kHomeCellsPerPage && materialized < work.overflow.size(); ++c) {
            const auto bit = static_cast<uint16_t>(1u << c);
            if ((masks[p] & bit) == 0u) {
                if (work.pages.size() <= p) {
                    work.pages.resize(p + 1);
                }
                work.pages[p].entries.push_back(HomePageEntry::App(work.overflow[materialized], c));
                masks[p] = static_cast<uint16_t>(masks[p] | bit);
                ++materialized;
                page_changed = true;
            }
        }
        if (page_changed) {
            SortPageEntriesByCell(work.pages[p].entries);
        }
    }

    if (materialized > 0) {
        work.overflow.erase(work.overflow.begin(),
                            work.overflow.begin() + static_cast<std::ptrdiff_t>(materialized));
    }

    if (ValidateHomeLayoutDocument(work) != HomeLayoutValidationStatus::kOk) {
        return false;
    }
    if (require_sustainable_budget && !FitsSustainableBudget(work)) {
        return false;
    }

    candidate = std::move(work);
    return true;
}

std::optional<std::string> GenerateUniqueHomeWidgetIid(
    const HomeLayoutDocument& doc,
    const std::function<uint32_t()>& entropy,
    size_t max_attempts) {
    if (ValidateHomeLayoutDocument(doc) != HomeLayoutValidationStatus::kOk || !entropy ||
        max_attempts == 0) {
        return std::nullopt;
    }

    std::unordered_set<std::string> iids;
    for (const auto& page : doc.pages) {
        for (const auto& entry : page.entries) {
            if (entry.type == HomeLayoutItemType::kWidget) {
                iids.insert(entry.iid);
            }
        }
    }

    for (size_t attempt = 0; attempt < max_attempts; ++attempt) {
        char buffer[11] = {};
        std::snprintf(buffer, sizeof(buffer), "w_%08" PRIx32, entropy());
        std::string candidate(buffer);
        if (iids.find(candidate) == iids.end()) {
            return candidate;
        }
    }
    return std::nullopt;
}

std::optional<std::string> GenerateUniqueHomeFolderId(
    const HomeLayoutDocument& doc,
    const std::function<uint32_t()>& entropy,
    size_t max_attempts) {
    if (ValidateHomeLayoutDocument(doc) != HomeLayoutValidationStatus::kOk || !entropy ||
        max_attempts == 0) {
        return std::nullopt;
    }

    std::unordered_set<std::string> folder_ids;
    for (const auto& page : doc.pages) {
        for (const auto& entry : page.entries) {
            if (entry.type == HomeLayoutItemType::kFolder) {
                folder_ids.insert(entry.id);
            }
        }
    }

    for (size_t attempt = 0; attempt < max_attempts; ++attempt) {
        char buffer[11] = {};
        std::snprintf(buffer, sizeof(buffer), "f_%08" PRIx32, entropy());
        std::string candidate(buffer);
        if (folder_ids.find(candidate) == folder_ids.end()) {
            return candidate;
        }
    }
    return std::nullopt;
}

HomeBentoEditResult MoveHomeBentoItem(
    const HomeLayoutDocument& doc,
    const HomeRootItemKey& item,
    size_t target_page,
    uint8_t target_cell,
    const PhoneWidgetRegistry* widget_registry,
    const std::vector<std::string>& ephemeral_overflow_apps) {
    if (ValidateHomeLayoutDocument(doc, widget_registry) != HomeLayoutValidationStatus::kOk) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }
    if (!ephemeral_overflow_apps.empty()) {
        return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
    }
    if (target_page >= kHomeMaxPages || target_cell >= kHomeCellsPerPage) {
        return BentoEditFailure(HomeBentoEditStatus::kOutOfBounds);
    }

    const HomeBentoProjection live_proj =
        ProjectHomeLayoutDocument(doc, ephemeral_overflow_apps);
    bool visible_on_grid = false;
    for (const auto& page : live_proj.pages) {
        for (const auto& slot : page.slots) {
            if (slot.is_all_apps()) {
                continue;
            }
            if (slot.entry.RootKey() == item) {
                if (slot.origin == HomeItemOrigin::kEphemeralOverflow ||
                    slot.origin == HomeItemOrigin::kVirtualAllApps) {
                    return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
                }
                if (slot.origin == HomeItemOrigin::kDocOverflow) {
                    const auto ovf_it =
                        std::find(doc.overflow.begin(), doc.overflow.end(), item.id);
                    if (ovf_it == doc.overflow.end() ||
                        static_cast<size_t>(ovf_it - doc.overflow.begin()) >=
                            live_proj.stage_a_backfilled_count) {
                        return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
                    }
                }
                visible_on_grid = true;
                break;
            }
        }
        if (visible_on_grid) {
            break;
        }
    }
    if (!visible_on_grid) {
        for (const auto& overflow_item : live_proj.all_apps_items) {
            if (item.type == HomeLayoutItemType::kApp && overflow_item.app_id == item.id) {
                return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
            }
        }
        if (live_proj.folded_widget_notice.has_value() &&
            item.type == HomeLayoutItemType::kWidget &&
            live_proj.folded_widget_notice->widget_iid == item.id) {
            return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
        }
        if (live_proj.displaced_folder_id.has_value() &&
            item.type == HomeLayoutItemType::kFolder &&
            *live_proj.displaced_folder_id == item.id) {
            return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
        }
        return BentoEditFailure(HomeBentoEditStatus::kItemNotFound);
    }

    HomeLayoutDocument candidate = doc;
    if (!MaterializeBackfilledOverflow(candidate)) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }

    size_t source_page = kHomeMaxPages;
    size_t source_entry_idx = 0;
    for (size_t p = 0; p < candidate.pages.size(); ++p) {
        for (size_t idx = 0; idx < candidate.pages[p].entries.size(); ++idx) {
            if (candidate.pages[p].entries[idx].RootKey() == item) {
                source_page = p;
                source_entry_idx = idx;
                break;
            }
        }
        if (source_page < kHomeMaxPages) {
            break;
        }
    }
    if (source_page >= kHomeMaxPages) {
        if (item.type == HomeLayoutItemType::kApp &&
            std::find(candidate.overflow.begin(), candidate.overflow.end(), item.id) !=
                candidate.overflow.end()) {
            return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
        }
        return BentoEditFailure(HomeBentoEditStatus::kItemNotFound);
    }

    HomePageEntry moving = candidate.pages[source_page].entries[source_entry_idx];
    if (source_page == target_page && moving.cell == target_cell) {
        return BentoEditFailure(HomeBentoEditStatus::kNoChange);
    }

    uint16_t target_mask = 0;
    if (!ComputeHomeCellMask(target_cell, moving.width, moving.height, target_mask)) {
        return BentoEditFailure(HomeBentoEditStatus::kOutOfBounds);
    }

    candidate.pages[source_page].entries.erase(
        candidate.pages[source_page].entries.begin() +
        static_cast<std::ptrdiff_t>(source_entry_idx));
    if (candidate.pages.size() <= target_page) {
        candidate.pages.resize(target_page + 1);
    }

    const uint16_t remaining_mask = candidate.pages[target_page].ComputeOccupiedMask();
    if ((remaining_mask & target_mask) != 0u) {
        return BentoEditFailure(HomeBentoEditStatus::kCellOverlap);
    }

    moving.cell = target_cell;
    candidate.pages[target_page].entries.push_back(std::move(moving));
    SortPageEntriesByCell(candidate.pages[target_page].entries);

    if (ValidateHomeLayoutDocument(candidate, widget_registry) !=
        HomeLayoutValidationStatus::kOk) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }
    if (!FitsSustainableBudget(candidate)) {
        return BentoEditFailure(HomeBentoEditStatus::kTooLarge);
    }

    HomeBentoEditResult result;
    result.status = HomeBentoEditStatus::kApplied;
    result.candidate = std::move(candidate);
    return result;
}

HomeBentoEditResult ResizeHomeBentoWidget(
    const HomeLayoutDocument& doc,
    std::string_view widget_iid,
    uint8_t new_width,
    uint8_t new_height,
    const PhoneWidgetRegistry* widget_registry,
    const std::vector<std::string>& ephemeral_overflow_apps) {
    if (ValidateHomeLayoutDocument(doc, widget_registry) != HomeLayoutValidationStatus::kOk) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }
    if (!ephemeral_overflow_apps.empty()) {
        return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
    }
    PhoneWidgetSpan new_span = PhoneWidgetSpan::k1x1;
    if (!HomeWidgetSpanFromDimensions(new_width, new_height, new_span)) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidRequest);
    }

    const HomeBentoProjection live_proj =
        ProjectHomeLayoutDocument(doc, ephemeral_overflow_apps);
    if (live_proj.folded_widget_notice.has_value() &&
        live_proj.folded_widget_notice->widget_iid == widget_iid) {
        return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
    }

    HomeLayoutDocument candidate = doc;
    if (!MaterializeBackfilledOverflow(candidate)) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }

    for (size_t p = 0; p < candidate.pages.size(); ++p) {
        for (size_t idx = 0; idx < candidate.pages[p].entries.size(); ++idx) {
            auto& entry = candidate.pages[p].entries[idx];
            if (entry.type != HomeLayoutItemType::kWidget || entry.iid != widget_iid) {
                continue;
            }
            if (entry.width == new_width && entry.height == new_height) {
                return BentoEditFailure(HomeBentoEditStatus::kNoChange);
            }
            if (widget_registry != nullptr) {
                const PhoneWidgetDescriptor* desc = widget_registry->FindDescriptor(entry.id);
                if (desc != nullptr &&
                    (desc->supported_spans() & static_cast<uint8_t>(new_span)) == 0u) {
                    return BentoEditFailure(HomeBentoEditStatus::kInvalidRequest);
                }
            }

            uint16_t target_mask = 0;
            if (!ComputeHomeCellMask(entry.cell, new_width, new_height, target_mask)) {
                return BentoEditFailure(HomeBentoEditStatus::kOutOfBounds);
            }

            uint16_t other_mask = 0;
            for (size_t other = 0; other < candidate.pages[p].entries.size(); ++other) {
                if (other == idx) {
                    continue;
                }
                uint16_t m = 0;
                if (ComputeHomeCellMask(candidate.pages[p].entries[other].cell,
                                        candidate.pages[p].entries[other].width,
                                        candidate.pages[p].entries[other].height, m)) {
                    other_mask = static_cast<uint16_t>(other_mask | m);
                }
            }
            if ((other_mask & target_mask) != 0u) {
                return BentoEditFailure(HomeBentoEditStatus::kCellOverlap);
            }

            entry.width = new_width;
            entry.height = new_height;
            if (ValidateHomeLayoutDocument(candidate, widget_registry) !=
                HomeLayoutValidationStatus::kOk) {
                return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
            }
            if (!FitsSustainableBudget(candidate)) {
                return BentoEditFailure(HomeBentoEditStatus::kTooLarge);
            }

            HomeBentoEditResult result;
            result.status = HomeBentoEditStatus::kApplied;
            result.candidate = std::move(candidate);
            return result;
        }
    }
    return BentoEditFailure(HomeBentoEditStatus::kItemNotFound);
}

HomeBentoEditResult PlaceHomeBentoWidget(
    const HomeLayoutDocument& doc,
    HomePageEntry widget_entry,
    size_t target_page,
    const PhoneWidgetRegistry* widget_registry,
    const std::vector<std::string>& ephemeral_overflow_apps) {
    if (ValidateHomeLayoutDocument(doc, widget_registry) != HomeLayoutValidationStatus::kOk) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }
    if (!ephemeral_overflow_apps.empty()) {
        return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
    }
    if (widget_entry.type != HomeLayoutItemType::kWidget) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidRequest);
    }
    if (target_page >= kHomeMaxPages || widget_entry.cell >= kHomeCellsPerPage) {
        return BentoEditFailure(HomeBentoEditStatus::kOutOfBounds);
    }

    uint16_t target_mask = 0;
    if (!IsValidHomeWidgetDimensions(widget_entry.width, widget_entry.height)) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidRequest);
    }
    if (!ComputeHomeCellMask(widget_entry.cell, widget_entry.width, widget_entry.height,
                             target_mask)) {
        return BentoEditFailure(HomeBentoEditStatus::kOutOfBounds);
    }

    HomeLayoutDocument candidate = doc;
    if (!MaterializeBackfilledOverflow(candidate)) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }
    if (candidate.pages.size() <= target_page) {
        candidate.pages.resize(target_page + 1);
    }
    if ((candidate.pages[target_page].ComputeOccupiedMask() & target_mask) != 0u) {
        return BentoEditFailure(HomeBentoEditStatus::kCellOverlap);
    }

    if (widget_registry != nullptr) {
        widget_entry.availability = widget_registry->IsAvailableOnTarget(widget_entry.id)
                                        ? HomeWidgetAvailability::kAvailable
                                        : HomeWidgetAvailability::kUnavailable;
    }

    candidate.pages[target_page].entries.push_back(std::move(widget_entry));
    SortPageEntriesByCell(candidate.pages[target_page].entries);

    const HomeLayoutValidationStatus valid =
        ValidateHomeLayoutDocument(candidate, widget_registry);
    if (valid == HomeLayoutValidationStatus::kWidgetInstanceLimitExceeded) {
        return BentoEditFailure(HomeBentoEditStatus::kWidgetLimitExceeded);
    }
    if (valid != HomeLayoutValidationStatus::kOk) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidRequest);
    }
    if (!FitsSustainableBudget(candidate)) {
        return BentoEditFailure(HomeBentoEditStatus::kTooLarge);
    }

    HomeBentoEditResult result;
    result.status = HomeBentoEditStatus::kApplied;
    result.candidate = std::move(candidate);
    return result;
}

HomeBentoEditResult RemoveHomeBentoWidget(
    const HomeLayoutDocument& doc,
    std::string_view widget_iid,
    const PhoneWidgetRegistry* widget_registry,
    const std::vector<std::string>& ephemeral_overflow_apps) {
    if (ValidateHomeLayoutDocument(doc, widget_registry) != HomeLayoutValidationStatus::kOk) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }
    if (!ephemeral_overflow_apps.empty()) {
        return BentoEditFailure(HomeBentoEditStatus::kForbiddenOrigin);
    }

    HomeLayoutDocument candidate = doc;
    if (!MaterializeBackfilledOverflow(candidate)) {
        return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
    }

    for (size_t p = 0; p < candidate.pages.size(); ++p) {
        auto& entries = candidate.pages[p].entries;
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [&](const HomePageEntry& entry) {
                                         return entry.type == HomeLayoutItemType::kWidget &&
                                                entry.iid == widget_iid;
                                     });
        if (it == entries.end()) {
            continue;
        }
        entries.erase(it);
        if (ValidateHomeLayoutDocument(candidate, widget_registry) !=
            HomeLayoutValidationStatus::kOk) {
            return BentoEditFailure(HomeBentoEditStatus::kInvalidModel);
        }
        if (!FitsSustainableBudget(candidate)) {
            return BentoEditFailure(HomeBentoEditStatus::kTooLarge);
        }
        HomeBentoEditResult result;
        result.status = HomeBentoEditStatus::kApplied;
        result.candidate = std::move(candidate);
        return result;
    }
    return BentoEditFailure(HomeBentoEditStatus::kItemNotFound);
}

HomeLayoutProjection ProjectHomeLayout(const HomeLayout& layout) {
    HomeLayoutProjection projection;
    if (layout.items.size() <= kHomeManagedRootCapacity) {
        projection.managed_items = layout.items;
        return projection;
    }

    const size_t managed_count = kHomeManagedRootCapacity - 1;
    projection.managed_items.assign(layout.items.begin(),
                                    layout.items.begin() + managed_count);
    projection.overflow_items.assign(layout.items.begin() + managed_count,
                                     layout.items.end());
    return projection;
}

size_t HomeLayoutPageCount(size_t root_slot_count) {
    return root_slot_count == 0
               ? size_t{1}
               : (root_slot_count + kHomeAppsPerPage - 1) / kHomeAppsPerPage;
}

size_t ClampHomeLayoutPage(size_t root_slot_count, size_t requested_page) {
    return std::min(requested_page, HomeLayoutPageCount(root_slot_count) - 1);
}

HomePageRenderWindow ResolveHomePageRenderWindow(
    size_t total_pages, size_t active_page) {
    HomePageRenderWindow window;
    if (total_pages == 0) {
        return window;
    }

    const size_t active = std::min(active_page, total_pages - 1);
    window.first_page = active > 0 ? active - 1 : 0;
    const size_t last_page = std::min(active + 1, total_pages - 1);
    window.page_count = last_page - window.first_page + 1;
    return window;
}

HomePageRenderPlan ResolveHomePageRenderPlan(
    size_t total_pages, size_t active_page) {
    HomePageRenderPlan plan;
    plan.window = ResolveHomePageRenderWindow(total_pages, active_page);
    if (plan.window.page_count == 0) {
        return plan;
    }

    const size_t active = std::min(active_page, total_pages - 1);
    plan.active_page = active;
    plan.populate_order[plan.populate_count++] = active;
    if (active > 0) {
        plan.populate_order[plan.populate_count++] = active - 1;
    }
    if (active + 1 < total_pages) {
        plan.populate_order[plan.populate_count++] = active + 1;
    }
    return plan;
}

HomePageRenderPlan ResolveHomePageRenderPlan(
    const HomeBentoProjection& projection, size_t active_page) {
    const size_t total_pages = projection.page_count();
    HomePageRenderPlan plan = ResolveHomePageRenderPlan(total_pages, active_page);
    plan.anchor = CaptureHomePageAnchor(projection, plan.active_page);
    return plan;
}

HomePageAnchor CaptureHomePageAnchor(
    const HomeLayoutProjection& projection, size_t page) {
    HomePageAnchor anchor;
    anchor.fallback_page = ClampHomeLayoutPage(projection.root_slot_count(), page);
    const size_t first_item = anchor.fallback_page * kHomeAppsPerPage;
    if (first_item < projection.managed_items.size()) {
        const auto& item = projection.managed_items[first_item];
        anchor.first_visible_item = HomeRootItemKey{item.type, item.id};
    }
    return anchor;
}

HomePageAnchor CaptureHomePageAnchor(
    const HomeBentoProjection& projection, size_t page) {
    HomePageAnchor anchor;
    const size_t total_pages = projection.page_count();
    anchor.fallback_page = std::min(page, total_pages - 1);
    if (anchor.fallback_page < projection.pages.size()) {
        for (const auto& slot : projection.pages[anchor.fallback_page].slots) {
            if (!slot.is_all_apps()) {
                anchor.first_visible_item = slot.entry.RootKey();
                break;
            }
        }
    }
    return anchor;
}

size_t ResolveHomePage(
    const HomeLayoutProjection& projection, const HomePageAnchor& anchor) {
    if (anchor.first_visible_item.has_value()) {
        const auto managed = std::find_if(
            projection.managed_items.begin(), projection.managed_items.end(),
            [&](const HomeLayoutItem& item) {
                return item.type == anchor.first_visible_item->type &&
                       item.id == anchor.first_visible_item->id;
            });
        if (managed != projection.managed_items.end()) {
            return static_cast<size_t>(managed - projection.managed_items.begin()) /
                   kHomeAppsPerPage;
        }
        const auto overflow = std::find_if(
            projection.overflow_items.begin(), projection.overflow_items.end(),
            [&](const HomeLayoutItem& item) {
                return item.type == anchor.first_visible_item->type &&
                       item.id == anchor.first_visible_item->id;
            });
        if (overflow != projection.overflow_items.end() && projection.has_all_apps()) {
            return (projection.root_slot_count() - 1) / kHomeAppsPerPage;
        }
    }
    return ClampHomeLayoutPage(projection.root_slot_count(), anchor.fallback_page);
}

size_t ResolveHomePage(
    const HomeBentoProjection& projection, const HomePageAnchor& anchor) {
    const size_t total_pages = projection.page_count();
    if (anchor.first_visible_item.has_value()) {
        const HomeRootItemKey& key = *anchor.first_visible_item;
        for (size_t p = 0; p < projection.pages.size(); ++p) {
            for (const auto& slot : projection.pages[p].slots) {
                if (!slot.is_all_apps() && slot.entry.RootKey() == key) {
                    return p;
                }
            }
        }
        if (projection.has_all_apps) {
            if (key.type == HomeLayoutItemType::kApp) {
                const auto it = std::find_if(
                    projection.all_apps_items.begin(), projection.all_apps_items.end(),
                    [&](const HomeOverflowAppEntry& entry) { return entry.app_id == key.id; });
                if (it != projection.all_apps_items.end()) {
                    return kHomeMaxPages - 1;
                }
            } else if (key.type == HomeLayoutItemType::kWidget &&
                       projection.folded_widget_notice.has_value() &&
                       projection.folded_widget_notice->widget_iid == key.id) {
                return kHomeMaxPages - 1;
            } else if (key.type == HomeLayoutItemType::kFolder &&
                       projection.displaced_folder_id.has_value() &&
                       *projection.displaced_folder_id == key.id) {
                return kHomeMaxPages - 1;
            }
        }
    }
    return std::min(anchor.fallback_page, total_pages - 1);
}

void HomePageSession::Capture(const HomeLayoutProjection& projection, size_t page) {
    anchor_ = CaptureHomePageAnchor(projection, page);
}

void HomePageSession::Capture(const HomeBentoProjection& projection, size_t page) {
    anchor_ = CaptureHomePageAnchor(projection, page);
}

void HomePageSession::Focus(
    const HomeLayoutProjection& projection, const HomeRootItemKey& item) {
    anchor_.first_visible_item = item;
    const auto managed = FindHomeManagedRootItem(projection, item);
    if (managed.has_value()) {
        anchor_.fallback_page = *managed / kHomeAppsPerPage;
        return;
    }
    const auto overflow = std::find_if(
        projection.overflow_items.begin(), projection.overflow_items.end(),
        [&](const HomeLayoutItem& candidate) {
            return candidate.type == item.type && candidate.id == item.id;
        });
    if (overflow != projection.overflow_items.end() && projection.has_all_apps()) {
        anchor_.fallback_page = (projection.root_slot_count() - 1) / kHomeAppsPerPage;
    }
}

void HomePageSession::Focus(
    const HomeBentoProjection& projection, const HomeRootItemKey& item) {
    anchor_.first_visible_item = item;
    for (size_t p = 0; p < projection.pages.size(); ++p) {
        for (const auto& slot : projection.pages[p].slots) {
            if (!slot.is_all_apps() && slot.entry.RootKey() == item) {
                anchor_.fallback_page = p;
                return;
            }
        }
    }
    if (projection.has_all_apps) {
        if (item.type == HomeLayoutItemType::kApp) {
            const auto it = std::find_if(
                projection.all_apps_items.begin(), projection.all_apps_items.end(),
                [&](const HomeOverflowAppEntry& entry) { return entry.app_id == item.id; });
            if (it != projection.all_apps_items.end()) {
                anchor_.fallback_page = kHomeMaxPages - 1;
            }
        } else if (item.type == HomeLayoutItemType::kWidget &&
                   projection.folded_widget_notice.has_value() &&
                   projection.folded_widget_notice->widget_iid == item.id) {
            anchor_.fallback_page = kHomeMaxPages - 1;
        } else if (item.type == HomeLayoutItemType::kFolder &&
                   projection.displaced_folder_id.has_value() &&
                   *projection.displaced_folder_id == item.id) {
            anchor_.fallback_page = kHomeMaxPages - 1;
        }
    }
}

size_t HomePageSession::Restore(const HomeLayoutProjection& projection) const {
    return ResolveHomePage(projection, anchor_);
}

size_t HomePageSession::Restore(const HomeBentoProjection& projection) const {
    return ResolveHomePage(projection, anchor_);
}

HomeLayoutEditResult MoveHomeManagedRootItem(
    const HomeLayout& layout,
    const HomeRootItemKey& item,
    HomeMoveDirection direction) {
    HomeLayoutEditResult result;

    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        result.status = HomeLayoutEditStatus::kInvalidModel;
        return result;
    }
    if (!IsValidMoveDirection(direction)) {
        result.status = HomeLayoutEditStatus::kInvalidRequest;
        return result;
    }

    const auto source = std::find_if(
        layout.items.begin(), layout.items.end(), [&](const HomeLayoutItem& candidate) {
            return candidate.type == item.type && candidate.id == item.id;
        });
    if (source == layout.items.end()) {
        result.status = HomeLayoutEditStatus::kItemNotFound;
        return result;
    }

    const size_t source_index = static_cast<size_t>(source - layout.items.begin());
    const HomeLayoutProjection projection = ProjectHomeLayout(layout);
    if (!CanMoveHomeManagedRootItem(projection, item, direction)) {
        result.status = HomeLayoutEditStatus::kNoChange;
        result.destination_index = source_index;
        return result;
    }

    const size_t destination_index = direction == HomeMoveDirection::kPrevious
                                         ? source_index - 1
                                         : source_index + 1;
    HomeLayout candidate = layout;
    std::swap(candidate.items[source_index], candidate.items[destination_index]);
    if (ValidateHomeLayout(candidate) != HomeLayoutValidationStatus::kOk) {
        result.status = HomeLayoutEditStatus::kInvalidModel;
        return result;
    }

    result.status = HomeLayoutEditStatus::kApplied;
    result.candidate = std::move(candidate);
    result.destination_index = destination_index;
    return result;
}

std::optional<size_t> FindHomeRootItem(
    const HomeLayout& layout, const HomeRootItemKey& item) {
    const auto match = std::find_if(
        layout.items.begin(), layout.items.end(), [&](const HomeLayoutItem& candidate) {
            return candidate.type == item.type && candidate.id == item.id;
        });
    if (match == layout.items.end()) {
        return std::nullopt;
    }
    return static_cast<size_t>(match - layout.items.begin());
}

std::optional<std::string> GenerateUniqueHomeFolderId(
    const HomeLayout& layout,
    const std::function<uint32_t()>& entropy,
    size_t max_attempts) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk || !entropy ||
        max_attempts == 0) {
        return std::nullopt;
    }

    std::unordered_set<std::string> folder_ids;
    for (const auto& item : layout.items) {
        if (item.type == HomeLayoutItemType::kFolder) {
            folder_ids.insert(item.id);
        }
    }
    for (size_t attempt = 0; attempt < max_attempts; ++attempt) {
        char buffer[11] = {};
        std::snprintf(buffer, sizeof(buffer), "f_%08" PRIx32, entropy());
        std::string candidate(buffer);
        if (folder_ids.find(candidate) == folder_ids.end()) {
            return candidate;
        }
    }
    return std::nullopt;
}

HomeLayoutEditResult CreateHomeFolder(
    const HomeLayout& layout,
    std::string folder_id,
    std::string folder_name,
    const std::vector<HomeRootItemKey>& root_apps) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (!IsValidHomeFolderId(folder_id) || !IsValidHomeFolderName(folder_name) ||
        root_apps.empty() || root_apps.size() > kHomeFolderMaxApps) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    if (std::any_of(layout.items.begin(), layout.items.end(), [&](const HomeLayoutItem& item) {
            return item.type == HomeLayoutItemType::kFolder && item.id == folder_id;
        })) {
        return EditFailure(HomeLayoutEditStatus::kFolderIdConflict);
    }

    std::vector<size_t> source_indices;
    source_indices.reserve(root_apps.size());
    for (const auto& app : root_apps) {
        if (app.type != HomeLayoutItemType::kApp) {
            return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
        }
        const auto source = FindHomeRootItem(layout, app);
        if (!source.has_value()) {
            return EditFailure(HomeLayoutEditStatus::kItemNotFound);
        }
        if (std::find(source_indices.begin(), source_indices.end(), *source) !=
            source_indices.end()) {
            return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
        }
        source_indices.push_back(*source);
    }
    std::sort(source_indices.begin(), source_indices.end());

    std::vector<std::string> members;
    members.reserve(source_indices.size());
    for (const size_t source : source_indices) {
        members.push_back(layout.items[source].id);
    }

    const size_t destination_index = source_indices.front();
    HomeLayout candidate = layout;
    std::vector<HomeLayoutItem> items;
    items.reserve(layout.items.size() - source_indices.size() + 1);
    for (size_t index = 0; index < layout.items.size(); ++index) {
        if (index == destination_index) {
            items.push_back(HomeLayoutItem::Folder(
                std::move(folder_id), std::move(folder_name), std::move(members)));
        }
        if (!std::binary_search(source_indices.begin(), source_indices.end(), index)) {
            items.push_back(layout.items[index]);
        }
    }
    candidate.items = std::move(items);
    return AppliedEdit(std::move(candidate), destination_index);
}

HomeLayoutEditResult RenameHomeFolder(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string folder_name) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (folder.type != HomeLayoutItemType::kFolder ||
        !IsValidHomeFolderName(folder_name)) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    const auto folder_index = FindHomeRootItem(layout, folder);
    if (!folder_index.has_value()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    if (layout.items[*folder_index].name == folder_name) {
        return EditFailure(HomeLayoutEditStatus::kNoChange, *folder_index);
    }

    HomeLayout candidate = layout;
    candidate.items[*folder_index].name = std::move(folder_name);
    return AppliedEdit(std::move(candidate), *folder_index);
}

HomeLayoutEditResult MoveHomeRootAppIntoFolder(
    const HomeLayout& layout,
    const HomeRootItemKey& app,
    const HomeRootItemKey& folder) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (app.type != HomeLayoutItemType::kApp ||
        folder.type != HomeLayoutItemType::kFolder) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    const auto app_index = FindHomeRootItem(layout, app);
    const auto folder_index = FindHomeRootItem(layout, folder);
    if (!app_index.has_value() || !folder_index.has_value()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    if (layout.items[*folder_index].apps.size() >= kHomeFolderMaxApps) {
        return EditFailure(HomeLayoutEditStatus::kFolderFull);
    }

    HomeLayout candidate = layout;
    candidate.items[*folder_index].apps.push_back(app.id);
    candidate.items.erase(candidate.items.begin() + static_cast<std::ptrdiff_t>(*app_index));
    const size_t destination_index =
        *folder_index - (*app_index < *folder_index ? size_t{1} : size_t{0});
    return AppliedEdit(std::move(candidate), destination_index);
}

bool CanMoveHomeFolderApp(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id,
    HomeMoveDirection direction) {
    if (!IsValidMoveDirection(direction) ||
        ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk ||
        folder.type != HomeLayoutItemType::kFolder) {
        return false;
    }
    const auto folder_index = FindHomeRootItem(layout, folder);
    if (!folder_index.has_value()) {
        return false;
    }
    const auto& members = layout.items[*folder_index].apps;
    const auto member = std::find(members.begin(), members.end(), app_id);
    if (member == members.end()) {
        return false;
    }
    const size_t member_index = static_cast<size_t>(member - members.begin());
    return direction == HomeMoveDirection::kPrevious
               ? member_index > 0
               : member_index + 1 < members.size();
}

HomeLayoutEditResult MoveHomeFolderApp(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id,
    HomeMoveDirection direction) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (!IsValidMoveDirection(direction) ||
        folder.type != HomeLayoutItemType::kFolder || app_id.empty()) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    const auto folder_index = FindHomeRootItem(layout, folder);
    if (!folder_index.has_value()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    const auto& members = layout.items[*folder_index].apps;
    const auto member = std::find(members.begin(), members.end(), app_id);
    if (member == members.end()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    const size_t member_index = static_cast<size_t>(member - members.begin());
    if (!CanMoveHomeFolderApp(layout, folder, app_id, direction)) {
        return EditFailure(HomeLayoutEditStatus::kNoChange, member_index);
    }
    const size_t destination_index = direction == HomeMoveDirection::kPrevious
                                         ? member_index - 1
                                         : member_index + 1;
    HomeLayout candidate = layout;
    std::swap(candidate.items[*folder_index].apps[member_index],
              candidate.items[*folder_index].apps[destination_index]);
    return AppliedEdit(std::move(candidate), destination_index);
}

HomeLayoutEditResult MoveHomeFolderAppToRoot(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (folder.type != HomeLayoutItemType::kFolder || app_id.empty()) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    const auto folder_index = FindHomeRootItem(layout, folder);
    if (!folder_index.has_value()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    const auto& members = layout.items[*folder_index].apps;
    const auto member = std::find(members.begin(), members.end(), app_id);
    if (member == members.end()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }

    HomeLayout candidate = layout;
    auto& candidate_members = candidate.items[*folder_index].apps;
    const size_t member_index = static_cast<size_t>(member - members.begin());
    if (candidate_members.size() == 1) {
        candidate.items[*folder_index] = HomeLayoutItem::App(std::string(app_id));
        return AppliedEdit(std::move(candidate), *folder_index);
    }
    candidate_members.erase(
        candidate_members.begin() + static_cast<std::ptrdiff_t>(member_index));
    const size_t destination_index = *folder_index + 1;
    candidate.items.insert(
        candidate.items.begin() + static_cast<std::ptrdiff_t>(destination_index),
        HomeLayoutItem::App(std::string(app_id)));
    return AppliedEdit(std::move(candidate), destination_index);
}

HomeLayoutEditResult MoveHomeFolderAppIntoFolder(
    const HomeLayout& layout,
    const HomeRootItemKey& source_folder,
    std::string_view app_id,
    const HomeRootItemKey& destination_folder) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (source_folder.type != HomeLayoutItemType::kFolder ||
        destination_folder.type != HomeLayoutItemType::kFolder ||
        source_folder == destination_folder || app_id.empty()) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    const auto source_index = FindHomeRootItem(layout, source_folder);
    const auto destination_index = FindHomeRootItem(layout, destination_folder);
    if (!source_index.has_value() || !destination_index.has_value()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    const auto& source_members = layout.items[*source_index].apps;
    const auto source_member = std::find(source_members.begin(), source_members.end(), app_id);
    if (source_member == source_members.end()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }
    if (layout.items[*destination_index].apps.size() >= kHomeFolderMaxApps) {
        return EditFailure(HomeLayoutEditStatus::kFolderFull);
    }

    HomeLayout candidate = layout;
    const size_t member_index =
        static_cast<size_t>(source_member - source_members.begin());
    candidate.items[*source_index].apps.erase(
        candidate.items[*source_index].apps.begin() +
        static_cast<std::ptrdiff_t>(member_index));
    size_t final_destination = *destination_index;
    if (candidate.items[*source_index].apps.empty()) {
        candidate.items.erase(
            candidate.items.begin() + static_cast<std::ptrdiff_t>(*source_index));
        if (*source_index < *destination_index) {
            --final_destination;
        }
    }
    candidate.items[final_destination].apps.push_back(std::string(app_id));
    return AppliedEdit(std::move(candidate), final_destination);
}

HomeLayoutEditResult DissolveHomeFolder(
    const HomeLayout& layout, const HomeRootItemKey& folder) {
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return EditFailure(HomeLayoutEditStatus::kInvalidModel);
    }
    if (folder.type != HomeLayoutItemType::kFolder) {
        return EditFailure(HomeLayoutEditStatus::kInvalidRequest);
    }
    const auto folder_index = FindHomeRootItem(layout, folder);
    if (!folder_index.has_value()) {
        return EditFailure(HomeLayoutEditStatus::kItemNotFound);
    }

    std::vector<HomeLayoutItem> members;
    members.reserve(layout.items[*folder_index].apps.size());
    for (const auto& app_id : layout.items[*folder_index].apps) {
        members.push_back(HomeLayoutItem::App(app_id));
    }
    HomeLayout candidate = layout;
    candidate.items.erase(
        candidate.items.begin() + static_cast<std::ptrdiff_t>(*folder_index));
    candidate.items.insert(
        candidate.items.begin() + static_cast<std::ptrdiff_t>(*folder_index),
        members.begin(), members.end());
    return AppliedEdit(std::move(candidate), *folder_index);
}

std::optional<size_t> FindHomeManagedRootItem(
    const HomeLayoutProjection& projection, const HomeRootItemKey& item) {
    const auto match = std::find_if(
        projection.managed_items.begin(), projection.managed_items.end(),
        [&](const HomeLayoutItem& candidate) {
            return candidate.type == item.type && candidate.id == item.id;
        });
    if (match == projection.managed_items.end()) {
        return std::nullopt;
    }
    return static_cast<size_t>(match - projection.managed_items.begin());
}

bool CanMoveHomeManagedRootItem(
    const HomeLayoutProjection& projection,
    const HomeRootItemKey& item,
    HomeMoveDirection direction) {
    if (!IsValidMoveDirection(direction)) {
        return false;
    }
    const auto index = FindHomeManagedRootItem(projection, item);
    if (!index.has_value()) {
        return false;
    }
    return direction == HomeMoveDirection::kPrevious
               ? *index > 0
               : *index + 1 < projection.managed_items.size();
}

HomeLayoutEditorState ResolveHomeRootEditorState(
    const HomeLayout& layout, const HomeRootItemKey& item) {
    HomeLayoutEditorState state;
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
        return state;
    }

    const HomeLayoutProjection projection = ProjectHomeLayout(layout);
    const auto managed_position = FindHomeManagedRootItem(projection, item);
    if (managed_position.has_value()) {
        state.position = managed_position;
        state.position_count = projection.managed_items.size();
        state.can_previous = CanMoveHomeManagedRootItem(
            projection, item, HomeMoveDirection::kPrevious);
        state.can_next = CanMoveHomeManagedRootItem(
            projection, item, HomeMoveDirection::kNext);
        state.can_open_destination = item.type == HomeLayoutItemType::kApp;
        return state;
    }

    state.position = FindHomeRootItem(layout, item);
    if (state.position.has_value()) {
        state.position_count = layout.items.size();
    }
    return state;
}

HomeLayoutEditorState ResolveHomeFolderAppEditorState(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id) {
    HomeLayoutEditorState state;
    if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk ||
        folder.type != HomeLayoutItemType::kFolder) {
        return state;
    }

    const auto folder_index = FindHomeRootItem(layout, folder);
    if (folder_index.has_value()) {
        const auto& members = layout.items[*folder_index].apps;
        const auto member = std::find(members.begin(), members.end(), app_id);
        if (member != members.end()) {
            state.position = static_cast<size_t>(member - members.begin());
            state.position_count = members.size();
        }
    }
    if (!state.position.has_value()) {
        return state;
    }

    state.can_previous = CanMoveHomeFolderApp(
        layout, folder, app_id, HomeMoveDirection::kPrevious);
    state.can_next = CanMoveHomeFolderApp(
        layout, folder, app_id, HomeMoveDirection::kNext);
    const HomeLayoutProjection projection = ProjectHomeLayout(layout);
    state.can_open_destination = std::any_of(
        projection.managed_items.begin(), projection.managed_items.end(),
        [&](const HomeLayoutItem& item) {
            return item.type == HomeLayoutItemType::kFolder &&
                   item.id != folder.id &&
                   item.apps.size() < kHomeFolderMaxApps;
        });
    return state;
}

HomeLayoutReconcileResult ReconcileHomeLayout(
    const HomeLayout& saved,
    const std::vector<std::string>& visible_app_ids,
    const std::vector<HomeAppIdMigration>& migrations) {
    const HomeLayout migrated = ApplyHomeAppIdMigrations(saved, migrations);
    HomeLayout resolved;
    resolved.version = saved.version;
    resolved.revision = migrated.revision;

    std::unordered_set<std::string> visible(visible_app_ids.begin(), visible_app_ids.end());
    std::unordered_set<std::string> seen_apps;
    std::unordered_set<std::string> seen_folders;

    auto append_root_app = [&](const std::string& app_id) {
        if (IsValidAppId(app_id) && visible.find(app_id) != visible.end() &&
            seen_apps.insert(app_id).second) {
            resolved.items.push_back(HomeLayoutItem::App(app_id));
        }
    };

    for (const auto& item : migrated.items) {
        if (item.type == HomeLayoutItemType::kApp) {
            append_root_app(item.id);
            continue;
        }
        if (item.type != HomeLayoutItemType::kFolder) {
            continue;
        }

        const bool folder_shape_valid =
            IsValidHomeFolderId(item.id) && IsValidHomeFolderName(item.name);
        const bool keep_folder = folder_shape_valid && seen_folders.insert(item.id).second;
        if (!keep_folder) {
            for (const auto& app_id : item.apps) {
                append_root_app(app_id);
            }
            continue;
        }

        std::vector<std::string> folder_apps;
        std::vector<std::string> overflow_apps;
        for (const auto& app_id : item.apps) {
            if (visible.find(app_id) == visible.end() || !seen_apps.insert(app_id).second) {
                continue;
            }
            if (folder_apps.size() < kHomeFolderMaxApps) {
                folder_apps.push_back(app_id);
            } else {
                overflow_apps.push_back(app_id);
            }
        }

        if (!folder_apps.empty()) {
            resolved.items.push_back(
                HomeLayoutItem::Folder(item.id, item.name, std::move(folder_apps)));
        }
        for (const auto& app_id : overflow_apps) {
            resolved.items.push_back(HomeLayoutItem::App(app_id));
        }
    }

    for (const auto& app_id : visible_app_ids) {
        append_root_app(app_id);
    }

    const bool changed = resolved != saved;
    HomeLayoutReconcileResult result;
    result.layout = std::move(resolved);
    result.changed = changed;
    return result;
}

}  // namespace rodakos
