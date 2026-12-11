#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rodakos {

// One esp_websocket_client WEBSOCKET_EVENT_DATA callback: data_len bytes that start at
// payload_offset inside one WebSocket frame whose payload is payload_len bytes. The SDK splits
// a frame larger than its receive buffer into several callbacks with the same op_code and fin.
struct RealtimeVoiceFrameChunk {
    uint8_t op_code = 0;
    bool fin = false;
    const uint8_t* data = nullptr;
    int data_len = 0;
    int payload_len = 0;
    int payload_offset = 0;
};

enum class RealtimeVoiceMessageType : uint8_t {
    kNone,
    kText,
    kBinary,
};

enum class RealtimeVoiceFrameStatus : uint8_t {
    // Malformed callback or control frame. The partial message, if any, is kept.
    kIgnored,
    kPending,
    // The whole message moved to the caller.
    kComplete,
    // Out-of-order data, a size limit or no memory. The partial message is discarded.
    kDropped,
};

// Rebuilds inbound text/binary messages from SDK chunks and RFC 6455 continuation frames.
// Not thread-safe: the owner serializes Push() and Reset().
class RealtimeVoiceFrameAssembler {
public:
    static constexpr uint8_t kOpContinuation = 0x0;
    static constexpr uint8_t kOpText = 0x1;
    static constexpr uint8_t kOpBinary = 0x2;
    static constexpr uint8_t kFirstControlOpcode = 0x8;

    RealtimeVoiceFrameAssembler(size_t max_text_bytes, size_t max_binary_bytes);

    // On kComplete, |type| and |message| receive the message; the buffer is moved, not copied.
    // Otherwise neither output is touched.
    RealtimeVoiceFrameStatus Push(const RealtimeVoiceFrameChunk& chunk,
                                  RealtimeVoiceMessageType& type,
                                  std::vector<uint8_t>& message);
    // Discards any partial message and releases its storage.
    void Reset();

    bool message_active() const { return type_ != RealtimeVoiceMessageType::kNone; }
    size_t buffered_bytes() const { return buffer_.size(); }
    size_t buffer_capacity() const { return buffer_.capacity(); }

private:
    // Allocation failures return false instead of throwing out of the SDK callback.
    bool TryReserve(size_t capacity);
    bool Append(const uint8_t* data, size_t length, size_t capacity_bound);
    size_t LimitFor(RealtimeVoiceMessageType type) const;
    RealtimeVoiceFrameStatus Drop();

    size_t max_text_bytes_;
    size_t max_binary_bytes_;
    std::vector<uint8_t> buffer_;
    RealtimeVoiceMessageType type_ = RealtimeVoiceMessageType::kNone;
    size_t frame_offset_ = 0;
    size_t frame_payload_ = 0;
};

}  // namespace rodakos
