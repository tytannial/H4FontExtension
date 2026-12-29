#include "text_edit_model.h"

#include <algorithm>
#include <cstdint>

#include "wrap.h"

namespace h4cn {
namespace {

int ClampPosition(const std::string& text, int position) {
  return std::clamp(position, 0, static_cast<int>(text.size()));
}

// Exact boundary at or before `position`; a position inside a GBK pair snaps
// back to the pair's start.
int SnapToBoundary(const std::string& text, int position) {
  const int limit = ClampPosition(text, position);
  const int size = static_cast<int>(text.size());
  const uint8_t* const bytes = reinterpret_cast<const uint8_t*>(text.data());
  int boundary = 0;
  while (boundary < limit) {
    int len = 0;
    DecodeChar(bytes + boundary, &len);
    if (len <= 0 || boundary + len > size) return boundary;
    if (boundary + len > limit) return boundary;
    if (boundary + len == limit) return limit;
    boundary += len;
  }
  return boundary;
}

}  // namespace

int PreviousCharacterBoundary(const std::string& text, int position) {
  const int limit = SnapToBoundary(text, position);
  const int size = static_cast<int>(text.size());
  const uint8_t* const bytes = reinterpret_cast<const uint8_t*>(text.data());
  int boundary = 0;
  while (boundary < limit) {
    int len = 0;
    const uint32_t code = DecodeChar(bytes + boundary, &len);
    (void)code;
    if (len <= 0 || boundary + len > size) break;
    if (boundary + len >= limit) return boundary;
    boundary += len;
  }
  return boundary;
}

int NextCharacterBoundary(const std::string& text, int position) {
  const int limit = SnapToBoundary(text, position);
  const int size = static_cast<int>(text.size());
  if (limit >= size) return size;
  int len = 0;
  DecodeChar(reinterpret_cast<const uint8_t*>(text.data()) + limit, &len);
  if (len <= 0) len = 1;
  return std::min(limit + len, size);
}

EditState InsertAtCaret(const EditState& state, std::string_view inserted) {
  const int caret = SnapToBoundary(state.text, state.caret);
  std::string text;
  text.reserve(state.text.size() + inserted.size());
  text.append(state.text, 0, static_cast<size_t>(caret));
  text.append(inserted);
  text.append(state.text, static_cast<size_t>(caret), std::string::npos);
  return {std::move(text), caret + static_cast<int>(inserted.size())};
}

EditState EraseBackward(const EditState& state) {
  const int caret = ClampPosition(state.text, state.caret);
  if (caret == 0) return {state.text, caret};
  const int start = PreviousCharacterBoundary(state.text, caret);
  std::string text = state.text;
  text.erase(static_cast<size_t>(start), static_cast<size_t>(caret - start));
  return {std::move(text), start};
}

EditState EraseForward(const EditState& state) {
  const int caret = SnapToBoundary(state.text, state.caret);
  const int end = NextCharacterBoundary(state.text, caret);
  if (end == caret) return {state.text, caret};
  std::string text = state.text;
  text.erase(static_cast<size_t>(caret), static_cast<size_t>(end - caret));
  return {std::move(text), caret};
}

}  // namespace h4cn
