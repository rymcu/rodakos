#pragma once

#include "phone_os/standard_product_runner.h"
#include "phone_os/user_app.h"

#include <atomic>
#include <cstdint>

// Only Standard products whose `ui` feature pulls esp_lvgl_port into main get the device backend;
// headless Standard builds keep zero LVGL compile and link dependencies.
#if __has_include(<esp_lvgl_port.h>) && __has_include(<dev_display_lcd.h>)
#define RODAK_STANDARD_HAS_COMPACT_DISPLAY 1
#else
#define RODAK_STANDARD_HAS_COMPACT_DISPLAY 0
#endif

namespace rodak {

// Standard / Hybrid Tier 1 product entry point executing through rodak::Run() + AppActorLoop.
int RunStandardProduct(const UserAppDescriptor& descriptor,
                       void* user_state,
                       ComposeStandardFn compose_fn,
                       const StandardProductSpec& spec,
                       const StandardDisplayHooks* display_hooks = nullptr);

// A product without hooks (or with an empty init hook) boots exactly like a headless product.
inline bool RunStandardDisplayInit(const StandardDisplayHooks* hooks, ProductContext& boot_ctx) {
    if (hooks == nullptr || hooks->init_display == nullptr) {
        return true;
    }
    return hooks->init_display(hooks->context, boot_ctx);
}

// The clock is read only when a tick hook is installed, so headless products never pay for it.
template <typename NowFn>
inline void RunStandardDisplayTick(const StandardDisplayHooks* hooks, NowFn&& now_us) {
    if (hooks == nullptr || hooks->on_tick == nullptr) {
        return;
    }
    hooks->on_tick(hooks->context, now_us());
}

// esp_lvgl_port 2.8 treats a lock timeout of 0 as portMAX_DELAY, and refreshes run inside app_main
// actor callbacks that must return within 50 ms, so the refresh wait keeps half of that budget for
// rendering.
inline constexpr uint32_t kCompactDisplayMaxRefreshLockMs = 25;

struct CompactDisplayConfig {
    // Two 12-row RGB565 DMA bounce buffers on a 240 px panel consume only 11.5 KiB of internal DMA
    // RAM, leaving contiguous internal SRAM for Wi-Fi, TLS/MQTT, and Direct A/B OTA on no-PSRAM chips.
    uint32_t draw_buffer_rows = 12;
    int task_priority = 1;
    int task_stack = 6144;
    int task_core = 1;
    uint32_t publish_lock_timeout_ms = 200;
    uint32_t refresh_lock_timeout_ms = 20;
};

// Platform seam: firmware binds esp_lvgl_port, host tests bind fakes. `open` resolves the board LCD,
// starts the port and registers the display, returning an opaque display handle or nullptr.
struct CompactDisplayPortOps {
    void* context = nullptr;
    void* (*open)(void* context, const CompactDisplayConfig& config) = nullptr;
    bool (*lock)(void* context, uint32_t timeout_ms) = nullptr;
    void (*unlock)(void* context) = nullptr;
};

enum class CompactDisplayState : uint8_t {
    kIdle = 0,
    kOpening,
    kOpened,
    kPublishing,
    kReady,
    // The panel and port are live but no widgets were published (lock timeout or failed build).
    kUnpublished,
    kUnavailable,
};

enum class CompactDisplayPublish : uint8_t {
    kRejected = 0,
    kLockTimeout,
    kBuildFailed,
    kReady,
};

enum class CompactDisplayRefresh : uint8_t {
    kNotReady = 0,
    kBusy,
    kRendered,
};

// Boot-lifetime compact display shared by Standard products. Each step runs at most once per boot and
// every failure is terminal: the product keeps booting headless, and nothing is retried, torn down or
// re-opened. Product widgets, view mapping and sampling stay in the product's build/render callbacks,
// which are the only code ever run under the UI lock.
//
// Only the one-byte state persists. Callers pass the same static ops table and config on every call,
// and the display handle lives on the boot stage's stack between Open and Publish, so a product that
// embeds the session in a static controller grows its BSS by one byte.
class CompactDisplaySession {
public:
    using BuildFn = bool (*)(void* context, void* display);
    using RenderFn = void (*)(void* context);

    constexpr CompactDisplaySession() = default;
    CompactDisplaySession(const CompactDisplaySession&) = delete;
    CompactDisplaySession& operator=(const CompactDisplaySession&) = delete;

    // Returns the display handle for the following Publish, or nullptr after a terminal failure.
    void* Open(const CompactDisplayPortOps& ops, const CompactDisplayConfig& config) {
        if (!Claim(CompactDisplayState::kIdle, CompactDisplayState::kOpening)) {
            return nullptr;
        }
        void* display = IsUsable(ops) && IsUsable(config) ? ops.open(ops.context, config) : nullptr;
        state_.store(display != nullptr ? CompactDisplayState::kOpened
                                        : CompactDisplayState::kUnavailable,
                     std::memory_order_release);
        return display;
    }

    // Builds the product widgets under the bounded port lock and only then makes the session
    // refreshable, so no refresh can observe a half-built screen. The build callback must leave no
    // product nodes behind when it reports failure.
    CompactDisplayPublish Publish(const CompactDisplayPortOps& ops, const CompactDisplayConfig& config,
                                  void* display, BuildFn build, void* context) {
        if (display == nullptr || build == nullptr || !IsUsable(ops) || !IsUsable(config) ||
            !Claim(CompactDisplayState::kOpened, CompactDisplayState::kPublishing)) {
            return CompactDisplayPublish::kRejected;
        }
        if (!ops.lock(ops.context, config.publish_lock_timeout_ms)) {
            state_.store(CompactDisplayState::kUnpublished, std::memory_order_release);
            return CompactDisplayPublish::kLockTimeout;
        }
        const bool built = build(context, display);
        ops.unlock(ops.context);
        state_.store(built ? CompactDisplayState::kReady : CompactDisplayState::kUnpublished,
                     std::memory_order_release);
        return built ? CompactDisplayPublish::kReady : CompactDisplayPublish::kBuildFailed;
    }

    // Skips the frame when the LVGL task holds the lock past the bounded wait; callers keep their
    // snapshot pending and retry on the next tick.
    CompactDisplayRefresh Refresh(const CompactDisplayPortOps& ops, const CompactDisplayConfig& config,
                                  RenderFn render, void* context) const {
        if (render == nullptr || !ready() || !IsUsable(ops) || !IsUsable(config)) {
            return CompactDisplayRefresh::kNotReady;
        }
        if (!ops.lock(ops.context, config.refresh_lock_timeout_ms)) {
            return CompactDisplayRefresh::kBusy;
        }
        render(context);
        ops.unlock(ops.context);
        return CompactDisplayRefresh::kRendered;
    }

    bool ready() const {
        return state_.load(std::memory_order_acquire) == CompactDisplayState::kReady;
    }
    CompactDisplayState state() const { return state_.load(std::memory_order_acquire); }

private:
    bool Claim(CompactDisplayState from, CompactDisplayState to) {
        return state_.compare_exchange_strong(from, to, std::memory_order_acq_rel,
                                              std::memory_order_acquire);
    }
    static bool IsUsable(const CompactDisplayPortOps& ops) {
        return ops.open != nullptr && ops.lock != nullptr && ops.unlock != nullptr;
    }
    static bool IsUsable(const CompactDisplayConfig& config) {
        return config.draw_buffer_rows > 0 && config.task_stack > 0 &&
               config.publish_lock_timeout_ms > 0 && config.refresh_lock_timeout_ms > 0 &&
               config.refresh_lock_timeout_ms <= kCompactDisplayMaxRefreshLockMs;
    }

    std::atomic<CompactDisplayState> state_{CompactDisplayState::kIdle};
};

// Binds the Board Manager `display_lcd` device through esp_lvgl_port with internal DMA buffers. Only
// defined when RODAK_STANDARD_HAS_COMPACT_DISPLAY is set, so a headless product that calls it fails to
// link instead of silently pulling in LVGL; host tests supply their own fake definition.
const CompactDisplayPortOps& EspLvglCompactDisplayPortOps();

}  // namespace rodak

namespace rodakos {
using rodak::RunStandardProduct;
}  // namespace rodakos
