#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

#include "wasm_export.h"

namespace rodakos {

inline constexpr size_t kMiniAppMinInternalLargestFreeBytes = 8192;
inline constexpr size_t kMiniAppSystemPsramReserveBytes = 1048576;
inline constexpr size_t kMiniAppMinQuotaBytes = 65536;
inline constexpr size_t kMiniAppDefaultQuotaBytes = 1048576;
inline constexpr size_t kMiniAppMaxQuotaBytes = 1572864;
inline constexpr size_t kMiniAppMaxWidgets = 128;
inline constexpr size_t kMiniAppWidgetChargeBytes = 512;

struct MiniAppHeapSnapshot {
    size_t internal_largest_free_bytes = 0;
    size_t psram_free_bytes = 0;
};

using MiniAppHeapSnapshotProvider = std::function<MiniAppHeapSnapshot()>;

MiniAppHeapSnapshot QueryDefaultMiniAppHeapSnapshot();
bool CheckMiniAppHeapAdmission(size_t quota_bytes,
                               const MiniAppHeapSnapshot& snapshot,
                               std::string& error);

class MiniAppQuotaLedger {
public:
    explicit MiniAppQuotaLedger(size_t quota_bytes = kMiniAppDefaultQuotaBytes);
    ~MiniAppQuotaLedger();

    MiniAppQuotaLedger(const MiniAppQuotaLedger&) = delete;
    MiniAppQuotaLedger& operator=(const MiniAppQuotaLedger&) = delete;

    void ResetQuota(size_t quota_bytes);

    void* Allocate(size_t size, bool zero_init);
    void* Reallocate(void* ptr, size_t new_size, bool zero_init_growth);
    void Free(void* ptr);

    bool ChargeSynthetic(size_t bytes);
    void ReleaseSynthetic(size_t bytes);

    bool ChargeWidget();
    void ReleaseWidget();

    char* CopyStringChecked(std::string_view text);
    void FreeCopiedString(char* copy);

    void ForceReleaseAll();

    size_t quota_bytes() const;
    size_t used_bytes() const;
    size_t peak_bytes() const;
    size_t active_block_count() const;
    size_t live_widget_count() const;
    size_t allocation_failures() const;

    static void* WamrMalloc(mem_alloc_usage_t usage, void* user_data, unsigned int size);
    static void* WamrRealloc(mem_alloc_usage_t usage,
                             bool full_size_mmaped,
                             void* user_data,
                             void* ptr,
                             unsigned int size);
    static void WamrFree(mem_alloc_usage_t usage, void* user_data, void* ptr);

private:
    struct alignas(16) BlockHeader {
        uint64_t magic = 0;
        MiniAppQuotaLedger* owner = nullptr;
        BlockHeader* prev = nullptr;
        BlockHeader* next = nullptr;
        size_t requested_bytes = 0;
        uint64_t reserved_pad = 0;
    };
    static_assert(sizeof(BlockHeader) % 16 == 0, "BlockHeader must preserve 16-byte payload alignment");

    static void* RawBackingAlloc(size_t bytes);
    static void RawBackingFree(void* ptr);

    mutable std::mutex mutex_;
    size_t quota_bytes_ = kMiniAppDefaultQuotaBytes;
    size_t allocated_block_bytes_ = 0;
    size_t synthetic_bytes_ = 0;
    size_t peak_bytes_ = 0;
    size_t active_block_count_ = 0;
    size_t live_widget_count_ = 0;
    size_t allocation_failures_ = 0;
    BlockHeader* head_ = nullptr;
};

class ScopedActiveMiniAppLedger {
public:
    explicit ScopedActiveMiniAppLedger(MiniAppQuotaLedger* ledger);
    ~ScopedActiveMiniAppLedger();

    ScopedActiveMiniAppLedger(const ScopedActiveMiniAppLedger&) = delete;
    ScopedActiveMiniAppLedger& operator=(const ScopedActiveMiniAppLedger&) = delete;

    static MiniAppQuotaLedger* Current();

private:
    MiniAppQuotaLedger* previous_ = nullptr;
};

bool AcquireMiniAppWamrRuntime(NativeSymbol* symbols,
                               uint32_t symbol_count,
                               size_t& out_global_overhead_bytes,
                               std::string& error);
void ReleaseMiniAppWamrRuntime();

}  // namespace rodakos
