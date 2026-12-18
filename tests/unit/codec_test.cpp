#include <gtest/gtest.h>

#include "proto/codec.h"

using namespace brake;
using namespace brake::proto;

static http::Message with(std::initializer_list<std::pair<const char*, const char*>> hs) {
  http::Message m;
  for (auto& [k, v] : hs) m.add(k, v);
  return m;
}

TEST(Codec, ValidHeaders) {
  CodecConfig c;
  auto b = decode(with({{kHdrRetries, "2"}, {kHdrDeadline, "750"}}), c);
  EXPECT_TRUE(b.well_formed);
  EXPECT_EQ(b.retries, 2);
  EXPECT_EQ(b.deadline_ms, 750);
}

TEST(Codec, MalformedYieldsZeroBudgetAndDefaultDeadline) {
  CodecConfig c;
  for (auto bad : {"-1", "abc", "", " 1", "1 ", "0x10", "1e3", "9999999999", "+2", "1,2"}) {
    auto b = decode(with({{kHdrRetries, bad}, {kHdrDeadline, "500"}}), c);
    EXPECT_FALSE(b.well_formed) << bad;
    EXPECT_EQ(b.retries, 0) << bad;
    EXPECT_EQ(b.deadline_ms, c.default_deadline_ms) << bad;
  }
}

TEST(Codec, MissingOrDuplicateIsMalformed) {
  CodecConfig c;
  EXPECT_FALSE(decode(with({}), c).well_formed);
  EXPECT_FALSE(decode(with({{kHdrRetries, "1"}}), c).well_formed);
  auto d = decode(with({{kHdrRetries, "1"}, {kHdrRetries, "2"}, {kHdrDeadline, "5"}}), c);
  EXPECT_FALSE(d.well_formed);
  EXPECT_EQ(d.retries, 0);
}

TEST(Codec, ClampsToLocalCaps) {
  CodecConfig c;
  auto b = decode(with({{kHdrRetries, "999"}, {kHdrDeadline, "999999"}}), c);
  EXPECT_EQ(b.retries, c.max_retries);
  EXPECT_EQ(b.deadline_ms, c.max_deadline_ms);
}

TEST(Codec, EdgeStripsClientValuesAndMints) {
  CodecConfig c;
  auto m = with({{kHdrRetries, "99"}, {kHdrRetries, "98"}, {kHdrDeadline, "1"}, {kHdrExecuted, "no"},
                 {kHdrIdemKey, "k1"}});
  strip_and_mint(m, c);
  EXPECT_EQ(m.count(kHdrRetries), 1);
  EXPECT_EQ(*m.find(kHdrRetries), "2");
  EXPECT_EQ(*m.find(kHdrDeadline), "1000");
  EXPECT_EQ(m.find(kHdrExecuted), nullptr);
  EXPECT_EQ(*m.find(kHdrIdemKey), "k1");  // idempotency key passes through
}

TEST(Codec, OutgoingNeverExceedsIncomingOrCap) {
  EXPECT_EQ(outgoing_retries(2, 4, 0), 2);
  EXPECT_EQ(outgoing_retries(2, 4, 1), 1);
  EXPECT_EQ(outgoing_retries(5, 3, 0), 3);
  EXPECT_EQ(outgoing_retries(0, 3, 2), 0);
}
