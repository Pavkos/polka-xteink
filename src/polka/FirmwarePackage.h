#pragma once
#include <cstdint>
#include <cstring>

// Binary envelope: magic[8], canonical semver[16], little-endian size[4], SHA256[32],
// DER signature length[1], padded ECDSA signature[72], ESP application image.
namespace polka::firmware {
constexpr size_t signedBytes = 60, headerBytes = 133;
constexpr char magic[] = "POLKAX4P";
inline bool parseVersion(const char* s, unsigned (&v)[3]) {
  if (!s) return false;
  for (int i=0; i<3; ++i) {
    if (*s<'0' || *s>'9' || (*s=='0' && s[1]>='0' && s[1]<='9')) return false;
    v[i]=0;
    while (*s>='0' && *s<='9') { v[i]=v[i]*10+unsigned(*s++-'0'); if (v[i]>999) return false; }
    if (i!=2 && *s++!='.') return false;
  }
  return !*s;
}
inline bool newer(const char* found, const char* running) {
  unsigned a[3],b[3];
  if (!parseVersion(found,a) || !parseVersion(running,b)) return false;
  for (int i=0;i<3;i++) if (a[i]!=b[i]) return a[i]>b[i];
  return false;
}
inline bool decode(const uint8_t* h, size_t size, size_t limit, uint32_t& imageSize) {
  if (std::memcmp(h,magic,8) || !std::memchr(h+8,0,16) || h[60]<8 || h[60]>72) return false;
  unsigned version[3];
  if (!parseVersion(reinterpret_cast<const char*>(h+8),version)) return false;
  imageSize=uint32_t(h[24]) | (uint32_t(h[25])<<8) | (uint32_t(h[26])<<16) | (uint32_t(h[27])<<24);
  return imageSize>=256 && imageSize<=limit && size==headerBytes+imageSize;
}
}
