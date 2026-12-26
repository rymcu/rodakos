#include "phone_os/crash_record.h"
#include "test_framework.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

namespace {

void FillPattern(rodak::CrashRecord& storage, uint8_t seed) {
    auto* bytes = reinterpret_cast<uint8_t*>(&storage);
    for (size_t i = 0; i < sizeof(rodak::CrashRecord); ++i) {
        bytes[i] = static_cast<uint8_t>(seed + i * 37u);
    }
}

}  // namespace

RODAK_TEST("CrashRecord rejects uninitialized random bytes and silently initializes on cold boot") {
    rodak::CrashRecord storage;
    FillPattern(storage, 0xA5u);

    RODAK_CHECK_FALSE(rodak::ValidateCrashRecord(storage));

    const rodak::BootCrashSnapshot snap =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kPowerOn);
    RODAK_CHECK_FALSE(snap.has_previous_record);
    RODAK_CHECK_FALSE(snap.previous_was_crash);
    RODAK_CHECK(snap.cold_or_corrupt_reset);
    RODAK_CHECK_EQ(snap.record.crash_count, 0u);
    RODAK_CHECK_EQ(snap.record.boot_count, 1u);
    RODAK_CHECK(rodak::ValidateCrashRecord(storage));
    RODAK_CHECK_EQ(storage.magic, rodak::kCrashRecordMagic);
    RODAK_CHECK_EQ(storage.version, rodak::kCrashRecordVersion);
    RODAK_CHECK_EQ(storage.crash_count, 0u);
    RODAK_CHECK_EQ(storage.boot_count, 1u);
}

RODAK_TEST("CrashRecord rejects single-bit CRC corruption even on non-poweron reset") {
    rodak::CrashRecord storage;
    rodak::ResetCrashRecordSession(storage, rodak::CrashResetReason::kPowerOn);
    rodak::LatchPanicIntoCrashRecord(storage, rodak::CrashPanicKind::kFault, 1, 0x4201ABCDu,
                                     "lvgl_task", 9001u, 98304u, 32768u, true);
    RODAK_CHECK(rodak::ValidateCrashRecord(storage));

    // Flip one bit in pc and verify CRC32 catches the corruption instead of trusting bogus data.
    storage.pc ^= 0x00000010u;
    RODAK_CHECK_FALSE(rodak::ValidateCrashRecord(storage));

    const rodak::BootCrashSnapshot snap =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kPanic);
    RODAK_CHECK_FALSE(snap.has_previous_record);
    RODAK_CHECK_FALSE(snap.previous_was_crash);
    RODAK_CHECK(snap.cold_or_corrupt_reset);
    RODAK_CHECK(rodak::ValidateCrashRecord(storage));
    RODAK_CHECK_EQ(storage.crash_count, 0u);
    RODAK_CHECK_EQ(storage.boot_count, 1u);
}

RODAK_TEST("CrashRecord poweron reset always discards stale valid RTC contents") {
    rodak::CrashRecord storage;
    rodak::ResetCrashRecordSession(storage, rodak::CrashResetReason::kPowerOn);
    rodak::LatchPanicIntoCrashRecord(storage, rodak::CrashPanicKind::kAbort, 0, 0x42001234u,
                                     "main", 5000u, 65536u, 16384u, true);
    RODAK_CHECK(rodak::ValidateCrashRecord(storage));

    const rodak::BootCrashSnapshot snap =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kPowerOn);
    RODAK_CHECK_FALSE(snap.has_previous_record);
    RODAK_CHECK_FALSE(snap.previous_was_crash);
    RODAK_CHECK(snap.cold_or_corrupt_reset);
    RODAK_CHECK_EQ(storage.crash_count, 0u);
    RODAK_CHECK_EQ(storage.boot_count, 1u);
}

RODAK_TEST("CrashRecord sanitizes control characters, non-ASCII, whitespace, and truncates to 15 chars") {
    char out[rodak::kCrashTaskNameBytes];
    std::memset(out, 0xCC, sizeof(out));

    rodak::SanitizeCrashTaskName("Tmr\r\n Svc\x01\x7F\xC3\xA9", out);
    RODAK_CHECK_EQ(std::string(out), std::string("Tmr___Svc____"));
    RODAK_CHECK_EQ(out[rodak::kCrashTaskNameBytes - 1u], '\0');

    // Trailing bytes past the NUL terminator must be zero-filled so CRC stays deterministic.
    for (size_t i = std::strlen(out); i < rodak::kCrashTaskNameBytes; ++i) {
        RODAK_CHECK_EQ(out[i], '\0');
    }

    // Long name truncates to exactly 15 visible bytes + NUL.
    rodak::SanitizeCrashTaskName("very_long_freertos_task_name_12345", out);
    RODAK_CHECK_EQ(std::string(out), std::string("very_long_freer"));
    RODAK_CHECK_EQ(std::strlen(out), 15u);

    // Pure control/whitespace or null produces empty string (formatted as "none").
    rodak::SanitizeCrashTaskName(" \t\r\n\x01", out);
    RODAK_CHECK_EQ(std::string(out), std::string(""));
    rodak::SanitizeCrashTaskName(nullptr, out);
    RODAK_CHECK_EQ(std::string(out), std::string(""));
}

RODAK_TEST("CrashRecord distinguishes normal OTA software reboot from panic and preserves monotonic counts") {
    rodak::CrashRecord storage;
    rodak::ResetCrashRecordSession(storage, rodak::CrashResetReason::kPowerOn);

    // Boot 1 -> intentional OTA reboot via esp_restart().
    rodak::LatchNormalShutdownIntoCrashRecord(storage, 0, "main", 42000u, 120000u, 65536u, true);
    const rodak::BootCrashSnapshot boot2 =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kSw);
    RODAK_CHECK(boot2.has_previous_record);
    RODAK_CHECK_FALSE(boot2.previous_was_crash);
    RODAK_CHECK_EQ(boot2.record.crash_count, 0u);
    RODAK_CHECK_EQ(boot2.record.boot_count, 1u);
    RODAK_CHECK_EQ(boot2.record.reset_reason, static_cast<uint32_t>(rodak::CrashResetReason::kSw));
    RODAK_CHECK_EQ(boot2.record.uptime_ms, 42000u);
    RODAK_CHECK_EQ(boot2.record.internal_largest, 65536u);
    RODAK_CHECK_EQ(std::string(boot2.record.task_name), std::string("main"));

    // Boot 2 -> panic captured by wrapper; a late shutdown callback must not overwrite panic.
    rodak::LatchPanicIntoCrashRecord(storage, rodak::CrashPanicKind::kAbort, 1, 0x42050008u,
                                     "lvgl_port", 123456u, 40960u, 8192u, true);
    rodak::LatchNormalShutdownIntoCrashRecord(storage, 0, "other", 123500u, 99999u, 99999u, true);

    const rodak::BootCrashSnapshot boot3 =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kPanic);
    RODAK_CHECK(boot3.has_previous_record);
    RODAK_CHECK(boot3.previous_was_crash);
    RODAK_CHECK_EQ(boot3.record.crash_count, 1u);
    RODAK_CHECK_EQ(boot3.record.boot_count, 2u);
    RODAK_CHECK_EQ(boot3.record.core_id, 1);
    RODAK_CHECK_EQ(boot3.record.pc, 0x42050008u);
    RODAK_CHECK_EQ(boot3.record.uptime_ms, 123456u);
    RODAK_CHECK_EQ(boot3.record.internal_free, 40960u);
    RODAK_CHECK_EQ(boot3.record.internal_largest, 8192u);
    RODAK_CHECK_EQ(std::string(boot3.record.task_name), std::string("lvgl_port"));

    char summary[192];
    const size_t len = rodak::FormatCrashSummary(boot3, summary, sizeof(summary));
    RODAK_CHECK(len > 0u);
    const std::string line(summary);
    RODAK_CHECK(line.find("prev_reset=panic") != std::string::npos);
    RODAK_CHECK(line.find("abnormal=1") != std::string::npos);
    RODAK_CHECK(line.find("count=1") != std::string::npos);
    RODAK_CHECK(line.find("core=1") != std::string::npos);
    RODAK_CHECK(line.find("pc=0x42050008") != std::string::npos);
    RODAK_CHECK(line.find("task=lvgl_port") != std::string::npos);
    RODAK_CHECK(line.find("int_largest=8192") != std::string::npos);

    // Boot 3 -> normal software reboot after previous crash must NOT double-count crash_count.
    rodak::LatchNormalShutdownIntoCrashRecord(storage, 0, "ota_worker", 7000u, 110000u, 50000u,
                                              true);
    const rodak::BootCrashSnapshot boot4 =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kSw);
    RODAK_CHECK(boot4.has_previous_record);
    RODAK_CHECK_FALSE(boot4.previous_was_crash);
    RODAK_CHECK_EQ(boot4.record.crash_count, 1u);
    RODAK_CHECK_EQ(boot4.record.boot_count, 3u);
    RODAK_CHECK_EQ(boot4.record.pc, 0u);
}

RODAK_TEST("CrashRecord preserves health watermark across unhooked brownout and saturates counters") {
    rodak::CrashRecord storage;
    rodak::ResetCrashRecordSession(storage, rodak::CrashResetReason::kPowerOn);

    rodak::UpdateCrashRecordHealthWatermark(storage, 300000u, 88000u, 24576u);
    const rodak::BootCrashSnapshot brownout =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kBrownout);
    RODAK_CHECK(brownout.has_previous_record);
    RODAK_CHECK(brownout.previous_was_crash);
    RODAK_CHECK_EQ(brownout.record.crash_count, 1u);
    RODAK_CHECK_EQ(brownout.record.reset_reason,
                   static_cast<uint32_t>(rodak::CrashResetReason::kBrownout));
    RODAK_CHECK_EQ(brownout.record.uptime_ms, 300000u);
    RODAK_CHECK_EQ(brownout.record.internal_free, 88000u);
    RODAK_CHECK_EQ(brownout.record.internal_largest, 24576u);
    RODAK_CHECK_EQ(brownout.record.core_id, -1);
    RODAK_CHECK_EQ(brownout.record.pc, 0u);
    RODAK_CHECK_EQ(std::string(brownout.record.task_name), std::string(""));

    // Saturate crash_count and boot_count at UINT32_MAX without wrapping to 0.
    storage.crash_count = UINT32_MAX;
    storage.boot_count = UINT32_MAX;
    storage.crc32 = rodak::ComputeCrashRecordCrc32(storage);
    const rodak::BootCrashSnapshot saturated =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kTaskWdt);
    RODAK_CHECK(saturated.previous_was_crash);
    RODAK_CHECK_EQ(saturated.record.crash_count, UINT32_MAX);
    RODAK_CHECK_EQ(storage.crash_count, UINT32_MAX);
    RODAK_CHECK_EQ(storage.boot_count, UINT32_MAX);
}

RODAK_TEST("CrashRecord preserves latched panic reason when ROM reports software reset after panic_restart") {
    rodak::CrashRecord storage;
    rodak::ResetCrashRecordSession(storage, rodak::CrashResetReason::kPowerOn);
    rodak::LatchPanicIntoCrashRecord(storage, rodak::CrashPanicKind::kTaskWdt, 0, 0x4202BEEFu,
                                     "mqtt_task", 81000u, 72000u, 20480u, true);

    const rodak::BootCrashSnapshot snap =
        rodak::ConsumeCrashRecordOnBoot(storage, rodak::CrashResetReason::kSw);
    RODAK_CHECK(snap.has_previous_record);
    RODAK_CHECK(snap.previous_was_crash);
    RODAK_CHECK_EQ(snap.record.reset_reason,
                   static_cast<uint32_t>(rodak::CrashResetReason::kTaskWdt));
    RODAK_CHECK_EQ(snap.record.crash_count, 1u);
    RODAK_CHECK_EQ(snap.record.pc, 0x4202BEEFu);
    RODAK_CHECK_EQ(std::string(snap.record.task_name), std::string("mqtt_task"));
}
