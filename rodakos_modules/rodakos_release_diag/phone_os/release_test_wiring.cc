#include "phone_os/release_test_wiring.h"

#include "phone_os/ota_update_service.h"
#include "phone_os/rodakos_platform.h"
#include "phone_os/screen_mirror_codec.h"
#include "phone_os/screen_mirror_diagnostic.h"
#include "phone_os/unified_mqtt_service.h"

#include "sdkconfig.h"

#if defined(RODAKOS_RELEASE_DIAG_HAS_UI) && RODAKOS_RELEASE_DIAG_HAS_UI
#include "phone_os/lvgl_alloc_failure.h"
#include "phone_ui/phone_ui.h"
#include <esp_lvgl_port.h>
#include <lvgl.h>
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
#include "phone_os/display_service.h"
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_AUDIO) && RODAKOS_RELEASE_DIAG_HAS_AUDIO
#include "phone_os/audio_focus_service.h"
#include "phone_os/audio_service.h"
#if defined(CONFIG_RODAKOS_AUDIO_RECORDER) && CONFIG_RODAKOS_AUDIO_RECORDER
#define RODAKOS_RELEASE_DIAG_HAS_RECORDER 1
#include "phone_os/recording_service.h"
#else
#define RODAKOS_RELEASE_DIAG_HAS_RECORDER 0
#endif
#else
#define RODAKOS_RELEASE_DIAG_HAS_RECORDER 0
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_VOICE) && RODAKOS_RELEASE_DIAG_HAS_VOICE
#include "phone_os/voice_assistant_service.h"
#include "phone_os/voice_lifecycle_diagnostic.h"
#include "phone_os/voice_prepare_priority_diagnostic.h"
#if defined(CONFIG_RODAKOS_VOICE_LOCAL_WAKE) && CONFIG_RODAKOS_VOICE_LOCAL_WAKE
#define RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE 1
#include "phone_os/voice_wake_service.h"
#else
#define RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE 0
#endif
#else
#define RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE 0
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_CAMERA) && RODAKOS_RELEASE_DIAG_HAS_CAMERA
#include "phone_os/camera_service.h"
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_RTC) && RODAKOS_RELEASE_DIAG_HAS_RTC
#if defined(RODAKOS_RELEASE_DIAG_HAS_CAMERA) && RODAKOS_RELEASE_DIAG_HAS_CAMERA
#include "phone_os/webrtc_camera_service.h"
#endif
#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
#include "phone_os/webrtc_display_service.h"
#endif
#endif

// ESP-IDF omits a disabled bool from sdkconfig.h (#undef), never 0. A disabled channel has no
// service object and its units are not linked, so nothing here may name its methods.
#if defined(CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING) && CONFIG_RODAKOS_CLOUD_LAN_ONBOARDING
#define RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING 1
#include "phone_os/lan_onboarding_service.h"
#else
#define RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING 0
#endif
#if defined(CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING) && CONFIG_RODAKOS_CLOUD_SERIAL_PROVISIONING
#define RODAKOS_RELEASE_DIAG_HAS_SERIAL_PROVISIONING 1
#include "phone_os/serial_provisioning_service.h"
#else
#define RODAKOS_RELEASE_DIAG_HAS_SERIAL_PROVISIONING 0
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_UI) && RODAKOS_RELEASE_DIAG_HAS_UI && \
    RODAKOS_RELEASE_DIAG_HAS_SERIAL_PROVISIONING
#define RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR 1
#else
#define RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR 0
#endif

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace rodakos {
namespace {

constexpr const char* TAG = "ReleaseTests";

struct WiringState {
    OtaUpdateService* ota = nullptr;
    CameraService* camera = nullptr;
    WebRtcCameraService* webrtc_camera = nullptr;
    WebRtcDisplayService* webrtc_display = nullptr;
    RecordingService* recording = nullptr;
    AudioService* audio = nullptr;
    AudioFocusService* audio_focus = nullptr;
    VoiceAssistantService* voice_assistant = nullptr;
    VoiceWakeService* voice_wake = nullptr;
    UnifiedMqttService* mqtt = nullptr;
#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING
    LanOnboardingService* lan_onboarding = nullptr;
#endif
};

WiringState g_state;

#if defined(RODAKOS_RELEASE_DIAG_HAS_VOICE) && RODAKOS_RELEASE_DIAG_HAS_VOICE && \
    RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE
VoiceLifecycleDiagnostic* g_voice_lifecycle_diagnostic = nullptr;

const char* BusyReason(void*) {
    if (g_state.ota != nullptr && g_state.ota->IsBusy()) return "ota_busy";
#if defined(RODAKOS_RELEASE_DIAG_HAS_CAMERA) && RODAKOS_RELEASE_DIAG_HAS_CAMERA
    if (g_state.camera != nullptr && g_state.camera->GetState().preview_running) {
        return "camera_busy";
    }
#if defined(RODAKOS_RELEASE_DIAG_HAS_RTC) && RODAKOS_RELEASE_DIAG_HAS_RTC
    if (g_state.webrtc_camera != nullptr && g_state.webrtc_camera->IsRunning()) {
        return "camera_busy";
    }
#endif
#endif
#if defined(RODAKOS_RELEASE_DIAG_HAS_RTC) && RODAKOS_RELEASE_DIAG_HAS_RTC && \
    defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (g_state.webrtc_display != nullptr && g_state.webrtc_display->IsRunning()) {
        return "display_busy";
    }
#endif
#if RODAKOS_RELEASE_DIAG_HAS_RECORDER
    if (g_state.recording != nullptr) {
        const auto recording = g_state.recording->GetState().status;
        if (recording == RecordingStatus::kStarting ||
            recording == RecordingStatus::kRecording ||
            recording == RecordingStatus::kStopping) {
            return "recording_busy";
        }
    }
#endif
#if defined(RODAKOS_RELEASE_DIAG_HAS_AUDIO) && RODAKOS_RELEASE_DIAG_HAS_AUDIO
    if (g_state.audio != nullptr && g_state.audio->IsBusy()) return "music_busy";
    if (g_state.audio_focus != nullptr) {
        const auto focus = g_state.audio_focus->GetState();
        if (focus.active && focus.owner != "voice-assistant") return "audio_focus_busy";
    }
#endif
    // An active assistant session is the intended three-task test target.
    return nullptr;
}

VoiceLifecycleSnapshot CollectSnapshot(void*) {
    VoiceLifecycleSnapshot snapshot;
    snapshot.tasks.assistant = xTaskGetHandle("assistant_io") != nullptr;
    snapshot.tasks.capture = xTaskGetHandle("voice_frontend") != nullptr;
    snapshot.tasks.supervisor = xTaskGetHandle("voice_wake") != nullptr;
    const auto assistant = g_state.voice_assistant->GetState();
    snapshot.assistant_stopping = assistant.stopping;
    using DiagnosticPhase = VoiceLifecycleAssistantPhase;
    switch (assistant.phase) {
        case VoiceAssistantPhase::kIdle:
            snapshot.assistant_phase = DiagnosticPhase::kIdle;
            break;
        case VoiceAssistantPhase::kConnecting:
            snapshot.assistant_phase = DiagnosticPhase::kConnecting;
            break;
        case VoiceAssistantPhase::kListening:
            snapshot.assistant_phase = DiagnosticPhase::kListening;
            break;
        case VoiceAssistantPhase::kSpeaking:
            snapshot.assistant_phase = DiagnosticPhase::kSpeaking;
            break;
        case VoiceAssistantPhase::kError:
            snapshot.assistant_phase = DiagnosticPhase::kError;
            break;
    }
    snapshot.uptime_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000);
    snapshot.internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    snapshot.internal_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    snapshot.internal_largest =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    snapshot.psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    snapshot.psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return snapshot;
}

VoiceLifecycleWakeState ReadWakeState(void*) {
    const auto state = g_state.voice_wake->GetState();
    return VoiceLifecycleWakeState{state.enabled, state.listening};
}

void DeinitWake(void*) {
    g_state.voice_wake->Deinit();
}

bool RestartWake(void*) {
    return g_state.voice_wake->Start();
}
#endif

#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR
// Bounded RLE payload budget on no-PSRAM compact LVGL targets (e.g. env_display_node 240x240),
// small enough to preserve internal_largest >= 8,192 B while comfortable for dashboard screens.
constexpr size_t kCompactNoPsramRleBudgetBytes = 20 * 1024;
constexpr uint32_t kCompactLvglLockTimeoutMs = 40;

struct MirrorWiringContext {
    DisplayService* display_service = nullptr;
    WebRtcDisplayService* webrtc_display = nullptr;
    PhoneUi* ui = nullptr;
    lv_display_t* lvgl_display = nullptr;
    void (*hide_private_content)(void* context) = nullptr;
    void* hide_private_content_context = nullptr;
    void (*wake_main_loop)(void* context) = nullptr;
    void* wake_main_loop_context = nullptr;
    bool owns_display_capture = false;
    uint32_t compact_sequence = 0;
};

MirrorWiringContext g_mirror_ctx;
ScreenMirrorDiagnostic* g_screen_mirror_diagnostic = nullptr;

class ScopedMirrorUiLock {
public:
    ScopedMirrorUiLock(PhoneUi* ui, uint32_t timeout_ms) : ui_(ui) {
        if (ui_ != nullptr) {
            locked_ = ui_->Lock(static_cast<int>(timeout_ms));
        } else {
            locked_ = lvgl_port_lock(timeout_ms);
        }
    }
    ~ScopedMirrorUiLock() {
        if (!locked_) return;
        if (ui_ != nullptr) {
            ui_->Unlock();
        } else {
            lvgl_port_unlock();
        }
    }
    ScopedMirrorUiLock(const ScopedMirrorUiLock&) = delete;
    ScopedMirrorUiLock& operator=(const ScopedMirrorUiLock&) = delete;
    bool locked() const { return locked_; }

private:
    PhoneUi* ui_ = nullptr;
    bool locked_ = false;
};

int64_t MirrorNowUs(void*) {
    return esp_timer_get_time();
}

ScreenMirrorHeapSnapshot MirrorReadHeap(void*) {
    return ScreenMirrorHeapSnapshot{
        .internal_free =
            static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        .internal_largest = static_cast<uint32_t>(
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        .psram_free =
            static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
        .psram_largest = static_cast<uint32_t>(
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
    };
}

void* MirrorAllocBuffer(void*, size_t bytes) {
    if (bytes == 0) return nullptr;
#if RODAK_HAS_SPIRAM
    if (RodakHasPsram()) {
        // Strictly allocate from external SPIRAM so diagnostic mirror buffers never touch
        // internal SRAM or fragment the >= 8,192 B DMA floor.
        return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
#endif
    void* ptr = heap_caps_malloc(bytes, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
    if (ptr != nullptr &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
            kScreenMirrorMinInternalLargestBytes) {
        heap_caps_free(ptr);
        return nullptr;
    }
    return ptr;
}

void MirrorFreeBuffer(void*, void* ptr) {
    heap_caps_free(ptr);
}

void MirrorWriteSerial(void*, const char* data, size_t length) {
    if (data == nullptr || length == 0) return;
    std::fwrite(data, 1, length, stdout);
    std::fflush(stdout);
}

void MirrorWakeMainLoop(void* raw) {
    auto* ctx = static_cast<MirrorWiringContext*>(raw);
    if (ctx != nullptr && ctx->wake_main_loop != nullptr) {
        ctx->wake_main_loop(ctx->wake_main_loop_context);
    }
}

const char* MirrorBusyReason(void* raw) {
    auto* ctx = static_cast<MirrorWiringContext*>(raw);
    if (ctx == nullptr) return "unavailable";
    if (g_state.ota != nullptr && g_state.ota->IsBusy()) return "ota_busy";
#if defined(RODAKOS_RELEASE_DIAG_HAS_RTC) && RODAKOS_RELEASE_DIAG_HAS_RTC && \
    defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (ctx->webrtc_display != nullptr && ctx->webrtc_display->IsRunning()) {
        return "display_busy";
    }
#endif
#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (ctx->display_service != nullptr && !ctx->owns_display_capture &&
        ctx->display_service->IsRunning()) {
        return "display_busy";
    }
#endif
    return nullptr;
}

bool MirrorQueryDisplayDimensions(MirrorWiringContext& ctx, uint16_t& out_w, uint16_t& out_h) {
    lv_display_t* disp = ctx.lvgl_display;
#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (disp == nullptr && ctx.display_service != nullptr) {
        disp = ctx.display_service->display();
    }
#endif
    if (disp == nullptr) {
        return false;
    }
    ScopedMirrorUiLock lock(ctx.ui, 200);
    if (!lock.locked()) {
        return false;
    }
    const int32_t w = lv_display_get_horizontal_resolution(disp);
    const int32_t h = lv_display_get_vertical_resolution(disp);
    if (w <= 0 || h <= 0 || w > kScreenMirrorMaxDimension || h > kScreenMirrorMaxDimension) {
        return false;
    }
    out_w = static_cast<uint16_t>(w);
    out_h = static_cast<uint16_t>(h);
    return true;
}

bool MirrorStartCapture(void* raw,
                        ScreenMirrorSessionGeometry& out_geom,
                        const char*& out_reason) {
    auto* ctx = static_cast<MirrorWiringContext*>(raw);
    if (ctx == nullptr) {
        out_reason = "unavailable";
        return false;
    }
    uint16_t w = 0;
    uint16_t h = 0;
    if (!MirrorQueryDisplayDimensions(*ctx, w, h)) {
        out_reason = "display_unavailable";
        return false;
    }

#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (ctx->display_service != nullptr) {
        if (!ctx->owns_display_capture && ctx->display_service->IsRunning()) {
            out_reason = "display_busy";
            return false;
        }
        if (!ctx->display_service->StartCapture(w, h, DisplayService::CaptureOwner::kSerialMirror)) {
            out_reason = "display_capture_start_failed";
            return false;
        }
        ctx->owns_display_capture = true;
        out_geom.width = w;
        out_geom.height = h;
        out_geom.max_payload_bytes = 0;
        out_geom.privacy_masked = true;
        return true;
    }
#endif

    if (ctx->lvgl_display == nullptr) {
        out_reason = "display_unavailable";
        return false;
    }
    out_geom.width = w;
    out_geom.height = h;
    out_geom.max_payload_bytes = RodakHasPsram() ? 0 : kCompactNoPsramRleBudgetBytes;
    out_geom.privacy_masked = true;
    return true;
}

void MirrorStopCapture(void* raw) {
    auto* ctx = static_cast<MirrorWiringContext*>(raw);
    if (ctx == nullptr) return;
#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (ctx->owns_display_capture && ctx->display_service != nullptr) {
        ctx->owns_display_capture = false;
        ctx->display_service->StopCapture(DisplayService::CaptureOwner::kSerialMirror);
    }
#endif
}

struct CompactFlushCaptureState {
    uint16_t width = 0;
    uint16_t height = 0;
    int32_t expected_next_y = 0;
    bool failed = false;
    Rle565StreamEncoder rle;

    CompactFlushCaptureState(uint16_t w, uint16_t h, uint8_t* dst, size_t cap)
        : width(w), height(h), rle(dst, cap) {}
};

void OnCompactFlushStart(lv_event_t* event) {
    auto* capture = static_cast<CompactFlushCaptureState*>(lv_event_get_user_data(event));
    if (capture == nullptr || capture->failed) return;
    auto* disp = static_cast<lv_display_t*>(lv_event_get_current_target(event));
    auto* area = static_cast<lv_area_t*>(lv_event_get_param(event));
    auto* draw_buf = disp != nullptr ? lv_display_get_buf_active(disp) : nullptr;
    if (area == nullptr || draw_buf == nullptr || draw_buf->data == nullptr) {
        capture->failed = true;
        return;
    }
    const int32_t area_w = lv_area_get_width(area);
    const int32_t area_h = lv_area_get_height(area);
    if (area->x1 != 0 || area_w != capture->width || area->y1 != capture->expected_next_y ||
        area_h <= 0 || (area->y1 + area_h) > capture->height ||
        draw_buf->header.stride < static_cast<uint32_t>(capture->width) * 2u) {
        capture->failed = true;
        return;
    }
    const size_t row_bytes = static_cast<size_t>(capture->width) * 2u;
    for (int32_t row = 0; row < area_h; ++row) {
        const uint8_t* src =
            draw_buf->data + static_cast<size_t>(row) * draw_buf->header.stride;
        if (!capture->rle.PushRgb565Bytes(src, row_bytes)) {
            capture->failed = true;
            return;
        }
    }
    capture->expected_next_y += area_h;
}

ScreenMirrorCaptureStatus MirrorCaptureFrame(void* raw,
                                             bool force_frame,
                                             uint32_t last_source_sequence,
                                             uint8_t* payload_dst,
                                             size_t payload_capacity,
                                             ScreenMirrorCaptureResult& out_result) {
    (void)force_frame;
    (void)last_source_sequence;
    auto* ctx = static_cast<MirrorWiringContext*>(raw);
    if (ctx == nullptr || payload_dst == nullptr || payload_capacity == 0) {
        out_result.failure_reason = "unavailable";
        return ScreenMirrorCaptureStatus::kFailed;
    }

#if defined(RODAKOS_RELEASE_DIAG_HAS_RTC) && RODAKOS_RELEASE_DIAG_HAS_RTC && \
    defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (ctx->webrtc_display != nullptr && ctx->webrtc_display->IsRunning()) {
        out_result.failure_reason = "display_busy";
        return ScreenMirrorCaptureStatus::kFailed;
    }
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE) && RODAKOS_RELEASE_DIAG_HAS_DISPLAY_SERVICE
    if (ctx->display_service != nullptr) {
        DisplayFrame frame;
        if (!ctx->display_service->GetLatestFrame(frame)) {
            return ScreenMirrorCaptureStatus::kNotReady;
        }
        if (!force_frame && frame.sequence == last_source_sequence) {
            return ScreenMirrorCaptureStatus::kUnchanged;
        }
        ScreenMirrorCodec codec = ScreenMirrorCodec::kRleRgb565;
        const size_t encoded = EncodeScreenMirrorPayload(
            frame.rgb565.data(), frame.rgb565.size(), payload_dst, payload_capacity, codec);
        if (encoded == 0) {
            out_result.failure_reason = "encode_failed";
            return ScreenMirrorCaptureStatus::kFailed;
        }
        out_result.source_sequence = frame.sequence;
        out_result.width = static_cast<uint16_t>(frame.width);
        out_result.height = static_cast<uint16_t>(frame.height);
        out_result.codec = codec;
        out_result.payload_len = encoded;
        out_result.privacy_masked = true;
        return ScreenMirrorCaptureStatus::kCapturedEncodedPayload;
    }
#endif

    // Compact LVGL display path without DisplayService: bounded lock + in-memory strip RLE copy,
    // with zero blocking serial I/O inside the LVGL lock.
    lv_display_t* disp = ctx->lvgl_display;
    if (disp == nullptr) {
        out_result.failure_reason = "display_unavailable";
        return ScreenMirrorCaptureStatus::kFailed;
    }
    uint16_t width = 0;
    uint16_t height = 0;
    size_t encoded_bytes = 0;
    {
        ScopedMirrorUiLock ui_lock(ctx->ui, kCompactLvglLockTimeoutMs);
        if (!ui_lock.locked()) {
            return ScreenMirrorCaptureStatus::kNotReady;
        }
        const int32_t w = lv_display_get_horizontal_resolution(disp);
        const int32_t h = lv_display_get_vertical_resolution(disp);
        if (w <= 0 || h <= 0 || w > kScreenMirrorMaxDimension || h > kScreenMirrorMaxDimension) {
            out_result.failure_reason = "invalid_geometry";
            return ScreenMirrorCaptureStatus::kFailed;
        }
        width = static_cast<uint16_t>(w);
        height = static_cast<uint16_t>(h);

        if (ctx->hide_private_content != nullptr) {
            ctx->hide_private_content(ctx->hide_private_content_context);
        }

        CompactFlushCaptureState flush_state(width, height, payload_dst, payload_capacity);
        lv_display_add_event_cb(disp, &OnCompactFlushStart, LV_EVENT_FLUSH_START, &flush_state);
        if (lv_obj_t* active = lv_display_get_screen_active(disp); active != nullptr) {
            lv_obj_invalidate(active);
        }
        if (lv_obj_t* bottom = lv_display_get_layer_bottom(disp); bottom != nullptr) {
            lv_obj_invalidate(bottom);
        }
        if (lv_obj_t* top = lv_display_get_layer_top(disp); top != nullptr) {
            lv_obj_invalidate(top);
        }
        if (lv_obj_t* sys = lv_display_get_layer_sys(disp); sys != nullptr) {
            lv_obj_invalidate(sys);
        }
        lv_refr_now(disp);
        lv_display_remove_event_cb_with_user_data(disp, &OnCompactFlushStart, &flush_state);

        if (flush_state.failed || flush_state.expected_next_y != height ||
            !flush_state.rle.Finish() || flush_state.rle.written() == 0) {
            out_result.failure_reason = flush_state.rle.overflow() ? "rle_budget_exceeded"
                                                                   : "compact_flush_incomplete";
            return ScreenMirrorCaptureStatus::kFailed;
        }
        encoded_bytes = flush_state.rle.written();
    }

    out_result.source_sequence = ++ctx->compact_sequence;
    out_result.width = width;
    out_result.height = height;
    out_result.codec = ScreenMirrorCodec::kRleRgb565;
    out_result.payload_len = encoded_bytes;
    out_result.privacy_masked = true;
    return ScreenMirrorCaptureStatus::kCapturedEncodedPayload;
}

void AttachScreenMirrorDiagnostic(SerialProvisioningService& serial_provisioning) {
    static ScreenMirrorDiagnostic screen_mirror_diagnostic({
        .context = &g_mirror_ctx,
        .now_us = MirrorNowUs,
        .busy_reason = MirrorBusyReason,
        .heap_snapshot = MirrorReadHeap,
        .alloc_buffer = MirrorAllocBuffer,
        .free_buffer = MirrorFreeBuffer,
        .start_capture = MirrorStartCapture,
        .stop_capture = MirrorStopCapture,
        .capture_frame = MirrorCaptureFrame,
        .write_serial = MirrorWriteSerial,
        .wake_pump = MirrorWakeMainLoop,
    });
    g_screen_mirror_diagnostic = &screen_mirror_diagnostic;

    serial_provisioning.RegisterReleaseDiagnostic({
        .context = &screen_mirror_diagnostic,
        .handle_line = [](void* ctx, std::string_view line) {
            return static_cast<ScreenMirrorDiagnostic*>(ctx)->HandleSerialLine(line);
        },
    });
}
#endif  // RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR

#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING && RODAKOS_RELEASE_DIAG_HAS_SERIAL_PROVISIONING
// Installed only with a LAN service, which outlives the serial task that calls this.
bool HandleLanOnboardingTestCommand(const std::string& command) {
    if (g_state.lan_onboarding == nullptr) return false;
    if (command == "discover") return g_state.lan_onboarding->StartDiscovery();
    if (command == "cancel") {
        g_state.lan_onboarding->Cancel();
        return true;
    }
    const auto snapshot = g_state.lan_onboarding->Snapshot();
    if (command == "status") {
        ESP_LOGI(TAG, "LAN onboarding status: phase=%d servers=%u code=%s message=%s",
                 static_cast<int>(snapshot.phase), static_cast<unsigned>(snapshot.servers.size()),
                 snapshot.code.c_str(), snapshot.message.c_str());
        return true;
    }
    if (command.rfind("connect ", 0) == 0) {
        const size_t index = std::strtoul(command.c_str() + 8, nullptr, 10);
        return index < snapshot.servers.size() &&
               g_state.lan_onboarding->Connect(snapshot.servers[index]);
    }
    if (command.rfind("manual ", 0) == 0) {
        char address[48] = {};
        unsigned port = 0;
        return std::sscanf(command.c_str() + 7, "%47s %u", address, &port) == 2 && port > 0 &&
               port < 65536 &&
               g_state.lan_onboarding->ConnectManual(address, static_cast<uint16_t>(port));
    }
    return false;
}
#endif

}  // namespace

void InstallReleaseTestDiagnostics(const ReleaseTestServices& services) {
    g_state.ota = &services.ota;
    g_state.camera = &services.camera;
    g_state.webrtc_camera = &services.webrtc_camera;
    g_state.webrtc_display = &services.webrtc_display;
    g_state.recording = services.recording;
    g_state.audio = &services.audio;
    g_state.audio_focus = &services.audio_focus;
    g_state.voice_assistant = &services.voice_assistant;
    g_state.voice_wake = services.voice_wake;
    g_state.mqtt = &services.mqtt;
#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING
    g_state.lan_onboarding = services.lan_onboarding;
#endif

#if defined(RODAKOS_RELEASE_DIAG_HAS_VOICE) && RODAKOS_RELEASE_DIAG_HAS_VOICE && \
    RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE
    if (services.voice_wake != nullptr) {
        static VoiceLifecycleDiagnostic voice_lifecycle_diagnostic({
            .busy_reason = BusyReason,
            .snapshot = CollectSnapshot,
            .wake_state = ReadWakeState,
            .deinit = DeinitWake,
            .restart = RestartWake,
            .emit = PrintVoiceLifecycleEvent,
        });
        g_voice_lifecycle_diagnostic = &voice_lifecycle_diagnostic;
    }
#endif

#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR
    g_mirror_ctx.display_service = services.display_service;
    g_mirror_ctx.webrtc_display = &services.webrtc_display;
    g_mirror_ctx.ui = services.ui;
    g_mirror_ctx.lvgl_display = static_cast<lv_display_t*>(services.lvgl_display);
    g_mirror_ctx.hide_private_content = services.hide_private_content;
    g_mirror_ctx.hide_private_content_context = services.hide_private_content_context;
    g_mirror_ctx.wake_main_loop = services.wake_main_loop;
    g_mirror_ctx.wake_main_loop_context = services.wake_main_loop_context;
#endif

#if RODAKOS_RELEASE_DIAG_HAS_SERIAL_PROVISIONING
    if (services.serial_provisioning == nullptr) {
        ESP_LOGW(TAG, "RODAKOS_RELEASE_TESTS active without serial provisioning: no serial commands");
        return;
    }
    auto& serial_provisioning = *services.serial_provisioning;
#if defined(RODAKOS_RELEASE_DIAG_HAS_VOICE) && RODAKOS_RELEASE_DIAG_HAS_VOICE && \
    RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE
    if (g_voice_lifecycle_diagnostic != nullptr) {
        serial_provisioning.RegisterReleaseDiagnostic({
            .context = g_voice_lifecycle_diagnostic,
            .handle_line = [](void* ctx, std::string_view line) {
                return static_cast<VoiceLifecycleDiagnostic*>(ctx)->HandleSerialLine(line);
            },
            .mutation_block_reason = [](void* ctx, std::string_view line) -> const char* {
                return static_cast<VoiceLifecycleDiagnostic*>(ctx)->BlocksSerialMutation(line)
                           ? "voice_cycle_busy"
                           : nullptr;
            },
        });
    }
#endif
    serial_provisioning.RegisterReleaseDiagnostic({
        .handle_line = [](void*, std::string_view line) {
#if defined(RODAKOS_RELEASE_DIAG_HAS_UI) && RODAKOS_RELEASE_DIAG_HAS_UI
            constexpr std::string_view kLvglAllocFailPrefix =
                "RODAK_RELEASE_TEST_V1 lvgl_alloc_fail ";
            if (line.substr(0, kLvglAllocFailPrefix.size()) == kLvglAllocFailPrefix) {
                const std::string arguments(line.substr(kLvglAllocFailPrefix.size()));
                char* end = nullptr;
                const unsigned long skip = std::strtoul(arguments.c_str(), &end, 10);
                const unsigned long count =
                    end != nullptr && *end == ' ' ? std::strtoul(end + 1, nullptr, 10) : 1;
                ArmLvglAllocationFailure(static_cast<uint32_t>(skip), static_cast<uint32_t>(count));
                return true;
            }
#endif
#if defined(RODAKOS_RELEASE_DIAG_HAS_VOICE) && RODAKOS_RELEASE_DIAG_HAS_VOICE
            if (line == "RODAK_RELEASE_TEST_V1 voice_prepare_take") {
                PrintVoicePreparePrioritySnapshot();
                return true;
            }
#endif
            return false;
        },
    });
#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR
    AttachScreenMirrorDiagnostic(serial_provisioning);
#endif
    serial_provisioning.SetMqttDropCallback(
        []() { return g_state.mqtt->DropTransportForTest(); });
#if RODAKOS_RELEASE_DIAG_HAS_LAN_ONBOARDING
    // 硬件验收：discover / connect <index> / manual <ipv4> <port> / cancel / status
    if (g_state.lan_onboarding != nullptr) {
        serial_provisioning.SetLanOnboardingTestCallback(HandleLanOnboardingTestCommand);
    }
#endif
    ESP_LOGW(TAG, "RODAKOS_RELEASE_TESTS active: USB release diagnostics and screen mirror enabled");
#else
    ESP_LOGW(TAG, "RODAKOS_RELEASE_TESTS active without serial provisioning: no serial commands");
#endif
}

void InstallCompactReleaseScreenMirror(const CompactReleaseScreenMirrorConfig& config) {
#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR
    if (config.serial_provisioning == nullptr) {
        ESP_LOGW(TAG, "RODAKOS_RELEASE_TESTS active without serial provisioning: no compact mirror");
        return;
    }
    g_mirror_ctx.display_service = nullptr;
    g_mirror_ctx.webrtc_display = nullptr;
    g_mirror_ctx.ui = config.ui;
    g_mirror_ctx.lvgl_display = static_cast<lv_display_t*>(config.lvgl_display);
    g_mirror_ctx.hide_private_content = config.hide_private_content;
    g_mirror_ctx.hide_private_content_context = config.hide_private_content_context;
    g_mirror_ctx.wake_main_loop = config.wake_main_loop;
    g_mirror_ctx.wake_main_loop_context = config.wake_main_loop_context;
    AttachScreenMirrorDiagnostic(*config.serial_provisioning);
    ESP_LOGW(TAG, "RODAKOS_RELEASE_TESTS active: compact LVGL USB screen mirror enabled");
#else
    (void)config;
#endif
}

void PumpReleaseTestDiagnostics() {
#if defined(RODAKOS_RELEASE_DIAG_HAS_VOICE) && RODAKOS_RELEASE_DIAG_HAS_VOICE && \
    RODAKOS_RELEASE_DIAG_HAS_LOCAL_WAKE
    if (g_voice_lifecycle_diagnostic != nullptr) {
        g_voice_lifecycle_diagnostic->Pump();
    }
#endif
#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR
    if (g_screen_mirror_diagnostic != nullptr) {
        g_screen_mirror_diagnostic->Pump();
    }
#endif
}

uint32_t ReleaseTestDiagnosticWaitMs() {
    uint32_t wait_ms = 1000;
#if RODAKOS_RELEASE_DIAG_HAS_SCREEN_MIRROR
    if (g_screen_mirror_diagnostic != nullptr) {
        wait_ms = std::min(wait_ms, g_screen_mirror_diagnostic->RecommendedWaitMs());
    }
#endif
    return wait_ms;
}

}  // namespace rodakos
