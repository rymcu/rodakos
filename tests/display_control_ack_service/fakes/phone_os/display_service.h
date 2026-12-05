#pragma once
#include "host_runtime.h"
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rodakos {
class DisplayService {
public:
    using JpegFrameCallback = std::function<void(std::vector<uint8_t>&&, uint32_t, int64_t)>;
    bool capture_allowed = true;
    bool jpeg_allowed = true;
    bool capture_running = false;
    bool jpeg_running = false;
    // Test seams on the emitting thread, outside this lock, while the callback counts as in
    // flight; StopJpegStream therefore cannot return across them. Set them only while no
    // EmitJpeg is running.
    std::function<void()> before_callback;
    std::function<void()> after_callback;
    bool StartCapture(int, int) { capture_running = capture_allowed; return capture_allowed; }
    void StopCapture() { capture_running = false; }
    bool StartJpegStream(uint8_t, JpegFrameCallback callback) {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        jpeg_running = jpeg_allowed;
        if (jpeg_running) jpeg_callback_ = std::make_shared<JpegFrameCallback>(std::move(callback));
        return jpeg_allowed;
    }
    // Like the production worker, the callback runs outside this service's lock; Stop returns
    // only after every admitted callback has returned, matching its worker retirement join.
    void StopJpegStream() {
        rodakos_test::display_host::NotifyCleanupEntry();
        std::shared_ptr<JpegFrameCallback> released;
        std::unique_lock<std::mutex> lock(callback_mutex_);
        jpeg_running = false;
        released = std::move(jpeg_callback_);
        callbacks_idle_.wait(lock, [this] { return callbacks_in_flight_ == 0; });
        lock.unlock();
    }
    bool EmitJpeg(std::vector<uint8_t>&& jpeg, uint32_t sequence, int64_t timestamp_us) {
        std::shared_ptr<JpegFrameCallback> callback;
        {
            std::lock_guard<std::mutex> lock(callback_mutex_);
            if (!jpeg_running || !jpeg_callback_) return false;
            callback = jpeg_callback_;
            ++callbacks_in_flight_;
        }
        if (before_callback) before_callback();
        (*callback)(std::move(jpeg), sequence, timestamp_us);
        if (after_callback) after_callback();
        callback.reset();
        std::lock_guard<std::mutex> lock(callback_mutex_);
        if (--callbacks_in_flight_ == 0) callbacks_idle_.notify_all();
        return true;
    }
    std::string last_error() const { return "host display rejected"; }
private:
    std::mutex callback_mutex_;
    std::condition_variable callbacks_idle_;
    size_t callbacks_in_flight_ = 0;
    std::shared_ptr<JpegFrameCallback> jpeg_callback_;
};
}
