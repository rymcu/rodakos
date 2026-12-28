#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lvgl.h>

#include "phone_os/task-retirement.h"

namespace rodakos {

class JpegEncodeGate;

struct DisplayFrame {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> rgb565;
    int64_t timestamp_us = 0;
    uint32_t sequence = 0;
};

class DisplayService {
public:
    using JpegFrameCallback =
        std::function<void(std::vector<uint8_t>&&, uint32_t sequence, int64_t timestamp_us)>;

    explicit DisplayService(lv_display_t* display, JpegEncodeGate* jpeg_encode_gate = nullptr);
    ~DisplayService();

    DisplayService(const DisplayService&) = delete;
    DisplayService& operator=(const DisplayService&) = delete;

    bool Attach();
#ifdef RODAKOS_RELEASE_TESTS
    enum class CaptureOwner { kStream, kSerialMirror };
    bool StartCapture(int width = 320, int height = 240, CaptureOwner owner = CaptureOwner::kStream);
    void StopCapture(CaptureOwner owner = CaptureOwner::kStream);
#else
    bool StartCapture(int width = 320, int height = 240);
    void StopCapture();
#endif
    bool GetLatestFrame(DisplayFrame& frame);
    bool CaptureJpeg(std::vector<uint8_t>& jpeg);
    bool StartJpegStream(uint8_t fps, JpegFrameCallback callback);
    void StopJpegStream();
    bool IsRunning() const;
    // Lock-free, for the LVGL task: true from before the first captured frame until capture
    // stops. Shell overlays poll it to hide private text; taking mutex_ there would invert the
    // LVGL-lock order of StartCapture.
    bool IsCapturePublishing() const { return capture_publishing_.load(std::memory_order_acquire); }
    // Called on the LVGL task, before the first full frame is captured, so private text can be
    // hidden in that same frame. The hook must not take locks.
    void SetBeforeFirstFrameHook(void (*hook)(void*), void* user_data) {
        before_first_frame_hook_ = hook;
        before_first_frame_user_data_ = user_data;
    }
    std::string last_error() const;
    lv_display_t* display() const { return display_; }

private:
    struct EncodeMetrics;
    struct RefreshSlot {
        DisplayService* service = nullptr;
        uint32_t generation = 0;
    };
    enum class EncodeStatus { kEncoded, kFailed, kSkipped };

    static void RefreshDisplayForCapture(void* user_data);
    static void OnDisplayEvent(lv_event_t* event);
    static void JpegStreamTaskEntry(void* arg);
    void RunBeforeFirstFrame();
    bool PrepareInitialCaptureRefresh(uint32_t generation);
    void AttachWithLvglLock();
    void DetachWithLvglLock();
    void HandleDisplayEvent(lv_event_t* event);
    void JpegStreamTask();
    bool EncodeJpeg(const uint8_t* input, size_t input_size, int width, int height,
                    std::vector<uint8_t>& jpeg, EncodeMetrics* metrics);
    EncodeStatus EncodeLatestJpeg(uint32_t previous_sequence, std::vector<uint8_t>& jpeg,
                                  uint32_t& sequence, int64_t& timestamp_us, EncodeMetrics* metrics,
                                  const char*& error);
    void SetError(const char* error);

    lv_display_t* display_ = nullptr;
    JpegEncodeGate* const jpeg_encode_gate_;
    bool event_attached_ = false;
    mutable std::mutex lifecycle_mutex_;
    SemaphoreHandle_t mutex_ = nullptr;
    TaskRetirementOwner task_retirement_owner_;
    TaskRetirementTicket jpeg_stream_retirement_;
    TaskHandle_t jpeg_stream_task_ = nullptr;
    // 完整 LVGL 帧发布后立即唤醒 JPEG worker。按目标 FPS 轮询最多会增加一
    // 个帧间隔的延迟，页面切换后容易短暂显示旧桌面。
    SemaphoreHandle_t frame_ready_semaphore_ = nullptr;
    bool jpeg_stream_task_ready_ = false;
    bool closing_ = false;
    bool capture_running_ = false;
#ifdef RODAKOS_RELEASE_TESTS
    CaptureOwner capture_owner_ = CaptureOwner::kStream;
#endif
    // Becomes true only on the LVGL task after the current generation's before-first-frame
    // privacy hook completes; ordinary flushes before that barrier cannot copy or publish pixels.
    bool first_frame_ready_ = false;
    bool frame_pending_ = false;
    uint32_t capture_generation_ = 0;
    std::array<RefreshSlot, 8> refresh_slots_{};
    size_t next_refresh_slot_ = 0;
    bool jpeg_stream_running_ = false;
    bool jpeg_stream_stop_requested_ = false;
    uint8_t jpeg_stream_fps_ = 0;
    std::shared_ptr<JpegFrameCallback> jpeg_stream_callback_;
    int width_ = 0;
    int height_ = 0;
    std::vector<uint8_t> mirror_rgb565_;
    DisplayFrame latest_frame_;
    bool has_frame_ = false;
    uint32_t frame_count_ = 0;
    // 错误路径也可能没有可用堆空间；这里只保留静态诊断文本。
    const char* last_error_ = "";
    std::atomic<bool> capture_publishing_{false};
    void (*before_first_frame_hook_)(void*) = nullptr;
    void* before_first_frame_user_data_ = nullptr;
};

}  // namespace rodakos
