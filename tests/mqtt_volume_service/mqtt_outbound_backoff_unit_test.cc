// Mirrors the service test TUs: only these standard headers precede the
// `#define private public` include, and this target builds as C++17.
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>

#define private public
#include "phone_os/mqtt_credential_refresh_backoff.h"
#include "phone_os/mqtt_outbound_queue.h"
#undef private

#include "test_framework.h"

#include <stdexcept>
#include <type_traits>

using namespace rodakos;

namespace {

struct Publication {
    int id = 0;
    std::string payload;
};

struct Receipt {
    int id = 0;
    std::string payload;
};

using Queue = MqttOutboundQueue<Publication, Receipt>;

static_assert(!std::is_copy_constructible<Queue>::value, "queue must not split its byte total");
static_assert(!std::is_move_constructible<Queue>::value, "queue must not split its byte total");
static_assert(!std::is_copy_assignable<Queue>::value, "queue must not split its byte total");
static_assert(!std::is_move_assignable<Queue>::value, "queue must not split its byte total");
static_assert(!std::is_copy_constructible<MqttReliablePublishTracker>::value, "pinned value");
static_assert(!std::is_move_constructible<MqttReliablePublishTracker>::value, "pinned value");
static_assert(!std::is_copy_constructible<MqttRetryBackoff>::value, "pinned value");
static_assert(!std::is_copy_constructible<MqttCredentialRefreshBackoff>::value, "pinned value");
static_assert(!std::is_move_constructible<MqttCredentialRefreshBackoff>::value, "pinned value");
static_assert(!std::is_copy_constructible<MqttNetworkRouteState>::value, "pinned value");
static_assert(!std::is_move_constructible<MqttNetworkRouteState>::value, "pinned value");

struct Dispatcher {
    bool accept = true;
    int calls = 0;
    bool operator()() {
        ++calls;
        return accept;
    }
};

Publication Make(int id, size_t bytes) { return {id, std::string(bytes, 'p')}; }

size_t SumBytes(const Queue& queue) {
    size_t total = 0;
    for (const auto& publication : queue.publications()) total += publication.payload.size();
    return total;
}

}  // namespace

RODAK_TEST("outbound queue admits up to the count limit in FIFO order") {
    Queue queue;
    Dispatcher dispatch;
    for (int index = 0; index < 8; ++index)
        RODAK_CHECK(queue.PushPublication(Make(index, 10), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.PushPublication(Make(8, 1), dispatch) == Queue::Admission::kCountLimit);
    RODAK_CHECK_EQ(queue.publication_count(), size_t{8});
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{80});
    Publication out;
    for (int index = 0; index < 8; ++index) {
        RODAK_CHECK(queue.PopPublication(out));
        RODAK_CHECK_EQ(out.id, index);
        RODAK_CHECK_EQ(queue.publication_bytes(), SumBytes(queue));
    }
    RODAK_CHECK_FALSE(queue.PopPublication(out));
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{0});
}

RODAK_TEST("outbound queue byte budget is exact and released by pop") {
    Queue queue;
    Dispatcher dispatch;
    RODAK_CHECK(queue.PushPublication(Make(0, 64 * 1024), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.PushPublication(Make(1, 64 * 1024), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.CheckPublicationBudget(0) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.PushPublication(Make(2, 1), dispatch) == Queue::Admission::kByteLimit);
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{128 * 1024});
    Publication out;
    RODAK_CHECK(queue.PopPublication(out));
    RODAK_CHECK(queue.PushPublication(Make(3, 64 * 1024), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.CheckPublicationBudget(1) == Queue::Admission::kByteLimit);
}

RODAK_TEST("outbound queue reports count before bytes when both budgets are full") {
    Queue queue;
    Dispatcher dispatch;
    for (int index = 0; index < 8; ++index)
        RODAK_CHECK(queue.PushPublication(Make(index, 16 * 1024), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{128 * 1024});
    RODAK_CHECK(queue.CheckPublicationBudget(1) == Queue::Admission::kCountLimit);
    RODAK_CHECK(queue.PushPublication(Make(8, 1), dispatch) == Queue::Admission::kCountLimit);
}

RODAK_TEST("outbound queue rolls back publication and receipt when wakeup fails") {
    Queue queue;
    Dispatcher dispatch{false};
    RODAK_CHECK(queue.PushPublication(Make(0, 100), dispatch) ==
                Queue::Admission::kWakeupUnavailable);
    RODAK_CHECK_EQ(queue.publication_count(), size_t{0});
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{0});
    RODAK_CHECK_FALSE(queue.wakeup_pending());
    RODAK_CHECK_FALSE(queue.PushReceipt({1, "r"}, dispatch));
    RODAK_CHECK_EQ(queue.receipt_count(), size_t{0});
    RODAK_CHECK_EQ(dispatch.calls, 2);
    dispatch.accept = true;
    RODAK_CHECK(queue.PushPublication(Make(2, 100), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{100});
}

RODAK_TEST("outbound queue keeps byte total when payload copy throws") {
    struct Throwing {
        std::string payload;
        Throwing() = default;
        Throwing(std::string value) : payload(std::move(value)) {}
        Throwing(Throwing&& other) : payload(std::move(other.payload)) {
            if (payload == "throw") throw std::runtime_error("allocation");
        }
        Throwing& operator=(Throwing&&) = default;
    };
    using ThrowingQueue = MqttOutboundQueue<Throwing, Receipt>;
    ThrowingQueue queue;
    Dispatcher dispatch;
    RODAK_CHECK(queue.PushPublication(Throwing("ok"), dispatch) == ThrowingQueue::Admission::kAccepted);
    bool threw = false;
    try {
        queue.PushPublication(Throwing("throw"), dispatch);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    RODAK_CHECK(threw);
    RODAK_CHECK_EQ(queue.publication_count(), size_t{1});
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{2});
}

RODAK_TEST("outbound queue coalesces producers onto one wakeup until consumed") {
    Queue queue;
    Dispatcher dispatch;
    RODAK_CHECK(queue.PushPublication(Make(0, 1), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.PushReceipt({0, "r"}, dispatch));
    RODAK_CHECK(queue.PushPublication(Make(1, 1), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK_EQ(dispatch.calls, 1);
    RODAK_CHECK(queue.wakeup_pending());
    queue.OnWakeupConsumed();
    RODAK_CHECK(queue.PushReceipt({1, "r"}, dispatch));
    RODAK_CHECK_EQ(dispatch.calls, 2);
    // A failed post while a wakeup is already pending still rides on that wakeup.
    dispatch.accept = false;
    RODAK_CHECK(queue.PushReceipt({2, "r"}, dispatch));
    RODAK_CHECK_EQ(dispatch.calls, 2);
}

RODAK_TEST("outbound queue epoch clear keeps the client-scoped wakeup") {
    Queue queue;
    Dispatcher dispatch;
    RODAK_CHECK(queue.PushPublication(Make(0, 5), dispatch) == Queue::Admission::kAccepted);
    RODAK_CHECK(queue.PushReceipt({0, "r"}, dispatch));
    queue.ClearPayloads();
    RODAK_CHECK_EQ(queue.publication_count(), size_t{0});
    RODAK_CHECK_EQ(queue.publication_bytes(), size_t{0});
    RODAK_CHECK_EQ(queue.receipt_count(), size_t{0});
    RODAK_CHECK(queue.wakeup_pending());
    queue.ResetWakeup();
    RODAK_CHECK_FALSE(queue.wakeup_pending());
}

RODAK_TEST("outbound queue receipt limit and FIFO") {
    Queue queue;
    Dispatcher dispatch;
    for (int index = 0; index < 8; ++index) RODAK_CHECK(queue.PushReceipt({index, "r"}, dispatch));
    RODAK_CHECK(queue.receipts_full());
    RODAK_CHECK_FALSE(queue.PushReceipt({8, "r"}, dispatch));
    Receipt out;
    for (int index = 0; index < 8; ++index) {
        RODAK_CHECK(queue.PopReceipt(out));
        RODAK_CHECK_EQ(out.id, index);
    }
    RODAK_CHECK_FALSE(queue.PopReceipt(out));
}

RODAK_TEST("reliable tracker detects PUBACK that arrives before Track") {
    MqttReliablePublishTracker tracker;
    const uint64_t before = tracker.sequence();
    RODAK_CHECK_FALSE(tracker.OnPublished(7, 42));
    RODAK_CHECK(tracker.AcknowledgedSince(7, 42, before));
    RODAK_CHECK_FALSE(tracker.AcknowledgedSince(7, 42, tracker.sequence()));
    RODAK_CHECK_FALSE(tracker.AcknowledgedSince(8, 42, before));
    tracker.Track(7, 42, true, "t", "p");
    RODAK_CHECK(tracker.pending().acknowledged);
}

RODAK_TEST("reliable tracker wakes only for the tracked publish") {
    MqttReliablePublishTracker tracker;
    tracker.Track(3, 9, false, "t", "p");
    RODAK_CHECK_FALSE(tracker.OnPublished(3, 10));
    RODAK_CHECK_FALSE(tracker.OnPublished(4, 9));
    RODAK_CHECK_FALSE(tracker.pending().acknowledged);
    RODAK_CHECK(tracker.OnPublished(3, 9));
    RODAK_CHECK(tracker.pending().acknowledged);
    RODAK_CHECK_FALSE(tracker.OnDeleted(3, 10));
    RODAK_CHECK(tracker.OnDeleted(3, 9));
    RODAK_CHECK_EQ(tracker.pending().message_id, -1);
}

RODAK_TEST("reliable tracker evicts the oldest of four recent events") {
    MqttReliablePublishTracker tracker;
    const uint64_t before = tracker.sequence();
    for (int id = 1; id <= 5; ++id) tracker.OnPublished(1, id);
    RODAK_CHECK_FALSE(tracker.AcknowledgedSince(1, 1, before));
    for (int id = 2; id <= 5; ++id) RODAK_CHECK(tracker.AcknowledgedSince(1, id, before));
}

RODAK_TEST("reliable tracker detach keeps the sequence monotonic") {
    MqttReliablePublishTracker tracker;
    tracker.OnPublished(1, 5);
    tracker.Track(1, 6, false, "t", "p");
    const uint64_t before_detach = tracker.sequence();
    tracker.ResetOnDetach();
    RODAK_CHECK_EQ(tracker.sequence(), before_detach);
    RODAK_CHECK_EQ(tracker.pending().message_id, -1);
    RODAK_CHECK_FALSE(tracker.AcknowledgedSince(1, 5, 0));
    // A new client reuses message ids; only events after the snapshot count.
    tracker.OnPublished(2, 5);
    RODAK_CHECK(tracker.sequence() > before_detach);
    RODAK_CHECK(tracker.AcknowledgedSince(2, 5, before_detach));
}

RODAK_TEST("retry backoff doubles from two seconds to a sixty second ceiling") {
    MqttRetryBackoff backoff;
    const std::array<int, 8> expected = {2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
    for (int delay : expected) {
        RODAK_CHECK_EQ(backoff.delay_ms(), delay);
        backoff.Advance();
    }
    backoff.Reset();
    RODAK_CHECK_EQ(backoff.delay_ms(), 2000);
}

RODAK_TEST("credential refresh replacement retry schedules and resets") {
    MqttCredentialRefreshBackoff refresh;
    RODAK_CHECK(refresh.ReplacementRetryDue(0));
    RODAK_CHECK_EQ(refresh.ScheduleReplacementRetry(1000), 2000);
    RODAK_CHECK_FALSE(refresh.ReplacementRetryDue(2999));
    RODAK_CHECK(refresh.ReplacementRetryDue(3000));
    RODAK_CHECK_EQ(refresh.ScheduleReplacementRetry(3000), 4000);
    RODAK_CHECK_EQ(refresh.next_replacement_delay_ms(), 8000);
    refresh.ResetReplacementRetry();
    RODAK_CHECK(refresh.ReplacementRetryDue(0));
    RODAK_CHECK_EQ(refresh.next_replacement_delay_ms(), 2000);
}

RODAK_TEST("credential refresh reports voice edges once") {
    using Edge = MqttCredentialRefreshBackoff::VoiceEdge;
    MqttCredentialRefreshBackoff refresh;
    RODAK_CHECK(refresh.UpdateVoiceActive(false) == Edge::kUnchanged);
    RODAK_CHECK(refresh.UpdateVoiceActive(true) == Edge::kDeferred);
    RODAK_CHECK(refresh.UpdateVoiceActive(true) == Edge::kUnchanged);
    RODAK_CHECK(refresh.deferred_for_voice());
    RODAK_CHECK(refresh.UpdateVoiceActive(false) == Edge::kResumed);
    RODAK_CHECK(refresh.UpdateVoiceActive(false) == Edge::kUnchanged);
}

RODAK_TEST("credential refresh clears a stale voice deferral without a resume edge") {
    using Edge = MqttCredentialRefreshBackoff::VoiceEdge;
    MqttCredentialRefreshBackoff refresh;
    refresh.MarkRestartPending();
    refresh.ScheduleReplacementRetry(100);
    RODAK_CHECK(refresh.UpdateVoiceActive(true) == Edge::kDeferred);
    refresh.ClearVoiceDeferral();
    RODAK_CHECK_FALSE(refresh.deferred_for_voice());
    RODAK_CHECK(refresh.restart_pending());
    RODAK_CHECK_FALSE(refresh.ReplacementRetryDue(0));
    RODAK_CHECK_EQ(refresh.next_replacement_delay_ms(), 4000);
    RODAK_CHECK(refresh.UpdateVoiceActive(false) == Edge::kUnchanged);
    RODAK_CHECK(refresh.UpdateVoiceActive(true) == Edge::kDeferred);
    refresh.ClearVoiceDeferral();
    refresh.ClearVoiceDeferral();
    RODAK_CHECK_FALSE(refresh.deferred_for_voice());
}

RODAK_TEST("credential refresh reset clears restart and voice state") {
    MqttCredentialRefreshBackoff refresh;
    refresh.MarkRestartPending();
    refresh.UpdateVoiceActive(true);
    refresh.ScheduleReplacementRetry(100);
    refresh.Reset();
    RODAK_CHECK_FALSE(refresh.restart_pending());
    RODAK_CHECK_FALSE(refresh.deferred_for_voice());
    RODAK_CHECK(refresh.ReplacementRetryDue(0));
    RODAK_CHECK_EQ(refresh.next_replacement_delay_ms(), 2000);
}

RODAK_TEST("network route deduplicates GOT_IP and classifies the first route") {
    using Observation = MqttNetworkRouteState::Observation;
    MqttNetworkRouteState route;
    RODAK_CHECK(route.Observe(1, 2, 3) == Observation::kFirstRoute);
    const uint64_t first = route.generation();
    RODAK_CHECK(route.Observe(1, 2, 3) == Observation::kSameRoute);
    RODAK_CHECK_EQ(route.generation(), first);
    RODAK_CHECK(route.Observe(1, 2, 4) == Observation::kChangedRoute);
    RODAK_CHECK(route.generation() > first);
}

RODAK_TEST("network route baseline never overwrites a newer GOT_IP") {
    using Observation = MqttNetworkRouteState::Observation;
    MqttNetworkRouteState route;
    route.Observe(9, 9, 9);
    const uint64_t generation = route.generation();
    route.SeedBaseline(1, 2, 3);
    RODAK_CHECK_EQ(route.address(), 9u);
    RODAK_CHECK_EQ(route.generation(), generation);
    MqttNetworkRouteState seeded;
    seeded.SeedBaseline(1, 2, 3);
    RODAK_CHECK(seeded.valid());
    RODAK_CHECK_EQ(seeded.generation(), uint64_t{0});
    RODAK_CHECK(seeded.Observe(1, 2, 3) == Observation::kSameRoute);
}

RODAK_TEST("network route refresh superseded by a newer route stays scheduled") {
    MqttNetworkRouteState route;
    route.Observe(1, 1, 1);
    route.Observe(2, 2, 2);
    route.ScheduleRefresh();
    uint64_t captured = 0;
    RODAK_CHECK(route.CaptureRefresh(captured));
    RODAK_CHECK(route.IsCurrent(captured));
    RODAK_CHECK_FALSE(route.RefreshSuperseded());
    route.Observe(3, 3, 3);
    RODAK_CHECK_FALSE(route.IsCurrent(captured));
    RODAK_CHECK(route.RefreshSuperseded());
    RODAK_CHECK(route.CompleteRefresh());
    RODAK_CHECK(route.refresh_scheduled());
    RODAK_CHECK(route.CaptureRefresh(captured));
    RODAK_CHECK_FALSE(route.CompleteRefresh());
    RODAK_CHECK_FALSE(route.refresh_scheduled());
}

RODAK_TEST("network route capture without a refresh leaves it unscheduled") {
    MqttNetworkRouteState route;
    route.Observe(1, 1, 1);
    uint64_t captured = 99;
    RODAK_CHECK_FALSE(route.CaptureRefresh(captured));
    RODAK_CHECK_EQ(captured, route.generation());
    RODAK_CHECK_FALSE(route.RefreshSuperseded());
}

RODAK_TEST("network route reset invalidates attempts from before Stop") {
    MqttNetworkRouteState route;
    route.Observe(1, 1, 1);
    route.ScheduleRefresh();
    uint64_t captured = 0;
    route.CaptureRefresh(captured);
    route.Reset();
    RODAK_CHECK_FALSE(route.valid());
    RODAK_CHECK_FALSE(route.refresh_scheduled());
    RODAK_CHECK_FALSE(route.IsCurrent(captured));
    RODAK_CHECK(route.Observe(1, 1, 1) == MqttNetworkRouteState::Observation::kFirstRoute);
}
