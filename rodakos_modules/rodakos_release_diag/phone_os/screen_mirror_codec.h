#pragma once

// Absent from ordinary production firmware; compiled only when RODAKOS_RELEASE_TESTS is enabled.
#ifdef RODAKOS_RELEASE_TESTS

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace rodakos {

inline constexpr uint8_t kScreenMirrorMagic[4] = {0x52, 0x53, 0x4D, 0x31};  // "RSM1"
inline constexpr uint8_t kScreenMirrorVersion = 1;
inline constexpr size_t kScreenMirrorHeaderBytes = 20;
inline constexpr size_t kScreenMirrorCrcBytes = 4;
inline constexpr size_t kScreenMirrorFramingBytes =
    kScreenMirrorHeaderBytes + kScreenMirrorCrcBytes;
inline constexpr uint16_t kScreenMirrorMaxDimension = 1024;
inline constexpr size_t kScreenMirrorMaxPayloadBytes =
    static_cast<size_t>(kScreenMirrorMaxDimension) * kScreenMirrorMaxDimension * 2;
inline constexpr size_t kScreenMirrorRawChunkBytes = 240;  // Divisible by 3 -> 320 Base64 chars.
inline constexpr size_t kScreenMirrorMaxBase64ChunkChars = 384;

enum class ScreenMirrorCodec : uint8_t {
    kRawRgb565Le = 0,
    kRleRgb565 = 1,
};

enum ScreenMirrorFlags : uint16_t {
    kScreenMirrorFlagNone = 0,
    kScreenMirrorFlagSingleSnap = 1u << 0,
    kScreenMirrorFlagPrivacyMasked = 1u << 1,
};

struct ScreenMirrorFrameHeader {
    uint8_t version = kScreenMirrorVersion;
    ScreenMirrorCodec codec = ScreenMirrorCodec::kRawRgb565Le;
    uint16_t flags = kScreenMirrorFlagNone;
    uint32_t seq = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint32_t payload_len = 0;
};

struct ScreenMirrorDecodedFrame {
    ScreenMirrorFrameHeader header{};
    uint32_t crc32 = 0;
    std::vector<uint8_t> rgb565;
};

struct ScreenMirrorParserStats {
    uint32_t frames_decoded = 0;
    uint32_t crc_errors = 0;
    uint32_t corrupt_chunks = 0;
    uint32_t dropped_frames = 0;
    uint32_t text_lines = 0;
};

uint32_t ComputeScreenMirrorCrc32(const uint8_t* data, size_t length,
                                  uint32_t seed = 0) noexcept;

// Zero-heap streaming lossless 16-bit RGB565 run-length encoder. Can be fed strip-by-strip
// (for no-PSRAM compact LVGL targets under bounded lock) or a full RGB565 frame at once.
class Rle565StreamEncoder {
public:
    Rle565StreamEncoder(uint8_t* output, size_t capacity) noexcept;

    void Reset(uint8_t* output, size_t capacity) noexcept;
    bool PushPixel(uint16_t rgb565_le) noexcept;
    bool PushRgb565Bytes(const uint8_t* rgb565_le, size_t byte_length) noexcept;
    bool Finish() noexcept;

    size_t written() const noexcept { return written_; }
    bool overflow() const noexcept { return overflow_; }

private:
    void AppendLiteral(uint16_t pixel) noexcept;
    void FlushLiterals() noexcept;
    void EmitRepeat(size_t count, uint16_t pixel) noexcept;

    uint8_t* out_ = nullptr;
    size_t capacity_ = 0;
    size_t written_ = 0;
    bool overflow_ = false;
    uint16_t literals_[128]{};
    size_t lit_count_ = 0;
    uint16_t run_pixel_ = 0;
    size_t run_count_ = 0;
};

size_t MaxScreenMirrorPacketBytes(uint16_t width, uint16_t height) noexcept;
size_t MaxScreenMirrorWireBytes(size_t binary_packet_bytes) noexcept;

// Encodes raw little-endian RGB565 pixels (`width * height * 2` bytes) into `out_payload`,
// choosing `kRleRgb565` whenever RLE shrinks the frame and falling back to `kRawRgb565Le`
// otherwise (when `out_capacity >= rgb565_bytes`). Returns encoded payload byte length, or 0.
size_t EncodeScreenMirrorPayload(const uint8_t* rgb565_le,
                                 size_t rgb565_bytes,
                                 uint8_t* out_payload,
                                 size_t out_capacity,
                                 ScreenMirrorCodec& out_codec) noexcept;

// Encodes a full RGB565 LE frame into [20-byte RSM1 header + RLE/Raw payload + 4-byte CRC32]
// inside `out_packet` (`out_capacity >= MaxScreenMirrorPacketBytes(width, height)`).
// Automatically falls back to kRawRgb565Le if RLE does not shrink the frame.
// Returns total packet byte length, or 0 on invalid arguments.
size_t EncodeScreenMirrorBinaryPacket(uint32_t seq,
                                      uint16_t width,
                                      uint16_t height,
                                      uint16_t flags,
                                      const uint8_t* rgb565_le,
                                      size_t rgb565_bytes,
                                      uint8_t* out_packet,
                                      size_t out_capacity,
                                      ScreenMirrorCodec* chosen_codec = nullptr) noexcept;

// Wraps an already-encoded payload (e.g. from Rle565StreamEncoder on a strip-rendered compact
// LVGL display) with its 20-byte RSM1 header and trailing 4-byte IEEE CRC32 in-place.
// `packet_buf` must hold the payload starting at `packet_buf + kScreenMirrorHeaderBytes` and have
// capacity `>= kScreenMirrorFramingBytes + payload_len`.
size_t FinalizeScreenMirrorBinaryPacketInPlace(uint32_t seq,
                                               uint16_t width,
                                               uint16_t height,
                                               ScreenMirrorCodec codec,
                                               uint16_t flags,
                                               size_t payload_len,
                                               uint8_t* packet_buf,
                                               size_t packet_capacity) noexcept;

bool DecodeRle565(const uint8_t* payload,
                  size_t payload_len,
                  size_t expected_pixels,
                  std::vector<uint8_t>& out_rgb565);

enum class ScreenMirrorDecodeStatus : uint8_t {
    kOk = 0,
    kNeedMoreData = 1,
    kInvalidHeader = 2,
    kCrcMismatch = 3,
    kCorruptPayload = 4,
};

ScreenMirrorDecodeStatus DecodeScreenMirrorBinaryPacket(const uint8_t* data,
                                                        size_t length,
                                                        ScreenMirrorDecodedFrame& out_frame,
                                                        size_t* consumed_bytes = nullptr);

// Formats a binary RSM1 packet as printable ASCII Base64 chunk lines:
//   <<RSM1:<seq>:<idx>:<total>:<base64>>>\n
// Writes into `out_wire` (`out_capacity >= MaxScreenMirrorWireBytes(packet_len)`).
// Returns total ASCII bytes written, or 0 if capacity is insufficient.
size_t FormatScreenMirrorBase64Chunks(uint32_t seq,
                                      const uint8_t* packet,
                                      size_t packet_len,
                                      char* out_wire,
                                      size_t out_capacity) noexcept;

// Streaming demultiplexer & resynchronizing frame decoder for interleaved ESP_LOG* text logs,
// Base64 chunk envelopes (`<<RSM1:...>>`), and raw binary `RSM1` packets.
class ScreenMirrorStreamParser {
public:
    using FrameCallback = std::function<void(ScreenMirrorDecodedFrame&&)>;
    using TextLineCallback = std::function<void(std::string_view)>;

    explicit ScreenMirrorStreamParser(FrameCallback on_frame = {},
                                      TextLineCallback on_text_line = {});

    void PushBytes(const uint8_t* data, size_t length);
    void PushText(std::string_view text) {
        PushBytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }
    void FlushPendingText();
    void Reset();

    const ScreenMirrorParserStats& stats() const noexcept { return stats_; }

private:
    bool TryConsumeBase64Chunk(size_t start_pos, size_t& consumed_end);
    bool FindCompleteInnerFrame(size_t search_from, size_t& out_pos) const;
    void HandleParsedBase64Chunk(uint32_t seq,
                                 uint32_t idx,
                                 uint32_t total,
                                 std::string_view b64_slice);
    void ResetChunkReassembly(bool count_drop);
    void AppendTextByte(uint8_t byte);

    FrameCallback on_frame_;
    TextLineCallback on_text_line_;
    std::vector<uint8_t> buffer_;
    std::string pending_text_;
    ScreenMirrorParserStats stats_{};

    bool assembling_chunks_ = false;
    uint32_t assembling_seq_ = 0;
    uint32_t assembling_total_ = 0;
    uint32_t assembling_next_idx_ = 0;
    std::vector<uint8_t> chunk_packet_;
};

}  // namespace rodakos

#endif  // RODAKOS_RELEASE_TESTS
