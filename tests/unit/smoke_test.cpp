#include <gtest/gtest.h>

// M0 smoke test: proves the toolchain, C++20 and GoogleTest wiring work.
TEST(Smoke, Cpp20Available) {
  static_assert(__cplusplus >= 202002L);
  EXPECT_EQ(1 + 1, 2);
}
