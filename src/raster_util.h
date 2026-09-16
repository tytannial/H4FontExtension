// Small helpers shared by the rasteriser backends (raster_gdi.cc,
// raster_dwrite.cc). Header-only so only those two translation units pull in
// <Windows.h> for them; the rest of the module keeps its existing includes.
#ifndef H4CN_RASTER_UTIL_H_
#define H4CN_RASTER_UTIL_H_

#include <Windows.h>

#include <cstdint>

namespace h4cn {

// GBK, decoded explicitly so rendering does not depend on the process ANSI code
// page being 936 (many players run the game under another locale).
constexpr int kGbkCodePage = 936;

// Converts one decoded character (a byte, or a GBK lead<<8|trail, i.e. the code
// FontContext caches on) back to UTF-16. Returns 0 when the sequence is not
// valid GBK, which leaves the glyph blank rather than drawing a best-fit
// replacement.
inline int CodeToWide(uint32_t code, wchar_t* out, int out_len) {
  char narrow[2];
  int narrow_len = 0;
  if (code > 0xFF) {
    narrow[0] = static_cast<char>((code >> 8) & 0xFF);
    narrow[1] = static_cast<char>(code & 0xFF);
    narrow_len = 2;
  } else {
    narrow[0] = static_cast<char>(code & 0xFF);
    narrow_len = 1;
  }
  return MultiByteToWideChar(kGbkCodePage, 0, narrow, narrow_len, out, out_len);
}

// The inverse of the UTF-8 -> UTF-16 the config already carries. printf's %S
// must NOT be used for wide names in these messages: under the default "C"
// locale it converts nothing and sprintf_s leaves the buffer empty.
inline std::string WideToUtf8(const wchar_t* wide) {
  std::string out;
  const int len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr,
                                      nullptr);
  if (len > 1) {
    out.resize(static_cast<size_t>(len) - 1);
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), len, nullptr, nullptr);
  }
  return out;
}

}  // namespace h4cn

#endif  // H4CN_RASTER_UTIL_H_
