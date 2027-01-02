#include "test_framework.h"

#include "apps/home/home_layout_codec.h"
#include "apps/home/home_layout_model.h"
#include "apps/home/home_layout_store.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_widget_registry.h"
#include "phone_os/phone_widget_types.h"
#include "settings.h"

#include <cJSON.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
thread_local unsigned g_cpp_allocs_until_failure = 0;
}  // namespace

void* operator new(std::size_t size) {
    if (g_cpp_allocs_until_failure != 0 && --g_cpp_allocs_until_failure == 0) {
        throw std::bad_alloc();
    }
    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
    if (g_cpp_allocs_until_failure != 0 && --g_cpp_allocs_until_failure == 0) {
        throw std::bad_alloc();
    }
    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc();
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

class ScopedCppAllocFailAt {
public:
    explicit ScopedCppAllocFailAt(unsigned nth) { g_cpp_allocs_until_failure = nth; }
    ~ScopedCppAllocFailAt() { g_cpp_allocs_until_failure = 0; }

    ScopedCppAllocFailAt(const ScopedCppAllocFailAt&) = delete;
    ScopedCppAllocFailAt& operator=(const ScopedCppAllocFailAt&) = delete;
};

template <typename RegistryArg, typename = void>
struct CanCallLoadDocument : std::false_type {};

template <typename RegistryArg>
struct CanCallLoadDocument<
    RegistryArg,
    std::void_t<decltype(std::declval<rodakos::HomeLayoutStore&>().LoadDocument(
        std::declval<const std::vector<std::string>&>(),
        std::declval<RegistryArg>()))>> : std::true_type {};

static_assert(CanCallLoadDocument<const rodakos::PhoneWidgetRegistry&>::value,
              "LoadDocument must accept const PhoneWidgetRegistry& lvalues");
static_assert(CanCallLoadDocument<rodakos::PhoneWidgetRegistry&>::value,
              "LoadDocument must accept PhoneWidgetRegistry& lvalues");
static_assert(!CanCallLoadDocument<rodakos::PhoneWidgetRegistry&&>::value,
              "LoadDocument must reject temporary PhoneWidgetRegistry&& rvalues");
static_assert(!CanCallLoadDocument<const rodakos::PhoneWidgetRegistry&&>::value,
              "LoadDocument must reject const PhoneWidgetRegistry&& rvalues");
static_assert(!CanCallLoadDocument<rodakos::PhoneWidgetRegistry>::value,
              "LoadDocument must reject prvalue PhoneWidgetRegistry temporaries");
static_assert(!CanCallLoadDocument<const rodakos::PhoneWidgetRegistry>::value,
              "LoadDocument must reject const prvalue PhoneWidgetRegistry temporaries");

using rodakos::HomeLayout;
using rodakos::HomeLayoutItem;

std::vector<std::string> AppIds(size_t count, const std::string& prefix = "app") {
    std::vector<std::string> result;
    result.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        result.push_back(prefix + std::to_string(index));
    }
    return result;
}

std::vector<std::string> RootAppIds(const HomeLayout& layout) {
    std::vector<std::string> result;
    for (const auto& item : layout.items) {
        if (item.type == rodakos::HomeLayoutItemType::kApp) {
            result.push_back(item.id);
        }
    }
    return result;
}

std::vector<std::string> AllAppIds(const HomeLayout& layout) {
    std::vector<std::string> result;
    for (const auto& item : layout.items) {
        if (item.type == rodakos::HomeLayoutItemType::kApp) {
            result.push_back(item.id);
        } else if (item.type == rodakos::HomeLayoutItemType::kFolder) {
            result.insert(result.end(), item.apps.begin(), item.apps.end());
        }
    }
    return result;
}

void CheckAppliedEdit(const HomeLayout& original,
                      const rodakos::HomeLayoutEditResult& result) {
    RODAK_CHECK_EQ(result.status, rodakos::HomeLayoutEditStatus::kApplied);
    RODAK_CHECK(result.candidate.has_value());
    RODAK_CHECK_EQ(result.candidate->revision, original.revision);
    RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(*result.candidate),
                   rodakos::HomeLayoutValidationStatus::kOk);
    auto before = AllAppIds(original);
    auto after = AllAppIds(*result.candidate);
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    RODAK_CHECK_EQ(after, before);
}

std::string EncodeOrFail(const HomeLayout& layout) {
    const auto encoded = rodakos::EncodeHomeLayout(layout);
    RODAK_CHECK_EQ(encoded.status, rodakos::HomeLayoutEncodeStatus::kOk);
    return encoded.json;
}

}  // namespace

RODAK_TEST("Home layout validates canonical IDs folders and UTF-8 boundaries") {
    HomeLayout layout;
    layout.items = {
        HomeLayoutItem::App("settings"),
        HomeLayoutItem::Folder("f_7a31c4e2", std::string(24, 'a'), {"files"}),
    };
    RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(layout),
                   rodakos::HomeLayoutValidationStatus::kOk);

    layout.items[1].name.push_back('b');
    RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(layout),
                   rodakos::HomeLayoutValidationStatus::kInvalidFolderName);
    layout.items[1].name = "tools";
    layout.items[1].id = "f_7A31c4e2";
    RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(layout),
                   rodakos::HomeLayoutValidationStatus::kInvalidFolderId);

    RODAK_CHECK(rodakos::IsValidHomeUtf8("plain"));
    RODAK_CHECK(rodakos::IsValidHomeUtf8("\xE5\xB7\xA5\xE5\x85\xB7"));
    RODAK_CHECK_FALSE(rodakos::IsValidHomeUtf8("\xE4\xB8"));
    RODAK_CHECK_FALSE(rodakos::IsValidHomeUtf8("\xC0\xAF"));
    RODAK_CHECK_FALSE(rodakos::IsValidHomeUtf8("\xED\xA0\x80"));
}

RODAK_TEST("Home layout codec round-trips a deterministic compact document") {
    HomeLayout layout;
    layout.revision = 4;
    layout.items = {
        HomeLayoutItem::App("settings"),
        HomeLayoutItem::Folder("f_7a31c4e2", "\xE5\xB7\xA5\xE5\x85\xB7",
                               {"files", "gyro", "system"}),
    };

    const auto encoded = rodakos::EncodeHomeLayout(layout);
    RODAK_CHECK_EQ(encoded.status, rodakos::HomeLayoutEncodeStatus::kOk);
    RODAK_CHECK(encoded.json.size() <= rodakos::kHomeLayoutMaxJsonBytes);

    const auto decoded = rodakos::DecodeHomeLayout(encoded.json);
    RODAK_CHECK_EQ(decoded.status, rodakos::HomeLayoutDecodeStatus::kOk);
    RODAK_CHECK_EQ(decoded.layout, layout);
    RODAK_CHECK_EQ(rodakos::EncodeHomeLayout(decoded.layout).json, encoded.json);
}

RODAK_TEST("Home layout codec rejects malformed documents but preserves repairable entries") {
    const std::vector<std::string> unsafe_to_decode = {
        "{",
        "[]",
        "{\"v\":1,\"v\":1,\"rev\":0,\"items\":[]}",
    };
    for (const auto& json : unsafe_to_decode) {
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayout(json).status,
                       rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
    }

    const std::vector<std::string> malformed = {
        "{\"v\":1,\"items\":[]}",
        "{\"v\":1,\"rev\":-1,\"items\":[]}",
        "{\"v\":1,\"rev\":1.5,\"items\":[]}",
        "{\"v\":1,\"rev\":0,\"items\":[],\"extra\":true}",
        "{\"v\":1,\"rev\":0,\"items\":[{\"type\":\"widget\",\"id\":\"x\"}]}",
        "{\"v\":1,\"rev\":0,\"items\":[{\"type\":\"app\",\"id\":\"a\",\"apps\":[\"b\"]}]}",
        "{\"v\":1,\"rev\":0,\"items\":[{\"type\":\"folder\",\"id\":\"bad\",\"name\":\"x\",\"apps\":[]}]}",
        "{\"v\":1,\"rev\":0,\"items\":[{\"type\":\"app\",\"id\":\"settings\\u0000evil\"}]}",
        "{\"v\":1,\"rev\":0,\"items\":[]} trailing",
    };
    for (const auto& json : malformed) {
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayout(json).status,
                       rodakos::HomeLayoutDecodeStatus::kMalformed);
    }

    const auto repairable = rodakos::DecodeHomeLayout(
        "{\"v\":1,\"rev\":2,\"items\":["
        "{\"type\":\"app\",\"id\":\"settings\"},"
        "{\"type\":\"app\",\"id\":\"settings\"},"
        "{\"type\":\"folder\",\"id\":\"f_00000001\",\"name\":\"Tools\","
        "\"apps\":[\"files\",\"files\"]}]}");
    RODAK_CHECK_EQ(repairable.status, rodakos::HomeLayoutDecodeStatus::kOk);
    RODAK_CHECK_EQ(repairable.layout.items.size(), size_t{3});

    const auto escaped_literal = rodakos::DecodeHomeLayout(
        "{\"v\":1,\"rev\":0,\"items\":[{\"type\":\"app\",\"id\":\"a\\\\u0000\"}]}");
    RODAK_CHECK_EQ(escaped_literal.status, rodakos::HomeLayoutDecodeStatus::kOk);
    RODAK_CHECK_EQ(escaped_literal.layout.items[0].id, std::string("a\\u0000"));
}

RODAK_TEST("Home layout codec rejects unknown versions and enforces the byte limit before parsing") {
    const auto future = rodakos::DecodeHomeLayout("{\"v\":3,\"future\":true}");
    RODAK_CHECK_EQ(future.status, rodakos::HomeLayoutDecodeStatus::kUnsupportedVersion);
    RODAK_CHECK_EQ(future.source_version, uint32_t{3});
    RODAK_CHECK_EQ(
        rodakos::DecodeHomeLayout("{\"v\":3,\"future\":\"\\u0000\"}").status,
        rodakos::HomeLayoutDecodeStatus::kUnsupportedVersion);

    std::string exact_limit = "{\"v\":1,\"rev\":0,\"items\":[]}";
    exact_limit.append(rodakos::kHomeLayoutMaxJsonBytes - exact_limit.size(), ' ');
    RODAK_CHECK_EQ(exact_limit.size(), rodakos::kHomeLayoutMaxJsonBytes);
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayout(exact_limit).status,
                   rodakos::HomeLayoutDecodeStatus::kOk);
    exact_limit.push_back(' ');
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayout(exact_limit).status,
                   rodakos::HomeLayoutDecodeStatus::kTooLarge);

    HomeLayout oversized;
    for (size_t index = 0; index < 100; ++index) {
        oversized.items.push_back(HomeLayoutItem::App(
            "application-with-a-long-canonical-id-" + std::to_string(index)));
    }
    RODAK_CHECK_EQ(rodakos::EncodeHomeLayout(oversized).status,
                   rodakos::HomeLayoutEncodeStatus::kTooLarge);
}

RODAK_TEST("Home reconciliation uses exact IDs and appends new Registry entries deterministically") {
    HomeLayout saved;
    saved.revision = 7;
    saved.items = {
        HomeLayoutItem::App("A"),
        HomeLayoutItem::App("old-id"),
        HomeLayoutItem::App("hidden"),
        HomeLayoutItem::App("A"),
    };

    const auto result = rodakos::ReconcileHomeLayout(saved, {"a", "new-id", "A"});
    RODAK_CHECK(result.changed);
    RODAK_CHECK_EQ(result.layout.revision, uint32_t{7});
    RODAK_CHECK_EQ(RootAppIds(result.layout),
                   (std::vector<std::string>{"A", "a", "new-id"}));
    RODAK_CHECK_EQ(rodakos::ReconcileHomeLayout(result.layout, {"a", "new-id", "A"}).layout,
                   result.layout);
}

RODAK_TEST("Home reconciliation resolves an idempotent explicit ID migration graph") {
    HomeLayout saved;
    saved.items = {
        HomeLayoutItem::App("old-camera"),
        HomeLayoutItem::Folder("f_00000001", "Tools", {"old-files", "camera"}),
        HomeLayoutItem::App("legacy-camera"),
    };
    const std::vector<rodakos::HomeAppIdMigration> migrations = {
        {3, "legacy-camera", "camera"},
        {2, "files-v1", "files"},
        {1, "old-files", "files-v1"},
        {1, "old-camera", "camera"},
    };

    const auto result = rodakos::ReconcileHomeLayout(
        saved, {"camera", "files", "settings"}, migrations);
    RODAK_CHECK_EQ(result.layout.items.size(), size_t{3});
    RODAK_CHECK_EQ(result.layout.items[0], HomeLayoutItem::App("camera"));
    RODAK_CHECK_EQ(result.layout.items[1].type, rodakos::HomeLayoutItemType::kFolder);
    RODAK_CHECK_EQ(result.layout.items[1].apps, (std::vector<std::string>{"files"}));
    RODAK_CHECK_EQ(result.layout.items[2], HomeLayoutItem::App("settings"));

    HomeLayout chain;
    chain.items = {HomeLayoutItem::App("a")};
    const std::vector<rodakos::HomeAppIdMigration> same_version_chain = {
        {1, "b", "c"},
        {1, "a", "b"},
    };
    const HomeLayout migrated =
        rodakos::ApplyHomeAppIdMigrations(chain, same_version_chain);
    RODAK_CHECK_EQ(migrated.items[0].id, std::string("c"));
    RODAK_CHECK_EQ(rodakos::ApplyHomeAppIdMigrations(migrated, same_version_chain), migrated);

    const std::vector<rodakos::HomeAppIdMigration> reverse_version_chain = {
        {1, "b", "c"},
        {2, "a", "b"},
    };
    const HomeLayout globally_migrated =
        rodakos::ApplyHomeAppIdMigrations(chain, reverse_version_chain);
    RODAK_CHECK_EQ(globally_migrated.items[0].id, std::string("c"));
    RODAK_CHECK_EQ(rodakos::ApplyHomeAppIdMigrations(
                       globally_migrated, reverse_version_chain),
                   globally_migrated);

    const std::vector<rodakos::HomeAppIdMigration> invalid_group = {
        {1, "a", "b"},
        {1, "b", "a"},
        {2, "x", "y"},
        {2, "x", "z"},
    };
    HomeLayout invalid_sources;
    invalid_sources.items = {HomeLayoutItem::App("a"), HomeLayoutItem::App("x")};
    RODAK_CHECK_EQ(rodakos::ApplyHomeAppIdMigrations(invalid_sources, invalid_group),
                   invalid_sources);

    const std::vector<rodakos::HomeAppIdMigration> ambiguous_ancestor = {
        {1, "a", "x"},
        {2, "x", "y"},
        {3, "x", "z"},
    };
    RODAK_CHECK_EQ(rodakos::ApplyHomeAppIdMigrations(chain, ambiguous_ancestor), chain);
}

RODAK_TEST("Home reconciliation repairs folders without dropping overflow members") {
    const auto members = AppIds(15, "tool");
    HomeLayout saved;
    saved.items.push_back(HomeLayoutItem::Folder(
        "f_00000001", "Tools", std::vector<std::string>(members.begin(), members.begin() + 13)));
    saved.items.push_back(HomeLayoutItem::Folder("f_00000002", "Empty", {}));
    saved.items.push_back(HomeLayoutItem::Folder(
        "f_00000001", "Duplicate", {members[13], members[14], members[0]}));

    const auto result = rodakos::ReconcileHomeLayout(saved, members);
    RODAK_CHECK(result.changed);
    RODAK_CHECK_EQ(result.layout.items.size(), size_t{4});
    RODAK_CHECK_EQ(result.layout.items[0].type, rodakos::HomeLayoutItemType::kFolder);
    RODAK_CHECK_EQ(result.layout.items[0].apps.size(), rodakos::kHomeFolderMaxApps);
    RODAK_CHECK_EQ(result.layout.items[1].id, members[12]);
    RODAK_CHECK_EQ(result.layout.items[2].id, members[13]);
    RODAK_CHECK_EQ(result.layout.items[3].id, members[14]);
    RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(result.layout),
                   rodakos::HomeLayoutValidationStatus::kOk);
}

RODAK_TEST("Home projection preserves 0 11 13 and 97 Registry entries within eight pages") {
    for (const size_t count : {size_t{0}, size_t{11}, size_t{13}, size_t{96}, size_t{97}}) {
        const HomeLayout layout = rodakos::MakeDefaultHomeLayout(AppIds(count));
        RODAK_CHECK_EQ(layout.items.size(), count);
        const size_t expected_pages = count == 0 ? 1 : std::min<size_t>(8, (count + 11) / 12);
        RODAK_CHECK_EQ(
            rodakos::HomeLayoutPageCount(
                rodakos::ProjectHomeLayout(layout).root_slot_count()),
            expected_pages);
        RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(layout),
                       rodakos::HomeLayoutValidationStatus::kOk);
    }

    const auto overflow = rodakos::ProjectHomeLayout(
        rodakos::MakeDefaultHomeLayout(AppIds(97)));
    RODAK_CHECK_EQ(overflow.managed_items.size(), size_t{95});
    RODAK_CHECK_EQ(overflow.overflow_items.size(), size_t{2});
    RODAK_CHECK_EQ(overflow.root_slot_count(), size_t{96});
}

RODAK_TEST("Home page render window retains only the active page and its neighbors") {
    const auto empty = rodakos::ResolveHomePageRenderWindow(0, 0);
    RODAK_CHECK_EQ(empty.page_count, size_t{0});
    RODAK_CHECK_FALSE(empty.Contains(0));

    for (size_t total_pages = 1; total_pages <= 8; ++total_pages) {
        for (size_t active_page = 0; active_page < total_pages; ++active_page) {
            const auto window = rodakos::ResolveHomePageRenderWindow(
                total_pages, active_page);
            const auto plan = rodakos::ResolveHomePageRenderPlan(
                total_pages, active_page);
            RODAK_CHECK(window.Contains(active_page));
            RODAK_CHECK(window.page_count <= size_t{3});
            RODAK_CHECK(window.page_count * rodakos::kHomeAppsPerPage <= size_t{36});
            RODAK_CHECK_EQ(plan.window.first_page, window.first_page);
            RODAK_CHECK_EQ(plan.window.page_count, window.page_count);
            RODAK_CHECK_EQ(plan.populate_count, window.page_count);
            RODAK_CHECK_EQ(plan.populate_order[0], active_page);
            size_t order_index = 1;
            if (active_page > 0) {
                RODAK_CHECK(window.Contains(active_page - 1));
                RODAK_CHECK_EQ(plan.populate_order[order_index++], active_page - 1);
            }
            if (active_page + 1 < total_pages) {
                RODAK_CHECK(window.Contains(active_page + 1));
                RODAK_CHECK_EQ(plan.populate_order[order_index++], active_page + 1);
            }
            RODAK_CHECK_EQ(order_index, plan.populate_count);
            for (size_t page = 0; page < total_pages; ++page) {
                if (page + 1 < active_page || page > active_page + 1) {
                    RODAK_CHECK_FALSE(window.Contains(page));
                }
            }
        }
    }

    const auto clamped = rodakos::ResolveHomePageRenderWindow(8, 99);
    RODAK_CHECK_EQ(clamped.first_page, size_t{6});
    RODAK_CHECK_EQ(clamped.page_count, size_t{2});
    RODAK_CHECK(clamped.Contains(7));
}

RODAK_TEST("Home root moves are typed atomic adjacent edits") {
    HomeLayout layout;
    layout.revision = 9;
    layout.items = {
        HomeLayoutItem::App("settings"),
        HomeLayoutItem::App("f_00000001"),
        HomeLayoutItem::Folder("f_00000001", "Tools", {"files", "gyro"}),
        HomeLayoutItem::App("camera"),
    };
    const HomeLayout original = layout;
    const rodakos::HomeRootItemKey folder_key{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};

    const auto moved = rodakos::MoveHomeManagedRootItem(
        layout, folder_key, rodakos::HomeMoveDirection::kPrevious);
    RODAK_CHECK_EQ(moved.status, rodakos::HomeLayoutEditStatus::kApplied);
    RODAK_CHECK(moved.candidate.has_value());
    RODAK_CHECK_EQ(moved.destination_index, size_t{1});
    RODAK_CHECK_EQ(moved.candidate->revision, layout.revision);
    RODAK_CHECK_EQ(moved.candidate->items[1].type,
                   rodakos::HomeLayoutItemType::kFolder);
    RODAK_CHECK_EQ(moved.candidate->items[1].apps,
                   (std::vector<std::string>{"files", "gyro"}));
    RODAK_CHECK_EQ(layout, original);
    RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(*moved.candidate),
                   rodakos::HomeLayoutValidationStatus::kOk);

    const rodakos::HomeRootItemKey first_key{
        rodakos::HomeLayoutItemType::kApp, "settings"};
    const auto first_noop = rodakos::MoveHomeManagedRootItem(
        layout, first_key, rodakos::HomeMoveDirection::kPrevious);
    RODAK_CHECK_EQ(first_noop.status, rodakos::HomeLayoutEditStatus::kNoChange);
    RODAK_CHECK_FALSE(first_noop.candidate.has_value());

    const rodakos::HomeRootItemKey last_key{
        rodakos::HomeLayoutItemType::kApp, "camera"};
    RODAK_CHECK_EQ(
        rodakos::MoveHomeManagedRootItem(
            layout, last_key, rodakos::HomeMoveDirection::kNext).status,
        rodakos::HomeLayoutEditStatus::kNoChange);
    RODAK_CHECK_EQ(
        rodakos::MoveHomeManagedRootItem(
            layout,
            {rodakos::HomeLayoutItemType::kApp, "missing"},
            rodakos::HomeMoveDirection::kNext).status,
        rodakos::HomeLayoutEditStatus::kItemNotFound);

    HomeLayout invalid = layout;
    invalid.items.push_back(HomeLayoutItem::App("settings"));
    RODAK_CHECK_EQ(
        rodakos::MoveHomeManagedRootItem(
            invalid, first_key, rodakos::HomeMoveDirection::kNext).status,
        rodakos::HomeLayoutEditStatus::kInvalidModel);

    HomeLayout cross_page = rodakos::MakeDefaultHomeLayout(AppIds(13));
    const auto crossed = rodakos::MoveHomeManagedRootItem(
        cross_page,
        {rodakos::HomeLayoutItemType::kApp, "app11"},
        rodakos::HomeMoveDirection::kNext);
    RODAK_CHECK_EQ(crossed.status, rodakos::HomeLayoutEditStatus::kApplied);
    RODAK_CHECK_EQ(crossed.destination_index, size_t{12});
    RODAK_CHECK_EQ(crossed.candidate->items[12].id, std::string("app11"));
}

RODAK_TEST("Home managed move availability excludes the synthetic All Apps boundary") {
    const HomeLayout full_layout = rodakos::MakeDefaultHomeLayout(AppIds(96));
    const auto full = rodakos::ProjectHomeLayout(full_layout);
    RODAK_CHECK(rodakos::CanMoveHomeManagedRootItem(
        full, {rodakos::HomeLayoutItemType::kApp, "app94"},
        rodakos::HomeMoveDirection::kNext));
    RODAK_CHECK_FALSE(rodakos::CanMoveHomeManagedRootItem(
        full, {rodakos::HomeLayoutItemType::kApp, "app95"},
        rodakos::HomeMoveDirection::kNext));
    RODAK_CHECK_EQ(
        rodakos::MoveHomeManagedRootItem(
            full_layout,
            {rodakos::HomeLayoutItemType::kApp, "app94"},
            rodakos::HomeMoveDirection::kNext).status,
        rodakos::HomeLayoutEditStatus::kApplied);

    const HomeLayout overflow_layout = rodakos::MakeDefaultHomeLayout(AppIds(97));
    const auto overflow = rodakos::ProjectHomeLayout(overflow_layout);
    RODAK_CHECK_EQ(overflow.managed_items.size(), size_t{95});
    RODAK_CHECK(rodakos::CanMoveHomeManagedRootItem(
        overflow, {rodakos::HomeLayoutItemType::kApp, "app93"},
        rodakos::HomeMoveDirection::kNext));
    RODAK_CHECK_FALSE(rodakos::CanMoveHomeManagedRootItem(
        overflow, {rodakos::HomeLayoutItemType::kApp, "app94"},
        rodakos::HomeMoveDirection::kNext));
    RODAK_CHECK_FALSE(rodakos::CanMoveHomeManagedRootItem(
        overflow, {rodakos::HomeLayoutItemType::kApp, "app95"},
        rodakos::HomeMoveDirection::kPrevious));
    const auto blocked = rodakos::MoveHomeManagedRootItem(
        overflow_layout,
        {rodakos::HomeLayoutItemType::kApp, "app94"},
        rodakos::HomeMoveDirection::kNext);
    RODAK_CHECK_EQ(blocked.status, rodakos::HomeLayoutEditStatus::kNoChange);
    RODAK_CHECK_FALSE(blocked.candidate.has_value());
}

RODAK_TEST("Home move APIs reject invalid directions") {
    const auto invalid_direction = static_cast<rodakos::HomeMoveDirection>(2);
    HomeLayout layout;
    layout.items = {
        HomeLayoutItem::App("root"),
        HomeLayoutItem::Folder("f_00000001", "Tools", {"inside0", "inside1"}),
    };
    const rodakos::HomeRootItemKey root{
        rodakos::HomeLayoutItemType::kApp, "root"};
    const rodakos::HomeRootItemKey folder{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};

    const auto root_result =
        rodakos::MoveHomeManagedRootItem(layout, root, invalid_direction);
    RODAK_CHECK_EQ(root_result.status,
                   rodakos::HomeLayoutEditStatus::kInvalidRequest);
    RODAK_CHECK_FALSE(root_result.candidate.has_value());
    RODAK_CHECK_FALSE(rodakos::CanMoveHomeManagedRootItem(
        rodakos::ProjectHomeLayout(layout), root, invalid_direction));

    const auto folder_result =
        rodakos::MoveHomeFolderApp(layout, folder, "inside0", invalid_direction);
    RODAK_CHECK_EQ(folder_result.status,
                   rodakos::HomeLayoutEditStatus::kInvalidRequest);
    RODAK_CHECK_FALSE(folder_result.candidate.has_value());
    RODAK_CHECK_FALSE(rodakos::CanMoveHomeFolderApp(
        layout, folder, "inside0", invalid_direction));
}

RODAK_TEST("Home adjacent moves preserve every root item across 0 to 100 entries") {
    for (size_t count = 0; count <= 100; ++count) {
        HomeLayout layout = rodakos::MakeDefaultHomeLayout(AppIds(count));
        layout.revision = 41;
        const HomeLayout original = layout;
        for (size_t index = 0; index < count; ++index) {
            const rodakos::HomeRootItemKey key{
                rodakos::HomeLayoutItemType::kApp, "app" + std::to_string(index)};
            for (const auto direction : {rodakos::HomeMoveDirection::kPrevious,
                                         rodakos::HomeMoveDirection::kNext}) {
                const bool can_move = rodakos::CanMoveHomeManagedRootItem(
                    rodakos::ProjectHomeLayout(layout), key, direction);
                const auto moved = rodakos::MoveHomeManagedRootItem(layout, key, direction);
                RODAK_CHECK_EQ(
                    moved.status,
                    can_move ? rodakos::HomeLayoutEditStatus::kApplied
                             : rodakos::HomeLayoutEditStatus::kNoChange);
                if (!can_move) {
                    RODAK_CHECK_FALSE(moved.candidate.has_value());
                    continue;
                }
                RODAK_CHECK(moved.candidate.has_value());
                RODAK_CHECK_EQ(moved.candidate->revision, layout.revision);
                RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(*moved.candidate),
                               rodakos::HomeLayoutValidationStatus::kOk);
                auto before_ids = RootAppIds(layout);
                auto after_ids = RootAppIds(*moved.candidate);
                std::sort(before_ids.begin(), before_ids.end());
                std::sort(after_ids.begin(), after_ids.end());
                RODAK_CHECK_EQ(after_ids, before_ids);
            }
        }
        RODAK_CHECK_EQ(layout, original);
    }
}

RODAK_TEST("Home folder IDs and creation preserve typed identity and root order") {
    HomeLayout with_collision;
    with_collision.items = {
        HomeLayoutItem::Folder("f_00000000", "Existing", {"inside"}),
        HomeLayoutItem::App("f_00000000"),
        HomeLayoutItem::App("other"),
    };
    std::vector<uint32_t> entropy_words = {0, 0x00abcdef};
    size_t entropy_index = 0;
    const auto generated = rodakos::GenerateUniqueHomeFolderId(
        with_collision, [&]() { return entropy_words.at(entropy_index++); });
    RODAK_CHECK(generated.has_value());
    RODAK_CHECK_EQ(*generated, std::string("f_00abcdef"));
    RODAK_CHECK_EQ(entropy_index, size_t{2});
    RODAK_CHECK_FALSE(rodakos::GenerateUniqueHomeFolderId(
        with_collision, []() { return uint32_t{0}; }, 2).has_value());

    size_t calls = 0;
    RODAK_CHECK_FALSE(rodakos::GenerateUniqueHomeFolderId(
        with_collision, std::function<uint32_t()>{}).has_value());
    RODAK_CHECK_FALSE(rodakos::GenerateUniqueHomeFolderId(
        with_collision, [&]() {
            ++calls;
            return uint32_t{1};
        }, 0).has_value());
    RODAK_CHECK_EQ(calls, size_t{0});
    RODAK_CHECK_EQ(
        rodakos::GenerateUniqueHomeFolderId(
            with_collision, []() { return UINT32_MAX; }).value(),
        std::string("f_ffffffff"));
    RODAK_CHECK_FALSE(rodakos::GenerateUniqueHomeFolderId(
        with_collision, [&]() {
            ++calls;
            return uint32_t{0};
        }, 3).has_value());
    RODAK_CHECK_EQ(calls, size_t{3});

    HomeLayout invalid = with_collision;
    invalid.items.push_back(HomeLayoutItem::App("other"));
    size_t invalid_entropy_calls = 0;
    RODAK_CHECK_FALSE(rodakos::GenerateUniqueHomeFolderId(
        invalid, [&]() {
            ++invalid_entropy_calls;
            return uint32_t{1};
        }).has_value());
    RODAK_CHECK_EQ(invalid_entropy_calls, size_t{0});

    HomeLayout layout;
    layout.revision = 9;
    layout.items = {
        HomeLayoutItem::App("a"),
        HomeLayoutItem::App("b"),
        HomeLayoutItem::App("c"),
        HomeLayoutItem::App("d"),
    };
    const HomeLayout original = layout;
    const auto created = rodakos::CreateHomeFolder(
        layout, "f_00000001", "Tools",
        {{rodakos::HomeLayoutItemType::kApp, "d"},
         {rodakos::HomeLayoutItemType::kApp, "b"}});
    CheckAppliedEdit(layout, created);
    RODAK_CHECK_EQ(layout, original);
    RODAK_CHECK_EQ(created.destination_index, size_t{1});
    RODAK_CHECK_EQ(created.candidate->items.size(), size_t{3});
    RODAK_CHECK_EQ(created.candidate->items[0], HomeLayoutItem::App("a"));
    RODAK_CHECK_EQ(created.candidate->items[1],
                   HomeLayoutItem::Folder("f_00000001", "Tools", {"b", "d"}));
    RODAK_CHECK_EQ(created.candidate->items[2], HomeLayoutItem::App("c"));

    const auto singleton = rodakos::CreateHomeFolder(
        with_collision, "f_00000001", "Folder",
        {{rodakos::HomeLayoutItemType::kApp, "f_00000000"}});
    CheckAppliedEdit(with_collision, singleton);
    RODAK_CHECK_EQ(singleton.candidate->items[1].type,
                   rodakos::HomeLayoutItemType::kFolder);
    RODAK_CHECK_EQ(singleton.candidate->items[1].apps,
                   (std::vector<std::string>{"f_00000000"}));

    const std::vector<rodakos::HomeRootItemKey> none;
    RODAK_CHECK_EQ(
        rodakos::CreateHomeFolder(layout, "f_00000002", "Empty", none).status,
        rodakos::HomeLayoutEditStatus::kInvalidRequest);
    std::vector<rodakos::HomeRootItemKey> too_many;
    for (size_t index = 0; index < 13; ++index) {
        too_many.push_back({rodakos::HomeLayoutItemType::kApp,
                            "app" + std::to_string(index)});
    }
    RODAK_CHECK_EQ(
        rodakos::CreateHomeFolder(layout, "f_00000002", "Too many", too_many).status,
        rodakos::HomeLayoutEditStatus::kInvalidRequest);
    RODAK_CHECK_EQ(
        rodakos::CreateHomeFolder(
            layout, "bad", "Bad",
            {{rodakos::HomeLayoutItemType::kApp, "a"}}).status,
        rodakos::HomeLayoutEditStatus::kInvalidRequest);
    RODAK_CHECK_EQ(
        rodakos::CreateHomeFolder(
            layout, "f_00000002", std::string("\xE5\xB7", 2),
            {{rodakos::HomeLayoutItemType::kApp, "a"}}).status,
        rodakos::HomeLayoutEditStatus::kInvalidRequest);
    const auto duplicate_selection = rodakos::CreateHomeFolder(
        layout, "f_00000002", "Duplicate",
        {{rodakos::HomeLayoutItemType::kApp, "a"},
         {rodakos::HomeLayoutItemType::kApp, "a"}});
    RODAK_CHECK_EQ(duplicate_selection.status,
                   rodakos::HomeLayoutEditStatus::kInvalidRequest);
    RODAK_CHECK_FALSE(duplicate_selection.candidate.has_value());
    RODAK_CHECK_EQ(
        rodakos::CreateHomeFolder(
            with_collision, "f_00000000", "Conflict",
            {{rodakos::HomeLayoutItemType::kApp, "other"}}).status,
        rodakos::HomeLayoutEditStatus::kFolderIdConflict);
}

RODAK_TEST("Home folder rename enforces UTF-8 byte boundaries without changing revision") {
    HomeLayout layout;
    layout.revision = 17;
    layout.items = {
        HomeLayoutItem::Folder("f_00000001", "Tools", {"a", "b"}),
        HomeLayoutItem::App("c"),
    };
    const rodakos::HomeRootItemKey folder{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};
    const std::string name_24 =
        "\xE5\xB7\xA5\xE5\x85\xB7\xE5\xB7\xA5\xE5\x85\xB7"
        "\xE5\xB7\xA5\xE5\x85\xB7\xE5\xB7\xA5\xE5\x85\xB7";
    RODAK_CHECK_EQ(name_24.size(), size_t{24});
    const auto renamed = rodakos::RenameHomeFolder(layout, folder, name_24);
    CheckAppliedEdit(layout, renamed);
    RODAK_CHECK_EQ(renamed.candidate->items[0].name, name_24);

    const auto same = rodakos::RenameHomeFolder(*renamed.candidate, folder, name_24);
    RODAK_CHECK_EQ(same.status, rodakos::HomeLayoutEditStatus::kNoChange);
    RODAK_CHECK_FALSE(same.candidate.has_value());
    RODAK_CHECK_EQ(
        rodakos::RenameHomeFolder(layout, folder, name_24 + "x").status,
        rodakos::HomeLayoutEditStatus::kInvalidRequest);
    RODAK_CHECK_EQ(
        rodakos::RenameHomeFolder(layout, folder, std::string("\xE4\xB8", 2)).status,
        rodakos::HomeLayoutEditStatus::kInvalidRequest);

    const auto empty = rodakos::RenameHomeFolder(layout, folder, "");
    CheckAppliedEdit(layout, empty);
    RODAK_CHECK(empty.candidate->items[0].name.empty());
    RODAK_CHECK(rodakos::IsValidHomeFolderName(""));
}

RODAK_TEST("Home folder member moves are atomic ordered and capacity bounded") {
    HomeLayout layout;
    layout.revision = 23;
    layout.items = {
        HomeLayoutItem::App("f_00000001"),
        HomeLayoutItem::Folder("f_00000001", "Source", {"a", "b", "c"}),
        HomeLayoutItem::App("root"),
        HomeLayoutItem::Folder("f_00000002", "Target", {"d"}),
    };
    const rodakos::HomeRootItemKey source_folder{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};
    const rodakos::HomeRootItemKey target_folder{
        rodakos::HomeLayoutItemType::kFolder, "f_00000002"};

    const auto typed_move_in = rodakos::MoveHomeRootAppIntoFolder(
        layout,
        {rodakos::HomeLayoutItemType::kApp, "f_00000001"},
        source_folder);
    CheckAppliedEdit(layout, typed_move_in);
    RODAK_CHECK_EQ(typed_move_in.destination_index, size_t{0});
    RODAK_CHECK_EQ(typed_move_in.candidate->items[0].apps,
                   (std::vector<std::string>{"a", "b", "c", "f_00000001"}));

    RODAK_CHECK(rodakos::CanMoveHomeFolderApp(
        layout, source_folder, "b", rodakos::HomeMoveDirection::kPrevious));
    const auto reordered = rodakos::MoveHomeFolderApp(
        layout, source_folder, "b", rodakos::HomeMoveDirection::kPrevious);
    CheckAppliedEdit(layout, reordered);
    RODAK_CHECK_EQ(reordered.candidate->items[1].apps,
                   (std::vector<std::string>{"b", "a", "c"}));
    const auto boundary = rodakos::MoveHomeFolderApp(
        layout, source_folder, "a", rodakos::HomeMoveDirection::kPrevious);
    RODAK_CHECK_EQ(boundary.status, rodakos::HomeLayoutEditStatus::kNoChange);
    RODAK_CHECK_FALSE(boundary.candidate.has_value());

    const auto moved_between = rodakos::MoveHomeFolderAppIntoFolder(
        layout, source_folder, "b", target_folder);
    CheckAppliedEdit(layout, moved_between);
    RODAK_CHECK_EQ(moved_between.candidate->items[1].apps,
                   (std::vector<std::string>{"a", "c"}));
    RODAK_CHECK_EQ(moved_between.candidate->items[3].apps,
                   (std::vector<std::string>{"d", "b"}));

    const auto moved_out = rodakos::MoveHomeFolderAppToRoot(layout, source_folder, "b");
    CheckAppliedEdit(layout, moved_out);
    RODAK_CHECK_EQ(moved_out.destination_index, size_t{2});
    RODAK_CHECK_EQ(moved_out.candidate->items[1].apps,
                   (std::vector<std::string>{"a", "c"}));
    RODAK_CHECK_EQ(moved_out.candidate->items[2], HomeLayoutItem::App("b"));

    HomeLayout singleton;
    singleton.items = {
        HomeLayoutItem::App("before"),
        HomeLayoutItem::Folder("f_00000003", "One", {"only"}),
        HomeLayoutItem::App("after"),
    };
    const auto singleton_out = rodakos::MoveHomeFolderAppToRoot(
        singleton,
        {rodakos::HomeLayoutItemType::kFolder, "f_00000003"}, "only");
    CheckAppliedEdit(singleton, singleton_out);
    RODAK_CHECK_EQ(singleton_out.candidate->items,
                   (std::vector<HomeLayoutItem>{HomeLayoutItem::App("before"),
                                                HomeLayoutItem::App("only"),
                                                HomeLayoutItem::App("after")}));

    HomeLayout full = layout;
    full.items[3].apps = AppIds(12, "full");
    const auto full_result = rodakos::MoveHomeRootAppIntoFolder(
        full, {rodakos::HomeLayoutItemType::kApp, "root"}, target_folder);
    RODAK_CHECK_EQ(full_result.status, rodakos::HomeLayoutEditStatus::kFolderFull);
    RODAK_CHECK_FALSE(full_result.candidate.has_value());
}

RODAK_TEST("Home singleton folder moves repair destination indices atomically") {
    const rodakos::HomeRootItemKey source{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};
    const rodakos::HomeRootItemKey destination{
        rodakos::HomeLayoutItemType::kFolder, "f_00000002"};

    HomeLayout source_before;
    source_before.items = {
        HomeLayoutItem::Folder("f_00000001", "Source", {"only"}),
        HomeLayoutItem::App("middle"),
        HomeLayoutItem::Folder("f_00000002", "Target", {"target"}),
    };
    const HomeLayout source_before_original = source_before;
    const auto moved_forward = rodakos::MoveHomeFolderAppIntoFolder(
        source_before, source, "only", destination);
    CheckAppliedEdit(source_before, moved_forward);
    RODAK_CHECK_EQ(source_before, source_before_original);
    RODAK_CHECK_EQ(moved_forward.destination_index, size_t{1});
    RODAK_CHECK_EQ(
        moved_forward.candidate->items,
        (std::vector<HomeLayoutItem>{
            HomeLayoutItem::App("middle"),
            HomeLayoutItem::Folder("f_00000002", "Target", {"target", "only"})}));

    HomeLayout source_after;
    source_after.items = {
        HomeLayoutItem::Folder("f_00000002", "Target", {"target"}),
        HomeLayoutItem::App("middle"),
        HomeLayoutItem::Folder("f_00000001", "Source", {"only"}),
    };
    const auto moved_backward = rodakos::MoveHomeFolderAppIntoFolder(
        source_after, source, "only", destination);
    CheckAppliedEdit(source_after, moved_backward);
    RODAK_CHECK_EQ(moved_backward.destination_index, size_t{0});
    RODAK_CHECK_EQ(
        moved_backward.candidate->items,
        (std::vector<HomeLayoutItem>{
            HomeLayoutItem::Folder("f_00000002", "Target", {"target", "only"}),
            HomeLayoutItem::App("middle")}));

    HomeLayout full = source_before;
    full.items[2].apps = AppIds(12, "full");
    const HomeLayout full_original = full;
    const auto rejected = rodakos::MoveHomeFolderAppIntoFolder(
        full, source, "only", destination);
    RODAK_CHECK_EQ(rejected.status, rodakos::HomeLayoutEditStatus::kFolderFull);
    RODAK_CHECK_FALSE(rejected.candidate.has_value());
    RODAK_CHECK_EQ(full, full_original);
}

RODAK_TEST("Home folder dissolve crosses the All Apps projection without losing order") {
    HomeLayout layout;
    layout.revision = 31;
    layout.items.push_back(
        HomeLayoutItem::Folder("f_00000001", "Pair", {"inside0", "inside1"}));
    for (const auto& app_id : AppIds(95)) {
        layout.items.push_back(HomeLayoutItem::App(app_id));
    }
    RODAK_CHECK_EQ(layout.items.size(), size_t{96});
    RODAK_CHECK_FALSE(rodakos::ProjectHomeLayout(layout).has_all_apps());

    const auto dissolved = rodakos::DissolveHomeFolder(
        layout, {rodakos::HomeLayoutItemType::kFolder, "f_00000001"});
    CheckAppliedEdit(layout, dissolved);
    RODAK_CHECK_EQ(dissolved.candidate->items.size(), size_t{97});
    RODAK_CHECK_EQ(dissolved.candidate->items[0], HomeLayoutItem::App("inside0"));
    RODAK_CHECK_EQ(dissolved.candidate->items[1], HomeLayoutItem::App("inside1"));
    const auto overflow = rodakos::ProjectHomeLayout(*dissolved.candidate);
    RODAK_CHECK(overflow.has_all_apps());
    RODAK_CHECK_EQ(overflow.managed_items.size(), size_t{95});
    RODAK_CHECK_EQ(overflow.overflow_items,
                   (std::vector<HomeLayoutItem>{HomeLayoutItem::App("app93"),
                                                HomeLayoutItem::App("app94")}));

    const auto regrouped = rodakos::CreateHomeFolder(
        *dissolved.candidate, "f_00000002", "Tail",
        {{rodakos::HomeLayoutItemType::kApp, "app94"},
         {rodakos::HomeLayoutItemType::kApp, "app93"}});
    CheckAppliedEdit(*dissolved.candidate, regrouped);
    RODAK_CHECK_EQ(regrouped.candidate->items.size(), size_t{96});
    RODAK_CHECK_FALSE(rodakos::ProjectHomeLayout(*regrouped.candidate).has_all_apps());
    RODAK_CHECK_EQ(regrouped.candidate->items.back().apps,
                   (std::vector<std::string>{"app93", "app94"}));

    HomeLayout singleton;
    singleton.items = {HomeLayoutItem::Folder("f_00000003", "One", {"only"})};
    const auto one = rodakos::DissolveHomeFolder(
        singleton, {rodakos::HomeLayoutItemType::kFolder, "f_00000003"});
    CheckAppliedEdit(singleton, one);
    RODAK_CHECK_EQ(one.candidate->items,
                   (std::vector<HomeLayoutItem>{HomeLayoutItem::App("only")}));

    HomeLayout tail_folder;
    for (const auto& app_id : AppIds(95)) {
        tail_folder.items.push_back(HomeLayoutItem::App(app_id));
    }
    tail_folder.items.push_back(
        HomeLayoutItem::Folder("f_00000004", "Tail", {"tail0", "tail1"}));
    const rodakos::HomeRootItemKey tail_key{
        rodakos::HomeLayoutItemType::kFolder, "f_00000004"};
    const auto tail_dissolved = rodakos::DissolveHomeFolder(tail_folder, tail_key);
    CheckAppliedEdit(tail_folder, tail_dissolved);
    const auto tail_projection = rodakos::ProjectHomeLayout(*tail_dissolved.candidate);
    RODAK_CHECK_EQ(tail_projection.overflow_items,
                   (std::vector<HomeLayoutItem>{HomeLayoutItem::App("tail0"),
                                                HomeLayoutItem::App("tail1")}));
    const auto tail_editor = rodakos::ResolveHomeRootEditorState(
        *tail_dissolved.candidate,
        {rodakos::HomeLayoutItemType::kApp, "tail0"});
    RODAK_CHECK_EQ(tail_editor.position, std::optional<size_t>{95});
    RODAK_CHECK_EQ(tail_editor.position_count, size_t{97});
    RODAK_CHECK_FALSE(tail_editor.can_previous);
    RODAK_CHECK_FALSE(tail_editor.can_next);
    RODAK_CHECK_FALSE(tail_editor.can_open_destination);
    rodakos::HomePageSession tail_session;
    tail_session.Focus(
        tail_projection,
        {rodakos::HomeLayoutItemType::kApp, "tail0"});
    RODAK_CHECK_EQ(tail_session.Restore(tail_projection), size_t{7});

    const auto tail_moved_out = rodakos::MoveHomeFolderAppToRoot(
        tail_folder, tail_key, "tail1");
    CheckAppliedEdit(tail_folder, tail_moved_out);
    const auto move_out_projection = rodakos::ProjectHomeLayout(*tail_moved_out.candidate);
    RODAK_CHECK_EQ(move_out_projection.overflow_items,
                   (std::vector<HomeLayoutItem>{
                       HomeLayoutItem::Folder("f_00000004", "Tail", {"tail0"}),
                       HomeLayoutItem::App("tail1")}));
    const auto move_out_editor = rodakos::ResolveHomeRootEditorState(
        *tail_moved_out.candidate,
        {rodakos::HomeLayoutItemType::kApp, "tail1"});
    RODAK_CHECK_EQ(move_out_editor.position, std::optional<size_t>{96});
    RODAK_CHECK_EQ(move_out_editor.position_count, size_t{97});
    RODAK_CHECK_FALSE(move_out_editor.can_previous);
    RODAK_CHECK_FALSE(move_out_editor.can_next);
    RODAK_CHECK_FALSE(move_out_editor.can_open_destination);
}

RODAK_TEST("Home page anchors survive recreation movement overflow and shrink") {
    HomeLayout layout = rodakos::MakeDefaultHomeLayout(AppIds(13));
    auto projection = rodakos::ProjectHomeLayout(layout);
    rodakos::HomePageSession session;
    session.Capture(projection, 1);
    RODAK_CHECK_EQ(session.Restore(projection), size_t{1});
    rodakos::HomePageSession focused_session;
    const rodakos::HomeRootItemKey focused_key{
        rodakos::HomeLayoutItemType::kApp, "app12"};
    focused_session.Focus(projection, focused_key);
    RODAK_CHECK_EQ(focused_session.Restore(projection), size_t{1});

    const auto moved = rodakos::MoveHomeManagedRootItem(
        layout,
        {rodakos::HomeLayoutItemType::kApp, "app12"},
        rodakos::HomeMoveDirection::kPrevious);
    RODAK_CHECK(moved.candidate.has_value());
    projection = rodakos::ProjectHomeLayout(*moved.candidate);
    RODAK_CHECK_EQ(session.Restore(projection), size_t{0});
    focused_session.Focus(projection, focused_key);
    RODAK_CHECK_EQ(focused_session.Restore(projection), size_t{0});

    const auto overflow = rodakos::ProjectHomeLayout(
        rodakos::MakeDefaultHomeLayout(AppIds(97)));
    rodakos::HomePageAnchor overflow_anchor;
    overflow_anchor.first_visible_item = rodakos::HomeRootItemKey{
        rodakos::HomeLayoutItemType::kApp, "app95"};
    overflow_anchor.fallback_page = 0;
    RODAK_CHECK_EQ(rodakos::ResolveHomePage(overflow, overflow_anchor), size_t{7});

    const auto one_page = rodakos::ProjectHomeLayout(
        rodakos::MakeDefaultHomeLayout(AppIds(11)));
    RODAK_CHECK_EQ(session.Restore(one_page), size_t{0});
    RODAK_CHECK_EQ(rodakos::HomePageSession().Restore(overflow), size_t{0});
    RODAK_CHECK_EQ(rodakos::HomeLayoutPageCount(0), size_t{1});
    RODAK_CHECK_EQ(rodakos::ClampHomeLayoutPage(13, 99), size_t{1});
}

RODAK_TEST("Home OTA reconciliation is RAM-only and keeps saved order where possible") {
    rodakos_test::ResetSettingsState();
    HomeLayout saved;
    saved.revision = 9;
    saved.items = {
        HomeLayoutItem::App("c"),
        HomeLayoutItem::App("a"),
        HomeLayoutItem::App("b"),
    };
    rodakos_test::SetCommittedSetting("home", "layout", EncodeOrFail(saved));

    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load({"b", "c", "d"});
    RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK(loaded.reconciled);
    RODAK_CHECK_EQ(RootAppIds(loaded.layout),
                   (std::vector<std::string>{"c", "b", "d"}));
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), EncodeOrFail(saved));
}

RODAK_TEST("Home store saves explicitly and a new session restores the committed revision") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore first_store;
    const auto initial = first_store.Load({"settings", "files", "gyro"});
    RODAK_CHECK_EQ(initial.status, rodakos::HomeLayoutLoadStatus::kMissing);
    RODAK_CHECK(initial.write_allowed);

    HomeLayout edited;
    edited.items = {
        HomeLayoutItem::Folder("f_00000001", "Tools", {"files", "gyro"}),
        HomeLayoutItem::App("settings"),
    };
    const auto saved = first_store.Save(edited);
    RODAK_CHECK_EQ(saved.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(saved.layout.has_value());
    RODAK_CHECK_EQ(saved.layout->revision, uint32_t{1});
    RODAK_CHECK_EQ(edited.revision, uint32_t{0});
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 1);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 1);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().destructor_commit_calls, 0);

    rodakos::HomeLayoutStore second_store;
    const auto restored = second_store.Load({"settings", "files", "gyro"});
    RODAK_CHECK_EQ(restored.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK_EQ(restored.layout, *saved.layout);
}

RODAK_TEST("Home discrete moves save once and persist across sessions") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load(AppIds(13));
    const rodakos::HomeRootItemKey key{
        rodakos::HomeLayoutItemType::kApp, "app11"};

    const auto moved = rodakos::MoveHomeManagedRootItem(
        loaded.layout, key, rodakos::HomeMoveDirection::kNext);
    RODAK_CHECK_EQ(moved.status, rodakos::HomeLayoutEditStatus::kApplied);
    RODAK_CHECK(moved.candidate.has_value());
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);

    const auto saved = store.Save(*moved.candidate);
    RODAK_CHECK_EQ(saved.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(saved.layout.has_value());
    RODAK_CHECK_EQ(saved.layout->revision, uint32_t{1});
    RODAK_CHECK_EQ(saved.layout->items[12].id, std::string("app11"));
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 1);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 1);

    rodakos::HomeLayoutStore restored_store;
    const auto restored = restored_store.Load(AppIds(13));
    RODAK_CHECK_EQ(restored.layout, *saved.layout);

    const auto no_change = rodakos::MoveHomeManagedRootItem(
        restored.layout,
        {rodakos::HomeLayoutItemType::kApp, "app0"},
        rodakos::HomeMoveDirection::kPrevious);
    RODAK_CHECK_EQ(no_change.status, rodakos::HomeLayoutEditStatus::kNoChange);
    RODAK_CHECK_FALSE(no_change.candidate.has_value());
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 1);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 1);
}

RODAK_TEST("Home multi-step folder draft commits once and restores exactly") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load({"a", "b", "c", "d"});
    RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kMissing);

    const auto created = rodakos::CreateHomeFolder(
        loaded.layout, "f_00000001", "Folder",
        {{rodakos::HomeLayoutItemType::kApp, "a"}});
    const rodakos::HomeRootItemKey folder{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};
    const auto renamed = rodakos::RenameHomeFolder(*created.candidate, folder, "Tools");
    const auto added = rodakos::MoveHomeRootAppIntoFolder(
        *renamed.candidate,
        {rodakos::HomeLayoutItemType::kApp, "b"}, folder);
    const auto reordered = rodakos::MoveHomeFolderApp(
        *added.candidate, folder, "b", rodakos::HomeMoveDirection::kPrevious);
    CheckAppliedEdit(*added.candidate, reordered);

    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);
    const auto saved = store.Save(*reordered.candidate);
    RODAK_CHECK_EQ(saved.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(saved.layout.has_value());
    RODAK_CHECK_EQ(saved.layout->revision, uint32_t{1});
    RODAK_CHECK_EQ(saved.layout->items[0],
                   HomeLayoutItem::Folder("f_00000001", "Tools", {"b", "a"}));
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 1);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 1);

    rodakos::HomeLayoutStore restored_store;
    const auto restored = restored_store.Load({"a", "b", "c", "d"});
    RODAK_CHECK_EQ(restored.layout, *saved.layout);
}

RODAK_TEST("Home compare failures are distinct and edit lock policy is host tested") {
    using Status = rodakos::HomeLayoutSaveStatus;
    for (const auto status : {Status::kNotLoaded, Status::kReadOnly,
                              Status::kResetNotAllowed, Status::kConflict,
                              Status::kCompareError, Status::kStaleRevision,
                              Status::kRevisionOverflow, Status::kWriteError,
                              Status::kWriteUncertain, Status::kCommitError}) {
        RODAK_CHECK(rodakos::HomeLayoutSaveLocksEditing(status));
    }
    for (const auto status : {Status::kSaved, Status::kInvalidModel,
                              Status::kTooLarge, Status::kEncodeError}) {
        RODAK_CHECK_FALSE(rodakos::HomeLayoutSaveLocksEditing(status));
    }

    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load({"a", "b"});
    rodakos_test::SettingsState().read_override = SettingsStringReadStatus::kError;
    const auto failed = store.Save(loaded.layout);
    RODAK_CHECK_EQ(failed.status, Status::kCompareError);
    RODAK_CHECK_FALSE(failed.layout.has_value());
    RODAK_CHECK_FALSE(store.write_allowed());
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);
}

RODAK_TEST("Home concurrent edit sessions reject the second writer") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore first_store;
    rodakos::HomeLayoutStore second_store;
    const auto first = first_store.Load({"a", "b", "c"});
    const auto second = second_store.Load({"a", "b", "c"});

    const auto first_move = rodakos::MoveHomeManagedRootItem(
        first.layout,
        {rodakos::HomeLayoutItemType::kApp, "a"},
        rodakos::HomeMoveDirection::kNext);
    const auto second_move = rodakos::MoveHomeManagedRootItem(
        second.layout,
        {rodakos::HomeLayoutItemType::kApp, "c"},
        rodakos::HomeMoveDirection::kPrevious);
    rodakos_test::SettingsState().read_delay_ms = 50;

    std::mutex start_mutex;
    std::condition_variable start_condition;
    int ready = 0;
    bool start = false;
    rodakos::HomeLayoutSaveResult first_result;
    rodakos::HomeLayoutSaveResult second_result;
    auto run_save = [&](rodakos::HomeLayoutStore& store,
                        const HomeLayout& candidate,
                        rodakos::HomeLayoutSaveResult& result) {
        {
            std::unique_lock<std::mutex> lock(start_mutex);
            ++ready;
            start_condition.notify_all();
            start_condition.wait(lock, [&]() { return start; });
        }
        result = store.Save(candidate);
    };

    std::thread first_thread(
        run_save, std::ref(first_store), std::cref(*first_move.candidate),
        std::ref(first_result));
    std::thread second_thread(
        run_save, std::ref(second_store), std::cref(*second_move.candidate),
        std::ref(second_result));
    {
        std::unique_lock<std::mutex> lock(start_mutex);
        start_condition.wait(lock, [&]() { return ready == 2; });
        start = true;
    }
    start_condition.notify_all();
    first_thread.join();
    second_thread.join();
    rodakos_test::SettingsState().read_delay_ms = 0;

    const bool first_saved = first_result.status == rodakos::HomeLayoutSaveStatus::kSaved;
    const bool second_saved = second_result.status == rodakos::HomeLayoutSaveStatus::kSaved;
    RODAK_CHECK(first_saved != second_saved);
    const auto& saved = first_saved ? first_result : second_result;
    const auto& conflict = first_saved ? second_result : first_result;
    RODAK_CHECK(saved.layout.has_value());
    RODAK_CHECK_EQ(conflict.status, rodakos::HomeLayoutSaveStatus::kConflict);
    RODAK_CHECK_FALSE(conflict.layout.has_value());
    RODAK_CHECK_FALSE((first_saved ? second_store : first_store).write_allowed());
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 1);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 1);

    rodakos::HomeLayoutStore verifier;
    const auto persisted = verifier.Load({"a", "b", "c"});
    RODAK_CHECK_EQ(persisted.layout, *saved.layout);
}

RODAK_TEST("Home store commit failure freezes writes without claiming Flash rollback") {
    rodakos_test::ResetSettingsState();
    HomeLayout original = rodakos::MakeDefaultHomeLayout({"a", "b"});
    rodakos_test::SetCommittedSetting("home", "layout", EncodeOrFail(original));
    const std::string original_json = rodakos_test::GetCommittedSetting("home", "layout");

    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load({"a", "b"});
    HomeLayout edited = loaded.layout;
    std::swap(edited.items[0], edited.items[1]);
    rodakos_test::SettingsState().commit_result = false;

    const auto failed = store.Save(edited);
    RODAK_CHECK_EQ(failed.status, rodakos::HomeLayoutSaveStatus::kCommitError);
    RODAK_CHECK_FALSE(failed.layout.has_value());
    RODAK_CHECK_NE(rodakos_test::GetCommittedSetting("home", "layout"), original_json);
    const auto persisted =
        rodakos::DecodeHomeLayout(rodakos_test::GetCommittedSetting("home", "layout"));
    RODAK_CHECK_EQ(persisted.status, rodakos::HomeLayoutDecodeStatus::kOk);
    RODAK_CHECK_EQ(persisted.layout.revision, uint32_t{1});
    RODAK_CHECK_EQ(RootAppIds(persisted.layout), (std::vector<std::string>{"b", "a"}));
    RODAK_CHECK_EQ(edited.revision, loaded.layout.revision);
    RODAK_CHECK_FALSE(store.write_allowed());
    RODAK_CHECK_EQ(store.Save(edited).status, rodakos::HomeLayoutSaveStatus::kReadOnly);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().destructor_commit_calls, 0);
}

RODAK_TEST("Home store rejects write failure invalid models and oversized documents before commit") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load({"a", "b"});

    HomeLayout invalid = loaded.layout;
    invalid.items.push_back(HomeLayoutItem::App("a"));
    RODAK_CHECK_EQ(store.Save(invalid).status, rodakos::HomeLayoutSaveStatus::kInvalidModel);

    HomeLayout oversized;
    for (size_t index = 0; index < 100; ++index) {
        oversized.items.push_back(HomeLayoutItem::App(
            "application-with-a-long-canonical-id-" + std::to_string(index)));
    }
    RODAK_CHECK_EQ(store.Save(oversized).status, rodakos::HomeLayoutSaveStatus::kTooLarge);

    rodakos_test::SettingsState().write_status = SettingsStringWriteStatus::kError;
    RODAK_CHECK_EQ(store.Save(loaded.layout).status, rodakos::HomeLayoutSaveStatus::kWriteError);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 1);
}

RODAK_TEST("Home store detects stale revisions and a future-schema write conflict") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto initial = store.Load({"a", "b"});
    const auto saved = store.Save(initial.layout);
    RODAK_CHECK_EQ(saved.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK_EQ(store.Save(initial.layout).status,
                   rodakos::HomeLayoutSaveStatus::kStaleRevision);

    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore conflicting_store;
    const auto missing = conflicting_store.Load({"a"});
    rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":3,\"future\":true}");
    RODAK_CHECK_EQ(conflicting_store.Save(missing.layout).status,
                   rodakos::HomeLayoutSaveStatus::kConflict);
    RODAK_CHECK_FALSE(conflicting_store.write_allowed());
    RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"),
                   std::string("{\"v\":3,\"future\":true}"));
}

RODAK_TEST("Home store reports an uncertain NVS removal and freezes the session") {
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto initial = store.Load({"a"});
    rodakos_test::SettingsState().write_status = SettingsStringWriteStatus::kRemoveFailed;

    RODAK_CHECK_EQ(store.Save(initial.layout).status,
                   rodakos::HomeLayoutSaveStatus::kWriteUncertain);
    RODAK_CHECK_FALSE(store.write_allowed());
    const auto persisted =
        rodakos::DecodeHomeLayout(rodakos_test::GetCommittedSetting("home", "layout"));
    RODAK_CHECK_EQ(persisted.status, rodakos::HomeLayoutDecodeStatus::kOk);
    RODAK_CHECK_EQ(persisted.layout.revision, uint32_t{1});
}

RODAK_TEST("Home store allows explicit reset of corrupt v1 data but not future schema") {
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":1,\"items\":[");
    rodakos::HomeLayoutStore corrupt_store;
    const auto corrupt = corrupt_store.Load({"settings"});
    RODAK_CHECK_EQ(corrupt.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
    const auto reset = corrupt_store.Reset(corrupt.layout);
    RODAK_CHECK_EQ(reset.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(reset.layout.has_value());
    RODAK_CHECK_EQ(reset.layout->revision, uint32_t{1});

    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", "{");
    rodakos::HomeLayoutStore unsafe_store;
    const auto unsafe = unsafe_store.Load({"settings"});
    RODAK_CHECK_EQ(unsafe.status, rodakos::HomeLayoutLoadStatus::kUnsafeToDecode);
    RODAK_CHECK_EQ(unsafe_store.Reset(unsafe.layout).status,
                   rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
    RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), std::string("{"));

    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":3}");
    rodakos::HomeLayoutStore future_store;
    const auto future = future_store.Load({"settings"});
    RODAK_CHECK_EQ(future.status, rodakos::HomeLayoutLoadStatus::kUnsupportedVersion);
    RODAK_CHECK_EQ(future_store.Reset(future.layout).status,
                   rodakos::HomeLayoutSaveStatus::kResetNotAllowed);

    rodakos_test::ResetSettingsState();
    rodakos_test::SettingsState().read_override = SettingsStringReadStatus::kTypeMismatch;
    rodakos::HomeLayoutStore wrong_type_store;
    const auto wrong_type = wrong_type_store.Load({"settings"});
    RODAK_CHECK_EQ(wrong_type.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
    RODAK_CHECK_EQ(wrong_type_store.Reset(wrong_type.layout).status,
                   rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);
}

RODAK_TEST("Home store advances consecutive structural revisions through overflow reset") {
    rodakos_test::ResetSettingsState();
    HomeLayout initial = rodakos::MakeDefaultHomeLayout({"a", "b", "c"});
    initial.revision = std::numeric_limits<uint32_t>::max() - 2;
    rodakos_test::SetCommittedSetting("home", "layout", EncodeOrFail(initial));

    rodakos::HomeLayoutStore store;
    const auto loaded = store.Load({"a", "b", "c"});
    const rodakos::HomeRootItemKey folder{
        rodakos::HomeLayoutItemType::kFolder, "f_00000001"};
    const auto created = rodakos::CreateHomeFolder(
        loaded.layout, folder.id, "Folder",
        {{rodakos::HomeLayoutItemType::kApp, "a"}});
    const auto first = store.Save(*created.candidate);
    RODAK_CHECK_EQ(first.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(first.layout.has_value());
    RODAK_CHECK_EQ(first.layout->revision,
                   std::numeric_limits<uint32_t>::max() - 1);

    const auto renamed = rodakos::RenameHomeFolder(*first.layout, folder, "Tools");
    const auto second = store.Save(*renamed.candidate);
    RODAK_CHECK_EQ(second.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(second.layout.has_value());
    RODAK_CHECK_EQ(second.layout->revision,
                   std::numeric_limits<uint32_t>::max());
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 2);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 2);

    const auto added = rodakos::MoveHomeRootAppIntoFolder(
        *second.layout,
        {rodakos::HomeLayoutItemType::kApp, "b"}, folder);
    const auto overflow = store.Save(*added.candidate);
    RODAK_CHECK_EQ(overflow.status,
                   rodakos::HomeLayoutSaveStatus::kRevisionOverflow);
    RODAK_CHECK_FALSE(overflow.layout.has_value());
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 2);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 2);

    const auto reset = store.Reset(
        rodakos::MakeDefaultHomeLayout({"a", "b", "c"}));
    RODAK_CHECK_EQ(reset.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(reset.layout.has_value());
    RODAK_CHECK_EQ(reset.layout->revision, uint32_t{0});
    RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 3);
    RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 3);
}

RODAK_TEST("Home store resets healthy layouts and recovers an exhausted revision") {
    rodakos_test::ResetSettingsState();
    HomeLayout customized = rodakos::MakeDefaultHomeLayout({"b", "a"});
    customized.revision = 7;
    rodakos_test::SetCommittedSetting("home", "layout", EncodeOrFail(customized));
    rodakos::HomeLayoutStore healthy_store;
    const auto healthy = healthy_store.Load({"a", "b"});
    const auto reset = healthy_store.Reset(rodakos::MakeDefaultHomeLayout({"a", "b"}));
    RODAK_CHECK_EQ(reset.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(reset.layout.has_value());
    RODAK_CHECK_EQ(reset.layout->revision, uint32_t{8});
    RODAK_CHECK_EQ(RootAppIds(*reset.layout), (std::vector<std::string>{"a", "b"}));

    rodakos_test::ResetSettingsState();
    HomeLayout exhausted = rodakos::MakeDefaultHomeLayout({"a"});
    exhausted.revision = std::numeric_limits<uint32_t>::max();
    rodakos_test::SetCommittedSetting("home", "layout", EncodeOrFail(exhausted));
    rodakos::HomeLayoutStore exhausted_store;
    const auto loaded = exhausted_store.Load({"a"});
    RODAK_CHECK_EQ(exhausted_store.Save(loaded.layout).status,
                   rodakos::HomeLayoutSaveStatus::kRevisionOverflow);
    const auto recovered = exhausted_store.Reset(rodakos::MakeDefaultHomeLayout({"a"}));
    RODAK_CHECK_EQ(recovered.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK(recovered.layout.has_value());
    RODAK_CHECK_EQ(recovered.layout->revision, uint32_t{0});
}

RODAK_TEST("Home store preserves unknown oversized corrupt and unreadable values read-only") {
    struct Scenario {
        std::string value;
        std::optional<SettingsStringReadStatus> read_override;
        rodakos::HomeLayoutLoadStatus expected;
    };
    const std::vector<Scenario> scenarios = {
        {"{\"v\":3,\"future\":true}", std::nullopt,
         rodakos::HomeLayoutLoadStatus::kUnsupportedVersion},
        {std::string(rodakos::kHomeLayoutMaxJsonBytes + 1, 'x'), std::nullopt,
         rodakos::HomeLayoutLoadStatus::kTooLarge},
        {"{", std::nullopt, rodakos::HomeLayoutLoadStatus::kUnsafeToDecode},
        {"{\"v\":1,\"items\":[", std::nullopt, rodakos::HomeLayoutLoadStatus::kCorrupt},
        {"", SettingsStringReadStatus::kError, rodakos::HomeLayoutLoadStatus::kStorageError},
    };

    for (const auto& scenario : scenarios) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", scenario.value);
        rodakos_test::SettingsState().read_override = scenario.read_override;

        rodakos::HomeLayoutStore store;
        const auto loaded = store.Load({"settings"});
        RODAK_CHECK_EQ(loaded.status, scenario.expected);
        RODAK_CHECK_FALSE(loaded.write_allowed);
        RODAK_CHECK_EQ(store.Save(loaded.layout).status, rodakos::HomeLayoutSaveStatus::kReadOnly);
        RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
        RODAK_CHECK_EQ(rodakos_test::SettingsState().commit_calls, 0);
        RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), scenario.value);
    }
}

RODAK_TEST("Home launch guard suppresses long press without poisoning the next short press") {
    rodakos::HomeLaunchGuard guard;
    guard.BeginPress();
    RODAK_CHECK(guard.ShouldLaunchShortClick());
    guard.MarkLongPress();
    RODAK_CHECK_FALSE(guard.ShouldLaunchShortClick());
    guard.BeginPress();
    RODAK_CHECK(guard.ShouldLaunchShortClick());
}

namespace {

size_t g_cjson_alloc_calls = 0;
size_t g_cjson_fail_at_call = 0;

void* FailingCJsonMalloc(size_t size) {
    ++g_cjson_alloc_calls;
    if (g_cjson_fail_at_call != 0 && g_cjson_alloc_calls >= g_cjson_fail_at_call) {
        return nullptr;
    }
    return std::malloc(size);
}

void FailingCJsonFree(void* ptr) {
    std::free(ptr);
}

class ScopedCJsonFailAt {
public:
    explicit ScopedCJsonFailAt(size_t fail_at_call) {
        g_cjson_alloc_calls = 0;
        g_cjson_fail_at_call = fail_at_call;
        cJSON_Hooks hooks{};
        hooks.malloc_fn = &FailingCJsonMalloc;
        hooks.free_fn = &FailingCJsonFree;
        cJSON_InitHooks(&hooks);
    }

    ~ScopedCJsonFailAt() {
        g_cjson_fail_at_call = 0;
        cJSON_InitHooks(nullptr);
    }

    ScopedCJsonFailAt(const ScopedCJsonFailAt&) = delete;
    ScopedCJsonFailAt& operator=(const ScopedCJsonFailAt&) = delete;
};

std::vector<std::string> Canonical7CharAppIds(size_t count) {
    std::vector<std::string> ids;
    ids.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        char buf[16] = {};
        std::snprintf(buf, sizeof(buf), "app%04u", static_cast<unsigned>(i));
        ids.emplace_back(buf);
    }
    return ids;
}

bool ValidateLightParamForTest(std::string_view param) {
    if (param.empty() || param.size() > rodakos::kHomeWidgetParamMaxBytes) {
        return false;
    }
    for (const char ch : param) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

class NoopModelTestApp final : public PhoneApp {
public:
    bool OnCreate(PhoneAppContext&) override { return true; }
    void OnResume() override {}
    void OnPause() override {}
    void OnDestroy() override {}
};

PhoneAppDescriptor MakeTestAppDesc(const char* id, bool is_home = false) {
    PhoneAppDescriptor desc;
    desc.id = id;
    desc.title = id;
    desc.icon = "*";
    desc.role = is_home ? PhoneAppRole::kHome : PhoneAppRole::kRegular;
    desc.show_on_home = !is_home;
    desc.create = []() -> std::unique_ptr<PhoneApp> {
        return std::make_unique<NoopModelTestApp>();
    };
    return desc;
}

void RegisterStandardModelTestApps(PhoneAppRegistry& app_registry,
                                   const std::vector<std::string>& extra_apps = {}) {
    app_registry.Register(MakeTestAppDesc("home", true));
    for (const char* id : {"settings", "clock", "assistant", "messages", "system", "music",
                           "camera", "smart", "files", "gyro"}) {
        app_registry.Register(MakeTestAppDesc(id, false));
    }
    for (const auto& id : extra_apps) {
        app_registry.Register(MakeTestAppDesc(id.c_str(), false));
    }
    RODAK_CHECK(app_registry.Finalize());
}

std::string EncodeV1JsonManually(uint32_t rev, const std::vector<std::string>& app_ids) {
    std::string out = "{\"v\":1,\"rev\":" + std::to_string(rev) + ",\"items\":[";
    for (size_t i = 0; i < app_ids.size(); ++i) {
        if (i != 0) {
            out.push_back(',');
        }
        out += "{\"type\":\"app\",\"id\":\"" + app_ids[i] + "\"}";
    }
    out += "]}";
    return out;
}

}  // namespace

RODAK_TEST("ScanRootSchemaVersion classifies all 6 categories BOM escapes depth and boundary faults") {
    using Cat = rodakos::RootSchemaScanCategory;
    using Status = rodakos::HomeLayoutDecodeStatus;

    // Pre-scan byte budget check (> 3072 -> kTooLarge before scanning).
    std::string exact_v2 = "{\"v\":2,\"rev\":0,\"pages\":[[]]}";
    exact_v2.append(rodakos::kHomeLayoutMaxJsonBytes - exact_v2.size(), ' ');
    RODAK_CHECK_EQ(rodakos::ScanRootSchemaVersion(exact_v2).status, Status::kOk);
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(exact_v2).status, Status::kOk);
    exact_v2.push_back(' ');
    RODAK_CHECK_EQ(rodakos::ScanRootSchemaVersion(exact_v2).status, Status::kTooLarge);
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(exact_v2).status, Status::kTooLarge);

    // Optional 3-byte leading UTF-8 BOM matching cJSON.
    const std::string bom = "\xEF\xBB\xBF";
    const auto bom_v2 = rodakos::DecodeHomeLayoutDocument(bom + "{\"v\":2,\"rev\":3,\"pages\":[[]]}");
    RODAK_CHECK_EQ(bom_v2.status, Status::kOk);
    RODAK_CHECK_EQ(bom_v2.source_version, uint32_t{2});
    RODAK_CHECK_EQ(bom_v2.document.revision, uint32_t{3});
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(bom + "{\"v\":3}").status,
                   Status::kUnsupportedVersion);
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(bom).status, Status::kUnsafeToDecode);
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(bom + bom + "{\"v\":2,\"rev\":0,\"pages\":[[]]}").status,
                   Status::kUnsafeToDecode);

    // Escaped root key "\u0076" == "v" for valid v:2.
    const auto escaped_v2 =
        rodakos::DecodeHomeLayoutDocument("{\"\\u0076\":2,\"rev\":1,\"pages\":[[]]}");
    RODAK_CHECK_EQ(escaped_v2.status, Status::kOk);
    RODAK_CHECK_EQ(escaped_v2.source_version, uint32_t{2});

    // Category 1: Any reliable root "v" is 0, >= 3, or overflowed -> kUnsupportedVersion.
    const std::vector<std::string> cat1_cases = {
        "{\"v\":0}",
        "{\"v\":3}",
        "{\"\\u0076\":3}",
        "{\"v\":4294967295}",
        "{\"v\":4294967296}",
        "{\"v\":999999999999999999999999}",
        "{\"v\":3,\"future\":\"\\u0000\"}",
        "{\"v\":1,\"x\":[[[[[[[[[0]]]]]]]]],\"v\":3}",
        "{\"v\":1,\"\\u0076\":3}",
    };
    for (const auto& json : cat1_cases) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK_EQ(scan.category, Cat::kUnsupportedVersion);
        RODAK_CHECK_EQ(scan.status, Status::kUnsupportedVersion);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kUnsupportedVersion);
    }
    RODAK_CHECK(rodakos::ScanRootSchemaVersion("{\"v\":4294967296}").version_overflow);

    // Category 2: Duplicate root "v" or non-integer root "v" -> kUnsafeToDecode.
    const std::vector<std::string> cat2_cases = {
        "{\"v\":1,\"v\":2}",
        "{\"v\":1,\"v\":1}",
        "{\"v\":2,\"\\u0076\":2}",
        "{\"v\":\"3\"}",
        "{\"v\":\"1\"}",
        "{\"v\":-1}",
        "{\"v\":-0}",
        "{\"v\":1.5}",
        "{\"v\":1e0}",
        "{\"v\":01}",
        "{\"v\":+1}",
        "{\"v\":true}",
        "{\"v\":null}",
        "{\"v\":[]}",
        "{\"v\":{}}",
        "{\"v\":1abc}",
    };
    for (const auto& json : cat2_cases) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK_EQ(scan.category, Cat::kInvalidRootVersion);
        RODAK_CHECK_EQ(scan.status, Status::kUnsafeToDecode);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kUnsafeToDecode);
    }

    // Category 3: Unconfirmed root "v" or root_boundary_unreliable (① & ②) -> kUnsafeToDecode.
    std::string raw_nul_with_tail_v("{\"v\":1,\"a\":\"x");
    raw_nul_with_tail_v.push_back('\0');
    raw_nul_with_tail_v += "\",\"v\":3}";

    std::string deep_with_raw_nul("{\"v\":1,\"x\":[[[[[[[[[\"a");
    deep_with_raw_nul.push_back('\0');
    deep_with_raw_nul += "b\"]]]]]]]]]}";

    const std::vector<std::string> cat3_cases = {
        "",
        "   ",
        "{",
        "[]",
        "{}",
        "{\"rev\":0,\"pages\":[[]]}",
        "{\"nested\":{\"v\":2}}",
        // Rule ①: depth > 8 + EOF depth != 0 / mismatch / underflow / unclosed string / bad escape / raw NUL.
        "{\"v\":1,\"x\":[[[[[[[[[0]]]]]]]]",
        "{\"v\":1,\"x\":[[[[[[[[[0]]]]]]]]}",
        "{\"v\":1,\"x\":[[[[[[[[[0]]]]]]]]]]}",
        "{\"v\":1,\"x\":[[[[[[[[[\"unclosed",
        "{\"v\":1,\"x\":[[[[[[[[[\"\\q\"]]]]]]]]]}",
        deep_with_raw_nul,
        // Rule ②: syntax error while depth <= 8 + subsequent decoded "v": token.
        "{\"v\":1,\"x\":[[[[[[[[0]]]]]]]],\"y\":[0 @,\"v\":3]}",
        "{\"v\":1,\"y\":[0 @,\"v\":3]}",
        "{\"v\":1,\"y\":[0 @,\"\\u0076\" \t\n : 3]}",
        "{\"v\":1,\"bad\":\"abc\\q\",\"v\":3}",
        raw_nul_with_tail_v,
    };
    for (const auto& json : cat3_cases) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK_EQ(scan.category, Cat::kUnconfirmedRoot);
        RODAK_CHECK_EQ(scan.status, Status::kUnsafeToDecode);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kUnsafeToDecode);
    }

    // Category 4: Unique reliable v in {1, 2} + proven syntax / depth > 8 / raw NUL -> kMalformed.
    std::string shallow_raw_nul("{\"v\":2,\"rev\":0,\"pages\":[[[\"a\",\"x");
    shallow_raw_nul.push_back('\0');
    shallow_raw_nul += "y\",0]]]}";

    const std::vector<std::string> cat4_cases = {
        "{\"v\":1,\"items\":[",
        "{\"v\":2,\"pages\":[[[[[[[[0]]]]]]]]}",
        shallow_raw_nul,
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"a\",\"\\uD800\",0]]]}",
    };
    for (const auto& json : cat4_cases) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK_EQ(scan.category, Cat::kKnownVersionSyntaxError);
        RODAK_CHECK_EQ(scan.status, Status::kMalformed);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kMalformed);
    }

    // Depth == 8 passes zero-alloc syntax check without depth_exceeded_8, then fails Cat 6 schema.
    const auto depth8_scan = rodakos::ScanRootSchemaVersion("{\"v\":2,\"pages\":[[[[[[[0]]]]]]]}");
    RODAK_CHECK_FALSE(depth8_scan.depth_exceeded_8);
    RODAK_CHECK_EQ(depth8_scan.category, Cat::kKnownVersionSyntaxValid);
    RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument("{\"v\":2,\"pages\":[[[[[[[0]]]]]]]}").status,
                   Status::kMalformed);
}

RODAK_TEST("Category 5 RAII cJSON OOM sweep isolates decode and encode OOM without reset risk") {
    const std::string valid_v2 =
        "{\"v\":2,\"rev\":7,\"pages\":["
        "[[\"w\",\"clock.digital\",\"w_00000001\",0,2,1],"
        "[\"w\",\"smart.light\",\"w_a83f10c2\",4,2,1,\"desk_main\"]],"
        "[[\"a\",\"settings\",0],[\"f\",\"f_7a31c4e2\",\"Tools\",1,[\"files\",\"system\"]]]"
        "],\"overflow\":[\"gyro\"]}";

    const auto baseline = rodakos::DecodeHomeLayoutDocument(valid_v2);
    RODAK_CHECK_EQ(baseline.status, rodakos::HomeLayoutDecodeStatus::kOk);

    PhoneAppRegistry app_registry;
    RegisterStandardModelTestApps(app_registry);
    rodakos::PhoneWidgetRegistry widget_registry;
    RODAK_CHECK(widget_registry.Finalize(app_registry, true));

    // Sweep cJSON allocation failure across root, child, and string/number buffers during Decode & Load.
    size_t successful_decode_at = 0;
    for (size_t fail_at = 1; fail_at <= 128; ++fail_at) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", valid_v2);

        rodakos::HomeLayoutDocumentDecodeResult dec;
        {
            ScopedCJsonFailAt oom(fail_at);
            dec = rodakos::DecodeHomeLayoutDocument(valid_v2);
        }
        if (dec.status == rodakos::HomeLayoutDecodeStatus::kOk) {
            successful_decode_at = fail_at;
            break;
        }
        RODAK_CHECK_EQ(dec.status, rodakos::HomeLayoutDecodeStatus::kResourceError);

        rodakos::HomeLayoutStore store;
        rodakos::HomeLayoutDocumentLoadResult loaded;
        {
            ScopedCJsonFailAt oom(fail_at);
            loaded = store.LoadDocument({"settings", "files", "system", "gyro"}, widget_registry);
        }
        RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kResourceError);
        RODAK_CHECK_EQ(loaded.permission_tier,
                       rodakos::HomeLayoutPermissionTier::kP2ProtectedReadOnly);
        RODAK_CHECK_FALSE(store.write_allowed());
        RODAK_CHECK_FALSE(store.reset_allowed());
        RODAK_CHECK_EQ(store.ResetDocument(rodakos::MakeDefaultHomeLayoutDocument(
                                               {"settings"}, widget_registry))
                           .status,
                       rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
        RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), valid_v2);
    }
    RODAK_CHECK(successful_decode_at > 5);

    // Sweep cJSON allocation failure across Encode & SaveDocument (tree nodes + print buffer).
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", valid_v2);
    rodakos::HomeLayoutStore save_store;
    const auto loaded_ok =
        save_store.LoadDocument({"settings", "files", "system", "gyro"}, widget_registry);
    RODAK_CHECK_EQ(loaded_ok.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK(save_store.write_allowed());

    size_t successful_encode_at = 0;
    for (size_t fail_at = 1; fail_at <= 128; ++fail_at) {
        rodakos::HomeLayoutEncodeResult enc;
        {
            ScopedCJsonFailAt oom(fail_at);
            enc = rodakos::EncodeHomeLayoutDocument(loaded_ok.document);
        }
        if (enc.status == rodakos::HomeLayoutEncodeStatus::kOk) {
            successful_encode_at = fail_at;
            break;
        }
        RODAK_CHECK_EQ(enc.status, rodakos::HomeLayoutEncodeStatus::kOutOfMemory);

        rodakos::HomeLayoutDocumentSaveResult save_oom;
        {
            ScopedCJsonFailAt oom(fail_at);
            save_oom = save_store.SaveDocument(loaded_ok.document);
        }
        RODAK_CHECK_EQ(save_oom.status, rodakos::HomeLayoutSaveStatus::kEncodeError);
        RODAK_CHECK(save_store.write_allowed());
        RODAK_CHECK(save_store.reset_allowed());
        RODAK_CHECK_EQ(save_store.permission_tier(),
                       rodakos::HomeLayoutPermissionTier::kP7LoadedEditable);
    }
    RODAK_CHECK(successful_encode_at > 5);

    // After transient OOM clears, SaveDocument succeeds cleanly without session freeze.
    const auto saved_after_oom = save_store.SaveDocument(loaded_ok.document);
    RODAK_CHECK_EQ(saved_after_oom.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK_EQ(saved_after_oom.document->revision, uint32_t{8});
}

RODAK_TEST("Bento v2 codec enforces Category 6 schema rules exact byte table and FitsSustainableBudget") {
    const std::vector<std::string> cat6_malformed = {
        "{\"v\":2,\"rev\":0,\"pages\":[]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[],[],[],[],[],[],[],[],[]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[]],\"unknown\":1}",
        "{\"v\":2,\"rev\":0,\"rev\":0,\"pages\":[[]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"a\",\"settings\",12]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"a\",\"settings\",0],[\"a\",\"files\",0]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"f\",\"f_00000001\",\"Empty\",0,[]]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"BAD_ID\",\"w_00000001\",0,2,1]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"clock.digital\",\"w_0000000G\",0,2,1]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"clock.digital\",\"w_00000001\",0,1,2]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"clock.digital\",\"w_00000001\",3,2,1]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"clock.digital\",\"w_00000001\",8,2,2]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"dak.companion\",\"w_00000001\",0,2,2],[\"a\",\"files\",5]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"clock.digital\",\"w_00000001\",0,2,1],[\"w\",\"clock.focus\",\"w_00000001\",2,1,1]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"smart.light\",\"w_00000001\",0,2,1,\"\"]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"w\",\"smart.light\",\"w_00000001\",0,2,1,\"" +
            std::string(41, 'x') + "\"]]]}",
        "{\"v\":2,\"rev\":0,\"pages\":[[[\"a\",\"bad\\u0000id\",0]]]}",
    };
    for (const auto& json : cat6_malformed) {
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status,
                       rodakos::HomeLayoutDecodeStatus::kMalformed);
    }

    // Exact v:2 byte table for 7-char canonical app IDs at rev=0 and rev=UINT32_MAX.
    struct ExpectedBytes {
        size_t count;
        size_t rev0_bytes;
        size_t rev_max_bytes;
    };
    const std::vector<ExpectedBytes> byte_table = {
        {0, 28, 37},
        {1, 45, 54},
        {84, 1565, 1574},
        {85, 1585, 1594},
        {96, 1785, 1794},
    };
    const rodakos::PhoneWidgetRegistry empty_widgets;
    for (const auto& row : byte_table) {
        auto doc0 = rodakos::MakeDefaultHomeLayoutDocument(Canonical7CharAppIds(row.count),
                                                           empty_widgets);
        doc0.revision = 0;
        const auto enc0 = rodakos::EncodeHomeLayoutDocument(doc0);
        RODAK_CHECK_EQ(enc0.status, rodakos::HomeLayoutEncodeStatus::kOk);
        RODAK_CHECK_EQ(enc0.json.size(), row.rev0_bytes);
        size_t computed0 = 0;
        RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(doc0, 0, computed0));
        RODAK_CHECK_EQ(computed0, row.rev0_bytes);

        auto doc_max = doc0;
        doc_max.revision = std::numeric_limits<uint32_t>::max();
        const auto enc_max = rodakos::EncodeHomeLayoutDocument(doc_max);
        RODAK_CHECK_EQ(enc_max.status, rodakos::HomeLayoutEncodeStatus::kOk);
        RODAK_CHECK_EQ(enc_max.json.size(), row.rev_max_bytes);
        size_t computed_max = 0;
        RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(
            doc_max, std::numeric_limits<uint32_t>::max(), computed_max));
        RODAK_CHECK_EQ(computed_max, row.rev_max_bytes);
    }

    // Document that fits <= 3072 B at rev=0 (3070 B) but exceeds 3072 B at rev=UINT32_MAX (3079 B).
    rodakos::HomeLayoutDocument borderline;
    borderline.pages.resize(1);
    size_t idx = 0;
    while (true) {
        std::string candidate_id = "long_app_identifier_" + std::to_string(idx++);
        rodakos::HomeLayoutDocument next = borderline;
        next.overflow.push_back(candidate_id);
        size_t sz0 = 0;
        RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(next, 0, sz0));
        if (sz0 + 40 > rodakos::kHomeLayoutMaxJsonBytes) {
            const size_t remaining = 3070 - sz0;
            // Adding one overflow item costs 1 (comma) + 2 (quotes) + len = 3 + len bytes.
            RODAK_CHECK(remaining >= 4);
            next.overflow.push_back(std::string(remaining - 3, 'z'));
            borderline = std::move(next);
            break;
        }
        borderline = std::move(next);
    }
    size_t size_at_0 = 0;
    size_t size_at_max = 0;
    RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(borderline, 0, size_at_0));
    RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(
        borderline, std::numeric_limits<uint32_t>::max(), size_at_max));
    RODAK_CHECK_EQ(size_at_0, size_t{3070});
    RODAK_CHECK_EQ(size_at_max, size_t{3079});
    RODAK_CHECK(rodakos::FitsEncodedLimit(borderline, 0));
    RODAK_CHECK_FALSE(rodakos::FitsSustainableBudget(borderline));

    // SaveDocument & ResetDocument reject borderline sustainable-budget violation without freezing.
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore store;
    const auto initial = store.LoadDocument({"settings"}, empty_widgets);
    RODAK_CHECK(store.write_allowed());
    RODAK_CHECK_EQ(store.SaveDocument(borderline).status, rodakos::HomeLayoutSaveStatus::kTooLarge);
    RODAK_CHECK(store.write_allowed());
    RODAK_CHECK_EQ(store.ResetDocument(borderline).status, rodakos::HomeLayoutSaveStatus::kTooLarge);
    RODAK_CHECK(store.write_allowed());
    RODAK_CHECK_EQ(store.SaveDocument(initial.document).status,
                   rodakos::HomeLayoutSaveStatus::kSaved);
}

RODAK_TEST("v1 to v2 conditional prepend enforces 84 vs 85 threshold and preserves kUnavailable widgets") {
    const auto apps85 = Canonical7CharAppIds(85);
    PhoneAppRegistry app_registry;
    RegisterStandardModelTestApps(app_registry, apps85);

    rodakos::PhoneWidgetRegistry widget_registry;
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x2),
        rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagClockProvider, 1000)));
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "dak.companion", "assistant", "Companion", "D",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x2),
        rodakos::PhoneWidgetSpan::k2x2, 1, rodakos::kWidgetFlagAnimated, 500)));
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "music.player", "music", "Music", "M",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x2),
        rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagPsramOnly, 500)));
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "smart.light", "smart", "Light", "L",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k1x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
        rodakos::PhoneWidgetSpan::k2x1, 4,
        static_cast<uint8_t>(rodakos::kWidgetFlagParameterized | rodakos::kWidgetFlagPrivacyMask),
        0, &ValidateLightParamForTest)));
    // Finalize with has_spiram = false so music.player is registered but !IsAvailableOnTarget.
    RODAK_CHECK(widget_registry.Finalize(app_registry, false));
    RODAK_CHECK(widget_registry.IsAvailableOnTarget("clock.digital"));
    RODAK_CHECK(widget_registry.IsAvailableOnTarget("dak.companion"));
    RODAK_CHECK_FALSE(widget_registry.IsAvailableOnTarget("music.player"));

    // 1) v:1 with 84 apps -> prepends default widget page 0 and shifts 84 apps to pages 1..7.
    const std::vector<std::string> apps84(apps85.begin(), apps85.begin() + 84);
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", EncodeV1JsonManually(3, apps84));
    rodakos::HomeLayoutStore store84;
    const auto loaded84 = store84.LoadDocument(apps84, widget_registry);
    RODAK_CHECK_EQ(loaded84.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK(loaded84.prepended_default_widgets);
    RODAK_CHECK_EQ(loaded84.document.pages.size(), size_t{8});
    RODAK_CHECK(loaded84.document.overflow.empty());
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries.size(), size_t{2});
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries[0].id, std::string("clock.digital"));
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries[0].iid, std::string("w_00000001"));
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries[0].cell, uint8_t{0});
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries[1].id, std::string("dak.companion"));
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries[1].iid, std::string("w_00000002"));
    RODAK_CHECK_EQ(loaded84.document.pages[0].entries[1].cell, uint8_t{2});
    RODAK_CHECK_EQ(loaded84.document.pages[1].entries[0].id, apps84[0]);

    // 2) v:1 with 85 apps -> does NOT prepend page 0.
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", EncodeV1JsonManually(3, apps85));
    rodakos::HomeLayoutStore store85;
    const auto loaded85 = store85.LoadDocument(apps85, widget_registry);
    RODAK_CHECK_EQ(loaded85.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK_FALSE(loaded85.prepended_default_widgets);
    RODAK_CHECK_EQ(loaded85.document.pages[0].entries[0].type, rodakos::HomeLayoutItemType::kApp);
    RODAK_CHECK_EQ(loaded85.document.pages[0].entries[0].id, apps85[0]);

    // 3) v:1 with 84 apps + 1 newly visible app (reconciled_root_count = 85) -> does NOT prepend.
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", EncodeV1JsonManually(3, apps84));
    rodakos::HomeLayoutStore store84_plus1;
    const auto loaded84_plus1 = store84_plus1.LoadDocument(apps85, widget_registry);
    RODAK_CHECK_FALSE(loaded84_plus1.prepended_default_widgets);

    // 4) v:1 with 85 original apps where 2 were removed (original_root_count = 85 > 84) -> no prepend.
    const std::vector<std::string> apps83(apps85.begin(), apps85.begin() + 83);
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", EncodeV1JsonManually(3, apps85));
    rodakos::HomeLayoutStore store85_to83;
    const auto loaded85_to83 = store85_to83.LoadDocument(apps83, widget_registry);
    RODAK_CHECK_FALSE(loaded85_to83.prepended_default_widgets);

    // 5) 0 available default widgets -> no blank page 0 inserted on kMissing or v:1 migration.
    const rodakos::PhoneWidgetRegistry empty_widgets;
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", EncodeV1JsonManually(1, {"settings"}));
    rodakos::HomeLayoutStore store_empty_reg;
    const auto loaded_no_widgets = store_empty_reg.LoadDocument({"settings"}, empty_widgets);
    RODAK_CHECK_FALSE(loaded_no_widgets.prepended_default_widgets);
    RODAK_CHECK_EQ(loaded_no_widgets.document.pages.size(), size_t{1});
    RODAK_CHECK_EQ(loaded_no_widgets.document.pages[0].entries[0].id, std::string("settings"));

    // 6) Persisted unavailable widgets (PSRAM-gated music.player + trimmed.future_widget) stay
    // in-place marked kUnavailable across Reconcile and SaveDocument!
    const std::string saved_v2_with_unavailable =
        "{\"v\":2,\"rev\":5,\"pages\":["
        "[[\"w\",\"music.player\",\"w_00000010\",0,2,1],"
        "[\"w\",\"trimmed.widget\",\"w_00000020\",2,2,1,\"custom_arg\"],"
        "[\"w\",\"smart.light\",\"w_00000030\",4,2,1,\"desk_main\"],"
        "[\"a\",\"settings\",8],[\"a\",\"files\",9]]]}";
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", saved_v2_with_unavailable);
    rodakos::HomeLayoutStore unavail_store;
    const auto loaded_unavail =
        unavail_store.LoadDocument({"settings", "files"}, widget_registry);
    RODAK_CHECK_EQ(loaded_unavail.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK_EQ(loaded_unavail.document.pages[0].entries.size(), size_t{5});
    RODAK_CHECK_EQ(loaded_unavail.document.pages[0].entries[0].availability,
                   rodakos::HomeWidgetAvailability::kUnavailable);
    RODAK_CHECK_EQ(loaded_unavail.document.pages[0].entries[1].availability,
                   rodakos::HomeWidgetAvailability::kUnavailable);
    RODAK_CHECK_EQ(loaded_unavail.document.pages[0].entries[2].availability,
                   rodakos::HomeWidgetAvailability::kAvailable);

    const auto moved = rodakos::MoveHomeBentoItem(
        loaded_unavail.document, rodakos::HomeRootItemKey::App("files"), 0, 11, &widget_registry);
    RODAK_CHECK_EQ(moved.status, rodakos::HomeBentoEditStatus::kApplied);
    const auto saved_unavail = unavail_store.SaveDocument(*moved.candidate);
    RODAK_CHECK_EQ(saved_unavail.status, rodakos::HomeLayoutSaveStatus::kSaved);

    const auto roundtripped =
        rodakos::DecodeHomeLayoutDocument(rodakos_test::GetCommittedSetting("home", "layout"));
    RODAK_CHECK_EQ(roundtripped.status, rodakos::HomeLayoutDecodeStatus::kOk);
    RODAK_CHECK_EQ(roundtripped.document.pages[0].entries[0].id, std::string("music.player"));
    RODAK_CHECK_EQ(roundtripped.document.pages[0].entries[1].id, std::string("trimmed.widget"));
    RODAK_CHECK_EQ(roundtripped.document.pages[0].entries[1].param, std::string("custom_arg"));

    // Registered widget violating supported_spans or ValidateWidgetParam or max_instances is rejected.
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting(
        "home", "layout",
        "{\"v\":2,\"rev\":1,\"pages\":[[[\"w\",\"clock.digital\",\"w_00000001\",0,1,1]]]}");
    rodakos::HomeLayoutStore bad_span_store;
    const auto bad_span_load = bad_span_store.LoadDocument({"settings"}, widget_registry);
    RODAK_CHECK_EQ(bad_span_load.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
    RODAK_CHECK_EQ(bad_span_load.permission_tier,
                   rodakos::HomeLayoutPermissionTier::kP4DeterministicCorrupt);
    RODAK_CHECK(bad_span_store.reset_allowed());
}

RODAK_TEST("HomeLayoutStore enforces P1-P7 matrix CAS-before-budget and immediate UINT32_MAX P5 transition") {
    using Tier = rodakos::HomeLayoutPermissionTier;
    const rodakos::PhoneWidgetRegistry empty_widgets;

    // P3: kMissing default layout itself exceeds FitsSustainableBudget -> write=false, reset=false.
    std::vector<std::string> huge_apps;
    for (size_t i = 0; i < 110; ++i) {
        huge_apps.push_back("oversized_default_application_" + std::to_string(i));
    }
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore p3_store;
    const auto p3_loaded = p3_store.LoadDocument(huge_apps, empty_widgets);
    RODAK_CHECK_EQ(p3_loaded.status, rodakos::HomeLayoutLoadStatus::kMissing);
    RODAK_CHECK_EQ(p3_loaded.permission_tier, Tier::kP3DefaultOverBudget);
    RODAK_CHECK_FALSE(p3_store.write_allowed());
    RODAK_CHECK_FALSE(p3_store.reset_allowed());
    RODAK_CHECK_EQ(p3_store.SaveDocument(rodakos::MakeDefaultHomeLayoutDocument(
                                             {"a"}, empty_widgets))
                       .status,
                   rodakos::HomeLayoutSaveStatus::kReadOnly);
    RODAK_CHECK_EQ(p3_store.ResetDocument(rodakos::MakeDefaultHomeLayoutDocument(
                                              {"a"}, empty_widgets))
                       .status,
                   rodakos::HomeLayoutSaveStatus::kResetNotAllowed);

    // P5 via reconciled_over_budget: saved doc at rev=2 is 3070 B (<= 3072 at rev=2, > 3072 at UINT32_MAX),
    // plus newly registered apps diverted to ephemeral_overflow_apps -> write=false, reset=true, Reset writes rev=3!
    rodakos::HomeLayoutDocument near_limit;
    near_limit.revision = 2;
    near_limit.pages.resize(1);
    std::vector<std::string> saved_apps;
    size_t idx = 0;
    while (true) {
        std::string app_id = "saved_app_budget_entry_" + std::to_string(idx++);
        rodakos::HomeLayoutDocument next = near_limit;
        next.overflow.push_back(app_id);
        size_t sz = 0;
        RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(next, 2, sz));
        if (sz + 40 > rodakos::kHomeLayoutMaxJsonBytes) {
            const std::string pad_app(3070 - sz - 3, 'q');
            next.overflow.push_back(pad_app);
            saved_apps.push_back(app_id);
            saved_apps.push_back(pad_app);
            near_limit = std::move(next);
            break;
        }
        saved_apps.push_back(app_id);
        near_limit = std::move(next);
    }
    const auto near_encoded = rodakos::EncodeHomeLayoutDocument(near_limit);
    RODAK_CHECK_EQ(near_encoded.status, rodakos::HomeLayoutEncodeStatus::kOk);
    RODAK_CHECK_EQ(near_encoded.json.size(), size_t{3070});

    std::vector<std::string> visible_with_new = saved_apps;
    visible_with_new.push_back("ephemeral_new_1");
    visible_with_new.push_back("ephemeral_new_2");

    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", near_encoded.json);
    rodakos::HomeLayoutStore p5_budget_store;
    const auto p5_budget = p5_budget_store.LoadDocument(visible_with_new, empty_widgets);
    RODAK_CHECK_EQ(p5_budget.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK(p5_budget.reconciled_over_budget);
    RODAK_CHECK_EQ(p5_budget.ephemeral_overflow_apps,
                   (std::vector<std::string>{"ephemeral_new_1", "ephemeral_new_2"}));
    RODAK_CHECK_EQ(p5_budget.permission_tier, Tier::kP5ExhaustedOrOverBudget);
    RODAK_CHECK_FALSE(p5_budget_store.write_allowed());
    RODAK_CHECK(p5_budget_store.reset_allowed());
    RODAK_CHECK_EQ(p5_budget_store.SaveDocument(p5_budget.document).status,
                   rodakos::HomeLayoutSaveStatus::kReadOnly);
    const auto p5_reset = p5_budget_store.ResetDocument(
        rodakos::MakeDefaultHomeLayoutDocument({"settings"}, empty_widgets));
    RODAK_CHECK_EQ(p5_reset.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK_EQ(p5_reset.document->revision, uint32_t{3});
    RODAK_CHECK_EQ(p5_budget_store.permission_tier(), Tier::kP7LoadedEditable);
    RODAK_CHECK(p5_budget_store.write_allowed());

    // CAS-before-budget & CAS-before-validity on BOTH SaveDocument and ResetDocument -> immediate P1 freeze!
    rodakos::HomeLayoutDocument huge_doc =
        rodakos::MakeDefaultHomeLayoutDocument(huge_apps, empty_widgets);
    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore cas_save_store;
    const auto cas_init = cas_save_store.LoadDocument({"a"}, empty_widgets);
    RODAK_CHECK_EQ(cas_save_store.permission_tier(), Tier::kP6MissingEditable);
    rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":2,\"rev\":9,\"pages\":[[]]}");
    huge_doc.revision = cas_init.document.revision;
    RODAK_CHECK_EQ(cas_save_store.SaveDocument(huge_doc).status,
                   rodakos::HomeLayoutSaveStatus::kConflict);
    RODAK_CHECK_EQ(cas_save_store.permission_tier(), Tier::kP1Frozen);
    RODAK_CHECK_FALSE(cas_save_store.write_allowed());
    RODAK_CHECK_FALSE(cas_save_store.reset_allowed());

    rodakos_test::ResetSettingsState();
    rodakos::HomeLayoutStore cas_reset_store;
    (void)cas_reset_store.LoadDocument({"a"}, empty_widgets);
    rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":2,\"rev\":9,\"pages\":[[]]}");
    huge_doc.revision = 0;
    RODAK_CHECK_EQ(cas_reset_store.ResetDocument(huge_doc).status,
                   rodakos::HomeLayoutSaveStatus::kConflict);
    RODAK_CHECK_EQ(cas_reset_store.permission_tier(), Tier::kP1Frozen);
    RODAK_CHECK_FALSE(cas_reset_store.write_allowed());
    RODAK_CHECK_FALSE(cas_reset_store.reset_allowed());

    // Immediate post-commit RecomputePermissions() on UINT32_MAX - 1 -> UINT32_MAX transition!
    rodakos_test::ResetSettingsState();
    auto pre_max = rodakos::MakeDefaultHomeLayoutDocument({"a", "b"}, empty_widgets);
    pre_max.revision = std::numeric_limits<uint32_t>::max() - 1u;
    rodakos_test::SetCommittedSetting("home", "layout",
                                      rodakos::EncodeHomeLayoutDocument(pre_max).json);
    rodakos::HomeLayoutStore max_transition_store;
    const auto loaded_pre_max = max_transition_store.LoadDocument({"a", "b"}, empty_widgets);
    RODAK_CHECK_EQ(max_transition_store.permission_tier(), Tier::kP7LoadedEditable);
    RODAK_CHECK(max_transition_store.write_allowed());

    const auto committed_max = max_transition_store.SaveDocument(loaded_pre_max.document);
    RODAK_CHECK_EQ(committed_max.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK_EQ(committed_max.document->revision, std::numeric_limits<uint32_t>::max());
    RODAK_CHECK_EQ(max_transition_store.permission_tier(), Tier::kP5ExhaustedOrOverBudget);
    RODAK_CHECK_FALSE(max_transition_store.write_allowed());
    RODAK_CHECK(max_transition_store.reset_allowed());
    RODAK_CHECK_EQ(max_transition_store.SaveDocument(*committed_max.document).status,
                   rodakos::HomeLayoutSaveStatus::kRevisionOverflow);

    const auto reset_from_max = max_transition_store.ResetDocument(
        rodakos::MakeDefaultHomeLayoutDocument({"a", "b"}, empty_widgets));
    RODAK_CHECK_EQ(reset_from_max.status, rodakos::HomeLayoutSaveStatus::kSaved);
    RODAK_CHECK_EQ(reset_from_max.document->revision, uint32_t{0});
    RODAK_CHECK_EQ(max_transition_store.permission_tier(), Tier::kP7LoadedEditable);
    RODAK_CHECK(max_transition_store.write_allowed());
}

RODAK_TEST("Bento 3-layer projection performs whole-card folding F in 1 2 4 and MaterializeBackfilledOverflow") {
    auto make_full_pages_0_to_6 = []() {
        rodakos::HomeLayoutDocument doc;
        doc.pages.resize(8);
        for (size_t p = 0; p < 7; ++p) {
            for (uint8_t c = 0; c < 12; ++c) {
                doc.pages[p].entries.push_back(rodakos::HomePageEntry::App(
                    "p" + std::to_string(p) + "_c" + std::to_string(c), c));
            }
        }
        return doc;
    };

    // 1) F = 4 (2x2 widget at page 7 cell 6 covering {6, 7, 10, 11}):
    //    Test K = 1 -> R = 0, K = 3 -> R = 0, K = 5 -> R = 2.
    for (const size_t k_overflow : {size_t{1}, size_t{3}, size_t{5}}) {
        rodakos::HomeLayoutDocument doc = make_full_pages_0_to_6();
        for (const uint8_t c : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{3},
                                uint8_t{4}, uint8_t{5}, uint8_t{8}, uint8_t{9}}) {
            doc.pages[7].entries.push_back(
                rodakos::HomePageEntry::App("p7_c" + std::to_string(c), c));
        }
        doc.pages[7].entries.push_back(
            rodakos::HomePageEntry::Widget("dak.companion", "w_00000004", 6, 2, 2));
        for (size_t i = 0; i < k_overflow; ++i) {
            doc.overflow.push_back("ovf_" + std::to_string(i));
        }
        RODAK_CHECK_EQ(rodakos::ValidateHomeLayoutDocument(doc),
                       rodakos::HomeLayoutValidationStatus::kOk);

        const auto proj = rodakos::ProjectHomeLayoutDocument(doc);
        RODAK_CHECK(proj.has_all_apps);
        RODAK_CHECK(proj.folded_widget_notice.has_value());
        RODAK_CHECK_EQ(proj.folded_widget_notice->widget_iid, std::string("w_00000004"));
        RODAK_CHECK_EQ(proj.folded_widget_notice->width, uint8_t{2});
        RODAK_CHECK_EQ(proj.folded_widget_notice->height, uint8_t{2});
        const size_t expected_backfill = std::min<size_t>(k_overflow, 3);
        const size_t expected_r = (1 + k_overflow > 4) ? (1 + k_overflow - 4) : 0;
        RODAK_CHECK_EQ(proj.stage_b_backfilled_count, expected_backfill);
        RODAK_CHECK_EQ(proj.all_apps_items.size(), expected_r);

        // Ensure widget w_00000004 is completely removed from page 7 (never sliced) and cell 11 is All Apps.
        for (const auto& slot : proj.pages[7].slots) {
            RODAK_CHECK_NE(slot.entry.type, rodakos::HomeLayoutItemType::kWidget);
        }
        RODAK_CHECK(proj.pages[7].slots.back().is_all_apps());
        RODAK_CHECK_EQ(proj.pages[7].slots.back().entry.cell, uint8_t{11});

        // Anchor resolution finds the folded widget iid on page 7 (All Apps).
        rodakos::HomePageSession session;
        session.Focus(proj, rodakos::HomeRootItemKey::Widget("w_00000004"));
        RODAK_CHECK_EQ(session.Restore(proj), size_t{7});
    }

    // 2) F = 2 (2x1 widget at page 7 cell 10 covering {10, 11}) with K = 1 (doc) + 1 (ephemeral) = 2 -> R = 1.
    {
        rodakos::HomeLayoutDocument doc = make_full_pages_0_to_6();
        for (uint8_t c = 0; c < 10; ++c) {
            doc.pages[7].entries.push_back(
                rodakos::HomePageEntry::App("p7_c" + std::to_string(c), c));
        }
        doc.pages[7].entries.push_back(
            rodakos::HomePageEntry::Widget("clock.digital", "w_00000002", 10, 2, 1));
        doc.overflow.push_back("doc_ovf0");
        const auto proj = rodakos::ProjectHomeLayoutDocument(doc, {"eph_ovf0"});
        RODAK_CHECK(proj.has_all_apps);
        RODAK_CHECK(proj.folded_widget_notice.has_value());
        RODAK_CHECK_EQ(proj.folded_widget_notice->widget_iid, std::string("w_00000002"));
        RODAK_CHECK_EQ(proj.stage_b_backfilled_count, size_t{1});
        RODAK_CHECK_EQ(proj.all_apps_items.size(), size_t{1});
        RODAK_CHECK_EQ(proj.all_apps_items[0].app_id, std::string("eph_ovf0"));
        RODAK_CHECK_EQ(proj.all_apps_items[0].origin, rodakos::HomeItemOrigin::kEphemeralOverflow);

        bool found_cell10_backfill = false;
        for (const auto& slot : proj.pages[7].slots) {
            if (slot.entry.cell == 10) {
                found_cell10_backfill = true;
                RODAK_CHECK_EQ(slot.entry.id, std::string("doc_ovf0"));
                RODAK_CHECK_EQ(slot.origin, rodakos::HomeItemOrigin::kDocOverflow);
            }
        }
        RODAK_CHECK(found_cell10_backfill);
    }

    // 3) F = 1 widget at page 7 cell 11 vs Folder at page 7 cell 11 vs Empty cell 11.
    {
        rodakos::HomeLayoutDocument doc = make_full_pages_0_to_6();
        for (uint8_t c = 0; c < 11; ++c) {
            doc.pages[7].entries.push_back(
                rodakos::HomePageEntry::App("p7_c" + std::to_string(c), c));
        }
        doc.pages[7].entries.push_back(
            rodakos::HomePageEntry::Widget("clock.focus", "w_00000001", 11, 1, 1));
        doc.overflow.push_back("ovf_a");
        const auto proj_w1 = rodakos::ProjectHomeLayoutDocument(doc);
        RODAK_CHECK(proj_w1.folded_widget_notice.has_value());
        RODAK_CHECK_EQ(proj_w1.stage_b_backfilled_count, size_t{0});
        RODAK_CHECK_EQ(proj_w1.all_apps_items.size(), size_t{1});

        doc.pages[7].entries.back() =
            rodakos::HomePageEntry::Folder("f_00000099", "Tail", 11, {"f_app1", "f_app2"});
        const auto proj_folder = rodakos::ProjectHomeLayoutDocument(doc);
        RODAK_CHECK_FALSE(proj_folder.folded_widget_notice.has_value());
        RODAK_CHECK_EQ(proj_folder.displaced_folder_id, std::optional<std::string>{"f_00000099"});
        RODAK_CHECK_EQ(proj_folder.all_apps_items.size(), size_t{3});
        RODAK_CHECK_EQ(proj_folder.all_apps_items[0].app_id, std::string("f_app1"));
        RODAK_CHECK_EQ(proj_folder.all_apps_items[1].app_id, std::string("f_app2"));
        RODAK_CHECK_EQ(proj_folder.all_apps_items[2].app_id, std::string("ovf_a"));

        // Empty cell 11 with ephemeral overflow only.
        doc.pages[7].entries.pop_back();
        doc.overflow.clear();
        const auto proj_empty11 = rodakos::ProjectHomeLayoutDocument(doc, {"eph_only"});
        RODAK_CHECK(proj_empty11.has_all_apps);
        RODAK_CHECK_EQ(proj_empty11.all_apps_items.size(), size_t{1});
        RODAK_CHECK_EQ(proj_empty11.all_apps_items[0].app_id, std::string("eph_only"));
    }

    // 4) Stage A backfill + MaterializeBackfilledOverflow + atomic rollback + RenderPlan widget iid anchor.
    {
        rodakos::HomeLayoutDocument doc;
        doc.pages.resize(2);
        doc.pages[0].entries.push_back(
            rodakos::HomePageEntry::Widget("dak.companion", "w_000000aa", 0, 2, 2));
        doc.pages[1].entries.push_back(rodakos::HomePageEntry::App("settings", 5));
        doc.overflow = {"backfill_0", "backfill_1"};

        const auto proj = rodakos::ProjectHomeLayoutDocument(doc);
        RODAK_CHECK_FALSE(proj.has_all_apps);
        RODAK_CHECK_EQ(proj.stage_a_backfilled_count, size_t{2});
        // Cells 0,1,4,5 on page 0 are covered by 2x2 widget; first two free cells on page 0 are 2 and 3!
        RODAK_CHECK_EQ(proj.pages[0].slots[1].entry.id, std::string("backfill_0"));
        RODAK_CHECK_EQ(proj.pages[0].slots[1].entry.cell, uint8_t{2});
        RODAK_CHECK_EQ(proj.pages[0].slots[1].origin, rodakos::HomeItemOrigin::kDocOverflow);
        RODAK_CHECK_EQ(proj.pages[0].slots[2].entry.id, std::string("backfill_1"));
        RODAK_CHECK_EQ(proj.pages[0].slots[2].entry.cell, uint8_t{3});

        const auto plan = rodakos::ResolveHomePageRenderPlan(proj, 0);
        RODAK_CHECK_EQ(plan.populate_count, size_t{2});
        RODAK_CHECK_EQ(plan.anchor.first_visible_item,
                       std::optional<rodakos::HomeRootItemKey>{
                           rodakos::HomeRootItemKey::Widget("w_000000aa")});

        // Failed move (overlapping 2x2 widget at cell 4) leaves doc and doc.overflow unchanged!
        const rodakos::HomeLayoutDocument snapshot = doc;
        const auto overlap_fail = rodakos::MoveHomeBentoItem(
            doc, rodakos::HomeRootItemKey::App("backfill_0"), 0, 4);
        RODAK_CHECK_EQ(overlap_fail.status, rodakos::HomeBentoEditStatus::kCellOverlap);
        RODAK_CHECK_FALSE(overlap_fail.candidate.has_value());
        RODAK_CHECK_EQ(doc, snapshot);

        // Forbidden move when ephemeral_overflow_apps is non-empty leaves doc unchanged!
        const auto eph_fail = rodakos::MoveHomeBentoItem(
            doc, rodakos::HomeRootItemKey::App("backfill_0"), 0, 8, nullptr, {"eph"});
        RODAK_CHECK_EQ(eph_fail.status, rodakos::HomeBentoEditStatus::kForbiddenOrigin);
        RODAK_CHECK_EQ(doc, snapshot);

        // Successful move materializes Stage-A backfilled items into explicit page cells with 12-bit masks!
        const auto moved_ok = rodakos::MoveHomeBentoItem(
            doc, rodakos::HomeRootItemKey::App("backfill_0"), 1, 0);
        RODAK_CHECK_EQ(moved_ok.status, rodakos::HomeBentoEditStatus::kApplied);
        RODAK_CHECK(moved_ok.candidate.has_value());
        RODAK_CHECK(moved_ok.candidate->overflow.empty());
        RODAK_CHECK_EQ(moved_ok.candidate->pages[0].ComputeOccupiedMask(),
                       static_cast<uint16_t>((1u << 0) | (1u << 1) | (1u << 4) | (1u << 5) |
                                             (1u << 3)));
        RODAK_CHECK_EQ(moved_ok.candidate->pages[1].ComputeOccupiedMask(),
                       static_cast<uint16_t>((1u << 0) | (1u << 5)));
    }
}

RODAK_TEST("1D bridge protects persisted v2 widgets and 2D coordinates in P2 and rejects lossy 1D writes") {
    using Tier = rodakos::HomeLayoutPermissionTier;

    PhoneAppRegistry app_registry;
    RegisterStandardModelTestApps(app_registry);
    rodakos::PhoneWidgetRegistry widget_registry;
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "clock.digital", "clock", "Clock", "C",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x2),
        rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagClockProvider, 1000)));
    RODAK_CHECK(widget_registry.Finalize(app_registry, true));

    // 1) Persisted v:2 with widgets (active or kUnavailable) loaded via 1D Load() enters P2.
    const std::string v2_with_widgets =
        "{\"v\":2,\"rev\":4,\"pages\":["
        "[[\"w\",\"clock.digital\",\"w_00000001\",0,2,1],"
        "[\"w\",\"trimmed.widget\",\"w_00000002\",2,1,1],"
        "[\"a\",\"settings\",4],[\"a\",\"files\",5]]]}";
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", v2_with_widgets);

    rodakos::HomeLayoutStore legacy_widget_store;
    const auto loaded_1d_widgets = legacy_widget_store.Load({"settings", "files"});
    RODAK_CHECK_EQ(loaded_1d_widgets.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK_EQ(loaded_1d_widgets.permission_tier, Tier::kP2ProtectedReadOnly);
    RODAK_CHECK_FALSE(loaded_1d_widgets.write_allowed);
    RODAK_CHECK_FALSE(loaded_1d_widgets.reset_allowed);
    RODAK_CHECK_FALSE(legacy_widget_store.write_allowed());
    RODAK_CHECK_FALSE(legacy_widget_store.reset_allowed());
    RODAK_CHECK_EQ(RootAppIds(loaded_1d_widgets.layout),
                   (std::vector<std::string>{"settings", "files"}));
    RODAK_CHECK_EQ(legacy_widget_store.Save(loaded_1d_widgets.layout).status,
                   rodakos::HomeLayoutSaveStatus::kReadOnly);
    RODAK_CHECK_EQ(legacy_widget_store.Reset(rodakos::MakeDefaultHomeLayout({"settings"})).status,
                   rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
    RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), v2_with_widgets);

    // 2) Persisted v:2 with non-compact 2D coordinates (even without widgets, and even if one app
    //    is trimmed out) loaded via 1D Load() enters P2 and cannot be wiped by 1D Save()/Reset().
    const std::string v2_sparse_2d =
        "{\"v\":2,\"rev\":2,\"pages\":[[[\"a\",\"settings\",0],[\"a\",\"files\",5]]]}";
    for (const auto& visible : {std::vector<std::string>{"settings", "files"},
                                std::vector<std::string>{"settings"}}) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", v2_sparse_2d);
        rodakos::HomeLayoutStore sparse_store;
        const auto loaded_sparse = sparse_store.Load(visible);
        RODAK_CHECK_EQ(loaded_sparse.status, rodakos::HomeLayoutLoadStatus::kLoaded);
        RODAK_CHECK_EQ(loaded_sparse.permission_tier, Tier::kP2ProtectedReadOnly);
        RODAK_CHECK_FALSE(loaded_sparse.write_allowed);
        RODAK_CHECK_FALSE(loaded_sparse.reset_allowed);
        RODAK_CHECK_EQ(sparse_store.Save(loaded_sparse.layout).status,
                       rodakos::HomeLayoutSaveStatus::kReadOnly);
        RODAK_CHECK_EQ(sparse_store.Reset(rodakos::MakeDefaultHomeLayout({"settings"})).status,
                       rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
        RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), v2_sparse_2d);
    }

    // 3) 2D LoadDocument() on v2_with_widgets enters P7 for 2D SaveDocument(), yet still rejects
    //    accidental 1D Save(const HomeLayout&) with kReadOnly (and 1D Reset with kResetNotAllowed)!
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", v2_with_widgets);
    rodakos::HomeLayoutStore mixed_store;
    const auto loaded_2d = mixed_store.LoadDocument({"settings", "files"}, widget_registry);
    RODAK_CHECK_EQ(loaded_2d.status, rodakos::HomeLayoutLoadStatus::kLoaded);
    RODAK_CHECK_EQ(loaded_2d.permission_tier, Tier::kP7LoadedEditable);
    RODAK_CHECK(mixed_store.write_allowed());
    HomeLayout lossy_1d = rodakos::DocumentToHomeLayout(loaded_2d.document);
    RODAK_CHECK_EQ(mixed_store.Save(lossy_1d).status, rodakos::HomeLayoutSaveStatus::kReadOnly);
    RODAK_CHECK_EQ(mixed_store.Reset(rodakos::MakeDefaultHomeLayout({"settings"})).status,
                   rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
    RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), v2_with_widgets);
    RODAK_CHECK_EQ(mixed_store.SaveDocument(loaded_2d.document).status,
                   rodakos::HomeLayoutSaveStatus::kSaved);
}

RODAK_TEST("ScanRootSchemaVersion resolves B2 depth-9 mismatch missing-colon tail-depth and trailing-comma boundaries") {
    using Cat = rodakos::RootSchemaScanCategory;
    using Status = rodakos::HomeLayoutDecodeStatus;

    // (a) Mismatch '[' vs '}' on 9 -> 8 return to depth <= 8 -> Cat 3 P2 kUnsafeToDecode.
    for (const std::string& json : {
             std::string("{\"v\":1,\"x\":[[[[[[[[0}]]]]]]]}"),
             std::string("{\"v\":1,\"x\":[[[[[[[[0}]]]]]]],\"v\":3}"),
             std::string("{\"v\":1,\"x\":[[[[[[[[{0}]]]]]]]}"),
         }) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK(scan.depth_exceeded_8);
        RODAK_CHECK(scan.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan.category, Cat::kUnconfirmedRoot);
        RODAK_CHECK_EQ(scan.status, Status::kUnsafeToDecode);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kUnsafeToDecode);
    }

    // Balanced depth 10 '{' inside depth 9 '[' returning 9 -> 8 with matching ']' -> Cat 4 P4.
    {
        const std::string balanced_d10 = "{\"v\":1,\"x\":[[[[[[[[{0}]]]]]]]]}";
        const auto scan = rodakos::ScanRootSchemaVersion(balanced_d10);
        RODAK_CHECK(scan.depth_exceeded_8);
        RODAK_CHECK_FALSE(scan.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan.category, Cat::kKnownVersionSyntaxError);
        RODAK_CHECK_EQ(scan.status, Status::kMalformed);
    }

    // (b) Duplicate or single root "v" missing ':' is counted immediately at depth == 1 -> Cat 2 P2.
    for (const std::string& json : {
             std::string("{\"v\":1,\"v\"}"),
             std::string("{\"v\":1,\"\\u0076\" 3}"),
             std::string("{\"v\"}"),
             std::string("{\"\\u0076\" 3}"),
             std::string("{\"v\":1,\"v\""),
         }) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK_EQ(scan.category, Cat::kInvalidRootVersion);
        RODAK_CHECK_EQ(scan.status, Status::kUnsafeToDecode);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kUnsafeToDecode);
    }
    RODAK_CHECK_EQ(rodakos::ScanRootSchemaVersion("{\"v\":1,\"v\"}").root_v_count, size_t{2});
    RODAK_CHECK_EQ(rodakos::ScanRootSchemaVersion("{\"v\":1,\"\\u0076\" 3}").root_v_count,
                   size_t{2});

    // (c) Shallow syntax error followed by depth > 8 corruption in tail -> Cat 3 P2.
    for (const std::string& json : {
             std::string("{\"v\":1,\"x\":@,\"z\":[[[[[[[[0"),
             std::string("{\"v\":1,\"bad\":\"abc\\q\",\"z\":[[[[[[[[[0]]]]]]]]]}"),
             std::string("{\"v\":1,\"a\":[0},\"z\":[[[[[[[[0]]]]]]]]}"),
         }) {
        const auto scan = rodakos::ScanRootSchemaVersion(json);
        RODAK_CHECK(scan.depth_exceeded_8);
        RODAK_CHECK(scan.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan.category, Cat::kUnconfirmedRoot);
        RODAK_CHECK_EQ(scan.status, Status::kUnsafeToDecode);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(json).status, Status::kUnsafeToDecode);
    }

    // (d) Prior balanced depth > 8 followed by shallow trailing comma with matching ']' -> Cat 4 P4.
    {
        const std::string trailing_comma = "{\"v\":1,\"x\":[[[[[[[[0]]]]]]]],\"y\":[0,]}";
        const auto scan = rodakos::ScanRootSchemaVersion(trailing_comma);
        RODAK_CHECK(scan.depth_exceeded_8);
        RODAK_CHECK_FALSE(scan.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan.category, Cat::kKnownVersionSyntaxError);
        RODAK_CHECK_EQ(scan.status, Status::kMalformed);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(trailing_comma).status,
                       Status::kMalformed);

        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", trailing_comma);
        rodakos::HomeLayoutStore store;
        const rodakos::PhoneWidgetRegistry empty_widgets;
        const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
        RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
        RODAK_CHECK_EQ(loaded.permission_tier,
                       rodakos::HomeLayoutPermissionTier::kP4DeterministicCorrupt);
        RODAK_CHECK(store.reset_allowed());
    }
}

RODAK_TEST("HomeLayoutStore runs CheckSource CAS before stale-revision checks and validates candidate version") {
    using Tier = rodakos::HomeLayoutPermissionTier;
    const rodakos::PhoneWidgetRegistry empty_widgets;

    // B3: Stale candidate/replacement revision + concurrent NVS change -> kConflict & P1 frozen!
    {
        rodakos_test::ResetSettingsState();
        rodakos::HomeLayoutStore store_doc;
        auto init_doc = store_doc.LoadDocument({"a", "b"}, empty_widgets).document;
        RODAK_CHECK_EQ(store_doc.SaveDocument(init_doc).status,
                       rodakos::HomeLayoutSaveStatus::kSaved);
        // init_doc.revision is still 0 (stale relative to current_revision_ == 1), while NVS changed externally.
        rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":2,\"rev\":99,\"pages\":[[]]}");
        RODAK_CHECK_EQ(store_doc.SaveDocument(init_doc).status,
                       rodakos::HomeLayoutSaveStatus::kConflict);
        RODAK_CHECK_EQ(store_doc.permission_tier(), Tier::kP1Frozen);
        RODAK_CHECK_FALSE(store_doc.write_allowed());
        RODAK_CHECK_FALSE(store_doc.reset_allowed());

        rodakos_test::ResetSettingsState();
        rodakos::HomeLayoutStore reset_doc_store;
        auto bad_reset_doc = reset_doc_store.LoadDocument({"a"}, empty_widgets).document;
        bad_reset_doc.revision = 7;  // non-zero stale replacement revision
        rodakos_test::SetCommittedSetting("home", "layout", "{\"v\":2,\"rev\":99,\"pages\":[[]]}");
        RODAK_CHECK_EQ(reset_doc_store.ResetDocument(bad_reset_doc).status,
                       rodakos::HomeLayoutSaveStatus::kConflict);
        RODAK_CHECK_EQ(reset_doc_store.permission_tier(), Tier::kP1Frozen);
        RODAK_CHECK_FALSE(reset_doc_store.write_allowed());
        RODAK_CHECK_FALSE(reset_doc_store.reset_allowed());
    }

    // B3: Stale candidate/replacement revision + NVS read error -> kCompareError & P1 frozen (1D & 2D)!
    {
        rodakos_test::ResetSettingsState();
        rodakos::HomeLayoutStore store_1d;
        auto init_1d = store_1d.Load({"a", "b"}).layout;
        RODAK_CHECK_EQ(store_1d.Save(init_1d).status, rodakos::HomeLayoutSaveStatus::kSaved);
        rodakos_test::SettingsState().read_override = SettingsStringReadStatus::kError;
        RODAK_CHECK_EQ(store_1d.Save(init_1d).status, rodakos::HomeLayoutSaveStatus::kCompareError);
        RODAK_CHECK_EQ(store_1d.permission_tier(), Tier::kP1Frozen);
        RODAK_CHECK_FALSE(store_1d.write_allowed());
        RODAK_CHECK_FALSE(store_1d.reset_allowed());

        rodakos_test::ResetSettingsState();
        rodakos::HomeLayoutStore reset_1d_store;
        auto bad_reset_1d = reset_1d_store.Load({"a"}).layout;
        bad_reset_1d.revision = 5;
        rodakos_test::SettingsState().read_override = SettingsStringReadStatus::kError;
        RODAK_CHECK_EQ(reset_1d_store.Reset(bad_reset_1d).status,
                       rodakos::HomeLayoutSaveStatus::kCompareError);
        RODAK_CHECK_EQ(reset_1d_store.permission_tier(), Tier::kP1Frozen);
        RODAK_CHECK_FALSE(reset_1d_store.write_allowed());
        RODAK_CHECK_FALSE(reset_1d_store.reset_allowed());
    }

    // B5: PersistDocument rejects candidate.version != 2 in SaveDocument and ResetDocument.
    {
        rodakos_test::ResetSettingsState();
        rodakos::HomeLayoutStore store;
        const auto loaded = store.LoadDocument({"a", "b"}, empty_widgets);
        for (const uint32_t bad_version : {uint32_t{0}, uint32_t{1}, uint32_t{3}}) {
            auto bad_save = loaded.document;
            bad_save.version = bad_version;
            RODAK_CHECK_EQ(store.SaveDocument(bad_save).status,
                           rodakos::HomeLayoutSaveStatus::kInvalidModel);
            RODAK_CHECK(store.write_allowed());

            auto bad_reset = loaded.document;
            bad_reset.version = bad_version;
            bad_reset.revision = 0;
            RODAK_CHECK_EQ(store.ResetDocument(bad_reset).status,
                           rodakos::HomeLayoutSaveStatus::kInvalidModel);
            RODAK_CHECK(store.reset_allowed());
        }
        RODAK_CHECK_EQ(rodakos_test::SettingsState().set_calls, 0);
        RODAK_CHECK_EQ(store.SaveDocument(loaded.document).status,
                       rodakos::HomeLayoutSaveStatus::kSaved);
    }
}

RODAK_TEST("C++ container bad_alloc sweep isolates OOM across Codec and Store with zero post-Commit allocations") {
    PhoneAppRegistry app_registry;
    RegisterStandardModelTestApps(app_registry);
    rodakos::PhoneWidgetRegistry widget_registry;
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "smart.light", "smart", "Light", "L",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k1x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
        rodakos::PhoneWidgetSpan::k2x1, 4,
        static_cast<uint8_t>(rodakos::kWidgetFlagParameterized | rodakos::kWidgetFlagPrivacyMask),
        0, &ValidateLightParamForTest)));
    RODAK_CHECK(widget_registry.Finalize(app_registry, true));

    const std::string valid_v2 =
        "{\"v\":2,\"rev\":3,\"pages\":["
        "[[\"w\",\"smart.light\",\"w_a83f10c2\",0,2,1,\"desk_main\"],"
        "[\"a\",\"settings\",2],[\"f\",\"f_7a31c4e2\",\"Tools\",3,[\"files\",\"system\"]]]"
        "],\"overflow\":[\"gyro\"]}";
    const auto baseline_doc = rodakos::DecodeHomeLayoutDocument(valid_v2).document;
    const HomeLayout baseline_1d = rodakos::MakeDefaultHomeLayout({"settings", "files", "system"});

    // 0) DecodeHomeLayoutDocument & DecodeHomeLayout catch std::bad_alloc -> kResourceError.
    unsigned dec_doc_ok_at = 0;
    for (unsigned nth = 1; nth <= 128; ++nth) {
        rodakos::HomeLayoutDocumentDecodeResult dec;
        {
            ScopedCppAllocFailAt fail(nth);
            dec = rodakos::DecodeHomeLayoutDocument(valid_v2);
        }
        if (dec.status == rodakos::HomeLayoutDecodeStatus::kOk) {
            dec_doc_ok_at = nth;
            break;
        }
        RODAK_CHECK_EQ(dec.status, rodakos::HomeLayoutDecodeStatus::kResourceError);
    }
    RODAK_CHECK(dec_doc_ok_at > 2);

    unsigned dec_1d_ok_at = 0;
    for (unsigned nth = 1; nth <= 128; ++nth) {
        rodakos::HomeLayoutDecodeResult dec;
        {
            ScopedCppAllocFailAt fail(nth);
            dec = rodakos::DecodeHomeLayout(valid_v2);
        }
        if (dec.status == rodakos::HomeLayoutDecodeStatus::kOk) {
            dec_1d_ok_at = nth;
            break;
        }
        RODAK_CHECK_EQ(dec.status, rodakos::HomeLayoutDecodeStatus::kResourceError);
    }
    RODAK_CHECK(dec_1d_ok_at > 2);

    // 1) EncodeHomeLayoutDocument & EncodeHomeLayout catch std::bad_alloc (including ValidateHomeLayout*).
    unsigned enc_doc_ok_at = 0;
    for (unsigned nth = 1; nth <= 128; ++nth) {
        rodakos::HomeLayoutEncodeResult enc;
        {
            ScopedCppAllocFailAt fail(nth);
            enc = rodakos::EncodeHomeLayoutDocument(baseline_doc);
        }
        if (enc.status == rodakos::HomeLayoutEncodeStatus::kOk) {
            enc_doc_ok_at = nth;
            break;
        }
        RODAK_CHECK_EQ(enc.status, rodakos::HomeLayoutEncodeStatus::kOutOfMemory);
    }
    RODAK_CHECK(enc_doc_ok_at > 2);

    unsigned enc_1d_ok_at = 0;
    for (unsigned nth = 1; nth <= 128; ++nth) {
        rodakos::HomeLayoutEncodeResult enc;
        {
            ScopedCppAllocFailAt fail(nth);
            enc = rodakos::EncodeHomeLayout(baseline_1d);
        }
        if (enc.status == rodakos::HomeLayoutEncodeStatus::kOk) {
            enc_1d_ok_at = nth;
            break;
        }
        RODAK_CHECK_EQ(enc.status, rodakos::HomeLayoutEncodeStatus::kOutOfMemory);
    }
    RODAK_CHECK(enc_1d_ok_at > 2);

    // 2) LoadDocument & Load catch std::bad_alloc -> kResourceError P2 (write=false, reset=false).
    const std::vector<std::string> load_doc_apps = {"settings", "files", "system", "gyro",
                                                    "clock"};
    unsigned load_doc_ok_at = 0;
    for (unsigned nth = 1; nth <= 256; ++nth) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", valid_v2);
        rodakos_test::SettingsState().operations.reserve(16);
        rodakos::HomeLayoutStore store;
        rodakos::HomeLayoutDocumentLoadResult loaded;
        {
            ScopedCppAllocFailAt fail(nth);
            loaded = store.LoadDocument(load_doc_apps, widget_registry);
        }
        if (loaded.status == rodakos::HomeLayoutLoadStatus::kLoaded) {
            load_doc_ok_at = nth;
            break;
        }
        RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kResourceError);
        RODAK_CHECK_EQ(loaded.permission_tier,
                       rodakos::HomeLayoutPermissionTier::kP2ProtectedReadOnly);
        RODAK_CHECK_FALSE(store.write_allowed());
        RODAK_CHECK_FALSE(store.reset_allowed());
        RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), valid_v2);
    }
    RODAK_CHECK(load_doc_ok_at > 4);

    // 3) SaveDocument & 1D Save/Reset catch pre-write std::bad_alloc (-> kEncodeError, unfrozen)
    //    and never allocate after Commit() succeeds!
    rodakos_test::ResetSettingsState();
    rodakos_test::SetCommittedSetting("home", "layout", valid_v2);
    rodakos::HomeLayoutStore doc_store;
    const auto loaded_doc =
        doc_store.LoadDocument({"settings", "files", "system", "gyro"}, widget_registry);
    RODAK_CHECK_EQ(loaded_doc.status, rodakos::HomeLayoutLoadStatus::kLoaded);

    bool saw_pre_write_doc_oom = false;
    for (unsigned nth = 1; nth <= 256; ++nth) {
        rodakos_test::SettingsState().operations.reserve(64);
        const int prev_set_calls = rodakos_test::SettingsState().set_calls;
        rodakos::HomeLayoutDocumentSaveResult res;
        {
            ScopedCppAllocFailAt fail(nth);
            res = doc_store.SaveDocument(loaded_doc.document);
        }
        if (rodakos_test::SettingsState().set_calls == prev_set_calls) {
            saw_pre_write_doc_oom = true;
            RODAK_CHECK_EQ(res.status, rodakos::HomeLayoutSaveStatus::kEncodeError);
            RODAK_CHECK(doc_store.write_allowed());
            RODAK_CHECK(doc_store.reset_allowed());
            continue;
        }
        break;
    }
    RODAK_CHECK(saw_pre_write_doc_oom);

    // 1D Save & Reset sweep: prove pre-write OOM leaves session unfrozen and post-Commit never fails!
    const std::string valid_1d_json = rodakos::EncodeHomeLayout(baseline_1d).json;
    bool saw_pre_write_1d_oom = false;
    bool saw_1d_saved = false;
    for (unsigned nth = 1; nth <= 256; ++nth) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", valid_1d_json);
        rodakos::HomeLayoutStore store_1d;
        const auto loaded_1d = store_1d.Load({"settings", "files", "system"});
        RODAK_CHECK_EQ(loaded_1d.status, rodakos::HomeLayoutLoadStatus::kLoaded);
        rodakos_test::SettingsState().operations.reserve(64);

        rodakos::HomeLayoutSaveResult save_res;
        {
            ScopedCppAllocFailAt fail(nth);
            save_res = store_1d.Save(loaded_1d.layout);
        }
        if (rodakos_test::SettingsState().set_calls == 0) {
            saw_pre_write_1d_oom = true;
            RODAK_CHECK_EQ(save_res.status, rodakos::HomeLayoutSaveStatus::kEncodeError);
            RODAK_CHECK(store_1d.write_allowed());
            RODAK_CHECK(store_1d.reset_allowed());
            continue;
        }
        if (rodakos_test::SettingsState().commit_calls == 1) {
            RODAK_CHECK_EQ(save_res.status, rodakos::HomeLayoutSaveStatus::kSaved);
            RODAK_CHECK(save_res.layout.has_value());
            RODAK_CHECK_EQ(save_res.layout->revision, uint32_t{1});
            saw_1d_saved = true;
            break;
        }
    }
    RODAK_CHECK(saw_pre_write_1d_oom);
    RODAK_CHECK(saw_1d_saved);

    // 1D Load & 1D Reset sweep: Load OOM -> kResourceError P2; pre-write Reset OOM -> kEncodeError unfrozen,
    // and post-Commit Reset never fails!
    const std::vector<std::string> load_1d_apps = {"settings", "files", "system", "clock"};
    unsigned load_1d_ok_at = 0;
    for (unsigned nth = 1; nth <= 256; ++nth) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", valid_1d_json);
        rodakos_test::SettingsState().operations.reserve(16);
        rodakos::HomeLayoutStore store_1d;
        rodakos::HomeLayoutLoadResult loaded_1d;
        {
            ScopedCppAllocFailAt fail(nth);
            loaded_1d = store_1d.Load(load_1d_apps);
        }
        if (loaded_1d.status == rodakos::HomeLayoutLoadStatus::kLoaded) {
            load_1d_ok_at = nth;
            break;
        }
        RODAK_CHECK_EQ(loaded_1d.status, rodakos::HomeLayoutLoadStatus::kResourceError);
        RODAK_CHECK_EQ(loaded_1d.permission_tier,
                       rodakos::HomeLayoutPermissionTier::kP2ProtectedReadOnly);
        RODAK_CHECK_FALSE(store_1d.write_allowed());
        RODAK_CHECK_FALSE(store_1d.reset_allowed());
    }
    RODAK_CHECK(load_1d_ok_at > 3);

    bool saw_pre_write_reset_oom = false;
    bool saw_reset_saved = false;
    for (unsigned nth = 1; nth <= 256; ++nth) {
        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", valid_1d_json);
        rodakos::HomeLayoutStore store_1d;
        (void)store_1d.Load({"settings", "files", "system"});
        rodakos_test::SettingsState().operations.reserve(64);

        rodakos::HomeLayoutSaveResult reset_res;
        {
            ScopedCppAllocFailAt fail(nth);
            reset_res = store_1d.Reset(baseline_1d);
        }
        if (rodakos_test::SettingsState().set_calls == 0) {
            saw_pre_write_reset_oom = true;
            RODAK_CHECK_EQ(reset_res.status, rodakos::HomeLayoutSaveStatus::kEncodeError);
            RODAK_CHECK(store_1d.write_allowed());
            RODAK_CHECK(store_1d.reset_allowed());
            continue;
        }
        if (rodakos_test::SettingsState().commit_calls == 1) {
            RODAK_CHECK_EQ(reset_res.status, rodakos::HomeLayoutSaveStatus::kSaved);
            RODAK_CHECK(reset_res.layout.has_value());
            RODAK_CHECK_EQ(reset_res.layout->revision, uint32_t{1});
            saw_reset_saved = true;
            break;
        }
    }
    RODAK_CHECK(saw_pre_write_reset_oom);
    RODAK_CHECK(saw_reset_saved);
}

RODAK_TEST("HomeLayoutToDocument unpacks tail folders at index >= 96 and NB2 widget availability and Stage-B origin rules hold") {
    // B6: Dissolving an early folder shifts a tail folder to index >= 96; HomeLayoutToDocument,
    // EncodeHomeLayout, and 1D HomeLayoutStore::Save unpack tail folder apps into overflow cleanly.
    {
        HomeLayout layout;
        layout.items.push_back(
            HomeLayoutItem::Folder("f_00000001", "Head", {"head_0", "head_1", "head_2"}));
        for (size_t i = 0; i < 94; ++i) {
            layout.items.push_back(HomeLayoutItem::App("mid_app_" + std::to_string(i)));
        }
        layout.items.push_back(
            HomeLayoutItem::Folder("f_00000099", "Tail", {"tail_a", "tail_b"}));
        RODAK_CHECK_EQ(layout.items.size(), size_t{96});
        RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(layout), rodakos::HomeLayoutValidationStatus::kOk);

        const auto dissolved = rodakos::DissolveHomeFolder(
            layout, rodakos::HomeRootItemKey::Folder("f_00000001"));
        RODAK_CHECK_EQ(dissolved.status, rodakos::HomeLayoutEditStatus::kApplied);
        RODAK_CHECK(dissolved.candidate.has_value());
        RODAK_CHECK_EQ(dissolved.candidate->items.size(), size_t{98});
        RODAK_CHECK_EQ(dissolved.candidate->items[97].type, rodakos::HomeLayoutItemType::kFolder);
        RODAK_CHECK_EQ(rodakos::ValidateHomeLayout(*dissolved.candidate),
                       rodakos::HomeLayoutValidationStatus::kOk);

        const auto converted = rodakos::HomeLayoutToDocument(*dissolved.candidate);
        RODAK_CHECK(converted.has_value());
        RODAK_CHECK_EQ(converted->overflow,
                       (std::vector<std::string>{"mid_app_93", "tail_a", "tail_b"}));

        const auto encoded = rodakos::EncodeHomeLayout(*dissolved.candidate);
        RODAK_CHECK_EQ(encoded.status, rodakos::HomeLayoutEncodeStatus::kOk);

        std::vector<std::string> all_visible = {"head_0", "head_1", "head_2"};
        for (size_t i = 0; i < 94; ++i) {
            all_visible.push_back("mid_app_" + std::to_string(i));
        }
        all_visible.push_back("tail_a");
        all_visible.push_back("tail_b");

        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", EncodeOrFail(layout));
        rodakos::HomeLayoutStore store;
        const auto loaded = store.Load(all_visible);
        RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kLoaded);
        HomeLayout candidate_to_save = *dissolved.candidate;
        candidate_to_save.revision = loaded.layout.revision;
        const auto saved = store.Save(candidate_to_save);
        RODAK_CHECK_EQ(saved.status, rodakos::HomeLayoutSaveStatus::kSaved);
        RODAK_CHECK(saved.layout.has_value());
        RODAK_CHECK_EQ(saved.layout->items.size(), size_t{99});
        RODAK_CHECK_EQ(saved.layout->items[97].id, std::string("tail_a"));
        RODAK_CHECK_EQ(saved.layout->items[98].id, std::string("tail_b"));
    }

    // NB2 (PlaceHomeBentoWidget availability): resolves availability from widget_registry.
    {
        PhoneAppRegistry app_registry;
        RegisterStandardModelTestApps(app_registry);
        rodakos::PhoneWidgetRegistry widget_registry;
        RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", "C",
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
            rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagClockProvider, 1000)));
        RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
            "music.player", "music", "Music", "M",
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
            rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagPsramOnly, 500)));
        // has_spiram = false -> clock.digital is kAvailable, music.player is kUnavailable.
        RODAK_CHECK(widget_registry.Finalize(app_registry, false));

        rodakos::HomeLayoutDocument doc;
        doc.pages.resize(1);

        auto psram_entry = rodakos::HomePageEntry::Widget(
            "music.player", "w_00000011", 0, 2, 1, {},
            rodakos::HomeWidgetAvailability::kAvailable);
        const auto placed_unavail =
            rodakos::PlaceHomeBentoWidget(doc, psram_entry, 0, &widget_registry);
        RODAK_CHECK_EQ(placed_unavail.status, rodakos::HomeBentoEditStatus::kApplied);
        RODAK_CHECK_EQ(placed_unavail.candidate->pages[0].entries[0].availability,
                       rodakos::HomeWidgetAvailability::kUnavailable);

        auto avail_entry = rodakos::HomePageEntry::Widget(
            "clock.digital", "w_00000012", 4, 2, 1, {},
            rodakos::HomeWidgetAvailability::kUnavailable);
        const auto placed_avail = rodakos::PlaceHomeBentoWidget(
            *placed_unavail.candidate, avail_entry, 0, &widget_registry);
        RODAK_CHECK_EQ(placed_avail.status, rodakos::HomeBentoEditStatus::kApplied);
        RODAK_CHECK_EQ(placed_avail.candidate->pages[0].entries[1].availability,
                       rodakos::HomeWidgetAvailability::kAvailable);
    }

    // NB2 (Stage-B backfilled slot origin): MoveHomeBentoItem returns kForbiddenOrigin (not kItemNotFound).
    {
        rodakos::HomeLayoutDocument doc;
        doc.pages.resize(8);
        for (size_t p = 0; p < 7; ++p) {
            for (uint8_t c = 0; c < 12; ++c) {
                doc.pages[p].entries.push_back(rodakos::HomePageEntry::App(
                    "p" + std::to_string(p) + "_c" + std::to_string(c), c));
            }
        }
        // Leave 1 Stage-A hole on page 0 cell 11 so doc.overflow[0] is Stage-A backfilled,
        // while doc.overflow[1] is Stage-B backfilled into page 7 cell 10 when 2x1 widget folds!
        doc.pages[0].entries.pop_back();
        for (uint8_t c = 0; c < 10; ++c) {
            doc.pages[7].entries.push_back(
                rodakos::HomePageEntry::App("p7_c" + std::to_string(c), c));
        }
        doc.pages[7].entries.push_back(
            rodakos::HomePageEntry::Widget("clock.digital", "w_00000077", 10, 2, 1));
        doc.overflow = {"stage_a_app", "stage_b_app", "all_apps_tail"};

        const auto proj = rodakos::ProjectHomeLayoutDocument(doc);
        RODAK_CHECK_EQ(proj.stage_a_backfilled_count, size_t{1});
        RODAK_CHECK_EQ(proj.stage_b_backfilled_count, size_t{1});

        const auto snapshot = doc;
        const auto move_stage_b = rodakos::MoveHomeBentoItem(
            doc, rodakos::HomeRootItemKey::App("stage_b_app"), 0, 0);
        RODAK_CHECK_EQ(move_stage_b.status, rodakos::HomeBentoEditStatus::kForbiddenOrigin);
        RODAK_CHECK_FALSE(move_stage_b.candidate.has_value());
        RODAK_CHECK_EQ(doc, snapshot);
    }
}

RODAK_TEST("ScanJsonString strict multi-byte UTF-8 validation and O(N) escape-aware TailContainsDecodedVKey") {
    rodakos::PhoneWidgetRegistry empty_widgets;

    // B1: Raw invalid UTF-8 bytes inside strings trigger syntax error + Rule 3① / Rule 3② Cat 3 P2 protection.
    const std::vector<std::string> invalid_utf8_fragments = {
        std::string("\x01", 1),
        std::string("\x1F", 1),
        std::string("\n", 1),
        std::string("\x80", 1),
        std::string("\xBF", 1),
        std::string("\xC0\xAF", 2),
        std::string("\xC1\xBF", 2),
        std::string("\xC2", 1),
        std::string("\xE0\x9F\x80", 3),
        std::string("\xED\xA0\x80", 3),
        std::string("\xED\xBF\xBF", 3),
        std::string("\xE5\xB7", 2),
        std::string("\xF0\x8F\x80\x80", 4),
        std::string("\xF4\x90\x80\x80", 4),
        std::string("\xF0\x9F\x94", 3),
        std::string("\xF5\x80\x80\x80", 4),
        std::string("\xFE", 1),
        std::string("\xFF", 1),
    };

    for (const auto& bad : invalid_utf8_fragments) {
        // Rule 3②: shallow invalid UTF-8 string followed by "v": in tail -> Cat 3 P2 kUnsafeToDecode.
        const std::string shallow_with_v_tail =
            "{\"v\":1,\"x\":\"" + bad + "\",\"child\":{\"v\":3}}";
        const auto scan_rule2 = rodakos::ScanRootSchemaVersion(shallow_with_v_tail);
        RODAK_CHECK_EQ(scan_rule2.category, rodakos::RootSchemaScanCategory::kUnconfirmedRoot);
        RODAK_CHECK_EQ(scan_rule2.status, rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
        RODAK_CHECK(scan_rule2.root_boundary_unreliable);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(shallow_with_v_tail).status,
                       rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
        RODAK_CHECK_EQ(rodakos::DecodeHomeLayout(shallow_with_v_tail).status,
                       rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);

        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", shallow_with_v_tail);
        rodakos::HomeLayoutStore store;
        const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
        RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kUnsafeToDecode);
        RODAK_CHECK_EQ(loaded.permission_tier,
                       rodakos::HomeLayoutPermissionTier::kP2ProtectedReadOnly);
        RODAK_CHECK_FALSE(store.write_allowed());
        RODAK_CHECK_FALSE(store.reset_allowed());
        rodakos::HomeLayoutDocument reset_doc =
            rodakos::MakeDefaultHomeLayoutDocument({"settings"}, empty_widgets);
        RODAK_CHECK_EQ(store.ResetDocument(reset_doc).status,
                       rodakos::HomeLayoutSaveStatus::kResetNotAllowed);
        RODAK_CHECK_EQ(rodakos_test::GetCommittedSetting("home", "layout"), shallow_with_v_tail);

        // Rule 3①: invalid UTF-8 inside depth > 8 -> Cat 3 P2 kUnsafeToDecode even without tail "v":.
        const std::string deep_bad =
            "{\"v\":1,\"x\":[[[[[[[[\"" + bad + "\"]]]]]]]]}";
        const auto scan_rule1 = rodakos::ScanRootSchemaVersion(deep_bad);
        RODAK_CHECK(scan_rule1.depth_exceeded_8);
        RODAK_CHECK(scan_rule1.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan_rule1.category, rodakos::RootSchemaScanCategory::kUnconfirmedRoot);
        RODAK_CHECK_EQ(scan_rule1.status, rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);

        // Negative-tail control: shallow invalid UTF-8 with NO subsequent "v": -> Cat 4 P4 kMalformed.
        const std::string shallow_no_v_tail =
            "{\"v\":1,\"items\":[{\"type\":\"app\",\"id\":\"" + bad + "\"}]}";
        const auto scan_cat4 = rodakos::ScanRootSchemaVersion(shallow_no_v_tail);
        RODAK_CHECK_FALSE(scan_cat4.root_boundary_unreliable);
        RODAK_CHECK(scan_cat4.syntax_error);
        RODAK_CHECK_EQ(scan_cat4.category,
                       rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
        RODAK_CHECK_EQ(scan_cat4.status, rodakos::HomeLayoutDecodeStatus::kMalformed);
    }

    // Truncated multi-byte UTF-8 directly at EOF (unclosed string).
    {
        const std::string truncated_eof = std::string("{\"v\":1,\"x\":\"\xE5\xB7", 14);
        const auto scan_eof = rodakos::ScanRootSchemaVersion(truncated_eof);
        RODAK_CHECK_FALSE(scan_eof.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan_eof.category,
                       rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
        RODAK_CHECK_EQ(scan_eof.status, rodakos::HomeLayoutDecodeStatus::kMalformed);
    }

    // Positive multi-byte UTF-8 control covering 2-byte, 3-byte (E0 A0, E5, ED 9F), and 4-byte (F0 90, F4 8F).
    {
        const std::string valid_utf8_name =
            "\xC3\xA9\xE0\xA0\x80\xE5\xB7\xA5\xED\x9F\xBF\xF0\x90\x80\x80\xF4\x8F\xBF\xBF";
        RODAK_CHECK_EQ(valid_utf8_name.size(), size_t{19});
        const std::string valid_v2 =
            "{\"v\":2,\"rev\":1,\"pages\":[[[\"f\",\"f_00000001\",\"" + valid_utf8_name +
            "\",0,[\"settings\"]]]]}";
        const auto scan_ok = rodakos::ScanRootSchemaVersion(valid_v2);
        RODAK_CHECK_EQ(scan_ok.category, rodakos::RootSchemaScanCategory::kKnownVersionSyntaxValid);
        RODAK_CHECK_EQ(scan_ok.status, rodakos::HomeLayoutDecodeStatus::kOk);
        const auto dec_ok = rodakos::DecodeHomeLayoutDocument(valid_v2);
        RODAK_CHECK_EQ(dec_ok.status, rodakos::HomeLayoutDecodeStatus::kOk);
        RODAK_CHECK_EQ(dec_ok.document.pages[0].entries[0].name, valid_utf8_name);
    }

    // B2: Escaped \" inside valid or malformed tail strings never falsely latches root_boundary_unreliable.
    {
        const std::string escaped_quote_tail = "{\"v\":1,\"items\":[@ ,{\"foo\\\"v\":0}]}";
        const auto scan = rodakos::ScanRootSchemaVersion(escaped_quote_tail);
        RODAK_CHECK_FALSE(scan.root_boundary_unreliable);
        RODAK_CHECK_EQ(scan.category, rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
        RODAK_CHECK_EQ(scan.status, rodakos::HomeLayoutDecodeStatus::kMalformed);

        rodakos_test::ResetSettingsState();
        rodakos_test::SetCommittedSetting("home", "layout", escaped_quote_tail);
        rodakos::HomeLayoutStore store;
        const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
        RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
        RODAK_CHECK_EQ(loaded.permission_tier,
                       rodakos::HomeLayoutPermissionTier::kP4DeterministicCorrupt);
        RODAK_CHECK_FALSE(store.write_allowed());
        RODAK_CHECK(store.reset_allowed());
        const auto reset_res = store.ResetDocument(
            rodakos::MakeDefaultHomeLayoutDocument({"settings"}, empty_widgets));
        RODAK_CHECK_EQ(reset_res.status, rodakos::HomeLayoutSaveStatus::kSaved);
    }

    // B1 & B2 quote-parity ambiguity and root-"v" token-termination vs object-grammar cases.
    {
        // Escaped \" or unclosed broken string without subsequent unescaped "v": remains Cat 4 P4 (Reset allowed).
        for (const std::string& no_v_token : {
                 std::string("{\"v\":1,\"items\":[\"bad\\q\\\"v\":0]}"),
                 std::string("{\"v\":1,\"items\":[@ ,{\"foo\\\"v\":0}]}"),
                 std::string("{\"v\":1,\"x\":[@,\\\"v\":0]}"),
                 std::string("{\"v\":1,\"x\":[@,\"\",\\\"v\":0]}"),
                 std::string("{\"v\":1,\"x\":\"\xFF\\"),
                 std::string("{\"v\":1,\"items\":[\"bad\\q\"]}"),
                 std::string("{\"v\":1,\"items\":[\"unclosed"),
                 std::string("{\"v\":1,\"x\":\"[[[[[[[[\\q\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q[[[[[[[[\\\"\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q[[[[[[[[\\\",\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q,[[[[[[[[\\\",\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q[[[[[[[[,\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q[[[[[[[[\" \"y\":1}"),
                 std::string("{\"v\":1,\"x\":\"\\q[[[[[[[[\""),
                 std::string("{\"v\":1,\"x\":\"\\q,[[[[[[[[\\\"\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q\\\"[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"a\",\"x\":\"[[[[[[[[\",\"z\":\"\\q\"}"),
                 std::string("{\"v\":1,\"x\":\"[[[[[[[["),
                 std::string("{\"v\":1,\"a:\":\",[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,,\"x\":\"[[[[[[[[\",\"z\":\"\\q\"}"),
                 std::string("{\"v\":1,@,\"x\":\"[[[[[[[[\",\"z\":\"\\q\"}"),
                 std::string("{\"v\":1 \"x\":\"[[[[[[[[\",\"z\":\"\\q\"}"),
                 std::string("{\"v\":1,\"x\":[@,\"[[[[[[[\",\"\\q\"]}"),
                 std::string("{\"v\":1,\"x\":[@,\",[[[[[[[\",\"\\q,\"]}"),
                 std::string("{\"v\":1,\"x\":[@,\",[[[[[[[\"],\"y\":\"unclosed"),
                 std::string("{\"v\":1,\"x\":[\"\\q,\",\"[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"\\q,\",\"a[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"\\q,\" @ ,\"a[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\" @ \"y\":\"[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":[0 \"[[[[[[[\",\"\\q\"]}"),
                 std::string("{\"v\":1,\"x\":[0 \"[[[[[[[\\q\"]}"),
                 std::string("{\"v\":1,\"x\":\"\\q\" \"y\":\",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q\" \"y,\":\",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":[\"\\q,\",\"@[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok\"\\q,0,\",[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok,\"\\q,0,\",[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok,\"\\q,0,\",[[[[[[[\",\"\\q,\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok\"@,0,\",[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok\"@,0,\",[[[[[[[\",\"\\q,\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok\"\\n,0,\",[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok\"\\\",0,\",[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok\"\xFF,0,\",[[[[[[[\"]}"),
                 std::string("{\"v\":1,\"x\":[\"ok,\"\xFF,0,\",[[[[[[[\",\"\\q,\"]}"),
                 std::string("{\"v\":1,\"x\":\"\\q\"\"y\":\",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q\",\":\":\",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q\",\"\":\",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\\ \"[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\\ \",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\\q \",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\\qfoo \",[[[[[[[[\"}"),
                 std::string("{\"v\":1,\"x\":\\ \"[[[[[[[[\",\"w\":\"unclosed"),
                 std::string("{\"v\":1,\"x\":\\ \",[[[[[[[[\",\"w\":\"unclosed"),
                 std::string("{\"v\":1,\"x\":[\"\\q\",\",[[[[[[[\",\"\\q\"]}"),
                 std::string("{\"v\":1,\"x\":[\"\\q,\",\",[[[[[[[\",\"\\q,\"]}"),
                 std::string("{\"v\":1,\"x\":[\"\\q\",\",[[[[[[[\",\"unclosed"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q\"]]]],\\n\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q\"]]]]\\n,\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q,\"]]]],\\n\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q,\"]]]]\\n,\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q\"]]]],\n\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q\"]]]]\n,\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q,\"]]]]\n,\"y\":[[[[]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[\"\\q,\"]]]]\n,\"y\":[[[[]]]],\"w\":\"unclosed"),
                 std::string("{\"v\":1,\"x\":{\"d\":\"\\q\\\":\"}\n,\"y\":[[[[[[[]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":{\"d\":\"\\q\\\":\"}\r,\"y\":[[[[[[[]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":{\"d\":\"\\q\\\":\"}\t,\"y\":[[[[[[[]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":{\"d\":\"\\q\\\",\"}\n,\"y\":[[[[[[[]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":{\"d\":\"\\q\\\",\"}\r,\"y\":[[[[[[[]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":{\"d\":\"\\q\\\",\"}\t,\"y\":[[[[[[[]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[\"\\q\\\",\"]\n,[[[[[[0]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[\"\\q\\\",\"]\r,[[[[[[0]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[\"\\q\\\",\"]\t,[[[[[[0]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[\"\\q,[]\\\",\"]\n,[[[[[[0]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[\"\\q,[]\\\",\"]\r,[[[[[[0]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[\"\\q,[]\\\",\"]\t,[[[[[[0]]]]]]]}"),
                 std::string("{\"v\":1,\"items\":[@ ,{\"a\":\"hello \\\"v\\\": 3 world\"}]}"),
                 std::string("{\"v\":1,\"items\":[\"hello \xFF \\\"v\\\": 3 world\"]}"),
                 std::string("{\n  \"v\": 2,\n  \"rev\": 1,\n  \"pages\": [\n"
                             "    [\n"
                             "      [\"f\", \"f_00000001\", \"Tools\", 0, [\"bad\\q\"]],\n"
                             "      [\"f\", \"f_00000002\", \"Tools\", 1, [\"ok1\"]]\n"
                             "    ],\n"
                             "    [\n"
                             "      [\"f\", \"f_00000003\", \"Tools\", 0, [\"ok2\"]],\n"
                             "      [\"f\", \"f_00000004\", \"Tools\", 1, [\"ok3\"]]\n"
                             "    ],\n"
                             "    [\n"
                             "      [\"f\", \"f_00000005\", \"Tools\", 0, [\"ok4\"]],\n"
                             "      [\"f\", \"f_00000006\", \"Tools\", 1, [\"ok5\"]]\n"
                             "    ]\n"
                             "  ]\n}"),
             }) {
            const auto scan = rodakos::ScanRootSchemaVersion(no_v_token);
            RODAK_CHECK_FALSE(scan.root_boundary_unreliable);
            RODAK_CHECK_EQ(scan.category,
                           rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
            RODAK_CHECK_EQ(scan.status, rodakos::HomeLayoutDecodeStatus::kMalformed);

            rodakos_test::ResetSettingsState();
            rodakos_test::SetCommittedSetting("home", "layout", no_v_token);
            rodakos::HomeLayoutStore store;
            const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
            RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
            RODAK_CHECK_EQ(loaded.permission_tier,
                           rodakos::HomeLayoutPermissionTier::kP4DeterministicCorrupt);
            RODAK_CHECK_FALSE(store.write_allowed());
            RODAK_CHECK(store.reset_allowed());
        }

        // Parity-ambiguous unescaped "v": (or "\u0076":) after a broken string or stray quote,
        // AND depth > 8 concealed inside inverted-parity quote spans, MUST latch Cat 3 P2 (Reset forbidden).
        for (const std::string& ambiguous_cat3 : {
                 std::string("{\"v\":1,\"x\":\"bad\\q, \"v\":3}"),
                 std::string("{\"v\":1,\"x\":\"a, \"v\":3}"),
                 std::string("{\"v\":1,\"x\":\"a, \"\\u0076\":3}"),
                 std::string("{\"v\":1,\"x\":\"bad\\q, \"\\u0076\" : 3}"),
                 std::string("{\"v\":1,\"x\":\"hel\xFFlo,\"v\":3}"),
                 std::string("{\"v\":1,\"nested\":{\"x\":\"\xFF\"foo\"},\"v\":3}"),
                 std::string("{\"v\":1,\"nested\":{\"x\":\"\xFF\"foo, \"v\":3}}"),
                 std::string("{\"v\":1,\"x\":\"\xFF\"v\":0}"),
                 std::string("{\"v\":1,\"x\":\"\\q\"v\":0}"),
                 std::string("{\"v\":1,\"items\":[\"\xFF\"v\":0]}"),
                 std::string("{\"v\":1,\"items\":[\"\\q\"v\":0]}"),
                 std::string("{\"v\":1,\"x\":\"\xFF\\\"\",\"v\":3}"),
                 std::string("{\"v\":1,\"x\":\"\xFF\\\\\"v\":3}"),
                 std::string("{\"v\":1,\"x\":\"\\u12\"v\":3}"),
                 std::string("{\"v\":1,\"x\":\"\\u\"v\":3}"),
                 std::string("{\"v\":1,\"x\":@ \" ,\"v\":3}"),
                 std::string("{\"v\":1,\"a\":@,\"x\":\"foo, \"v\":3}"),
                 std::string("{\"v\":1,\"items\":[\"bad\\q\\\"foo\",{\"\\u0076\" : 3}]}"),
                 std::string("{\"v\":1,\"x\":\"\xFF\\\\\",\"child\":{\"v\":3}}"),
                 std::string("{\"v\":1,\"x\":[@,\\\\\"v\":3]}"),
                 std::string("{\"v\":1 @\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1 \\q\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q\",\"y\":\"[\" @\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\" @ \"y\":\"[\" @\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":[[[[[[[\\[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q\" \"y\":{\"n\":0 @\",\"z\":[[[[[[[0]]]]]]]}}"),
                 std::string("{\"v\":1 @\",\":\":[[[[[[[[0}"),
                 std::string("{\"v\":1 \",\":\":[[[[[[[[0]]]]]]]],\"w\":0}"),
                 std::string("{\"v\":1,\"a\":\"\\q\", \"b\":0 \",\":\":[[[[[[[[0]]]]]]]],\"w\":0\"}"),
                 std::string("{\"v\":1,\"a\":\"\\q,\":\":[[[[[[[[0]]]]]]]],\"w\":0\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q\" \" ,\":\":[[[[[[[[0]]]]]]]],\"w\":0}"),
                 std::string("{\"v\":1 @\",\"z\":[[[[[[[[0,\"w\":0\",\"u\":\"\\q\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\", \"z:[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\\uD800,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\\u000G,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\n,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\r,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\t,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\n,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\r,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\t,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"@,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"@foo,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\q,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\qfoo,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\u000G,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\uD800,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\u12,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\x41,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\n,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\\\,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\",\\q\"z\n:[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\\x41,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\\qfoo,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\xFF" "foo,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\\q\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\\q,foo\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\xFF\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"@}\n,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a \"y\":\"}\n,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"\\q,\"z\":[[[[[[[[0]]]]]]]]\"}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"\\q}\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"\xFF}\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":[\"a\"b]\",[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"foo@,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"a,\"y\":\"}\"foo\\q,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1 @\",\"x\":[0},\"z\":[[[[[[[0}"),
                 std::string("{\"v\":1 @\",\"x\":{\"a\":0],\"z\":[[[[[[[0}"),
                 std::string("{\"v\":1 @\",\"z\":\":\xFF[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"}\\\",\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"a\":[\"\xFF\\\",[[[[[[[[0]\"}"),
                 std::string("{\"v\":1,\"a\":[\"\\q:]\\\",[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"a\":[\"\\q:]\\\",[[[[[[\\[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"a\":[\"\\q\\\",[\"]\",[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"a\":[\"\\q\\\",\"]\",[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"a\":[\"\\q,]\\\",[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"a,\"z:\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"a,\":\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"a\",\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"u\":\"\\q\",\"x\":\"a,\":\":[[[[[[[[0]]]]]]]]\"}"),
                 std::string("{\"v\":1,\"x\":[\"a,\":\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"a\",z:\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"u\":\"\\q\",\"x\":\"a,\"z:\":[[[[[[[[0]]]]]]]]\"}"),
                 std::string("{\"v\":1,@,\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"a\":[{\"b\":\"\xFF, \"x\":\"}]\xFF, \"z\":[[[[[[[0}]}"),
                 std::string("{\"v\":1,\"x\":@\"}\",\"y\":0 @\",\"z\":[[[[[[[[0]]]]]]]],\"w\":0}"),
                 std::string("{\"v\":1,\"a\":\"\xFF,\"\":[[[[[[[[[0\"}"),
                 std::string("{\"v\":1 @\",\"z\":[[[[[[[[0,\"w\":\"x\"}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"]\\uD800,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"]\\uDC00,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"]\\u12,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"]\n,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"]\r,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"y\":\"]\t,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1 \" ,\"z\":[[[[[[[[0}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\" \"z\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\" @ \"z\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"\\q\" \"z\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":\"\\q,\"\"z\":[[[[[[[[0]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[[[[[\\q]]]]]]]]}"),
                 std::string("{\"v\":1,\"x\":[[[[[[[[\\\"]]]]]]]],\"v\":3}"),
                 std::string("{\"v\":1,\"x\":@,\"a\":\"\xFF,\"z\":[[[[[[[[[0"),
                 std::string("{\"v\":1,\"a\":\"\xFF,\"z\":[[[[[[[[[0\"}"),
                 std::string("{\"v\":1,\"a\":\"\xFF\\\", \"z\":[[[[[[[[[0\"}"),
                 std::string("{\"v\":1,\"a\":[{\"b\":\"\xFF\", \"x\":\"]]]\", \"z\":[[[[[[[0}]}"),
                 std::string("{\"v\":1,\"a\":[{\"b\":\"\xFF, \"x\":\"]]]\xFF, \"z\":[[[[[[[0}]}"),
                 std::string("{\"v\":1,\"a\":[{\"b\":[{\"c\":\"]]]]\xFF,\"z\":[[[[0}]}"),
             }) {
            const auto scan = rodakos::ScanRootSchemaVersion(ambiguous_cat3);
            RODAK_CHECK(scan.root_boundary_unreliable);
            RODAK_CHECK_EQ(scan.category, rodakos::RootSchemaScanCategory::kUnconfirmedRoot);
            RODAK_CHECK_EQ(scan.status, rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
            RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(ambiguous_cat3).status,
                           rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);

            rodakos_test::ResetSettingsState();
            rodakos_test::SetCommittedSetting("home", "layout", ambiguous_cat3);
            rodakos::HomeLayoutStore store;
            const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
            RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kUnsafeToDecode);
            RODAK_CHECK_EQ(loaded.permission_tier,
                           rodakos::HomeLayoutPermissionTier::kP2ProtectedReadOnly);
            RODAK_CHECK_FALSE(store.write_allowed());
            RODAK_CHECK_FALSE(store.reset_allowed());
        }

        // B2: Root "v" integer token termination vs object grammar (EOF truncation / missing comma).
        // 1) Known v in {1, 2} with valid integer boundary + EOF or missing comma -> Cat 4 P4 (Reset allowed).
        for (const auto& [malformed_known_v, expected_ver] :
             std::vector<std::pair<std::string, uint32_t>>{
                 {"{\"v\":2", 2u},
                 {"{\"v\":2 ", 2u},
                 {"{\"v\":2 @}", 2u},
                 {"{\"v\":1 \"items\":[]}", 1u},
             }) {
            const auto scan = rodakos::ScanRootSchemaVersion(malformed_known_v);
            RODAK_CHECK_EQ(scan.category,
                           rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
            RODAK_CHECK_EQ(scan.status, rodakos::HomeLayoutDecodeStatus::kMalformed);
            RODAK_CHECK_EQ(scan.version, expected_ver);

            rodakos_test::ResetSettingsState();
            rodakos_test::SetCommittedSetting("home", "layout", malformed_known_v);
            rodakos::HomeLayoutStore store;
            const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
            RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kCorrupt);
            RODAK_CHECK_EQ(loaded.permission_tier,
                           rodakos::HomeLayoutPermissionTier::kP4DeterministicCorrupt);
            RODAK_CHECK_FALSE(store.write_allowed());
            RODAK_CHECK(store.reset_allowed());
        }

        // 2) Unsupported / overflowed root "v" with EOF or missing comma -> Cat 1 P2 (Reset forbidden).
        for (const auto& [unsupported_v, expected_ver, expected_ovf] :
             std::vector<std::tuple<std::string, uint32_t, bool>>{
                 {"{\"v\":0", 0u, false},
                 {"{\"v\":3", 3u, false},
                 {"{\"v\":3 ", 3u, false},
                 {"{\"v\":3 @}", 3u, false},
                 {"{\"v\":4294967296", 0u, true},
                 {"{\"v\":4294967296 \"x\":0}", 0u, true},
                 {"{\"v\":1.5,\"v\":3}", 3u, false},
                 {"{\"v\":1,\"v\":3", 3u, false},
             }) {
            const auto scan = rodakos::ScanRootSchemaVersion(unsupported_v);
            RODAK_CHECK_EQ(scan.category, rodakos::RootSchemaScanCategory::kUnsupportedVersion);
            RODAK_CHECK_EQ(scan.status, rodakos::HomeLayoutDecodeStatus::kUnsupportedVersion);
            RODAK_CHECK_EQ(scan.version, expected_ver);
            RODAK_CHECK_EQ(scan.version_overflow, expected_ovf);

            rodakos_test::ResetSettingsState();
            rodakos_test::SetCommittedSetting("home", "layout", unsupported_v);
            rodakos::HomeLayoutStore store;
            const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
            RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kUnsupportedVersion);
            RODAK_CHECK_EQ(loaded.permission_tier,
                           rodakos::HomeLayoutPermissionTier::kP2ProtectedReadOnly);
            RODAK_CHECK_FALSE(store.write_allowed());
            RODAK_CHECK_FALSE(store.reset_allowed());
        }

        // 3) Duplicate root "v" at EOF / missing comma or glued non-delimiter tokens -> P2 kUnsafeToDecode.
        {
            const auto dup_eof = rodakos::ScanRootSchemaVersion("{\"v\":1,\"v\":2");
            RODAK_CHECK_EQ(dup_eof.category, rodakos::RootSchemaScanCategory::kInvalidRootVersion);
            RODAK_CHECK_EQ(dup_eof.status, rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
            RODAK_CHECK_EQ(dup_eof.root_v_count, size_t{2});

            const auto missing_comma_v = rodakos::ScanRootSchemaVersion("{\"v\":1 \"v\":1}");
            RODAK_CHECK_EQ(missing_comma_v.category,
                           rodakos::RootSchemaScanCategory::kUnconfirmedRoot);
            RODAK_CHECK_EQ(missing_comma_v.status, rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
            RODAK_CHECK(missing_comma_v.root_boundary_unreliable);

            for (const std::string& glued_or_bad_v : {
                     std::string("{\"v\":1,\"v\":2"),
                     std::string("{\"v\":1 \"v\":1}"),
                     std::string("{\"v\":3abc}"),
                     std::string("{\"v\":1]}"),
                     std::string("{\"v\":1\"v\":3}"),
                     std::string("{\"v\":1.5 "),
                 }) {
                RODAK_CHECK_EQ(rodakos::DecodeHomeLayoutDocument(glued_or_bad_v).status,
                               rodakos::HomeLayoutDecodeStatus::kUnsafeToDecode);
                rodakos_test::ResetSettingsState();
                rodakos_test::SetCommittedSetting("home", "layout", glued_or_bad_v);
                rodakos::HomeLayoutStore store;
                const auto loaded = store.LoadDocument({"settings"}, empty_widgets);
                RODAK_CHECK_EQ(loaded.status, rodakos::HomeLayoutLoadStatus::kUnsafeToDecode);
                RODAK_CHECK_FALSE(store.write_allowed());
                RODAK_CHECK_FALSE(store.reset_allowed());
            }

            const auto trailing_comma = rodakos::ScanRootSchemaVersion("{\"v\":1,");
            RODAK_CHECK_EQ(trailing_comma.category,
                           rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
            RODAK_CHECK_EQ(trailing_comma.status, rodakos::HomeLayoutDecodeStatus::kMalformed);
        }
    }

    // B2 linear-time O(N) verification on 3015 B & 3016 B repeated \" strings.
    {
        std::string repeated_valid = "{\"v\":1,\"x\":@\"";
        repeated_valid.reserve(3020);
        for (int i = 0; i < 1500; ++i) {
            repeated_valid += "\\\"";
        }
        std::string repeated_bad_tail = repeated_valid + "\xFF\"}";
        repeated_valid += "\"}";
        RODAK_CHECK_EQ(repeated_valid.size(), size_t{3015});
        RODAK_CHECK_EQ(repeated_bad_tail.size(), size_t{3016});

        std::string repeated_lf = "{\"v\":1,\"x\":\"\"@";
        repeated_lf.append(3000, '\n');
        repeated_lf += "\\q}";

        const auto t0 = std::chrono::steady_clock::now();
        for (int iter = 0; iter < 200; ++iter) {
            const auto s1 = rodakos::ScanRootSchemaVersion(repeated_valid);
            RODAK_CHECK_FALSE(s1.root_boundary_unreliable);
            RODAK_CHECK_EQ(s1.category, rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
            const auto s2 = rodakos::ScanRootSchemaVersion(repeated_bad_tail);
            RODAK_CHECK_FALSE(s2.root_boundary_unreliable);
            RODAK_CHECK_EQ(s2.category, rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
            const auto s3 = rodakos::ScanRootSchemaVersion(repeated_lf);
            RODAK_CHECK_FALSE(s3.root_boundary_unreliable);
            RODAK_CHECK_EQ(s3.category, rodakos::RootSchemaScanCategory::kKnownVersionSyntaxError);
        }
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
        RODAK_CHECK(elapsed_ms < 1000);
    }
}

RODAK_TEST("PersistDocument normalizes widget availability and over-budget reconcile preserves PhoneAppRegistry order") {
    // Polish 2: SaveDocument and ResetDocument normalize entry.availability against widget_registry_.
    {
        PhoneAppRegistry app_registry;
        RegisterStandardModelTestApps(app_registry);
        rodakos::PhoneWidgetRegistry widget_registry;
        RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
            "clock.digital", "clock", "Clock", "C",
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
            rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagClockProvider, 1000)));
        RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
            "music.player", "music", "Music", "M",
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
            rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagPsramOnly, 500)));
        // has_spiram = false -> clock.digital is kAvailable, music.player is kUnavailable.
        RODAK_CHECK(widget_registry.Finalize(app_registry, false));

        rodakos_test::ResetSettingsState();
        rodakos::HomeLayoutStore store;
        const auto initial = store.LoadDocument({"settings"}, widget_registry);
        RODAK_CHECK_EQ(initial.status, rodakos::HomeLayoutLoadStatus::kMissing);

        rodakos::HomeLayoutDocument candidate;
        candidate.version = rodakos::kHomeLayoutSchemaVersionV2;
        candidate.revision = 0;
        candidate.pages.resize(1);
        // Intentionally pass inverted availability flags to SaveDocument.
        candidate.pages[0].entries.push_back(rodakos::HomePageEntry::Widget(
            "clock.digital", "w_00000021", 0, 2, 1, {},
            rodakos::HomeWidgetAvailability::kUnavailable));
        candidate.pages[0].entries.push_back(rodakos::HomePageEntry::Widget(
            "music.player", "w_00000022", 4, 2, 1, {},
            rodakos::HomeWidgetAvailability::kAvailable));
        candidate.pages[0].entries.push_back(rodakos::HomePageEntry::Widget(
            "unregistered.widget", "w_00000023", 8, 2, 1, {},
            rodakos::HomeWidgetAvailability::kAvailable));
        candidate.pages[0].entries.push_back(rodakos::HomePageEntry::App("settings", 10));

        const auto saved = store.SaveDocument(candidate);
        RODAK_CHECK_EQ(saved.status, rodakos::HomeLayoutSaveStatus::kSaved);
        RODAK_CHECK(saved.document.has_value());
        RODAK_CHECK_EQ(saved.document->pages[0].entries[0].availability,
                       rodakos::HomeWidgetAvailability::kAvailable);
        RODAK_CHECK_EQ(saved.document->pages[0].entries[1].availability,
                       rodakos::HomeWidgetAvailability::kUnavailable);
        RODAK_CHECK_EQ(saved.document->pages[0].entries[2].availability,
                       rodakos::HomeWidgetAvailability::kUnavailable);

        rodakos::HomeLayoutDocument reset_candidate = candidate;
        reset_candidate.revision = 0;
        const auto reset_res = store.ResetDocument(reset_candidate);
        RODAK_CHECK_EQ(reset_res.status, rodakos::HomeLayoutSaveStatus::kSaved);
        RODAK_CHECK(reset_res.document.has_value());
        RODAK_CHECK_EQ(reset_res.document->pages[0].entries[0].availability,
                       rodakos::HomeWidgetAvailability::kAvailable);
        RODAK_CHECK_EQ(reset_res.document->pages[0].entries[1].availability,
                       rodakos::HomeWidgetAvailability::kUnavailable);
        RODAK_CHECK_EQ(reset_res.document->pages[0].entries[2].availability,
                       rodakos::HomeWidgetAvailability::kUnavailable);

        rodakos::HomeLayoutStore reload_store;
        const auto reloaded = reload_store.LoadDocument({"settings"}, widget_registry);
        RODAK_CHECK_EQ(reloaded.status, rodakos::HomeLayoutLoadStatus::kLoaded);
        RODAK_CHECK_FALSE(reloaded.reconciled);
        RODAK_CHECK_EQ(reloaded.document, *reset_res.document);
    }

    // Polish 3: Once reconciled_over_budget latches in ReconcileHomeLayoutFromV1 and
    // ReconcileHomeLayoutDocument, subsequent short new apps do NOT leapfrog into persisted doc.
    {
        rodakos::PhoneWidgetRegistry empty_widgets;
        std::vector<std::string> base_apps;
        HomeLayout v1_saved;
        v1_saved.version = rodakos::kHomeLayoutSchemaVersionV1;
        v1_saved.revision = 5;

        // Build 88 23-char apps so v:2 encoded bytes at UINT32_MAX sit at 3056 B (16 B below 3072 B).
        for (size_t i = 0; i < 88; ++i) {
            char buf[32] = {};
            std::snprintf(buf, sizeof(buf), "near_budget_app_id_%04zu", i);
            base_apps.emplace_back(buf);
            v1_saved.items.push_back(HomeLayoutItem::App(base_apps.back()));
        }
        const auto base_v2_opt = rodakos::HomeLayoutToDocument(v1_saved);
        RODAK_CHECK(base_v2_opt.has_value());
        size_t base_bytes = 0;
        RODAK_CHECK(rodakos::ComputeHomeLayoutEncodedBytes(
            *base_v2_opt, std::numeric_limits<uint32_t>::max(), base_bytes));
        RODAK_CHECK_EQ(base_bytes, size_t{3056});
        RODAK_CHECK(rodakos::FitsSustainableBudget(*base_v2_opt));

        const std::string first_new_long = "new_first_long_app_exceeding_3072_budget";
        const std::string second_new_short = "z";
        std::vector<std::string> visible_with_new = base_apps;
        visible_with_new.push_back(first_new_long);
        visible_with_new.push_back(second_new_short);

        // Verify that "z" ALONE would have fit (3068 B <= 3072 B), proving the latch prevents leapfrogging.
        {
            rodakos::HomeLayoutDocument z_only = *base_v2_opt;
            z_only.pages[7].entries.push_back(rodakos::HomePageEntry::App(second_new_short, 4));
            RODAK_CHECK(rodakos::FitsSustainableBudget(z_only));
        }

        const auto rec_v1 =
            rodakos::ReconcileHomeLayoutFromV1(v1_saved, visible_with_new, empty_widgets);
        RODAK_CHECK(rec_v1.reconciled_over_budget);
        RODAK_CHECK_EQ(rec_v1.ephemeral_overflow_apps,
                       (std::vector<std::string>{first_new_long, second_new_short}));
        RODAK_CHECK_EQ(rec_v1.document.pages[7].entries.size(), size_t{4});
        RODAK_CHECK(rec_v1.document.overflow.empty());

        const auto rec_v2 =
            rodakos::ReconcileHomeLayoutDocument(*base_v2_opt, visible_with_new, empty_widgets);
        RODAK_CHECK(rec_v2.reconciled_over_budget);
        RODAK_CHECK_EQ(rec_v2.ephemeral_overflow_apps,
                       (std::vector<std::string>{first_new_long, second_new_short}));
        RODAK_CHECK_EQ(rec_v2.document.pages[7].entries.size(), size_t{4});
        RODAK_CHECK(rec_v2.document.overflow.empty());
    }
}

RODAK_TEST("ResizeHomeBentoWidget and RemoveHomeBentoWidget enforce bounds, masks, origins, and Stage-A materialization") {
    PhoneAppRegistry app_registry;
    RegisterStandardModelTestApps(app_registry);
    rodakos::PhoneWidgetRegistry widget_registry;
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "smart.light", "smart", "Light", "L",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k1x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1),
        rodakos::PhoneWidgetSpan::k1x1, 2, rodakos::kWidgetFlagNone, 0)));
    RODAK_CHECK(widget_registry.Register(rodakos::PhoneWidgetDescriptor::MakeForModelTest(
        "dak.companion", "assistant", "Companion", "D",
        static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x1) |
            static_cast<uint8_t>(rodakos::PhoneWidgetSpan::k2x2),
        rodakos::PhoneWidgetSpan::k2x1, 1, rodakos::kWidgetFlagAnimated, 500)));
    RODAK_CHECK(widget_registry.Finalize(app_registry, true));

    // 1) ResizeHomeBentoWidget: valid transitions, Stage-A backfill materialization, and error branches.
    {
        rodakos::HomeLayoutDocument doc;
        doc.pages.resize(1);
        doc.pages[0].entries.push_back(
            rodakos::HomePageEntry::Widget("smart.light", "w_00000001", 0, 1, 1));
        doc.pages[0].entries.push_back(
            rodakos::HomePageEntry::Widget("dak.companion", "w_00000002", 4, 2, 1));
        doc.pages[0].entries.push_back(
            rodakos::HomePageEntry::Widget("smart.light", "w_00000003", 3, 1, 1));
        // Stage-A backfill will fill cell 1 with "backfilled_app".
        doc.overflow = {"backfilled_app"};

        // Overlap against Stage-A backfilled app at cell 1 rolls back cleanly without mutating doc!
        const auto snapshot = doc;
        const auto overlap_backfill = rodakos::ResizeHomeBentoWidget(
            doc, "w_00000001", 2, 1, &widget_registry);
        RODAK_CHECK_EQ(overlap_backfill.status, rodakos::HomeBentoEditStatus::kCellOverlap);
        RODAK_CHECK_FALSE(overlap_backfill.candidate.has_value());
        RODAK_CHECK_EQ(doc, snapshot);

        // Resize dak.companion at cell 4 from 2x1 -> 2x2 succeeds and materializes "backfilled_app" into cell 1!
        const auto resized_2x2 = rodakos::ResizeHomeBentoWidget(
            doc, "w_00000002", 2, 2, &widget_registry);
        RODAK_CHECK_EQ(resized_2x2.status, rodakos::HomeBentoEditStatus::kApplied);
        RODAK_CHECK(resized_2x2.candidate.has_value());
        RODAK_CHECK(resized_2x2.candidate->overflow.empty());
        bool found_materialized_cell1 = false;
        bool found_2x2 = false;
        for (const auto& entry : resized_2x2.candidate->pages[0].entries) {
            if (entry.type == rodakos::HomeLayoutItemType::kApp && entry.id == "backfilled_app" &&
                entry.cell == 1) {
                found_materialized_cell1 = true;
            }
            if (entry.type == rodakos::HomeLayoutItemType::kWidget && entry.iid == "w_00000002") {
                RODAK_CHECK_EQ(entry.width, uint8_t{2});
                RODAK_CHECK_EQ(entry.height, uint8_t{2});
                found_2x2 = true;
            }
        }
        RODAK_CHECK(found_materialized_cell1);
        RODAK_CHECK(found_2x2);

        // kNoChange on identical dimensions.
        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           *resized_2x2.candidate, "w_00000002", 2, 2, &widget_registry)
                           .status,
                       rodakos::HomeBentoEditStatus::kNoChange);

        // kInvalidRequest on invalid geometry (3x1) or span not in supported_spans (dak.companion -> 1x1).
        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           *resized_2x2.candidate, "w_00000002", 3, 1, &widget_registry)
                           .status,
                       rodakos::HomeBentoEditStatus::kInvalidRequest);
        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           *resized_2x2.candidate, "w_00000002", 1, 1, &widget_registry)
                           .status,
                       rodakos::HomeBentoEditStatus::kInvalidRequest);

        // kOutOfBounds when col 3 (cell 3) expands to 2x1.
        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           *resized_2x2.candidate, "w_00000003", 2, 1, &widget_registry)
                           .status,
                       rodakos::HomeBentoEditStatus::kOutOfBounds);

        // kItemNotFound, kForbiddenOrigin (ephemeral_overflow_apps), and kInvalidModel.
        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           *resized_2x2.candidate, "w_deadbeef", 2, 1, &widget_registry)
                           .status,
                       rodakos::HomeBentoEditStatus::kItemNotFound);
        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           *resized_2x2.candidate, "w_00000002", 2, 1, &widget_registry,
                           {"ephemeral_app"})
                           .status,
                       rodakos::HomeBentoEditStatus::kForbiddenOrigin);

        rodakos::HomeLayoutDocument invalid_doc = *resized_2x2.candidate;
        invalid_doc.version = 99;
        RODAK_CHECK_EQ(
            rodakos::ResizeHomeBentoWidget(invalid_doc, "w_00000002", 2, 1, &widget_registry).status,
            rodakos::HomeBentoEditStatus::kInvalidModel);
    }

    // Folded widget on page 7 covering cell 11 rejects ResizeHomeBentoWidget with kForbiddenOrigin.
    {
        rodakos::HomeLayoutDocument folded_doc;
        folded_doc.pages.resize(8);
        for (size_t p = 0; p < 7; ++p) {
            for (uint8_t c = 0; c < 12; ++c) {
                folded_doc.pages[p].entries.push_back(rodakos::HomePageEntry::App(
                    "fp" + std::to_string(p) + "_" + std::to_string(c), c));
            }
        }
        for (uint8_t c = 0; c < 11; ++c) {
            folded_doc.pages[7].entries.push_back(
                rodakos::HomePageEntry::App("fp7_" + std::to_string(c), c));
        }
        folded_doc.pages[7].entries.push_back(
            rodakos::HomePageEntry::Widget("smart.light", "w_00000088", 11, 1, 1));
        folded_doc.overflow = {"extra_overflow"};

        RODAK_CHECK_EQ(rodakos::ResizeHomeBentoWidget(
                           folded_doc, "w_00000088", 2, 1, &widget_registry)
                           .status,
                       rodakos::HomeBentoEditStatus::kForbiddenOrigin);
    }

    // 2) RemoveHomeBentoWidget: frees occupancy mask, materializes Stage-A backfill, removes unavailable widgets,
    //    and enforces error statuses without mutating input doc.
    {
        rodakos::HomeLayoutDocument doc;
        doc.pages.resize(1);
        doc.pages[0].entries.push_back(
            rodakos::HomePageEntry::Widget("dak.companion", "w_00000051", 0, 2, 2));
        doc.pages[0].entries.push_back(rodakos::HomePageEntry::Widget(
            "removed.trimmed", "w_00000052", 2, 2, 1, {},
            rodakos::HomeWidgetAvailability::kUnavailable));
        // Stage-A backfill fills cell 6 with "ovf_app".
        doc.overflow = {"ovf_app"};

        const auto snapshot = doc;
        RODAK_CHECK_EQ(
            rodakos::RemoveHomeBentoWidget(doc, "w_deadbeef", &widget_registry).status,
            rodakos::HomeBentoEditStatus::kItemNotFound);
        RODAK_CHECK_EQ(
            rodakos::RemoveHomeBentoWidget(doc, "w_00000051", &widget_registry, {"ephemeral"})
                .status,
            rodakos::HomeBentoEditStatus::kForbiddenOrigin);
        RODAK_CHECK_EQ(doc, snapshot);

        rodakos::HomeLayoutDocument invalid_doc = doc;
        invalid_doc.pages.clear();
        RODAK_CHECK_EQ(
            rodakos::RemoveHomeBentoWidget(invalid_doc, "w_00000051", &widget_registry).status,
            rodakos::HomeBentoEditStatus::kInvalidModel);

        // Remove 2x2 widget at cells {0,1,4,5} -> materializes "ovf_app" at cell 6 and frees {0,1,4,5}.
        const auto removed1 =
            rodakos::RemoveHomeBentoWidget(doc, "w_00000051", &widget_registry);
        RODAK_CHECK_EQ(removed1.status, rodakos::HomeBentoEditStatus::kApplied);
        RODAK_CHECK(removed1.candidate.has_value());
        RODAK_CHECK(removed1.candidate->overflow.empty());
        RODAK_CHECK_EQ(
            static_cast<unsigned>(removed1.candidate->pages[0].ComputeOccupiedMask() & 0x0033u),
            0u);

        // Freed cell 0 can now accept a newly placed widget, and kUnavailable widget can also be removed.
        const auto placed = rodakos::PlaceHomeBentoWidget(
            *removed1.candidate,
            rodakos::HomePageEntry::Widget("smart.light", "w_00000053", 0, 2, 1), 0,
            &widget_registry);
        RODAK_CHECK_EQ(placed.status, rodakos::HomeBentoEditStatus::kApplied);

        const auto removed_unavail =
            rodakos::RemoveHomeBentoWidget(*placed.candidate, "w_00000052", &widget_registry);
        RODAK_CHECK_EQ(removed_unavail.status, rodakos::HomeBentoEditStatus::kApplied);
        RODAK_CHECK_EQ(removed_unavail.candidate->pages[0].entries.size(), size_t{2});
    }
}
