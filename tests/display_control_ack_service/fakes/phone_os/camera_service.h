#pragma once
#include "host_runtime.h"
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace rodakos {
class CameraService {
public:
    enum class PreviewOwner { kRemote };
    using JpegFrameCallback = std::function<void(std::vector<uint8_t>&&, uint32_t, int64_t)>;
    bool preview_allowed = true;
    bool jpeg_allowed = true;
    bool preview_running = false;
    bool jpeg_running = false;
    bool StartPreview(PreviewOwner, int, int) {
        preview_running = preview_allowed;
        return preview_allowed;
    }
    void StopPreview(PreviewOwner) { preview_running = false; }
    bool StartJpegStream(uint8_t, JpegFrameCallback callback) {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        jpeg_running = jpeg_allowed;
        if (jpeg_running) jpeg_callback_ = std::move(callback);
        return jpeg_allowed;
    }
    void StopJpegStream() {
        rodakos_test::display_host::NotifyCleanupEntry();
        std::lock_guard<std::mutex> lock(callback_mutex_);
        jpeg_running = false;
        jpeg_callback_ = {};
    }
    // Set before the Start that calls last_error; runs on that Start's thread.
    std::function<void()> before_last_error;
    std::string last_error() const {
        if (before_last_error) before_last_error();
        return "host camera rejected";
    }
    // Delivers one frame through the registered callback, outside this fake's lock.
    bool EmitJpeg(std::vector<uint8_t> jpeg) {
        JpegFrameCallback callback;
        {
            std::lock_guard<std::mutex> lock(callback_mutex_);
            if (!jpeg_running || !jpeg_callback_) return false;
            callback = jpeg_callback_;
        }
        callback(std::move(jpeg), 1, 0);
        return true;
    }
private:
    std::mutex callback_mutex_;
    JpegFrameCallback jpeg_callback_;
};
}  // namespace rodakos
