#pragma once

#include <cstddef>
#include <cstdint>

namespace rodakos {

// Detects a voiced onset during very loud playback on the BigSmart TDM input.
// Only the capture task touches the filter history.
class WakeEchoOnset {
public:
    WakeEchoOnset();
    bool Observe(const int16_t* tdm, size_t frames, int gain_reduction_db);
    void Reset();
    bool RecoverSpeech(const int16_t* mr, uint64_t reference_energy, size_t count, int16_t* filtered);

private:
    struct Pair { int32_t x, y; };
    struct Complex { float re, im; };
    static constexpr size_t kWindow = 128;
    static constexpr size_t kBins = 21;
    static constexpr size_t kHops = 24;

    bool Analyze();
    float ResidualPower(size_t bin) const;

    float window_[kWindow];
    Complex roots_[kBins];
    Complex block_[kWindow];
    struct History {
        Pair delay[4][4], sum[4];
        Pair signal[kWindow];
        float band_power[4][kBins];
        uint64_t reference[4], rolling[kHops];
        uint64_t window_energy, playback_energy;
        size_t samples, hops;
        int16_t delayed[525];
        size_t position, recovery_samples;
        int blend;
        bool quiet;
    } h_;
};

// The player writes 20 ms blocks. Only the diagnostic speaker can apply
// this ceiling, and the service always respects a lower user setting.
class WakeEchoEnvelope {
public:
    bool Trigger() {
        if (cooldown_) return false;
        held_ = 69;
        cooldown_ = 110;
        release_ = 0;
        return true;
    }

    int NextCeiling() {
        if (cooldown_) --cooldown_;
        if (held_) {
            --held_;
        } else if (release_ < kReleaseBlocks) {
            ++release_;
        }
        return kCeiling + (100 - kCeiling) * release_ / kReleaseBlocks;
    }

private:
    static constexpr int kCeiling = 1;  // -40 dB on the BigSmart curve, above mute.
    static constexpr int kReleaseBlocks = 8;
    int cooldown_ = 0;
    int held_ = 0;
    int release_ = kReleaseBlocks;
};

// Decouples diagnostic volume-ceiling writes from PCM streaming so transient
// shared-bus I2C failures never abort speaker PCM (`output_lost`). Intermediate
// release step failures merge into the next 20 ms target ceiling; repeated
// attack or final-restore failures stop retrying after kMaxControlAttempts.
class WakeEchoDuckController {
public:
    static constexpr int kMaxControlAttempts = 4;

    struct StepOutcome {
        bool triggered = false;
        bool ceiling_applied = false;
        bool released = false;
        bool control_failed = false;
        bool attack_unapplied = false;
        bool restore_exhausted = false;
        int target_ceiling = 100;
        int applied_ceiling = 100;
    };

    template <typename Limiter>
    StepOutcome Step(bool onset_detected, Limiter&& apply_limit) {
        StepOutcome out;
        if (onset_detected && envelope_.Trigger()) {
            out.triggered = true;
            attack_pending_ = true;
            window_attack_unapplied_ = false;
            failed_target_ = -1;
            failed_attempts_ = 0;
        }
        const int target = envelope_.NextCeiling();
        out.target_ceiling = target;
        if (target != failed_target_) {
            failed_target_ = -1;
            failed_attempts_ = 0;
        }
        if (target != applied_ceiling_ && failed_attempts_ < kMaxControlAttempts) {
            if (apply_limit(target)) {
                const bool was_ducked = applied_ceiling_ < 100;
                applied_ceiling_ = target;
                failed_target_ = -1;
                failed_attempts_ = 0;
                attack_pending_ = false;
                out.ceiling_applied = true;
                out.released = was_ducked && target == 100;
            } else {
                out.control_failed = true;
                ++control_failures_;
                failed_target_ = target;
                ++failed_attempts_;
                if (attack_pending_ && applied_ceiling_ == 100 && !window_attack_unapplied_) {
                    window_attack_unapplied_ = true;
                    ++unapplied_attack_windows_;
                    out.attack_unapplied = true;
                }
                if (target == 100 && applied_ceiling_ < 100 &&
                    failed_attempts_ == kMaxControlAttempts) {
                    ++restore_failures_;
                    out.restore_exhausted = true;
                }
            }
        }
        if (target == 100 && applied_ceiling_ == 100) {
            attack_pending_ = false;
        }
        out.applied_ceiling = applied_ceiling_;
        return out;
    }

    template <typename Limiter>
    bool Finalize(Limiter&& apply_limit) {
        if (applied_ceiling_ >= 100) {
            return true;
        }
        if (apply_limit(100)) {
            applied_ceiling_ = 100;
            return true;
        }
        ++control_failures_;
        ++restore_failures_;
        return false;
    }

    int applied_ceiling() const { return applied_ceiling_; }
    bool window_attack_unapplied() const { return window_attack_unapplied_; }
    uint32_t control_failures() const { return control_failures_; }
    uint32_t unapplied_attack_windows() const { return unapplied_attack_windows_; }
    uint32_t restore_failures() const { return restore_failures_; }

private:
    WakeEchoEnvelope envelope_;
    int applied_ceiling_ = 100;
    int failed_target_ = -1;
    int failed_attempts_ = 0;
    bool attack_pending_ = false;
    bool window_attack_unapplied_ = false;
    uint32_t control_failures_ = 0;
    uint32_t unapplied_attack_windows_ = 0;
    uint32_t restore_failures_ = 0;
};

}  // namespace rodakos
