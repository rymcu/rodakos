#pragma once

namespace rodakos::dual_mic {

struct SpatialWindow {
    enum class Result { kNone, kFading, kRising, kCandidate };
    static constexpr unsigned kHops = 5;
    static constexpr unsigned kCoverageLimit = 12;

    unsigned lateral;
    unsigned low;
    unsigned peaks;
    unsigned broadband;
    float score;
    float peak;
    float first;
    float previous;
    float last;

    __attribute__((always_inline)) constexpr Result Evaluate() const {
        if (peaks < 3 || last < (broadband >= 2 ? .625f : .2f) * peak) return Result::kNone;
        if (lateral >= 1 && low >= 2 && score > 56.f) {
            // One hop can supply all three directional bins. Distinguish
            // a fading tone or late impulse from a rising speech onset.
            if (lateral <= 3 && last < .75f * peak) {
                constexpr float kMaxScore = 2.f * kHops * kCoverageLimit;
                const bool fading_tone = peaks < kHops && score < .75f * kMaxScore && last < first;
                const bool late_impulse = broadband >= 2 && previous == peak && first < .25f * peak;
                if (fading_tone || late_impulse) return Result::kFading;
            }
            return Result::kCandidate;
        }
        constexpr float kFullSpatialScore = 18.f;
        if (lateral < 15 || low < 10 || score <= kFullSpatialScore) return Result::kNone;
        // Both spatial counts can saturate on fading speaker harmonics.
        // Low but steady in-phase power also occurs for lateral speech.
        if (score < 2.f * kFullSpatialScore && last < .625f * peak && last < previous) {
            return Result::kFading;
        }
        // A playback-only onset reached 18.29 with both counts saturated.
        // Reserve the lowest threshold for windows with early support.
        if (score <= 24.f && first < .75f * peak) return Result::kRising;
        return Result::kCandidate;
    }
};

}  // namespace rodakos::dual_mic
