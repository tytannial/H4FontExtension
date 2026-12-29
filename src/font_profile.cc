#include "font_profile.h"

#include <cstddef>

namespace h4cn {
namespace {

bool ParseDecimal(std::string_view text, size_t* pos, int max_value, int* out) {
  if (*pos >= text.size() || text[*pos] < '0' || text[*pos] > '9') return false;
  int value = 0;
  while (*pos < text.size() && text[*pos] >= '0' && text[*pos] <= '9') {
    value = value * 10 + (text[*pos] - '0');
    if (value > max_value) return false;
    ++*pos;
  }
  *out = value;
  return true;
}

}  // namespace

std::string FontProfileKey(const FontProfile& profile) {
  return "b" + std::to_string(profile.base_line) + "-h" +
         std::to_string(profile.height) + "-u" +
         std::to_string(profile.unknown_10);
}

bool ParseFontProfileKey(std::string_view text, FontProfile* profile) {
  if (profile == nullptr || text.size() < 5 || text[0] != 'b') return false;
  size_t pos = 1;
  int base_line = 0;
  if (!ParseDecimal(text, &pos, 255, &base_line)) return false;
  if (pos >= text.size() || text[pos] != '-' || pos + 1 >= text.size() ||
      text[pos + 1] != 'h') {
    return false;
  }
  pos += 2;
  int height = 0;
  if (!ParseDecimal(text, &pos, 255, &height) || height < 1) return false;
  if (pos >= text.size() || text[pos] != '-' || pos + 1 >= text.size() ||
      text[pos + 1] != 'u') {
    return false;
  }
  pos += 2;
  int unknown_10 = 0;
  if (!ParseDecimal(text, &pos, 255, &unknown_10)) return false;
  if (pos != text.size()) return false;
  profile->base_line = base_line;
  profile->height = height;
  profile->unknown_10 = unknown_10;
  profile->first_char = 0;
  profile->glyph_count = 0;
  // Reject non-canonical spellings such as b012-h18-u20: they would otherwise
  // occupy a config table that the canonical runtime key can never reach.
  return FontProfileKey(*profile) == text;
}

}  // namespace h4cn
