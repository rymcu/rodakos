#include "env_display_ui.h"
#include "phone_ui/phone_fonts.h"
#include "rodakos_adapters/backlight_adapter.h"
#include "test_framework.h"

#include <lvgl.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Host bindings for the real env_display_ui.cc: a fake esp_lvgl_port, backlight and font table.
namespace {

struct FakeLvglPort {
    bool open_succeeds = true;
    bool lock_fails = false;
    uint32_t opens = 0;
    std::atomic<uint32_t> lock_attempts{0};
    std::atomic<uint32_t> max_refresh_timeout_ms{0};
    std::timed_mutex mutex;
    lv_display_t display;

    void Reset() {
        open_succeeds = true;
        lock_fails = false;
        opens = 0;
        lock_attempts.store(0);
        max_refresh_timeout_ms.store(0);
        display = lv_display_t{};
    }
};

FakeLvglPort g_port;

struct BacklightLog {
    bool init_succeeds = true;
    uint32_t inits = 0;
    std::vector<uint8_t> levels;
    uint32_t set_under_ui_lock = 0;
};

BacklightLog g_backlight;

void* FakeOpen(void* ctx, const rodak::CompactDisplayConfig& config) {
    auto& port = *static_cast<FakeLvglPort*>(ctx);
    ++port.opens;
    RODAK_CHECK_EQ(config.draw_buffer_rows, 12u);
    RODAK_CHECK_EQ(config.task_stack, 6144);
    RODAK_CHECK_EQ(config.task_priority, 1);
    RODAK_CHECK_EQ(config.task_core, 1);
    return port.open_succeeds ? &port.display : nullptr;
}

bool FakeLock(void* ctx, uint32_t timeout_ms) {
    auto& port = *static_cast<FakeLvglPort*>(ctx);
    port.lock_attempts.fetch_add(1);
    if (timeout_ms < rodak::CompactDisplayConfig{}.publish_lock_timeout_ms) {
        uint32_t prev = port.max_refresh_timeout_ms.load();
        while (timeout_ms > prev && !port.max_refresh_timeout_ms.compare_exchange_weak(prev, timeout_ms)) {
        }
    }
    if (port.lock_fails || !port.mutex.try_lock_for(std::chrono::milliseconds(timeout_ms))) {
        return false;
    }
    RODAK_CHECK_FALSE(fake_lvgl::state().lock_held.exchange(true));
    return true;
}

void FakeUnlock(void* ctx) {
    RODAK_CHECK(fake_lvgl::state().lock_held.exchange(false));
    static_cast<FakeLvglPort*>(ctx)->mutex.unlock();
}

constexpr rodak::CompactDisplayPortOps kFakeOps{
    .context = &g_port,
    .open = FakeOpen,
    .lock = FakeLock,
    .unlock = FakeUnlock,
};

void ResetGlue() {
    fake_lvgl::Reset();
    g_port.Reset();
    g_backlight = BacklightLog{};
}

rodak::env_display::EnvDisplayViewSnapshot Sample(double temp_c, uint8_t backlight) {
    rodak::env_display::EnvDisplayViewSnapshot snap{};
    snap.has_sample = true;
    snap.temperature_c = temp_c;
    snap.humidity_rh = 40.0;
    snap.backlight_percent = backlight;
    return snap;
}

constexpr size_t kTempLabel = 2;

}  // namespace

namespace rodak {
const CompactDisplayPortOps& EspLvglCompactDisplayPortOps() {
    return kFakeOps;
}
}  // namespace rodak

BacklightAdapter::BacklightAdapter() = default;
BacklightAdapter::~BacklightAdapter() = default;
bool BacklightAdapter::Initialize() {
    ++g_backlight.inits;
    return g_backlight.init_succeeds;
}
void BacklightAdapter::SetBrightness(uint8_t brightness, bool) {
    if (fake_lvgl::state().lock_held.load()) {
        ++g_backlight.set_under_ui_lock;
    }
    g_backlight.levels.push_back(brightness);
}

lv_font_t phone_font_12{12};
lv_font_t phone_font_14{14};
lv_font_t phone_font_18{18};
lv_font_t phone_font_logo{18};
void PhoneFontsInit() {}
const lv_font_t* PhoneIconFont() { return &phone_font_14; }
const lv_font_t* PhoneIconFontLarge() { return &phone_font_18; }

using rodak::CompactDisplayState;
using rodak::env_display::EnvDisplayAppState;
using rodak::env_display::EnvDisplayUiController;

RODAK_TEST("Env dashboard glue deletes every created label and stays unpublished on label OOM") {
    for (int fail_at = 0; fail_at < 5; ++fail_at) {
        ResetGlue();
        fake_lvgl::state().fail_label_create_at = fail_at;
        EnvDisplayAppState app;
        EnvDisplayUiController ui(app);
        rodak::ProductContext boot_ctx{};

        RODAK_CHECK(ui.InitStage(boot_ctx));
        RODAK_CHECK(ui.display_state() == CompactDisplayState::kUnpublished);
        RODAK_CHECK_EQ(fake_lvgl::state().label_creates, fail_at + 1);
        RODAK_CHECK_EQ(fake_lvgl::state().live_labels, 0);
        RODAK_CHECK_EQ(fake_lvgl::state().text_sets, 0);
        RODAK_CHECK_EQ(fake_lvgl::state().calls_without_lock, 0);
        RODAK_CHECK_FALSE(fake_lvgl::state().lock_held.load());
        RODAK_CHECK_EQ(g_port.opens, 1u);

        // The panel is still live: newer snapshots keep driving the backlight, but no LVGL call or
        // lock attempt is made for the unpublished dashboard.
        const uint32_t locks_after_publish = g_port.lock_attempts.load();
        const int lvgl_calls = fake_lvgl::state().calls;
        app.view_mailbox.Publish(Sample(21.5, 40));
        ui.OnTick(1);
        ui.OnTick(2);
        RODAK_CHECK((g_backlight.levels == std::vector<uint8_t>{85, 40}));
        RODAK_CHECK_EQ(g_port.lock_attempts.load(), locks_after_publish);
        RODAK_CHECK_EQ(fake_lvgl::state().calls, lvgl_calls);
        RODAK_CHECK_EQ(g_backlight.set_under_ui_lock, 0u);
    }
}

RODAK_TEST("Env dashboard glue keeps backlight updates after the publish lock times out") {
    ResetGlue();
    g_port.lock_fails = true;
    EnvDisplayAppState app;
    EnvDisplayUiController ui(app);
    rodak::ProductContext boot_ctx{};

    RODAK_CHECK(ui.InitStage(boot_ctx));
    RODAK_CHECK(ui.display_state() == CompactDisplayState::kUnpublished);
    RODAK_CHECK_EQ(fake_lvgl::state().label_creates, 0);
    RODAK_CHECK_EQ(fake_lvgl::state().calls, 0);
    RODAK_CHECK_EQ(g_port.lock_attempts.load(), 1u);

    app.view_mailbox.Publish(Sample(22.0, 60));
    ui.OnTick(1);
    app.view_mailbox.Publish(Sample(22.0, 30));
    ui.OnTick(2);
    RODAK_CHECK((g_backlight.levels == std::vector<uint8_t>{85, 60, 30}));
    RODAK_CHECK_EQ(g_port.lock_attempts.load(), 1u);
    RODAK_CHECK_EQ(fake_lvgl::state().calls, 0);
}

RODAK_TEST("Env dashboard glue without a panel touches neither backlight nor LVGL") {
    ResetGlue();
    g_port.open_succeeds = false;
    EnvDisplayAppState app;
    EnvDisplayUiController ui(app);
    rodak::ProductContext boot_ctx{};

    RODAK_CHECK(ui.InitStage(boot_ctx));
    RODAK_CHECK(ui.display_state() == CompactDisplayState::kUnavailable);
    app.view_mailbox.Publish(Sample(22.0, 60));
    ui.OnTick(1);
    RODAK_CHECK_EQ(g_backlight.inits, 0u);
    RODAK_CHECK(g_backlight.levels.empty());
    RODAK_CHECK_EQ(g_port.lock_attempts.load(), 0u);
    RODAK_CHECK_EQ(fake_lvgl::state().calls, 0);
}

RODAK_TEST("Env dashboard glue skips a busy frame and renders the newest snapshot on recovery") {
    ResetGlue();
    EnvDisplayAppState app;
    EnvDisplayUiController ui(app);
    rodak::ProductContext boot_ctx{};

    RODAK_CHECK(ui.InitStage(boot_ctx));
    RODAK_CHECK(ui.display_state() == CompactDisplayState::kReady);
    RODAK_CHECK_EQ(fake_lvgl::state().live_labels, 5);
    lv_obj_t* temp = fake_lvgl::Label(kTempLabel);
    RODAK_CHECK(temp != nullptr);
    RODAK_CHECK_EQ(temp->text, std::string("--.- C"));
    RODAK_CHECK(temp->parent == &g_port.display.screen);

    app.view_mailbox.Publish(Sample(21.5, 85));
    ui.OnTick(1);
    RODAK_CHECK_EQ(temp->text, std::string("21.5 C"));

    // The LVGL task holds the port lock across one tick while app_main publishes two newer views.
    std::atomic<bool> holding{false};
    std::atomic<bool> release{false};
    std::thread lvgl_task([&]() {
        g_port.mutex.lock();
        holding.store(true);
        while (!release.load()) {
            std::this_thread::yield();
        }
        g_port.mutex.unlock();
    });
    while (!holding.load()) {
        std::this_thread::yield();
    }
    app.view_mailbox.Publish(Sample(22.0, 50));
    const auto started = std::chrono::steady_clock::now();
    ui.OnTick(2);
    const auto waited = std::chrono::steady_clock::now() - started;
    RODAK_CHECK(waited < std::chrono::milliseconds(50));
    RODAK_CHECK_EQ(temp->text, std::string("21.5 C"));
    RODAK_CHECK((g_backlight.levels == std::vector<uint8_t>{85, 50}));

    app.view_mailbox.Publish(Sample(23.0, 50));
    release.store(true);
    lvgl_task.join();

    ui.OnTick(3);
    RODAK_CHECK_EQ(temp->text, std::string("23.0 C"));
    const int text_sets = fake_lvgl::state().text_sets;
    ui.OnTick(4);
    RODAK_CHECK_EQ(fake_lvgl::state().text_sets, text_sets);

    RODAK_CHECK_EQ(fake_lvgl::state().calls_without_lock, 0);
    RODAK_CHECK_EQ(g_backlight.set_under_ui_lock, 0u);
    RODAK_CHECK((g_backlight.levels == std::vector<uint8_t>{85, 50}));
    RODAK_CHECK(g_port.max_refresh_timeout_ms.load() <= rodak::kCompactDisplayMaxRefreshLockMs);
    RODAK_CHECK_EQ(g_port.opens, 1u);
}
