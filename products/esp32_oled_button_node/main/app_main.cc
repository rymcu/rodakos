#include "iot_kit/ssd1306_i2c_oled.h"
#include "oled_button_app.h"
#include "phone_os/rodakos_platform.h"
#include "rodakos_adapters/board_device_adapter.h"
#include "rodakos_compose_generated.h"
#include "standard_product_runtime.h"

namespace {

static_assert(static_cast<uint8_t>(rodakos::BoardButtonEvent::kSingleClick) ==
              rodak::oled_button::kButtonSubkindSingleClick);
static_assert(static_cast<uint8_t>(rodakos::BoardButtonEvent::kDoubleClick) ==
              rodak::oled_button::kButtonSubkindDoubleClick);
static_assert(static_cast<uint8_t>(rodakos::BoardButtonEvent::kLongPressStart) ==
              rodak::oled_button::kButtonSubkindLongPress);

RODAK_EXT_BSS rodak::oled_button::OledButtonAppState g_app_state{};
RODAK_EXT_BSS rodakos::Ssd1306DisplaySession g_oled_session(
    RODAK_SSD1306_BOARD_DEVICE(oled_display),
    &g_app_state,
    rodak::oled_button::OledButtonAppState::ReadUiRevisionThunk,
    rodak::oled_button::RenderOledButtonScreenThunk);

}  // namespace

extern "C" void app_main(void) {
    const rodak::StandardDisplayHooks display_hooks = g_oled_session.MakeStandardDisplayHooks();
    (void)rodak::RunStandardProduct(rodak::oled_button::kOledButtonAppDescriptor,
                                    &g_app_state,
                                    rodak::generated::ComposeStandard,
                                    rodak::generated::GetProductSpec(),
                                    &display_hooks);
}
