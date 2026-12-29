// Host tests for the pure GBK-aware edit model used by the input hook.
#include <string>

#include "../text_edit_model.h"
#include "test_check.h"

namespace {

const std::string kZhongWen = "\xd6\xd0\xce\xc4";  // 中文

void TestCharacterBoundaries() {
  CHECK(h4cn::PreviousCharacterBoundary("abc", 2) == 1);
  CHECK(h4cn::PreviousCharacterBoundary("abc", 0) == 0);
  CHECK(h4cn::PreviousCharacterBoundary("abc", 99) == 2);
  CHECK(h4cn::NextCharacterBoundary("abc", 1) == 2);
  CHECK(h4cn::NextCharacterBoundary("abc", 3) == 3);

  CHECK(h4cn::PreviousCharacterBoundary(kZhongWen, 2) == 0);
  CHECK(h4cn::PreviousCharacterBoundary(kZhongWen, 3) == 0);
  CHECK(h4cn::NextCharacterBoundary(kZhongWen, 2) == 4);
  CHECK(h4cn::PreviousCharacterBoundary(kZhongWen, 1) == 0);
}

void TestInsertAtCaret() {
  h4cn::EditState state{"ab", 1};
  const h4cn::EditState inserted = h4cn::InsertAtCaret(state, "X");
  CHECK(inserted.text == "aXb");
  CHECK(inserted.caret == 2);

  // A caret that points into a GBK pair snaps back to the pair's start.
  h4cn::EditState chinese{kZhongWen, 3};
  const h4cn::EditState middle = h4cn::InsertAtCaret(chinese, "\xd3\xa2");
  CHECK(middle.text == "\xd6\xd0\xd3\xa2\xce\xc4");  // 中英? keep raw bytes
  CHECK(middle.caret == 4);

  h4cn::EditState inside{kZhongWen, 1};
  const h4cn::EditState snapped = h4cn::InsertAtCaret(inside, "!");
  CHECK(snapped.text == std::string("!") + kZhongWen);
  CHECK(snapped.caret == 1);
}

void TestEraseCharacters() {
  h4cn::EditState chinese{kZhongWen, 4};
  const h4cn::EditState back = h4cn::EraseBackward(chinese);
  CHECK(back.text == "\xd6\xd0");
  CHECK(back.caret == 2);

  const h4cn::EditState start{kZhongWen, 0};
  const h4cn::EditState no_back = h4cn::EraseBackward(start);
  CHECK(no_back.text == kZhongWen && no_back.caret == 0);

  h4cn::EditState at_first{kZhongWen, 0};
  const h4cn::EditState forward = h4cn::EraseForward(at_first);
  CHECK(forward.text == "\xce\xc4");
  CHECK(forward.caret == 0);

  const h4cn::EditState end{kZhongWen, 4};
  const h4cn::EditState no_forward = h4cn::EraseForward(end);
  CHECK(no_forward.text == kZhongWen && no_forward.caret == 4);
}

}  // namespace

int main() {
  try {
    TestCharacterBoundaries();
    TestInsertAtCaret();
    TestEraseCharacters();
  } catch (...) {
    std::printf("text_edit_tests: unexpected exception escaped a test\n");
    return 2;
  }
  return testcheck::Finish("text_edit_tests");
}
