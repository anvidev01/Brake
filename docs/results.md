# Results (macOS dev-only; read the limits first)

**Environment**: MacBook Air M4, macOS 15.8, native processes, PostgreSQL 16 in Docker, loopback, no CPU limits, kqueue. **Not Linux, not EC2.** Environment records are embedded in each `result.json`. Testbed workload, not production traffic.

**Scope actually completed**: the full 10-strategy head-to-head with 4-5 runs per cell on one scenario. Everything else is single-run or not run (see "Not completed"). Nothing below is a statistical claim beyond what the counts allow.

## 1. Head-to-head, latency spike at the bottom tier (`results/m6/head_to_head/`)
Scenario: 4 tiers, 1200 rps open-loop, 1 s deadline, +150 ms at the bottom tier for 6 s (healthy capacity about 1600 rps). Stuck = goodput below 80% of pre-fault for 60 s after the trigger is removed. Cells show median [min-max]; "never" = no recovery within the 75 s observed after the trigger. Runs: 5 per strategy except K3 and K4 (4 each; a fifth run of each was lost to laptop sleep, see `docs/benchmarking.md`).

| strategy | runs | stuck runs | recovery s | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b0 | 5 | 5/5 | 65, never, never, never, never | 0.157 [0.156-0.261] | 0.00 [0.00-0.00] | 1.00 [1.00-1.00] | 209 [24-281] | 253 [42-300] |
| b1 | 5 | 5/5 | never x5 | 0.156 [0.156-0.159] | 0.00 [0.00-0.00] | 1.44 [1.44-1.45] | 24 [22-252] | 35 [25-262] |
| b2 | 5 | 5/5 | never x5 | 0.156 [0.156-0.158] | 0.00 [0.00-0.00] | 1.44 [1.44-1.46] | 22 [22-243] | 25 [23-251] |
| b3 | 5 | 5/5 | never x5 | 0.158 [0.156-0.165] | 0.00 [0.00-0.00] | 1.00 [1.00-1.00] | 200 [22-293] | 281 [31-300] |
| b4 | 5 | 5/5 | never x5 | 0.156 [0.156-0.158] | 0.00 [0.00-0.00] | 0.87 [0.87-0.87] | 24 [22-228] | 27 [25-242] |
| b5 | 5 | 5/5 | never x5 | 0.156 [0.156-0.158] | 0.00 [0.00-0.00] | 1.42 [1.41-1.42] | 24 [22-214] | 35 [24-220] |
| k1 | 5 | 5/5 | never x5 | 0.156 [0.156-0.157] | 0.00 [0.00-0.00] | 1.00 [1.00-1.01] | 191 [22-282] | 221 [24-290] |
| k2 | 5 | 5/5 | never x5 | 0.157 [0.156-0.185] | 0.00 [0.00-0.00] | 1.00 [0.99-1.00] | 230 [22-285] | 279 [23-299] |
| k3 | 4 | 4/4 | never x4 | 0.156 [0.156-0.157] | 0.00 [0.00-0.00] | 1.00 [0.99-1.00] | 23 [22-221] | 108 [27-269] |
| k4 | 4 | 0/4 | 0, 0, 1, 1 | 0.930 [0.919-0.937] | 0.99 [0.97-1.00] | 1.01 [1.01-1.01] | 103 [24-187] | 138 [65-239] |

How to read it. For stuck strategies the goodput fraction (about 0.156) is just the 15 s of healthy traffic before the fault out of 96 s, and the latency columns describe only the few requests that succeeded (mostly before the fault), so the latency of stuck runs is not meaningful. Attempts/request is calls sent by all sidecars per original request over the whole run (B4 is below 1 because it rejects locally).

What the data supports:
1. In this testbed, **every baseline (B0-B5) and every budget-only Brake variant (K1-K3) stayed stuck; K4 recovered within about 1 s in all 4 runs.**
2. **Retries were not the sustaining mechanism here.** B0 (no retries) is stuck as well, and K1-K3 changed nothing relative to B0 (attempts/request is already about 1.0 under the budgets). Naive retries (B1, B2, B5) raised attempts/request to about 1.4 but the outcome was the same. The failure is sustained by unbounded, deadline-blind queued work (requests whose callers already gave up keep consuming capacity).
3. K4 differs from K3 by admission control (bounded queue, deadline-aware shedding, drop-expired-on-dequeue). **The recovery is therefore attributable to admission control and queue bounding, not to the retry budgets.** The control that would separate "admission alone" from "admission plus budgets" (B0 or B1 with admission on, `b0_adm`/`b1_adm` in `bench/matrix.py`) was **not run** (see below), so the contribution of the budgets in combination with admission is **unmeasured**.
4. The baselines are retry strategies only (as the spec defines them); they have no admission control. The head-to-head is therefore not like-for-like on queue handling.

## 2. Other evidence (single runs unless stated)
- **M3 reproduction** (`docs/m3-reproduction.md`, `results/m3/`): in-app naive retries stuck at 1200 rps / 6 s (recovery 79 s); no-retry control recovered at 51 s; at a longer trigger the no-retry control was stuck too.
- **Healthy-path overhead** (`results/m4/overhead.json`, 3 alternating rounds, 500 rps, 4 tiers): median added mean latency vs no sidecars: B0 sidecar +0.75 ms, K3 +0.78 ms, K4 +0.76 ms over the whole chain (8 proxy traversals, roughly 0.09 ms each, derived). Sidecar RSS about 2.1-2.5 MB; `ps %cpu` about 5% per sidecar at 500 rps (coarse, decayed average).
- **Scheduling variants on K4** (single run each, `results/m5/scheduling_single_run.md`): FIFO without deadline-awareness, adaptive LIFO, adaptive LIFO + deadline-aware all recovered; p99.9 of successful requests was lowest for FIFO (51 ms vs 175-191 ms for adaptive LIFO variants) in these single runs. No conclusion on which is better.
- **False-reject rate** (single shadow run, `results/m5/scheduling_single_run/k4_shadow_r1`): 16 of 968 requests the estimator would have rejected still met their deadline (1.7%). Measured only in shadow mode.
- **Capacity loss at a middle tier and load burst** (single runs, `results/m5/capacity_loss_single_run`, `burst_single_run`): B1 stuck, K4 recovered in both.
- **Correctness tests**: 56 tests (unit, property, 18 integration) pass on debug, ASan+UBSan and TSan; parser fuzzed 300 s / 48.3M executions without a crash; TSan run of tier + loadgen clean (short).

## 3. Not completed (and why)
Laptop suspension (macOS maintenance sleep on battery; `caffeinate` cannot prevent it) invalidated runs repeatedly late in the evaluation; the matrix runner discards and retries such runs, but progress stopped. These planned items have **no valid data**:
- **Duplicate-execution (idempotency) measurement under load.** The first attempt exposed a testbed bug (fixed: the counter update slept inside a row lock) and no valid run followed. The mechanism is covered by tests only (`test_naive_b1_retries_post_without_key`, `test_post_without_key_not_retried_with_key_retried`): B1 retries an unkeyed POST, Brake does not unless the request provably did not execute or carries an `Idempotency-Key`. Note Brake has no dedup store (rejected in the spec), so a keyed retry of a non-idempotent operation can still execute twice by design.
- **Admission-without-budgets controls** (`b0_adm`, `b1_adm`).
- **5-run versions** of capacity-loss, burst, scheduling and shadow experiments, and the **depth sweep (2-5 tiers)**.
- Linux/epoll/EC2 (never possible in this environment).
Remaining work is scripted and resumable: `bench/run_m6.sh` (run on AC power, lid open, awake).
