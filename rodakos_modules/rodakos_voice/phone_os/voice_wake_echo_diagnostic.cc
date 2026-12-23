#include "phone_os/voice_wake_echo_diagnostic.h"

#include "phone_os/audio_output_service.h"
#include "phone_os/voice_features.h"
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
#include "phone_os/voice_audio_frontend.h"
#include "phone_os/wake_echo_onset.h"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace rodakos {
namespace {
constexpr const char* TAG = "WakeEchoDiagnostic";
constexpr const char* kOwner = "wake-echo-diagnostic";
constexpr uint32_t kSampleRate = 16000;
constexpr size_t kBlockSamples = 320;
constexpr uint32_t kMaxSeconds = 600;

struct EchoRequest {
    AudioOutputService* output = nullptr;
    uint32_t seconds = 0;
    float amplitude = 0.0F;
    VoiceAudioFrontend* onset = nullptr;
};

std::atomic<bool> running{false};
std::atomic<bool> stop_requested{false};
EchoRequest request;

// Band-limited noise (two one-pole sections, roughly 300 Hz–3 kHz) under a 4 Hz syllable
// envelope: speech-like echo energy without any intelligible content to wake on.
void EchoTask(void*) {
    const EchoRequest active = request;
    uint32_t seed = 0x13579BDFU;
    float low = 0.0F, high_state = 0.0F, previous = 0.0F;
    const float low_alpha = 1.0F - std::exp(-2.0F * 3.14159265F * 3000.0F / kSampleRate);
    const float high_alpha = std::exp(-2.0F * 3.14159265F * 300.0F / kSampleRate);
    std::vector<int16_t> block(kBlockSamples);
    const int64_t end_us = esp_timer_get_time() + static_cast<int64_t>(active.seconds) * 1000000;
    uint64_t sample_index = 0;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
    WakeEchoDuckController duck_controller;
#endif
    bool ok = true;
    ESP_LOGI(TAG, "Echo playback started: seconds=%u amplitude=%.3f duck=%d",
             static_cast<unsigned>(active.seconds), static_cast<double>(active.amplitude),
             active.onset ? 1 : 0);
    while (ok && !stop_requested.load() && esp_timer_get_time() < end_us) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
        if (active.onset) {
            const auto step = duck_controller.Step(
                active.onset->TakeWakeEchoOnset(),
                [&](int ceiling) { return active.output->LimitVolumeForOwner(kOwner, ceiling); });
            if (step.triggered) {
                ESP_LOGI(TAG, "Wake duck attack: sample=%u", static_cast<unsigned>(sample_index));
            }
            if (step.attack_unapplied) {
                ESP_LOGW(TAG, "Wake duck attack_unapplied: sample=%u target=%d",
                         static_cast<unsigned>(sample_index), step.target_ceiling);
            }
            if (step.ceiling_applied) {
                ESP_LOGI(TAG, "Wake duck ceiling=%d volume=%d",
                         step.applied_ceiling, active.output->volume());
                if (step.released) {
                    ESP_LOGI(TAG, "Wake duck release: sample=%u",
                             static_cast<unsigned>(sample_index));
                }
            }
            if (step.restore_exhausted) {
                ESP_LOGW(TAG, "Wake duck restore failed: applied=%d restore_failures=%u",
                         step.applied_ceiling,
                         static_cast<unsigned>(duck_controller.restore_failures()));
            }
        }
#endif
        for (auto& out : block) {
            seed = seed * 1664525U + 1013904223U;
            const float white =
                static_cast<float>(static_cast<int32_t>(seed >> 8) - (1 << 23)) / (1 << 23);
            low += low_alpha * (white - low);
            high_state = high_alpha * (high_state + low - previous);
            previous = low;
            const float t = static_cast<float>(sample_index++) / kSampleRate;
            const float envelope = 0.55F + 0.45F * std::sin(2.0F * 3.14159265F * 4.0F * t);
            const float value = std::max(-1.0F, std::min(1.0F, 4.0F * high_state * envelope));
            out = static_cast<int16_t>(value * active.amplitude * 32767.0F);
        }
        // Only actual PCM output loss (e.g., speaker ownership claimed by assistant/music) stops playback.
        ok = active.output->WriteForOwner(kOwner, block.data(),
                                          static_cast<int>(block.size() * sizeof(int16_t)));
    }
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
    if (active.onset && active.output->IsOpenForOwner(kOwner)) {
        if (!duck_controller.Finalize([&](int ceiling) {
                return active.output->LimitVolumeForOwner(kOwner, ceiling);
            })) {
            ESP_LOGW(TAG, "Wake duck final restore failed before close: restore_failures=%u",
                     static_cast<unsigned>(duck_controller.restore_failures()));
        }
    }
#endif
    active.output->CloseForOwner(kOwner);
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
    if (active.onset) active.onset->MonitorWakeEchoOnset(false);
    ESP_LOGI(TAG,
             "Echo playback finished: written_ms=%u reason=%s control_failures=%u "
             "unapplied_attacks=%u restore_failures=%u",
             static_cast<unsigned>(sample_index * 1000 / kSampleRate),
             !ok ? "output_lost" : stop_requested.load() ? "stopped" : "elapsed",
             static_cast<unsigned>(duck_controller.control_failures()),
             static_cast<unsigned>(duck_controller.unapplied_attack_windows()),
             static_cast<unsigned>(duck_controller.restore_failures()));
#else
    ESP_LOGI(TAG, "Echo playback finished: written_ms=%u reason=%s",
             static_cast<unsigned>(sample_index * 1000 / kSampleRate),
             !ok ? "output_lost" : stop_requested.load() ? "stopped" : "elapsed");
#endif
    running.store(false);
    vTaskDelete(nullptr);
}

bool ParseUnsigned(const std::string& text, uint32_t limit, uint32_t& value) {
    if (text.empty() || text.size() > 4) return false;
    value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    return value <= limit;
}
}  // namespace

bool StartWakeEchoDiagnostic(AudioOutputService& output, const std::string& arguments,
                             VoiceAudioFrontend* frontend) {
    const size_t space = arguments.find(' ');
    if (space == std::string::npos) return false;
    const size_t option = arguments.find(' ', space + 1);
    const bool duck = option != std::string::npos;
    if (duck && (!frontend || arguments.substr(option + 1) != "duck")) return false;
#if !(RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC)
    if (duck) return false;
#endif
    uint32_t seconds = 0;
    uint32_t attenuation_db = 0;
    if (!ParseUnsigned(arguments.substr(0, space), kMaxSeconds, seconds) ||
        (duck && seconds == 0) ||
        !ParseUnsigned(arguments.substr(space + 1, option - space - 1), 60, attenuation_db)) {
        return false;
    }
    if (seconds == 0) {
        stop_requested.store(true);
        return true;
    }
    bool expected = false;
    if (!running.compare_exchange_strong(expected, true)) return false;
    stop_requested.store(false);
    // Open here so the reply reports whether echo will really play; a busy speaker fails.
    if (!output.OpenForOwner(kOwner, kSampleRate, 1, 16)) {
        ESP_LOGW(TAG, "Echo playback unavailable: output busy");
        running.store(false);
        return false;
    }
    request.onset = duck ? frontend : nullptr;
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
    if (duck && !frontend->MonitorWakeEchoOnset(true)) {
        output.CloseForOwner(kOwner);
        running.store(false);
        return false;
    }
#endif
    request.output = &output;
    request.seconds = seconds;
    // The level argument is attenuation below full scale, so 12 means about -12 dBFS peaks.
    request.amplitude = std::pow(10.0F, -static_cast<float>(attenuation_db) / 20.0F);
    if (xTaskCreatePinnedToCore(EchoTask, "wake_echo", 4096, nullptr, 3, nullptr, 1) != pdPASS) {
#if RODAKOS_VOICE_HAS_DIAGNOSTICS && RODAKOS_VOICE_HAS_WAKE_AEC
        if (duck) frontend->MonitorWakeEchoOnset(false);
#endif
        output.CloseForOwner(kOwner);
        running.store(false);
        return false;
    }
    return true;
}

void StopWakeEchoDiagnostic(AudioOutputService& output) {
    if (!running.load()) return;
    stop_requested.store(true);
    // Release the speaker now so the caller's open succeeds; the task sees its next write fail.
    output.CloseForOwner(kOwner);
    for (int i = 0; i < 50 && running.load(); ++i) vTaskDelay(pdMS_TO_TICKS(10));
}

bool IsWakeEchoDiagnosticRunning() { return running.load(); }

}  // namespace rodakos
