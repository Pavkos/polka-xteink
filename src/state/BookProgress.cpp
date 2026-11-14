/**
 * @file BookProgress.cpp
 * @brief Definitions for BookProgress.
 */

#include "BookProgress.h"

#include <SDCardManager.h>

#include <cstring>
#include <cstddef>

BookProgress::BookProgress(const std::string& cachePath) : filePath(cachePath + "/progress.bin") {}

bool BookProgress::load(Data& data) const {
  const auto read = [&](const std::string& name) {
    FsFile file;
    if (!SdMan.openFileForRead("BPR", name.c_str(), file)) return false;
    const size_t size = file.fileSize();
    data = {};
    const bool ok = (size == sizeof(Data) || size == offsetof(Data, textAnchor)) &&
                    file.read(&data, size) == static_cast<int>(size);
    file.close();
    return ok;
  };
  return read(filePath) || read(filePath + ".prev");
}

bool BookProgress::save(const Data& data) const {
  SdMan.mkdir(filePath.substr(0, filePath.find_last_of('/')).c_str());
  const auto next = filePath + ".new", prev = filePath + ".prev";
  FsFile f;
  if (!SdMan.openFileForWrite("BPR", next.c_str(), f)) return false;
  const bool ok = f.write(&data, sizeof(data)) == sizeof(data) && f.sync();
  f.close();
  if (!ok) return false;
  if (SdMan.exists(filePath.c_str())) {
    if (SdMan.exists(prev.c_str()) && !SdMan.remove(prev.c_str())) return false;
    if (!SdMan.rename(filePath.c_str(), prev.c_str())) return false;
  }
  // On interruption after the first rename, load() still finds the preceding complete page.
  return SdMan.rename(next.c_str(), filePath.c_str());
}

bool BookProgress::exists() const { return SdMan.exists(filePath.c_str()) || SdMan.exists((filePath + ".prev").c_str()); }

bool BookProgress::remove() {
  bool ok = true;
  for (const auto& p : {filePath, filePath + ".prev", filePath + ".new"})
    if (SdMan.exists(p.c_str())) ok = SdMan.remove(p.c_str()) && ok;
  return ok;
}

bool BookProgress::validate(const Data& data, int totalSpines) const {
  if (totalSpines <= 0) return false;
  return (data.spineIndex < static_cast<unsigned int>(totalSpines));
}

void BookProgress::sanitize(Data& data, int totalSpines) const {
  if (totalSpines > 0) {
    if (data.spineIndex >= totalSpines) {
      data.spineIndex = 0;
      data.pageNumber = 0;
      data.chapterPageCount = 0;
    }
  }
}