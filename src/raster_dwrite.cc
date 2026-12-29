// DirectWrite glyph rasteriser.
//
// Metrics come from the font face design metrics scaled to the requested cell
// (a deterministic, hinting-free advance - the wrapping code only needs the
// advance to agree with how the glyph is laid out, not to match GDI
// bit-for-bit; see AGENTS.md "line breaking lives in one place"). Pixels come
// from a DirectWrite bitmap render target pinned to GRAYSCALE antialiasing:
// unlike ClearType it computes one coverage value per pixel and writes
// premultiplied alpha onto a transparent DIB, so the alpha channel *is* the
// 0..255 coverage the shared FontContext pass expects. ClearType is unusable
// here precisely because it has no single per-pixel alpha (dwrite_1.h documents
// this).
//
// Requires the Windows 7 SP1 DWrite revision (IDWriteBitmapRenderTarget1 lives
// in dwrite_1.h); on anything older the rasteriser reports ok() == false and
// the player selects backend = "gdi".
#include <Windows.h>

#include <dwrite.h>
#include <dwrite_1.h>

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "diagnostics.h"
#include "raster_util.h"
#include "render_backend.h"

using Microsoft::WRL::ComPtr;

namespace h4cn {
namespace {

// Ceiling for the supersample factor; must match raster_gdi.cc and the config
// window (1..4). The render target multiplies the cell by it.
constexpr int kSupersampleCeil = 4;

// 96 DPI: an IDWriteGdiInterop bitmap render target created from a NULL HDC
// uses pixelsPerDip == 1, so a DirectWrite DIP equals a physical pixel and the
// em size we hand the font face is already in device pixels.
constexpr float kPixelsPerDip = 1.0f;

// The system UI localises family names (LiSu <-> 隶书, ...); DWrite
// FindFamilyName matches the name for the current UI culture, so a configured
// ASCII name may miss on a zh-CN machine and vice versa. Try both spellings
// before giving up, sharing the alias pairs the GDI path uses.
struct FamilyAlias {
  const wchar_t* ascii;
  const wchar_t* localized;
};
constexpr FamilyAlias kFamilyAliases[] = {
    {L"LiSu", L"\u96B6\u4E66"},                         // 隶书
    {L"SimSun", L"\u5B8B\u4F53"},                       // 宋体
    {L"NSimSun", L"\u65B0\u5B8B\u4F53"},                // 新宋体
    {L"SimHei", L"\u9ED1\u4F53"},                       // 黑体
    {L"Microsoft YaHei", L"\u5FAE\u8F6F\u96C5\u9ED1"},  // 微软雅黑
    {L"KaiTi", L"\u6977\u4F53"},                        // 楷体
    {L"FangSong", L"\u4EFF\u5B8B"},                     // 仿宋
};

// Resolves a family to the primary (regular) font face, trying the configured
// name and its localised alias. Returns S_OK and writes the outputs when a face
// is found.
HRESULT FindFontFace(IDWriteFactory* factory, const std::wstring& family,
                     ComPtr<IDWriteFontFace>* face_out,
                     DWRITE_FONT_METRICS* metrics_out) {
  ComPtr<IDWriteFontCollection> fonts;
  HRESULT hr = factory->GetSystemFontCollection(&fonts, FALSE);
  if (FAILED(hr)) return hr;

  UINT32 index = 0;
  BOOL exists = FALSE;
  bool found = false;
  if (SUCCEEDED(fonts->FindFamilyName(family.c_str(), &index, &exists)) &&
      exists) {
    found = true;
  } else {
    for (const FamilyAlias& alias : kFamilyAliases) {
      const wchar_t* other = nullptr;
      if (lstrcmpiW(family.c_str(), alias.ascii) == 0) {
        other = alias.localized;
      } else if (lstrcmpW(family.c_str(), alias.localized) == 0) {
        other = alias.ascii;
      }
      if (other != nullptr &&
          SUCCEEDED(fonts->FindFamilyName(other, &index, &exists)) && exists) {
        found = true;
        break;
      }
    }
  }
  if (!found) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

  ComPtr<IDWriteFontFamily> fam;
  hr = fonts->GetFontFamily(index, &fam);
  if (FAILED(hr)) return hr;

  ComPtr<IDWriteFont> font;
  if (FAILED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL,
                                       DWRITE_FONT_STRETCH_NORMAL,
                                       DWRITE_FONT_STYLE_NORMAL, &font))) {
    if (FAILED(fam->GetFont(0, &font))) return E_FAIL;
  }

  hr = font->CreateFontFace(&*face_out);
  if (FAILED(hr)) return hr;
  font->GetMetrics(metrics_out);
  return S_OK;
}

class DWriteRasterizer : public Rasterizer {
 public:
  DWriteRasterizer(const std::wstring& family, int render_size,
                   int supersample);

  bool ok() const override { return valid_; }
  int line_height() const override { return line_height_; }
  int Measure(uint32_t code) override;
  bool RenderCoverage(uint32_t code, CoverageResult* out) override;

 private:
  // Advance of the code in pixels at the given em size, from design metrics.
  int AdvancePx(uint32_t code, float em_size, bool* found) const;

  bool valid_ = false;

  int render_size_ = 0;
  int supersample_ = 1;
  int line_height_ = 0;

  ComPtr<IDWriteFactory> factory_;
  ComPtr<IDWriteFontFace> face_;
  DWRITE_FONT_METRICS metrics_ = {};

  ComPtr<IDWriteBitmapRenderTarget> target_;
  ComPtr<IDWriteBitmapRenderTarget1> target1_;  // grayscale AA control
  ComPtr<IDWriteRenderingParams> params_;       // DrawGlyphRun rendering knobs
  uint8_t* bits_ = nullptr;  // target_ pixels, BGRA (top-down)
  int rt_w_ = 0;
  int rt_h_ = 0;
  int rt_pitch_ = 0;  // bytes per row
};

DWriteRasterizer::DWriteRasterizer(const std::wstring& family, int render_size,
                                   int supersample)
    : render_size_(render_size) {
  if (render_size <= 0) return;

  int ss = supersample;
  if (ss < 1) ss = 1;
  if (ss > kSupersampleCeil) ss = kSupersampleCeil;
  supersample_ = ss;

  IDWriteFactory* raw_factory = nullptr;
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                 __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(&raw_factory)))) {
    return;
  }
  factory_.Attach(raw_factory);

  if (FAILED(FindFontFace(factory_.Get(), family, &face_, &metrics_)) ||
      metrics_.designUnitsPerEm == 0) {
    return;
  }

  // Line height matches the GDI tmHeight convention: the recommended baseline
  // to baseline distance, rounded. PatchFontMetrics writes this back to the
  // game font so layout agrees with what we draw.
  const float em = static_cast<float>(render_size);
  const float scale = em / static_cast<float>(metrics_.designUnitsPerEm);
  const int full = static_cast<int>(metrics_.ascent) +
                   static_cast<int>(metrics_.descent) +
                   static_cast<int>(metrics_.lineGap);
  line_height_ = std::max(1, static_cast<int>(std::lround(full * scale)));

  // The render target holds the supersampled cell; size it like the GDI DIB
  // (3x the cell in each axis leaves room for overhang).
  rt_w_ = render_size * 3 * ss;
  rt_h_ = render_size * 3 * ss;

  ComPtr<IDWriteGdiInterop> interop;
  if (FAILED(factory_->GetGdiInterop(&interop))) return;
  if (FAILED(interop->CreateBitmapRenderTarget(
          nullptr, static_cast<UINT32>(rt_w_), static_cast<UINT32>(rt_h_),
          &target_))) {
    return;
  }

  // Pin grayscale so no ClearType sub-pixel can leak colour into the single
  // coverage channel. Older DWrite lacks the interface -> refuse (ok() false).
  if (FAILED(target_.As(&target1_))) return;
  if (FAILED(target1_->SetTextAntialiasMode(
          DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE))) {
    return;
  }
  target_->SetPixelsPerDip(kPixelsPerDip);

  // Grab the pixel pointer once: the DIB is top-down 32bpp and we never resize,
  // so it stays valid for the target's life.
  HDC dc = target_->GetMemoryDC();
  HBITMAP bmp = static_cast<HBITMAP>(GetCurrentObject(dc, OBJ_BITMAP));
  DIBSECTION section = {};
  if (bmp == nullptr ||
      GetObject(bmp, sizeof(DIBSECTION), &section) != sizeof(DIBSECTION) ||
      section.dsBm.bmBits == nullptr) {
    return;
  }
  bits_ = static_cast<uint8_t*>(section.dsBm.bmBits);
  rt_pitch_ = section.dsBm.bmWidthBytes;

  if (FAILED(factory_->CreateRenderingParams(&params_))) return;

  valid_ = true;
}

int DWriteRasterizer::AdvancePx(uint32_t code, float em_size,
                                bool* found) const {
  wchar_t wide[4] = {};
  const int wide_len = CodeToWide(code, wide, 4);
  *found = false;
  if (wide_len <= 0) return 0;

  const UINT32 codepoint = static_cast<UINT32>(wide[0]);
  UINT16 glyph_index = 0;
  if (FAILED(face_->GetGlyphIndices(&codepoint, 1, &glyph_index)) ||
      glyph_index == 0) {
    return 0;
  }
  DWRITE_GLYPH_METRICS gm = {};
  if (FAILED(face_->GetDesignGlyphMetrics(&glyph_index, 1, &gm))) return 0;

  const float scale = em_size / static_cast<float>(metrics_.designUnitsPerEm);
  *found = true;
  return std::max(0, static_cast<int>(std::lround(
                         static_cast<float>(gm.advanceWidth) * scale)));
}

int DWriteRasterizer::Measure(uint32_t code) {
  if (!valid_) return 0;
  bool found = false;
  const int advance = AdvancePx(code, static_cast<float>(render_size_), &found);
  if (found) return advance;
  // Unmappable / metricless: keep the pen moving so wrapping always progresses.
  return (code > 0xFF) ? render_size_ : std::max(render_size_ / 2, 1);
}

bool DWriteRasterizer::RenderCoverage(uint32_t code, CoverageResult* out) {
  if (!valid_) return false;

  wchar_t wide[4] = {};
  const int wide_len = CodeToWide(code, wide, 4);
  if (wide_len <= 0) return false;
  const UINT32 codepoint = static_cast<UINT32>(wide[0]);
  UINT16 glyph_index = 0;
  if (FAILED(face_->GetGlyphIndices(&codepoint, 1, &glyph_index)) ||
      glyph_index == 0) {
    return false;
  }

  const int ss = supersample_;
  const float em_size = static_cast<float>(render_size_ * ss);

  bool found = false;
  const int advance_ss = AdvancePx(code, em_size, &found);
  const float scale = em_size / static_cast<float>(metrics_.designUnitsPerEm);
  const int ascent =
      std::max(1, static_cast<int>(std::lround(metrics_.ascent * scale)));
  const int cell_h = std::max(
      1, static_cast<int>(std::lround((static_cast<int>(metrics_.ascent) +
                                       metrics_.descent + metrics_.lineGap) *
                                      scale)));

  const int w2 = std::clamp(std::max(advance_ss, 1), 1, rt_w_);
  const int h2 = std::clamp(cell_h, 1, rt_h_);

  // Clear the cell we will read back to transparent black, then render.
  // Grayscale premultiplied output leaves RGB = ink * coverage and A =
  // coverage; we consume only the alpha channel.
  for (int row = 0; row < h2; ++row) {
    std::memset(bits_ + static_cast<size_t>(row) * rt_pitch_, 0,
                static_cast<size_t>(w2) * 4);
  }

  DWRITE_GLYPH_RUN run = {};
  run.fontFace = face_.Get();
  run.fontEmSize = em_size;
  run.glyphCount = 1;
  run.glyphIndices = &glyph_index;
  run.glyphAdvances = nullptr;  // let DWrite use the design advance
  run.isSideways = FALSE;
  run.bidiLevel = 0;

  RECT black_box = {};
  // baselineOriginX = 0 puts the glyph origin at the cell's left edge; the
  // black box may start at a negative left side bearing, so nudge right by it
  // to keep the ink inside the box we read (mirrors the GDI DIB top-left
  // alignment).
  DWRITE_GLYPH_METRICS gm = {};
  float origin_x = 0.0f;
  if (SUCCEEDED(face_->GetDesignGlyphMetrics(&glyph_index, 1, &gm))) {
    origin_x = std::max(0.0f, -static_cast<float>(gm.leftSideBearing) * scale);
  }
  HRESULT hr = target_->DrawGlyphRun(
      origin_x, static_cast<FLOAT>(ascent), DWRITE_MEASURING_MODE_NATURAL, &run,
      params_.Get(), RGB(255, 255, 255), &black_box);
  if (FAILED(hr)) return false;

  out->cov.assign(static_cast<size_t>(w2) * h2, 0);
  for (int row = 0; row < h2; ++row) {
    const uint8_t* src = bits_ + static_cast<size_t>(row) * rt_pitch_;
    uint8_t* dst = &out->cov[static_cast<size_t>(row) * w2];
    for (int col = 0; col < w2; ++col) {
      dst[col] = src[static_cast<size_t>(col) * 4 + 3];  // alpha = coverage
    }
  }

  out->w = w2;
  out->h = h2;
  return true;
}

}  // namespace

std::unique_ptr<Rasterizer> CreateDWriteRasterizer(const std::wstring& family,
                                                   int render_size,
                                                   int supersample) {
  return std::make_unique<DWriteRasterizer>(family, render_size, supersample);
}

std::unique_ptr<Rasterizer> CreateRasterizer(RasterBackend backend,
                                             const std::wstring& family,
                                             int render_size, int supersample) {
  if (backend == RasterBackend::kDirectWrite) {
    std::unique_ptr<Rasterizer> dwrite =
        CreateDWriteRasterizer(family, render_size, supersample);
    if (dwrite != nullptr && dwrite->ok()) return dwrite;

    // A missing factory revision or an unavailable face must not leave the
    // font undrawn. The GDI path is the v3.1.0 rasteriser and reports its own
    // silent face substitution.
    std::unique_ptr<Rasterizer> gdi =
        CreateGdiRasterizer(family, render_size, supersample);
    if (gdi != nullptr && gdi->ok()) {
      const std::string family_utf8 = WideToUtf8(family.c_str());
      char message[320];
      sprintf_s(message,
                "rasteriser directwrite unavailable for '%s'; falling back to "
                "gdi",
                family_utf8.c_str());
      DiagLog(message);
      return gdi;
    }
    if (dwrite != nullptr) return dwrite;
    return gdi;
  }
  return CreateGdiRasterizer(family, render_size, supersample);
}

}  // namespace h4cn
