#pragma once

#include <cstddef>
#include <cstdint>

namespace rodakos {

// Capture-task state. A request can change playback gain only.
class VoiceDualMicSidechannel {
public:
    struct Stats {
        uint32_t hops = 0;
        uint32_t candidates = 0;
        uint32_t evidence_hops = 0;
        uint32_t longest_run = 0;
        uint32_t reference_windows = 0;
        uint32_t blocks = 0;
        uint32_t wall_ge_350us = 0;
        uint32_t max_wall_us = 0;
        uint64_t total_wall_us = 0;
    };

    VoiceDualMicSidechannel() = default;
    ~VoiceDualMicSidechannel();
    VoiceDualMicSidechannel(const VoiceDualMicSidechannel&) = delete;
    VoiceDualMicSidechannel& operator=(const VoiceDualMicSidechannel&) = delete;

    bool Start(bool four_slot);
    void Stop();
    void ResetPlayback();
    bool Process(const int16_t* tdm, size_t frames, int volume,
                 bool playback_active, bool gain_transition);
    bool enabled() const { return state_ != nullptr; }
    Stats stats() const;

private:
    struct State;
    State* state_ = nullptr;
};

}  // namespace rodakos
