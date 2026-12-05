#include "internal_work_host.h"

#include "phone_os/audio_focus_service.h"
#include "phone_os/camera_service.h"
#include "phone_os/camera_signal_diagnostics.h"
#include "phone_os/device_cloud_config.h"
#include "phone_os/server_trust.h"
#include "phone_os/setup_qr_decoder.h"
#include "phone_os/setup_qr_provisioning.h"
#include "phone_os/trust_setup_protocol.h"
#include "phone_os/trust_setup_transport.h"
#include "task_retirement_host.h"

#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

// Stand-ins for the parts of the two services that are not the hand-over under test: storage,
// the Rodak HTTPS server, SRP, camera, decoder and audio focus. Each storage stand-in records
// the task and stack it ran on, so a test can prove that it never ran on a PSRAM stack.
namespace {

struct HostState {
    std::mutex mutex;
    std::set<std::string> psram_tasks;
    std::map<std::string, unsigned> created_caps;
    std::map<TaskHandle_t, int> notifications;
    std::vector<work_host::StorageCall> calls;
    std::string hold_name;
    retirement_host::Gate* hold_gate = nullptr;
    bool (*notify_filter)(TaskHandle_t) = nullptr;

    bool identity_fails = false;
    std::string identity_error;
    std::string provisioning_url;
    int save_trust_count = 0;

    int http_count = 0;
    retirement_host::Gate* http_gate = nullptr;

    std::string qr_text;
    bool save_wifi_fails = false;
    int store_writes = 0;
};

HostState& State() {
    static HostState state;
    return state;
}

const char kInternalStackMarker = 0;

}  // namespace

extern "C" {

void* esp_cpu_get_sp(void) {
    const std::string name = retirement_host::CurrentTaskName();
    std::lock_guard<std::mutex> lock(State().mutex);
    if (State().psram_tasks.count(name) != 0) return nullptr;
    return const_cast<char*>(&kInternalStackMarker);
}

int64_t esp_timer_get_time(void) {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

esp_err_t esp_read_mac(uint8_t* mac, esp_mac_type_t) {
    std::memset(mac, 0x44, 6);
    return ESP_OK;
}

const esp_app_desc_t* esp_app_get_description(void) {
    static const esp_app_desc_t description = {"host"};
    return &description;
}

BaseType_t __real_xTaskCreatePinnedToCoreWithCaps(TaskFunction_t, const char*,
                                                  configSTACK_DEPTH_TYPE, void*, UBaseType_t,
                                                  TaskHandle_t*, BaseType_t, UBaseType_t);
BaseType_t __wrap_xTaskCreatePinnedToCoreWithCaps(TaskFunction_t entry, const char* name,
                                                  configSTACK_DEPTH_TYPE depth, void* context,
                                                  UBaseType_t priority, TaskHandle_t* output,
                                                  BaseType_t core, UBaseType_t caps) {
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        State().created_caps[name] = caps;
        if ((caps & MALLOC_CAP_SPIRAM) != 0) State().psram_tasks.insert(name);
    }
    return __real_xTaskCreatePinnedToCoreWithCaps(entry, name, depth, context, priority, output,
                                                  core, caps);
}

BaseType_t __real_xTaskNotifyGive(TaskHandle_t task);
BaseType_t __wrap_xTaskNotifyGive(TaskHandle_t task) {
    bool (*filter)(TaskHandle_t) = nullptr;
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        ++State().notifications[task];
        filter = State().notify_filter;
    }
    if (filter != nullptr && !filter(task)) return pdPASS;
    return __real_xTaskNotifyGive(task);
}

}  // extern "C"

bool esp_ptr_internal(const void* pointer) { return pointer != nullptr; }

namespace work_host {

void Reset() {
    std::lock_guard<std::mutex> lock(State().mutex);
    auto& state = State();
    state.psram_tasks.clear();
    state.created_caps.clear();
    state.notifications.clear();
    state.calls.clear();
    state.hold_name.clear();
    state.hold_gate = nullptr;
    state.notify_filter = nullptr;
    state.identity_fails = false;
    state.identity_error.clear();
    state.provisioning_url.clear();
    state.save_trust_count = 0;
    state.http_count = 0;
    state.http_gate = nullptr;
    state.qr_text.clear();
    state.save_wifi_fails = false;
    state.store_writes = 0;
}

void MarkPsramTask(const char* name) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().psram_tasks.insert(name);
}

unsigned CreatedCaps(const char* name) {
    std::lock_guard<std::mutex> lock(State().mutex);
    const auto it = State().created_caps.find(name);
    return it == State().created_caps.end() ? 0 : it->second;
}

std::vector<StorageCall> StorageCalls() {
    std::lock_guard<std::mutex> lock(State().mutex);
    return State().calls;
}

std::vector<std::string> CallOrder() {
    std::lock_guard<std::mutex> lock(State().mutex);
    std::vector<std::string> names;
    for (const auto& call : State().calls) names.push_back(call.name);
    return names;
}

int NotificationsTo(TaskHandle_t task) {
    std::lock_guard<std::mutex> lock(State().mutex);
    const auto it = State().notifications.find(task);
    return it == State().notifications.end() ? 0 : it->second;
}

void SetNotifyFilter(bool (*filter)(TaskHandle_t task)) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().notify_filter = filter;
}

void RawNotify(TaskHandle_t task) { __real_xTaskNotifyGive(task); }

void HoldNextCall(const char* name, retirement_host::Gate* gate) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().hold_name = name;
    State().hold_gate = gate;
}

void RecordCall(const char* name) {
    const bool internal = esp_ptr_internal(esp_cpu_get_sp());
    retirement_host::Gate* gate = nullptr;
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        State().calls.push_back({name, xTaskGetCurrentTaskHandle(), internal});
        if (State().hold_gate != nullptr && State().hold_name == name) {
            gate = State().hold_gate;
            State().hold_gate = nullptr;
            State().hold_name.clear();
        }
    }
    if (gate != nullptr) gate->Enter();
}

void FailNextIdentity(const std::string& error) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().identity_fails = true;
    State().identity_error = error;
}

void SetCurrentProvisioningUrl(const std::string& url) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().provisioning_url = url;
}

int SaveTrustSetupCount() {
    std::lock_guard<std::mutex> lock(State().mutex);
    return State().save_trust_count;
}

int HttpRequestCount() {
    std::lock_guard<std::mutex> lock(State().mutex);
    return State().http_count;
}

void HoldNextHttp(retirement_host::Gate* gate) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().http_gate = gate;
}

void SetQrText(const std::string& text) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().qr_text = text;
}

void SetStoreSaveWifiFails(bool fail) {
    std::lock_guard<std::mutex> lock(State().mutex);
    State().save_wifi_fails = fail;
}

int StoreWriteCount() {
    std::lock_guard<std::mutex> lock(State().mutex);
    return State().store_writes;
}

}  // namespace work_host

namespace rodakos {

bool DeviceCloudConfigService::Load(DeviceCloudConfig& config) {
    work_host::RecordCall("Load");
    std::lock_guard<std::mutex> lock(State().mutex);
    config.provisioning_url = State().provisioning_url;
    return false;
}

bool DeviceCloudConfigService::PrepareTrustSetupIdentity(std::string& device_secret) {
    work_host::RecordCall("PrepareTrustSetupIdentity");
    std::lock_guard<std::mutex> lock(State().mutex);
    if (State().identity_fails) {
        State().identity_fails = false;
        last_error_ = State().identity_error;
        return false;
    }
    device_secret = "device-secret";
    return true;
}

std::string DeviceCloudConfigService::GetClientId() {
    work_host::RecordCall("GetClientId");
    return "client-id";
}

std::string DeviceCloudConfigService::last_error() const { return last_error_; }

ProvisioningUrlSaveResult DeviceCloudConfigService::SaveTrustSetup(
    const ServerTrust&, uint16_t, const std::string&, const std::string&, const std::string&) {
    work_host::RecordCall("SaveTrustSetup");
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().save_trust_count;
    return ProvisioningUrlSaveResult::kSaved;
}

std::vector<DiscoveredRodakServer> DiscoverRodakServers() { return {}; }

bool TrustSetupHttpRequest(const std::string&, const std::string& path, const char*,
                           const std::string& body, const std::string&,
                           TrustSetupHttpResult& result, std::string&) {
    retirement_host::Gate* gate = nullptr;
    {
        std::lock_guard<std::mutex> lock(State().mutex);
        gate = State().http_gate;
        State().http_gate = nullptr;
    }
    if (gate != nullptr) gate->Enter();
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().http_count;
    result = {};
    result.peer_spki.fill(0x11);
    result.peer_spki_valid = true;
    result.status_code = 200;
    const auto ends_with = [&path](const char* suffix) {
        const size_t length = std::strlen(suffix);
        return path.size() >= length && path.compare(path.size() - length, length, suffix) == 0;
    };
    if (path == "/api/v1/app/health") {
        result.body = "{}";
    } else if (path == "/api/v1/aiot/devices/binding/request") {
        result.body = R"({"code":200,"data":{"requestId":"req-1","requestToken":"tok-1"}})";
    } else if (ends_with("/status")) {
        result.body = R"({"code":200,"data":{"status":"awaiting-device",)"
                      R"("trustSetup":{"srpA":"a","srpM1":"m","serverBind":"b"}}})";
    } else if (ends_with("/trust")) {
        result.body = body.find("abort") != std::string::npos
            ? std::string(R"({"code":200})")
            : std::string(R"({"code":200,"data":{"sealed":{"nonce":"n","ciphertext":"c"}}})");
    } else {
        result.status_code = 404;
        result.body = R"({"code":404})";
    }
    return true;
}

// SRP has its own vectors in this suite; here a session only needs to reach the save step.
struct TrustSetupSession::SrpState {};

std::unique_ptr<TrustSetupSession> TrustSetupSession::Create(const TrustSetupBytes& seen_spki,
                                                             std::string, TrustSetupBytes) {
    std::unique_ptr<TrustSetupSession> session(new TrustSetupSession());
    session->code_ = "123456";
    session->seen_spki_ = seen_spki;
    return session;
}

TrustSetupSession::~TrustSetupSession() = default;

std::string TrustSetupSession::RequestObjectJson() const { return R"({"srp":true})"; }

TrustSetupAnswerResult TrustSetupSession::Answer(const std::string&, const std::string&,
                                                 const TrustSetupChallenge&, const std::string&,
                                                 std::string& trust_body_json) {
    trust_body_json = R"({"srpM2":"ok"})";
    return TrustSetupAnswerResult::kAccepted;
}

bool TrustSetupSession::OpenResponse(const std::string&, const TrustSetupSealed&,
                                     ServerTrust& trust, std::string& request_token,
                                     std::string&) const {
    trust.server_id = std::string(64, '1');
    trust.tls_name = "rodak-host.local";
    request_token = "rotated-token";
    return true;
}

const char* TrustSetupAbortReason(TrustSetupAnswerResult) { return "host"; }

bool DecodeTrustSetupBase64(const std::string& text, size_t min_bytes, size_t,
                            TrustSetupBytes& out) {
    out.assign(min_bytes, 1);
    return !text.empty();
}

CameraSignalDiagnostics::~CameraSignalDiagnostics() = default;

CameraService::CameraService(FileService*, JpegEncodeGate*) {}
CameraService::~CameraService() = default;
bool CameraService::IsAvailable() const { return true; }
CameraState CameraService::GetState() const { return {}; }
bool CameraService::StartPreview(PreviewOwner, int, int) { return true; }
void CameraService::StopPreview(PreviewOwner) {}
std::string CameraService::last_error() const { return {}; }
bool CameraService::GetLatestFrame(CameraFrame& frame) {
    frame.width = 4;
    frame.height = 4;
    frame.stride = 8;
    frame.rgb565.assign(32, 0);
    frame.sequence = 1;
    return true;
}

bool AudioFocusService::RequestFocus(const AudioFocusRequest&, uint32_t&) { return false; }
bool AudioFocusService::ReleaseFocus(uint32_t) { return true; }

SetupQrServerTrust DeviceSetupQrProvisioningStore::ServerTrust() {
    work_host::RecordCall("ServerTrust");
    return SetupQrServerTrust::kNone;
}

bool DeviceSetupQrProvisioningStore::LoadWifi(std::string&, std::string&) {
    work_host::RecordCall("LoadWifi");
    return false;
}

bool DeviceSetupQrProvisioningStore::SaveWifi(const std::string&, const std::string&) {
    work_host::RecordCall("SaveWifi");
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().store_writes;
    return !State().save_wifi_fails;
}

bool DeviceSetupQrProvisioningStore::ClearWifi() {
    work_host::RecordCall("ClearWifi");
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().store_writes;
    return true;
}

bool DeviceSetupQrProvisioningStore::SetTransactionPending(bool) {
    work_host::RecordCall("SetTransactionPending");
    std::lock_guard<std::mutex> lock(State().mutex);
    ++State().store_writes;
    return true;
}

ProvisioningUrlSaveResult DeviceSetupQrProvisioningStore::SaveBootstrapUrl(const std::string& url) {
    work_host::RecordCall("SaveBootstrapUrl");
    std::lock_guard<std::mutex> lock(State().mutex);
    if (url == State().provisioning_url) return ProvisioningUrlSaveResult::kUnchanged;
    ++State().store_writes;
    return ProvisioningUrlSaveResult::kSaved;
}

}  // namespace rodakos

struct quirc_code {};
struct quirc_data {};

namespace rodakos {

SetupQrDecoder::SetupQrDecoder() = default;
SetupQrDecoder::~SetupQrDecoder() = default;

bool SetupQrDecoder::DecodeRgb565(const uint8_t*, int, int, int, std::string& payload) {
    std::lock_guard<std::mutex> lock(State().mutex);
    payload = State().qr_text;
    return !payload.empty();
}

}  // namespace rodakos
