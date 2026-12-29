// Stable identity for one game font resource.
//
// t_font stores the baseline at +0x04 and the resource's real line height at
// +0x0C. The baseline is not a font size and is shared by several resources,
// so the pair (base_line, height) is the identity used by configuration,
// logging and the per-font context memo:
//
//   b12-h16  Prose Antique 16
//   b12-h18  Script 14
//
// The last two fields are not part of the key; they let the runtime registry
// tell fonts apart while the height is still unmodified.
#ifndef H4CN_FONT_PROFILE_H_
#define H4CN_FONT_PROFILE_H_

#include <string>
#include <string_view>

namespace h4cn {

struct FontProfile {
  int base_line = 0;
  int height = 0;
  int first_char = 0;
  int glyph_count = 0;

  bool operator==(const FontProfile&) const = default;
};

// Canonical key "b<baseline>-h<height>". The values are the resource header's
// single-byte fields, so both stay in 0..255.
std::string FontProfileKey(const FontProfile& profile);

// Parses the canonical key form. Only base_line and height are filled; the
// other fields stay zero. Returns false for anything outside the header range.
bool ParseFontProfileKey(std::string_view text, FontProfile* profile);

}  // namespace h4cn

#endif  // H4CN_FONT_PROFILE_H_
