#pragma once

// Test TUs include this header under `#define private public` with only these
// standard headers pre-included; adding <algorithm> or <optional> here breaks them.
#include <cstdint>

namespace rodakos {

// 2 s doubling to 60 s, shared by first connection and client replacement.
class MqttRetryBackoff {
public:
    static constexpr int kInitialMs = 2 * 1000;
    static constexpr int kMaxMs = 60 * 1000;

    MqttRetryBackoff() = default;
    MqttRetryBackoff(const MqttRetryBackoff&) = delete;
    MqttRetryBackoff& operator=(const MqttRetryBackoff&) = delete;
    MqttRetryBackoff(MqttRetryBackoff&&) = delete;
    MqttRetryBackoff& operator=(MqttRetryBackoff&&) = delete;

    int delay_ms() const { return delay_ms_; }
    void Advance() { delay_ms_ = delay_ms_ < kMaxMs / 2 ? delay_ms_ * 2 : kMaxMs; }
    void Reset() { delay_ms_ = kInitialMs; }

private:
    int delay_ms_ = kInitialMs;
};

// Worker-task state for credential recovery. Only the MQTT worker and Stop()
// after the worker has exited touch it, so it needs no lock.
class MqttCredentialRefreshBackoff {
public:
    enum class VoiceEdge { kUnchanged, kDeferred, kResumed };

    MqttCredentialRefreshBackoff() = default;
    MqttCredentialRefreshBackoff(const MqttCredentialRefreshBackoff&) = delete;
    MqttCredentialRefreshBackoff& operator=(const MqttCredentialRefreshBackoff&) = delete;
    MqttCredentialRefreshBackoff(MqttCredentialRefreshBackoff&&) = delete;
    MqttCredentialRefreshBackoff& operator=(MqttCredentialRefreshBackoff&&) = delete;

    // Reports only transitions so the caller logs once per voice session.
    VoiceEdge UpdateVoiceActive(bool voice_active) {
        const VoiceEdge edge = voice_active == deferred_for_voice_ ? VoiceEdge::kUnchanged
            : voice_active ? VoiceEdge::kDeferred : VoiceEdge::kResumed;
        deferred_for_voice_ = voice_active;
        return edge;
    }
    bool deferred_for_voice() const { return deferred_for_voice_; }
    // Recovery that disappeared during voice must not report a resume, and the
    // next voice session must still report its own deferral.
    void ClearVoiceDeferral() { deferred_for_voice_ = false; }

    // Returns the delay applied to this retry; the next one doubles.
    int ScheduleReplacementRetry(int64_t now_ms) {
        const int delay_ms = replacement_retry_.delay_ms();
        replacement_retry_at_ms_ = now_ms + delay_ms;
        replacement_retry_.Advance();
        return delay_ms;
    }
    bool ReplacementRetryDue(int64_t now_ms) const { return now_ms >= replacement_retry_at_ms_; }
    int next_replacement_delay_ms() const { return replacement_retry_.delay_ms(); }
    void ResetReplacementRetry() {
        replacement_retry_at_ms_ = 0;
        replacement_retry_.Reset();
    }

    void MarkRestartPending() { restart_pending_ = true; }
    bool restart_pending() const { return restart_pending_; }

    void Reset() {
        ResetReplacementRetry();
        restart_pending_ = false;
        deferred_for_voice_ = false;
    }

private:
    int64_t replacement_retry_at_ms_ = 0;
    MqttRetryBackoff replacement_retry_;
    bool restart_pending_ = false;
    bool deferred_for_voice_ = false;
};

// Station route observed through GOT_IP. Guarded by the service's MQTT state
// lock. The generation only grows, so a refresh that captured an older value
// can tell that a newer route arrived while it ran.
class MqttNetworkRouteState {
public:
    enum class Observation { kSameRoute, kFirstRoute, kChangedRoute };

    MqttNetworkRouteState() = default;
    MqttNetworkRouteState(const MqttNetworkRouteState&) = delete;
    MqttNetworkRouteState& operator=(const MqttNetworkRouteState&) = delete;
    MqttNetworkRouteState(MqttNetworkRouteState&&) = delete;
    MqttNetworkRouteState& operator=(MqttNetworkRouteState&&) = delete;

    // A GOT_IP callback registered before this read may already own a newer baseline.
    void SeedBaseline(uint32_t address, uint32_t netmask, uint32_t gateway) {
        if (valid_) return;
        Record(address, netmask, gateway);
    }

    Observation Observe(uint32_t address, uint32_t netmask, uint32_t gateway) {
        if (valid_ && address_ == address && netmask_ == netmask && gateway_ == gateway) {
            return Observation::kSameRoute;
        }
        const bool had_route = valid_;
        Record(address, netmask, gateway);
        ++generation_;
        return had_route ? Observation::kChangedRoute : Observation::kFirstRoute;
    }

    void ScheduleRefresh() { refresh_scheduled_ = true; }
    bool refresh_scheduled() const { return refresh_scheduled_; }
    uint64_t generation() const { return generation_; }
    bool IsCurrent(uint64_t generation) const { return generation == generation_; }

    // Samples the route a connection attempt will authenticate against.
    bool CaptureRefresh(uint64_t& generation) {
        generation = generation_;
        if (refresh_scheduled_) refresh_generation_ = generation_;
        return refresh_scheduled_;
    }

    bool RefreshSuperseded() const {
        return refresh_scheduled_ && refresh_generation_ != generation_;
    }

    // Returns whether a newer route still needs its own refresh.
    bool CompleteRefresh() {
        if (RefreshSuperseded()) return true;
        CancelRefresh();
        return false;
    }

    void CancelRefresh() {
        refresh_scheduled_ = false;
        refresh_generation_ = 0;
    }

    // The generation keeps growing so an attempt from before Stop() never matches.
    void Reset() {
        CancelRefresh();
        valid_ = false;
        address_ = 0;
        netmask_ = 0;
        gateway_ = 0;
        ++generation_;
    }

    bool valid() const { return valid_; }
    uint32_t address() const { return address_; }

private:
    void Record(uint32_t address, uint32_t netmask, uint32_t gateway) {
        address_ = address;
        netmask_ = netmask;
        gateway_ = gateway;
        valid_ = true;
    }

    bool refresh_scheduled_ = false;
    bool valid_ = false;
    uint32_t address_ = 0;
    uint32_t netmask_ = 0;
    uint32_t gateway_ = 0;
    uint64_t generation_ = 0;
    uint64_t refresh_generation_ = 0;
};

}  // namespace rodakos
