#pragma once

#include <cstdint>

#include "esp_peer_default.h"

namespace rodakos {

constexpr uint8_t kWebRtcPeerMaxCandidates = 32;
// Outgoing data channels carry latest-only 320x240 JPEGs (~10-35 KiB/frame); 160 KiB holds
// multiple frames above the SDK's 100 KiB default while leaving PSRAM for concurrent Camera
// preview and shutter capture during remote control.
constexpr uint32_t kWebRtcDataChannelSendCacheBytes = 160 * 1024;
// Incoming data channels only receive small JSON touch/shortcut control messages (~100 B each).
constexpr uint32_t kWebRtcDataChannelRecvCacheBytes = 64 * 1024;

inline esp_peer_default_cfg_t MakeWebRtcPeerDefaultConfig() {
    esp_peer_default_cfg_t config{};
    // The pinned S3 library uses 10 for zero, despite the header's default-16
    // comment. Its public field controls both local and remote candidate tables.
    config.max_candidates = kWebRtcPeerMaxCandidates;
    // Keep the API lock responsive while the JPEG sender waits for SCTP space.
    config.agent_recv_timeout = 50;
    config.data_ch_cfg.send_cache_size = kWebRtcDataChannelSendCacheBytes;
    config.data_ch_cfg.recv_cache_size = kWebRtcDataChannelRecvCacheBytes;
    return config;
}

}  // namespace rodakos
