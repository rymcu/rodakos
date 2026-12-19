#include "phone_ui/phone_fonts.h"

#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

// ESP-IDF omits a disabled bool from sdkconfig.h (#undef), never 0. A standalone host build without
// sdkconfig.h keeps every font unless it passes -DCONFIG_RODAKOS_UI_*_FONT=0.
#if __has_include("sdkconfig.h")
#if defined(CONFIG_RODAKOS_UI_CJK_FONT) && CONFIG_RODAKOS_UI_CJK_FONT
#define RODAKOS_UI_ENABLE_CJK_FONT 1
#else
#define RODAKOS_UI_ENABLE_CJK_FONT 0
#endif
#if defined(CONFIG_RODAKOS_UI_BOOT_LOGO_FONT) && CONFIG_RODAKOS_UI_BOOT_LOGO_FONT
#define RODAKOS_UI_ENABLE_BOOT_LOGO_FONT 1
#else
#define RODAKOS_UI_ENABLE_BOOT_LOGO_FONT 0
#endif
#if defined(CONFIG_RODAKOS_UI_ICON_FONT) && CONFIG_RODAKOS_UI_ICON_FONT
#define RODAKOS_UI_ENABLE_ICON_FONT 1
#else
#define RODAKOS_UI_ENABLE_ICON_FONT 0
#endif
#if defined(CONFIG_RODAKOS_UI_LARGE_ICON_FONT) && CONFIG_RODAKOS_UI_LARGE_ICON_FONT
#define RODAKOS_UI_ENABLE_LARGE_ICON_FONT 1
#else
#define RODAKOS_UI_ENABLE_LARGE_ICON_FONT 0
#endif
#else
#if !defined(CONFIG_RODAKOS_UI_CJK_FONT) || CONFIG_RODAKOS_UI_CJK_FONT
#define RODAKOS_UI_ENABLE_CJK_FONT 1
#else
#define RODAKOS_UI_ENABLE_CJK_FONT 0
#endif
#if !defined(CONFIG_RODAKOS_UI_BOOT_LOGO_FONT) || CONFIG_RODAKOS_UI_BOOT_LOGO_FONT
#define RODAKOS_UI_ENABLE_BOOT_LOGO_FONT 1
#else
#define RODAKOS_UI_ENABLE_BOOT_LOGO_FONT 0
#endif
#if !defined(CONFIG_RODAKOS_UI_ICON_FONT) || CONFIG_RODAKOS_UI_ICON_FONT
#define RODAKOS_UI_ENABLE_ICON_FONT 1
#else
#define RODAKOS_UI_ENABLE_ICON_FONT 0
#endif
#if !defined(CONFIG_RODAKOS_UI_LARGE_ICON_FONT) || CONFIG_RODAKOS_UI_LARGE_ICON_FONT
#define RODAKOS_UI_ENABLE_LARGE_ICON_FONT 1
#else
#define RODAKOS_UI_ENABLE_LARGE_ICON_FONT 0
#endif
#endif

// RodakOS-owned 字体子集（每个字体是独立的 .c 文件，只有被引用的
// 字体才会被链接进固件，未引用的不会占用 flash）。
#if RODAKOS_UI_ENABLE_CJK_FONT
LV_FONT_DECLARE(font_puhui_16_4);    // 中文 / CJK
#endif
#if RODAKOS_UI_ENABLE_ICON_FONT
LV_FONT_DECLARE(rodakos_icons_20_4);  // 图标（状态栏 / 列表 / 文本内联）
#endif
#if RODAKOS_UI_ENABLE_LARGE_ICON_FONT
LV_FONT_DECLARE(rodakos_icons_30_4);  // 图标（桌面大图标）
#endif
#if RODAKOS_UI_ENABLE_BOOT_LOGO_FONT
LV_FONT_DECLARE(font_edix_36_4);     // EDIX 启动字标
#endif

lv_font_t phone_font_12;
lv_font_t phone_font_14;
lv_font_t phone_font_18;
lv_font_t phone_font_logo;

namespace {

#if RODAKOS_UI_ENABLE_ICON_FONT
// 20px 图标字体的可写副本，其回退指向普惠体（或在 4 MiB 紧凑屏节点上置空），
// 作为文本组合字体的中间环。
lv_font_t s_icon_20;
#endif
bool s_initialized = false;

// 复制一份字体描述并设置回退字体。
// lv_font_t 是普通结构体，复制后与源字体共享同一份字形数据，
// 仅 fallback 指针不同，这是 LVGL 官方推荐的回退用法。
void MakeComposite(lv_font_t* out, const lv_font_t* base, const lv_font_t* fallback) {
    *out = *base;
    out->fallback = fallback;
}

}  // namespace

void PhoneFontsInit(void) {
    if (s_initialized) {
        return;
    }

#if RODAKOS_UI_ENABLE_CJK_FONT
    const lv_font_t* cjk_fallback = &font_puhui_16_4;
#else
    const lv_font_t* cjk_fallback = nullptr;
#endif
#if RODAKOS_UI_ENABLE_ICON_FONT
    MakeComposite(&s_icon_20, &rodakos_icons_20_4, cjk_fallback);
    const lv_font_t* text_fallback = &s_icon_20;
#else
    const lv_font_t* text_fallback = cjk_fallback;
#endif

    // 文本字体回退链：Montserrat（拉丁） -> [可选图标] -> [可选普惠体（中文）]。
    MakeComposite(&phone_font_12, &lv_font_montserrat_12, text_fallback);
    MakeComposite(&phone_font_14, &lv_font_montserrat_14, text_fallback);
    MakeComposite(&phone_font_18, &lv_font_montserrat_18, text_fallback);
#if RODAKOS_UI_ENABLE_BOOT_LOGO_FONT
    phone_font_logo = font_edix_36_4;
#else
    // The wordmark is ASCII, so plain Montserrat draws every letter without a fallback chain.
    phone_font_logo = lv_font_montserrat_18;
#endif

    s_initialized = true;
}

const lv_font_t* PhoneIconFont(void) {
#if RODAKOS_UI_ENABLE_ICON_FONT
    return &s_icon_20;
#else
    return &phone_font_14;
#endif
}

const lv_font_t* PhoneIconFontLarge(void) {
#if RODAKOS_UI_ENABLE_LARGE_ICON_FONT
    return &rodakos_icons_30_4;
#else
    return PhoneIconFont();
#endif
}
