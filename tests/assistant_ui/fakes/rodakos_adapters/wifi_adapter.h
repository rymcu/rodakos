#pragma once
#include <string>
struct WiFiScanResult { std::string ssid; };
enum class WiFiStatus { kDisconnected, kConnecting, kConnected, kFailed };
class WiFiAdapter {
public:
    WiFiStatus GetStatus() const { return status; }
    std::string GetConnectedSSID() const { return ssid; }
    WiFiStatus status = WiFiStatus::kConnected;
    std::string ssid = "host-ap";
};
