#include "test_framework.h"

#include <rodakos_icons.h>

#include <lvgl.h>

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string_view>

#if !defined(RODAK_FONT_EXPECT_ICON)
#define RODAK_FONT_EXPECT_ICON 1
#endif
#if !defined(RODAK_FONT_EXPECT_LARGE_ICON)
#define RODAK_FONT_EXPECT_LARGE_ICON 1
#endif

// The other Home UI tests use a Montserrat-only font fake. These checks link the generated
// production icon fonts only when their Stage B leaves are enabled so link-map checks can verify
// physical omission when disabled.
#if RODAK_FONT_EXPECT_ICON
extern "C" const lv_font_t rodakos_icons_20_4;
#endif
#if RODAK_FONT_EXPECT_LARGE_ICON
extern "C" const lv_font_t rodakos_icons_30_4;
#endif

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

#if RODAK_FONT_EXPECT_ICON || RODAK_FONT_EXPECT_LARGE_ICON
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
#endif

}  // namespace

RODAK_TEST("every UI icon is in the 20px font and centered in its advance") {
#if RODAK_FONT_EXPECT_ICON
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
#else
    RODAK_CHECK_EQ(DecodeUtf8(ICON_CALENDAR) >= 0xF0000U, true);
#endif
}

RODAK_TEST("desktop icons are in the 30px font and centered in their advance") {
#if RODAK_FONT_EXPECT_LARGE_ICON
    for (const char* icon : {
             ICON_SETTINGS, ICON_INFO, ICON_MUSIC, ICON_CAMERA, ICON_MICROPHONE, ICON_CALENDAR,
             ICON_COMPASS, ICON_ASSISTANT, ICON_LIGHT, ICON_CLOCK, ICON_IMAGE, ICON_POWER,
             ICON_FOLDER, ICON_STORAGE, ICON_PALETTE}) {
        CheckCenteredGlyph(rodakos_icons_30_4, icon);
    }
#else
    RODAK_CHECK_EQ(DecodeUtf8(ICON_SETTINGS) >= 0xF0000U, true);
#endif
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
    PhoneFontsInit();
    const lv_font_t* cjk = ExpectedCjk();
    constexpr bool kHasIcon = RODAK_FONT_EXPECT_ICON != 0;
    constexpr bool kHasLargeIcon = RODAK_FONT_EXPECT_LARGE_ICON != 0;
    const std::array<std::pair<const lv_font_t*, const lv_font_t*>, 3> texts = {{
        {&phone_font_12, &lv_font_montserrat_12},
        {&phone_font_14, &lv_font_montserrat_14},
        {&phone_font_18, &lv_font_montserrat_18},
    }};
    const size_t expected_len = 1U + (kHasIcon ? 1U : 0U) + (cjk != nullptr ? 1U : 0U);
    for (const auto& [text, montserrat] : texts) {
        const auto chain = Chain(text);
        RODAK_CHECK_EQ(chain.size(), expected_len);
        if (kHasIcon) {
            RODAK_CHECK(chain[1] == PhoneIconFont());
            if (cjk != nullptr) RODAK_CHECK(chain[2] == cjk);
        } else if (cjk != nullptr) {
            RODAK_CHECK(chain[1] == cjk);
        }
        RODAK_CHECK(text->get_glyph_dsc == montserrat->get_glyph_dsc);
        RODAK_CHECK(text->dsc == montserrat->dsc);
        RODAK_CHECK_EQ(text->line_height, montserrat->line_height);
        RODAK_CHECK(ResolvedFont(text, 'A') == text);
        RODAK_CHECK(ResolvedFont(text, DecodeUtf8(ICON_CALENDAR)) == (kHasIcon ? PhoneIconFont() : nullptr));
        RODAK_CHECK(ResolvedFont(text, 0x65E5U) == cjk);  // 日
    }
#if RODAK_FONT_EXPECT_ICON
    RODAK_CHECK(PhoneIconFont()->dsc == rodakos_icons_20_4.dsc);
#else
    RODAK_CHECK(PhoneIconFont() == &phone_font_14);
#endif
#if RODAK_FONT_EXPECT_LARGE_ICON
    RODAK_CHECK(PhoneIconFontLarge() == &rodakos_icons_30_4);
    RODAK_CHECK(PhoneIconFontLarge()->fallback == nullptr);
#else
    (void)kHasLargeIcon;
    RODAK_CHECK(PhoneIconFontLarge() == PhoneIconFont());
#endif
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

#if RODAK_FONT_EXPECT_LUNAR
RODAK_TEST("Calendar lunar cells draw every letter with the lunar leaf") {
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
        const lv_font_t* lunar_font = &font_puhui_lunar_12_4;
        size_t drawn = 0;
        size_t missing = 0;
        for (const auto& cell : app.cells_) {
            RODAK_CHECK(lv_obj_get_style_text_font(cell.lunar, LV_PART_MAIN) == lunar_font);
            const std::string_view text = lv_label_get_text(cell.lunar);
            RODAK_CHECK_FALSE(text.empty());
            for (size_t index = 0; index < text.size();) {
                const uint32_t letter = NextLetter(text, index);
                const lv_font_t* resolved = ResolvedFont(lunar_font, letter);
                RODAK_CHECK(resolved == lunar_font);
                if (resolved != nullptr) {
                    ++drawn;
                } else {
                    ++missing;
                }
            }
        }
        RODAK_CHECK(drawn > 0U && missing == 0U);
        lv_refr_now(nullptr);
        app.OnDestroy();
    }
    lv_test_wait(20);
    lv_obj_clean(lv_screen_active());
}
#else
namespace {

bool Overlaps(const lv_area_t& a, const lv_area_t& b) {
    return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2;
}

// Checks the laid-out month of 42 cells (six rows) whose first day of the month sits in column first:
// each cell holds only its Gregorian day number, centred on both axes, and no two cells overlap.
void CheckDayOnlyMonth(const CalendarApp& app, int first, int days, int prev_days) {
    lv_area_t view;
    lv_obj_get_coords(app.month_view_, &view);
    std::array<lv_area_t, 42> boxes{};
    for (size_t index = 0; index < app.cells_.size(); ++index) {
        const auto& cell = app.cells_[index];
        RODAK_CHECK(cell.lunar == nullptr);
        RODAK_CHECK_FALSE(lv_obj_has_flag(cell.button, LV_OBJ_FLAG_HIDDEN));
        RODAK_CHECK_EQ(lv_obj_get_child_count(cell.button), 1U);
        RODAK_CHECK(lv_obj_get_child(cell.button, 0) == cell.day);
        RODAK_CHECK_FALSE(lv_obj_has_flag(cell.day, LV_OBJ_FLAG_HIDDEN));

        const int offset = static_cast<int>(index) - first + 1;
        const int expected = offset < 1 ? prev_days + offset : offset > days ? offset - days : offset;
        RODAK_CHECK_EQ(cell.date, expected);
        RODAK_CHECK_EQ(std::string(lv_label_get_text(cell.day)), std::to_string(expected));
        RODAK_CHECK_EQ(cell.outside, offset < 1 || offset > days);
        RODAK_CHECK_EQ(lv_obj_get_style_text_opa(cell.day, LV_PART_MAIN), cell.outside ? LV_OPA_40 : LV_OPA_COVER);

        lv_area_t box;
        lv_area_t day;
        lv_obj_get_coords(cell.button, &box);
        lv_obj_get_coords(cell.day, &day);
        RODAK_CHECK_EQ(lv_area_get_width(&box), 42);
        RODAK_CHECK_EQ(lv_area_get_height(&box), 28);
        RODAK_CHECK(box.x1 >= view.x1 && box.x2 <= view.x2 && box.y1 >= view.y1 && box.y2 <= view.y2);
        RODAK_CHECK(box.x2 < 320 && box.y2 < 240);
        RODAK_CHECK(lv_area_get_width(&day) > 0 && lv_area_get_height(&day) > 0);
        RODAK_CHECK(day.x1 >= box.x1 && day.x2 <= box.x2 && day.y1 >= box.y1 && day.y2 <= box.y2);
        // Doubled centres, so a one-pixel parity difference is the only slack.
        RODAK_CHECK(std::abs((day.x1 + day.x2) - (box.x1 + box.x2)) <= 1);
        RODAK_CHECK(std::abs((day.y1 + day.y2) - (box.y1 + box.y2)) <= 1);
        for (size_t other = 0; other < index; ++other) RODAK_CHECK_FALSE(Overlaps(box, boxes[other]));
        boxes[index] = box;
    }
}

// Every letter of a day page label resolves when the CJK leaf is linked; without it nothing is promised.
void CheckDrawable(lv_obj_t* label) {
    const std::string_view text = lv_label_get_text(label);
    const lv_font_t* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    size_t letters = 0;
    for (size_t index = 0; index < text.size(); ++letters) {
        const uint32_t letter = NextLetter(text, index);
        if (RODAK_FONT_EXPECT_CJK && letter != ' ') RODAK_CHECK(ResolvedFont(font, letter) != nullptr);
    }
    RODAK_CHECK(letters > 0U);
}

}  // namespace

RODAK_TEST("Calendar without the lunar leaf shows only centred day numbers and keeps day details") {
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

        // November 2026 starts on a Sunday: six rows from October 26 to December 6.
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.title_label_)), std::string("2026 年 11 月"));
        CheckDayOnlyMonth(app, 6, 30, 31);
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.cells_[0].day)), std::string("26"));
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.cells_[6].day)), std::string("1"));
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.cells_[41].day)), std::string("6"));
        const auto& today = app.cells_[31];
        RODAK_CHECK_EQ(today.date, 26);
        RODAK_CHECK_EQ(lv_obj_get_style_bg_opa(today.button, LV_PART_MAIN), LV_OPA_COVER);
        RODAK_CHECK(lv_color_to_u32(lv_obj_get_style_text_color(today.day, LV_PART_MAIN)) ==
                    lv_color_to_u32(rodakos_theme_on_primary()));
        lv_refr_now(nullptr);

        app.OpenCell(31);
        RODAK_CHECK(app.view_ == CalendarApp::View::kDay);
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.day_lunar_label_)), std::string("农历十月十八"));
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.day_detail_labels_[0])), std::string("丙午马年"));
        CheckDrawable(app.day_lunar_label_);
        CheckDrawable(app.day_detail_labels_[0]);
        app.NavigateBack();
        RODAK_CHECK(app.view_ == CalendarApp::View::kMonth);

        // May 2027 starts on a Saturday: six rows from April 26 to June 6, with 劳动节 on May 1.
        for (int step = 0; step < 6; ++step) app.NavigateMonth(1);
        lv_obj_update_layout(lv_screen_active());
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.title_label_)), std::string("2027 年 5 月"));
        CheckDayOnlyMonth(app, 5, 31, 30);
        const auto& labour_day = app.cells_[5];
        RODAK_CHECK_EQ(labour_day.year, 2027);
        RODAK_CHECK_EQ(labour_day.month, 5);
        RODAK_CHECK_EQ(labour_day.date, 1);
        RODAK_CHECK_EQ(std::string(lv_label_get_text(labour_day.day)), std::string("1"));
        lv_refr_now(nullptr);

        app.OpenCell(5);
        RODAK_CHECK(app.view_ == CalendarApp::View::kDay);
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.title_label_)), std::string("5 月 1 日 周六"));
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.day_lunar_label_)), std::string("农历三月廿五"));
        RODAK_CHECK_EQ(std::string(lv_label_get_text(app.day_detail_labels_[0])), std::string("丁未羊年 · 劳动节"));
        RODAK_CHECK(lv_color_to_u32(lv_obj_get_style_text_color(app.day_detail_labels_[0], LV_PART_MAIN)) ==
                    lv_color_to_u32(rodakos_theme_secondary()));
        CheckDrawable(app.day_lunar_label_);
        CheckDrawable(app.day_detail_labels_[0]);
        lv_refr_now(nullptr);
        app.OnDestroy();
    }
    lv_test_wait(20);
    lv_obj_clean(lv_screen_active());
}
#endif
#endif
