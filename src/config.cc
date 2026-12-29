#include "config.h"

#include <Windows.h>

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string_view>

// Single translation unit pays for the parser; the whole library arrives in
// MSVC's 0-warning mode so a /W4 build never sees third-party diagnostics.
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include "toml.hpp"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include "diagnostics.h"

namespace h4cn {
namespace {

constexpr int kMaxFacePx = 256;  // DIB sides are 3x this; more is a typo.

// Supersample factor window. 1 is the raw GDI path; beyond ~4x the enlarged
// DIB and the per-glyph readback stop paying for themselves.
constexpr int kMinSupersample = 1;
constexpr int kMaxSupersample = 4;

// Boldness is a coverage-dilation amount in pixels. 0 = off; the ceiling keeps
// a typo from closing every counter in a small glyph.
constexpr double kMinBoldness = 0.0;
constexpr double kMaxBoldness = 2.0;

void Add(std::vector<std::string>* problems, const std::string& line) {
  if (problems != nullptr) problems->push_back(line);
}

// Strict integer key: digits only, no leading sign, 1..256. "16" is fine,
// "16x" or "0" are not.
bool ToSizeKey(std::string_view text, int* out) {
  if (text.empty() || text.size() > 3) return false;
  int value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + (c - '0');
  }
  if (value < 1 || value > kMaxFacePx) return false;
  *out = value;
  return true;
}

// Both getters return whether a usable value was applied (false: absent,
// wrong type or out of range); callers that must tell "absent" from
// "rejected" check the key themselves.
bool GetBool(const toml::table& tbl, std::string_view key, bool* target,
             const std::string& path, std::vector<std::string>* problems) {
  const toml::node* node = tbl.get(key);
  if (node == nullptr) return false;
  if (const toml::value<bool>* v = node->as_boolean()) {
    *target = v->get();
    return true;
  }
  Add(problems, path + ": '" + std::string(key) +
                    "' must be true/false, "
                    "ignored");
  return false;
}

// Returns whether a usable value was applied (false: absent, wrong type or
// out of range - so a rejected value can never masquerade as a zero).
bool GetInt(const toml::table& tbl, std::string_view key, int* target,
            const std::string& path, std::vector<std::string>* problems) {
  const toml::node* node = tbl.get(key);
  if (node == nullptr) return false;
  const toml::value<int64_t>* v = node->as_integer();
  if (v == nullptr) {
    Add(problems, path + ": '" + std::string(key) +
                      "' must be an integer, "
                      "ignored");
    return false;
  }
  const int64_t value = v->get();
  if (value < -1024 || value > 4096) {
    Add(problems, path + ": '" + std::string(key) + "' out of range, ignored");
    return false;
  }
  *target = static_cast<int>(value);
  return true;
}

// Accepts both TOML integers and floats (a player writes `1` as easily as
// `1.0`). Returns whether a usable in-range value was applied.
bool GetDouble(const toml::table& tbl, std::string_view key, double* target,
               const std::string& path, std::vector<std::string>* problems,
               double lo, double hi) {
  const toml::node* node = tbl.get(key);
  if (node == nullptr) return false;
  double value = 0.0;
  if (const toml::value<double>* v = node->as_floating_point()) {
    value = v->get();
  } else if (const toml::value<int64_t>* i = node->as_integer()) {
    value = static_cast<double>(i->get());
  } else {
    Add(problems, path + ": '" + std::string(key) +
                      "' must be a number, "
                      "ignored");
    return false;
  }
  if (value < lo || value > hi) {
    Add(problems, path + ": '" + std::string(key) + "' out of range, ignored");
    return false;
  }
  *target = value;
  return true;
}

void GetString(const toml::table& tbl, std::string_view key,
               std::string* target, const std::string& path,
               std::vector<std::string>* problems) {
  const toml::node* node = tbl.get(key);
  if (node == nullptr) return;
  if (const toml::value<std::string>* v = node->as_string()) {
    *target = v->get();
  } else {
    Add(problems,
        path + ": '" + std::string(key) + "' must be a string, ignored");
  }
}

// The rasteriser selector. Case-insensitive, accepts "gdi" and "directwrite"
// (plus the "dwrite" shorthand). Returns whether a usable value was applied
// (false: absent, wrong type or an unknown word - so a typo never silently
// switches the engine); callers that must tell "absent" from "rejected" check
// the key themselves.
bool GetBackend(const toml::table& tbl, std::string_view key,
                RasterBackend* target, const std::string& path,
                std::vector<std::string>* problems) {
  const toml::node* node = tbl.get(key);
  if (node == nullptr) return false;
  const toml::value<std::string>* v = node->as_string();
  if (v == nullptr) {
    Add(problems, path + ": '" + std::string(key) +
                      "' must be \"gdi\" or \"directwrite\", "
                      "ignored");
    return false;
  }
  std::string name = v->get();
  for (char& c : name) {
    c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
  }
  if (name == "gdi") {
    *target = RasterBackend::kGdi;
    return true;
  }
  if (name == "directwrite" || name == "dwrite") {
    *target = RasterBackend::kDirectWrite;
    return true;
  }
  Add(problems, path + ": '" + std::string(key) +
                    "' must be \"gdi\" or "
                    "\"directwrite\", ignored");
  return false;
}

void WarnUnknown(const toml::table& tbl, const std::string& path,
                 std::initializer_list<std::string_view> known,
                 std::vector<std::string>* problems) {
  for (const auto& [key, value] : tbl) {
    (void)value;
    const std::string_view name = key;
    bool found = false;
    for (std::string_view k : known) {
      if (k == name) {
        found = true;
        break;
      }
    }
    if (!found) {
      Add(problems, path + ": unknown key '" + std::string(name) + "'");
    }
  }
}

struct MappingLookup {
  const FontMapping* mapping = nullptr;
  bool legacy = false;
};

MappingLookup FindMapping(const Config& config, const FontProfile& profile) {
  const auto profile_it = config.per_profile.find(FontProfileKey(profile));
  if (profile_it != config.per_profile.end()) {
    return {&profile_it->second, false};
  }
  const auto legacy_it = config.per_size.find(profile.base_line);
  if (legacy_it != config.per_size.end()) {
    return {&legacy_it->second, true};
  }
  return {};
}

}  // namespace

void Config::Resolve(const FontProfile& profile, std::string* face,
                     int* render_size, int* supersample) const {
  const MappingLookup lookup = FindMapping(*this, profile);
  const FontMapping* mapping = lookup.mapping;
  if (mapping != nullptr && !mapping->face.empty()) {
    *face = mapping->face;
  } else {
    *face = fallback_face;
  }

  // A new profile key measures from the resource height. A legacy numeric
  // mapping keeps measuring from its baseline, preserving old configuration
  // values even when two resources share that baseline.
  const int basis = lookup.legacy ? profile.base_line : profile.height;
  int size = 0;
  if (mapping != nullptr) {
    if (mapping->has_size) {
      size = mapping->size;
    } else if (mapping->has_bias) {
      size = basis + mapping->bias;
    }
  }
  if (size == 0) size = basis + default_bias;
  *render_size = size < 1 ? 1 : size;

  // Per-font supersample wins; otherwise the [render] default. The value was
  // range-checked at parse time, so it is only ever 1..kMaxSupersample here.
  *supersample = (mapping != nullptr && mapping->has_supersample)
                     ? mapping->supersample
                     : render_supersample;
}

bool Config::AsciiOriginal(const FontProfile& profile) const {
  const FontMapping* mapping = FindMapping(*this, profile).mapping;
  if (mapping != nullptr && mapping->has_ascii_original) {
    return mapping->ascii_original;
  }
  return render_ascii_original;
}

double Config::Boldness(const FontProfile& profile) const {
  const FontMapping* mapping = FindMapping(*this, profile).mapping;
  if (mapping != nullptr && mapping->has_boldness) {
    return mapping->boldness;
  }
  return render_boldness;
}

RasterBackend Config::Backend(const FontProfile& profile) const {
  const FontMapping* mapping = FindMapping(*this, profile).mapping;
  if (mapping != nullptr && mapping->has_backend) {
    return mapping->backend;
  }
  return render_backend;
}

Config ParseConfig(const std::string& toml_text,
                   std::vector<std::string>* problems) {
  Config cfg;
  std::optional<toml::table> doc;
  try {
    doc = toml::parse(toml_text);
  } catch (const toml::parse_error& error) {
    Add(problems, "config: syntax error at line " +
                      std::to_string(error.source().begin.line) + ": " +
                      std::string(error.description()));
    return cfg;
  }
  toml::table& root = *doc;

  if (const toml::table* gen = root.get_as<toml::table>("general")) {
    GetBool(*gen, "log_file", &cfg.log_file, "[general]", problems);
    GetBool(*gen, "log_debug_view", &cfg.log_debug_view, "[general]", problems);
    GetBool(*gen, "patch_line_height", &cfg.patch_line_height, "[general]",
            problems);
    GetBool(*gen, "perf_log", &cfg.perf_log, "[general]", problems);
    WarnUnknown(*gen, "[general]",
                {"log_file", "log_debug_view", "patch_line_height", "perf_log"},
                problems);
  } else if (root.get("general") != nullptr) {
    Add(problems, "config: [general] must be a table");
  }

  if (const toml::table* render = root.get_as<toml::table>("render")) {
    int supersample = cfg.render_supersample;
    if (GetInt(*render, "supersample", &supersample, "[render]", problems)) {
      if (supersample >= kMinSupersample && supersample <= kMaxSupersample) {
        cfg.render_supersample = supersample;
      } else {
        Add(problems, "config: [render] supersample out of range " +
                          std::to_string(kMinSupersample) + ".." +
                          std::to_string(kMaxSupersample) + ", ignored");
      }
    }
    GetBool(*render, "ascii_original", &cfg.render_ascii_original, "[render]",
            problems);
    GetDouble(*render, "boldness", &cfg.render_boldness, "[render]", problems,
              kMinBoldness, kMaxBoldness);
    GetBackend(*render, "backend", &cfg.render_backend, "[render]", problems);
    WarnUnknown(*render, "[render]",
                {"supersample", "ascii_original", "boldness", "backend"},
                problems);
  } else if (root.get("render") != nullptr) {
    Add(problems, "config: [render] must be a table");
  }

  if (const toml::table* fonts = root.get_as<toml::table>("fonts")) {
    GetString(*fonts, "fallback_face", &cfg.fallback_face, "[fonts]", problems);
    if (fonts->get("fallback_face") != nullptr && cfg.fallback_face.empty()) {
      Add(problems, "config: [fonts] fallback_face is empty, keeping default");
      cfg.fallback_face = "LiSu";
    }
    GetInt(*fonts, "default_bias", &cfg.default_bias, "[fonts]", problems);
    for (const auto& [key, value] : *fonts) {
      const std::string_view name = key;
      if (name == "fallback_face" || name == "default_bias") continue;
      if (!value.is_table()) {
        Add(problems,
            "config: [fonts]: unknown key '" + std::string(name) + "'");
        continue;
      }
      int legacy_size = 0;
      FontProfile profile;
      bool legacy = false;
      std::string path;
      if (ToSizeKey(name, &legacy_size)) {
        legacy = true;
        profile.base_line = legacy_size;
        path = "[fonts." + std::to_string(legacy_size) + "]";
      } else if (ParseFontProfileKey(name, &profile)) {
        path = "[fonts." + std::string(name) + "]";
      } else {
        Add(problems, "config: [fonts] key '" + std::string(name) +
                          "' is not a font profile (expected e.g. "
                          "[fonts.b15-h20-u22])");
        continue;
      }
      const toml::table* m = value.as_table();
      FontMapping mapping;
      const bool has_size_key = m->get("size") != nullptr;
      const bool has_bias_key = m->get("bias") != nullptr;
      GetString(*m, "face", &mapping.face, path, problems);
      const bool size_ok = GetInt(*m, "size", &mapping.size, path, problems);
      const bool bias_ok = GetInt(*m, "bias", &mapping.bias, path, problems);
      if (has_size_key) {
        mapping.has_size =
            size_ok && mapping.size >= 1 && mapping.size <= kMaxFacePx;
        if (!mapping.has_size && size_ok) {
          Add(problems, "config: " + path + " size out of range 1.." +
                            std::to_string(kMaxFacePx) + ", ignored");
        }
      }
      if (has_bias_key && bias_ok) {
        const int basis = legacy ? legacy_size : profile.height;
        if (basis + mapping.bias >= 1) {
          mapping.has_bias = true;
        } else {
          Add(problems, "config: " + path +
                            " bias would make the cell smaller than 1 px, "
                            "ignored");
        }
      }
      const bool has_ss_key = m->get("supersample") != nullptr;
      const bool ss_ok =
          GetInt(*m, "supersample", &mapping.supersample, path, problems);
      if (has_ss_key) {
        mapping.has_supersample = ss_ok &&
                                  mapping.supersample >= kMinSupersample &&
                                  mapping.supersample <= kMaxSupersample;
        if (!mapping.has_supersample && ss_ok) {
          Add(problems, "config: " + path + " supersample out of range " +
                            std::to_string(kMinSupersample) + ".." +
                            std::to_string(kMaxSupersample) + ", ignored");
        }
      }
      mapping.has_ascii_original = GetBool(
          *m, "ascii_original", &mapping.ascii_original, path, problems);
      mapping.has_boldness = GetDouble(*m, "boldness", &mapping.boldness, path,
                                       problems, kMinBoldness, kMaxBoldness);
      mapping.has_backend =
          GetBackend(*m, "backend", &mapping.backend, path, problems);
      WarnUnknown(*m, path,
                  {"face", "size", "bias", "supersample", "ascii_original",
                   "boldness", "backend"},
                  problems);
      if (legacy) {
        cfg.per_size[legacy_size] = mapping;
      } else {
        cfg.per_profile[std::string(name)] = mapping;
      }
    }
  } else if (root.get("fonts") != nullptr) {
    Add(problems, "config: [fonts] must be a table");
  }

  WarnUnknown(root, "config file", {"general", "render", "fonts"}, problems);
  return cfg;
}

namespace {

std::once_flag g_load_once;
// Default construction of string/map members allocates nothing, hence cannot
// throw; the check does not know that.
Config g_config;  // NOLINT(bugprone-throwing-static-initialization)

enum class FileRead : std::uint8_t { kOk, kMissing, kUnreadable, kOversized };

FileRead ReadWholeFile(const std::string& path, std::string* text) {
  const HANDLE file =
      CreateFileA(path.c_str(), GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return GetLastError() == ERROR_FILE_NOT_FOUND ||
                   GetLastError() == ERROR_PATH_NOT_FOUND
               ? FileRead::kMissing
               : FileRead::kUnreadable;
  }
  const DWORD size = GetFileSize(file, nullptr);
  // A config nobody can read by eye is a bug in the player's editor, not a
  // reason to load megabytes.
  if (size == INVALID_FILE_SIZE) {
    CloseHandle(file);
    return FileRead::kUnreadable;
  }
  if (size > 64 * 1024) {
    CloseHandle(file);
    return FileRead::kOversized;
  }
  text->assign(size, '\0');
  DWORD read = 0;
  const bool ok =
      size == 0 ||
      (ReadFile(file, text->data(), size, &read, nullptr) != 0 && read == size);
  CloseHandle(file);
  return ok ? FileRead::kOk : FileRead::kUnreadable;
}

}  // namespace

void EnsureConfigLoaded() {
  std::call_once(g_load_once, [] {
    std::vector<std::string> problems;
    Config cfg;
    const std::string path = std::string(DiagModuleDir()) + "H4CN.toml";
    std::string text;
    const FileRead read = ReadWholeFile(path, &text);
    if (read == FileRead::kMissing) {
      DiagLog("config: no H4CN.toml, defaults in use");
    } else if (read == FileRead::kOversized) {
      DiagLog("config: H4CN.toml is >64KB, defaults in use");
    } else if (read != FileRead::kOk) {
      DiagLog("config: H4CN.toml present but unreadable, defaults in use");
    } else {
      cfg = ParseConfig(text, &problems);
      DiagLog("config: H4CN.toml loaded");
    }
    // Applying the channels also flushes everything buffered so far, including
    // the hook-install summary, under the switches this file just chose.
    DiagApplyChannels(cfg.log_file, cfg.log_debug_view);
    PerfSetEnabled(cfg.perf_log);
    for (const std::string& problem : problems) {
      DiagLog(problem.c_str());
    }
    g_config = std::move(cfg);
  });
}

const Config& GetConfig() { return g_config; }

}  // namespace h4cn
