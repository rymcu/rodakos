#pragma once

#include "rodakos_adapters/file_service.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

#include <cstdint>
#include <type_traits>

// Host builds have no linker sections, so a slot there is an ordinary constant-initialized global.
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define RODAKOS_SD_PROBE_SLOT_ATTR EXT_RAM_BSS_ATTR
#else
#define RODAKOS_SD_PROBE_SLOT_ATTR
#endif

namespace rodakos_apps {

// An app reads the card (mount, f_getfree) on a worker because a slow card can block for seconds.
// The worker outlives any one app instance: leaving and reopening the page must not start a second
// 4 KiB internal-stack worker, and a late sample may only reach the request that still waits for
// it. Generations are global to the slot, so a new instance at a reused address never matches an
// old request.
//
// A task that deletes itself keeps its stack until Idle frees it later (IDF 6.0.2 tasks.c
// 1404-1417, 4566-4609), so a worker started after that could be a second 4 KiB stack. The worker
// parks itself instead. The slot's LVGL reaper deletes it only once it is current on no core, which
// takes vTaskDelete's immediate path (tasks.c:1384-1398, 1459-1462): the stack is free when the
// call returns. Only then may the next worker start, and the reaper never waits for it.
//
// eSuspended alone is not proof that the worker's stack is out of use: _frxt_dispatch runs
// vTaskSwitchContext on the old SP, so pxCurrentTCBs is updated and the kernel lock released
// before the hardware SP moves (portasm.S:443-458). Another core can see eSuspended in that window.
// The worker is pinned to the LVGL core, so the reaper running there means that core's switch away
// from the worker has finished.
//
// The same reaper hands each sample to the page on the LVGL thread. The worker never takes the UI
// lock or queues LVGL work, so a page that has left is revoked at once and a slow card never holds
// LVGL. The FileService, like every system service, lives for the whole boot and outlives the
// worker. The slot is constant-initialized, trivially destructible and lives in PSRAM: no startup
// constructor, no exit registration and no internal RAM until the first probe.
#if CONFIG_SOC_CPU_CORES_NUM > 1
inline constexpr BaseType_t kSdProbeCoreId = 1;
#else
inline constexpr BaseType_t kSdProbeCoreId = 0;
#endif
inline constexpr uint32_t kSdProbeStackBytes = 4096;
inline constexpr uint32_t kSdProbePriority = 2;
inline constexpr uint32_t kSdProbeReapMs = 20;

// State shared by every probe kind. FileService serialises all card I/O on one lock, so while any
// probe worker runs, a page's own card call on the LVGL thread could wait seconds behind it. A page
// checks SdCardBusy() first. Workers start only from the LVGL thread, so none can start between a
// page finding the card free and that page's card call returning.
//
// Every slot field is guarded by |lock|, a critical section rather than a semaphore: nothing is
// allocated, and the holder only copies a few words, so no caller waits longer than that. The
// critical section's CAS on a PSRAM address takes esp_cpu_compare_and_set's external-RAM path. An
// unlocked spinlock is not all zeros while .ext_ram.bss starts zeroed, so the first request
// initialises it on the LVGL thread, before any worker can exist.
struct SdProbeGate {
    portMUX_TYPE lock;
    bool lock_ready;
    // Workers started and not yet parked, across every probe kind.
    uint8_t running;
};
static_assert(std::is_trivially_destructible_v<SdProbeGate>);
inline constinit RODAKOS_SD_PROBE_SLOT_ATTR SdProbeGate g_sd_probe_gate{};

class SdProbeCritical {
public:
    SdProbeCritical() { portENTER_CRITICAL(&g_sd_probe_gate.lock); }
    ~SdProbeCritical() { portEXIT_CRITICAL(&g_sd_probe_gate.lock); }
    SdProbeCritical(const SdProbeCritical&) = delete;
    SdProbeCritical& operator=(const SdProbeCritical&) = delete;
};

// LVGL thread. True while a probe worker may still use the card.
inline bool SdCardBusy() {
    if (!g_sd_probe_gate.lock_ready) return false;
    SdProbeCritical critical;
    return g_sd_probe_gate.running != 0;
}

// Traits supplies:
//   Request, Sample: trivially copyable values passed to and from the worker.
//   Observer: the app type that receives samples.
//   static constexpr const char* kTaskName;
//   static Sample Probe(rodakos::FileService&, const Request&);   card I/O, on the worker
//   static void Deliver(Observer&, uint32_t generation, const Sample&);   LVGL thread
template <typename Traits>
class SdProbeSlot {
public:
    using Request = typename Traits::Request;
    using Sample = typename Traits::Sample;
    using Observer = typename Traits::Observer;
    static_assert(std::is_trivially_copyable_v<Request> && std::is_trivially_destructible_v<Request>);
    static_assert(std::is_trivially_copyable_v<Sample> && std::is_trivially_destructible_v<Sample>);

    constexpr SdProbeSlot() = default;
    SdProbeSlot(const SdProbeSlot&) = delete;
    SdProbeSlot& operator=(const SdProbeSlot&) = delete;

    // Holding the LVGL lock, as the reaper does while it runs. Replaces any request still waiting
    // and returns this request's generation, or 0 when no probe can run for it.
    uint32_t Begin(Observer& observer, rodakos::FileService& files, const Request& request) {
        if (!g_sd_probe_gate.lock_ready) {
            portMUX_INITIALIZE(&g_sd_probe_gate.lock);
            g_sd_probe_gate.lock_ready = true;
        }
        if (!EnsureReaper()) return 0;
        uint32_t generation = 0;
        bool spawn = false;
        {
            SdProbeCritical critical;
            generation = last_generation_ + 1;
            if (generation == 0) generation = 1;
            last_generation_ = generation;
            wanted_ = generation;
            request_ = request;
            files_ = &files;
            observer_ = &observer;
            observer_generation_ = generation;
            // A parked worker still holds its stack; the reaper starts the next one after freeing it.
            spawn = worker_ == Worker::kIdle;
            if (spawn) SetWorkerLocked(Worker::kRunning);
        }
        if (!spawn || StartWorker()) return generation;
        {
            SdProbeCritical critical;
            SetWorkerLocked(Worker::kIdle);
            RevokeLocked(generation);
        }
        StopIdleReaper();
        return 0;
    }

    // Holding the LVGL lock. Leaving the page revokes its request at once; a sample still on the way
    // is dropped, and the reaper cannot be inside Deliver for it meanwhile.
    void Cancel(uint32_t generation) {
        if (!g_sd_probe_gate.lock_ready || generation == 0) return;
        SdProbeCritical critical;
        RevokeLocked(generation);
    }

    // True while |generation| still waits for its sample. A request whose worker could not be
    // restarted stops waiting without a delivery, so the page may ask again.
    bool Waiting(uint32_t generation) {
        if (!g_sd_probe_gate.lock_ready || generation == 0) return false;
        SdProbeCritical critical;
        return observer_generation_ == generation;
    }

private:
    enum class Worker : uint8_t { kIdle, kRunning, kParked };

    struct Delivery {
        Observer* observer = nullptr;
        uint32_t generation = 0;
        Sample sample{};
    };

    void SetWorkerLocked(Worker next) {
        if (worker_ == Worker::kRunning && next != Worker::kRunning) --g_sd_probe_gate.running;
        if (worker_ != Worker::kRunning && next == Worker::kRunning) ++g_sd_probe_gate.running;
        worker_ = next;
    }

    void RevokeLocked(uint32_t generation) {
        if (wanted_ == generation) wanted_ = 0;
        if (ready_generation_ == generation) ready_generation_ = 0;
        if (observer_generation_ == generation) {
            observer_ = nullptr;
            observer_generation_ = 0;
        }
    }

    // Every probe has returned by now, so the card is free once the worker reads as parked.
    bool TakeRequest(uint32_t& generation, Request& request, rodakos::FileService*& files) {
        SdProbeCritical critical;
        if (wanted_ == 0) {
            SetWorkerLocked(Worker::kParked);
            return false;
        }
        generation = wanted_;
        request = request_;
        files = files_;
        return true;
    }

    // A sample whose request was cancelled or replaced meanwhile is dropped.
    void Publish(uint32_t generation, const Sample& sample) {
        SdProbeCritical critical;
        if (wanted_ != generation) return;
        wanted_ = 0;
        ready_generation_ = generation;
        ready_sample_ = sample;
    }

    // Returns normally, so every local of the probe is destroyed before the worker parks.
    void RunProbes() {
        uint32_t generation = 0;
        Request request{};
        rodakos::FileService* files = nullptr;
        while (TakeRequest(generation, request, files)) {
            Publish(generation, Traits::Probe(*files, request));
        }
    }

    static void ProbeTask(void* arg) {
        static_cast<SdProbeSlot*>(arg)->RunProbes();
        // Nothing resumes this task; the reaper deletes it.
        for (;;) vTaskSuspend(nullptr);
    }

    // The worker may run, and even park, before the create call returns. The reaper acts only on the
    // handle stored here, and it runs under the LVGL lock that every caller of this holds.
    bool StartWorker() {
        TaskHandle_t handle = nullptr;
        if (xTaskCreatePinnedToCore(ProbeTask, Traits::kTaskName, kSdProbeStackBytes, this,
                                    kSdProbePriority, &handle, kSdProbeCoreId) != pdPASS) {
            return false;
        }
        SdProbeCritical critical;
        handle_ = handle;
        return true;
    }

    bool EnsureReaper() {
        if (reaper_ == nullptr) reaper_ = lv_timer_create(Reap, kSdProbeReapMs, this);
        return reaper_ != nullptr;
    }

    // Every transition out of kIdle happens under the LVGL lock, so an idle worker stays idle here.
    void StopIdleReaper() {
        if (reaper_ == nullptr) return;
        {
            SdProbeCritical critical;
            if (worker_ != Worker::kIdle || wanted_ != 0 || ready_generation_ != 0) return;
        }
        lv_timer_delete(reaper_);
        reaper_ = nullptr;
    }

    Delivery TakeDelivery() {
        Delivery delivery;
        SdProbeCritical critical;
        if (ready_generation_ != 0 && observer_generation_ == ready_generation_) {
            delivery = {observer_, ready_generation_, ready_sample_};
            observer_ = nullptr;
            observer_generation_ = 0;
        }
        ready_generation_ = 0;
        return delivery;
    }

    static void Reap(lv_timer_t* timer) {
        static_cast<SdProbeSlot*>(lv_timer_get_user_data(timer))->ReapOnce();
    }

    void ReapOnce() {
        const Delivery delivery = TakeDelivery();
        if (delivery.observer != nullptr) {
            Traits::Deliver(*delivery.observer, delivery.generation, delivery.sample);
        }
        TaskHandle_t parked = nullptr;
        {
            SdProbeCritical critical;
            if (worker_ == Worker::kParked) parked = handle_;
        }
        if (parked != nullptr) {
            // After kParked the worker blocks nowhere but its own suspension, and a task current on
            // either core reports eRunning (tasks.c:1636-1639). Off the worker's core the old SP may
            // still be live (see above). Otherwise poll again next period.
            if (xPortGetCoreID() != kSdProbeCoreId || eTaskGetState(parked) != eSuspended) return;
            vTaskDelete(parked);
        }
        uint32_t next = 0;
        {
            SdProbeCritical critical;
            if (parked != nullptr) {
                handle_ = nullptr;
                SetWorkerLocked(Worker::kIdle);
            }
            if (worker_ == Worker::kIdle && wanted_ != 0) {
                SetWorkerLocked(Worker::kRunning);
                next = wanted_;
            }
        }
        // The newest request made while the old stack was still held continues here.
        if (next != 0 && !StartWorker()) {
            ESP_LOGW("SdProbe", "Cannot start %s worker", Traits::kTaskName);
            SdProbeCritical critical;
            SetWorkerLocked(Worker::kIdle);
            RevokeLocked(next);
        }
        StopIdleReaper();
    }

    TaskHandle_t handle_ = nullptr;
    // LVGL thread only. Present whenever a worker runs or is parked, or a sample waits.
    lv_timer_t* reaper_ = nullptr;
    rodakos::FileService* files_ = nullptr;
    // Only a sample for |observer_generation_| may reach |observer_|.
    Observer* observer_ = nullptr;
    uint32_t observer_generation_ = 0;
    uint32_t last_generation_ = 0;
    // The request the worker should sample next; 0 when none waits.
    uint32_t wanted_ = 0;
    // A published sample the reaper has not handed over yet; 0 when none.
    uint32_t ready_generation_ = 0;
    Request request_{};
    Sample ready_sample_{};
    Worker worker_ = Worker::kIdle;
};

}  // namespace rodakos_apps
