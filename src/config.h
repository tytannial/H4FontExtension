// H4CN.toml - the player-facing configuration, read from the .asi's own
// directory. Every setting has a built-in default: the two look changes under
// evaluation on this branch are
// [render].supersample (default 2; set 1 - or a per-font override - for the
// v3.1.0 rasterisation) and [render].ascii_original (default true; set false -
// or a per-font override - to draw printable ASCII with the GDI substitute like
// v3.1.0 did). So a missing file changes only those, and a broken one changes
// nothing else - it only complains in H4CN.log.
//
// The loader is deliberately not a DllMain participant: the file is read on
// the first hooked call (see EnsureConfigLoaded), outside the loader lock.
//
//   [general]
//   log_file          = true   # append to H4CN.log
//   log_debug_view    = true   # OutputDebugStringA
//   patch_line_height = true   # write the measured tmHeight back to the game
//   perf_log          = false  # self-timing: one summary line per 2048 calls
//
//   [render]
//   backend = "directwrite"    # glyph rasteriser: "gdi" (the v3.1.0 path) or
//                              # "directwrite"; overridable per font via
//                              # [fonts.<profile>].backend
//   supersample = 2            # default Nx supersampling; a [fonts.<profile>]
//                              # entry's supersample key overrides it per font
//   ascii_original = true      # draw printable ASCII (0x20-0x7E: space,
//                              # 0-9, letters, / , . % etc.) with the original
//                              # .fon bitmap instead of the substitute face
//   boldness = 0.0             # thicken glyph strokes: 0 = off, up to 2 px of
//                              # coverage dilation (per-font override via
//                              # [fonts.<profile>].boldness)
//
//   [fonts]                    # defaults for every game font resource
//   fallback_face = "LiSu"
//   default_bias  = 4          # GDI cell = resource height + bias
//
//   [fonts.b15-h20-u22]        # baseline 15, original height 20, unknown 22
//   face = "SimHei"            # (Prose Antique 20). The old numeric
//   size = 20                  # [fonts.15] form is still read, but selects by
//   bias = 6                   # baseline and can hit several resources; prefer
//   supersample = 1            # the profile key. Each key overrides the
//   ascii_original = false     # corresponding global setting.
//   boldness = 0.5
//   backend = "gdi"            # this profile's rasteriser
#ifndef H4CN_CONFIG_H_
#define H4CN_CONFIG_H_

#include <map>
#include <string>
#include <vector>

#include "font_profile.h"
#include "render_backend.h"

namespace h4cn {

// One [fonts.<profile>] table. Faces are UTF-8 (that is what toml++ hands out);
// the only consumer converts to UTF-16 for CreateFontW.
struct FontMapping {
  std::string face;  // empty = use the [fonts] fallback_face
  bool has_size = false;
  int size = 0;  // explicit GDI cell height
  bool has_bias = false;
  int bias = 0;  // bias over the height (or a legacy baseline) of this font
  bool has_supersample = false;
  int supersample = 0;  // overrides [render].supersample for this size only
  bool has_ascii_original = false;
  bool ascii_original =
      false;  // overrides [render].ascii_original for this size
  bool has_boldness = false;
  double boldness = 0.0;  // overrides [render].boldness for this size
  bool has_backend = false;
  RasterBackend backend =
      RasterBackend::kGdi;  // overrides [render].backend for this size
};

struct Config {
  // [general]
  bool log_file = true;
  bool log_debug_view = true;
  bool patch_line_height = true;
  // Self-timing: one summary line per 2048 calls of a hooked entry into
  // H4CN.log. Off by default; when off the hooks pay only a bool load. This is
  // the instrument for the optimisation work - measure, never guess.
  bool perf_log = false;

  // [render]
  // Default supersampling factor for glyph rasterisation. The glyph is rendered
  // at N x the cell and box-filtered back to 1 x, which recovers sub-pixel
  // stroke positioning that GDI's own grid cannot express at these small sizes.
  // 1 is the raw GDI path and is bit-identical to v3.1.0. A
  // [fonts.<profile>].supersample overrides this per game font resource.
  int render_supersample = 2;

  // Default "draw printable ASCII (0x20-0x7E) with the original .fon bitmap"
  // flag. The substitute faces are Chinese fonts whose Latin/digit/punctuation
  // glyphs are the weak point, so authentic bitmaps are the default; only GBK
  // and any code the original font lacks go through GDI. A
  // [fonts.<profile>].ascii_original overrides this per game font resource.
  bool render_ascii_original = true;

  // [render] glyph stroke thickening. 0 is off; up to 2 dilates the 1x coverage
  // grid by up to 2 px (3x3 max, blended by the amount) so strokes read bolder
  // without greying the background. A [fonts.<profile>].boldness overrides this
  // per game font resource. Only affects GDI glyphs, not the original-.fon
  // ASCII.
  double render_boldness = 0.0;

  // [render] glyph rasteriser. kGdi is the v3.1.0 TextOut-into-a-DIB path;
  // kDirectWrite rasterises through the DirectWrite glyph-run analysis
  // (grayscale coverage). A [fonts.<profile>].backend overrides this per game
  // font resource. The default is kDirectWrite; if DirectWrite setup fails
  // (for example an ancient OS without IDWriteBitmapRenderTarget1), the
  // rasteriser automatically falls back to GDI for that context. Set
  // backend = "gdi" to choose the v3.1.0 path on purpose.
  RasterBackend render_backend = RasterBackend::kDirectWrite;

  // [fonts] defaults
  std::string fallback_face = "LiSu";
  int default_bias = 4;

  // [fonts.b<base>-h<height>-u<unknown_10>] keyed by the stable font profile.
  // A matching profile mapping replaces a legacy numeric mapping completely.
  std::map<std::string, FontMapping> per_profile;

  // Legacy [fonts.<base_line>] mappings. Kept so existing H4CN.toml files keep
  // working, but a baseline can select more than one resource, so the profile
  // table takes priority whenever it has an entry.
  std::map<int, FontMapping> per_size;

  // The GDI recipe for one game font: which face to substitute, how tall to
  // render it, and the supersample factor to rasterise its glyphs at. Priority
  // for the cell: size > bias > default_bias. The profile form measures bias
  // and default_bias from the resource's original height; a legacy numeric
  // mapping keeps measuring from its baseline, so old tuning stays unchanged.
  void Resolve(const FontProfile& profile, std::string* face, int* render_size,
               int* supersample) const;

  // Whether printable ASCII in this font should use the original .fon bitmap.
  // Priority: profile mapping > legacy mapping > [render].ascii_original.
  bool AsciiOriginal(const FontProfile& profile) const;

  // Stroke thickening for this font. Priority: profile mapping > legacy
  // mapping > [render].boldness.
  double Boldness(const FontProfile& profile) const;

  // Rasteriser for this font. Priority: profile mapping > legacy mapping >
  // [render].backend.
  RasterBackend Backend(const FontProfile& profile) const;
};

// Parse TOML text into a Config. Defaults are always applied; a key whose
// value is of the wrong type or out of range is skipped and described in
// *problems (each entry is one loggable line). Never throws on content
// problems; a syntax error is reported the same way and yields all defaults.
Config ParseConfig(const std::string& toml_text,
                   std::vector<std::string>* problems);

// Read H4CN.toml from the .asi's directory once, parse it, install the result
// for GetConfig() and log the outcome. Subsequent calls are no-ops. Safe to
// call from any game thread; must not be called from DllMain.
void EnsureConfigLoaded();

// The loaded configuration. Valid only after EnsureConfigLoaded() returned.
const Config& GetConfig();

}  // namespace h4cn

#endif  // H4CN_CONFIG_H_
