#pragma once
#include <functional>
#include <string>
class Epub {
  std::string filepath, cachePath, title_, author_;
 public:
  Epub(std::string path, const std::string&) : filepath(std::move(path)) { cachePath = "/.metadata/epub/" + std::to_string(std::hash<std::string>{}(filepath)); }
  Epub(std::string path, std::string t, std::string a) : Epub(std::move(path), "") { title_ = std::move(t); author_ = std::move(a); }
  const std::string& getCachePath() const { return cachePath; }
  const std::string& getPath() const { return filepath; }
  const std::string& getTitle() const { return title_; }
  const std::string& getAuthor() const { return author_; }
  // ten chapters of 1000 bytes each
  int getSpineItemsCount() const { return 10; }
  size_t getBookSize() const { return 10000; }
  size_t getCumulativeSpineItemSize(int i) const { return static_cast<size_t>(i + 1) * 1000; }
};
