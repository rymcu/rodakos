#pragma once

#include <algorithm>
#include <cstdint>

namespace rodakos {

enum class VoiceReplayMode : uint8_t { kNone, kJitter, kBurst };
enum class VoiceReplayStatus : uint8_t {
    kIdle, kRunning, kComplete, kCancelled, kNoMemory, kEncodeError, kDecodeError,
    kOutputError, kFocusBusy, kTaskError, kBusy
};

struct VoiceReplaySchedule {
    static constexpr uint32_t kFrameMs = 20;
    static constexpr uint32_t kPerSecond = 1000 / kFrameMs;
    static constexpr uint32_t kFrames = 6 * kPerSecond;
    static constexpr uint32_t kHoldStart = 10;

    // Four or 24 late packets arrive together with the on-time packet.
    static constexpr uint32_t ArrivalMs(VoiceReplayMode mode, uint32_t index) {
        const uint32_t offset = index % kPerSecond;
        const uint32_t release = kHoldStart + (mode == VoiceReplayMode::kBurst ? 24 : 4);
        if (offset >= kHoldStart && offset < release) index += release - offset;
        return index * kFrameMs;
    }
};

struct VoiceReplayStats {
    VoiceReplayMode mode = VoiceReplayMode::kNone;
    VoiceReplayStatus status = VoiceReplayStatus::kIdle;
    uint32_t submitted = 0;
    uint32_t rx_drops = 0;
    uint32_t playback_drops = 0;
    uint32_t written = 0;
    uint32_t underruns = 0;
    uint32_t reprimes = 0;
    uint32_t rx_queue_age_max_us = 0;
    uint32_t decode_max_us = 0;
    uint32_t speaker_write_max_us = 0;

    static void Peak(uint32_t& peak, int64_t elapsed_us) {
        if (elapsed_us > peak) {
            peak = static_cast<uint32_t>(std::min<int64_t>(elapsed_us, UINT32_MAX));
        }
    }

    // An expired DMA estimate counts only on refill of a previously playing, empty
    // queue. A blocked codec write, initial fill and final drain are not starvation.
    void OnRefill(int64_t now_us, int64_t deadline_us, bool idle) {
        if (idle && deadline_us && now_us > deadline_us && underruns == reprimes) ++underruns;
    }

    void OnWritten() {
        ++written;
        if (reprimes < underruns) ++reprimes;
    }
};

using VoiceReplayResultHandler = void (*)(const VoiceReplayStats&);

}  // namespace rodakos
