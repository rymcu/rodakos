#include "phone_os/screen_mirror_codec.h"
#include "phone_os/screen_mirror_diagnostic.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,      \
                         #cond);                                                         \
            std::abort();                                                                \
        }                                                                                \
    } while (false)

std::vector<uint8_t> MakeUiFrame(uint16_t width, uint16_t height, uint16_t accent) {
    std::vector<uint8_t> out(static_cast<size_t>(width) * height * 2u, 0);
    for (uint16_t y = 0; y < height; ++y) {
        for (uint16_t x = 0; x < width; ++x) {
            uint16_t px = 0x1082u;  // Dark background.
            if (y < 28) {
                px = 0x2124u;  // Top status bar.
            } else if ((x / 40 + y / 40) % 3 == 0) {
                px = static_cast<uint16_t>(accent ^ static_cast<uint16_t>((x / 8) * 0x0821u));
            }
            const size_t off = (static_cast<size_t>(y) * width + x) * 2u;
            out[off] = static_cast<uint8_t>(px & 0xFFu);
            out[off + 1] = static_cast<uint8_t>((px >> 8) & 0xFFu);
        }
    }
    return out;
}

std::vector<uint8_t> MakeNoiseFrame(uint16_t width, uint16_t height, uint32_t seed) {
    std::vector<uint8_t> out(static_cast<size_t>(width) * height * 2u, 0);
    uint32_t state = seed != 0 ? seed : 0x9E3779B9u;
    for (size_t i = 0; i < out.size(); ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        out[i] = static_cast<uint8_t>(state & 0xFFu);
    }
    return out;
}

void TestCodecLosslessRoundtripAndStripStreaming() {
    using namespace rodakos;

    // 1. UI dashboard compresses dramatically with RLE565 and decodes bit-exactly.
    const auto ui_rgb = MakeUiFrame(320, 240, 0x3DDFu);
    std::vector<uint8_t> pkt(MaxScreenMirrorPacketBytes(320, 240));
    ScreenMirrorCodec chosen = ScreenMirrorCodec::kRawRgb565Le;
    const size_t pkt_len = EncodeScreenMirrorBinaryPacket(
        7, 320, 240, kScreenMirrorFlagPrivacyMasked, ui_rgb.data(), ui_rgb.size(),
        pkt.data(), pkt.size(), &chosen);
    CHECK(pkt_len > kScreenMirrorFramingBytes);
    CHECK(chosen == ScreenMirrorCodec::kRleRgb565);
    CHECK(pkt_len < ui_rgb.size() / 4u);

    ScreenMirrorDecodedFrame decoded;
    size_t consumed = 0;
    CHECK(DecodeScreenMirrorBinaryPacket(pkt.data(), pkt_len, decoded, &consumed) ==
          ScreenMirrorDecodeStatus::kOk);
    CHECK(consumed == pkt_len);
    CHECK(decoded.header.seq == 7);
    CHECK(decoded.header.width == 320);
    CHECK(decoded.header.height == 240);
    CHECK(decoded.header.codec == ScreenMirrorCodec::kRleRgb565);
    CHECK(decoded.header.flags == kScreenMirrorFlagPrivacyMasked);
    CHECK(decoded.rgb565 == ui_rgb);

    // 2. Strip-by-strip streaming RLE (12-row strips, compact 240x240 LVGL path) matches bit-for-bit.
    const auto compact_rgb = MakeUiFrame(240, 240, 0xF800u);
    std::vector<uint8_t> strip_pkt(MaxScreenMirrorPacketBytes(240, 240));
    Rle565StreamEncoder strip_rle(
        strip_pkt.data() + kScreenMirrorHeaderBytes,
        strip_pkt.size() - kScreenMirrorFramingBytes);
    constexpr size_t kStripBytes = 240u * 12u * 2u;
    for (size_t off = 0; off < compact_rgb.size(); off += kStripBytes) {
        CHECK(strip_rle.PushRgb565Bytes(compact_rgb.data() + off, kStripBytes));
    }
    CHECK(strip_rle.Finish());
    const size_t strip_pkt_len = FinalizeScreenMirrorBinaryPacketInPlace(
        42, 240, 240, ScreenMirrorCodec::kRleRgb565, kScreenMirrorFlagSingleSnap,
        strip_rle.written(), strip_pkt.data(), strip_pkt.size());
    CHECK(strip_pkt_len == kScreenMirrorFramingBytes + strip_rle.written());

    ScreenMirrorDecodedFrame strip_decoded;
    CHECK(DecodeScreenMirrorBinaryPacket(strip_pkt.data(), strip_pkt_len, strip_decoded) ==
          ScreenMirrorDecodeStatus::kOk);
    CHECK(strip_decoded.header.seq == 42);
    CHECK(strip_decoded.header.width == 240);
    CHECK(strip_decoded.header.height == 240);
    CHECK(strip_decoded.rgb565 == compact_rgb);

    // 3. Run-length boundary stress (1, 2, 3, 127, 128, 129, 130, 258 runs + literals).
    std::vector<uint8_t> edge_rgb;
    const auto append_run = [&](size_t count, uint16_t base_px, bool identical) {
        for (size_t i = 0; i < count; ++i) {
            const uint16_t px = identical ? base_px : static_cast<uint16_t>(base_px + i * 7u + 1u);
            edge_rgb.push_back(static_cast<uint8_t>(px & 0xFFu));
            edge_rgb.push_back(static_cast<uint8_t>((px >> 8) & 0xFFu));
        }
    };
    append_run(1, 0x1111, true);
    append_run(2, 0x2222, true);
    append_run(1, 0x3333, false);
    append_run(2, 0x4444, true);
    append_run(3, 0x5555, true);
    append_run(127, 0x0100, false);
    append_run(2, 0x6666, true);
    append_run(128, 0x0300, false);
    append_run(129, 0x7777, true);
    append_run(130, 0x8888, true);
    append_run(258, 0x9999, true);
    while ((edge_rgb.size() / 2u) % 32u != 0u) {
        append_run(1, 0xAAAA, true);
    }
    const uint16_t edge_w = 32;
    const uint16_t edge_h = static_cast<uint16_t>((edge_rgb.size() / 2u) / edge_w);
    std::vector<uint8_t> edge_pkt(MaxScreenMirrorPacketBytes(edge_w, edge_h));
    const size_t edge_len = EncodeScreenMirrorBinaryPacket(
        99, edge_w, edge_h, 0, edge_rgb.data(), edge_rgb.size(), edge_pkt.data(), edge_pkt.size());
    CHECK(edge_len > 0);
    ScreenMirrorDecodedFrame edge_dec;
    CHECK(DecodeScreenMirrorBinaryPacket(edge_pkt.data(), edge_len, edge_dec) ==
          ScreenMirrorDecodeStatus::kOk);
    CHECK(edge_dec.rgb565 == edge_rgb);

    // 4. Incompressible random noise automatically selects kRawRgb565Le without exceeding max size.
    const auto noise_rgb = MakeNoiseFrame(160, 120, 0xCAFEBABEu);
    std::vector<uint8_t> noise_pkt(MaxScreenMirrorPacketBytes(160, 120));
    ScreenMirrorCodec noise_codec = ScreenMirrorCodec::kRleRgb565;
    const size_t noise_len = EncodeScreenMirrorBinaryPacket(
        100, 160, 120, 0, noise_rgb.data(), noise_rgb.size(),
        noise_pkt.data(), noise_pkt.size(), &noise_codec);
    CHECK(noise_len == MaxScreenMirrorPacketBytes(160, 120));
    CHECK(noise_codec == ScreenMirrorCodec::kRawRgb565Le);
    ScreenMirrorDecodedFrame noise_dec;
    CHECK(DecodeScreenMirrorBinaryPacket(noise_pkt.data(), noise_len, noise_dec) ==
          ScreenMirrorDecodeStatus::kOk);
    CHECK(noise_dec.rgb565 == noise_rgb);

    // 5. Malformed RLE rejection (truncated repeat, truncated literal, pixel overflow, underflow).
    std::vector<uint8_t> out_pixels;
    const uint8_t truncated_repeat[] = {0x80, 0x12};
    CHECK(!DecodeRle565(truncated_repeat, sizeof(truncated_repeat), 2, out_pixels));
    const uint8_t truncated_lit[] = {0x01, 0x12, 0x34};
    CHECK(!DecodeRle565(truncated_lit, sizeof(truncated_lit), 2, out_pixels));
    const uint8_t overflow_repeat[] = {0x85, 0x12, 0x34};  // 7 pixels into 4-pixel target.
    CHECK(!DecodeRle565(overflow_repeat, sizeof(overflow_repeat), 4, out_pixels));
    const uint8_t underflow_repeat[] = {0x80, 0x12, 0x34};  // Only 2 pixels into 4-pixel target.
    CHECK(!DecodeRle565(underflow_repeat, sizeof(underflow_repeat), 4, out_pixels));
}

void TestStreamParserInterleavedLogsStickySplitAndCorruptCrc() {
    using namespace rodakos;

    const auto f1 = MakeUiFrame(80, 60, 0x07E0u);
    const auto f2 = MakeUiFrame(80, 60, 0xF81Fu);
    const auto f3 = MakeNoiseFrame(40, 30, 0x12345678u);
    const auto f4 = MakeUiFrame(80, 60, 0xFFE0u);

    auto encode_pkt = [](uint32_t seq, uint16_t w, uint16_t h, const std::vector<uint8_t>& rgb) {
        std::vector<uint8_t> pkt(MaxScreenMirrorPacketBytes(w, h));
        const size_t n = EncodeScreenMirrorBinaryPacket(
            seq, w, h, kScreenMirrorFlagPrivacyMasked, rgb.data(), rgb.size(),
            pkt.data(), pkt.size());
        CHECK(n > 0);
        pkt.resize(n);
        return pkt;
    };
    auto encode_b64 = [](uint32_t seq, const std::vector<uint8_t>& pkt) {
        std::string wire(MaxScreenMirrorWireBytes(pkt.size()), '\0');
        const size_t n = FormatScreenMirrorBase64Chunks(
            seq, pkt.data(), pkt.size(), wire.data(), wire.size());
        CHECK(n > 0);
        wire.resize(n);
        return wire;
    };

    const auto p1 = encode_pkt(1, 80, 60, f1);
    auto p2_bad_crc = encode_pkt(2, 80, 60, f2);
    p2_bad_crc[kScreenMirrorHeaderBytes] ^= 0x55u;  // Flip payload byte -> CRC mismatch!
    const auto p3 = encode_pkt(3, 40, 30, f3);
    const auto p4 = encode_pkt(4, 80, 60, f4);

    // Part A: Base64 wire stream with high-frequency interleaved ESP_LOG*, sticky packets
    // (no newline between log and `<<RSM1:` or between two frames), mid-chunk corruption,
    // and bit-flipped CRC32, fed 1 byte at a time!
    std::string mixed_wire;
    mixed_wire += "I (101) RodakOS: Starting RodakOS with Board Manager HAL\r\n";
    mixed_wire += "I (102) Test: fake RSM1: magic in text log must not trigger CRC error\r\n";
    // Sticky log without trailing newline directly before frame 1:
    mixed_wire += "W (103) WiFi: transient sticky log";
    const std::string w1 = encode_b64(1, p1);
    // Inject an ESP_LOG line cleanly between chunk 0 and chunk 1 of frame 1:
    const size_t first_nl = w1.find('\n');
    CHECK(first_nl != std::string::npos);
    mixed_wire += w1.substr(0, first_nl + 1);
    mixed_wire += "I (104) UnifiedMqtt: MQTT health: connected=1 internal_largest=28672\r\n";
    mixed_wire += w1.substr(first_nl + 1);
    // Corrupt CRC frame 2 glued directly onto frame 3 without newline:
    std::string w2_bad = encode_b64(2, p2_bad_crc);
    if (!w2_bad.empty() && w2_bad.back() == '\n') {
        w2_bad.pop_back();
    }
    mixed_wire += w2_bad;
    mixed_wire += encode_b64(3, p3);
    // Truncated mid-chunk broken by an ISR ROM printf, immediately followed by valid frame 4:
    mixed_wire += "<<RSM1:999:0:3:AAAARODAK_LVGL_ALLOC_FAIL index=1 size=64\n";
    mixed_wire += encode_b64(4, p4);
    mixed_wire += "I (105) Main: Main health: stack_min_free=5316 internal_largest=12288\n";

    std::vector<ScreenMirrorDecodedFrame> got_frames;
    std::vector<std::string> got_logs;
    ScreenMirrorStreamParser parser(
        [&](ScreenMirrorDecodedFrame&& frame) { got_frames.push_back(std::move(frame)); },
        [&](std::string_view line) { got_logs.emplace_back(line); });

    // Feed 1 byte at a time to exercise every split boundary.
    for (const char ch : mixed_wire) {
        const auto byte = static_cast<uint8_t>(ch);
        parser.PushBytes(&byte, 1);
    }
    parser.FlushPendingText();

    CHECK(got_frames.size() == 3);
    CHECK(got_frames[0].header.seq == 1 && got_frames[0].rgb565 == f1);
    CHECK(got_frames[1].header.seq == 3 && got_frames[1].rgb565 == f3);
    CHECK(got_frames[2].header.seq == 4 && got_frames[2].rgb565 == f4);
    CHECK(parser.stats().frames_decoded == 3);
    CHECK(parser.stats().crc_errors == 1);
    CHECK(parser.stats().corrupt_chunks >= 1);
    CHECK(got_logs.size() >= 5);

    // Part B: Raw binary RSM1 stream with sticky packets, truncated packet glued directly onto
    // valid packet, corrupt CRC packet, and interleaved ESP_LOG* text, fed in 7-byte slices.
    std::vector<uint8_t> binary_stream;
    const auto append_str = [&](std::string_view s) {
        binary_stream.insert(binary_stream.end(), s.begin(), s.end());
    };
    append_str("I (200) Boot: RSM1 text log before binary\r\n");
    binary_stream.insert(binary_stream.end(), p1.begin(), p1.end());
    // Truncated p3 (first 32 bytes) glued directly onto valid p4 (sticky collision!):
    binary_stream.insert(binary_stream.end(), p3.begin(), p3.begin() + 32);
    binary_stream.insert(binary_stream.end(), p4.begin(), p4.end());
    // Corrupt CRC p2 glued directly onto valid p3, followed by large truncated p3 glued onto
    // tiny RLE p1 (smaller than p3's declared payload_len!):
    binary_stream.insert(binary_stream.end(), p2_bad_crc.begin(), p2_bad_crc.end());
    binary_stream.insert(binary_stream.end(), p3.begin(), p3.end());
    binary_stream.insert(binary_stream.end(), p3.begin(), p3.begin() + 28);
    binary_stream.insert(binary_stream.end(), p1.begin(), p1.end());
    append_str("I (201) Boot: done\n");

    got_frames.clear();
    got_logs.clear();
    parser.Reset();
    for (size_t off = 0; off < binary_stream.size(); off += 7) {
        const size_t chunk = std::min<size_t>(7, binary_stream.size() - off);
        parser.PushBytes(binary_stream.data() + off, chunk);
    }
    parser.FlushPendingText();

    CHECK(got_frames.size() == 4);
    CHECK(got_frames[0].header.seq == 1 && got_frames[0].rgb565 == f1);
    CHECK(got_frames[1].header.seq == 4 && got_frames[1].rgb565 == f4);
    CHECK(got_frames[2].header.seq == 3 && got_frames[2].rgb565 == f3);
    CHECK(got_frames[3].header.seq == 1 && got_frames[3].rgb565 == f1);
    CHECK(parser.stats().crc_errors >= 1);
    CHECK(parser.stats().dropped_frames >= 2);
}

struct FakeMirrorHarness {
    std::mutex alloc_mutex;
    std::map<void*, size_t> live_blocks;
    size_t live_bytes = 0;
    size_t peak_bytes = 0;
    size_t total_alloc_calls = 0;
    size_t fail_on_alloc_call = 0;  // 1-based failure trigger when non-zero.

    std::atomic<int64_t> clock_us{1'000'000};
    std::atomic<uint32_t> wake_count{0};
    const char* busy = nullptr;
    uint32_t internal_free = 58491;
    uint32_t internal_largest = 28672;
    uint32_t psram_free = 4 * 1024 * 1024;
    uint32_t psram_largest = 2 * 1024 * 1024;
    bool drop_internal_after_alloc = false;

    bool capture_running = false;
    bool first_frame_ready = true;
    bool privacy_hook_ran = false;
    const char* fail_capture_reason = nullptr;
    uint32_t start_calls = 0;
    uint32_t stop_calls = 0;
    uint32_t source_seq = 1;
    uint16_t width = 320;
    uint16_t height = 240;
    std::vector<uint8_t> current_frame = MakeUiFrame(320, 240, 0x07FFu);

    std::mutex serial_mutex;
    std::string serial_out;

    rodakos::ScreenMirrorDependencies Bind() {
        return rodakos::ScreenMirrorDependencies{
            .context = this,
            .now_us = [](void* ctx) {
                return static_cast<FakeMirrorHarness*>(ctx)->clock_us.load();
            },
            .busy_reason = [](void* ctx) {
                return static_cast<FakeMirrorHarness*>(ctx)->busy;
            },
            .heap_snapshot = [](void* ctx) {
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                uint32_t largest = h->internal_largest;
                if (h->drop_internal_after_alloc && h->live_bytes > 0) {
                    largest = 4096;  // Below 8,192 B floor!
                }
                return rodakos::ScreenMirrorHeapSnapshot{
                    .internal_free = h->internal_free,
                    .internal_largest = largest,
                    .psram_free = static_cast<uint32_t>(h->psram_free - h->live_bytes),
                    .psram_largest = h->psram_largest,
                };
            },
            .alloc_buffer = [](void* ctx, size_t bytes) -> void* {
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                std::lock_guard<std::mutex> lock(h->alloc_mutex);
                ++h->total_alloc_calls;
                if (h->fail_on_alloc_call != 0 && h->total_alloc_calls == h->fail_on_alloc_call) {
                    return nullptr;
                }
                void* ptr = std::malloc(bytes);
                if (ptr != nullptr) {
                    h->live_blocks[ptr] = bytes;
                    h->live_bytes += bytes;
                    if (h->live_bytes > h->peak_bytes) {
                        h->peak_bytes = h->live_bytes;
                    }
                }
                return ptr;
            },
            .free_buffer = [](void* ctx, void* ptr) {
                if (ptr == nullptr) return;
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                {
                    std::lock_guard<std::mutex> lock(h->alloc_mutex);
                    const auto it = h->live_blocks.find(ptr);
                    CHECK(it != h->live_blocks.end());
                    h->live_bytes -= it->second;
                    h->live_blocks.erase(it);
                }
                std::free(ptr);
            },
            .start_capture = [](void* ctx,
                                rodakos::ScreenMirrorSessionGeometry& geom,
                                const char*& reason) {
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                if (h->capture_running) {
                    reason = "already_running";
                    return false;
                }
                h->capture_running = true;
                h->privacy_hook_ran = h->first_frame_ready;
                ++h->start_calls;
                geom.width = h->width;
                geom.height = h->height;
                geom.privacy_masked = true;
                return true;
            },
            .stop_capture = [](void* ctx) {
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                CHECK(h->capture_running);
                h->capture_running = false;
                h->privacy_hook_ran = false;
                ++h->stop_calls;
            },
            .capture_frame = [](void* ctx,
                                bool force_frame,
                                uint32_t last_seq,
                                uint8_t* payload_dst,
                                size_t payload_cap,
                                rodakos::ScreenMirrorCaptureResult& out) {
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                if (h->fail_capture_reason != nullptr) {
                    out.failure_reason = h->fail_capture_reason;
                    return rodakos::ScreenMirrorCaptureStatus::kFailed;
                }
                if (!h->first_frame_ready) {
                    return rodakos::ScreenMirrorCaptureStatus::kNotReady;
                }
                h->privacy_hook_ran = true;
                if (!force_frame && h->source_seq == last_seq) {
                    return rodakos::ScreenMirrorCaptureStatus::kUnchanged;
                }
                rodakos::ScreenMirrorCodec codec = rodakos::ScreenMirrorCodec::kRleRgb565;
                const size_t encoded = rodakos::EncodeScreenMirrorPayload(
                    h->current_frame.data(), h->current_frame.size(),
                    payload_dst, payload_cap, codec);
                if (encoded == 0) {
                    out.failure_reason = "encode_failed";
                    return rodakos::ScreenMirrorCaptureStatus::kFailed;
                }
                out.source_sequence = h->source_seq;
                out.width = h->width;
                out.height = h->height;
                out.codec = codec;
                out.payload_len = encoded;
                out.privacy_masked = h->privacy_hook_ran;
                return rodakos::ScreenMirrorCaptureStatus::kCapturedEncodedPayload;
            },
            .write_serial = [](void* ctx, const char* data, size_t len) {
                auto* h = static_cast<FakeMirrorHarness*>(ctx);
                std::lock_guard<std::mutex> lock(h->serial_mutex);
                h->serial_out.append(data, len);
            },
            .wake_pump = [](void* ctx) {
                static_cast<FakeMirrorHarness*>(ctx)->wake_count.fetch_add(1);
            },
        };
    }
};

void PumpUntilFrameSent(rodakos::ScreenMirrorDiagnostic& diag) {
    const auto before = diag.GetStatusSnapshot().frames_sent;
    for (int i = 0; i < 1000; ++i) {
        diag.Pump();
        if (diag.GetStatusSnapshot().frames_sent != before) return;
        CHECK(diag.RecommendedWaitMs() == 1);
    }
    CHECK(false);
}

void TestBackpressureAndExpiredCommands() {
    using namespace rodakos;
    FakeMirrorHarness h;
    h.current_frame = MakeNoiseFrame(320, 240, 73);
    auto deps = h.Bind();
    deps.write_serial = [](void* ctx, const char* data, size_t len) {
        auto& fake = *static_cast<FakeMirrorHarness*>(ctx);
        fake.clock_us.fetch_add(static_cast<int64_t>(len * 1'000'000 / 32768));
        fake.serial_out.append(data, len);
    };
    ScreenMirrorDiagnostic diag(deps);
    constexpr auto start = "RODAK_RELEASE_TEST_V1 screen_mirror start 5";
    constexpr auto heartbeat = "RODAK_RELEASE_TEST_V1 screen_mirror heartbeat";
    constexpr auto stop = "RODAK_RELEASE_TEST_V1 screen_mirror stop";
    CHECK(diag.HandleSerialLine(start));
    h.clock_us.fetch_add(kScreenMirrorLeaseTtlUs + 1);
    diag.Pump();
    CHECK(!diag.IsLeaseActive() && h.start_calls == 0 && h.live_bytes == 0);

    const int64_t started = h.clock_us.load();
    CHECK(diag.HandleSerialLine(start));
    diag.Pump();
    CHECK(diag.IsLeaseActive() && diag.RecommendedWaitMs() == 1);
    CHECK(h.clock_us.load() - started < 50'000);
    for (int i = 0; i < 700 && diag.IsLeaseActive(); ++i) diag.Pump();
    CHECK(!diag.IsLeaseActive() && h.live_bytes == 0);
    CHECK(h.clock_us.load() - started < kScreenMirrorLeaseTtlUs + 50'000);
    CHECK(diag.GetStatusSnapshot().frames_sent == 0);

    CHECK(diag.HandleSerialLine(start));
    diag.Pump();
    CHECK(diag.HandleSerialLine(heartbeat));
    h.clock_us.fetch_add(kScreenMirrorLeaseTtlUs + 1);
    diag.Pump();
    CHECK(!diag.IsLeaseActive() && h.live_bytes == 0);
    CHECK(diag.GetStatusSnapshot().frames_sent == 0);

    CHECK(diag.HandleSerialLine(start));
    diag.Pump();
    CHECK(diag.HandleSerialLine(stop));
    diag.Pump();
    CHECK(!diag.IsLeaseActive() && h.live_bytes == 0);
    CHECK(diag.GetStatusSnapshot().frames_sent == 0);

    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap"));
    diag.Pump();
    CHECK(diag.GetStatusSnapshot().snap_pending);
    h.clock_us.fetch_add(kScreenMirrorLeaseTtlUs + 1);
    diag.Pump();
    CHECK(!diag.GetStatusSnapshot().snap_pending && h.live_bytes == 0);
    CHECK(h.serial_out.find("write_timeout") != std::string::npos);

    CHECK(diag.HandleSerialLine(start));
    diag.Pump();
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap"));
    diag.Pump();
    CHECK(diag.GetStatusSnapshot().snap_pending);
    h.clock_us.fetch_add(kScreenMirrorLeaseTtlUs + 1);
    diag.Pump();
    CHECK(!diag.IsLeaseActive() && !diag.GetStatusSnapshot().snap_pending);
    CHECK(h.live_bytes == 0 && diag.GetStatusSnapshot().frames_sent == 0);

    // A renewed slow transfer spans more than one TTL without restarting the frame.
    CHECK(diag.HandleSerialLine(start));
    for (int i = 0; i < 800 && diag.GetStatusSnapshot().frames_sent == 0; ++i) {
        if (i && i % 100 == 0) CHECK(diag.HandleSerialLine(heartbeat));
        diag.Pump();
    }
    CHECK(diag.GetStatusSnapshot().frames_sent == 1);
    CHECK(diag.HandleSerialLine(stop));
    diag.Pump();
    CHECK(h.live_bytes == 0);
    std::vector<ScreenMirrorDecodedFrame> frames;
    ScreenMirrorStreamParser parser(
        [&](ScreenMirrorDecodedFrame&& f) { frames.push_back(std::move(f)); },
        [](std::string_view) {});
    parser.PushText(h.serial_out);
    CHECK(frames.size() == 1 && frames.front().rgb565 == h.current_frame);
}

void TestSnapDuringStream() {
    using namespace rodakos;
    FakeMirrorHarness h;
    ScreenMirrorDiagnostic diag(h.Bind());
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start"));
    diag.Pump();
    CHECK(diag.RecommendedWaitMs() == 1);
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap"));
    PumpUntilFrameSent(diag);
    CHECK(diag.GetStatusSnapshot().snap_pending);
    PumpUntilFrameSent(diag);
    CHECK(diag.GetStatusSnapshot().snaps_sent == 1);
    CHECK(!diag.GetStatusSnapshot().snap_pending);
    CHECK(diag.IsLeaseActive());
    std::vector<ScreenMirrorDecodedFrame> frames;
    ScreenMirrorStreamParser parser(
        [&](ScreenMirrorDecodedFrame&& f) { frames.push_back(std::move(f)); },
        [](std::string_view) {});
    parser.PushText(h.serial_out);
    CHECK(frames.size() == 2);
    CHECK(!(frames[0].header.flags & kScreenMirrorFlagSingleSnap));
    CHECK(frames[1].header.flags & kScreenMirrorFlagSingleSnap);
}

void TestViewerLeaseTimeoutZeroIdleAndResourceGates() {
    using namespace rodakos;

    FakeMirrorHarness harness;
    ScreenMirrorDiagnostic diag(harness.Bind());

    // 1. Strict 0 B idle footprint before handshake.
    CHECK(diag.allocated_bytes() == 0);
    CHECK(!diag.IsLeaseActive());
    CHECK(harness.live_bytes == 0);
    CHECK(harness.live_blocks.empty());
    CHECK(diag.RecommendedWaitMs() == 1000);
    CHECK(!diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 voice_cycle 1"));

    // 2. Single-frame `snap` with deferred pre-first-frame privacy refresh:
    //    stays pending until privacy barrier completes, emits 1 frame, then IMMEDIATELY frees 100%.
    harness.first_frame_ready = false;
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap"));
    CHECK(harness.wake_count.load() == 1);
    diag.Pump();
    CHECK(harness.capture_running);
    CHECK(diag.allocated_bytes() > 0);
    CHECK(harness.live_bytes == diag.allocated_bytes());
    CHECK(diag.RecommendedWaitMs() == 20);

    // Privacy hook completes on LVGL task -> frame ready:
    harness.clock_us.fetch_add(15'000);
    harness.first_frame_ready = true;
    PumpUntilFrameSent(diag);
    CHECK(!harness.capture_running);
    CHECK(diag.allocated_bytes() == 0);
    CHECK(harness.live_bytes == 0);
    CHECK(harness.live_blocks.empty());
    CHECK(diag.GetStatusSnapshot().snaps_sent == 1);

    std::vector<ScreenMirrorDecodedFrame> frames;
    std::vector<std::string> ctl_lines;
    ScreenMirrorStreamParser parser(
        [&](ScreenMirrorDecodedFrame&& f) { frames.push_back(std::move(f)); },
        [&](std::string_view l) { ctl_lines.emplace_back(l); });
    parser.PushText(harness.serial_out);
    parser.FlushPendingText();
    harness.serial_out.clear();
    CHECK(frames.size() == 1);
    CHECK((frames[0].header.flags & kScreenMirrorFlagSingleSnap) != 0);
    CHECK((frames[0].header.flags & kScreenMirrorFlagPrivacyMasked) != 0);
    CHECK(frames[0].rgb565 == harness.current_frame);

    // 3. 5 consecutive start -> frame -> stop cycles restore 0 B PSRAM & baseline capture count.
    for (int cycle = 0; cycle < 5; ++cycle) {
        ++harness.source_seq;
        CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start 5"));
        PumpUntilFrameSent(diag);
        CHECK(diag.IsLeaseActive());
        CHECK(harness.live_bytes > 0);
        CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror stop"));
        diag.Pump();
        CHECK(!diag.IsLeaseActive());
        CHECK(!harness.capture_running);
        CHECK(diag.allocated_bytes() == 0);
        CHECK(harness.live_bytes == 0);
    }
    CHECK(harness.start_calls == harness.stop_calls);

    // 4. Periodic 1.5 s viewer heartbeats keep lease alive past 5 s, then > 5.0 s hang auto-expires
    //    and frees 100% of PSRAM buffers!
    frames.clear();
    ctl_lines.clear();
    harness.serial_out.clear();
    parser.Reset();

    ++harness.source_seq;
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start 5"));
    PumpUntilFrameSent(diag);
    const size_t leased_bytes = harness.live_bytes;
    CHECK(leased_bytes > 0);

    // Renew every 1.5 s across 9.0 s total (> 5 s original TTL) without reallocation or drop:
    for (int step = 0; step < 6; ++step) {
        harness.clock_us.fetch_add(1'500'000);
        ++harness.source_seq;
        CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror heartbeat"));
        PumpUntilFrameSent(diag);
        CHECK(diag.IsLeaseActive());
        CHECK(harness.live_bytes == leased_bytes);
    }

    // At exactly +5,000,000 us (5.000 s), lease is still valid (`> 5 s` required to expire):
    harness.clock_us.fetch_add(5'000'000);
    diag.Pump();
    CHECK(diag.IsLeaseActive());
    CHECK(harness.live_bytes == leased_bytes);

    // 1 us past 5.0 s (+5,000,001 us without heartbeat): immediately expires and frees 100%!
    harness.clock_us.fetch_add(1);
    diag.Pump();
    CHECK(!diag.IsLeaseActive());
    CHECK(!harness.capture_running);
    CHECK(diag.allocated_bytes() == 0);
    CHECK(harness.live_bytes == 0);
    CHECK(harness.live_blocks.empty());
    CHECK(diag.GetStatusSnapshot().lease_expirations == 1);
    CHECK(diag.RecommendedWaitMs() == 1000);

    parser.PushText(harness.serial_out);
    parser.FlushPendingText();
    harness.serial_out.clear();
    CHECK(frames.size() == 7);
    bool saw_expired_ctl = false;
    for (const auto& line : ctl_lines) {
        if (line.find("\"event\":\"expired\"") != std::string::npos &&
            line.find("\"reason\":\"lease_timeout\"") != std::string::npos &&
            line.find("\"allocated_bytes\":0") != std::string::npos) {
            saw_expired_ctl = true;
        }
    }
    CHECK(saw_expired_ctl);

    // 5. Resource & busy safety gates (WebRTC display busy, < 8,192 B internal SRAM, OOM rollback).
    harness.busy = "display_busy";
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start"));
    diag.Pump();
    CHECK(!diag.IsLeaseActive());
    CHECK(harness.live_bytes == 0);
    harness.busy = nullptr;

    harness.internal_largest = 8191;  // Below 8,192 B hard floor!
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap"));
    diag.Pump();
    CHECK(harness.live_bytes == 0);
    CHECK(!harness.capture_running);
    harness.internal_largest = 28672;

    // Post-allocation internal_largest drop rollback (non-PSRAM safety check):
    harness.drop_internal_after_alloc = true;
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start"));
    diag.Pump();
    CHECK(!diag.IsLeaseActive());
    CHECK(!harness.capture_running);
    CHECK(harness.live_bytes == 0);
    harness.drop_internal_after_alloc = false;

    // Second-buffer OOM rollback (packet_buffer succeeds, wire_buffer fails -> 0 B leaked):
    harness.fail_on_alloc_call = harness.total_alloc_calls + 2;
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start"));
    diag.Pump();
    CHECK(!diag.IsLeaseActive());
    CHECK(!harness.capture_running);
    CHECK(harness.live_bytes == 0);
    harness.fail_on_alloc_call = 0;

    // Hard capture failure during single snap emits snap_failed once and releases buffers at once:
    harness.serial_out.clear();
    harness.fail_capture_reason = "rle_budget_exceeded";
    CHECK(diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap"));
    diag.Pump();
    CHECK(!diag.GetStatusSnapshot().snap_pending);
    CHECK(!harness.capture_running);
    CHECK(diag.allocated_bytes() == 0);
    CHECK(harness.live_bytes == 0);
    CHECK(diag.RecommendedWaitMs() == 1000);
    const size_t failed_len = harness.serial_out.size();
    CHECK(harness.serial_out.find("\"event\":\"snap_failed\"") != std::string::npos);
    CHECK(harness.serial_out.find("\"reason\":\"rle_budget_exceeded\"") != std::string::npos);
    diag.Pump();
    CHECK(harness.serial_out.size() == failed_len);
    harness.fail_capture_reason = nullptr;

    // 6. Concurrent serial-thread + pump-thread stress test.
    std::atomic<bool> stop_threads{false};
    std::thread serial_thread([&]() {
        for (int i = 0; i < 60; ++i) {
            diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror start 8");
            diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror heartbeat");
            diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror status");
            if ((i % 7) == 0) {
                diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror snap");
            }
            if ((i % 11) == 0) {
                diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror stop");
            }
        }
        stop_threads.store(true);
    });
    while (!stop_threads.load()) {
        harness.clock_us.fetch_add(50'000);
        diag.Pump();
    }
    serial_thread.join();
    diag.HandleSerialLine("RODAK_RELEASE_TEST_V1 screen_mirror stop");
    diag.Pump();
    CHECK(!diag.IsLeaseActive());
    CHECK(diag.allocated_bytes() == 0);
    CHECK(harness.live_bytes == 0);
    CHECK(harness.start_calls == harness.stop_calls);
}

}  // namespace

int main() {
    TestCodecLosslessRoundtripAndStripStreaming();
    TestStreamParserInterleavedLogsStickySplitAndCorruptCrc();
    TestViewerLeaseTimeoutZeroIdleAndResourceGates();
    TestBackpressureAndExpiredCommands();
    TestSnapDuringStream();
    std::printf("serial_screen_mirror_tests: all checks passed\n");
    return 0;
}
