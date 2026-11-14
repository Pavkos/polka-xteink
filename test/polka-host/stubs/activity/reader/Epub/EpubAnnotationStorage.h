#pragma once
#include <cstdint>
#include <string>
#include <vector>
struct EpubAnnotationRecord { uint32_t timestamp = 0; std::string text; uint16_t pageWordLo = 0xFFFF; std::string note; };
namespace EpubAnnotationStorage { bool load(const std::string& cachePath, int spine, int page, std::vector<EpubAnnotationRecord>& records); }
