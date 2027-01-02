#pragma once

#include "phone_os/phone_widget_registry.h"
#include "phone_os/phone_widget_types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rodakos {

inline constexpr uint32_t kHomeLayoutSchemaVersionV1 = 1;
inline constexpr uint32_t kHomeLayoutSchemaVersionV2 = 2;
inline constexpr uint32_t kHomeLayoutSchemaVersion = kHomeLayoutSchemaVersionV2;
inline constexpr size_t kHomeLayoutMaxJsonBytes = 3072;
inline constexpr size_t kHomeFolderMaxApps = 12;
inline constexpr size_t kHomeFolderNameMaxBytes = 24;
inline constexpr size_t kHomeFolderIdGenerationAttempts = 32;
inline constexpr size_t kHomeAppsPerPage = 12;
inline constexpr size_t kHomeManagedRootCapacity = 96;

enum class HomeLayoutItemType {
    kApp,
    kFolder,
    kWidget,
};

struct HomeLayoutItem {
    HomeLayoutItemType type = HomeLayoutItemType::kApp;
    std::string id;
    std::string name;
    std::vector<std::string> apps;

    static HomeLayoutItem App(std::string app_id);
    static HomeLayoutItem Folder(std::string folder_id,
                                 std::string folder_name,
                                 std::vector<std::string> app_ids);
};

bool operator==(const HomeLayoutItem& lhs, const HomeLayoutItem& rhs);
bool operator!=(const HomeLayoutItem& lhs, const HomeLayoutItem& rhs);

struct HomeLayout {
    uint32_t version = kHomeLayoutSchemaVersion;
    uint32_t revision = 0;
    std::vector<HomeLayoutItem> items;
};

bool operator==(const HomeLayout& lhs, const HomeLayout& rhs);
bool operator!=(const HomeLayout& lhs, const HomeLayout& rhs);

enum class HomeLayoutValidationStatus {
    kOk,
    kUnsupportedVersion,
    kInvalidAppId,
    kInvalidAppShape,
    kInvalidFolderId,
    kInvalidFolderName,
    kInvalidFolderShape,
    kEmptyFolder,
    kFolderOverflow,
    kDuplicateApp,
    kDuplicateFolder,
    kInvalidItemType,
    kEmptyPages,
    kTooManyPages,
    kInvalidCell,
    kCellOverlap,
    kInvalidWidgetId,
    kInvalidWidgetIid,
    kDuplicateWidgetIid,
    kInvalidWidgetSpan,
    kWidgetOutOfBounds,
    kInvalidWidgetShape,
    kUnsupportedWidgetSpan,
    kInvalidWidgetParam,
    kWidgetInstanceLimitExceeded,
};

bool IsValidHomeUtf8(std::string_view value);
bool IsValidHomeFolderId(std::string_view value);
bool IsValidHomeFolderName(std::string_view value);
bool IsValidHomeWidgetId(std::string_view value);
bool IsValidHomeWidgetIid(std::string_view value);
bool IsValidHomeWidgetDimensions(uint8_t width, uint8_t height);
bool HomeWidgetSpanFromDimensions(uint8_t width, uint8_t height, PhoneWidgetSpan& out);
bool HomeWidgetDimensionsFromSpan(PhoneWidgetSpan span, uint8_t& width, uint8_t& height);
bool ComputeHomeCellMask(uint8_t cell, uint8_t width, uint8_t height, uint16_t& mask_out);

HomeLayoutValidationStatus ValidateHomeLayout(const HomeLayout& layout);

HomeLayout MakeDefaultHomeLayout(const std::vector<std::string>& visible_app_ids);

struct HomeAppIdMigration {
    uint32_t version = 0;
    std::string old_id;
    std::string new_id;
};

HomeLayout ApplyHomeAppIdMigrations(
    const HomeLayout& saved,
    const std::vector<HomeAppIdMigration>& migrations);

struct HomeRootItemKey {
    HomeLayoutItemType type = HomeLayoutItemType::kApp;
    std::string id;

    static HomeRootItemKey App(std::string app_id);
    static HomeRootItemKey Folder(std::string folder_id);
    static HomeRootItemKey Widget(std::string widget_iid);
};

bool operator==(const HomeRootItemKey& lhs, const HomeRootItemKey& rhs);
bool operator!=(const HomeRootItemKey& lhs, const HomeRootItemKey& rhs);

enum class HomeWidgetAvailability : uint8_t {
    kAvailable,
    kUnavailable,
};

struct HomePageEntry {
    HomeLayoutItemType type = HomeLayoutItemType::kApp;
    uint8_t cell = 0;
    uint8_t width = 1;
    uint8_t height = 1;
    std::string id;
    std::string iid;
    std::string name;
    std::string param;
    std::vector<std::string> apps;
    HomeWidgetAvailability availability = HomeWidgetAvailability::kAvailable;

    static HomePageEntry App(std::string app_id, uint8_t cell);
    static HomePageEntry Folder(std::string folder_id,
                                std::string folder_name,
                                uint8_t cell,
                                std::vector<std::string> app_ids);
    static HomePageEntry Widget(
        std::string widget_id,
        std::string widget_iid,
        uint8_t cell,
        uint8_t width,
        uint8_t height,
        std::string param = {},
        HomeWidgetAvailability availability = HomeWidgetAvailability::kAvailable);

    HomeRootItemKey RootKey() const;
};

bool operator==(const HomePageEntry& lhs, const HomePageEntry& rhs);
bool operator!=(const HomePageEntry& lhs, const HomePageEntry& rhs);

struct HomeLayoutPage {
    std::vector<HomePageEntry> entries;

    uint16_t ComputeOccupiedMask(bool* valid_out = nullptr) const;
};

bool operator==(const HomeLayoutPage& lhs, const HomeLayoutPage& rhs);
bool operator!=(const HomeLayoutPage& lhs, const HomeLayoutPage& rhs);

struct HomeLayoutDocument {
    uint32_t version = kHomeLayoutSchemaVersionV2;
    uint32_t revision = 0;
    std::vector<HomeLayoutPage> pages;
    std::vector<std::string> overflow;
};

bool operator==(const HomeLayoutDocument& lhs, const HomeLayoutDocument& rhs);
bool operator!=(const HomeLayoutDocument& lhs, const HomeLayoutDocument& rhs);
bool SamePersistedHomeLayoutDocument(const HomeLayoutDocument& lhs,
                                     const HomeLayoutDocument& rhs);

HomeLayoutValidationStatus ValidateHomeLayoutDocument(
    const HomeLayoutDocument& doc,
    const PhoneWidgetRegistry* widget_registry = nullptr);

bool ComputeHomeLayoutEncodedBytes(const HomeLayoutDocument& doc,
                                   uint32_t revision,
                                   size_t& out_bytes);
bool FitsEncodedLimit(const HomeLayoutDocument& doc, uint32_t revision);
bool FitsSustainableBudget(const HomeLayoutDocument& doc);

std::optional<HomeLayoutDocument> HomeLayoutToDocument(const HomeLayout& layout);
HomeLayout DocumentToHomeLayout(const HomeLayoutDocument& doc);

HomeLayoutPage MakeDefaultHomeWidgetPage(const PhoneWidgetRegistry& widget_registry);
HomeLayoutDocument MakeDefaultHomeLayoutDocument(
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry);

HomeLayoutDocument ApplyHomeAppIdMigrationsToDocument(
    const HomeLayoutDocument& saved,
    const std::vector<HomeAppIdMigration>& migrations);

struct HomeDocumentReconcileResult {
    HomeLayoutDocument document;
    std::vector<std::string> ephemeral_overflow_apps;
    bool changed = false;
    bool prepended_default_widgets = false;
    bool reconciled_over_budget = false;
};

HomeDocumentReconcileResult ReconcileHomeLayoutFromV1(
    const HomeLayout& saved_v1,
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry,
    const std::vector<HomeAppIdMigration>& migrations = {});

HomeDocumentReconcileResult ReconcileHomeLayoutDocument(
    const HomeLayoutDocument& saved,
    const std::vector<std::string>& visible_app_ids,
    const PhoneWidgetRegistry& widget_registry,
    const std::vector<HomeAppIdMigration>& migrations = {});

struct HomeLayoutReconcileResult {
    HomeLayout layout;
    bool changed = false;
};

enum class HomeItemOrigin : uint8_t {
    kDocPageCell,
    kDocOverflow,
    kEphemeralOverflow,
    kVirtualAllApps,
};

struct HomeFoldedWidgetNotice {
    std::string widget_id;
    std::string widget_iid;
    uint8_t original_cell = 0;
    uint8_t width = 1;
    uint8_t height = 1;
    std::string param;
    HomeWidgetAvailability availability = HomeWidgetAvailability::kAvailable;
};

bool operator==(const HomeFoldedWidgetNotice& lhs, const HomeFoldedWidgetNotice& rhs);
bool operator!=(const HomeFoldedWidgetNotice& lhs, const HomeFoldedWidgetNotice& rhs);

struct HomeOverflowAppEntry {
    std::string app_id;
    HomeItemOrigin origin = HomeItemOrigin::kDocOverflow;
};

bool operator==(const HomeOverflowAppEntry& lhs, const HomeOverflowAppEntry& rhs);
bool operator!=(const HomeOverflowAppEntry& lhs, const HomeOverflowAppEntry& rhs);

struct HomeProjectedSlot {
    HomeItemOrigin origin = HomeItemOrigin::kDocPageCell;
    HomePageEntry entry;

    bool is_all_apps() const { return origin == HomeItemOrigin::kVirtualAllApps; }
};

bool operator==(const HomeProjectedSlot& lhs, const HomeProjectedSlot& rhs);
bool operator!=(const HomeProjectedSlot& lhs, const HomeProjectedSlot& rhs);

struct HomeProjectedPage {
    std::vector<HomeProjectedSlot> slots;
    uint16_t occupied_mask = 0;
};

bool operator==(const HomeProjectedPage& lhs, const HomeProjectedPage& rhs);
bool operator!=(const HomeProjectedPage& lhs, const HomeProjectedPage& rhs);

struct HomeBentoProjection {
    std::vector<HomeProjectedPage> pages;
    bool has_all_apps = false;
    std::vector<HomeOverflowAppEntry> all_apps_items;
    std::optional<HomeFoldedWidgetNotice> folded_widget_notice;
    std::optional<std::string> displaced_folder_id;
    size_t stage_a_backfilled_count = 0;
    size_t stage_b_backfilled_count = 0;

    size_t page_count() const { return pages.empty() ? size_t{1} : pages.size(); }
};

HomeBentoProjection ProjectHomeLayoutDocument(
    const HomeLayoutDocument& doc,
    const std::vector<std::string>& ephemeral_overflow_apps = {});

struct HomeLayoutProjection {
    std::vector<HomeLayoutItem> managed_items;
    std::vector<HomeLayoutItem> overflow_items;

    bool has_all_apps() const { return !overflow_items.empty(); }
    size_t root_slot_count() const {
        return managed_items.size() + (has_all_apps() ? size_t{1} : size_t{0});
    }
};

HomeLayoutProjection ProjectHomeLayout(const HomeLayout& layout);

size_t HomeLayoutPageCount(size_t root_slot_count);
size_t ClampHomeLayoutPage(size_t root_slot_count, size_t requested_page);

struct HomePageRenderWindow {
    size_t first_page = 0;
    size_t page_count = 0;

    bool Contains(size_t page) const {
        return page >= first_page && page - first_page < page_count;
    }
};

HomePageRenderWindow ResolveHomePageRenderWindow(
    size_t total_pages, size_t active_page);

struct HomePageAnchor {
    std::optional<HomeRootItemKey> first_visible_item;
    size_t fallback_page = 0;
};

struct HomePageRenderPlan {
    HomePageRenderWindow window;
    std::array<size_t, 3> populate_order = {};
    size_t populate_count = 0;
    size_t active_page = 0;
    HomePageAnchor anchor;
};

HomePageRenderPlan ResolveHomePageRenderPlan(
    size_t total_pages, size_t active_page);
HomePageRenderPlan ResolveHomePageRenderPlan(
    const HomeBentoProjection& projection, size_t active_page);

HomePageAnchor CaptureHomePageAnchor(
    const HomeLayoutProjection& projection, size_t page);
HomePageAnchor CaptureHomePageAnchor(
    const HomeBentoProjection& projection, size_t page);
size_t ResolveHomePage(
    const HomeLayoutProjection& projection, const HomePageAnchor& anchor);
size_t ResolveHomePage(
    const HomeBentoProjection& projection, const HomePageAnchor& anchor);

class HomePageSession {
public:
    void Capture(const HomeLayoutProjection& projection, size_t page);
    void Capture(const HomeBentoProjection& projection, size_t page);
    void Focus(const HomeLayoutProjection& projection, const HomeRootItemKey& item);
    void Focus(const HomeBentoProjection& projection, const HomeRootItemKey& item);
    size_t Restore(const HomeLayoutProjection& projection) const;
    size_t Restore(const HomeBentoProjection& projection) const;
    const HomePageAnchor& anchor() const { return anchor_; }

private:
    HomePageAnchor anchor_;
};

bool MaterializeBackfilledOverflow(HomeLayoutDocument& candidate,
                                   bool require_sustainable_budget = false);

std::optional<std::string> GenerateUniqueHomeWidgetIid(
    const HomeLayoutDocument& doc,
    const std::function<uint32_t()>& entropy,
    size_t max_attempts = kHomeFolderIdGenerationAttempts);

std::optional<std::string> GenerateUniqueHomeFolderId(
    const HomeLayoutDocument& doc,
    const std::function<uint32_t()>& entropy,
    size_t max_attempts = kHomeFolderIdGenerationAttempts);

enum class HomeBentoEditStatus {
    kApplied,
    kNoChange,
    kInvalidModel,
    kInvalidRequest,
    kItemNotFound,
    kForbiddenOrigin,
    kOutOfBounds,
    kCellOverlap,
    kTooLarge,
    kWidgetLimitExceeded,
};

struct HomeBentoEditResult {
    HomeBentoEditStatus status = HomeBentoEditStatus::kInvalidModel;
    std::optional<HomeLayoutDocument> candidate;
};

HomeBentoEditResult MoveHomeBentoItem(
    const HomeLayoutDocument& doc,
    const HomeRootItemKey& item,
    size_t target_page,
    uint8_t target_cell,
    const PhoneWidgetRegistry* widget_registry = nullptr,
    const std::vector<std::string>& ephemeral_overflow_apps = {});

HomeBentoEditResult ResizeHomeBentoWidget(
    const HomeLayoutDocument& doc,
    std::string_view widget_iid,
    uint8_t new_width,
    uint8_t new_height,
    const PhoneWidgetRegistry* widget_registry = nullptr,
    const std::vector<std::string>& ephemeral_overflow_apps = {});

HomeBentoEditResult PlaceHomeBentoWidget(
    const HomeLayoutDocument& doc,
    HomePageEntry widget_entry,
    size_t target_page,
    const PhoneWidgetRegistry* widget_registry = nullptr,
    const std::vector<std::string>& ephemeral_overflow_apps = {});

HomeBentoEditResult RemoveHomeBentoWidget(
    const HomeLayoutDocument& doc,
    std::string_view widget_iid,
    const PhoneWidgetRegistry* widget_registry = nullptr,
    const std::vector<std::string>& ephemeral_overflow_apps = {});

enum class HomeMoveDirection {
    kPrevious,
    kNext,
};

enum class HomeLayoutEditStatus {
    kApplied,
    kNoChange,
    kInvalidModel,
    kInvalidRequest,
    kItemNotFound,
    kFolderIdConflict,
    kFolderFull,
};

struct HomeLayoutEditResult {
    HomeLayoutEditStatus status = HomeLayoutEditStatus::kInvalidModel;
    std::optional<HomeLayout> candidate;
    size_t destination_index = 0;
};

HomeLayoutEditResult MoveHomeManagedRootItem(
    const HomeLayout& layout,
    const HomeRootItemKey& item,
    HomeMoveDirection direction);

std::optional<size_t> FindHomeRootItem(
    const HomeLayout& layout, const HomeRootItemKey& item);

std::optional<std::string> GenerateUniqueHomeFolderId(
    const HomeLayout& layout,
    const std::function<uint32_t()>& entropy,
    size_t max_attempts = kHomeFolderIdGenerationAttempts);

HomeLayoutEditResult CreateHomeFolder(
    const HomeLayout& layout,
    std::string folder_id,
    std::string folder_name,
    const std::vector<HomeRootItemKey>& root_apps);
HomeLayoutEditResult RenameHomeFolder(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string folder_name);
HomeLayoutEditResult MoveHomeRootAppIntoFolder(
    const HomeLayout& layout,
    const HomeRootItemKey& app,
    const HomeRootItemKey& folder);
HomeLayoutEditResult MoveHomeFolderApp(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id,
    HomeMoveDirection direction);
HomeLayoutEditResult MoveHomeFolderAppToRoot(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id);
HomeLayoutEditResult MoveHomeFolderAppIntoFolder(
    const HomeLayout& layout,
    const HomeRootItemKey& source_folder,
    std::string_view app_id,
    const HomeRootItemKey& destination_folder);
HomeLayoutEditResult DissolveHomeFolder(
    const HomeLayout& layout, const HomeRootItemKey& folder);

bool CanMoveHomeFolderApp(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id,
    HomeMoveDirection direction);

std::optional<size_t> FindHomeManagedRootItem(
    const HomeLayoutProjection& projection, const HomeRootItemKey& item);
bool CanMoveHomeManagedRootItem(
    const HomeLayoutProjection& projection,
    const HomeRootItemKey& item,
    HomeMoveDirection direction);

struct HomeLayoutEditorState {
    std::optional<size_t> position;
    size_t position_count = 0;
    bool can_previous = false;
    bool can_next = false;
    bool can_open_destination = false;
};

HomeLayoutEditorState ResolveHomeRootEditorState(
    const HomeLayout& layout, const HomeRootItemKey& item);
HomeLayoutEditorState ResolveHomeFolderAppEditorState(
    const HomeLayout& layout,
    const HomeRootItemKey& folder,
    std::string_view app_id);

HomeLayoutReconcileResult ReconcileHomeLayout(
    const HomeLayout& saved,
    const std::vector<std::string>& visible_app_ids,
    const std::vector<HomeAppIdMigration>& migrations = {});

class HomeLaunchGuard {
public:
    void BeginPress() { long_pressed_ = false; }
    void MarkLongPress() { long_pressed_ = true; }
    bool ShouldLaunchShortClick() const { return !long_pressed_; }

private:
    bool long_pressed_ = false;
};

}  // namespace rodakos
