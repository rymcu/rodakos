#pragma once

#include "phone_os/voice_features.h"

#include <cstddef>
#include <cstdint>

namespace rodakos {

// Capture-task state. A request can change playback gain only.
class VoiceDualMicSidechannel {
public:
    static constexpr int kMinActiveVolume = 60;
    static constexpr int kUnconditionedMaxVolume = 85;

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
        uint32_t cpu_blocks = 0;
        uint32_t cpu_ge_350us = 0;
        uint32_t max_cpu_us = 0;
        uint32_t fading_windows = 0;
        uint32_t rising_windows = 0;
        uint64_t total_cpu_us = 0;
        uint32_t max_i_stall_us = 0;
        uint32_t max_d_stall_us = 0;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        struct Candidate {
            uint32_t hop;
            float score;
            uint8_t lateral, low, peaks, broadband;
            uint8_t first_pct, previous_pct, last_pct;
        } first_candidate{};
#endif
    };

#if RODAKOS_VOICE_HAS_DIAGNOSTICS
    struct BenchmarkResult {
        uint32_t state_bytes = 0;
        bool in_dram = false;
        bool hot_in_dram = false;
        uint32_t warm_blocks = 0;
        uint32_t warm_cpu_blocks = 0;
        uint32_t warm_mean_cpu_us = 0;
        uint32_t warm_max_cpu_us = 0;
        uint32_t warm_cpu_ge_350us = 0;
        uint32_t warm_evidence_hops = 0;
        uint32_t warm_candidates = 0;
        uint32_t cold_blocks = 0;
        uint32_t cold_cpu_blocks = 0;
        uint32_t cold_mean_cpu_us = 0;
        uint32_t cold_max_cpu_us = 0;
        uint32_t cold_cpu_ge_350us = 0;
        uint32_t cold_evidence_hops = 0;
        uint32_t cold_candidates = 0;
    };

    static bool RunSilentBenchmark(BenchmarkResult& out);
#endif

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
