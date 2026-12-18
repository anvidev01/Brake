#include "prop.h"
#include "proto/codec.h"

using namespace brake;
using namespace brake::proto;

// Invariant 4.5: for ANY header content, decode never fails, never exceeds caps, and malformed
// input yields budget 0 + default deadline.
BRAKE_PROPERTY(CodecProp, DecodeTotalAndBounded, 20000, g) {
  CodecConfig c;
  http::Message m;
  auto maybe_add = [&](const char* name) {
    int copies = static_cast<int>(g.u(0, 2));
    for (int i = 0; i < copies; ++i)
      m.add(name, g.coin() ? std::to_string(g.u(0, 100000000000ULL)) : g.junk(12));
  };
  maybe_add(kHdrRetries);
  maybe_add(kHdrDeadline);
  BrakeContext b = decode(m, c);
  EXPECT_GE(b.retries, 0);
  EXPECT_LE(b.retries, c.max_retries);
  EXPECT_GE(b.deadline_ms, 0);
  EXPECT_LE(b.deadline_ms, c.max_deadline_ms);
  if (!b.well_formed) {
    EXPECT_EQ(b.retries, 0);
    EXPECT_EQ(b.deadline_ms, c.default_deadline_ms);
  }
}

// Monotonicity: the budget handed downstream can never exceed what arrived or the local cap.
BRAKE_PROPERTY(CodecProp, OutgoingMonotonic, 20000, g) {
  int in = static_cast<int>(g.u(0, 10)), cap = static_cast<int>(g.u(0, 10)), spent = static_cast<int>(g.u(0, 10));
  int out = outgoing_retries(in, cap, spent);
  EXPECT_LE(out, in);
  EXPECT_LE(out, cap);
  EXPECT_GE(out, 0);
}

// Round trip: what encode writes, decode reads back (within caps).
BRAKE_PROPERTY(CodecProp, EncodeDecodeRoundTrip, 5000, g) {
  CodecConfig c;
  http::Message m;
  int r = static_cast<int>(g.u(0, static_cast<uint64_t>(c.max_retries)));
  int64_t d = static_cast<int64_t>(g.u(0, static_cast<uint64_t>(c.max_deadline_ms)));
  encode(m, r, d);
  auto b = decode(m, c);
  EXPECT_TRUE(b.well_formed);
  EXPECT_EQ(b.retries, r);
  EXPECT_EQ(b.deadline_ms, d);
}
