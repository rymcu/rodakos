#include "phone_os/setup_qr_scan_service.h"

#include "phone_os/audio_focus_service.h"
#include "phone_os/camera_service.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/serial_provisioning_protocol.h"
#include "phone_os/setup_qr_decoder.h"
#include "rodakos_adapters/wifi_adapter.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <memory>
#include <new>

namespace rodakos {
namespace {

constexpr const char* TAG = "SetupQrScan";
// quirc_end/quirc_decode need about 10 KiB on Xtensa; the stack is in PSRAM, not internal RAM.
constexpr uint32_t kTaskStackBytes = 12 * 1024;
constexpr int kFramePollMs = 150;
constexpr int64_t kScanTimeoutMs = 90 * 1000;
constexpr int kCameraFirstFrameTimeoutMs = 5000;
// Long enough to read "saved, restarting" before the screen goes dark.
constexpr int kRestartNoticeMs = 2500;

int64_t NowMs() { return esp_timer_get_time() / 1000; }

std::string DisplayServer(const std::string& bootstrap_url) {
    const std::string scheme = "https://";
    if (bootstrap_url.compare(0, scheme.size(), scheme) != 0) return {};
    const size_t end = bootstrap_url.find('/', scheme.size());
    return bootstrap_url.substr(scheme.size(), end == std::string::npos ? std::string::npos
                                                                       : end - scheme.size());
}

// Overwrites every byte the password buffer can hold, including what a move leaves behind in a
// short-string buffer, before the payload is reset.
void WipePayload(SetupQrPayload& payload) {
    payload.password.assign(payload.password.capacity(), '\0');
    payload = {};
}

}  // namespace

SetupQrScanService::SetupQrScanService(CameraService* camera, AudioFocusService* audio_focus,
                                       WiFiAdapter* wifi, DeviceCloudConfigService& cloud)
    : camera_(camera), audio_focus_(audio_focus), wifi_(wifi), cloud_(cloud) {}

SetupQrScanService::~SetupQrScanService() {
    cancel_generation_.fetch_add(1);
    retirement_owner_.Close();
    retirement_owner_.Drain();
    ReleaseResources();
}

bool SetupQrScanService::Available() const { return camera_ != nullptr && camera_->IsAvailable(); }

void SetupQrScanService::SetServerChangedCallback(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    server_changed_callback_ = std::move(callback);
}

SetupQrScanSnapshot SetupQrScanService::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_;
}

bool SetupQrScanService::StartScan() { return StartJob(Job::kScan); }

bool SetupQrScanService::Confirm() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (snapshot_.phase != SetupQrScanPhase::kConfirm) return false;
    }
    return StartJob(Job::kSave);
}

void SetupQrScanService::Cancel() {
    // The worker notices the new generation within one poll and releases the camera itself.
    std::lock_guard<std::mutex> lock(mutex_);
    cancel_generation_.fetch_add(1);
    WipePayload(payload_);
    const uint32_t revision = snapshot_.revision + 1;
    snapshot_ = SetupQrScanSnapshot{};
    snapshot_.revision = revision;
}

bool SetupQrScanService::StartJob(Job job) {
    if (job == Job::kScan && !Available()) return false;
    // Never take over a preview lease that the Camera app or a remote viewer already holds.
    if (job == Job::kScan && camera_->GetState().preview_running) {
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_.phase = SetupQrScanPhase::kFailed;
        snapshot_.code = "qr_camera_busy";
        ++snapshot_.revision;
        return false;
    }
    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) {
        if (job != Job::kScan || !NoteRescanRefused()) return false;
        // The cancelled worker may have retired between the exchange and the note.
        expected = false;
        if (!busy_.compare_exchange_strong(expected, true)) return false;
    }
    retirement_.Join();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        job_ = job;
        job_generation_ = cancel_generation_.load();
        rescan_refused_ = false;
        if (job == Job::kScan) {
            WipePayload(payload_);
            const uint32_t revision = snapshot_.revision;
            snapshot_ = SetupQrScanSnapshot{};
            snapshot_.revision = revision;
            snapshot_.phase = SetupQrScanPhase::kStarting;
        } else {
            snapshot_.phase = SetupQrScanPhase::kSaving;
        }
        snapshot_.code.clear();
        ++snapshot_.revision;
    }
    retirement_ = ReserveTaskRetirement(retirement_owner_, TaskBody, this);
    TaskHandle_t handle = nullptr;
    const BaseType_t created = !retirement_ ? pdFAIL
        : xTaskCreateWithCaps(TaskRetirementEntry, "setup_qr", kTaskStackBytes,
                              TaskRetirementContext(retirement_), 4, &handle,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        if (retirement_) CancelTaskRetirement(retirement_);
        retirement_.Reset();
        busy_.store(false);
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_.phase = SetupQrScanPhase::kFailed;
        snapshot_.code = "qr_task_start_failed";
        ++snapshot_.revision;
        return false;
    }
    PublishTaskRetirement(retirement_, handle);
    return true;
}

void SetupQrScanService::TaskBody(void* arg) {
    auto* service = static_cast<SetupQrScanService*>(arg);
    Job job;
    {
        std::lock_guard<std::mutex> lock(service->mutex_);
        job = service->job_;
    }
    if (job == Job::kScan) service->RunScan();
    else service->RunSave();
    service->busy_.store(false);
    service->PublishRescanRetry();
}

// The settings overlay calls StartScan once when it opens. Reopened right after a Cancel, it
// meets the cancelled worker still retiring and would stay on kIdle with no scan behind it.
bool SetupQrScanService::NoteRescanRefused() {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t generation = cancel_generation_.load();
    if (job_generation_ == generation) return false;
    rescan_refused_ = true;
    rescan_generation_ = generation;
    return true;
}

// Runs after busy_ is released: either a later StartScan was admitted and cleared the note, or
// the user gets the generic failure with its "重新扫码" button and nothing else is started.
void SetupQrScanService::PublishRescanRetry() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rescan_refused_) return;
    rescan_refused_ = false;
    if (rescan_generation_ != cancel_generation_.load()) return;
    ESP_LOGW(TAG, "Scan refused while a cancelled job retired; offering a retry");
    snapshot_.phase = SetupQrScanPhase::kFailed;
    snapshot_.code.clear();
    ++snapshot_.revision;
}

bool SetupQrScanService::Cancelled(uint32_t generation) const {
    return cancel_generation_.load() != generation;
}

void SetupQrScanService::Publish(uint32_t generation, SetupQrScanPhase phase, std::string code) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancel_generation_.load() != generation) return;
    snapshot_.phase = phase;
    snapshot_.code = std::move(code);
    ++snapshot_.revision;
}

void SetupQrScanService::ReleaseResources() {
    if (camera_started_ && camera_ != nullptr) camera_->StopPreview(CameraService::PreviewOwner::kLocal);
    camera_started_ = false;
    if (audio_focus_token_ != 0 && audio_focus_ != nullptr) audio_focus_->ReleaseFocus(audio_focus_token_);
    audio_focus_token_ = 0;
}

void SetupQrScanService::RunScan() {
    uint32_t generation;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        generation = job_generation_;
    }
    // Same order as the Camera app: release the codec first to give the DVP driver DMA room.
    if (audio_focus_ != nullptr) {
        AudioFocusRequest request;
        request.owner = "setup_qr";
        request.gain = AudioFocusGain::kExclusive;
        request.resume_on_release = false;
        request.release_playback_hardware = true;
        if (!audio_focus_->RequestFocus(request, audio_focus_token_)) {
            audio_focus_token_ = 0;
            ESP_LOGW(TAG, "Exclusive audio focus unavailable; starting camera anyway");
        }
    }
    if (Cancelled(generation)) {
        ReleaseResources();
        return;
    }
    camera_started_ = camera_->StartPreview(CameraService::PreviewOwner::kLocal);
    if (!camera_started_) {
        ESP_LOGW(TAG, "Camera preview failed: %s", camera_->last_error().c_str());
        ReleaseResources();
        Publish(generation, SetupQrScanPhase::kFailed, "qr_camera_unavailable");
        return;
    }
    Publish(generation, SetupQrScanPhase::kScanning);

    auto decoder = std::unique_ptr<SetupQrDecoder>(new (std::nothrow) SetupQrDecoder);
    auto frame = std::unique_ptr<CameraFrame>(new (std::nothrow) CameraFrame);
    if (decoder == nullptr || frame == nullptr) {
        ReleaseResources();
        Publish(generation, SetupQrScanPhase::kFailed, "qr_out_of_memory");
        return;
    }

    const int64_t started_ms = NowMs();
    uint32_t last_sequence = 0;
    std::string text;
    bool found = false;
    while (!Cancelled(generation)) {
        const int64_t elapsed_ms = NowMs() - started_ms;
        if (elapsed_ms > kScanTimeoutMs) break;
        if (!camera_->GetLatestFrame(*frame)) {
            const CameraState state = camera_->GetState();
            if ((!state.preview_running && !state.last_error.empty()) ||
                (last_sequence == 0 && elapsed_ms > kCameraFirstFrameTimeoutMs)) {
                ESP_LOGW(TAG, "Camera stopped delivering frames: %s", state.last_error.c_str());
                ReleaseResources();
                Publish(generation, SetupQrScanPhase::kFailed, "qr_camera_unavailable");
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(kFramePollMs));
            continue;
        }
        if (frame->sequence == last_sequence) {
            vTaskDelay(pdMS_TO_TICKS(kFramePollMs));
            continue;
        }
        last_sequence = frame->sequence;
        found = decoder->DecodeRgb565(frame->rgb565.data(), frame->width, frame->height,
                                      frame->stride, text);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (cancel_generation_.load() == generation) ++snapshot_.frames_scanned;
        }
        if (found) break;
        // Leave CPU time to LVGL and the camera task between decodes.
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    // Stop the camera before any parsing or NVS work, so it never overlaps WiFi/TLS memory use.
    ReleaseResources();
    decoder.reset();
    frame.reset();
    if (Cancelled(generation)) {
        text.assign(text.capacity(), '\0');
        return;
    }
    if (!found) {
        Publish(generation, SetupQrScanPhase::kFailed, "qr_scan_timeout");
        return;
    }

    SetupQrPayload payload;
    const SetupQrError error = ParseSetupQr(text, payload);
    text.assign(text.capacity(), '\0');
    if (error != SetupQrError::kNone) {
        ESP_LOGW(TAG, "QR code rejected: %s", SetupQrErrorCode(error));
        Publish(generation, SetupQrScanPhase::kFailed, SetupQrErrorCode(error));
        return;
    }
    // Same comparison SaveProvisioningUrl makes: an unchanged canonical URL keeps the binding.
    // Loading reads NVS, so it is handed over like the save; this stack is in PSRAM. A scan
    // cancelled while the request waits for app_main skips the read; the hand-over itself still
    // completes, so the borrowed request outlives its use.
    bool will_restart = false;
    if (payload.kind == SetupQrKind::kRodak) {
        DeviceCloudConfig current;
        const bool handed_over = internal_work_.RunWithInternalStack([&]() {
            if (Cancelled(generation)) return;
            cloud_.Load(current);
        });
        if (Cancelled(generation)) {
            WipePayload(payload);
            return;
        }
        if (!handed_over) {
            WipePayload(payload);
            Publish(generation, SetupQrScanPhase::kFailed,
                    SetupQrApplyStatusCode(SetupQrApplyStatus::kStorageFailed));
            return;
        }
        std::string current_url;
        will_restart = !NormalizeSerialProvisioningBootstrapUrl(current.provisioning_url, current_url) ||
                       current_url != payload.bootstrap_url;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (cancel_generation_.load() != generation) {
        WipePayload(payload);
        return;
    }
    snapshot_.kind = payload.kind;
    snapshot_.ssid = payload.ssid;
    snapshot_.open_network = payload.open_network;
    snapshot_.server = DisplayServer(payload.bootstrap_url);
    snapshot_.will_restart = will_restart;
    snapshot_.phase = SetupQrScanPhase::kConfirm;
    snapshot_.code.clear();
    ++snapshot_.revision;
    WipePayload(payload_);
    payload_ = std::move(payload);
    WipePayload(payload);
    ESP_LOGI(TAG, "QR code accepted: kind=%s", payload_.kind == SetupQrKind::kRodak ? "rodak" : "wifi");
}

void SetupQrScanService::RunSave() {
    uint32_t generation;
    SetupQrPayload payload;
    std::function<void()> server_changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        generation = job_generation_;
        payload = std::move(payload_);
        WipePayload(payload_);
        server_changed = server_changed_callback_;
    }
    if (Cancelled(generation)) {
        WipePayload(payload);
        return;
    }

    // A refused hand-over writes nothing and keeps kStorageFailed ("configuration unchanged").
    SetupQrApplyStatus status = SetupQrApplyStatus::kStorageFailed;
    (void)internal_work_.RunWithInternalStack([&]() {
        DeviceSetupQrProvisioningStore store(cloud_);
        status = ApplySetupQrProvisioning(payload, store);
    });
    ESP_LOGI(TAG, "QR provisioning save: %s", SetupQrApplyStatusCode(status));

    bool connect_started = false;
    if (IsSetupQrApplySuccess(status) && wifi_ != nullptr) {
        // Same as USB provisioning: a fresh association also starts the cloud client on IP.
        if (wifi_->DisconnectAndWait(2000)) {
            for (int attempt = 0; attempt < 3 && !connect_started; ++attempt) {
                connect_started = wifi_->Connect(payload.ssid, payload.password, [](WiFiStatus) {});
            }
        }
        if (!connect_started) ESP_LOGW(TAG, "WiFi reconnect did not start; credentials remain saved");
    }
    WipePayload(payload);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancel_generation_.load() == generation) {
            snapshot_.result = status;
            snapshot_.wifi_connect_started = connect_started;
            snapshot_.phase = IsSetupQrApplySuccess(status) ? SetupQrScanPhase::kCompleted
                                                            : SetupQrScanPhase::kFailed;
            snapshot_.code = SetupQrApplyStatusCode(status);
            ++snapshot_.revision;
        }
    }
    // The bootstrap URL changed: restart so no old bootstrap task or MQTT outbox crosses over.
    // Wait first so the user can read the result; Cancel() during the wait cannot undo the save.
    if (status == SetupQrApplyStatus::kServerChanged && server_changed) {
        vTaskDelay(pdMS_TO_TICKS(kRestartNoticeMs));
        server_changed();
    }
}

}  // namespace rodakos
