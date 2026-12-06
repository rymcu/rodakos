#pragma once

#include <cstddef>
#include <cstdint>

namespace rodakos { class VoiceAssistantService; }
namespace rodakos_test {
void SubmitDelayedRecordingFailure(rodakos::VoiceAssistantService& service,
                                   uint32_t interaction_generation,
                                   uint32_t transport_generation);

// Zero-wait take of the service mutex_, given back at once when it succeeds; never blocks.
bool TryTakeAssistantLock(rodakos::VoiceAssistantService& service);
// Gives mutex_ back from the thread that still owns it, so a leaked-lock failure can report
// and let the fixture stop instead of hanging.
void ReleaseLeakedAssistantLock(rodakos::VoiceAssistantService& service);

struct InboundLedger {
    size_t events = 0;
    size_t bytes = 0;
    size_t payload_bytes = 0;
};
InboundLedger ReadInboundLedger(rodakos::VoiceAssistantService& service);
}
