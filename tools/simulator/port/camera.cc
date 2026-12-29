#include "sim_board.h"
#include "card.h"
#include "esp_timer.h"
#include "phone_os/camera_calibration_service.h"
#include "phone_os/camera_service.h"
#include "phone_os/phone_services.h"
#include "phone_os/screen_jpeg_allocation.h"
#include "phone_ui/jpg/jpeg_to_image.h"
#include "rodakos_adapters/file_service.h"

#include <lvgl.h>
#include <src/libs/tjpgd/tjpgd.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

namespace {
struct Photo {
    std::span<const uint8_t> source;
    std::vector<uint8_t> bgr;
    unsigned width = 0;
    unsigned height = 0;
};

size_t Read(JDEC* decoder, uint8_t* bytes, size_t size) {
    auto& src = static_cast<Photo*>(decoder->device)->source;
    const size_t count = std::min(size, src.size());
    if (bytes) std::memcpy(bytes, src.data(), count);
    src = src.subspan(count);
    return count;
}

int Write(JDEC* decoder, void* pixels, JRECT* rect) {
    auto& photo = *static_cast<Photo*>(decoder->device);
    const auto* row = static_cast<uint8_t*>(pixels);
    const size_t bytes = (rect->right - rect->left + 1) * 3;
    for (int y = rect->top; y <= rect->bottom; ++y) {
        std::memcpy(photo.bgr.data() + (y * photo.width + rect->left) * 3, row, bytes);
        row += bytes;
    }
    return 1;
}

bool Decode(Photo& photo) {
    JDEC decoder{};
    alignas(16) std::array<uint8_t, 16384> work{};
    if (jd_prepare(&decoder, Read, work.data(), work.size(), &photo) != JDR_OK) return false;
    if (decoder.width != 320 || decoder.height != 240) return false;
    photo.width = decoder.width;
    photo.height = decoder.height;
    photo.bgr.resize(photo.width * photo.height * 3);
    return jd_decomp(&decoder, Write, 0) == JDR_OK;
}

uint32_t started = 0;
unsigned photo_number = 0;
unsigned displayed = 0;
}  // namespace

// LVGL's TJpgDec port emits the BGR byte order expected by LV_COLOR_FORMAT_RGB888.
extern "C" esp_err_t jpeg_to_image_scaled(const uint8_t* src, size_t len, uint8_t** out,
        size_t* size, size_t* width, size_t* height, size_t* stride, size_t target_w, size_t target_h) {
    Photo image{{src, len}};
    if (!Decode(image)) return ESP_FAIL;
    const auto scale = target_w && target_h
        ? std::max<size_t>(1, std::min(image.width / target_w, image.height / target_h)) : 1;
    *width = image.width / scale;
    *height = image.height / scale;
    *stride = *width * 3;
    *size = *stride * *height;
    *out = static_cast<uint8_t*>(std::malloc(*size));
    if (!*out) return ESP_ERR_NO_MEM;
    for (size_t y = 0; y < *height; ++y) {
        for (size_t x = 0; x < *width; ++x) {
            const size_t offset = (y * image.width + x) * scale * 3;
            std::memcpy(*out + y * *stride + x * 3, image.bgr.data() + offset, 3);
        }
    }
    return ESP_OK;
}

namespace rodakos {
ScreenJpegAllocationScope::ScreenJpegAllocationScope() noexcept : previous_(false) {}
ScreenJpegAllocationScope::~ScreenJpegAllocationScope() noexcept = default;
CameraSignalDiagnostics::~CameraSignalDiagnostics() = default;
CameraService::CameraService(FileService* fs, JpegEncodeGate* gate)
    : file_service_(fs), jpeg_encode_gate_(gate) {}
CameraService::~CameraService() = default;
bool CameraService::StartPreview(PreviewOwner, int, int) {
    started = lv_tick_get();
    preview_running_ = true;
    has_frame_ = false;
    return true;
}
void CameraService::StopPreview(PreviewOwner) { preview_running_ = has_frame_ = false; }

FrameCopyStatus CameraService::CopyLatestFrameIfNewer(uint32_t previous, CameraFrame& dst) {
    if (!preview_running_) return FrameCopyStatus::kUnavailable;
    const auto index = (lv_tick_get() - started) / 3000;
    if (!has_frame_ || index != displayed) {
        Photo image{simulator::SamplePhoto(index)};
        if (!Decode(image)) return FrameCopyStatus::kUnavailable;
        displayed = index;
        auto& frame = latest_frame_;
        frame.width = image.width;
        frame.height = image.height;
        frame.stride = frame.width * 2;
        frame.rgb565.resize(frame.stride * frame.height);
        for (size_t i = 0; i < image.width * image.height; ++i) {
            const auto* rgb = image.bgr.data() + i * 3;
            const uint16_t value = ((rgb[2] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[0] >> 3);
            frame.rgb565[i * 2] = static_cast<uint8_t>(value);
            frame.rgb565[i * 2 + 1] = static_cast<uint8_t>(value >> 8);
        }
        frame.sequence = ++frame_count_;
        frame.timestamp_us = esp_timer_get_time();
        has_frame_ = true;
    }
    if (previous == latest_frame_.sequence) return FrameCopyStatus::kUnchanged;
    dst = latest_frame_;
    return FrameCopyStatus::kUpdated;
}

bool CameraService::GetLatestFrame(CameraFrame& dst) {
    return CopyLatestFrameIfNewer(0, dst) == FrameCopyStatus::kUpdated;
}
CameraCaptureOutcome CameraService::CapturePhotoWithOutcome(std::string& path) {
    if (!has_frame_) return {false, CameraCaptureFailureStage::kNoFrame};
    const auto photo = simulator::SamplePhoto(displayed);
    path = "/Photos/IMG_" + std::to_string(1000 + ++photo_number) + ".jpg";
    if (!file_service_->WriteNewFile(path, {photo.begin(), photo.end()})) {
        return {false, CameraCaptureFailureStage::kWriteFailed};
    }
    last_saved_path_ = path;
    return {.ok = true};
}
const char* CameraCaptureFailureStageName(CameraCaptureFailureStage) { return "simulation"; }
CameraState CameraService::GetState() const {
    return {true, preview_running_, has_frame_, 320, 240, frame_count_, last_saved_path_, last_error_};
}
std::string CameraService::last_error() const { return last_error_; }

CameraCalibrationService::CameraCalibrationService(CameraService* camera) : camera_(camera) {}
CameraCalibrationService::~CameraCalibrationService() = default;
bool CameraCalibrationService::Start() { snapshot_.running = true; return true; }
void CameraCalibrationService::Stop() { snapshot_.running = false; }
CameraCalibrationService::Snapshot CameraCalibrationService::snapshot() const {
    Snapshot out = snapshot_;
    CameraFrame frame;
    if (!out.running || !camera_->GetLatestFrame(frame)) return out;
    std::vector<uint8_t> gray(frame.width * frame.height);
    for (size_t i = 0; i < gray.size(); ++i) {
        const int v = frame.rgb565[2 * i] | (frame.rgb565[2 * i + 1] << 8);
        gray[i] = static_cast<uint8_t>(((v >> 11) * 77 + ((v >> 5) & 63) * 75 + (v & 31) * 29) >> 5);
    }
    out.frame_width = frame.width;
    out.frame_height = frame.height;
    out.revision = frame.sequence;
    static CameraCalibrationAnalyzer analyzer;
    out.result = analyzer.Analyze(gray.data(), frame.width, frame.height, frame.width, {}, frame.sequence);
    return out;
}
}  // namespace rodakos

void simulator::MountCamera(PhoneServices& services) {
    static rodakos::CameraService camera(services.file_service());
    services.SetCamera(&camera);
}
