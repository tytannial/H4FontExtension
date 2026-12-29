// Keyboard and IME input for the game's t_text_edit_window.
#ifndef H4CN_TEXT_INPUT_H_
#define H4CN_TEXT_INPUT_H_

namespace h4cn {

// Subclasses the game's window procedure (via an inline hook with a
// trampoline) so WM_CHAR/WM_IME_* text can reach editable text windows.
void InstallTextInputHook();

}  // namespace h4cn

#endif  // H4CN_TEXT_INPUT_H_
