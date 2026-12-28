#pragma once

// Absent from ordinary production firmware; compiled only when RODAKOS_RELEASE_TESTS is enabled.
#ifdef RODAKOS_RELEASE_TESTS

#include "phone_os/screen_mirror_codec.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

namespace rodakos {

inline constexpr int64_t kScreenMirrorLeaseTtlUs = 5'000'000;  // 5.0 s hard viewer lease TTL.
inline constexpr int64_t kScreenMirrorFirstFrameTimeoutUs = 1'500'000;
inline constexpr uint32_t kScreenMirrorDefaultFps = 5;
inline constexpr uint32_t kScreenMirrorMinFps = 1;
inline constexpr uint32_t kScreenMirrorMaxFps = 10;
inline constexpr uint32_t kScreenMirrorMinInternalLargestBytes = 8192;

struct ScreenMirrorHeapSnapshot {
    uint32_t internal_free = 0;
    uint32_t internal_largest = 0;
    uint32_t psram_free = 0;
    uint32_t psram_largest = 0;
};

enum class ScreenMirrorCaptureStatus : uint8_t {
    kNotReady = 0,
    kUnchanged = 1,
    kCapturedRawRgb565 = 2,
    kCapturedEncodedPayload = 3,
    kFailed = 4,
};

struct ScreenMirrorSessionGeometry {
    uint16_t width = 0;
    uint16_t height = 0;
    // Maximum payload capacity to allocate. Full-frame PSRAM targets set 0 (meaning full
    // `width * height * 2` raw fallback budget); compact no-PSRAM targets may set a smaller
    // bounded RLE budget so `internal_largest >= 8,192 B` is always preserved.
    size_t max_payload_bytes = 0;
    bool privacy_masked = false;
};

struct ScreenMirrorCaptureResult {
    uint32_t source_sequence = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    ScreenMirrorCodec codec = ScreenMirrorCodec::kRleRgb565;
    // For kCapturedRawRgb565: points either to `payload_dst` or an external read-only span valid
    // for the duration of the capture callback; if `raw_rgb565` is non-null and != `payload_dst`,
    // the controller RLE/Raw encodes directly from `raw_rgb565` into `packet_buf`.
    const uint8_t* raw_rgb565 = nullptr;
    size_t payload_len = 0;
    bool privacy_masked = false;
    const char* failure_reason = nullptr;
};

struct ScreenMirrorDependencies {
    void* context = nullptr;
    int64_t (*now_us)(void* context) = nullptr;
    const char* (*busy_reason)(void* context) = nullptr;
    ScreenMirrorHeapSnapshot (*heap_snapshot)(void* context) = nullptr;
    void* (*alloc_buffer)(void* context, size_t bytes) = nullptr;
    void (*free_buffer)(void* context, void* ptr) = nullptr;
    bool (*start_capture)(void* context,
                          ScreenMirrorSessionGeometry& out_geometry,
                          const char*& out_reason) = nullptr;
    void (*stop_capture)(void* context) = nullptr;
    ScreenMirrorCaptureStatus (*capture_frame)(void* context,
                                               bool force_frame,
                                               uint32_t last_source_sequence,
                                               uint8_t* payload_dst,
                                               size_t payload_capacity,
                                               ScreenMirrorCaptureResult& out_result) = nullptr;
    void (*write_serial)(void* context, const char* data, size_t length) = nullptr;
    void (*wake_pump)(void* context) = nullptr;
};

struct ScreenMirrorStatusSnapshot {
    bool lease_active = false;
    bool snap_pending = false;
    bool capture_started = false;
    uint32_t fps = kScreenMirrorDefaultFps;
    uint16_t width = 0;
    uint16_t height = 0;
    size_t allocated_bytes = 0;
    uint32_t frames_sent = 0;
    uint32_t snaps_sent = 0;
    uint32_t lease_expirations = 0;
    int64_t lease_remaining_ms = 0;
};

class ScreenMirrorDiagnostic {
public:
    explicit ScreenMirrorDiagnostic(ScreenMirrorDependencies dependencies);
    ~ScreenMirrorDiagnostic();

    ScreenMirrorDiagnostic(const ScreenMirrorDiagnostic&) = delete;
    ScreenMirrorDiagnostic& operator=(const ScreenMirrorDiagnostic&) = delete;

    // Called on the serial console task. Returns true if `line` is a `screen_mirror` command.
    bool HandleSerialLine(std::string_view line);

    // Called on the permanent `app_main` loop outside all UI and serial locks.
    void Pump();

    // Recommended maximum sleep interval (ms) for `app_main` before the next `Pump()`.
    // Returns 1000 when idle so idle power and wakeups remain completely unchanged.
    uint32_t RecommendedWaitMs() const;

    ScreenMirrorStatusSnapshot GetStatusSnapshot() const;
    size_t allocated_bytes() const;
    bool IsLeaseActive() const;

private:
    enum class EmitOutcome : uint8_t { kQueued, kWaiting, kFailed };

    bool EnsureSessionOpen(int64_t now_us, const char*& out_reason);
    void ReleaseSessionResources();
    bool ExpireLease(int64_t now_us);
    void ExpireSnap(int64_t now_us);
    void PumpTransmission();
    EmitOutcome PrepareFrame(int64_t now_us, bool is_single_snap, bool force_frame);
    void WriteControlJson(const char* json_line) const;
    void EmitStatusLine(const char* event_name, const char* reason = nullptr) const;
    int64_t NowUs() const;

    ScreenMirrorDependencies deps_;
    mutable std::mutex mutex_;

    // Cross-thread command mailbox (serial task -> Pump task).
    bool cmd_stop_ = false;
    bool cmd_lease_renew_ = false;
    bool cmd_lease_explicit_start_ = false;
    uint32_t cmd_requested_fps_ = kScreenMirrorDefaultFps;
    int64_t cmd_renew_at_us_ = 0;
    bool cmd_snap_ = false;
    int64_t cmd_snap_at_us_ = 0;
    bool cmd_status_ = false;

    // Pump-owned session state (mutated only in Pump / destructor, mirrored under mutex_ for status).
    bool lease_active_ = false;
    bool snap_active_ = false;
    bool force_next_lease_frame_ = false;
    bool capture_started_ = false;
    uint32_t fps_ = kScreenMirrorDefaultFps;
    int64_t lease_renewed_at_us_ = 0;
    int64_t wait_first_frame_since_us_ = 0;
    int64_t last_frame_sent_at_us_ = -1;
    uint32_t last_source_sequence_ = 0;
    uint32_t next_wire_seq_ = 0;

    ScreenMirrorSessionGeometry geometry_{};
    uint8_t* packet_buffer_ = nullptr;
    size_t packet_capacity_ = 0;
    char* wire_buffer_ = nullptr;
    size_t wire_capacity_ = 0;
    size_t wire_length_ = 0;
    size_t wire_offset_ = 0;
    bool wire_snap_ = false;
    int64_t snap_requested_at_us_ = 0;
    size_t allocated_bytes_ = 0;

    uint32_t frames_sent_ = 0;
    uint32_t snaps_sent_ = 0;
    uint32_t lease_expirations_ = 0;
};

}  // namespace rodakos

#endif  // RODAKOS_RELEASE_TESTS
