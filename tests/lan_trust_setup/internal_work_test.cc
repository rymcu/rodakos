// LAN onboarding and setup-QR internal work hand-over on the host.
//
// Compiles the production LanOnboardingService, SetupQrScanService, InternalWorkSlot and
// SingleSubmitterWorkSlot, ApplySetupQrProvisioning and task-retirement units. Workers are real WithCaps tasks created
// through the pinned ESP-IDF 6.0.2 chain; a task created with MALLOC_CAP_SPIRAM counts as a
// PSRAM stack. "app_main" is an ordinary task that pumps the OTA, LAN and QR slots in the same
// fixed order as main.cc. Each scenario runs in its own process and aborts with a marker.

#include "internal_work_host.h"
#include "phone_os/camera_service.h"
#include "phone_os/internal_work_slot.h"
#include "phone_os/lan_onboarding_service.h"
#include "phone_os/setup_qr_scan_service.h"
#include "task_retirement_host.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using rodakos::DeviceCloudConfigService;
using rodakos::DiscoveredRodakServer;
using rodakos::InternalWorkSlot;
using rodakos::LanOnboardingPhase;
using rodakos::LanOnboardingService;
using rodakos::SetupQrScanPhase;
using rodakos::SetupQrScanService;
using retirement_host::Gate;
using Clock = std::chrono::steady_clock;

constexpr char kUnavailable[] = "设备内部任务未就绪，请稍后重试";
constexpr char kRodakQr[] = "RODAK:V:1;S:HomeNet;T:WPA;P:s3cret-pass;U:https://ic.example.com;;";
constexpr char kWifiQr[] = "WIFI:T:WPA;S:HomeNet;P:s3cret-pass;;";
constexpr char kRodakBootstrap[] = "https://ic.example.com/api/v1/aiot/devices/bootstrap";

[[noreturn]] void Fail(const char* marker) {
    std::fprintf(stderr, "LAN_QR_WORK_ASSERT: %s\n", marker);
    std::fflush(stderr);
    std::abort();
}
void Check(bool value, const char* marker) {
    if (!value) Fail(marker);
}
template <class Predicate>
void Await(Predicate predicate, const char* marker, int seconds = 5) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    while (!predicate()) {
        if (Clock::now() >= deadline) Fail(marker);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

DiscoveredRodakServer Server() { return {{}, "Rodak", "192.168.1.20", 8443}; }

bool AllInternalOn(TaskHandle_t task) {
    const auto calls = work_host::StorageCalls();
    if (calls.empty()) return false;
    for (const auto& call : calls) {
        if (call.task != task || !call.internal_stack) return false;
    }
    return true;
}

// The permanent internal-stack task. Round() is main.cc's PumpInternalWork.
class AppMain {
public:
    AppMain(InternalWorkSlot& ota, LanOnboardingService& lan, SetupQrScanService& qr,
            bool automatic)
        : ota_(ota), lan_(lan), qr_(qr), automatic_(automatic) {
        Check(xTaskCreate(Entry, "app_main", 8192, this, 1, &task_) == pdPASS,
              "app_main task created");
        ota_.Bind(task_);
        lan_.SetInternalWorkTask(task_);
        qr_.SetInternalWorkTask(task_);
    }
    ~AppMain() { Stop(); }

    void Stop() {
        if (task_ == nullptr) return;
        stopping_.store(true);
        vTaskDelete(task_);
        task_ = nullptr;
    }
    TaskHandle_t task() const { return task_; }
    void SetAutomatic(bool automatic) {
        automatic_.store(automatic);
        xTaskNotifyGive(task_);
    }
    // Runs exactly one round on the app_main task and returns the slots that ran work.
    std::vector<std::string> RunOneRound() {
        const int done = rounds_done_.load();
        manual_rounds_.fetch_add(1);
        xTaskNotifyGive(task_);
        Await([&] { return rounds_done_.load() > done; }, "manual pump round completes");
        std::lock_guard<std::mutex> lock(mutex_);
        return last_round_;
    }

private:
    static void Entry(void* context) {
        auto& self = *static_cast<AppMain*>(context);
        for (;;) {
            ulTaskNotifyTake(pdTRUE, 5);
            if (self.stopping_.load()) continue;
            if (self.automatic_.load()) {
                self.Round();
            } else if (self.manual_rounds_.load() > 0) {
                self.manual_rounds_.fetch_sub(1);
                self.Round();
                self.rounds_done_.fetch_add(1);
            }
        }
    }
    void Round() {
        std::vector<std::string> ran;
        if (ota_.Pump()) ran.push_back("ota");
        if (lan_.PumpInternalStackWork()) ran.push_back("lan");
        if (qr_.PumpInternalStackWork()) ran.push_back("qr");
        std::lock_guard<std::mutex> lock(mutex_);
        last_round_ = ran;
    }

    InternalWorkSlot& ota_;
    LanOnboardingService& lan_;
    SetupQrScanService& qr_;
    TaskHandle_t task_ = nullptr;
    std::atomic<bool> automatic_;
    std::atomic<bool> stopping_{false};
    std::atomic<int> manual_rounds_{0};
    std::atomic<int> rounds_done_{0};
    std::mutex mutex_;
    std::vector<std::string> last_round_;
};

// Busy single-flight releases only after the worker body returns; retry until admitted.
template <class Start>
void AwaitAdmitted(Start start, const char* marker) {
    Await([&] { return start(); }, marker);
}

void LanUnbound() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    for (int attempt = 0; attempt < 3; ++attempt) {
        AwaitAdmitted([&] { return lan.Connect(Server()); }, "unbound LAN job admitted");
        Await([&] { return lan.Snapshot().phase == LanOnboardingPhase::kFailed; },
              "unbound LAN hand-over fails visibly");
        const auto snapshot = lan.Snapshot();
        Check(snapshot.message == kUnavailable, "unbound LAN failure names the internal task");
        Check(snapshot.code.empty(), "unbound LAN failure shows no code");
    }
    Check((work_host::CreatedCaps("lan_onboard") & MALLOC_CAP_SPIRAM) != 0,
          "LAN worker stack is PSRAM");
    Check(work_host::StorageCalls().empty(), "unbound LAN never touches storage");
    Check(work_host::HttpRequestCount() == 0, "unbound LAN stops before the network");
    Check(lan.Snapshot().locked_until_ms == 0, "unbound LAN refusals do not lock the entry");
    retirement_host::JoinTasks();
}

void QrUnbound() {
    DeviceCloudConfigService cloud;
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    work_host::SetQrText(kRodakQr);
    Check(qr.StartScan(), "unbound QR scan admitted");
    Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kFailed; },
          "unbound RODAK scan fails visibly");
    Check(qr.Snapshot().code == "qr_storage_failed", "unbound RODAK scan reports storage");
    Check(work_host::StorageCalls().empty(), "unbound RODAK scan reads no NVS on PSRAM");

    work_host::SetQrText(kWifiQr);
    AwaitAdmitted([&] { return qr.StartScan(); }, "unbound WIFI scan admitted");
    Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
          "WIFI scan needs no hand-over");
    AwaitAdmitted([&] { return qr.Confirm(); }, "unbound confirm admitted");
    Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kFailed; },
          "unbound save fails visibly");
    Check(qr.Snapshot().code == "qr_storage_failed", "unbound save reports unchanged config");
    Check(work_host::StorageCalls().empty(), "unbound save never runs the store");
    Check(work_host::StoreWriteCount() == 0, "unbound save writes nothing");
    Check((work_host::CreatedCaps("setup_qr") & MALLOC_CAP_SPIRAM) != 0,
          "QR worker stack is PSRAM");
    retirement_host::JoinTasks();
}

void LanBound() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    SetupQrScanService qr(nullptr, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    std::atomic<int> completed{0};
    lan.SetCompletedCallback([&] { completed.fetch_add(1); });
    {
        AppMain app(ota, lan, qr, true);
        work_host::FailNextIdentity("identity-error");
        Check(lan.Connect(Server()), "LAN job admitted");
        Await([&] { return lan.Snapshot().phase == LanOnboardingPhase::kFailed; },
              "identity failure is visible");
        Check(lan.Snapshot().message == "identity-error", "identity failure keeps its message");
        Check(AllInternalOn(app.task()), "identity runs on app_main");

        AwaitAdmitted([&] { return lan.Connect(Server()); }, "LAN retry admitted");
        Await([&] { return lan.Snapshot().phase == LanOnboardingPhase::kCompleted; },
              "bound LAN setup completes", 10);
        Check(AllInternalOn(app.task()), "every LAN storage call runs on app_main");
        const auto order = work_host::CallOrder();
        Check(order.size() == 4 && order[1] == "PrepareTrustSetupIdentity" &&
                  order[2] == "GetClientId" && order[3] == "SaveTrustSetup",
              "LAN hands identity and save to app_main");
        Await([&] { return completed.load() == 1; }, "completion callback runs once");
        app.Stop();
    }
    retirement_host::JoinTasks();
}

void QrBound() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, true);
        work_host::SetCurrentProvisioningUrl(kRodakBootstrap);
        work_host::SetQrText(kRodakQr);
        Check(qr.StartScan(), "bound QR scan admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "bound RODAK scan reaches confirm");
        Check(!qr.Snapshot().will_restart, "unchanged bootstrap URL keeps the binding");
        Check(AllInternalOn(app.task()), "configuration read runs on app_main");

        AwaitAdmitted([&] { return qr.Confirm(); }, "bound confirm admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kCompleted; },
              "bound save completes");
        Check(qr.Snapshot().code == "qr_server_unchanged", "bound save keeps the server");
        Check(AllInternalOn(app.task()), "every QR store call runs on app_main");

        work_host::SetStoreSaveWifiFails(true);
        work_host::SetQrText(kWifiQr);
        AwaitAdmitted([&] { return qr.StartScan(); }, "second scan admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "second scan reaches confirm");
        Gate save_held;
        work_host::HoldNextCall("SaveWifi", &save_held);
        AwaitAdmitted([&] { return qr.Confirm(); }, "failing confirm admitted");
        Check(save_held.Wait(), "failing save reaches app_main");
        // A scan refused while the current, uncancelled save runs leaves its result alone.
        Check(!qr.StartScan(), "a scan is refused while the save runs");
        save_held.Release();
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kFailed; },
              "store failure is visible");
        // The worker published after its hand-over returned, so app_main is idle again.
        app.Stop();
        retirement_host::JoinTasks();
        Check(qr.Snapshot().code == "qr_storage_failed",
              "store failure rolls back and a refused scan during a live save publishes nothing");
    }
    retirement_host::JoinTasks();
}

void LanCancel() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    SetupQrScanService qr(nullptr, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, true);
        Gate held;
        work_host::HoldNextCall("PrepareTrustSetupIdentity", &held);
        // The held generation fails right after its hand-over, so it reaches Publish.
        work_host::FailNextIdentity("stale-identity-error");
        Check(lan.Connect(Server()), "LAN job admitted");
        Check(held.Wait(), "identity hand-over reaches app_main");
        lan.Cancel();
        const uint32_t cancelled_revision = lan.Snapshot().revision;
        held.Release();
        // The old generation finishes its hand-over and then publishes nothing.
        AwaitAdmitted([&] {
            const auto snapshot = lan.Snapshot();
            Check(snapshot.phase == LanOnboardingPhase::kIdle && snapshot.code.empty() &&
                      snapshot.revision == cancelled_revision,
                  "cancelled LAN generation leaves the snapshot alone");
            return lan.Connect(Server());
        }, "new LAN generation admitted");
        Await([&] { return lan.Snapshot().phase == LanOnboardingPhase::kCompleted; },
              "new LAN generation completes", 10);
        Check(work_host::SaveTrustSetupCount() == 1, "only the new generation saves");
        Check(AllInternalOn(app.task()), "both generations used app_main");
        app.Stop();
    }
    retirement_host::JoinTasks();
}

// After a Cancel, the snapshot is either untouched or, when a StartScan was refused while the
// cancelled job retired, the generic retry the overlay offers. Neither carries a payload.
bool StaleOrRetry(const rodakos::SetupQrScanSnapshot& snapshot, uint32_t cancelled_revision) {
    if (!snapshot.ssid.empty() || !snapshot.server.empty() || snapshot.will_restart) return false;
    if (snapshot.phase == SetupQrScanPhase::kIdle) return snapshot.revision == cancelled_revision;
    return snapshot.phase == SetupQrScanPhase::kFailed && snapshot.code.empty() &&
           snapshot.revision == cancelled_revision + 1;
}

void QrCancel() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, true);
        Gate load_held;
        work_host::HoldNextCall("Load", &load_held);
        work_host::SetQrText(kRodakQr);
        Check(qr.StartScan(), "QR scan admitted");
        Check(load_held.Wait(), "configuration read reaches app_main");
        qr.Cancel();
        const uint32_t cancelled_revision = qr.Snapshot().revision;
        load_held.Release();

        work_host::SetQrText(kWifiQr);
        AwaitAdmitted([&] {
            Check(StaleOrRetry(qr.Snapshot(), cancelled_revision),
                  "cancelled scan generation leaves the snapshot alone");
            return qr.StartScan();
        }, "new scan admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "new scan reaches confirm");
        Check(qr.Snapshot().kind == rodakos::SetupQrKind::kWifiOnly, "new scan shows its own payload");

        Gate save_held;
        work_host::HoldNextCall("SaveWifi", &save_held);
        AwaitAdmitted([&] { return qr.Confirm(); }, "confirm admitted");
        Check(save_held.Wait(), "save reaches app_main");
        qr.Cancel();
        const uint32_t save_cancel_revision = qr.Snapshot().revision;
        save_held.Release();
        AwaitAdmitted([&] {
            Check(StaleOrRetry(qr.Snapshot(), save_cancel_revision),
                  "a cancelled save does not publish its result");
            return qr.StartScan();
        }, "scan after cancelled save admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "scan after cancelled save reaches confirm");
        Check(AllInternalOn(app.task()), "every QR storage call ran on app_main");
        qr.Cancel();
        app.Stop();
    }
    retirement_host::JoinTasks();
}

struct OtaSubmitter {
    InternalWorkSlot* slot = nullptr;
    std::atomic<bool> done{false};
};

void OtaSubmitterEntry(void* context) {
    auto& submitter = *static_cast<OtaSubmitter*>(context);
    Check(submitter.slot->RunOnTargetTask([] { work_host::RecordCall("OtaWork"); }),
          "OTA hand-over accepted");
    submitter.done.store(true);
    for (;;) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

void InterleaveFair() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, false);
        work_host::SetQrText(kWifiQr);
        Check(qr.StartScan(), "QR scan admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "QR waits for confirm");
        AwaitAdmitted([&] { return qr.Confirm(); }, "QR save admitted");
        Check(lan.Connect(Server()), "LAN job admitted");
        OtaSubmitter submitter;
        submitter.slot = &ota;
        TaskHandle_t ota_task = nullptr;
        Check(xTaskCreate(OtaSubmitterEntry, "ota_report", 6144, &submitter, 5, &ota_task) ==
                  pdPASS,
              "OTA submitter created");
        Await([&] { return work_host::NotificationsTo(app.task()) >= 3; },
              "three slots post while app_main is not pumping");
        Check(work_host::StorageCalls().empty(), "nothing runs before app_main pumps");

        const auto first = app.RunOneRound();
        Check(first == std::vector<std::string>({"ota", "lan", "qr"}),
              "one round runs one hand-over per slot in OTA, LAN, QR order");
        const auto order = work_host::CallOrder();
        Check(order.size() >= 3 && order[0] == "OtaWork" &&
                  order[1] == "PrepareTrustSetupIdentity" && order[2] == "GetClientId",
              "OTA runs before LAN within the round");
        Check(order.size() > 3 && order[3] == "LoadWifi", "QR runs after LAN within the round");
        Check(AllInternalOn(app.task()), "the round runs on app_main");
        Await([&] { return submitter.done.load(); }, "OTA waiter released");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kCompleted; },
              "QR save completes after one round");

        const auto idle = app.RunOneRound();
        Check(idle.empty(), "an empty round runs nothing");
        app.SetAutomatic(true);
        Await([&] { return lan.Snapshot().phase == LanOnboardingPhase::kCompleted; },
              "LAN completes once pumping resumes", 10);
        vTaskDelete(ota_task);
        app.Stop();
    }
    retirement_host::JoinTasks();
}

// Cancel after the hand-over is posted but before app_main pumps it. The old generation must
// not prepare an identity or probe, and three such cancels must not lock the entry; three real
// failures of the current generation still do.
void LanCancelQueued() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    SetupQrScanService qr(nullptr, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, false);
        auto mismatched = Server();
        mismatched.server_id = std::string(64, '2');
        // Three cancelled attempts, one more than the lockout threshold allows.
        for (int attempt = 0; attempt < 3; ++attempt) {
            const int before = work_host::NotificationsTo(app.task());
            AwaitAdmitted([&] { return lan.Connect(mismatched); }, "queued LAN job admitted");
            Await([&] { return work_host::NotificationsTo(app.task()) > before; },
                  "identity hand-over posted");
            lan.Cancel();
            const uint32_t cancelled_revision = lan.Snapshot().revision;
            Check(app.RunOneRound() == std::vector<std::string>{"lan"},
                  "the queued LAN hand-over completes");
            Check(work_host::StorageCalls().empty(), "cancelled generations prepare no identity");
            // Admission of the next attempt waits for this worker to retire.
            Await([&] { return lan.Connect(Server()); }, "cancelled LAN worker retired");
            Check(lan.Snapshot().revision == cancelled_revision + 1,
                  "cancelled LAN generation leaves the snapshot alone");
            const int probe = work_host::NotificationsTo(app.task());
            Await([&] { return work_host::NotificationsTo(app.task()) > probe; },
                  "admission probe posted");
            lan.Cancel();
            Check(app.RunOneRound() == std::vector<std::string>{"lan"},
                  "the admission probe hand-over completes");
        }
        Check(work_host::StorageCalls().empty(), "cancelled generations prepare no identity");
        Check(work_host::HttpRequestCount() == 0, "cancelled generations never probe the server");

        app.SetAutomatic(true);
        {
            // Cancelled while app_main prepares the identity: the receipt is checked again, so
            // the old generation does not go on to probe.
            Gate identity_held;
            work_host::HoldNextCall("PrepareTrustSetupIdentity", &identity_held);
            AwaitAdmitted([&] { return lan.Connect(mismatched); }, "identity LAN job admitted");
            Check(identity_held.Wait(), "identity reaches app_main");
            lan.Cancel();
            const uint32_t cancelled_revision = lan.Snapshot().revision;
            identity_held.Release();
            AwaitAdmitted([&] {
                Check(lan.Snapshot().revision == cancelled_revision,
                      "a cancelled identity receipt publishes nothing");
                if (!lan.StartDiscovery()) return false;
                lan.Cancel();
                return true;
            }, "cancelled identity worker retired");
            Check(work_host::HttpRequestCount() == 0, "a cancelled identity receipt does not probe");
        }
        // Three generations cancelled while their probe is in flight: each probe then fails the
        // fingerprint check, and none of those failures counts toward the lockout.
        for (int attempt = 0; attempt < 3; ++attempt) {
            Gate probe_held;
            work_host::HoldNextHttp(&probe_held);
            AwaitAdmitted([&] { return lan.Connect(mismatched); }, "probing LAN job admitted");
            Check(probe_held.Wait(), "probe reaches the server");
            lan.Cancel();
            const uint32_t cancelled_revision = lan.Snapshot().revision;
            probe_held.Release();
            // Wait for retirement with a discovery, which sends no request that could take the
            // next hold, and cancel it at once.
            AwaitAdmitted([&] {
                const auto snapshot = lan.Snapshot();
                Check(snapshot.phase == LanOnboardingPhase::kIdle &&
                          snapshot.revision == cancelled_revision &&
                          snapshot.locked_until_ms == 0,
                      "a cancelled probe failure neither counts nor publishes");
                if (!lan.StartDiscovery()) return false;
                lan.Cancel();
                return true;
            }, "cancelled probing worker retired");
        }
        Check(work_host::SaveTrustSetupCount() == 0, "cancelled generations save nothing");

        for (int attempt = 0; attempt < 3; ++attempt) {
            Check(lan.Snapshot().locked_until_ms == 0,
                  "cancelled generations do not count toward the lockout");
            const uint32_t before = lan.Snapshot().revision;
            const int probes = work_host::HttpRequestCount();
            AwaitAdmitted([&] { return lan.Connect(mismatched); }, "current LAN job admitted");
            Await([&] {
                const auto snapshot = lan.Snapshot();
                return snapshot.phase == LanOnboardingPhase::kFailed && snapshot.revision >= before + 2;
            }, "current generation failure is visible");
            Check(lan.Snapshot().message == "服务器证书与广播不一致，已停止连接",
                  "current generation failure keeps its message");
            Check(work_host::HttpRequestCount() == probes + 1, "a current failure probes once");
        }
        Check(lan.Snapshot().locked_until_ms != 0, "three current failures lock the entry");
        Check(!lan.Connect(Server()), "the locked entry rejects the next attempt");
        app.Stop();
    }
    retirement_host::JoinTasks();
}

// A Cancel after Rodak accepted /trust and rotated the token keeps the save.
void LanSaveCancelQueued() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    SetupQrScanService qr(nullptr, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    std::atomic<int> completed{0};
    lan.SetCompletedCallback([&] { completed.fetch_add(1); });
    {
        AppMain app(ota, lan, qr, false);
        Check(lan.Connect(Server()), "LAN job admitted");
        Await([&] { return work_host::NotificationsTo(app.task()) >= 1; }, "identity posted");
        Check(app.RunOneRound() == std::vector<std::string>{"lan"}, "identity hand-over ran");
        const int after_identity = work_host::NotificationsTo(app.task());
        Await([&] { return work_host::NotificationsTo(app.task()) > after_identity; },
              "trust save posted", 10);
        Check(work_host::SaveTrustSetupCount() == 0, "trust save has not started");
        lan.Cancel();
        const uint32_t cancelled_revision = lan.Snapshot().revision;
        Check(app.RunOneRound() == std::vector<std::string>{"lan"}, "trust save hand-over ran");
        Await([&] { return completed.load() == 1; }, "accepted trust still completes");
        Check(work_host::SaveTrustSetupCount() == 1, "accepted trust is saved once");
        const auto order = work_host::CallOrder();
        Check(order == std::vector<std::string>({"PrepareTrustSetupIdentity", "GetClientId",
                                                 "SaveTrustSetup"}),
              "identity then save, as before");
        Check(lan.Snapshot().revision == cancelled_revision &&
                  lan.Snapshot().phase == LanOnboardingPhase::kIdle,
              "the cancelled generation publishes nothing");
        app.Stop();
    }
    retirement_host::JoinTasks();
}

// Cancel while the RODAK preview read is posted but not pumped, then reopen at once as the
// settings overlay does: the read is skipped and the user gets a retry that starts a new scan.
void QrPreviewCancelQueued() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, false);
        work_host::SetCurrentProvisioningUrl(kRodakBootstrap);
        work_host::SetQrText(kRodakQr);
        Check(qr.StartScan(), "RODAK scan admitted");
        Await([&] { return work_host::NotificationsTo(app.task()) >= 1; }, "preview read posted");
        qr.Cancel();
        const uint32_t cancelled_revision = qr.Snapshot().revision;
        Check(!qr.StartScan(), "reopen is refused while the cancelled scan retires");
        Check(qr.Snapshot().phase == SetupQrScanPhase::kIdle &&
                  qr.Snapshot().revision == cancelled_revision,
              "a refused reopen publishes nothing yet");
        Check(app.RunOneRound() == std::vector<std::string>{"qr"},
              "the queued preview hand-over completes");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kFailed; },
              "refused reopen offers a visible retry");
        const auto retry = qr.Snapshot();
        Check(retry.code.empty() && retry.revision > cancelled_revision && retry.ssid.empty(),
              "the retry is the generic failure with no payload");
        Check(work_host::StorageCalls().empty(), "the cancelled preview never loads");

        AwaitAdmitted([&] { return qr.StartScan(); }, "retry starts the next scan");
        app.SetAutomatic(true);
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "the next scan reaches confirm");
        Check(!qr.Snapshot().will_restart, "the next scan reads the configuration");
        Check(work_host::CallOrder() == std::vector<std::string>{"Load"},
              "only the next scan loads");
        Check(AllInternalOn(app.task()), "the next scan's read runs on app_main");

        // Without a reopen the cancelled scan only retires; nothing is published.
        qr.Cancel();
        app.SetAutomatic(false);
        AwaitAdmitted([&] { return qr.StartScan(); }, "third scan admitted");
        const int before = work_host::NotificationsTo(app.task());
        Await([&] { return work_host::NotificationsTo(app.task()) > before; },
              "third preview read posted");
        qr.Cancel();
        const uint32_t quiet_revision = qr.Snapshot().revision;
        Check(app.RunOneRound() == std::vector<std::string>{"qr"}, "third hand-over completes");
        app.Stop();
        retirement_host::JoinTasks();
        const auto quiet = qr.Snapshot();
        Check(quiet.phase == SetupQrScanPhase::kIdle && quiet.revision == quiet_revision,
              "a cancel without reopen stays idle");
        Check(work_host::CallOrder() == std::vector<std::string>{"Load"},
              "cancelled previews never load");
    }
    retirement_host::JoinTasks();
}

// A confirmed save cancelled before app_main pumps it still completes the transaction.
void QrSaveCancelQueued() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    {
        AppMain app(ota, lan, qr, false);
        work_host::SetQrText(kWifiQr);
        Check(qr.StartScan(), "WIFI scan admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; }, "WIFI preview");
        AwaitAdmitted([&] { return qr.Confirm(); }, "save confirmed");
        Await([&] { return work_host::NotificationsTo(app.task()) >= 1; }, "QR save posted");
        Check(work_host::StorageCalls().empty(), "the store has not started");
        qr.Cancel();
        const uint32_t cancelled_revision = qr.Snapshot().revision;
        Check(app.RunOneRound() == std::vector<std::string>{"qr"}, "the posted save runs");
        AwaitAdmitted([&] {
            Check(StaleOrRetry(qr.Snapshot(), cancelled_revision),
                  "a cancelled save does not publish its result");
            return qr.StartScan();
        }, "save worker retired");
        Check(work_host::StoreWriteCount() == 3, "the confirmed save writes the whole transaction");
        qr.Cancel();
        app.Stop();
    }
    retirement_host::JoinTasks();
}

// A changed bootstrap URL previews the restart, and a completed save restarts exactly once even
// when the overlay cancels during the notice.
void QrChanged() {
    DeviceCloudConfigService cloud;
    LanOnboardingService lan(cloud);
    rodakos::CameraService camera(nullptr);
    SetupQrScanService qr(&camera, nullptr, nullptr, cloud);
    InternalWorkSlot ota;
    std::atomic<int> callbacks{0};
    qr.SetServerChangedCallback([&] { callbacks.fetch_add(1); });
    {
        AppMain app(ota, lan, qr, true);
        work_host::SetCurrentProvisioningUrl("https://existing.example.com/api/v1/aiot/devices/bootstrap");
        work_host::SetQrText(kRodakQr);
        Check(qr.StartScan(), "changed URL scan admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kConfirm; },
              "changed URL reaches confirm");
        Check(qr.Snapshot().will_restart, "changed URL previews the restart");
        AwaitAdmitted([&] { return qr.Confirm(); }, "changed URL save admitted");
        Await([&] { return qr.Snapshot().phase == SetupQrScanPhase::kCompleted; },
              "changed URL saved");
        Check(qr.Snapshot().code == "qr_server_changed", "changed URL result kept");
        qr.Cancel();
        Await([&] { return callbacks.load() == 1; }, "completed save restarts", 10);
        AwaitAdmitted([&] { return qr.StartScan(); }, "restart worker retired");
        qr.Cancel();
        Check(callbacks.load() == 1, "the restart callback runs once");
        Check(AllInternalOn(app.task()), "preview read and save run on app_main");
        app.Stop();
    }
    retirement_host::JoinTasks();
}

// main.cc must keep one PumpInternalWork, in OTA -> LAN -> QR order, at both wake points.
// The text is compared with LF line ends, so a CRLF checkout of the same blob passes as well.
void CheckPumpSource(std::string text) {
    std::string normalized;
    normalized.reserve(text.size());
    for (size_t at = 0; at < text.size(); ++at) {
        if (text[at] == '\r' && at + 1 < text.size() && text[at + 1] == '\n') continue;
        normalized.push_back(text[at]);
    }
    text.swap(normalized);
    const auto count = [&text](const std::string& needle) {
        size_t found = 0;
        for (size_t at = text.find(needle); at != std::string::npos;
             at = text.find(needle, at + needle.size())) {
            ++found;
        }
        return found;
    };
    const std::string body_tail =
        "() {\n"
        "        ota_update_service.PumpInternalStackWork();\n"
        "        lan_onboarding_service.PumpInternalStackWork();\n"
        "        setup_qr_scan_service.PumpInternalStackWork();\n"
        "    };";
    Check(count("const auto PumpInternalWork = []" + body_tail) +
                  count("const auto PumpInternalWork = [&]" + body_tail) ==
              1,
          "PumpInternalWork pumps OTA, LAN, QR once each");
    Check(count("PumpInternalStackWork()") == 3, "no other direct slot pump in main.cc");
    Check(count("PumpInternalWork();") == 2, "both wake points use PumpInternalWork");
    const size_t loop = text.find("rodakos::PumpTaskRetirements();\n        PumpInternalWork();");
    const size_t wait = text.find("if (ulTaskNotifyTake(pdTRUE, remaining) != 0) PumpInternalWork();");
    Check(loop != std::string::npos && wait != std::string::npos && loop < wait,
          "loop pump precedes the notified pump");
    const size_t budget = text.find("const TickType_t tick_period = pdMS_TO_TICKS(1000);");
    const size_t remaining =
        text.find("rodakos::RemainingWaitTicks(tick_start, xTaskGetTickCount(), tick_period);");
    Check(budget != std::string::npos && remaining != std::string::npos && budget < remaining &&
              remaining < wait,
          "the notified pump waits within the 1 s budget");
}

std::string MainSource() {
    std::ifstream file(RODAK_MAIN_CC, std::ios::binary);
    Check(file.good(), "main.cc readable");
    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

void PumpSource() { CheckPumpSource(MainSource()); }

// The same checks over a CRLF rendering of main.cc, as a Windows autocrlf checkout produces.
void PumpSourceCrlf() {
    const std::string source = MainSource();
    std::string crlf;
    for (const char c : source) {
        if (c == '\r') continue;
        if (c == '\n') crlf.push_back('\r');
        crlf.push_back(c);
    }
    Check(crlf.find("\r\n") != std::string::npos, "CRLF rendering has CRLF line ends");
    CheckPumpSource(crlf);
}

// SingleSubmitterWorkSlot on its own: a PSRAM-stack submitter task, a target that pumps only on
// request, and notification filters for stray, early and delayed wake-ups.
struct SlotSubmitter {
    rodakos::SingleSubmitterWorkSlot* slot = nullptr;
    std::atomic<int>* runs = nullptr;
    Gate* hold = nullptr;
    // 0 waiting, 1 returned true, 2 returned false.
    std::atomic<int> result{0};
    TaskHandle_t task = nullptr;
};

void SlotSubmitterEntry(void* context) {
    auto& submitter = *static_cast<SlotSubmitter*>(context);
    const bool ok = submitter.slot->RunWithInternalStack([&submitter] {
        Check(submitter.slot->target() == xTaskGetCurrentTaskHandle(), "slot work runs on the target");
        if (submitter.hold != nullptr) submitter.hold->Enter();
        submitter.runs->fetch_add(1);
    });
    submitter.result.store(ok ? 1 : 2);
    for (;;) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

void StartSubmitter(SlotSubmitter& submitter, const char* name) {
    work_host::MarkPsramTask(name);
    Check(xTaskCreate(SlotSubmitterEntry, name, 4096, &submitter, 5, &submitter.task) == pdPASS,
          "slot submitter created");
}

// A target task that runs one Pump per request and reports what it returned.
class SlotTarget {
public:
    explicit SlotTarget(rodakos::SingleSubmitterWorkSlot& slot) : slot_(slot) {
        Check(xTaskCreate(Entry, "app_main", 8192, this, 1, &task_) == pdPASS, "slot target created");
        slot_.Bind(task_);
    }
    ~SlotTarget() { vTaskDelete(task_); }
    TaskHandle_t task() const { return task_; }
    void RequestPump() {
        requested_.fetch_add(1);
        work_host::RawNotify(task_);
    }
    // Requests one Pump and waits for it to return.
    bool PumpOnce() {
        const int done = done_.load();
        RequestPump();
        Await([&] { return done_.load() > done; }, "slot pump returns");
        return last_.load();
    }
    int done() const { return done_.load(); }

private:
    static void Entry(void* context) {
        auto& self = *static_cast<SlotTarget*>(context);
        for (;;) {
            ulTaskNotifyTake(pdTRUE, 5);
            if (self.requested_.load() == 0) continue;
            self.requested_.fetch_sub(1);
            self.last_.store(self.slot_.Pump());
            self.done_.fetch_add(1);
        }
    }

    rodakos::SingleSubmitterWorkSlot& slot_;
    TaskHandle_t task_ = nullptr;
    std::atomic<int> requested_{0};
    std::atomic<int> done_{0};
    std::atomic<bool> last_{false};
};

bool StaysWaiting(const SlotSubmitter& submitter) {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    return submitter.result.load() == 0;
}

void SlotUnbound() {
    rodakos::SingleSubmitterWorkSlot slot;
    std::atomic<int> runs{0};
    SlotSubmitter submitter;
    submitter.slot = &slot;
    submitter.runs = &runs;
    StartSubmitter(submitter, "psram_submitter");
    Await([&] { return submitter.result.load() != 0; }, "unbound submitter returns");
    Check(submitter.result.load() == 2, "an unbound PSRAM hand-over is refused");
    Check(runs.load() == 0, "an unbound PSRAM hand-over runs nothing");
    Check(!slot.RunWithInternalStack(nullptr, nullptr), "null work is refused");
    bool ran = false;
    Check(slot.RunWithInternalStack([&ran] { ran = true; }) && ran,
          "an internal-stack caller runs its work in place");
    vTaskDelete(submitter.task);
}

// A second submission while one is pending, then while it runs, is refused without touching the
// first: nothing runs, no notification is spent and the first request completes as normal.
void SlotBusy() {
    rodakos::SingleSubmitterWorkSlot slot;
    SlotTarget target(slot);
    std::atomic<int> first_runs{0};
    std::atomic<int> second_runs{0};
    Gate hold;
    SlotSubmitter first;
    first.slot = &slot;
    first.runs = &first_runs;
    first.hold = &hold;
    StartSubmitter(first, "first_submitter");
    Await([&] { return work_host::NotificationsTo(target.task()) >= 1; }, "first request posted");

    SlotSubmitter pending;
    pending.slot = &slot;
    pending.runs = &second_runs;
    StartSubmitter(pending, "pending_submitter");
    Await([&] { return pending.result.load() != 0; }, "submission refused while pending");
    Check(pending.result.load() == 2, "a pending hand-over refuses the next submission");
    Check(work_host::NotificationsTo(target.task()) == 1, "a refused submission notifies nothing");

    target.RequestPump();
    Check(hold.Wait(), "the first request runs");
    SlotSubmitter running;
    running.slot = &slot;
    running.runs = &second_runs;
    StartSubmitter(running, "running_submitter");
    Await([&] { return running.result.load() != 0; }, "submission refused while running");
    Check(running.result.load() == 2, "a running hand-over refuses the next submission");
    Check(work_host::NotificationsTo(target.task()) == 1, "a refused submission notifies nothing");
    Check(first.result.load() == 0, "the first submitter still waits for its own work");
    hold.Release();
    Await([&] { return first.result.load() == 1; }, "the first request completes");
    Check(first_runs.load() == 1 && second_runs.load() == 0, "only the first request ran");
    Check(!target.PumpOnce(), "a refused submission left nothing behind");
    vTaskDelete(first.task);
    vTaskDelete(pending.task);
    vTaskDelete(running.task);
}

// Index 0 wake-ups that are not this request's completion are filtered.
void SlotSpurious() {
    rodakos::SingleSubmitterWorkSlot slot;
    SlotTarget target(slot);
    std::atomic<int> runs{0};
    Gate hold;
    SlotSubmitter submitter;
    submitter.slot = &slot;
    submitter.runs = &runs;
    submitter.hold = &hold;
    StartSubmitter(submitter, "spurious_submitter");
    Await([&] { return work_host::NotificationsTo(target.task()) >= 1; }, "request posted");
    work_host::RawNotify(submitter.task);
    Check(StaysWaiting(submitter), "a stray wake-up before the pump is ignored");
    target.RequestPump();
    Check(hold.Wait(), "the request runs");
    work_host::RawNotify(submitter.task);
    work_host::RawNotify(submitter.task);
    Check(StaysWaiting(submitter), "stray wake-ups while the work runs are ignored");
    hold.Release();
    Await([&] { return submitter.result.load() == 1; }, "completion wakes the submitter");
    Check(runs.load() == 1, "the work ran once");
    vTaskDelete(submitter.task);
}

std::atomic<TaskHandle_t> g_exit_waiter{nullptr};
std::atomic<bool> g_exit_early_sent{false};
std::atomic<bool> g_exit_returned_inside_notify{false};
SlotSubmitter* g_exit_submitter = nullptr;

// Wakes the waiter early from inside the completion notification. Completion and notification
// share the slot lock, so the waiter cannot return before this notification is delivered.
bool ExitFilter(TaskHandle_t task) {
    if (task != g_exit_waiter.load() || g_exit_early_sent.exchange(true)) return true;
    work_host::RawNotify(task);
    const auto deadline = Clock::now() + std::chrono::milliseconds(50);
    while (Clock::now() < deadline) {
        if (g_exit_submitter->result.load() != 0) {
            g_exit_returned_inside_notify.store(true);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // A waiter that already returned may be deleted; do not deliver to it.
    return !g_exit_returned_inside_notify.load();
}

// The waiter's task is deleted as soon as its call returns; the target never touches it again.
void SlotWaiterExit() {
    rodakos::SingleSubmitterWorkSlot slot;
    SlotTarget target(slot);
    std::atomic<int> runs{0};
    for (int round = 0; round < 100; ++round) {
        SlotSubmitter submitter;
        submitter.slot = &slot;
        submitter.runs = &runs;
        g_exit_submitter = &submitter;
        g_exit_early_sent.store(round != 0);
        work_host::SetNotifyFilter(ExitFilter);
        StartSubmitter(submitter, "exiting_submitter");
        g_exit_waiter.store(submitter.task);
        Await([&] { return work_host::NotificationsTo(target.task()) > round; }, "request posted");
        const int done = target.done();
        target.RequestPump();
        Await([&] { return submitter.result.load() != 0; }, "waiter returns");
        // Deleted while the target may still be inside Pump after the notification.
        vTaskDelete(submitter.task);
        Await([&] { return target.done() > done; }, "pump returns");
        work_host::SetNotifyFilter(nullptr);
        Check(submitter.result.load() == 1, "the waiter saw its completion");
    }
    Check(runs.load() == 100, "each round ran once");
    Check(g_exit_early_sent.load() && !g_exit_returned_inside_notify.load(),
          "the waiter cannot return before the completion notification is given");
}

std::atomic<TaskHandle_t> g_dropped_waiter{nullptr};
bool DropOne(TaskHandle_t task) {
    TaskHandle_t expected = task;
    return !g_dropped_waiter.compare_exchange_strong(expected, nullptr);
}

// The first request completes but its wake-up is late. A second submitter enters the free slot
// before the first waiter looks: the first still sees its own completion and returns, the second
// is not woken by it and waits for its own pump.
void SlotNextRequest() {
    rodakos::SingleSubmitterWorkSlot slot;
    SlotTarget target(slot);
    std::atomic<int> runs{0};
    SlotSubmitter first;
    first.slot = &slot;
    first.runs = &runs;
    StartSubmitter(first, "late_submitter");
    Await([&] { return work_host::NotificationsTo(target.task()) >= 1; }, "first request posted");
    g_dropped_waiter.store(first.task);
    work_host::SetNotifyFilter(DropOne);
    Check(target.PumpOnce(), "the first request ran");
    Check(g_dropped_waiter.load() == nullptr, "the first completion wake-up was held back");
    Check(StaysWaiting(first), "the first waiter has not looked yet");

    SlotSubmitter second;
    second.slot = &slot;
    second.runs = &runs;
    StartSubmitter(second, "next_submitter");
    Await([&] { return work_host::NotificationsTo(target.task()) >= 2; }, "second request posted");
    Check(second.result.load() == 0, "the free slot admits the next request");

    work_host::RawNotify(first.task);
    Await([&] { return first.result.load() == 1; },
          "the late waiter finds its own completion behind the next request");
    work_host::RawNotify(second.task);
    Check(StaysWaiting(second), "the next request does not take the earlier completion");
    Check(runs.load() == 1, "only the first request has run");
    Check(target.PumpOnce(), "the next request runs");
    Await([&] { return second.result.load() == 1; }, "the next request completes");
    Check(runs.load() == 2, "both requests ran once");
    work_host::SetNotifyFilter(nullptr);
    vTaskDelete(first.task);
    vTaskDelete(second.task);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    retirement_host::Reset();
    retirement_host::SetDynamicTasksAllowed(true);
    work_host::Reset();
    const char* scenario = argv[1];
    if (!std::strcmp(scenario, "lan_unbound")) LanUnbound();
    else if (!std::strcmp(scenario, "qr_unbound")) QrUnbound();
    else if (!std::strcmp(scenario, "lan_bound")) LanBound();
    else if (!std::strcmp(scenario, "qr_bound")) QrBound();
    else if (!std::strcmp(scenario, "lan_cancel")) LanCancel();
    else if (!std::strcmp(scenario, "qr_cancel")) QrCancel();
    else if (!std::strcmp(scenario, "interleave_fair")) InterleaveFair();
    else if (!std::strcmp(scenario, "pump_source")) PumpSource();
    else if (!std::strcmp(scenario, "pump_source_crlf")) PumpSourceCrlf();
    else if (!std::strcmp(scenario, "lan_cancel_queued")) LanCancelQueued();
    else if (!std::strcmp(scenario, "lan_save_cancel_queued")) LanSaveCancelQueued();
    else if (!std::strcmp(scenario, "qr_preview_cancel_queued")) QrPreviewCancelQueued();
    else if (!std::strcmp(scenario, "qr_save_cancel_queued")) QrSaveCancelQueued();
    else if (!std::strcmp(scenario, "qr_changed")) QrChanged();
    else if (!std::strcmp(scenario, "slot_unbound")) SlotUnbound();
    else if (!std::strcmp(scenario, "slot_busy")) SlotBusy();
    else if (!std::strcmp(scenario, "slot_spurious")) SlotSpurious();
    else if (!std::strcmp(scenario, "slot_waiter_exit")) SlotWaiterExit();
    else if (!std::strcmp(scenario, "slot_next_request")) SlotNextRequest();
    else return 2;
    retirement_host::Reset();
    std::printf("PASS %s\n", scenario);
    return 0;
}
