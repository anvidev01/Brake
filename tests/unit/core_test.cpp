#include <gtest/gtest.h>

#include "core/admission.h"
#include "core/budget.h"
#include "core/retry_policy.h"
#include "core/safe_retry.h"

using namespace brake;
using namespace brake::core;

static AttemptResult resp(int status, bool shed = false) { return {OutcomeKind::Response, status, shed}; }
static AttemptResult kind(OutcomeKind k) { return {k, 0, false}; }

TEST(SafeRetry, IdempotentMethodsRetryOnRetryableFailures) {
  for (auto r : {kind(OutcomeKind::Timeout), kind(OutcomeKind::RecvFailed), kind(OutcomeKind::ConnectFailed),
                 resp(502), resp(503), resp(504)})
    EXPECT_TRUE(brake_retry_safe("GET", false, r));
  EXPECT_FALSE(brake_retry_safe("GET", false, resp(500)));
  EXPECT_FALSE(brake_retry_safe("GET", false, resp(404)));
}

TEST(SafeRetry, PostNeedsKeyUnlessProvablyNotExecuted) {
  EXPECT_FALSE(brake_retry_safe("POST", false, kind(OutcomeKind::Timeout)));
  EXPECT_FALSE(brake_retry_safe("POST", false, kind(OutcomeKind::RecvFailed)));
  EXPECT_FALSE(brake_retry_safe("POST", false, resp(502)));
  EXPECT_FALSE(brake_retry_safe("POST", false, resp(504)));
  EXPECT_TRUE(brake_retry_safe("POST", true, kind(OutcomeKind::Timeout)));
  EXPECT_TRUE(brake_retry_safe("POST", true, resp(503)));
  EXPECT_TRUE(brake_retry_safe("POST", false, kind(OutcomeKind::ConnectFailed)));
}

TEST(SafeRetry, ShedIsTerminalAtTheHop) {
  EXPECT_FALSE(brake_retry_safe("GET", false, resp(503, true)));
  EXPECT_FALSE(brake_retry_safe("POST", true, resp(503, true)));
}

TEST(RatioBudget, FloorPlusRatioAndWindowExpiry) {
  ManualClock clk;
  RatioBudget b(clk, 0.1, 10, 1.0);  // floor = 10 retries per 10 s window
  int got = 0;
  while (b.try_withdraw()) ++got;
  EXPECT_EQ(got, 10);
  for (int i = 0; i < 100; ++i) b.deposit();  // +10 more
  got = 0;
  while (b.try_withdraw()) ++got;
  EXPECT_EQ(got, 10);
  clk.advance_us(11'000'000);  // window passes; everything expires
  got = 0;
  while (b.try_withdraw()) ++got;
  EXPECT_EQ(got, 10);
}

TEST(RatioBudget, RetriesStayWithinRatioOfOriginalsAtVolume) {
  ManualClock clk;
  RatioBudget b(clk, 0.1, 10, 1.0);
  uint64_t orig = 0, retries = 0;
  for (int s = 0; s < 60; ++s) {
    for (int i = 0; i < 1000; ++i) {  // every request fails and wants a retry
      b.deposit(); ++orig;
      if (b.try_withdraw()) ++retries;
    }
    clk.advance_us(1'000'000);
  }
  EXPECT_LE(static_cast<double>(retries) / static_cast<double>(orig), 0.1 + 0.01 + 1.0 / 1000);
}

static std::unique_ptr<RetryPolicy> mk(const char* n, ManualClock& c, bool edge = false, RetryParams p = {}) {
  return make_policy(n, p, c, [] { return 0.5; }, edge);
}
static RetryCtx ctx(int attempts = 1, int budget = 2, int64_t remaining = 900000, const char* m = "GET") {
  RetryCtx c; c.method = m; c.attempts_made = attempts; c.budget_remaining = budget; c.remaining_us = remaining; return c;
}

TEST(Policies, B0NeverRetries) {
  ManualClock c; auto p = mk("b0", c);
  EXPECT_FALSE(p->on_failure(ctx(), kind(OutcomeKind::Timeout)).retry);
}

TEST(Policies, B1RetriesEverythingUpToMaxAttemptsIncludingPostAndShed) {
  ManualClock c; auto p = mk("b1", c);
  EXPECT_TRUE(p->on_failure(ctx(1, 0, 0, "POST"), kind(OutcomeKind::Timeout)).retry);  // ignores budget/deadline/safety
  EXPECT_TRUE(p->on_failure(ctx(2), resp(503, true)).retry);
  EXPECT_FALSE(p->on_failure(ctx(3), kind(OutcomeKind::Timeout)).retry);
  EXPECT_FALSE(p->on_failure(ctx(1), resp(404)).retry);
}

TEST(Policies, B2UsesFullJitterBackoffBoundedByCap) {
  ManualClock c;
  RetryParams rp;
  auto p = make_policy("b2", rp, c, [] { return 0.999; }, false);
  auto d = p->on_failure(ctx(1), kind(OutcomeKind::Timeout));
  ASSERT_TRUE(d.retry);
  EXPECT_LE(d.delay_us, rp.backoff_base_us);
  EXPECT_GT(d.delay_us, 0);
  auto p0 = make_policy("b2", rp, c, [] { return 0.0; }, false);
  EXPECT_EQ(p0->on_failure(ctx(1), kind(OutcomeKind::Timeout)).delay_us, 0);
}

TEST(Policies, B5OnlyEdgeRetries) {
  ManualClock c;
  EXPECT_TRUE(mk("b5", c, true)->on_failure(ctx(), kind(OutcomeKind::Timeout)).retry);
  EXPECT_FALSE(mk("b5", c, false)->on_failure(ctx(), kind(OutcomeKind::Timeout)).retry);
}

TEST(Policies, B3StopsRetryingWhenTokensDrainBelowHalf) {
  ManualClock c; auto p = mk("b3", c);
  EXPECT_TRUE(p->on_failure(ctx(), kind(OutcomeKind::Timeout)).retry);
  for (int i = 0; i < 5; ++i) p->on_attempt_result(kind(OutcomeKind::Timeout));  // 10 -> 5 (= max/2)
  EXPECT_FALSE(p->on_failure(ctx(), kind(OutcomeKind::Timeout)).retry);
  for (int i = 0; i < 20; ++i) p->on_attempt_result(resp(200));  // +0.1 each => +2
  EXPECT_TRUE(p->on_failure(ctx(), kind(OutcomeKind::Timeout)).retry);
}

TEST(Policies, B4RejectsMoreWhenAcceptsCollapse) {
  ManualClock c;
  RetryParams rp;
  int calls = 0;
  auto p = make_policy("b4", rp, c, [&] { return (++calls % 2) ? 0.3 : 0.3; }, false);
  for (int i = 0; i < 200; ++i) { EXPECT_TRUE(p->allow_attempt() || true); p->on_attempt_result(resp(200)); }
  EXPECT_TRUE(p->allow_attempt());  // healthy: p = 0
  for (int i = 0; i < 500; ++i) { p->allow_attempt(); p->on_attempt_result(kind(OutcomeKind::Timeout)); }
  int rejected = 0;
  for (int i = 0; i < 100; ++i) rejected += !p->allow_attempt();
  EXPECT_GT(rejected, 20);
}

TEST(Policies, K1UsesOnlyRequestBudget) {
  ManualClock c; auto p = mk("k1", c);
  auto d = p->on_failure(ctx(1, 1), kind(OutcomeKind::Timeout));
  EXPECT_TRUE(d.retry); EXPECT_TRUE(d.spend_request_unit);
  d = p->on_failure(ctx(2, 0), kind(OutcomeKind::Timeout));
  EXPECT_FALSE(d.retry); EXPECT_EQ(d.deny, DenyReason::RequestBudget);
}

TEST(Policies, K2UsesOnlyServiceBudgetAndDoesNotSpendUnits) {
  ManualClock c; auto p = mk("k2", c);
  int allowed = 0;
  for (int i = 0; i < 50; ++i) { auto d = p->on_failure(ctx(1, 0), kind(OutcomeKind::Timeout)); allowed += d.retry; EXPECT_FALSE(d.spend_request_unit); }
  EXPECT_EQ(allowed, 10);  // floor only; no deposits
}

TEST(Policies, K3RequiresBothAndNeverConsumesTokenOnOtherDenials) {
  ManualClock c; auto p = mk("k3", c);
  for (int i = 0; i < 50; ++i) EXPECT_FALSE(p->on_failure(ctx(1, 0), kind(OutcomeKind::Timeout)).retry);  // no unit
  int allowed = 0;
  for (int i = 0; i < 50; ++i) allowed += p->on_failure(ctx(1, 2), kind(OutcomeKind::Timeout)).retry;
  EXPECT_EQ(allowed, 10);  // tokens intact: the 50 denials above consumed none
}

TEST(Policies, BrakeRespectsDeadlineSafetyAndShed) {
  ManualClock c; auto p = mk("k3", c);
  auto d = p->on_failure(ctx(1, 2, 5000), kind(OutcomeKind::Timeout));
  EXPECT_EQ(d.deny, DenyReason::Deadline);
  d = p->on_failure(ctx(1, 2, 900000, "POST"), kind(OutcomeKind::Timeout));
  EXPECT_EQ(d.deny, DenyReason::Unsafe);
  d = p->on_failure(ctx(1, 2), resp(503, true));
  EXPECT_FALSE(d.retry);
  d = p->on_failure(ctx(1, 2), resp(500));
  EXPECT_FALSE(d.retry);
}

TEST(Policies, UnknownNameIsNull) {
  ManualClock c;
  EXPECT_EQ(mk("zz", c), nullptr);
}

// ---- admission ----
static Item item(uint64_t id, int64_t deadline) { Item i; i.id = id; i.deadline_abs_us = deadline; return i; }

TEST(Admission, RunsImmediatelyUpToCapacityThenQueuesThenSheds) {
  AdmissionConfig c; c.max_inflight = 2; c.queue_cap = 2; c.deadline_aware = false;
  Admission a(c);
  EXPECT_EQ(a.on_arrival(0, item(1, 1'000'000)).verdict, Verdict::RunNow);
  EXPECT_EQ(a.on_arrival(0, item(2, 1'000'000)).verdict, Verdict::RunNow);
  EXPECT_EQ(a.on_arrival(0, item(3, 1'000'000)).verdict, Verdict::Queued);
  EXPECT_EQ(a.on_arrival(0, item(4, 1'000'000)).verdict, Verdict::Queued);
  EXPECT_EQ(a.on_arrival(0, item(5, 1'000'000)).verdict, Verdict::ShedQueueFull);
  EXPECT_EQ(a.queue_len(), 2u);
}

TEST(Admission, ExpiredItemsAreDroppedNotProcessed) {
  AdmissionConfig c; c.max_inflight = 1; c.queue_cap = 8; c.deadline_aware = false;
  Admission a(c);
  a.on_arrival(0, item(1, 10'000'000));
  a.on_arrival(0, item(2, 100));        // will expire while waiting
  a.on_arrival(0, item(3, 10'000'000));
  a.on_complete(1000);
  std::vector<Item> expired;
  auto next = a.pop_runnable(5000, expired);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->id, 3u);
  ASSERT_EQ(expired.size(), 1u);
  EXPECT_EQ(expired[0].id, 2u);
}

TEST(Admission, AlreadyExpiredOnArrivalIsShedEvenInShadowMode) {
  AdmissionConfig c; c.shadow = true;
  Admission a(c);
  EXPECT_EQ(a.on_arrival(1000, item(1, 1000)).verdict, Verdict::ShedDeadline);
}

TEST(Admission, DeadlineAwareRejectsWhenEstimateExceedsRemaining) {
  AdmissionConfig c; c.max_inflight = 1; c.queue_cap = 100; c.deadline_aware = true;
  Admission a(c);
  a.on_arrival(0, item(1, 10'000'000));
  a.on_complete(50'000);                     // est service = 50 ms
  a.on_arrival(0, item(2, 10'000'000));      // runs (inflight 1)
  for (uint64_t i = 3; i < 13; ++i) a.on_arrival(0, item(i, 10'000'000));  // queue builds
  auto r = a.on_arrival(0, item(99, 200'000));  // only 200 ms left, predicted wait ~ 10.5*50ms
  EXPECT_EQ(r.verdict, Verdict::ShedDeadline);
  EXPECT_TRUE(r.would_reject_deadline);
}

TEST(Admission, ShadowModeAdmitsButFlags) {
  AdmissionConfig c; c.max_inflight = 1; c.queue_cap = 100; c.shadow = true;
  Admission a(c);
  a.on_arrival(0, item(1, 10'000'000));
  a.on_complete(50'000);
  a.on_arrival(0, item(2, 10'000'000));
  for (uint64_t i = 3; i < 13; ++i) a.on_arrival(0, item(i, 10'000'000));
  auto r = a.on_arrival(0, item(99, 200'000));
  EXPECT_EQ(r.verdict, Verdict::Queued);
  EXPECT_TRUE(r.would_reject_deadline);
}

TEST(Admission, AdaptiveLifoServesNewestWhenQueueDelayHigh) {
  AdmissionConfig c; c.max_inflight = 1; c.queue_cap = 100; c.sched = Sched::AdaptiveLifo;
  c.deadline_aware = false; c.lifo_threshold_us = 1000; c.alpha = 1.0;
  Admission a(c);
  a.on_arrival(0, item(1, 100'000'000));   // runs
  for (uint64_t i = 2; i <= 4; ++i) a.on_arrival(0, item(i, 100'000'000));
  a.on_complete(1000);
  std::vector<Item> ex;
  EXPECT_FALSE(a.lifo_active());
  auto n1 = a.pop_runnable(50'000, ex);  // low observed delay so far: FIFO
  ASSERT_TRUE(n1); EXPECT_EQ(n1->id, 2u);
  EXPECT_TRUE(a.lifo_active());          // it waited 50 ms > threshold
  a.on_complete(1000);
  auto n2 = a.pop_runnable(50'000, ex);  // now newest first
  ASSERT_TRUE(n2); EXPECT_EQ(n2->id, 4u);
}
