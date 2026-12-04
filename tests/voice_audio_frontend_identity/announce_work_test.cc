#include "test_framework.h"
#include "host_runtime.h"
#include "task_retirement_host.h"

#include <atomic>
#include <chrono>
#include <thread>

#define private public
#include "phone_os/voice_audio_frontend.h"
#undef private

namespace {
using namespace std::chrono_literals;
using rodakos::VoiceAudioFrontend;
namespace frontend_host = rodakos_test::voice_frontend;

struct Fixture {
    rodakos::AudioCodecInput input;
    VoiceAudioFrontend frontend{input};
    Fixture() { frontend_host::Reset(); }
};

template <typename T>
bool WaitFor(T predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}
}  // namespace

RODAK_TEST("SubmitAnnounceWork runs on pre-initialized wake_notify worker and enforces single slot") {
    Fixture fixture;
    RODAK_CHECK_FALSE(fixture.frontend.SubmitAnnounceWork([] {}));
    RODAK_CHECK(fixture.frontend.Init());
    RODAK_CHECK_FALSE(fixture.frontend.SubmitAnnounceWork(nullptr));

    retirement_host::Gate gate;
    std::atomic<bool> reserved_before{false};
    std::atomic<int> completed{0};
    RODAK_CHECK(fixture.frontend.SubmitAnnounceWork([&] {
        reserved_before = frontend_host::NetconnThreadInitialized();
        gate.Enter();
        ++completed;
    }));
    RODAK_CHECK(gate.Wait());
    RODAK_CHECK_FALSE(fixture.frontend.SubmitAnnounceWork([] {}));
    RODAK_CHECK_FALSE(fixture.frontend.QueueDiagnosticCommand([] {}));
    gate.Release();
    RODAK_CHECK(WaitFor([&] { return completed.load() == 1; }));
    RODAK_CHECK(reserved_before.load());
    RODAK_CHECK_EQ(frontend_host::NetconnThreadInitCount(), 1U);

    // Wait for wake_notification_active_ to clear before the next ticket.
    RODAK_CHECK(WaitFor([&] { return fixture.frontend.SubmitAnnounceWork([&] { ++completed; }); }));
    RODAK_CHECK(WaitFor([&] { return completed.load() == 2; }));
    fixture.frontend.Deinit();
}

RODAK_TEST("SubmitAnnounceWork supports reentrant Deinit and external Deinit wait barrier") {
    Fixture fixture;
    RODAK_CHECK(fixture.frontend.Init());

    std::atomic<bool> reentrant_done{false};
    RODAK_CHECK(fixture.frontend.SubmitAnnounceWork([&] {
        fixture.frontend.Deinit();
        reentrant_done = true;
    }));
    RODAK_CHECK(WaitFor([&] { return reentrant_done.load(); }));
    RODAK_CHECK(fixture.frontend.Init());

    retirement_host::Gate callback_gate;
    std::atomic<bool> callback_returned{false};
    std::atomic<bool> deinit_returned{false};
    RODAK_CHECK(fixture.frontend.SubmitAnnounceWork([&] {
        callback_gate.Enter();
        fixture.frontend.Stop();
        callback_returned = true;
    }));
    RODAK_CHECK(callback_gate.Wait());
    std::thread stopper([&] {
        fixture.frontend.Deinit();
        deinit_returned = true;
    });
    const bool stopped = WaitFor([&] {
        xSemaphoreTake(fixture.frontend.mutex_, portMAX_DELAY);
        const bool cleared = !fixture.frontend.initialized_;
        xSemaphoreGive(fixture.frontend.mutex_);
        return cleared;
    });
    const bool returned_early = deinit_returned.load();
    callback_gate.Release();
    stopper.join();
    RODAK_CHECK(stopped);
    RODAK_CHECK_FALSE(returned_early);
    RODAK_CHECK(callback_returned.load() && deinit_returned.load());
}
