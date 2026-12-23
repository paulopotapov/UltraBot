#include "ubos/text.hpp"

#include <gtest/gtest.h>

namespace ubos {
namespace {

TEST(CleanText, KeepsValidTextAndReplacesTheRest) {
  const std::string valid = "ok \t\n 23 \xC2\xB0""C \xE2\x82\xAC \xF0\x9F\xA4\x96";
  EXPECT_EQ(clean_text(valid), valid);
  EXPECT_EQ(clean_text(""), "");
  EXPECT_EQ(clean_text("a\xFFz"), "a?z");
  EXPECT_EQ(clean_text(std::string("a\0z", 3)), "a?z");
  EXPECT_EQ(clean_text("\xB0"), "?");               // continuation byte alone
  EXPECT_EQ(clean_text("\xE2\x82"), "??");          // ends in the middle
  EXPECT_EQ(clean_text("\xC0\x80"), "??");          // overlong
  EXPECT_EQ(clean_text("\xE0\x80\x80"), "???");     // overlong
  EXPECT_EQ(clean_text("\xED\xA0\x80"), "???");     // surrogate
  EXPECT_EQ(clean_text("\xF4\x90\x80\x80"), "????");  // above U+10FFFF
  EXPECT_EQ(clean_text("\xC3("), "?(");
}

TEST(CleanText, NeverCutsInsideACharacter) {
  EXPECT_EQ(clean_text("abc", 2), "ab");
  EXPECT_EQ(clean_text("abc", 0), "");
  EXPECT_EQ(clean_text("a\xE2\x82\xAC", 4), "a\xE2\x82\xAC");
  EXPECT_EQ(clean_text("a\xE2\x82\xAC", 3), "a");
}

}  // namespace
}  // namespace ubos
