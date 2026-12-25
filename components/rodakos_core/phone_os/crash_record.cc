#include "phone_os/crash_record.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#if defined(ESP_PLATFORM) && defined(IDF_VER)
#include "sdkconfig.h"

#include <esp_attr.h>
#include <esp_cpu.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_memory_utils.h>
#include <esp_private/cache_utils.h>
#include <esp_private/panic_internal.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace rodak {
namespace {

constexpr uint32_t kCrc32Poly = 0xEDB88320u;

#if defined(ESP_PLATFORM) && defined(IDF_VER)
constexpr const char* kCrashLogTag = "CrashRec";

#if (defined(CONFIG_SOC_RTC_FAST_MEM_SUPPORTED) && CONFIG_SOC_RTC_FAST_MEM_SUPPORTED) || \
    (defined(CONFIG_SOC_RTC_SLOW_MEM_SUPPORTED) && CONFIG_SOC_RTC_SLOW_MEM_SUPPORTED)
#define RODAK_CRASH_NOINIT_ATTR RTC_NOINIT_ATTR
#else
#define RODAK_CRASH_NOINIT_ATTR __NOINIT_ATTR
#endif

#if defined(CONFIG_ESP_PANIC_HANDLER_IRAM) && CONFIG_ESP_PANIC_HANDLER_IRAM
#define RODAK_CRASH_PANIC_TEXT_ATTR IRAM_ATTR
#else
#define RODAK_CRASH_PANIC_TEXT_ATTR
#endif

// Uninitialized on purpose: RTC_NOINIT_ATTR retains bytes across soft resets, panics, and WDTs.
RODAK_CRASH_NOINIT_ATTR CrashRecord g_rtc_crash_record;
#else
#define RODAK_CRASH_PANIC_TEXT_ATTR
#endif

// Lock-free 32-bit atomics only so RISC-V (ESP32-C3) and Xtensa never invoke libatomic locks.
static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "CrashRecord runtime counters must use lock-free 32-bit atomics");
static_assert(std::atomic<bool>::is_always_lock_free,
              "CrashRecord runtime flags must use lock-free bool atomics");

BootCrashSnapshot g_boot_crash_snapshot;
std::atomic<bool> g_boot_initialized{false};
std::atomic<uint32_t> g_cached_internal_free{0};
std::atomic<uint32_t> g_cached_internal_largest{0};
std::atomic<uint32_t> g_cached_uptime_sec{0};
std::atomic<bool> g_cached_heap_valid{false};

#if defined(ESP_PLATFORM) && defined(IDF_VER)
std::atomic<uint32_t> g_panic_hook_entered{0};
std::atomic<bool> g_shutdown_handler_registered{false};
#endif

RODAK_CRASH_PANIC_TEXT_ATTR inline uint32_t SaturatingInc(uint32_t value) noexcept {
    return value == UINT32_MAX ? UINT32_MAX : (value + 1u);
}

// Bitwise IEEE 802.3 CRC32 avoids a 1 KiB lookup table in .rodata and stays IRAM-safe if needed.
RODAK_CRASH_PANIC_TEXT_ATTR uint32_t ComputeCrc32Bytes(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u)));
            crc = (crc >> 1u) ^ (kCrc32Poly & mask);
        }
    }
    return ~crc;
}

RODAK_CRASH_PANIC_TEXT_ATTR uint32_t ComputeRecordCrc32Impl(const CrashRecord& record) noexcept {
    return ComputeCrc32Bytes(reinterpret_cast<const uint8_t*>(&record),
                             offsetof(CrashRecord, crc32));
}

RODAK_CRASH_PANIC_TEXT_ATTR bool ValidateRecordImpl(const CrashRecord& record) noexcept {
    if (record.magic != kCrashRecordMagic || record.version != kCrashRecordVersion ||
        record.reserved != 0u) {
        return false;
    }
    if (record.task_name[kCrashTaskNameBytes - 1u] != '\0') {
        return false;
    }
    return ComputeRecordCrc32Impl(record) == record.crc32;
}

RODAK_CRASH_PANIC_TEXT_ATTR void SanitizeTaskNameImpl(
    const char* raw, char (&out)[kCrashTaskNameBytes]) noexcept {
    for (size_t i = 0; i < kCrashTaskNameBytes; ++i) {
        out[i] = '\0';
    }
    if (raw == nullptr) {
        return;
    }
    size_t written = 0;
    bool has_visible = false;
    for (size_t i = 0; i < kCrashTaskNameBytes - 1u; ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch == '\0') {
            break;
        }
        if (ch >= 0x21u && ch <= 0x7Eu) {
            out[written++] = static_cast<char>(ch);
            has_visible = true;
        } else {
            out[written++] = '_';
        }
    }
    if (!has_visible) {
        for (size_t i = 0; i < kCrashTaskNameBytes; ++i) {
            out[i] = '\0';
        }
    }
}

RODAK_CRASH_PANIC_TEXT_ATTR CrashResetReason PanicKindToResetReason(CrashPanicKind kind) noexcept {
    switch (kind) {
        case CrashPanicKind::kIntWdt:
            return CrashResetReason::kIntWdt;
        case CrashPanicKind::kTaskWdt:
            return CrashResetReason::kTaskWdt;
        case CrashPanicKind::kNone:
            return CrashResetReason::kUnknown;
        case CrashPanicKind::kDebug:
        case CrashPanicKind::kAbort:
        case CrashPanicKind::kFault:
            return CrashResetReason::kPanic;
    }
    return CrashResetReason::kPanic;
}

RODAK_CRASH_PANIC_TEXT_ATTR void ZeroCrashRecord(CrashRecord& record) noexcept {
    auto* bytes = reinterpret_cast<uint8_t*>(&record);
    for (size_t i = 0; i < sizeof(CrashRecord); ++i) {
        bytes[i] = 0u;
    }
}

RODAK_CRASH_PANIC_TEXT_ATTR void LatchPanicImpl(CrashRecord& storage, CrashPanicKind panic_kind,
                                                int32_t core_id, uint32_t pc,
                                                const char* task_name, uint64_t uptime_ms,
                                                uint32_t internal_free, uint32_t internal_largest,
                                                bool has_heap_watermark) noexcept {
    uint32_t prev_crash_count = 0u;
    uint32_t prev_boot_count = 1u;
    if (ValidateRecordImpl(storage)) {
        prev_crash_count = storage.crash_count;
        prev_boot_count = storage.boot_count;
    }

    CrashRecord next;
    ZeroCrashRecord(next);
    next.magic = kCrashRecordMagic;
    next.version = kCrashRecordVersion;
    next.flags = static_cast<uint16_t>(kCrashFlagPanicCaptured | kCrashFlagAbnormalReset |
                                       kCrashFlagPendingReport);
    if (pc != 0u) {
        next.flags = static_cast<uint16_t>(next.flags | kCrashFlagHasPc);
    }
    if (has_heap_watermark) {
        next.flags = static_cast<uint16_t>(next.flags | kCrashFlagHasHeapWatermark);
        next.internal_free = internal_free;
        next.internal_largest = internal_largest;
    }
    next.crash_count = prev_crash_count;
    next.boot_count = prev_boot_count;
    next.reset_reason = static_cast<uint32_t>(PanicKindToResetReason(panic_kind));
    next.core_id = core_id;
    next.pc = pc;
    next.panic_exception = static_cast<uint32_t>(panic_kind);
    next.uptime_ms = uptime_ms;
    SanitizeTaskNameImpl(task_name, next.task_name);
    next.reserved = 0u;
    next.crc32 = ComputeRecordCrc32Impl(next);
    storage = next;
}

#if defined(ESP_PLATFORM) && defined(IDF_VER)
CrashResetReason MapEspResetReason(esp_reset_reason_t reason) noexcept {
    switch (reason) {
        case ESP_RST_POWERON:
            return CrashResetReason::kPowerOn;
        case ESP_RST_EXT:
            return CrashResetReason::kExt;
        case ESP_RST_SW:
            return CrashResetReason::kSw;
        case ESP_RST_PANIC:
            return CrashResetReason::kPanic;
        case ESP_RST_INT_WDT:
            return CrashResetReason::kIntWdt;
        case ESP_RST_TASK_WDT:
            return CrashResetReason::kTaskWdt;
        case ESP_RST_WDT:
            return CrashResetReason::kWdt;
        case ESP_RST_DEEPSLEEP:
            return CrashResetReason::kDeepSleep;
        case ESP_RST_BROWNOUT:
            return CrashResetReason::kBrownout;
        case ESP_RST_SDIO:
            return CrashResetReason::kSdio;
        case ESP_RST_USB:
            return CrashResetReason::kUsb;
        case ESP_RST_JTAG:
            return CrashResetReason::kJtag;
        case ESP_RST_EFUSE:
            return CrashResetReason::kEfuse;
        case ESP_RST_PWR_GLITCH:
            return CrashResetReason::kPwrGlitch;
        case ESP_RST_CPU_LOCKUP:
            return CrashResetReason::kCpuLockup;
        case ESP_RST_UNKNOWN:
        default:
            return CrashResetReason::kUnknown;
    }
}

RODAK_CRASH_PANIC_TEXT_ATTR CrashPanicKind MapPanicException(panic_exception_t exception) noexcept {
    switch (exception) {
        case PANIC_EXCEPTION_DEBUG:
            return CrashPanicKind::kDebug;
        case PANIC_EXCEPTION_IWDT:
            return CrashPanicKind::kIntWdt;
        case PANIC_EXCEPTION_TWDT:
            return CrashPanicKind::kTaskWdt;
        case PANIC_EXCEPTION_ABORT:
            return CrashPanicKind::kAbort;
        case PANIC_EXCEPTION_FAULT:
            return CrashPanicKind::kFault;
    }
    return CrashPanicKind::kFault;
}

void OnDeviceShutdown() {
    const uint64_t uptime_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000LL);
    const int32_t core_id = static_cast<int32_t>(esp_cpu_get_core_id());
    const char* task_name = nullptr;
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        TaskHandle_t task = xTaskGetCurrentTaskHandle();
        if (task != nullptr && esp_ptr_byte_accessible(task)) {
            const char* candidate = pcTaskGetName(task);
            if (candidate != nullptr && esp_ptr_byte_accessible(candidate)) {
                task_name = candidate;
            }
        }
    }
    const uint32_t internal_free =
        static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    const uint32_t internal_largest =
        static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    LatchNormalShutdownIntoCrashRecord(g_rtc_crash_record, core_id, task_name, uptime_ms,
                                       internal_free, internal_largest, true);
}
#endif

}  // namespace

uint32_t ComputeCrashRecordCrc32(const CrashRecord& record) noexcept {
    return ComputeRecordCrc32Impl(record);
}

bool ValidateCrashRecord(const CrashRecord& record) noexcept {
    return ValidateRecordImpl(record);
}

bool IsAbnormalResetReason(CrashResetReason reason) noexcept {
    switch (reason) {
        case CrashResetReason::kPanic:
        case CrashResetReason::kIntWdt:
        case CrashResetReason::kTaskWdt:
        case CrashResetReason::kWdt:
        case CrashResetReason::kBrownout:
        case CrashResetReason::kEfuse:
        case CrashResetReason::kPwrGlitch:
        case CrashResetReason::kCpuLockup:
            return true;
        case CrashResetReason::kUnknown:
        case CrashResetReason::kPowerOn:
        case CrashResetReason::kExt:
        case CrashResetReason::kSw:
        case CrashResetReason::kDeepSleep:
        case CrashResetReason::kSdio:
        case CrashResetReason::kUsb:
        case CrashResetReason::kJtag:
            return false;
    }
    return false;
}

const char* CrashResetReasonName(CrashResetReason reason) noexcept {
    switch (reason) {
        case CrashResetReason::kUnknown:
            return "unknown";
        case CrashResetReason::kPowerOn:
            return "poweron";
        case CrashResetReason::kExt:
            return "ext";
        case CrashResetReason::kSw:
            return "sw";
        case CrashResetReason::kPanic:
            return "panic";
        case CrashResetReason::kIntWdt:
            return "int_wdt";
        case CrashResetReason::kTaskWdt:
            return "task_wdt";
        case CrashResetReason::kWdt:
            return "wdt";
        case CrashResetReason::kDeepSleep:
            return "deepsleep";
        case CrashResetReason::kBrownout:
            return "brownout";
        case CrashResetReason::kSdio:
            return "sdio";
        case CrashResetReason::kUsb:
            return "usb";
        case CrashResetReason::kJtag:
            return "jtag";
        case CrashResetReason::kEfuse:
            return "efuse";
        case CrashResetReason::kPwrGlitch:
            return "pwr_glitch";
        case CrashResetReason::kCpuLockup:
            return "cpu_lockup";
    }
    return "unknown";
}

const char* CrashPanicKindName(CrashPanicKind kind) noexcept {
    switch (kind) {
        case CrashPanicKind::kNone:
            return "none";
        case CrashPanicKind::kDebug:
            return "debug";
        case CrashPanicKind::kIntWdt:
            return "iwdt";
        case CrashPanicKind::kTaskWdt:
            return "twdt";
        case CrashPanicKind::kAbort:
            return "abort";
        case CrashPanicKind::kFault:
            return "fault";
    }
    return "unknown";
}

void SanitizeCrashTaskName(const char* raw, char (&out)[kCrashTaskNameBytes]) noexcept {
    SanitizeTaskNameImpl(raw, out);
}

void ResetCrashRecordSession(CrashRecord& storage, CrashResetReason current_reset_reason) noexcept {
    ZeroCrashRecord(storage);
    storage.magic = kCrashRecordMagic;
    storage.version = kCrashRecordVersion;
    storage.flags = 0u;
    storage.crash_count = 0u;
    storage.boot_count = 1u;
    storage.reset_reason = static_cast<uint32_t>(current_reset_reason);
    storage.core_id = -1;
    storage.reserved = 0u;
    storage.crc32 = ComputeRecordCrc32Impl(storage);
}

void UpdateCrashRecordHealthWatermark(CrashRecord& storage, uint64_t uptime_ms,
                                      uint32_t internal_free, uint32_t internal_largest) noexcept {
    if (!ValidateRecordImpl(storage)) {
        return;
    }
    if ((storage.flags & kCrashFlagPendingReport) != 0u) {
        return;
    }
    storage.uptime_ms = uptime_ms;
    storage.internal_free = internal_free;
    storage.internal_largest = internal_largest;
    storage.flags = static_cast<uint16_t>(storage.flags | kCrashFlagHasHeapWatermark);
    storage.crc32 = ComputeRecordCrc32Impl(storage);
}

void LatchPanicIntoCrashRecord(CrashRecord& storage, CrashPanicKind panic_kind, int32_t core_id,
                               uint32_t pc, const char* task_name, uint64_t uptime_ms,
                               uint32_t internal_free, uint32_t internal_largest,
                               bool has_heap_watermark) noexcept {
    LatchPanicImpl(storage, panic_kind, core_id, pc, task_name, uptime_ms, internal_free,
                   internal_largest, has_heap_watermark);
}

void LatchNormalShutdownIntoCrashRecord(CrashRecord& storage, int32_t core_id,
                                        const char* task_name, uint64_t uptime_ms,
                                        uint32_t internal_free, uint32_t internal_largest,
                                        bool has_heap_watermark) noexcept {
    uint32_t prev_crash_count = 0u;
    uint32_t prev_boot_count = 1u;
    if (ValidateRecordImpl(storage)) {
        if ((storage.flags & kCrashFlagPanicCaptured) != 0u &&
            (storage.flags & kCrashFlagPendingReport) != 0u) {
            return;
        }
        prev_crash_count = storage.crash_count;
        prev_boot_count = storage.boot_count;
    }

    CrashRecord next;
    ZeroCrashRecord(next);
    next.magic = kCrashRecordMagic;
    next.version = kCrashRecordVersion;
    next.flags = static_cast<uint16_t>(kCrashFlagShutdownCaptured | kCrashFlagPendingReport);
    if (has_heap_watermark) {
        next.flags = static_cast<uint16_t>(next.flags | kCrashFlagHasHeapWatermark);
        next.internal_free = internal_free;
        next.internal_largest = internal_largest;
    }
    next.crash_count = prev_crash_count;
    next.boot_count = prev_boot_count;
    next.reset_reason = static_cast<uint32_t>(CrashResetReason::kSw);
    next.core_id = core_id;
    next.uptime_ms = uptime_ms;
    SanitizeTaskNameImpl(task_name, next.task_name);
    next.reserved = 0u;
    next.crc32 = ComputeRecordCrc32Impl(next);
    storage = next;
}

BootCrashSnapshot ConsumeCrashRecordOnBoot(CrashRecord& storage,
                                           CrashResetReason current_reset_reason) noexcept {
    BootCrashSnapshot snapshot{};
    if (current_reset_reason == CrashResetReason::kPowerOn || !ValidateRecordImpl(storage)) {
        ResetCrashRecordSession(storage, current_reset_reason);
        snapshot.has_previous_record = false;
        snapshot.previous_was_crash = false;
        snapshot.cold_or_corrupt_reset = true;
        snapshot.record = storage;
        return snapshot;
    }

    CrashRecord previous = storage;
    const bool panic_latched = (previous.flags & kCrashFlagPanicCaptured) != 0u &&
                               (previous.flags & kCrashFlagPendingReport) != 0u;
    const bool shutdown_latched = (previous.flags & kCrashFlagShutdownCaptured) != 0u &&
                                  (previous.flags & kCrashFlagPendingReport) != 0u;
    const bool reason_abnormal = IsAbnormalResetReason(current_reset_reason);
    const bool was_crash = reason_abnormal || panic_latched;

    if (current_reset_reason != CrashResetReason::kUnknown) {
        previous.reset_reason = static_cast<uint32_t>(current_reset_reason);
    } else if (panic_latched &&
               previous.reset_reason == static_cast<uint32_t>(CrashResetReason::kUnknown)) {
        previous.reset_reason = static_cast<uint32_t>(CrashResetReason::kPanic);
    }

    if (!panic_latched && !shutdown_latched) {
        previous.core_id = -1;
        previous.pc = 0u;
        previous.panic_exception = static_cast<uint32_t>(CrashPanicKind::kNone);
        std::memset(previous.task_name, 0, sizeof(previous.task_name));
        previous.flags = static_cast<uint16_t>(
            previous.flags &
            ~(kCrashFlagHasPc | kCrashFlagPanicCaptured | kCrashFlagShutdownCaptured));
    }

    previous.flags = static_cast<uint16_t>(previous.flags & ~kCrashFlagPendingReport);
    if (was_crash) {
        previous.crash_count = SaturatingInc(previous.crash_count);
        previous.flags = static_cast<uint16_t>(previous.flags | kCrashFlagAbnormalReset);
    } else {
        previous.flags = static_cast<uint16_t>(previous.flags & ~kCrashFlagAbnormalReset);
    }
    previous.crc32 = ComputeRecordCrc32Impl(previous);

    ZeroCrashRecord(storage);
    storage.magic = kCrashRecordMagic;
    storage.version = kCrashRecordVersion;
    storage.flags = 0u;
    storage.crash_count = previous.crash_count;
    storage.boot_count = SaturatingInc(previous.boot_count);
    storage.reset_reason = static_cast<uint32_t>(current_reset_reason);
    storage.core_id = -1;
    storage.reserved = 0u;
    storage.crc32 = ComputeRecordCrc32Impl(storage);

    snapshot.has_previous_record = true;
    snapshot.previous_was_crash = was_crash;
    snapshot.cold_or_corrupt_reset = false;
    snapshot.record = previous;
    return snapshot;
}

size_t FormatCrashSummary(const BootCrashSnapshot& snapshot, char* out, size_t out_size) noexcept {
    if (out == nullptr || out_size == 0u) {
        return 0u;
    }
    const CrashRecord& rec = snapshot.record;
    const auto reason = static_cast<CrashResetReason>(rec.reset_reason);
    const char* task = rec.task_name[0] != '\0' ? rec.task_name : "none";
    const int written = std::snprintf(
        out, out_size,
        "prev_reset=%s abnormal=%u count=%" PRIu32 " boot=%" PRIu32 " up_ms=%" PRIu64
        " core=%" PRId32 " pc=0x%" PRIx32 " task=%s int_free=%" PRIu32 " int_largest=%" PRIu32,
        CrashResetReasonName(reason), snapshot.previous_was_crash ? 1u : 0u, rec.crash_count,
        rec.boot_count, rec.uptime_ms, rec.core_id, rec.pc, task, rec.internal_free,
        rec.internal_largest);
    if (written < 0) {
        out[0] = '\0';
        return 0u;
    }
    const size_t len = static_cast<size_t>(written);
    return len >= out_size ? (out_size - 1u) : len;
}

void RecordCrashHealthWatermark(uint32_t internal_free, uint32_t internal_largest) noexcept {
    g_cached_internal_free.store(internal_free, std::memory_order_relaxed);
    g_cached_internal_largest.store(internal_largest, std::memory_order_relaxed);
    g_cached_heap_valid.store(true, std::memory_order_release);
#if defined(ESP_PLATFORM) && defined(IDF_VER)
    const uint64_t uptime_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000LL);
    const uint64_t uptime_sec = uptime_ms / 1000ULL;
    g_cached_uptime_sec.store(
        uptime_sec > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(uptime_sec),
        std::memory_order_relaxed);
    if (g_boot_initialized.load(std::memory_order_acquire)) {
        UpdateCrashRecordHealthWatermark(g_rtc_crash_record, uptime_ms, internal_free,
                                         internal_largest);
    }
#endif
}

void InitBootCrashRecord() noexcept {
    bool expected = false;
    if (!g_boot_initialized.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
#if defined(ESP_PLATFORM) && defined(IDF_VER)
    const CrashResetReason reason = MapEspResetReason(esp_reset_reason());
    g_boot_crash_snapshot = ConsumeCrashRecordOnBoot(g_rtc_crash_record, reason);

    bool shutdown_expected = false;
    if (g_shutdown_handler_registered.compare_exchange_strong(shutdown_expected, true,
                                                              std::memory_order_acq_rel)) {
        (void)esp_register_shutdown_handler(OnDeviceShutdown);
    }

    if (g_boot_crash_snapshot.has_previous_record) {
        char summary[192];
        FormatCrashSummary(g_boot_crash_snapshot, summary, sizeof(summary));
        if (g_boot_crash_snapshot.previous_was_crash) {
            ESP_LOGW(kCrashLogTag, "%s", summary);
        } else {
            ESP_LOGI(kCrashLogTag, "%s", summary);
        }
    }

    RecordCrashHealthWatermark(
        static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
        static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
#else
    ZeroCrashRecord(g_boot_crash_snapshot.record);
    ResetCrashRecordSession(g_boot_crash_snapshot.record, CrashResetReason::kPowerOn);
    g_boot_crash_snapshot.has_previous_record = false;
    g_boot_crash_snapshot.previous_was_crash = false;
    g_boot_crash_snapshot.cold_or_corrupt_reset = true;
#endif
}

BootCrashSnapshot GetLastBootCrashRecord() noexcept {
    if (!g_boot_initialized.load(std::memory_order_acquire)) {
        BootCrashSnapshot empty{};
        ZeroCrashRecord(empty.record);
        return empty;
    }
    return g_boot_crash_snapshot;
}

}  // namespace rodak

#if defined(ESP_PLATFORM) && defined(IDF_VER)
extern "C" void __real_esp_panic_handler(panic_info_t* info);

extern "C" RODAK_CRASH_PANIC_TEXT_ATTR void __wrap_esp_panic_handler(panic_info_t* info) {
    if (rodak::g_panic_hook_entered.exchange(1u, std::memory_order_acq_rel) == 0u) {
        const rodak::CrashPanicKind kind =
            info != nullptr ? rodak::MapPanicException(info->exception)
                            : rodak::CrashPanicKind::kFault;
        const int32_t core_id =
            info != nullptr ? static_cast<int32_t>(info->core)
                            : static_cast<int32_t>(esp_cpu_get_core_id());
        const uint32_t pc = info != nullptr
                                ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(info->addr))
                                : 0u;
        const bool has_heap = rodak::g_cached_heap_valid.load(std::memory_order_acquire);
        const uint32_t internal_free =
            has_heap ? rodak::g_cached_internal_free.load(std::memory_order_relaxed) : 0u;
        const uint32_t internal_largest =
            has_heap ? rodak::g_cached_internal_largest.load(std::memory_order_relaxed) : 0u;

        uint64_t uptime_ms =
            static_cast<uint64_t>(rodak::g_cached_uptime_sec.load(std::memory_order_relaxed)) *
            1000ULL;
        const char* task_name = nullptr;
        if (spi_flash_cache_enabled()) {
            uptime_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000LL);
            if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
                TaskHandle_t task = xTaskGetCurrentTaskHandle();
                if (task != nullptr && esp_ptr_byte_accessible(task)) {
                    const char* candidate = pcTaskGetName(task);
                    if (candidate != nullptr && esp_ptr_byte_accessible(candidate)) {
                        task_name = candidate;
                    }
                }
            }
        }

        rodak::LatchPanicImpl(rodak::g_rtc_crash_record, kind, core_id, pc, task_name, uptime_ms,
                              internal_free, internal_largest, has_heap);
    }
    __real_esp_panic_handler(info);
}
#endif
