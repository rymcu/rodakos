#include "delayed_recording_failure.h"
#include "phone_os/voice_assistant_service.h"

namespace rodakos_test {
// Only this host TU bypasses access checks to deliver a captured fault at its real endpoint.
// State is established by public Start/reconnect operations, never by private-field mutation.
void SubmitDelayedRecordingFailure(rodakos::VoiceAssistantService& service,
                                   uint32_t interaction_generation,
                                   uint32_t transport_generation) {
    service.FinishInteraction(rodakos::VoiceAssistantPhase::kError,
                              "Voice capture stopped unexpectedly", interaction_generation,
                              rodakos::CloudDiagnosticCode::kVoiceUnavailable, transport_generation);
}

bool TryTakeAssistantLock(rodakos::VoiceAssistantService& service) {
    if (xSemaphoreTake(service.mutex_, 0) != pdTRUE) return false;
    xSemaphoreGive(service.mutex_);
    return true;
}

void ReleaseLeakedAssistantLock(rodakos::VoiceAssistantService& service) {
    xSemaphoreGive(service.mutex_);
}

InboundLedger ReadInboundLedger(rodakos::VoiceAssistantService& service) {
    InboundLedger ledger;
    xSemaphoreTake(service.mutex_, portMAX_DELAY);
    ledger.events = service.inbound_events_.size();
    ledger.bytes = service.inbound_events_.bytes();
    service.inbound_events_.Any([&](const rodakos::VoiceInboundEvent& event) {
        ledger.payload_bytes += rodakos::VoiceInboundEventQueue::EventBytes(event);
        return false;
    });
    xSemaphoreGive(service.mutex_);
    return ledger;
}
}
