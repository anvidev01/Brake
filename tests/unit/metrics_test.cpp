#include <gtest/gtest.h>

#include <thread>

#include "util/metrics.h"

using namespace brake;

TEST(Histogram, BucketsAreMonotonicAndBoundTheValue) {
  int prev = -1;
  for (int64_t v : {0, 1, 15, 16, 17, 100, 1000, 123456, 99999999}) {
    int i = Histogram::index_of(v);
    EXPECT_GE(i, prev);
    prev = i;
    EXPECT_LE(Histogram::lower_bound_of(i), v);
    EXPECT_GT(Histogram::lower_bound_of(i) * 1.13 + 1, static_cast<double>(v));  // ~12% resolution
  }
}

TEST(Histogram, Quantiles) {
  Histogram h;
  for (int i = 1; i <= 1000; ++i) h.record(i * 1000);
  EXPECT_NEAR(static_cast<double>(h.quantile(0.5)), 500000.0, 500000.0 * 0.13);
  EXPECT_NEAR(static_cast<double>(h.quantile(0.99)), 990000.0, 990000.0 * 0.13);
  EXPECT_EQ(h.count(), 1000u);
  EXPECT_EQ(h.max(), 1000000);
}

TEST(Registry, ConcurrentCountersAndJson) {
  Registry r;
  std::vector<std::thread> ts;
  for (int t = 0; t < 4; ++t)
    ts.emplace_back([&] { for (int i = 0; i < 10000; ++i) { r.counter("c").inc(); r.histogram("h").record(i); } });
  for (auto& t : ts) t.join();
  EXPECT_EQ(r.counter("c").value(), 40000u);
  EXPECT_EQ(r.histogram("h").count(), 40000u);
  EXPECT_NE(r.to_json().find("\"c\":40000"), std::string::npos);
}
