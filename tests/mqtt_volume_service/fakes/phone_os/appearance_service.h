#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
namespace rodakos {
class AppearanceService {
public:
    unsigned desired_calls = 0;
    void SetStatePublisher(std::function<void()> publisher) {
        std::lock_guard<std::mutex> lock(mutex_);
        state_publisher_ = std::move(publisher);
    }
    bool IsBusy() const { return busy.load(); }
    void OnNetworkReady() { ++network_ready; }
    void ApplyDesiredJson(const char* encoded) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_desired_ = encoded;
        ++desired_calls;
    }
    std::string ReportedJson() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return reported_;
    }

    std::atomic<bool> busy{false};
    std::atomic<unsigned> network_ready{0};
    bool HasStatePublisher() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<bool>(state_publisher_);
    }
    void NotifyStateChanged() {
        std::function<void()> publisher;
        { std::lock_guard<std::mutex> lock(mutex_); publisher = state_publisher_; }
        if (publisher) publisher();
    }
    void SetReported(const std::string& reported) {
        std::lock_guard<std::mutex> lock(mutex_);
        reported_ = reported;
    }
    std::string LastDesired() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_desired_;
    }
    unsigned DesiredCalls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return desired_calls;
    }

private:
    mutable std::mutex mutex_;
    std::function<void()> state_publisher_;
    std::string reported_ = "{}";
    std::string last_desired_;
};
}
