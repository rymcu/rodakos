#pragma once

// Stage A features that decide which built-in apps and optional pages are compiled.
// rodakos_modules/rodakos_apps/CMakeLists.txt derives every value from the normalized
// RODAKOS_FEATURES_CSV and always defines the complete set as 0 or 1, so a firmware TU can
// never read a missing macro as a disabled feature.

#if !defined(RODAKOS_APP_HAS_STORAGE) && !defined(RODAKOS_APP_HAS_USB_MSC) &&   \
    !defined(RODAKOS_APP_HAS_JPEG_ALLOC) && !defined(RODAKOS_APP_HAS_AUDIO) &&  \
    !defined(RODAKOS_APP_HAS_VOICE) && !defined(RODAKOS_APP_HAS_CAMERA) &&      \
    !defined(RODAKOS_APP_HAS_APPEARANCE) && !defined(RODAKOS_APP_HAS_MOTION)
#if defined(ESP_PLATFORM)
#error "rodakos_apps feature macros are missing; build through rodakos_apps/CMakeLists.txt"
#endif
// Host suites that compile app sources directly validate the full BigSmart set.
#define RODAKOS_APP_HAS_STORAGE 1
#define RODAKOS_APP_HAS_USB_MSC 1
#define RODAKOS_APP_HAS_JPEG_ALLOC 1
#define RODAKOS_APP_HAS_AUDIO 1
#define RODAKOS_APP_HAS_VOICE 1
#define RODAKOS_APP_HAS_CAMERA 1
#define RODAKOS_APP_HAS_APPEARANCE 1
#define RODAKOS_APP_HAS_MOTION 1
#endif

#if !defined(RODAKOS_APP_HAS_STORAGE) || !defined(RODAKOS_APP_HAS_USB_MSC) ||   \
    !defined(RODAKOS_APP_HAS_JPEG_ALLOC) || !defined(RODAKOS_APP_HAS_AUDIO) ||  \
    !defined(RODAKOS_APP_HAS_VOICE) || !defined(RODAKOS_APP_HAS_CAMERA) ||      \
    !defined(RODAKOS_APP_HAS_APPEARANCE) || !defined(RODAKOS_APP_HAS_MOTION)
#error "rodakos_apps needs every RODAKOS_APP_HAS_* macro; a partial set is a misconfigured trim"
#endif

// The feature gates are evaluated by #if, which reads an unknown identifier as 0 and folds an
// expression such as 1*0, so any spelling other than a lone 0 or 1 could silently disable a
// feature. Stringifying the fully expanded value checks its whole spelling, not its value.
#define RODAKOS_APP_FEATURE_SPELLING_(...) #__VA_ARGS__
#define RODAKOS_APP_FEATURE_SPELLING(...) RODAKOS_APP_FEATURE_SPELLING_(__VA_ARGS__)
#define RODAKOS_APP_FEATURE_REQUIRE_BIT(name)                                    \
    static_assert(sizeof(RODAKOS_APP_FEATURE_SPELLING(name)) == 2 &&             \
                      (RODAKOS_APP_FEATURE_SPELLING(name)[0] == '0' ||           \
                       RODAKOS_APP_FEATURE_SPELLING(name)[0] == '1'),            \
                  #name " must be 0 or 1")
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_STORAGE);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_USB_MSC);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_JPEG_ALLOC);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_AUDIO);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_VOICE);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_CAMERA);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_APPEARANCE);
RODAKOS_APP_FEATURE_REQUIRE_BIT(RODAKOS_APP_HAS_MOTION);
#undef RODAKOS_APP_FEATURE_REQUIRE_BIT
#undef RODAKOS_APP_FEATURE_SPELLING
#undef RODAKOS_APP_FEATURE_SPELLING_

// Stage B base apps from Kconfig.projbuild. ESP-IDF omits a disabled bool from sdkconfig.h
// (#undef), never 0, so firmware and strict host tests read defined(CONFIG_X) && CONFIG_X. A
// standalone host build without sdkconfig.h keeps each app unless it passes -DCONFIG_X=0.
#if defined(ESP_PLATFORM)
#include <sdkconfig.h>
#define RODAKOS_APP_KCONFIG_STRICT 1
#elif defined(RODAKOS_APP_STRICT_SDKCONFIG) && RODAKOS_APP_STRICT_SDKCONFIG
#if __has_include(<sdkconfig.h>)
#include <sdkconfig.h>
#endif
#define RODAKOS_APP_KCONFIG_STRICT 1
#else
#define RODAKOS_APP_KCONFIG_STRICT 0
#endif

#if defined(RODAKOS_APP_CALENDAR) || defined(RODAKOS_APP_CLOCK) || defined(RODAKOS_APP_MESSAGES) || \
    defined(RODAKOS_APP_SMART) || defined(RODAKOS_APP_SYSTEM_INFO) || defined(RODAKOS_APP_WOL)
#error "RODAKOS_APP_<base app> is derived from CONFIG_RODAKOS_APP_<base app>; set the Kconfig leaf instead"
#endif

// A defined leaf must still be spelled 0 or 1: #if would read CONFIG_X=on or 1*0 as a disabled app.
#define RODAKOS_APP_KCONFIG_SPELLING_(...) #__VA_ARGS__
#define RODAKOS_APP_KCONFIG_SPELLING(...) RODAKOS_APP_KCONFIG_SPELLING_(__VA_ARGS__)
#define RODAKOS_APP_KCONFIG_REQUIRE_BIT(name)                                    \
    static_assert(sizeof(RODAKOS_APP_KCONFIG_SPELLING(name)) == 2 &&             \
                      (RODAKOS_APP_KCONFIG_SPELLING(name)[0] == '0' ||           \
                       RODAKOS_APP_KCONFIG_SPELLING(name)[0] == '1'),            \
                  #name " must be 0 or 1")

#if defined(CONFIG_RODAKOS_APP_CALENDAR)
RODAKOS_APP_KCONFIG_REQUIRE_BIT(CONFIG_RODAKOS_APP_CALENDAR);
#endif
#if RODAKOS_APP_KCONFIG_STRICT
#if defined(CONFIG_RODAKOS_APP_CALENDAR) && CONFIG_RODAKOS_APP_CALENDAR
#define RODAKOS_APP_CALENDAR 1
#else
#define RODAKOS_APP_CALENDAR 0
#endif
#elif !defined(CONFIG_RODAKOS_APP_CALENDAR) || CONFIG_RODAKOS_APP_CALENDAR
#define RODAKOS_APP_CALENDAR 1
#else
#define RODAKOS_APP_CALENDAR 0
#endif

#if defined(CONFIG_RODAKOS_APP_CLOCK)
RODAKOS_APP_KCONFIG_REQUIRE_BIT(CONFIG_RODAKOS_APP_CLOCK);
#endif
#if RODAKOS_APP_KCONFIG_STRICT
#if defined(CONFIG_RODAKOS_APP_CLOCK) && CONFIG_RODAKOS_APP_CLOCK
#define RODAKOS_APP_CLOCK 1
#else
#define RODAKOS_APP_CLOCK 0
#endif
#elif !defined(CONFIG_RODAKOS_APP_CLOCK) || CONFIG_RODAKOS_APP_CLOCK
#define RODAKOS_APP_CLOCK 1
#else
#define RODAKOS_APP_CLOCK 0
#endif

#if defined(CONFIG_RODAKOS_APP_MESSAGES)
RODAKOS_APP_KCONFIG_REQUIRE_BIT(CONFIG_RODAKOS_APP_MESSAGES);
#endif
#if RODAKOS_APP_KCONFIG_STRICT
#if defined(CONFIG_RODAKOS_APP_MESSAGES) && CONFIG_RODAKOS_APP_MESSAGES
#define RODAKOS_APP_MESSAGES 1
#else
#define RODAKOS_APP_MESSAGES 0
#endif
#elif !defined(CONFIG_RODAKOS_APP_MESSAGES) || CONFIG_RODAKOS_APP_MESSAGES
#define RODAKOS_APP_MESSAGES 1
#else
#define RODAKOS_APP_MESSAGES 0
#endif

#if defined(CONFIG_RODAKOS_APP_SMART)
RODAKOS_APP_KCONFIG_REQUIRE_BIT(CONFIG_RODAKOS_APP_SMART);
#endif
#if RODAKOS_APP_KCONFIG_STRICT
#if defined(CONFIG_RODAKOS_APP_SMART) && CONFIG_RODAKOS_APP_SMART
#define RODAKOS_APP_SMART 1
#else
#define RODAKOS_APP_SMART 0
#endif
#elif !defined(CONFIG_RODAKOS_APP_SMART) || CONFIG_RODAKOS_APP_SMART
#define RODAKOS_APP_SMART 1
#else
#define RODAKOS_APP_SMART 0
#endif

#if defined(CONFIG_RODAKOS_APP_SYSTEM_INFO)
RODAKOS_APP_KCONFIG_REQUIRE_BIT(CONFIG_RODAKOS_APP_SYSTEM_INFO);
#endif
#if RODAKOS_APP_KCONFIG_STRICT
#if defined(CONFIG_RODAKOS_APP_SYSTEM_INFO) && CONFIG_RODAKOS_APP_SYSTEM_INFO
#define RODAKOS_APP_SYSTEM_INFO 1
#else
#define RODAKOS_APP_SYSTEM_INFO 0
#endif
#elif !defined(CONFIG_RODAKOS_APP_SYSTEM_INFO) || CONFIG_RODAKOS_APP_SYSTEM_INFO
#define RODAKOS_APP_SYSTEM_INFO 1
#else
#define RODAKOS_APP_SYSTEM_INFO 0
#endif

#if defined(CONFIG_RODAKOS_APP_WOL)
RODAKOS_APP_KCONFIG_REQUIRE_BIT(CONFIG_RODAKOS_APP_WOL);
#endif
#if RODAKOS_APP_KCONFIG_STRICT
#if defined(CONFIG_RODAKOS_APP_WOL) && CONFIG_RODAKOS_APP_WOL
#define RODAKOS_APP_WOL 1
#else
#define RODAKOS_APP_WOL 0
#endif
#elif !defined(CONFIG_RODAKOS_APP_WOL) || CONFIG_RODAKOS_APP_WOL
#define RODAKOS_APP_WOL 1
#else
#define RODAKOS_APP_WOL 0
#endif

#undef RODAKOS_APP_KCONFIG_REQUIRE_BIT
#undef RODAKOS_APP_KCONFIG_SPELLING
#undef RODAKOS_APP_KCONFIG_SPELLING_
#undef RODAKOS_APP_KCONFIG_STRICT

// Photos and Files read the card and decode JPEG thumbnails.
#define RODAKOS_APP_PHOTOS (RODAKOS_APP_HAS_STORAGE && RODAKOS_APP_HAS_JPEG_ALLOC)
#define RODAKOS_APP_FILES (RODAKOS_APP_HAS_STORAGE && RODAKOS_APP_HAS_JPEG_ALLOC)
// Camera takes audio focus and saves captures through the FileService; the camera module
// itself pulls in jpeg_alloc.
#define RODAKOS_APP_CAMERA                                                         \
    (RODAKOS_APP_HAS_CAMERA && RODAKOS_APP_HAS_AUDIO && RODAKOS_APP_HAS_STORAGE && \
     RODAKOS_APP_HAS_JPEG_ALLOC)
#define RODAKOS_APP_MUSIC (RODAKOS_APP_HAS_AUDIO && RODAKOS_APP_HAS_STORAGE)
#define RODAKOS_APP_RECORDER (RODAKOS_APP_HAS_AUDIO && RODAKOS_APP_HAS_STORAGE)
#define RODAKOS_APP_ASSISTANT (RODAKOS_APP_HAS_VOICE && RODAKOS_APP_HAS_AUDIO)
#define RODAKOS_APP_THEMES RODAKOS_APP_HAS_APPEARANCE
#define RODAKOS_APP_GYRO RODAKOS_APP_HAS_MOTION

// Settings pages and their entry points.
#define RODAKOS_SETTINGS_SETUP_QR RODAKOS_APP_HAS_CAMERA
// The USB disk page exports the SD card, so it also needs storage.
#define RODAKOS_SETTINGS_USB_DISK (RODAKOS_APP_HAS_USB_MSC && RODAKOS_APP_HAS_STORAGE)
#define RODAKOS_SETTINGS_WEB_FILES RODAKOS_APP_HAS_STORAGE
#define RODAKOS_SETTINGS_VOICE_LIGHT RODAKOS_APP_HAS_VOICE
#define RODAKOS_SETTINGS_THEMES RODAKOS_APP_HAS_APPEARANCE
// The 关于本机 row opens System Info only when that app is built; otherwise it shows the version.
#define RODAKOS_SETTINGS_SYSTEM_INFO RODAKOS_APP_SYSTEM_INFO

// System Info diagnostics rows, each behind the module that owns its service.
#define RODAKOS_SYSINFO_STORAGE RODAKOS_APP_HAS_STORAGE
#define RODAKOS_SYSINFO_CAMERA RODAKOS_APP_HAS_CAMERA
#define RODAKOS_SYSINFO_AUDIO RODAKOS_APP_HAS_AUDIO
#define RODAKOS_SYSINFO_VOICE RODAKOS_APP_HAS_VOICE
#define RODAKOS_SYSINFO_MOTION RODAKOS_APP_HAS_MOTION
#define RODAKOS_SYSINFO_WEB_FILES RODAKOS_APP_HAS_STORAGE
