#include "phone_os/voice_identity.h"

#include <cJSON.h>

#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace rodakos {
namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
constexpr double kMaxExactInteger = 9'007'199'254'740'991.0;

bool ValidConfig(const VoiceIdentityConfig& config) {
    VoiceIdentityConfig normalized;
    std::string error;
    return config.revision > 0 &&
           (config.mode == VoiceIdentityApplyMode::kPersistent ||
            config.mode == VoiceIdentityApplyMode::kTemporary) &&
           config.expires_at_ms >= 0 && config.expires_at_ms <= 9'007'199'254'740'991LL &&
           NormalizeVoiceIdentityConfig(config, normalized, error) &&
           VoiceIdentityConfigEquals(config, normalized);
}

bool ValidRecord(const VoiceIdentityRecord& record) {
    if (!ValidConfig(record.persistent) || !ValidConfig(record.active) ||
        !ValidConfig(record.last_accepted) ||
        record.persistent.mode != VoiceIdentityApplyMode::kPersistent) return false;
    if (record.last_accepted.mode == VoiceIdentityApplyMode::kPersistent)
        return VoiceIdentityConfigEquals(record.persistent, record.last_accepted) &&
               VoiceIdentityConfigEquals(record.active, record.persistent);
    return record.last_accepted.revision > record.persistent.revision &&
           (VoiceIdentityConfigEquals(record.active, record.last_accepted) ||
            VoiceIdentityConfigEquals(record.active, record.persistent));
}

// Self-contained RFC 8259 decoder for the fixed 2-level VoiceIdentityRecord schema.
// Avoids cJSON_ParseWithLengthOpts() because cJSON 1.7.x writes a file-static global_error
// on every parse call, which races across FreeRTOS tasks / host test threads.
class RecordJsonReader {
public:
    explicit RecordJsonReader(const std::string& input) : input_(input) {}

    bool ParseRecord(VoiceIdentityRecord& parsed) {
        SkipBom();
        if (!Consume('{')) return false;
        uint8_t seen = 0;
        while (true) {
            std::string key;
            if (!ParseString(key) || !Consume(':')) return false;
            if (key == "schema") {
                if ((seen & (1u << 0)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 0);
                double schema = 0.0;
                if (!ParseInteger(1.0, 1.0, schema) || schema != 1.0) return false;
            } else if (key == "persistent") {
                if ((seen & (1u << 1)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 1);
                if (!ParseConfig(parsed.persistent)) return false;
            } else if (key == "active") {
                if ((seen & (1u << 2)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 2);
                if (!ParseConfig(parsed.active)) return false;
            } else if (key == "lastAccepted") {
                if ((seen & (1u << 3)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 3);
                if (!ParseConfig(parsed.last_accepted)) return false;
            } else {
                return false;
            }
            if (Consume(',')) continue;
            if (Consume('}')) break;
            return false;
        }
        SkipWhitespace();
        return pos_ == input_.size() && seen == 0x0Fu && ValidRecord(parsed);
    }

private:
    static bool IsDigit(char ch) { return ch >= '0' && ch <= '9'; }

    static bool AppendUtf8(std::string& out, uint32_t codepoint) {
        if (codepoint == 0 || codepoint > 0x10FFFFu) return false;
        if (codepoint <= 0x7Fu) {
            out.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
            out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
        } else if (codepoint <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
            out.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
            out.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
        }
        return true;
    }

    void SkipBom() {
        if (pos_ == 0 && input_.size() >= 3 &&
            static_cast<unsigned char>(input_[0]) == 0xEFu &&
            static_cast<unsigned char>(input_[1]) == 0xBBu &&
            static_cast<unsigned char>(input_[2]) == 0xBFu) {
            pos_ = 3;
        }
    }

    void SkipWhitespace() {
        while (pos_ < input_.size()) {
            const char ch = input_[pos_];
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool Consume(char expected) {
        SkipWhitespace();
        if (pos_ >= input_.size() || input_[pos_] != expected) return false;
        ++pos_;
        return true;
    }

    bool ParseHex4(uint32_t& out) {
        if (pos_ + 4 > input_.size()) return false;
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = input_[pos_++];
            uint32_t digit = 0;
            if (ch >= '0' && ch <= '9') {
                digit = static_cast<uint32_t>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                digit = static_cast<uint32_t>(10 + (ch - 'a'));
            } else if (ch >= 'A' && ch <= 'F') {
                digit = static_cast<uint32_t>(10 + (ch - 'A'));
            } else {
                return false;
            }
            value = (value << 4) | digit;
        }
        out = value;
        return true;
    }

    bool ParseString(std::string& out) {
        SkipWhitespace();
        if (pos_ >= input_.size() || input_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < input_.size()) {
            const unsigned char ch = static_cast<unsigned char>(input_[pos_++]);
            if (ch == '"') return true;
            if (ch < 0x20u) return false;
            if (ch != '\\') {
                out.push_back(static_cast<char>(ch));
                continue;
            }
            if (pos_ >= input_.size()) return false;
            switch (input_[pos_++]) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t first = 0;
                    if (!ParseHex4(first)) return false;
                    if (first >= 0xDC00u && first <= 0xDFFFu) return false;
                    uint32_t codepoint = first;
                    if (first >= 0xD800u && first <= 0xDBFFu) {
                        if (pos_ + 2 > input_.size() || input_[pos_] != '\\' ||
                            input_[pos_ + 1] != 'u') {
                            return false;
                        }
                        pos_ += 2;
                        uint32_t second = 0;
                        if (!ParseHex4(second) || second < 0xDC00u || second > 0xDFFFu) {
                            return false;
                        }
                        codepoint =
                            0x10000u + (((first - 0xD800u) << 10) | (second - 0xDC00u));
                    }
                    if (!AppendUtf8(out, codepoint)) return false;
                    break;
                }
                default:
                    return false;
            }
        }
        return false;
    }

    bool ParseInteger(double minimum, double maximum, double& out) {
        SkipWhitespace();
        const size_t start = pos_;
        if (pos_ < input_.size() && input_[pos_] == '-') ++pos_;
        if (pos_ >= input_.size()) return false;
        if (input_[pos_] == '0') {
            ++pos_;
            if (pos_ < input_.size() && IsDigit(input_[pos_])) return false;
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && IsDigit(input_[pos_])) ++pos_;
        } else {
            return false;
        }
        if (pos_ < input_.size() && input_[pos_] == '.') {
            ++pos_;
            if (pos_ >= input_.size() || !IsDigit(input_[pos_])) return false;
            while (pos_ < input_.size() && IsDigit(input_[pos_])) ++pos_;
        }
        if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) ++pos_;
            if (pos_ >= input_.size() || !IsDigit(input_[pos_])) return false;
            while (pos_ < input_.size() && IsDigit(input_[pos_])) ++pos_;
        }
        const size_t len = pos_ - start;
        if (len == 0 || len >= 64) return false;
        char buffer[64];
        std::memcpy(buffer, input_.data() + start, len);
        buffer[len] = '\0';
        errno = 0;
        char* end = nullptr;
        const double value = std::strtod(buffer, &end);
        if (end != buffer + len || errno != 0 || !std::isfinite(value) ||
            value < minimum || value > maximum || std::floor(value) != value) {
            return false;
        }
        out = value;
        return true;
    }

    bool ParseConfig(VoiceIdentityConfig& config) {
        if (!Consume('{')) return false;
        uint8_t seen = 0;
        while (true) {
            std::string key;
            if (!ParseString(key) || !Consume(':')) return false;
            if (key == "name") {
                if ((seen & (1u << 0)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 0);
                if (!ParseString(config.name)) return false;
            } else if (key == "wakeWord") {
                if ((seen & (1u << 1)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 1);
                if (!ParseString(config.wake_word)) return false;
            } else if (key == "wakeCommand") {
                if ((seen & (1u << 2)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 2);
                if (!ParseString(config.wake_command)) return false;
            } else if (key == "mode") {
                if ((seen & (1u << 3)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 3);
                std::string mode;
                if (!ParseString(mode)) return false;
                if (mode == "persistent") {
                    config.mode = VoiceIdentityApplyMode::kPersistent;
                } else if (mode == "temporary") {
                    config.mode = VoiceIdentityApplyMode::kTemporary;
                } else {
                    return false;
                }
            } else if (key == "revision") {
                if ((seen & (1u << 4)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 4);
                double revision = 0.0;
                if (!ParseInteger(1.0, static_cast<double>(std::numeric_limits<uint32_t>::max()),
                                  revision)) {
                    return false;
                }
                config.revision = static_cast<uint32_t>(revision);
            } else if (key == "expiresAtMs") {
                if ((seen & (1u << 5)) != 0) return false;
                seen |= static_cast<uint8_t>(1u << 5);
                double expiry = 0.0;
                if (!ParseInteger(0.0, kMaxExactInteger, expiry)) return false;
                config.expires_at_ms = static_cast<int64_t>(expiry);
            } else {
                return false;
            }
            if (Consume(',')) continue;
            if (Consume('}')) break;
            return false;
        }
        return seen == 0x3Fu && ValidConfig(config);
    }

    const std::string& input_;
    size_t pos_ = 0;
};

cJSON* EncodeConfig(const VoiceIdentityConfig& config) {
    Json object(cJSON_CreateObject(), &cJSON_Delete);
    if (!object || !cJSON_AddStringToObject(object.get(), "name", config.name.c_str()) ||
        !cJSON_AddStringToObject(object.get(), "wakeWord", config.wake_word.c_str()) ||
        !cJSON_AddStringToObject(object.get(), "wakeCommand", config.wake_command.c_str()) ||
        !cJSON_AddStringToObject(object.get(), "mode", config.mode == VoiceIdentityApplyMode::kPersistent
                                                           ? "persistent" : "temporary") ||
        !cJSON_AddNumberToObject(object.get(), "revision", config.revision) ||
        !cJSON_AddNumberToObject(object.get(), "expiresAtMs", static_cast<double>(config.expires_at_ms)))
        return nullptr;
    return object.release();
}
}  // namespace

bool EncodeVoiceIdentityRecord(const VoiceIdentityRecord& record, std::string& json,
                               std::string& error) {
    json.clear();
    error.clear();
    if (!ValidRecord(record)) {
        error = "invalid voice identity record";
        return false;
    }
    Json root(cJSON_CreateObject(), &cJSON_Delete);
    if (!root || !cJSON_AddNumberToObject(root.get(), "schema", 1)) {
        error = "voice identity allocation failed";
        return false;
    }
    const auto add = [&](const char* key, const VoiceIdentityConfig& config) {
        Json value(EncodeConfig(config), &cJSON_Delete);
        if (!value || !cJSON_AddItemToObject(root.get(), key, value.get())) return false;
        value.release();
        return true;
    };
    if (!add("persistent", record.persistent) || !add("active", record.active) ||
        !add("lastAccepted", record.last_accepted)) {
        error = "voice identity allocation failed";
        return false;
    }
    char* encoded = cJSON_PrintUnformatted(root.get());
    if (!encoded) {
        error = "voice identity allocation failed";
        return false;
    }
    json = encoded;
    cJSON_free(encoded);
    if (json.size() > kVoiceIdentityRecordMaxBytes) {
        json.clear();
        error = "voice identity record too large";
        return false;
    }
    return true;
}

bool DecodeVoiceIdentityRecord(const std::string& json, VoiceIdentityRecord& record,
                               std::string& error) {
    error = "invalid voice identity record";
    if (json.empty() || json.size() > kVoiceIdentityRecordMaxBytes ||
        json.find('\0') != std::string::npos) {
        return false;
    }
    VoiceIdentityRecord parsed;
    RecordJsonReader reader(json);
    if (!reader.ParseRecord(parsed)) return false;
    record = std::move(parsed);
    error.clear();
    return true;
}
}  // namespace rodakos
