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
// connect and session.ready are dispatched from the transport's own event waits, and cleanup
// runs inline because worker creation fails.
struct SocketOptions {
    size_t ready_chunk = 0;       // 0 delivers each frame in one SDK callback.
    bool ready_fragmented = false; // TEXT + PING + CONT instead of one FIN text frame.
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
}
