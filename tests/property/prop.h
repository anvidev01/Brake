#pragma once
// Tiny seeded property-test harness. On failure the seed and iteration are in the gtest message.
#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string>

namespace brake::prop {

inline uint64_t seed_from_env() {
  if (const char* s = std::getenv("BRAKE_PROP_SEED")) return std::strtoull(s, nullptr, 10);
  return 0xB4A4E5EEDULL;
}

struct Gen {
  std::mt19937_64 rng;
  explicit Gen(uint64_t s) : rng(s) {}
  uint64_t u(uint64_t lo, uint64_t hi) { return std::uniform_int_distribution<uint64_t>(lo, hi)(rng); }
  bool coin(double p = 0.5) { return std::uniform_real_distribution<double>(0, 1)(rng) < p; }
  std::string junk(size_t max_len) {
    static const char kAlpha[] = "0123456789-+ \t,;:.xXaAeE\r\n\"\\\x01\xff";
    size_t n = u(0, max_len);
    std::string s;
    for (size_t i = 0; i < n; ++i) s += kAlpha[u(0, sizeof kAlpha - 2)];
    return s;
  }
};

}  // namespace brake::prop

#define BRAKE_PROPERTY(suite, name, iters, gen)                                              \
  static void suite##_##name##_body(brake::prop::Gen&, int);                                 \
  TEST(suite, name) {                                                                        \
    uint64_t seed = brake::prop::seed_from_env();                                            \
    brake::prop::Gen gen(seed);                                                              \
    for (int it = 0; it < (iters); ++it) {                                                   \
      SCOPED_TRACE("seed=" + std::to_string(seed) + " iter=" + std::to_string(it));          \
      suite##_##name##_body(gen, it);                                                        \
      if (::testing::Test::HasFatalFailure()) return;                                        \
    }                                                                                        \
  }                                                                                          \
  static void suite##_##name##_body(brake::prop::Gen& gen, int)
