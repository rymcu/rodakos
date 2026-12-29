#pragma once

#include "../icon_preview/lv_conf.h"

#undef LV_USE_TEST
#define LV_USE_TEST 0
#define LV_FONT_MONTSERRAT_26 1
#define LV_USE_LODEPNG 1
#define LV_USE_TJPGD 1
#define LV_USE_ASSERT_OBJ 1
#define LV_USE_ASSERT_STYLE 1
// A failing frame must surface as a runtime error, never lock up the tab in LVGL's MCU halt loop.
#define LV_ASSERT_HANDLER_INCLUDE <stdlib.h>
#define LV_ASSERT_HANDLER abort();
#define LV_INDEV_DEF_READ_PERIOD 10
