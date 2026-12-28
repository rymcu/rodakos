#include "phone_os/screen_mirror_diagnostic.h"

#ifdef RODAKOS_RELEASE_TESTS

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <inttypes.h>

namespace rodakos {
namespace {

constexpr std::string_view kCommandPrefix = "RODAK_RELEASE_TEST_V1 screen_mirror";
constexpr int64_t kWriteBudgetUs = 6'000;
constexpr size_t kMaxChunksPerPump = 8;

bool StartsWith(std::string_view value, std::string_view prefix) noexcept {
    return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
}

std::string_view TrimSpaces(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

bool ParseFpsArg(std::string_view arg, uint32_t& out_fps) noexcept {
    arg = TrimSpaces(arg);
    if (arg.empty()) {
        out_fps = kScreenMirrorDefaultFps;
        return true;
    }
    if (StartsWith(arg, "fps=")) {
        arg.remove_prefix(4);
    }
    if (arg.empty() || arg.size() > 2) {
        return false;
    }
    uint32_t value = 0;
    for (const char ch : arg) {
        if (ch < '0' || ch > '9') return false;
        value = value * 10u + static_cast<uint32_t>(ch - '0');
    }
    if (value < kScreenMirrorMinFps || value > kScreenMirrorMaxFps) {
        return false;
    }
    out_fps = value;
    return true;
}

}  // namespace

ScreenMirrorDiagnostic::ScreenMirrorDiagnostic(ScreenMirrorDependencies dependencies)
    : deps_(dependencies) {}

ScreenMirrorDiagnostic::~ScreenMirrorDiagnostic() {
    ReleaseSessionResources();
}

int64_t ScreenMirrorDiagnostic::NowUs() const {
    return deps_.now_us != nullptr ? deps_.now_us(deps_.context) : 0;
}

void ScreenMirrorDiagnostic::WriteControlJson(const char* json_line) const {
    if (deps_.write_serial == nullptr || json_line == nullptr) return;
    deps_.write_serial(deps_.context, json_line, std::strlen(json_line));
}

void ScreenMirrorDiagnostic::EmitStatusLine(const char* event_name, const char* reason) const {
    const ScreenMirrorHeapSnapshot heap =
        deps_.heap_snapshot != nullptr ? deps_.heap_snapshot(deps_.context)
                                       : ScreenMirrorHeapSnapshot{};
    const ScreenMirrorStatusSnapshot snap = GetStatusSnapshot();
    char line[384]{};
    const int len = std::snprintf(
        line, sizeof(line),
        "RODAK_SCREEN_MIRROR_CTL {\"event\":\"%s\",\"reason\":\"%s\",\"leased\":%s,"
        "\"snap_pending\":%s,\"fps\":%" PRIu32 ",\"width\":%u,\"height\":%u,"
        "\"ttl_ms\":%" PRId64 ",\"lease_remaining_ms\":%" PRId64 ","
        "\"allocated_bytes\":%zu,\"frames_sent\":%" PRIu32 ",\"snaps_sent\":%" PRIu32 ","
        "\"lease_expirations\":%" PRIu32 ",\"internal_free\":%" PRIu32 ","
        "\"internal_largest\":%" PRIu32 ",\"psram_free\":%" PRIu32 ",\"psram_largest\":%" PRIu32 "}\n",
        event_name != nullptr ? event_name : "status",
        reason != nullptr ? reason : "none",
        snap.lease_active ? "true" : "false",
        snap.snap_pending ? "true" : "false",
        snap.fps,
        static_cast<unsigned>(snap.width),
        static_cast<unsigned>(snap.height),
        static_cast<int64_t>(kScreenMirrorLeaseTtlUs / 1000),
        snap.lease_remaining_ms,
        snap.allocated_bytes,
        snap.frames_sent,
        snap.snaps_sent,
        snap.lease_expirations,
        heap.internal_free,
        heap.internal_largest,
        heap.psram_free,
        heap.psram_largest);
    if (len > 0) {
        const size_t safe_len = std::min(static_cast<size_t>(len), sizeof(line) - 1u);
        line[safe_len] = '\0';
        WriteControlJson(line);
    }
}

bool ScreenMirrorDiagnostic::HandleSerialLine(std::string_view line) {
    if (!StartsWith(line, kCommandPrefix)) {
        return false;
    }
    std::string_view rest = line.substr(kCommandPrefix.size());
    if (!rest.empty() && rest.front() != ' ' && rest.front() != '\t') {
        return false;
    }
    rest = TrimSpaces(rest);
    if (rest.empty()) {
        EmitStatusLine("rejected", "missing_subcommand");
        return true;
    }

    const size_t split = rest.find_first_of(" \t");
    const std::string_view verb = split == std::string_view::npos ? rest : rest.substr(0, split);
    const std::string_view args =
        split == std::string_view::npos ? std::string_view{} : TrimSpaces(rest.substr(split + 1));

    bool wake = false;
    if (verb == "start" || verb == "heartbeat" || verb == "renew" || verb == "ping") {
        uint32_t fps = kScreenMirrorDefaultFps;
        const bool has_fps_arg = !args.empty();
        if (has_fps_arg && !ParseFpsArg(args, fps)) {
            EmitStatusLine("rejected", "invalid_fps");
            return true;
        }
        const int64_t now = NowUs();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cmd_stop_ = false;
            cmd_lease_renew_ = true;
            if (verb == "start") {
                cmd_lease_explicit_start_ = true;
                cmd_requested_fps_ = fps;
            } else if (has_fps_arg) {
                cmd_requested_fps_ = fps;
            } else if (!lease_active_ && !cmd_lease_explicit_start_) {
                cmd_requested_fps_ = fps_;
            }
            cmd_renew_at_us_ = now;
        }
        wake = true;
    } else if (verb == "snap") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cmd_snap_ = true;
            cmd_snap_at_us_ = NowUs();
        }
        wake = true;
    } else if (verb == "stop") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cmd_lease_renew_ = false;
            cmd_lease_explicit_start_ = false;
            cmd_snap_ = false;
            cmd_stop_ = true;
        }
        wake = true;
    } else if (verb == "status") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cmd_status_ = true;
        }
        wake = true;
    } else {
        EmitStatusLine("rejected", "unknown_subcommand");
        return true;
    }

    if (wake && deps_.wake_pump != nullptr) {
        deps_.wake_pump(deps_.context);
    }
    return true;
}

bool ScreenMirrorDiagnostic::EnsureSessionOpen(int64_t now_us, const char*& out_reason) {
    out_reason = nullptr;
    if (deps_.write_serial == nullptr || deps_.alloc_buffer == nullptr || deps_.free_buffer == nullptr ||
        deps_.start_capture == nullptr || deps_.stop_capture == nullptr ||
        deps_.capture_frame == nullptr) {
        out_reason = "unavailable";
        return false;
    }

    if (capture_started_ && packet_buffer_ != nullptr && wire_buffer_ != nullptr) {
        return true;
    }

    if (deps_.busy_reason != nullptr) {
        if (const char* busy = deps_.busy_reason(deps_.context); busy != nullptr) {
            out_reason = busy;
            return false;
        }
    }

    if (deps_.heap_snapshot != nullptr) {
        const ScreenMirrorHeapSnapshot before_heap = deps_.heap_snapshot(deps_.context);
        if (before_heap.internal_largest < kScreenMirrorMinInternalLargestBytes) {
            out_reason = "low_internal_sram";
            return false;
        }
    }

    ScreenMirrorSessionGeometry geom{};
    const char* start_reason = nullptr;
    if (!deps_.start_capture(deps_.context, geom, start_reason)) {
        out_reason = start_reason != nullptr ? start_reason : "capture_start_failed";
        return false;
    }
    capture_started_ = true;

    const size_t full_raw_bytes = static_cast<size_t>(geom.width) * geom.height * 2u;
    const size_t payload_budget =
        (geom.max_payload_bytes > 0 && geom.max_payload_bytes < full_raw_bytes)
            ? geom.max_payload_bytes
            : full_raw_bytes;
    if (geom.width == 0 || geom.height == 0 ||
        geom.width > kScreenMirrorMaxDimension || geom.height > kScreenMirrorMaxDimension ||
        payload_budget == 0) {
        ReleaseSessionResources();
        out_reason = "invalid_geometry";
        return false;
    }

    const size_t pkt_cap = kScreenMirrorFramingBytes + payload_budget;
    const size_t wire_cap = MaxScreenMirrorWireBytes(pkt_cap);
    auto* pkt_buf = static_cast<uint8_t*>(deps_.alloc_buffer(deps_.context, pkt_cap));
    auto* wire_buf = pkt_buf != nullptr
                         ? static_cast<char*>(deps_.alloc_buffer(deps_.context, wire_cap))
                         : nullptr;
    if (pkt_buf == nullptr || wire_buf == nullptr) {
        if (pkt_buf != nullptr) deps_.free_buffer(deps_.context, pkt_buf);
        if (wire_buf != nullptr) deps_.free_buffer(deps_.context, wire_buf);
        ReleaseSessionResources();
        out_reason = "psram_alloc_failed";
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        geometry_ = geom;
        packet_buffer_ = pkt_buf;
        packet_capacity_ = pkt_cap;
        wire_buffer_ = wire_buf;
        wire_capacity_ = wire_cap;
        allocated_bytes_ = pkt_cap + wire_cap;
    }

    // Re-check internal SRAM floor after allocation (guards non-PSRAM fallback targets).
    if (deps_.heap_snapshot != nullptr) {
        const ScreenMirrorHeapSnapshot after_heap = deps_.heap_snapshot(deps_.context);
        if (after_heap.internal_largest < kScreenMirrorMinInternalLargestBytes) {
            ReleaseSessionResources();
            out_reason = "low_internal_sram";
            return false;
        }
    }

    wait_first_frame_since_us_ = now_us;
    last_source_sequence_ = 0;
    last_frame_sent_at_us_ = -1;
    return true;
}

void ScreenMirrorDiagnostic::ReleaseSessionResources() {
    uint8_t* pkt_to_free = nullptr;
    char* wire_to_free = nullptr;
    const bool should_stop_capture = capture_started_;
    capture_started_ = false;
    wire_length_ = 0;
    wire_offset_ = 0;
    wait_first_frame_since_us_ = 0;
    last_source_sequence_ = 0;
    last_frame_sent_at_us_ = -1;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        pkt_to_free = packet_buffer_;
        wire_to_free = wire_buffer_;
        packet_buffer_ = nullptr;
        packet_capacity_ = 0;
        wire_buffer_ = nullptr;
        wire_capacity_ = 0;
        allocated_bytes_ = 0;
        geometry_ = {};
    }

    if (should_stop_capture && deps_.stop_capture != nullptr) {
        deps_.stop_capture(deps_.context);
    }
    if (wire_to_free != nullptr && deps_.free_buffer != nullptr) {
        deps_.free_buffer(deps_.context, wire_to_free);
    }
    if (pkt_to_free != nullptr && deps_.free_buffer != nullptr) {
        deps_.free_buffer(deps_.context, pkt_to_free);
    }
}

ScreenMirrorDiagnostic::EmitOutcome ScreenMirrorDiagnostic::PrepareFrame(
    int64_t now_us, bool is_single_snap, bool force_frame) {
    if (!capture_started_ || packet_buffer_ == nullptr || wire_buffer_ == nullptr ||
        packet_capacity_ <= kScreenMirrorFramingBytes) {
        if (is_single_snap) {
            EmitStatusLine("snap_failed", "unavailable");
        }
        return EmitOutcome::kFailed;
    }

    uint8_t* payload_dst = packet_buffer_ + kScreenMirrorHeaderBytes;
    const size_t payload_cap = packet_capacity_ - kScreenMirrorFramingBytes;
    ScreenMirrorCaptureResult cap_res{};
    const ScreenMirrorCaptureStatus status = deps_.capture_frame(
        deps_.context, force_frame, last_source_sequence_, payload_dst, payload_cap, cap_res);

    if (status == ScreenMirrorCaptureStatus::kNotReady) {
        if (wait_first_frame_since_us_ == 0) {
            wait_first_frame_since_us_ = now_us;
        }
        return EmitOutcome::kWaiting;
    }
    if (status == ScreenMirrorCaptureStatus::kUnchanged) {
        return EmitOutcome::kWaiting;
    }
    if (status == ScreenMirrorCaptureStatus::kFailed) {
        if (is_single_snap) {
            EmitStatusLine("snap_failed",
                           cap_res.failure_reason != nullptr ? cap_res.failure_reason
                                                             : "capture_failed");
        }
        return EmitOutcome::kFailed;
    }

    const uint16_t width = cap_res.width != 0 ? cap_res.width : geometry_.width;
    const uint16_t height = cap_res.height != 0 ? cap_res.height : geometry_.height;
    uint16_t flags = (cap_res.privacy_masked || geometry_.privacy_masked)
                         ? kScreenMirrorFlagPrivacyMasked
                         : kScreenMirrorFlagNone;
    if (is_single_snap) {
        flags = static_cast<uint16_t>(flags | kScreenMirrorFlagSingleSnap);
    }

    const uint32_t seq = ++next_wire_seq_;
    size_t packet_len = 0;

    if (status == ScreenMirrorCaptureStatus::kCapturedRawRgb565) {
        const size_t raw_bytes = static_cast<size_t>(width) * height * 2u;
        if (cap_res.payload_len != raw_bytes) {
            if (is_single_snap) {
                EmitStatusLine("snap_failed", "invalid_payload_len");
            }
            return EmitOutcome::kFailed;
        }
        if (cap_res.raw_rgb565 != nullptr && cap_res.raw_rgb565 != payload_dst) {
            packet_len = EncodeScreenMirrorBinaryPacket(
                seq, width, height, flags, cap_res.raw_rgb565, raw_bytes,
                packet_buffer_, packet_capacity_);
        } else {
            // Raw pixels were placed into `payload_dst` in-place; try RLE only if a separate raw
            // span wasn't used, otherwise finalize as kRawRgb565Le directly.
            packet_len = FinalizeScreenMirrorBinaryPacketInPlace(
                seq, width, height, ScreenMirrorCodec::kRawRgb565Le, flags, raw_bytes,
                packet_buffer_, packet_capacity_);
        }
    } else if (status == ScreenMirrorCaptureStatus::kCapturedEncodedPayload) {
        packet_len = FinalizeScreenMirrorBinaryPacketInPlace(
            seq, width, height, cap_res.codec, flags, cap_res.payload_len,
            packet_buffer_, packet_capacity_);
    }

    if (packet_len == 0) {
        if (is_single_snap) {
            EmitStatusLine("snap_failed", "encode_failed");
        }
        return EmitOutcome::kFailed;
    }

    const size_t wire_len = FormatScreenMirrorBase64Chunks(
        seq, packet_buffer_, packet_len, wire_buffer_, wire_capacity_);
    if (wire_len == 0) {
        if (is_single_snap) {
            EmitStatusLine("snap_failed", "wire_format_failed");
        }
        return EmitOutcome::kFailed;
    }

    wire_length_ = wire_len;
    wire_offset_ = 0;
    wire_snap_ = is_single_snap;
    wait_first_frame_since_us_ = 0;
    force_next_lease_frame_ = false;
    if (cap_res.source_sequence != 0) {
        last_source_sequence_ = cap_res.source_sequence;
    }
    return EmitOutcome::kQueued;
}

bool ScreenMirrorDiagnostic::ExpireLease(int64_t now_us) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!lease_active_ || now_us - lease_renewed_at_us_ <= kScreenMirrorLeaseTtlUs ||
            (cmd_lease_renew_ && now_us - cmd_renew_at_us_ <= kScreenMirrorLeaseTtlUs)) {
            return false;
        }
        lease_active_ = false;
        ++lease_expirations_;
    }
    force_next_lease_frame_ = false;
    if (!wire_snap_) wire_length_ = 0;
    if (!snap_active_) ReleaseSessionResources();
    EmitStatusLine("expired", "lease_timeout");
    return true;
}

void ScreenMirrorDiagnostic::ExpireSnap(int64_t now_us) {
    // Queueing behind a slow preview consumes the same deadline as the snap itself.
    if (!snap_active_ || now_us - snap_requested_at_us_ <= kScreenMirrorLeaseTtlUs) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        snap_active_ = false;
    }
    if (wire_snap_) wire_length_ = 0;
    if (!lease_active_) ReleaseSessionResources();
    EmitStatusLine("snap_failed", "write_timeout");
}

void ScreenMirrorDiagnostic::PumpTransmission() {
    // Keep a complete chunk line atomic with respect to console logs. Never wait for
    // the entire frame on app_main, which also services OTA and the compact display.
    const int64_t start = NowUs();
    for (size_t chunk = 0; chunk < kMaxChunksPerPump; ++chunk) {
        const int64_t now = NowUs();
        ExpireLease(now);
        ExpireSnap(now);
        if (wire_length_ == 0) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (cmd_stop_ || cmd_lease_renew_) return;
        }
        if (now - start >= kWriteBudgetUs) return;
        const char* begin = wire_buffer_ + wire_offset_;
        const char* end = wire_buffer_ + wire_length_;
        const char* newline = std::find(begin, end, '\n');
        const size_t length = static_cast<size_t>(newline - begin) + (newline != end);
        deps_.write_serial(deps_.context, begin, length);
        wire_offset_ += length;
        if (wire_offset_ == wire_length_) {
            wire_length_ = 0;
            last_frame_sent_at_us_ = NowUs();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++frames_sent_;
                if (wire_snap_) {
                    ++snaps_sent_;
                    snap_active_ = false;
                }
            }
            if (!lease_active_) ReleaseSessionResources();
            break;
        }
    }
    const int64_t now = NowUs();
    ExpireLease(now);
    ExpireSnap(now);
}

void ScreenMirrorDiagnostic::Pump() {
    const int64_t now_us = NowUs();

    bool do_stop = false;
    bool do_lease_renew = false;
    bool explicit_start = false;
    uint32_t requested_fps = kScreenMirrorDefaultFps;
    int64_t renew_at_us = now_us;
    bool do_snap = false;
    int64_t snap_at_us = 0;
    bool do_status = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        do_stop = cmd_stop_;
        cmd_stop_ = false;
        do_lease_renew = cmd_lease_renew_;
        cmd_lease_renew_ = false;
        explicit_start = cmd_lease_explicit_start_;
        cmd_lease_explicit_start_ = false;
        requested_fps = cmd_requested_fps_;
        renew_at_us = cmd_renew_at_us_;
        do_snap = cmd_snap_;
        snap_at_us = cmd_snap_at_us_;
        cmd_snap_ = false;
        do_status = cmd_status_;
        cmd_status_ = false;
    }

    if (do_stop) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lease_active_ = false;
            snap_active_ = false;
        }
        force_next_lease_frame_ = false;
        ReleaseSessionResources();
        EmitStatusLine("stopped", "user_stop");
    }

    // The serial task timestamps receipt. A delayed pump must never revive a stale viewer.
    if (do_lease_renew && now_us - renew_at_us > kScreenMirrorLeaseTtlUs) {
        do_lease_renew = false;
        if (!ExpireLease(now_us)) EmitStatusLine("rejected", "stale_lease");
    } else if (!do_lease_renew) {
        ExpireLease(now_us);
    }

    if (do_lease_renew) {
        const char* fail_reason = nullptr;
        if (!EnsureSessionOpen(now_us, fail_reason)) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                lease_active_ = false;
            }
            if (!snap_active_) {
                ReleaseSessionResources();
            }
            EmitStatusLine("rejected", fail_reason != nullptr ? fail_reason : "open_failed");
        } else {
            bool was_active = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                was_active = lease_active_;
                lease_active_ = true;
                fps_ = requested_fps;
                lease_renewed_at_us_ = renew_at_us;
            }
            if (!was_active || explicit_start) {
                force_next_lease_frame_ = true;
                EmitStatusLine("lease_started", "ok");
            }
        }
    }

    if (do_snap && !snap_active_) {
        std::lock_guard<std::mutex> lock(mutex_);
        snap_active_ = true;
        snap_requested_at_us_ = snap_at_us;
    }
    ExpireSnap(NowUs());

    // A snap queued behind a streaming frame must not overwrite its unsent suffix.
    if (wire_length_ == 0 && (snap_active_ || lease_active_)) {
        const bool snap = snap_active_;
        const int64_t interval_us = 1'000'000LL / fps_;
        const bool due = snap || force_next_lease_frame_ || last_frame_sent_at_us_ < 0 ||
                         now_us - last_frame_sent_at_us_ >= interval_us;
        const char* fail_reason = nullptr;
        if (due && !EnsureSessionOpen(now_us, fail_reason)) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                snap_active_ = false;
                lease_active_ = false;
            }
            ReleaseSessionResources();
            EmitStatusLine("rejected", fail_reason != nullptr ? fail_reason : "open_failed");
        } else if (due) {
            const auto outcome = PrepareFrame(now_us, snap, snap || force_next_lease_frame_);
            const bool timed_out = wait_first_frame_since_us_ > 0 &&
                NowUs() - wait_first_frame_since_us_ > kScreenMirrorFirstFrameTimeoutUs;
            if (outcome == EmitOutcome::kFailed || timed_out) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (snap) snap_active_ = false;
                    else lease_active_ = false;
                }
                if (!lease_active_) ReleaseSessionResources();
                if (outcome != EmitOutcome::kFailed || !snap) {
                    EmitStatusLine(snap ? "snap_failed" : "expired",
                                   timed_out ? "first_frame_timeout" : "capture_failed");
                }
            }
        }
    }
    if (wire_length_ != 0) PumpTransmission();

    if (do_status) {
        EmitStatusLine("status", "ok");
    }
}

uint32_t ScreenMirrorDiagnostic::RecommendedWaitMs() const {
    const int64_t now_us = NowUs();
    std::lock_guard<std::mutex> lock(mutex_);
    if (wire_length_ != 0 || cmd_stop_ || cmd_lease_renew_ || cmd_snap_ || cmd_status_) {
        return 1;
    }
    if (!lease_active_ && !snap_active_) {
        return 1000;
    }
    if (snap_active_ || wait_first_frame_since_us_ > 0 || force_next_lease_frame_) {
        return 20;
    }
    const int64_t frame_interval_ms =
        1000LL / static_cast<int64_t>(std::max<uint32_t>(1u, fps_));
    const int64_t expiry_deadline_us = lease_renewed_at_us_ + kScreenMirrorLeaseTtlUs + 1000;
    const int64_t until_expiry_ms =
        expiry_deadline_us > now_us ? (expiry_deadline_us - now_us + 999) / 1000 : 1;
    const int64_t wait_ms = std::clamp<int64_t>(
        std::min(frame_interval_ms, until_expiry_ms), 10, 250);
    return static_cast<uint32_t>(wait_ms);
}

ScreenMirrorStatusSnapshot ScreenMirrorDiagnostic::GetStatusSnapshot() const {
    const int64_t now_us = NowUs();
    std::lock_guard<std::mutex> lock(mutex_);
    int64_t rem_ms = 0;
    if (lease_active_) {
        const int64_t rem_us = (lease_renewed_at_us_ + kScreenMirrorLeaseTtlUs) - now_us;
        rem_ms = rem_us > 0 ? rem_us / 1000 : 0;
    }
    return ScreenMirrorStatusSnapshot{
        .lease_active = lease_active_,
        .snap_pending = snap_active_ || cmd_snap_,
        .capture_started = packet_buffer_ != nullptr,
        .fps = fps_,
        .width = geometry_.width,
        .height = geometry_.height,
        .allocated_bytes = allocated_bytes_,
        .frames_sent = frames_sent_,
        .snaps_sent = snaps_sent_,
        .lease_expirations = lease_expirations_,
        .lease_remaining_ms = rem_ms,
    };
}

size_t ScreenMirrorDiagnostic::allocated_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return allocated_bytes_;
}

bool ScreenMirrorDiagnostic::IsLeaseActive() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lease_active_;
}

}  // namespace rodakos

#endif  // RODAKOS_RELEASE_TESTS
