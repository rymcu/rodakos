#include "miniapp/miniapp_quota_ledger.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

namespace rodakos {
namespace {

constexpr uint64_t kLiveBlockMagic = 0x524D494E49424C4BULL;  // "RMINIBLK"
constexpr uint64_t kFreedBlockMagic = 0x4652454544424C4BULL;
constexpr size_t kGlobalRuntimeQuotaBytes = 49152;

thread_local MiniAppQuotaLedger* g_active_thread_ledger = nullptr;

std::mutex& GlobalWamrMutex() {
    static std::mutex mutex;
    return mutex;
}

MiniAppQuotaLedger& GlobalWamrRuntimeLedger() {
    static MiniAppQuotaLedger ledger(kGlobalRuntimeQuotaBytes);
    return ledger;
}

size_t g_wamr_runtime_refcount = 0;

}  // namespace

MiniAppHeapSnapshot QueryDefaultMiniAppHeapSnapshot() {
    MiniAppHeapSnapshot snapshot;
#if defined(ESP_PLATFORM)
    snapshot.internal_largest_free_bytes =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    snapshot.psram_free_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#else
    snapshot.internal_largest_free_bytes = 65536;
    snapshot.psram_free_bytes = 8u * 1024u * 1024u;
#endif
    return snapshot;
}

bool CheckMiniAppHeapAdmission(size_t quota_bytes,
                               const MiniAppHeapSnapshot& snapshot,
                               std::string& error) {
    if (quota_bytes < kMiniAppMinQuotaBytes || quota_bytes > kMiniAppMaxQuotaBytes) {
        error = "quota_range_invalid";
        return false;
    }
    if (snapshot.internal_largest_free_bytes < kMiniAppMinInternalLargestFreeBytes) {
        error = "heap_internal_dma_low";
        return false;
    }
    if (snapshot.psram_free_bytes < quota_bytes + kMiniAppSystemPsramReserveBytes) {
        error = "heap_psram_reserve_low";
        return false;
    }
    error.clear();
    return true;
}

MiniAppQuotaLedger::MiniAppQuotaLedger(size_t quota_bytes) : quota_bytes_(quota_bytes) {}

MiniAppQuotaLedger::~MiniAppQuotaLedger() {
    ForceReleaseAll();
}

void MiniAppQuotaLedger::ResetQuota(size_t quota_bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    quota_bytes_ = quota_bytes;
    peak_bytes_ = allocated_block_bytes_ + synthetic_bytes_;
    allocation_failures_ = 0;
}

void* MiniAppQuotaLedger::RawBackingAlloc(size_t bytes) {
#if defined(ESP_PLATFORM)
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::malloc(bytes);
#endif
}

void MiniAppQuotaLedger::RawBackingFree(void* ptr) {
#if defined(ESP_PLATFORM)
    heap_caps_free(ptr);
#else
    std::free(ptr);
#endif
}

void* MiniAppQuotaLedger::Allocate(size_t size, bool zero_init) {
    const size_t effective = size == 0 ? 1 : size;
    if (effective > std::numeric_limits<size_t>::max() - sizeof(BlockHeader)) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++allocation_failures_;
        return nullptr;
    }
    const size_t charged = sizeof(BlockHeader) + effective;

    std::lock_guard<std::mutex> lock(mutex_);
    const size_t current_used = allocated_block_bytes_ + synthetic_bytes_;
    if (charged > quota_bytes_ || current_used > quota_bytes_ - charged) {
        ++allocation_failures_;
        return nullptr;
    }

    auto* header = static_cast<BlockHeader*>(RawBackingAlloc(charged));
    if (header == nullptr) {
        ++allocation_failures_;
        return nullptr;
    }

    header->magic = kLiveBlockMagic;
    header->owner = this;
    header->prev = nullptr;
    header->next = head_;
    header->requested_bytes = effective;
    header->reserved_pad = 0;
    if (head_ != nullptr) {
        head_->prev = header;
    }
    head_ = header;

    allocated_block_bytes_ += charged;
    ++active_block_count_;
    peak_bytes_ = std::max(peak_bytes_, allocated_block_bytes_ + synthetic_bytes_);

    void* payload = static_cast<void*>(header + 1);
    if (zero_init) {
        std::memset(payload, 0, effective);
    }
    return payload;
}

void* MiniAppQuotaLedger::Reallocate(void* ptr, size_t new_size, bool zero_init_growth) {
    if (ptr == nullptr) {
        return Allocate(new_size, zero_init_growth);
    }
    if (new_size == 0) {
        Free(ptr);
        return nullptr;
    }
    if (new_size > std::numeric_limits<size_t>::max() - sizeof(BlockHeader)) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++allocation_failures_;
        return nullptr;
    }
    const size_t new_charged = sizeof(BlockHeader) + new_size;

    std::lock_guard<std::mutex> lock(mutex_);
    auto* old_header = static_cast<BlockHeader*>(ptr) - 1;
    if (old_header->magic != kLiveBlockMagic || old_header->owner != this) {
        ++allocation_failures_;
        return nullptr;
    }

    const size_t old_size = old_header->requested_bytes;
    const size_t old_charged = sizeof(BlockHeader) + old_size;
    const size_t base_used =
        (allocated_block_bytes_ >= old_charged ? allocated_block_bytes_ - old_charged : 0) +
        synthetic_bytes_;
    if (new_charged > quota_bytes_ || base_used > quota_bytes_ - new_charged) {
        ++allocation_failures_;
        return nullptr;
    }

    auto* new_header = static_cast<BlockHeader*>(RawBackingAlloc(new_charged));
    if (new_header == nullptr) {
        ++allocation_failures_;
        return nullptr;
    }

    void* new_payload = static_cast<void*>(new_header + 1);
    const size_t copy_bytes = std::min(old_size, new_size);
    std::memcpy(new_payload, ptr, copy_bytes);
    if (zero_init_growth && new_size > old_size) {
        std::memset(static_cast<uint8_t*>(new_payload) + old_size, 0, new_size - old_size);
    }

    if (old_header->prev != nullptr) {
        old_header->prev->next = old_header->next;
    } else {
        head_ = old_header->next;
    }
    if (old_header->next != nullptr) {
        old_header->next->prev = old_header->prev;
    }
    old_header->magic = kFreedBlockMagic;
    old_header->owner = nullptr;
    RawBackingFree(old_header);

    new_header->magic = kLiveBlockMagic;
    new_header->owner = this;
    new_header->prev = nullptr;
    new_header->next = head_;
    new_header->requested_bytes = new_size;
    new_header->reserved_pad = 0;
    if (head_ != nullptr) {
        head_->prev = new_header;
    }
    head_ = new_header;

    allocated_block_bytes_ =
        (allocated_block_bytes_ >= old_charged ? allocated_block_bytes_ - old_charged : 0) +
        new_charged;
    peak_bytes_ = std::max(peak_bytes_, allocated_block_bytes_ + synthetic_bytes_);
    return new_payload;
}

void MiniAppQuotaLedger::Free(void* ptr) {
    if (ptr == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto* header = static_cast<BlockHeader*>(ptr) - 1;
    if (header->magic != kLiveBlockMagic || header->owner != this) {
        return;
    }
    if (header->prev != nullptr) {
        header->prev->next = header->next;
    } else {
        head_ = header->next;
    }
    if (header->next != nullptr) {
        header->next->prev = header->prev;
    }
    const size_t charged = sizeof(BlockHeader) + header->requested_bytes;
    if (allocated_block_bytes_ >= charged) {
        allocated_block_bytes_ -= charged;
    } else {
        allocated_block_bytes_ = 0;
    }
    if (active_block_count_ > 0) {
        --active_block_count_;
    }
    header->magic = kFreedBlockMagic;
    header->owner = nullptr;
    RawBackingFree(header);
}

bool MiniAppQuotaLedger::ChargeSynthetic(size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t current_used = allocated_block_bytes_ + synthetic_bytes_;
    if (bytes > quota_bytes_ || current_used > quota_bytes_ - bytes) {
        ++allocation_failures_;
        return false;
    }
    synthetic_bytes_ += bytes;
    peak_bytes_ = std::max(peak_bytes_, allocated_block_bytes_ + synthetic_bytes_);
    return true;
}

void MiniAppQuotaLedger::ReleaseSynthetic(size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (synthetic_bytes_ >= bytes) {
        synthetic_bytes_ -= bytes;
    } else {
        synthetic_bytes_ = 0;
    }
}

bool MiniAppQuotaLedger::ChargeWidget() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (live_widget_count_ >= kMiniAppMaxWidgets) {
        ++allocation_failures_;
        return false;
    }
    const size_t current_used = allocated_block_bytes_ + synthetic_bytes_;
    if (kMiniAppWidgetChargeBytes > quota_bytes_ ||
        current_used > quota_bytes_ - kMiniAppWidgetChargeBytes) {
        ++allocation_failures_;
        return false;
    }
    ++live_widget_count_;
    synthetic_bytes_ += kMiniAppWidgetChargeBytes;
    peak_bytes_ = std::max(peak_bytes_, allocated_block_bytes_ + synthetic_bytes_);
    return true;
}

void MiniAppQuotaLedger::ReleaseWidget() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (live_widget_count_ == 0) {
        return;
    }
    --live_widget_count_;
    if (synthetic_bytes_ >= kMiniAppWidgetChargeBytes) {
        synthetic_bytes_ -= kMiniAppWidgetChargeBytes;
    } else {
        synthetic_bytes_ = 0;
    }
}

char* MiniAppQuotaLedger::CopyStringChecked(std::string_view text) {
    if (text.size() == std::numeric_limits<size_t>::max()) {
        return nullptr;
    }
    auto* copy = static_cast<char*>(Allocate(text.size() + 1, false));
    if (copy == nullptr) {
        return nullptr;
    }
    if (!text.empty()) {
        std::memcpy(copy, text.data(), text.size());
    }
    copy[text.size()] = '\0';
    return copy;
}

void MiniAppQuotaLedger::FreeCopiedString(char* copy) {
    Free(copy);
}

void MiniAppQuotaLedger::ForceReleaseAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    BlockHeader* cursor = head_;
    while (cursor != nullptr) {
        BlockHeader* next = cursor->next;
        cursor->magic = kFreedBlockMagic;
        cursor->owner = nullptr;
        RawBackingFree(cursor);
        cursor = next;
    }
    head_ = nullptr;
    allocated_block_bytes_ = 0;
    synthetic_bytes_ = 0;
    active_block_count_ = 0;
    live_widget_count_ = 0;
}

size_t MiniAppQuotaLedger::quota_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return quota_bytes_;
}

size_t MiniAppQuotaLedger::used_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return allocated_block_bytes_ + synthetic_bytes_;
}

size_t MiniAppQuotaLedger::peak_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return peak_bytes_;
}

size_t MiniAppQuotaLedger::active_block_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_block_count_;
}

size_t MiniAppQuotaLedger::live_widget_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return live_widget_count_;
}

size_t MiniAppQuotaLedger::allocation_failures() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return allocation_failures_;
}

void* MiniAppQuotaLedger::WamrMalloc(mem_alloc_usage_t usage,
                                     void* user_data,
                                     unsigned int size) {
    MiniAppQuotaLedger* target = ScopedActiveMiniAppLedger::Current();
    if (target == nullptr) {
        target = static_cast<MiniAppQuotaLedger*>(user_data);
    }
    if (target == nullptr) {
        return nullptr;
    }
    return target->Allocate(static_cast<size_t>(size), usage == Alloc_For_LinearMemory);
}

void* MiniAppQuotaLedger::WamrRealloc(mem_alloc_usage_t usage,
                                      bool full_size_mmaped,
                                      void* user_data,
                                      void* ptr,
                                      unsigned int size) {
    (void)full_size_mmaped;
    if (ptr != nullptr) {
        auto* header = static_cast<BlockHeader*>(ptr) - 1;
        if (header->magic == kLiveBlockMagic && header->owner != nullptr) {
            return header->owner->Reallocate(
                ptr, static_cast<size_t>(size), usage == Alloc_For_LinearMemory);
        }
    }
    MiniAppQuotaLedger* target = ScopedActiveMiniAppLedger::Current();
    if (target == nullptr) {
        target = static_cast<MiniAppQuotaLedger*>(user_data);
    }
    if (target == nullptr) {
        return nullptr;
    }
    return target->Reallocate(ptr, static_cast<size_t>(size), usage == Alloc_For_LinearMemory);
}

void MiniAppQuotaLedger::WamrFree(mem_alloc_usage_t usage, void* user_data, void* ptr) {
    (void)usage;
    (void)user_data;
    if (ptr == nullptr) {
        return;
    }
    auto* header = static_cast<BlockHeader*>(ptr) - 1;
    if (header->magic == kLiveBlockMagic && header->owner != nullptr) {
        header->owner->Free(ptr);
    }
}

ScopedActiveMiniAppLedger::ScopedActiveMiniAppLedger(MiniAppQuotaLedger* ledger)
    : previous_(g_active_thread_ledger) {
    g_active_thread_ledger = ledger;
}

ScopedActiveMiniAppLedger::~ScopedActiveMiniAppLedger() {
    g_active_thread_ledger = previous_;
}

MiniAppQuotaLedger* ScopedActiveMiniAppLedger::Current() {
    return g_active_thread_ledger;
}

bool AcquireMiniAppWamrRuntime(NativeSymbol* symbols,
                               uint32_t symbol_count,
                               size_t& out_global_overhead_bytes,
                               std::string& error) {
    std::lock_guard<std::mutex> lock(GlobalWamrMutex());
    MiniAppQuotaLedger& runtime_ledger = GlobalWamrRuntimeLedger();
    if (g_wamr_runtime_refcount == 0) {
        runtime_ledger.ForceReleaseAll();
        runtime_ledger.ResetQuota(kGlobalRuntimeQuotaBytes);
        RuntimeInitArgs init_args{};
        init_args.mem_alloc_type = Alloc_With_Allocator;
        init_args.mem_alloc_option.allocator.malloc_func =
            reinterpret_cast<void*>(&MiniAppQuotaLedger::WamrMalloc);
        init_args.mem_alloc_option.allocator.realloc_func =
            reinterpret_cast<void*>(&MiniAppQuotaLedger::WamrRealloc);
        init_args.mem_alloc_option.allocator.free_func =
            reinterpret_cast<void*>(&MiniAppQuotaLedger::WamrFree);
        init_args.mem_alloc_option.allocator.user_data = &runtime_ledger;
        init_args.native_module_name = "rodak_miniapp";
        init_args.native_symbols = symbols;
        init_args.n_native_symbols = symbol_count;

        ScopedActiveMiniAppLedger scope(&runtime_ledger);
        if (!wasm_runtime_full_init(&init_args)) {
            runtime_ledger.ForceReleaseAll();
            error = "wamr_runtime_init_failed";
            return false;
        }
    }
    ++g_wamr_runtime_refcount;
    out_global_overhead_bytes = runtime_ledger.used_bytes();
    error.clear();
    return true;
}

void ReleaseMiniAppWamrRuntime() {
    std::lock_guard<std::mutex> lock(GlobalWamrMutex());
    if (g_wamr_runtime_refcount == 0) {
        return;
    }
    --g_wamr_runtime_refcount;
    if (g_wamr_runtime_refcount == 0) {
        MiniAppQuotaLedger& runtime_ledger = GlobalWamrRuntimeLedger();
        ScopedActiveMiniAppLedger scope(&runtime_ledger);
        wasm_runtime_destroy();
        runtime_ledger.ForceReleaseAll();
    }
}

}  // namespace rodakos
