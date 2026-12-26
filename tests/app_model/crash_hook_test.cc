#include "test_framework.h"
#include "phone_os/crash_record.h"

#define ESP_PLATFORM 1
#define IDF_VER "v6.0.2"
#define __NOINIT_ATTR
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)

#define CONFIG_ESP_BROWNOUT_USE_INTR 1
#define CONFIG_ESP_TASK_WDT_EN 1
#define IRAM_ATTR
extern "C" {
bool g_twdt_isr;
}

namespace {
enum soc_reset_reason_t {
    RESET_REASON_CHIP_POWER_ON, RESET_REASON_CPU0_SW, RESET_REASON_CORE_SW,
    RESET_REASON_CORE_DEEP_SLEEP, RESET_REASON_CORE_MWDT0, RESET_REASON_CORE_MWDT1,
    RESET_REASON_CORE_RTC_WDT, RESET_REASON_SYS_RTC_WDT, RESET_REASON_CPU0_RTC_WDT,
    RESET_REASON_CPU0_MWDT0, RESET_REASON_SYS_SUPER_WDT, RESET_REASON_CPU0_MWDT1,
    RESET_REASON_SYS_BROWN_OUT,
};
constexpr int ESP_OK = 0;
void (*brownout)();
int esp_brownout_register_callback(void (*callback)()) {
    brownout = callback;
    return ESP_OK;
}
soc_reset_reason_t fake_reset_reason = RESET_REASON_CORE_SW;
soc_reset_reason_t esp_rom_get_reset_reason(int) { return fake_reset_reason; }
enum panic_exception_t {
    PANIC_EXCEPTION_DEBUG, PANIC_EXCEPTION_IWDT, PANIC_EXCEPTION_TWDT,
    PANIC_EXCEPTION_ABORT, PANIC_EXCEPTION_FAULT,
};
struct panic_info_t {
    int core;
    panic_exception_t exception;
    const void* addr;
    const void* frame;
};
bool g_panic_abort;
bool delegated;
uint32_t panic_get_address(const void* frame) { return *static_cast<const uint32_t*>(frame); }
bool spi_flash_cache_enabled() { return false; }
int esp_cpu_get_core_id() { return 0; }
int64_t esp_timer_get_time() { return 123000; }
void esp_register_shutdown_handler(void (*)()) {}
constexpr int MALLOC_CAP_INTERNAL = 1;
uint32_t heap_caps_get_free_size(int) { return 65536; }
uint32_t heap_caps_get_largest_free_block(int) { return 16384; }
using TaskHandle_t = void*;
constexpr int taskSCHEDULER_RUNNING = 2;
int xTaskGetSchedulerState() { return 0; }
TaskHandle_t xTaskGetCurrentTaskHandle() { return nullptr; }
const char* pcTaskGetName(TaskHandle_t) { return nullptr; }
bool esp_ptr_byte_accessible(const void*) { return false; }
}  // namespace

// Include the device unit here to simulate a reset of BSS while retaining RTC data.
#include "phone_os/crash_record.cc"

extern "C" void __real_esp_panic_handler(panic_info_t*) { delegated = true; }

RODAK_TEST("Boot honors the IDF brownout reason after a software reset") {
    fake_reset_reason = RESET_REASON_CORE_SW;
    rodak::g_runtime_flags.store(0);
    rodak::ResetCrashRecordSession(rodak::g_rtc_crash_record, rodak::CrashResetReason::kPowerOn);
    rodak::InitBootCrashRecord();
    RODAK_CHECK(brownout != nullptr);
    rodak::UpdateCrashRecordHealthWatermark(rodak::g_rtc_crash_record, 1234, 32000, 8192);
    brownout();
    rodak::g_runtime_flags.store(0);
    rodak::InitBootCrashRecord();
    const auto boot = rodak::GetLastBootCrashRecord();
    RODAK_CHECK(boot.previous_was_crash);
    RODAK_CHECK_EQ(boot.record.crash_count, 1u);
    RODAK_CHECK_EQ(boot.record.reset_reason, static_cast<uint32_t>(rodak::CrashResetReason::kBrownout));
    RODAK_CHECK_EQ(boot.record.internal_largest, 8192u);
    rodak::g_runtime_flags.store(0);
    rodak::InitBootCrashRecord();
    RODAK_CHECK_FALSE(rodak::GetLastBootCrashRecord().previous_was_crash);
}

RODAK_TEST("Power-on boot clears stale brownout marker without misclassifying cold reset") {
    rodak::ResetCrashRecordSession(rodak::g_rtc_crash_record, rodak::CrashResetReason::kPowerOn);
    rodak::g_brownout_marker = rodak::kBrownoutMarker;
    fake_reset_reason = RESET_REASON_CHIP_POWER_ON;
    rodak::g_runtime_flags.store(0);
    rodak::InitBootCrashRecord();
    const auto cold = rodak::GetLastBootCrashRecord();
    RODAK_CHECK_FALSE(cold.has_previous_record);
    RODAK_CHECK_FALSE(cold.previous_was_crash);
    RODAK_CHECK(cold.cold_or_corrupt_reset);
    RODAK_CHECK_EQ(rodak::g_brownout_marker, 0u);

    fake_reset_reason = RESET_REASON_CORE_SW;
    rodak::g_runtime_flags.store(0);
    rodak::InitBootCrashRecord();
    RODAK_CHECK_FALSE(rodak::GetLastBootCrashRecord().previous_was_crash);
}

RODAK_TEST("A CRC mismatch resets the RTC crash record even when the brownout marker is set") {
    rodak::ResetCrashRecordSession(rodak::g_rtc_crash_record, rodak::CrashResetReason::kPowerOn);
    RODAK_CHECK(rodak::ValidateCrashRecord(rodak::g_rtc_crash_record));
    rodak::g_rtc_crash_record.crc32 ^= 1u;
    rodak::g_brownout_marker = rodak::kBrownoutMarker;
    fake_reset_reason = RESET_REASON_CORE_SW;
    rodak::g_runtime_flags.store(0);
    rodak::InitBootCrashRecord();
    const auto boot = rodak::GetLastBootCrashRecord();
    RODAK_CHECK_FALSE(boot.has_previous_record);
    RODAK_CHECK_FALSE(boot.previous_was_crash);
    RODAK_CHECK(boot.cold_or_corrupt_reset);
    RODAK_CHECK_EQ(rodak::g_brownout_marker, 0u);
    RODAK_CHECK(rodak::ValidateCrashRecord(rodak::g_rtc_crash_record));
    RODAK_CHECK_EQ(rodak::g_rtc_crash_record.crash_count, 0u);
}

RODAK_TEST("Panic wrapper resolves Xtensa frames and distinguishes task watchdog aborts") {
    using Kind = rodak::CrashPanicKind;
    const uint32_t frame_pc = 0x4200ABCD;
    const auto capture = [&](panic_exception_t exception, bool aborting, bool task_wdt,
                             const void* addr, const void* frame, Kind expected, uint32_t pc) {
        rodak::g_panic_hook_entered = 0;
        rodak::ResetCrashRecordSession(rodak::g_rtc_crash_record, rodak::CrashResetReason::kPowerOn);
        g_panic_abort = aborting;
        g_twdt_isr = task_wdt;
        delegated = false;
        panic_info_t info{1, exception, addr, frame};
        __wrap_esp_panic_handler(&info);
        RODAK_CHECK(delegated);
        const auto& record = rodak::g_rtc_crash_record;
        RODAK_CHECK(rodak::ValidateCrashRecord(record));
        RODAK_CHECK_EQ(record.panic_exception, static_cast<uint32_t>(expected));
        RODAK_CHECK_EQ(record.pc, pc);
    };
    capture(PANIC_EXCEPTION_IWDT, false, false, nullptr, &frame_pc, Kind::kIntWdt, frame_pc);
    capture(PANIC_EXCEPTION_FAULT, true, true, nullptr, &frame_pc, Kind::kTaskWdt, frame_pc);
    capture(PANIC_EXCEPTION_FAULT, true, false, nullptr, nullptr, Kind::kAbort, 0);
    capture(PANIC_EXCEPTION_FAULT, false, false,
            reinterpret_cast<const void*>(0x42001234u), &frame_pc, Kind::kFault, 0x42001234u);
}
