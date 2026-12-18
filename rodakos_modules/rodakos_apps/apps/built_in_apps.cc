#include "apps/built_in_apps.h"

#include "apps/app_features.h"
#include "apps/home/home_app.h"
#include "apps/settings/settings_app.h"
#if RODAKOS_APP_PHOTOS
#include "apps/photos/photos_app.h"
#endif
#if RODAKOS_APP_CAMERA
#include "apps/camera/camera_app.h"
#endif
#if RODAKOS_APP_CLOCK
#include "apps/clock/clock_app.h"
#endif
#if RODAKOS_APP_CALENDAR
#include "apps/calendar/calendar_app.h"
#endif
#if RODAKOS_APP_FILES
#include "apps/file_manager/file_manager_app.h"
#endif
#if RODAKOS_APP_GYRO
#include "apps/gyro/gyro_app.h"
#endif
#if RODAKOS_APP_MESSAGES
#include "apps/messages/messages_app.h"
#endif
#if RODAKOS_APP_MUSIC
#include "apps/music/music_app.h"
#endif
#if RODAKOS_APP_RECORDER
#include "apps/recorder/recorder_app.h"
#endif
#if RODAKOS_APP_ASSISTANT
#include "apps/assistant/assistant_app.h"
#endif
#if RODAKOS_APP_SYSTEM_INFO
#include "apps/system_info/system_info_app.h"
#endif
#if RODAKOS_APP_SMART
#include "apps/smart/smart_app.h"
#endif
#if RODAKOS_APP_THEMES
#include "apps/themes/themes_app.h"
#endif
#if RODAKOS_APP_WOL
#include "apps/wol/wol_app.h"
#endif
#include "phone_os/phone_app_registry.h"

#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
#include "apps/home/home_hardware_test_population.h"
#endif

// Registration order is the Home default layout order; a trimmed build only drops entries. Home
// and Settings are always registered, so a build with every optional app off still keeps both.
void RegisterRodakBuiltInApps(PhoneAppRegistry& registry) {
    RegisterHomeApp(registry);
    RegisterSettingsApp(registry);
#if RODAKOS_APP_PHOTOS
    RegisterPhotosApp(registry);
#endif
#if RODAKOS_APP_CAMERA
    RegisterCameraApp(registry);
#endif
#if RODAKOS_APP_CLOCK
    RegisterClockApp(registry);
#endif
#if RODAKOS_APP_CALENDAR
    RegisterCalendarApp(registry);
#endif
#if RODAKOS_APP_FILES
    RegisterFileManagerApp(registry);
#endif
#if RODAKOS_APP_GYRO
    RegisterGyroApp(registry);
#endif
#if RODAKOS_APP_SYSTEM_INFO
    RegisterSystemInfoApp(registry);
#endif
#if RODAKOS_APP_MUSIC
    RegisterMusicApp(registry);
#endif
#if RODAKOS_APP_RECORDER
    RegisterRecorderApp(registry);
#endif
#if RODAKOS_APP_ASSISTANT
    RegisterAssistantApp(registry);
#endif
#if RODAKOS_APP_SMART
    RegisterSmartApp(registry);
#endif
#if RODAKOS_APP_WOL
    RegisterWolApp(registry);
#endif
#if RODAKOS_APP_THEMES
    RegisterThemesApp(registry);
#endif
#if RODAKOS_APP_MESSAGES
    RegisterMessagesApp(registry);
#endif
#if RODAKOS_HOME_HARDWARE_TEST_POPULATION
    RegisterHomeHardwareTestPopulation(registry);
#endif
}
