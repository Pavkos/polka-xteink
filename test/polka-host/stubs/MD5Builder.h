#pragma once
#include <algorithm>
#include "md5.h"
struct HostString { std::string s; const char* c_str() const { return s.c_str(); } };
class MD5Builder { Md5 m; std::string out; public: void begin() { m = Md5(); } void add(const uint8_t* p, size_t n) { m.add(p, n); } void calculate() { out = m.hex(); } HostString toString() { return {out}; } };
