#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
namespace rodakos {
class OtaUpdateService {
public:
    void SetProgressPublisher(std::function<bool(const std::string&, bool)> value) {
        std::lock_guard<std::mutex> lock(mutex_);
        publisher = std::move(value);
    }
    void HandleNotification(const std::string& payload) {
        std::lock_guard<std::mutex> lock(mutex_);
        notifications_.push_back(payload);
    }
    void OnNetworkReady() { ++network_ready; }
    std::vector<std::string> Notifications() {
        std::lock_guard<std::mutex> lock(mutex_);
        return notifications_;
    }
    bool HasPublisher() {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<bool>(publisher);
    }
    std::atomic<unsigned> network_ready{0};
    bool EmitProgress(const std::string& payload, bool reliable) {
        std::function<bool(const std::string&, bool)> current;
        { std::lock_guard<std::mutex> lock(mutex_); current = publisher; }
        return current && current(payload, reliable);
    }
private:
    std::mutex mutex_;
    std::function<bool(const std::string&, bool)> publisher;
    std::vector<std::string> notifications_;
};
}
