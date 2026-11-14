#pragma once
#include <string>
#include <vector>
struct WifiCredential { std::string ssid, password; };
struct HostWifiStore { std::vector<WifiCredential> creds{{"home", "x"}}; bool loadFromFile() { return true; } const std::vector<WifiCredential>& getCredentials() const { return creds; } const WifiCredential* findCredential(const std::string& s) const { for (auto& c : creds) if (c.ssid == s) return &c; return nullptr; } };
extern HostWifiStore WIFI_STORE;
