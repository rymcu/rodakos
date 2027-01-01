#include "test_framework.h"
#include "host_runtime.h"
#include "task_retirement_host.h"
#include "phone_os/task-retirement.h"
#include "phone_os/display_service.h"
#include "phone_os/display_control_ack_tracker.h"
#include "phone_os/remote_input_controller.h"
#include "freertos/task.h"
#include "esp_peer.h"
#include "esp_timer.h"
#include <cJSON.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

namespace {
thread_local bool reject_cpp_allocations = false;
thread_local bool watch_cpp_allocations = false;
struct AllocationWatch {
    std::atomic<void*> live{nullptr};
    void* address = nullptr;
    size_t bytes = 0;
    std::atomic<size_t> releases{0};
};
AllocationWatch allocation_watches[4];
size_t allocation_watch_count = 0;
void ObserveAllocation(void* value, size_t size) {
    if (!watch_cpp_allocations) return;
    if (allocation_watch_count >= 4) std::abort();
    auto& watch = allocation_watches[allocation_watch_count++];
    watch.address = value;
    watch.bytes = size;
    watch.releases.store(0);
    watch.live.store(value);
}
void ObserveRelease(void* value) {
    if (value == nullptr) return;
    for (auto& watch : allocation_watches) {
        void* expected = value;
        if (watch.live.compare_exchange_strong(expected, nullptr)) {
            watch.releases.fetch_add(1);
            break;
        }
    }
}
}
void* operator new(size_t size) {
    if (reject_cpp_allocations) throw std::bad_alloc();
    if (auto* value = std::malloc(size == 0 ? 1 : size)) {
        ObserveAllocation(value, size);
        return value;
    }
    throw std::bad_alloc();
}
void operator delete(void* value) noexcept { ObserveRelease(value); std::free(value); }
void operator delete(void* value, size_t) noexcept { ObserveRelease(value); std::free(value); }

// Only expose scheduling seams in this test TU. The production translation
// unit is separately compiled, unchanged, with its original private header.
#define private public
#include "phone_os/webrtc_display_service.h"
#undef private

namespace {
namespace host = rodakos_test::display_host;
using Service = rodakos::WebRtcDisplayService;

class Fixture {
public:
    rodakos::DisplayService display;
    Service service{&display};
    std::vector<Service::ControlReply> replies;
    Service::ControlCallback input_handler;
    rodakos::StreamLeasePtr lease;
    std::weak_ptr<rodakos::StreamLease> last_candidate;
    uint64_t next_lease_nonce = 0;
    esp_peer_handle_t peer = nullptr;
    uint16_t stream_id = 0;

    Fixture() { host::Reset(); }
    ~Fixture() {
        host::ReleaseSend();
        service.Stop();
        host::JoinTasks();
    }
    bool TryStart(uint16_t stream = 11) {
        Service::Config config;
        auto candidate = std::make_shared<rodakos::StreamLease>(1, 1, ++next_lease_nonce, "host-display");
        last_candidate = candidate;
        config.stream_lease = candidate;
        if (!service.Start(config, [](auto, auto&&) {}, {},
                [this](const std::string& payload, Service::ControlReply reply) {
                    if (input_handler) input_handler(payload, std::move(reply));
                    else if (!payload.empty()) replies.push_back(std::move(reply));
                })) return false;
        lease = std::move(candidate);
        peer = host::LatestPeer();
        stream_id = stream;
        host::OpenControlChannel(peer, stream_id);
        return true;
    }
    void Start(uint16_t stream = 11) { RODAK_CHECK(TryStart(stream)); }
    void Stop() { service.Stop(); host::JoinTasks(); }
    void Receive(uint32_t sequence, const std::string& kind = "text") {
        host::Receive(peer, stream_id,
            "{\"version\":1,\"seq\":" + std::to_string(sequence) +
            ",\"kind\":\"" + kind + "\",\"text\":\"hello\"}");
    }
    void Reply(size_t index, bool accepted = true, const char* reason = nullptr) {
        RODAK_CHECK(index < replies.size());
        replies[index](accepted, reason);
    }
};

void CheckFrame(const host::SentFrame& frame, esp_peer_handle_t peer, uint16_t stream,
                uint32_t sequence, bool accepted, const char* reason = nullptr) {
    RODAK_CHECK_EQ(frame.peer, peer);
    RODAK_CHECK_EQ(frame.stream_id, stream);
    RODAK_CHECK_EQ(frame.type, ESP_PEER_DATA_CHANNEL_DATA);
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(
        cJSON_ParseWithLength(frame.payload.data(), frame.payload.size()), cJSON_Delete);
    RODAK_CHECK(cJSON_IsObject(root.get()));
    const auto* version = cJSON_GetObjectItemCaseSensitive(root.get(), "version");
    const auto* seq = cJSON_GetObjectItemCaseSensitive(root.get(), "seq");
    const auto* result = cJSON_GetObjectItemCaseSensitive(root.get(), "accepted");
    const auto* encoded_reason = cJSON_GetObjectItemCaseSensitive(root.get(), "reason");
    RODAK_CHECK(cJSON_IsNumber(version));
    RODAK_CHECK_EQ(version->valuedouble, 1.0);
    RODAK_CHECK(cJSON_IsNumber(seq));
    RODAK_CHECK_EQ(seq->valuedouble, static_cast<double>(sequence));
    RODAK_CHECK(cJSON_IsBool(result));
    RODAK_CHECK_EQ(cJSON_IsTrue(result) != 0, accepted);
    if (reason) {
        RODAK_CHECK(cJSON_IsString(encoded_reason));
        RODAK_CHECK_EQ(std::string(encoded_reason->valuestring), std::string(reason));
    } else {
        RODAK_CHECK_EQ(encoded_reason, nullptr);
    }
}

bool WaitForStopRequest(Service& service) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::recursive_mutex> lock(service.mutex_);
            if (service.stop_requested_) return true;
        }
        std::this_thread::yield();
    }
    return false;
}
size_t json_allocations_left = 0;
void* FailJsonAllocation(size_t size) {
    if (json_allocations_left == 0) return nullptr;
    --json_allocations_left;
    return std::malloc(size);
}
struct JsonAllocationFailure {
    explicit JsonAllocationFailure(size_t successful_allocations) {
        json_allocations_left = successful_allocations;
        cJSON_Hooks hooks{FailJsonAllocation, std::free};
        cJSON_InitHooks(&hooks);
    }
    ~JsonAllocationFailure() { cJSON_InitHooks(nullptr); }
};
rodakos::StreamLeasePtr revoke_during_json;
size_t json_revocation_allocations = 0;
void* RevokeDuringJsonAllocation(size_t size) {
    ++json_revocation_allocations;
    if (revoke_during_json) revoke_during_json->Revoke();
    return std::malloc(size);
}
struct JsonLeaseRevocation {
    explicit JsonLeaseRevocation(rodakos::StreamLeasePtr lease) {
        revoke_during_json = std::move(lease);
        json_revocation_allocations = 0;
        cJSON_Hooks hooks{RevokeDuringJsonAllocation, std::free};
        cJSON_InitHooks(&hooks);
    }
    ~JsonLeaseRevocation() {
        cJSON_InitHooks(nullptr);
        revoke_during_json.reset();
    }
};
struct CppAllocationFailure {
    CppAllocationFailure() { reject_cpp_allocations = true; }
    ~CppAllocationFailure() { reject_cpp_allocations = false; }
};
void ResetAllocationWatches() {
    for (auto& watch : allocation_watches) {
        RODAK_CHECK_EQ(watch.live.load(), nullptr);
        watch.address = nullptr;
        watch.bytes = 0;
        watch.releases.store(0);
    }
    allocation_watch_count = 0;
}
struct WatchCppAllocation {
    WatchCppAllocation() { watch_cpp_allocations = true; }
    ~WatchCppAllocation() { watch_cpp_allocations = false; }
};
void PrintAllocationEvidence(const char* scenario) {
    for (size_t index = 0; index < allocation_watch_count; ++index) {
        const auto& watch = allocation_watches[index];
        std::cout << "JPEG allocation evidence: case=" << scenario << " index=" << index
                  << " pointer=" << watch.address << " bytes=" << watch.bytes
                  << " releases=" << watch.releases.load()
                  << " live=" << (watch.live.load() != nullptr) << '\n';
    }
}
void CheckVideo(const host::SentFrame& frame, esp_peer_handle_t peer, uint16_t stream,
                const std::vector<uint8_t>& bytes, int result = ESP_PEER_ERR_NONE) {
    RODAK_CHECK_EQ(frame.peer, peer);
    RODAK_CHECK_EQ(frame.stream_id, stream);
    RODAK_CHECK_EQ(frame.type, ESP_PEER_DATA_CHANNEL_DATA);
    RODAK_CHECK(frame.returned);
    RODAK_CHECK_EQ(frame.result, result);
    RODAK_CHECK_EQ(frame.payload.size(), bytes.size() + 5u);
    RODAK_CHECK_EQ(static_cast<uint8_t>(frame.payload[0]), 0x80u);
    const uint32_t size = (static_cast<uint32_t>(static_cast<uint8_t>(frame.payload[1])) << 24) |
                         (static_cast<uint32_t>(static_cast<uint8_t>(frame.payload[2])) << 16) |
                         (static_cast<uint32_t>(static_cast<uint8_t>(frame.payload[3])) << 8) |
                         static_cast<uint8_t>(frame.payload[4]);
    RODAK_CHECK_EQ(size, bytes.size());
    RODAK_CHECK_EQ(frame.payload.substr(5), std::string(bytes.begin(), bytes.end()));
}
}

RODAK_TEST("display ACK encodes the actual admitted reply and control peer") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    RODAK_CHECK(host::SentFrames().empty());
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckFrame(frames[0], fixture.peer, 11, 1, true);
    fixture.service.FlushControlAcks();
    RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
}

RODAK_TEST("display ACK encodes explicit and kind-specific rejection reasons") {
    Fixture fixture;
    fixture.Start(23);
    fixture.Receive(1);
    fixture.Reply(0, false);
    fixture.Receive(2, "key");
    fixture.Reply(1, false);
    fixture.Receive(3);
    fixture.Reply(2, false, "quoted \"reason\"\n换行");
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 3u);
    CheckFrame(frames[0], fixture.peer, 23, 1, false, "text_target_unavailable");
    CheckFrame(frames[1], fixture.peer, 23, 2, false, "control_disabled_or_invalid");
    CheckFrame(frames[2], fixture.peer, 23, 3, false, "quoted \"reason\"\n换行");
}

RODAK_TEST("display ACK drops delayed old replies across Stop Start and reused sequence") {
    Fixture fixture;
    fixture.Start(11);
    const auto old_peer = fixture.peer;
    fixture.Receive(1);
    fixture.Stop();
    fixture.Reply(0);
    fixture.Start(29);
    RODAK_CHECK_NE(fixture.peer, old_peer);
    fixture.Receive(1);
    fixture.Reply(0, false, "old_instance");
    fixture.Reply(1);
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckFrame(frames[0], fixture.peer, 29, 1, true);
    RODAK_CHECK(host::IsClosed(old_peer));
}

RODAK_TEST("display ACK clears queued old replies during Stop Start") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    fixture.Stop();
    fixture.Start(31);
    fixture.service.FlushControlAcks();
    RODAK_CHECK(host::SentFrames().empty());
    fixture.Receive(1);
    fixture.Reply(1);
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckFrame(frames[0], fixture.peer, 31, 1, true);
}

RODAK_TEST("display ACK rechecks instance for an already taken batch before a new peer") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    fixture.Receive(2);
    fixture.Reply(1, false, "old_batch");
    const auto old_batch = fixture.service.control_acks_->Take();
    RODAK_CHECK_EQ(old_batch.size(), 2u);
    fixture.Stop();
    fixture.Start(33);
    fixture.Receive(1);
    fixture.Reply(2);
    for (const auto& ack : old_batch) RODAK_CHECK_FALSE(fixture.service.SendControlAck(ack));
    RODAK_CHECK(host::SentFrames().empty());
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckFrame(frames[0], fixture.peer, 33, 1, true);
}

RODAK_TEST("display ACK waiting on peer lock is rejected after stop admission closes") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    const auto batch = fixture.service.control_acks_->Take();
    RODAK_CHECK_EQ(batch.size(), 1u);
    std::unique_lock<std::recursive_mutex> lock(fixture.service.peer_api_mutex_);
    std::atomic<bool> started{false};
    bool result = true;
    std::thread sender([&] {
        started = true;
        result = fixture.service.SendControlAck(batch[0]);
    });
    while (!started.load()) std::this_thread::yield();
    host::EmitState(fixture.peer, ESP_PEER_STATE_DISCONNECTED);
    lock.unlock();
    sender.join();
    RODAK_CHECK_FALSE(result);
    RODAK_CHECK(host::SentFrames().empty());
}

RODAK_TEST("display ACK admitted send may finish only on original peer before close") {
    Fixture fixture;
    fixture.Start(41);
    const auto old_peer = fixture.peer;
    fixture.Receive(1);
    fixture.Reply(0);
    host::BlockNextSend();
    std::thread sender([&] { fixture.service.FlushControlAcks(); });
    const bool blocked = host::WaitForBlockedSend();
    const bool could_take_send_lock = fixture.service.peer_api_mutex_.try_lock();
    if (could_take_send_lock) fixture.service.peer_api_mutex_.unlock();
    std::atomic<bool> stop_finished{false};
    std::thread stopper([&] {
        fixture.service.Stop();
        stop_finished = true;
    });
    const bool stop_requested = WaitForStopRequest(fixture.service);
    const bool cleanup_entered = host::WaitForCleanupEntry();
    const bool closed_during_send = host::IsClosed(old_peer);
    const bool finished_during_send = stop_finished.load();
    const bool restarted_during_send = fixture.TryStart(43);
    host::ReleaseSend();
    sender.join();
    stopper.join();
    if (restarted_during_send) fixture.service.Stop();
    host::JoinTasks();
    RODAK_CHECK(blocked);
    RODAK_CHECK_FALSE(could_take_send_lock);
    RODAK_CHECK(stop_requested);
    RODAK_CHECK(cleanup_entered);
    RODAK_CHECK_FALSE(closed_during_send);
    RODAK_CHECK_FALSE(finished_during_send);
    RODAK_CHECK_FALSE(restarted_during_send);
    RODAK_CHECK(host::IsClosed(old_peer));
    RODAK_CHECK_FALSE(host::CloseOverlappedSend());
    auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckFrame(frames[0], old_peer, 41, 1, true);
    fixture.Start(43);
    fixture.Receive(1);
    fixture.Reply(0, false, "old_after_send");
    fixture.Reply(1);
    fixture.service.FlushControlAcks();
    frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 2u);
    CheckFrame(frames[1], fixture.peer, 43, 1, true);
}

RODAK_TEST("display ACK terminal peer states invalidate delayed replies and taken batches") {
    for (const auto state : {ESP_PEER_STATE_CLOSED, ESP_PEER_STATE_DISCONNECTED,
            ESP_PEER_STATE_CONNECT_FAILED, ESP_PEER_STATE_DATA_CHANNEL_CLOSED,
            ESP_PEER_STATE_DATA_CHANNEL_DISCONNECTED}) {
        Fixture fixture;
        fixture.Start();
        fixture.Receive(1);
        fixture.Reply(0);
        const auto batch = fixture.service.control_acks_->Take();
        RODAK_CHECK_EQ(batch.size(), 1u);
        host::EmitState(fixture.peer, state);
        fixture.Reply(0);
        RODAK_CHECK_FALSE(fixture.service.SendControlAck(batch[0]));
        fixture.service.FlushControlAcks();
        RODAK_CHECK(host::SentFrames().empty());
    }
}

RODAK_TEST("display ACK control channel close prevents delivery") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    const auto batch = fixture.service.control_acks_->Take();
    RODAK_CHECK_EQ(batch.size(), 1u);
    host::CloseControlChannel(fixture.peer, fixture.stream_id);
    fixture.Reply(0);
    RODAK_CHECK_FALSE(fixture.service.SendControlAck(batch[0]));
    fixture.service.FlushControlAcks();
    RODAK_CHECK(host::SentFrames().empty());
}

RODAK_TEST("display ACK production validation encodes invalid JSON and replay rejection") {
    Fixture fixture;
    fixture.Start();
    host::Receive(fixture.peer, fixture.stream_id, "invalid");
    fixture.Receive(4);
    fixture.Reply(0);
    fixture.Receive(4);
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 3u);
    CheckFrame(frames[0], fixture.peer, 11, 0, false, "invalid_json");
    CheckFrame(frames[1], fixture.peer, 11, 4, true);
    CheckFrame(frames[2], fixture.peer, 11, 4, false, "invalid_or_replayed_sequence");
    RODAK_CHECK_EQ(fixture.replies.size(), 1u);
}

RODAK_TEST("display ACK temporary send pressure retries FIFO without repeating input") {
    for (const auto failure : {ESP_PEER_ERR_NO_MEM, ESP_PEER_ERR_WOULD_BLOCK}) {
        Fixture fixture;
        fixture.Start();
        fixture.Receive(1);
        fixture.Reply(0);
        host::SetSendResult(failure);
        fixture.service.FlushControlAcks();
        fixture.Receive(2);
        fixture.Reply(1, false, "local_touch_active");
        fixture.service.FlushControlAcks();
        RODAK_CHECK_EQ(host::SentFrames().size(), 2u);
        RODAK_CHECK_EQ(fixture.replies.size(), 2u);
        host::SetSendResult(ESP_PEER_ERR_NONE);
        fixture.service.FlushControlAcks();
        const auto frames = host::SentFrames();
        RODAK_CHECK_EQ(frames.size(), 4u);
        CheckFrame(frames[0], fixture.peer, 11, 1, true);
        CheckFrame(frames[1], fixture.peer, 11, 1, true);
        CheckFrame(frames[2], fixture.peer, 11, 1, true);
        CheckFrame(frames[3], fixture.peer, 11, 2, false, "local_touch_active");
        fixture.service.FlushControlAcks();
        RODAK_CHECK_EQ(host::SentFrames().size(), 4u);
    }
}

RODAK_TEST("display ACK retry cannot reach replacement peer or reused sequence") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    host::SetSendResult(ESP_PEER_ERR_WOULD_BLOCK);
    fixture.service.FlushControlAcks();
    const auto old_peer = fixture.peer;
    fixture.Stop();
    fixture.Start(47);
    host::SetSendResult(ESP_PEER_ERR_NONE);
    fixture.Reply(0);
    fixture.service.FlushControlAcks();
    RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
    fixture.Receive(1);
    fixture.Reply(1);
    fixture.service.FlushControlAcks();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 2u);
    CheckFrame(frames[0], old_peer, 11, 1, true);
    CheckFrame(frames[1], fixture.peer, 47, 1, true);
}

RODAK_TEST("display ACK allocation failures never publish partial JSON and recover") {
    // Object, key/value fields, reason and JSON print buffer all fail in turn.
    for (size_t fail_after = 0; fail_after < 12; ++fail_after) {
        Fixture fixture;
        fixture.Start();
        fixture.Receive(1);
        fixture.Reply(0, false, "quoted \"reason\"\n换行");
        {
            JsonAllocationFailure failure(fail_after);
            fixture.service.FlushControlAcks();
        }
        RODAK_CHECK(host::SentFrames().empty());
        fixture.service.FlushControlAcks();
        const auto frames = host::SentFrames();
        RODAK_CHECK_EQ(frames.size(), 1u);
        CheckFrame(frames[0], fixture.peer, 11, 1, false, "quoted \"reason\"\n换行");
    }
}

RODAK_TEST("display ACK reason-copy OOM retains FIFO head for recovery or bounded close") {
    for (bool exhaust : {false, true}) {
        Fixture fixture;
        fixture.Start();
        fixture.Receive(1);
        const std::string reason(120, 'r');
        fixture.Reply(0, false, reason.c_str());
        {
            CppAllocationFailure failure;
            fixture.service.FlushControlAcks();
            if (exhaust) {
                host::AdvanceTimeUs(1000000);
                fixture.service.FlushControlAcks();
            }
        }
        RODAK_CHECK(host::SentFrames().empty());
        RODAK_CHECK_EQ(fixture.service.stop_requested_, exhaust);
        fixture.service.FlushControlAcks();
        const auto frames = host::SentFrames();
        RODAK_CHECK_EQ(frames.size(), exhaust ? 0u : 1u);
        if (!exhaust) CheckFrame(frames[0], fixture.peer, 11, 1, false, reason.c_str());
    }
}

RODAK_TEST("display ACK enqueue OOM fails closed without escaping the input callback") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    fixture.Receive(2);
    {
        CppAllocationFailure failure;
        fixture.Reply(1, false, "rejection reason beyond the inline string capacity");
    }
    fixture.service.FlushControlAcks();
    RODAK_CHECK(fixture.service.stop_requested_);
    RODAK_CHECK(host::SentFrames().empty());
    fixture.Stop();
    fixture.Start(59);
    fixture.Receive(1);
    fixture.Reply(2);
    fixture.service.FlushControlAcks();
    RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
    CheckFrame(host::SentFrames()[0], fixture.peer, 59, 1, true);
}

RODAK_TEST("cancelled real input ACK allocation failure closes the original peer") {
    for (bool local_touch : {false, true}) {
        rodakos::RemoteInputController controller({});
        Fixture fixture;
        fixture.input_handler = [&](const std::string& payload, Service::ControlReply reply) {
            controller.Handle(fixture.lease, payload, std::move(reply));
        };
        fixture.Start();
        host::Receive(fixture.peer, fixture.stream_id,
            R"({"version":1,"seq":1,"kind":"control","action":"enable"})");
        fixture.service.FlushControlAcks();
        host::Receive(fixture.peer, fixture.stream_id,
            R"({"version":1,"seq":2,"kind":"pointer","action":"down","x":1,"y":1})");
        const std::string disable = R"({"version":1,"kind":"control","action":"disable"})";
        {
            CppAllocationFailure failure;
            if (local_touch) controller.OnLocalTouch();
            else controller.Handle(fixture.lease, disable, {});
        }
        fixture.service.FlushControlAcks();
        RODAK_CHECK(fixture.service.stop_requested_);
        RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
        CheckFrame(host::SentFrames()[0], fixture.peer, 11, 1, true);
    }
}

RODAK_TEST("display ACK persistent pressure is bounded by time or attempts") {
    for (bool use_time : {false, true}) {
        Fixture fixture;
        fixture.Start();
        fixture.Receive(1);
        fixture.Reply(0);
        host::SetSendResult(ESP_PEER_ERR_WOULD_BLOCK);
        fixture.service.FlushControlAcks();
        if (use_time) host::AdvanceTimeUs(1000000);
        for (int i = 0; i < 50; ++i) fixture.service.FlushControlAcks();
        RODAK_CHECK(fixture.service.stop_requested_);
        RODAK_CHECK_EQ(host::SentFrames().size(), use_time ? 1u : 50u);
        host::SetSendResult(ESP_PEER_ERR_NONE);
        fixture.service.FlushControlAcks();
        RODAK_CHECK_EQ(host::SentFrames().size(), use_time ? 1u : 50u);
        fixture.Stop();
        fixture.Start(49);
        fixture.Receive(1);
        fixture.Reply(1);
        fixture.service.FlushControlAcks();
        CheckFrame(host::SentFrames().back(), fixture.peer, 49, 1, true);
    }
}

RODAK_TEST("display ACK fatal transport error and queue overflow close old control") {
    for (bool overflow : {false, true}) {
        Fixture fixture;
        fixture.Start();
        const size_t count = overflow ? 33 : 2;
        for (size_t i = 0; i < count; ++i) {
            fixture.Receive(i + 1);
            fixture.Reply(i);
        }
        host::SetSendResult(ESP_PEER_ERR_FAIL);
        fixture.service.FlushControlAcks();
        RODAK_CHECK(fixture.service.stop_requested_);
        RODAK_CHECK_EQ(host::SentFrames().size(), overflow ? 0u : 1u);
        host::SetSendResult(ESP_PEER_ERR_NONE);
        fixture.service.FlushControlAcks();
        RODAK_CHECK_EQ(host::SentFrames().size(), overflow ? 0u : 1u);
    }
}

RODAK_TEST("display ACK backpressure keeps production peer loop pumping and pauses JPEG") {
    Fixture fixture;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    fixture.service.channel_open_ = true;
    fixture.service.pending_jpeg_ = {1, 2, 3};
    host::SetSendResult(ESP_PEER_ERR_WOULD_BLOCK);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(4));
    host::EmitState(fixture.peer, ESP_PEER_STATE_DISCONNECTED);
    fixture.Stop();
    const auto frames = host::SentFrames();
    RODAK_CHECK(frames.size() >= 3u);
    for (const auto& frame : frames) CheckFrame(frame, fixture.peer, 11, 1, true);
    RODAK_CHECK_EQ(fixture.replies.size(), 1u);
    RODAK_CHECK(host::IsClosed(fixture.peer));
}

RODAK_TEST("display ACK all six startup resource failures leave no live instance") {
    Fixture fixture;
    fixture.display.capture_allowed = false;
    RODAK_CHECK_FALSE(fixture.TryStart());
    RODAK_CHECK(fixture.last_candidate.expired());
    RODAK_CHECK_FALSE(fixture.service.control_acks_->Current());
    fixture.display.capture_allowed = true;
    host::SetDefaultImplAvailable(false);
    RODAK_CHECK_FALSE(fixture.TryStart());
    RODAK_CHECK(fixture.last_candidate.expired());
    RODAK_CHECK_FALSE(fixture.service.control_acks_->Current());
    host::SetDefaultImplAvailable(true);
    host::SetOpenResult(ESP_PEER_ERR_FAIL);
    RODAK_CHECK_FALSE(fixture.TryStart());
    RODAK_CHECK(fixture.last_candidate.expired());
    RODAK_CHECK_FALSE(fixture.service.control_acks_->Current());
    host::SetOpenResult(ESP_PEER_ERR_NONE);
    host::SetConnectionResult(ESP_PEER_ERR_FAIL);
    RODAK_CHECK_FALSE(fixture.TryStart());
    RODAK_CHECK(fixture.last_candidate.expired());
    RODAK_CHECK_FALSE(fixture.service.control_acks_->Current());
    host::SetConnectionResult(ESP_PEER_ERR_NONE);
    host::SetTaskCreationAllowed(false);
    RODAK_CHECK_FALSE(fixture.TryStart());
    RODAK_CHECK(fixture.last_candidate.expired());
    RODAK_CHECK_FALSE(fixture.service.control_acks_->Current());
    host::SetTaskCreationAllowed(true);
    fixture.display.jpeg_allowed = false;
    RODAK_CHECK_FALSE(fixture.TryStart());
    RODAK_CHECK(fixture.last_candidate.expired());
    host::JoinTasks();
    RODAK_CHECK_FALSE(fixture.service.control_acks_->Current());
    fixture.display.jpeg_allowed = true;
    fixture.Start();
    fixture.Receive(1);
    fixture.Reply(0);
    fixture.service.FlushControlAcks();
    RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
}

RODAK_TEST("display ACK saved reply safely expires after full service destruction") {
    Service::ControlReply delayed;
    {
        Fixture fixture;
        fixture.Start();
        fixture.Receive(1);
        delayed = fixture.replies[0];
    }
    delayed(true, nullptr);
    RODAK_CHECK(host::SentFrames().empty());
    {
        Fixture fixture;
        fixture.Start(53);
        delayed(false, "expired");
        fixture.Receive(1);
        fixture.Reply(0);
        fixture.service.FlushControlAcks();
        const auto frames = host::SentFrames();
        RODAK_CHECK_EQ(frames.size(), 1u);
        CheckFrame(frames[0], fixture.peer, 53, 1, true);
    }
}

RODAK_TEST("peer timing separates real API wait from SDK work without bypassing its lock") {
    Fixture fixture;
    fixture.Start();
    host::SetMainLoopCostUs(200000);
    std::unique_lock<std::recursive_mutex> api_lock(fixture.service.peer_api_mutex_);
    const size_t reads = host::ClockReads();
    int result = ESP_PEER_ERR_FAIL;
    std::thread pump([&] { result = fixture.service.PumpPeer(fixture.peer); });
    const bool waiting = host::WaitForClockReads(reads + 3);
    host::AdvanceTimeUs(350000);
    api_lock.unlock();
    pump.join();
    RODAK_CHECK(waiting);
    RODAK_CHECK_EQ(result, ESP_PEER_ERR_NONE);
    const auto stats = fixture.service.loop_diagnostics_;
    RODAK_CHECK_EQ(stats.api_wait.samples, 1u);
    RODAK_CHECK(stats.api_wait.maximum_us >= 350000);
    RODAK_CHECK_EQ(stats.sdk.samples, 1u);
    RODAK_CHECK(stats.sdk.maximum_us >= 200000);
    RODAK_CHECK(stats.sdk.maximum_us < 300000);
    RODAK_CHECK(stats.api_wait.maximum_at_us < stats.sdk.maximum_at_us);
}

RODAK_TEST("peer timing separates service lock wait from API wait and SDK work") {
    Fixture fixture;
    fixture.Start();
    host::SetMainLoopCostUs(200000);
    std::unique_lock<std::recursive_mutex> service_lock(fixture.service.mutex_);
    const size_t reads = host::ClockReads();
    int result = ESP_PEER_ERR_FAIL;
    std::thread pump([&] { result = fixture.service.PumpPeer(fixture.peer); });
    const bool waiting = host::WaitForClockReads(reads + 1);
    host::AdvanceTimeUs(400000);
    service_lock.unlock();
    pump.join();
    RODAK_CHECK(waiting);
    RODAK_CHECK_EQ(result, ESP_PEER_ERR_NONE);
    const auto stats = fixture.service.loop_diagnostics_;
    RODAK_CHECK(stats.service_wait.maximum_us >= 400000);
    RODAK_CHECK(stats.api_wait.maximum_us < 100000);
    RODAK_CHECK(stats.sdk.maximum_us >= 200000);
    RODAK_CHECK(stats.sdk.maximum_us < 300000);
    RODAK_CHECK(stats.service_wait.maximum_at_us < stats.sdk.maximum_at_us);
}

RODAK_TEST("control timing begins before service lock and remains attached to parsed sequence") {
    Fixture fixture;
    fixture.Start(61);
    fixture.input_handler = [](const std::string& payload, Service::ControlReply reply) {
        if (!payload.empty()) host::AdvanceTimeUs(75000);
        reply(true, nullptr);
    };
    std::unique_lock<std::recursive_mutex> service_lock(fixture.service.mutex_);
    const size_t reads = host::ClockReads();
    std::thread input([&] { fixture.Receive(7); });
    const bool waiting = host::WaitForClockReads(reads + 1);
    host::AdvanceTimeUs(250000);
    service_lock.unlock();
    input.join();
    RODAK_CHECK(waiting);
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 1u);
    const auto sample = fixture.service.control_timings_[0];
    RODAK_CHECK_EQ(sample.sequence, 7u);
    RODAK_CHECK_EQ(sample.stream_id, 61u);
    RODAK_CHECK(sample.dispatch_us - sample.entered_us >= 250000);
    RODAK_CHECK(sample.returned_us - sample.dispatch_us >= 75000);
    RODAK_CHECK(fixture.service.loop_diagnostics_.service_wait.maximum_us >= 250000);
    fixture.service.FlushControlAcks();
    CheckFrame(host::SentFrames()[0], fixture.peer, 61, 7, true);
}

RODAK_TEST("diagnostic storage is bounded and ignores moves without changing admitted replies") {
    Fixture fixture;
    fixture.Start();
    for (uint32_t seq = 1; seq <= 20; ++seq) {
        fixture.Receive(seq);
        fixture.Reply(seq - 1);
    }
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 16u);
    RODAK_CHECK_EQ(fixture.service.control_timing_dropped_, 4u);
    host::Receive(fixture.peer, 11, R"({"version":1,"seq":21,"kind":"pointer","action":"move","x":1,"y":1})");
    fixture.Reply(20);
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 16u);
    RODAK_CHECK_EQ(fixture.service.control_timing_dropped_, 4u);
    fixture.service.FlushControlAcks();
    RODAK_CHECK_EQ(host::SentFrames().size(), 21u);
    // Periodic/final snapshot collection itself must not request C++ heap.
    {
        CppAllocationFailure failure;
        fixture.service.MaybeLogTimings(true);
    }
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 0u);
    RODAK_CHECK_EQ(fixture.service.control_timing_dropped_, 0u);
}

RODAK_TEST("JPEG timing includes nested SDK pumps while ACK timing preserves send result") {
    Fixture fixture;
    fixture.Start();
    fixture.service.channel_open_ = true;
    fixture.service.video_stream_id_ = 3;
    host::SetMainLoopCostUs(120000);
    host::SetSendCostUs(30000);
    RODAK_CHECK(fixture.service.SendJpegChunks(std::vector<uint8_t>(40001, 1)));
    auto stats = fixture.service.loop_diagnostics_;
    RODAK_CHECK_EQ(stats.jpeg.samples, 1u);
    RODAK_CHECK(stats.jpeg.maximum_us >= 330000);
    RODAK_CHECK_EQ(stats.sdk.samples, 2u);
    RODAK_CHECK(stats.sdk.total_us >= 240000);
    RODAK_CHECK_EQ(host::SentFrames().size(), 3u);
    fixture.Receive(1);
    fixture.Reply(0);
    fixture.service.FlushControlAcks();
    stats = fixture.service.loop_diagnostics_;
    RODAK_CHECK(stats.ack.maximum_us >= 30000);
    CheckFrame(host::SentFrames().back(), fixture.peer, 11, 1, true);
}

RODAK_TEST("control timing from replaced callback cannot populate the new peer generation") {
    Fixture fixture;
    fixture.Start();
    const auto first_generation = fixture.service.timing_generation_;
    bool replaced = false;
    fixture.input_handler = [&](const std::string& payload, Service::ControlReply reply) {
        if (!payload.empty() && !replaced) {
            replaced = true;
            fixture.Stop();
            fixture.Start(63);
        }
        reply(true, nullptr);
    };
    fixture.Receive(1);
    RODAK_CHECK(fixture.service.timing_generation_ > first_generation);
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 0u);
    fixture.service.FlushControlAcks();
    RODAK_CHECK(host::SentFrames().empty());
    fixture.Receive(1);
    fixture.service.FlushControlAcks();
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 1u);
    CheckFrame(host::SentFrames().back(), fixture.peer, 63, 1, true);
}

RODAK_TEST("production peer loop measures scheduling gaps and resets diagnostics on restart") {
    Fixture fixture;
    fixture.Start();
    host::SetMainLoopCostUs(1000);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(4));
    Service::LoopDiagnostics snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        snapshot = fixture.service.loop_diagnostics_;
    }
    RODAK_CHECK(snapshot.gap.samples >= 2u);
    RODAK_CHECK(snapshot.gap.maximum_us >= 1000);
    RODAK_CHECK(snapshot.sdk.samples >= 3u);
    fixture.Stop();
    fixture.Start(65);
    RODAK_CHECK_EQ(fixture.service.loop_diagnostics_.sdk.samples, 0u);
    RODAK_CHECK_EQ(fixture.service.loop_diagnostics_.gap.samples, 0u);
    RODAK_CHECK_EQ(fixture.service.control_timing_count_, 0u);
}

RODAK_TEST("preopen first JPEG waits for actual video open and production task sends it once") {
    Fixture fixture;
    fixture.Start();
    const std::vector<uint8_t> bytes{0xff, 0xd8, 1, 0xff, 0xd9};
    RODAK_CHECK(fixture.display.EmitJpeg(std::vector<uint8_t>(bytes), 1, 1234));
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(4));
    RODAK_CHECK(host::SentFrames().empty());
    host::OpenVideoChannel(fixture.peer, 5);
    const bool video_returned = host::WaitForVideoSendReturns(5, 1);
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 4));
    fixture.Stop();
    std::cout << "preopen probe: received=" << fixture.service.stats_frames_received_.load()
              << " dropped=" << fixture.service.stats_frames_dropped_.load()
              << " SDK_complete_frames=" << fixture.service.stats_frames_sent_.load() << '\n';
    RODAK_CHECK(video_returned);
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckVideo(frames[0], fixture.peer, 5, bytes);
}

RODAK_TEST("postopen first JPEG still travels through the production task") {
    Fixture fixture;
    fixture.Start();
    host::OpenVideoChannel(fixture.peer, 7);
    host::RunPeerTasks();
    const std::vector<uint8_t> bytes{0xff, 0xd8, 2, 0xff, 0xd9};
    RODAK_CHECK(fixture.display.EmitJpeg(std::vector<uint8_t>(bytes), 1, 4567));
    RODAK_CHECK(host::WaitForVideoSendReturns(7, 1));
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 4));
    fixture.Stop();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckVideo(frames[0], fixture.peer, 7, bytes);
}

RODAK_TEST("preopen latest JPEG moves without allocation and frees replaced storage") {
    Fixture fixture;
    fixture.Start();
    ResetAllocationWatches();
    std::vector<uint8_t> first;
    std::vector<uint8_t> latest;
    {
        WatchCppAllocation capture;
        first = std::vector<uint8_t>(4096, 1);
        latest = std::vector<uint8_t>(512, 2);
    }
    RODAK_CHECK_EQ(allocation_watch_count, 2u);
    RODAK_CHECK_EQ(allocation_watches[0].address, first.data());
    RODAK_CHECK_EQ(allocation_watches[1].address, latest.data());
    RODAK_CHECK_EQ(allocation_watches[0].bytes, 4096u);
    RODAK_CHECK_EQ(allocation_watches[1].bytes, 512u);
    {
        CppAllocationFailure failure;
        fixture.display.EmitJpeg(std::move(first), 1, 100);
        fixture.display.EmitJpeg(std::move(latest), 2, 200);
    }
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 1u);
    RODAK_CHECK_EQ(allocation_watches[1].releases.load(), 0u);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.data(), allocation_watches[1].address);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_sequence_, 2u);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_timestamp_us_, 200);
    RODAK_CHECK_EQ(fixture.service.stats_frames_dropped_.load(), 1u);
    host::OpenVideoChannel(fixture.peer, 9);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForVideoSendReturns(9, 1));
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 4));
    RODAK_CHECK_EQ(allocation_watches[1].releases.load(), 1u);
    fixture.Stop();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckVideo(frames[0], fixture.peer, 9, std::vector<uint8_t>(512, 2));
    PrintAllocationEvidence("latest-replacement");
}

RODAK_TEST("preopen JPEG cannot cross Stop Start with a reused frame sequence") {
    Fixture fixture;
    fixture.Start();
    const auto old_peer = fixture.peer;
    fixture.display.EmitJpeg({1, 1, 1}, 1, 100);
    fixture.Stop();
    RODAK_CHECK(fixture.service.pending_jpeg_.empty());
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
    RODAK_CHECK_FALSE(fixture.display.EmitJpeg({9}, 1, 111));
    fixture.Start(23);
    host::OpenVideoChannel(fixture.peer, 25);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 4));
    RODAK_CHECK(host::SentFrames().empty());
    fixture.display.EmitJpeg({2, 2, 2}, 1, 200);
    RODAK_CHECK(host::WaitForVideoSendReturns(25, 1));
    fixture.Stop();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    RODAK_CHECK_NE(frames[0].peer, old_peer);
    CheckVideo(frames[0], fixture.peer, 25, {2, 2, 2});
}

RODAK_TEST("preopen terminal state revokes and discards JPEG without video dispatch") {
    Fixture fixture;
    fixture.Start();
    fixture.display.EmitJpeg({1, 2, 3}, 1, 100);
    host::EmitState(fixture.peer, ESP_PEER_STATE_DISCONNECTED);
    RODAK_CHECK_FALSE(fixture.lease->IsActive());
    host::OpenVideoChannel(fixture.peer, 27);
    fixture.display.EmitJpeg({4, 5, 6}, 2, 200);
    fixture.Stop();
    RODAK_CHECK(host::SentFrames().empty());
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
    RODAK_CHECK(host::IsClosed(fixture.peer));
}

RODAK_TEST("preopen SDK failure is only an attempt and does not replay without a new JPEG") {
    Fixture fixture;
    fixture.Start();
    fixture.display.EmitJpeg({1, 2, 3}, 1, 100);
    host::SetSendResult(ESP_PEER_ERR_FAIL);
    host::OpenVideoChannel(fixture.peer, 29);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForVideoSendReturns(29, 1));
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 4));
    RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
    RODAK_CHECK_EQ(fixture.service.stats_frames_sent_.load(), 0u);
    RODAK_CHECK_EQ(fixture.service.stats_send_errors_.load(), 1u);
    host::SetSendResult(ESP_PEER_ERR_NONE);
    fixture.display.EmitJpeg({4, 5, 6}, 2, 200);
    RODAK_CHECK(host::WaitForVideoSendReturns(29, 2));
    fixture.Stop();
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 2u);
    CheckVideo(frames[0], fixture.peer, 29, {1, 2, 3}, ESP_PEER_ERR_FAIL);
    CheckVideo(frames[1], fixture.peer, 29, {4, 5, 6});
    RODAK_CHECK_EQ(fixture.service.stats_frames_sent_.load(), 1u);
}

RODAK_TEST("preopen JPEG remains pending while reliable ACK retries have priority") {
    Fixture fixture;
    fixture.Start(31);
    fixture.display.EmitJpeg({3, 1, 4}, 1, 100);
    fixture.Receive(1);
    fixture.Reply(0);
    host::SetSendResult(ESP_PEER_ERR_WOULD_BLOCK);
    host::OpenVideoChannel(fixture.peer, 33);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(4));
    const auto pressured = host::SentFrames();
    RODAK_CHECK_FALSE(pressured.empty());
    for (const auto& attempt : pressured) {
        RODAK_CHECK_EQ(attempt.stream_id, 31u);
        RODAK_CHECK(attempt.returned);
        RODAK_CHECK_EQ(attempt.result, ESP_PEER_ERR_WOULD_BLOCK);
    }
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_FALSE(fixture.service.pending_jpeg_.empty());
    }
    host::SetSendResult(ESP_PEER_ERR_NONE);
    RODAK_CHECK(host::WaitForVideoSendReturns(33, 1));
    fixture.Stop();
    const auto frames = host::SentFrames();
    RODAK_CHECK(frames.size() >= 3u);
    CheckFrame(frames[frames.size() - 2], fixture.peer, 31, 1, true);
    RODAK_CHECK_EQ(frames[frames.size() - 2].result, ESP_PEER_ERR_NONE);
    CheckVideo(frames.back(), fixture.peer, 33, {3, 1, 4});
}

RODAK_TEST("preopen in-flight JPEG and pending replacement both release before Stop completes") {
    Fixture fixture;
    fixture.Start();
    ResetAllocationWatches();
    std::vector<uint8_t> first;
    std::vector<uint8_t> next;
    {
        WatchCppAllocation capture;
        first = std::vector<uint8_t>(4096, 4);
        next = std::vector<uint8_t>(256, 5);
    }
    fixture.display.EmitJpeg(std::move(first), 1, 100);
    host::OpenVideoChannel(fixture.peer, 35);
    host::BlockNextSend();
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForBlockedSend());
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 0u);
    fixture.display.EmitJpeg(std::move(next), 2, 200);
    const auto old_peer = fixture.peer;
    std::atomic<bool> stopped{false};
    std::thread stopping([&] { fixture.service.Stop(); stopped.store(true); });
    const bool stop_requested = WaitForStopRequest(fixture.service);
    const bool stopped_early = stopped.load();
    const bool old_closed_early = host::IsClosed(old_peer);
    const bool replacement_started_early = fixture.TryStart(37);
    const auto released_before_send = allocation_watches[0].releases.load();
    const auto pending_released_before_send = allocation_watches[1].releases.load();
    host::ReleaseSend();
    stopping.join();
    host::JoinTasks();
    RODAK_CHECK(stop_requested);
    RODAK_CHECK_FALSE(stopped_early);
    RODAK_CHECK_FALSE(old_closed_early);
    RODAK_CHECK_FALSE(replacement_started_early);
    RODAK_CHECK_EQ(released_before_send, 0u);
    RODAK_CHECK_EQ(pending_released_before_send, 0u);
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 1u);
    RODAK_CHECK_EQ(allocation_watches[1].releases.load(), 1u);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
    RODAK_CHECK_FALSE(host::CloseOverlappedSend());
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckVideo(frames[0], old_peer, 35, std::vector<uint8_t>(4096, 4));
    PrintAllocationEvidence("in-flight-and-pending-stop");
    fixture.Start(37);
    host::OpenVideoChannel(fixture.peer, 39);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 4));
    fixture.Stop();
    RODAK_CHECK_EQ(host::SentFrames().size(), 1u);
}

RODAK_TEST("preopen video open never enables remote input and lease revocation stays authoritative") {
    rodakos::RemoteInputController controller({});
    Fixture fixture;
    fixture.input_handler = [&](const std::string& payload, Service::ControlReply reply) {
        controller.Handle(fixture.lease, payload, std::move(reply));
    };
    fixture.Start(41);
    fixture.display.EmitJpeg({6, 2, 6}, 1, 100);
    host::OpenVideoChannel(fixture.peer, 43);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForVideoSendReturns(43, 1));
    RODAK_CHECK_FALSE(controller.IsEnabled());
    host::Receive(fixture.peer, 41, R"({"version":1,"seq":1,"kind":"pointer","action":"down","x":1,"y":1})");
    fixture.Receive(2);
    RODAK_CHECK(host::WaitForSendReturns(3));
    const auto rejected = host::SentFrames();
    CheckFrame(rejected[1], fixture.peer, 41, 1, false, "control_disabled_or_invalid");
    CheckFrame(rejected[2], fixture.peer, 41, 2, false, "control_disabled_or_invalid");
    host::Receive(fixture.peer, 41, R"({"version":1,"seq":3,"kind":"control","action":"enable"})");
    RODAK_CHECK(host::WaitForSendReturns(4));
    RODAK_CHECK(controller.IsEnabled());
    fixture.lease->Revoke();
    RODAK_CHECK_FALSE(controller.IsEnabled());
    fixture.Stop();
    RODAK_CHECK_FALSE(controller.IsEnabled());
}

RODAK_TEST("preopen cancelled handshake returns actual JPEG allocation and zero capacity") {
    Fixture fixture;
    fixture.Start();
    ResetAllocationWatches();
    std::vector<uint8_t> jpeg;
    {
        WatchCppAllocation capture;
        jpeg = std::vector<uint8_t>(8192, 7);
    }
    RODAK_CHECK_EQ(allocation_watch_count, 1u);
    RODAK_CHECK_EQ(allocation_watches[0].bytes, 8192u);
    fixture.display.EmitJpeg(std::move(jpeg), 1, 100);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.data(), allocation_watches[0].address);
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 0u);
    fixture.Stop();
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 1u);
    RODAK_CHECK_EQ(allocation_watches[0].live.load(), nullptr);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
    RODAK_CHECK_FALSE(fixture.service.config_.stream_lease);
    fixture.lease.reset();
    RODAK_CHECK(fixture.last_candidate.expired());
    RODAK_CHECK(host::SentFrames().empty());
    PrintAllocationEvidence("cancel-before-open");
}

RODAK_TEST("display requires an active caller stream lease before creating resources") {
    Fixture fixture;
    Service::Config config;
    RODAK_CHECK_FALSE(fixture.service.Start(config, [](auto, auto&&) {}));
    RODAK_CHECK_FALSE(fixture.display.capture_running);
    RODAK_CHECK_EQ(host::LatestPeer(), nullptr);
    config.stream_lease = std::make_shared<rodakos::StreamLease>(1, 1, 1, "revoked");
    config.stream_lease->Revoke();
    RODAK_CHECK_FALSE(fixture.service.Start(config, [](auto, auto&&) {}));
    RODAK_CHECK_FALSE(fixture.display.capture_running);
    RODAK_CHECK_EQ(host::LatestPeer(), nullptr);
    fixture.Start();
    fixture.Stop();
}

RODAK_TEST("preopen JPEG callback rejects its revoked original lease") {
    Fixture fixture;
    fixture.Start();
    fixture.lease->Revoke();
    fixture.display.EmitJpeg({1, 2, 3}, 1, 100);
    RODAK_CHECK(fixture.service.stop_requested_);
    RODAK_CHECK(fixture.service.pending_jpeg_.empty());
    host::OpenVideoChannel(fixture.peer, 45);
    fixture.Stop();
    RODAK_CHECK(host::SentFrames().empty());
}

RODAK_TEST("preopen retained JPEG is not sent when lease expires before channel open") {
    Fixture fixture;
    fixture.Start();
    fixture.display.EmitJpeg({2, 7, 1}, 1, 100);
    RODAK_CHECK_FALSE(fixture.service.pending_jpeg_.empty());
    fixture.lease->Revoke();
    host::OpenVideoChannel(fixture.peer, 47);
    host::RunPeerTasks();
    const bool stopped = WaitForStopRequest(fixture.service);
    fixture.Stop();
    RODAK_CHECK(stopped);
    RODAK_CHECK(host::SentFrames().empty());
    RODAK_CHECK_EQ(fixture.service.stats_frames_sent_.load(), 0u);
    RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
}

RODAK_TEST("JPEG WOULD_BLOCK retry obtains a fresh final lease admission") {
    Fixture fixture;
    fixture.Start();
    const auto original = fixture.lease;
    fixture.display.EmitJpeg({1, 2, 3}, 1, 100);
    host::SetSendResult(ESP_PEER_ERR_WOULD_BLOCK);
    host::OnNextSendReturn([original] { original->Revoke(); });
    host::OpenVideoChannel(fixture.peer, 49);
    host::RunPeerTasks();
    const bool stopped = WaitForStopRequest(fixture.service);
    fixture.Stop();
    RODAK_CHECK(stopped);
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckVideo(frames[0], fixture.peer, 49, {1, 2, 3}, ESP_PEER_ERR_WOULD_BLOCK);
    RODAK_CHECK_EQ(fixture.service.stats_frames_sent_.load(), 0u);
    RODAK_CHECK_EQ(fixture.service.stats_chunks_sent_.load(), 0u);
    RODAK_CHECK_EQ(fixture.service.stats_send_retries_.load(), 1u);
    RODAK_CHECK_EQ(fixture.service.stats_frames_dropped_.load(), 1u);
}

RODAK_TEST("JPEG next fragment rejects revoked lease while admitted SDK call may complete") {
    Fixture fixture;
    fixture.Start();
    const auto original = fixture.lease;
    fixture.display.EmitJpeg(std::vector<uint8_t>(20001, 3), 1, 100);
    host::OnNextSendReturn([original] { original->Revoke(); });
    host::OpenVideoChannel(fixture.peer, 51);
    host::RunPeerTasks();
    const bool stopped = WaitForStopRequest(fixture.service);
    fixture.Stop();
    RODAK_CHECK(stopped);
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    RODAK_CHECK_EQ(frames[0].peer, fixture.peer);
    RODAK_CHECK_EQ(frames[0].stream_id, 51u);
    RODAK_CHECK(frames[0].returned);
    RODAK_CHECK_EQ(frames[0].result, ESP_PEER_ERR_NONE);
    RODAK_CHECK_EQ(static_cast<uint8_t>(frames[0].payload[0]), 0u);
    RODAK_CHECK_EQ(frames[0].payload.size(), 20005u);
    RODAK_CHECK_EQ(fixture.service.stats_chunks_sent_.load(), 1u);
    RODAK_CHECK_EQ(fixture.service.stats_bytes_sent_.load(), 20000u);
    RODAK_CHECK_EQ(fixture.service.stats_frames_sent_.load(), 0u);
    RODAK_CHECK_EQ(fixture.service.stats_frames_dropped_.load(), 1u);
}

RODAK_TEST("production peer ACK rejects lease revoked while the API lock is unavailable") {
    Fixture fixture;
    fixture.Start(53);
    fixture.Receive(1);
    fixture.Reply(0);
    std::unique_lock<std::recursive_mutex> lock(fixture.service.peer_api_mutex_);
    const size_t reads = host::ClockReads();
    host::RunPeerTasks();
    const bool reached_peer = host::WaitForClockReads(reads + 3);
    fixture.lease->Revoke();
    lock.unlock();
    const bool stopped = WaitForStopRequest(fixture.service);
    fixture.Stop();
    RODAK_CHECK(reached_peer);
    RODAK_CHECK(stopped);
    RODAK_CHECK(host::SentFrames().empty());
}

RODAK_TEST("display ACK revocation during successful JSON encoding prevents SDK entry") {
    Fixture fixture;
    fixture.Start(55);
    fixture.Receive(1);
    fixture.Reply(0);
    RODAK_CHECK(fixture.lease->IsActive());
    {
        JsonLeaseRevocation revoke(fixture.lease);
        fixture.service.FlushControlAcks();
    }
    RODAK_CHECK(json_revocation_allocations > 1u);
    RODAK_CHECK_FALSE(fixture.lease->IsActive());
    RODAK_CHECK(host::SentFrames().empty());
    RODAK_CHECK(fixture.service.stop_requested_);
    fixture.Stop();
}

namespace {
constexpr int64_t kDefaultDeadlineUs = 20000000;
constexpr uint32_t kIdleObservation = static_cast<uint32_t>(Service::LifecycleObservation::kIdle);
constexpr uint32_t kUnsettledObservation =
    static_cast<uint32_t>(Service::LifecycleObservation::kUnsettled);

// Owned jointly with the terminal callback: a failed check unwinds the test's locals before the
// Fixture destructor stops the service, and that late callback must still find live state.
struct DeadlineSession {
    std::atomic<size_t> terminal{0};
    std::atomic<size_t> failed{0};
    std::atomic<size_t> closed{0};
    std::atomic<size_t> channel_closed{0};
};
using DeadlineSessionPtr = std::shared_ptr<DeadlineSession>;

bool StartDeadlineSession(Fixture& fixture, const DeadlineSessionPtr& session,
                          std::function<void()> on_terminal = {}) {
    Service::Config config;
    auto candidate = std::make_shared<rodakos::StreamLease>(1, 1, ++fixture.next_lease_nonce, "deadline");
    fixture.last_candidate = candidate;
    config.stream_lease = candidate;
    if (!fixture.service.Start(config, [](auto, auto&&) {},
            [session, on_terminal = std::move(on_terminal)](esp_peer_state_t state) {
                ++session->terminal;
                if (state == ESP_PEER_STATE_CONNECT_FAILED) ++session->failed;
                if (state == ESP_PEER_STATE_CLOSED) ++session->closed;
                if (state == ESP_PEER_STATE_DATA_CHANNEL_CLOSED) ++session->channel_closed;
                if (on_terminal) on_terminal();
            })) return false;
    fixture.lease = std::move(candidate);
    fixture.peer = host::LatestPeer();
    return true;
}

int64_t ConnectDeadline(Service& service) {
    std::lock_guard<std::recursive_mutex> lock(service.mutex_);
    return service.connect_deadline_us_;
}

template <typename F> bool WaitUntil(F&& predicate, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}

// The peer task is reclaimed only through the existing retirement pump, never by the test.
bool WaitForReclaim(size_t deletes) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    while (std::chrono::steady_clock::now() < deadline) {
        rodakos::PumpTaskRetirements();
        if (retirement_host::Snapshot().task_deletes == deletes) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

void CheckSessionReleased(Fixture& fixture, const DeadlineSession& session, esp_peer_handle_t peer) {
    RODAK_CHECK_EQ(session.terminal.load(), 1u);
    RODAK_CHECK(host::IsClosed(peer));
    RODAK_CHECK_FALSE(fixture.service.IsRunning());
    RODAK_CHECK_FALSE(fixture.service.IsChannelOpen());
    RODAK_CHECK_EQ(static_cast<uint32_t>(fixture.service.ObserveLifecycle()), kIdleObservation);
    // Capture off is what lifts the share privacy cover (IsCapturePublishing in main.cc).
    RODAK_CHECK_FALSE(fixture.display.capture_running);
    RODAK_CHECK_FALSE(fixture.display.jpeg_running);
    RODAK_CHECK_FALSE(fixture.lease->IsActive());
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), 0);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
        RODAK_CHECK_FALSE(fixture.service.config_.stream_lease);
        RODAK_CHECK_FALSE(fixture.service.control_channel_open_);
    }
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

void CheckTimedOutAndReleased(Fixture& fixture, const DeadlineSession& session, esp_peer_handle_t peer) {
    RODAK_CHECK_EQ(session.failed.load(), 1u);
    CheckSessionReleased(fixture, session, peer);
}

// A JPEG callback admitted by the display fake and parked before it enters the service.
struct LateFrame {
    retirement_host::Gate admitted;
    std::atomic<bool> emitted{false};
    std::atomic<bool> returned{false};
    std::atomic<uint32_t> pending_sequence{0};
    std::atomic<size_t> pending_bytes{0};
    std::atomic<uint64_t> received{0};
    std::atomic<uint64_t> dropped{0};
};
}  // namespace

RODAK_TEST("display deadline without any channel closes at exactly 20000 ms and reclaims media") {
    Fixture fixture;
    retirement_host::RejectCleanupTask(true);
    host::FreezeClock();
    auto session = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, session));
    const auto peer = fixture.peer;
    const int64_t started_us = esp_timer_get_time();
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), started_us + kDefaultDeadlineUs);
    ResetAllocationWatches();
    std::vector<uint8_t> jpeg;
    {
        WatchCppAllocation capture;
        jpeg = std::vector<uint8_t>(8192, 9);
    }
    RODAK_CHECK(fixture.display.EmitJpeg(std::move(jpeg), 1, 100));
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(3));
    host::AdvanceTimeUs(kDefaultDeadlineUs - 1);
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 3));
    RODAK_CHECK(fixture.service.IsRunning());
    RODAK_CHECK_FALSE(host::IsClosed(peer));
    RODAK_CHECK_EQ(session->terminal.load(), 0u);
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 0u);
    host::AdvanceTimeUs(1);
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    CheckTimedOutAndReleased(fixture, *session, peer);
    RODAK_CHECK_EQ(allocation_watches[0].releases.load(), 1u);
    RODAK_CHECK_EQ(allocation_watches[0].live.load(), nullptr);
    RODAK_CHECK(host::SentFrames().empty());
    RODAK_CHECK_EQ(retirement_host::Snapshot().cleanup_create_attempts, 0u);
    PrintAllocationEvidence("connect-deadline");

    auto retry = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, retry));
    RODAK_CHECK(fixture.peer != peer);
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), esp_timer_get_time() + kDefaultDeadlineUs);
    fixture.Stop();
    RODAK_CHECK_EQ(retry->closed.load(), 1u);
    RODAK_CHECK_EQ(retry->failed.load(), 0u);
    RODAK_CHECK_EQ(session->terminal.load(), 1u);
}

RODAK_TEST("display deadline with only screen-control open still expires") {
    Fixture fixture;
    host::FreezeClock();
    auto session = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, session));
    const auto peer = fixture.peer;
    const int64_t deadline_us = ConnectDeadline(fixture.service);
    host::OpenControlChannel(peer, 61);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.control_channel_open_);
        RODAK_CHECK_FALSE(fixture.service.channel_open_);
    }
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), deadline_us);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(3));
    host::AdvanceTimeUs(kDefaultDeadlineUs);
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    CheckTimedOutAndReleased(fixture, *session, peer);
}

RODAK_TEST("display deadline screen-jpeg open at the last microsecond clears only its own Start") {
    Fixture fixture;
    host::FreezeClock();
    auto session = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, session));
    const auto peer = fixture.peer;
    host::OpenControlChannel(peer, 71);
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(3));
    host::AdvanceTimeUs(kDefaultDeadlineUs - 1);
    host::OpenVideoChannel(peer, 73);
    host::AdvanceTimeUs(1 + 60000000);
    const bool looped = host::WaitForMainLoops(host::MainLoopCount() + 5);
    const bool survived = looped && fixture.service.IsRunning() && !host::IsClosed(peer) &&
                          session->terminal.load() == 0;
    RODAK_CHECK(survived);
    RODAK_CHECK(fixture.service.IsChannelOpen());
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), 0);
    fixture.Stop();
    RODAK_CHECK_EQ(session->closed.load(), 1u);
    RODAK_CHECK_EQ(session->failed.load(), 0u);

    // The cleared deadline and open channel belong to the old Start; the next one is bounded again.
    auto next = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, next));
    const auto next_peer = fixture.peer;
    RODAK_CHECK_FALSE(fixture.service.IsChannelOpen());
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), esp_timer_get_time() + kDefaultDeadlineUs);
    host::RunPeerTasks();
    host::AdvanceTimeUs(kDefaultDeadlineUs);
    const bool reclaimed = WaitForReclaim(2);
    RODAK_CHECK(reclaimed);
    CheckTimedOutAndReleased(fixture, *next, next_peer);
    RODAK_CHECK_EQ(session->terminal.load(), 1u);
}

RODAK_TEST("display deadline is owned by each Start across ordered Stop and restart") {
    Fixture fixture;
    host::FreezeClock();
    auto first = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, first));
    host::RunPeerTasks();
    host::AdvanceTimeUs(15000000);
    fixture.Stop();
    RODAK_CHECK_EQ(first->closed.load(), 1u);
    RODAK_CHECK_EQ(first->failed.load(), 0u);
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), 0);

    auto second = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, second));
    const auto peer = fixture.peer;
    const int64_t second_deadline_us = esp_timer_get_time() + kDefaultDeadlineUs;
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), second_deadline_us);
    host::RunPeerTasks();
    // Past the first Start's 20 s deadline but inside the second's.
    host::AdvanceTimeUs(10000000);
    RODAK_CHECK(host::WaitForMainLoops(host::MainLoopCount() + 3));
    RODAK_CHECK(fixture.service.IsRunning());
    RODAK_CHECK_EQ(second->terminal.load(), 0u);
    RODAK_CHECK(fixture.lease->IsActive());
    host::AdvanceTimeUs(kDefaultDeadlineUs - 10000000);
    const bool reclaimed = WaitForReclaim(2);
    RODAK_CHECK(reclaimed);
    CheckTimedOutAndReleased(fixture, *second, peer);
    RODAK_CHECK_EQ(first->terminal.load(), 1u);
}

RODAK_TEST("display deadline claim cannot be revived by a late screen-jpeg open, admitted frame or fast restart") {
    Fixture fixture;
    host::FreezeClock();
    auto session = std::make_shared<DeadlineSession>();
    auto restart_inside_terminal = std::make_shared<std::atomic<int>>(-1);
    RODAK_CHECK(StartDeadlineSession(fixture, session, [&fixture, restart_inside_terminal] {
        // A fast restart from the terminal callback must wait for the old task's retirement.
        Service::Config again;
        again.stream_lease = std::make_shared<rodakos::StreamLease>(1, 1, 100, "too-early");
        *restart_inside_terminal = fixture.service.Start(again, [](auto, auto&&) {}) ? 1 : 0;
    }));
    const auto peer = fixture.peer;
    RODAK_CHECK(fixture.display.EmitJpeg({8, 8, 8}, 1, 100));
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_EQ(fixture.service.pending_jpeg_sequence_, 1u);
    }
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(3));

    // Admit frame 2 into the display callback and park it before HandleJpeg. FinishStop's
    // StopJpegStream must then wait for it, so the claim, the late open and the frame's
    // HandleJpeg all happen before esp_peer_close.
    auto late = std::make_shared<LateFrame>();
    Service* service = &fixture.service;
    fixture.display.before_callback = [late] { late->admitted.Enter(); };
    fixture.display.after_callback = [late, service] {
        std::lock_guard<std::recursive_mutex> lock(service->mutex_);
        late->pending_sequence = service->pending_jpeg_sequence_;
        late->pending_bytes = service->pending_jpeg_.size();
        late->received = service->stats_frames_received_.load();
        late->dropped = service->stats_frames_dropped_.load();
    };
    std::thread emitter([&fixture, late] {
        late->emitted = fixture.display.EmitJpeg({9, 9, 9}, 2, 200);
        late->returned = true;
    });
    const bool admitted = late->admitted.Wait();
    // One microsecond short of the deadline the session stays up; the peer task's transport
    // log then re-arms past the claim, so the frame counters below are not windowed away.
    host::AdvanceTimeUs(kDefaultDeadlineUs - 1);
    const bool looped = host::WaitForMainLoops(host::MainLoopCount() + 3);
    const bool running_before_edge = fixture.service.IsRunning() && session->terminal.load() == 0;
    host::AdvanceTimeUs(1);
    const bool claimed = WaitForStopRequest(fixture.service);
    const bool cleanup_entered = host::WaitForCleanupEntry();
    host::OpenVideoChannel(peer, 81);
    bool revived = false;
    uint32_t pending_before_release = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        revived = fixture.service.channel_open_ || fixture.service.connect_deadline_us_ != 0 ||
                  fixture.service.video_stream_id_ != 0 ||
                  fixture.service.terminal_state_ != ESP_PEER_STATE_CONNECT_FAILED;
        pending_before_release = fixture.service.pending_jpeg_sequence_;
    }
    const uint64_t received_before = fixture.service.stats_frames_received_.load();
    const uint64_t dropped_before = fixture.service.stats_frames_dropped_.load();
    const bool parked_before_close = !late->returned.load() && !host::IsClosed(peer);
    late->admitted.Release();
    emitter.join();
    fixture.display.before_callback = {};
    fixture.display.after_callback = {};
    RODAK_CHECK(admitted);
    RODAK_CHECK(looped);
    RODAK_CHECK(running_before_edge);
    RODAK_CHECK(claimed);
    RODAK_CHECK(cleanup_entered);
    RODAK_CHECK_FALSE(revived);
    RODAK_CHECK(parked_before_close);
    RODAK_CHECK_EQ(pending_before_release, 1u);
    // The admitted frame really entered HandleJpeg after the claim and was refused there.
    RODAK_CHECK(late->emitted.load());
    RODAK_CHECK_EQ(late->received.load(), received_before + 1);
    RODAK_CHECK_EQ(late->dropped.load(), dropped_before + 1);
    RODAK_CHECK_EQ(late->pending_sequence.load(), 1u);
    RODAK_CHECK_EQ(late->pending_bytes.load(), 3u);
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    RODAK_CHECK_EQ(restart_inside_terminal->load(), 0);
    CheckTimedOutAndReleased(fixture, *session, peer);
    RODAK_CHECK(host::SentFrames().empty());

    auto replacement = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, replacement));
    const auto replacement_peer = fixture.peer;
    RODAK_CHECK(replacement_peer != peer);
    host::OpenVideoChannel(replacement_peer, 83);
    host::RunPeerTasks();
    RODAK_CHECK(fixture.display.EmitJpeg({7, 7, 7}, 1, 300));
    RODAK_CHECK(host::WaitForVideoSendReturns(83, 1));
    fixture.Stop();
    RODAK_CHECK_EQ(session->terminal.load(), 1u);
    RODAK_CHECK_EQ(replacement->closed.load(), 1u);
    const auto frames = host::SentFrames();
    RODAK_CHECK_EQ(frames.size(), 1u);
    CheckVideo(frames[0], replacement_peer, 83, {7, 7, 7});
}

RODAK_TEST("display terminal callback runs outside the service and peer API locks") {
    Fixture fixture;
    host::FreezeClock();
    auto session = std::make_shared<DeadlineSession>();
    auto pause = std::make_shared<retirement_host::Gate>();
    RODAK_CHECK(StartDeadlineSession(fixture, session, [pause] { pause->Enter(); }));
    const auto peer = fixture.peer;
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(3));
    host::AdvanceTimeUs(kDefaultDeadlineUs);
    const bool paused = pause->Wait();
    // Other threads use entries guarded by mutex_ and peer_api_mutex_ while the peer task is
    // parked inside the terminal callback. The pause is released before any join, so a lock
    // still held across the callback fails a check instead of hanging the suite.
    std::atomic<int> running{-1};
    std::atomic<int> signaled{-1};
    std::atomic<int> replaced{-1};
    std::atomic<bool> stop_returned{false};
    std::thread entries([&] {
        running = fixture.service.IsRunning() ? 1 : 0;
        const uint8_t sdp[] = {'v', '=', '0'};
        signaled = fixture.service.HandleRemoteMessage(ESP_PEER_MSG_TYPE_SDP, sdp, sizeof(sdp)) ? 1 : 0;
        Service::Config again;
        again.stream_lease = std::make_shared<rodakos::StreamLease>(1, 1, 500, "during-terminal");
        replaced = fixture.service.Start(again, [](auto, auto&&) {}) ? 1 : 0;
    });
    std::thread stopping([&] { fixture.service.Stop(); stop_returned = true; });
    const bool answered = WaitUntil([&] { return replaced.load() != -1; },
                                    std::chrono::milliseconds(1000));
    const uint32_t observed = static_cast<uint32_t>(fixture.service.ObserveLifecycle());
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    // Stop must still join the old generation, which is inside its terminal callback.
    const bool stop_returned_early = stop_returned.load();
    pause->Release();
    entries.join();
    stopping.join();
    RODAK_CHECK(paused);
    RODAK_CHECK(answered);
    RODAK_CHECK_EQ(running.load(), 0);
    RODAK_CHECK_EQ(signaled.load(), 0);
    RODAK_CHECK_EQ(replaced.load(), 0);
    RODAK_CHECK_EQ(observed, kUnsettledObservation);
    RODAK_CHECK_FALSE(stop_returned_early);
    RODAK_CHECK(stop_returned.load());
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    CheckTimedOutAndReleased(fixture, *session, peer);
    RODAK_CHECK(host::SentSignals().empty());

    auto next = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, next));
    RODAK_CHECK(fixture.peer != peer);
    fixture.Stop();
    RODAK_CHECK_EQ(next->closed.load(), 1u);
    RODAK_CHECK_EQ(session->terminal.load(), 1u);
}

RODAK_TEST("display revoked lease refuses a later screen-jpeg open before its asynchronous Stop") {
    Fixture fixture;
    host::FreezeClock();
    auto session = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, session));
    const auto peer = fixture.peer;
    const int64_t deadline_us = ConnectDeadline(fixture.service);
    host::OpenControlChannel(peer, 91);
    // A connection epoch change revokes the lease first; MQTT stops the stream later.
    fixture.lease->Revoke();
    host::OpenVideoChannel(peer, 93);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_FALSE(fixture.service.channel_open_);
        RODAK_CHECK(fixture.service.video_stream_id_ == 0);
        RODAK_CHECK_EQ(fixture.service.connect_deadline_us_, deadline_us);
        RODAK_CHECK(fixture.service.stop_requested_);
        RODAK_CHECK_EQ(fixture.service.terminal_state_, ESP_PEER_STATE_DATA_CHANNEL_CLOSED);
    }
    RODAK_CHECK_FALSE(fixture.service.IsChannelOpen());
    host::RunPeerTasks();
    const bool reclaimed = WaitForReclaim(1);
    RODAK_CHECK(reclaimed);
    RODAK_CHECK_EQ(session->channel_closed.load(), 1u);
    RODAK_CHECK_EQ(session->failed.load(), 0u);
    CheckSessionReleased(fixture, *session, peer);
    RODAK_CHECK(host::SentFrames().empty());

    // A replacement with its own active lease still admits its own screen-jpeg open.
    auto next = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, next));
    const auto next_peer = fixture.peer;
    host::OpenVideoChannel(next_peer, 95);
    RODAK_CHECK(fixture.service.IsChannelOpen());
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), 0);
    fixture.Stop();
    RODAK_CHECK_EQ(next->closed.load(), 1u);
    RODAK_CHECK_EQ(session->terminal.load(), 1u);
}

namespace {
// One Start whose own synchronous NEW_CONNECTION callback calls Stop, as a public StateCallback
// may. Shared with that callback so a failed check never leaves it pointing at a dead frame.
struct CancelledStart {
    std::atomic<bool> stop_inside_sdk_returned{false};
    std::atomic<bool> closed_at_reentrant_stop{true};
    std::atomic<size_t> terminal_inside_sdk{1};
    std::atomic<uint32_t> observed_inside_sdk{0};
    std::atomic<size_t> terminal{0};
    std::atomic<int> terminal_state{-1};
    std::atomic<bool> terminal_inside_new_connection{true};
    std::atomic<bool> self_stop_returned{false};
    std::atomic<int> self_restart{-1};
    retirement_host::Gate pause;
};
using CancelledStartPtr = std::shared_ptr<CancelledStart>;

struct CancelledStartResult {
    bool started = true;
    bool paused = false;
    bool answered = false;
    int running = -1;
    int signaled = -1;
    int replaced = -1;
    uint32_t observed_during_terminal = 0;
    bool start_returned_during_terminal = true;
    bool stop_returned_early = true;
    bool stop_returned = false;
    uint32_t observed_after = 0;
    size_t tasks_created = 1;
    esp_peer_handle_t peer = nullptr;
};

// Starts on its own thread, parks inside the terminal callback, then uses public entries and a
// concurrent Stop from other threads. The pause is released before any join, so a lock held
// across the callback fails a check instead of hanging the suite.
CancelledStartResult RunCancelledStart(Fixture& fixture, const CancelledStartPtr& probe) {
    CancelledStartResult result;
    Service& service = fixture.service;
    Service::Config config;
    auto candidate = std::make_shared<rodakos::StreamLease>(1, 1, ++fixture.next_lease_nonce, "cancelled-start");
    fixture.last_candidate = candidate;
    fixture.lease = candidate;
    config.stream_lease = candidate;
    const size_t tasks_before = retirement_host::Snapshot().tasks_created;
    std::atomic<int> started{-1};
    std::thread starter([&service, config, probe, &started] {
        const bool value = service.Start(config, [](auto, auto&&) {}, [&service, probe](esp_peer_state_t state) {
            if (state == ESP_PEER_STATE_NEW_CONNECTION) {
                service.Stop();
                probe->stop_inside_sdk_returned = true;
                probe->closed_at_reentrant_stop = host::IsClosed(host::LatestPeer());
                probe->terminal_inside_sdk = probe->terminal.load();
                probe->observed_inside_sdk = static_cast<uint32_t>(service.ObserveLifecycle());
                return;
            }
            ++probe->terminal;
            probe->terminal_state = static_cast<int>(state);
            probe->terminal_inside_new_connection = host::InsideNewConnection();
            // The Start owner reenters from its own terminal callback: no self wait, no restart.
            service.Stop();
            probe->self_stop_returned = true;
            Service::Config again;
            again.stream_lease = std::make_shared<rodakos::StreamLease>(1, 1, 700, "self-restart");
            probe->self_restart = service.Start(again, [](auto, auto&&) {}) ? 1 : 0;
            // A wrongly admitted restart is stopped here, before this callback returns into the
            // cancelled generation's cleanup. Otherwise FinishStop clears peer_task_ready_ and the
            // restart's parked PeerTask spins forever, turning the failed check into a hang.
            if (probe->self_restart.load() == 1) service.Stop();
            probe->pause.Enter();
        });
        started = value ? 1 : 0;
    });
    result.paused = probe->pause.Wait();
    std::atomic<bool> probe_open{result.paused};
    std::atomic<int> running{-1};
    std::atomic<int> signaled{-1};
    std::atomic<int> replaced{-1};
    std::atomic<bool> stop_returned{false};
    std::thread entries([&] {
        running = service.IsRunning() ? 1 : 0;
        const uint8_t sdp[] = {'v', '=', '0'};
        signaled = service.HandleRemoteMessage(ESP_PEER_MSG_TYPE_SDP, sdp, sizeof(sdp)) ? 1 : 0;
        Service::Config other;
        other.stream_lease = std::make_shared<rodakos::StreamLease>(1, 1, 701, "replacement");
        // If the callback had to be released to unblock the public entries,
        // a replacement would race cleanup outside the interval under test.
        if (!probe_open.load()) return;
        const bool admitted = service.Start(other, [](auto, auto&&) {});
        // A wrongly admitted replacement is stopped before the pause can be released, for the
        // same reason as the self restart above.
        if (admitted) service.Stop();
        replaced = admitted ? 1 : 0;
    });
    std::thread stopping([&] { service.Stop(); stop_returned = true; });
    result.answered = WaitUntil([&] { return replaced.load() != -1; }, std::chrono::milliseconds(1000));
    result.observed_during_terminal = static_cast<uint32_t>(service.ObserveLifecycle());
    result.start_returned_during_terminal = started.load() != -1;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    // An external Stop must wait for this Start generation's cleanup and terminal callback.
    result.stop_returned_early = stop_returned.load();
    probe_open = false;
    probe->pause.Release();
    entries.join();
    stopping.join();
    starter.join();
    result.started = started.load() == 1;
    result.running = running.load();
    result.signaled = signaled.load();
    result.replaced = replaced.load();
    result.stop_returned = stop_returned.load();
    result.observed_after = static_cast<uint32_t>(service.ObserveLifecycle());
    result.tasks_created = retirement_host::Snapshot().tasks_created - tasks_before;
    result.peer = host::LatestPeer();
    return result;
}

void CheckCancelledStart(Fixture& fixture, const CancelledStart& probe, const CancelledStartResult& result) {
    // Inside esp_peer_new_connection the reentrant Stop only records the cancel.
    RODAK_CHECK(probe.stop_inside_sdk_returned.load());
    RODAK_CHECK_FALSE(probe.closed_at_reentrant_stop.load());
    RODAK_CHECK_FALSE(host::ClosedInsideNewConnection());
    RODAK_CHECK_EQ(probe.terminal_inside_sdk.load(), 0u);
    RODAK_CHECK_EQ(probe.observed_inside_sdk.load(), kUnsettledObservation);
    RODAK_CHECK_FALSE(result.started);
    RODAK_CHECK_EQ(probe.terminal.load(), 1u);
    RODAK_CHECK_EQ(probe.terminal_state.load(), static_cast<int>(ESP_PEER_STATE_CLOSED));
    RODAK_CHECK(result.paused);
    // The SDK has returned, and the terminal callback runs with no service or peer API lock.
    RODAK_CHECK_FALSE(probe.terminal_inside_new_connection.load());
    RODAK_CHECK(probe.self_stop_returned.load());
    RODAK_CHECK_EQ(probe.self_restart.load(), 0);
    RODAK_CHECK(result.answered);
    RODAK_CHECK_EQ(result.running, 0);
    RODAK_CHECK_EQ(result.signaled, 0);
    RODAK_CHECK_EQ(result.replaced, 0);
    RODAK_CHECK_EQ(result.observed_during_terminal, kUnsettledObservation);
    RODAK_CHECK_FALSE(result.start_returned_during_terminal);
    RODAK_CHECK_FALSE(result.stop_returned_early);
    RODAK_CHECK(result.stop_returned);
    // The cancelled generation never created a peer task; it settles to idle on its own.
    RODAK_CHECK_EQ(result.tasks_created, 0u);
    RODAK_CHECK_EQ(result.observed_after, kIdleObservation);
    RODAK_CHECK(host::IsClosed(result.peer));
    RODAK_CHECK_FALSE(fixture.service.IsRunning());
    RODAK_CHECK_FALSE(fixture.service.IsChannelOpen());
    RODAK_CHECK_FALSE(fixture.display.capture_running);
    RODAK_CHECK_FALSE(fixture.display.jpeg_running);
    RODAK_CHECK_FALSE(fixture.lease->IsActive());
    RODAK_CHECK_EQ(ConnectDeadline(fixture.service), 0);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.start_owner_ == nullptr);
        RODAK_CHECK(fixture.service.peer_task_ == nullptr);
        RODAK_CHECK(fixture.service.peer_ == nullptr);
        RODAK_CHECK_FALSE(fixture.service.config_.stream_lease);
        RODAK_CHECK_EQ(fixture.service.pending_jpeg_.capacity(), 0u);
    }
    RODAK_CHECK(host::SentSignals().empty());
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 0u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_task_buffers, 0u);
}

// After a cancelled Start the service admits and runs an ordinary session again.
void CheckStartsAfterCancel(Fixture& fixture, esp_peer_handle_t cancelled_peer) {
    auto next = std::make_shared<DeadlineSession>();
    RODAK_CHECK(StartDeadlineSession(fixture, next));
    RODAK_CHECK(fixture.peer != cancelled_peer);
    RODAK_CHECK(fixture.service.IsRunning());
    RODAK_CHECK_EQ(static_cast<uint32_t>(fixture.service.ObserveLifecycle()),
                   static_cast<uint32_t>(Service::LifecycleObservation::kRunning));
    host::OpenVideoChannel(fixture.peer, 97);
    RODAK_CHECK(fixture.service.IsChannelOpen());
    fixture.Stop();
    // The synchronous NEW_CONNECTION is not terminal; only Stop's CLOSED counts as one.
    RODAK_CHECK_EQ(next->closed.load(), 1u);
    RODAK_CHECK_EQ(next->terminal.load(), 2u);
    RODAK_CHECK_EQ(static_cast<uint32_t>(fixture.service.ObserveLifecycle()), kIdleObservation);
}
}  // namespace

RODAK_TEST("display first Start cancelled inside SDK NEW_CONNECTION defers close and terminal past the SDK") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK_FALSE(fixture.service.peer_retirement_);
    }
    auto probe = std::make_shared<CancelledStart>();
    const auto result = RunCancelledStart(fixture, probe);
    CheckCancelledStart(fixture, *probe, result);
    CheckStartsAfterCancel(fixture, result.peer);
    RODAK_CHECK_EQ(probe->terminal.load(), 1u);
}

RODAK_TEST("display second Start cancelled inside SDK NEW_CONNECTION waits for its own generation, not the reclaimed ticket") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    RODAK_CHECK(fixture.TryStart());
    const auto first_peer = fixture.peer;
    fixture.Stop();
    RODAK_CHECK(host::IsClosed(first_peer));
    {
        // The predecessor's ticket stays stored, and its task is already deleted and reclaimed.
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.peer_retirement_);
        RODAK_CHECK(fixture.service.peer_task_ == nullptr);
    }
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    RODAK_CHECK_EQ(retirement_host::Snapshot().live_tasks, 0u);
    auto probe = std::make_shared<CancelledStart>();
    const auto result = RunCancelledStart(fixture, probe);
    RODAK_CHECK(result.peer != first_peer);
    CheckCancelledStart(fixture, *probe, result);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 1u);
    CheckStartsAfterCancel(fixture, result.peer);
    RODAK_CHECK_EQ(retirement_host::Snapshot().task_deletes, 2u);
}

RODAK_TEST("display Start cancelled inside a failing SDK NEW_CONNECTION still cleans up and publishes CLOSED once") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    host::SetConnectionResult(ESP_PEER_ERR_FAIL);
    auto probe = std::make_shared<CancelledStart>();
    const auto result = RunCancelledStart(fixture, probe);
    CheckCancelledStart(fixture, *probe, result);
    host::SetConnectionResult(ESP_PEER_ERR_NONE);
    CheckStartsAfterCancel(fixture, result.peer);
    RODAK_CHECK_EQ(probe->terminal.load(), 1u);
}

RODAK_TEST("display Start passes a synchronous SDK NEW_CONNECTION through without a cancel") {
    Fixture fixture;
    host::SetNewConnectionState(true);
    auto states = std::make_shared<std::vector<int>>();
    auto states_mutex = std::make_shared<std::mutex>();
    Service::Config config;
    fixture.lease = std::make_shared<rodakos::StreamLease>(1, 1, ++fixture.next_lease_nonce, "plain");
    config.stream_lease = fixture.lease;
    RODAK_CHECK(fixture.service.Start(config, [](auto, auto&&) {}, [states, states_mutex](esp_peer_state_t state) {
        std::lock_guard<std::mutex> lock(*states_mutex);
        states->push_back(static_cast<int>(state));
    }));
    const auto peer = host::LatestPeer();
    RODAK_CHECK_FALSE(host::ClosedInsideNewConnection());
    RODAK_CHECK_FALSE(host::IsClosed(peer));
    RODAK_CHECK_EQ(static_cast<uint32_t>(fixture.service.ObserveLifecycle()),
                   static_cast<uint32_t>(Service::LifecycleObservation::kRunning));
    {
        std::lock_guard<std::recursive_mutex> lock(fixture.service.mutex_);
        RODAK_CHECK(fixture.service.start_owner_ == nullptr);
        RODAK_CHECK(fixture.service.peer_task_ != nullptr);
    }
    host::RunPeerTasks();
    RODAK_CHECK(host::WaitForMainLoops(2));
    fixture.Stop();
    RODAK_CHECK(host::IsClosed(peer));
    std::lock_guard<std::mutex> lock(*states_mutex);
    RODAK_CHECK_EQ(states->size(), 2u);
    RODAK_CHECK_EQ((*states)[0], static_cast<int>(ESP_PEER_STATE_NEW_CONNECTION));
    RODAK_CHECK_EQ((*states)[1], static_cast<int>(ESP_PEER_STATE_CLOSED));
}
