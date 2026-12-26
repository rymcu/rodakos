#include "test_framework.h"
#include "host_runtime.h"
#include "rodakos_adapters/wifi_adapter.h"
#include "rodakos_adapters/wifi_config.h"
#include "rodakos_adapters/wifi_connection_policy.h"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace wifi_host;
namespace {
struct Fixture {
    std::unique_ptr<WiFiAdapter> wifi;
    std::vector<WiFiStatus> callbacks;
    Fixture() { Reset(); wifi.reset(CreateWiFiAdapter()); RODAK_CHECK(wifi->Init()); }
    ~Fixture() { wifi.reset(); }
    void Start(const std::string& ssid = "known-ap") {
        RODAK_CHECK(wifi->Connect(ssid, "test-only-password", [this](WiFiStatus status) { callbacks.push_back(status); }));
    }
    void Establish(const std::string& ssid = "known-ap") {
        Start(ssid); Connected(ssid); GotIP();
        RODAK_CHECK_EQ(wifi->GetStatus(), WiFiStatus::kConnected);
    }
};
struct Gate {
    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false, released = false;
    void Block() {
        std::unique_lock<std::mutex> lock(mutex); entered = true; condition.notify_all();
        condition.wait(lock, [this]() { return released; });
    }
    void Wait() { std::unique_lock<std::mutex> lock(mutex); condition.wait(lock, [this]() { return entered; }); }
    void Release() { std::lock_guard<std::mutex> lock(mutex); released = true; condition.notify_all(); }
};
}

RODAK_TEST("WiFi init sets the DHCP hostname and registers the same mDNS name before connecting") {
    Fixture f;
    RODAK_CHECK(NetifHostname() == "rodakos-c3b430");
    RODAK_CHECK(MdnsHostname() == "rodakos-c3b430");
    RODAK_CHECK(MdnsInstanceName() == "RodakOS");
    RODAK_CHECK(ConnectCalls() == 0);
}

RODAK_TEST("WiFi init still succeeds when mDNS cannot start") {
    Reset();
    SetMdnsInitResult(ESP_ERR_NO_MEM);
    std::unique_ptr<WiFiAdapter> wifi(CreateWiFiAdapter());
    RODAK_CHECK(wifi->Init());
    RODAK_CHECK(NetifHostname() == "rodakos-c3b430");
    RODAK_CHECK(MdnsHostname().empty());
}

RODAK_TEST("WiFi recovery backs off through a long AP outage and resumes the same configuration") {
    Fixture f; f.Establish();
    RODAK_CHECK_EQ(f.callbacks.size(), 1u);
    Disconnected("known-ap");
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    RODAK_CHECK(f.wifi->GetIPAddress().empty());
    for (uint32_t attempt = 0; attempt < 12; ++attempt) {
        int before = ConnectCalls();
        uint32_t delay = WiFiRecoveryBackoffMs(attempt);
        Advance(delay - 1); RODAK_CHECK_EQ(ConnectCalls(), before);
        Advance(1); RODAK_CHECK_EQ(ConnectCalls(), before + 1);
        RODAK_CHECK_EQ(ConfiguredSSID(), "known-ap");
        if (attempt < 11) Disconnected("known-ap");
    }
    Connected("known-ap"); GotIP(0xc0000202);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetIPAddress(), "192.0.2.2");
    RODAK_CHECK_EQ(f.callbacks.size(), 2u);
    RODAK_CHECK_EQ(DriverOverlaps(), 0);
    int before = ConnectCalls(); Advance(300000); RODAK_CHECK_EQ(ConnectCalls(), before);
}

RODAK_TEST("WiFi recovery does not depend on a user callback") {
    Fixture f;
    RODAK_CHECK(f.wifi->Connect("known-ap", "test-only", {}));
    Connected("known-ap"); GotIP(); Disconnected("known-ap"); Advance(1000);
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    Connected("known-ap"); GotIP(); RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
}

RODAK_TEST("WiFi initial bad credentials stop after the finite retry budget") {
    Fixture f; f.Start();
    for (int i = 0; i < 4; ++i) Disconnected("known-ap");
    RODAK_CHECK_EQ(ConnectCalls(), 4);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kFailed);
    RODAK_CHECK_EQ(f.callbacks.size(), 1u);
    RODAK_CHECK_EQ(f.callbacks[0], WiFiStatus::kFailed);
    Advance(300000); Disconnected("known-ap");
    RODAK_CHECK_EQ(ConnectCalls(), 4);
}

RODAK_TEST("WiFi manual disconnect cancels an already queued recovery tick and late IP") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000, false);
    RODAK_CHECK(f.wifi->DisconnectAndWait(5));
    Drain(); Connected("known-ap"); GotIP(); Disconnected("known-ap"); Advance(300000);
    RODAK_CHECK_EQ(ConnectCalls(), 1);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kDisconnected);
    RODAK_CHECK(f.wifi->GetIPAddress().empty());
}

RODAK_TEST("WiFi changing SSID cancels old ticks and does not inherit persistent recovery eligibility") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000, false);
    f.Start("new-ap"); Drain(); Disconnected("known-ap"); Connected("known-ap"); GotIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    RODAK_CHECK(f.wifi->GetIPAddress().empty());
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    for (int i = 0; i < 4; ++i) Disconnected("new-ap");
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kFailed);
    int before = ConnectCalls(); Advance(300000); RODAK_CHECK_EQ(ConnectCalls(), before);
}

RODAK_TEST("WiFi recovery watchdog waits for confirmed disconnect before another attempt") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000);
    SetDisconnectResult(ESP_OK);
    Advance(20000); RODAK_CHECK_EQ(ConnectCalls(), 2);
    for (int i = 0; i < 3; ++i) { Advance(1000); RODAK_CHECK_EQ(ConnectCalls(), 2); }
    Connected("known-ap"); GotIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    Disconnected("known-ap");
    Advance(1999); RODAK_CHECK_EQ(ConnectCalls(), 2);
    Advance(1); RODAK_CHECK_EQ(ConnectCalls(), 3);
    Connected("known-ap"); GotIP(); RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    SetDisconnectResult(ESP_ERR_WIFI_NOT_CONNECT);
}

RODAK_TEST("WiFi DHCP loss has a watchdog even without station disconnect events") {
    Fixture f; f.Establish(); LostIP(); Advance(19999);
    RODAK_CHECK_EQ(ConnectCalls(), 1); Advance(1); Advance(1000);
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    Connected("known-ap"); GotIP(); RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
}

RODAK_TEST("WiFi late disconnect for the same SSID cannot tear down the recovered live link") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000);
    Connected("known-ap"); GotIP(); Disconnected("known-ap", true); Advance(30000);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(ConnectCalls(), 2);
}

RODAK_TEST("WiFi failed connect API and full event queue retain bounded recovery") {
    Fixture f; f.Establish(); Disconnected("known-ap");
    SetEventPostFailure(true); Advance(5000); RODAK_CHECK_EQ(ConnectCalls(), 1);
    SetEventPostFailure(false); SetConnectResult(ESP_FAIL); Advance(1000);
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    Advance(1999); RODAK_CHECK_EQ(ConnectCalls(), 2); Advance(1); RODAK_CHECK_EQ(ConnectCalls(), 3);
    SetConnectResult(ESP_OK); Advance(4000); Connected("known-ap"); GotIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
}

RODAK_TEST("WiFi driver owner serializes a manual disconnect against an active retry") {
    Fixture f; f.Establish(); Disconnected("known-ap");
    Gate gate; BeforeConnect([&]() { gate.Block(); });
    std::thread retry([]() { Advance(1000); }); gate.Wait();
    std::atomic<bool> done{false};
    std::thread stop([&]() { f.wifi->Disconnect(); done = true; });
    gate.Release(); retry.join(); stop.join(); BeforeConnect({});
    RODAK_CHECK(done); RODAK_CHECK_EQ(DriverOverlaps(), 0);
    int before = ConnectCalls(); Advance(30000); RODAK_CHECK_EQ(ConnectCalls(), before);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kDisconnected);
}

RODAK_TEST("WiFi deinit drains a timer callback already selected by the daemon before destruction") {
    Fixture f; f.Establish(); Disconnected("known-ap");
    Gate gate; BeforeTimer([&]() { gate.Block(); });
    std::thread timer([]() { Advance(1000, false); }); gate.Wait();
    std::atomic<bool> done{false};
    std::thread shutdown([&]() { f.wifi->Deinit(); done = true; });
    while (!TimerDeletionRequested()) std::this_thread::yield();
    RODAK_CHECK_FALSE(done); gate.Release(); timer.join(); shutdown.join(); BeforeTimer({});
    RODAK_CHECK(done); RODAK_CHECK_EQ(LiveTimers(), 0); Drain();
    RODAK_CHECK_EQ(ConnectCalls(), 1); RODAK_CHECK_EQ(DriverOverlaps(), 0);
    f.wifi.reset(); Advance(30000);
}

RODAK_TEST("WiFi deinit and reinit reject old recovery events") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000, false);
    f.wifi->Deinit(); RODAK_CHECK_EQ(LiveTimers(), 0);
    RODAK_CHECK(f.wifi->Init()); f.Start("new-ap"); Drain();
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    RODAK_CHECK_EQ(ConfiguredSSID(), "new-ap");
    Connected("new-ap"); GotIP(); RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
}

RODAK_TEST("WiFi recovery backoff cannot overflow") {
    RODAK_CHECK_EQ(WiFiRecoveryBackoffMs(0), 1000u);
    RODAK_CHECK_EQ(WiFiRecoveryBackoffMs(4), 16000u);
    RODAK_CHECK_EQ(WiFiRecoveryBackoffMs(5), 30000u);
    RODAK_CHECK_EQ(WiFiRecoveryBackoffMs(UINT32_MAX), 30000u);
}

RODAK_TEST("WiFi stale association and GOT IP cannot complete an unassociated retry") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000);
    StaleConnected("known-ap"); StaleGotIP(0xc0000201);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    RODAK_CHECK(f.wifi->GetIPAddress().empty());
    Connected("known-ap"); GotIP(0xc0000202); StaleGotIP(0xc0000201);
    RODAK_CHECK_EQ(f.wifi->GetIPAddress(), "192.0.2.2");
    RODAK_CHECK_EQ(f.callbacks.size(), 2u);
}

RODAK_TEST("WiFi unknown driver state uses the stop barrier before retrying") {
    Fixture f; f.Establish(); SetAPInfoResult(ESP_FAIL); SetDisconnectResult(ESP_FAIL);
    Disconnected("known-ap");
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    Advance(30000); RODAK_CHECK_EQ(ConnectCalls(), 1);
    SetAPInfoResult(ESP_OK); SetDisconnectResult(ESP_ERR_WIFI_NOT_CONNECT);
    Advance(1000); RODAK_CHECK_EQ(ConnectCalls(), 1);
    Advance(1000); RODAK_CHECK_EQ(ConnectCalls(), 2);
    Connected("known-ap"); GotIP(); RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
}

RODAK_TEST("WiFi manual disconnect timeout leaves recovery cancelled until its barrier settles") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000, false);
    SetDisconnectResult(ESP_OK);
    RODAK_CHECK_FALSE(f.wifi->DisconnectAndWait(1));
    Drain(); Connected("known-ap"); GotIP(); Disconnected("known-ap", true);
    Advance(30000); RODAK_CHECK_EQ(ConnectCalls(), 1);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kDisconnected);
    SetDisconnectResult(ESP_ERR_WIFI_NOT_CONNECT);
    RODAK_CHECK(f.wifi->DisconnectAndWait(1));
    f.Start("new-ap"); RODAK_CHECK_EQ(ConnectCalls(), 2);
    Connected("new-ap"); GotIP(); RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
}

RODAK_TEST("WiFi explicit same SSID connection also revokes the previous generation") {
    Fixture f; f.Establish(); Disconnected("known-ap"); Advance(1000, false);
    f.Start("known-ap"); Drain();
    for (int i = 0; i < 4; ++i) Disconnected("known-ap");
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kFailed);
    int before = ConnectCalls(); Advance(300000); RODAK_CHECK_EQ(ConnectCalls(), before);
}

RODAK_TEST("WiFi live AP verification preserves full length and raw SSID octets") {
    for (const std::string& ssid : {std::string(32, 'x'), std::string("raw\0ssid", 8),
                                  std::string({static_cast<char>(0x80), static_cast<char>(0xff), 'a'})}) {
        Fixture f; f.Establish(ssid); Disconnected(ssid); Advance(1000);
        Connected(ssid); GotIP();
        RODAK_CHECK_EQ(f.wifi->GetConnectedSSID(), ssid);
        RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    }
}

RODAK_TEST("WiFi delayed LOST IP cannot arm a watchdog while current live IP is healthy") {
    Fixture f; f.Establish(); GotIP(0xc0000202);
    StaleLostIP(); Advance(30000);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetIPAddress(), "192.0.2.2");
    RODAK_CHECK_EQ(ConnectCalls(), 1);
    RODAK_CHECK_EQ(DisconnectCalls(), 0);
}

RODAK_TEST("WiFi foreign or missing LOST IP netif is rejected before querying the SDK") {
    Fixture f; f.Establish();
    int queries = IPInfoCalls();
    ForeignLostIP(); MissingLostIP(); Advance(30000);
    RODAK_CHECK_EQ(IPInfoCalls(), queries);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetIPAddress(), "192.0.2.1");
    RODAK_CHECK_EQ(ConnectCalls(), 1);
    RODAK_CHECK_EQ(DisconnectCalls(), 0);
}

RODAK_TEST("WiFi failed live IP query is not accepted as proof of IP loss") {
    Fixture f; f.Establish(); SetIPInfoResult(ESP_FAIL);
    LostIP(); Advance(30000);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(DisconnectCalls(), 0);
    SetIPInfoResult(ESP_OK); StaleLostIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    RODAK_CHECK(f.wifi->GetIPAddress().empty());
    Advance(20000); Advance(1000);
    RODAK_CHECK_EQ(ConnectCalls(), 2);
}

RODAK_TEST("WiFi valid DHCP renewal cancels a LOST IP watchdog and rejects its delayed duplicates") {
    Fixture f; f.Establish(); LostIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);
    Advance(19000); GotIP(0xc0000202); StaleLostIP(); Advance(30000);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetIPAddress(), "192.0.2.2");
    RODAK_CHECK_EQ(ConnectCalls(), 1);
    RODAK_CHECK_EQ(DisconnectCalls(), 0);
}

RODAK_TEST("WiFi link info reports the driver's RSSI, gateway and netmask only while connected") {
    Fixture fixture;
    RODAK_CHECK_FALSE(fixture.wifi->GetLinkInfo().valid);
    fixture.Establish();
    const WiFiLinkInfo info = fixture.wifi->GetLinkInfo();
    RODAK_CHECK(info.valid);
    RODAK_CHECK_EQ(static_cast<int>(info.rssi), -57);
    RODAK_CHECK_EQ(info.gateway, std::string("192.168.88.1"));
    RODAK_CHECK_EQ(info.netmask, std::string("255.255.255.0"));
    SetAPInfoResult(ESP_FAIL);
    RODAK_CHECK_FALSE(fixture.wifi->GetLinkInfo().valid);
    SetAPInfoResult(ESP_OK);
}

RODAK_TEST("WiFi stops retrying and reports an auth rejection when the password is refused") {
    Fixture fixture;
    fixture.Start();
    Disconnected("known-ap", false, 202);
    RODAK_CHECK_EQ(fixture.wifi->GetStatus(), WiFiStatus::kFailed);
    RODAK_CHECK(fixture.wifi->LastFailureWasAuthRejected());
    // Scoped to the network that refused the password, not the saved or previous one.
    RODAK_CHECK_EQ(fixture.wifi->AuthRejectedSSID(), std::string("known-ap"));
    RODAK_CHECK_EQ(fixture.callbacks.size(), static_cast<size_t>(1));
    RODAK_CHECK(fixture.callbacks.back() == WiFiStatus::kFailed);

    // A new attempt clears the flag.
    fixture.Start();
    RODAK_CHECK_FALSE(fixture.wifi->LastFailureWasAuthRejected());
    RODAK_CHECK(fixture.wifi->AuthRejectedSSID().empty());
}

RODAK_TEST("WiFi keeps retrying other failures and does not report them as auth rejections") {
    Fixture fixture;
    fixture.Start();
    Disconnected("known-ap", false, 201);
    RODAK_CHECK_EQ(fixture.wifi->GetStatus(), WiFiStatus::kConnecting);
    RODAK_CHECK_FALSE(fixture.wifi->LastFailureWasAuthRejected());
}

RODAK_TEST("WiFi a failed attempt does not block the next connection or a scan") {
    Fixture fixture;
    fixture.Start("other-ap");
    // The AP rejects the password. The real driver then answers esp_wifi_disconnect() with
    // ESP_OK and posts no further event, although the station is no longer associated.
    SetDisconnectResult(ESP_OK);
    Disconnected("other-ap", false, 202);
    RODAK_CHECK_EQ(fixture.wifi->GetStatus(), WiFiStatus::kFailed);

    // Falling back to the saved network must start a new attempt, not wait for a disconnect
    // event that the driver will never send.
    RODAK_CHECK(fixture.wifi->Connect("known-ap", "test-only-password", [](WiFiStatus) {}));
    RODAK_CHECK_EQ(fixture.wifi->GetStatus(), WiFiStatus::kConnecting);
    Connected("known-ap");
    GotIP();
    RODAK_CHECK_EQ(fixture.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK(fixture.wifi->StartScan([](const std::vector<WiFiScanResult>&) {}));
}

RODAK_TEST("WiFi scanning works after a failed attempt with no fallback") {
    Fixture fixture;
    fixture.Start("other-ap");
    SetDisconnectResult(ESP_OK);
    Disconnected("other-ap", false, 202);
    RODAK_CHECK_EQ(fixture.wifi->GetStatus(), WiFiStatus::kFailed);
    RODAK_CHECK(fixture.wifi->DisconnectAndWait(2000));
    RODAK_CHECK(fixture.wifi->StartScan([](const std::vector<WiFiScanResult>&) {}));
}

RODAK_TEST("WiFiConfig upgrades legacy single-slot NVS and preserves confirmed backup across trial writes") {
    Reset();
    SeedLegacyNvsWifi("legacy-ap", "legacy-pass");

    WiFiConfig config;
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);
    RODAK_CHECK_EQ(state.active_ssid, std::string("legacy-ap"));

    RODAK_CHECK(config.SaveCredentials("trial-one", "pass-one"));
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active);
    RODAK_CHECK(state.has_backup);
    RODAK_CHECK_EQ(state.active_ssid, std::string("trial-one"));
    RODAK_CHECK_EQ(state.backup_ssid, std::string("legacy-ap"));

    // A second reprovisioning while still unconfirmed must keep the confirmed backup slot.
    RODAK_CHECK(config.SaveCredentials("trial-two", "pass-two"));
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active);
    RODAK_CHECK_EQ(state.active_ssid, std::string("trial-two"));
    RODAK_CHECK_EQ(state.backup_ssid, std::string("legacy-ap"));

    std::string backup_ssid;
    std::string backup_pass;
    RODAK_CHECK(config.LoadBackupCredentials(backup_ssid, backup_pass));
    RODAK_CHECK_EQ(backup_ssid, std::string("legacy-ap"));
    RODAK_CHECK_EQ(backup_pass, std::string("legacy-pass"));
}

RODAK_TEST("WiFi first provisioning saves directly as confirmed and never rolls back") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("first-ap", "first-pass"));

    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);

    bool rollback_called = false;
    f.wifi->SetTrialRollbackCallback([&](const std::string&, const std::string&) {
        rollback_called = true;
    });
    RODAK_CHECK(f.wifi->Connect("first-ap", "first-pass", [&](WiFiStatus s) {
        f.callbacks.push_back(s);
    }));
    Disconnected("first-ap", false, 202);
    RODAK_CHECK_FALSE(rollback_called);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kFailed);
    RODAK_CHECK_EQ(config.GetSavedSSID(), std::string("first-ap"));
}

RODAK_TEST("WiFi trial promotes immediately on IP for unbound devices and clears backup") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "office-pass"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return false; });

    RODAK_CHECK(f.wifi->Connect("office-ap", "office-pass", [&](WiFiStatus s) {
        f.callbacks.push_back(s);
    }));
    Connected("office-ap");
    GotIP();

    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);
    RODAK_CHECK_EQ(state.active_ssid, std::string("office-ap"));
    RODAK_CHECK(NvsGetString("wifi", "prev_ssid").empty());
    RODAK_CHECK(NvsGetString("wifi", "prev_pass").empty());
    RODAK_CHECK_EQ(NvsGetInt("wifi", "trial_fails", -1), 0);
}

RODAK_TEST("WiFi trial waits for cloud confirmation on bound devices and promotes on MQTT reachability") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "office-pass"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });

    RODAK_CHECK(f.wifi->Connect("office-ap", "office-pass", [&](WiFiStatus s) {
        f.callbacks.push_back(s);
    }));
    Connected("office-ap");
    GotIP();

    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active);
    RODAK_CHECK_EQ(state.backup_ssid, std::string("home-ap"));

    Advance(kWiFiTrialTimeoutMs - 1000);
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active);
    RODAK_CHECK_EQ(f.wifi->GetConnectedSSID(), std::string("office-ap"));

    f.wifi->NotifyCloudReachable(f.wifi->CloudLinkGeneration());
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);
    RODAK_CHECK_EQ(state.active_ssid, std::string("office-ap"));
    RODAK_CHECK(NvsGetString("wifi", "prev_pass").empty());

    // Advancing well past the old deadline cannot roll back a promoted network.
    Advance(kWiFiTrialTimeoutMs);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("office-ap"));
}

RODAK_TEST("WiFi Settings save-after-connect flow activates trial and handles early or late cloud confirmation") {
    // Case 1: MQTT connects before Settings persists the trial credentials.
    {
        Fixture f;
        WiFiConfig config;
        RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
        f.wifi->SetTrialRequiresCloudCheck([]() { return true; });

        RODAK_CHECK(f.wifi->Connect("office-ap", "office-pass", [&](WiFiStatus s) {
            f.callbacks.push_back(s);
        }));
        Connected("office-ap");
        GotIP();
        f.wifi->NotifyCloudReachable(f.wifi->CloudLinkGeneration());

        RODAK_CHECK(config.SaveCredentials("office-ap", "office-pass"));
        f.wifi->SyncTrialFromStorage("office-pass");

        WiFiTrialState state;
        RODAK_CHECK(config.GetTrialState(state));
        RODAK_CHECK_FALSE(state.active);
        RODAK_CHECK_FALSE(state.has_backup);
        RODAK_CHECK_EQ(state.active_ssid, std::string("office-ap"));
    }

    // Case 2: Settings saves a captive portal after IP; trial rolls back after 120 s.
    {
        Fixture f;
        WiFiConfig config;
        RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
        f.wifi->SetTrialRequiresCloudCheck([]() { return true; });

        std::string rolled_from;
        std::string rolled_to;
        f.wifi->SetTrialRollbackCallback([&](const std::string& from, const std::string& to) {
            rolled_from = from;
            rolled_to = to;
        });

        RODAK_CHECK(f.wifi->Connect("captive-ap", "captive-pass", [&](WiFiStatus s) {
            f.callbacks.push_back(s);
        }));
        Connected("captive-ap");
        GotIP();
        RODAK_CHECK(config.SaveCredentials("captive-ap", "captive-pass"));
        f.wifi->SyncTrialFromStorage("captive-pass");

        WiFiTrialState state;
        RODAK_CHECK(config.GetTrialState(state));
        RODAK_CHECK(state.active);
        RODAK_CHECK_EQ(state.failed_attempts, 1);

        Advance(kWiFiTrialTimeoutMs);
        RODAK_CHECK_EQ(rolled_from, std::string("captive-ap"));
        RODAK_CHECK_EQ(rolled_to, std::string("home-ap"));
        RODAK_CHECK_EQ(ConfiguredSSID(), std::string("home-ap"));
        RODAK_CHECK_EQ(ConfiguredPassword(), std::string("home-pass"));
        Connected("home-ap");
        GotIP();
        RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
        RODAK_CHECK_EQ(f.wifi->GetConnectedSSID(), std::string("home-ap"));
        RODAK_CHECK_EQ(DriverOverlaps(), 0);
    }
}

RODAK_TEST("WiFi trial rolls back a bound captive portal after 120 s including async disconnect barrier") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("captive-ap", "captive-pass"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });

    std::string rolled_from;
    std::string rolled_to;
    f.wifi->SetTrialRollbackCallback([&](const std::string& from, const std::string& to) {
        rolled_from = from;
        rolled_to = to;
    });

    RODAK_CHECK(f.wifi->Connect("captive-ap", "captive-pass", [&](WiFiStatus s) {
        f.callbacks.push_back(s);
    }));
    Connected("captive-ap");
    GotIP();

    // Driver returns ESP_OK on disconnect and settles asynchronously on DISCONNECTED.
    SetDisconnectResult(ESP_OK);
    Advance(kWiFiTrialTimeoutMs - 1);
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("captive-ap"));
    RODAK_CHECK(rolled_to.empty());

    Advance(1);
    RODAK_CHECK_EQ(DisconnectCalls(), 1);
    // Still waiting for driver disconnect confirmation before switching SSID.
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("captive-ap"));

    // Late GOT_IP for the captive portal cannot reopen the rolled-back generation.
    StaleGotIP(0xc0000201);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnecting);

    // Driver confirms disconnect: adapter now switches to the backup credentials.
    Disconnected("captive-ap");
    RODAK_CHECK_EQ(rolled_from, std::string("captive-ap"));
    RODAK_CHECK_EQ(rolled_to, std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredPassword(), std::string("home-pass"));

    Connected("home-ap");
    GotIP(0xc0000209);
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetConnectedSSID(), std::string("home-ap"));
    RODAK_CHECK_EQ(f.wifi->GetIPAddress(), std::string("192.0.2.9"));
    // Trial callback must not receive a second kConnected for the backup network.
    RODAK_CHECK_EQ(f.callbacks.size(), static_cast<size_t>(1));
    RODAK_CHECK_EQ(DriverOverlaps(), 0);

    std::string saved_ssid;
    std::string saved_pass;
    RODAK_CHECK(config.LoadCredentials(saved_ssid, saved_pass));
    RODAK_CHECK_EQ(saved_ssid, std::string("home-ap"));
    RODAK_CHECK_EQ(saved_pass, std::string("home-pass"));
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);
    SetDisconnectResult(ESP_ERR_WIFI_NOT_CONNECT);
}

RODAK_TEST("WiFi trial rolls back immediately on wrong password without waiting 120 s") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("wrong-pass-ap", "bad-secret"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });

    std::string rolled_from;
    std::string rolled_to;
    f.wifi->SetTrialRollbackCallback([&](const std::string& from, const std::string& to) {
        rolled_from = from;
        rolled_to = to;
    });

    RODAK_CHECK(f.wifi->Connect("wrong-pass-ap", "bad-secret", [&](WiFiStatus s) {
        f.callbacks.push_back(s);
    }));
    Disconnected("wrong-pass-ap", false, 202);

    RODAK_CHECK_EQ(rolled_from, std::string("wrong-pass-ap"));
    RODAK_CHECK_EQ(rolled_to, std::string("home-ap"));
    RODAK_CHECK(f.wifi->LastFailureWasAuthRejected());
    RODAK_CHECK_EQ(f.wifi->AuthRejectedSSID(), std::string("wrong-pass-ap"));
    RODAK_CHECK_EQ(f.callbacks.size(), static_cast<size_t>(1));
    RODAK_CHECK_EQ(f.callbacks[0], WiFiStatus::kFailed);
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredPassword(), std::string("home-pass"));

    Connected("home-ap");
    GotIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetConnectedSSID(), std::string("home-ap"));
    RODAK_CHECK_EQ(DriverOverlaps(), 0);
}

RODAK_TEST("WiFi trial rolls back when AP-not-found exhausts initial connect retries") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("missing-ap", "some-pass"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return false; });

    std::string rolled_to;
    f.wifi->SetTrialRollbackCallback([&](const std::string&, const std::string& to) {
        rolled_to = to;
    });

    RODAK_CHECK(f.wifi->Connect("missing-ap", "some-pass", [&](WiFiStatus s) {
        f.callbacks.push_back(s);
    }));
    for (int i = 0; i < 4; ++i) {
        Disconnected("missing-ap", false, 201);
    }

    RODAK_CHECK_EQ(rolled_to, std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredPassword(), std::string("home-pass"));
    Connected("home-ap");
    GotIP();
    RODAK_CHECK_EQ(f.wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(f.wifi->GetConnectedSSID(), std::string("home-ap"));
}

RODAK_TEST("WiFi trial persists attempt counts across power-loss reboots and rolls back after budget") {
    Reset();
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("blackhole-ap", "blackhole-pass"));

    for (int boot = 1; boot <= kWiFiTrialMaxAttempts; ++boot) {
        std::unique_ptr<WiFiAdapter> wifi(CreateWiFiAdapter());
        RODAK_CHECK(wifi->Init());
        wifi->SetTrialRequiresCloudCheck([]() { return true; });
        RODAK_CHECK(wifi->Connect("blackhole-ap", "blackhole-pass", [](WiFiStatus) {}));
        RODAK_CHECK_EQ(ConfiguredSSID(), std::string("blackhole-ap"));
        WiFiTrialState state;
        RODAK_CHECK(config.GetTrialState(state));
        RODAK_CHECK(state.active);
        RODAK_CHECK_EQ(state.failed_attempts, boot);
        // Simulate sudden power cut before the 120 s timeout completes.
        wifi->Deinit();
    }

    // Boot #6 sees trial_fails == kWiFiTrialMaxAttempts and rolls back immediately.
    std::unique_ptr<WiFiAdapter> wifi(CreateWiFiAdapter());
    RODAK_CHECK(wifi->Init());
    int sync_requests = 0;
    wifi->SetRollbackIPCallback([&]() { ++sync_requests; });
    std::string rolled_from;
    std::string rolled_to;
    wifi->SetTrialRollbackCallback([&](const std::string& from, const std::string& to) {
        rolled_from = from;
        rolled_to = to;
    });
    RODAK_CHECK(wifi->Connect("blackhole-ap", "blackhole-pass", [](WiFiStatus) {}));
    RODAK_CHECK_EQ(rolled_from, std::string("blackhole-ap"));
    RODAK_CHECK_EQ(rolled_to, std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredSSID(), std::string("home-ap"));
    RODAK_CHECK_EQ(ConfiguredPassword(), std::string("home-pass"));

    Connected("home-ap");
    RODAK_CHECK_EQ(sync_requests, 0);
    GotIP();
    RODAK_CHECK_EQ(sync_requests, 1);
    RODAK_CHECK_EQ(wifi->GetStatus(), WiFiStatus::kConnected);
    RODAK_CHECK_EQ(wifi->GetConnectedSSID(), std::string("home-ap"));

    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);
    RODAK_CHECK_EQ(state.active_ssid, std::string("home-ap"));
}

RODAK_TEST("WiFiConfig ClearCredentials wipes backup slot and NVS write failure restores prior snapshot") {
    Reset();
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));

    // Inject a partial NVS write failure mid-snapshot and verify atomic restore.
    FailNextNvsWriteKey("prev_pass");
    RODAK_CHECK_FALSE(config.SaveCredentials("broken-ap", "broken-pass"));
    std::string ssid;
    std::string password;
    RODAK_CHECK(config.LoadCredentials(ssid, password));
    RODAK_CHECK_EQ(ssid, std::string("home-ap"));
    RODAK_CHECK_EQ(password, std::string("home-pass"));
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);

    // Enter trial, then verify ClearCredentials leaves zero residual keys/secrets.
    RODAK_CHECK(config.SaveCredentials("trial-ap", "trial-pass"));
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active);
    RODAK_CHECK(config.ClearCredentials());

    RODAK_CHECK_FALSE(config.LoadCredentials(ssid, password));
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK_FALSE(state.active);
    RODAK_CHECK_FALSE(state.has_backup);
    for (const char* key : {"ssid", "password", "confirmed", "trial", "prev_ssid",
                            "prev_pass", "trial_fails", "undo_v1"}) {
        RODAK_CHECK_FALSE(NvsHasKey("wifi", key));
    }
}

RODAK_TEST("WiFi recovers complete credentials after a power cut at each NVS write") {
    enum class Action { kSave, kConfirm, kRollback, kClear };
    for (Action action : {Action::kSave, Action::kConfirm, Action::kRollback, Action::kClear}) {
        // Journal, seven legacy fields, then journal removal.
        for (int cut = 1; cut <= 9; ++cut) {
            Reset();
            WiFiConfig config;
            SeedLegacyNvsWifi("home-ap", "home-pass");
            if (action != Action::kSave) {
                RODAK_CHECK(config.SaveCredentials("office-ap", "office-pass"));
                int32_t count = 0;
                RODAK_CHECK(config.RecordTrialAttempt(count));
            }
            InterruptNextWifiSnapshot(cut);
            bool interrupted = false;
            std::string ssid;
            std::string password;
            try {
                switch (action) {
                    case Action::kSave: (void)config.SaveCredentials("office-ap", "office-pass"); break;
                    case Action::kConfirm: (void)config.ConfirmTrial("office-ap"); break;
                    case Action::kRollback: (void)config.RollbackTrial(ssid, password, "office-ap"); break;
                    case Action::kClear: (void)config.ClearCredentials(); break;
                }
            } catch (const SimulatedPowerLoss&) {
                interrupted = true;
            }
            RODAK_CHECK(interrupted);
            WiFiConfig rebooted;
            const bool saved = rebooted.LoadCredentials(ssid, password);
            WiFiTrialState state;
            RODAK_CHECK(rebooted.GetTrialState(state));
            RODAK_CHECK_FALSE(NvsHasKey("wifi", "undo_v1"));
            if (action == Action::kClear) {
                RODAK_CHECK(!saved && !state.active && !state.has_backup);
                RODAK_CHECK_FALSE(NvsHasKey("wifi", "password"));
                RODAK_CHECK_FALSE(NvsHasKey("wifi", "prev_pass"));
                continue;
            }
            RODAK_CHECK(saved);
            const bool committed = cut == 9;
            const bool trial = action == Action::kSave ? committed : !committed;
            const bool office = trial || (committed && action == Action::kConfirm);
            RODAK_CHECK_EQ(ssid, office ? "office-ap" : "home-ap");
            RODAK_CHECK_EQ(password, office ? "office-pass" : "home-pass");
            RODAK_CHECK_EQ(state.active, trial);
            RODAK_CHECK_EQ(state.has_backup, trial);
            RODAK_CHECK_EQ(state.failed_attempts, trial && action != Action::kSave ? 1 : 0);
            if (trial) {
                RODAK_CHECK(rebooted.LoadBackupCredentials(ssid, password));
                RODAK_CHECK_EQ(ssid, "home-ap");
                RODAK_CHECK_EQ(password, "home-pass");
            }
        }
    }
}

RODAK_TEST("WiFi rejects stale trial operations after replacing the password for the same SSID") {
    Reset();
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "office-pass"));
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    const uint32_t stale = state.revision;
    RODAK_CHECK(stale != 0);
    RODAK_CHECK(config.SaveCredentials("office-ap", "replacement"));
    std::string password = "office-pass";
    RODAK_CHECK(config.GetTrialState(state, &password));
    RODAK_CHECK_FALSE(state.active);
    std::string ssid;
    int32_t count = 0;
    RODAK_CHECK_FALSE(config.RecordTrialAttempt(count, stale));
    RODAK_CHECK_FALSE(config.ConfirmTrial("office-ap", stale));
    RODAK_CHECK_FALSE(config.RollbackTrial(ssid, password, "office-ap", stale));
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active && state.backup_ssid == "home-ap" && state.revision != stale);
    RODAK_CHECK_EQ(state.failed_attempts, 0);
    const uint32_t current = state.revision;
    RODAK_CHECK(config.RecordTrialAttempt(count, current));
    RODAK_CHECK(config.ConfirmTrial("office-ap", current));
}

RODAK_TEST("WiFi forget takes precedence over in-flight MQTT confirmation") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "test-only-password"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });
    f.Establish("office-ap");

    Gate confirmation;
    BeforeNextWifiJournalWrite([&]() { confirmation.Block(); });
    std::thread mqtt([&]() { f.wifi->NotifyCloudReachable(f.wifi->CloudLinkGeneration()); });
    confirmation.Wait();
    // Release the MQTT writer only once Settings is contending for the same namespace.
    BeforeNextTaskDelay([&]() { confirmation.Release(); });
    bool cleared = false;
    std::thread settings([&]() {
        WiFiConfig ui;
        cleared = ui.ClearCredentials();
        f.wifi->Disconnect();
    });
    settings.join();
    mqtt.join();
    RODAK_CHECK(cleared);
    RODAK_CHECK(config.GetSavedSSID().empty());
    RODAK_CHECK_FALSE(NvsHasKey("wifi", "password"));
    RODAK_CHECK_FALSE(NvsHasKey("wifi", "prev_pass"));
    RODAK_CHECK_FALSE(NvsHasKey("wifi", "undo_v1"));
}

RODAK_TEST("WiFi confirmation for an old password cannot promote a replacement with the same SSID") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "test-only-password"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });
    f.Establish("office-ap");

    // Serial provisioning saves first and disconnects after saving cloud configuration.
    RODAK_CHECK(config.SaveCredentials("office-ap", "different-pass"));
    f.wifi->NotifyCloudReachable(f.wifi->CloudLinkGeneration());
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(state.active && state.backup_ssid == "home-ap");
}

RODAK_TEST("WiFi retries a failed rollback write on subsequent ticks") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("portal", "test-only-password"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });
    f.Establish("portal");
    FailNextNvsWriteKey("prev_pass");
    Advance(kWiFiTrialTimeoutMs);
    Advance(5 * kWiFiTrialTimeoutMs);
    RODAK_CHECK_EQ(config.GetSavedSSID(), "home-ap");
    RODAK_CHECK_EQ(ConfiguredSSID(), "home-ap");
}

RODAK_TEST("WiFi continues recovery after a synchronous driver failure on boot") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "office-pass"));
    SetConnectResult(ESP_FAIL);
    RODAK_CHECK(f.wifi->Connect("office-ap", "office-pass", [&](WiFiStatus status) {
        f.callbacks.push_back(status);
    }));
    RODAK_CHECK_EQ(f.callbacks.size(), 1u);
    RODAK_CHECK_EQ(f.callbacks.front(), WiFiStatus::kFailed);
    SetConnectResult(ESP_OK);
    Advance(1000);
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    RODAK_CHECK_EQ(ConfiguredSSID(), "home-ap");
    RODAK_CHECK_EQ(config.GetSavedSSID(), "home-ap");
}

RODAK_TEST("WiFi retries confirmation if a single NVS write failed") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "test-only-password"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });
    f.Establish("office-ap");
    FailNextNvsWriteKey("prev_pass");
    f.wifi->NotifyCloudReachable(f.wifi->CloudLinkGeneration());
    Advance(1000);
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state));
    RODAK_CHECK(!state.active && !state.has_backup);
}

RODAK_TEST("WiFi cannot leave a QR raw PSK trial pending across unlimited boots") {
    Reset();
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    const std::string psk(64, 'a');
    RODAK_CHECK_FALSE(config.SaveCredentials("office-ap", psk));
    RODAK_CHECK_EQ(config.GetSavedSSID(), "home-ap");
    RODAK_CHECK(config.SaveCredentials("office-ap", std::string(63, 'a')));
    // Inject a trial written before raw PSKs were rejected at admission.
    nvs_handle_t handle = 0;
    RODAK_CHECK_EQ(nvs_open("wifi", NVS_READWRITE, &handle), ESP_OK);
    RODAK_CHECK_EQ(nvs_set_str(handle, "password", psk.c_str()), ESP_OK);
    RODAK_CHECK_EQ(nvs_commit(handle), ESP_OK);
    nvs_close(handle);
    WiFiTrialState state;
    RODAK_CHECK(config.GetTrialState(state, &psk));
    RODAK_CHECK(state.active && state.has_backup);
    for (int boot = 0; boot <= kWiFiTrialMaxAttempts; ++boot) {
        std::unique_ptr<WiFiAdapter> wifi(CreateWiFiAdapter());
        RODAK_CHECK(wifi->Init());
        std::string ssid;
        std::string password;
        RODAK_CHECK(config.LoadCredentials(ssid, password));
        (void)wifi->Connect(ssid, password, [](WiFiStatus) {});
        Advance(kWiFiTrialTimeoutMs + 1000);
        if (config.GetSavedSSID() == "home-ap") break;
    }
    RODAK_CHECK_EQ(config.GetSavedSSID(), "home-ap");
}

RODAK_TEST("WiFi ignores MQTT success from a retired association, including a DHCP loss") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "test-only-password"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });
    f.Establish("home-ap");
    const auto old = f.wifi->CloudLinkGeneration();
    RODAK_CHECK_NE(old, 0u);
    RODAK_CHECK(config.SaveCredentials("office-ap", "test-only-password"));
    f.Establish("office-ap");
    const auto first = f.wifi->CloudLinkGeneration();
    RODAK_CHECK_NE(old, first);
    f.wifi->NotifyCloudReachable(old);
    LostIP();
    RODAK_CHECK_EQ(f.wifi->CloudLinkGeneration(), 0u);
    GotIP();
    const auto second = f.wifi->CloudLinkGeneration();
    RODAK_CHECK_NE(first, second);
    f.wifi->NotifyCloudReachable(first);
    WiFiTrialState trial;
    RODAK_CHECK(config.GetTrialState(trial));
    RODAK_CHECK(trial.active && trial.has_backup);
    f.wifi->NotifyCloudReachable(second);
    RODAK_CHECK(config.GetTrialState(trial));
    RODAK_CHECK(!trial.active && !trial.has_backup);
}

RODAK_TEST("WiFi retries a failed backup start and starts time sync only after IP") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("bad-ap", "test-only-password"));
    int sync_requests = 0;
    f.wifi->SetRollbackIPCallback([&]() { ++sync_requests; });
    f.Start("bad-ap");
    SetConnectResult(ESP_FAIL);
    Disconnected("bad-ap", false, 202);
    RODAK_CHECK_EQ(config.GetSavedSSID(), "home-ap");
    RODAK_CHECK_EQ(ConnectCalls(), 2);
    SetConnectResult(ESP_OK);
    Advance(1000);
    RODAK_CHECK_EQ(ConnectCalls(), 3);
    RODAK_CHECK_EQ(ConfiguredSSID(), "home-ap");
    Connected("home-ap");
    RODAK_CHECK_EQ(sync_requests, 0);
    GotIP();
    GotIP();
    RODAK_CHECK_EQ(sync_requests, 1);
    RODAK_CHECK_EQ(f.callbacks.size(), 1u);
    RODAK_CHECK_EQ(f.callbacks.front(), WiFiStatus::kFailed);
}

RODAK_TEST("WiFi retries a transient attempt-counter failure without restarting the trial") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "test-only-password"));
    FailNextNvsWriteKey("trial_fails");
    f.Start("office-ap");
    RODAK_CHECK_EQ(NvsGetInt("wifi", "trial_fails", -1), 0);
    Advance(1000);
    RODAK_CHECK_EQ(NvsGetInt("wifi", "trial_fails", -1), 1);
    Advance(kWiFiTrialTimeoutMs - 1000);
    RODAK_CHECK_EQ(ConfiguredSSID(), "home-ap");
}

RODAK_TEST("WiFi late IP cannot report success when a bound trial has expired") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("portal", "test-only-password"));
    f.wifi->SetTrialRequiresCloudCheck([]() { return true; });
    f.Start("portal");
    Connected("portal");
    SetEventPostFailure(true);
    Advance(kWiFiTrialTimeoutMs);
    SetEventPostFailure(false);
    GotIP();
    RODAK_CHECK(f.callbacks.empty());
    RODAK_CHECK_EQ(ConfiguredSSID(), "home-ap");
}

RODAK_TEST("WiFi retry after a rollback write error still cancels an outstanding association") {
    Fixture f;
    WiFiConfig config;
    RODAK_CHECK(config.SaveCredentials("home-ap", "home-pass"));
    RODAK_CHECK(config.SaveCredentials("office-ap", "test-only-password"));
    f.Start("office-ap");
    SetDisconnectResult(ESP_OK);
    FailNextNvsWriteKey("prev_pass");
    Advance(kWiFiTrialTimeoutMs);
    RODAK_CHECK_EQ(DisconnectCalls(), 0);
    Advance(1000);
    RODAK_CHECK_EQ(DisconnectCalls(), 1);
    RODAK_CHECK_EQ(ConfiguredSSID(), "office-ap");
    Disconnected("office-ap");
    RODAK_CHECK_EQ(ConfiguredSSID(), "home-ap");
    SetDisconnectResult(ESP_ERR_WIFI_NOT_CONNECT);
}
