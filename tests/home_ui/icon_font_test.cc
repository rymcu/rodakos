#include "test_framework.h"

#include <rodakos_icons.h>

#include <lvgl.h>

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string_view>

// The other Home UI tests use a Montserrat-only font fake. These checks link the generated
// production icon fonts so glyph coverage and placement are tested on the real data.
extern "C" const lv_font_t rodakos_icons_20_4;
extern "C" const lv_font_t rodakos_icons_30_4;

namespace {

// Each ICON_* macro must be exactly one four-byte UTF-8 letter in plane 15.
uint32_t DecodeUtf8(std::string_view text) {
    RODAK_CHECK_EQ(text.size(), 4U);
    const auto byte = [&](size_t index) { return static_cast<uint8_t>(text[index]); };
    RODAK_CHECK_EQ(byte(0) & 0xF8U, 0xF0U);
    uint32_t letter = byte(0) & 0x07U;
    for (size_t index = 1; index < 4; ++index) {
        RODAK_CHECK_EQ(byte(index) & 0xC0U, 0x80U);
        letter = (letter << 6) | (byte(index) & 0x3FU);
    }
    RODAK_CHECK(letter >= 0xF0000U && letter <= 0xFFFFDU);
    return letter;
}

// Iconify icons are drawn centered in their square viewBox. lv_font_conv rounds the box to
// whole pixels, so the side gaps may differ by one pixel, and an edge-to-edge icon (WiFi) may
// overhang its advance by one pixel on each side. A larger imbalance means the font lost the
// left side bearing and the icon sits against the left edge of its advance.
void CheckCenteredGlyph(const lv_font_t& font, std::string_view icon) {
    const uint32_t letter = DecodeUtf8(icon);
    lv_font_glyph_dsc_t glyph{};
    RODAK_CHECK(lv_font_get_glyph_dsc(&font, &glyph, letter, 0));
    RODAK_CHECK(glyph.resolved_font == &font);
    RODAK_CHECK_FALSE(glyph.is_placeholder);
    const int32_t left = glyph.ofs_x;
    const int32_t right = static_cast<int32_t>(glyph.adv_w) - glyph.box_w - glyph.ofs_x;
    RODAK_CHECK(left >= -1);
    RODAK_CHECK(right >= -1);
    RODAK_CHECK(std::abs(left - right) <= 1);
}

}  // namespace

RODAK_TEST("every UI icon is in the 20px font and centered in its advance") {
    for (const char* icon : {
             ICON_ARROW_DOWN, ICON_ARROW_LEFT, ICON_ARROW_RIGHT, ICON_ARROW_UP, ICON_ASSISTANT,
             ICON_BATTERY_CHARGING, ICON_BATTERY_EMPTY, ICON_BATTERY_FULL, ICON_BATTERY_HALF,
             ICON_BATTERY_UNKNOWN, ICON_BRIGHTNESS, ICON_CALENDAR, ICON_CAMERA, ICON_CHECK,
             ICON_CHEVRON_LEFT, ICON_CHEVRON_RIGHT, ICON_CHIP, ICON_CLOCK, ICON_CLOSE, ICON_CLOUD,
             ICON_COMPASS, ICON_EDIT, ICON_FOLDER, ICON_GLOBE, ICON_HOME, ICON_IMAGE, ICON_INFO,
             ICON_KEY, ICON_LIGHT, ICON_LINK, ICON_LOCK, ICON_MICROPHONE, ICON_MOON, ICON_MUSIC,
             ICON_PALETTE, ICON_PAUSE, ICON_PLAY, ICON_POWER, ICON_REFRESH, ICON_REPEAT, ICON_SETTINGS,
             ICON_SHUFFLE, ICON_SIGNAL, ICON_SKIP_BACK, ICON_SKIP_FORWARD, ICON_STOP,
             ICON_STORAGE, ICON_VOLUME, ICON_WIFI, ICON_WIFI_OFF}) {
        CheckCenteredGlyph(rodakos_icons_20_4, icon);
    }
}

RODAK_TEST("desktop icons are in the 30px font and centered in their advance") {
    for (const char* icon : {
             ICON_SETTINGS, ICON_INFO, ICON_MUSIC, ICON_CAMERA, ICON_MICROPHONE, ICON_CALENDAR,
             ICON_COMPASS, ICON_ASSISTANT, ICON_LIGHT, ICON_CLOCK, ICON_IMAGE, ICON_POWER,
             ICON_FOLDER, ICON_STORAGE, ICON_PALETTE}) {
        CheckCenteredGlyph(rodakos_icons_30_4, icon);
    }
}

#if defined(RODAK_FONT_VARIANT) && RODAK_FONT_VARIANT
// Built once per resolved font recipe with the production PhoneFontsInit, Calendar and BootAnimation
// (tests/home_ui/CMakeLists.txt). RODAK_FONT_EXPECT_* is the recipe; the sources only see sdkconfig.h
// or, without one, the host -DCONFIG_*=0 overrides.
#include <array>
#include <atomic>
#include <cstddef>
#include <ctime>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "phone_os/phone_app_context.h"
#include "phone_os/phone_app_registry.h"
#include "phone_os/phone_navigation.h"
#include "phone_os/phone_services.h"
#include "phone_os/time_service.h"
#include "phone_ui/phone_fonts.h"
#include "phone_ui/phone_ui.h"
#include "phone_ui/rodakos_theme.h"
#include "rodak_appearance_assets.h"
#include "settings.h"

#include <src/others/test/lv_test.h>

#define private public
#include "apps/calendar/calendar_app.h"
#include "phone_ui/boot_animation.h"
#undef private

#if RODAK_FONT_EXPECT_CJK
extern "C" const lv_font_t font_puhui_16_4;
#endif
#if RODAK_FONT_EXPECT_LUNAR
extern "C" const lv_font_t font_puhui_lunar_12_4;
#endif
#if RODAK_FONT_EXPECT_BOOT_LOGO
extern "C" const lv_font_t font_edix_36_4;
#endif

namespace {

uint32_t NextLetter(std::string_view text, size_t& index) {
    const auto byte = [&](size_t at) { return static_cast<uint8_t>(text[at]); };
    const uint8_t lead = byte(index);
    size_t length = lead < 0x80U ? 1 : (lead & 0xE0U) == 0xC0U ? 2 : (lead & 0xF0U) == 0xE0U ? 3 : 4;
    RODAK_CHECK(index + length <= text.size());
    uint32_t letter = length == 1 ? lead : length == 2 ? (lead & 0x1FU) : length == 3 ? (lead & 0x0FU) : (lead & 0x07U);
    for (size_t at = 1; at < length; ++at) letter = (letter << 6) | (byte(index + at) & 0x3FU);
    index += length;
    return letter;
}

// The font a label draws the letter with, or nullptr when no font in its chain has it.
const lv_font_t* ResolvedFont(const lv_font_t* font, uint32_t letter) {
    lv_font_glyph_dsc_t glyph{};
    if (!lv_font_get_glyph_dsc(font, &glyph, letter, 0) || glyph.is_placeholder) return nullptr;
    return glyph.resolved_font;
}

// The chain from font in order; fails on a cycle instead of looping in LVGL.
std::vector<const lv_font_t*> Chain(const lv_font_t* font) {
    std::vector<const lv_font_t*> chain;
    for (const lv_font_t* at = font; at != nullptr; at = at->fallback) {
        for (const lv_font_t* seen : chain) RODAK_CHECK(seen != at);
        chain.push_back(at);
        RODAK_CHECK(chain.size() <= 4U);
    }
    return chain;
}

const lv_font_t* ExpectedCjk() {
#if RODAK_FONT_EXPECT_CJK
    return &font_puhui_16_4;
#else
    return nullptr;
#endif
}

// 2026-11-26 10:00 UTC, as in tests/calendar_ui.
constexpr std::time_t kCalendarToday = 1795687200;

}  // namespace

RODAK_TEST("text fonts fall back Montserrat to icons to the CJK leaf without a cycle") {
    const lv_font_t* cjk = ExpectedCjk();
    const std::array<std::pair<const lv_font_t*, const lv_font_t*>, 3> texts = {{
        {&phone_font_12, &lv_font_montserrat_12},
        {&phone_font_14, &lv_font_montserrat_14},
        {&phone_font_18, &lv_font_montserrat_18},
    }};
    for (const auto& [text, montserrat] : texts) {
        const auto chain = Chain(text);
        RODAK_CHECK_EQ(chain.size(), cjk != nullptr ? 3U : 2U);
        RODAK_CHECK(chain[1] == PhoneIconFont());
        if (cjk != nullptr) RODAK_CHECK(chain[2] == cjk);
        RODAK_CHECK(text->get_glyph_dsc == montserrat->get_glyph_dsc);
        RODAK_CHECK(text->dsc == montserrat->dsc);
        RODAK_CHECK_EQ(text->line_height, montserrat->line_height);
        RODAK_CHECK(ResolvedFont(text, 'A') == text);
        RODAK_CHECK(ResolvedFont(text, DecodeUtf8(ICON_CALENDAR)) == PhoneIconFont());
        RODAK_CHECK(ResolvedFont(text, 0x65E5U) == cjk);  // 日
    }
    RODAK_CHECK(PhoneIconFont()->dsc == rodakos_icons_20_4.dsc);
    RODAK_CHECK(PhoneIconFontLarge() == &rodakos_icons_30_4);
    RODAK_CHECK(PhoneIconFontLarge()->fallback == nullptr);
    // A second call keeps the composites, which live labels already point at.
    const lv_font_t* fallback = phone_font_14.fallback;
    PhoneFontsInit();
    RODAK_CHECK(phone_font_14.fallback == fallback);
}

RODAK_TEST("boot wordmark draws every letter with its resolved logo font") {
#if RODAK_FONT_EXPECT_BOOT_LOGO
    const lv_font_t& logo = font_edix_36_4;
#else
    const lv_font_t& logo = lv_font_montserrat_18;
#endif
    RODAK_CHECK(phone_font_logo.dsc == logo.dsc);
    RODAK_CHECK_EQ(phone_font_logo.line_height, logo.line_height);
    RODAK_CHECK(Chain(&phone_font_logo).size() == 1U);

    PhoneUi ui(320, 240);
    {
        BootAnimation animation(ui);
        RODAK_CHECK(animation.Start());
        for (lv_obj_t* letter : animation.logo_letters_) {
            RODAK_CHECK(letter != nullptr);
            const lv_font_t* font = lv_obj_get_style_text_font(letter, LV_PART_MAIN);
            RODAK_CHECK(font == &phone_font_logo);
            const char* text = lv_label_get_text(letter);
            RODAK_CHECK_EQ(std::string_view(text).size(), 1U);
            RODAK_CHECK(ResolvedFont(font, static_cast<uint8_t>(text[0])) == font);
        }
        lv_test_wait(40);
        animation.Stop();
    }
    lv_obj_clean(lv_layer_top());
}

RODAK_TEST("Calendar lunar cells use the lunar leaf or the 12px text chain") {
    setenv("TZ", "UTC", 1);
    tzset();
    calendar_test::time_valid = true;
    calendar_test::now = kCalendarToday;
    calendar_test::sync_status = TimeSyncStatus::kReset;
    rodakos_theme_init(RODAKOS_THEME_DARK);
    PhoneUi ui{320, 240};
    PhoneNavigation navigation;
    PhoneAppRegistry registry;
    PhoneServices services;
    Settings settings;
    PhoneAppContext context{ui, navigation, registry, services, settings};
    {
        CalendarApp app;
        RODAK_CHECK(app.OnCreate(context));
        lv_test_wait(20);
        lv_obj_update_layout(lv_screen_active());
#if RODAK_FONT_EXPECT_LUNAR
        const lv_font_t* lunar_font = &font_puhui_lunar_12_4;
#else
        const lv_font_t* lunar_font = &phone_font_12;
#endif
        size_t drawn = 0;
        size_t missing = 0;
        for (const auto& cell : app.cells_) {
            RODAK_CHECK(lv_obj_get_style_text_font(cell.lunar, LV_PART_MAIN) == lunar_font);
            const std::string_view text = lv_label_get_text(cell.lunar);
            RODAK_CHECK_FALSE(text.empty());
            for (size_t index = 0; index < text.size();) {
                const uint32_t letter = NextLetter(text, index);
                const lv_font_t* resolved = ResolvedFont(lunar_font, letter);
                if (RODAK_FONT_EXPECT_LUNAR) {
                    RODAK_CHECK(resolved == lunar_font);
                } else {
                    // Without the lunar leaf the CJK leaf is the only font with these letters.
                    RODAK_CHECK(resolved == ExpectedCjk());
                }
                if (resolved != nullptr) {
                    ++drawn;
                } else {
                    ++missing;
                }
            }
        }
        if (RODAK_FONT_EXPECT_LUNAR || RODAK_FONT_EXPECT_CJK) {
            RODAK_CHECK(drawn > 0U && missing == 0U);
        } else {
            RODAK_CHECK(drawn == 0U && missing > 0U);
        }
        // The month still renders a frame with the letters the chain cannot draw.
        lv_refr_now(nullptr);
        app.OnDestroy();
    }
    lv_test_wait(20);
    lv_obj_clean(lv_screen_active());
}
#endif
