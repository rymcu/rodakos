#include "phone_os/cloud_binding_coordinator.h"

#include "test_framework.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace {

using rodakos::CloudBindingCoordinator;
using rodakos::CloudBindingTransition;
using rodakos::CloudBindingTransitionKind;

}  // namespace

RODAK_TEST("CloudBindingCoordinator runs six-step unbind teardown in order and fences stale epochs") {
    CloudBindingCoordinator coordinator;
    std::vector<std::string> events;
    coordinator.SetHooks({
        .on_inbox_unbound = [&] { events.push_back("inbox_unbound"); },
        .on_inbox_bound = [&] { events.push_back("inbox_bound"); },
        .on_appearance_forget = [&] { events.push_back("appearance_forget"); },
        .on_stop_camera_stream = [&] { events.push_back("stop_camera"); },
        .on_stop_display_stream = [&] { events.push_back("stop_display"); },
        .on_stop_voice = [&] { events.push_back("stop_voice"); },
        .on_stop_mqtt = [&] { events.push_back("stop_mqtt"); },
        .on_mqtt_reconnect = [&] { events.push_back("mqtt_reconnect"); },
    });

    RODAK_CHECK_FALSE(coordinator.ApplyTransition({CloudBindingTransitionKind::kNone, 1, 0}));
    RODAK_CHECK(events.empty());

    RODAK_CHECK(coordinator.ApplyTransition({CloudBindingTransitionKind::kUnbound, 2, 1}));
    const std::vector<std::string> expected_unbind = {
        "inbox_unbound", "appearance_forget", "stop_camera",
        "stop_display",  "stop_voice",        "stop_mqtt",
    };
    RODAK_CHECK(events == expected_unbind);

    // Duplicate delivery of the same unbind epoch is a no-op.
    events.clear();
    RODAK_CHECK_FALSE(coordinator.ApplyTransition({CloudBindingTransitionKind::kUnbound, 2, 1}));
    RODAK_CHECK(events.empty());

    // New identity binding resets Inbox and reconnects MQTT.
    RODAK_CHECK(coordinator.ApplyTransition({CloudBindingTransitionKind::kBoundNewIdentity, 3, 1}));
    const std::vector<std::string> expected_bound = {"inbox_bound", "mqtt_reconnect"};
    RODAK_CHECK(events == expected_bound);

    // Duplicate delivery of the same bound epoch does not clear Inbox again.
    events.clear();
    RODAK_CHECK_FALSE(
        coordinator.ApplyTransition({CloudBindingTransitionKind::kBoundNewIdentity, 3, 1}));
    RODAK_CHECK(events.empty());

    // A delayed older unbind epoch cannot tear down the newer binding.
    RODAK_CHECK_FALSE(coordinator.ApplyTransition({CloudBindingTransitionKind::kUnbound, 2, 1}));
    RODAK_CHECK(events.empty());
}

RODAK_TEST("CloudBindingCoordinator preserves Inbox on same-identity refresh and resets on A to B") {
    CloudBindingCoordinator coordinator;
    unsigned inbox_resets = 0;
    unsigned mqtt_reconnects = 0;
    coordinator.SetHooks({
        .on_inbox_bound = [&] { ++inbox_resets; },
        .on_mqtt_reconnect = [&] { ++mqtt_reconnects; },
    });

    // Identity A binds at epoch 2.
    RODAK_CHECK(coordinator.ApplyTransition({CloudBindingTransitionKind::kBoundNewIdentity, 2, 0}));
    RODAK_CHECK_EQ(inbox_resets, 1u);
    RODAK_CHECK_EQ(mqtt_reconnects, 1u);

    // Same-identity token/route refresh keeps Inbox todos intact while reconnecting MQTT.
    RODAK_CHECK(
        coordinator.ApplyTransition({CloudBindingTransitionKind::kBoundSameIdentityRefresh, 2, 0}));
    RODAK_CHECK_EQ(inbox_resets, 1u);
    RODAK_CHECK_EQ(mqtt_reconnects, 2u);

    // Replacement identity B arrives at epoch 4 and resets Inbox.
    RODAK_CHECK(coordinator.ApplyTransition({CloudBindingTransitionKind::kBoundNewIdentity, 4, 1}));
    RODAK_CHECK_EQ(inbox_resets, 2u);
    RODAK_CHECK_EQ(mqtt_reconnects, 3u);
}

RODAK_TEST("CloudBindingCoordinator enforces system-wide single-flight operation admission") {
    CloudBindingCoordinator coordinator;
    RODAK_CHECK_FALSE(coordinator.IsOperationInProgress());
    RODAK_CHECK(coordinator.TryBeginOperation());
    RODAK_CHECK(coordinator.IsOperationInProgress());
    RODAK_CHECK_FALSE(coordinator.TryBeginOperation());

    std::atomic<int> concurrent_wins{0};
    std::thread racer([&] {
        if (coordinator.TryBeginOperation()) ++concurrent_wins;
    });
    racer.join();
    RODAK_CHECK_EQ(concurrent_wins.load(), 0);

    coordinator.EndOperation();
    RODAK_CHECK_FALSE(coordinator.IsOperationInProgress());
    RODAK_CHECK(coordinator.TryBeginOperation());
    coordinator.EndOperation();
}
