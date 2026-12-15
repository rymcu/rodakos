#include "test_framework.h"

#include "iot_kit/actuator_hub.h"
#include "iot_kit/ssd1306_oled_canvas.h"
#include "iot_kit/temp_humidity_codec.h"
#include "iot_kit/thing_capability.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

using namespace rodakos;

namespace {

std::array<uint8_t, 7> MakeAht20Frame(uint8_t status, uint32_t raw_rh, uint32_t raw_t) {
    std::array<uint8_t, 7> frame{};
    frame[0] = status;
    frame[1] = static_cast<uint8_t>((raw_rh >> 12u) & 0xFFu);
    frame[2] = static_cast<uint8_t>((raw_rh >> 4u) & 0xFFu);
    frame[3] = static_cast<uint8_t>(((raw_rh & 0x0Fu) << 4u) | ((raw_t >> 16u) & 0x0Fu));
    frame[4] = static_cast<uint8_t>((raw_t >> 8u) & 0xFFu);
    frame[5] = static_cast<uint8_t>(raw_t & 0xFFu);
    frame[6] = ComputeSensirionCrc8(frame.data(), 6);
    return frame;
}

std::array<uint8_t, 6> MakeSht3xFrame(uint16_t raw_t, uint16_t raw_rh) {
    std::array<uint8_t, 6> frame{};
    frame[0] = static_cast<uint8_t>((raw_t >> 8u) & 0xFFu);
    frame[1] = static_cast<uint8_t>(raw_t & 0xFFu);
    frame[2] = ComputeSensirionCrc8(&frame[0], 2);
    frame[3] = static_cast<uint8_t>((raw_rh >> 8u) & 0xFFu);
    frame[4] = static_cast<uint8_t>(raw_rh & 0xFFu);
    frame[5] = ComputeSensirionCrc8(&frame[3], 2);
    return frame;
}

class FakeRelayDriver final : public IRelayDriver {
public:
    bool allow_init = true;
    bool allow_write = true;
    bool available = false;
    bool state = false;
    uint32_t write_calls = 0;

    bool Init(bool initial_on) override {
        if (!allow_init) {
            available = false;
            return false;
        }
        available = true;
        state = initial_on;
        return true;
    }

    bool WriteState(bool on) override {
        if (!available || !allow_write) {
            return false;
        }
        state = on;
        ++write_calls;
        return true;
    }

    bool IsAvailable() const noexcept override { return available; }
};

}  // namespace

RODAK_TEST("ThingCapability primitives and TempHumiditySnapshot remain allocation-free PODs") {
    static_assert(std::is_trivially_copyable_v<TempHumiditySnapshot>);
    static_assert(std::is_trivially_copyable_v<ThingCapabilityValue>);
    static_assert(std::is_trivially_copyable_v<RelayChannelSnapshot>);

    const std::pair<ThingCapabilityKind, const char*> kPrimitives[] = {
        {ThingCapabilityKind::kMetric, "metric"},
        {ThingCapabilityKind::kToggle, "toggle"},
        {ThingCapabilityKind::kRange, "range"},
        {ThingCapabilityKind::kEnum, "enum"},
        {ThingCapabilityKind::kColorRgb, "color_rgb"},
        {ThingCapabilityKind::kAction, "action"},
    };
    for (const auto& [expected_kind, name] : kPrimitives) {
        RODAK_CHECK_EQ(std::string(ThingCapabilityKindName(expected_kind)), std::string(name));
        ThingCapabilityKind parsed = ThingCapabilityKind::kMetric;
        RODAK_CHECK(ParseThingCapabilityKind(name, parsed));
        RODAK_CHECK(parsed == expected_kind);
    }
    ThingCapabilityKind dummy = ThingCapabilityKind::kMetric;
    RODAK_CHECK_FALSE(ParseThingCapabilityKind(nullptr, dummy));
    RODAK_CHECK_FALSE(ParseThingCapabilityKind("unknown_primitive", dummy));

    RODAK_CHECK_EQ(std::string(SensorReadStatusName(SensorReadStatus::kUnprobed)), "unprobed");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kUnprobed)), "offline");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kOk)), "ok");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kOffline)), "offline");
    RODAK_CHECK_EQ(std::string(SensorReadStatusWireName(SensorReadStatus::kError)), "error");

    char hex[8] = {};
    FormatI2cAddressHex(0x38, hex);
    RODAK_CHECK_EQ(std::string(hex), "0x38");
    FormatI2cAddressHex(0x44, hex);
    RODAK_CHECK_EQ(std::string(hex), "0x44");
    FormatI2cAddressHex(0, hex);
    RODAK_CHECK_EQ(std::string(hex), "");

    RODAK_CHECK_EQ(std::string(CanonicalSensorAddressLiteral(0x38)), "0x38");
    RODAK_CHECK_EQ(std::string(CanonicalSensorAddressLiteral(0x44)), "0x44");
    RODAK_CHECK_EQ(std::string(CanonicalSensorAddressLiteral(0x45)), "0x45");
    RODAK_CHECK(CanonicalSensorAddressLiteral(0x77) == nullptr);
    RODAK_CHECK_EQ(std::string(CanonicalSensorModelLiteral("aht20")), "aht20");
    RODAK_CHECK_EQ(std::string(CanonicalSensorModelLiteral("sht3x")), "sht3x");
    RODAK_CHECK_EQ(std::string(CanonicalSensorModelLiteral("sht30")), "sht3x");
    RODAK_CHECK(CanonicalSensorModelLiteral("") == nullptr);
}

RODAK_TEST("CRC-8 poly 0x31 init 0xFF matches Sensirion datasheet vector and catches bit flips") {
    const uint8_t kBeef[2] = {0xBE, 0xEF};
    RODAK_CHECK_EQ(ComputeSensirionCrc8(kBeef, sizeof(kBeef)), 0x92u);
    RODAK_CHECK(VerifySensirionCrc8(kBeef, sizeof(kBeef), 0x92u));
    RODAK_CHECK_FALSE(VerifySensirionCrc8(kBeef, sizeof(kBeef), 0x93u));
    RODAK_CHECK_FALSE(VerifySensirionCrc8(nullptr, 2, 0xFFu));
    RODAK_CHECK_FALSE(VerifySensirionCrc8(kBeef, 0, 0xFFu));

    for (size_t byte_idx = 0; byte_idx < sizeof(kBeef); ++byte_idx) {
        for (int bit = 0; bit < 8; ++bit) {
            uint8_t mutated[2] = {kBeef[0], kBeef[1]};
            mutated[byte_idx] ^= static_cast<uint8_t>(1u << bit);
            RODAK_CHECK_FALSE(VerifySensirionCrc8(mutated, sizeof(mutated), 0x92u));
        }
    }
}

RODAK_TEST("AHT20 command builders and 7-byte parser validate status bits, CRC-8, and bounds") {
    const auto init_cmd = BuildAht20InitCommand();
    RODAK_CHECK_EQ(init_cmd[0], 0xBEu);
    RODAK_CHECK_EQ(init_cmd[1], 0x08u);
    RODAK_CHECK_EQ(init_cmd[2], 0x00u);

    const auto trig_cmd = BuildAht20TriggerCommand();
    RODAK_CHECK_EQ(trig_cmd[0], 0xACu);
    RODAK_CHECK_EQ(trig_cmd[1], 0x33u);
    RODAK_CHECK_EQ(trig_cmd[2], 0x00u);

    const auto reset_cmd = BuildAht20SoftResetCommand();
    RODAK_CHECK_EQ(reset_cmd[0], 0xBAu);

    // 50% RH -> raw_rh = 2^19 = 524288; 25 C -> (25 + 50) / 200 * 2^20 = 393216.
    const auto valid_frame = MakeAht20Frame(0x18, 524288u, 393216u);
    DecodedTempHumidity decoded;
    RODAK_CHECK(ParseAht20Frame(valid_frame.data(), valid_frame.size(), decoded) ==
                TempHumidityParseStatus::kOk);
    RODAK_CHECK(std::fabs(decoded.temperature_c - 25.0f) < 0.01f);
    RODAK_CHECK(std::fabs(decoded.humidity_rh - 50.0f) < 0.01f);

    RODAK_CHECK(ParseAht20Frame(nullptr, 7, decoded) == TempHumidityParseStatus::kInvalidLength);
    RODAK_CHECK(ParseAht20Frame(valid_frame.data(), 6, decoded) ==
                TempHumidityParseStatus::kInvalidLength);
    RODAK_CHECK(ParseAht20Frame(valid_frame.data(), 8, decoded) ==
                TempHumidityParseStatus::kInvalidLength);

    const auto busy_frame = MakeAht20Frame(0x98, 524288u, 393216u);
    RODAK_CHECK(ParseAht20Frame(busy_frame.data(), busy_frame.size(), decoded) ==
                TempHumidityParseStatus::kBusy);

    const auto uncalibrated_frame = MakeAht20Frame(0x10, 524288u, 393216u);
    RODAK_CHECK(ParseAht20Frame(uncalibrated_frame.data(), uncalibrated_frame.size(), decoded) ==
                TempHumidityParseStatus::kUncalibrated);

    auto bad_crc = valid_frame;
    bad_crc[6] ^= 0x01u;
    RODAK_CHECK(ParseAht20Frame(bad_crc.data(), bad_crc.size(), decoded) ==
                TempHumidityParseStatus::kCrcMismatch);

    // raw_t = 0 -> -50 C (< -40 C), raw_t = 0xFFFFF -> ~150 C (> 85 C).
    const auto below_min = MakeAht20Frame(0x08, 524288u, 0u);
    RODAK_CHECK(ParseAht20Frame(below_min.data(), below_min.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);
    const auto above_max = MakeAht20Frame(0x08, 524288u, 0xFFFFFu);
    RODAK_CHECK(ParseAht20Frame(above_max.data(), above_max.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);
}

RODAK_TEST("SHT3x command builders and 6-byte parser verify both CRC-8 bytes and bounds") {
    const auto measure_cmd = BuildSht3xSingleShotHighRepCommand();
    RODAK_CHECK_EQ(measure_cmd[0], 0x24u);
    RODAK_CHECK_EQ(measure_cmd[1], 0x00u);

    const auto reset_cmd = BuildSht3xSoftResetCommand();
    RODAK_CHECK_EQ(reset_cmd[0], 0x30u);
    RODAK_CHECK_EQ(reset_cmd[1], 0xA2u);

    // 25 C -> (25 + 45) / 175 * 65535 = 26214; 40% RH -> 0.4 * 65535 = 26214.
    const auto valid_frame = MakeSht3xFrame(26214u, 26214u);
    DecodedTempHumidity decoded;
    RODAK_CHECK(ParseSht3xFrame(valid_frame.data(), valid_frame.size(), decoded) ==
                TempHumidityParseStatus::kOk);
    RODAK_CHECK(std::fabs(decoded.temperature_c - 25.0f) < 0.01f);
    RODAK_CHECK(std::fabs(decoded.humidity_rh - 40.0f) < 0.01f);

    RODAK_CHECK(ParseSht3xFrame(nullptr, 6, decoded) == TempHumidityParseStatus::kInvalidLength);
    RODAK_CHECK(ParseSht3xFrame(valid_frame.data(), 5, decoded) ==
                TempHumidityParseStatus::kInvalidLength);

    auto bad_temp_crc = valid_frame;
    bad_temp_crc[2] ^= 0x10u;
    RODAK_CHECK(ParseSht3xFrame(bad_temp_crc.data(), bad_temp_crc.size(), decoded) ==
                TempHumidityParseStatus::kCrcMismatch);

    auto bad_hum_crc = valid_frame;
    bad_hum_crc[5] ^= 0x20u;
    RODAK_CHECK(ParseSht3xFrame(bad_hum_crc.data(), bad_hum_crc.size(), decoded) ==
                TempHumidityParseStatus::kCrcMismatch);

    // raw_t = 0 -> -45 C (< -40 C), raw_t = 0xFFFF -> 130 C (> 125 C).
    const auto below_min = MakeSht3xFrame(0u, 26214u);
    RODAK_CHECK(ParseSht3xFrame(below_min.data(), below_min.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);
    const auto above_max = MakeSht3xFrame(0xFFFFu, 26214u);
    RODAK_CHECK(ParseSht3xFrame(above_max.data(), above_max.size(), decoded) ==
                TempHumidityParseStatus::kOutOfRange);

    RODAK_CHECK_EQ(RoundTempHumidityTenths(25.34), 25.3);
    RODAK_CHECK_EQ(RoundTempHumidityTenths(-0.02), 0.0);
    RODAK_CHECK_EQ(RoundTempHumidityTenths(std::numeric_limits<double>::quiet_NaN()), 0.0);
}

RODAK_TEST("ActuatorHub enforces mechanical-chatter cooldown, timed pulse auto-off, emergency shutoff, and ThingCapability projection") {
    ActuatorHub hub;
    std::vector<RelayChannelSnapshot> notifications;
    hub.SetStateChangedCallback(
        [](void* ctx, const RelayChannelSnapshot& snap) {
            static_cast<std::vector<RelayChannelSnapshot>*>(ctx)->push_back(snap);
        },
        &notifications);

    FakeRelayDriver pump_drv;
    FakeRelayDriver valve_drv;
    FakeRelayDriver broken_drv;
    broken_drv.allow_init = false;

    RODAK_CHECK_FALSE(hub.RegisterRelay({.id = nullptr}, &pump_drv, 100));
    RODAK_CHECK_FALSE(hub.RegisterRelay({.id = "pump"}, nullptr, 100));

    RODAK_CHECK(hub.RegisterRelay(
        {
            .id = "pump",
            .title = "Irrigation Pump",
            .gpio_num = 4,
            .active_high = false,
            .initial_on = false,
            .min_switch_interval_ms = 500,
        },
        &pump_drv, 100));
    // Duplicate ID must be rejected.
    RODAK_CHECK_FALSE(hub.RegisterRelay({.id = "pump"}, &valve_drv, 100));

    RODAK_CHECK(hub.RegisterRelay(
        {
            .id = "valve",
            .title = "Zone Valve",
            .gpio_num = 5,
            .active_high = true,
            .initial_on = false,
            .min_switch_interval_ms = 200,
        },
        &valve_drv, 100));

    // Failed driver initialization still records the channel as unavailable so diagnostics report it.
    RODAK_CHECK_FALSE(hub.RegisterRelay({.id = "broken", .gpio_num = 34}, &broken_drv, 100));
    RODAK_CHECK_EQ(hub.channel_count(), 3u);
    RODAK_CHECK(hub.SetRelayState("broken", true, 200) == ActuatorWriteStatus::kUnavailable);
    RODAK_CHECK(hub.SetRelayState("missing", true, 200) == ActuatorWriteStatus::kNotFound);

    // First switch after registration succeeds immediately (no synthetic boot cooldown).
    RODAK_CHECK(hub.SetRelayState("pump", true, 150) == ActuatorWriteStatus::kOk);
    RODAK_CHECK(pump_drv.state);
    RODAK_CHECK_EQ(pump_drv.write_calls, 1u);
    RODAK_CHECK_EQ(notifications.size(), 1u);

    // Idempotent write to same state does not touch hardware or increment change_count.
    RODAK_CHECK(hub.SetRelayState("pump", true, 200) == ActuatorWriteStatus::kOk);
    RODAK_CHECK_EQ(pump_drv.write_calls, 1u);

    // Opposite switch inside 500 ms cooldown window is rejected with kCooldown.
    RODAK_CHECK(hub.SetRelayState("pump", false, 649) == ActuatorWriteStatus::kCooldown);
    RODAK_CHECK(pump_drv.state);
    RODAK_CHECK_EQ(std::string(ActuatorWriteStatusName(ActuatorWriteStatus::kCooldown)),
                   "cooldown");

    // Once 500 ms has elapsed (150 + 500 = 650), ToggleRelay turns it off cleanly.
    RODAK_CHECK(hub.ToggleRelay("pump", 650) == ActuatorWriteStatus::kOk);
    RODAK_CHECK_FALSE(pump_drv.state);
    RODAK_CHECK_EQ(notifications.size(), 2u);
    RODAK_CHECK_EQ(notifications.back().change_count, 2u);

    // Timed auto-off pulse on valve: 0 ms is invalid; 1500 ms energizes and auto-turns off on Tick.
    RODAK_CHECK(hub.PulseRelay("valve", 0, 1000) == ActuatorWriteStatus::kInvalidArgument);
    RODAK_CHECK(hub.PulseRelay("valve", 1500, 1000) == ActuatorWriteStatus::kOk);
    RODAK_CHECK(valve_drv.state);
    RelayChannelSnapshot valve_snap{};
    RODAK_CHECK(hub.GetChannelSnapshot("valve", valve_snap));
    RODAK_CHECK(valve_snap.on);
    RODAK_CHECK(valve_snap.pulse_active);
    RODAK_CHECK_EQ(valve_snap.auto_off_deadline_ms, 2500);

    RODAK_CHECK_EQ(hub.Tick(2499), 0u);
    RODAK_CHECK(valve_drv.state);
    RODAK_CHECK_EQ(hub.Tick(2500), 1u);
    RODAK_CHECK_FALSE(valve_drv.state);
    RODAK_CHECK(hub.GetChannelSnapshot("valve", valve_snap));
    RODAK_CHECK_FALSE(valve_snap.on);
    RODAK_CHECK_FALSE(valve_snap.pulse_active);

    // EmergencyAllOff bypasses cooldown even 10 ms after energizing both relays.
    RODAK_CHECK(hub.SetRelayState("pump", true, 3000) == ActuatorWriteStatus::kOk);
    RODAK_CHECK(hub.PulseRelay("valve", 5000, 3000) == ActuatorWriteStatus::kOk);
    RODAK_CHECK_EQ(hub.EmergencyAllOff(3010), 2u);
    RODAK_CHECK_FALSE(pump_drv.state);
    RODAK_CHECK_FALSE(valve_drv.state);

    // ThingCapability projection exposes writable kToggle and validates incoming values.
    ThingCapabilityDescriptor desc{};
    RODAK_CHECK(hub.BuildCapabilityDescriptor("pump", desc));
    RODAK_CHECK(desc.kind == ThingCapabilityKind::kToggle);
    RODAK_CHECK(desc.writable);
    RODAK_CHECK_EQ(std::string(desc.title), "Irrigation Pump");

    ThingCapabilityValue val{};
    RODAK_CHECK(hub.ReadCapabilityValue("pump", val));
    RODAK_CHECK(val.valid);
    RODAK_CHECK_FALSE(val.boolean);

    ThingCapabilityValue wrong_kind{};
    wrong_kind.kind = ThingCapabilityKind::kRange;
    wrong_kind.valid = true;
    RODAK_CHECK(hub.ApplyCapabilityValue("pump", wrong_kind, 4000) ==
                ActuatorWriteStatus::kInvalidArgument);

    val.boolean = true;
    RODAK_CHECK(hub.ApplyCapabilityValue("pump", val, 4000) == ActuatorWriteStatus::kOk);
    RODAK_CHECK(pump_drv.state);

    std::array<RelayChannelSnapshot, 4> all_snaps{};
    RODAK_CHECK_EQ(hub.CopySnapshots(all_snaps), 3u);
}

RODAK_TEST("Ssd1306OledCanvas draws ASCII, badges, and progress bars with exact per-page dirty tracking") {
    std::array<uint8_t, kSsd1306InitSequenceMaxBytes> init_64{};
    const size_t len_64 = BuildSsd1306InitCommandStream(64, 0xCF, false, false, init_64);
    RODAK_CHECK(len_64 > 10u);
    RODAK_CHECK_EQ(init_64[0], kSsd1306ControlCommandStream);
    RODAK_CHECK_EQ(init_64[1], 0xAEu);
    RODAK_CHECK_EQ(init_64[len_64 - 1], 0xAFu);

    std::array<uint8_t, kSsd1306InitSequenceMaxBytes> cfg_64{};
    const size_t cfg_len = BuildSsd1306ConfigCommandStream(64, 0xCF, false, false, cfg_64);
    RODAK_CHECK_EQ(cfg_len + 2u, len_64);
    RODAK_CHECK_EQ(cfg_64[0], kSsd1306ControlCommandStream);
    for (size_t i = 1; i < cfg_len; ++i) {
        RODAK_CHECK(cfg_64[i] != 0xAEu);
        RODAK_CHECK(cfg_64[i] != 0xAFu);
    }

    std::array<uint8_t, 4> too_small{};
    RODAK_CHECK_EQ(BuildSsd1306InitCommandStream(64, 0xCF, false, false, too_small), 0u);
    RODAK_CHECK_EQ(BuildSsd1306InitCommandStream(48, 0xCF, false, false, init_64), 0u);

    const auto page_cmd = BuildSsd1306PageSelectCommand(3, 2);
    RODAK_CHECK_EQ(page_cmd[0], 0x00u);
    RODAK_CHECK_EQ(page_cmd[1], 0xB3u);
    RODAK_CHECK_EQ(page_cmd[2], 0x02u);
    RODAK_CHECK_EQ(page_cmd[3], 0x10u);

    Ssd1306OledCanvas canvas(64);
    RODAK_CHECK_EQ(canvas.width(), 128u);
    RODAK_CHECK_EQ(canvas.height(), 64u);
    RODAK_CHECK_EQ(canvas.page_count(), 8u);
    RODAK_CHECK_EQ(canvas.dirty_pages(), 0xFFu);

    canvas.ClearDirtyPages();
    RODAK_CHECK_EQ(canvas.dirty_pages(), 0x00u);

    // Clearing an already-zeroed canvas marks zero pages dirty.
    canvas.Clear(false);
    RODAK_CHECK_EQ(canvas.dirty_pages(), 0x00u);

    // Drawing on row 54..60 modifies only page 6 and page 7.
    canvas.DrawText(0, 56, "RODAKOS 0.96", 1);
    RODAK_CHECK_EQ(canvas.dirty_pages(), static_cast<uint8_t>(1u << 7));
    RODAK_CHECK(canvas.IsPageDirty(7));
    RODAK_CHECK_FALSE(canvas.IsPageDirty(0));

    // Verify lit pixels exist inside the rendered text region and out-of-bounds reads/writes are safe.
    bool found_lit = false;
    for (int x = 0; x < 60; ++x) {
        for (int y = 56; y < 63; ++y) {
            if (canvas.GetPixel(x, y)) {
                found_lit = true;
            }
        }
    }
    RODAK_CHECK(found_lit);
    canvas.SetPixel(-5, -2, true);
    canvas.SetPixel(200, 99, true);
    RODAK_CHECK_FALSE(canvas.GetPixel(-1, 0));
    RODAK_CHECK_FALSE(canvas.GetPixel(128, 64));

    canvas.ClearDirtyPages();
    const int badge_w = canvas.DrawInvertedBadge(80, 0, "ONLINE");
    RODAK_CHECK(badge_w > 30);
    RODAK_CHECK(canvas.IsPageDirty(0));
    RODAK_CHECK(canvas.IsPageDirty(1));

    canvas.DrawProgressBar(0, 32, 100, 8, 50);
    RODAK_CHECK(canvas.IsPageDirty(4));

    // Switching to 128x32 normalizes page_count to 4 and dirty mask to 0x0F.
    canvas.SetHeight(32);
    RODAK_CHECK_EQ(canvas.height(), 32u);
    RODAK_CHECK_EQ(canvas.page_count(), 4u);
    RODAK_CHECK_EQ(canvas.dirty_pages(), 0x0Fu);
}
