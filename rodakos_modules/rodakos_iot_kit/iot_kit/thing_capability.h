#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace rodakos {

enum class ThingCapabilityKind : uint8_t {
    kMetric = 0,
    kToggle,
    kRange,
    kEnum,
    kColorRgb,
    kAction,
};

constexpr const char* ThingCapabilityKindName(ThingCapabilityKind kind) noexcept {
    switch (kind) {
        case ThingCapabilityKind::kMetric:
            return "metric";
        case ThingCapabilityKind::kToggle:
            return "toggle";
        case ThingCapabilityKind::kRange:
            return "range";
        case ThingCapabilityKind::kEnum:
            return "enum";
        case ThingCapabilityKind::kColorRgb:
            return "color_rgb";
        case ThingCapabilityKind::kAction:
            return "action";
    }
    return "metric";
}

inline bool ParseThingCapabilityKind(const char* text, ThingCapabilityKind& out) noexcept {
    if (text == nullptr) {
        return false;
    }
    if (std::strcmp(text, "metric") == 0) {
        out = ThingCapabilityKind::kMetric;
        return true;
    }
    if (std::strcmp(text, "toggle") == 0) {
        out = ThingCapabilityKind::kToggle;
        return true;
    }
    if (std::strcmp(text, "range") == 0) {
        out = ThingCapabilityKind::kRange;
        return true;
    }
    if (std::strcmp(text, "enum") == 0) {
        out = ThingCapabilityKind::kEnum;
        return true;
    }
    if (std::strcmp(text, "color_rgb") == 0) {
        out = ThingCapabilityKind::kColorRgb;
        return true;
    }
    if (std::strcmp(text, "action") == 0) {
        out = ThingCapabilityKind::kAction;
        return true;
    }
    return false;
}

struct ThingRgbValue {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

struct ThingRangeSpec {
    float min_value = 0.0f;
    float max_value = 100.0f;
    float step = 1.0f;
};

struct ThingCapabilityDescriptor {
    const char* id = nullptr;
    const char* title = nullptr;
    const char* unit = nullptr;
    ThingCapabilityKind kind = ThingCapabilityKind::kMetric;
    bool writable = false;
    bool confirm_required = false;
    ThingRangeSpec range = {};
};

// Fixed-size POD value carrier so capability snapshots cross service boundaries without
// triggering <= 512 B internal-SRAM heap allocations under CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL.
struct ThingCapabilityValue {
    ThingCapabilityKind kind = ThingCapabilityKind::kMetric;
    bool valid = false;
    bool boolean = false;
    float number = 0.0f;
    ThingRgbValue rgb = {};
    char enum_key[24] = {};
};

static_assert(std::is_trivially_copyable_v<ThingCapabilityValue>,
              "ThingCapabilityValue must remain trivially copyable");

enum class SensorReadStatus : uint8_t {
    kUnprobed = 0,
    kOk,
    kOffline,
    kError,
};

constexpr const char* SensorReadStatusName(SensorReadStatus status) noexcept {
    switch (status) {
        case SensorReadStatus::kUnprobed:
            return "unprobed";
        case SensorReadStatus::kOk:
            return "ok";
        case SensorReadStatus::kOffline:
            return "offline";
        case SensorReadStatus::kError:
            return "error";
    }
    return "offline";
}

// Wire contract schemas allow only ["ok", "offline", "error"]; unprobed collapses to "offline".
constexpr const char* SensorReadStatusWireName(SensorReadStatus status) noexcept {
    switch (status) {
        case SensorReadStatus::kOk:
            return "ok";
        case SensorReadStatus::kError:
            return "error";
        case SensorReadStatus::kUnprobed:
        case SensorReadStatus::kOffline:
            return "offline";
    }
    return "offline";
}

struct TempHumiditySnapshot {
    SensorReadStatus status = SensorReadStatus::kUnprobed;
    char model[16] = {};
    uint8_t i2c_address = 0;
    float temperature_c = 0.0f;
    float humidity_rh = 0.0f;
    int64_t sample_time_ms = 0;
    uint32_t sequence = 0;
};

static_assert(std::is_trivially_copyable_v<TempHumiditySnapshot>,
              "TempHumiditySnapshot must remain trivially copyable");

constexpr const char* CanonicalSensorAddressLiteral(uint8_t address) noexcept {
    switch (address) {
        case 0x38:
            return "0x38";
        case 0x44:
            return "0x44";
        case 0x45:
            return "0x45";
        default:
            return nullptr;
    }
}

inline const char* CanonicalSensorModelLiteral(const char* model) noexcept {
    if (model == nullptr || model[0] == '\0') {
        return nullptr;
    }
    if (std::strcmp(model, "aht20") == 0) {
        return "aht20";
    }
    if (std::strcmp(model, "sht3x") == 0 || std::strcmp(model, "sht30") == 0 ||
        std::strcmp(model, "sht31") == 0 || std::strcmp(model, "sht35") == 0) {
        return "sht3x";
    }
    return nullptr;
}

inline void FormatI2cAddressHex(uint8_t address, char (&out)[8]) noexcept {
    if (address == 0) {
        out[0] = '\0';
        return;
    }
    constexpr char kHexDigits[] = "0123456789abcdef";
    out[0] = '0';
    out[1] = 'x';
    out[2] = kHexDigits[(address >> 4) & 0x0Fu];
    out[3] = kHexDigits[address & 0x0Fu];
    out[4] = '\0';
}

class ITempHumiditySensor {
public:
    virtual ~ITempHumiditySensor() = default;
    virtual SensorReadStatus Sample(TempHumiditySnapshot& out, int64_t now_ms) = 0;
};

}  // namespace rodakos
