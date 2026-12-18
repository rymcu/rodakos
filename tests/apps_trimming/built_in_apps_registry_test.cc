// Registration of the built-in apps under each Stage A feature set and Stage B base-app leaf set.
// built_in_apps.cc is the production file; every app header it includes is replaced by a generated
// one-line declaration (see CMakeLists.txt), so only its #if gates and call order are under test.
// The second half checks that a Home layout saved by a full build stays valid on a trimmed one.
#include "apps/app_features.h"
#include "apps/built_in_apps.h"
#include "apps/home/home_layout_model.h"
#include "phone_os/phone_app_registry.h"

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#ifndef RODAK_EXPECTED_IDS
#error "RODAK_EXPECTED_IDS must list the app ids this configuration registers"
#endif

namespace {

std::vector<std::string> g_registered;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::fprintf(stderr, "[FAIL] %s\n", what.c_str());
}

std::string Join(const std::vector<std::string>& ids) {
    std::string out;
    for (const auto& id : ids) {
        if (!out.empty()) out += ',';
        out += id;
    }
    return out;
}

std::vector<std::string> Split(const std::string& csv) {
    std::vector<std::string> ids;
    std::stringstream in(csv);
    std::string id;
    while (std::getline(in, id, ',')) ids.push_back(id);
    return ids;
}

// Registry order of the full BigSmart build, which is also the default Home order.
const std::vector<std::string> kFullOrder = {
    "home", "settings", "photos", "camera", "clock", "calendar", "files", "gyro",
    "system", "music", "recorder", "assistant", "smart", "wol", "themes", "messages",
};

bool Contains(const std::vector<std::string>& ids, const std::string& id) {
    for (const auto& item : ids) {
        if (item == id) return true;
    }
    return false;
}

}  // namespace

#define RODAK_STUB(fn, id) \
    void fn(PhoneAppRegistry&) { g_registered.emplace_back(id); }
RODAK_STUB(RegisterHomeApp, "home")
RODAK_STUB(RegisterSettingsApp, "settings")
RODAK_STUB(RegisterPhotosApp, "photos")
RODAK_STUB(RegisterCameraApp, "camera")
RODAK_STUB(RegisterClockApp, "clock")
RODAK_STUB(RegisterCalendarApp, "calendar")
RODAK_STUB(RegisterFileManagerApp, "files")
RODAK_STUB(RegisterGyroApp, "gyro")
RODAK_STUB(RegisterSystemInfoApp, "system")
RODAK_STUB(RegisterMusicApp, "music")
RODAK_STUB(RegisterRecorderApp, "recorder")
RODAK_STUB(RegisterAssistantApp, "assistant")
RODAK_STUB(RegisterSmartApp, "smart")
RODAK_STUB(RegisterWolApp, "wol")
RODAK_STUB(RegisterThemesApp, "themes")
RODAK_STUB(RegisterMessagesApp, "messages")
#undef RODAK_STUB

int main() {
    const std::vector<std::string> expected = Split(RODAK_EXPECTED_IDS);

    PhoneAppRegistry registry;
    RegisterRodakBuiltInApps(registry);
    Check(g_registered == expected,
          "registered '" + Join(g_registered) + "', expected '" + Join(expected) + "'");

    // Trimming only removes entries: the rest keep the full build's relative order.
    std::vector<std::string> full_filtered;
    for (const auto& id : kFullOrder) {
        if (Contains(g_registered, id)) full_filtered.push_back(id);
    }
    Check(full_filtered == g_registered, "trimmed order differs from the full registry order");

    // Home and Settings are always registered, each exactly once, Home first.
    Check(!g_registered.empty() && g_registered.front() == "home", "Home is not the first app");
    for (const char* id : {"home", "settings"}) {
        Check(std::count(g_registered.begin(), g_registered.end(), id) == 1,
              std::string("not registered exactly once: ") + id);
    }

    // Each Stage B base app is registered exactly when its Kconfig leaf resolved on.
    const struct {
        const char* id;
        bool enabled;
    } base_apps[] = {
        {"calendar", RODAKOS_APP_CALENDAR},
        {"clock", RODAKOS_APP_CLOCK},
        {"messages", RODAKOS_APP_MESSAGES},
        {"smart", RODAKOS_APP_SMART},
        {"system", RODAKOS_APP_SYSTEM_INFO},
        {"wol", RODAKOS_APP_WOL},
    };
    for (const auto& app : base_apps) {
        Check(Contains(g_registered, app.id) == app.enabled, std::string("base app gate mismatch for ") + app.id);
    }

    // Each optional app is registered exactly when its whole dependency set is present.
    const struct {
        const char* id;
        bool enabled;
    } gates[] = {
        {"photos", RODAKOS_APP_PHOTOS},
        {"camera", RODAKOS_APP_CAMERA},
        {"files", RODAKOS_APP_FILES},
        {"gyro", RODAKOS_APP_GYRO},
        {"music", RODAKOS_APP_MUSIC},
        {"recorder", RODAKOS_APP_RECORDER},
        {"assistant", RODAKOS_APP_ASSISTANT},
        {"themes", RODAKOS_APP_THEMES},
    };
    for (const auto& gate : gates) {
        Check(Contains(g_registered, gate.id) == gate.enabled,
              std::string("gate mismatch for ") + gate.id);
    }

    // A layout saved by a full build: every app, a folder of media apps and a folder of base apps.
    rodakos::HomeLayout saved;
    saved.revision = 7;
    saved.items.push_back(rodakos::HomeLayoutItem::App("settings"));
    saved.items.push_back(rodakos::HomeLayoutItem::Folder(
        "f_0123abcd", "媒体", {"photos", "camera", "music", "recorder"}));
    saved.items.push_back(rodakos::HomeLayoutItem::Folder("f_4567cdef", "工具", {"clock", "smart", "wol"}));
    for (const auto& id : kFullOrder) {
        if (id == "home" || id == "settings" || id == "photos" || id == "camera" ||
            id == "music" || id == "recorder" || id == "clock" || id == "smart" || id == "wol") {
            continue;
        }
        saved.items.push_back(rodakos::HomeLayoutItem::App(id));
    }
    Check(rodakos::ValidateHomeLayout(saved) == rodakos::HomeLayoutValidationStatus::kOk,
          "full-build layout fixture is invalid");

    std::vector<std::string> visible;
    for (const auto& id : g_registered) {
        if (id != "home") visible.push_back(id);
    }
    const auto reconciled = rodakos::ReconcileHomeLayout(saved, visible);
    Check(rodakos::ValidateHomeLayout(reconciled.layout) == rodakos::HomeLayoutValidationStatus::kOk,
          "reconciled layout is invalid");
    Check(reconciled.layout.revision == saved.revision, "reconcile changed the revision");

    std::vector<std::string> placed;
    bool media_kept = false;
    bool tools_kept = false;
    for (const auto& item : reconciled.layout.items) {
        if (item.type == rodakos::HomeLayoutItemType::kApp) {
            placed.push_back(item.id);
            continue;
        }
        if (item.id == "f_0123abcd") {
            media_kept = true;
            Check(item.name == "媒体", "media folder name changed");
        } else {
            tools_kept = true;
            Check(item.id == "f_4567cdef" && item.name == "工具", "tools folder identity changed");
        }
        for (const auto& id : item.apps) placed.push_back(id);
    }
    const bool any_media = Contains(visible, "photos") || Contains(visible, "camera") ||
                           Contains(visible, "music") || Contains(visible, "recorder");
    const bool any_tools = Contains(visible, "clock") || Contains(visible, "smart") || Contains(visible, "wol");
    Check(media_kept == any_media, "media folder must stay exactly while one of its apps exists");
    Check(tools_kept == any_tools, "tools folder must stay exactly while one of its apps exists");
    for (const auto& id : placed) Check(Contains(visible, id), "layout still shows absent app " + id);
    for (const auto& id : visible) Check(Contains(placed, id), "layout lost registered app " + id);
    Check(placed.size() == visible.size(), "layout places an app twice");
    // Retained top-level apps keep the order the user saved.
    std::vector<std::string> saved_roots;
    for (const auto& item : saved.items) {
        if (item.type == rodakos::HomeLayoutItemType::kApp && Contains(visible, item.id)) {
            saved_roots.push_back(item.id);
        }
    }
    std::vector<std::string> reconciled_roots;
    for (const auto& item : reconciled.layout.items) {
        if (item.type == rodakos::HomeLayoutItemType::kApp && Contains(saved_roots, item.id)) {
            reconciled_roots.push_back(item.id);
        }
    }
    Check(reconciled_roots == saved_roots, "reconcile reordered the retained saved apps");
    Check(reconciled.changed == (visible.size() + 1 != kFullOrder.size()),
          "reconcile change flag does not match the trimmed set");

    // The saved record is read-only here: the same layout comes back when the apps return.
    const auto restored = rodakos::ReconcileHomeLayout(
        saved, std::vector<std::string>(kFullOrder.begin() + 1, kFullOrder.end()));
    Check(!restored.changed && restored.layout == saved, "full build no longer restores the saved layout");

    std::printf("%s: %zu apps, %d failures\n", RODAK_EXPECTED_IDS, g_registered.size(), g_failures);
    return g_failures == 0 ? 0 : 1;
}
