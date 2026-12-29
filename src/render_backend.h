// The rasterisation seam behind FontContext.
//
// FontContext owns the glyph cache, the per-context lock and the rasteriser-
// independent post-processing (box downsample -> boldness -> 4-bit quantise ->
// baked shadow -> ink box). A Rasterizer is the one place that turns a
// character code into metrics and a supersampled coverage grid; which engine
// does it (GDI, DirectWrite) is chosen per game font size from H4CN.toml and is
// invisible to the blitter, the wrapping code and the hooks.
//
// The split is deliberate: measurement must never rasterise
// (FontContext::Advance only calls Measure, which touches no pixels), and the
// coverage -> nibble layout must stay identical for every backend so a line can
// never break differently from how it is drawn (the divide-by-zero rule,
// AGENTS.md).
#ifndef H4CN_RENDER_BACKEND_H_
#define H4CN_RENDER_BACKEND_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace h4cn {

// Which engine produces glyph coverage and metrics. Resolved per game size
// through Config::Backend and folded into the FontContext cache key, so two
// sizes that share a (face, cell, supersample, boldness) but pick different
// engines never collide onto one context.
enum class RasterBackend { kGdi, kDirectWrite };

// One glyph rasterised at the context's supersample factor: a w x h grid of
// 0..255 coverage (0 = background, 255 = solid ink), row-major. Every backend
// hands back exactly this, so FontContext's downsample/boldness/quantise pass
// is shared and a backend never sees the nibble or shadow layout.
struct CoverageResult {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> cov;
};

// Per (face, rendered size, supersample) source of advances, line height and
// glyph coverage. NOT thread-safe: FontContext serialises it under its own
// recursive lock (one context per size, so the dozens of live sizes never
// contend). The lowercase std-Mutex naming used elsewhere does not apply here.
class Rasterizer {
 public:
  virtual ~Rasterizer() = default;

  // Whether the engine finished initialising. A rasteriser that fails to create
  // returns a non-null object with ok() == false rather than throwing; the
  // caller treats it like the old "GDI context failed to create" path.
  virtual bool ok() const = 0;

  // The rasteriser's intrinsic line height at 1x, including any extra leading.
  // This is diagnostic only: FontContext uses the configured render height as
  // the game's layout line advance (see FontContext::line_height()).
  virtual int line_height() const = 0;

  // Pen advance of `code` in pixels on the 1x grid, rasterising nothing.
  virtual int Measure(uint32_t code) = 0;

  // Coverage grid of `code` at the context's supersample factor. Returns false
  // when the code is unrenderable (out leaves untouched); the glyph stays blank
  // but the advance already measured still moves the pen.
  virtual bool RenderCoverage(uint32_t code, CoverageResult* out) = 0;
};

// Builds the GDI rasteriser: the v3.1.0 TextOut-into-a-DIB path, bit-for-bit.
// Defined in raster_gdi.cc.
std::unique_ptr<Rasterizer> CreateGdiRasterizer(const std::wstring& family,
                                                int render_size,
                                                int supersample);

// Builds the DirectWrite rasteriser: grayscale glyph-run coverage. Defined in
// raster_dwrite.cc. Returns a rasteriser with ok() == false when the DWrite
// factory (v2) is unavailable, so the caller can fall back or report.
std::unique_ptr<Rasterizer> CreateDWriteRasterizer(const std::wstring& family,
                                                   int render_size,
                                                   int supersample);

// Dispatches on `backend`. The one entry FontContext uses.
std::unique_ptr<Rasterizer> CreateRasterizer(RasterBackend backend,
                                             const std::wstring& family,
                                             int render_size, int supersample);

}  // namespace h4cn

#endif  // H4CN_RENDER_BACKEND_H_
