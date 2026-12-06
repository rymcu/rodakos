#include "test_framework.h"
#include "host_driver.h"
#include "phone_os/light_service.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <new>
#include <string>
#include <thread>
#include <vector>

using namespace rodakos;
using namespace std::chrono_literals;

namespace {
thread_local unsigned allocations_until_failure = 0;
}

// Fails only the armed thread's N-th C++ allocation, so the service sees a real std::bad_alloc.
void* operator new(std::size_t size) {
    if (allocations_until_failure != 0 && --allocations_until_failure == 0) throw std::bad_alloc();
    if (void* value = std::malloc(size == 0 ? 1 : size)) return value;
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }

namespace {
constexpr auto kLockBound = 2s;

struct AllocationFailure {
    explicit AllocationFailure(unsigned nth) { allocations_until_failure = nth; }
    ~AllocationFailure() { allocations_until_failure = 0; }
};

// A plain mutex re-entered by its owner never returns. Exit with a named marker instead of
// waiting for the CTest timeout; the blocked thread still references this test's service.
template <typename Future>
void RequireSettled(Future& future, const std::string& path) {
    if (future.wait_for(kLockBound) == std::future_status::timeout) {
        std::fprintf(stderr, "LIGHT_LOCK_REENTRY_TIMEOUT path=%s\n", path.c_str());
        std::fflush(stderr);
        std::_Exit(3);
    }
}

template <typename Function>
auto Bounded(const std::string& path, Function function) {
    auto future = std::async(std::launch::async, std::move(function));
    RequireSettled(future, path);
    return future.get();
}

LightState Read(LightService& service, size_t index = 0) {
    LightState state;
    RODAK_CHECK(service.GetLight(index, state));
    return state;
}
LightPatch Brightness(int value) {
    LightPatch patch;
    patch.brightness_percent = value;
    return patch;
}

struct PublicPath {
    const char* name;
    std::function<void(LightService&)> run;
};

std::vector<PublicPath> LazyPublicPaths() {
    return {
        {"Init", [](LightService& service) { RODAK_CHECK(service.Init()); }},
        {"Toggle", [](LightService& service) { RODAK_CHECK(service.Toggle(0)); }},
        {"Apply", [](LightService& service) { RODAK_CHECK(service.Apply(0)); }},
        {"SetOverlay(color)", [](LightService& service) {
             RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{1, 2, 3}), ESP_OK);
         }},
        {"SetOverlay(nullopt)", [](LightService& service) {
             RODAK_CHECK_EQ(service.SetOverlay(0, std::nullopt), ESP_OK);
         }},
        {"ApplyLightPatch(index)", [](LightService& service) {
             RODAK_CHECK(service.ApplyLightPatch(0, Brightness(40)).accepted);
         }},
        {"ApplyLightPatch(id)", [](LightService& service) {
             RODAK_CHECK(service.ApplyLightPatch("accent", Brightness(40)).accepted);
         }},
        {"SetEnabled", [](LightService& service) { RODAK_CHECK(service.SetEnabled(0, true)); }},
        {"SetBrightness", [](LightService& service) { RODAK_CHECK(service.SetBrightness(0, 30)); }},
        {"SetColor", [](LightService& service) { RODAK_CHECK(service.SetColor(0, {9, 8, 7})); }},
        {"SetState", [](LightService& service) {
             RODAK_CHECK(service.SetState(0, true, 20, {7, 8, 9}));
         }},
    };
}
}

// Must stay the first case: a restored owner re-entry deadlocks the first lazy path that reaches
// it, and only this case bounds every such path.
RODAK_TEST("Light public paths take the plain lock once and never re-enter it") {
    for (const auto& path : LazyPublicPaths()) {
        fake_light::Reset();
        LightService service;
        Bounded(path.name, [&]() { path.run(service); });
        for (const auto& again : LazyPublicPaths()) {
            Bounded(std::string(again.name) + " (initialized)", [&]() { again.run(service); });
        }
        RODAK_CHECK(Bounded("IsAvailable", [&]() { return service.IsAvailable(); }));
        RODAK_CHECK_EQ(Bounded("ListLights", [&]() { return service.ListLights().size(); }), 2u);
        Bounded("GetLight", [&]() { Read(service, 1); });
        Bounded("HasOverlay", [&]() { service.HasOverlay(0); });
        RODAK_CHECK_EQ(fake_light::clear_calls.load(), 1u);
    }
}

RODAK_TEST("Light discovery uses production board descriptors and distinct logical identities") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.Init());
    const auto lights = service.ListLights();
    RODAK_CHECK_EQ(lights.size(), 2u);
    RODAK_CHECK_EQ(lights[0].id, "board_rgb");
    RODAK_CHECK_EQ(lights[0].led_count, 3u);
    RODAK_CHECK_EQ(lights[1].id, "accent");
    RODAK_CHECK_EQ(lights[1].first_led, 3u);
    RODAK_CHECK_EQ(lights[0].configuration_revision, 0u);
    RODAK_CHECK_EQ(lights[0].application, LightApplication::kDriverApplied);
    RODAK_CHECK_FALSE(lights[0].enabled);
    RODAK_CHECK_EQ(fake_light::clear_calls.load(), 1u);
    service.Init();
    RODAK_CHECK_EQ(fake_light::clear_calls.load(), 1u);
}

RODAK_TEST("Light patch captures previous state and applies production RGB scaling") {
    fake_light::Reset();
    LightService service;
    LightPatch patch;
    patch.enabled = true;
    patch.brightness_percent = 50;
    patch.color = RgbColor{255, 101, 0};
    const auto result = service.ApplyLightPatch("board_rgb", patch);
    RODAK_CHECK(result.accepted);
    RODAK_CHECK_FALSE(result.previous.enabled);
    RODAK_CHECK_EQ(result.previous.brightness_percent, 60);
    RODAK_CHECK_EQ(result.state.brightness_percent, 50);
    RODAK_CHECK_EQ(result.id, "board_rgb");
    RODAK_CHECK_EQ(result.configuration_revision, 1u);
    RODAK_CHECK_EQ(result.application, LightApplication::kDriverApplied);
    RODAK_CHECK(result.error_code.empty());
    for (size_t i = 0; i < 3; ++i) {
        const auto pixel = fake_light::Pixels()[i];
        RODAK_CHECK_EQ(pixel.red, 128u);
        RODAK_CHECK_EQ(pixel.green, 51u);
        RODAK_CHECK_EQ(pixel.blue, 0u);
    }
    RODAK_CHECK_EQ(fake_light::Pixels()[3].red, 0u);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), 1u);
}

RODAK_TEST("Light patch by identity writes the selected range only") {
    fake_light::Reset();
    LightService service;
    LightPatch patch;
    patch.enabled = true;
    patch.color = RgbColor{100, 50, 25};
    RODAK_CHECK(service.ApplyLightPatch("accent", patch).accepted);
    RODAK_CHECK_EQ(fake_light::pixel_calls.load(), 1u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 0u);
    RODAK_CHECK_EQ(fake_light::Pixels()[3].red, 60u);
    RODAK_CHECK_EQ(Read(service).configuration_revision, 0u);
    RODAK_CHECK_EQ(Read(service, 1).configuration_revision, 1u);
}

RODAK_TEST("Light native setters preserve color enable and brightness disabled semantics") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetBrightness(0, 25));
    RODAK_CHECK_FALSE(Read(service).enabled);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].blue, 0u);
    RODAK_CHECK(service.SetColor(0, {100, 80, 60}));
    RODAK_CHECK(Read(service).enabled);
    RODAK_CHECK_EQ(Read(service).brightness_percent, 25);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 25u);
    RODAK_CHECK(service.Toggle(0));
    RODAK_CHECK_FALSE(Read(service).enabled);
    RODAK_CHECK(service.SetEnabled(0, true));
    RODAK_CHECK(service.SetState(0, false, 250, {2, 4, 6}));
    RODAK_CHECK_EQ(Read(service).brightness_percent, 100);
    RODAK_CHECK_FALSE(Read(service).enabled);
    RODAK_CHECK(service.Apply(0));
    RODAK_CHECK_EQ(Read(service).configuration_revision, 6u);
}

RODAK_TEST("Light brightness zero commits enabled configuration but writes black") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 0, {255, 255, 255}));
    RODAK_CHECK(Read(service).enabled);
    for (const auto& pixel : fake_light::Pixels()) RODAK_CHECK_EQ(pixel.red, 0u);
}

RODAK_TEST("Light invalid patches and missing identities perform no driver writes") {
    fake_light::Reset();
    LightService service;
    service.Init();
    RODAK_CHECK_EQ(service.ApplyLightPatch(0, {}).error_code, "invalid-patch");
    for (int value : {-1, 101, 1000}) {
        const auto result = service.ApplyLightPatch(0, Brightness(value));
        RODAK_CHECK_FALSE(result.accepted);
        RODAK_CHECK_EQ(result.error_code, "invalid-patch");
        RODAK_CHECK_EQ(result.configuration_revision, 0u);
    }
    RODAK_CHECK_EQ(service.ApplyLightPatch("missing", Brightness(40)).error_code, "unknown-light");
    RODAK_CHECK_EQ(service.ApplyLightPatch(999, Brightness(40)).error_code, "unknown-light");
    RODAK_CHECK_FALSE(service.Toggle(999));
    RODAK_CHECK_FALSE(service.Apply(999));
    RODAK_CHECK_EQ(fake_light::pixel_calls.load(), 0u);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), 0u);
}

RODAK_TEST("Light pixel failure keeps accepted state and marks hardware unverified") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    fake_light::fail_pixel_call = fake_light::pixel_calls + 1;
    const auto result = service.ApplyLightPatch(0, Brightness(80));
    RODAK_CHECK_FALSE(result.accepted);
    RODAK_CHECK_EQ(result.error_code, "driver-write-failed");
    RODAK_CHECK_EQ(result.previous.brightness_percent, 50);
    RODAK_CHECK_EQ(result.state.brightness_percent, 50);
    RODAK_CHECK_EQ(result.configuration_revision, 1u);
    RODAK_CHECK_EQ(result.application, LightApplication::kUnverified);
    RODAK_CHECK_FALSE(Read(service).available);
    RODAK_CHECK_EQ(Read(service).brightness_percent, 50);
    RODAK_CHECK_EQ(Read(service).application, LightApplication::kUnverified);
    RODAK_CHECK_NE(Read(service).last_error, ESP_OK);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), 1u);
}

RODAK_TEST("Light partial driver-buffer failure is not reported as physical rollback") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    fake_light::fail_pixel_call = fake_light::pixel_calls + 2;
    const auto result = service.ApplyLightPatch(0, Brightness(80));
    RODAK_CHECK_FALSE(result.accepted);
    RODAK_CHECK_EQ(result.state.brightness_percent, 50);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 80u);
    RODAK_CHECK_EQ(fake_light::Pixels()[1].red, 50u);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), 1u);
}

RODAK_TEST("Light refresh failure retains revision and next success can recover") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    fake_light::fail_refresh = true;
    RODAK_CHECK_FALSE(service.SetColor(0, {200, 150, 100}));
    RODAK_CHECK_EQ(Read(service).color.red, 100);
    RODAK_CHECK_EQ(Read(service).configuration_revision, 1u);
    RODAK_CHECK_FALSE(Read(service).available);
    fake_light::fail_refresh = false;
    const auto result = service.ApplyLightPatch(0, Brightness(75));
    RODAK_CHECK(result.accepted);
    RODAK_CHECK_EQ(result.previous.color.red, 100);
    RODAK_CHECK_EQ(result.state.color.red, 100);
    RODAK_CHECK_EQ(result.configuration_revision, 2u);
    RODAK_CHECK(Read(service).available);
    RODAK_CHECK_EQ(Read(service).last_error, ESP_OK);
}

RODAK_TEST("Light missing board handle rejects without accepting software state") {
    fake_light::Reset();
    fake_light::unavailable = true;
    LightService service;
    const auto result = service.ApplyLightPatch("board_rgb", Brightness(10));
    RODAK_CHECK_FALSE(result.accepted);
    RODAK_CHECK_EQ(result.error_code, "driver-unavailable");
    RODAK_CHECK_EQ(result.state.brightness_percent, 60);
    RODAK_CHECK_EQ(result.configuration_revision, 0u);
    RODAK_CHECK_EQ(fake_light::pixel_calls.load(), 0u);
}

RODAK_TEST("Light discovery clear failure remains unverified until successful application") {
    fake_light::Reset();
    fake_light::fail_clear = true;
    LightService service;
    service.Init();
    RODAK_CHECK_FALSE(Read(service).available);
    RODAK_CHECK_EQ(Read(service).application, LightApplication::kUnverified);
    RODAK_CHECK(service.SetEnabled(0, true));
    RODAK_CHECK(Read(service).available);
}

RODAK_TEST("Light snapshot and subsequent patch serialize across blocked driver refresh") {
    fake_light::Reset();
    LightService service;
    service.Init();
    std::promise<void> entered, release;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future().share();
    std::atomic<bool> first{true};
    fake_light::before_refresh = [&]() {
        if (first.exchange(false)) {
            entered.set_value();
            release_future.wait();
        }
    };
    LightPatch patch;
    patch.enabled = true;
    patch.color = RgbColor{101, 102, 103};
    auto writer = std::async(std::launch::async, [&]() { return service.ApplyLightPatch(0, patch); });
    entered_future.wait();
    auto next_writer = std::async(std::launch::async, [&]() {
        return service.ApplyLightPatch(0, Brightness(25));
    });
    auto reader = std::async(std::launch::async, [&]() { return Read(service); });
    const bool writer_blocked = next_writer.wait_for(20ms) == std::future_status::timeout;
    const bool reader_blocked = reader.wait_for(20ms) == std::future_status::timeout;
    release.set_value();
    const auto first_result = writer.get();
    const auto second_result = next_writer.get();
    reader.get();
    fake_light::before_refresh = {};
    RODAK_CHECK(writer_blocked);
    RODAK_CHECK(reader_blocked);
    RODAK_CHECK(first_result.accepted);
    RODAK_CHECK_EQ(first_result.configuration_revision, 1u);
    RODAK_CHECK_EQ(first_result.state.brightness_percent, 60);
    RODAK_CHECK(second_result.accepted);
    RODAK_CHECK(second_result.previous.enabled);
    RODAK_CHECK_EQ(second_result.previous.color.red, 101);
    RODAK_CHECK_EQ(second_result.state.brightness_percent, 25);
    RODAK_CHECK_EQ(second_result.configuration_revision, 2u);
    RODAK_CHECK_EQ(Read(service).color.red, 101);
}

RODAK_TEST("Light native toggles never lose concurrent updates") {
    fake_light::Reset();
    LightService service;
    service.Init();
    std::atomic<unsigned> accepted{0};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 4; ++i) {
        threads.emplace_back([&]() {
            for (unsigned j = 0; j < 25; ++j) if (service.Toggle(0)) ++accepted;
        });
    }
    for (auto& thread : threads) thread.join();
    RODAK_CHECK_EQ(accepted.load(), 100u);
    RODAK_CHECK_FALSE(Read(service).enabled);
    RODAK_CHECK_EQ(Read(service).configuration_revision, 100u);
}

RODAK_TEST("Light overlay writes over the user setting without changing configuration") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    const auto before = Read(service);
    RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{0, 200, 10}), ESP_OK);
    RODAK_CHECK(service.HasOverlay(0));
    for (size_t i = 0; i < 3; ++i) {
        RODAK_CHECK_EQ(fake_light::Pixels()[i].red, 0u);
        RODAK_CHECK_EQ(fake_light::Pixels()[i].green, 200u);
        RODAK_CHECK_EQ(fake_light::Pixels()[i].blue, 10u);
    }
    const auto during = Read(service);
    RODAK_CHECK_EQ(during.configuration_revision, before.configuration_revision);
    RODAK_CHECK_EQ(during.brightness_percent, 50);
    RODAK_CHECK_EQ(during.color.red, 100);
    RODAK_CHECK(during.enabled);
}

RODAK_TEST("Light overlay removal restores the latest user configuration") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{0, 200, 10}), ESP_OK);
    RODAK_CHECK_EQ(service.SetOverlay(0, std::nullopt), ESP_OK);
    RODAK_CHECK_FALSE(service.HasOverlay(0));
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 50u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].green, 40u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].blue, 30u);
    const unsigned refreshes = fake_light::refresh_calls;
    RODAK_CHECK_EQ(service.SetOverlay(0, std::nullopt), ESP_OK);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), refreshes);
}

RODAK_TEST("Light patch during an overlay commits and reports driver-applied but stays covered") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{0, 200, 10}), ESP_OK);
    const auto result = service.ApplyLightPatch(0, Brightness(80));
    RODAK_CHECK(result.accepted);
    RODAK_CHECK_EQ(result.application, LightApplication::kDriverApplied);
    RODAK_CHECK_EQ(result.configuration_revision, 2u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].green, 200u);
    RODAK_CHECK_EQ(service.SetOverlay(0, std::nullopt), ESP_OK);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 80u);
}

RODAK_TEST("Light overlay restore failure marks the light unverified") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{0, 200, 10}), ESP_OK);
    fake_light::fail_refresh = true;
    RODAK_CHECK(service.SetOverlay(0, std::nullopt) != ESP_OK);
    const auto state = Read(service);
    RODAK_CHECK_FALSE(state.available);
    RODAK_CHECK_EQ(state.application, LightApplication::kUnverified);
    RODAK_CHECK_EQ(state.configuration_revision, 1u);
}

RODAK_TEST("Light overlay rejects an unknown index") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK_EQ(service.SetOverlay(99, RgbColor{1, 2, 3}), ESP_ERR_INVALID_ARG);
    RODAK_CHECK_FALSE(service.HasOverlay(99));
}

RODAK_TEST("Light first lazy discovery commits once while concurrent public callers wait") {
    fake_light::Reset();
    LightService service;
    std::promise<void> entered, release;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future().share();
    std::atomic<unsigned> clears_seen{0};
    fake_light::before_clear = [&]() {
        if (clears_seen++ == 0) {
            entered.set_value();
            release_future.wait();
        }
    };
    LightPatch first;
    first.enabled = true;
    first.color = RgbColor{101, 102, 103};
    auto discoverer = std::async(std::launch::async, [&]() {
        return service.ApplyLightPatch("board_rgb", first);
    });
    const bool discovering = entered_future.wait_for(kLockBound) == std::future_status::ready;
    auto toggle = std::async(std::launch::async, [&]() { return service.Toggle(1); });
    auto overlay = std::async(std::launch::async, [&]() {
        return service.SetOverlay(1, RgbColor{0, 0, 9});
    });
    auto patch = std::async(std::launch::async, [&]() {
        return service.ApplyLightPatch(0, Brightness(30));
    });
    auto init = std::async(std::launch::async, [&]() { return service.Init(); });
    auto snapshot = std::async(std::launch::async, [&]() { return service.ListLights().size(); });
    std::this_thread::sleep_for(20ms);
    const auto pending = [](auto& future) {
        return future.wait_for(0ms) == std::future_status::timeout;
    };
    const bool all_waiting = pending(discoverer) && pending(toggle) && pending(overlay) &&
                             pending(patch) && pending(init) && pending(snapshot);
    if (discovering) release.set_value();
    RequireSettled(discoverer, "concurrent ApplyLightPatch(id)");
    RequireSettled(toggle, "concurrent Toggle");
    RequireSettled(overlay, "concurrent SetOverlay");
    RequireSettled(patch, "concurrent ApplyLightPatch(index)");
    RequireSettled(init, "concurrent Init");
    RequireSettled(snapshot, "concurrent ListLights");
    const auto first_result = discoverer.get();
    const bool toggled = toggle.get();
    const esp_err_t overlay_err = overlay.get();
    const auto patch_result = patch.get();
    const bool available = init.get();
    const size_t listed = snapshot.get();
    fake_light::before_clear = {};

    RODAK_CHECK(discovering);
    RODAK_CHECK(all_waiting);
    RODAK_CHECK_EQ(fake_light::clear_calls.load(), 1u);
    RODAK_CHECK(first_result.accepted);
    RODAK_CHECK_FALSE(first_result.previous.enabled);
    RODAK_CHECK_EQ(first_result.configuration_revision, 1u);
    RODAK_CHECK(toggled);
    RODAK_CHECK_EQ(overlay_err, ESP_OK);
    RODAK_CHECK(patch_result.accepted);
    RODAK_CHECK(patch_result.previous.enabled);
    RODAK_CHECK_EQ(patch_result.previous.color.red, 101);
    RODAK_CHECK_EQ(patch_result.configuration_revision, 2u);
    RODAK_CHECK(available);
    RODAK_CHECK_EQ(listed, 2u);
    RODAK_CHECK_EQ(Read(service).brightness_percent, 30);
    RODAK_CHECK_EQ(Read(service, 1).configuration_revision, 1u);
    RODAK_CHECK(service.HasOverlay(1));
}

RODAK_TEST("Light discovery allocation failure publishes no partial light table") {
    bool completed = false;
    unsigned injected = 0;
    for (unsigned nth = 1; !completed && nth < 256; ++nth) {
        fake_light::Reset();
        LightService service;
        bool threw = false;
        {
            AllocationFailure failure(nth);
            try {
                completed = service.Init();
            } catch (const std::bad_alloc&) {
                threw = true;
            }
        }
        if (!threw) break;
        ++injected;
        const unsigned clears = fake_light::clear_calls;
        RODAK_CHECK(clears <= 1u);
        const size_t listed = Bounded("ListLights after discovery OOM", [&]() {
            return service.ListLights().size();
        });
        RODAK_CHECK_EQ(listed, 0u);
        RODAK_CHECK_FALSE(service.IsAvailable());
        RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{1, 2, 3}), ESP_ERR_INVALID_ARG);
        RODAK_CHECK_EQ(service.ApplyLightPatch(0, Brightness(10)).error_code, "unknown-light");
        RODAK_CHECK_FALSE(service.Toggle(0));
        RODAK_CHECK_FALSE(service.Init());
        RODAK_CHECK_EQ(fake_light::clear_calls.load(), clears);
        RODAK_CHECK_EQ(fake_light::pixel_calls.load(), 0u);
    }
    RODAK_CHECK(completed);
    RODAK_CHECK(injected >= 4u);
}

RODAK_TEST("Light allocation failure inside a patch keeps accepted state and releases the lock") {
    fake_light::Reset();
    // Longer than the small-string buffer, so copying the identity into the receipt allocates.
    fake_light::SetPrimaryId("board_rgb_identity_beyond_sso");
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    const unsigned pixels = fake_light::pixel_calls;
    const unsigned refreshes = fake_light::refresh_calls;
    bool threw = false;
    {
        AllocationFailure failure(1);
        try {
            service.ApplyLightPatch(0, Brightness(80));
        } catch (const std::bad_alloc&) {
            threw = true;
        }
    }
    RODAK_CHECK(threw);
    RODAK_CHECK_EQ(fake_light::pixel_calls.load(), pixels);
    RODAK_CHECK_EQ(fake_light::refresh_calls.load(), refreshes);
    const auto state = Bounded("GetLight after patch OOM", [&]() { return Read(service); });
    RODAK_CHECK_EQ(state.configuration_revision, 1u);
    RODAK_CHECK_EQ(state.brightness_percent, 50);
    RODAK_CHECK(state.available);
    RODAK_CHECK_EQ(state.application, LightApplication::kDriverApplied);
    const auto result = Bounded("ApplyLightPatch after patch OOM", [&]() {
        return service.ApplyLightPatch("board_rgb_identity_beyond_sso", Brightness(80));
    });
    RODAK_CHECK(result.accepted);
    RODAK_CHECK_EQ(result.previous.brightness_percent, 50);
    RODAK_CHECK_EQ(result.configuration_revision, 2u);
}

RODAK_TEST("Light overlay restore failure keeps configuration and the next patch recovers") {
    fake_light::Reset();
    LightService service;
    RODAK_CHECK(service.SetState(0, true, 50, {100, 80, 60}));
    RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{0, 200, 10}), ESP_OK);
    fake_light::fail_refresh = true;
    RODAK_CHECK_EQ(service.SetOverlay(0, std::nullopt), ESP_FAIL);
    const auto failed = Read(service);
    RODAK_CHECK_FALSE(service.HasOverlay(0));
    RODAK_CHECK_FALSE(failed.available);
    RODAK_CHECK_EQ(failed.last_error, ESP_FAIL);
    RODAK_CHECK_EQ(failed.application, LightApplication::kUnverified);
    RODAK_CHECK_EQ(failed.configuration_revision, 1u);
    RODAK_CHECK(failed.enabled);
    RODAK_CHECK_EQ(failed.brightness_percent, 50);
    RODAK_CHECK_EQ(failed.color.red, 100);
    RODAK_CHECK_EQ(failed.color.green, 80);
    RODAK_CHECK_EQ(failed.color.blue, 60);

    // A failed overlay write keeps the requested overlay and leaves the accepted state untouched.
    RODAK_CHECK_EQ(service.SetOverlay(0, RgbColor{1, 2, 3}), ESP_FAIL);
    RODAK_CHECK(service.HasOverlay(0));
    RODAK_CHECK_EQ(Read(service).configuration_revision, 1u);
    RODAK_CHECK_EQ(Read(service).last_error, ESP_FAIL);
    fake_light::fail_refresh = false;
    RODAK_CHECK_EQ(service.SetOverlay(0, std::nullopt), ESP_OK);

    const auto result = service.ApplyLightPatch(0, Brightness(70));
    RODAK_CHECK(result.accepted);
    RODAK_CHECK_EQ(result.previous.brightness_percent, 50);
    RODAK_CHECK_EQ(result.configuration_revision, 2u);
    const auto recovered = Read(service);
    RODAK_CHECK(recovered.available);
    RODAK_CHECK_EQ(recovered.last_error, ESP_OK);
    RODAK_CHECK_EQ(recovered.application, LightApplication::kDriverApplied);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].red, 70u);
    RODAK_CHECK_EQ(fake_light::Pixels()[0].green, 56u);
}
