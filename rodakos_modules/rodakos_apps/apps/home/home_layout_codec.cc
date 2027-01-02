#include "apps/home/home_layout_codec.h"

#include <cJSON.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rodakos {
namespace {

struct JsonDeleter {
    void operator()(cJSON* value) const { cJSON_Delete(value); }
};

using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;

constexpr bool IsJsonWhitespace(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

constexpr bool IsUtf8Continuation(unsigned char byte) noexcept {
    return byte >= 0x80u && byte <= 0xBFu;
}

constexpr bool ParseHexDigit(char ch, uint16_t& out) noexcept {
    if (ch >= '0' && ch <= '9') {
        out = static_cast<uint16_t>(ch - '0');
        return true;
    }
    if (ch >= 'a' && ch <= 'f') {
        out = static_cast<uint16_t>(10 + (ch - 'a'));
        return true;
    }
    if (ch >= 'A' && ch <= 'F') {
        out = static_cast<uint16_t>(10 + (ch - 'A'));
        return true;
    }
    return false;
}

constexpr bool ParseHex4(std::string_view json, size_t pos, uint16_t& code_out) noexcept {
    if (pos + 4 > json.size()) {
        return false;
    }
    uint16_t acc = 0;
    for (size_t i = 0; i < 4; ++i) {
        uint16_t nibble = 0;
        if (!ParseHexDigit(json[pos + i], nibble)) {
            return false;
        }
        acc = static_cast<uint16_t>((acc << 4u) | nibble);
    }
    code_out = acc;
    return true;
}

constexpr size_t ValidUnicodeEscapeBytes(std::string_view json,
                                         size_t slash_pos,
                                         uint16_t& first_code_out) noexcept {
    first_code_out = 0;
    if (slash_pos + 6 > json.size() || json[slash_pos] != '\\' || json[slash_pos + 1] != 'u') {
        return 0;
    }
    uint16_t code = 0;
    if (!ParseHex4(json, slash_pos + 2, code)) {
        return 0;
    }
    if (code >= 0xDC00u && code <= 0xDFFFu) {
        return 0;
    }
    if (code >= 0xD800u && code <= 0xDBFFu) {
        if (slash_pos + 12 > json.size() || json[slash_pos + 6] != '\\' ||
            json[slash_pos + 7] != 'u') {
            return 0;
        }
        uint16_t low = 0;
        if (!ParseHex4(json, slash_pos + 8, low) || low < 0xDC00u || low > 0xDFFFu) {
            return 0;
        }
        first_code_out = code;
        return 12;
    }
    first_code_out = code;
    return 6;
}

constexpr size_t ValidNonEscapeStringCodepointBytes(std::string_view json, size_t pos) noexcept {
    if (pos >= json.size()) {
        return 0;
    }
    const auto ch = static_cast<unsigned char>(json[pos]);
    if (ch < 0x20u) {
        return 0;
    }
    if (ch <= 0x7Fu) {
        return 1;
    }
    if (ch >= 0xC2u && ch <= 0xDFu) {
        if (pos + 1 >= json.size() ||
            !IsUtf8Continuation(static_cast<unsigned char>(json[pos + 1]))) {
            return 0;
        }
        return 2;
    }
    if (ch >= 0xE0u && ch <= 0xEFu) {
        if (pos + 2 >= json.size()) {
            return 0;
        }
        const auto second = static_cast<unsigned char>(json[pos + 1]);
        const auto third = static_cast<unsigned char>(json[pos + 2]);
        const bool valid_second = (ch == 0xE0u)
                                      ? (second >= 0xA0u && second <= 0xBFu)
                                  : (ch == 0xEDu)
                                      ? (second >= 0x80u && second <= 0x9Fu)
                                      : IsUtf8Continuation(second);
        return (valid_second && IsUtf8Continuation(third)) ? 3 : 0;
    }
    if (ch >= 0xF0u && ch <= 0xF4u) {
        if (pos + 3 >= json.size()) {
            return 0;
        }
        const auto second = static_cast<unsigned char>(json[pos + 1]);
        const auto third = static_cast<unsigned char>(json[pos + 2]);
        const auto fourth = static_cast<unsigned char>(json[pos + 3]);
        const bool valid_second = (ch == 0xF0u)
                                      ? (second >= 0x90u && second <= 0xBFu)
                                  : (ch == 0xF4u)
                                      ? (second >= 0x80u && second <= 0x8Fu)
                                      : IsUtf8Continuation(second);
        return (valid_second && IsUtf8Continuation(third) && IsUtf8Continuation(fourth)) ? 4 : 0;
    }
    return 0;
}

bool ScanJsonString(std::string_view json,
                    size_t start_pos,
                    size_t& next_pos,
                    bool& decoded_equals_v,
                    bool& has_decoded_nul) noexcept {
    decoded_equals_v = false;
    if (start_pos >= json.size() || json[start_pos] != '"') {
        next_pos = start_pos;
        return false;
    }

    uint8_t v_match_state = 0;
    size_t i = start_pos + 1;
    while (i < json.size()) {
        const auto ch = static_cast<unsigned char>(json[i]);
        if (ch == '"') {
            next_pos = i + 1;
            decoded_equals_v = (v_match_state == 1u);
            return true;
        }
        if (ch != '\\') {
            const size_t cp_bytes = ValidNonEscapeStringCodepointBytes(json, i);
            if (cp_bytes == 0) {
                next_pos = i;
                return false;
            }
            if (cp_bytes == 1 && ch == static_cast<unsigned char>('v')) {
                v_match_state = (v_match_state == 0u) ? 1u : 2u;
            } else {
                v_match_state = 2u;
            }
            i += cp_bytes;
            continue;
        }

        if (i + 1 >= json.size()) {
            next_pos = i;
            return false;
        }
        const char esc = json[i + 1];
        switch (esc) {
            case '"':
            case '\\':
            case '/':
            case 'b':
            case 'f':
            case 'n':
            case 'r':
            case 't':
                v_match_state = 2u;
                i += 2;
                break;

            case 'u': {
                uint16_t code = 0;
                const size_t u_bytes = ValidUnicodeEscapeBytes(json, i, code);
                if (u_bytes == 0) {
                    next_pos = i;
                    return false;
                }
                if (u_bytes == 12) {
                    v_match_state = 2u;
                    i += 12;
                    break;
                }
                if (code == 0x0000u) {
                    has_decoded_nul = true;
                }
                if (code == 0x0076u) {
                    v_match_state = (v_match_state == 0u) ? 1u : 2u;
                } else {
                    v_match_state = 2u;
                }
                i += 6;
                break;
            }

            default:
                next_pos = i;
                return false;
        }
    }
    next_pos = json.size();
    return false;
}

bool ScanJsonNumber(std::string_view json,
                    size_t start_pos,
                    size_t& next_pos,
                    bool& is_non_negative_int,
                    uint32_t& uint_value,
                    bool& uint_overflow) noexcept {
    is_non_negative_int = false;
    uint_value = 0;
    uint_overflow = false;

    size_t i = start_pos;
    if (i >= json.size()) {
        return false;
    }

    bool has_minus = false;
    if (json[i] == '-') {
        has_minus = true;
        ++i;
        if (i >= json.size()) {
            return false;
        }
    }

    const size_t int_start = i;
    if (json[i] == '0') {
        ++i;
        if (i < json.size() && json[i] >= '0' && json[i] <= '9') {
            return false;
        }
    } else if (json[i] >= '1' && json[i] <= '9') {
        while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
            ++i;
        }
    } else {
        return false;
    }
    const size_t int_end = i;

    bool has_frac = false;
    if (i < json.size() && json[i] == '.') {
        has_frac = true;
        ++i;
        if (i >= json.size() || json[i] < '0' || json[i] > '9') {
            return false;
        }
        while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
            ++i;
        }
    }

    bool has_exp = false;
    if (i < json.size() && (json[i] == 'e' || json[i] == 'E')) {
        has_exp = true;
        ++i;
        if (i < json.size() && (json[i] == '+' || json[i] == '-')) {
            ++i;
        }
        if (i >= json.size() || json[i] < '0' || json[i] > '9') {
            return false;
        }
        while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
            ++i;
        }
    }

    next_pos = i;
    if (!has_minus && !has_frac && !has_exp) {
        is_non_negative_int = true;
        uint32_t acc = 0;
        bool overflow = false;
        for (size_t d = int_start; d < int_end; ++d) {
            const auto digit = static_cast<uint32_t>(json[d] - '0');
            if (!overflow) {
                if (acc > (std::numeric_limits<uint32_t>::max() - digit) / 10u) {
                    overflow = true;
                } else {
                    acc = acc * 10u + digit;
                }
            }
        }
        uint_overflow = overflow;
        uint_value = overflow ? 0u : acc;
    }
    return true;
}

bool TailContainsDecodedVKey(std::string_view json, size_t from_pos) noexcept {
    bool unused_nul = false;
    for (size_t p = from_pos; p < json.size(); ++p) {
        if (json[p] == '\\') {
            if (p + 1 < json.size()) {
                ++p;
            }
            continue;
        }
        if (json[p] != '"') {
            continue;
        }
        size_t after_str = 0;
        bool is_v = false;
        if (ScanJsonString(json, p, after_str, is_v, unused_nul)) {
            if (is_v) {
                size_t ws = after_str;
                while (ws < json.size() && IsJsonWhitespace(json[ws])) {
                    ++ws;
                }
                if (ws < json.size() && json[ws] == ':') {
                    return true;
                }
            }
            // Quote parity after a syntax error is unverified, so close_q (= after_str - 1)
            // may itself be the opening quote of a subsequent "v": key token.
            p = after_str - 2;
            continue;
        }

        size_t next_q = (after_str > p) ? after_str : (p + 1);
        while (next_q < json.size()) {
            if (json[next_q] == '\\') {
                next_q += (next_q + 1 < json.size()) ? 2 : 1;
            } else if (json[next_q] == '"') {
                break;
            } else {
                ++next_q;
            }
        }
        if (next_q >= json.size()) {
            break;
        }
        p = next_q - 1;
    }
    return false;
}

struct RootVersionBucket {
    size_t count = 0;
    bool any_unsupported = false;
    bool any_overflow = false;
    uint32_t first_unsupported = 0;
    bool any_invalid_type = false;
    uint32_t last_known = 0;
};

struct ParityStackSet {
    // Packed 511-bit binary heap for all container stacks of depth 0..8:
    // flat index idx = ((1 << depth) - 1) + bits (depth 0 => 0; odd >= 1 => top '{';
    // even >= 2 => top '['; depth 8 => indices 255..510). Total size: 64 bytes.
    uint64_t words[8] = {};

    bool empty() const noexcept {
        return (words[0] | words[1] | words[2] | words[3] | words[4] | words[5] | words[6] |
                words[7]) == 0u;
    }

    void Clear() noexcept {
        for (size_t w = 0; w < 8; ++w) {
            words[w] = 0u;
        }
    }

    void InsertExactStack(size_t depth, const uint8_t (&stack)[8]) noexcept {
        if (depth > 8) {
            return;
        }
        size_t idx = 0;
        for (size_t i = 0; i < depth; ++i) {
            idx = (idx << 1u) + ((stack[i] == '[') ? 2u : 1u);
        }
        words[idx >> 6u] |= (uint64_t{1} << (idx & 63u));
    }

    void UnionFrom(const ParityStackSet& other) noexcept {
        for (size_t w = 0; w < 8; ++w) {
            words[w] |= other.words[w];
        }
    }

    bool Push(char opener) noexcept {
        if (((words[3] >> 63u) | words[4] | words[5] | words[6] | words[7]) != 0u) {
            return true;
        }
        const size_t child_offset = (opener == '[') ? 2u : 1u;
        uint64_t next_words[8] = {};
        for (size_t w = 0; w < 4; ++w) {
            uint64_t val = words[w];
            while (val != 0u) {
                size_t bit = 0;
                while (((val >> bit) & 1u) == 0u) {
                    ++bit;
                }
                val &= ~(uint64_t{1} << bit);
                const size_t src_idx = (w << 6u) | bit;
                const size_t dst_idx = (src_idx << 1u) + child_offset;
                next_words[dst_idx >> 6u] |= (uint64_t{1} << (dst_idx & 63u));
            }
        }
        for (size_t w = 0; w < 8; ++w) {
            words[w] = next_words[w];
        }
        return false;
    }

    void Pop(char closer) noexcept {
        // Odd idx >= 1 has top '{'; even idx >= 2 has top '['.
        const size_t match_parity = (closer == ']') ? 0u : 1u;
        uint64_t next_words[8] = {};
        next_words[0] = words[0] & uint64_t{1};
        for (size_t w = 0; w < 8; ++w) {
            uint64_t val = (w == 0) ? (words[0] & ~uint64_t{1}) : words[w];
            while (val != 0u) {
                size_t bit = 0;
                while (((val >> bit) & 1u) == 0u) {
                    ++bit;
                }
                val &= ~(uint64_t{1} << bit);
                const size_t idx = (w << 6u) | bit;
                if ((idx & 1u) == match_parity) {
                    const size_t parent_idx = (idx - 1u) >> 1u;
                    next_words[parent_idx >> 6u] |= (uint64_t{1} << (parent_idx & 63u));
                } else {
                    next_words[w] |= (uint64_t{1} << bit);
                }
            }
        }
        for (size_t w = 0; w < 8; ++w) {
            words[w] = next_words[w];
        }
    }

    void PruneTopArray() noexcept {
        constexpr uint64_t kOddBitsMask = 0xAAAAAAAAAAAAAAAAULL;
        words[0] &= (kOddBitsMask | uint64_t{1});
        for (size_t w = 1; w < 8; ++w) {
            words[w] &= kOddBitsMask;
        }
    }

    void KeepOnlyTopArray() noexcept {
        constexpr uint64_t kEvenBitsMask = 0x5555555555555555ULL;
        for (size_t w = 0; w < 8; ++w) {
            words[w] &= kEvenBitsMask;
        }
        words[0] &= ~uint64_t{1};
    }

    void KeepOnlyTopObject() noexcept {
        constexpr uint64_t kOddBitsMask = 0xAAAAAAAAAAAAAAAAULL;
        for (size_t w = 0; w < 8; ++w) {
            words[w] &= kOddBitsMask;
        }
    }
};

bool ValidStringContainsRoleDelim(std::string_view json, size_t open_q, size_t close_q,
                                  uint8_t enclosing, bool is_obj_key) noexcept {
    size_t p = open_q + 1;
    while (p < close_q) {
        const char c = json[p];
        if (c == '\\') {
            p += (p + 1 < close_q) ? 2 : 1;
            continue;
        }
        if (is_obj_key) {
            if (c == ':' || c == '}') {
                return true;
            }
        } else if (enclosing == '{') {
            if (c == ',' || c == '}') {
                return true;
            }
        } else if (enclosing == '[') {
            if (c == ',' || c == ']') {
                return true;
            }
        } else if (c == ',' || c == ':' || c == '}' || c == ']') {
            return true;
        }
        ++p;
    }
    return false;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
bool ScanInvertedParityDepthExceeds8(std::string_view json,
                                     size_t shallow_error_pos,
                                     size_t initial_lex_depth,
                                     const uint8_t (&initial_lex_stack)[8],
                                     uint8_t initial_lex_depth9_opener,
                                     bool has_unclosed_quote_at_eof,
                                     bool amb_error_in_string,
                                     bool pre_error_unclean_str_close,
                                     bool pre_error_was_obj_key_str,
                                     bool pre_error_was_colon,
                                     bool pre_error_was_value,
                                     bool& has_decoded_nul) noexcept {
    auto is_role_post_quote_char = [](char next_ch, uint8_t enclosing,
                                      bool is_obj_key) noexcept -> bool {
        if (enclosing == '{') {
            return is_obj_key ? (next_ch == ':') : (next_ch == ',' || next_ch == '}');
        }
        if (enclosing == '[') {
            return next_ch == ',' || next_ch == ']';
        }
        return next_ch == ',' || next_ch == ':' || next_ch == '}' || next_ch == ']';
    };

    auto is_role_mid_delim_char = [](char c, uint8_t enclosing, bool is_obj_key,
                                     bool after_esc_quote) noexcept -> bool {
        if (enclosing == '{') {
            if (is_obj_key) {
                return c == ':';
            }
            return c == ',' || (after_esc_quote && c == '}');
        }
        if (enclosing == '[') {
            return c == ',' || (after_esc_quote && c == ']');
        }
        return c == ',' || c == ':' || (after_esc_quote && (c == '}' || c == ']'));
    };

    struct MonotonicWsCache {
        std::string_view json;
        size_t cached_from = 0;
        size_t cached_end = 0;
        bool valid = false;

        size_t operator()(size_t from) noexcept {
            if (valid && from >= cached_from && from <= cached_end) {
                return cached_end;
            }
            size_t ws = from;
            while (ws < json.size() && IsJsonWhitespace(json[ws])) {
                ++ws;
            }
            cached_from = from;
            cached_end = ws;
            valid = true;
            return ws;
        }
    };

    auto analyze_failed_span = [&](size_t from, size_t span_end, uint8_t enclosing,
                                   bool is_obj_key,
                                   bool& saw_delim_esc_quote_out) noexcept -> bool {
        bool found_delim = false;
        saw_delim_esc_quote_out = false;
        bool waiting_for_delim = false;
        size_t p = from;
        while (p < span_end) {
            const char c = json[p];
            if (c == '\\') {
                if (p + 1 < span_end) {
                    if (json[p + 1] == '"') {
                        waiting_for_delim = true;
                        p += 2;
                    } else if (json[p + 1] == '\\') {
                        waiting_for_delim = false;
                        p += 2;
                    } else {
                        waiting_for_delim = false;
                        if (is_role_mid_delim_char(json[p + 1], enclosing, is_obj_key, false)) {
                            found_delim = true;
                            p += 2;
                        } else {
                            ++p;
                        }
                    }
                } else {
                    waiting_for_delim = false;
                    ++p;
                }
                continue;
            }
            if (IsJsonWhitespace(c)) {
                ++p;
                continue;
            }
            if (waiting_for_delim) {
                waiting_for_delim = false;
                if (is_role_mid_delim_char(c, enclosing, is_obj_key, true)) {
                    saw_delim_esc_quote_out = true;
                    found_delim = true;
                }
            } else if (p > from && is_role_mid_delim_char(c, enclosing, is_obj_key, false)) {
                found_delim = true;
            }
            ++p;
        }
        return found_delim;
    };

    const size_t init_copy = std::min<size_t>(initial_lex_depth, 8);
    bool can_invert_parity = has_unclosed_quote_at_eof || pre_error_unclean_str_close;
    if (!can_invert_parity) {
        MonotonicWsCache scan_next_non_ws{json, 0, 0, false};
        auto scan_clean_post_quote_role = [&](size_t after_q, uint8_t enclosing,
                                              bool is_obj_key) noexcept -> bool {
            const size_t ws = scan_next_non_ws(after_q);
            if (ws >= json.size()) {
                return true;
            }
            return is_role_post_quote_char(json[ws], enclosing, is_obj_key);
        };

        size_t quote_parity_anomalies = 0;
        bool has_failed_delim_str = false;
        size_t s_depth = initial_lex_depth;
        uint8_t s_stack[8] = {};
        for (size_t i = 0; i < init_copy; ++i) {
            s_stack[i] = initial_lex_stack[i];
        }
        uint8_t s_depth9_opener = initial_lex_depth9_opener;
        bool scan_allows_str = amb_error_in_string;
        bool scan_was_obj_key_str = pre_error_was_obj_key_str;
        bool scan_was_colon = pre_error_was_colon;
        bool after_stray_backslash = false;
        size_t scan = shallow_error_pos;
        while (scan < json.size() && quote_parity_anomalies < 2) {
            const char sch = json[scan];
            if (IsJsonWhitespace(sch)) {
                while (scan < json.size() && IsJsonWhitespace(json[scan])) {
                    ++scan;
                }
                continue;
            }
            if (sch == '\\') {
                ++quote_parity_anomalies;
                size_t esc_len = 1;
                if (scan + 1 < json.size()) {
                    const char esc = json[scan + 1];
                    if (esc == '"' || esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' ||
                        esc == 'n' || esc == 'r' || esc == 't') {
                        esc_len = 2;
                    } else if (esc == 'u') {
                        uint16_t unused_code = 0;
                        const size_t u_bytes = ValidUnicodeEscapeBytes(json, scan, unused_code);
                        if (u_bytes > 0) {
                            esc_len = u_bytes;
                        } else {
                            esc_len = 2;
                            while (esc_len < 6 && scan + esc_len < json.size() &&
                                   !IsJsonWhitespace(json[scan + esc_len]) &&
                                   json[scan + esc_len] != ',' && json[scan + esc_len] != ':' &&
                                   json[scan + esc_len] != '{' && json[scan + esc_len] != '[' &&
                                   json[scan + esc_len] != '}' && json[scan + esc_len] != ']' &&
                                   json[scan + esc_len] != '"' && json[scan + esc_len] != '\\') {
                                ++esc_len;
                            }
                        }
                    } else if (!IsJsonWhitespace(esc) && esc != ',' && esc != ':' && esc != '{' &&
                               esc != '[' && esc != '}' && esc != ']') {
                        esc_len = 2;
                    }
                }
                scan += esc_len;
                scan_allows_str = false;
                scan_was_obj_key_str = false;
                after_stray_backslash = true;
                continue;
            }
            if (sch == '"') {
                const uint8_t enclosing =
                    (s_depth >= 1 && s_depth <= 8) ? s_stack[s_depth - 1] : 0u;
                const bool is_obj_key = (enclosing == '{' && !scan_was_colon);
                size_t next_pos = 0;
                bool unused_v = false;
                if (ScanJsonString(json, scan, next_pos, unused_v, has_decoded_nul)) {
                    if (!scan_allows_str && !after_stray_backslash) {
                        ++quote_parity_anomalies;
                    }
                    if (!scan_clean_post_quote_role(next_pos, enclosing, is_obj_key)) {
                        quote_parity_anomalies += 2;
                    }
                    scan_allows_str = false;
                    scan_was_obj_key_str = is_obj_key;
                    scan_was_colon = false;
                    after_stray_backslash = false;
                    scan = next_pos;
                    continue;
                }
                if (!scan_allows_str && !after_stray_backslash) {
                    ++quote_parity_anomalies;
                }
                size_t q = (next_pos > scan) ? next_pos : (scan + 1);
                bool found_close_q = false;
                while (q < json.size()) {
                    if (json[q] == '\\') {
                        q += (q + 1 < json.size()) ? 2 : 1;
                    } else if (json[q] == '"') {
                        found_close_q = true;
                        ++q;
                        break;
                    } else {
                        ++q;
                    }
                }
                const size_t span_end = found_close_q ? (q - 1) : q;
                const size_t fail_pos = std::min(std::max(next_pos, scan + 1), span_end);
                bool saw_delim_esc_quote = false;
                const bool saw_delim_after_fail = analyze_failed_span(
                    fail_pos, span_end, enclosing, is_obj_key, saw_delim_esc_quote);
                if (saw_delim_esc_quote ||
                    !scan_clean_post_quote_role(q, enclosing, is_obj_key)) {
                    quote_parity_anomalies += 2;
                } else if (saw_delim_after_fail && !has_failed_delim_str) {
                    has_failed_delim_str = true;
                    ++quote_parity_anomalies;
                }
                scan_allows_str = false;
                scan_was_obj_key_str = is_obj_key;
                scan_was_colon = false;
                after_stray_backslash = false;
                scan = q;
                continue;
            }
            if (sch == '{' || sch == '[') {
                after_stray_backslash = false;
                ++s_depth;
                if (s_depth <= 8) {
                    s_stack[s_depth - 1] = static_cast<uint8_t>(sch);
                } else if (s_depth == 9) {
                    s_depth9_opener = static_cast<uint8_t>(sch);
                }
                scan_allows_str = true;
                scan_was_obj_key_str = false;
                scan_was_colon = false;
                ++scan;
                continue;
            }
            if (sch == '}' || sch == ']') {
                after_stray_backslash = false;
                if (s_depth > 0) {
                    const uint8_t expected = (sch == '}') ? '{' : '[';
                    if (s_depth <= 8) {
                        if (s_stack[s_depth - 1] == expected) {
                            --s_depth;
                        }
                    } else if (s_depth == 9) {
                        if (s_depth9_opener == expected) {
                            s_depth9_opener = 0;
                            --s_depth;
                        }
                    } else {
                        --s_depth;
                    }
                }
                scan_allows_str = false;
                scan_was_obj_key_str = false;
                scan_was_colon = false;
                ++scan;
                continue;
            }
            if (sch == ',') {
                after_stray_backslash = false;
                scan_allows_str = true;
                scan_was_obj_key_str = false;
                scan_was_colon = false;
                ++scan;
                continue;
            }
            if (sch == ':') {
                after_stray_backslash = false;
                const uint8_t enclosing =
                    (s_depth >= 1 && s_depth <= 8) ? s_stack[s_depth - 1] : 0u;
                scan_allows_str = scan_was_obj_key_str;
                scan_was_colon = (enclosing == '{' && scan_was_obj_key_str);
                scan_was_obj_key_str = false;
                ++scan;
                continue;
            }
            const bool is_num_or_lit =
                (sch >= '0' && sch <= '9') || (sch >= 'a' && sch <= 'z') ||
                (sch >= 'A' && sch <= 'Z') || sch == '-' || sch == '+' || sch == '.';
            if (after_stray_backslash && is_num_or_lit) {
                ++scan;
                continue;
            }
            after_stray_backslash = false;
            scan_allows_str = false;
            scan_was_obj_key_str = false;
            if (is_num_or_lit) {
                scan_was_colon = false;
            }
            ++scan;
        }
        can_invert_parity = (quote_parity_anomalies >= 2);
    }

    if (!can_invert_parity) {
        return false;
    }

    MonotonicWsCache pass2_next_non_ws{json, 0, 0, false};
    auto is_clean_post_quote_role = [&](size_t after_q, uint8_t enclosing,
                                        bool is_obj_key) noexcept -> bool {
        const size_t ws = pass2_next_non_ws(after_q);
        if (ws >= json.size()) {
            return true;
        }
        return is_role_post_quote_char(json[ws], enclosing, is_obj_key);
    };

    ParityStackSet inv_val_stacks;
    ParityStackSet inv_rejoin_val_stacks;
    ParityStackSet inv_key_stacks;
    ParityStackSet rejoined_norm_stacks;
    ParityStackSet scratch_stacks;
    if (pre_error_unclean_str_close) {
        inv_val_stacks.InsertExactStack(initial_lex_depth, initial_lex_stack);
        inv_rejoin_val_stacks.InsertExactStack(initial_lex_depth, initial_lex_stack);
        if (initial_lex_depth >= 1 && initial_lex_depth <= 8 &&
            initial_lex_stack[initial_lex_depth - 1] == '{') {
            inv_key_stacks.InsertExactStack(initial_lex_depth, initial_lex_stack);
        }
    }

    auto rejoin_inv_at_post_quote = [&](size_t after_pos, bool ctrl_ws_only) noexcept -> char {
        const ParityStackSet& val_src = ctrl_ws_only ? inv_rejoin_val_stacks : inv_val_stacks;
        if (val_src.empty() && inv_key_stacks.empty()) {
            return 0;
        }
        const size_t ws = pass2_next_non_ws(after_pos);
        if (ws >= json.size()) {
            rejoined_norm_stacks.UnionFrom(val_src);
            return 0;
        }
        const char next_ch = json[ws];
        if (next_ch == ':') {
            rejoined_norm_stacks.UnionFrom(inv_key_stacks);
            return !inv_key_stacks.empty() ? next_ch : 0;
        }
        if (next_ch == ',' || next_ch == '}' || next_ch == ']') {
            rejoined_norm_stacks.UnionFrom(val_src);
            return !val_src.empty() ? next_ch : 0;
        }
        return 0;
    };

    auto classify_inv_after_span = [&](const ParityStackSet& out_stacks, char last_non_ws,
                                       bool allow_ctrl_ws_rejoin) noexcept {
        if (out_stacks.empty()) {
            return;
        }
        if (last_non_ws == ',' || last_non_ws == '{') {
            scratch_stacks = out_stacks;
            scratch_stacks.KeepOnlyTopObject();
            inv_key_stacks.UnionFrom(scratch_stacks);
            scratch_stacks = out_stacks;
            scratch_stacks.KeepOnlyTopArray();
            inv_val_stacks.UnionFrom(scratch_stacks);
            if (allow_ctrl_ws_rejoin) {
                inv_rejoin_val_stacks.UnionFrom(scratch_stacks);
            }
        } else {
            inv_val_stacks.UnionFrom(out_stacks);
            if (allow_ctrl_ws_rejoin) {
                inv_rejoin_val_stacks.UnionFrom(out_stacks);
            }
        }
    };

    auto consume_escape_len = [&](size_t pos, size_t limit) noexcept -> size_t {
        if (pos + 1 >= limit) {
            return 1;
        }
        const char esc = json[pos + 1];
        if (esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' || esc == 'n' ||
            esc == 'r' || esc == 't' || esc == '"') {
            return 2;
        }
        if (esc == 'u') {
            uint16_t unused_code = 0;
            const size_t u_bytes = ValidUnicodeEscapeBytes(json, pos, unused_code);
            if (u_bytes > 0 && pos + u_bytes <= limit) {
                return u_bytes;
            }
            size_t len = 2;
            while (len < 6 && pos + len < limit &&
                   !IsJsonWhitespace(json[pos + len]) &&
                   json[pos + len] != ',' && json[pos + len] != ':' &&
                   json[pos + len] != '{' && json[pos + len] != '[' &&
                   json[pos + len] != '}' && json[pos + len] != ']' &&
                   json[pos + len] != '"' && json[pos + len] != '\\') {
                ++len;
            }
            return len;
        }
        if (!IsJsonWhitespace(esc) && esc != ',' && esc != ':' && esc != '{' &&
            esc != '[' && esc != '}' && esc != ']') {
            return 2;
        }
        return 1;
    };

    auto step_stacks_outside_span = [&](ParityStackSet& stacks, size_t from, size_t to,
                                        bool check_post_close_delim,
                                        char& last_non_ws_out) noexcept -> bool {
        last_non_ws_out = 0;
        if (stacks.empty()) {
            return false;
        }
        bool need_delim = check_post_close_delim;
        bool saw_ident_before_delim = false;
        bool saw_post_quote_garbage = false;
        bool after_comma = false;
        size_t p = from;
        while (p < to) {
            const char amb = json[p];
            if (IsJsonWhitespace(amb)) {
                ++p;
                continue;
            }
            if (need_delim) {
                if (amb == ',' || amb == ':' || amb == '}' || amb == ']') {
                    if (saw_ident_before_delim && !saw_post_quote_garbage) {
                        stacks.Clear();
                        return false;
                    }
                    need_delim = false;
                } else if (amb == '{' || amb == '[') {
                    stacks.Clear();
                    return false;
                } else if ((amb >= 'a' && amb <= 'z') || (amb >= 'A' && amb <= 'Z') ||
                           (amb >= '0' && amb <= '9') || amb == '_' || amb == '-' ||
                           amb == '+' || amb == '.') {
                    saw_ident_before_delim = true;
                    ++p;
                    continue;
                } else {
                    saw_post_quote_garbage = true;
                    if (amb == '\\') {
                        p += consume_escape_len(p, to);
                    } else {
                        ++p;
                    }
                    continue;
                }
            }
            if (amb == '\\') {
                p += consume_escape_len(p, to);
                continue;
            }
            last_non_ws_out = amb;
            if (amb == ',') {
                after_comma = true;
                ++p;
                continue;
            }
            if (amb == ':') {
                after_comma = false;
                ++p;
                continue;
            }
            if (amb == '{' || amb == '[') {
                if (after_comma) {
                    stacks.KeepOnlyTopArray();
                    after_comma = false;
                    if (stacks.empty()) {
                        return false;
                    }
                }
                if (stacks.Push(amb)) {
                    return true;
                }
                ++p;
                continue;
            }
            if (amb == '}' || amb == ']') {
                after_comma = false;
                stacks.Pop(amb);
                ++p;
                continue;
            }
            ++p;
        }
        if (need_delim && to < json.size()) {
            stacks.Clear();
        }
        return false;
    };

    auto step_mid_string_inversions = [&](const ParityStackSet& base_norm, size_t from,
                                          size_t span_end, uint8_t enclosing, bool is_obj_key,
                                          ParityStackSet& mid_inv_out,
                                          char& last_non_ws_out) noexcept -> bool {
        mid_inv_out.Clear();
        last_non_ws_out = 0;
        bool waiting_after_esc_q = false;
        bool after_comma = false;
        size_t p = from;
        while (p < span_end) {
            const char c = json[p];
            if (c == '\\') {
                if (p + 1 < span_end) {
                    if (json[p + 1] == '"') {
                        waiting_after_esc_q = true;
                        p += 2;
                    } else if (json[p + 1] == '\\') {
                        waiting_after_esc_q = false;
                        p += 2;
                    } else {
                        waiting_after_esc_q = false;
                        if (is_role_mid_delim_char(json[p + 1], enclosing, is_obj_key, false)) {
                            mid_inv_out.UnionFrom(base_norm);
                            last_non_ws_out = json[p + 1];
                            after_comma = (json[p + 1] == ',');
                            p += 2;
                        } else {
                            ++p;
                        }
                    }
                } else {
                    waiting_after_esc_q = false;
                    ++p;
                }
                continue;
            }
            if (IsJsonWhitespace(c)) {
                ++p;
                continue;
            }
            if (waiting_after_esc_q) {
                waiting_after_esc_q = false;
                if (is_role_mid_delim_char(c, enclosing, is_obj_key, true)) {
                    mid_inv_out.UnionFrom(base_norm);
                    last_non_ws_out = c;
                    after_comma = (c == ',');
                    if (c == '}' || c == ']') {
                        mid_inv_out.Pop(c);
                    }
                    ++p;
                    continue;
                }
            } else if (p > from && is_role_mid_delim_char(c, enclosing, is_obj_key, false)) {
                mid_inv_out.UnionFrom(base_norm);
                last_non_ws_out = c;
                after_comma = (c == ',');
                ++p;
                continue;
            }
            if (!mid_inv_out.empty()) {
                last_non_ws_out = c;
                if (c == ',') {
                    after_comma = true;
                } else if (c == ':') {
                    after_comma = false;
                } else if (c == '{' || c == '[') {
                    if (after_comma) {
                        mid_inv_out.KeepOnlyTopArray();
                        after_comma = false;
                    }
                    if (!mid_inv_out.empty() && mid_inv_out.Push(c)) {
                        return true;
                    }
                } else if (c == '}' || c == ']') {
                    after_comma = false;
                    mid_inv_out.Pop(c);
                }
            }
            ++p;
        }
        return false;
    };

    size_t p_depth = initial_lex_depth;
    uint8_t p_stack[8] = {};
    for (size_t i = 0; i < init_copy; ++i) {
        p_stack[i] = initial_lex_stack[i];
    }
    uint8_t p_depth9_opener = initial_lex_depth9_opener;
    bool prev_allows_str = amb_error_in_string;
    bool prev_after_bad_comma = false;
    bool prev_was_obj_key_str = pre_error_was_obj_key_str;
    bool prev_was_colon = pre_error_was_colon;
    bool prev_was_value = pre_error_was_value;

    ParityStackSet cur_norm_stacks;
    ParityStackSet active_inv;
    ParityStackSet active_rejoin_inv;

    size_t cur = shallow_error_pos;
    while (cur < json.size()) {
        const char ch = json[cur];
        if (IsJsonWhitespace(ch)) {
            bool saw_ctrl_ws = false;
            while (cur < json.size() && IsJsonWhitespace(json[cur])) {
                if (json[cur] != ' ') {
                    saw_ctrl_ws = true;
                }
                ++cur;
            }
            if (saw_ctrl_ws) {
                rejoin_inv_at_post_quote(cur, true);
            }
            continue;
        }
        if (ch == '\\') {
            size_t esc_len = 1;
            bool can_close_inv_str = true;
            if (cur + 1 < json.size()) {
                const char esc = json[cur + 1];
                if (esc == '\\' || esc == '/' || esc == 'b' || esc == 'f' || esc == 'n' ||
                    esc == 'r' || esc == 't') {
                    esc_len = 2;
                    can_close_inv_str = false;
                } else if (esc == '"') {
                    esc_len = 2;
                } else if (esc == 'u') {
                    uint16_t unused_code = 0;
                    const size_t u_bytes = ValidUnicodeEscapeBytes(json, cur, unused_code);
                    if (u_bytes > 0) {
                        esc_len = u_bytes;
                        can_close_inv_str = false;
                    } else {
                        esc_len = 2;
                        while (cur + esc_len < json.size() &&
                               !IsJsonWhitespace(json[cur + esc_len]) &&
                               json[cur + esc_len] != ',' && json[cur + esc_len] != ':' &&
                               json[cur + esc_len] != '{' && json[cur + esc_len] != '[' &&
                               json[cur + esc_len] != '}' && json[cur + esc_len] != ']' &&
                               json[cur + esc_len] != '"' && json[cur + esc_len] != '\\') {
                            ++esc_len;
                        }
                    }
                } else if (!IsJsonWhitespace(esc) && esc != ',' && esc != ':' && esc != '{' &&
                           esc != '[' && esc != '}' && esc != ']') {
                    esc_len = 2;
                    while (cur + esc_len < json.size() &&
                           !IsJsonWhitespace(json[cur + esc_len]) &&
                           json[cur + esc_len] != ',' && json[cur + esc_len] != ':' &&
                           json[cur + esc_len] != '{' && json[cur + esc_len] != '[' &&
                           json[cur + esc_len] != '}' && json[cur + esc_len] != ']' &&
                           json[cur + esc_len] != '"' && json[cur + esc_len] != '\\') {
                        ++esc_len;
                    }
                }
            }
            if (can_close_inv_str) {
                const char rejoined_ch = rejoin_inv_at_post_quote(cur + esc_len, false);
                if (rejoined_ch == ',' && !(cur + 1 < json.size() && json[cur + 1] == '"')) {
                    inv_val_stacks.Clear();
                    inv_rejoin_val_stacks.Clear();
                    inv_key_stacks.Clear();
                }
            }
            prev_allows_str = false;
            prev_after_bad_comma = false;
            prev_was_obj_key_str = false;
            prev_was_value = false;
            cur += esc_len;
            continue;
        }
        if (ch == '"') {
            const uint8_t enclosing = (p_depth >= 1 && p_depth <= 8) ? p_stack[p_depth - 1] : 0u;
            const bool is_obj_key = (enclosing == '{' && !prev_was_colon);
            cur_norm_stacks = rejoined_norm_stacks;
            if (p_depth <= 8) {
                cur_norm_stacks.InsertExactStack(p_depth, p_stack);
            }
            active_inv = inv_val_stacks;
            active_inv.UnionFrom(inv_key_stacks);
            active_rejoin_inv = inv_rejoin_val_stacks;
            active_rejoin_inv.UnionFrom(inv_key_stacks);
            inv_val_stacks.Clear();
            inv_rejoin_val_stacks.Clear();
            inv_key_stacks.Clear();

            size_t next_pos = 0;
            bool unused_v = false;
            if (ScanJsonString(json, cur, next_pos, unused_v, has_decoded_nul)) {
                const size_t close_q = next_pos - 1;
                const bool clean_close = is_clean_post_quote_role(next_pos, enclosing, is_obj_key);
                if (!prev_allows_str || (prev_after_bad_comma && !clean_close)) {
                    active_inv.UnionFrom(cur_norm_stacks);
                    active_rejoin_inv.UnionFrom(cur_norm_stacks);
                }
                char last_non_ws = 0;
                if (step_stacks_outside_span(active_inv, cur + 1, close_q, true, last_non_ws)) {
                    return true;
                }
                char rejoin_last_non_ws = 0;
                if (step_stacks_outside_span(active_rejoin_inv, cur + 1, close_q, true,
                                             rejoin_last_non_ws)) {
                    return true;
                }
                classify_inv_after_span(active_inv, last_non_ws, false);
                classify_inv_after_span(active_rejoin_inv, rejoin_last_non_ws, true);
                if (!clean_close) {
                    rejoined_norm_stacks.UnionFrom(active_inv);
                    inv_val_stacks.UnionFrom(cur_norm_stacks);
                    inv_rejoin_val_stacks.UnionFrom(cur_norm_stacks);
                    scratch_stacks = cur_norm_stacks;
                    scratch_stacks.KeepOnlyTopObject();
                    inv_key_stacks.UnionFrom(scratch_stacks);
                }
                prev_allows_str = false;
                prev_after_bad_comma = false;
                prev_was_obj_key_str = is_obj_key;
                prev_was_colon = false;
                prev_was_value = true;
                cur = next_pos;
                continue;
            }

            bool found_close_q = false;
            size_t q = (next_pos > cur) ? next_pos : (cur + 1);
            while (q < json.size()) {
                if (json[q] == '\\') {
                    q += (q + 1 < json.size()) ? 2 : 1;
                } else if (json[q] == '"') {
                    found_close_q = true;
                    ++q;
                    break;
                } else {
                    ++q;
                }
            }
            const size_t span_end = found_close_q ? (q - 1) : q;
            const size_t fail_pos = std::min(std::max(next_pos, cur + 1), span_end);
            const bool clean_close =
                !found_close_q || is_clean_post_quote_role(q, enclosing, is_obj_key);
            if (!prev_allows_str || (prev_after_bad_comma && (!found_close_q || !clean_close))) {
                active_inv.UnionFrom(cur_norm_stacks);
                active_rejoin_inv.UnionFrom(cur_norm_stacks);
            }
            char last_non_ws = 0;
            if (step_stacks_outside_span(active_inv, cur + 1, span_end, true, last_non_ws)) {
                return true;
            }
            char rejoin_last_non_ws = 0;
            if (step_stacks_outside_span(active_rejoin_inv, cur + 1, span_end, true,
                                         rejoin_last_non_ws)) {
                return true;
            }
            classify_inv_after_span(active_inv, last_non_ws, false);
            classify_inv_after_span(active_rejoin_inv, rejoin_last_non_ws, true);
            if (fail_pos < span_end) {
                char mid_last_non_ws = 0;
                if (step_mid_string_inversions(cur_norm_stacks, fail_pos, span_end, enclosing,
                                               is_obj_key, active_inv, mid_last_non_ws)) {
                    return true;
                }
                classify_inv_after_span(active_inv, mid_last_non_ws,
                                        !found_close_q || !clean_close);
            }
            if (found_close_q && !clean_close) {
                rejoined_norm_stacks.UnionFrom(inv_val_stacks);
                rejoined_norm_stacks.UnionFrom(inv_key_stacks);
                inv_val_stacks.UnionFrom(cur_norm_stacks);
                inv_rejoin_val_stacks.UnionFrom(cur_norm_stacks);
                scratch_stacks = cur_norm_stacks;
                scratch_stacks.KeepOnlyTopObject();
                inv_key_stacks.UnionFrom(scratch_stacks);
            }
            prev_allows_str = false;
            prev_after_bad_comma = false;
            prev_was_obj_key_str = found_close_q && is_obj_key;
            prev_was_colon = false;
            prev_was_value = found_close_q;
            cur = q;
            continue;
        }
        if (ch == '{' || ch == '[') {
            ++p_depth;
            if (p_depth <= 8) {
                p_stack[p_depth - 1] = static_cast<uint8_t>(ch);
            } else {
                return true;
            }
            if (rejoined_norm_stacks.Push(ch)) {
                return true;
            }
            prev_allows_str = true;
            prev_after_bad_comma = false;
            prev_was_obj_key_str = false;
            prev_was_colon = false;
            prev_was_value = false;
            ++cur;
            continue;
        }
        if (ch == '}' || ch == ']') {
            prev_allows_str = false;
            prev_after_bad_comma = false;
            prev_was_obj_key_str = false;
            prev_was_colon = false;
            prev_was_value = true;
            rejoined_norm_stacks.Pop(ch);
            if (p_depth > 0) {
                const uint8_t expected = (ch == '}') ? '{' : '[';
                if (p_depth <= 8) {
                    if (p_stack[p_depth - 1] == expected) {
                        --p_depth;
                    }
                } else if (p_depth == 9) {
                    if (p_depth9_opener == expected) {
                        p_depth9_opener = 0;
                        --p_depth;
                    }
                } else {
                    --p_depth;
                }
            }
            ++cur;
            continue;
        }
        if (ch == ',') {
            prev_allows_str = true;
            prev_after_bad_comma = !prev_was_value || prev_was_obj_key_str;
            prev_was_obj_key_str = false;
            prev_was_colon = false;
            prev_was_value = false;
            ++cur;
            continue;
        }
        if (ch == ':') {
            if (prev_was_obj_key_str) {
                rejoined_norm_stacks.PruneTopArray();
            }
            const uint8_t enclosing = (p_depth >= 1 && p_depth <= 8) ? p_stack[p_depth - 1] : 0u;
            prev_allows_str = prev_was_obj_key_str;
            prev_after_bad_comma = false;
            prev_was_colon = (enclosing == '{' && prev_was_obj_key_str);
            prev_was_obj_key_str = false;
            prev_was_value = false;
            ++cur;
            continue;
        }
        const size_t cp_bytes = ValidNonEscapeStringCodepointBytes(json, cur);
        if (cp_bytes == 0) {
            size_t bad_end = cur + 1;
            while (bad_end < json.size() && !IsJsonWhitespace(json[bad_end]) &&
                   json[bad_end] != ',' && json[bad_end] != ':' &&
                   json[bad_end] != '{' && json[bad_end] != '[' &&
                   json[bad_end] != '}' && json[bad_end] != ']' &&
                   json[bad_end] != '"' && json[bad_end] != '\\') {
                ++bad_end;
            }
            if (rejoin_inv_at_post_quote(bad_end, false) == ',') {
                inv_val_stacks.Clear();
                inv_rejoin_val_stacks.Clear();
                inv_key_stacks.Clear();
            }
            prev_allows_str = false;
            prev_after_bad_comma = false;
            prev_was_obj_key_str = false;
            prev_was_value = false;
            cur = bad_end;
            continue;
        }
        const bool is_num_or_lit =
            cp_bytes == 1 && ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
                              (ch >= 'A' && ch <= 'Z') || ch == '-' || ch == '+' || ch == '.');
        prev_allows_str = false;
        prev_after_bad_comma = false;
        prev_was_obj_key_str = false;
        if (is_num_or_lit) {
            prev_was_colon = false;
        }
        prev_was_value = is_num_or_lit;
        cur += cp_bytes;
    }
    return false;
}

bool HasDuplicateKeys(const cJSON* object) {
    if (!cJSON_IsObject(object)) {
        return false;
    }
    std::unordered_set<std::string> keys;
    for (const cJSON* child = object->child; child != nullptr; child = child->next) {
        if (child->string == nullptr || !keys.insert(child->string).second) {
            return true;
        }
    }
    return false;
}

bool HasOnlyKeys(const cJSON* object, std::initializer_list<std::string_view> allowed) {
    if (!cJSON_IsObject(object) || HasDuplicateKeys(object)) {
        return false;
    }
    for (const cJSON* child = object->child; child != nullptr; child = child->next) {
        if (child->string == nullptr) {
            return false;
        }
        const std::string_view key(child->string);
        bool found = false;
        for (const std::string_view candidate : allowed) {
            if (key == candidate) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

bool ReadUint32Value(const cJSON* value, uint32_t& output) {
    if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) ||
        value->valuedouble < 0 || std::floor(value->valuedouble) != value->valuedouble ||
        value->valuedouble > static_cast<double>(std::numeric_limits<uint32_t>::max())) {
        return false;
    }
    output = static_cast<uint32_t>(value->valuedouble);
    return true;
}

bool ReadUint32(const cJSON* object, const char* key, uint32_t& output) {
    return ReadUint32Value(cJSON_GetObjectItemCaseSensitive(object, key), output);
}

bool ReadStringValue(const cJSON* value, std::string& output) {
    if (!cJSON_IsString(value) || value->valuestring == nullptr) {
        return false;
    }
    output = value->valuestring;
    return IsValidHomeUtf8(output);
}

bool ReadString(const cJSON* object, const char* key, std::string& output) {
    return ReadStringValue(cJSON_GetObjectItemCaseSensitive(object, key), output);
}

bool VerifyCJsonRootVersionCrossCheck(const cJSON* root, uint32_t expected_version) {
    if (!cJSON_IsObject(root)) {
        return false;
    }
    size_t v_key_count = 0;
    const cJSON* v_node = nullptr;
    for (const cJSON* child = root->child; child != nullptr; child = child->next) {
        if (child->string != nullptr && std::string_view(child->string) == "v") {
            ++v_key_count;
            v_node = child;
        }
    }
    if (v_key_count != 1 || v_node == nullptr) {
        return false;
    }
    uint32_t parsed_v = 0;
    return ReadUint32Value(v_node, parsed_v) && parsed_v == expected_version;
}

bool AddOwnedItem(cJSON* parent, JsonPtr child) {
    if (parent == nullptr || child == nullptr) {
        return false;
    }
    cJSON* raw = child.release();
    if (!cJSON_AddItemToArray(parent, raw)) {
        cJSON_Delete(raw);
        return false;
    }
    return true;
}

HomeLayoutDecodeStatus DecodeV1Tree(const cJSON* root, HomeLayout& out_layout) {
    if (!HasOnlyKeys(root, {"v", "rev", "items"})) {
        return HomeLayoutDecodeStatus::kMalformed;
    }

    uint32_t revision = 0;
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!ReadUint32(root, "rev", revision) || !cJSON_IsArray(items)) {
        return HomeLayoutDecodeStatus::kMalformed;
    }

    HomeLayout layout;
    layout.version = kHomeLayoutSchemaVersion;
    layout.revision = revision;
    const cJSON* json_item = nullptr;
    cJSON_ArrayForEach(json_item, items) {
        if (!cJSON_IsObject(json_item) || HasDuplicateKeys(json_item)) {
            return HomeLayoutDecodeStatus::kMalformed;
        }

        std::string type;
        std::string id;
        if (!ReadString(json_item, "type", type) || !ReadString(json_item, "id", id) ||
            id.empty()) {
            return HomeLayoutDecodeStatus::kMalformed;
        }

        if (type == "app") {
            if (!HasOnlyKeys(json_item, {"type", "id"})) {
                return HomeLayoutDecodeStatus::kMalformed;
            }
            layout.items.push_back(HomeLayoutItem::App(std::move(id)));
            continue;
        }
        if (type != "folder") {
            return HomeLayoutDecodeStatus::kMalformed;
        }
        if (!HasOnlyKeys(json_item, {"type", "id", "name", "apps"})) {
            return HomeLayoutDecodeStatus::kMalformed;
        }

        std::string name;
        const cJSON* apps = cJSON_GetObjectItemCaseSensitive(json_item, "apps");
        if (!IsValidHomeFolderId(id) || !ReadString(json_item, "name", name) ||
            !IsValidHomeFolderName(name) || !cJSON_IsArray(apps)) {
            return HomeLayoutDecodeStatus::kMalformed;
        }

        std::vector<std::string> app_ids;
        const cJSON* app_id = nullptr;
        cJSON_ArrayForEach(app_id, apps) {
            std::string value;
            if (!ReadStringValue(app_id, value) || value.empty()) {
                return HomeLayoutDecodeStatus::kMalformed;
            }
            app_ids.push_back(std::move(value));
        }
        layout.items.push_back(
            HomeLayoutItem::Folder(std::move(id), std::move(name), std::move(app_ids)));
    }

    out_layout = std::move(layout);
    return HomeLayoutDecodeStatus::kOk;
}

HomeLayoutDecodeStatus DecodeV2Tree(const cJSON* root, HomeLayoutDocument& out_doc) {
    if (!HasOnlyKeys(root, {"v", "rev", "pages", "overflow"})) {
        return HomeLayoutDecodeStatus::kMalformed;
    }

    uint32_t revision = 0;
    const cJSON* pages_node = cJSON_GetObjectItemCaseSensitive(root, "pages");
    if (!ReadUint32(root, "rev", revision) || !cJSON_IsArray(pages_node)) {
        return HomeLayoutDecodeStatus::kMalformed;
    }

    HomeLayoutDocument doc;
    doc.version = kHomeLayoutSchemaVersionV2;
    doc.revision = revision;

    std::unordered_set<std::string> widget_iids;
    const cJSON* page_node = nullptr;
    cJSON_ArrayForEach(page_node, pages_node) {
        if (!cJSON_IsArray(page_node) || doc.pages.size() >= kHomeMaxPages) {
            return HomeLayoutDecodeStatus::kMalformed;
        }

        HomeLayoutPage page;
        uint16_t page_mask = 0;
        const cJSON* tuple_node = nullptr;
        cJSON_ArrayForEach(tuple_node, page_node) {
            if (!cJSON_IsArray(tuple_node)) {
                return HomeLayoutDecodeStatus::kMalformed;
            }

            std::vector<const cJSON*> elems;
            for (const cJSON* elem = tuple_node->child; elem != nullptr; elem = elem->next) {
                elems.push_back(elem);
                if (elems.size() > 7) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
            }
            if (elems.size() < 3) {
                return HomeLayoutDecodeStatus::kMalformed;
            }

            std::string tag;
            if (!ReadStringValue(elems[0], tag)) {
                return HomeLayoutDecodeStatus::kMalformed;
            }

            if (tag == "a") {
                if (elems.size() != 3) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                std::string app_id;
                uint32_t cell = 0;
                if (!ReadStringValue(elems[1], app_id) || app_id.empty() ||
                    !ReadUint32Value(elems[2], cell) || cell >= kHomeCellsPerPage) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                const auto bit = static_cast<uint16_t>(1u << cell);
                if ((page_mask & bit) != 0u) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                page_mask = static_cast<uint16_t>(page_mask | bit);
                page.entries.push_back(
                    HomePageEntry::App(std::move(app_id), static_cast<uint8_t>(cell)));
                continue;
            }

            if (tag == "f") {
                if (elems.size() != 5 || !cJSON_IsArray(elems[4])) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                std::string folder_id;
                std::string folder_name;
                uint32_t cell = 0;
                if (!ReadStringValue(elems[1], folder_id) || !IsValidHomeFolderId(folder_id) ||
                    !ReadStringValue(elems[2], folder_name) ||
                    !IsValidHomeFolderName(folder_name) ||
                    !ReadUint32Value(elems[3], cell) || cell >= kHomeCellsPerPage) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                const auto bit = static_cast<uint16_t>(1u << cell);
                if ((page_mask & bit) != 0u) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }

                std::vector<std::string> folder_apps;
                for (const cJSON* app_node = elems[4]->child; app_node != nullptr;
                     app_node = app_node->next) {
                    std::string app_id;
                    if (!ReadStringValue(app_node, app_id) || app_id.empty() ||
                        folder_apps.size() >= kHomeFolderMaxApps) {
                        return HomeLayoutDecodeStatus::kMalformed;
                    }
                    folder_apps.push_back(std::move(app_id));
                }
                if (folder_apps.empty()) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                page_mask = static_cast<uint16_t>(page_mask | bit);
                page.entries.push_back(HomePageEntry::Folder(
                    std::move(folder_id), std::move(folder_name), static_cast<uint8_t>(cell),
                    std::move(folder_apps)));
                continue;
            }

            if (tag == "w") {
                if (elems.size() != 6 && elems.size() != 7) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                std::string widget_id;
                std::string widget_iid;
                uint32_t cell = 0;
                uint32_t width = 0;
                uint32_t height = 0;
                if (!ReadStringValue(elems[1], widget_id) || !IsValidHomeWidgetId(widget_id) ||
                    !ReadStringValue(elems[2], widget_iid) || !IsValidHomeWidgetIid(widget_iid) ||
                    !ReadUint32Value(elems[3], cell) || cell >= kHomeCellsPerPage ||
                    !ReadUint32Value(elems[4], width) || width > 2 ||
                    !ReadUint32Value(elems[5], height) || height > 2) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                const auto w8 = static_cast<uint8_t>(width);
                const auto h8 = static_cast<uint8_t>(height);
                if (!IsValidHomeWidgetDimensions(w8, h8)) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                uint16_t mask = 0;
                if (!ComputeHomeCellMask(static_cast<uint8_t>(cell), w8, h8, mask) ||
                    (page_mask & mask) != 0u) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }

                std::string param;
                if (elems.size() == 7) {
                    if (!ReadStringValue(elems[6], param) || param.empty() ||
                        param.size() > kHomeWidgetParamMaxBytes) {
                        return HomeLayoutDecodeStatus::kMalformed;
                    }
                }
                if (!widget_iids.insert(widget_iid).second) {
                    return HomeLayoutDecodeStatus::kMalformed;
                }
                page_mask = static_cast<uint16_t>(page_mask | mask);
                page.entries.push_back(HomePageEntry::Widget(
                    std::move(widget_id), std::move(widget_iid), static_cast<uint8_t>(cell), w8,
                    h8, std::move(param)));
                continue;
            }

            return HomeLayoutDecodeStatus::kMalformed;
        }

        std::sort(page.entries.begin(), page.entries.end(),
                  [](const HomePageEntry& lhs, const HomePageEntry& rhs) {
                      return lhs.cell < rhs.cell;
                  });
        doc.pages.push_back(std::move(page));
    }

    if (doc.pages.empty()) {
        return HomeLayoutDecodeStatus::kMalformed;
    }

    const cJSON* overflow_node = cJSON_GetObjectItemCaseSensitive(root, "overflow");
    if (overflow_node != nullptr) {
        if (!cJSON_IsArray(overflow_node)) {
            return HomeLayoutDecodeStatus::kMalformed;
        }
        const cJSON* app_node = nullptr;
        cJSON_ArrayForEach(app_node, overflow_node) {
            std::string app_id;
            if (!ReadStringValue(app_node, app_id) || app_id.empty()) {
                return HomeLayoutDecodeStatus::kMalformed;
            }
            doc.overflow.push_back(std::move(app_id));
        }
    }

    out_doc = std::move(doc);
    return HomeLayoutDecodeStatus::kOk;
}

}  // namespace

RootSchemaScanResult ScanRootSchemaVersion(std::string_view json) noexcept {
    RootSchemaScanResult result;
    if (json.size() > kHomeLayoutMaxJsonBytes) {
        result.status = HomeLayoutDecodeStatus::kTooLarge;
        return result;
    }

    const bool has_raw_nul = (json.find('\0') != std::string_view::npos);
    size_t pos = 0;
    if (json.size() >= 3 &&
        static_cast<unsigned char>(json[0]) == 0xEFu &&
        static_cast<unsigned char>(json[1]) == 0xBBu &&
        static_cast<unsigned char>(json[2]) == 0xBFu) {
        pos = 3;
    }

    enum class GrammarState : uint8_t {
        kExpectRootValue,
        kExpectObjKeyOrEnd,
        kExpectObjKey,
        kExpectColon,
        kExpectValue,
        kExpectCommaOrObjEnd,
        kExpectArrValueOrEnd,
        kExpectCommaOrArrEnd,
        kExpectEof,
    };

    uint8_t container_stack[8] = {};
    uint8_t depth9_opener = 0;
    size_t depth = 0;
    GrammarState state = GrammarState::kExpectRootValue;
    bool pending_root_v_value = false;
    bool bracket_mismatch_or_underflow = false;
    bool unclosed_or_bad_escape = false;
    size_t shallow_error_pos = json.size();
    bool amb_error_in_string = false;
    bool prev_token_was_string = false;
    size_t last_string_open_quote_pos = 0;
    size_t last_string_close_quote_pos = 0;

    RootVersionBucket pre_deep{};
    RootVersionBucket post_deep{};
    auto current_bucket = [&]() -> RootVersionBucket& {
        return result.depth_exceeded_8 ? post_deep : pre_deep;
    };

    auto finish_value_in_parent = [&]() {
        if (depth == 0) {
            state = GrammarState::kExpectEof;
        } else if (container_stack[depth - 1] == '{') {
            state = GrammarState::kExpectCommaOrObjEnd;
        } else {
            state = GrammarState::kExpectCommaOrArrEnd;
        }
    };

    auto record_shallow_error = [&](size_t err_pos) {
        if (!result.syntax_error) {
            result.syntax_error = true;
            shallow_error_pos = err_pos;
        }
        const size_t tail_scan_pos =
            (prev_token_was_string && !amb_error_in_string) ? last_string_close_quote_pos : err_pos;
        if (TailContainsDecodedVKey(json, tail_scan_pos)) {
            result.root_boundary_unreliable = true;
        }
    };

    while (pos < json.size() && !result.syntax_error) {
        if (depth > 8) {
            while (pos < json.size() && IsJsonWhitespace(json[pos])) {
                ++pos;
            }
            if (pos >= json.size()) {
                break;
            }
            const char ch = json[pos];
            if (ch == '\\') {
                unclosed_or_bad_escape = true;
                result.syntax_error = true;
                shallow_error_pos = pos;
                break;
            }
            if (ch == '"') {
                size_t next_pos = 0;
                bool unused_v = false;
                if (!ScanJsonString(json, pos, next_pos, unused_v, result.has_decoded_nul)) {
                    unclosed_or_bad_escape = true;
                    result.syntax_error = true;
                    shallow_error_pos = pos;
                    break;
                }
                pos = next_pos;
                continue;
            }
            if (ch == '{' || ch == '[') {
                ++depth;
                ++pos;
                continue;
            }
            if (ch == '}' || ch == ']') {
                if (depth == 9) {
                    const uint8_t expected = (ch == '}') ? '{' : '[';
                    if (depth9_opener != expected) {
                        bracket_mismatch_or_underflow = true;
                        result.syntax_error = true;
                        shallow_error_pos = pos;
                        break;
                    }
                    depth9_opener = 0;
                }
                --depth;
                ++pos;
                if (depth == 8) {
                    prev_token_was_string = false;
                    finish_value_in_parent();
                }
                continue;
            }
            ++pos;
            continue;
        }

        while (pos < json.size() && IsJsonWhitespace(json[pos])) {
            ++pos;
        }
        if (pos >= json.size()) {
            break;
        }

        const char ch = json[pos];
        switch (state) {
            case GrammarState::kExpectObjKeyOrEnd:
                if (ch == '}') {
                    if (container_stack[depth - 1] != '{') {
                        record_shallow_error(pos);
                        break;
                    }
                    --depth;
                    ++pos;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                [[fallthrough]];

            case GrammarState::kExpectObjKey: {
                if (ch != '"') {
                    record_shallow_error(pos);
                    break;
                }
                size_t next_pos = 0;
                bool is_v = false;
                if (!ScanJsonString(json, pos, next_pos, is_v, result.has_decoded_nul)) {
                    unclosed_or_bad_escape = true;
                    amb_error_in_string = true;
                    record_shallow_error(pos);
                    break;
                }
                if (depth == 1 && is_v) {
                    ++current_bucket().count;
                    pending_root_v_value = true;
                } else {
                    pending_root_v_value = false;
                }
                prev_token_was_string = true;
                last_string_open_quote_pos = pos;
                last_string_close_quote_pos = next_pos - 1;
                pos = next_pos;
                state = GrammarState::kExpectColon;
                break;
            }

            case GrammarState::kExpectColon:
                if (ch != ':') {
                    if (pending_root_v_value) {
                        current_bucket().any_invalid_type = true;
                        pending_root_v_value = false;
                    }
                    record_shallow_error(pos);
                    break;
                }
                ++pos;
                prev_token_was_string = false;
                state = GrammarState::kExpectValue;
                break;

            case GrammarState::kExpectArrValueOrEnd:
                if (ch == ']') {
                    if (container_stack[depth - 1] != '[') {
                        record_shallow_error(pos);
                        break;
                    }
                    --depth;
                    ++pos;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                [[fallthrough]];

            case GrammarState::kExpectRootValue:
            case GrammarState::kExpectValue: {
                const bool checking_root_v = (depth == 1 && pending_root_v_value);
                pending_root_v_value = false;
                if (checking_root_v) {
                    RootVersionBucket& bucket = current_bucket();
                    if (ch >= '0' && ch <= '9') {
                        size_t next_pos = 0;
                        bool is_uint = false;
                        uint32_t uint_val = 0;
                        bool overflow = false;
                        const bool num_ok =
                            ScanJsonNumber(json, pos, next_pos, is_uint, uint_val, overflow);
                        const bool bad_delim =
                            num_ok && next_pos < json.size() &&
                            !IsJsonWhitespace(json[next_pos]) && json[next_pos] != ',' &&
                            json[next_pos] != '}';
                        if (!num_ok || bad_delim) {
                            bucket.any_invalid_type = true;
                            record_shallow_error(num_ok ? next_pos : pos);
                            break;
                        }
                        if (!is_uint) {
                            bucket.any_invalid_type = true;
                        } else if (overflow) {
                            bucket.any_unsupported = true;
                            bucket.any_overflow = true;
                        } else if (uint_val == 0u || uint_val >= 3u) {
                            bucket.any_unsupported = true;
                            if (bucket.first_unsupported == 0u) {
                                bucket.first_unsupported = uint_val;
                            }
                        } else {
                            bucket.last_known = uint_val;
                        }
                        pos = next_pos;
                        prev_token_was_string = false;
                        finish_value_in_parent();
                        break;
                    }
                    bucket.any_invalid_type = true;
                }

                if (ch == '{') {
                    ++depth;
                    ++pos;
                    prev_token_was_string = false;
                    if (depth <= 8) {
                        container_stack[depth - 1] = '{';
                        state = GrammarState::kExpectObjKeyOrEnd;
                    } else {
                        result.depth_exceeded_8 = true;
                        if (depth == 9) {
                            depth9_opener = '{';
                        }
                    }
                    break;
                }
                if (ch == '[') {
                    ++depth;
                    ++pos;
                    prev_token_was_string = false;
                    if (depth <= 8) {
                        container_stack[depth - 1] = '[';
                        state = GrammarState::kExpectArrValueOrEnd;
                    } else {
                        result.depth_exceeded_8 = true;
                        if (depth == 9) {
                            depth9_opener = '[';
                        }
                    }
                    break;
                }
                if (ch == '"') {
                    size_t next_pos = 0;
                    bool unused_v = false;
                    if (!ScanJsonString(json, pos, next_pos, unused_v, result.has_decoded_nul)) {
                        unclosed_or_bad_escape = true;
                        amb_error_in_string = true;
                        record_shallow_error(pos);
                        break;
                    }
                    prev_token_was_string = true;
                    last_string_open_quote_pos = pos;
                    last_string_close_quote_pos = next_pos - 1;
                    pos = next_pos;
                    finish_value_in_parent();
                    break;
                }
                if (ch == '-' || (ch >= '0' && ch <= '9')) {
                    size_t next_pos = 0;
                    bool unused_uint = false;
                    uint32_t unused_val = 0;
                    bool unused_ovf = false;
                    if (!ScanJsonNumber(json, pos, next_pos, unused_uint, unused_val,
                                        unused_ovf)) {
                        record_shallow_error(pos);
                        break;
                    }
                    pos = next_pos;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                if (ch == 't' && pos + 4 <= json.size() && json.substr(pos, 4) == "true") {
                    pos += 4;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                if (ch == 'f' && pos + 5 <= json.size() && json.substr(pos, 5) == "false") {
                    pos += 5;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                if (ch == 'n' && pos + 4 <= json.size() && json.substr(pos, 4) == "null") {
                    pos += 4;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                record_shallow_error(pos);
                break;
            }

            case GrammarState::kExpectCommaOrObjEnd:
                if (ch == ',') {
                    ++pos;
                    prev_token_was_string = false;
                    state = GrammarState::kExpectObjKey;
                    break;
                }
                if (ch == '}') {
                    if (container_stack[depth - 1] != '{') {
                        record_shallow_error(pos);
                        break;
                    }
                    --depth;
                    ++pos;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                record_shallow_error(pos);
                break;

            case GrammarState::kExpectCommaOrArrEnd:
                if (ch == ',') {
                    ++pos;
                    prev_token_was_string = false;
                    state = GrammarState::kExpectValue;
                    break;
                }
                if (ch == ']') {
                    if (container_stack[depth - 1] != '[') {
                        record_shallow_error(pos);
                        break;
                    }
                    --depth;
                    ++pos;
                    prev_token_was_string = false;
                    finish_value_in_parent();
                    break;
                }
                record_shallow_error(pos);
                break;

            case GrammarState::kExpectEof:
                record_shallow_error(pos);
                break;
        }
    }

    if (!result.syntax_error && state != GrammarState::kExpectEof) {
        if (pending_root_v_value) {
            current_bucket().any_invalid_type = true;
            pending_root_v_value = false;
        }
        if (depth <= 8) {
            record_shallow_error(pos);
        } else {
            result.syntax_error = true;
            shallow_error_pos = pos;
        }
    }

    // Unconditional post-syntax_error lexical tail scan over remaining bytes to verify
    // container_stack, depth9_opener, depth_exceeded_8, and string/escape balance for Rule ①.
    if (result.syntax_error && shallow_error_pos < json.size()) {
        const size_t initial_lex_depth = depth;
        uint8_t initial_lex_stack[8] = {};
        const size_t init_copy = std::min<size_t>(initial_lex_depth, 8);
        for (size_t i = 0; i < init_copy; ++i) {
            initial_lex_stack[i] = container_stack[i];
        }
        const uint8_t initial_lex_depth9_opener = depth9_opener;

        bool has_unclosed_quote_at_eof = false;
        size_t lex = shallow_error_pos;
        while (lex < json.size()) {
            const char ch = json[lex];
            if (ch == '\\') {
                unclosed_or_bad_escape = true;
                if (lex + 1 < json.size() &&
                    (json[lex + 1] == '"' || json[lex + 1] == '\\')) {
                    lex += 2;
                } else {
                    ++lex;
                }
                continue;
            }
            if (ch == '"') {
                size_t next_pos = 0;
                bool unused_v = false;
                if (ScanJsonString(json, lex, next_pos, unused_v, result.has_decoded_nul)) {
                    lex = next_pos;
                    continue;
                }
                unclosed_or_bad_escape = true;
                bool found_close_q = false;
                size_t q = (next_pos > lex) ? next_pos : (lex + 1);
                while (q < json.size()) {
                    if (json[q] == '\\') {
                        q += (q + 1 < json.size()) ? 2 : 1;
                    } else if (json[q] == '"') {
                        found_close_q = true;
                        ++q;
                        break;
                    } else {
                        ++q;
                    }
                }
                if (!found_close_q) {
                    has_unclosed_quote_at_eof = true;
                }
                lex = q;
                continue;
            }
            if (ch == '{' || ch == '[') {
                ++depth;
                if (depth <= 8) {
                    container_stack[depth - 1] = static_cast<uint8_t>(ch);
                } else {
                    result.depth_exceeded_8 = true;
                    if (depth == 9) {
                        depth9_opener = static_cast<uint8_t>(ch);
                    }
                }
                ++lex;
                continue;
            }
            if (ch == '}' || ch == ']') {
                if (depth == 0) {
                    bracket_mismatch_or_underflow = true;
                    ++lex;
                    continue;
                }
                const uint8_t expected = (ch == '}') ? '{' : '[';
                if (depth <= 8) {
                    if (container_stack[depth - 1] != expected) {
                        bracket_mismatch_or_underflow = true;
                        ++lex;
                        continue;
                    }
                } else if (depth == 9) {
                    if (depth9_opener != expected) {
                        bracket_mismatch_or_underflow = true;
                        ++lex;
                        continue;
                    }
                    depth9_opener = 0;
                }
                --depth;
                ++lex;
                continue;
            }
            ++lex;
        }

        // O(N) 2-state bitmask parity pass (noinline to keep ScanRootSchemaVersion stack tiny).
        if ((unclosed_or_bad_escape || depth != 0 || bracket_mismatch_or_underflow ||
             has_raw_nul) &&
            !result.depth_exceeded_8) {
            const uint8_t pre_error_enclosing =
                (initial_lex_depth >= 1 && initial_lex_depth <= 8)
                    ? initial_lex_stack[initial_lex_depth - 1]
                    : 0u;
            const bool pre_error_was_obj_key_str =
                prev_token_was_string && !amb_error_in_string &&
                state == GrammarState::kExpectColon;
            const bool pre_error_unclean_str_close =
                prev_token_was_string && !amb_error_in_string && shallow_error_pos < json.size() &&
                (has_unclosed_quote_at_eof ||
                 ValidStringContainsRoleDelim(json, last_string_open_quote_pos,
                                              last_string_close_quote_pos, pre_error_enclosing,
                                              pre_error_was_obj_key_str));
            const bool pre_error_was_colon =
                (state == GrammarState::kExpectValue) && (pre_error_enclosing == '{');
            const bool pre_error_was_value =
                !amb_error_in_string &&
                (prev_token_was_string || state == GrammarState::kExpectCommaOrObjEnd ||
                 state == GrammarState::kExpectCommaOrArrEnd);
            if (ScanInvertedParityDepthExceeds8(
                    json, shallow_error_pos, initial_lex_depth, initial_lex_stack,
                    initial_lex_depth9_opener, has_unclosed_quote_at_eof, amb_error_in_string,
                    pre_error_unclean_str_close, pre_error_was_obj_key_str, pre_error_was_colon,
                    pre_error_was_value, result.has_decoded_nul)) {
                result.depth_exceeded_8 = true;
            }
        }
    }

    const bool rule1_unreliable =
        result.depth_exceeded_8 &&
        (depth != 0 || bracket_mismatch_or_underflow || unclosed_or_bad_escape || has_raw_nul);
    if (rule1_unreliable) {
        result.root_boundary_unreliable = true;
    }

    RootVersionBucket reliable = pre_deep;
    if (!rule1_unreliable) {
        reliable.count += post_deep.count;
        reliable.any_unsupported = reliable.any_unsupported || post_deep.any_unsupported;
        reliable.any_overflow = reliable.any_overflow || post_deep.any_overflow;
        if (reliable.first_unsupported == 0u && post_deep.first_unsupported != 0u) {
            reliable.first_unsupported = post_deep.first_unsupported;
        }
        reliable.any_invalid_type = reliable.any_invalid_type || post_deep.any_invalid_type;
        if (post_deep.last_known != 0u) {
            reliable.last_known = post_deep.last_known;
        }
    }

    result.root_v_count = reliable.count;
    result.version_overflow = reliable.any_overflow;

    // Category 1: Any reliable root "v" is 0, >= 3, or overflowed.
    if (reliable.any_unsupported) {
        result.category = RootSchemaScanCategory::kUnsupportedVersion;
        result.status = HomeLayoutDecodeStatus::kUnsupportedVersion;
        result.version = reliable.any_overflow ? 0u : reliable.first_unsupported;
        return result;
    }

    // Category 2: Duplicate root "v" or root "v" value not a valid non-negative integer.
    if (reliable.count > 1 || reliable.any_invalid_type) {
        result.category = RootSchemaScanCategory::kInvalidRootVersion;
        result.status = HomeLayoutDecodeStatus::kUnsafeToDecode;
        return result;
    }

    // Category 3: Root "v" unconfirmed or root_boundary_unreliable.
    if (reliable.count != 1 || result.root_boundary_unreliable ||
        (reliable.last_known != kHomeLayoutSchemaVersionV1 &&
         reliable.last_known != kHomeLayoutSchemaVersionV2)) {
        result.category = RootSchemaScanCategory::kUnconfirmedRoot;
        result.status = HomeLayoutDecodeStatus::kUnsafeToDecode;
        return result;
    }

    result.version = reliable.last_known;

    // Category 4: Unique reliable v in {1, 2} AND zero-alloc pass proved syntax/depth>8/raw-NUL error.
    if (result.syntax_error || result.depth_exceeded_8 || has_raw_nul) {
        result.category = RootSchemaScanCategory::kKnownVersionSyntaxError;
        result.status = HomeLayoutDecodeStatus::kMalformed;
        return result;
    }

    // Proceeds to Stage 2 cJSON (Categories 5 and 6).
    result.category = RootSchemaScanCategory::kKnownVersionSyntaxValid;
    result.status = HomeLayoutDecodeStatus::kOk;
    return result;
}

HomeLayoutDocumentDecodeResult DecodeHomeLayoutDocument(std::string_view json) {
    HomeLayoutDocumentDecodeResult result;
    if (json.size() > kHomeLayoutMaxJsonBytes) {
        result.status = HomeLayoutDecodeStatus::kTooLarge;
        return result;
    }

    const RootSchemaScanResult scan = ScanRootSchemaVersion(json);
    result.source_version = scan.version;
    if (scan.category != RootSchemaScanCategory::kKnownVersionSyntaxValid) {
        result.status = scan.status;
        return result;
    }

#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        std::string terminated(json);
        JsonPtr root(cJSON_ParseWithLengthOpts(terminated.c_str(), terminated.size() + 1, nullptr,
                                               true));
        if (root == nullptr) {
            result.status = HomeLayoutDecodeStatus::kResourceError;
            return result;
        }
        if (!VerifyCJsonRootVersionCrossCheck(root.get(), scan.version)) {
            result.status = HomeLayoutDecodeStatus::kUnsafeToDecode;
            return result;
        }

        if (scan.has_decoded_nul || HasDuplicateKeys(root.get())) {
            result.status = HomeLayoutDecodeStatus::kMalformed;
            return result;
        }

        if (scan.version == kHomeLayoutSchemaVersionV1) {
            HomeLayout v1;
            const HomeLayoutDecodeStatus v1_status = DecodeV1Tree(root.get(), v1);
            if (v1_status != HomeLayoutDecodeStatus::kOk) {
                result.status = v1_status;
                return result;
            }
            result.v1_layout = v1;
            HomeLayoutDocument converted;
            converted.version = kHomeLayoutSchemaVersionV2;
            converted.revision = v1.revision;
            for (size_t idx = 0; idx < v1.items.size(); ++idx) {
                const auto& item = v1.items[idx];
                if (idx < kHomeMaxManagedSlots) {
                    const size_t page = idx / kHomeCellsPerPage;
                    const auto cell = static_cast<uint8_t>(idx % kHomeCellsPerPage);
                    if (converted.pages.size() <= page) {
                        converted.pages.resize(page + 1);
                    }
                    if (item.type == HomeLayoutItemType::kApp) {
                        converted.pages[page].entries.push_back(HomePageEntry::App(item.id, cell));
                    } else {
                        converted.pages[page].entries.push_back(
                            HomePageEntry::Folder(item.id, item.name, cell, item.apps));
                    }
                } else if (item.type == HomeLayoutItemType::kApp) {
                    converted.overflow.push_back(item.id);
                } else {
                    for (const auto& folder_app : item.apps) {
                        converted.overflow.push_back(folder_app);
                    }
                }
            }
            if (converted.pages.empty()) {
                converted.pages.resize(1);
            }
            result.document = std::move(converted);
            result.status = HomeLayoutDecodeStatus::kOk;
            return result;
        }

        HomeLayoutDocument doc;
        const HomeLayoutDecodeStatus v2_status = DecodeV2Tree(root.get(), doc);
        if (v2_status != HomeLayoutDecodeStatus::kOk) {
            result.status = v2_status;
            return result;
        }
        result.document = std::move(doc);
        result.status = HomeLayoutDecodeStatus::kOk;
        return result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        result.status = HomeLayoutDecodeStatus::kResourceError;
        return result;
    }
#endif
}

HomeLayoutDecodeResult DecodeHomeLayout(std::string_view json) {
    HomeLayoutDecodeResult result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        HomeLayoutDocumentDecodeResult doc_result = DecodeHomeLayoutDocument(json);
        result.status = doc_result.status;
        result.source_version = doc_result.source_version;
        if (doc_result.status != HomeLayoutDecodeStatus::kOk) {
            return result;
        }
        if (doc_result.source_version == kHomeLayoutSchemaVersionV1) {
            result.layout = std::move(doc_result.v1_layout);
        } else {
            result.layout = DocumentToHomeLayout(doc_result.document);
        }
        return result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        result.layout = HomeLayout{};
        result.status = HomeLayoutDecodeStatus::kResourceError;
        return result;
    }
#endif
}

HomeLayoutEncodeResult EncodeHomeLayoutDocument(const HomeLayoutDocument& doc) {
    HomeLayoutEncodeResult result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        if (ValidateHomeLayoutDocument(doc) != HomeLayoutValidationStatus::kOk) {
            result.status = HomeLayoutEncodeStatus::kInvalidModel;
            return result;
        }
        if (!FitsEncodedLimit(doc, doc.revision)) {
            result.status = HomeLayoutEncodeStatus::kTooLarge;
            return result;
        }

        JsonPtr root(cJSON_CreateObject());
        if (root == nullptr ||
            cJSON_AddNumberToObject(root.get(), "v", kHomeLayoutSchemaVersionV2) == nullptr ||
            cJSON_AddNumberToObject(root.get(), "rev", doc.revision) == nullptr) {
            result.status = HomeLayoutEncodeStatus::kOutOfMemory;
            return result;
        }

        cJSON* pages_array = cJSON_AddArrayToObject(root.get(), "pages");
        if (pages_array == nullptr) {
            result.status = HomeLayoutEncodeStatus::kOutOfMemory;
            return result;
        }

        for (const auto& page : doc.pages) {
            JsonPtr page_array(cJSON_CreateArray());
            if (page_array == nullptr) {
                result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                return result;
            }

            std::vector<HomePageEntry> sorted = page.entries;
            std::sort(sorted.begin(), sorted.end(),
                      [](const HomePageEntry& lhs, const HomePageEntry& rhs) {
                          return lhs.cell < rhs.cell;
                      });

            for (const auto& entry : sorted) {
                JsonPtr tuple(cJSON_CreateArray());
                if (tuple == nullptr) {
                    result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                    return result;
                }

                if (entry.type == HomeLayoutItemType::kApp) {
                    if (!AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateString("a"))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateString(entry.id.c_str()))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateNumber(entry.cell)))) {
                        result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                        return result;
                    }
                } else if (entry.type == HomeLayoutItemType::kFolder) {
                    JsonPtr apps_array(cJSON_CreateArray());
                    if (apps_array == nullptr) {
                        result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                        return result;
                    }
                    for (const auto& app_id : entry.apps) {
                        if (!AddOwnedItem(apps_array.get(),
                                          JsonPtr(cJSON_CreateString(app_id.c_str())))) {
                            result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                            return result;
                        }
                    }
                    if (!AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateString("f"))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateString(entry.id.c_str()))) ||
                        !AddOwnedItem(tuple.get(),
                                      JsonPtr(cJSON_CreateString(entry.name.c_str()))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateNumber(entry.cell))) ||
                        !AddOwnedItem(tuple.get(), std::move(apps_array))) {
                        result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                        return result;
                    }
                } else if (entry.type == HomeLayoutItemType::kWidget) {
                    if (!AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateString("w"))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateString(entry.id.c_str()))) ||
                        !AddOwnedItem(tuple.get(),
                                      JsonPtr(cJSON_CreateString(entry.iid.c_str()))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateNumber(entry.cell))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateNumber(entry.width))) ||
                        !AddOwnedItem(tuple.get(), JsonPtr(cJSON_CreateNumber(entry.height)))) {
                        result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                        return result;
                    }
                    if (!entry.param.empty()) {
                        if (!AddOwnedItem(tuple.get(),
                                          JsonPtr(cJSON_CreateString(entry.param.c_str())))) {
                            result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                            return result;
                        }
                    }
                } else {
                    result.status = HomeLayoutEncodeStatus::kInvalidModel;
                    return result;
                }

                if (!AddOwnedItem(page_array.get(), std::move(tuple))) {
                    result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                    return result;
                }
            }

            if (!AddOwnedItem(pages_array, std::move(page_array))) {
                result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                return result;
            }
        }

        if (!doc.overflow.empty()) {
            cJSON* overflow_array = cJSON_AddArrayToObject(root.get(), "overflow");
            if (overflow_array == nullptr) {
                result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                return result;
            }
            for (const auto& app_id : doc.overflow) {
                if (!AddOwnedItem(overflow_array, JsonPtr(cJSON_CreateString(app_id.c_str())))) {
                    result.status = HomeLayoutEncodeStatus::kOutOfMemory;
                    return result;
                }
            }
        }

        char* encoded = cJSON_PrintUnformatted(root.get());
        if (encoded == nullptr) {
            result.status = HomeLayoutEncodeStatus::kOutOfMemory;
            return result;
        }
        struct CJsonStrDeleter {
            void operator()(char* ptr) const { cJSON_free(ptr); }
        };
        std::unique_ptr<char, CJsonStrDeleter> owned_encoded(encoded);
        result.json = owned_encoded.get();

        if (result.json.size() > kHomeLayoutMaxJsonBytes) {
            result.json.clear();
            result.status = HomeLayoutEncodeStatus::kTooLarge;
            return result;
        }
        result.status = HomeLayoutEncodeStatus::kOk;
        return result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        result.json.clear();
        result.status = HomeLayoutEncodeStatus::kOutOfMemory;
        return result;
    }
#endif
}

HomeLayoutEncodeResult EncodeHomeLayout(const HomeLayout& layout) {
    HomeLayoutEncodeResult result;
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    try {
#endif
        if (ValidateHomeLayout(layout) != HomeLayoutValidationStatus::kOk) {
            result.status = HomeLayoutEncodeStatus::kInvalidModel;
            return result;
        }
        const std::optional<HomeLayoutDocument> doc = HomeLayoutToDocument(layout);
        if (!doc.has_value()) {
            result.status = HomeLayoutEncodeStatus::kInvalidModel;
            return result;
        }
        return EncodeHomeLayoutDocument(*doc);
#if defined(__cpp_exceptions) && __cpp_exceptions >= 199711L
    } catch (const std::bad_alloc&) {
        result.json.clear();
        result.status = HomeLayoutEncodeStatus::kOutOfMemory;
        return result;
    }
#endif
}

}  // namespace rodakos
