#include "phone_os/voice_dual_mic_sidechannel.h"

#include "phone_os/voice_dual_mic_fft.h"
#include "phone_os/voice_dual_mic_window.h"
#include "phone_os/voice_echo_analysis.h"
#include "phone_os/voice_features.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <new>

#include <esp_heap_caps.h>
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
#include <esp_timer.h>
#if defined(__XTENSA__) && defined(CONFIG_IDF_TARGET_ESP32S3)
#include <esp_cpu.h>
#include <xtensa-debug-module.h>
#include <xtensa/xt_perf_consts.h>
#define RODAKOS_DUAL_MIC_CPU_PMU 1
#if (defined(CONFIG_APPTRACE_DEST_JTAG) && CONFIG_APPTRACE_DEST_JTAG) || \
    (defined(CONFIG_APPTRACE_DEST_ALL) && CONFIG_APPTRACE_DEST_ALL)
#define RODAKOS_DUAL_MIC_PMU_STALLS 0
#else
#define RODAKOS_DUAL_MIC_PMU_STALLS 1
#endif
#else
#define RODAKOS_DUAL_MIC_CPU_PMU 0
#define RODAKOS_DUAL_MIC_PMU_STALLS 0
#endif
#else
#define RODAKOS_DUAL_MIC_CPU_PMU 0
#define RODAKOS_DUAL_MIC_PMU_STALLS 0
#endif

namespace rodakos {
// Only the single-capture host runner can vary this threshold.
#if defined(RODAKOS_HOST_DUAL_MIC_REPLAY) && !defined(ESP_PLATFORM)
float kInnovation = 3.f;
#else
constexpr float kInnovation = 3.f;
#endif

namespace {
using echo_analysis::Complex;
using echo_analysis::FastRecip;
using echo_analysis::kTaps;

// 10 ms hop at 8 kHz (160 input frames at 16 kHz) gives strictly 2 hops per
// 320-frame (20 ms) capture block, eliminating 3-hop CPU spikes while keeping
// the 128-point FFT (62.5 Hz bin spacing) with 48-sample (37.5%) overlap.
constexpr size_t kFft = 128;
constexpr size_t kHop = 80;
constexpr size_t kOverlap = kFft - kHop;
constexpr size_t kFirstVoiceBin = 4;  // 250 Hz
constexpr size_t kLastVoiceBin = 51;  // 3187.5 Hz
constexpr size_t kSpeechBins = kLastVoiceBin - kFirstVoiceBin + 1;
static_assert(kFft == 128 && kTaps == 64 && kHop == 80 && kOverlap == 48);
constexpr float kMinReferencePower = 64.f * 64.f;
constexpr int64_t kMinReferenceWindowEnergy = static_cast<int64_t>(kTaps) * 64 * 64;
constexpr uint32_t kWarmup = 44;  // 440 ms at 10 ms hop
constexpr unsigned kLearnedHops = 20;  // 200 ms
constexpr unsigned kEvidence = dual_mic::SpatialWindow::kHops;  // 50 ms at 10 ms hop
// Cover TX DMA (~100 ms), AFE group delay (~140 ms), input-power history (200 ms)
// and VoiceBargeInPolicy's 360 ms confirmation window without mid-phrase release.
constexpr unsigned kHold = 640 / 10;
constexpr unsigned kHoldLimit = 1200 / 10;
constexpr unsigned kCooldown = 650 / 10;

// Two counts of FFT noise per bin, in the scaled power domain.
constexpr float kFloor = 4.f / (64.f * 64.f);

__attribute__((always_inline)) inline float NonNegativeInt64ToFloat(int64_t value) {
    const uint64_t u = static_cast<uint64_t>(value);
    return static_cast<float>(static_cast<uint32_t>(u >> 32)) * 4294967296.f +
           static_cast<float>(static_cast<uint32_t>(u));
}

// Inline zeroing helper so IRAM-resident QuietQuad() and ResetPlayback() never
// branch into Flash/PSRAM libc memset.
__attribute__((always_inline)) inline void ZeroMemoryInline(void* ptr, size_t bytes) {
    using Word = uint32_t __attribute__((__may_alias__));
    auto* words = static_cast<Word*>(ptr);
    size_t i = 0;
    for (; i + sizeof(uint32_t) <= bytes; i += sizeof(uint32_t)) {
        words[i / sizeof(uint32_t)] = 0U;
#ifdef __XTENSA__
        asm volatile("" ::: "memory");
#endif
    }
    auto* tail = static_cast<uint8_t*>(ptr);
    for (; i < bytes; ++i) {
        tail[i] = 0U;
    }
}

// Compact read-only DSP constants placed in static DRAM (704 B) on ESP32-S3 so
// Process() executes with zero Flash DROM or PSRAM table stalls even when State
// falls back to PSRAM after Camera heap fragmentation.
struct RuntimeTables {
    alignas(16) int16_t twiddle[128];
    alignas(16) int16_t flat_window[128];
    alignas(16) int16_t fir[16];
    alignas(16) uint16_t predict_bias[8];
    alignas(16) uint16_t adapt_bias[8];
    alignas(16) uint16_t error_bias[8];
    uint8_t indices[kLastVoiceBin + 1][2];
};

constexpr RuntimeTables BuildRuntimeTables() {
    RuntimeTables t{};
    for (size_t i = 0; i < std::size(t.twiddle); ++i) {
        t.twiddle[i] = dual_mic::kTables.twiddle[i];
        t.flat_window[i] = dual_mic::kTables.flat_window[i];
    }
    for (size_t i = 0; i < dual_mic::Decimator::kFir.size(); ++i) {
        t.fir[i] = dual_mic::Decimator::kFir[i];
    }
    for (size_t i = 0; i < std::size(t.predict_bias); ++i) {
        t.predict_bias[i] = dual_mic::Paths::kPredictBias[i];
        t.adapt_bias[i] = dual_mic::Paths::kAdaptBias[i];
        t.error_bias[i] = dual_mic::kErrorBias[i];
    }
    for (size_t i = 0; i <= kLastVoiceBin; ++i) {
        t.indices[i][0] = dual_mic::kTables.indices[i][0];
        t.indices[i][1] = dual_mic::kTables.indices[i][1];
    }
    return t;
}

#if defined(ESP_PLATFORM)
DRAM_ATTR const RuntimeTables kRuntimeTables = BuildRuntimeTables();
#else
constexpr RuntimeTables kRuntimeTables = BuildRuntimeTables();
#endif

#if RODAKOS_DUAL_MIC_CPU_PMU
constexpr uint32_t kIrqCycleCtrl =
    (static_cast<uint32_t>(XTPERF_MASK_CYCLES) << PMCTRL_MASK_SHIFT) |
    (static_cast<uint32_t>(XTPERF_CNT_CYCLES) << PMCTRL_SELECT_SHIFT) |
    (0U << PMCTRL_TRACELEVEL_SHIFT) | PMCTRL_KRNLCNT;
#if RODAKOS_DUAL_MIC_PMU_STALLS
constexpr uint32_t kIStallCtrl =
    (static_cast<uint32_t>(XTPERF_MASK_I_STALL_ALL) << PMCTRL_MASK_SHIFT) |
    (static_cast<uint32_t>(XTPERF_CNT_I_STALL) << PMCTRL_SELECT_SHIFT) |
    (0U << PMCTRL_TRACELEVEL_SHIFT);
constexpr uint32_t kDStallCtrl =
    (static_cast<uint32_t>(XTPERF_MASK_D_STALL_ALL) << PMCTRL_MASK_SHIFT) |
    (static_cast<uint32_t>(XTPERF_CNT_D_STALL) << PMCTRL_SELECT_SHIFT) |
    (0U << PMCTRL_TRACELEVEL_SHIFT);
#endif

constexpr uint32_t kPmCtrl1 = ERI_PERFMON_PMCTRL0 + 4U;

std::atomic<bool> g_pmu_owned{false};

__attribute__((always_inline)) inline uint32_t ReadEri(uint32_t addr) {
    uint32_t value;
    asm volatile("rer %0, %1" : "=r"(value) : "r"(addr) : "memory");
    return value;
}

__attribute__((always_inline)) inline void WriteEri(uint32_t addr, uint32_t value) {
    asm volatile("wer %0, %1" :: "r"(value), "r"(addr) : "memory");
}

// The registers belong to the executing core. Session start and teardown can
// run on different cores from the pinned capture task.
struct PmuSnapshot {
    uint32_t pgm, control0, counter0;
#if RODAKOS_DUAL_MIC_PMU_STALLS
    uint32_t control1, counter1;
#endif

    __attribute__((always_inline)) inline bool Begin(bool measure_d_stall) {
        pgm = ReadEri(ERI_PERFMON_PGM);
        if (pgm & PGM_PMEN) return false;
        control0 = ReadEri(ERI_PERFMON_PMCTRL0);
        counter0 = ReadEri(ERI_PERFMON_PM0);
        WriteEri(ERI_PERFMON_PMCTRL0, kIrqCycleCtrl);
#if RODAKOS_DUAL_MIC_PMU_STALLS
        control1 = ReadEri(kPmCtrl1);
        counter1 = ReadEri(ERI_PERFMON_PM1);
        WriteEri(kPmCtrl1, measure_d_stall ? kDStallCtrl : kIStallCtrl);
#else
        (void)measure_d_stall;
#endif
        WriteEri(ERI_PERFMON_PGM, pgm | PGM_PMEN);
        return true;
    }

    __attribute__((always_inline)) inline void Restore() const {
        WriteEri(ERI_PERFMON_PGM, pgm);
        WriteEri(ERI_PERFMON_PMCTRL0, control0);
        WriteEri(ERI_PERFMON_PM0, counter0);
#if RODAKOS_DUAL_MIC_PMU_STALLS
        WriteEri(kPmCtrl1, control1);
        WriteEri(ERI_PERFMON_PM1, counter1);
#endif
    }
};
#endif

struct Direction {
    unsigned low = 0;
    unsigned lateral = 0;
    unsigned aligned = 0;
    float in_phase = 0.f;
};

struct Band {
    float px, py;
    Complex cross;

    // Returns the joint power, negated for bins below the innovation gate.
    float Observe(Complex x, Complex y, float rate, float weight, float burst,
                  float floor, float allowance, bool trained,
                  size_t k, Direction& direction) {
        const float p = x.power();
        const float q = y.power();
        const float energy = p + q;
        const float sx = px;
        const float sy = py;
        const float total = sx + sy;
        const float expected = total * rate + kFloor;
        if (energy > 4.f * expected) weight = burst;
        px += weight * (p - px);
        py += weight * (q - py);
        const auto measured = x * y.conjugate();
        const auto prior = cross;
        cross = prior + (measured - prior) * weight;
        if (!trained) return -energy;
        if (energy <= .75f * expected) return -energy;
        const auto small = std::min(p, q);
        if (small < .08f * energy || small < 8.f * kFloor) return -energy;
        const float phase = prior.re * measured.re + prior.im * measured.im;
        const float channels = sx * q + sy * p;
        if (phase > .425f * channels) return -energy;
        const float c = prior.power();
        const float dot2 = phase + phase;
        const float eps = .01f * total + kFloor;
        const float a = sx + eps;
        const float b = sy + eps;
        // Multiply |X - C Y / b|^2 and its expected error by b^2. The
        // reverse prediction uses conjugate(C) and a^2. Both inequalities
        // share the same real cross term and require no per-bin division.
        const float common = c * allowance - dot2;
        if (b * ((p - floor - sx * allowance) * b + common) + c * q < 0.f ||
            a * ((q - floor - sy * allowance) * a + common) + c * p < 0.f) return -energy;
        if (phase < .125f * channels && c >= .55f * sx * sy) ++direction.lateral;
        if (k <= 16 && energy > 2.f && energy >= 2.f * expected) ++direction.low;
        // At or below 1.75 kHz, measure how much speech-band energy has
        // both a new direction and less than a quarter-cycle phase lag.
        if (k <= 28 && measured.re > 0.f) {
            direction.in_phase += energy;
            ++direction.aligned;
        }
        return energy;
    }
};

struct Analysis {
    int64_t norm;
    int64_t hop_energy;
    int32_t hop_dc;
    float ref_mean;
    size_t filled;
    size_t recent_pos;
    uint32_t age, learned, run;
    unsigned phase, hold, remaining, cooldown;
    struct Evidence {
        float score, in_phase;
        uint8_t lateral, low;
        bool third, broadband;
    } evidence[kEvidence];
    bool transition, unity, idle;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS || (defined(RODAKOS_HOST_DUAL_MIC_REPLAY) && !defined(ESP_PLATFORM))
    uint8_t reference_run;
#endif

    dual_mic::MicHistory microphones;
    alignas(16) int16_t recent[kTaps];
    alignas(16) int16_t current[kHop * 2];
    alignas(16) int16_t previous[kOverlap * 2];
    Band bands[kSpeechBins];
    dual_mic::Decimator input;

    void CancelQuad(const int16_t* raw, dual_mic::Paths& paths, const RuntimeTables& tables) {
        dual_mic::Decimated samples;
        dual_mic::Decimator::Filter(samples, raw, tables.fir);
        const auto* loopback = samples.reference;
        int64_t energy = norm;
        int64_t h_energy = hop_energy;
        int32_t dc = hop_dc;
        const size_t pos = recent_pos;
        for (size_t j = 0; j < 4; ++j) {
            const int32_t sample = loopback[j];
            const int32_t sq = sample * sample;
            const int32_t old = recent[pos + j];
            dc += sample;
            h_energy += sq;
            energy += sq - (old * old);
            recent[pos + j] = static_cast<int16_t>(sample);
        }
        recent_pos = (pos + 4) & (kTaps - 1);
        hop_dc = dc;
        hop_energy = h_energy;
        norm = energy;
        paths.Append(loopback);
        int16_t* dst = current + 2 * filled;
        microphones.Filter(samples, dst);
        if (energy < kMinReferenceWindowEnergy) {
            paths.Rotate();
        } else {
            alignas(16) int16_t estimate[8];
            paths.Predict(estimate, tables.predict_bias);
            // Q14 tap precision plus the 15-bit shift in the four-error update.
            const float step = (.14f * (1U << 29)) *
                               FastRecip(NonNegativeInt64ToFloat(energy) +
                                         kTaps * 500.f * 500.f);
            alignas(16) int16_t gains[8];
            dual_mic::Errors(dst, estimate, gains, step, tables.error_bias);
            paths.Adapt(gains, tables.adapt_bias);
        }
        filled += 4;
        phase = 0;
    }

    bool SpatialEvidence(const Direction& direction, float power, float speech_power,
                         bool third_peak, bool broadband, VoiceDualMicSidechannel::Stats& stats) {
        // A difference tone can dominate the power ratio in just a few bins.
        const float coverage = static_cast<float>(
            std::min(dual_mic::SpatialWindow::kCoverageLimit, direction.aligned));
        const float share = direction.in_phase * FastRecip(speech_power + 1.f);
        const float confidence = std::max(1.f, 2.f - power * (1.f / (512.f * 512.f)));
        evidence[run % kEvidence] = {
            coverage * share * confidence, direction.in_phase,
            static_cast<uint8_t>(std::min(3U, direction.lateral)),
            static_cast<uint8_t>(std::min(2U, direction.low)), third_peak, broadband};
        // A new run overwrites all five slots before it can request a gain change.
        if (run + 1 < kEvidence) return false;
        float total = 0.f, peak = 0.f;
        unsigned wide = 0;
        unsigned spatial = 0, low_count = 0, peaks = 0;
        for (const auto& item : evidence) {
            total += item.score;
            peak = std::max(peak, item.in_phase);
            spatial += item.lateral;
            low_count += item.low;
            peaks += item.third;
            wide += item.broadband;
        }
        const dual_mic::SpatialWindow window{
            spatial, low_count, peaks, wide, total, peak,
            evidence[(run + 1) % kEvidence].in_phase, evidence[(run - 1) % kEvidence].in_phase,
            direction.in_phase};
        const auto result = window.Evaluate();
        if (result == dual_mic::SpatialWindow::Result::kFading) ++stats.fading_windows;
        if (result == dual_mic::SpatialWindow::Result::kRising) ++stats.rising_windows;
        if (result != dual_mic::SpatialWindow::Result::kCandidate) return false;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS
        // Log once at session teardown, never in the capture task.
        if (!stats.candidates && !transition) {
            const float percent = 100.f * FastRecip(peak);
            stats.first_candidate = {
                stats.hops, total, static_cast<uint8_t>(spatial), static_cast<uint8_t>(low_count),
                static_cast<uint8_t>(peaks), static_cast<uint8_t>(wide),
                static_cast<uint8_t>(window.first * percent + .5f),
                static_cast<uint8_t>(window.previous * percent + .5f),
                static_cast<uint8_t>(window.last * percent + .5f)};
        }
#endif
        return true;
    }


    RODAKOS_DUAL_MIC_HOT void Advance(bool reference, bool evidence, bool spatial,
                                      VoiceDualMicSidechannel::Stats& stats) {
        if (cooldown) --cooldown;
        if (hold) {
            --hold;
            --remaining;
            if (!hold) cooldown = kCooldown;
        }
        if (transition) {
            hold = remaining = 0;
            transition = false;
            reference = false;
        }
        const bool ready = reference && age >= kWarmup && learned >= kLearnedHops && !cooldown;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS || (defined(RODAKOS_HOST_DUAL_MIC_REPLAY) && !defined(ESP_PLATFORM))
        // A silent or disconnected loopback must not count as a negative trial.
        if (!ready) reference_run = 0;
        else if (reference_run < kEvidence - 1) ++reference_run;
        else ++stats.reference_windows;
#endif
        if (!ready || !evidence) {
            run = 0;
            return;
        }
        ++stats.evidence_hops;
        stats.longest_run = std::max(stats.longest_run, ++run);
        if (run < kEvidence || !spatial) return;
        if (!hold) {
            ++stats.candidates;
            remaining = kHoldLimit;
        }
        hold = std::min(kHold, remaining);
    }
};
// Hottest working set (NLMS echo paths + 128-point FFT buffer, ~1.85 KiB).
// When full State falls back to PSRAM after Camera fragmentation, keeping this
// smaller block in an internal SRAM hole eliminates most DCache stalls without
// reducing the 12 KiB contiguous internal block needed for WebSocket startup.
struct alignas(16) HotWorkspace {
    dual_mic::Paths paths;
    alignas(16) int16_t fft_buf[2 * kFft];
};
}  // namespace

struct VoiceDualMicSidechannel::State {
    Analysis a;
    HotWorkspace inline_hot;
    HotWorkspace* hot = nullptr;
    float peaks[kSpeechBins];
    uint8_t bins[kSpeechBins];
    Stats stats;
    bool in_dram = false;
    bool owns_dram_hot = false;
#if RODAKOS_DUAL_MIC_CPU_PMU
    bool owns_pmu = false;
#endif

    __attribute__((always_inline)) inline echo_analysis::StereoBin Unpack(size_t k) const {
        const auto* p = hot->fft_buf + kRuntimeTables.indices[k][0];
        const auto* q = hot->fft_buf + kRuntimeTables.indices[k][1];
        return dual_mic::Unpack(p, q);
    }

    bool Analyze(float power, bool& spatial);
    __attribute__((noinline)) bool QuietQuad(const int16_t* raw);
    void Hop();
};

RODAKOS_DUAL_MIC_HOT bool VoiceDualMicSidechannel::State::Analyze(float power, bool& spatial) {
        dual_mic::Transform(hot->fft_buf, kRuntimeTables.twiddle);
        if (a.learned < 64) ++a.learned;
        const float weight = FastRecip(static_cast<float>(a.learned));
        a.ref_mean += weight * (power - a.ref_mean);
        const float rate = std::clamp((power + 2500.f) * FastRecip(a.ref_mean + 2500.f), .25f, 6.f);
        // An abrupt independent source must not retrain the loudspeaker baseline.
        const float burst = a.learned > 10 ? .0025f * weight : weight;
        const bool trained = a.learned >= kLearnedHops;
        const float floor = kInnovation * kFloor;
        const float allowance = kInnovation * rate;
        Direction direction;
        unsigned votes = 0;
        float strongest = 0.f, speech_power = 0.f, low_power = 0.f;
        if (trained) {
            for (size_t k = 0; k < kFirstVoiceBin; ++k) {
                const auto [x, y] = Unpack(k);
                low_power += x.power() + y.power();
            }
        }
        for (size_t k = kFirstVoiceBin; k <= kLastVoiceBin; ++k) {
            const auto [x, y] = Unpack(k);
            const float score = a.bands[k - kFirstVoiceBin].Observe(
                x, y, rate, weight, burst, floor, allowance, trained, k, direction);
            if (!trained) continue;
            const float energy = std::abs(score);
            strongest = std::max(strongest, energy);
            speech_power += energy;
            if (score > 0.f) {
                peaks[votes] = score;
                bins[votes++] = static_cast<uint8_t>(k);
            }
        }
        // A bass pulse can excite several harmonics above the voice-band floor.
        if (!trained || low_power > speech_power || votes < 3 ||
            strongest >= .78f * speech_power) return false;
        size_t last_peak = 0;
        float top = 0.f, second = 0.f, third = 0.f, total = 0.f;
        // Missing bins are zero. Keep adjacent-bin comparisons and peak
        // spacing in frequency order even when the candidate list is sparse.
        for (size_t j = 0; j < votes; ++j) {
            const size_t k = bins[j];
            float peak = peaks[j];
            total += peak;
            if (k - last_peak >= 3 &&
                (j == 0 || bins[j - 1] != k - 1 || peak > peaks[j - 1]) &&
                (j + 1 == votes || bins[j + 1] != k + 1 || peak >= peaks[j + 1])) {
                if (peak > top) std::swap(top, peak);
                if (peak > second) std::swap(second, peak);
                third = std::max(third, peak);
                last_peak = k;
            }
        }
        // Reject flat broadband impulses and the leakage skirt of a single tone.
        if (second <= .02f * top || top + second + third <= .30f * total) return false;
        const bool distinct = third > .0625f * top && third > .0125f * speech_power;
        spatial = a.SpatialEvidence(direction, power, speech_power, distinct, votes > 32, stats);
        return true;
    }

    // An unexcited reference cannot train the filters or count as evidence.
    // Keep the same quad boundaries even for a fragmented TDM read.
RODAKOS_DUAL_MIC_HOT bool VoiceDualMicSidechannel::State::QuietQuad(const int16_t* raw) {
        if (!dual_mic::Decimator::QuietReference(raw, !a.idle)) return false;
        if (!a.idle) {
            // Long intervals without drive need no echo prediction. Keep the
            // learned coefficients and the decision clock across pauses.
            hot->paths.ClearHistory();
            ZeroMemoryInline(&a.microphones, sizeof(a.microphones));
            ZeroMemoryInline(a.recent, sizeof(a.recent));
            ZeroMemoryInline(a.current, sizeof(a.current));
            ZeroMemoryInline(a.previous, sizeof(a.previous));
            ZeroMemoryInline(&a.input, sizeof(a.input));
            a.hop_dc = 0;
            a.hop_energy = 0;
            a.recent_pos = 0;
            a.norm = 0;
            a.idle = true;
        }
        a.filled += 4;
        a.phase = 0;
        if (a.filled == kHop) {
            a.filled = 0;
            if (a.age < kWarmup) ++a.age;
            ++stats.hops;
            a.Advance(false, false, false, stats);
        }
        return true;
    }

RODAKOS_DUAL_MIC_HOT void VoiceDualMicSidechannel::State::Hop() {
        const float dc = static_cast<float>(a.hop_dc);
        const float power = std::max(
            0.f, (NonNegativeInt64ToFloat(a.hop_energy) - dc * dc * (1.f / kHop)) * (1.f / kHop));
        dual_mic::WindowStride(hot->fft_buf, a.previous, kRuntimeTables.flat_window, kOverlap / 4);
        dual_mic::WindowStride(hot->fft_buf + kOverlap * 2, a.current,
                               kRuntimeTables.flat_window + kOverlap, kHop / 4);
        dual_mic::CopyAligned16(a.previous, a.current + (kHop - kOverlap) * 2,
                                (kOverlap * 2 * sizeof(int16_t)) / 16);
        a.hop_dc = 0;
        a.hop_energy = 0;
        a.filled = 0;
        ++stats.hops;
        if (a.age < kWarmup) ++a.age;
        bool spatial = false;
        const bool reference = power >= kMinReferencePower;
        const bool evidence = reference && Analyze(power, spatial);
        a.Advance(reference, evidence, spatial, stats);
    }

VoiceDualMicSidechannel::~VoiceDualMicSidechannel() { Stop(); }

bool VoiceDualMicSidechannel::Start(bool four_slot) {
    static_assert(sizeof(State) <= 5 * 1024);
    Stop();
    if (!four_slot) return false;
    void* memory = nullptr;
    bool in_dram = false;
#if defined(ESP_PLATFORM)
    // Prefer internal SRAM while conversation is active so Process() avoids
    // PSRAM DCache refills/writebacks under Core 1 contention; keep >= 13 KiB
    // contiguous internal DMA headroom reserved before allocating State so
    // WebSocket startup still retains >= 8 KiB contiguous internal SRAM.
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 16 * 1024 &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 13 * 1024) {
        memory = heap_caps_aligned_calloc(16, 1, sizeof(State),
                                          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        in_dram = memory != nullptr;
    }
#endif
    if (!memory) {
        memory = heap_caps_aligned_calloc(16, 1, sizeof(State), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!memory) return false;
    state_ = new (memory) State{};
    state_->in_dram = in_dram;
    state_->hot = &state_->inline_hot;
#if defined(ESP_PLATFORM)
    if (!in_dram && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 16 * 1024) {
        // After Camera fragments internal SRAM to 12 KiB largest, try placing
        // only the ~1.85 KiB hot NLMS+FFT workspace into a smaller internal hole,
        // keeping it only if >= 12 KiB contiguous internal headroom remains untouched.
        auto* dram_hot = static_cast<HotWorkspace*>(
            heap_caps_aligned_calloc(16, 1, sizeof(HotWorkspace),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (dram_hot) {
            if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= 12 * 1024) {
                state_->hot = new (dram_hot) HotWorkspace{};
                state_->owns_dram_hot = true;
            } else {
                heap_caps_free(dram_hot);
            }
        }
    }
#endif
#if RODAKOS_DUAL_MIC_CPU_PMU
    state_->owns_pmu = !g_pmu_owned.exchange(true, std::memory_order_acq_rel);
#endif
    return true;
}

void VoiceDualMicSidechannel::Stop() {
    if (state_) {
#if RODAKOS_DUAL_MIC_CPU_PMU
        if (state_->owns_pmu) {
            g_pmu_owned.store(false, std::memory_order_release);
        }
#endif
        if (state_->owns_dram_hot && state_->hot) {
            state_->hot->~HotWorkspace();
            heap_caps_free(state_->hot);
            state_->hot = nullptr;
        }
        state_->~State();
        heap_caps_free(state_);
        state_ = nullptr;
    }
}

RODAKOS_DUAL_MIC_HOT void VoiceDualMicSidechannel::ResetPlayback() {
    if (state_) {
        ZeroMemoryInline(&state_->a, sizeof(Analysis));
        ZeroMemoryInline(&state_->hot->paths, sizeof(dual_mic::Paths));
    }
}

VoiceDualMicSidechannel::Stats VoiceDualMicSidechannel::stats() const {
    return state_ ? state_->stats : Stats{};
}

RODAKOS_DUAL_MIC_HOT bool VoiceDualMicSidechannel::Process(
    const int16_t* tdm, size_t frames, int volume, bool playback_active, bool gain_transition) {
    if (!state_) return false;
    Analysis& a = state_->a;
    if (!tdm || !playback_active || volume < kMinActiveVolume) {
        if (a.age || a.filled || a.phase) ResetPlayback();
        return false;
    }
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
    const int64_t start = esp_timer_get_time();
#if RODAKOS_DUAL_MIC_CPU_PMU
    const bool measure_d_stall = (state_->stats.blocks & 1U) != 0U;
    PmuSnapshot pmu{};
    const bool pmu_active = state_->owns_pmu && pmu.Begin(measure_d_stall);
    uint32_t irq_before = 0;
    uint32_t stall_before = 0;
    uint32_t cycles_before = 0;
    if (pmu_active) {
        irq_before = ReadEri(ERI_PERFMON_PM0);
#if RODAKOS_DUAL_MIC_PMU_STALLS
        stall_before = ReadEri(ERI_PERFMON_PM1);
#endif
        cycles_before = esp_cpu_get_cycle_count();
    }
#endif
#endif
    // An observation in the unconditioned speaker regime (<= 85) must never
    // carry into the conditioned EQ+limiter regime (> 85) or vice versa.
    const bool unconditioned = volume <= kUnconditionedMaxVolume;
    if (gain_transition || a.unity != unconditioned) {
        if (a.hold) a.cooldown = kCooldown;
        a.run = a.hold = a.remaining = 0;
        a.unity = unconditioned;
        a.transition = true;
    }
    // Borrow only whole, 8-byte-aligned frames from this read. After a
    // pause, rebuild two groups of history before using the raw window.
    const int16_t* begin = tdm;
    const bool aligned = (reinterpret_cast<uintptr_t>(tdm) & 7U) == 0;
    while (frames) {
        a.transition |= gain_transition;
        const int16_t* raw;
        if (aligned && tdm - begin >= 64 && frames >= 8) {
            raw = tdm - 64;
            tdm += 32;
            frames -= 8;
        } else {
            const auto n = std::min<size_t>(8 - a.phase, frames);
            a.input.Push(tdm, a.phase, n);
            tdm += 4 * n;
            frames -= n;
            a.phase += n;
            if (a.phase != 8) continue;
            raw = a.input.buffer;
        }
        // Only take the quiet-hop shortcut when no partial hop energy or FIR tail
        // is pending in this 80-sample hop (kHop=80 exceeds the 64-sample norm).
        if ((a.idle || a.filled == 0) && a.norm < kMinReferenceWindowEnergy &&
            state_->QuietQuad(raw)) {
            begin = tdm;
            continue;
        }
        a.idle = false;
        a.CancelQuad(raw, state_->hot->paths, kRuntimeTables);
        if (raw == a.input.buffer || frames < 8) a.input.Remember(raw);
        if (a.filled == kHop) state_->Hop();
    }
#if defined(ESP_PLATFORM) && RODAKOS_VOICE_HAS_DIAGNOSTICS
#if RODAKOS_DUAL_MIC_CPU_PMU
    uint32_t cycles_after = 0;
    uint32_t stall_after = 0;
    uint32_t irq_after = 0;
    if (pmu_active) {
        cycles_after = esp_cpu_get_cycle_count();
#if RODAKOS_DUAL_MIC_PMU_STALLS
        stall_after = ReadEri(ERI_PERFMON_PM1);
#endif
        irq_after = ReadEri(ERI_PERFMON_PM0);
        pmu.Restore();
    }
#endif
    const auto elapsed = static_cast<uint32_t>(esp_timer_get_time() - start);
    Stats& stats = state_->stats;
    ++stats.blocks;
    if (elapsed >= 350) ++stats.wall_ge_350us;
    stats.total_wall_us += elapsed;
    stats.max_wall_us = std::max(stats.max_wall_us, elapsed);
#if RODAKOS_DUAL_MIC_CPU_PMU
    if (pmu_active && irq_after == irq_before) {
        const uint32_t cpu_us = (cycles_after - cycles_before) / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
        ++stats.cpu_blocks;
        if (cpu_us >= 350) ++stats.cpu_ge_350us;
        stats.total_cpu_us += cpu_us;
        stats.max_cpu_us = std::max(stats.max_cpu_us, cpu_us);
#if RODAKOS_DUAL_MIC_PMU_STALLS
        const uint32_t stall_us = (stall_after - stall_before) / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
        if (measure_d_stall) {
            stats.max_d_stall_us = std::max(stats.max_d_stall_us, stall_us);
        } else {
            stats.max_i_stall_us = std::max(stats.max_i_stall_us, stall_us);
        }
#endif
    }
#endif
#endif
    return a.hold != 0;
}

#if RODAKOS_VOICE_HAS_DIAGNOSTICS
bool VoiceDualMicSidechannel::RunSilentBenchmark(BenchmarkResult& out) {
    out = {};
#if RODAKOS_DUAL_MIC_CPU_PMU
    if (g_pmu_owned.load(std::memory_order_acquire)) {
        return false;
    }
#endif
    out.state_bytes = static_cast<uint32_t>(sizeof(State));
    constexpr size_t kFrames = 320;
    constexpr size_t kThrashBytes = 64 * 1024;
    auto* train_tdm = static_cast<int16_t*>(
        heap_caps_aligned_calloc(16, kFrames * 4, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* speech_tdm = static_cast<int16_t*>(
        heap_caps_aligned_calloc(16, kFrames * 4, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* thrash = static_cast<uint32_t*>(
        heap_caps_aligned_calloc(16, kThrashBytes / sizeof(uint32_t), sizeof(uint32_t),
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!train_tdm || !speech_tdm || !thrash) {
        heap_caps_free(train_tdm);
        heap_caps_free(speech_tdm);
        heap_caps_free(thrash);
        return false;
    }
    // Train on loopback + coherent nonlinear distortion only so Band learns the
    // loudspeaker spatial baseline, then introduce independent speech during the
    // measured blocks so every hop exercises Observe(), peak selection, and
    // SpatialEvidence().
    for (size_t n = 0; n < kFrames; ++n) {
        const double t = static_cast<double>(n) * 6.283185307179586 / 16000.0;
        const double loopback = 6000.0 * (std::sin(375.0 * t) + 0.4 * std::sin(875.0 * t));
        const double distortion = 900.0 * (std::cos(750.0 * t) + std::sin(1250.0 * t) + 0.6 * std::cos(1750.0 * t));
        const double voice = 1200.0 * (std::sin(500.0 * t) + std::sin(1000.0 * t) +
                                       std::cos(1500.0 * t) + std::sin(2000.0 * t));
        train_tdm[n * 4] = static_cast<int16_t>(-0.24 * loopback - 0.8 * distortion);
        train_tdm[n * 4 + 1] = static_cast<int16_t>(loopback);
        train_tdm[n * 4 + 2] = static_cast<int16_t>(0.3 * loopback + distortion);
        train_tdm[n * 4 + 3] = 0;

        speech_tdm[n * 4] = static_cast<int16_t>(-0.24 * loopback - 0.8 * distortion + 0.85 * voice);
        speech_tdm[n * 4 + 1] = static_cast<int16_t>(loopback);
        speech_tdm[n * 4 + 2] = static_cast<int16_t>(0.3 * loopback + distortion + voice);
        speech_tdm[n * 4 + 3] = 0;
    }

    auto run_pass = [&](bool cold, uint32_t& blocks, uint32_t& cpu_blocks,
                        uint32_t& mean_cpu_us, uint32_t& max_cpu_us, uint32_t& cpu_ge_350us,
                        uint32_t& evidence_hops, uint32_t& candidates) -> bool {
        VoiceDualMicSidechannel detector;
        if (!detector.Start(true)) return false;
        out.in_dram = detector.state_->in_dram;
        out.hot_in_dram = detector.state_->in_dram || detector.state_->owns_dram_hot;
        // Reach steady trained state (age >= 44 warmup hops, learned >= 20 hops => 25 x 20 ms blocks).
        for (int i = 0; i < 25; ++i) {
            detector.Process(train_tdm, kFrames, 100, true, false);
        }
        detector.state_->stats = {};
        volatile uint32_t sink = 0;
        for (int i = 0; i < 64; ++i) {
            if (cold) {
                for (size_t j = 0; j < kThrashBytes / sizeof(uint32_t); j += 8) {
                    thrash[j] += 1U;
                    sink ^= thrash[j];
                }
                // Match CaptureTask: input_.Read + SelectMainMicrophone touch `speech_tdm`
                // right before dual_mic_.Process() while `State` stays cold-evicted.
                for (size_t j = 0; j < kFrames * 4; j += 32) {
                    sink ^= static_cast<uint32_t>(speech_tdm[j]);
                }
            }
            detector.Process(speech_tdm, kFrames, 100, true, false);
        }
        (void)sink;
        const Stats after = detector.stats();
        blocks = after.blocks;
        cpu_blocks = after.cpu_blocks;
        mean_cpu_us = cpu_blocks ? static_cast<uint32_t>(after.total_cpu_us / cpu_blocks) : 0U;
        max_cpu_us = after.max_cpu_us;
        cpu_ge_350us = after.cpu_ge_350us;
        evidence_hops = after.evidence_hops;
        candidates = after.candidates;
#if RODAKOS_DUAL_MIC_CPU_PMU
        if (!cpu_blocks) return false;
#endif
        return evidence_hops > 0U;
    };

    const bool ok =
        run_pass(false, out.warm_blocks, out.warm_cpu_blocks, out.warm_mean_cpu_us,
                 out.warm_max_cpu_us, out.warm_cpu_ge_350us, out.warm_evidence_hops,
                 out.warm_candidates) &&
        run_pass(true, out.cold_blocks, out.cold_cpu_blocks, out.cold_mean_cpu_us,
                 out.cold_max_cpu_us, out.cold_cpu_ge_350us, out.cold_evidence_hops,
                 out.cold_candidates);
    heap_caps_free(train_tdm);
    heap_caps_free(speech_tdm);
    heap_caps_free(thrash);
    return ok;
}
#endif

}  // namespace rodakos
