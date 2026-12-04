#include "phone_os/device_cloud_http.h"

#include "phone_os/resource_failure_injection.h"
#include "phone_os/server_trust_transport.h"

#include <esp_err.h>
#include <esp_timer.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

namespace rodakos {
namespace {

constexpr int kProvisioningTimeoutMs = 10000;

std::string Lowercase(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

bool IsExplicitAiotUrl(const std::string& url) {
    return url.size() >= std::strlen(kCloudAiotBootstrapPath) &&
           url.ends_with(kCloudAiotBootstrapPath);
}

// Owns one HTTP client so that every exit, including an exception from body work after the
// status is known, releases it exactly once and in the existing close-then-cleanup order.
class HttpClientOwner {
public:
    explicit HttpClientOwner(esp_http_client_handle_t client) : client_(client) {}
    ~HttpClientOwner() { Finish(open_); }
    HttpClientOwner(const HttpClientOwner&) = delete;
    HttpClientOwner& operator=(const HttpClientOwner&) = delete;

    esp_http_client_handle_t get() const { return client_; }
    void MarkOpen() { open_ = true; }
    void Finish(bool close) {
        if (client_ == nullptr) return;
        if (close) esp_http_client_close(client_);
        esp_http_client_cleanup(client_);
        client_ = nullptr;
    }

private:
    esp_http_client_handle_t client_;
    bool open_ = false;
};

}  // namespace

std::string CloudUrlOrigin(const std::string& url) {
    const size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) {
        return {};
    }
    const size_t path_start = url.find('/', scheme_end + 3);
    return path_start == std::string::npos ? url : url.substr(0, path_start);
}

std::string CloudUrlHost(const std::string& origin) {
    const size_t scheme_end = origin.find("://");
    const size_t host_start = scheme_end == std::string::npos ? 0 : scheme_end + 3;
    if (host_start >= origin.size()) {
        return {};
    }
    if (origin[host_start] == '[') {
        const size_t closing = origin.find(']', host_start + 1);
        return closing == std::string::npos ? std::string() :
               origin.substr(host_start + 1, closing - host_start - 1);
    }
    const size_t host_end = origin.find(':', host_start);
    return origin.substr(host_start, host_end == std::string::npos ? std::string::npos
                                                                   : host_end - host_start);
}

std::string ResolveCloudApiUrl(const std::string& configured_url, const char* path) {
    if (configured_url.rfind("http://", 0) != 0 &&
        configured_url.rfind("https://", 0) != 0) {
        return {};
    }
    const std::string origin = CloudUrlOrigin(configured_url);
    return origin.empty() ? std::string() : origin + path;
}

std::string ResolveCloudAiotBootstrapUrl(const std::string& configured_url) {
    if (IsExplicitAiotUrl(configured_url)) {
        return configured_url;
    }
    return ResolveCloudApiUrl(configured_url, kCloudAiotBootstrapPath);
}

bool IsForbiddenLegacyProvisioningHost(const std::string& url) {
    const std::string host = Lowercase(CloudUrlHost(CloudUrlOrigin(url)));
    return host == "tenclass.net" ||
           (host.size() > std::string(".tenclass.net").size() &&
            host.ends_with(".tenclass.net"));
}

bool PerformCloudHttpRequest(const DeviceCloudConfig& cloud, const std::string& url,
                             esp_http_client_method_t method,
                             const std::string& body,
                             const std::string& bearer_token,
                             size_t max_response_bytes,
                             CloudHttpResponse& output,
                             std::string& error,
                             const std::function<bool()>& can_continue,
                             int64_t deadline_ms,
                             const CloudResponseCodeObserver* status_observer) {
    if (can_continue && !can_continue()) {
        output.failure = CloudDiagnosticCode::kCancelled;
        error = "AIoT HTTP request cancelled";
        return false;
    }
    if (url.empty()) {
        output.failure = CloudDiagnosticCode::kUnconfigured;
        error = "AIoT endpoint URL is empty";
        return false;
    }

    esp_http_client_config_t http_config = {};
    http_config.url = url.c_str();
    http_config.method = method;
    http_config.timeout_ms = kProvisioningTimeoutMs;
    http_config.buffer_size = 1024;
    http_config.buffer_size_tx = 1024;
    http_config.user_agent = "RodakOS/aiot";
    std::string connect_url;
    if (!ConfigureServerTrustHttp(cloud, url, http_config, &connect_url)) {
        output.failure = CloudDiagnosticCode::kTrustUnavailable;
        error = "AIoT destination does not match the installed server trust";
        return false;
    }

    HttpClientOwner owner(esp_http_client_init(&http_config));
    const esp_http_client_handle_t client = owner.get();
    if (client == nullptr) {
        output.failure = CloudDiagnosticCode::kRefreshFailed;
        error = "Failed to create AIoT HTTP client";
        return false;
    }
    if (!ConfigureServerTrustHttpHost(cloud, url, client)) {
        output.failure = CloudDiagnosticCode::kTrustUnavailable;
        owner.Finish(false);
        error = "Cannot configure AIoT logical HTTP host";
        return false;
    }
    const auto cancelled = [&]() {
        const int64_t remaining_ms = deadline_ms - esp_timer_get_time() / 1000;
        if ((!can_continue || can_continue()) && (deadline_ms == 0 || remaining_ms > 0)) {
            if (deadline_ms != 0) {
                esp_http_client_set_timeout_ms(
                    client, static_cast<int>(std::min<int64_t>(
                        kProvisioningTimeoutMs, remaining_ms)));
            }
            return false;
        }
        error = "AIoT HTTP request cancelled";
        output.failure = CloudDiagnosticCode::kCancelled;
        owner.Finish(true);
        return true;
    };
    if (cancelled()) {
        return false;
    }

    esp_http_client_set_header(client, "Accept", "application/json");
    if (method == HTTP_METHOD_POST) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
    }
    if (!bearer_token.empty()) {
        const std::string authorization =
            bearer_token.rfind("Bearer ", 0) == 0 ? bearer_token : "Bearer " + bearer_token;
        esp_http_client_set_header(client, "Authorization", authorization.c_str());
    }

#ifdef RODAKOS_RELEASE_TESTS
    // Release test: one TLS connect failure on the next bootstrap/token/pairing request.
    const esp_err_t open_result = FailResource(ResourceFailure::kCloudTls)
        ? ESP_ERR_HTTP_CONNECT : esp_http_client_open(client, body.size());
#else
    const esp_err_t open_result = esp_http_client_open(client, body.size());
#endif
    if (open_result != ESP_OK) {
        error = std::string("AIoT HTTP open failed: ") + esp_err_to_name(open_result);
        owner.Finish(false);
        return false;
    }
    owner.MarkOpen();
    if (cancelled()) {
        return false;
    }

    if (!body.empty()) {
        const int written = esp_http_client_write(client, body.c_str(), body.size());
        if (written != static_cast<int>(body.size())) {
            error = written < 0 ? "AIoT HTTP request write failed"
                                : "AIoT HTTP request write incomplete";
            owner.Finish(true);
            return false;
        }
    }
    if (cancelled()) {
        return false;
    }

    if (esp_http_client_fetch_headers(client) < 0) {
        error = "AIoT HTTP response headers failed";
        owner.Finish(true);
        return false;
    }
    if (cancelled()) {
        return false;
    }

    output.status_code = esp_http_client_get_status_code(client);
    // A definitive status must not wait on the body buffer, the read, the size limit or a
    // later cancellation, any of which can still fail this request.
    if (status_observer != nullptr) {
        status_observer->observe(status_observer->context, output.status_code);
    }
    std::vector<char> response(max_response_bytes + 1, '\0');
    int read_len = 0;
    if (deadline_ms == 0) {
        read_len = esp_http_client_read_response(client, response.data(), max_response_bytes);
    } else {
        while (read_len < static_cast<int>(max_response_bytes)) {
            if (cancelled()) {
                return false;
            }
            const int received = esp_http_client_read(
                client, response.data() + read_len,
                static_cast<int>(max_response_bytes) - read_len);
            if (received < 0) {
                read_len = -1;
                break;
            }
            if (received == 0) {
                break;
            }
            read_len += received;
        }
    }
    owner.Finish(true);
    if (can_continue && !can_continue()) {
        error = "AIoT HTTP request cancelled";
        output.failure = CloudDiagnosticCode::kCancelled;
        return false;
    }
    if (read_len < 0) {
        error = "AIoT HTTP response read failed";
        return false;
    }
    output.body.assign(response.data(), static_cast<size_t>(read_len));
    if (read_len == static_cast<int>(max_response_bytes)) {
        error = "AIoT HTTP response is too large";
        output.failure = CloudDiagnosticCode::kRefreshFailed;
        return false;
    }
    return true;
}

}  // namespace rodakos
