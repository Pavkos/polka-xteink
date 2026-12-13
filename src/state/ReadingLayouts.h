#pragma once
#include "state/ReaderPreset.h"
#include "system/LanguageManager.h"

// Virtual menu entries never change the indexes in the user's preset file.
namespace layouts {
inline int count() { return READER_PRESETS.count() + 3; }
inline std::string nameOf(int i) {
  const int quick = i - READER_PRESETS.count();
  if (quick < 0) return READER_PRESETS.nameOf(i);
  if (quick >= 3) return "";
  const char* ru[] = {"Плотно","Обычно","Крупно"};
  const char* en[] = {"Compact","Regular","Large"};
  return LanguageManager::isRussian() ? ru[quick] : en[quick];
}
inline void apply(int i, BookSettings& settings) {
  const int quick = i - READER_PRESETS.count();
  if (quick < 0) { READER_PRESETS.applyToBook(i,settings); return; }
  if (quick >= 3) return;
  constexpr uint8_t points[] = {12,14,18}, spacing[] = {110,120,145}, margin[] = {6,12,20};
  settings.fontSize = FontManager::isOutlineFontFamilySlot(settings.fontFamily)
      ? points[quick] : FontManager::legacyReaderSizeForPointSize(points[quick]);
  settings.lineHeight = spacing[quick];
  settings.marginTop = settings.marginBottom = settings.marginLeft = settings.marginRight = margin[quick];
  settings.markCustomSettings();
}
}
