#include "iot_kit/headless_status_led.h"

#include <optional>
#include <utility>

namespace rodakos {
namespace {

constexpr size_t kPrimaryLightIndex = 0;

constexpr int64_t PositiveMod(int64_t value, int64_t period) noexcept {
    if (period <= 0) {
        return 0;
    }
    const int64_t rem = value % period;
    return rem < 0 ? rem + period : rem;
}

constexpr uint8_t ScaleChannel(uint8_t base, uint32_t permille) noexcept {
    return static_cast<uint8_t>((static_cast<uint32_t>(base) * permille + 500u) / 1000u);
}

}  // namespace

HeadlessStatusLed::HeadlessStatusLed(LightService& lights, SnapshotSource source)
    : lights_(lights), source_(std::move(source)) {}

void HeadlessStatusLed::SetSnapshotSource(SnapshotSource source) {
    source_ = std::move(source);
}

RgbColor HeadlessStatusLed::RenderPattern(HeadlessLedMode mode, int64_t now_ms) noexcept {
    switch (mode) {
        case HeadlessLedMode::kOnlineHealthy:
            return RgbColor{0, 0, 0};

        case HeadlessLedMode::kUnconfiguredWifi: {
            // 2400 ms smooth blue pulse with a 400 ms dark trough so slow pulsing is unmistakable.
            constexpr int64_t kPeriodMs = 2400;
            constexpr int64_t kActiveMs = 2000;
            constexpr int64_t kHalfActiveMs = kActiveMs / 2;
            const int64_t phase = PositiveMod(now_ms, kPeriodMs);
            if (phase >= kActiveMs) {
                return RgbColor{0, 0, 0};
            }
            const int64_t ramp =
                phase <= kHalfActiveMs ? phase : (kActiveMs - phase);
            const uint32_t permille =
                static_cast<uint32_t>((ramp * 1000) / kHalfActiveMs);
            return RgbColor{0, ScaleChannel(24, permille), ScaleChannel(96, permille)};
        }

        case HeadlessLedMode::kConnecting: {
            constexpr int64_t kPeriodMs = 1000;
            const int64_t phase = PositiveMod(now_ms, kPeriodMs);
            return phase < 500 ? RgbColor{0, 72, 96} : RgbColor{0, 0, 0};
        }

        case HeadlessLedMode::kPairingPending: {
            constexpr int64_t kPeriodMs = 1600;
            const int64_t phase = PositiveMod(now_ms, kPeriodMs);
            const bool blink_on = (phase >= 0 && phase < 200) || (phase >= 400 && phase < 600);
            return blink_on ? RgbColor{128, 64, 0} : RgbColor{0, 0, 0};
        }

        case HeadlessLedMode::kOtaInProgress: {
            constexpr int64_t kPeriodMs = 400;
            const int64_t phase = PositiveMod(now_ms, kPeriodMs);
            return phase < 200 ? RgbColor{84, 0, 128} : RgbColor{0, 0, 0};
        }

        case HeadlessLedMode::kFactoryResetWarning: {
            constexpr int64_t kPeriodMs = 200;
            const int64_t phase = PositiveMod(now_ms, kPeriodMs);
            return phase < 100 ? RgbColor{180, 0, 0} : RgbColor{0, 0, 0};
        }
    }
    return RgbColor{0, 0, 0};
}

void HeadlessStatusLed::Tick(int64_t now_ms) {
    const HeadlessStatusSnapshot snapshot = source_ ? source_() : HeadlessStatusSnapshot{};
    Tick(snapshot, now_ms);
}

void HeadlessStatusLed::Tick(const HeadlessStatusSnapshot& snapshot, int64_t now_ms) {
    const HeadlessLedMode mode = ClassifyMode(snapshot);
    current_mode_ = mode;

    if (!lights_.IsAvailable()) {
        overlay_active_ = false;
        return;
    }

    if (mode == HeadlessLedMode::kOnlineHealthy) {
        if (overlay_active_ || lights_.HasOverlay(kPrimaryLightIndex)) {
            if (lights_.SetOverlay(kPrimaryLightIndex, std::nullopt) == ESP_OK) {
                overlay_active_ = false;
            }
        }
        return;
    }

    const RgbColor color = RenderPattern(mode, now_ms);
    if (overlay_active_ && lights_.HasOverlay(kPrimaryLightIndex) &&
        color.red == last_color_.red &&
        color.green == last_color_.green &&
        color.blue == last_color_.blue) {
        return;
    }

    if (lights_.SetOverlay(kPrimaryLightIndex, color) == ESP_OK) {
        overlay_active_ = true;
        last_color_ = color;
    }
}

}  // namespace rodakos
