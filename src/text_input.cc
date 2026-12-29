#include "text_input.h"

#include <Windows.h>
#include <imm.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#include "diagnostics.h"
#include "game_addrs.h"
#include "game_types.h"
#include "inline_hook.h"
#include "text_edit_model.h"

namespace h4cn {
namespace {

// t_text_edit_window fields not exposed by the headers, calibrated against
// heroes4.exe 2003 Complete (see docs/PROGRESS.md and the IDB):
constexpr int kEditText = 0xE0;            // t_vc6_string
constexpr int kWrappedTextBegin = 0xFC;    // t_string_vector::_Begin
constexpr int kWrappedTextEnd = 0x100;     // t_string_vector::_End
constexpr int kEditCaretPosition = 0x128;  // byte offset into m_text
constexpr int kEditChangeHandler = 0x130;  // t_handler_1<t_text_edit_window*>
constexpr int kEditIsEditing = 0x137;      // bool
constexpr int kEditMaxRows = 0x140;        // rect.height / font->line_height

using FnGetKeyboardFocus = void*(__cdecl*)();
using FnSetText = void(__thiscall*)(void*, const game::Vc6String*);
using FnPositionCaret = void(__thiscall*)(void*);
using FnStrAssign = game::Vc6String*(__thiscall*)(game::Vc6String*, const char*,
                                                  size_t);
using FnStrTidy = char(__thiscall*)(game::Vc6String*, char);
using FnHandlerCall = void(__thiscall*)(void*, void*);

LRESULT(CALLBACK* g_original_window_proc)(HWND, UINT, WPARAM, LPARAM) = nullptr;
thread_local HWND g_ime_window = nullptr;
thread_local uint8_t g_ime_lead = 0;

int ReadInt(const void* object, int offset) {
  return *reinterpret_cast<const int*>(static_cast<const uint8_t*>(object) +
                                       offset);
}

void WriteInt(void* object, int offset, int value) {
  *reinterpret_cast<int*>(static_cast<uint8_t*>(object) + offset) = value;
}

bool ReadBool(const void* object, int offset) {
  return *reinterpret_cast<const uint8_t*>(static_cast<const uint8_t*>(object) +
                                           offset) != 0;
}

// Only the base t_text_edit_window is handled. Looking at its vtable avoids
// corrupting an arbitrary focused window (a button, a plain text window, or a
// subclass with a different field layout).
void* FocusedTextEdit() {
  auto get_focus =
      reinterpret_cast<FnGetKeyboardFocus>(game::kAddrGetKeyboardFocus);
  void* window = get_focus();
  if (window == nullptr) return nullptr;
  if (*reinterpret_cast<const uint32_t*>(window) !=
      game::kTextEditWindowVtable) {
    return nullptr;
  }
  if (!ReadBool(window, kEditIsEditing)) return nullptr;
  return window;
}

EditState ReadEditState(void* edit) {
  const auto* text = reinterpret_cast<const game::Vc6String*>(
      static_cast<const uint8_t*>(edit) + kEditText);
  EditState state;
  if (text->ptr != nullptr && text->size != 0) {
    state.text.assign(text->ptr, text->size);
  }
  state.caret = std::clamp(ReadInt(edit, kEditCaretPosition), 0,
                           static_cast<int>(state.text.size()));
  return state;
}

void SetEditText(void* edit, const std::string& text) {
  auto assign = reinterpret_cast<FnStrAssign>(game::kAddrStrAssign);
  auto tidy = reinterpret_cast<FnStrTidy>(game::kAddrStrTidy);
  auto set_text = reinterpret_cast<FnSetText>(game::kAddrTextWindowSetText);

  game::Vc6String temporary = {};
  tidy(&temporary, 0);
  assign(&temporary, text.c_str(), text.size());
  set_text(edit, &temporary);
  tidy(&temporary, 1);
}

void InvokeChangeHandler(void* edit) {
  const uintptr_t handler = *reinterpret_cast<const uintptr_t*>(
      static_cast<const uint8_t*>(edit) + kEditChangeHandler);
  if (handler == 0) return;
  // t_handler_1 stores its counted pointer inline at +0x130; the pointed-to
  // t_handler_base_1 has its t_abstract_function_1 vtable at +8, whose second
  // slot is operator()(t_text_edit_window*). This is the call the original
  // key_press makes after a successful edit.
  void** vtable = *reinterpret_cast<void***>(handler + 8);
  reinterpret_cast<FnHandlerCall>(vtable[1])(
      reinterpret_cast<void*>(handler + 8), edit);
}

int WrappedLineCount(void* edit) {
  const uintptr_t begin = *reinterpret_cast<const uintptr_t*>(
      static_cast<const uint8_t*>(edit) + kWrappedTextBegin);
  const uintptr_t end = *reinterpret_cast<const uintptr_t*>(
      static_cast<const uint8_t*>(edit) + kWrappedTextEnd);
  if (begin == 0 || end < begin) return 0;
  return static_cast<int>((end - begin) / 16);
}

// Applies an edit and runs the same post-checks as key_press. The original
// limit can be zero when the substitute font's line height exceeds a one-line
// edit box; the box still has room for one line, so it is treated as one.
bool ApplyEdit(void* edit, const std::string& text, int caret, bool notify) {
  const EditState old = ReadEditState(edit);
  WriteInt(edit, kEditCaretPosition, caret);
  SetEditText(edit, text);

  const int reported = ReadInt(edit, kEditMaxRows);
  const int allowed = reported > 0 ? reported : 1;
  if (WrappedLineCount(edit) > allowed) {
    WriteInt(edit, kEditCaretPosition, old.caret);
    SetEditText(edit, old.text);
    WriteInt(edit, kEditMaxRows, allowed);
    return false;
  }
  WriteInt(edit, kEditMaxRows, allowed);
  if (notify) InvokeChangeHandler(edit);
  return true;
}

std::wstring WidenAnsi(const char* data, int length) {
  if (data == nullptr || length <= 0) return {};
  const int wide_length =
      MultiByteToWideChar(CP_ACP, 0, data, length, nullptr, 0);
  if (wide_length <= 0) return {};
  std::wstring wide(static_cast<size_t>(wide_length), L'\0');
  MultiByteToWideChar(CP_ACP, 0, data, length, wide.data(), wide_length);
  return wide;
}

std::string NarrowToGbk(const wchar_t* wide, int length) {
  if (wide == nullptr || length <= 0) return {};
  const int needed =
      WideCharToMultiByte(936, 0, wide, length, nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string gbk(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(936, 0, wide, length, gbk.data(), needed, nullptr,
                      nullptr);
  return gbk;
}

std::string AnsiToGbk(const char* data, int length) {
  const std::wstring wide = WidenAnsi(data, length);
  return NarrowToGbk(wide.data(), static_cast<int>(wide.size()));
}

std::string WmCharToGbk(WPARAM character) {
  if (character < 0x80) {
    return std::string(1, static_cast<char>(character));
  }
  if (character <= 0xFF) {
    const char byte = static_cast<char>(character & 0xFF);
    return AnsiToGbk(&byte, 1);
  }
  const wchar_t wide = static_cast<wchar_t>(character);
  return NarrowToGbk(&wide, 1);
}

bool InsertIntoFocusedEdit(const std::string& gbk) {
  void* edit = FocusedTextEdit();
  if (edit == nullptr || gbk.empty()) return false;
  const EditState before = ReadEditState(edit);
  const EditState after = InsertAtCaret(before, gbk);
  ApplyEdit(edit, after.text, after.caret, true);
  return true;
}

bool ReadImeResult(HWND window, std::string* gbk) {
  if (window == nullptr || gbk == nullptr) return false;
  const HIMC context = ImmGetContext(window);
  if (context == nullptr) return false;
  const LONG bytes =
      ImmGetCompositionStringA(context, GCS_RESULTSTR, nullptr, 0);
  if (bytes <= 0) {
    ImmReleaseContext(window, context);
    return false;
  }
  std::string ansi(static_cast<size_t>(bytes), '\0');
  const LONG got =
      ImmGetCompositionStringA(context, GCS_RESULTSTR, ansi.data(), bytes);
  ImmReleaseContext(window, context);
  if (got <= 0) return false;
  *gbk = AnsiToGbk(ansi.data(), static_cast<int>(got));
  return !gbk->empty();
}

bool HandleCharacter(WPARAM character) {
  // ESC and the other control keys keep the stock semantics. 0x7F is DEL,
  // which TranslateMessage can generate alongside VK_DELETE.
  if (character < 32 || character == 0x7F) return false;
  g_ime_lead = 0;
  if (FocusedTextEdit() == nullptr) return false;
  const std::string gbk = WmCharToGbk(character);
  if (gbk.empty()) return true;
  InsertIntoFocusedEdit(gbk);
  return true;
}

void EnsureIme(HWND window) {
  if (window == nullptr || window == g_ime_window) return;
  ImmAssociateContextEx(window, nullptr, IACE_DEFAULT);
  g_ime_window = window;
}

bool IsGbkLead(uint8_t byte) { return byte >= 0x81 && byte <= 0xFE; }

bool IsGbkTrail(uint8_t byte) {
  return (byte >= 0x40 && byte <= 0x7E) || (byte >= 0x80 && byte <= 0xFE);
}

bool HandleImeChar(WPARAM character) {
  if (FocusedTextEdit() == nullptr) return false;
  std::string gbk;
  if (character > 0xFF) {
    g_ime_lead = 0;
    const uint8_t high = static_cast<uint8_t>((character >> 8) & 0xFF);
    const uint8_t low = static_cast<uint8_t>(character & 0xFF);
    if (IsGbkLead(high) && IsGbkTrail(low)) {
      const char bytes[2] = {static_cast<char>(high), static_cast<char>(low)};
      gbk = AnsiToGbk(bytes, 2);
    } else {
      const wchar_t wide = static_cast<wchar_t>(character);
      gbk = NarrowToGbk(&wide, 1);
    }
  } else {
    const uint8_t byte = static_cast<uint8_t>(character & 0xFF);
    if (IsGbkLead(byte)) {
      // Some IMEs deliver a DBCS character as two WM_IME_CHAR messages.
      g_ime_lead = byte;
      return true;
    }
    if (g_ime_lead != 0) {
      const char bytes[2] = {static_cast<char>(g_ime_lead),
                             static_cast<char>(byte)};
      g_ime_lead = 0;
      gbk = AnsiToGbk(bytes, 2);
    } else {
      const char narrow = static_cast<char>(byte);
      gbk = AnsiToGbk(&narrow, 1);
    }
  }
  if (!gbk.empty()) InsertIntoFocusedEdit(gbk);
  return true;
}

bool HandleEditKeyDown(WPARAM key) {
  void* edit = FocusedTextEdit();
  if (edit == nullptr) return false;

  if (key == VK_LEFT || key == VK_RIGHT) {
    const EditState state = ReadEditState(edit);
    const int caret = key == VK_LEFT
                          ? PreviousCharacterBoundary(state.text, state.caret)
                          : NextCharacterBoundary(state.text, state.caret);
    WriteInt(edit, kEditCaretPosition, caret);
    reinterpret_cast<FnPositionCaret>(game::kAddrTextEditPositionCaret)(edit);
    return true;
  }

  if (key == VK_BACK || key == VK_DELETE) {
    const EditState before = ReadEditState(edit);
    const EditState after =
        key == VK_BACK ? EraseBackward(before) : EraseForward(before);
    if (after.text != before.text) {
      ApplyEdit(edit, after.text, after.caret, true);
    }
    return true;
  }
  return false;
}

// Some paths (notably a mouse click before the first typed character) read
// m_max_rows without going through key_press. Keep the one-line floor in place
// before handing those messages to the original procedure.
void EnsureEditableRows() {
  void* edit = FocusedTextEdit();
  if (edit != nullptr && ReadInt(edit, kEditMaxRows) <= 0) {
    WriteInt(edit, kEditMaxRows, 1);
  }
}

LRESULT CALLBACK HookWindowProc(HWND window, UINT message, WPARAM w_param,
                                LPARAM l_param) {
  switch (message) {
    case WM_SETFOCUS:
    case WM_CREATE:
    case WM_IME_SETCONTEXT:
      EnsureIme(window);
      break;
    case WM_CHAR:
      if (HandleCharacter(w_param)) return 0;
      break;
    case WM_IME_COMPOSITION:
      if ((l_param & GCS_RESULTSTR) != 0 && FocusedTextEdit() != nullptr) {
        g_ime_lead = 0;
        std::string gbk;
        if (ReadImeResult(window, &gbk)) InsertIntoFocusedEdit(gbk);
        return 0;
      }
      break;
    case WM_IME_CHAR:
      if (HandleImeChar(w_param)) return 0;
      break;
    case WM_KEYDOWN:
      if (HandleEditKeyDown(w_param)) return 0;
      EnsureEditableRows();
      break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
      EnsureEditableRows();
      break;
    default:
      break;
  }
  return g_original_window_proc(window, message, w_param, l_param);
}

}  // namespace

void InstallTextInputHook() {
  const HookInstallResult result = InstallInlineHook(
      game::kWindowHandler, reinterpret_cast<void*>(&HookWindowProc),
      reinterpret_cast<void**>(&g_original_window_proc));
  if (result == HookInstallResult::kOk) {
    DiagLog("text input hook installed (keyboard + IME)");
    return;
  }
  char message[192];
  sprintf_s(message, "text input hook 0x%08X failed: %s",
            game::kWindowHandler.addr, HookInstallResultName(result));
  DiagLog(message);
}

}  // namespace h4cn
