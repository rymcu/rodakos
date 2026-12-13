#include "phone_os/resource_failure_injection.h"
#include "phone_os/camera_service.h"
#include "phone_os/camera-teardown-diagnostics.h"
#include "phone_os/jpeg_encode_gate.h"
#include "phone_os/screen_jpeg_allocation.h"

#include "rodakos_adapters/file_service.h"

#include "sdkconfig.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <inttypes.h>
#include <memory>
#include <new>
#include <utility>

#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_jpeg_enc.h>
#include <esp_log.h>
#include <esp_log_level.h>
#include <esp_timer.h>

#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
#include <esp_video_ioctl.h>
#include <fcntl.h>
#include <linux/v4l2-controls.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace rodakos {
namespace {
constexpr const char* TAG = "CameraService";
constexpr const char* kPhotoDir = "/photos";
constexpr int kBufferCount = 2;
constexpr uint32_t kPreviewTaskStackSize = 4096;
constexpr int64_t kFirstFrameTimeoutUs = 3000000;
constexpr int kMaxConsecutiveDequeueFailures = 10;
constexpr suseconds_t kDequeueTimeoutUs = 200000;
constexpr uint8_t kJpegQuality = 82;
constexpr size_t kJpegOutputCapacity = 96 * 1024;
constexpr int64_t kMinValidUnixTime = 1700000000;
constexpr int kMaxPhotoNameSuffix = 9999;
constexpr const char* kGpioLogTag = "gpio";
// Keep this fallback inside libstdc++'s small-string storage.
constexpr const char* kAllocationError = "Camera OOM";
// Orientation is always written explicitly when a stream opens. The GC0308 320x240 register
// table from esp_cam_sensor sets CISCTL_MODE1 (0x14) to 0x11, which turns the sensor mirror ON
// and made the image left-right reversed. RodakOS writes mirror OFF by default (see
// CameraService::horizontal_mirror_), which fixes the preview, photos, the JPEG stream and QR
// scanning together, at no CPU cost.

class SemaphoreLock {
public:
    explicit SemaphoreLock(SemaphoreHandle_t mutex) : mutex_(mutex) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
    ~SemaphoreLock() { xSemaphoreGive(mutex_); }
    SemaphoreLock(const SemaphoreLock&) = delete;
    SemaphoreLock& operator=(const SemaphoreLock&) = delete;
private:
    SemaphoreHandle_t mutex_;
};

struct HeapDeleter {
    void operator()(uint8_t* pointer) const { heap_caps_free(pointer); }
};
struct EncoderDeleter {
    void operator()(void* encoder) const { jpeg_enc_close(encoder); }
};
using HeapBuffer = std::unique_ptr<uint8_t, HeapDeleter>;
using Encoder = std::unique_ptr<void, EncoderDeleter>;


const char* ErrnoName() {
    return std::strerror(errno);
}

void LogPreviewTaskCreateFailure() {
    ESP_LOGW(TAG,
             "Failed to start camera preview task: internal_free=%u internal_largest=%u "
             "spiram_free=%u spiram_largest=%u",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
}

std::string JoinPath(const char* dir, const char* name) {
    std::string path = dir != nullptr ? dir : "";
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path += name != nullptr ? name : "";
    return path;
}

bool CopyRgb565LeToRgb888(const CameraFrame& frame, uint8_t* rgb888, size_t rgb888_size) {
    const int packed_stride = frame.width * 2;
    const size_t source_size = static_cast<size_t>(frame.stride) * frame.height;
    if (frame.width <= 0 || frame.height <= 0 || frame.stride < packed_stride ||
        frame.rgb565.size() < source_size || rgb888 == nullptr) {
        return false;
    }

    const size_t pixel_count = static_cast<size_t>(frame.width) * frame.height;
    if (rgb888_size < pixel_count * 3) {
        return false;
    }

    for (int y = 0; y < frame.height; ++y) {
        const auto* row = frame.rgb565.data() + static_cast<size_t>(y) * frame.stride;
        for (int x = 0; x < frame.width; ++x) {
            const size_t source_offset = static_cast<size_t>(x) * 2;
            const size_t output_offset =
                (static_cast<size_t>(y) * frame.width + static_cast<size_t>(x)) * 3;
            const uint16_t pixel = static_cast<uint16_t>(row[source_offset]) |
                                   (static_cast<uint16_t>(row[source_offset + 1]) << 8);
            const uint8_t r5 = static_cast<uint8_t>((pixel >> 11) & 0x1f);
            const uint8_t g6 = static_cast<uint8_t>((pixel >> 5) & 0x3f);
            const uint8_t b5 = static_cast<uint8_t>(pixel & 0x1f);

            rgb888[output_offset] = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            rgb888[output_offset + 1] = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
            rgb888[output_offset + 2] = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
        }
    }
    return true;
}

void RotateRgb565Frame180(CameraFrame& frame) {
    const int row_bytes = frame.width * 2;
    const size_t frame_size = static_cast<size_t>(frame.stride) * frame.height;
    if (frame.width <= 0 || frame.height <= 0 || frame.stride < row_bytes ||
        frame.rgb565.size() < frame_size) {
        return;
    }

    if (frame.stride == row_bytes) {
        const size_t pixel_count = static_cast<size_t>(frame.width) * frame.height;
        for (size_t i = 0, j = pixel_count - 1; i < j; ++i, --j) {
            std::swap(frame.rgb565[i * 2], frame.rgb565[j * 2]);
            std::swap(frame.rgb565[i * 2 + 1], frame.rgb565[j * 2 + 1]);
        }
        return;
    }

    for (int y = 0; y < frame.height / 2; ++y) {
        auto* top = frame.rgb565.data() + static_cast<size_t>(y) * frame.stride;
        auto* bottom = frame.rgb565.data() + static_cast<size_t>(frame.height - 1 - y) * frame.stride;
        for (int x = 0; x < frame.width; ++x) {
            const size_t left_offset = static_cast<size_t>(x) * 2;
            const size_t right_offset = static_cast<size_t>(frame.width - 1 - x) * 2;
            std::swap(top[left_offset], bottom[right_offset]);
            std::swap(top[left_offset + 1], bottom[right_offset + 1]);
        }
    }
    if ((frame.height % 2) != 0) {
        auto* mid = frame.rgb565.data() + static_cast<size_t>(frame.height / 2) * frame.stride;
        for (int x = 0, rx = frame.width - 1; x < rx; ++x, --rx) {
            const size_t left_offset = static_cast<size_t>(x) * 2;
            const size_t right_offset = static_cast<size_t>(rx) * 2;
            std::swap(mid[left_offset], mid[right_offset]);
            std::swap(mid[left_offset + 1], mid[right_offset + 1]);
        }
    }
}

uint8_t* AllocAlignedJpegInput(size_t size) {
    auto* buffer = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buffer == nullptr) {
        buffer = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, size, MALLOC_CAP_8BIT));
    }
    return buffer;
}

#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
int StreamOnSuppressingBenignGpioIsrLog(int fd, int* type) {
    // The DVP driver intentionally ignores gpio_install_isr_service() when another device installed it first.
    const esp_log_level_t previous_level = esp_log_level_get(kGpioLogTag);
    esp_log_level_set(kGpioLogTag, ESP_LOG_NONE);
    const int ret = ioctl(fd, VIDIOC_STREAMON, type);
    esp_log_level_set(kGpioLogTag, previous_level);
    return ret;
}

void CopyRgb565Frame(const uint8_t* src, size_t src_size, int stride, int height,
                     uint32_t pixelformat, std::vector<uint8_t>& dst) {
    const size_t frame_size = static_cast<size_t>(stride) * height;
    if (src == nullptr || src_size < frame_size || stride <= 0 || height <= 0) {
        dst.clear();
        return;
    }

    dst.resize(frame_size);
    if (pixelformat != V4L2_PIX_FMT_RGB565X) {
        std::memcpy(dst.data(), src, frame_size);
        return;
    }

    for (size_t i = 0; i + 1 < frame_size; i += 2) {
        dst[i] = src[i + 1];
        dst[i + 1] = src[i];
    }
}

const char* PixelFormatName(uint32_t pixelformat) {
    switch (pixelformat) {
        case V4L2_PIX_FMT_RGB565:
            return "RGB565";
        case V4L2_PIX_FMT_RGB565X:
            return "RGB565X";
        default:
            return "unknown";
    }
}

bool SensorRegisterIoctl(int fd, unsigned long request, uint32_t command,
                         esp_cam_sensor_reg_val_t& sensor_register) {
    v4l2_ext_control control = {};
    control.id = command;
    control.size = sizeof(sensor_register);
    control.p_u8 = reinterpret_cast<uint8_t*>(&sensor_register);

    v4l2_ext_controls controls = {};
    controls.ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL;
    controls.count = 1;
    controls.controls = &control;
    return ioctl(fd, request, &controls) == 0;
}

bool SelectSensorRegisterPage(int fd, uint8_t page) {
    esp_cam_sensor_reg_val_t sensor_register = {};
    sensor_register.regaddr = 0xfe;
    sensor_register.value = page;
    return SensorRegisterIoctl(fd, VIDIOC_S_EXT_CTRLS, ESP_CAM_SENSOR_IOC_S_REG,
                               sensor_register);
}

bool ReadSensorRegister(int fd, uint8_t address, uint8_t& value) {
    esp_cam_sensor_reg_val_t sensor_register = {};
    sensor_register.regaddr = address;
    if (!SensorRegisterIoctl(fd, VIDIOC_G_EXT_CTRLS, ESP_CAM_SENSOR_IOC_G_REG,
                             sensor_register)) {
        return false;
    }
    value = static_cast<uint8_t>(sensor_register.value);
    return true;
}

bool WriteSensorRegister(int fd, uint8_t address, uint8_t value) {
    esp_cam_sensor_reg_val_t sensor_register = {};
    sensor_register.regaddr = address;
    sensor_register.value = value;
    return SensorRegisterIoctl(fd, VIDIOC_S_EXT_CTRLS, ESP_CAM_SENSOR_IOC_S_REG,
                               sensor_register);
}

// GC0308 page 0 register 0x14 (CISCTL_MODE1): bit 0 mirrors left-right, bit 1 flips vertically.
constexpr uint8_t kGc0308ModeRegister = 0x14;
constexpr uint8_t kGc0308MirrorBit = 0x01;
constexpr uint8_t kGc0308FlipBit = 0x02;

#ifdef RODAKOS_CAMERA_SENSOR_DIAGNOSTICS
constexpr std::array<uint8_t, 26> kGc0308Page0Registers = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x0f, 0x14, 0x1a, 0x20, 0x21, 0x22, 0x24, 0x25,
    0x2e, 0x50, 0x70, 0xb1, 0xb2, 0xb3, 0xb6, 0xd0, 0xd2, 0xd3, 0xf2, 0xf7, 0xf8
};
constexpr std::array<uint8_t, 31> kGc0308Page1Registers = {
    0x02, 0x04, 0x05, 0x06, 0x08, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
    0x19, 0x1a, 0x32, 0x35, 0x36, 0x37, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x62, 0x63, 0x64, 0x65, 0x66
};

template <size_t N>
void LogGc0308RegisterPage(int fd, const char* phase, uint8_t page,
                           const std::array<uint8_t, N>& addresses) {
    std::array<char, 256> values = {};
    size_t used = 0;
    unsigned failures = 0;

    if (!SelectSensorRegisterPage(fd, page)) {
        ++failures;
    } else {
        for (const uint8_t address : addresses) {
            uint8_t value = 0;
            if (!ReadSensorRegister(fd, address, value)) {
                ++failures;
                continue;
            }
            const int written = std::snprintf(values.data() + used, values.size() - used,
                                              "%02x=%02x ", address, value);
            if (written <= 0 || static_cast<size_t>(written) >= values.size() - used) {
                ++failures;
                break;
            }
            used += static_cast<size_t>(written);
        }
    }

    ESP_LOGW(TAG,
             "RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE camera_sensor_registers=1 "
             "phase=%s page=%u values=%s failures=%u",
             phase, static_cast<unsigned>(page), values.data(), failures);
}

void LogGc0308RegisterSnapshot(int fd, const char* phase) {
    LogGc0308RegisterPage(fd, phase, 0, kGc0308Page0Registers);
    LogGc0308RegisterPage(fd, phase, 1, kGc0308Page1Registers);
    if (!SelectSensorRegisterPage(fd, 0)) {
        ESP_LOGW(TAG, "GC0308 register diagnostics failed to restore page 0: phase=%s", phase);
    }
}
#endif
#endif

}  // namespace

const char* CameraCaptureFailureStageName(CameraCaptureFailureStage stage) {
    switch (stage) {
        case CameraCaptureFailureStage::kNone: return "none";
        case CameraCaptureFailureStage::kServiceUnavailable: return "service_unavailable";
        case CameraCaptureFailureStage::kNoFrame: return "no_frame";
        case CameraCaptureFailureStage::kGateTimeout: return "gate_timeout";
        case CameraCaptureFailureStage::kJpegInputAlloc: return "jpeg_input_alloc";
        case CameraCaptureFailureStage::kJpegEncoderOpen: return "jpeg_encoder_open";
        case CameraCaptureFailureStage::kJpegOutputAlloc: return "jpeg_output_alloc";
        case CameraCaptureFailureStage::kJpegEncodeProcess: return "jpeg_encode_process";
        case CameraCaptureFailureStage::kJpegCompactAlloc: return "jpeg_compact_alloc";
        case CameraCaptureFailureStage::kStorageUnavailable: return "storage_unavailable";
        case CameraCaptureFailureStage::kDirectoryFailed: return "directory_failed";
        case CameraCaptureFailureStage::kPathSelectionFailed: return "path_selection_failed";
        case CameraCaptureFailureStage::kWriteFailed: return "write_failed";
    }
    return "unknown";
}

CameraService::CameraService(FileService* file_service, JpegEncodeGate* jpeg_encode_gate)
    : file_service_(file_service), jpeg_encode_gate_(jpeg_encode_gate) {
    mutex_ = xSemaphoreCreateMutex();
}

CameraService::~CameraService() {
    task_owner_.Close();
    StopJpegStream();
    StopPreview(PreviewOwner::kRemote);
    StopPreview();
    task_owner_.Drain();
    // A JPEG callback can itself capture a photo, so drain those workers before
    // taking this lock. In-flight storage still owns the service state until it returns.
    std::lock_guard<std::mutex> capture_lock(capture_mutex_);
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

bool CameraService::IsAvailable() const {
    return camera_device_.IsConfigured();
}

bool CameraService::StartPreview(PreviewOwner owner, int width, int height) {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (streamoff_retry_required_.load(std::memory_order_acquire)) {
        CloseStream();
        if (streamoff_retry_required_.load(std::memory_order_acquire)) {
            SetError("Camera stream cleanup is still pending");
            return false;
        }
    }
    if (!IsAvailable()) {
        SetError("Camera device is not configured");
        return false;
    }
    if (width <= 0 || height <= 0) {
        SetError("Invalid camera preview dimensions");
        return false;
    }
    if (mutex_ == nullptr) {
        SetError("Camera service mutex is not available");
        return false;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (task_owner_.IsClosed()) {
        xSemaphoreGive(mutex_);
        SetError("Camera service is closing");
        return false;
    }
    bool& lease = PreviewLease(owner);
    if (!preview_running_) {
        // An unexpected task exit invalidates all previously held leases.
        local_preview_lease_ = false;
        remote_preview_lease_ = false;
    }
    if (preview_running_ && stop_requested_) {
        xSemaphoreGive(mutex_);
        SetError("Camera preview is still stopping");
        return false;
    }
    if (lease && preview_running_) {
        const bool dimensions_match = active_width_ == width && active_height_ == height;
        xSemaphoreGive(mutex_);
        if (!dimensions_match) {
            SetError("Camera preview is already running at a different resolution");
            return false;
        }
        return true;
    }
    if (preview_running_) {
        const bool dimensions_match = active_width_ == width && active_height_ == height;
        if (!dimensions_match) {
            xSemaphoreGive(mutex_);
            SetError("Camera preview is already running at a different resolution");
            return false;
        }
        lease = true;
        xSemaphoreGive(mutex_);
        return true;
    }
    stop_requested_ = false;
    has_frame_ = false;
    frame_count_ = 0;
    latest_frame_ = {};
    xSemaphoreGive(mutex_);

    auto ticket = ReserveTaskRetirement(task_owner_, PreviewTaskEntry, this);
    if (!ticket) {
        SetError("Camera task retirement capacity is unavailable");
        return false;
    }
    bool opened = false;
    try {
        opened = OpenStream(width, height);
    } catch (const std::bad_alloc&) {
        SetError(kAllocationError);
    }
    if (!opened) {
        CloseStream();
        CancelTaskRetirement(ticket);
        return false;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    preview_running_ = true;
    lease = true;
    xSemaphoreGive(mutex_);

    TaskHandle_t task_handle = nullptr;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const auto previous_task = preview_task_;
    preview_task_ = ticket;
    const BaseType_t task_ret = FailResource(ResourceFailure::kCameraTask) ? pdFAIL :
        xTaskCreatePinnedToCoreWithCaps(TaskRetirementEntry, "camera_preview", kPreviewTaskStackSize,
                                        TaskRetirementContext(ticket), 3, &task_handle, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (task_ret == pdPASS && task_handle != nullptr) {
        PublishTaskRetirement(ticket, task_handle);
    } else {
        CancelTaskRetirement(ticket);
        preview_task_ = previous_task;
    }
    xSemaphoreGive(mutex_);
    if (task_handle == nullptr) {
        LogPreviewTaskCreateFailure();
        SetError("Failed to start camera preview task");
        xSemaphoreTake(mutex_, portMAX_DELAY);
        preview_running_ = false;
        lease = false;
        xSemaphoreGive(mutex_);
        CloseStream();
        return false;
    }

    ESP_LOGI(TAG, "Camera preview started: %dx%d stride=%d format=%s",
             active_width_, active_height_, active_stride_,
#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
             PixelFormatName(active_pixelformat_)
#else
             "n/a"
#endif
    );
    return true;
}

void CameraService::StopPreview(PreviewOwner owner) {
    ESP_LOGI(TAG, "StopPreview: begin");
    TaskRetirementTicket task;
    bool should_wait = false;
    {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
        if (mutex_ == nullptr) return;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        bool& lease = PreviewLease(owner);
        lease = false;
        task = preview_task_;
        should_wait = bool(task) && !local_preview_lease_ && !remote_preview_lease_;
        if (should_wait && preview_running_) stop_requested_ = true;
        xSemaphoreGive(mutex_);
        if (!should_wait && streamoff_retry_required_.load(std::memory_order_acquire)) {
            // The worker may already have returned after a failed STREAMOFF.
            // Retry the same fd/buffer/device ownership on a later Stop call
            // before allowing the service to be destroyed or reopened.
            CloseStream();
        }
    }
    if (should_wait) ESP_LOGI(TAG, "StopPreview: stop requested");
    if (!should_wait || task.IsCurrentTask()) {
        ESP_LOGI(TAG, "StopPreview: no worker wait");
        return;
    }
    // Neither service lock is held: reentry and a replacement Start can
    // progress while this caller waits for its captured generation only.
    task.Join();
    ESP_LOGI(TAG, "StopPreview: worker stopped");
    if (streamoff_retry_required_.load(std::memory_order_acquire)) {
        CloseStream();
    }
}

bool CameraService::GetLatestFrame(CameraFrame& frame) {
    if (mutex_ == nullptr) {
        return false;
    }
    try {
        SemaphoreLock lock(mutex_);
        if (!has_frame_) {
            last_error_ = "No camera frame is ready yet";
            return false;
        }
        // Failure cannot mutate a snapshot already owned by the caller.
        CameraFrame next = latest_frame_;
        frame = std::move(next);
        return true;
    } catch (const std::bad_alloc&) {
        SetError(kAllocationError);
        return false;
    }
}

FrameCopyStatus CameraService::CopyLatestFrameIfNewer(uint32_t previous_sequence,
                                                      CameraFrame& destination) {
    if (mutex_ == nullptr) return FrameCopyStatus::kUnavailable;

    SemaphoreLock lock(mutex_);
    if (!has_frame_ || latest_frame_.width <= 0 || latest_frame_.height <= 0 ||
        latest_frame_.stride <= 0 || latest_frame_.rgb565.empty()) {
        return FrameCopyStatus::kUnavailable;
    }
    if (latest_frame_.sequence == previous_sequence) return FrameCopyStatus::kUnchanged;

    const size_t size = latest_frame_.rgb565.size();
    try {
        destination.rgb565.resize(size);
    } catch (const std::bad_alloc&) {
        return FrameCopyStatus::kAllocationFailed;
    }
    std::memcpy(destination.rgb565.data(), latest_frame_.rgb565.data(), size);
    destination.width = latest_frame_.width;
    destination.height = latest_frame_.height;
    destination.stride = latest_frame_.stride;
    destination.timestamp_us = latest_frame_.timestamp_us;
    destination.sequence = latest_frame_.sequence;
    return FrameCopyStatus::kUpdated;
}

std::string CameraService::last_error() const {
    if (mutex_ == nullptr) {
        return last_error_;
    }
    try {
        SemaphoreLock lock(mutex_);
        return last_error_;
    } catch (const std::bad_alloc&) {
        return kAllocationError;
    }
}

// Out of line so the final-ELF audit attributes the allocation scope to this function.
[[gnu::noinline]] bool CameraService::CaptureJpeg(std::vector<uint8_t>& jpeg, uint32_t* sequence,
                                                  int64_t* timestamp_us,
                                                  CameraCaptureOutcome* outcome) {
    using Stage = CameraCaptureFailureStage;
    auto fail = [&](Stage stage, int native_error, const char* error) {
        const auto failure = CaptureFailure(stage, native_error, error);
        if (outcome != nullptr) *outcome = failure;
        return false;
    };
    jpeg.clear();
    if (mutex_ == nullptr) {
        return fail(Stage::kServiceUnavailable, 0, "Camera service mutex is not available");
    }
    int width = 0;
    int height = 0;
    bool frame_ready;
    {
        SemaphoreLock lock(mutex_);
        frame_ready = has_frame_ && latest_frame_.width > 0 && latest_frame_.height > 0;
        if (frame_ready) {
            width = latest_frame_.width;
            height = latest_frame_.height;
        }
    }
    if (!frame_ready) {
        return fail(Stage::kNoFrame, 0, "No camera frame is ready yet");
    }

    const size_t rgb888_size = static_cast<size_t>(width) * height * 3;
    HeapBuffer local_input;
    uint8_t* aligned_input = nullptr;
    if (jpeg_encode_gate_ != nullptr && jpeg_encode_gate_->IsHeldByCurrentTask()) {
        aligned_input = jpeg_encode_gate_->AcquireInputBufferForCurrentOwner(rgb888_size);
    } else {
        local_input.reset(AllocAlignedJpegInput(rgb888_size));
        aligned_input = local_input.get();
    }
    if (aligned_input == nullptr) {
        return fail(Stage::kJpegInputAlloc, ENOMEM, "Not enough memory for JPEG input");
    }

    uint32_t captured_sequence = 0;
    int64_t captured_timestamp_us = 0;
    {
        SemaphoreLock lock(mutex_);
        frame_ready = has_frame_ && latest_frame_.width == width && latest_frame_.height == height &&
                      CopyRgb565LeToRgb888(latest_frame_, aligned_input, rgb888_size);
        if (frame_ready) {
            captured_sequence = latest_frame_.sequence;
            captured_timestamp_us = latest_frame_.timestamp_us;
        }
    }
    if (!frame_ready) {
        return fail(Stage::kNoFrame, 0, "Camera frame is incomplete");
    }

    // The encoder's ~10 KiB state would otherwise prefer internal RAM on every frame and
    // starve concurrent TLS/DTLS AES-DMA bounce buffers. Declared before the encoder owner.
    ScreenJpegAllocationScope allocation_scope;
    jpeg_enc_config_t jpeg_cfg = DEFAULT_JPEG_ENC_CONFIG();
    jpeg_cfg.width = width;
    jpeg_cfg.height = height;
    jpeg_cfg.src_type = JPEG_PIXEL_FORMAT_RGB888;
    jpeg_cfg.subsampling = JPEG_SUBSAMPLE_420;
    jpeg_cfg.quality = kJpegQuality;
    jpeg_cfg.task_enable = false;

    jpeg_enc_handle_t encoder = nullptr;
    const auto open_result = jpeg_enc_open(&jpeg_cfg, &encoder);
    Encoder owned_encoder(encoder);
    if (open_result != JPEG_ERR_OK || encoder == nullptr) {
        // esp_new_jpeg also returns JPEG_ERR_FAIL on inner OOM, so use the heap metrics to diagnose it.
        const int native_error = open_result == JPEG_ERR_NO_MEM ? ENOMEM : open_result;
        return fail(Stage::kJpegEncoderOpen, native_error, "Failed to open JPEG encoder");
    }

    HeapBuffer local_encoded;
    uint8_t* encoded = nullptr;
    if (jpeg_encode_gate_ != nullptr && jpeg_encode_gate_->IsHeldByCurrentTask()) {
        encoded = jpeg_encode_gate_->AcquireOutputBufferForCurrentOwner(kJpegOutputCapacity);
    } else {
        local_encoded.reset(AllocAlignedJpegInput(kJpegOutputCapacity));
        encoded = local_encoded.get();
    }
    if (encoded == nullptr) {
        return fail(Stage::kJpegOutputAlloc, ENOMEM, "Not enough memory for JPEG output");
    }
    int out_len = 0;
    const jpeg_error_t enc_ret = jpeg_enc_process(encoder, aligned_input,
                                                  static_cast<int>(rgb888_size),
                                                  encoded,
                                                  static_cast<int>(kJpegOutputCapacity),
                                                  &out_len);
    if (enc_ret != JPEG_ERR_OK || out_len <= 0 ||
        static_cast<size_t>(out_len) > kJpegOutputCapacity) {
        const int native_error = enc_ret == JPEG_ERR_NO_MEM ? ENOMEM : enc_ret;
        return fail(Stage::kJpegEncodeProcess, native_error, "JPEG encode failed");
    }
    owned_encoder.reset();
    local_input.reset();
    try {
        jpeg.assign(encoded, encoded + out_len);
    } catch (const std::bad_alloc&) {
        return fail(Stage::kJpegCompactAlloc, ENOMEM, kAllocationError);
    }
    if (sequence != nullptr) *sequence = captured_sequence;
    if (timestamp_us != nullptr) *timestamp_us = captured_timestamp_us;
    if (outcome != nullptr) *outcome = {true, Stage::kNone, 0};
    return true;
}

bool CameraService::StartJpegStream(uint8_t fps, JpegFrameCallback callback) {
    if (fps == 0 || fps > 30 || !callback) {
        SetError("Invalid JPEG stream configuration");
        return false;
    }

    if (mutex_ == nullptr) {
        SetError("Camera service mutex is not available");
        return false;
    }

    JpegFrameCallback callback_to_release;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (jpeg_stream_running_) {
        xSemaphoreGive(mutex_);
        SetError("JPEG stream is already running");
        return false;
    }
    if (!preview_running_) {
        xSemaphoreGive(mutex_);
        SetError("Camera preview must be running before JPEG stream");
        return false;
    }
    auto ticket = ReserveTaskRetirement(task_owner_, JpegStreamTaskEntry, this);
    if (!ticket) {
        xSemaphoreGive(mutex_);
        SetError("Camera task retirement capacity is unavailable");
        return false;
    }
    jpeg_stream_fps_ = fps;
    jpeg_stream_callback_ = std::move(callback);
    jpeg_stream_stop_requested_ = false;
    jpeg_stream_running_ = true;
    const auto previous_task = jpeg_stream_task_;
    jpeg_stream_task_ = ticket;

    TaskHandle_t created_task = nullptr;
    if (xTaskCreateWithCaps(TaskRetirementEntry, "camera_jpeg", 8192,
                            TaskRetirementContext(ticket), 3,
                            &created_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        jpeg_stream_running_ = false;
        callback_to_release = std::move(jpeg_stream_callback_);
        CancelTaskRetirement(ticket);
        jpeg_stream_task_ = previous_task;
        xSemaphoreGive(mutex_);
        SetError("Failed to start JPEG stream task");
        return false;
    }
    PublishTaskRetirement(ticket, created_task);
    xSemaphoreGive(mutex_);
    return true;
}

void CameraService::StopJpegStream() {
    if (mutex_ == nullptr) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const TaskRetirementTicket task = jpeg_stream_task_;
    if (jpeg_stream_running_) jpeg_stream_stop_requested_ = true;
    xSemaphoreGive(mutex_);
    task.Join();
}

bool CameraService::CapturePhoto(std::string& saved_path) {
    return CapturePhotoWithOutcome(saved_path).ok;
}

CameraCaptureOutcome CameraService::CapturePhotoWithOutcome(std::string& saved_path) {
    using Stage = CameraCaptureFailureStage;
    std::lock_guard<std::mutex> capture_lock(capture_mutex_);
    saved_path.clear();
    std::vector<uint8_t> encoded;
    CameraCaptureOutcome outcome;
    {
        auto permit = jpeg_encode_gate_ != nullptr ? jpeg_encode_gate_->AcquirePriority()
                                                  : JpegEncodeGate::Permit{};
        if (jpeg_encode_gate_ != nullptr && !permit) {
            return CaptureFailure(Stage::kGateTimeout, ETIMEDOUT, "Timed out waiting for JPEG encoder");
        }
        if (!CaptureJpeg(encoded, nullptr, nullptr, &outcome)) {
            return outcome;
        }
    }

    if (file_service_ == nullptr) {
        return CaptureFailure(Stage::kStorageUnavailable, ENODEV, "File service is not available");
    }
    std::string committed_path;
    std::string saved_history;
    auto fail = [&](Stage stage, int native_error, const char* error) {
        outcome = CaptureFailure(stage, native_error, error);
        return false;
    };
    bool saved;
    try {
        saved = file_service_->WithIoLock([&]() {
            if (!file_service_->IsMounted() && !file_service_->Init()) {
                return fail(Stage::kStorageUnavailable, ENODEV, "SD card is not available");
            }
            int native_error = 0;
            const auto directory = file_service_->LookupPath(kPhotoDir, &native_error);
            if (directory == PathLookupStatus::kError) {
                return fail(Stage::kDirectoryFailed, native_error, "Failed to look up /photos on SD card");
            }
            if (directory == PathLookupStatus::kMissing) {
                errno = 0;
                if (!file_service_->CreateDirectory(kPhotoDir)) {
                    return fail(Stage::kDirectoryFailed, errno != 0 ? errno : EIO,
                                "Failed to create /photos on SD card");
                }
            }

            const std::string candidate = BuildPhotoPath(native_error);
            if (candidate.empty()) {
                return fail(Stage::kPathSelectionFailed, native_error, "Failed to choose a unique photo path");
            }
            // Allocate both publication strings before committing a new file.
            // Successful storage must not be followed by a fallible result copy.
            committed_path = candidate;
            saved_history = candidate;
            // The I/O lock serializes service writers; exclusive creation also
            // protects existing photos from writers outside this service instance.
            errno = 0;
            if (!file_service_->WriteNewFile(candidate, encoded)) {
                return fail(Stage::kWriteFailed, errno != 0 ? errno : EIO, "Failed to save photo");
            }
            return true;
        });
    } catch (const std::bad_alloc&) {
        return CaptureFailure(Stage::kPathSelectionFailed, ENOMEM, kAllocationError);
    }
    if (!saved) {
        if (outcome.ok) {
            return CaptureFailure(Stage::kStorageUnavailable, ENODEV, "SD card is not available");
        }
        return outcome;
    }

    saved_path = std::move(committed_path);
    if (mutex_ != nullptr) {
        SemaphoreLock lock(mutex_);
        last_saved_path_ = std::move(saved_history);
        last_error_.clear();
    }
    ESP_LOGI(TAG, "Saved photo: %s (%u bytes)", saved_path.c_str(), static_cast<unsigned>(encoded.size()));
    return outcome;
}

CameraState CameraService::GetState() const {
    CameraState state;
    state.available = IsAvailable();
    if (mutex_ != nullptr) {
        SemaphoreLock lock(mutex_);
        state.preview_running = preview_running_;
        state.has_frame = has_frame_;
        state.width = active_width_;
        state.height = active_height_;
        state.frame_count = frame_count_;
        try {
            state.last_saved_path = last_saved_path_;
            state.last_error = last_error_;
        } catch (const std::bad_alloc&) {
            state.last_saved_path.clear();
            state.last_error = kAllocationError;
        }
    }
    return state;
}

void CameraService::PreviewTaskEntry(void* arg) {
    auto* service = static_cast<CameraService*>(arg);
    if (service != nullptr) {
        try {
            service->PreviewTask();
        } catch (const std::bad_alloc&) {
            service->CloseStream();
            service->SetError(kAllocationError);
            service->MarkPreviewStopped();
        }
    }
}

void CameraService::JpegStreamTaskEntry(void* arg) {
    auto* service = static_cast<CameraService*>(arg);
    if (service != nullptr) {
        service->JpegStreamTask();
    }
}

void CameraService::JpegStreamTask() {
    uint32_t last_sequence = 0;
    while (true) {
        uint8_t fps = 0;
        try {
            JpegFrameCallback callback;
            bool should_stop = false;
            if (mutex_ != nullptr) {
                SemaphoreLock lock(mutex_);
                should_stop = jpeg_stream_stop_requested_ || !jpeg_stream_running_;
                fps = jpeg_stream_fps_;
                // Stop must remain observable even when every callback copy fails.
                if (!should_stop && fps != 0) callback = jpeg_stream_callback_;
            }
            if (should_stop || fps == 0 || !callback) {
                break;
            }

            uint32_t available_sequence = 0;
            {
                SemaphoreLock lock(mutex_);
                if (has_frame_) available_sequence = latest_frame_.sequence;
            }
            if (available_sequence != 0 && available_sequence != last_sequence) {
                std::vector<uint8_t> jpeg;
                uint32_t sequence = 0;
                int64_t timestamp_us = 0;
                bool captured = false;
                {
                    auto permit = jpeg_encode_gate_ != nullptr ? jpeg_encode_gate_->TryAcquireStream()
                                                              : JpegEncodeGate::Permit{};
                    if (jpeg_encode_gate_ == nullptr || permit) {
                        captured = CaptureJpeg(jpeg, &sequence, &timestamp_us);
                    }
                }
                if (captured && sequence != last_sequence) {
                    last_sequence = sequence;
                    callback(std::move(jpeg), sequence, timestamp_us);
                }
            }
        } catch (const std::bad_alloc&) {
            // A callback may already own this sequence; never replay it.
            SetError(kAllocationError);
        }
        vTaskDelay(pdMS_TO_TICKS(1000 / static_cast<int>(std::max<uint8_t>(1, fps))));
    }

    JpegFrameCallback callback_to_release;
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        jpeg_stream_running_ = false;
        jpeg_stream_stop_requested_ = false;
        jpeg_stream_fps_ = 0;
        callback_to_release = std::move(jpeg_stream_callback_);
        xSemaphoreGive(mutex_);
    }
    // Releasing captures can reenter Start/Stop. Logical completion precedes
    // destruction, but retirement publishes finished only after this returns.
}

void CameraService::PreviewTask() {
    auto scratch_lease = jpeg_encode_gate_ != nullptr ? jpeg_encode_gate_->AcquireScratchLease()
                                                      : JpegEncodeGate::ScratchLease{};
#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
    const int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    const size_t frame_size = static_cast<size_t>(active_stride_) * active_height_;
    const int64_t started_at_us = esp_timer_get_time();
    int64_t last_frame_at_us = 0;
    int consecutive_dequeue_failures = 0;
    bool received_frame = false;

    while (!ShouldStopPreview()) {
        v4l2_buffer buf = {};
        buf.type = type;
        buf.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd_, VIDIOC_DQBUF, &buf) != 0) {
            if (ShouldStopPreview()) {
                break;
            }
            ++consecutive_dequeue_failures;
            const bool first_frame_timed_out =
                !received_frame && esp_timer_get_time() - started_at_us >= kFirstFrameTimeoutUs;
            if (first_frame_timed_out) {
                SetError("Camera preview timed out waiting for the first frame");
                break;
            }
            if (received_frame &&
                consecutive_dequeue_failures >= kMaxConsecutiveDequeueFailures) {
                SetError(std::string("Camera preview dequeue failed: ") + ErrnoName());
                break;
            }
            continue;
        }
        consecutive_dequeue_failures = 0;

        if ((buf.flags & V4L2_BUF_FLAG_DONE) != 0 &&
            buf.index < buffers_.size() &&
            buffers_[buf.index].data != nullptr &&
            buffers_[buf.index].length >= frame_size &&
            buf.bytesused >= frame_size &&
            mutex_ != nullptr) {
            const int64_t captured_at_us = esp_timer_get_time();
            try {
                uint32_t published_count = 0;
                {
                    SemaphoreLock lock(mutex_);
                    // Reuse latest_frame_.rgb565 in place across frames so PreviewTask does not
                    // allocate a second 150 KiB contiguous PSRAM buffer on every V4L2 frame.
                    CopyRgb565Frame(buffers_[buf.index].data, buffers_[buf.index].length,
                                    active_stride_, active_height_, active_pixelformat_,
                                    latest_frame_.rgb565);
                    latest_frame_.width = active_width_;
                    latest_frame_.height = active_height_;
                    latest_frame_.stride = active_stride_;
                    RotateRgb565Frame180(latest_frame_);
                    latest_frame_.timestamp_us = captured_at_us;
                    latest_frame_.sequence += 1;
                    has_frame_ = true;
                    published_count = ++frame_count_;
                }
                if (!received_frame) {
                    ESP_LOGI(TAG, "Camera first frame ready: %dx%d stride=%d elapsed_ms=%" PRId64,
                             active_width_, active_height_, active_stride_,
                             (esp_timer_get_time() - started_at_us) / 1000);
                    // Stream start may reload the sensor table; make sure orientation holds.
                    ApplyOrientation();
#ifdef RODAKOS_CAMERA_SENSOR_DIAGNOSTICS
                    LogGc0308RegisterSnapshot(fd_, "first-frame");
#endif
#ifdef RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS
                    signal_diagnostics_.Sample("first-frame");
#endif
                }
#ifdef RODAKOS_CAMERA_SENSOR_DIAGNOSTICS
                if (published_count == 60) {
                    LogGc0308RegisterSnapshot(fd_, "settled");
                }
#endif
#ifdef RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS
                if (published_count == 60) signal_diagnostics_.Sample("settled");
#endif
                (void)published_count;
                received_frame = true;
                last_frame_at_us = esp_timer_get_time();
            } catch (const std::bad_alloc&) {
                // Requeue the driver buffer and retain published frames/owners.
                // A later frame can recover without reopening the device.
                SetError(kAllocationError);
            }
        }

        if (ioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
            SetError(std::string("Camera requeue failed: ") + ErrnoName());
            break;
        }

        if (!received_frame &&
            esp_timer_get_time() - started_at_us >= kFirstFrameTimeoutUs) {
            SetError("Camera preview timed out waiting for the first frame");
            break;
        }
    }
#endif

    ESP_LOGI(TAG, "Preview exit: CloseStream begin");
    CloseStream();
    ESP_LOGI(TAG, "Preview exit: CloseStream complete");
    const auto state = GetState();
#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
    const int64_t stopped_at_us = esp_timer_get_time();
    ESP_LOGI(TAG, "Camera preview stopped: frames=%" PRIu32 " elapsed_ms=%" PRId64
             " last_frame_age_ms=%" PRId64,
             state.frame_count, (stopped_at_us - started_at_us) / 1000,
             last_frame_at_us == 0 ? -1 : (stopped_at_us - last_frame_at_us) / 1000);
#else
    ESP_LOGI(TAG, "Camera preview stopped: frames=%" PRIu32, state.frame_count);
#endif
    // No service access follows logical completion. Retirement still waits for
    // this function's local state and its caller's complete return.
    MarkPreviewStopped();
}

// Takes effect the next time a stream opens; the open stream belongs to the preview task.
void CameraService::SetOrientation(bool horizontal_mirror, bool vertical_flip) {
    horizontal_mirror_.store(horizontal_mirror);
    vertical_flip_.store(vertical_flip);
}

// Sensor-side mirror and flip, written straight to the GC0308 mode register. The V4L2
// HFLIP/VFLIP controls report success on this driver but do not change the register, so the
// value is read back and logged to prove what the sensor actually uses.
void CameraService::ApplyOrientation() {
#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
    if (fd_ < 0) return;
    uint8_t mode = 0;
    if (!SelectSensorRegisterPage(fd_, 0) || !ReadSensorRegister(fd_, kGc0308ModeRegister, mode)) {
        ESP_LOGW(TAG, "Camera orientation not applied: mode register unreadable (%s)", ErrnoName());
        return;
    }
    uint8_t wanted = static_cast<uint8_t>(mode & ~(kGc0308MirrorBit | kGc0308FlipBit));
    if (horizontal_mirror_.load()) wanted |= kGc0308MirrorBit;
    if (vertical_flip_.load()) wanted |= kGc0308FlipBit;
    uint8_t applied = mode;
    if (wanted != mode &&
        (!WriteSensorRegister(fd_, kGc0308ModeRegister, wanted) ||
         !ReadSensorRegister(fd_, kGc0308ModeRegister, applied))) {
        ESP_LOGW(TAG, "Camera orientation write failed: %s", ErrnoName());
        return;
    }
    ESP_LOGI(TAG, "Camera orientation: mirror=%d flip=%d reg14 0x%02x -> 0x%02x",
             horizontal_mirror_.load() ? 1 : 0, vertical_flip_.load() ? 1 : 0, mode, applied);
#endif
}

bool CameraService::OpenStream(int width, int height) {
#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
    esp_err_t ret = camera_device_.Acquire();
    if (ret != ESP_OK) {
        SetError(std::string("Camera init failed: ") + esp_err_to_name(ret));
        return false;
    }

    const char* device_path = camera_device_.dev_path();
    if (device_path == nullptr) {
        SetError("Camera device handle is not available");
        return false;
    }

    fd_ = open(device_path, O_RDWR | O_NONBLOCK);
    if (fd_ < 0) {
        SetError(std::string("Failed to open camera device: ") + ErrnoName());
        return false;
    }

    v4l2_capability capability = {};
    if (ioctl(fd_, VIDIOC_QUERYCAP, &capability) != 0) {
        SetError(std::string("Failed to query camera capability: ") + ErrnoName());
        return false;
    }
    if ((capability.capabilities & V4L2_CAP_VIDEO_CAPTURE) == 0 ||
        (capability.capabilities & V4L2_CAP_STREAMING) == 0) {
        SetError("Camera does not expose streaming capture");
        return false;
    }

    v4l2_format format = {};
    format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    format.fmt.pix.width = width;
    format.fmt.pix.height = height;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565X;
    if (ioctl(fd_, VIDIOC_S_FMT, &format) != 0) {
        format = {};
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        format.fmt.pix.width = width;
        format.fmt.pix.height = height;
        format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
        if (ioctl(fd_, VIDIOC_S_FMT, &format) != 0) {
            SetError("Camera RGB565/RGB565X output is not available");
            return false;
        }
    }

    active_width_ = static_cast<int>(format.fmt.pix.width);
    active_height_ = static_cast<int>(format.fmt.pix.height);
    active_stride_ = static_cast<int>(format.fmt.pix.bytesperline);
    if (active_stride_ <= 0) {
        active_stride_ = active_width_ * 2;
    }
    active_pixelformat_ = format.fmt.pix.pixelformat;
    if (active_pixelformat_ != V4L2_PIX_FMT_RGB565 && active_pixelformat_ != V4L2_PIX_FMT_RGB565X) {
        SetError("Camera returned an unsupported RGB format");
        return false;
    }

#ifdef RODAKOS_CAMERA_SENSOR_DIAGNOSTICS
    LogGc0308RegisterSnapshot(fd_, "configured");
#endif

#ifdef RODAKOS_CAMERA_SIGNAL_DIAGNOSTICS
    signal_diagnostics_.Start();
#endif

#ifdef RODAKOS_CAMERA_TEST_PATTERN
    v4l2_ext_control pattern_control = {};
    pattern_control.id = V4L2_CID_TEST_PATTERN;
    pattern_control.value = 1;
    v4l2_ext_controls pattern_controls = {};
    pattern_controls.ctrl_class = V4L2_CTRL_CLASS_IMAGE_PROC;
    pattern_controls.count = 1;
    pattern_controls.controls = &pattern_control;
    if (ioctl(fd_, VIDIOC_S_EXT_CTRLS, &pattern_controls) != 0) {
        SetError(std::string("Failed to enable camera test pattern: ") + ErrnoName());
        return false;
    }
    ESP_LOGW(TAG, "RODAKOS_RELEASE_FAULT_INJECTION_ACTIVE camera_test_pattern=1");
#endif

    ApplyOrientation();

    v4l2_requestbuffers req = {};
    req.count = kBufferCount;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd_, VIDIOC_REQBUFS, &req) != 0 || req.count == 0) {
        SetError(std::string("Failed to allocate camera buffers: ") + ErrnoName());
        return false;
    }

    buffers_.assign(req.count, VideoBuffer{});
    for (uint32_t i = 0; i < req.count; ++i) {
        v4l2_buffer buf = {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (ioctl(fd_, VIDIOC_QUERYBUF, &buf) != 0) {
            SetError(std::string("Failed to query camera buffer: ") + ErrnoName());
            return false;
        }

        auto* data = static_cast<uint8_t*>(mmap(nullptr, buf.length,
                                                PROT_READ | PROT_WRITE,
                                                MAP_SHARED, fd_, buf.m.offset));
        if (data == MAP_FAILED) {
            SetError(std::string("Failed to map camera buffer: ") + ErrnoName());
            return false;
        }
        buffers_[i].data = data;
        buffers_[i].length = buf.length;

        if (ioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
            SetError(std::string("Failed to queue camera buffer: ") + ErrnoName());
            return false;
        }
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ESP_LOGI(TAG,
             "Starting camera stream: dma_buffer_limit=%u internal_dma_free=%u "
             "internal_dma_largest=%u",
             static_cast<unsigned>(CONFIG_CAM_CTRL_DVP_DMA_BUFFER_SIZE),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)));
    if (StreamOnSuppressingBenignGpioIsrLog(fd_, &type) != 0) {
        SetError(std::string("Failed to start camera stream: ") + ErrnoName());
        return false;
    }
    stream_started_ = true;

#ifdef RODAKOS_CAMERA_SENSOR_DIAGNOSTICS
    LogGc0308RegisterSnapshot(fd_, "streaming");
#endif

    timeval dequeue_timeout = {};
    dequeue_timeout.tv_usec = kDequeueTimeoutUs;
    if (ioctl(fd_, VIDIOC_S_DQBUF_TIMEOUT, &dequeue_timeout) != 0) {
        SetError(std::string("Failed to configure camera dequeue timeout: ") + ErrnoName());
        return false;
    }

    last_error_.clear();
    return true;
#else
    (void)width;
    (void)height;
    SetError("Camera support is not enabled in this build");
    return false;
#endif
}

bool& CameraService::PreviewLease(PreviewOwner owner) {
    return owner == PreviewOwner::kRemote ? remote_preview_lease_ : local_preview_lease_;
}

void CameraService::CloseStream() {
#ifdef CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
    signal_diagnostics_.Stop();
    if (fd_ >= 0 && stream_started_) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ESP_LOGI(TAG, "CloseStream: STREAMOFF begin");
        rodak_camera_teardown_record(RODAK_CAMERA_TEARDOWN_IOCTL_ENTER, xPortGetCoreID(), 0);
        const int streamoff_result = ioctl(fd_, VIDIOC_STREAMOFF, &type);
        rodak_camera_teardown_record(RODAK_CAMERA_TEARDOWN_IOCTL_RETURNED, xPortGetCoreID(),
                                     streamoff_result);
        rodak_camera_teardown_record(RODAK_CAMERA_TEARDOWN_BEFORE_LOG, xPortGetCoreID(),
                                     streamoff_result);
        if (streamoff_result != 0) {
            streamoff_retry_required_.store(true, std::memory_order_release);
            ESP_LOGW(TAG, "CloseStream: STREAMOFF failed; retaining fd and buffers for retry: %s",
                     ErrnoName());
            rodak_camera_teardown_record(RODAK_CAMERA_TEARDOWN_AFTER_LOG, xPortGetCoreID(),
                                         streamoff_result);
            return;
        }
        stream_started_ = false;
        ESP_LOGI(TAG, "CloseStream: STREAMOFF complete");
        rodak_camera_teardown_record(RODAK_CAMERA_TEARDOWN_AFTER_LOG, xPortGetCoreID(),
                                     streamoff_result);
    }
    for (auto& buffer : buffers_) {
        if (buffer.data != nullptr && buffer.data != MAP_FAILED) {
            munmap(buffer.data, buffer.length);
        }
        buffer = {};
    }
    buffers_.clear();
    if (fd_ >= 0) {
        ESP_LOGI(TAG, "CloseStream: fd close begin");
        close(fd_);
        fd_ = -1;
        ESP_LOGI(TAG, "CloseStream: fd close complete");
    }
    ESP_LOGI(TAG, "CloseStream: device release begin");
    const esp_err_t release_ret = camera_device_.Release();
    if (release_ret == ESP_OK) {
        ESP_LOGI(TAG, "CloseStream: device release complete");
    } else {
        ESP_LOGW(TAG, "CloseStream: device release deferred for retry: %s",
                 esp_err_to_name(release_ret));
    }
    active_width_ = 0;
    active_height_ = 0;
    active_stride_ = 0;
    active_pixelformat_ = 0;
    stream_started_ = false;
    streamoff_retry_required_.store(false, std::memory_order_release);
#endif
}

bool CameraService::ShouldStopPreview() const {
    if (mutex_ == nullptr) {
        return true;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool stop = stop_requested_;
    xSemaphoreGive(mutex_);
    return stop;
}

void CameraService::MarkPreviewStopped() {
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        preview_running_ = false;
        local_preview_lease_ = false;
        remote_preview_lease_ = false;
        stop_requested_ = false;
        has_frame_ = false;
        latest_frame_ = {};
        xSemaphoreGive(mutex_);
    }
}

void CameraService::SetError(std::string_view error) {
    ESP_LOGW(TAG, "%.*s", static_cast<int>(error.size()), error.data());
    SetLastError(error);
}

void CameraService::SetLastError(std::string_view error) {
    auto assign = [&]() {
        try {
            last_error_ = error;
        } catch (const std::bad_alloc&) {
            last_error_ = kAllocationError;
        }
    };
    if (mutex_ != nullptr) {
        SemaphoreLock lock(mutex_);
        assign();
    } else {
        assign();
    }
}

CameraCaptureOutcome CameraService::CaptureFailure(CameraCaptureFailureStage stage, int native_error,
                                                  const char* error) {
#ifdef ESP_PLATFORM
    const auto free_bytes = [](uint32_t caps) {
        return static_cast<unsigned>(heap_caps_get_free_size(caps));
    };
    const auto largest_block = [](uint32_t caps) {
        return static_cast<unsigned>(heap_caps_get_largest_free_block(caps));
    };
#else
    const auto free_bytes = [](uint32_t) { return 0u; };
    const auto largest_block = free_bytes;
#endif
    constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr uint32_t kDma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    constexpr uint32_t kPsram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    ESP_LOGW(TAG,
             "Capture failed: stage=%s native_error=%d internal_free=%u internal_largest=%u "
             "dma_free=%u dma_largest=%u psram_free=%u psram_largest=%u (%s)",
             CameraCaptureFailureStageName(stage), native_error, free_bytes(kInternal),
             largest_block(kInternal), free_bytes(kDma), largest_block(kDma),
             free_bytes(kPsram), largest_block(kPsram), error);
    SetLastError(error);
    return {false, stage, native_error};
}

std::string CameraService::BuildPhotoPath(int& native_error) {
    char name[48] = {};
    const std::time_t now = std::time(nullptr);
    size_t name_length = 0;
    if (static_cast<int64_t>(now) > kMinValidUnixTime) {
        std::tm timeinfo = {};
        if (localtime_r(&now, &timeinfo) != nullptr) {
            name_length = std::strftime(name, sizeof(name), "IMG_%Y%m%d_%H%M%S.jpg", &timeinfo);
        }
    }
    if (name_length == 0) {
        std::snprintf(name, sizeof(name), "IMG_%" PRId64 ".jpg", esp_timer_get_time() / 1000);
    }

    std::string path = JoinPath(kPhotoDir, name);
    const std::string_view stem(name, std::strlen(name) - (sizeof(".jpg") - 1));

    for (int suffix = 1; suffix <= kMaxPhotoNameSuffix; ++suffix) {
        const auto status = file_service_->LookupPath(path, &native_error);
        if (status == PathLookupStatus::kMissing) return path;
        if (status == PathLookupStatus::kError) return {};
        char numbered[80] = {};
        std::snprintf(numbered, sizeof(numbered), "%.*s_%04d.jpg",
                      static_cast<int>(stem.size()), stem.data(), suffix);
        path = JoinPath(kPhotoDir, numbered);
    }

    for (int attempt = 0; attempt <= kMaxPhotoNameSuffix; ++attempt) {
        const auto status = file_service_->LookupPath(path, &native_error);
        if (status == PathLookupStatus::kMissing) return path;
        if (status == PathLookupStatus::kError) return {};
        char unique_name[96] = {};
        const int64_t timestamp_us = esp_timer_get_time();
        std::snprintf(unique_name, sizeof(unique_name), "%.*s_%" PRId64 "_%04d.jpg",
                      static_cast<int>(stem.size()), stem.data(), timestamp_us, attempt);
        path = JoinPath(kPhotoDir, unique_name);
    }
    if (file_service_->LookupPath(path, &native_error) == PathLookupStatus::kMissing) return path;
    if (native_error == 0) native_error = EEXIST;
    return {};
}

}  // namespace rodakos
