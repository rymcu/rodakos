#pragma once

#include "phone_os/cloud_diagnostic.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <type_traits>

namespace rodakos {

struct VoiceStartupMilestones {
    enum Stage : uint8_t {
        kAccepted, kCaptureReady, kCredentialReady, kTransportConnected,
        kSessionReady, kFirstAudioRx, kFirstCodecWrite, kCount
    };
    static constexpr uint32_t kMissing = UINT32_MAX;

    int64_t accepted_us = 0;
    uint32_t generation = 0;
    uint32_t transport_generation = 0;
    std::array<uint32_t, kCount> ms;
    VoiceCredentialPath credential_path = VoiceCredentialPath::kUnknown;

    VoiceStartupMilestones() { ms.fill(kMissing); }

    void Begin(uint32_t interaction, int64_t now_us) {
        *this = {};
        generation = interaction;
        accepted_us = now_us;
        ms[kAccepted] = 0;
    }

    // Reconnect reuses capture and the credential snapshot, but never a previous reply.
    void BeginConnection(uint32_t connection, int64_t now_us) {
        transport_generation = connection;
        std::fill(ms.begin() + kTransportConnected, ms.end(), kMissing);
        Mark(kTransportConnected, now_us);
    }

    void Mark(Stage stage, int64_t now_us) {
        if (!generation || ms[stage] != kMissing || now_us < accepted_us) return;
        const int64_t elapsed = (now_us - accepted_us) / 1000;
        ms[stage] = static_cast<uint32_t>(std::min<int64_t>(elapsed, kMissing - 1));
    }
};
static_assert(std::is_trivially_copyable_v<VoiceStartupMilestones>);

}  // namespace rodakos
