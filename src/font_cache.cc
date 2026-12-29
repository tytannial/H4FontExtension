#include "font_cache.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "config.h"
#include "diagnostics.h"

namespace h4cn {
namespace {

// Only used when the game hands us a t_font whose size is 0 or negative; the
// face and cell then come from the configuration as for any other size.
constexpr int kFallbackFontSize = 16;

constexpr int kUtf8CodePage = CP_UTF8;

constexpr int kFirstAscii = 0x20;
constexpr int kLastAscii = 0x7E;
constexpr size_t kGlyphBucketReserve = 4096;

// Guards the context map only (creation/clearing in GetFontContext's cold
// path, Init/Shutdown). Glyph-cache locking is per-context since the memo
// took the map lookup off the hot path.
std::mutex g_mutex;

// Defensive ceiling for the configured supersample factor; the config layer
// already restricts it to 1..4, but it also drives the 1x box downsample here.
constexpr int kSupersampleCeil = 4;

// Defensive ceiling for the configured boldness (config.cc restricts 0..2).
constexpr double kMaxBoldness = 2.0;

// Allocated by InitFontCache() instead of at static-initialisation time: a
// container whose constructor could throw must not run before DllMain, where
// there is nothing to catch it, and this way ShutdownFontCache() can also
// release it deterministically. Keyed by (face, cell height, supersample,
// boldness, backend): H4CN.toml can point two game sizes at the same GDI cell
// (or one size at several faces), and the per-size raster knobs and chosen
// engine differ, so two sizes sharing a (face, cell) but differing on any of
// them must not collide onto one context.
using ContextKey = std::tuple<std::string, int, int, double, RasterBackend>;
std::map<ContextKey, std::unique_ptr<FontContext>>* g_contexts = nullptr;

// game size -> FontContext* memo (the hot path).
//
// Every hooked call resolves its font through GetFontContext, and 9 of the
// get_width call sites sit in per-frame paths. The full resolution builds a
// face string, a (string,int,int) tuple and searches the map under the lock -
// pure overhead once the answer is known. H4CN.toml is immutable after
// EnsureConfigLoaded, so (game size -> context) is fixed for the whole
// process and the size alone is a complete key. Failed lookups are memoised
// too (kMemoFailed), so a dead size cannot re-pay the cold path per call.
//
// Tagged pointer: an aligned FontContext* never equals 0 or 1. The release
// store pairs with the acquire load so a thread that sees the pointer also
// sees the fully-constructed FontContext. ShutdownFontCache resets every
// entry, so no stale pointer survives a re-init.
constexpr int kMemoMaxSize = 256;  // config caps sizes at 256; observed <= 28
constexpr uintptr_t kMemoFailed = 1;
std::atomic<uintptr_t> g_size_memo[kMemoMaxSize + 1];

void MemoPublish(int game_size, FontContext* ctx) {
  if (game_size < 1 || game_size > kMemoMaxSize) return;
  g_size_memo[game_size].store(
      ctx == nullptr ? kMemoFailed : reinterpret_cast<uintptr_t>(ctx),
      std::memory_order_release);
}

void MemoReset() {
  for (std::atomic<uintptr_t>& slot : g_size_memo) {
    slot.store(0, std::memory_order_relaxed);
  }
}

// UTF-8 (what toml++ hands out, what the log shows) to the UTF-16 family name
// the rasteriser is built with.
std::wstring Utf8ToWide(const std::string& utf8) {
  std::wstring wide;
  const int len =
      MultiByteToWideChar(kUtf8CodePage, 0, utf8.c_str(), -1, nullptr, 0);
  if (len > 0) {
    wide.resize(static_cast<size_t>(len) - 1);
    MultiByteToWideChar(kUtf8CodePage, 0, utf8.c_str(), -1, wide.data(), len);
  }
  return wide;
}

// 3x3 max-dilate a coverage grid (edge-clamped). Used by the boldness option:
// spreading the peak coverage one pixel outward thickens a stroke without
// greying the background the way adding a constant would.
void DilateMax3x3(std::vector<uint8_t>& cov, int w, int h) {
  if (w <= 0 || h <= 0) return;
  const std::vector<uint8_t> src = cov;  // read from the pre-pass snapshot
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int best = src[static_cast<size_t>(y) * w + x];
      for (int dy = -1; dy <= 1; ++dy) {
        const int yy = y + dy;
        if (yy < 0 || yy >= h) continue;
        for (int dx = -1; dx <= 1; ++dx) {
          const int xx = x + dx;
          if (xx < 0 || xx >= w) continue;
          const int v = src[static_cast<size_t>(yy) * w + xx];
          if (v > best) best = v;
        }
      }
      cov[static_cast<size_t>(y) * w + x] = static_cast<uint8_t>(best);
    }
  }
}

// Loggable name for the chosen rasteriser, so a player can read the engine each
// size resolved to straight out of H4CN.log.
const char* BackendName(RasterBackend backend) {
  return backend == RasterBackend::kDirectWrite ? "directwrite" : "gdi";
}

}  // namespace

FontContext::FontContext(std::string face_utf8, int render_size,
                         int supersample, double boldness,
                         RasterBackend backend)
    : face_utf8_(std::move(face_utf8)), render_size_(render_size) {
  if (render_size <= 0) return;

  // Supersample factor resolved for this context's game size (per-size override
  // or the [render] default, both range-checked at parse time). Clamped here
  // too because it drives the 1x box downsample below as well as the
  // rasteriser. 1 keeps the exact v3.1.0 rasterisation; N > 1 draws the glyph
  // at N x and box- filters it back, so a thin stroke can sit between device
  // pixels.
  int ss = supersample;
  if (ss < 1) ss = 1;
  if (ss > kSupersampleCeil) ss = kSupersampleCeil;
  supersample_ = ss;

  // Stroke thickening. Defensive clamp; config.cc already restricts 0..2.
  if (boldness < 0.0) boldness = 0.0;
  if (boldness > kMaxBoldness) boldness = kMaxBoldness;
  boldness_ = boldness;

  const std::wstring face_wide = Utf8ToWide(face_utf8_);
  raster_ = CreateRasterizer(backend, face_wide, render_size_, ss);
  if (raster_ == nullptr || !raster_->ok()) {
    raster_.reset();
    return;
  }
  line_height_ = raster_->line_height();
  valid_ = true;

  // Prime ASCII advances so that measuring Latin text never rasterises.
  glyphs_.reserve(kGlyphBucketReserve);
  for (int code = kFirstAscii; code <= kLastAscii; ++code) {
    Glyph& glyph = glyphs_[static_cast<uint32_t>(code)];
    Measure(&glyph, static_cast<uint32_t>(code));
    glyph.measured = true;
  }
}

FontContext::~FontContext() = default;

void FontContext::Measure(Glyph* glyph, uint32_t code) {
  if (!valid_) return;
  glyph->advance = raster_->Measure(code);
}

void FontContext::Rasterize(Glyph* glyph, uint32_t code) {
  if (!valid_) return;

  // The rasteriser hands back the glyph at supersample x as a 0..255 coverage
  // grid; everything from here down is engine-independent and shared by every
  // backend.
  CoverageResult coverage;
  if (!raster_->RenderCoverage(code, &coverage)) return;

  const int ss = supersample_;
  const int w2 = coverage.w;
  const int h2 = coverage.h;
  const std::vector<uint8_t>& cov2 = coverage.cov;

  // Box-filter each ss x ss block back to the 1 x cell into a 0..255 coverage
  // grid. Right/bottom edge blocks average only the sub-pixels that fit. ss ==
  // 1 is a no-op pass that reproduces the v3.1.0 value bit for bit.
  const int w = (w2 + ss - 1) / ss;
  const int h = (h2 + ss - 1) / ss;
  std::vector<uint8_t> cov1(static_cast<size_t>(w) * h);
  for (int oy = 0; oy < h; ++oy) {
    uint8_t* dst = &cov1[static_cast<size_t>(oy) * w];
    const int y_end = std::min((oy + 1) * ss, h2);
    for (int ox = 0; ox < w; ++ox) {
      const int x_end = std::min((ox + 1) * ss, w2);
      int sum = 0;
      int count = 0;
      for (int yy = oy * ss; yy < y_end; ++yy) {
        const uint8_t* srow = &cov2[static_cast<size_t>(yy) * w2];
        for (int xx = ox * ss; xx < x_end; ++xx) {
          sum += srow[xx];
          ++count;
        }
      }
      dst[ox] = static_cast<uint8_t>(count > 0 ? (sum + count / 2) / count : 0);
    }
  }

  // Optional boldness: dilate the coverage by up to 2 px. Whole passes are a
  // hard +1 px each; the fractional remainder blends toward one more dilation,
  // so 0.5 is a soft half-pixel and 1.0 a clean +1 px. The background stays at
  // 0 because dilation only spreads existing ink.
  if (boldness_ > 0.0 && w > 0 && h > 0) {
    const int full = static_cast<int>(boldness_);  // 0, 1 or 2
    for (int pass = 0; pass < full; ++pass) DilateMax3x3(cov1, w, h);
    const double frac = boldness_ - full;
    if (frac > 0.0) {
      std::vector<uint8_t> dilated = cov1;
      DilateMax3x3(dilated, w, h);
      for (size_t i = 0; i < cov1.size(); ++i) {
        cov1[i] = static_cast<uint8_t>(std::lround(
            cov1[i] + frac * (static_cast<double>(dilated[i]) - cov1[i])));
      }
    }
  }

  // Quantise the (optionally thickened) coverage into the foreground nibble.
  std::vector<uint8_t>& pixels = glyph->pixels;
  pixels.assign(static_cast<size_t>(w) * h, 0);
  for (size_t i = 0; i < cov1.size(); ++i) {
    const int alpha = (cov1[i] * 15 + 127) / 255;  // 0..15
    pixels[i] = static_cast<uint8_t>(alpha << 4);
  }

  // Bake the drop shadow into the low nibble: the foreground shifted one pixel
  // down-right, which is what BlitGlyph's shadow pass blends with.
  for (int row = h - 1; row >= 1; --row) {
    uint8_t* dst = &pixels[static_cast<size_t>(row) * w];
    const uint8_t* prev = &pixels[static_cast<size_t>(row - 1) * w];
    for (int col = w - 1; col >= 1; --col) {
      dst[col] = static_cast<uint8_t>(dst[col] | (prev[col - 1] >> 4));
    }
  }

  // Ink bounding box (shadow included). BlitGlyph touches only these pixels,
  // which for digits, punctuation and Latin text is a fraction of the cell.
  int x0 = w;
  int y0 = h;
  int x1 = -1;
  int y1 = -1;
  for (int row = 0; row < h; ++row) {
    const uint8_t* src = &pixels[static_cast<size_t>(row) * w];
    for (int col = 0; col < w; ++col) {
      if (src[col] == 0) continue;
      if (col < x0) x0 = col;
      if (col > x1) x1 = col;
      if (row < y0) y0 = row;
      if (row > y1) y1 = row;
    }
  }
  if (x1 < 0) {
    // Blank glyph (space): nothing to blit, but the advance still counts.
    pixels.clear();
    return;
  }

  glyph->cell_w = w;
  glyph->cell_h = h;
  glyph->ink_x = x0;
  glyph->ink_y = y0;
  glyph->ink_w = x1 - x0 + 1;
  glyph->ink_h = y1 - y0 + 1;
  if (glyph->advance <= 0) glyph->advance = w;
}

int FontContext::Advance(uint32_t code) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  return AdvanceLocked(code);
}

int FontContext::AdvanceLocked(uint32_t code) {
  if (!valid_) return 0;
  Glyph& glyph = glyphs_[code];
  if (!glyph.measured) {
    Measure(&glyph, code);
    glyph.measured = true;
  }
  return glyph.advance;
}

const Glyph* FontContext::GetGlyph(uint32_t code) {
  std::lock_guard<std::recursive_mutex> lock(mutex_);
  return GetGlyphLocked(code);
}

const Glyph* FontContext::GetGlyphLocked(uint32_t code) {
  Glyph& glyph = glyphs_[code];
  if (!valid_) return &glyph;
  if (!glyph.measured) {
    Measure(&glyph, code);
    glyph.measured = true;
  }
  if (!glyph.rasterized) {
    ScopedPerf perf(kPerfGlyphRasterize);
    Rasterize(&glyph, code);
    glyph.rasterized = true;
  }
  return &glyph;
}

FontContext* GetFontContext(const game::Font& font) {
  // Still keyed by the old misnamed field for this step; the profile model
  // replaces it next.
  const int game_size = font.base_line > 0 ? font.base_line : kFallbackFontSize;

  // Hot path: a previously resolved size returns straight from the memo, no
  // config re-read, no string/tuple, no lock. Only an acquire load + bounds
  // check. Unresolved sizes (0) and failed sizes (kMemoFailed) fall through.
  if (game_size >= 1 && game_size <= kMemoMaxSize) {
    const uintptr_t memo =
        g_size_memo[game_size].load(std::memory_order_acquire);
    if (memo > kMemoFailed) {
      return reinterpret_cast<FontContext*>(memo);
    }
    if (memo == kMemoFailed) {
      return nullptr;
    }
  }

  // Cold path, once per game size: ensure the config is read (the first call
  // happens on a game thread, never in DllMain), resolve the size through
  // H4CN.toml, and find-or-create the context.
  EnsureConfigLoaded();
  const Config& config = GetConfig();

  std::string face;
  int render_size = 0;
  int supersample = 1;
  config.Resolve(game_size, &face, &render_size, &supersample);
  const double boldness = config.Boldness(game_size);
  const RasterBackend backend = config.Backend(game_size);
  if (face.empty() || render_size <= 0) {
    MemoPublish(game_size, nullptr);  // permanent config-resolution failure
    return nullptr;
  }

  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_contexts == nullptr) return nullptr;  // InitFontCache() never ran

  const ContextKey key(face, render_size, supersample, boldness, backend);
  auto it = g_contexts->find(key);
  if (it == g_contexts->end()) {
    // One line per created context: a player can read the observed
    // size-to-face table straight out of H4CN.log and copy the [fonts.NN]
    // keys (and per-size raster knobs) from it.
    char message[256];
    sprintf_s(message,
              "game size %d -> '%s' cell %d px ss%d bold%.2f backend=%s",
              game_size, face.c_str(), render_size, supersample, boldness,
              BackendName(backend));
    DiagLog(message);
    std::unique_ptr<FontContext> created(
        new FontContext(face, render_size, supersample, boldness, backend));
    if (!created->valid()) {
      // Creation is attempted exactly once per (face, size, supersample,
      // boldness, backend) key (the failed context stays cached), so this is
      // already a once-per-key report.
      char failed[192];
      sprintf_s(failed, "rasteriser '%s' for '%s' cell %d failed to create",
                BackendName(backend), face.c_str(), render_size);
      DiagLog(failed);
    }
    it = g_contexts->emplace(key, std::move(created)).first;
  }
  // A context that failed to create stays in the map: returning it once and
  // then null forever beats retrying font creation on every draw call.
  FontContext* ctx = it->second.get();
  FontContext* result = ctx->valid() ? ctx : nullptr;
  MemoPublish(game_size, result);
  return result;
}

bool KeepOriginalAscii(const game::Font& font) {
  // Same lazy config load and the same game-size resolution as
  // GetFontContext, so the routing decision can never disagree with the
  // substitute face/cell already chosen for this size.
  EnsureConfigLoaded();
  const int game_size = font.base_line > 0 ? font.base_line : kFallbackFontSize;
  return GetConfig().AsciiOriginal(game_size);
}

void PatchFontMetrics(game::Font* font, int line_height) {
  if (font == nullptr || line_height <= 0) return;
  if (font->line_height != line_height) font->line_height = line_height;
}

void InitFontCache() {
  std::lock_guard<std::mutex> lock(g_mutex);
  MemoReset();
  if (g_contexts == nullptr) {
    g_contexts =
        new (std::nothrow) std::map<ContextKey, std::unique_ptr<FontContext>>();
  }
}

void ShutdownFontCache() {
  std::lock_guard<std::mutex> lock(g_mutex);
  // The memoised FontContext* die with the map; clear first so a re-Init can
  // never hand out a dangling pointer.
  MemoReset();
  if (g_contexts == nullptr) return;
  // Releases every FontContext, its glyph pixels and its rasteriser resources.
  g_contexts->clear();
  delete g_contexts;
  g_contexts = nullptr;
}

}  // namespace h4cn
