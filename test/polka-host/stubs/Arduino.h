#pragma once
// Host stand-ins for the firmware's platform, enough for Polka.cpp.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <ctime>
#include <unistd.h>
unsigned long millis();
inline void delay(unsigned long ms) { usleep(ms * 1000); }
struct HostSerial { template <typename... A> void printf(const char* f, A... a) { std::fprintf(stderr, f, a...); } };
extern HostSerial INX_SERIAL;
struct HostEsp { uint64_t getEfuseMac() { return 0x0000A1B2C3D4E5F6ULL; } };
extern HostEsp ESP;
#define INX_VERSION "1.3.0"
