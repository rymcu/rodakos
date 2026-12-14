// CI-only link probe for the display-only WebRTC peer (ui+rtc+jpeg_alloc, no camera). It is not a
// product and is never flashed. The display service is bound to no LVGL display, so no capture,
// encoder task or peer connection starts; the rejected empty message and both destructors run only
// the idle paths.
#include <cstdint>

#include <esp_log.h>

#include "phone_os/display_service.h"
#include "phone_os/webrtc_display_service.h"

namespace {
constexpr const char* TAG = "RtcDisplayProbe";
}  // namespace

extern "C" void app_main(void) {
    rodakos::DisplayService display(nullptr);
    rodakos::WebRtcDisplayService peer(&display);
    const uint8_t empty = 0;
    const bool accepted = peer.HandleRemoteMessage(ESP_PEER_MSG_TYPE_SDP, &empty, 0);
    ESP_LOGI(TAG, "display peer running=%d accepted=%d lifecycle=%u", peer.IsRunning() ? 1 : 0,
             accepted ? 1 : 0, static_cast<unsigned>(peer.ObserveLifecycle()));
}
