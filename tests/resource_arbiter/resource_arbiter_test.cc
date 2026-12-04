#include "phone_os/resource_arbiter.h"

#include "test_framework.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace {

using rodakos::ArbitratedResource;
using rodakos::ResourceBit;
using rodakos::ResourceConsumer;
using rodakos::ResourceMask;

constexpr ResourceMask kOta = ResourceBit(ArbitratedResource::kOtaUpdate);
constexpr ResourceMask kFocus = ResourceBit(ArbitratedResource::kVoiceFocus);
constexpr ResourceMask kTransport = ResourceBit(ArbitratedResource::kVoiceTransport);
constexpr ResourceMask kRecorder = ResourceBit(ArbitratedResource::kVoiceRecorder);
constexpr ResourceMask kDisplay = ResourceBit(ArbitratedResource::kRemoteDisplayStream);
constexpr ResourceMask kCamera = ResourceBit(ArbitratedResource::kRemoteCameraStream);
constexpr ResourceMask kAppearance = ResourceBit(ArbitratedResource::kAppearanceUpdate);

bool LegacyAppearanceGate(bool ota, bool focus, bool transport, bool recorder, bool display,
                          bool camera) {
    return ota || focus || transport || recorder || display || camera;
}

bool LegacyInboxGate(bool ota, bool focus, bool transport, bool recorder, bool display, bool camera,
                     bool appearance) {
    return ota || focus || transport || recorder || display || camera || appearance;
}

std::string ReadSource(const char* path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return {};
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

RODAK_TEST("resource arbiter policy matches legacy Appearance and Inbox gates in every state") {
    for (uint32_t bits = 0; bits < (1u << 7); ++bits) {
        const bool ota = (bits & 1u) != 0;
        const bool focus = (bits & 2u) != 0;
        const bool transport = (bits & 4u) != 0;
        const bool recorder = (bits & 8u) != 0;
        const bool display = (bits & 16u) != 0;
        const bool camera = (bits & 32u) != 0;
        const bool appearance = (bits & 64u) != 0;

        const ResourceMask active =
            (ota ? kOta : 0) | rodakos::VoiceSessionMask(focus, transport, recorder) |
            (display ? kDisplay : 0) | (camera ? kCamera : 0) | (appearance ? kAppearance : 0);

        RODAK_CHECK_EQ(rodakos::ShouldDefer(ResourceConsumer::kAppearanceUpdate, active),
                       LegacyAppearanceGate(ota, focus, transport, recorder, display, camera));
        RODAK_CHECK_EQ(
            rodakos::ShouldDefer(ResourceConsumer::kInboxSync, active),
            LegacyInboxGate(ota, focus, transport, recorder, display, camera, appearance));
    }
}

RODAK_TEST("resource arbiter policy keeps the Appearance to Inbox yield one-way") {
    RODAK_CHECK_FALSE(rodakos::ShouldDefer(ResourceConsumer::kAppearanceUpdate, kAppearance));
    RODAK_CHECK(rodakos::ShouldDefer(ResourceConsumer::kInboxSync, kAppearance));
    static_assert((rodakos::YieldMaskFor(ResourceConsumer::kAppearanceUpdate) & kAppearance) == 0,
                  "Appearance must not wait for its own worker");
    static_assert((rodakos::YieldMaskFor(ResourceConsumer::kInboxSync) & kAppearance) != 0,
                  "Inbox must yield to an Appearance update");
}

RODAK_TEST("resource arbiter maps voice state flags to resource bits") {
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(false, false, false), ResourceMask{0});
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(true, false, false), kFocus);
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(false, true, false), kTransport);
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(false, false, true), kRecorder);
    RODAK_CHECK_EQ(rodakos::VoiceSessionMask(true, true, true), rodakos::kVoiceSessionResources);
}

RODAK_TEST("resource arbiter header is pure policy without locks, threads or dynamic probes") {
    constexpr const char* kForbidden[] = {
        "std::mutex",            "lock_guard",               "unique_lock",
        "std::thread",           "condition_variable",       ".join(",
        "std::shared_ptr",       "PreemptionHook",           "PrepareVoiceTransport",
        "VoiceTransportPreparation", "NextVoiceTransportStep", "CameraStopContext",
        "std::function<",        "class ResourceArbiter",
    };
    const std::string text = ReadSource(RESOURCE_ARBITER_HEADER);
    RODAK_CHECK_FALSE(text.empty());
    for (const char* token : kForbidden) {
        if (text.find(token) != std::string::npos) {
            std::fprintf(stderr, "%s contains %s\n", RESOURCE_ARBITER_HEADER, token);
        }
        RODAK_CHECK_EQ(text.find(token), std::string::npos);
    }
}

}  // namespace
