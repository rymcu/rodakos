#include "phone_os/voice_dual_mic_sidechannel.h"
#include "phone_os/voice_features.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

// Compile the replay runner against the same trimmed voice features as the device.
static_assert(!RODAKOS_VOICE_HAS_LOCAL_WAKE && !RODAKOS_VOICE_HAS_WAKE_AEC &&
              !RODAKOS_VOICE_HAS_DIAGNOSTICS);

namespace rodakos {
extern float kInnovation;
}

// The host reader sends the volume and settling time in samples, followed
// by the four raw slots. Do not use the independently timed AFE recording.
int main(int argc, char** argv) {
    if (argc > 2) return 1;
    if (argc == 2) {
        char* end = nullptr;
        const float value = std::strtof(argv[1], &end);
        if (*end || !std::isfinite(value) || value <= 0.f) return 1;
        rodakos::kInnovation = value;
    }
    static_assert(std::endian::native == std::endian::little);
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    std::array<uint32_t, 2> config{};
    if (std::fread(config.data(), sizeof(uint32_t), 2, stdin) != 2 || config[0] > 100) return 1;
    rodakos::VoiceDualMicSidechannel detector;
    if (!detector.Start(true)) return 1;
    std::array<int16_t, 320 * 4> slots;
    size_t frames = 0;
    while (const auto bytes = std::fread(slots.data(), 1, sizeof(slots), stdin)) {
        if (bytes % 8) return 1;
        const auto count = bytes / 8;
        const auto before = detector.stats().candidates;
        detector.Process(slots.data(), count, static_cast<int>(config[0]), true, frames < config[1]);
        frames += count;
        if (detector.stats().candidates > before) std::printf("%zu\n", frames);
    }
    if (!frames || std::ferror(stdin)) return 1;
    std::printf("reference_windows=%u\n", static_cast<unsigned>(detector.stats().reference_windows));
    return 0;
}
