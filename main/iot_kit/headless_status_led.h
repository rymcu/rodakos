#pragma once

#include "phone_os/light_service.h"

#include <cstdint>
#include <functional>

namespace rodakos {

enum class HeadlessLedMode : uint8_t {
    kOnlineHealthy = 0,
    kUnconfiguredWifi,
    kConnecting,
    kPairingPending,
    kOtaInProgress,
    kFactoryResetWarning,
};

struct HeadlessStatusSnapshot {
    bool has_wifi_credentials = false;
    bool wifi_connected = false;
    bool mqtt_connected = false;
    bool pairing_pending = false;
    bool ota_busy = false;
    bool factory_reset_warning = false;
};

// Drives LightService::SetOverlay(0, ...) for screenless boards' onboard WS2812 RGB LED.
// Clears the overlay once online & healthy so user MQTT light.patch state shows uninterrupted.
class HeadlessStatusLed {
public:
    using SnapshotSource = std::function<HeadlessStatusSnapshot()>;

    explicit HeadlessStatusLed(LightService& lights, SnapshotSource source = {});

    void SetSnapshotSource(SnapshotSource source);

    void Tick(int64_t now_ms);
    void Tick(const HeadlessStatusSnapshot& snapshot, int64_t now_ms);

    HeadlessLedMode current_mode() const noexcept { return current_mode_; }
    bool overlay_active() const noexcept { return overlay_active_; }

    static constexpr HeadlessLedMode ClassifyMode(
        const HeadlessStatusSnapshot& snapshot) noexcept {
        if (snapshot.factory_reset_warning) {
            return HeadlessLedMode::kFactoryResetWarning;
        }
        if (snapshot.ota_busy) {
            return HeadlessLedMode::kOtaInProgress;
        }
        if (snapshot.wifi_connected && snapshot.mqtt_connected) {
            return HeadlessLedMode::kOnlineHealthy;
        }
        if (!snapshot.has_wifi_credentials && !snapshot.wifi_connected) {
            return HeadlessLedMode::kUnconfiguredWifi;
        }
        if (snapshot.pairing_pending) {
            return HeadlessLedMode::kPairingPending;
        }
        return HeadlessLedMode::kConnecting;
    }

    static RgbColor RenderPattern(HeadlessLedMode mode, int64_t now_ms) noexcept;

private:
    LightService& lights_;
    SnapshotSource source_;
    HeadlessLedMode current_mode_ = HeadlessLedMode::kUnconfiguredWifi;
    bool overlay_active_ = false;
    RgbColor last_color_{};
};

}  // namespace rodakos
