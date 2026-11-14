/* Unmodified SIL OFL font files. Installed once, without replacing SD fonts. */
#if defined(ARDUINO_ARCH_ESP32) && FREEINK_DEVICE_X4PRO
.section .rodata.polka_literata,"a"
.balign 4
.global polka_lit_regular, polka_lit_regular_end
polka_lit_regular:
.incbin "sdcard/fonts/Literata/Regular.ttf"
polka_lit_regular_end:
.balign 4
.global polka_lit_bold, polka_lit_bold_end
polka_lit_bold:
.incbin "sdcard/fonts/Literata/Bold.ttf"
polka_lit_bold_end:
.balign 4
.global polka_lit_italic, polka_lit_italic_end
polka_lit_italic:
.incbin "sdcard/fonts/Literata/Italic.ttf"
polka_lit_italic_end:
.balign 4
.global polka_lit_bolditalic, polka_lit_bolditalic_end
polka_lit_bolditalic:
.incbin "sdcard/fonts/Literata/BoldItalic.ttf"
polka_lit_bolditalic_end:
.balign 4
.global polka_lit_license, polka_lit_license_end
polka_lit_license:
.incbin "sdcard/fonts/Literata/OFL.txt"
polka_lit_license_end:
#endif

#if defined(__APPLE__) && defined(SIMULATOR)
.section __TEXT,__const
.global _polka_ru, _polka_ru_end
_polka_ru:
.incbin "sdcard/.system/lang/ru/translate.yml"
_polka_ru_end:
#elif defined(SIMULATOR) || (defined(ARDUINO_ARCH_ESP32) && FREEINK_DEVICE_X4PRO)
.section .rodata.polka_ru,"a"
.global polka_ru, polka_ru_end
polka_ru:
.incbin "sdcard/.system/lang/ru/translate.yml"
polka_ru_end:
#endif
