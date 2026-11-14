#pragma once
#include <cstring>
#include <string>
namespace EpdFontFamily { enum Style { REGULAR, BOLD }; }
namespace HalDisplay { enum RefreshMode { FAST_REFRESH, HALF_REFRESH }; }
struct HostText {
  mutable std::string drawn;
  int getUntranslatedWidth(int, const char* t, EpdFontFamily::Style = EpdFontFamily::REGULAR) const { int n = 0; for (const char* p = t; *p; ++p) if ((*p & 0xC0) != 0x80) ++n; return n * 10; }
  int getLineHeight(int f) const { return f + 10; }
  std::string truncate(int, const char* t, int, EpdFontFamily::Style = EpdFontFamily::REGULAR) const { return t; }
  void renderUntranslated(int, int, int, const char* t, bool = true, EpdFontFamily::Style = EpdFontFamily::REGULAR) const { drawn += t; drawn += "\n"; }
};
class GfxRenderer { public: HostText text; int getScreenWidth() const { return 480; } int getScreenHeight() const { return 800; } void clearScreen() const {} void displayBuffer(HalDisplay::RefreshMode = HalDisplay::FAST_REFRESH) const {} };
