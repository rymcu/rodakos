#include <chrono>
#include <future>
#include <thread>

#include "host_runtime.h"
#include "test_framework.h"

namespace {
namespace host = worker_host;
struct Fixture {
    esp_cam_ctlr_handle_t controller = nullptr;
    Fixture() { host::Reset(); }
    ~Fixture() {
        host::ReleaseLog();
        host::ReleaseCallback();
        host::ReleaseFinalUnlock();
        host::ReleaseCaptureStart();
        host::ReleaseCaptureStop();
        host::ReleaseQueueReset();
        host::ReleaseGpioEnable();
        host::ReleaseWorkerGpioDisable();
        host::ReleaseOwnerGpioDisable();
        // Mark the controller stopped before unblocking xQueueReceive so an assertion-unwind
        // cannot wake dvp_task into processing stale events with unregistered callbacks.
        if (controller) {
            auto* ctlr = static_cast<dvp_cam_ctlr_t*>(controller);
            worker_lock(&ctlr->spinlock);
            ctlr->teardown_started = true;
            ctlr->stream_stop_requested = true;
            ctlr->dvp_fsm = DVP_CAM_FSM_INIT;
            worker_unlock(&ctlr->spinlock);
        }
        host::ReleaseReceive();
        host::ReleaseAfterReceive();
        if (controller) worker_delete(controller);
        host::Join();
        host::Reset();
    }
    void Create() { RODAK_CHECK_EQ(worker_create(&controller), ESP_OK); }
    int Delete() {
        auto* value = controller;
        controller = nullptr;
        return worker_delete(value);
    }
};
}  // namespace

RODAK_TEST("worker constructor uses PSRAM only with preferred stack priority queue and ring") {
    Fixture fixture;
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    RODAK_CHECK_EQ(host::CreatedStackCaps(), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    RODAK_CHECK_EQ(host::CreatedStackBytes(), 3072u);
    RODAK_CHECK_EQ(host::CreatedPriority(), 23u);
    RODAK_CHECK_EQ(ctlr->dma_buffer_hsize, 3072u);
    RODAK_CHECK_EQ(ctlr->dma_buffer_size, 6144u);
    RODAK_CHECK_EQ(ctlr->dma_desc_hcnt, 1u);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
    RODAK_CHECK_EQ(host::DeleteCalls(), 1u);
    RODAK_CHECK_EQ(host::WithCapsDeleteCalls(), 1u);
}

RODAK_TEST("worker constructor controller allocation failure owns no resources") {
    Fixture fixture;
    host::FailAllocation(1);
    RODAK_CHECK_EQ(worker_create(&fixture.controller), ESP_ERR_NO_MEM);
    RODAK_CHECK_EQ(fixture.controller, nullptr);
    RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
    RODAK_CHECK_EQ(host::LiveQueues(), 0u);
    RODAK_CHECK_EQ(host::DeleteCalls(), 0u);
}

RODAK_TEST("worker constructor falls back to 4096 after ring or descriptor allocation failure") {
    for (int index : {2, 3}) {
        Fixture fixture;
        host::FailAllocation(index);
        RODAK_CHECK_EQ(worker_create(&fixture.controller), ESP_OK);
        auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
        RODAK_CHECK_EQ(ctlr->dma_buffer_hsize, 2048u);
        RODAK_CHECK_EQ(ctlr->dma_buffer_size, 4096u);
        RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
        host::Join();
        RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
        RODAK_CHECK_EQ(host::LiveQueues(), 0u);
    }
}

RODAK_TEST("worker constructor queue and WithCaps failures do not start cleanup tasks") {
    for (int failure = 0; failure < 3; ++failure) {
        Fixture fixture;
        if (failure == 0) host::FailQueueCreation(true);
        if (failure == 1) host::FailTaskStack(true);
        if (failure == 2) host::FailTaskTcb(true);
        RODAK_CHECK_EQ(worker_create(&fixture.controller), ESP_ERR_NO_MEM);
        RODAK_CHECK_EQ(fixture.controller, nullptr);
        RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
        RODAK_CHECK_EQ(host::LiveQueues(), 0u);
        RODAK_CHECK_EQ(host::DeleteCalls(), 0u);
    }
}

RODAK_TEST("worker shutdown wakes an empty queue before receive") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    const bool owner_progressed = host::WaitOwnerProgress();
    const bool resources_retained = host::DeleteCalls() == 0 && host::LiveAllocations() == 3;
    host::ReleaseReceive();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(owner_progressed);
    RODAK_CHECK(resources_retained);
    RODAK_CHECK_EQ(host::CallbackCalls(), 0u);
    RODAK_CHECK_EQ(host::UnknownEventLogs(), 0u);
}

RODAK_TEST("worker shutdown handles a full existing event queue without blocking send") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    for (int i = 0; i < 3; ++i) host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    const bool owner_progressed = host::WaitOwnerProgress();
    host::ReleaseReceive();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(owner_progressed);
    RODAK_CHECK_EQ(host::QueueFullWakeups(), 1u);
    RODAK_CHECK_EQ(host::CallbackCalls(), 0u);
}

RODAK_TEST("worker shutdown rechecks after a queued event has already been received") {
    Fixture fixture;
    host::BlockAfterReceive();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_STARTED;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitAfterReceive());
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    const bool owner_progressed = host::WaitOwnerProgress();
    host::ReleaseAfterReceive();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(owner_progressed);
    RODAK_CHECK_EQ(host::CallbackCalls(), 0u);
}

RODAK_TEST("stream stop drops an admitted partial frame without restart or error") {
    static uint8_t frame[153600]{};
    Fixture fixture;
    host::BlockAfterReceive();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->cbs.on_trans_finished = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_RXING;
    ctlr->trans.buffer = frame;
    ctlr->trans.buflen = 153600;
    ctlr->trans.received_size = 30720;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitAfterReceive());
    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    host::ReleaseAfterReceive();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    RODAK_CHECK_EQ(host::CallbackCalls(), 0u);
    RODAK_CHECK_EQ(host::PartialFrameLogs(), 0u);
    RODAK_CHECK_EQ(host::InvalidStateLogs(), 0u);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("non stop partial frame retains the production data error") {
    static uint8_t frame[153600]{};
    Fixture fixture;
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->cbs.on_trans_finished = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_RXING;
    ctlr->trans.buffer = frame;
    ctlr->trans.buflen = 153600;
    ctlr->trans.received_size = 30720;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    for (int i = 0; i < 2000 && host::PartialFrameLogs() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    RODAK_CHECK_EQ(host::PartialFrameLogs(), 1u);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("stream stop suppresses a partial frame already inside capture shutdown") {
    static uint8_t frame[153600]{};
    Fixture fixture;
    host::BlockCaptureStop();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->cbs.on_trans_finished = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_RXING;
    ctlr->trans.buffer = frame;
    ctlr->trans.buflen = 153600;
    ctlr->trans.received_size = 30720;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitCaptureStop());
    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    host::ReleaseCaptureStop();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    RODAK_CHECK_EQ(host::CallbackCalls(), 0u);
    RODAK_CHECK_EQ(host::PartialFrameLogs(), 0u);
    RODAK_CHECK_EQ(host::InvalidStateLogs(), 0u);
    RODAK_CHECK_EQ(host::CaptureStartCalls(), 0u);
    RODAK_CHECK_EQ(host::GpioEnableCalls(), 0u);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("worker shutdown permits an admitted callback to finish before deletion") {
    Fixture fixture;
    host::BlockCallback();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_STARTED;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitCallback());
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    // The real callback holds the controller lock, so the owner cannot even
    // publish shutdown until it returns. Release explicitly, never by timeout.
    const bool resources_retained = host::DeleteCalls() == 0 && host::LiveAllocations() == 3;
    host::ReleaseCallback();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(resources_retained);
    RODAK_CHECK_FALSE(host::DeletedDuringCallback());
    RODAK_CHECK_EQ(host::CallbackCalls(), 1u);
}

RODAK_TEST("worker final access confirmation includes releasing its controller lock") {
    Fixture fixture;
    host::BlockFinalUnlock();
    fixture.Create();
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    const bool reached = host::WaitFinalUnlock();
    const bool owner_observed = host::WaitOwnerAtFinalUnlock();
    const bool retained = host::DeleteCalls() == 0 && host::LiveAllocations() == 3;
    host::ReleaseFinalUnlock();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(reached);
    RODAK_CHECK(owner_observed);
    RODAK_CHECK(retained);
    RODAK_CHECK_FALSE(host::DeletedBeforeFinalUnlock());
}

RODAK_TEST("worker callback self deletion is rejected before taking its held lock") {
    Fixture fixture;
    host::DeleteFromCallback(true);
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_STARTED;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitCallback());
    for (int i = 0; i < 2000 && host::CallbackDeleteResult() == -999; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    RODAK_CHECK_EQ(host::CallbackDeleteResult(), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_EQ(host::DeleteCalls(), 0u);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
    RODAK_CHECK_EQ(host::WithCapsDeleteCalls(), 1u);
}

RODAK_TEST("worker rejects absent owner handle and supports distinct repeated lifecycles") {
    RODAK_CHECK_EQ(worker_delete(nullptr), ESP_ERR_INVALID_ARG);
    for (int i = 0; i < 3; ++i) {
        Fixture fixture;
        fixture.Create();
        RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
        host::Join();
        RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
        RODAK_CHECK_EQ(host::LiveQueues(), 0u);
    }
}

RODAK_TEST("worker may run before the creator publishes its handle") {
    Fixture fixture;
    host::RunBeforeHandlePublished(true);
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
    RODAK_CHECK_EQ(host::WithCapsDeleteCalls(), 1u);
    RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
}

RODAK_TEST("worker shutdown lets an admitted capture start return before deletion") {
    Fixture fixture;
    host::ProvideFrame(true);
    host::BlockCaptureStart();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    ctlr->dvp_fsm = DVP_CAM_FSM_STARTED;
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitCaptureStart());
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    const bool owner_progressed = host::WaitOwnerProgress();
    const bool retained = host::DeleteCalls() == 0 && host::LiveAllocations() == 3;
    host::ReleaseCaptureStart();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(owner_progressed);
    RODAK_CHECK(retained);
    RODAK_CHECK_FALSE(host::DeletedDuringCaptureStart());
}

RODAK_TEST("worker deletion waits for active log and releases resources after quiescence") {
    Fixture fixture;
    host::BlockLog();
    fixture.Create();
    host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK(host::WaitLog());
    auto deletion = std::async(std::launch::async, [&] { return fixture.Delete(); });
    const bool owner_progressed = host::WaitOwnerProgress();
    host::ReleaseLog();
    RODAK_CHECK_EQ(deletion.get(), ESP_OK);
    host::Join();
    RODAK_CHECK(owner_progressed);
    RODAK_CHECK_FALSE(host::DeletedWhileLogHeld());
    RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
    RODAK_CHECK_EQ(host::LiveQueues(), 0u);
}

RODAK_TEST("worker constructor disables VSYNC interrupt type before registering ISR") {
    Fixture fixture;
    host::FireVsyncOnIsrAdd(true);
    fixture.Create();
    const std::vector<std::string> expected_gpio_calls{
        "intr-disable", "isr-add", "gpio-disable", "intr-negedge"};
    RODAK_CHECK(host::GpioCalls() == expected_gpio_calls);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 0u);
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 0u);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("dvp ISRs ignore spurious interrupts while controller is inactive or stopping") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);

    for (int i = 0; i < 6; ++i) {
        worker_trigger_vsync_isr(fixture.controller);
        RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    }
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 0u);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 0u);
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 0u);

    worker_lock(&ctlr->spinlock);
    QueueHandle_t saved_queue = ctlr->event_queue;
    ctlr->event_queue = nullptr;
    ctlr->dvp_fsm = DVP_CAM_FSM_STARTED;
    worker_unlock(&ctlr->spinlock);
    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    worker_lock(&ctlr->spinlock);
    ctlr->event_queue = saved_queue;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 0u);
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 0u);

    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    worker_lock(&ctlr->spinlock);
    ctlr->dvp_fsm = DVP_CAM_FSM_RXING;
    worker_unlock(&ctlr->spinlock);
    for (int i = 0; i < 6; ++i) {
        worker_trigger_vsync_isr(fixture.controller);
        RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    }
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 0u);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 0u);
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 0u);

    worker_lock(&ctlr->spinlock);
    ctlr->stream_stop_requested = false;
    ctlr->shutdown_requested = true;
    ctlr->dvp_fsm = DVP_CAM_FSM_STARTED;
    worker_unlock(&ctlr->spinlock);
    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 0u);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 0u);
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 0u);

    worker_lock(&ctlr->spinlock);
    ctlr->shutdown_requested = false;
    ctlr->dvp_fsm = DVP_CAM_FSM_INIT;
    worker_unlock(&ctlr->spinlock);
    host::ReleaseReceive();
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("controller start resets stale events and active ISRs report genuine overflow") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    for (int i = 0; i < 3; ++i) host::QueueEvent(fixture.controller, DVP_CAM_EVENT_SYNC_END);
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 3u);

    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    RODAK_CHECK_EQ(host::QueueResetCalls(), 1u);
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 0u);

    for (int i = 0; i < 3; ++i) worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 3u);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 0u);

    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK_EQ(host::VsyncOvfLogs(), 1u);
    RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 0u);

    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    worker_lock(&ctlr->spinlock);
    ctlr->dvp_fsm = DVP_CAM_FSM_RXING;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 1u);

    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    host::ReleaseReceive();
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("controller start rejects teardown and rolls back on gpio enable failure") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);

    host::FailGpioEnable(true);
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_ERR_INVALID_STATE);
    worker_lock(&ctlr->spinlock);
    const auto fsm_after_fail = ctlr->dvp_fsm;
    const bool stopped_after_fail = ctlr->stream_stop_requested;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(fsm_after_fail, DVP_CAM_FSM_INIT);
    RODAK_CHECK(stopped_after_fail);
    RODAK_CHECK_EQ(host::QueueResetCalls(), 1u);
    host::FailGpioEnable(false);

    worker_lock(&ctlr->spinlock);
    ctlr->teardown_started = true;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_EQ(host::QueueResetCalls(), 1u);
    worker_lock(&ctlr->spinlock);
    ctlr->teardown_started = false;
    worker_unlock(&ctlr->spinlock);

    worker_lock(&ctlr->spinlock);
    ctlr->shutdown_requested = true;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_EQ(host::QueueResetCalls(), 1u);
    worker_lock(&ctlr->spinlock);
    ctlr->shutdown_requested = false;
    worker_unlock(&ctlr->spinlock);

    host::ReleaseReceive();
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("dvp receive ISR ignores interrupts in DVP_CAM_FSM_STARTED") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    for (int i = 0; i < 6; ++i) {
        RODAK_CHECK_FALSE(worker_trigger_receive_isr(fixture.controller));
    }
    RODAK_CHECK_EQ(host::QueuedEvents(fixture.controller), 0u);
    RODAK_CHECK_EQ(host::DmaOvfLogs(), 0u);
    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    host::ReleaseReceive();
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("stream stop racing capture start stops capture and keeps FSM INIT") {
    Fixture fixture;
    host::ProvideFrame(true);
    host::BlockCaptureStart();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK(host::WaitCaptureStart());
    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    host::ReleaseCaptureStart();
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
    RODAK_CHECK_FALSE(host::CaptureActive());
    RODAK_CHECK_EQ(host::GpioEnableCalls(), 1u);
}

RODAK_TEST("controller start racing concurrent worker shutdown preserves shutdown wakeup") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    auto* handle = fixture.controller;
    host::QueueEvent(handle, DVP_CAM_EVENT_SYNC_END);
    host::BlockQueueReset();
    auto start_future = std::async(std::launch::async, [handle] { return worker_start(handle); });
    RODAK_CHECK(host::WaitQueueReset());
    auto delete_future = std::async(std::launch::async, [&] { return fixture.Delete(); });
    RODAK_CHECK(host::WaitOwnerProgress());
    host::ReleaseQueueReset();
    RODAK_CHECK_EQ(start_future.get(), ESP_ERR_INVALID_STATE);
    const size_t queued_after_start = host::QueuedEvents(handle);
    if (queued_after_start == 0u) {
        // Avoid hanging the test harness when verifying a regressed implementation.
        host::QueueEvent(handle, DVP_CAM_EVENT_SHUTDOWN);
    }
    host::ReleaseReceive();
    RODAK_CHECK_EQ(delete_future.get(), ESP_OK);
    host::Join();
    RODAK_CHECK_EQ(queued_after_start, 1u);
}

RODAK_TEST("worker constructor removes VSYNC ISR handler if setting NEGEDGE fails") {
    Fixture fixture;
    host::FailGpioNegedge(true);
    RODAK_CHECK_EQ(worker_create(&fixture.controller), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_EQ(fixture.controller, nullptr);
    RODAK_CHECK_EQ(host::GpioRemoveCalls(), 1u);
    RODAK_CHECK_EQ(host::LiveAllocations(), 0u);
    RODAK_CHECK_EQ(host::LiveQueues(), 0u);
}

RODAK_TEST("controller start racing concurrent stream stop re-disables VSYNC IRQ") {
    Fixture fixture;
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    auto* handle = fixture.controller;

    host::BlockGpioEnable();
    auto start_future = std::async(std::launch::async, [handle] { return worker_start(handle); });
    RODAK_CHECK(host::WaitGpioEnable());
    RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
    host::ReleaseGpioEnable();

    RODAK_CHECK_EQ(start_future.get(), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_FALSE(host::GpioIntrEnabled());
    worker_lock(&ctlr->spinlock);
    const auto fsm = ctlr->dvp_fsm;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(fsm, DVP_CAM_FSM_INIT);

    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("controller start racing concurrent teardown re-disables VSYNC IRQ") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    auto* handle = fixture.controller;

    host::BlockGpioEnable();
    auto start_future = std::async(std::launch::async, [handle] { return worker_start(handle); });
    RODAK_CHECK(host::WaitGpioEnable());
    auto delete_future = std::async(std::launch::async, [&] { return fixture.Delete(); });
    RODAK_CHECK(host::WaitOwnerProgress());
    host::ReleaseGpioEnable();

    RODAK_CHECK_EQ(start_future.get(), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_FALSE(host::GpioIntrEnabled());
    host::ReleaseReceive();
    RODAK_CHECK_EQ(delete_future.get(), ESP_OK);
    host::Join();
}

RODAK_TEST("teardown_started racing capture start stops capture and keeps FSM INIT") {
    Fixture fixture;
    host::ProvideFrame(true);
    host::BlockCaptureStart();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    ctlr->cbs.on_get_new_trans = host::Callback;
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK(host::WaitCaptureStart());

    worker_lock(&ctlr->spinlock);
    ctlr->teardown_started = true;
    worker_unlock(&ctlr->spinlock);

    host::ReleaseCaptureStart();
    for (int i = 0; i < 2000; ++i) {
        worker_lock(&ctlr->spinlock);
        const auto fsm = ctlr->dvp_fsm;
        worker_unlock(&ctlr->spinlock);
        if ((!host::CaptureActive() && fsm == DVP_CAM_FSM_INIT) || host::GpioEnableCalls() > 1u) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    RODAK_CHECK_FALSE(host::CaptureActive());
    RODAK_CHECK_EQ(host::GpioEnableCalls(), 1u);
    worker_lock(&ctlr->spinlock);
    const auto fsm = ctlr->dvp_fsm;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(fsm, DVP_CAM_FSM_INIT);

    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("stream stop between worker snapshot and sync-end callback skips on_get_new_trans") {
    Fixture fixture;
    host::ProvideFrame(true);
    host::BlockWorkerGpioDisable();
    fixture.Create();
    esp_cam_ctlr_evt_cbs_t cbs = {host::Callback, host::Callback};
    RODAK_CHECK_EQ(worker_register_callbacks(fixture.controller, &cbs, nullptr), ESP_OK);
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK(host::WaitWorkerGpioDisable());

    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    host::ReleaseWorkerGpioDisable();
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();

    RODAK_CHECK_EQ(host::CallbackCalls(), 0u);
    RODAK_CHECK_EQ(host::CaptureStartCalls(), 0u);
    RODAK_CHECK_FALSE(host::GpioIntrEnabled());
}

RODAK_TEST("stop then restart racing stale capture start stops stale capture and preserves new stream") {
    Fixture fixture;
    host::ProvideFrame(true);
    host::BlockCaptureStart();
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    esp_cam_ctlr_evt_cbs_t cbs = {host::Callback, host::Callback};
    RODAK_CHECK_EQ(worker_register_callbacks(fixture.controller, &cbs, nullptr), ESP_OK);
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    worker_trigger_vsync_isr(fixture.controller);
    RODAK_CHECK(host::WaitCaptureStart());

    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    RODAK_CHECK_EQ(worker_start(fixture.controller), ESP_OK);
    host::ReleaseCaptureStart();

    for (int i = 0; i < 2000 && host::GpioEnableCalls() < 3u; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    worker_lock(&ctlr->spinlock);
    const auto fsm = ctlr->dvp_fsm;
    const bool stop_flag = ctlr->stream_stop_requested;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_FALSE(host::CaptureActive());
    RODAK_CHECK_EQ(fsm, DVP_CAM_FSM_STARTED);
    RODAK_CHECK_FALSE(stop_flag);
    RODAK_CHECK(host::GpioIntrEnabled());

    RODAK_CHECK_EQ(worker_stop(fixture.controller), ESP_OK);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("controller start racing back-to-back stop then restart preserves new VSYNC IRQ") {
    // Subcase A: start #1 finishes gpio_intr_enable after stop->start #2 already reactivated.
    {
        Fixture fixture;
        fixture.Create();
        auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
        auto* handle = fixture.controller;

        host::BlockGpioEnableOnce();
        auto start1 = std::async(std::launch::async, [handle] { return worker_start(handle); });
        RODAK_CHECK(host::WaitGpioEnable());
        RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
        RODAK_CHECK_EQ(worker_start(handle), ESP_OK);
        host::ReleaseGpioEnable();

        RODAK_CHECK_EQ(start1.get(), ESP_ERR_INVALID_STATE);
        RODAK_CHECK(host::GpioIntrEnabled());
        worker_lock(&ctlr->spinlock);
        const auto fsm = ctlr->dvp_fsm;
        worker_unlock(&ctlr->spinlock);
        RODAK_CHECK_EQ(fsm, DVP_CAM_FSM_STARTED);
        RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
        RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
        host::Join();
    }

    // Subcase B: start #1 enters post-enable rollback gpio_intr_disable, then start #2 activates.
    {
        Fixture fixture;
        fixture.Create();
        auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
        auto* handle = fixture.controller;

        host::BlockGpioEnableOnce();
        auto start1 = std::async(std::launch::async, [handle] { return worker_start(handle); });
        RODAK_CHECK(host::WaitGpioEnable());
        RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
        host::BlockOwnerGpioDisableOnce();
        host::ReleaseGpioEnable();
        RODAK_CHECK(host::WaitOwnerGpioDisable());

        RODAK_CHECK_EQ(worker_start(handle), ESP_OK);
        host::ReleaseOwnerGpioDisable();

        RODAK_CHECK_EQ(start1.get(), ESP_ERR_INVALID_STATE);
        RODAK_CHECK(host::GpioIntrEnabled());
        worker_lock(&ctlr->spinlock);
        const auto fsm = ctlr->dvp_fsm;
        worker_unlock(&ctlr->spinlock);
        RODAK_CHECK_EQ(fsm, DVP_CAM_FSM_STARTED);
        RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
        RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
        host::Join();
    }
}

RODAK_TEST("controller start enable failure racing stop then restart does not clobber new stream") {
    Fixture fixture;
    fixture.Create();
    auto* ctlr = static_cast<dvp_cam_ctlr_t*>(fixture.controller);
    auto* handle = fixture.controller;

    host::BlockGpioEnableOnce();
    auto start1 = std::async(std::launch::async, [handle] { return worker_start(handle); });
    RODAK_CHECK(host::WaitGpioEnable());
    RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
    RODAK_CHECK_EQ(worker_start(handle), ESP_OK);
    host::FailGpioEnableOnce();
    host::ReleaseGpioEnable();

    RODAK_CHECK_EQ(start1.get(), ESP_ERR_INVALID_STATE);
    RODAK_CHECK(host::GpioIntrEnabled());
    worker_lock(&ctlr->spinlock);
    const auto fsm = ctlr->dvp_fsm;
    const bool stop_flag = ctlr->stream_stop_requested;
    worker_unlock(&ctlr->spinlock);
    RODAK_CHECK_EQ(fsm, DVP_CAM_FSM_STARTED);
    RODAK_CHECK_FALSE(stop_flag);
    RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);
    RODAK_CHECK_EQ(fixture.Delete(), ESP_OK);
    host::Join();
}

RODAK_TEST("register_event_callbacks synchronizes with teardown and FSM state under spinlock") {
    Fixture fixture;
    host::BlockReceive();
    fixture.Create();
    RODAK_CHECK(host::WaitReceive());
    auto* handle = fixture.controller;
    esp_cam_ctlr_evt_cbs_t cbs = {host::Callback, host::Callback};

    RODAK_CHECK_EQ(worker_register_callbacks(handle, &cbs, nullptr), ESP_OK);
    RODAK_CHECK_EQ(worker_start(handle), ESP_OK);
    RODAK_CHECK_EQ(worker_register_callbacks(handle, &cbs, nullptr), ESP_ERR_INVALID_STATE);
    RODAK_CHECK_EQ(worker_stop(handle), ESP_OK);

    auto delete_future = std::async(std::launch::async, [&] { return fixture.Delete(); });
    RODAK_CHECK(host::WaitOwnerProgress());
    RODAK_CHECK_EQ(worker_register_callbacks(handle, &cbs, nullptr), ESP_ERR_INVALID_STATE);
    host::ReleaseReceive();
    RODAK_CHECK_EQ(delete_future.get(), ESP_OK);
    host::Join();
}
