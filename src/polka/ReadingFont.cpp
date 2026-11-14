/** @file ReadingFont.cpp @brief Ship the default book typeface with the X4 Pro app image. */
#include <SDCardManager.h>
#include <algorithm>
#include <cstdint>
#include <string>

namespace polka {
extern "C" const uint8_t polka_ru[], polka_ru_end[];
#if defined(ARDUINO_ARCH_ESP32) && FREEINK_DEVICE_X4PRO
extern "C" const uint8_t polka_lit_regular[], polka_lit_regular_end[];
extern "C" const uint8_t polka_lit_bold[], polka_lit_bold_end[];
extern "C" const uint8_t polka_lit_italic[], polka_lit_italic_end[];
extern "C" const uint8_t polka_lit_bolditalic[], polka_lit_bolditalic_end[];
extern "C" const uint8_t polka_lit_license[], polka_lit_license_end[];
#endif
bool installRussianLanguage() {
#if defined(SIMULATOR) || (defined(ARDUINO_ARCH_ESP32) && FREEINK_DEVICE_X4PRO)
  constexpr char dest[] = "/.system/lang/ru/translate.yml", tmp[] = "/.system/lang/ru/translate.new";
  if (SdMan.exists(dest)) return true;  // Keep independently edited dictionaries.
  SdMan.mkdir("/.system"); SdMan.mkdir("/.system/lang"); SdMan.mkdir("/.system/lang/ru");
  if (SdMan.exists(tmp)) SdMan.remove(tmp);
  FsFile f;
  if (!SdMan.openFileForWrite("LANG",tmp,f)) return false;
  size_t size = reinterpret_cast<uintptr_t>(polka_ru_end)-reinterpret_cast<uintptr_t>(polka_ru);
  size_t off = 0;
  while (off < size) {
    const size_t n = std::min<size_t>(4096,size-off);
    if (f.write(polka_ru+off,n) != n) break;
    off += n;
  }
  const bool ok = off == size && f.sync();
  f.close();
  if (ok && SdMan.rename(tmp,dest)) return true;
  SdMan.remove(tmp);
#endif
  return false;
}
void installReadingFont() {
#if defined(ARDUINO_ARCH_ESP32) && FREEINK_DEVICE_X4PRO
  constexpr const char* dir = "/fonts/Literata";
  struct Asset { const char* name; const uint8_t* start; const uint8_t* end; };
  const Asset assets[] = {
    {"Regular.ttf", polka_lit_regular, polka_lit_regular_end},
    {"Bold.ttf", polka_lit_bold, polka_lit_bold_end},
    {"Italic.ttf", polka_lit_italic, polka_lit_italic_end},
    {"BoldItalic.ttf", polka_lit_bolditalic, polka_lit_bolditalic_end},
    {"OFL.txt", polka_lit_license, polka_lit_license_end},
  };
  SdMan.mkdir("/fonts"); SdMan.mkdir(dir);
  for (const auto& asset : assets) {
    const std::string dest = std::string(dir) + "/" + asset.name, tmp = dest + ".new";
    if (SdMan.exists(dest.c_str())) continue;  // independently installed faces belong to the reader
    FsFile file;
    if (!SdMan.openFileForWrite("FONT", tmp.c_str(), file)) return;
    const auto size = static_cast<size_t>(reinterpret_cast<uintptr_t>(asset.end) - reinterpret_cast<uintptr_t>(asset.start));
    size_t offset = 0;
    while (offset < size) {
      const size_t n = std::min<size_t>(8192, size - offset);
      if (file.write(asset.start + offset,n) != n) break;
      offset += n;
    }
    const bool ok = offset == size && file.sync();
    file.close();
    if (!ok || !SdMan.rename(tmp.c_str(), dest.c_str())) { SdMan.remove(tmp.c_str()); return; }
  }
#endif
}
}  // namespace polka
