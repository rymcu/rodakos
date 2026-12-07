#include "test_framework.h"
#include "phone_os/phone_app.h"
#include "phone_ui/image_library.h"
#include "rodakos_adapters/file_service.h"
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#define private public
#include "apps/file_manager/file_manager_app.h"
#undef private
#include "apps/sd_probe_slot.h"
#include "phone_os/phone_app_context.h"
#include "phone_os/phone_app_host.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_ui/phone_ui.h"
#include "settings.h"
#include "freertos/task.h"
#include <src/others/test/lv_test.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using rodakos::FileEntry;
using rodakos::ImageLibrary::ImageLoadStatus;
int live_images = 0;
int attached_on_release = 0;
lv_obj_t* image_target = nullptr;
bool bad_descriptor = false;
bool reject_async = false;
bool reject_next_timer = false;
ImageLoadStatus image_status = ImageLoadStatus::kLoaded;
std::vector<std::string> image_requests;

class TestImage final : public rodakos::LvglImage {
public:
    TestImage() {
        ++live_images;
        descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        descriptor.header.cf = LV_COLOR_FORMAT_RGB565;
        descriptor.header.w = bad_descriptor ? 0 : 2;
        descriptor.header.h = 2;
        descriptor.header.stride = 4;
        descriptor.data_size = sizeof(pixels);
        descriptor.data = reinterpret_cast<const uint8_t*>(pixels.data());
    }
    ~TestImage() override {
        if (image_target != nullptr && lv_obj_is_valid(image_target) &&
            lv_image_get_src(image_target) == &descriptor) ++attached_on_release;
        --live_images;
    }
    const lv_image_dsc_t* GetImageDescriptor() const override { return &descriptor; }
private:
    std::array<uint16_t, 4> pixels{0xf800, 0x07e0, 0x001f, 0xffff};
    lv_image_dsc_t descriptor{};
};
}

// The UI consumes this interface; decoder and filesystem correctness have separate tests.
namespace rodakos::ImageLibrary {
bool IsSupportedImage(const std::string& path) { return path.ends_with(".jpg"); }
ImageLoadResult LoadImageForDisplayDetailed(const std::string& path) {
    image_requests.push_back(path);
    if (image_status != ImageLoadStatus::kLoaded) return {image_status, {}};
    return {image_status, std::make_shared<TestImage>()};
}
const char* ImageLoadErrorText(ImageLoadStatus status) {
    switch (status) {
        case ImageLoadStatus::kUnsupported: return "不支持这种图片格式";
        case ImageLoadStatus::kReadFailed: return "无法读取这张图片";
        case ImageLoadStatus::kInsufficientMemory: return "图片太大，内存不够";
        default: return "文件已损坏";
    }
}
}

extern "C" lv_result_t __real_lv_async_call(lv_async_cb_t, void*);
extern "C" lv_result_t __wrap_lv_async_call(lv_async_cb_t callback, void* data) {
    return reject_async ? LV_RESULT_INVALID : __real_lv_async_call(callback, data);
}
extern "C" lv_timer_t* __real_lv_timer_create(lv_timer_cb_t, uint32_t, void*);
extern "C" lv_timer_t* __wrap_lv_timer_create(lv_timer_cb_t callback, uint32_t period, void* data) {
    if (reject_next_timer) {
        reject_next_timer = false;
        return nullptr;
    }
    return __real_lv_timer_create(callback, period, data);
}

namespace {
struct Directory {
    std::vector<FileEntry> entries;
    bool fail = false;
    int error = EIO;
};
class Files final : public rodakos::FileService {
public:
    bool mounted = true;
    bool mount_succeeds = true;
    bool leave_errno = false;
    int writes = 0;
    int mounts = 0;
    bool capacity_known = true;
    // Read on the probe worker's thread.
    std::atomic<int> capacity_calls{0};
    sd_probe_test::ProbeGate gate;
    bool delete_succeeds = true;
    int delete_errno = EIO;
    std::vector<std::string> deletes;
    std::vector<std::string> reads;
    std::map<std::string, Directory> directories{{"/", {}}};
    // Production FileService takes one io_mutex_ in every call, and a probe holds it across
    // f_getfree. A task waits for it as on the device; the LVGL thread must never find it taken.
    // Rather than hang the suite there, such a call counts here and fails as if the card were gone.
    mutable std::recursive_mutex io_mutex;
    mutable std::atomic<int> lvgl_card_waits{0};
    bool LockIo(std::unique_lock<std::recursive_mutex>& lock) const {
        if (sd_probe_test::current_task != 0) {
            lock = std::unique_lock<std::recursive_mutex>(io_mutex);
            return true;
        }
        lock = std::unique_lock<std::recursive_mutex>(io_mutex, std::try_to_lock);
        if (lock.owns_lock()) return true;
        ++lvgl_card_waits;
        return false;
    }
    bool Init() override {
        std::unique_lock<std::recursive_mutex> lock;
        if (!LockIo(lock)) return false;
        ++mounts;
        mounted = mount_succeeds;
        return mounted;
    }
    void Deinit() override { mounted = false; }
    bool IsMounted() const override {
        std::unique_lock<std::recursive_mutex> lock;
        return LockIo(lock) && mounted;
    }
    const char* GetMountPoint() const override { return "/sdcard"; }
    FileSystemType GetFileSystemType() const override { return FileSystemType::FATFS; }
    MediumType GetMediumType() const override { return MediumType::SDCard; }
    bool GetCapacity(Capacity& capacity) override {
        std::unique_lock<std::recursive_mutex> lock;
        if (!LockIo(lock)) return false;
        ++capacity_calls;
        gate.Enter();
        if (!capacity_known) return false;
        capacity = {29700ULL * 1024 * 1024, 8300ULL * 1024 * 1024, 21400ULL * 1024 * 1024};
        return true;
    }
    bool ListDirectory(const std::string& path, std::vector<FileEntry>& entries) override {
        std::unique_lock<std::recursive_mutex> lock;
        if (!LockIo(lock)) { errno = EBUSY; return false; }
        reads.push_back(path);
        const auto it = directories.find(path);
        if (it == directories.end()) { errno = ENOENT; return false; }
        entries = it->second.entries;
        if (!leave_errno) errno = it->second.error;
        return !it->second.fail;
    }
    bool ReadFile(const std::string&, std::vector<uint8_t>&) override { return false; }
    bool WriteFile(const std::string&, const std::vector<uint8_t>&, bool) override { ++writes; return false; }
    bool DeleteFile(const std::string& path) override {
        std::unique_lock<std::recursive_mutex> lock;
        if (!LockIo(lock)) { errno = EBUSY; return false; }
        ++writes;
        deletes.push_back(path);
        if (!delete_succeeds) { errno = delete_errno; return false; }
        for (auto& [dir, listing] : directories) {
            auto& entries = listing.entries;
            for (auto it = entries.begin(); it != entries.end(); ++it) {
                if ((dir == "/" ? "/" : dir + "/") + it->name == path) { entries.erase(it); return true; }
            }
        }
        return true;
    }
    bool DeleteDirectory(const std::string&) override { ++writes; return false; }
    bool CreateDirectory(const std::string&) override { ++writes; return false; }
    bool Rename(const std::string&, const std::string&) override { ++writes; return false; }
    bool Exists(const std::string&) override { return true; }
    size_t GetFileSize(const std::string&) override { return 0; }
};
FileEntry Entry(const char* name, const char* path, bool directory = false) {
    return {name, path, directory, 123, 0};
}
void Pump(uint32_t time = 50) {
    lv_test_wait(time);
    lv_obj_update_layout(lv_screen_active());
}
lv_obj_t* FindText(lv_obj_t* root, const std::string& text) {
    if (root == nullptr || lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN)) return nullptr;
    if (lv_obj_check_type(root, &lv_label_class) && text == lv_label_get_text(root)) return root;
    for (uint32_t i = 0; i < lv_obj_get_child_count(root); ++i) {
        if (auto* match = FindText(lv_obj_get_child(root, i), text)) return match;
    }
    return nullptr;
}
void Screenshot(const char* name) {
    Pump(20);
    const auto* buffer = lv_display_get_buf_active(lv_display_get_default());
    RODAK_CHECK_EQ(buffer->header.cf, LV_COLOR_FORMAT_XRGB8888);
    std::ofstream out(name, std::ios::binary);
    out << "P6\n320 240\n255\n";
    for (int y = 0; y < 240; ++y) {
        for (int x = 0; x < 320; ++x) {
            const auto* pixel = buffer->data + y * buffer->header.stride + x * 4;
            const char rgb[] = {static_cast<char>(pixel[2]), static_cast<char>(pixel[1]),
                                static_cast<char>(pixel[0])};
            out.write(rgb, 3);
        }
    }
}
struct Fixture {
    Files files;
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    PhoneAppHost host;
    PhoneAppDescriptor descriptor;
    Fixture() {
        image_status = ImageLoadStatus::kLoaded;
        image_requests.clear();
        bad_descriptor = false;
        reject_async = false;
        image_target = nullptr;
        attached_on_release = 0;
        reject_next_timer = false;
        sd_probe_test::ResetTaskCounts();
        services.SetFileService(&files);
        descriptor.id = "files";
        descriptor.title = "Files";
        descriptor.create = [] { return std::make_unique<FileManagerApp>(); };
    }
    ~Fixture() {
        host.CloseCurrent();
        image_target = nullptr;
        // A worker left without a request parks, and the reaper frees it before the next case.
        files.gate.Unblock();
        sd_probe_test::ReleaseSuspend();
        sd_probe_test::RunTask();
        sd_probe_test::SwitchParkedTcbs();
        Pump(2000);
        lv_obj_clean(lv_screen_active());
        lv_obj_clean(lv_layer_top());
    }
    FileManagerApp& app() { return *static_cast<FileManagerApp*>(host.current_app()); }
    void Create() { RODAK_CHECK(host.Launch(descriptor, context)); Pump(); }
    bool Has(const char* text) {
        lv_obj_update_layout(lv_screen_active());
        return FindText(app().root_, text) != nullptr || FindText(lv_layer_top(), text) != nullptr;
    }
    void Click(const char* text) {
        auto* label = FindText(app().root_, text);
        if (label == nullptr) label = FindText(lv_layer_top(), text);
        RODAK_CHECK(label != nullptr);
        lv_obj_send_event(lv_obj_get_parent(label), LV_EVENT_CLICKED, nullptr);
        Pump();
    }
    void Image() {
        files.directories["/"].entries = {Entry("photo.jpg", "/photo.jpg")};
        Create();
        Click("photo.jpg");
        image_target = app().preview_image_;
    }
};
constexpr const char* kProbeTask = "files_cap";
constexpr const char* kFree = "SD 卡 · 剩余 20.9 GB";
constexpr const char* kPlain = "SD 卡";
// Laid out first: a long-dot label not yet sized reads back as dots.
std::string StripText(FileManagerApp& app) {
    lv_obj_update_layout(lv_screen_active());
    return lv_label_get_text(app.strip_left_label_);
}
size_t TimerCount() {
    size_t count = 0;
    for (lv_timer_t* timer = lv_timer_get_next(nullptr); timer != nullptr; timer = lv_timer_get_next(timer)) {
        ++count;
    }
    return count;
}
// While a worker runs on another thread, this thread is the LVGL task and holds its lock to pump.
void LockedPump(PhoneUi& ui, uint32_t time = 50) { PhoneUiLock lock(ui); Pump(time); }
// True when deleting |task| hits the fake's premature-delete guard. The guard aborts, so the delete
// runs in a forked child, whose expected "premature delete" message appears in the log; the caller
// must have joined every worker thread.
bool DeleteAborts(TaskHandle_t task) {
    std::fflush(nullptr);
    const pid_t pid = fork();
    if (pid == 0) {
        vTaskDelete(task);
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return false;
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
// An instance held in fixed storage, so a new one can be built at exactly the old address.
struct PinnedApp {
    alignas(FileManagerApp) unsigned char storage[sizeof(FileManagerApp)];
    FileManagerApp* app = nullptr;
    FileManagerApp& Create(PhoneAppContext& context) {
        app = ::new (static_cast<void*>(storage)) FileManagerApp();
        RODAK_CHECK(app->OnCreate(context));
        return *app;
    }
    void Destroy() {
        if (app == nullptr) return;
        app->OnDestroy();
        app->~FileManagerApp();
        app = nullptr;
    }
    ~PinnedApp() { Destroy(); }
};
}

// Runs first among the cases that probe: the slot's lock is set up once, on the first request.
RODAK_TEST("capacity probe: the slot lock needs no allocation and is ready before the first worker") {
    Fixture f;
    // .ext_ram.bss starts zeroed, which is not an unlocked spinlock; the fake faults on using one.
    RODAK_CHECK_FALSE(rodakos_apps::g_sd_probe_gate.lock_ready);
    RODAK_CHECK_FALSE(rodakos_apps::SdCardBusy());
    const size_t idle_timers = TimerCount();
    f.Create();
    RODAK_CHECK(rodakos_apps::g_sd_probe_gate.lock_ready);
    RODAK_CHECK_EQ(rodakos_apps::g_sd_probe_gate.running, 0U);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    RODAK_CHECK_EQ(TimerCount(), idle_timers);
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
}

RODAK_TEST("first directory failure is persistent and never shown as an empty folder") {
    Fixture f;
    f.files.directories["/"].fail = true;
    f.Create();
    RODAK_CHECK(f.Has("无法读取目录"));
    RODAK_CHECK_FALSE(f.Has("空文件夹"));
    Pump(2200);
    RODAK_CHECK(f.Has("重试"));
    Screenshot("files-read-error.ppm");
    f.files.directories["/"].fail = false;
    f.Click("重试");
    RODAK_CHECK(f.Has("空文件夹"));
    RODAK_CHECK_FALSE(f.Has("无法读取目录"));
    RODAK_CHECK(f.Has("刷新"));
    RODAK_CHECK_EQ(f.files.writes, 0);
}

RODAK_TEST("missing storage service is distinct and can be registered before retry") {
    Fixture f;
    f.services.SetFileService(nullptr);
    f.Create();
    RODAK_CHECK(f.Has("存储服务不可用"));
    RODAK_CHECK_EQ(f.files.mounts, 0);
    f.services.SetFileService(&f.files);
    f.Click("重试");
    RODAK_CHECK(f.Has("空文件夹"));
}

RODAK_TEST("failed mount is retryable after card becomes available") {
    Fixture f;
    f.files.mounted = false;
    f.files.mount_succeeds = false;
    f.Create();
    RODAK_CHECK(f.Has("读不到 SD 卡"));
    RODAK_CHECK(f.files.reads.empty());
    f.files.mount_succeeds = true;
    f.Click("重试");
    RODAK_CHECK(f.Has("空文件夹"));
    RODAK_CHECK_EQ(f.files.mounts, 2);
}

RODAK_TEST("refresh failure removes stale and partially returned directory entries") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("old.txt", "/old.txt")};
    f.Create();
    RODAK_CHECK(f.Has("old.txt"));
    f.files.directories["/"].entries = {Entry("partial.txt", "/partial.txt")};
    f.files.directories["/"].fail = true;
    f.app().RefreshDirectory();
    Pump();
    RODAK_CHECK(f.Has("无法读取目录"));
    RODAK_CHECK_FALSE(f.Has("old.txt"));
    RODAK_CHECK_FALSE(f.Has("partial.txt"));
    f.app().OpenEntry(0);
    RODAK_CHECK(f.Has("无法读取目录"));
    f.files.directories["/"].fail = false;
    f.Click("重试");
    RODAK_CHECK(f.Has("partial.txt"));
}

RODAK_TEST("missing child keeps attempted path for retry and permits back to parent") {
    Fixture f;
    const char* directory_name = "System Volume Information";
    const std::string directory_path = std::string("/") + directory_name;
    f.files.directories["/"].entries = {Entry(directory_name, directory_path.c_str(), true)};
    f.Create();
    auto* item = lv_obj_get_child(f.app().list_container_, 0);
    auto* name = lv_obj_get_child(item, 1);
    lv_area_t name_area, item_area;
    lv_obj_get_coords(name, &name_area);
    lv_obj_get_coords(item, &item_area);
    RODAK_CHECK_EQ(lv_area_get_height(&item_area), 40);
    RODAK_CHECK_EQ(lv_area_get_height(&name_area),
                   lv_font_get_line_height(lv_obj_get_style_text_font(name, 0)));
    RODAK_CHECK(name_area.y1 >= item_area.y1 && name_area.y2 <= item_area.y2);
    RODAK_CHECK(name_area.x2 < 290);
    Screenshot("files-long-directory.ppm");
    lv_obj_send_event(item, LV_EVENT_CLICKED, nullptr); Pump();
    RODAK_CHECK(f.Has("目录不存在"));
    RODAK_CHECK(f.Has(directory_path.c_str()));
    f.files.directories[directory_path] = {{Entry("inside.txt", (directory_path + "/inside.txt").c_str())}};
    f.Click("重试");
    RODAK_CHECK(f.Has("inside.txt"));
    RODAK_CHECK_EQ(f.files.reads.back(), directory_path);
    f.app().NavigateBack();
    RODAK_CHECK_EQ(f.app().entries_.front().name, std::string(directory_name));
    f.files.directories.erase(directory_path);
    lv_obj_send_event(lv_obj_get_child(f.app().list_container_, 0), LV_EVENT_CLICKED, nullptr); Pump();
    f.app().NavigateBack();
    RODAK_CHECK_EQ(f.app().entries_.front().name, std::string(directory_name));
}

RODAK_TEST("errno from an earlier operation cannot misclassify an unspecified failure") {
    Fixture f;
    f.files.directories["/"].fail = true;
    f.files.leave_errno = true;
    errno = ENOENT;
    f.Create();
    RODAK_CHECK(f.Has("无法读取目录"));
    RODAK_CHECK_FALSE(f.Has("目录不存在"));
}

RODAK_TEST("ENOTDIR and ENODEV remain distinct from generic I/O failure") {
    Fixture f;
    f.files.directories["/"].fail = true;
    f.files.directories["/"].error = ENOTDIR;
    f.Create();
    RODAK_CHECK(f.Has("目录不存在"));
    f.files.directories["/"].error = ENODEV;
    f.Click("重试");
    RODAK_CHECK(f.Has("读不到 SD 卡"));
    f.files.directories["/"].error = EIO;
    f.Click("重试");
    RODAK_CHECK(f.Has("无法读取目录"));
}

RODAK_TEST("preview failure releases the former image and retries the original file") {
    Fixture f;
    f.Image();
    RODAK_CHECK_EQ(live_images, 1);
    image_status = ImageLoadStatus::kReadFailed;
    f.app().ShowImagePreview(Entry("next.jpg", "/next.jpg"));
    Pump();
    RODAK_CHECK(f.Has("无法读取这张图片"));
    RODAK_CHECK_EQ(live_images, 0);
    RODAK_CHECK_EQ(attached_on_release, 0);
    RODAK_CHECK(lv_image_get_src(f.app().preview_image_) == nullptr);
    Screenshot("files-preview-error.ppm");
    image_status = ImageLoadStatus::kLoaded;
    f.Click("重试");
    RODAK_CHECK_EQ(image_requests.back(), "/next.jpg");
    RODAK_CHECK_EQ(live_images, 1);
    RODAK_CHECK_FALSE(f.Has("重试"));
    f.app().NavigateBack();
    RODAK_CHECK_EQ(live_images, 0);
    RODAK_CHECK_EQ(attached_on_release, 0);
}

RODAK_TEST("unsupported and allocation failures retain a usable preview retry") {
    Fixture f;
    image_status = ImageLoadStatus::kUnsupported;
    f.Image();
    RODAK_CHECK(f.Has("不支持这种图片格式"));
    image_status = ImageLoadStatus::kInsufficientMemory;
    f.Click("重试");
    RODAK_CHECK(f.Has("图片太大，内存不够"));
    image_status = ImageLoadStatus::kDecodeFailed;
    f.Click("重试");
    RODAK_CHECK(f.Has("文件已损坏"));
    image_status = ImageLoadStatus::kLoaded;
    f.Click("重试");
    RODAK_CHECK_EQ(live_images, 1);
}

RODAK_TEST("decoder rejecting the loaded descriptor does not keep an invalid image") {
    Fixture f;
    bad_descriptor = true;
    f.Image();
    RODAK_CHECK(f.Has("文件已损坏"));
    RODAK_CHECK_EQ(live_images, 0);
    bad_descriptor = false;
    f.Click("重试");
    RODAK_CHECK_EQ(live_images, 1);
}

RODAK_TEST("preview retry rechecks missing service and remounts storage") {
    Fixture f;
    f.Image();
    f.services.SetFileService(nullptr);
    f.app().ShowImagePreview(Entry("photo.jpg", "/photo.jpg"));
    RODAK_CHECK(f.Has("存储服务不可用"));
    f.services.SetFileService(&f.files);
    f.files.mounted = false;
    f.files.mount_succeeds = false;
    f.Click("重试");
    RODAK_CHECK(f.Has("读不到 SD 卡"));
    f.files.mount_succeeds = true;
    f.Click("重试");
    RODAK_CHECK_EQ(live_images, 1);
}

RODAK_TEST("refreshing from preview releases image even when directory access fails") {
    Fixture f;
    f.Image();
    f.files.directories["/"].fail = true;
    f.app().RefreshDirectory();
    RODAK_CHECK_EQ(live_images, 0);
    RODAK_CHECK_EQ(attached_on_release, 0);
    RODAK_CHECK(f.Has("无法读取目录"));
    RODAK_CHECK_FALSE(f.Has("photo.jpg"));
}

RODAK_TEST("closing a preview cancels deferred home and releases all images before recreation") {
    Fixture f;
    f.Image();
    for (int i = 0; i < 4; ++i) {
        f.app().NavigateHome();
        f.host.CloseCurrent();
        RODAK_CHECK_EQ(live_images, 0);
        RODAK_CHECK_EQ(attached_on_release, 0);
        image_target = nullptr;
        f.Create();
        Pump(100);
        RODAK_CHECK_EQ(f.navigation.home_count, 0);
        f.Click("photo.jpg");
        image_target = f.app().preview_image_;
    }
}

RODAK_TEST("home requests are deduplicated and async allocation failure is visible") {
    Fixture f;
    f.Create();
    f.app().NavigateHome();
    f.app().NavigateHome();
    Pump();
    RODAK_CHECK_EQ(f.navigation.home_count, 1);
    reject_async = true;
    f.app().NavigateHome();
    RODAK_CHECK(FindText(lv_screen_active(), "返回桌面失败，请重试") != nullptr);
    reject_async = false;
}

RODAK_TEST("ordinary non-image files keep the information view and back behavior") {
    Fixture f;
    const char* file_name = "A long ordinary document name with several words.txt";
    f.files.directories["/"].entries = {Entry(file_name, "/note.txt")};
    f.Create();
    auto* item = lv_obj_get_child(f.app().list_container_, 0);
    auto* name = lv_obj_get_child(item, 1);
    auto* size = lv_obj_get_child(item, 2);
    lv_area_t name_area, size_area;
    lv_obj_get_coords(name, &name_area);
    lv_obj_get_coords(size, &size_area);
    RODAK_CHECK_EQ(lv_area_get_height(&name_area),
                   lv_font_get_line_height(lv_obj_get_style_text_font(name, 0)));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(size)), std::string("123 B"));
    RODAK_CHECK(name_area.x2 < size_area.x1);
    Screenshot("files-long-filename.ppm");
    lv_obj_send_event(item, LV_EVENT_CLICKED, nullptr); Pump();
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kInfo);
    lv_area_t title_area, path_area;
    lv_obj_get_coords(f.app().info_title_label_, &title_area);
    lv_obj_get_coords(f.app().info_path_label_, &path_area);
    RODAK_CHECK_EQ(lv_area_get_height(&title_area),
                   lv_font_get_line_height(lv_obj_get_style_text_font(f.app().info_title_label_, 0)));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().title_label_)), std::string("文件详情"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().info_type_label_)), std::string("TXT 文件"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().info_size_label_)), std::string("123 B"));
    Screenshot("files-long-info-title.ppm");
    RODAK_CHECK(title_area.y2 < path_area.y1);
    RODAK_CHECK(image_requests.empty());
    f.app().NavigateBack();
    RODAK_CHECK_EQ(f.app().entries_.front().name, std::string(file_name));
    RODAK_CHECK_EQ(f.files.writes, 0);
}

RODAK_TEST("root strip shows free space from a background probe and the item count") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("music", "/sdcard/music", true), Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().title_label_)), std::string("文件"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_left_label_)), std::string("SD 卡 · 剩余 20.9 GB"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_right_label_)), std::string("2 项"));
    RODAK_CHECK_EQ(f.files.capacity_calls.load(), 1);
    Screenshot("files-root.ppm");
}

RODAK_TEST("the list draws before the capacity probe finishes and updates afterwards") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    RODAK_CHECK(f.Has("notes.txt"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_left_label_)), std::string("SD 卡"));
    RODAK_CHECK_EQ(f.files.capacity_calls.load(), 0);
    sd_probe_test::RunTask(kProbeTask);
    Pump(400);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_left_label_)), std::string("SD 卡 · 剩余 20.9 GB"));
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("a failed capacity probe keeps the plain strip and the list usable") {
    Fixture f;
    f.files.capacity_known = false;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_left_label_)), std::string("SD 卡"));
    sd_probe_test::task_create_ok = false;
    f.app().RefreshDirectory();
    Pump();
    RODAK_CHECK(f.Has("notes.txt"));
}

RODAK_TEST("subfolder header shows the folder name and the strip shows its path") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("music", "/sdcard/music", true)};
    f.files.directories["/music"].entries = {Entry("海边散步.mp3", "/sdcard/music/海边散步.mp3"),
                                             Entry("cover.jpg", "/sdcard/music/cover.jpg")};
    f.Create();
    f.Click("music");
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().title_label_)), std::string("music"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_left_label_)), std::string("/music"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_right_label_)), std::string("2 项"));
    Screenshot("files-subfolder.ppm");
}

RODAK_TEST("preview fills the screen, hides chrome on tap and info returns to the preview") {
    Fixture f;
    f.Image();
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kPreview);
    RODAK_CHECK(lv_obj_has_flag(f.app().header_, LV_OBJ_FLAG_HIDDEN));
    lv_area_t body;
    lv_obj_get_coords(f.app().preview_body_, &body);
    RODAK_CHECK_EQ(lv_area_get_width(&body), 320);
    RODAK_CHECK_EQ(lv_area_get_height(&body), 240);
    Screenshot("files-preview.ppm");
    lv_obj_send_event(f.app().preview_body_, LV_EVENT_CLICKED, nullptr);
    Pump();
    RODAK_CHECK(lv_obj_has_flag(f.app().preview_top_, LV_OBJ_FLAG_HIDDEN));
    lv_obj_send_event(f.app().preview_body_, LV_EVENT_CLICKED, nullptr);
    Pump();
    RODAK_CHECK_FALSE(lv_obj_has_flag(f.app().preview_top_, LV_OBJ_FLAG_HIDDEN));

    auto* info_button = lv_obj_get_child(f.app().preview_top_, 1);
    lv_obj_send_event(info_button, LV_EVENT_CLICKED, nullptr);
    Pump();
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kInfo);
    RODAK_CHECK_EQ(live_images, 0);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().info_type_label_)), std::string("JPG 图片"));
    RODAK_CHECK(f.app().OnBackRequested());
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kPreview);
    RODAK_CHECK_EQ(live_images, 1);
    RODAK_CHECK(f.app().OnBackRequested());
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kList);
    RODAK_CHECK_EQ(live_images, 0);
}

RODAK_TEST("delete asks first, calls DeleteFile directly and refreshes the folder") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("song.mp3", "/sdcard/song.mp3"), Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    f.Click("song.mp3");
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kInfo);
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().info_type_label_)), std::string("MP3 音频"));
    Screenshot("files-info.ppm");
    f.Click("删除文件");
    RODAK_CHECK(f.Has("删除这个文件？"));
    RODAK_CHECK(f.files.deletes.empty());
    Screenshot("files-delete-confirm.ppm");
    f.Click("取消");
    Pump();
    RODAK_CHECK_FALSE(f.Has("删除这个文件？"));
    RODAK_CHECK(f.files.deletes.empty());

    f.Click("删除文件");
    f.Click("删除");
    Pump();
    RODAK_CHECK_EQ(f.files.deletes.size(), 1u);
    RODAK_CHECK_EQ(f.files.deletes.back(), std::string("/song.mp3"));
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kList);
    RODAK_CHECK_FALSE(f.Has("song.mp3"));
    RODAK_CHECK(f.Has("notes.txt"));
    RODAK_CHECK(FindText(lv_screen_active(), "已删除") != nullptr);
}

RODAK_TEST("a busy file is not deleted and the user is told why") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("rec.wav", "/sdcard/rec.wav")};
    f.files.delete_succeeds = false;
    f.files.delete_errno = EBUSY;
    f.Create();
    f.Click("rec.wav");
    f.Click("删除文件");
    f.Click("删除");
    Pump();
    RODAK_CHECK(FindText(lv_screen_active(), "文件正在使用，稍后再删") != nullptr);
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kInfo);
    RODAK_CHECK_EQ(f.app().entries_.size(), 1u);
}

RODAK_TEST("system files under /rodakos never offer delete") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("rodakos", "/sdcard/rodakos", true)};
    f.files.directories["/rodakos"].entries = {Entry("theme.rap", "/sdcard/rodakos/theme.rap")};
    f.Create();
    f.Click("rodakos");
    f.Click("theme.rap");
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kInfo);
    RODAK_CHECK(lv_obj_has_flag(f.app().info_delete_button_, LV_OBJ_FLAG_HIDDEN));
    f.app().AskDelete();
    f.app().ConfirmDelete();
    RODAK_CHECK(f.files.deletes.empty());
}

RODAK_TEST("back closes the delete dialog before leaving the info page") {
    Fixture f;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    f.Click("notes.txt");
    f.Click("删除文件");
    RODAK_CHECK(f.app().OnBackRequested());
    Pump();
    RODAK_CHECK_FALSE(f.Has("删除这个文件？"));
    RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kInfo);
}

RODAK_TEST("SD card error screen uses the storage icon and Chinese copy") {
    Fixture f;
    f.files.mounted = false;
    f.files.mount_succeeds = false;
    f.Create();
    RODAK_CHECK(f.Has("读不到 SD 卡"));
    RODAK_CHECK(f.Has("请插入或重新插拔 SD 卡"));
    Screenshot("files-sd-error.ppm");
}

RODAK_TEST("capacity probe: one 4 KiB worker on the LVGL core, reclaimed as soon as it parks") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.Create();
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::TaskStackBytes(kProbeTask), 4096U);
    RODAK_CHECK_EQ(sd_probe_test::TaskCore(kProbeTask), sd_probe_test::kLvglCore);
    // The worker runs to its own suspension; its stack is still allocated until the reaper runs.
    sd_probe_test::RunTask(kProbeTask);
    RODAK_CHECK(sd_probe_test::ParkedTask(kProbeTask) != nullptr);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 1U);
    Pump();
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    // One reaper period on the LVGL core frees it, with no Idle task involved.
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    sd_probe_test::RunIdle();
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: a worker that finishes and parks inside task creation keeps its handle") {
    Fixture f;
    const size_t idle_timers = TimerCount();
    // The default fake runs the worker inside xTaskCreatePinnedToCore, as a higher-priority task on
    // the same core does: it publishes and parks before the handle reaches the slot.
    f.Create();
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    RODAK_CHECK_EQ(TimerCount(), idle_timers);
    for (int i = 0; i < 3; ++i) {
        f.app().RefreshDirectory();
        Pump();
    }
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 4U);
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: leaving and re-entering on a slow card reuses the worker and reaches only the new page") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.files.gate.Block();
    f.Create();
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(worker.thread.joinable());
    RODAK_CHECK(f.files.gate.WaitEntered(1));
    const uint32_t first = f.app().capacity_probe_generation_;
    {
        PhoneUiLock lock(f.ui);
        for (int i = 0; i < 3; ++i) {
            f.host.CloseCurrent();
            // Returns at once: the worker holds the card lock inside f_getfree.
            RODAK_CHECK(f.host.Launch(f.descriptor, f.context));
            RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
            RODAK_CHECK(f.app().card_wait_timer_ != nullptr);
        }
        // Each page waits for its own sample while the first worker is still in f_getfree.
        RODAK_CHECK(f.app().capacity_probe_generation_ != 0U);
        RODAK_CHECK(f.app().capacity_probe_generation_ != first);
        RODAK_CHECK_EQ(StripText(f.app()), std::string(kPlain));
        RODAK_CHECK(f.Has("正在读取 SD 卡"));
        RODAK_CHECK_FALSE(f.Has("notes.txt"));
    }
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    RODAK_CHECK_EQ(f.files.reads.size(), 1U);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::PendingTasks(), 0U);
    // The stale sample is dropped and the same worker samples once more for the newest page.
    f.files.gate.Release(1);
    RODAK_CHECK(f.files.gate.WaitEntered(2));
    LockedPump(f.ui);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kPlain));
    RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
    f.files.gate.Release(1);
    worker.Join();
    Pump();
    RODAK_CHECK_EQ(f.files.gate.entered(), 2U);
    RODAK_CHECK_EQ(f.files.gate.max_active(), 1U);
    // Once the old worker has parked and been reclaimed, the waiting page reads its first screen.
    RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kReady);
    RODAK_CHECK(f.app().card_wait_timer_ == nullptr);
    RODAK_CHECK(f.Has("notes.txt"));
    RODAK_CHECK_EQ(std::string(lv_label_get_text(f.app().strip_right_label_)), std::string("1 项"));
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: a new instance at the old address never takes the old request's sample") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.gate.Block();
    PinnedApp pinned;
    FileManagerApp* const address = &pinned.Create(f.context);
    const uint32_t old_generation = pinned.app->capacity_probe_generation_;
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(f.files.gate.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        pinned.Destroy();
    }
    // The old request was revoked; the worker publishes nothing for it and parks.
    f.files.gate.Release(1);
    worker.Join();
    // Same address, new instance, before the reaper has run.
    RODAK_CHECK(&pinned.Create(f.context) == address);
    const uint32_t new_generation = pinned.app->capacity_probe_generation_;
    RODAK_CHECK(new_generation != 0U && new_generation != old_generation);
    // An old-generation delivery reaching the new instance is ignored as well.
    pinned.app->OnCapacityProbed(old_generation, true, {1, 0, 1});
    RODAK_CHECK_EQ(pinned.app->capacity_probe_generation_, new_generation);
    RODAK_CHECK_EQ(StripText(*pinned.app), std::string(kPlain));
    f.files.gate.Unblock();
    Pump();
    // The reaper frees the parked stack, then starts the new request's worker.
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 2U);
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    RODAK_CHECK_EQ(StripText(*pinned.app), std::string(kFree));
    RODAK_CHECK_EQ(f.files.gate.entered(), 2U);
    pinned.Destroy();
}

RODAK_TEST("capacity probe: the outgoing page's teardown cannot revoke the incoming page's request") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.files.gate.Block();
    f.Create();
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(f.files.gate.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        // PhoneAppHost creates the new page before it destroys the old one; neither waits for the card.
        RODAK_CHECK(f.host.RecreateCurrent(f.descriptor, f.context));
        RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
    }
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    const uint32_t current = f.app().capacity_probe_generation_;
    RODAK_CHECK(current != 0U);
    RODAK_CHECK(rodakos_apps::SdCardBusy());
    f.files.gate.Unblock();
    worker.Join();
    Pump();
    RODAK_CHECK_FALSE(rodakos_apps::SdCardBusy());
    RODAK_CHECK(f.Has("notes.txt"));
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(f.files.gate.entered(), 2U);
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: leaving on a slow card without reopening revokes the page before its sample lands") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.gate.Block();
    const size_t idle_timers = TimerCount();
    f.Create();
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(f.files.gate.WaitEntered(1));
    {
        // The host deletes the app; nothing replaces it.
        PhoneUiLock lock(f.ui);
        f.host.CloseCurrent();
    }
    RODAK_CHECK(f.host.current_app() == nullptr);
    // The sample is dropped, not handed to the freed app (ASan reports any such call).
    f.files.gate.Release(1);
    worker.Join();
    Pump();
    Pump();
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    RODAK_CHECK_EQ(TimerCount(), idle_timers);
    RODAK_CHECK_EQ(f.files.gate.entered(), 1U);
}

RODAK_TEST("capacity probe: a sample published for one instance never consumes another instance's request") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.Create();
    const uint32_t a = f.app().capacity_probe_generation_;
    // A's sample is published and its worker parks, but no reaper period has handed it over yet.
    sd_probe_test::RunTask(kProbeTask);
    auto other = std::make_unique<FileManagerApp>();
    {
        PhoneUiLock lock(f.ui);
        RODAK_CHECK(other->OnCreate(f.context));
    }
    const uint32_t b = other->capacity_probe_generation_;
    RODAK_CHECK(b != 0U && b != a);
    // The reaper must drop A's sample instead of offering it to B, then start B's worker.
    Pump();
    RODAK_CHECK_EQ(other->capacity_probe_generation_, b);
    RODAK_CHECK_EQ(StripText(*other), std::string(kPlain));
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kPlain));
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 2U);
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    RODAK_CHECK_EQ(other->capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(StripText(*other), std::string(kFree));
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    other->OnDestroy();
}

RODAK_TEST("capacity probe: a worker that has published but not yet suspended keeps its stack") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    sd_probe_test::hold_before_suspend = true;
    f.Create();
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(sd_probe_test::WaitFor([] { return sd_probe_test::held_before_suspend.load() == 1U; }));
    // The slot already records the worker as parked, but it still runs on its stack.
    LockedPump(f.ui);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 1U);
    {
        PhoneUiLock lock(f.ui);
        f.app().RefreshDirectory();
        Pump();
        Pump();
    }
    // The next request waits for that stack instead of starting a second one.
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK(f.app().capacity_probe_generation_ != 0U);
    sd_probe_test::ReleaseSuspend();
    worker.Join();
    Pump();
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 2U);
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: a reaper off the worker's core sees eSuspended under a live SP and keeps the stack") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    sd_probe_test::hold_parked_on_core = true;
    f.Create();
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    worker.Join();
    const TaskHandle_t parked = sd_probe_test::ParkedTask(kProbeTask);
    RODAK_CHECK(parked != nullptr);
    // vTaskSwitchContext on the worker's core replaced its TCB; the hardware SP has not moved.
    sd_probe_test::SwitchParkedTcbs();
    {
        sd_probe_test::ScopedCore other(0);
        RODAK_CHECK_EQ(eTaskGetState(parked), eSuspended);
        RODAK_CHECK(sd_probe_test::ParkedSpLive(kProbeTask));
        RODAK_CHECK(DeleteAborts(parked));
        // The sample is still handed over; only the stack stays.
        Pump();
        RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
        RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
        f.app().RequestCapacity();
        RODAK_CHECK(f.app().capacity_probe_generation_ != 0U);
        Pump();
        Pump();
        RODAK_CHECK(sd_probe_test::ParkedSpLive(kProbeTask));
        RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 1U);
        RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    }
    // A period on the worker's core proves that core has switched off the old SP.
    Pump();
    RODAK_CHECK(sd_probe_test::ParkedTask(kProbeTask) == nullptr);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 2U);
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: reaper timer, task creation and restart failures stay visible and retryable") {
    Fixture f;
    const size_t idle_timers = TimerCount();
    reject_next_timer = true;
    f.Create();
    RODAK_CHECK_FALSE(reject_next_timer);
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 0U);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kPlain));

    sd_probe_test::task_create_ok = false;
    f.app().RequestCapacity();
    Pump();
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(TimerCount(), idle_timers);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kPlain));
    sd_probe_test::task_create_ok = true;

    // The first sample is delivered, but its worker stays current on its core, so the next request
    // waits for that stack. Once freed, the replacement worker cannot be created.
    sd_probe_test::run_at_create = false;
    sd_probe_test::hold_parked_on_core = true;
    f.files.capacity_known = false;
    f.app().RequestCapacity();
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    RODAK_CHECK_EQ(f.app().capacity_probe_generation_, 0U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 1U);
    f.app().RequestCapacity();
    const uint32_t waiting = f.app().capacity_probe_generation_;
    RODAK_CHECK(waiting != 0U);
    sd_probe_test::task_create_ok = false;
    sd_probe_test::SwitchParkedTcbs();
    Pump();
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    RODAK_CHECK_EQ(TimerCount(), idle_timers);
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kPlain));
    // The unanswered request no longer blocks a retry.
    sd_probe_test::task_create_ok = true;
    sd_probe_test::run_at_create = true;
    f.files.capacity_known = true;
    f.app().RequestCapacity();
    RODAK_CHECK(f.app().capacity_probe_generation_ != waiting);
    Pump();
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(sd_probe_test::MaxLiveStacks(kProbeTask), 1U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: a slow card blocks neither preview nor delete and both resume once it parks") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.directories["/"].entries = {Entry("photo.jpg", "/photo.jpg"), Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    // The page read its folder before asking; its worker then counts as busy until it parks.
    RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kReady);
    RODAK_CHECK(rodakos_apps::SdCardBusy());
    f.files.gate.Block();
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(f.files.gate.WaitEntered(1));
    f.files.gate.Release(1);
    worker.Join();
    Pump();
    RODAK_CHECK(f.Has("photo.jpg"));
    // A second slow sample is in flight when the user opens the image and asks to delete a file.
    f.files.gate.Block();
    f.app().RefreshDirectory();
    sd_probe_test::Worker second{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(f.files.gate.WaitEntered(2));
    {
        PhoneUiLock lock(f.ui);
        f.app().OpenEntry(0);
        RODAK_CHECK(f.app().view_mode_ == FileManagerApp::ViewMode::kPreview);
        RODAK_CHECK(image_requests.empty());
        RODAK_CHECK(f.Has("SD 卡正忙，稍候自动显示"));
        f.app().ShowListView();
        f.app().OpenEntry(1);
        f.app().AskDelete();
        f.app().ConfirmDelete();
        RODAK_CHECK(f.files.deletes.empty());
        RODAK_CHECK(FindText(lv_screen_active(), "SD 卡正忙，稍后再删") != nullptr);
        f.app().NavigateBack();
        f.app().OpenEntry(0);
        Pump();
        RODAK_CHECK(image_requests.empty());
    }
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    f.files.gate.Unblock();
    second.Join();
    Pump();
    Pump();
    RODAK_CHECK_EQ(image_requests.size(), 1U);
    RODAK_CHECK(f.app().current_image_ != nullptr);
    RODAK_CHECK(f.app().card_wait_timer_ == nullptr);
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
}

RODAK_TEST("capacity probe: a card-wait timer that cannot be created keeps the retry button") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.Create();
    // A worker for the first page has not parked yet when the page is rebuilt. The slot's reaper
    // already exists, so the incoming page's wait timer is the only timer it creates.
    reject_next_timer = true;
    {
        PhoneUiLock lock(f.ui);
        RODAK_CHECK(f.host.RecreateCurrent(f.descriptor, f.context));
    }
    RODAK_CHECK_FALSE(reject_next_timer);
    RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
    RODAK_CHECK(f.app().card_wait_timer_ == nullptr);
    RODAK_CHECK(f.app().pending_card_work_ == FileManagerApp::CardWork::kNone);
    RODAK_CHECK(f.Has("重试"));
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    RODAK_CHECK_FALSE(f.Has("notes.txt"));
    f.Click("重试");
    RODAK_CHECK(f.Has("notes.txt"));
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
}

RODAK_TEST("capacity probe: a worker holding the slot's critical section never makes LVGL wait or reach a freed page") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.Create();
    const size_t idle_timers = TimerCount();
    // The worker stops inside its first critical section (taking the request), with the lock held.
    sd_probe_test::hold_task_critical = true;
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask(kProbeTask)};
    RODAK_CHECK(sd_probe_test::WaitFor([] { return sd_probe_test::task_critical_held.load(); }));
    // Leaving now must still revoke the page at once. The host's teardown spins for the few
    // instructions the worker needs, never for card I/O; here the test lets it go from a helper.
    std::thread release([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        sd_probe_test::ReleaseTaskCritical();
    });
    {
        PhoneUiLock lock(f.ui);
        f.host.CloseCurrent();
    }
    release.join();
    RODAK_CHECK(f.host.current_app() == nullptr);
    RODAK_CHECK(sd_probe_test::critical_contended.load() >= 1U);
    worker.Join();
    Pump();
    Pump();
    // The worker had already read the request when the page left: it samples once, the sample is
    // dropped, nothing reaches the freed page (ASan), and the stack is back.
    RODAK_CHECK_EQ(f.files.capacity_calls.load(), 1);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    RODAK_CHECK_FALSE(rodakos_apps::SdCardBusy());
    RODAK_CHECK(TimerCount() < idle_timers);
}

namespace {
// A second probe kind on the same FileService, standing in for System's storage probe.
struct OtherObserver {
    uint32_t delivered = 0;
};
struct OtherProbe {
    struct Request {};
    struct Sample {
        bool mounted = false;
    };
    using Observer = OtherObserver;
    static constexpr const char* kTaskName = "other_sd";
    static Sample Probe(rodakos::FileService& files, const Request&) {
        Sample sample;
        sample.mounted = files.IsMounted();
        rodakos::FileService::Capacity capacity{};
        files.GetCapacity(capacity);
        return sample;
    }
    static void Deliver(OtherObserver& observer, uint32_t generation, const Sample&) {
        observer.delivered = generation;
    }
};
constinit rodakos_apps::SdProbeSlot<OtherProbe> g_other_probe{};
}  // namespace

RODAK_TEST("capacity probe: another app's probe holding the card makes Files wait without blocking, then show its list") {
    Fixture f;
    sd_probe_test::run_at_create = false;
    f.files.directories["/"].entries = {Entry("notes.txt", "/sdcard/notes.txt")};
    f.files.gate.Block();
    OtherObserver observer;
    uint32_t other = 0;
    {
        PhoneUiLock lock(f.ui);
        other = g_other_probe.Begin(observer, f.files, {});
    }
    RODAK_CHECK(other != 0U);
    sd_probe_test::Worker worker{f.files.gate, sd_probe_test::StartTask("other_sd")};
    RODAK_CHECK(f.files.gate.WaitEntered(1));
    {
        PhoneUiLock lock(f.ui);
        RODAK_CHECK(f.host.Launch(f.descriptor, f.context));
        RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
        Pump();
        RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
    }
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    RODAK_CHECK(f.files.reads.empty());
    // Files' own worker exists but has not run: the card stays busy until it parks too.
    RODAK_CHECK_EQ(sd_probe_test::TaskCreates(kProbeTask), 1U);
    f.files.gate.Unblock();
    worker.Join();
    Pump();
    RODAK_CHECK_EQ(observer.delivered, other);
    RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kCardBusy);
    sd_probe_test::RunTask(kProbeTask);
    Pump();
    Pump();
    RODAK_CHECK(f.app().directory_status_ == FileManagerApp::DirectoryStatus::kReady);
    RODAK_CHECK(f.Has("notes.txt"));
    RODAK_CHECK_EQ(StripText(f.app()), std::string(kFree));
    RODAK_CHECK_EQ(f.files.lvgl_card_waits.load(), 0);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks("other_sd"), 0U);
    RODAK_CHECK_EQ(sd_probe_test::LiveStacks(kProbeTask), 0U);
    RODAK_CHECK_FALSE(rodakos_apps::SdCardBusy());
}
