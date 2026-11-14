#pragma once
#include <string>
enum { WL_CONNECTED = 3, WL_DISCONNECTED = 6 };
enum { WIFI_STA, WIFI_OFF };
struct HostSsid { std::string s; const char* c_str() const { return s.c_str(); } };
struct HostWiFi { int state = WL_CONNECTED; int status() { return state; } void mode(int m) { if (m == WIFI_OFF) state = WL_DISCONNECTED; } int scanNetworks() { return 1; } HostSsid SSID(int) { return {"home"}; } int RSSI(int) { return -50; } void scanDelete() {} void begin(const char*, const char*) { state = WL_CONNECTED; } void disconnect(bool) { state = WL_DISCONNECTED; } };
extern HostWiFi WiFi;
