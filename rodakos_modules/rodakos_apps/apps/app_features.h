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

// System Info diagnostics rows, each behind the module that owns its service.
#define RODAKOS_SYSINFO_STORAGE RODAKOS_APP_HAS_STORAGE
#define RODAKOS_SYSINFO_CAMERA RODAKOS_APP_HAS_CAMERA
#define RODAKOS_SYSINFO_AUDIO RODAKOS_APP_HAS_AUDIO
#define RODAKOS_SYSINFO_VOICE RODAKOS_APP_HAS_VOICE
#define RODAKOS_SYSINFO_MOTION RODAKOS_APP_HAS_MOTION
#define RODAKOS_SYSINFO_WEB_FILES RODAKOS_APP_HAS_STORAGE
