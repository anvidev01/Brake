#include "core/admission.h"
#include "core/retry_policy.h"
#include "prop.h"
#include "proto/codec.h"

using namespace brake;
using namespace brake::core;

// Invariant 4.2: the first attempt is never gated by the retry budget. allow_attempt() must be
// true for every Brake policy regardless of any prior state, and admission never reads budgets.
BRAKE_PROPERTY(CoreProp, FirstAttemptNeverBlockedByBudget, 3000, g) {
  ManualClock clk;
  for (const char* n : {"k1", "k2", "k3", "k4"}) {
    auto p = make_policy(n, {}, clk, [&] { return 0.5; }, false);
    // Exhaust whatever budget exists with arbitrary failures.
    int fails = static_cast<int>(g.u(0, 200));
    for (int i = 0; i < fails; ++i) {
      RetryCtx c; c.method = "GET"; c.attempts_made = 1; c.budget_remaining = static_cast<int>(g.u(0, 3));
      c.remaining_us = 900000;
      p->on_original_request();
      p->on_failure(c, AttemptResult{OutcomeKind::Timeout, 0, false});
    }
    EXPECT_TRUE(p->allow_attempt()) << n;
  }
}

// A retry is only ever allowed when every Brake condition holds simultaneously.
BRAKE_PROPERTY(CoreProp, BrakeRetryImpliesAllConditions, 20000, g) {
  ManualClock clk;
  const char* names[] = {"k1", "k2", "k3"};
  auto name = names[g.u(0, 2)];
  auto p = make_policy(name, {}, clk, [&] { return 0.5; }, false);
  RetryCtx c;
  static const char* methods[] = {"GET", "POST", "PUT", "PATCH", "DELETE"};
  c.method = methods[g.u(0, 4)];
  c.has_idempotency_key = g.coin();
  c.attempts_made = 1;
  c.budget_remaining = static_cast<int>(g.u(0, 4));
  c.remaining_us = static_cast<int64_t>(g.u(0, 2'000'000));
  AttemptResult r;
  r.kind = static_cast<OutcomeKind>(g.u(0, 4));
  r.status = static_cast<int>(g.u(200, 599));
  r.shed = g.coin(0.2);
  if (r.kind != OutcomeKind::Response) { r.status = 0; r.shed = false; }
  Decision d = p->on_failure(c, r);
  if (d.retry) {
    EXPECT_TRUE(brake_retry_safe(c.method, c.has_idempotency_key, r));
    EXPECT_FALSE(r.shed);
    EXPECT_GE(c.remaining_us, RetryParams{}.min_attempt_us);
    if (std::string(name) != "k2") EXPECT_GT(c.budget_remaining, 0);
  }
}

// Per-request budget never grows along a path: simulate a chain with arbitrary retry spending.
BRAKE_PROPERTY(CoreProp, BudgetNeverIncreasesAlongPath, 20000, g) {
  int budget = static_cast<int>(g.u(0, 10));
  int cap = static_cast<int>(g.u(0, 6));
  int prev = proto::outgoing_retries(budget, cap, 0);
  for (int hop = 0; hop < 6; ++hop) {
    int spent = static_cast<int>(g.u(0, 3));
    int next = proto::outgoing_retries(prev, cap, spent);
    EXPECT_LE(next, prev);
    prev = next;
  }
}

// Admission invariants under arbitrary event sequences: queue bound, no expired item ever
// returned as runnable, inflight never exceeds capacity.
BRAKE_PROPERTY(CoreProp, AdmissionInvariants, 300, g) {
  AdmissionConfig c;
  c.max_inflight = static_cast<int>(g.u(1, 6));
  c.queue_cap = g.u(1, 20);
  c.sched = g.coin() ? Sched::Fifo : Sched::AdaptiveLifo;
  c.deadline_aware = g.coin();
  c.lifo_threshold_us = 100;
  Admission a(c);
  int64_t now = 0;
  uint64_t id = 0;
  int running = 0;
  for (int step = 0; step < 400; ++step) {
    now += static_cast<int64_t>(g.u(0, 3000));
    switch (g.u(0, 2)) {
      case 0: {
        Item it; it.id = ++id; it.deadline_abs_us = now + static_cast<int64_t>(g.u(0, 50000));
        auto r = a.on_arrival(now, it);
        if (r.verdict == Verdict::RunNow) ++running;
        break;
      }
      case 1:
        if (running > 0) { a.on_complete(static_cast<int64_t>(g.u(100, 20000))); --running; }
        break;
      default: {
        std::vector<Item> ex;
        auto n = a.pop_runnable(now, ex);
        for (auto& e : ex) EXPECT_LE(e.deadline_abs_us, now);
        if (n) { EXPECT_GT(n->deadline_abs_us, now); ++running; }
      }
    }
    EXPECT_LE(a.queue_len(), c.queue_cap);
    EXPECT_LE(a.inflight(), c.max_inflight);
    EXPECT_EQ(a.inflight(), running);
  }
}
