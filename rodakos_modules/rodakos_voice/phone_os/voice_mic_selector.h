#pragma once

#include <cstddef>
#include <cstdint>

namespace rodakos {

// The selector uses logical channel numbers 1 and 2 for slots 0 and 2.
// BigSmart wires these slots to MIC2 and MIC1, with MIC3 loopback in slot 1.
class VoiceMicSelector {
public:
    static constexpr size_t kChannels = 4;
    static constexpr int kReferenceHeadroomLevel = 24576;

    void Reset();
    void ResetSession();
    void Update(const int16_t* tdm, size_t frames, int headroom_level = kReferenceHeadroomLevel);
    int selected_mic() const { return selected_mic_; }
    size_t selected_slot() const { return selected_mic_ == 1 ? 0 : 2; }
    bool playback_hold() const { return hold_samples_ > 0; }
    bool needs_adc_headroom() const { return needs_adc_headroom_; }
    int wake_gain_reduction_db() const { return wake_gain_reduction_db_; }

private:
    int selected_mic_ = 2;
    int switch_frames_ = 0;
    int64_t mic1_power_ = 0;
    int64_t mic2_power_ = 0;
    bool speech_lock_ = false;
    size_t hold_samples_ = 0;
    bool needs_adc_headroom_ = false;
    int wake_gain_reduction_db_ = 0;
    size_t wake_settle_samples_ = 0;
};

}  // namespace rodakos
