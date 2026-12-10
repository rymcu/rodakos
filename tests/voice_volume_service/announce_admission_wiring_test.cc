#include "test_framework.h"

#include <fstream>
#include <iterator>
#include <string>

// main.cc depends on ESP-IDF, LVGL and Board Manager and cannot link on the host. This test
// reads its announce wiring block and checks that every production hook reaches the admission
// object the voice_volume_service wiring tests drive against the real Assistant service.
namespace {
std::string ReadMain() {
    std::ifstream file(RODAK_MAIN_SOURCE);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string AnnounceBlock(const std::string& source) {
    const auto begin = source.find("using AnnounceAdmission =");
    const auto end = source.find("SetVoiceAnnounceHandler(", begin);
    if (begin == std::string::npos || end == std::string::npos) return {};
    const auto close = source.find("});", end);
    return close == std::string::npos ? std::string() : source.substr(begin, close + 3 - begin);
}

bool Has(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}
}

RODAK_TEST("main announce wiring routes every production hook through the admission object") {
    const auto source = ReadMain();
    RODAK_CHECK_FALSE(source.empty());
    const auto block = AnnounceBlock(source);
    RODAK_CHECK_FALSE(block.empty());
    RODAK_CHECK(Has(block, "rodakos::VoiceAnnounceAdmission<rodakos::VoiceAssistantService>"));
    RODAK_CHECK(Has(block, "static AnnounceAdmission announce_admission(voice_assistant_service)"));
    RODAK_CHECK(Has(block, ".callback = [](void*) { announce_admission.OnTimer(); }"));
    RODAK_CHECK(Has(block, ".now_us = [] { return esp_timer_get_time(); }"));
    RODAK_CHECK(Has(block, "rodakos::AudioPlaybackStatus::kPlaying"));
    RODAK_CHECK(Has(block, "return device_cloud_config_service.BindingEpoch();"));
    RODAK_CHECK(Has(block, ".binding_epoch = ["));
    // The final announce commit runs inside the cloud binding fence.
    RODAK_CHECK(Has(block, "(uint32_t epoch,") ||
                Has(block, "(uint32_t epoch, void (*commit)(void*), void* context)"));
    RODAK_CHECK(Has(block, ".commit_if_binding = ["));
    RODAK_CHECK(Has(block, "return device_cloud_config_service.RunIfBindingCurrent(epoch, commit, context);"));
    // Each queued wake call captures only its ticket, so a dropped or stale call owns nothing.
    RODAK_CHECK(Has(block, ".queue_immediate = [](uint32_t ticket)"));
    RODAK_CHECK(Has(block, "[ticket] { announce_admission.RunImmediate(ticket); }"));
    RODAK_CHECK(Has(block, ".queue_deferred = [](uint32_t ticket)"));
    RODAK_CHECK(Has(block, "[ticket] { announce_admission.RunDeferred(ticket); }"));
    RODAK_CHECK_FALSE(Has(block, "RunImmediate();"));
    RODAK_CHECK_FALSE(Has(block, "RunDeferred();"));
    RODAK_CHECK(Has(block, "esp_timer_start_once(deferred_announce_timer"));
    RODAK_CHECK(Has(block, "announce_admission.OnAssistantIdle(record)"));
    RODAK_CHECK(Has(block, "return announce_admission.Admit(announce_seq, urgent, binding_epoch);"));
    // The MQTT and timer paths do no session work of their own.
    RODAK_CHECK_FALSE(Has(block, "StartAnnounce"));
    RODAK_CHECK_FALSE(Has(block, "StartInteraction"));
    // No other main.cc path starts an announce or defers one around the admission object.
    RODAK_CHECK_FALSE(Has(source, "StartAnnounce("));
    RODAK_CHECK_FALSE(Has(source, "DeferAnnounceUnlessIdle("));
}
