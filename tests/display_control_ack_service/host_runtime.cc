#include "host_runtime.h"
#include "freertos/task.h"
#include "esp_peer_default.h"
#include "esp_heap_caps.h"
#include "task_retirement_host.h"
#include "phone_os/task-retirement.h"

#include <chrono>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace {
struct Peer {
    esp_peer_cfg_t config{};
    bool closed = false;
    bool sending = false;
};
std::mutex host_mutex;
std::condition_variable host_condition;
std::vector<std::unique_ptr<Peer>> peers;
std::vector<rodakos_test::display_host::SentFrame> sent_frames;
bool block_next_send = false;
bool send_blocked = false;
bool release_send = false;
bool close_overlap = false;
bool cleanup_entered = false;
std::atomic<int> send_result{ESP_PEER_ERR_NONE};
std::function<void()> next_send_return;
std::atomic<int64_t> clock_offset_us{0};
std::atomic<bool> clock_frozen{false};
std::atomic<int64_t> frozen_clock_us{0};
int64_t SteadyNowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
size_t main_loop_count = 0;
size_t clock_reads = 0;
std::atomic<int64_t> main_loop_cost_us{0};
std::atomic<int> main_loop_result{ESP_PEER_ERR_NONE};
std::atomic<int64_t> send_cost_us{0};
int open_result = ESP_PEER_ERR_NONE;
bool default_impl_available = true;
int connection_result = ESP_PEER_ERR_NONE;
bool new_connection_state = false;
std::atomic<bool> inside_new_connection{false};
bool closed_inside_new_connection = false;
std::vector<rodakos_test::display_host::OpenAttempt> open_attempts;
std::vector<rodakos_test::display_host::SentSignal> sent_signals;
std::vector<std::string> captured_logs;
std::atomic<bool> capture_logs{false};
std::array<size_t, 6> heap_values{1048576, 1048576, 1048576, 1048576, 1048576, 1048576};
int signal_result = ESP_PEER_ERR_NONE;
bool close_state_callback = false;
}

namespace rodakos_test::display_host {
void JoinTasks() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (retirement_host::Snapshot().live_tasks != 0) {
        rodakos::PumpTaskRetirements();
        if (std::chrono::steady_clock::now() >= deadline) {
            std::fputs("peer fixture left a live business task\n", stderr);
            std::abort();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    retirement_host::JoinTasks();
}
void Reset() {
    JoinTasks();
    retirement_host::Reset();
    retirement_host::SetAutoStart(false);
    retirement_host::SetDelayHook([](TickType_t) {
        // Preserve the fixture's deterministic peer-loop admission: an external
        // Stop or explicit RunPeerTasks releases only tasks already created.
        if (!retirement_host::IsWorkerTask()) retirement_host::RunTasks();
    });
    std::lock_guard<std::mutex> lock(host_mutex);
    peers.clear();
    open_attempts.clear();
    sent_signals.clear();
    captured_logs.clear();
    capture_logs = false;
    heap_values.fill(1048576);
    signal_result = ESP_PEER_ERR_NONE;
    close_state_callback = false;
    sent_frames.clear();
    block_next_send = send_blocked = release_send = close_overlap = false;
    cleanup_entered = false;
    send_result = open_result = ESP_PEER_ERR_NONE;
    next_send_return = {};
    clock_offset_us = 0;
    clock_frozen = false;
    main_loop_count = 0;
    main_loop_result = ESP_PEER_ERR_NONE;
    clock_reads = 0;
    main_loop_cost_us = send_cost_us = 0;
    connection_result = ESP_PEER_ERR_NONE;
    new_connection_state = false;
    inside_new_connection = false;
    closed_inside_new_connection = false;
    default_impl_available = true;
}
esp_peer_handle_t LatestPeer() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return peers.empty() ? nullptr : peers.back().get();
}
void OpenControlChannel(esp_peer_handle_t peer, uint16_t stream_id) {
    auto* value = static_cast<Peer*>(peer);
    esp_peer_data_channel_info_t channel{};
    channel.label = const_cast<char*>("screen-control");
    channel.stream_id = stream_id;
    value->config.on_channel_open(&channel, value->config.ctx);
}
void OpenVideoChannel(esp_peer_handle_t peer, uint16_t stream_id) {
    auto* value = static_cast<Peer*>(peer);
    esp_peer_data_channel_info_t channel{};
    channel.label = const_cast<char*>("screen-jpeg");
    channel.stream_id = stream_id;
    value->config.on_channel_open(&channel, value->config.ctx);
}
void OpenCameraChannel(esp_peer_handle_t peer, uint16_t stream_id) {
    auto* value = static_cast<Peer*>(peer);
    esp_peer_data_channel_info_t channel{};
    channel.label = const_cast<char*>("camera-jpeg");
    channel.stream_id = stream_id;
    value->config.on_channel_open(&channel, value->config.ctx);
}
void Receive(esp_peer_handle_t peer, uint16_t stream_id, const std::string& payload) {
    auto* value = static_cast<Peer*>(peer);
    esp_peer_data_frame_t frame{};
    frame.type = ESP_PEER_DATA_CHANNEL_DATA;
    frame.stream_id = stream_id;
    frame.data = reinterpret_cast<uint8_t*>(const_cast<char*>(payload.data()));
    frame.size = static_cast<int>(payload.size());
    value->config.on_data(&frame, value->config.ctx);
}
void EmitState(esp_peer_handle_t peer, esp_peer_state_t state) {
    auto* value = static_cast<Peer*>(peer);
    value->config.on_state(state, value->config.ctx);
}
void CloseControlChannel(esp_peer_handle_t peer, uint16_t stream_id) {
    auto* value = static_cast<Peer*>(peer);
    esp_peer_data_channel_info_t channel{};
    channel.label = const_cast<char*>("screen-control");
    channel.stream_id = stream_id;
    value->config.on_channel_close(&channel, value->config.ctx);
}
std::vector<SentFrame> SentFrames() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return sent_frames;
}
bool WaitForSendReturns(size_t minimum) {
    std::unique_lock<std::mutex> lock(host_mutex);
    return host_condition.wait_for(lock, std::chrono::seconds(2), [&] {
        return static_cast<size_t>(std::count_if(sent_frames.begin(), sent_frames.end(),
            [](const auto& frame) { return frame.returned; })) >= minimum;
    });
}
bool WaitForVideoSendReturns(uint16_t stream_id, size_t minimum) {
    std::unique_lock<std::mutex> lock(host_mutex);
    return host_condition.wait_for(lock, std::chrono::seconds(2), [&] {
        return static_cast<size_t>(std::count_if(sent_frames.begin(), sent_frames.end(),
            [&](const auto& frame) { return frame.returned && frame.stream_id == stream_id; })) >= minimum;
    });
}
size_t MainLoopCount() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return main_loop_count;
}
bool IsClosed(esp_peer_handle_t peer) {
    std::lock_guard<std::mutex> lock(host_mutex);
    return static_cast<Peer*>(peer)->closed;
}
bool CloseOverlappedSend() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return close_overlap;
}
void BlockNextSend() {
    std::lock_guard<std::mutex> lock(host_mutex);
    block_next_send = true;
    send_blocked = release_send = false;
    cleanup_entered = false;
}
bool WaitForBlockedSend() {
    std::unique_lock<std::mutex> lock(host_mutex);
    return host_condition.wait_for(lock, std::chrono::seconds(2), [] { return send_blocked; });
}
void ReleaseSend() {
    std::lock_guard<std::mutex> lock(host_mutex);
    release_send = true;
    host_condition.notify_all();
}
void NotifyCleanupEntry() {
    std::lock_guard<std::mutex> lock(host_mutex);
    cleanup_entered = true;
    host_condition.notify_all();
}
bool WaitForCleanupEntry() {
    std::unique_lock<std::mutex> lock(host_mutex);
    return host_condition.wait_for(lock, std::chrono::seconds(2), [] { return cleanup_entered; });
}
void SetSendResult(int result) { send_result = result; }
void OnNextSendReturn(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(host_mutex);
    next_send_return = std::move(callback);
}
void SetOpenResult(int result) { open_result = result; }
void SetDefaultImplAvailable(bool available) { default_impl_available = available; }
void SetConnectionResult(int result) { connection_result = result; }
void SetNewConnectionState(bool enabled) { new_connection_state = enabled; }
bool InsideNewConnection() { return inside_new_connection.load(); }
bool ClosedInsideNewConnection() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return closed_inside_new_connection;
}
void SetTaskCreationAllowed(bool allowed) { retirement_host::SetCreationAllowed(allowed); }
void AdvanceTimeUs(int64_t delta) { clock_offset_us.fetch_add(delta); }
void FreezeClock() {
    frozen_clock_us = SteadyNowUs();
    clock_frozen = true;
}
void RunPeerTasks() {
    retirement_host::RunTasks();
}
bool WaitForMainLoops(size_t minimum) {
    std::unique_lock<std::mutex> lock(host_mutex);
    return host_condition.wait_for(lock, std::chrono::seconds(2),
        [&] { return main_loop_count >= minimum; });
}
size_t ClockReads() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return clock_reads;
}
bool WaitForClockReads(size_t minimum) {
    std::unique_lock<std::mutex> lock(host_mutex);
    return host_condition.wait_for(lock, std::chrono::seconds(2), [&] { return clock_reads >= minimum; });
}
void SetMainLoopCostUs(int64_t value) { main_loop_cost_us = value; }
void SetMainLoopResult(int result) { main_loop_result = result; }
void SetSendCostUs(int64_t value) { send_cost_us = value; }
std::vector<OpenAttempt> OpenAttempts() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return open_attempts;
}
std::vector<SentSignal> SentSignals() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return sent_signals;
}
void SetSignalResult(int result) { signal_result = result; }
void SetCloseStateCallback(bool enabled) { close_state_callback = enabled; }
void SetLogCapture(bool enabled) { capture_logs = enabled; }
std::vector<std::string> CapturedLogs() {
    std::lock_guard<std::mutex> lock(host_mutex);
    return captured_logs;
}
void SetHeapValues(const std::array<size_t, 6>& values) {
    std::lock_guard<std::mutex> lock(host_mutex);
    heap_values = values;
}
void CaptureLog(const char* tag, const char* format, ...) {
    if (!capture_logs) return;
    char buffer[1536];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    std::lock_guard<std::mutex> lock(host_mutex);
    captured_logs.push_back(std::string(tag) + ": " + buffer);
}
}

size_t heap_caps_get_free_size(unsigned caps) {
    std::lock_guard<std::mutex> lock(host_mutex);
    return heap_values[(caps & MALLOC_CAP_INTERNAL) ? 0 : (caps & MALLOC_CAP_DMA) ? 2 : 4];
}
size_t heap_caps_get_largest_free_block(unsigned caps) {
    std::lock_guard<std::mutex> lock(host_mutex);
    return heap_values[(caps & MALLOC_CAP_INTERNAL) ? 1 : (caps & MALLOC_CAP_DMA) ? 3 : 5];
}

int64_t esp_timer_get_time() {
    const int64_t now = (clock_frozen.load() ? frozen_clock_us.load() : SteadyNowUs()) +
        clock_offset_us.load();
    std::lock_guard<std::mutex> lock(host_mutex);
    ++clock_reads;
    host_condition.notify_all();
    return now;
}

extern "C" {
const esp_peer_ops_t* esp_peer_get_default_impl() {
    static const esp_peer_ops_t operations{};
    return default_impl_available ? &operations : nullptr;
}
int esp_peer_open(esp_peer_cfg_t* config, const esp_peer_ops_t*, esp_peer_handle_t* output) {
    std::lock_guard<std::mutex> lock(host_mutex);
    rodakos_test::display_host::OpenAttempt attempt;
    attempt.config = *config;
    attempt.config.extra_cfg = nullptr;
    attempt.default_abi_valid = config->extra_cfg != nullptr &&
                                config->extra_size == sizeof(esp_peer_default_cfg_t);
    if (attempt.default_abi_valid) {
        std::memcpy(&attempt.defaults, config->extra_cfg, sizeof(attempt.defaults));
    }
    open_attempts.push_back(attempt);
    if (open_result != ESP_PEER_ERR_NONE) return open_result;
    auto peer = std::make_unique<Peer>();
    peer->config = *config;
    *output = peer.get();
    peers.push_back(std::move(peer));
    return ESP_PEER_ERR_NONE;
}
int esp_peer_new_connection(esp_peer_handle_t handle) {
    if (!new_connection_state) return connection_result;
    auto* peer = static_cast<Peer*>(handle);
    inside_new_connection = true;
    peer->config.on_state(ESP_PEER_STATE_NEW_CONNECTION, peer->config.ctx);
    {
        // peer_new_connection stores into the peer after its state callback returns.
        std::lock_guard<std::mutex> lock(host_mutex);
        closed_inside_new_connection = closed_inside_new_connection || peer->closed;
    }
    inside_new_connection = false;
    return connection_result;
}
int esp_peer_main_loop(esp_peer_handle_t) {
    std::lock_guard<std::mutex> lock(host_mutex);
    clock_offset_us.fetch_add(main_loop_cost_us.load());
    ++main_loop_count;
    host_condition.notify_all();
    return main_loop_result.load();
}
int esp_peer_create_data_channel(esp_peer_handle_t, esp_peer_data_channel_cfg_t*) {
    return ESP_PEER_ERR_NONE;
}
int esp_peer_send_msg(esp_peer_handle_t peer, esp_peer_msg_t* message) {
    std::lock_guard<std::mutex> lock(host_mutex);
    sent_signals.push_back({peer, message->type,
        std::string(reinterpret_cast<const char*>(message->data), message->size),
        message->data[message->size] == 0});
    return signal_result;
}
int esp_peer_send_data(esp_peer_handle_t handle, esp_peer_data_frame_t* frame) {
    std::unique_lock<std::mutex> lock(host_mutex);
    auto* peer = static_cast<Peer*>(handle);
    if (peer->closed) return ESP_PEER_ERR_WRONG_STATE;
    peer->sending = true;
    // Capture the bytes and borrowed peer at the actual production API call.
    const size_t attempt = sent_frames.size();
    sent_frames.push_back({handle, frame->stream_id, frame->type,
        std::string(reinterpret_cast<const char*>(frame->data), frame->size)});
    if (block_next_send) {
        block_next_send = false;
        send_blocked = true;
        host_condition.notify_all();
        host_condition.wait(lock, [] { return release_send; });
    }
    peer->sending = false;
    clock_offset_us.fetch_add(send_cost_us.load());
    const int result = send_result.load();
    // Test callbacks only revoke a captured lease atomically. The SDK call has
    // already been admitted; revocation must affect its next fragment/retry.
    auto callback = std::move(next_send_return);
    if (callback) callback();
    sent_frames[attempt].result = result;
    sent_frames[attempt].returned = true;
    host_condition.notify_all();
    return result;
}
int esp_peer_close(esp_peer_handle_t handle) {
    auto* peer = static_cast<Peer*>(handle);
    {
        std::lock_guard<std::mutex> lock(host_mutex);
        close_overlap = close_overlap || peer->sending;
        closed_inside_new_connection = closed_inside_new_connection || inside_new_connection.load();
        peer->closed = true;
    }
    if (close_state_callback) peer->config.on_state(ESP_PEER_STATE_CLOSED, peer->config.ctx);
    return ESP_PEER_ERR_NONE;
}
}
