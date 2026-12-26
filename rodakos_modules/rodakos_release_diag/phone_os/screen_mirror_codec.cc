#include "phone_os/screen_mirror_codec.h"

#ifdef RODAKOS_RELEASE_TESTS

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace rodakos {
namespace {

constexpr std::string_view kChunkPrefix = "<<RSM1:";
constexpr std::string_view kChunkSuffix = ">>";
// Prefix + "4294967295:65535:65535:" + 384 b64 + ">>" <= 448 bytes.
constexpr size_t kMaxChunkEnvelopeBytes = 464;
constexpr size_t kMaxPendingTextLineBytes = 2048;
constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void WriteU16Le(uint8_t* dst, uint16_t value) noexcept {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void WriteU32Le(uint8_t* dst, uint32_t value) noexcept {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

uint16_t ReadU16Le(const uint8_t* src) noexcept {
    return static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8);
}

uint32_t ReadU32Le(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

bool IsValidHeaderFields(uint8_t version,
                         uint8_t raw_codec,
                         uint16_t width,
                         uint16_t height,
                         uint32_t payload_len) noexcept {
    if (version != kScreenMirrorVersion) return false;
    if (raw_codec > static_cast<uint8_t>(ScreenMirrorCodec::kRleRgb565)) return false;
    if (width == 0 || height == 0 ||
        width > kScreenMirrorMaxDimension || height > kScreenMirrorMaxDimension) {
        return false;
    }
    const size_t max_raw = static_cast<size_t>(width) * static_cast<size_t>(height) * 2u;
    if (payload_len == 0 || payload_len > max_raw || payload_len > kScreenMirrorMaxPayloadBytes) {
        return false;
    }
    if (static_cast<ScreenMirrorCodec>(raw_codec) == ScreenMirrorCodec::kRawRgb565Le &&
        payload_len != max_raw) {
        return false;
    }
    return true;
}

size_t EncodeBase64Slice(const uint8_t* src, size_t len, char* dst) noexcept {
    size_t out = 0;
    size_t i = 0;
    while (i + 3 <= len) {
        const uint32_t triple = (static_cast<uint32_t>(src[i]) << 16) |
                                (static_cast<uint32_t>(src[i + 1]) << 8) |
                                static_cast<uint32_t>(src[i + 2]);
        dst[out++] = kBase64Alphabet[(triple >> 18) & 0x3Fu];
        dst[out++] = kBase64Alphabet[(triple >> 12) & 0x3Fu];
        dst[out++] = kBase64Alphabet[(triple >> 6) & 0x3Fu];
        dst[out++] = kBase64Alphabet[triple & 0x3Fu];
        i += 3;
    }
    const size_t rem = len - i;
    if (rem == 1) {
        const uint32_t triple = static_cast<uint32_t>(src[i]) << 16;
        dst[out++] = kBase64Alphabet[(triple >> 18) & 0x3Fu];
        dst[out++] = kBase64Alphabet[(triple >> 12) & 0x3Fu];
        dst[out++] = '=';
        dst[out++] = '=';
    } else if (rem == 2) {
        const uint32_t triple = (static_cast<uint32_t>(src[i]) << 16) |
                                (static_cast<uint32_t>(src[i + 1]) << 8);
        dst[out++] = kBase64Alphabet[(triple >> 18) & 0x3Fu];
        dst[out++] = kBase64Alphabet[(triple >> 12) & 0x3Fu];
        dst[out++] = kBase64Alphabet[(triple >> 6) & 0x3Fu];
        dst[out++] = '=';
    }
    return out;
}

int DecodeBase64Char(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

bool AppendDecodedBase64(std::string_view b64, std::vector<uint8_t>& out) {
    if (b64.empty() || (b64.size() % 4u) != 0 || b64.size() > kScreenMirrorMaxBase64ChunkChars) {
        return false;
    }
    for (size_t i = 0; i < b64.size(); i += 4) {
        const bool last_quad = (i + 4 == b64.size());
        const int v0 = DecodeBase64Char(b64[i]);
        const int v1 = DecodeBase64Char(b64[i + 1]);
        if (v0 < 0 || v1 < 0) return false;

        if (b64[i + 2] == '=') {
            if (!last_quad || b64[i + 3] != '=') return false;
            if ((v1 & 0x0F) != 0) return false;
            out.push_back(static_cast<uint8_t>((v0 << 2) | (v1 >> 4)));
            continue;
        }
        const int v2 = DecodeBase64Char(b64[i + 2]);
        if (v2 < 0) return false;

        if (b64[i + 3] == '=') {
            if (!last_quad) return false;
            if ((v2 & 0x03) != 0) return false;
            out.push_back(static_cast<uint8_t>((v0 << 2) | (v1 >> 4)));
            out.push_back(static_cast<uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2)));
            continue;
        }
        const int v3 = DecodeBase64Char(b64[i + 3]);
        if (v3 < 0) return false;
        out.push_back(static_cast<uint8_t>((v0 << 2) | (v1 >> 4)));
        out.push_back(static_cast<uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2)));
        out.push_back(static_cast<uint8_t>(((v2 & 0x03) << 6) | v3));
    }
    return true;
}

bool ParseDecimalU32(std::string_view text, uint32_t& out) noexcept {
    if (text.empty() || text.size() > 10) return false;
    if (text.size() > 1 && text.front() == '0') return false;
    uint32_t acc = 0;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') return false;
        const uint32_t digit = static_cast<uint32_t>(ch - '0');
        if (acc > (std::numeric_limits<uint32_t>::max() - digit) / 10u) return false;
        acc = acc * 10u + digit;
    }
    out = acc;
    return true;
}

}  // namespace

uint32_t ComputeScreenMirrorCrc32(const uint8_t* data, size_t length, uint32_t seed) noexcept {
    uint32_t crc = ~seed;
    if (data == nullptr) return ~crc;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

Rle565StreamEncoder::Rle565StreamEncoder(uint8_t* output, size_t capacity) noexcept {
    Reset(output, capacity);
}

void Rle565StreamEncoder::Reset(uint8_t* output, size_t capacity) noexcept {
    out_ = output;
    capacity_ = capacity;
    written_ = 0;
    overflow_ = (output == nullptr && capacity > 0);
    lit_count_ = 0;
    run_pixel_ = 0;
    run_count_ = 0;
}

void Rle565StreamEncoder::FlushLiterals() noexcept {
    if (lit_count_ == 0 || overflow_) {
        lit_count_ = 0;
        return;
    }
    const size_t needed = 1u + lit_count_ * 2u;
    if (out_ == nullptr || written_ + needed > capacity_) {
        overflow_ = true;
        lit_count_ = 0;
        return;
    }
    out_[written_++] = static_cast<uint8_t>(lit_count_ - 1u);
    for (size_t i = 0; i < lit_count_; ++i) {
        WriteU16Le(out_ + written_, literals_[i]);
        written_ += 2u;
    }
    lit_count_ = 0;
}

void Rle565StreamEncoder::AppendLiteral(uint16_t pixel) noexcept {
    if (overflow_) return;
    literals_[lit_count_++] = pixel;
    if (lit_count_ == 128u) {
        FlushLiterals();
    }
}

void Rle565StreamEncoder::EmitRepeat(size_t count, uint16_t pixel) noexcept {
    if (count < 2u || count > 129u || overflow_) return;
    if (out_ == nullptr || written_ + 3u > capacity_) {
        overflow_ = true;
        return;
    }
    out_[written_++] = static_cast<uint8_t>(0x80u | (count - 2u));
    WriteU16Le(out_ + written_, pixel);
    written_ += 2u;
}

bool Rle565StreamEncoder::PushPixel(uint16_t rgb565_le) noexcept {
    if (overflow_) return false;
    if (run_count_ == 0) {
        run_pixel_ = rgb565_le;
        run_count_ = 1;
        return true;
    }
    if (rgb565_le == run_pixel_) {
        ++run_count_;
        if (run_count_ == 3u && lit_count_ > 0) {
            FlushLiterals();
        }
        if (run_count_ == 129u) {
            FlushLiterals();
            EmitRepeat(129u, run_pixel_);
            run_count_ = 0;
        }
        return !overflow_;
    }

    if (run_count_ >= 3u || (run_count_ == 2u && lit_count_ == 0)) {
        FlushLiterals();
        EmitRepeat(run_count_, run_pixel_);
    } else {
        for (size_t i = 0; i < run_count_; ++i) {
            AppendLiteral(run_pixel_);
        }
    }
    run_pixel_ = rgb565_le;
    run_count_ = 1;
    return !overflow_;
}

bool Rle565StreamEncoder::PushRgb565Bytes(const uint8_t* rgb565_le, size_t byte_length) noexcept {
    if (rgb565_le == nullptr || (byte_length % 2u) != 0) {
        overflow_ = true;
        return false;
    }
    for (size_t i = 0; i < byte_length; i += 2u) {
        if (!PushPixel(ReadU16Le(rgb565_le + i))) {
            return false;
        }
    }
    return !overflow_;
}

bool Rle565StreamEncoder::Finish() noexcept {
    if (overflow_) return false;
    if (run_count_ >= 3u || (run_count_ == 2u && lit_count_ == 0)) {
        FlushLiterals();
        EmitRepeat(run_count_, run_pixel_);
    } else {
        for (size_t i = 0; i < run_count_; ++i) {
            AppendLiteral(run_pixel_);
        }
        FlushLiterals();
    }
    run_count_ = 0;
    return !overflow_;
}

size_t MaxScreenMirrorPacketBytes(uint16_t width, uint16_t height) noexcept {
    if (width == 0 || height == 0 ||
        width > kScreenMirrorMaxDimension || height > kScreenMirrorMaxDimension) {
        return 0;
    }
    return kScreenMirrorFramingBytes + static_cast<size_t>(width) * height * 2u;
}

size_t MaxScreenMirrorWireBytes(size_t binary_packet_bytes) noexcept {
    if (binary_packet_bytes == 0) return 0;
    const size_t chunks =
        (binary_packet_bytes + kScreenMirrorRawChunkBytes - 1u) / kScreenMirrorRawChunkBytes;
    const size_t b64_chars = ((binary_packet_bytes + 2u) / 3u) * 4u;
    // "<<RSM1:" (7) + seq(10) + ":" + idx(5) + ":" + total(5) + ":" + ">>\n" (3) <= 36 B overhead.
    return b64_chars + chunks * 40u;
}

size_t FinalizeScreenMirrorBinaryPacketInPlace(uint32_t seq,
                                               uint16_t width,
                                               uint16_t height,
                                               ScreenMirrorCodec codec,
                                               uint16_t flags,
                                               size_t payload_len,
                                               uint8_t* packet_buf,
                                               size_t packet_capacity) noexcept {
    if (packet_buf == nullptr || payload_len > std::numeric_limits<uint32_t>::max()) {
        return 0;
    }
    if (!IsValidHeaderFields(kScreenMirrorVersion, static_cast<uint8_t>(codec), width, height,
                             static_cast<uint32_t>(payload_len))) {
        return 0;
    }
    const size_t total_bytes = kScreenMirrorFramingBytes + payload_len;
    if (packet_capacity < total_bytes) {
        return 0;
    }

    std::memcpy(packet_buf, kScreenMirrorMagic, sizeof(kScreenMirrorMagic));
    packet_buf[4] = kScreenMirrorVersion;
    packet_buf[5] = static_cast<uint8_t>(codec);
    WriteU16Le(packet_buf + 6, flags);
    WriteU32Le(packet_buf + 8, seq);
    WriteU16Le(packet_buf + 12, width);
    WriteU16Le(packet_buf + 14, height);
    WriteU32Le(packet_buf + 16, static_cast<uint32_t>(payload_len));

    const uint32_t crc =
        ComputeScreenMirrorCrc32(packet_buf, kScreenMirrorHeaderBytes + payload_len);
    WriteU32Le(packet_buf + kScreenMirrorHeaderBytes + payload_len, crc);
    return total_bytes;
}

size_t EncodeScreenMirrorPayload(const uint8_t* rgb565_le,
                                 size_t rgb565_bytes,
                                 uint8_t* out_payload,
                                 size_t out_capacity,
                                 ScreenMirrorCodec& out_codec) noexcept {
    if (rgb565_le == nullptr || out_payload == nullptr || rgb565_bytes == 0 ||
        (rgb565_bytes % 2u) != 0 || rgb565_bytes > kScreenMirrorMaxPayloadBytes ||
        out_capacity == 0) {
        return 0;
    }
    const size_t rle_limit =
        out_capacity < rgb565_bytes ? out_capacity : (rgb565_bytes > 1u ? rgb565_bytes - 1u : 0u);
    if (rle_limit > 0) {
        Rle565StreamEncoder rle(out_payload, rle_limit);
        if (rle.PushRgb565Bytes(rgb565_le, rgb565_bytes) && rle.Finish() && rle.written() > 0) {
            out_codec = ScreenMirrorCodec::kRleRgb565;
            return rle.written();
        }
    }
    if (out_capacity < rgb565_bytes) {
        return 0;
    }
    std::memcpy(out_payload, rgb565_le, rgb565_bytes);
    out_codec = ScreenMirrorCodec::kRawRgb565Le;
    return rgb565_bytes;
}

size_t EncodeScreenMirrorBinaryPacket(uint32_t seq,
                                      uint16_t width,
                                      uint16_t height,
                                      uint16_t flags,
                                      const uint8_t* rgb565_le,
                                      size_t rgb565_bytes,
                                      uint8_t* out_packet,
                                      size_t out_capacity,
                                      ScreenMirrorCodec* chosen_codec) noexcept {
    const size_t max_packet = MaxScreenMirrorPacketBytes(width, height);
    const size_t raw_bytes = static_cast<size_t>(width) * height * 2u;
    if (max_packet == 0 || rgb565_le == nullptr || out_packet == nullptr ||
        rgb565_bytes != raw_bytes || out_capacity < max_packet) {
        return 0;
    }

    uint8_t* payload_dst = out_packet + kScreenMirrorHeaderBytes;
    ScreenMirrorCodec codec = ScreenMirrorCodec::kRawRgb565Le;
    const size_t payload_len = EncodeScreenMirrorPayload(
        rgb565_le, raw_bytes, payload_dst, out_capacity - kScreenMirrorFramingBytes, codec);
    if (payload_len == 0) {
        return 0;
    }
    if (chosen_codec != nullptr) {
        *chosen_codec = codec;
    }
    return FinalizeScreenMirrorBinaryPacketInPlace(
        seq, width, height, codec, flags, payload_len, out_packet, out_capacity);
}

bool DecodeRle565(const uint8_t* payload,
                  size_t payload_len,
                  size_t expected_pixels,
                  std::vector<uint8_t>& out_rgb565) {
    if (payload == nullptr || payload_len == 0 || expected_pixels == 0 ||
        expected_pixels > kScreenMirrorMaxPayloadBytes / 2u) {
        return false;
    }
    out_rgb565.assign(expected_pixels * 2u, 0);
    size_t cursor = 0;
    size_t pixels_written = 0;

    while (cursor < payload_len) {
        const uint8_t ctrl = payload[cursor++];
        if ((ctrl & 0x80u) != 0) {
            const size_t repeat_count = static_cast<size_t>(ctrl & 0x7Fu) + 2u;
            if (cursor + 2u > payload_len || pixels_written + repeat_count > expected_pixels) {
                out_rgb565.clear();
                return false;
            }
            const uint8_t lo = payload[cursor++];
            const uint8_t hi = payload[cursor++];
            uint8_t* dst = out_rgb565.data() + pixels_written * 2u;
            for (size_t i = 0; i < repeat_count; ++i) {
                dst[i * 2u] = lo;
                dst[i * 2u + 1u] = hi;
            }
            pixels_written += repeat_count;
        } else {
            const size_t lit_count = static_cast<size_t>(ctrl) + 1u;
            const size_t byte_count = lit_count * 2u;
            if (cursor + byte_count > payload_len || pixels_written + lit_count > expected_pixels) {
                out_rgb565.clear();
                return false;
            }
            std::memcpy(out_rgb565.data() + pixels_written * 2u, payload + cursor, byte_count);
            cursor += byte_count;
            pixels_written += lit_count;
        }
    }

    if (pixels_written != expected_pixels) {
        out_rgb565.clear();
        return false;
    }
    return true;
}

ScreenMirrorDecodeStatus DecodeScreenMirrorBinaryPacket(const uint8_t* data,
                                                        size_t length,
                                                        ScreenMirrorDecodedFrame& out_frame,
                                                        size_t* consumed_bytes) {
    if (consumed_bytes != nullptr) *consumed_bytes = 0;
    if (data == nullptr || length < kScreenMirrorHeaderBytes) {
        return ScreenMirrorDecodeStatus::kNeedMoreData;
    }
    if (std::memcmp(data, kScreenMirrorMagic, sizeof(kScreenMirrorMagic)) != 0) {
        return ScreenMirrorDecodeStatus::kInvalidHeader;
    }

    const uint8_t version = data[4];
    const uint8_t raw_codec = data[5];
    const uint16_t flags = ReadU16Le(data + 6);
    const uint32_t seq = ReadU32Le(data + 8);
    const uint16_t width = ReadU16Le(data + 12);
    const uint16_t height = ReadU16Le(data + 14);
    const uint32_t payload_len = ReadU32Le(data + 16);

    if (!IsValidHeaderFields(version, raw_codec, width, height, payload_len)) {
        return ScreenMirrorDecodeStatus::kInvalidHeader;
    }

    const size_t total_packet_bytes = kScreenMirrorFramingBytes + static_cast<size_t>(payload_len);
    if (length < total_packet_bytes) {
        return ScreenMirrorDecodeStatus::kNeedMoreData;
    }

    const uint32_t expected_crc = ReadU32Le(data + kScreenMirrorHeaderBytes + payload_len);
    const uint32_t actual_crc =
        ComputeScreenMirrorCrc32(data, kScreenMirrorHeaderBytes + payload_len);
    if (actual_crc != expected_crc) {
        return ScreenMirrorDecodeStatus::kCrcMismatch;
    }

    const auto codec = static_cast<ScreenMirrorCodec>(raw_codec);
    const uint8_t* payload = data + kScreenMirrorHeaderBytes;
    const size_t pixel_count = static_cast<size_t>(width) * static_cast<size_t>(height);

    std::vector<uint8_t> decoded_pixels;
    if (codec == ScreenMirrorCodec::kRawRgb565Le) {
        decoded_pixels.assign(payload, payload + payload_len);
    } else if (!DecodeRle565(payload, payload_len, pixel_count, decoded_pixels)) {
        return ScreenMirrorDecodeStatus::kCorruptPayload;
    }

    out_frame.header = ScreenMirrorFrameHeader{
        .version = version,
        .codec = codec,
        .flags = flags,
        .seq = seq,
        .width = width,
        .height = height,
        .payload_len = payload_len,
    };
    out_frame.crc32 = expected_crc;
    out_frame.rgb565 = std::move(decoded_pixels);
    if (consumed_bytes != nullptr) *consumed_bytes = total_packet_bytes;
    return ScreenMirrorDecodeStatus::kOk;
}

size_t FormatScreenMirrorBase64Chunks(uint32_t seq,
                                      const uint8_t* packet,
                                      size_t packet_len,
                                      char* out_wire,
                                      size_t out_capacity) noexcept {
    if (packet == nullptr || packet_len == 0 || out_wire == nullptr) {
        return 0;
    }
    const size_t total_chunks =
        (packet_len + kScreenMirrorRawChunkBytes - 1u) / kScreenMirrorRawChunkBytes;
    if (total_chunks == 0 || total_chunks > 65535u) {
        return 0;
    }

    size_t written = 0;
    char prefix_buf[48]{};
    for (size_t idx = 0; idx < total_chunks; ++idx) {
        const size_t slice_offset = idx * kScreenMirrorRawChunkBytes;
        const size_t slice_len = std::min(kScreenMirrorRawChunkBytes, packet_len - slice_offset);
        const size_t b64_len = ((slice_len + 2u) / 3u) * 4u;
        const int prefix_len = std::snprintf(
            prefix_buf, sizeof(prefix_buf), "<<RSM1:%u:%u:%u:",
            static_cast<unsigned>(seq),
            static_cast<unsigned>(idx),
            static_cast<unsigned>(total_chunks));
        if (prefix_len <= 0 || static_cast<size_t>(prefix_len) >= sizeof(prefix_buf)) {
            return 0;
        }
        const size_t line_bytes = static_cast<size_t>(prefix_len) + b64_len + 3u;  // ">>\n"
        if (written + line_bytes > out_capacity) {
            return 0;
        }
        std::memcpy(out_wire + written, prefix_buf, static_cast<size_t>(prefix_len));
        written += static_cast<size_t>(prefix_len);
        written += EncodeBase64Slice(packet + slice_offset, slice_len, out_wire + written);
        out_wire[written++] = '>';
        out_wire[written++] = '>';
        out_wire[written++] = '\n';
    }
    return written;
}

ScreenMirrorStreamParser::ScreenMirrorStreamParser(FrameCallback on_frame,
                                                   TextLineCallback on_text_line)
    : on_frame_(std::move(on_frame)), on_text_line_(std::move(on_text_line)) {}

void ScreenMirrorStreamParser::Reset() {
    buffer_.clear();
    pending_text_.clear();
    stats_ = {};
    assembling_chunks_ = false;
    assembling_seq_ = 0;
    assembling_total_ = 0;
    assembling_next_idx_ = 0;
    chunk_packet_.clear();
}

void ScreenMirrorStreamParser::ResetChunkReassembly(bool count_drop) {
    if (assembling_chunks_ && count_drop) {
        ++stats_.dropped_frames;
    }
    assembling_chunks_ = false;
    assembling_seq_ = 0;
    assembling_total_ = 0;
    assembling_next_idx_ = 0;
    chunk_packet_.clear();
}

void ScreenMirrorStreamParser::AppendTextByte(uint8_t byte) {
    if (byte == '\r') {
        return;
    }
    if (byte == '\n') {
        if (!pending_text_.empty()) {
            ++stats_.text_lines;
            if (on_text_line_) {
                on_text_line_(pending_text_);
            }
            pending_text_.clear();
        }
        return;
    }
    if (pending_text_.size() < kMaxPendingTextLineBytes) {
        pending_text_.push_back(static_cast<char>(byte));
    }
}

void ScreenMirrorStreamParser::FlushPendingText() {
    if (!pending_text_.empty()) {
        ++stats_.text_lines;
        if (on_text_line_) {
            on_text_line_(pending_text_);
        }
        pending_text_.clear();
    }
}

void ScreenMirrorStreamParser::HandleParsedBase64Chunk(uint32_t seq,
                                                       uint32_t idx,
                                                       uint32_t total,
                                                       std::string_view b64_slice) {
    const size_t max_chunks =
        (kScreenMirrorFramingBytes + kScreenMirrorMaxPayloadBytes +
         kScreenMirrorRawChunkBytes - 1u) /
        kScreenMirrorRawChunkBytes;
    if (total == 0 || total > max_chunks || idx >= total) {
        ++stats_.corrupt_chunks;
        ResetChunkReassembly(true);
        return;
    }

    if (idx == 0) {
        if (assembling_chunks_) {
            ++stats_.dropped_frames;
        }
        assembling_chunks_ = true;
        assembling_seq_ = seq;
        assembling_total_ = total;
        assembling_next_idx_ = 0;
        chunk_packet_.clear();
        chunk_packet_.reserve(std::min<size_t>(
            total * kScreenMirrorRawChunkBytes,
            kScreenMirrorFramingBytes + kScreenMirrorMaxPayloadBytes));
    } else if (!assembling_chunks_ || seq != assembling_seq_ ||
               total != assembling_total_ || idx != assembling_next_idx_) {
        ++stats_.corrupt_chunks;
        ResetChunkReassembly(assembling_chunks_);
        return;
    }

    if (!AppendDecodedBase64(b64_slice, chunk_packet_) ||
        chunk_packet_.size() > kScreenMirrorFramingBytes + kScreenMirrorMaxPayloadBytes) {
        ++stats_.corrupt_chunks;
        ResetChunkReassembly(true);
        return;
    }

    ++assembling_next_idx_;
    if (assembling_next_idx_ < assembling_total_) {
        return;
    }

    // Complete chunk sequence collected; verify binary RSM1 header & IEEE CRC32.
    ScreenMirrorDecodedFrame decoded;
    size_t consumed = 0;
    const ScreenMirrorDecodeStatus status = DecodeScreenMirrorBinaryPacket(
        chunk_packet_.data(), chunk_packet_.size(), decoded, &consumed);
    const bool exact_size = (consumed == chunk_packet_.size());
    ResetChunkReassembly(false);

    if (status == ScreenMirrorDecodeStatus::kCrcMismatch) {
        ++stats_.crc_errors;
        ++stats_.dropped_frames;
        return;
    }
    if (status != ScreenMirrorDecodeStatus::kOk || !exact_size) {
        ++stats_.corrupt_chunks;
        ++stats_.dropped_frames;
        return;
    }

    ++stats_.frames_decoded;
    if (on_frame_) {
        on_frame_(std::move(decoded));
    }
}

bool ScreenMirrorStreamParser::TryConsumeBase64Chunk(size_t start_pos, size_t& consumed_end) {
    const size_t available = buffer_.size() - start_pos;
    if (available < kChunkPrefix.size()) {
        return false;
    }

    const size_t scan_limit =
        std::min(buffer_.size(), start_pos + kMaxChunkEnvelopeBytes);
    size_t close_pos = std::string::npos;
    size_t nested_prefix_pos = std::string::npos;

    for (size_t i = start_pos + kChunkPrefix.size(); i < scan_limit; ++i) {
        const uint8_t ch = buffer_[i];
        if (ch == '\r' || ch == '\n') {
            // An unclosed chunk broken by a newline (e.g. interleaved console log or truncation)
            // fails immediately and resynchronizes right at the newline/next marker.
            ++stats_.corrupt_chunks;
            ResetChunkReassembly(assembling_chunks_);
            consumed_end = i;
            return true;
        }
        if (i + 1 < scan_limit && buffer_[i] == '>' && buffer_[i + 1] == '>') {
            close_pos = i;
            break;
        }
        if (i + kChunkPrefix.size() <= scan_limit &&
            std::memcmp(buffer_.data() + i, kChunkPrefix.data(), kChunkPrefix.size()) == 0) {
            nested_prefix_pos = i;
            break;
        }
    }

    if (nested_prefix_pos != std::string::npos) {
        ++stats_.corrupt_chunks;
        ResetChunkReassembly(assembling_chunks_);
        consumed_end = nested_prefix_pos;
        return true;
    }

    if (close_pos == std::string::npos) {
        if (available >= kMaxChunkEnvelopeBytes) {
            ++stats_.corrupt_chunks;
            ResetChunkReassembly(assembling_chunks_);
            consumed_end = start_pos + kChunkPrefix.size();
            return true;
        }
        return false;  // Wait for more split bytes.
    }

    const std::string_view body(
        reinterpret_cast<const char*>(buffer_.data() + start_pos + kChunkPrefix.size()),
        close_pos - (start_pos + kChunkPrefix.size()));
    consumed_end = close_pos + kChunkSuffix.size();

    const size_t c1 = body.find(':');
    const size_t c2 = c1 == std::string_view::npos ? std::string_view::npos : body.find(':', c1 + 1);
    const size_t c3 = c2 == std::string_view::npos ? std::string_view::npos : body.find(':', c2 + 1);
    uint32_t seq = 0;
    uint32_t idx = 0;
    uint32_t total = 0;
    if (c1 == std::string_view::npos || c2 == std::string_view::npos ||
        c3 == std::string_view::npos ||
        !ParseDecimalU32(body.substr(0, c1), seq) ||
        !ParseDecimalU32(body.substr(c1 + 1, c2 - c1 - 1), idx) ||
        !ParseDecimalU32(body.substr(c2 + 1, c3 - c2 - 1), total)) {
        ++stats_.corrupt_chunks;
        ResetChunkReassembly(assembling_chunks_);
        return true;
    }

    HandleParsedBase64Chunk(seq, idx, total, body.substr(c3 + 1));
    return true;
}

bool ScreenMirrorStreamParser::FindCompleteInnerFrame(size_t search_from,
                                                      size_t& out_pos) const {
    const size_t total_len = buffer_.size();
    for (size_t i = search_from; i < total_len; ++i) {
        const size_t rem = total_len - i;
        if (buffer_[i] == '<' && rem >= kChunkPrefix.size() + kChunkSuffix.size() &&
            std::memcmp(buffer_.data() + i, kChunkPrefix.data(), kChunkPrefix.size()) == 0) {
            const size_t limit = std::min(total_len, i + kMaxChunkEnvelopeBytes);
            for (size_t j = i + kChunkPrefix.size(); j + 1 < limit; ++j) {
                if (buffer_[j] == '\r' || buffer_[j] == '\n') break;
                if (buffer_[j] == '>' && buffer_[j + 1] == '>') {
                    out_pos = i;
                    return true;
                }
            }
        }
        if (buffer_[i] == kScreenMirrorMagic[0] && rem >= kScreenMirrorFramingBytes &&
            std::memcmp(buffer_.data() + i, kScreenMirrorMagic, sizeof(kScreenMirrorMagic)) == 0 &&
            buffer_[i + 4] == kScreenMirrorVersion) {
            ScreenMirrorDecodedFrame probe;
            if (DecodeScreenMirrorBinaryPacket(buffer_.data() + i, rem, probe) ==
                ScreenMirrorDecodeStatus::kOk) {
                out_pos = i;
                return true;
            }
        }
    }
    return false;
}

void ScreenMirrorStreamParser::PushBytes(const uint8_t* data, size_t length) {
    if (data == nullptr || length == 0) return;
    buffer_.insert(buffer_.end(), data, data + length);

    size_t cursor = 0;
    while (cursor < buffer_.size()) {
        const size_t rem = buffer_.size() - cursor;

        // 1. Check for `<<RSM1:` Base64 chunk envelope (or partial prefix at end of buffer).
        if (buffer_[cursor] == '<') {
            const size_t match_len = std::min(rem, kChunkPrefix.size());
            if (std::memcmp(buffer_.data() + cursor, kChunkPrefix.data(), match_len) == 0) {
                if (rem < kChunkPrefix.size()) {
                    break;  // Wait for split prefix completion.
                }
                if (!pending_text_.empty()) {
                    FlushPendingText();
                }
                size_t next_cursor = cursor;
                if (!TryConsumeBase64Chunk(cursor, next_cursor)) {
                    break;  // Wait for split chunk completion.
                }
                // Consume a trailing '\n' or "\r\n" right after `>>` so chunk lines do not emit
                // empty console lines.
                if (next_cursor < buffer_.size() && buffer_[next_cursor] == '\r') {
                    if (next_cursor + 1 == buffer_.size()) {
                        cursor = next_cursor;
                        break;
                    }
                    ++next_cursor;
                }
                if (next_cursor < buffer_.size() && buffer_[next_cursor] == '\n') {
                    ++next_cursor;
                }
                cursor = next_cursor;
                continue;
            }
        }

        // 2. Check for raw binary `RSM1` (`0x52 0x53 0x4D 0x31` followed by `version = 0x01`).
        // Note: ASCII logs like "RSM1: test" have ':' (0x3A) at offset 4, never 0x01.
        if (buffer_[cursor] == kScreenMirrorMagic[0]) {
            const size_t magic_cmp = std::min(rem, sizeof(kScreenMirrorMagic));
            if (std::memcmp(buffer_.data() + cursor, kScreenMirrorMagic, magic_cmp) == 0) {
                if (rem < 5u) {
                    break;  // Need at least magic + version byte to disambiguate from text.
                }
                if (buffer_[cursor + 4] == kScreenMirrorVersion) {
                    if (rem < kScreenMirrorHeaderBytes) {
                        break;  // Wait for full 20-byte binary header.
                    }
                    ScreenMirrorDecodedFrame decoded;
                    size_t packet_consumed = 0;
                    const ScreenMirrorDecodeStatus status = DecodeScreenMirrorBinaryPacket(
                        buffer_.data() + cursor, rem, decoded, &packet_consumed);
                    if (status == ScreenMirrorDecodeStatus::kNeedMoreData) {
                        size_t inner_pos = 0;
                        if (FindCompleteInnerFrame(cursor + 4u, inner_pos)) {
                            ++stats_.corrupt_chunks;
                            ++stats_.dropped_frames;
                            cursor = inner_pos;
                            continue;
                        }
                        break;  // Valid header; wait for remaining payload + CRC32 bytes.
                    }
                    if (status == ScreenMirrorDecodeStatus::kOk) {
                        if (!pending_text_.empty()) {
                            FlushPendingText();
                        }
                        ++stats_.frames_decoded;
                        if (on_frame_) {
                            on_frame_(std::move(decoded));
                        }
                        cursor += packet_consumed;
                        continue;
                    }
                    if (status == ScreenMirrorDecodeStatus::kCrcMismatch) {
                        ++stats_.crc_errors;
                        ++stats_.dropped_frames;
                    } else if (status == ScreenMirrorDecodeStatus::kCorruptPayload) {
                        ++stats_.corrupt_chunks;
                        ++stats_.dropped_frames;
                    }
                    // Advance by 1 byte past 'R' so a sticky valid RSM1 packet embedded inside
                    // a truncated prior packet is never skipped.
                    ++cursor;
                    continue;
                }
            }
        }

        // 3. Ordinary console character (`ESP_LOG*` or control JSON line).
        AppendTextByte(buffer_[cursor]);
        ++cursor;
    }

    if (cursor > 0) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(cursor));
    }
}

}  // namespace rodakos

#endif  // RODAKOS_RELEASE_TESTS
