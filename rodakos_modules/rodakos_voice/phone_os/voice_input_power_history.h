#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rodakos {

class VoiceInputPowerHistory {
public:
    // Settled 24 dB capture attenuates digital power by 6 dB (1/4) relative to
    // 30 dB. Normalize stored reads to a single 30 dB reference scale so 200 ms
    // AFE delay lookbacks never mix 30 dB and 24 dB raw powers.
    static constexpr uint32_t NormalizeTo30Db(uint32_t power, bool settled_24db) {
        if (!settled_24db) return power;
        constexpr uint32_t kMaxUnscaled = std::numeric_limits<uint32_t>::max() >> 2;
        return power > kMaxUnscaled ? std::numeric_limits<uint32_t>::max() : (power << 2);
    }

    static constexpr uint32_t ScaleFrom30Db(uint32_t power_30db, bool target_24db) {
        return target_24db ? (power_30db >> 2) : power_30db;
    }

    void Record(uint32_t power, int64_t read_end_us, bool settled_24db = false) {
        reads_[next_] = {read_end_us, NormalizeTo30Db(power, settled_24db)};
        next_ = (next_ + 1) % reads_.size();
    }

    uint32_t Peak30Db(int64_t fetch_end_us) const {
        uint32_t peak = 0;
        for (const auto& read : reads_) {
            const int64_t age_us = fetch_end_us - read.end_us;
            if (age_us >= 0 && age_us < kHistoryUs) peak = std::max(peak, read.power_30db);
        }
        return peak;
    }

    uint32_t Peak(int64_t fetch_end_us, bool target_24db = false) const {
        return ScaleFrom30Db(Peak30Db(fetch_end_us), target_24db);
    }

private:
    struct Read {
        int64_t end_us = 0;
        uint32_t power_30db = 0;
    };
    // The measured AFE envelope trails raw input by ~140 ms. Cover that delay and a
    // 32 ms fetch block; extra slots tolerate capture bursts without extending the time window.
    static constexpr int64_t kHistoryUs = 200000;
    std::array<Read, 12> reads_{};
    size_t next_ = 0;
};

}  // namespace rodakos
