#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
namespace prepare_host {
void Reset(unsigned fail_creation = 0);
void ClearTrace();
void FailOpenTakeOnce();
bool OpenHeld();
unsigned LiveSemaphores();
unsigned CloudCalls();
const std::vector<bool>& PriorityOpenStates();
const std::vector<unsigned>& CloudReturnsAtPriorityReads();
extern std::function<void()> after_cloud_return;

// Socket mode replaces the fail-fast WSS sentinels with a synchronous single-thread model:
// connect and session.ready are dispatched from the transport's own event waits. By default
// worker creation fails and cleanup runs inline; kThread runs voice_ws_gc on a host thread.
enum class Worker { kFail, kThread };
struct SocketOptions {
    size_t ready_chunk = 0;       // 0 delivers each frame in one SDK callback.
    bool ready_fragmented = false; // TEXT + PING + CONT instead of one FIN text frame.
    Worker worker = Worker::kFail;
    bool worker_gated = false;     // The worker waits for ReleaseWorkers() before its entry.
    bool worker_finishes_first = false; // Creation returns only once the worker is suspended.
    bool cleanup_uses_lwip = true; // esp_websocket_client_stop() registers the caller's LwIP semaphore.
};
void EnableSocket(SocketOptions options = {});
void* CurrentClient();
unsigned LiveClients();
uint32_t SessionGeneration();
// The current client once session.ready has been fully dispatched to it.
bool OpenClient(void*& client, uint32_t& generation);
const std::vector<std::string>& SentTexts();
void DeliverChunk(void* client, int op_code, bool fin, const uint8_t* data, int data_len,
                  int payload_len, int payload_offset);
// Sends one WebSocket frame as consecutive SDK callbacks of at most |chunk| bytes.
void DeliverFrame(void* client, int op_code, bool fin, const std::vector<uint8_t>& frame,
                  size_t chunk = 0);
// WEBSOCKET_EVENT_DISCONNECTED, or WEBSOCKET_EVENT_ERROR when |error| is set.
void Disconnect(void* client, bool error = false);
// Runs once before the next frame-mutex acquisition, to model a callback preempted between
// its generation snapshot and the assembler lock.
extern std::function<void()> before_frame_lock;

// Host task identity: xTaskGetCurrentTaskHandle() reports MainTask() on every thread except
// voice_ws_gc workers and threads inside a TaskIdentity scope.
void* MainTask();
void* CurrentTask();
class TaskIdentity {
public:
    explicit TaskIdentity(void* task);
    ~TaskIdentity();
private:
    void* previous_;
};
void ReleaseWorkers();
unsigned LiveWorkers();
struct GcEvent {
    enum Kind { kMutexTake, kSemInit, kSemFree, kSuspend, kDelete } kind;
    void* task;
    bool operator==(const GcEvent&) const = default;
};
// kMutexTake is the transport's state mutex taken by a worker; the other kinds cover every task.
std::vector<GcEvent> GcTrace();
std::vector<GcEvent> GcTraceOf(void* task);
struct GcCounts {
    unsigned created = 0, deleted = 0, sem_inits = 0, sem_frees = 0, sem_deinit_calls = 0;
    unsigned freed_by_delete = 0;
};
GcCounts Gc();
bool SemRegistered(void* task);
// Run once on a worker inside esp_websocket_client_stop(), and on any task inside
// LWIP_NETCONN_THREAD_SEM_FREE() before it frees.
extern std::function<void()> during_worker_stop;
extern std::function<void()> before_sem_free;
}
