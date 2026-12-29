// Stable identity for one game font resource.
//
// t_font stores the baseline at +0x04 and the resource's real line height at
// +0x0C. The baseline is not a font size and is shared by several resources,
// so the triple (base_line, height, unknown_10) is the identity used by
// configuration and logging. The third field is dead in the game but differs
// between otherwise identical resources:
//
//   b13-h18-u20  Prose Antique 18
//   b13-h18-u19  Script 18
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
  int unknown_10 = 0;
  int first_char = 0;
  int glyph_count = 0;

  bool operator==(const FontProfile&) const = default;
};

// Canonical key "b<baseline>-h<height>-u<unknown_10>". The values are the
// resource header's single-byte fields, so all three stay in 0..255.
std::string FontProfileKey(const FontProfile& profile);

// Parses the canonical key form. Only those three fields are filled; the
// other fields stay zero. Returns false for anything outside the header range.
bool ParseFontProfileKey(std::string_view text, FontProfile* profile);

}  // namespace h4cn

#endif  // H4CN_FONT_PROFILE_H_
