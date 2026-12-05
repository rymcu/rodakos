#include "phone_os/realtime_voice_frame_assembler.h"

#include <algorithm>
#include <new>
#include <utility>

namespace rodakos {

RealtimeVoiceFrameAssembler::RealtimeVoiceFrameAssembler(size_t max_text_bytes,
                                                         size_t max_binary_bytes)
    : max_text_bytes_(max_text_bytes), max_binary_bytes_(max_binary_bytes) {}

RealtimeVoiceFrameStatus RealtimeVoiceFrameAssembler::Push(const RealtimeVoiceFrameChunk& chunk,
                                                           RealtimeVoiceMessageType& type,
                                                           std::vector<uint8_t>& message) {
    // The SDK reports these as int. Validate ranges by subtraction so that no signed sum can
    // overflow, whatever the peer or SDK reports.
    if (chunk.data == nullptr || chunk.data_len <= 0 || chunk.payload_len <= 0 ||
        chunk.payload_offset < 0 || chunk.payload_offset > chunk.payload_len ||
        chunk.data_len > chunk.payload_len - chunk.payload_offset) {
        return RealtimeVoiceFrameStatus::kIgnored;
    }
    // RFC 6455 allows control frames between the fragments of a message.
    if (chunk.op_code >= kFirstControlOpcode) {
        return RealtimeVoiceFrameStatus::kIgnored;
    }

    const size_t length = static_cast<size_t>(chunk.data_len);
    const size_t offset = static_cast<size_t>(chunk.payload_offset);
    const size_t payload = static_cast<size_t>(chunk.payload_len);
    if (offset == 0) {
        if (chunk.op_code == kOpText || chunk.op_code == kOpBinary) {
            buffer_.clear();
            type_ = chunk.op_code == kOpText ? RealtimeVoiceMessageType::kText
                                             : RealtimeVoiceMessageType::kBinary;
        } else if (chunk.op_code != kOpContinuation || !message_active() ||
                   frame_offset_ != 0) {
            // A continuation that restarts while the previous frame is still short would
            // splice a truncated fragment into the message.
            return Drop();
        }
        frame_offset_ = 0;
        frame_payload_ = payload;
        // buffer_ never exceeds the limit, so the subtraction cannot wrap. Later chunks must
        // repeat this payload size and stay contiguous, so this check bounds the whole frame.
        if (payload > LimitFor(type_) - buffer_.size()) {
            return Drop();
        }
        // The final frame announces the message's total size on its first chunk. One exact
        // allocation avoids regrowth copies and the transient peak of geometric growth. The
        // size is only announced, not received, so a failed reservation falls back to growth.
        if (chunk.fin) {
            TryReserve(buffer_.size() + payload);
        }
    }

    if (!message_active() || offset != frame_offset_ || payload != frame_payload_) {
        return Drop();
    }

    // A final frame ends the message at its announced end; otherwise only the limit bounds it.
    const size_t capacity_bound =
        chunk.fin ? buffer_.size() - offset + payload : LimitFor(type_);
    if (!Append(chunk.data, length, capacity_bound)) {
        return Drop();
    }
    frame_offset_ += length;
    if (length < payload - offset) {
        return RealtimeVoiceFrameStatus::kPending;
    }
    frame_offset_ = 0;
    frame_payload_ = 0;
    if (!chunk.fin) {
        return RealtimeVoiceFrameStatus::kPending;
    }

    type = type_;
    message = std::move(buffer_);
    buffer_.clear();
    type_ = RealtimeVoiceMessageType::kNone;
    return RealtimeVoiceFrameStatus::kComplete;
}

void RealtimeVoiceFrameAssembler::Reset() {
    std::vector<uint8_t>().swap(buffer_);
    type_ = RealtimeVoiceMessageType::kNone;
    frame_offset_ = 0;
    frame_payload_ = 0;
}

bool RealtimeVoiceFrameAssembler::TryReserve(size_t capacity) {
    // Push() runs inside the SDK's C event callback, which an exception must never cross.
    try {
        buffer_.reserve(capacity);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

bool RealtimeVoiceFrameAssembler::Append(const uint8_t* data, size_t length,
                                         size_t capacity_bound) {
    const size_t needed = buffer_.size() + length;
    if (needed > buffer_.capacity()) {
        // Geometric growth, clamped so that the buffer never exceeds what this message can
        // still hold. When that block is unavailable, the exact size may still fit.
        const size_t target =
            std::min(std::max(needed, buffer_.capacity() * 2), capacity_bound);
        if (!TryReserve(target) && (target == needed || !TryReserve(needed))) {
            return false;
        }
    }
    // The capacity now covers the chunk, so insert() cannot reallocate or throw.
    buffer_.insert(buffer_.end(), data, data + length);
    return true;
}

size_t RealtimeVoiceFrameAssembler::LimitFor(RealtimeVoiceMessageType type) const {
    return type == RealtimeVoiceMessageType::kBinary ? max_binary_bytes_ : max_text_bytes_;
}

RealtimeVoiceFrameStatus RealtimeVoiceFrameAssembler::Drop() {
    Reset();
    return RealtimeVoiceFrameStatus::kDropped;
}

}  // namespace rodakos
