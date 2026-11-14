#pragma once
struct HostSettings { int getTimeZoneOffsetMinutes() const { return 180; } };
extern HostSettings SETTINGS;
