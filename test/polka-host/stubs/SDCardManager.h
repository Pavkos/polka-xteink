#pragma once
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
// The SD card is a folder on the host (POLKA_SD).
std::string sdRoot();
inline std::string hostPath(const char* p) { return sdRoot() + p; }
class FsFile {
 public:
  FILE* f = nullptr; std::vector<std::string> names; size_t next = 0; std::string name; std::string dirPath;
  explicit operator bool() const { return f != nullptr || !names.empty() || isDir; }
  bool isDir = false;
  uint64_t fileSize() { long cur = ftell(f); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, cur, SEEK_SET); return n; }
  int read(void* b, size_t n) { return (int)fread(b, 1, n, f); }
  size_t write(const uint8_t* b, size_t n) { return fwrite(b, 1, n, f); }
  void close() { if (f) fclose(f); f = nullptr; names.clear(); isDir = false; }
  bool openNext(FsFile* dir, int) {
    if (dir->next >= dir->names.size()) return false;
    name = dir->names[dir->next++];
    struct stat st;
    isDir = stat((dir->dirPath + "/" + name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    return true;
  }
  bool isDirectory() const { return isDir; }
  size_t getName(char* out, size_t len) { snprintf(out, len, "%s", name.c_str()); return name.size(); }
};
class SDCardManager {
 public:
  bool exists(const char* p) { struct stat st; return stat(hostPath(p).c_str(), &st) == 0; }
  bool mkdir(const char* p, bool = true) { std::string full = hostPath(p), cur; for (size_t i = 1; i <= full.size(); ++i) if (i == full.size() || full[i] == '/') { cur = full.substr(0, i); ::mkdir(cur.c_str(), 0755); } return true; }
  bool remove(const char* p) { return ::remove(hostPath(p).c_str()) == 0; }
  bool rename(const char* a, const char* b) { return ::rename(hostPath(a).c_str(), hostPath(b).c_str()) == 0; }
  bool openFileForRead(const char*, const char* p, FsFile& f) { f.f = fopen(hostPath(p).c_str(), "rb"); return f.f != nullptr; }
  bool openFileForWrite(const char*, const char* p, FsFile& f) { f.f = fopen(hostPath(p).c_str(), "wb"); return f.f != nullptr; }
  FsFile open(const char* p, int flags = O_RDONLY) {
    FsFile f; struct stat st; const std::string full = hostPath(p);
    if (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) { f.isDir = true; f.dirPath = full; if (DIR* d = opendir(full.c_str())) { while (dirent* e = readdir(d)) if (e->d_name[0] != '.') f.names.push_back(e->d_name); closedir(d); } return f; }
    f.f = fopen(full.c_str(), (flags & O_APPEND) ? "ab" : (flags & O_WRONLY) ? "wb" : "rb"); return f;
  }
};
extern SDCardManager SdMan;
