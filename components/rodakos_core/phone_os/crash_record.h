#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rodak {

inline constexpr uint32_t kCrashRecordMagic = 0x52444B43u;  // "RDKC"
inline constexpr uint16_t kCrashRecordVersion = 1u;
inline constexpr size_t kCrashTaskNameBytes = 16u;

enum class CrashResetReason : uint32_t {
    kUnknown = 0,
    kPowerOn = 1,
    kExt = 2,
    kSw = 3,
    kPanic = 4,
    kIntWdt = 5,
    kTaskWdt = 6,
    kWdt = 7,
    kDeepSleep = 8,
    kBrownout = 9,
    kSdio = 10,
    kUsb = 11,
    kJtag = 12,
    kEfuse = 13,
    kPwrGlitch = 14,
    kCpuLockup = 15,
};

enum class CrashPanicKind : uint32_t {
    kNone = 0,
    kDebug = 1,
    kIntWdt = 2,
    kTaskWdt = 3,
    kAbort = 4,
    kFault = 5,
};

inline constexpr uint16_t kCrashFlagPanicCaptured = 1u << 0;
inline constexpr uint16_t kCrashFlagShutdownCaptured = 1u << 1;
inline constexpr uint16_t kCrashFlagAbnormalReset = 1u << 2;
inline constexpr uint16_t kCrashFlagPendingReport = 1u << 3;
inline constexpr uint16_t kCrashFlagHasPc = 1u << 4;
inline constexpr uint16_t kCrashFlagHasHeapWatermark = 1u << 5;

// Fixed-size trivial POD kept in RTC_NOINIT / NOINIT RAM across soft resets.
// Zero implicit padding bytes so CRC32 covers the exact deterministic image.
// Must never hold raw stack dumps, NVS strings, Wi-Fi credentials, tokens, or voice text.
struct CrashRecord {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t crash_count;
    uint32_t boot_count;
    uint32_t reset_reason;
    int32_t core_id;
    uint32_t pc;
    uint32_t internal_free;
    uint32_t internal_largest;
    uint32_t panic_exception;
    uint64_t uptime_ms;
    char task_name[kCrashTaskNameBytes];
    uint32_t reserved;
    uint32_t crc32;
};

static_assert(sizeof(CrashRecord) == 72, "CrashRecord layout must stay compact without padding");
static_assert(sizeof(CrashRecord) <= 128, "CrashRecord must stay <= 128 bytes");
static_assert(std::is_trivially_default_constructible_v<CrashRecord> &&
                  std::is_trivially_copyable_v<CrashRecord>,
              "CrashRecord must remain trivial so RTC_NOINIT storage has zero startup init");
static_assert(std::is_standard_layout_v<CrashRecord>, "CrashRecord must be standard layout");
static_assert(std::is_trivially_copyable_v<CrashRecord>, "CrashRecord must be trivially copyable");
static_assert(std::is_trivially_destructible_v<CrashRecord>,
              "CrashRecord must have zero __cxa_atexit destructors");
static_assert(offsetof(CrashRecord, crc32) == sizeof(CrashRecord) - sizeof(uint32_t),
              "crc32 must be the final field of CrashRecord");

struct BootCrashSnapshot {
    bool has_previous_record;
    bool previous_was_crash;
    bool cold_or_corrupt_reset;
    CrashRecord record;
};

static_assert(std::is_trivially_copyable_v<BootCrashSnapshot>,
              "BootCrashSnapshot must be trivially copyable");
static_assert(std::is_trivially_destructible_v<BootCrashSnapshot>,
              "BootCrashSnapshot must have zero __cxa_atexit destructors");

uint32_t ComputeCrashRecordCrc32(const CrashRecord& record) noexcept;
bool ValidateCrashRecord(const CrashRecord& record) noexcept;
bool IsAbnormalResetReason(CrashResetReason reason) noexcept;
const char* CrashResetReasonName(CrashResetReason reason) noexcept;
const char* CrashPanicKindName(CrashPanicKind kind) noexcept;

// Copies up to 15 printable ASCII non-whitespace characters into `out`, replacing control/non-ASCII
// or whitespace bytes with '_' and zero-filling all trailing bytes including the NUL terminator.
void SanitizeCrashTaskName(const char* raw, char (&out)[kCrashTaskNameBytes]) noexcept;

void ResetCrashRecordSession(CrashRecord& storage, CrashResetReason current_reset_reason) noexcept;
void UpdateCrashRecordHealthWatermark(CrashRecord& storage, uint64_t uptime_ms,
                                      uint32_t internal_free, uint32_t internal_largest) noexcept;
void LatchPanicIntoCrashRecord(CrashRecord& storage, CrashPanicKind panic_kind, int32_t core_id,
                               uint32_t pc, const char* task_name, uint64_t uptime_ms,
                               uint32_t internal_free, uint32_t internal_largest,
                               bool has_heap_watermark) noexcept;
void LatchNormalShutdownIntoCrashRecord(CrashRecord& storage, int32_t core_id,
                                        const char* task_name, uint64_t uptime_ms,
                                        uint32_t internal_free, uint32_t internal_largest,
                                        bool has_heap_watermark) noexcept;
BootCrashSnapshot ConsumeCrashRecordOnBoot(CrashRecord& storage,
                                           CrashResetReason current_reset_reason) noexcept;
size_t FormatCrashSummary(const BootCrashSnapshot& snapshot, char* out, size_t out_size) noexcept;

// Lock-free device runtime hooks (safe no-ops or in-memory state on host).
void InitBootCrashRecord() noexcept;
void RecordCrashHealthWatermark(uint32_t internal_free, uint32_t internal_largest) noexcept;
BootCrashSnapshot GetLastBootCrashRecord() noexcept;

}  // namespace rodak
