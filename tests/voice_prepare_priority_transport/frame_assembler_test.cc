#include "test_framework.h"
#include "phone_os/realtime_voice_frame_assembler.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <vector>

using rodakos::RealtimeVoiceFrameAssembler;
using rodakos::RealtimeVoiceFrameChunk;
using rodakos::RealtimeVoiceFrameStatus;
using rodakos::RealtimeVoiceMessageType;

namespace {
using Status = RealtimeVoiceFrameStatus;
using Type = RealtimeVoiceMessageType;
constexpr uint8_t kCont = RealtimeVoiceFrameAssembler::kOpContinuation;
constexpr uint8_t kText = RealtimeVoiceFrameAssembler::kOpText;
constexpr uint8_t kBinary = RealtimeVoiceFrameAssembler::kOpBinary;
constexpr uint8_t kPing = 0x9;
constexpr uint8_t kClose = 0x8;
constexpr size_t k64KiB = 64 * 1024;

std::vector<uint8_t> Bytes(size_t size, uint8_t seed = 1) {
    std::vector<uint8_t> value(size);
    for (size_t i = 0; i < size; ++i) value[i] = static_cast<uint8_t>(seed + i * 7);
    return value;
}

struct Harness {
    RealtimeVoiceFrameAssembler assembler;
    Type type = Type::kNone;
    std::vector<uint8_t> message;
    explicit Harness(size_t text = k64KiB, size_t binary = k64KiB) : assembler(text, binary) {}

    Status Raw(uint8_t op, bool fin, const uint8_t* data, int len, int payload, int offset) {
        return assembler.Push(RealtimeVoiceFrameChunk{op, fin, data, len, payload, offset}, type, message);
    }
    // One WebSocket frame as SDK callbacks of at most |chunk| bytes; returns the last status.
    Status Frame(uint8_t op, bool fin, const std::vector<uint8_t>& frame, size_t chunk = 0) {
        const size_t step = chunk == 0 ? frame.size() : chunk;
        Status status = Status::kIgnored;
        for (size_t offset = 0; offset < frame.size(); offset += step) {
            const size_t len = frame.size() - offset < step ? frame.size() - offset : step;
            status = Raw(op, fin, frame.data() + offset, static_cast<int>(len),
                         static_cast<int>(frame.size()), static_cast<int>(offset));
            if (offset + len < frame.size()) RODAK_CHECK_EQ(status, Status::kPending);
        }
        return status;
    }
    void ExpectIdle() const {
        RODAK_CHECK_FALSE(assembler.message_active());
        RODAK_CHECK_EQ(assembler.buffered_bytes(), 0U);
    }
};

std::vector<uint8_t> Join(std::initializer_list<const std::vector<uint8_t>*> parts) {
    std::vector<uint8_t> value;
    for (const auto* part : parts) value.insert(value.end(), part->begin(), part->end());
    return value;
}
}  // namespace

RODAK_TEST("Assembler delivers a single FIN text frame by moving its one exact buffer") {
    Harness h;
    const auto frame = Bytes(4096);
    RODAK_CHECK_EQ(h.Frame(kText, true, frame), Status::kComplete);
    RODAK_CHECK_EQ(h.type, Type::kText);
    RODAK_CHECK(h.message == frame);
    h.ExpectIdle();
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
}

RODAK_TEST("Assembler joins SDK chunks of one frame into one allocation and moves it out") {
    Harness h;
    const auto frame = Bytes(10000, 3);
    // The first chunk announces the final frame's size; the buffer never regrows.
    RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data(), 4096, 10000, 0), Status::kPending);
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 10000U);
    RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 4096, 4096, 10000, 4096), Status::kPending);
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 10000U);
    RODAK_CHECK_EQ(h.type, Type::kNone);
    RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 8192, 1808, 10000, 8192), Status::kComplete);
    RODAK_CHECK_EQ(h.type, Type::kBinary);
    RODAK_CHECK(h.message == frame);
    RODAK_CHECK_EQ(h.message.capacity(), 10000U);
    h.ExpectIdle();
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
}

RODAK_TEST("Assembler joins a text message across several chunked continuation frames") {
    Harness h;
    const auto a = Bytes(5000, 1), b = Bytes(3000, 2), c = Bytes(4097, 3);
    RODAK_CHECK_EQ(h.Frame(kText, false, a, 4096), Status::kPending);
    RODAK_CHECK(h.assembler.message_active());
    RODAK_CHECK_EQ(h.Frame(kCont, false, b, 1024), Status::kPending);
    RODAK_CHECK_EQ(h.assembler.buffered_bytes(), 8000U);
    RODAK_CHECK_EQ(h.Frame(kCont, true, c, 4096), Status::kComplete);
    RODAK_CHECK_EQ(h.type, Type::kText);
    RODAK_CHECK(h.message == Join({&a, &b, &c}));
    h.ExpectIdle();
}

RODAK_TEST("Assembler ignores control frames interleaved between fragments and inside a chunked frame") {
    Harness h;
    const auto a = Bytes(6000, 4), b = Bytes(700, 5), ping = Bytes(4, 9);
    RODAK_CHECK_EQ(h.Raw(kText, false, a.data(), 4096, 6000, 0), Status::kPending);
    // The SDK reads a whole frame before the next one, but a control frame must never be
    // treated as data even if an out-of-spec peer interleaves one.
    RODAK_CHECK_EQ(h.Frame(kPing, true, ping), Status::kIgnored);
    RODAK_CHECK_EQ(h.Raw(kText, false, a.data() + 4096, 1904, 6000, 4096), Status::kPending);
    RODAK_CHECK_EQ(h.Frame(kPing, true, ping), Status::kIgnored);
    RODAK_CHECK_EQ(h.Frame(0xA, true, ping), Status::kIgnored);
    RODAK_CHECK_EQ(h.Frame(kClose, true, ping), Status::kIgnored);
    RODAK_CHECK_EQ(h.Frame(0xF, true, ping), Status::kIgnored);
    RODAK_CHECK_EQ(h.assembler.buffered_bytes(), 6000U);
    RODAK_CHECK_EQ(h.Frame(kCont, true, b), Status::kComplete);
    RODAK_CHECK(h.message == Join({&a, &b}));
    h.ExpectIdle();
}

RODAK_TEST("Assembler drops the message on a skipped, repeated or rewound chunk offset") {
    const auto frame = Bytes(9000, 6);
    {
        Harness h;  // Gap: the chunk at 4096 never arrives.
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data(), 4096, 9000, 0), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 8192, 808, 9000, 8192), Status::kDropped);
        h.ExpectIdle();
        RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 4096, 4096, 9000, 4096), Status::kDropped);
    }
    {
        Harness h;  // Repeat of the same chunk.
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data(), 4096, 9000, 0), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 4096, 4096, 9000, 4096), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 4096, 4096, 9000, 4096), Status::kDropped);
        h.ExpectIdle();
    }
    {
        Harness h;  // Rewind to an earlier non-zero offset.
        RODAK_CHECK_EQ(h.Raw(kText, false, frame.data(), 4096, 9000, 0), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kText, false, frame.data() + 4096, 4096, 9000, 4096), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kText, false, frame.data() + 100, 4096, 9000, 100), Status::kDropped);
        h.ExpectIdle();
    }
    {
        Harness h;  // A later chunk that reports a larger frame than its first chunk.
        const auto big = Bytes(k64KiB + 10, 15);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, big.data(), 4096, 9000, 0), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, big.data() + 4096, 4096,
                             static_cast<int>(k64KiB + 10), 4096), Status::kDropped);
        h.ExpectIdle();
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data(), 4096, 9000, 0), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kBinary, true, frame.data() + 4096, 100, 4196, 4096), Status::kDropped);
        h.ExpectIdle();
    }
    {
        Harness h;  // A continuation that restarts before the previous frame finished.
        RODAK_CHECK_EQ(h.Raw(kText, false, frame.data(), 4096, 9000, 0), Status::kPending);
        RODAK_CHECK_EQ(h.Raw(kCont, true, frame.data(), 10, 10, 0), Status::kDropped);
        h.ExpectIdle();
    }
}

RODAK_TEST("Assembler drops orphan continuations and restarts on a new data opcode") {
    Harness h;
    const auto a = Bytes(10, 7), b = Bytes(12, 8), c = Bytes(5, 9);
    RODAK_CHECK_EQ(h.Frame(kCont, true, a), Status::kDropped);
    h.ExpectIdle();
    RODAK_CHECK_EQ(h.Frame(kText, false, a), Status::kPending);
    RODAK_CHECK_EQ(h.Frame(kBinary, false, b), Status::kPending);
    RODAK_CHECK_EQ(h.assembler.buffered_bytes(), b.size());
    RODAK_CHECK_EQ(h.Frame(kCont, true, c), Status::kComplete);
    RODAK_CHECK_EQ(h.type, Type::kBinary);
    RODAK_CHECK(h.message == Join({&b, &c}));
    RODAK_CHECK_EQ(h.Frame(kCont, false, c), Status::kDropped);
    // A reserved data opcode at offset zero is not a continuation of the active message.
    RODAK_CHECK_EQ(h.Frame(kText, false, a), Status::kPending);
    RODAK_CHECK_EQ(h.Frame(0x3, true, c), Status::kDropped);
    h.ExpectIdle();
}

RODAK_TEST("Assembler rejects malformed and extreme int callbacks without overflow or state loss") {
    Harness h;
    const auto a = Bytes(100, 10), tail = Bytes(20, 11);
    uint8_t byte = 0;
    RODAK_CHECK_EQ(h.Frame(kText, false, a), Status::kPending);
    const struct { const uint8_t* data; int len, payload, offset; } bad[] = {
        {nullptr, 1, 1, 0},
        {&byte, 0, 1, 0},
        {&byte, -1, 1, 0},
        {&byte, INT_MIN, 1, 0},
        {&byte, 1, 0, 0},
        {&byte, 1, -1, 0},
        {&byte, 1, INT_MIN, 0},
        {&byte, 1, 1, -1},
        {&byte, 1, 1, INT_MIN},
        {&byte, 1, 1, 2},
        {&byte, 2, 1, 0},
        {&byte, INT_MAX, 1, 0},
        // Each of these overflowed the former signed payload_offset + data_len check.
        {&byte, 2, INT_MAX, INT_MAX - 1},
        {&byte, INT_MAX, INT_MAX, 1},
        {&byte, INT_MAX, INT_MAX, INT_MAX},
        {&byte, 1, INT_MAX, INT_MAX},
    };
    for (const auto& value : bad) {
        for (uint8_t op : {kCont, kText, kBinary, kPing}) {
            for (bool fin : {false, true}) {
                RODAK_CHECK_EQ(h.Raw(op, fin, value.data, value.len, value.payload, value.offset),
                               Status::kIgnored);
            }
        }
    }
    RODAK_CHECK_EQ(h.assembler.buffered_bytes(), a.size());
    RODAK_CHECK_EQ(h.Frame(kCont, true, tail), Status::kComplete);
    RODAK_CHECK(h.message == Join({&a, &tail}));
}

RODAK_TEST("Assembler rejects an INT_MAX frame size before allocating anything") {
    Harness h;
    uint8_t byte = 0;
    RODAK_CHECK_EQ(h.Raw(kBinary, true, &byte, 1, INT_MAX, 0), Status::kDropped);
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
    RODAK_CHECK_EQ(h.Raw(kText, false, &byte, 1, INT_MAX, 0), Status::kDropped);
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
    h.ExpectIdle();
}

RODAK_TEST("Assembler accepts exactly 64 KiB text and audio and drops one byte more") {
    for (uint8_t op : {kText, kBinary}) {
        const Type type = op == kText ? Type::kText : Type::kBinary;
        Harness h;
        const auto full = Bytes(k64KiB, op);
        RODAK_CHECK_EQ(h.Frame(op, true, full, 4096), Status::kComplete);
        RODAK_CHECK_EQ(h.type, type);
        RODAK_CHECK(h.message == full);

        const auto over = Bytes(k64KiB + 1, op);
        RODAK_CHECK_EQ(h.Raw(op, true, over.data(), 4096, static_cast<int>(over.size()), 0),
                       Status::kDropped);
        RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
        h.ExpectIdle();

        // Across continuations the running total decides.
        const auto half = Bytes(k64KiB / 2, 1), one = Bytes(1, 2);
        RODAK_CHECK_EQ(h.Frame(op, false, half, 4096), Status::kPending);
        RODAK_CHECK_EQ(h.Frame(kCont, false, half, 4096), Status::kPending);
        RODAK_CHECK_EQ(h.assembler.buffered_bytes(), k64KiB);
        RODAK_CHECK_EQ(h.Frame(kCont, true, one), Status::kDropped);
        h.ExpectIdle();
        RODAK_CHECK_EQ(h.Frame(op, false, half, 4096), Status::kPending);
        RODAK_CHECK_EQ(h.Frame(kCont, true, half, 4096), Status::kComplete);
        RODAK_CHECK_EQ(h.message.size(), k64KiB);
    }
}

RODAK_TEST("Assembler keeps text and audio limits independent at their boundaries") {
    Harness h(10, 20);
    RODAK_CHECK_EQ(h.Frame(kText, true, Bytes(10)), Status::kComplete);
    RODAK_CHECK_EQ(h.Frame(kText, true, Bytes(11)), Status::kDropped);
    RODAK_CHECK_EQ(h.Frame(kBinary, true, Bytes(20)), Status::kComplete);
    RODAK_CHECK_EQ(h.type, Type::kBinary);
    RODAK_CHECK_EQ(h.Frame(kBinary, true, Bytes(21)), Status::kDropped);
    // A continuation inherits the limit of the message's first frame, not of its own opcode.
    RODAK_CHECK_EQ(h.Frame(kText, false, Bytes(6)), Status::kPending);
    RODAK_CHECK_EQ(h.Frame(kCont, true, Bytes(5)), Status::kDropped);
    RODAK_CHECK_EQ(h.Frame(kBinary, false, Bytes(15)), Status::kPending);
    RODAK_CHECK_EQ(h.Frame(kCont, true, Bytes(5)), Status::kComplete);
    RODAK_CHECK_EQ(h.message.size(), 20U);
}

RODAK_TEST("Assembler reset discards a partial message so the next message cannot splice into it") {
    Harness h;
    const auto stale = Bytes(5000, 12), fresh = Bytes(30, 13), tail = Bytes(40, 14);
    RODAK_CHECK_EQ(h.Frame(kText, false, stale, 4096), Status::kPending);
    h.assembler.Reset();
    h.ExpectIdle();
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
    RODAK_CHECK_EQ(h.Frame(kCont, true, tail), Status::kDropped);
    RODAK_CHECK_EQ(h.Frame(kText, false, stale), Status::kPending);
    h.assembler.Reset();
    RODAK_CHECK_EQ(h.Frame(kText, true, fresh), Status::kComplete);
    RODAK_CHECK(h.message == fresh);
    RODAK_CHECK_EQ(h.Frame(kCont, true, tail), Status::kDropped);
}

// The allocation injector lives in transport_test.cc, linked into the same executable.
namespace large_blocks {
extern std::atomic<bool> reject_large;
extern std::atomic<unsigned> rejected;
}

RODAK_TEST("Assembler drops and clears the message at once when an append cannot allocate") {
    Harness h;
    const auto frame = Bytes(60000, 15), head = Bytes(30000, 16), tail = Bytes(30000, 17);
    large_blocks::rejected.store(0);
    large_blocks::reject_large.store(true);
    // The announced 60000 B cannot be reserved; the chunk is still taken without throwing.
    Status status = h.Raw(kText, true, frame.data(), 4096, 60000, 0);
    RODAK_CHECK_EQ(status, Status::kPending);
    RODAK_CHECK_EQ(large_blocks::rejected.load(), 1U);
    RODAK_CHECK_EQ(h.assembler.buffered_bytes(), 4096U);
    size_t offset = 4096;
    for (; status == Status::kPending && offset < frame.size(); offset += 4096) {
        status = h.Raw(kText, true, frame.data() + offset, 4096, 60000, static_cast<int>(offset));
    }
    // Growth past 32 KiB fails mid-frame: dropped there, not left for a later chunk to clear.
    RODAK_CHECK_EQ(status, Status::kDropped);
    RODAK_CHECK(offset < frame.size());
    h.ExpectIdle();
    RODAK_CHECK_EQ(h.assembler.buffer_capacity(), 0U);
    RODAK_CHECK_EQ(h.type, Type::kNone);
    // A continuation that outgrows memory drops the whole message, head included.
    RODAK_CHECK_EQ(h.Frame(kText, false, head, 4096), Status::kPending);
    status = Status::kPending;
    for (offset = 0; status == Status::kPending && offset < tail.size(); offset += 4096) {
        const int len = static_cast<int>(std::min<size_t>(4096, tail.size() - offset));
        status = h.Raw(kCont, true, tail.data() + offset, len, 30000, static_cast<int>(offset));
    }
    RODAK_CHECK_EQ(status, Status::kDropped);
    h.ExpectIdle();
    RODAK_CHECK_EQ(h.Raw(kCont, true, tail.data() + offset, 4096, 30000, static_cast<int>(offset)),
                   Status::kDropped);
    // Small messages still assemble, and the full frame does once memory returns.
    RODAK_CHECK_EQ(h.Frame(kText, true, Bytes(100, 18)), Status::kComplete);
    RODAK_CHECK(h.message == Bytes(100, 18));
    large_blocks::reject_large.store(false);
    RODAK_CHECK_EQ(h.Frame(kBinary, true, frame, 4096), Status::kComplete);
    RODAK_CHECK(h.message == frame);
    RODAK_CHECK_EQ(h.message.capacity(), 60000U);
    h.ExpectIdle();
}
