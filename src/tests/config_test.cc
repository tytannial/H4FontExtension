// Host tests for ParseConfig / Config::Resolve - the pure half of H4CN.toml.
// Built only with -DH4CN_BUILD_TESTS=ON; they exercise no file, no registry,
// no game memory and no GDI.
#include <set>
#include <string>
#include <vector>

#include "../config.h"
#include "test_check.h"

namespace {

int CountProblems(const std::vector<std::string>& problems,
                  const std::string& needle) {
  int count = 0;
  for (const std::string& p : problems) {
    if (p.find(needle) != std::string::npos) ++count;
  }
  return count;
}

h4cn::FontProfile Profile(int base_line, int height) {
  h4cn::FontProfile profile;
  profile.base_line = base_line;
  profile.height = height;
  return profile;
}

void ResolveProfile(const h4cn::Config& cfg, int base_line, int height,
                    std::string* face, int* render,
                    int* supersample = nullptr) {
  int ss = 0;
  cfg.Resolve(Profile(base_line, height), face, render, &ss);
  if (supersample != nullptr) *supersample = ss;
}

// Legacy numeric tests use a profile whose height equals its baseline; the
// legacy mapping itself measures from the baseline regardless of the height.
void Resolve(const h4cn::Config& cfg, int game_size, std::string* face,
             int* render, int* supersample = nullptr) {
  ResolveProfile(cfg, game_size, game_size, face, render, supersample);
}

void TestEmptyTextKeepsDefaults() {
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig("", &problems);
  CHECK(problems.empty());
  CHECK(cfg.log_file);
  CHECK(cfg.log_debug_view);
  CHECK(cfg.patch_line_height);
  CHECK(!cfg.perf_log);  // self-timing is opt-in; the hooks stay untouched off
  CHECK(cfg.fallback_face == "LiSu");
  CHECK(cfg.default_bias == 0);
  CHECK(cfg.render_supersample == 2);  // branch experimental default
  CHECK(cfg.render_ascii_original);    // branch experimental default (on)
  CHECK(cfg.render_boldness == 0.0);   // off by default
  CHECK(cfg.per_size.empty());
  std::string face;
  int render = 0;
  int ss = 0;
  Resolve(cfg, 16, &face, &render, &ss);
  CHECK(face == "LiSu" && render == 16);  // original resource height
  CHECK(ss == 2);  // no per-size override -> [render] default
}

void TestFullSchema() {
  const std::string text =
      "[general]\n"
      "log_file = false\n"
      "log_debug_view = true\n"
      "patch_line_height = false\n"
      "perf_log = true\n"
      "[render]\n"
      "supersample = 3\n"
      "[fonts]\n"
      "fallback_face = \"SimHei\"\n"
      "default_bias = 6\n"
      "[fonts.16]\n"
      "face = \"Microsoft YaHei\"\n"
      "bias = 2\n"
      "[fonts.9]\n"
      "size = 14\n";
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig(text, &problems);
  CHECK(problems.empty());
  CHECK(!cfg.log_file && cfg.log_debug_view && !cfg.patch_line_height);
  CHECK(cfg.perf_log);
  CHECK(cfg.render_supersample == 3);
  CHECK(cfg.fallback_face == "SimHei");
  CHECK(cfg.default_bias == 6);
  CHECK(cfg.per_size.size() == 2);

  std::string face;
  int render = 0;
  Resolve(cfg, 16, &face, &render);
  CHECK(face == "Microsoft YaHei" && render == 18);  // bias 2 wins per-size
  Resolve(cfg, 9, &face, &render);
  CHECK(face == "SimHei" && render == 14);  // explicit size, fallback face
  Resolve(cfg, 12, &face, &render);
  CHECK(face == "SimHei" && render == 18);  // default_bias 6
}

void TestPrioritySizeOverBiasOverDefault() {
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts.20]\nface = \"LiSu\"\nsize = 30\nbias = -15\n", nullptr);
  std::string face;
  int render = 0;
  Resolve(cfg, 20, &face, &render);
  CHECK(render == 30);  // size wins over bias, whatever the bias says
}

void TestSyntaxErrorFallsBackToDefaults() {
  std::vector<std::string> problems;
  const h4cn::Config cfg =
      h4cn::ParseConfig("[general\nlog_file = ", &problems);
  CHECK(problems.size() == 1);
  CHECK(CountProblems(problems, "syntax error") == 1);
  CHECK(cfg.fallback_face == "LiSu" && cfg.log_file);
}

void TestTypeAndRangeProblems() {
  // Root-level key first (bare keys must precede any [table] header), then a
  // battery of broken values.
  const std::string text =
      "top_level_junk = 1\n"
      "[general]\n"
      "log_file = 3\n"
      "nonsense = true\n"
      "[fonts]\n"
      "fallback_face = 12\n"
      "default_bias = \"wide\"\n"
      "mystery = 1\n"
      "[fonts.16]\n"
      "face = 7\n"
      "size = 999\n"
      "bias = -999\n"
      "oops = 1\n"
      "[fonts.0]\n"
      "size = 10\n"
      "[fonts.16x]\n"
      "size = 10\n";
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig(text, &problems);
  // Every broken item is named, and every one of them falls back to its
  // default instead of poisoning the neighbours.
  CHECK(CountProblems(problems, "'log_file' must be true/false") == 1);
  CHECK(CountProblems(problems, "[general]: unknown key 'nonsense'") == 1);
  CHECK(CountProblems(problems, "'fallback_face' must be a string") == 1);
  CHECK(CountProblems(problems, "'default_bias' must be an integer") == 1);
  CHECK(CountProblems(problems, "[fonts]: unknown key 'mystery'") == 1);
  CHECK(CountProblems(problems, "'face' must be a string") == 1);
  CHECK(CountProblems(problems, "size out of range") == 1);
  CHECK(CountProblems(problems, "smaller than 1 px") == 1);
  CHECK(CountProblems(problems, "unknown key 'oops'") == 1);
  CHECK(CountProblems(problems, "[fonts] key '0' is not a font profile") == 1);
  CHECK(CountProblems(problems, "'16x' is not a font profile") == 1);
  CHECK(CountProblems(problems, "unknown key 'top_level_junk'") == 1);
  CHECK(cfg.log_file);  // bad value -> default kept
  CHECK(cfg.fallback_face == "LiSu");
  CHECK(cfg.default_bias == 0);
  // [fonts.16] survived as an empty-but-present mapping: face falls back, and
  // both broken measurements fall back to the (default) bias as well.
  std::string face;
  int render = 0;
  Resolve(cfg, 16, &face, &render);
  CHECK(face == "LiSu" && render == 16);
  CHECK(cfg.per_size.count(0) == 0 && cfg.per_size.count(16) == 1);
}

void TestEmptyFacesKeepDefaults() {
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts]\nfallback_face = \"\"\n[fonts.12]\nface = \"\"\n", &problems);
  CHECK(CountProblems(problems, "fallback_face is empty") == 1);
  CHECK(cfg.fallback_face == "LiSu");
  std::string face;
  int render = 0;
  Resolve(cfg, 12, &face, &render);
  CHECK(face == "LiSu");  // per-size empty face means "use the fallback"
}

void TestUtf8FaceNameRoundTrips() {
  // 微软雅黑 in UTF-8, as a player writes it and as toml++ hands it out.
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts.34]\nface = "
      "\"\xe5\xbe\xae\xe8\xbd\xaf\xe9\x9b\x85\xe9\xbb\x91\"\n",
      nullptr);
  std::string face;
  int render = 0;
  Resolve(cfg, 34, &face, &render);
  CHECK(face == "\xe5\xbe\xae\xe8\xbd\xaf\xe9\x9b\x85\xe9\xbb\x91");
  CHECK(render == 34);
}

void TestFontProfileKey() {
  h4cn::FontProfile profile;
  profile.base_line = 12;
  profile.height = 18;
  profile.unknown_10 = 20;
  profile.first_char = 0x1F;
  profile.glyph_count = 225;
  CHECK(h4cn::FontProfileKey(profile) == "b12-h18-u20");

  h4cn::FontProfile parsed;
  CHECK(h4cn::ParseFontProfileKey("b12-h18-u20", &parsed));
  CHECK(parsed.base_line == 12 && parsed.height == 18);
  CHECK(parsed.unknown_10 == 20);
  CHECK(parsed.first_char == 0 && parsed.glyph_count == 0);
  CHECK(h4cn::ParseFontProfileKey("b0-h16-u0", &parsed));
  CHECK(parsed.base_line == 0 && parsed.height == 16 && parsed.unknown_10 == 0);

  // Two real resources share baseline 13 and height 18; only unknown_10 tells
  // Script 18 (19) apart from Prose Antique 18 (20).
  h4cn::FontProfile prose;
  prose.base_line = 13;
  prose.height = 18;
  prose.unknown_10 = 20;
  h4cn::FontProfile script = prose;
  script.unknown_10 = 19;
  CHECK(h4cn::FontProfileKey(prose) != h4cn::FontProfileKey(script));
  CHECK(h4cn::FontProfileKey(script) == "b13-h18-u19");

  CHECK(!h4cn::ParseFontProfileKey("b12-h0-u0", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b12-h256-u0", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b12-h18-u256", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b12-h18-u20x", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("12-h18-u20", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b12-h18", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b012-h18-u20", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b12-h018-u20", &parsed));
  CHECK(!h4cn::ParseFontProfileKey("b12-h18-u020", &parsed));
}

void TestProfileMapping() {
  // Two resources sharing baseline 12 must resolve independently. A profile
  // mapping completely replaces the legacy [fonts.12] entry.
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts]\ndefault_bias = 4\n"
      "[fonts.12]\nface = \"Legacy\"\nbias = 9\n"
      "[fonts.b12-h16-u0]\nface = \"Prose\"\nsize = 22\nsupersample = 1\n"
      "[fonts.b12-h18-u0]\nface = \"Script\"\nbias = 2\n",
      nullptr);

  std::string face;
  int render = 0;
  int ss = 0;
  ResolveProfile(cfg, 12, 16, &face, &render, &ss);
  CHECK(face == "Prose" && render == 22 && ss == 1);

  ResolveProfile(cfg, 12, 18, &face, &render, &ss);
  CHECK(face == "Script" && render == 20 && ss == 2);  // height 18 + bias 2

  // No profile entry for this resource: the legacy baseline mapping applies
  // and keeps its old baseline-relative bias.
  ResolveProfile(cfg, 12, 20, &face, &render, &ss);
  CHECK(face == "Legacy" && render == 21 && ss == 2);  // baseline 12 + bias 9

  // No mapping at all: the default bias is relative to the resource height.
  ResolveProfile(cfg, 15, 20, &face, &render, &ss);
  CHECK(face == "LiSu" && render == 24 && ss == 2);  // height 20 + default 4
}

void TestShippedProfilesAreDistinct() {
  // The 21 font resources of the 2003 Complete data, as read from their .fnt
  // headers. Three Script/Prose pairs share baseline and height, so this also
  // guards the unknown_10 component of the key.
  struct Entry {
    int base;
    int height;
    int unknown;
    const char* key;
  };
  const Entry entries[] = {
      {7, 10, 11, "b7-h10-u11"},    // Prose Antique 10
      {8, 12, 13, "b8-h12-u13"},    // Prose Antique 12
      {10, 14, 16, "b10-h14-u16"},  // Prose Antique 14
      {12, 16, 18, "b12-h16-u18"},  // Prose Antique 16
      {13, 18, 20, "b13-h18-u20"},  // Prose Antique 18
      {15, 20, 22, "b15-h20-u22"},  // Prose Antique 20
      {16, 22, 24, "b16-h22-u24"},  // Prose Antique 22
      {18, 24, 27, "b18-h24-u27"},  // Prose Antique 24
      {20, 26, 29, "b20-h26-u29"},  // Prose Antique 26
      {21, 28, 31, "b21-h28-u31"},  // Prose Antique 28
      {23, 30, 33, "b23-h30-u33"},  // Prose Antique 30
      {25, 32, 36, "b25-h32-u36"},  // Prose Antique 32
      {26, 34, 37, "b26-h34-u37"},  // Prose Antique 34
      {28, 36, 40, "b28-h36-u40"},  // Prose Antique 36
      {10, 14, 15, "b10-h14-u15"},  // Script 14
      {11, 16, 17, "b11-h16-u17"},  // Script 16
      {13, 18, 19, "b13-h18-u19"},  // Script 18
      {15, 20, 21, "b15-h20-u21"},  // Script 20
      {7, 9, 8, "b7-h9-u8"},        // Small Fonts5
      {8, 11, 9, "b8-h11-u9"},      // Small Fonts6
      {9, 12, 10, "b9-h12-u10"},    // Small Fonts7
  };
  std::set<std::string> keys;
  for (const Entry& entry : entries) {
    h4cn::FontProfile profile;
    profile.base_line = entry.base;
    profile.height = entry.height;
    profile.unknown_10 = entry.unknown;
    CHECK(h4cn::FontProfileKey(profile) == entry.key);
    h4cn::FontProfile parsed;
    CHECK(h4cn::ParseFontProfileKey(entry.key, &parsed));
    CHECK(parsed.base_line == entry.base && parsed.height == entry.height &&
          parsed.unknown_10 == entry.unknown);
    keys.insert(entry.key);
  }
  CHECK(keys.size() == 21);
}

void TestOversizedAndNegativeBounds() {
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts.16]\nsize = 0\n[fonts.18]\nsize = -4\n[fonts.20]\nsize = 256\n",
      &problems);
  CHECK(CountProblems(problems, "size out of range") == 2);
  std::string face;
  int render = 0;
  Resolve(cfg, 16, &face, &render);
  CHECK(render == 16);  // fell back to the default zero bias
  Resolve(cfg, 18, &face, &render);
  CHECK(render == 18);
  Resolve(cfg, 20, &face, &render);
  CHECK(render == 256);  // the 256 limit is inclusive
}

void TestRenderSupersample() {
  // 1 is the accepted identity value; it must parse through unchanged.
  CHECK(h4cn::ParseConfig("[render]\nsupersample = 1\n", nullptr)
            .render_supersample == 1);
  // Below the 1..4 window (0) and above it (9) fall back to the default and
  // are reported; a non-integer is rejected the same way.
  std::vector<std::string> too_small;
  CHECK(h4cn::ParseConfig("[render]\nsupersample = 0\n", &too_small)
            .render_supersample == 2);
  CHECK(CountProblems(too_small, "supersample out of range") == 1);
  std::vector<std::string> too_big;
  CHECK(h4cn::ParseConfig("[render]\nsupersample = 9\n", &too_big)
            .render_supersample == 2);
  CHECK(CountProblems(too_big, "supersample out of range") == 1);
  std::vector<std::string> bad_type;
  CHECK(h4cn::ParseConfig("[render]\nsupersample = \"x4\"\n", &bad_type)
            .render_supersample == 2);
  CHECK(CountProblems(bad_type, "'supersample' must be an integer") == 1);
  // A non-table [render] and an unknown key inside it are both named.
  std::vector<std::string> not_table;
  h4cn::ParseConfig("render = 5\n", &not_table);
  CHECK(CountProblems(not_table, "[render] must be a table") == 1);
  std::vector<std::string> unknown;
  h4cn::ParseConfig("[render]\nblur = true\n", &unknown);
  CHECK(CountProblems(unknown, "unknown key 'blur'") == 1);
}

void TestUnparseableBiasKeepsMappingUsable() {
  // A broken [fonts.16] must still apply its valid keys: here only face.
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts.16]\nface = \"SimHei\"\nbias = 1000000\n", &problems);
  CHECK(CountProblems(problems, "out of range") == 1);
  std::string face;
  int render = 0;
  Resolve(cfg, 16, &face, &render);
  CHECK(face == "SimHei");
  CHECK(render == 16);  // bias rejected, default zero bias used
}

void TestPerSizeSupersampleOverride() {
  // Global is 2; size 8 opts back to point-to-point (1). Size 16 (no override)
  // keeps the global default. supersample must not trip the unknown-key path.
  std::vector<std::string> problems;
  const h4cn::Config cfg = h4cn::ParseConfig(
      "[fonts.8]\nsupersample = 1\n[fonts.12]\nsize = 14\nsupersample = 3\n",
      &problems);
  CHECK(problems.empty());
  std::string face;
  int render = 0;
  int ss = 0;
  Resolve(cfg, 8, &face, &render, &ss);
  CHECK(ss == 1);  // per-size override wins
  Resolve(cfg, 12, &face, &render, &ss);
  CHECK(render == 14 && ss == 3);  // explicit size + per-size supersample
  Resolve(cfg, 16, &face, &render, &ss);
  CHECK(ss == 2);  // no override -> [render] default

  // An out-of-range per-size value is ignored and the global default applies.
  std::vector<std::string> bad;
  const h4cn::Config cfg2 =
      h4cn::ParseConfig("[fonts.20]\nsupersample = 7\n", &bad);
  CHECK(CountProblems(bad, "supersample out of range") == 1);
  CHECK(cfg2.render_supersample == 2);
  Resolve(cfg2, 20, &face, &render, &ss);
  CHECK(ss == 2);  // rejected override -> global default
}

void TestAsciiOriginal() {
  // Global default is on; AsciiOriginal() reports it for sizes with no
  // [fonts.<size>] entry.
  const h4cn::Config on = h4cn::ParseConfig("", nullptr);
  CHECK(on.render_ascii_original);
  CHECK(on.AsciiOriginal(Profile(16, 16)));

  // A global false turns it off for every size.
  std::vector<std::string> p0;
  const h4cn::Config off =
      h4cn::ParseConfig("[render]\nascii_original = false\n", &p0);
  CHECK(p0.empty());
  CHECK(!off.render_ascii_original);
  CHECK(!off.AsciiOriginal(Profile(8, 8)));

  // Per-size override wins over the global, both directions.
  const h4cn::Config mixed = h4cn::ParseConfig(
      "[render]\nascii_original = false\n"
      "[fonts.28]\nascii_original = true\n",
      nullptr);
  CHECK(mixed.AsciiOriginal(Profile(28, 28)));  // size opted back in
  CHECK(!mixed.AsciiOriginal(
      Profile(16, 16)));  // other sizes keep the global false

  const h4cn::Config mixed2 = h4cn::ParseConfig(
      "[fonts.8]\nascii_original = false\n", nullptr);  // global stays true
  CHECK(!mixed2.AsciiOriginal(Profile(8, 8)));
  CHECK(mixed2.AsciiOriginal(Profile(10, 10)));

  // Wrong type: rejected with a problem line, global default kept.
  std::vector<std::string> bad;
  const h4cn::Config cfg =
      h4cn::ParseConfig("[render]\nascii_original = 1\n", &bad);
  CHECK(CountProblems(bad, "'ascii_original' must be true/false") == 1);
  CHECK(cfg.render_ascii_original);  // 1 is an integer, not a bool -> default
}

void TestBoldness() {
  // Off by default; Boldness() reports it for sizes with no override.
  const h4cn::Config def = h4cn::ParseConfig("", nullptr);
  CHECK(def.render_boldness == 0.0);
  CHECK(def.Boldness(Profile(16, 16)) == 0.0);

  // Global values parse, including the integer spelling of a float.
  std::vector<std::string> p0;
  const h4cn::Config glob =
      h4cn::ParseConfig("[render]\nboldness = 0.75\n", &p0);
  CHECK(p0.empty());
  CHECK(glob.Boldness(Profile(16, 16)) == 0.75);
  CHECK(h4cn::ParseConfig("[render]\nboldness = 1\n", nullptr)
            .Boldness(Profile(16, 16)) == 1.0);

  // Per-size override wins; other sizes keep the global.
  const h4cn::Config mixed = h4cn::ParseConfig(
      "[render]\nboldness = 0.4\n[fonts.8]\nboldness = 1.2\n", nullptr);
  CHECK(mixed.Boldness(Profile(8, 8)) == 1.2);
  CHECK(mixed.Boldness(Profile(16, 16)) == 0.4);

  // Out of range and non-numbers are rejected, defaults kept.
  std::vector<std::string> bad;
  const h4cn::Config r1 = h4cn::ParseConfig("[render]\nboldness = 9\n", &bad);
  CHECK(CountProblems(bad, "'boldness' out of range") == 1);
  CHECK(r1.Boldness(Profile(16, 16)) == 0.0);
  std::vector<std::string> bad2;
  const h4cn::Config r2 =
      h4cn::ParseConfig("[render]\nboldness = \"bold\"\n", &bad2);
  CHECK(CountProblems(bad2, "'boldness' must be a number") == 1);
  CHECK(r2.Boldness(Profile(16, 16)) == 0.0);

  // The per-size key must not trip the unknown-key path.
  std::vector<std::string> ok;
  h4cn::ParseConfig("[fonts.20]\nboldness = 0.5\n", &ok);
  CHECK(ok.empty());
}

void TestBackend() {
  using h4cn::RasterBackend;
  // DirectWrite is the default; GDI stays one config line away.
  const h4cn::Config def = h4cn::ParseConfig("", nullptr);
  CHECK(def.render_backend == RasterBackend::kDirectWrite);
  CHECK(def.Backend(Profile(16, 16)) == RasterBackend::kDirectWrite);

  // Both names parse, case-insensitively, plus the "dwrite" shorthand.
  CHECK(h4cn::ParseConfig("[render]\nbackend = \"directwrite\"\n", nullptr)
            .Backend(Profile(16, 16)) == RasterBackend::kDirectWrite);
  CHECK(h4cn::ParseConfig("[render]\nbackend = \"DirectWrite\"\n", nullptr)
            .Backend(Profile(16, 16)) == RasterBackend::kDirectWrite);
  CHECK(h4cn::ParseConfig("[render]\nbackend = \"dwrite\"\n", nullptr)
            .Backend(Profile(16, 16)) == RasterBackend::kDirectWrite);
  CHECK(h4cn::ParseConfig("[render]\nbackend = \"gdi\"\n", nullptr)
            .Backend(Profile(16, 16)) == RasterBackend::kGdi);

  // Per-size override wins; other sizes keep the global.
  const h4cn::Config mixed = h4cn::ParseConfig(
      "[render]\nbackend = \"directwrite\"\n[fonts.8]\nbackend = \"gdi\"\n",
      nullptr);
  CHECK(mixed.Backend(Profile(8, 8)) == RasterBackend::kGdi);
  CHECK(mixed.Backend(Profile(16, 16)) == RasterBackend::kDirectWrite);

  // An unknown word or a non-string is rejected; the default is kept.
  std::vector<std::string> bad;
  const h4cn::Config r1 =
      h4cn::ParseConfig("[render]\nbackend = \"opengl\"\n", &bad);
  CHECK(CountProblems(bad, "\"gdi\" or \"directwrite\"") == 1);
  CHECK(r1.Backend(Profile(16, 16)) == RasterBackend::kDirectWrite);
  std::vector<std::string> bad2;
  h4cn::ParseConfig("[render]\nbackend = 2\n", &bad2);
  CHECK(CountProblems(bad2, "'backend' must be \"gdi\" or \"directwrite\"") ==
        1);

  // The per-size key must not trip the unknown-key path.
  std::vector<std::string> ok;
  h4cn::ParseConfig("[fonts.20]\nbackend = \"gdi\"\n", &ok);
  CHECK(ok.empty());
}

}  // namespace

int main() {
  try {
    TestEmptyTextKeepsDefaults();
    TestFullSchema();
    TestPrioritySizeOverBiasOverDefault();
    TestSyntaxErrorFallsBackToDefaults();
    TestTypeAndRangeProblems();
    TestEmptyFacesKeepDefaults();
    TestRenderSupersample();
    TestPerSizeSupersampleOverride();
    TestAsciiOriginal();
    TestBoldness();
    TestBackend();
    TestUtf8FaceNameRoundTrips();
    TestFontProfileKey();
    TestProfileMapping();
    TestShippedProfilesAreDistinct();
    TestOversizedAndNegativeBounds();
    TestUnparseableBiasKeepsMappingUsable();
  } catch (...) {
    std::printf("config_tests: unexpected exception escaped a test\n");
    return 2;
  }

  return testcheck::Finish("config_tests");
}
