// GDI glyph rasteriser: the v3.1.0 path (TextOut into a 32bpp DIB section, read
// back as per-sub-pixel coverage), kept bit-for-bit. It is also the fallback the
// DirectWrite backend's failures degrade to, so it must stay self-contained.
#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "diagnostics.h"
#include "raster_util.h"
#include "render_backend.h"

namespace h4cn {
namespace {

// Ceiling for the supersample factor; the config layer already restricts it to
// 1..4, but the DIB size below multiplies by it.
constexpr int kSupersampleCeil = 4;

// Windows silently replaces a missing face with a fallback; the metrics and the
// look then depend on whatever got substituted. GDI reports the *installed*
// face's name, and Windows localises it: on a zh-CN system LiSu comes back as
// 隶书, SimSun as 宋体 - the same face, no substitution at all. Without these
// aliases H4CN.toml faces whose ASCII name differs from the registered localised
// name would log a spurious warning.
bool IsSameFace(const wchar_t* actual, const wchar_t* requested) {
  if (lstrcmpiW(actual, requested) == 0) return true;
  struct FaceAlias {
    const wchar_t* ascii;
    const wchar_t* localized;
  };
  static constexpr FaceAlias kAliases[] = {
      {L"LiSu", L"\u96B6\u4E66"},                         // 隶书
      {L"SimSun", L"\u5B8B\u4F53"},                       // 宋体
      {L"NSimSun", L"\u65B0\u5B8B\u4F53"},                // 新宋体
      {L"SimHei", L"\u9ED1\u4F53"},                       // 黑体
      {L"Microsoft YaHei", L"\u5FAE\u8F6F\u96C5\u9ED1"},  // 微软雅黑
      {L"KaiTi", L"\u6977\u4F53"},                        // 楷体
      {L"FangSong", L"\u4EFF\u5B8B"},                     // 仿宋
  };
  for (const FaceAlias& alias : kAliases) {
    if (lstrcmpiW(requested, alias.ascii) == 0 &&
        lstrcmpW(actual, alias.localized) == 0) {
      return true;
    }
  }
  return false;
}

// Report a silent substitution once per process: every context shares the same
// installed-fonts list, so more lines add nothing.
void ReportFaceSubstitution(HDC dc, const wchar_t* requested) {
  static bool reported = false;
  if (reported) return;
  wchar_t actual[64] = {};
  if (GetTextFaceW(dc, 64, actual) == 0) return;
  if (IsSameFace(actual, requested)) return;
  reported = true;
  const std::string requested_utf8 = WideToUtf8(requested);
  const std::string actual_utf8 = WideToUtf8(actual);
  char message[320];  // 64 wchars per name can occupy 3x the bytes in UTF-8
  sprintf_s(message, "font '%s' unavailable, substituted by '%s'",
            requested_utf8.c_str(), actual_utf8.c_str());
  DiagLog(message);
}

class GdiRasterizer : public Rasterizer {
 public:
  GdiRasterizer(const std::wstring& family, int render_size, int supersample);
  ~GdiRasterizer() override;

  GdiRasterizer(const GdiRasterizer&) = delete;
  GdiRasterizer& operator=(const GdiRasterizer&) = delete;

  bool ok() const override { return valid_; }
  int line_height() const override { return line_height_; }
  int Measure(uint32_t code) override;
  bool RenderCoverage(uint32_t code, CoverageResult* out) override;

 private:
  bool valid_ = false;

  std::wstring family_;
  int render_size_ = 0;
  int line_height_ = 0;
  int supersample_ = 1;

  // GDI handles.
  HFONT font_ = nullptr;  // 1x font, stays selected for Measure()
  HDC dc_ = nullptr;      // font_ and dib_ selected into it
  HBITMAP dib_ = nullptr;  // 32bpp top-down DIB section
  HFONT font_ss_ = nullptr;  // 1x font at supersample_ x, null when ss == 1
  uint8_t* bits_ = nullptr;  // dib_ pixels, BGRA, dib_stride_ bytes per row
  int dib_w_ = 0;
  int dib_h_ = 0;
  int dib_stride_ = 0;
};

GdiRasterizer::GdiRasterizer(const std::wstring& family, int render_size,
                             int supersample)
    : family_(family), render_size_(render_size) {
  if (render_size <= 0) return;

  // Defensive clamp; FontContext already resolved the per-size factor. 1 keeps
  // the exact v3.1.0 rasterisation; N > 1 draws the glyph at N x and the shared
  // FontContext pass box-filters it back.
  int ss = supersample;
  if (ss < 1) ss = 1;
  if (ss > kSupersampleCeil) ss = kSupersampleCeil;
  supersample_ = ss;

  // The DIB holds the N x render, so it grows with the factor. The extra
  // (3 * ss rather than 3 * ss + margin) is left over from the 1 x sizing where
  // a full-width CJK cell is ~ render_size and one row of descent.
  dib_w_ = render_size * 3 * ss;
  dib_h_ = render_size * 3 * ss;
  dib_stride_ = dib_w_ * 4;

  HDC screen = GetDC(nullptr);
  if (screen == nullptr) return;
  dc_ = CreateCompatibleDC(screen);

  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = dib_w_;
  info.bmiHeader.biHeight = -dib_h_;  // top-down: row 0 is the cell's top row
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  dib_ = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (dc_ == nullptr || dib_ == nullptr || bits == nullptr) return;
  bits_ = static_cast<uint8_t*>(bits);

  SelectObject(dc_, dib_);
  // GB2312_CHARSET is proven for the shipped default and also steers the
  // matcher towards the Chinese face; an arbitrary configured face is better
  // off with the system default.
  const BYTE charset = lstrcmpiW(family_.c_str(), L"LiSu") == 0
                           ? static_cast<BYTE>(GB2312_CHARSET)
                           : static_cast<BYTE>(DEFAULT_CHARSET);
  font_ =
      CreateFontW(render_size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, charset,
                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                  DEFAULT_PITCH | FF_DONTCARE, family_.c_str());
  if (font_ == nullptr) return;
  SelectObject(dc_, font_);

  TEXTMETRICW metrics = {};
  if (GetTextMetricsW(dc_, &metrics) == 0) return;
  line_height_ = metrics.tmHeight;
  ReportFaceSubstitution(dc_, family_.c_str());
  SetBkMode(dc_, TRANSPARENT);
  SetTextColor(dc_, RGB(0, 0, 0));
  valid_ = true;

  // The supersample font is selected only inside RenderCoverage(); if it fails
  // we simply fall back to the 1x path (font_ss_ stays null, it checks).
  if (supersample_ > 1) {
    font_ss_ =
        CreateFontW(render_size * supersample_, 0, 0, 0, FW_NORMAL, FALSE,
                    FALSE, FALSE, charset, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                    DEFAULT_PITCH | FF_DONTCARE, family_.c_str());
    if (font_ss_ == nullptr) supersample_ = 1;
  }
}

GdiRasterizer::~GdiRasterizer() {
  // DeleteDC first: it deselects the font and the bitmap, so both can then be
  // deleted without still being selected into a DC.
  if (dc_ != nullptr) DeleteDC(dc_);
  if (font_ != nullptr) DeleteObject(font_);
  if (font_ss_ != nullptr) DeleteObject(font_ss_);
  if (dib_ != nullptr) DeleteObject(dib_);
}

int GdiRasterizer::Measure(uint32_t code) {
  if (!valid_) return 0;

  wchar_t wide[4] = {};
  const int wide_len = CodeToWide(code, wide, 4);
  SIZE extent = {};
  if (wide_len > 0 &&
      GetTextExtentPoint32W(dc_, wide, wide_len, &extent) != 0 &&
      extent.cx > 0) {
    return extent.cx;
  }

  // Unmappable or unmeasurable. Keep the pen moving so that wrapping always
  // makes progress and no layout divides by a zero-width string.
  return (code > 0xFF) ? render_size_ : std::max(render_size_ / 2, 1);
}

bool GdiRasterizer::RenderCoverage(uint32_t code, CoverageResult* out) {
  if (!valid_) return false;

  wchar_t wide[4] = {};
  const int wide_len = CodeToWide(code, wide, 4);
  if (wide_len <= 0) return false;

  // Draw at supersample_ x. The N x font is selected only for this call and
  // font_ is restored before returning, because Measure() and the ASCII priming
  // rely on the 1 x font staying selected on this shared DC.
  const int ss = supersample_;
  HFONT render_font =
      (ss > 1 && font_ss_ != nullptr) ? font_ss_ : static_cast<HFONT>(font_);
  SelectObject(dc_, render_font);

  SIZE extent = {};
  if (GetTextExtentPoint32W(dc_, wide, wide_len, &extent) == 0) {
    SelectObject(dc_, font_);
    return false;
  }
  const int extent_w =
      extent.cx > 0 ? static_cast<int>(extent.cx) : Measure(code) * ss;
  const int extent_h = extent.cy > 0 ? static_cast<int>(extent.cy)
                                     : line_height_ * ss;
  const int w2 = std::clamp(extent_w, 1, dib_w_);
  const int h2 = std::clamp(extent_h, 1, dib_h_);

  // The DIB is shared by every glyph of this size: clear the supersampled cell
  // we read back, then rasterise the glyph into it.
  for (int row = 0; row < h2; ++row) {
    std::memset(bits_ + static_cast<size_t>(row) * dib_stride_, 0xFF,
                static_cast<size_t>(w2) * 4);
  }
  if (TextOutW(dc_, 0, 0, wide, wide_len) == 0) {
    SelectObject(dc_, font_);
    return false;
  }
  GdiFlush();

  // Per-sub-pixel linear coverage (0 = background, 255 = solid ink), read
  // straight off the DIB section's bits.
  out->cov.assign(static_cast<size_t>(w2) * h2, 0);
  for (int row = 0; row < h2; ++row) {
    const uint8_t* src = bits_ + static_cast<size_t>(row) * dib_stride_;
    uint8_t* dst = &out->cov[static_cast<size_t>(row) * w2];
    for (int col = 0; col < w2; ++col) {
      const uint8_t* px = src + static_cast<size_t>(col) * 4;  // BGRA
      const int gray = (px[0] * 77 + px[1] * 150 + px[2] * 29) >> 8;
      dst[col] = static_cast<uint8_t>(255 - gray);
    }
  }
  SelectObject(dc_, font_);  // restore the 1 x grid for future Measure()

  out->w = w2;
  out->h = h2;
  return true;
}

}  // namespace

std::unique_ptr<Rasterizer> CreateGdiRasterizer(const std::wstring& family,
                                                int render_size,
                                                int supersample) {
  return std::make_unique<GdiRasterizer>(family, render_size, supersample);
}

std::unique_ptr<Rasterizer> CreateRasterizer(RasterBackend backend,
                                             const std::wstring& family,
                                             int render_size, int supersample) {
  // The DirectWrite backend lands in a later commit; until then every selection
  // resolves to GDI so the split is behaviour-neutral.
  (void)backend;
  return CreateGdiRasterizer(family, render_size, supersample);
}

}  // namespace h4cn
