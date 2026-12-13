#include "standard_product_runtime.h"
#include "test_framework.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>

#if RODAK_STANDARD_HAS_COMPACT_DISPLAY
#error "Host Standard builds must not see esp_lvgl_port; the compact display backend must stay opt-in"
#endif

namespace {

using rodak::CompactDisplayConfig;
using rodak::CompactDisplayPortOps;
using rodak::CompactDisplayPublish;
using rodak::CompactDisplayRefresh;
using rodak::CompactDisplaySession;
using rodak::CompactDisplayState;

int g_display_token = 0;

struct FakePort {
    bool open_succeeds = true;
    bool lock_available = true;
    std::atomic<uint32_t> opens{0};
    std::atomic<uint32_t> locks{0};
    std::atomic<uint32_t> unlocks{0};
    std::atomic<uint32_t> max_lock_timeout_ms{0};
    std::atomic<bool> held{false};
    std::timed_mutex mutex;
    CompactDisplayConfig seen_config{};

    static void* Open(void* ctx, const CompactDisplayConfig& config) {
        auto& port = *static_cast<FakePort*>(ctx);
        port.opens.fetch_add(1);
        port.seen_config = config;
        return port.open_succeeds ? &g_display_token : nullptr;
    }
    static bool Lock(void* ctx, uint32_t timeout_ms) {
        auto& port = *static_cast<FakePort*>(ctx);
        uint32_t prev = port.max_lock_timeout_ms.load();
        while (timeout_ms > prev && !port.max_lock_timeout_ms.compare_exchange_weak(prev, timeout_ms)) {
        }
        if (!port.lock_available ||
            !port.mutex.try_lock_for(std::chrono::milliseconds(timeout_ms))) {
            return false;
        }
        RODAK_CHECK_FALSE(port.held.exchange(true));
        port.locks.fetch_add(1);
        return true;
    }
    static void Unlock(void* ctx) {
        auto& port = *static_cast<FakePort*>(ctx);
        RODAK_CHECK(port.held.exchange(false));
        port.unlocks.fetch_add(1);
        port.mutex.unlock();
    }

    CompactDisplayPortOps Ops() { return {this, Open, Lock, Unlock}; }
};

struct BuildProbe {
    FakePort* port = nullptr;
    bool succeed = true;
    uint32_t calls = 0;
    void* display = nullptr;
    bool locked_during_build = false;

    static bool Build(void* ctx, void* display) {
        auto& probe = *static_cast<BuildProbe*>(ctx);
        ++probe.calls;
        probe.display = display;
        probe.locked_during_build = probe.port->held.load();
        return probe.succeed;
    }
};

struct RenderProbe {
    FakePort* port = nullptr;
    std::atomic<uint32_t> calls{0};
    std::atomic<bool> unlocked_render{false};

    static void Render(void* ctx) {
        auto& probe = *static_cast<RenderProbe*>(ctx);
        if (!probe.port->held.load()) {
            probe.unlocked_render.store(true);
        }
        probe.calls.fetch_add(1);
    }
};

}  // namespace

RODAK_TEST("Standard display hook entries accept missing hooks and forward to installed ones") {
    rodak::ProductContext boot_ctx{};
    uint32_t clock_reads = 0;
    auto clock = [&clock_reads]() {
        ++clock_reads;
        return int64_t{4242};
    };
    RODAK_CHECK(rodak::RunStandardDisplayInit(nullptr, boot_ctx));
    rodak::RunStandardDisplayTick(nullptr, clock);

    const rodak::StandardDisplayHooks empty{};
    RODAK_CHECK(rodak::RunStandardDisplayInit(&empty, boot_ctx));
    rodak::RunStandardDisplayTick(&empty, clock);
    RODAK_CHECK_EQ(clock_reads, 0u);

    struct Calls {
        uint32_t init = 0;
        int64_t last_tick = 0;
        bool init_result = false;
    } calls;
    const rodak::StandardDisplayHooks hooks{
        .context = &calls,
        .init_display = [](void* ctx, rodak::ProductContext&) {
            auto& c = *static_cast<Calls*>(ctx);
            ++c.init;
            return c.init_result;
        },
        .on_tick = [](void* ctx, int64_t now_us) { static_cast<Calls*>(ctx)->last_tick = now_us; },
    };
    RODAK_CHECK_FALSE(rodak::RunStandardDisplayInit(&hooks, boot_ctx));
    calls.init_result = true;
    RODAK_CHECK(rodak::RunStandardDisplayInit(&hooks, boot_ctx));
    RODAK_CHECK_EQ(calls.init, 2u);
    rodak::RunStandardDisplayTick(&hooks, clock);
    RODAK_CHECK_EQ(calls.last_tick, int64_t{4242});
    RODAK_CHECK_EQ(clock_reads, 1u);
}

RODAK_TEST("Compact display session keeps default DMA shape, bounded lock waits and one byte of state") {
    const CompactDisplayConfig defaults{};
    RODAK_CHECK_EQ(defaults.draw_buffer_rows, 12u);
    RODAK_CHECK_EQ(defaults.task_stack, 6144);
    RODAK_CHECK_EQ(defaults.task_priority, 1);
    RODAK_CHECK_EQ(defaults.task_core, 1);
    RODAK_CHECK(defaults.publish_lock_timeout_ms > 0);
    RODAK_CHECK(defaults.refresh_lock_timeout_ms > 0);
    RODAK_CHECK(defaults.refresh_lock_timeout_ms <= rodak::kCompactDisplayMaxRefreshLockMs);
    RODAK_CHECK(rodak::kCompactDisplayMaxRefreshLockMs < 50u);
    static_assert(sizeof(CompactDisplaySession) == 1);
}

RODAK_TEST("Compact display session rejects incomplete ops and unbounded configs without opening") {
    FakePort port;
    CompactDisplayPortOps missing_unlock = port.Ops();
    missing_unlock.unlock = nullptr;
    CompactDisplaySession no_unlock;
    RODAK_CHECK(no_unlock.Open(missing_unlock, CompactDisplayConfig{}) == nullptr);
    RODAK_CHECK(no_unlock.state() == CompactDisplayState::kUnavailable);

    const CompactDisplayPortOps empty{};
    CompactDisplaySession no_ops;
    RODAK_CHECK(no_ops.Open(empty, CompactDisplayConfig{}) == nullptr);

    const CompactDisplayPortOps ops = port.Ops();
    for (CompactDisplayConfig bad : {
             CompactDisplayConfig{.refresh_lock_timeout_ms = 0},
             CompactDisplayConfig{.refresh_lock_timeout_ms =
                                      rodak::kCompactDisplayMaxRefreshLockMs + 1},
             CompactDisplayConfig{.publish_lock_timeout_ms = 0},
             CompactDisplayConfig{.draw_buffer_rows = 0},
             CompactDisplayConfig{.task_stack = 0},
         }) {
        CompactDisplaySession session;
        RODAK_CHECK(session.Open(ops, bad) == nullptr);
        RODAK_CHECK(session.state() == CompactDisplayState::kUnavailable);
    }
    RODAK_CHECK_EQ(port.opens.load(), 0u);
    RODAK_CHECK_EQ(port.locks.load(), 0u);
}

RODAK_TEST("Compact display session soft-fails once when LCD or port bring-up fails") {
    FakePort port;
    port.open_succeeds = false;
    const CompactDisplayPortOps ops = port.Ops();
    const CompactDisplayConfig config{};
    CompactDisplaySession session;
    RODAK_CHECK(session.Open(ops, config) == nullptr);
    RODAK_CHECK(session.state() == CompactDisplayState::kUnavailable);

    // A failed bring-up is terminal for the boot: no retry, no publish, no refresh.
    port.open_succeeds = true;
    RODAK_CHECK(session.Open(ops, config) == nullptr);
    BuildProbe build{.port = &port};
    RODAK_CHECK(session.Publish(ops, config, &g_display_token, BuildProbe::Build, &build) ==
                CompactDisplayPublish::kRejected);
    RenderProbe render{.port = &port};
    RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                CompactDisplayRefresh::kNotReady);
    RODAK_CHECK(session.state() == CompactDisplayState::kUnavailable);
    RODAK_CHECK_EQ(port.opens.load(), 1u);
    RODAK_CHECK_EQ(build.calls, 0u);
    RODAK_CHECK_EQ(render.calls.load(), 0u);
    RODAK_CHECK_EQ(port.locks.load(), 0u);
}

RODAK_TEST("Compact display session never refreshes before widgets are published") {
    FakePort port;
    const CompactDisplayPortOps ops = port.Ops();
    const CompactDisplayConfig config{};
    CompactDisplaySession session;
    RenderProbe render{.port = &port};
    RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                CompactDisplayRefresh::kNotReady);

    RODAK_CHECK(session.Open(ops, config) == &g_display_token);
    RODAK_CHECK(session.state() == CompactDisplayState::kOpened);
    RODAK_CHECK_FALSE(session.ready());
    RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                CompactDisplayRefresh::kNotReady);
    RODAK_CHECK_EQ(render.calls.load(), 0u);
    RODAK_CHECK_EQ(port.locks.load(), 0u);
    RODAK_CHECK_EQ(port.seen_config.draw_buffer_rows, 12u);

    // A second Open in the same boot must not re-run the port bring-up.
    RODAK_CHECK(session.Open(ops, config) == nullptr);
    RODAK_CHECK_EQ(port.opens.load(), 1u);
    RODAK_CHECK(session.state() == CompactDisplayState::kOpened);
}

RODAK_TEST("Compact display session distinguishes publish lock timeout from build failure") {
    const CompactDisplayConfig config{};
    {
        FakePort port;
        const CompactDisplayPortOps ops = port.Ops();
        CompactDisplaySession session;
        void* display = session.Open(ops, config);
        RODAK_CHECK(display != nullptr);
        port.lock_available = false;
        BuildProbe build{.port = &port};
        RODAK_CHECK(session.Publish(ops, config, display, BuildProbe::Build, &build) ==
                    CompactDisplayPublish::kLockTimeout);
        RODAK_CHECK(session.state() == CompactDisplayState::kUnpublished);
        RODAK_CHECK_EQ(build.calls, 0u);
        port.lock_available = true;
        RODAK_CHECK(session.Publish(ops, config, display, BuildProbe::Build, &build) ==
                    CompactDisplayPublish::kRejected);
        RenderProbe render{.port = &port};
        RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                    CompactDisplayRefresh::kNotReady);
        RODAK_CHECK_EQ(port.locks.load(), 0u);
    }
    {
        FakePort port;
        const CompactDisplayPortOps ops = port.Ops();
        CompactDisplaySession session;
        void* display = session.Open(ops, config);
        BuildProbe build{.port = &port, .succeed = false};
        RODAK_CHECK(session.Publish(ops, config, display, BuildProbe::Build, &build) ==
                    CompactDisplayPublish::kBuildFailed);
        RODAK_CHECK(session.state() == CompactDisplayState::kUnpublished);
        RODAK_CHECK(build.locked_during_build);
        RODAK_CHECK_EQ(port.locks.load(), port.unlocks.load());
        RODAK_CHECK_FALSE(port.held.load());
        RenderProbe render{.port = &port};
        RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                    CompactDisplayRefresh::kNotReady);
        RODAK_CHECK_EQ(port.locks.load(), 1u);
    }
    {
        FakePort port;
        const CompactDisplayPortOps ops = port.Ops();
        CompactDisplaySession session;
        void* display = session.Open(ops, config);
        RODAK_CHECK(session.Publish(ops, config, display, nullptr, nullptr) ==
                    CompactDisplayPublish::kRejected);
        RODAK_CHECK(session.Publish(ops, config, nullptr, BuildProbe::Build, nullptr) ==
                    CompactDisplayPublish::kRejected);
        // Rejected arguments leave the opened display publishable.
        RODAK_CHECK(session.state() == CompactDisplayState::kOpened);
        RODAK_CHECK_EQ(port.locks.load(), 0u);
    }
}

RODAK_TEST("Compact display session builds under the lock once and renders with bounded waits") {
    FakePort port;
    const CompactDisplayPortOps ops = port.Ops();
    const CompactDisplayConfig config{};
    CompactDisplaySession session;
    void* display = session.Open(ops, config);
    BuildProbe build{.port = &port};
    RODAK_CHECK(session.Publish(ops, config, display, BuildProbe::Build, &build) ==
                CompactDisplayPublish::kReady);
    RODAK_CHECK(session.ready());
    RODAK_CHECK_EQ(build.calls, 1u);
    RODAK_CHECK(build.locked_during_build);
    RODAK_CHECK(build.display == &g_display_token);
    RODAK_CHECK(session.Publish(ops, config, display, BuildProbe::Build, &build) ==
                CompactDisplayPublish::kRejected);
    RODAK_CHECK_EQ(build.calls, 1u);

    RenderProbe render{.port = &port};
    RODAK_CHECK(session.Refresh(ops, config, nullptr, &render) == CompactDisplayRefresh::kNotReady);
    RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                CompactDisplayRefresh::kRendered);
    RODAK_CHECK_EQ(render.calls.load(), 1u);
    RODAK_CHECK_FALSE(render.unlocked_render.load());

    // The LVGL task holds the lock: the refresh gives up after the bounded wait and skips the frame.
    std::atomic<bool> holding{false};
    std::atomic<bool> release{false};
    std::thread lvgl_task([&]() {
        port.mutex.lock();
        holding.store(true);
        while (!release.load()) {
            std::this_thread::yield();
        }
        port.mutex.unlock();
    });
    while (!holding.load()) {
        std::this_thread::yield();
    }
    const auto started = std::chrono::steady_clock::now();
    const CompactDisplayRefresh busy = session.Refresh(ops, config, RenderProbe::Render, &render);
    const auto waited = std::chrono::steady_clock::now() - started;
    release.store(true);
    lvgl_task.join();
    RODAK_CHECK(busy == CompactDisplayRefresh::kBusy);
    RODAK_CHECK(waited < std::chrono::milliseconds(50));
    RODAK_CHECK_EQ(render.calls.load(), 1u);
    RODAK_CHECK(port.max_lock_timeout_ms.load() <= config.publish_lock_timeout_ms);

    RODAK_CHECK(session.Refresh(ops, config, RenderProbe::Render, &render) ==
                CompactDisplayRefresh::kRendered);
    RODAK_CHECK_EQ(render.calls.load(), 2u);
    RODAK_CHECK_EQ(port.locks.load(), port.unlocks.load());
    RODAK_CHECK_EQ(port.opens.load(), 1u);
}

RODAK_TEST("Compact display refresh waits never exceed the refresh bound after publish") {
    FakePort port;
    const CompactDisplayPortOps ops = port.Ops();
    const CompactDisplayConfig config{.refresh_lock_timeout_ms = 5};
    CompactDisplaySession session;
    void* display = session.Open(ops, config);
    BuildProbe build{.port = &port};
    RODAK_CHECK(session.Publish(ops, config, display, BuildProbe::Build, &build) ==
                CompactDisplayPublish::kReady);
    port.max_lock_timeout_ms.store(0);
    RenderProbe render{.port = &port};
    for (int i = 0; i < 8; ++i) {
        (void)session.Refresh(ops, config, RenderProbe::Render, &render);
    }
    RODAK_CHECK_EQ(port.max_lock_timeout_ms.load(), 5u);
    // An unbounded config is refused at refresh time as well, without touching the lock.
    const uint32_t locks = port.locks.load();
    RODAK_CHECK(session.Refresh(ops, CompactDisplayConfig{.refresh_lock_timeout_ms = 0},
                                RenderProbe::Render, &render) == CompactDisplayRefresh::kNotReady);
    RODAK_CHECK_EQ(port.locks.load(), locks);
}

RODAK_TEST("Compact display refreshes racing publish only render a fully built screen") {
    for (int round = 0; round < 50; ++round) {
        FakePort port;
        const CompactDisplayPortOps ops = port.Ops();
        const CompactDisplayConfig config{.refresh_lock_timeout_ms = 1};
        CompactDisplaySession session;
        std::atomic<bool> built{false};
        std::atomic<bool> early_render{false};
        std::atomic<bool> stop{false};
        struct RenderCtx {
            std::atomic<bool>* built;
            std::atomic<bool>* early;
            FakePort* port;
        } ctx{&built, &early_render, &port};

        std::thread refresher([&]() {
            while (!stop.load(std::memory_order_acquire)) {
                (void)session.Refresh(
                    ops, config,
                    [](void* raw) {
                        auto& c = *static_cast<RenderCtx*>(raw);
                        if (!c.built->load() || !c.port->held.load()) {
                            c.early->store(true);
                        }
                    },
                    &ctx);
            }
        });
        void* display = session.Open(ops, config);
        RODAK_CHECK(display != nullptr);
        struct BuildCtx {
            std::atomic<bool>* built;
        } build_ctx{&built};
        RODAK_CHECK(session.Publish(
                        ops, config, display,
                        [](void* raw, void*) {
                            std::this_thread::sleep_for(std::chrono::microseconds(200));
                            static_cast<BuildCtx*>(raw)->built->store(true);
                            return true;
                        },
                        &build_ctx) == CompactDisplayPublish::kReady);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        stop.store(true, std::memory_order_release);
        refresher.join();
        RODAK_CHECK_FALSE(early_render.load());
        RODAK_CHECK_EQ(port.opens.load(), 1u);
        RODAK_CHECK_EQ(port.locks.load(), port.unlocks.load());
    }
}
