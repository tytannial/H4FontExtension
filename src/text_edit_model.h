// Pure byte-oriented editing model for the game's t_text_edit_window.
//
// Text is GBK: an ASCII byte is one character and a lead/trail pair is one
// character. The game itself treats the caret as a byte offset, so every edit
// here moves it to a character boundary and keeps the text valid.
#ifndef H4CN_TEXT_EDIT_MODEL_H_
#define H4CN_TEXT_EDIT_MODEL_H_

#include <string>
#include <string_view>

namespace h4cn {

struct EditState {
  std::string text;
  int caret = 0;
};

// Byte offsets of the character boundaries around `position`. Out-of-range
// positions clamp to [0, size].
int PreviousCharacterBoundary(const std::string& text, int position);
int NextCharacterBoundary(const std::string& text, int position);

// `caret` is first snapped back to a character boundary, so an insertion can
// never split a GBK character.
EditState InsertAtCaret(const EditState& state, std::string_view inserted);
EditState EraseBackward(const EditState& state);
EditState EraseForward(const EditState& state);

}  // namespace h4cn

#endif  // H4CN_TEXT_EDIT_MODEL_H_
