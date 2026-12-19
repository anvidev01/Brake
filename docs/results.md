# Results (macOS dev-only; read the limits first)

**Environment**: MacBook Air M4, macOS 15.8, native processes, PostgreSQL 16 in Docker, loopback, no CPU limits, kqueue. **Not Linux, not EC2.** The environment (hardware, OS, compiler, git SHA, dirty flag) is embedded in every `result.json`. Synthetic testbed, not production traffic. Raw runs and tables are in `results/m6/` (`<experiment>.md` next to each directory). Cells show median [min-max]; "never" means no recovery within the 75 s observed after the trigger was removed. **Stuck** = goodput below 80% of pre-fault for 60 s after trigger removal.

Scenario defaults: 4 tiers, 1200 rps open-loop, 1 s deadline, +150 ms at the bottom tier for 6 s (healthy bottom capacity about 1600 rps). Runs that overlapped a laptop sleep were discarded and rerun.

## 1. Head-to-head, latency spike (`results/m6/head_to_head`, 5 runs each)
| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b0 | 5 | 5/5 | 65, never, never, never, never | 0.157 [0.156-0.261] | 0.00 [0.00-0.00] | 1.00 [1.00-1.00] | 209 [24-281] | 253 [42-300] |
| b1 | 5 | 5/5 | never, never, never, never, never | 0.156 [0.156-0.159] | 0.00 [0.00-0.00] | 1.44 [1.44-1.45] | 24 [22-252] | 35 [25-262] |
| b2 | 5 | 5/5 | never, never, never, never, never | 0.156 [0.156-0.158] | 0.00 [0.00-0.00] | 1.44 [1.44-1.46] | 22 [22-243] | 25 [23-251] |
| b3 | 5 | 5/5 | never, never, never, never, never | 0.158 [0.156-0.165] | 0.00 [0.00-0.00] | 1.00 [1.00-1.00] | 200 [22-293] | 281 [31-300] |
| b4 | 5 | 5/5 | never, never, never, never, never | 0.156 [0.156-0.158] | 0.00 [0.00-0.00] | 0.87 [0.87-0.87] | 24 [22-228] | 27 [25-242] |
| b5 | 5 | 5/5 | never, never, never, never, never | 0.156 [0.156-0.158] | 0.00 [0.00-0.00] | 1.42 [1.41-1.42] | 24 [22-214] | 35 [24-220] |
| k1 | 5 | 5/5 | never, never, never, never, never | 0.156 [0.156-0.157] | 0.00 [0.00-0.00] | 1.00 [1.00-1.01] | 191 [22-282] | 221 [24-290] |
| k2 | 5 | 5/5 | never, never, never, never, never | 0.157 [0.156-0.185] | 0.00 [0.00-0.00] | 1.00 [0.99-1.00] | 230 [22-285] | 279 [23-299] |
| k3 | 5 | 5/5 | never, never, never, never, never | 0.156 [0.156-0.157] | 0.00 [0.00-0.00] | 1.00 [0.99-1.00] | 24 [22-221] | 40 [27-269] |
| k4 | 5 | 0/5 | 0, 0, 1, 1, 0 | 0.937 [0.919-0.937] | 1.00 [0.97-1.00] | 1.01 [1.01-1.01] | 40 [24-187] | 67 [65-239] |

For stuck strategies, "goodput during+after" (about 0.156) is just the 15 s of healthy traffic out of 96 s, and the latency columns describe only the few requests that succeeded, so they say nothing about stuck runs. "Attempts/request" is attempts sent by all sidecars divided by requests entering those sidecars, a per-hop average, not bottom-tier calls per user request (B4 is below 1 because it rejects locally).

**Findings.** (1) B0-B5 and K1-K3 were stuck in 5/5 runs each (one B0 run recovered at 65 s, still over the 60 s bar); K4 was stuck in 0/5 and recovered within 0-1 s. (2) Retries were not the sustaining mechanism here: B0 (no retries) is stuck, and K1-K3 behave like B0 (attempts/request about 1.0). (3) The B baselines have no admission control, so this table alone cannot attribute K4's win; see section 2.

## 2. Control: admission control without Brake's budgets (`results/m6/controls`, 3 runs each)
| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b0_adm | 3 | 0/3 | 0, 0, 0 | 0.937 [0.937-0.937] | 1.00 [1.00-1.00] | 1.00 [1.00-1.00] | 54 [48-86] | 74 [72-97] |
| b1_adm | 3 | 0/3 | 0, 0, 0 | 0.937 [0.937-0.937] | 1.00 [1.00-1.00] | 1.28 [1.28-1.28] | 89 [66-90] | 137 [134-142] |

Admission control **alone** (B0 or B1 plus the same bounded queue and deadline-aware shedding) ends the failure in 3/3 runs. So in this testbed **the recovery comes from admission control, not from the retry budgets.** What the budgets add: with B1 plus admission, retries still add load (1.28 attempts/request vs 1.01 for K4) and p99.9 of successful requests was higher (137 ms vs 67 ms for K4 in the head-to-head); recovery was equally fast. That is evidence the budgets reduce retry volume, not that they are needed for recovery here.

## 3. Other scenarios (3 runs each)
**Capacity loss at a middle tier** (`results/m6/capacity_loss`):
| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1_adm | 3 | 0/3 | 0, 0, 0 | 0.960 [0.960-0.961] | 1.00 [1.00-1.00] | 1.02 [1.02-1.02] | 292 [292-293] | 298 [298-299] |
| b1 | 3 | 3/3 | never, never, never | 0.158 [0.158-0.158] | 0.00 [0.00-0.00] | 1.42 [1.41-1.42] | 27 [26-37] | 275 [270-276] |
| b5 | 3 | 3/3 | never, never, never | 0.158 [0.158-0.158] | 0.00 [0.00-0.00] | 1.42 [1.41-1.42] | 38 [37-43] | 270 [268-275] |
| k3 | 3 | 3/3 | never, never, never | 0.158 [0.158-0.158] | 0.00 [0.00-0.00] | 1.00 [0.99-1.00] | 38 [35-40] | 270 [269-276] |
| k4 | 3 | 0/3 | 0, 0, 0 | 0.959 [0.959-0.960] | 1.00 [1.00-1.00] | 1.00 [1.00-1.00] | 293 [292-293] | 300 [299-300] |

**Load burst, no fault** (2500 rps extra for 5 s, `results/m6/burst`):
| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 3 | 3/3 | never, never, never | 0.162 [0.162-0.162] | 0.00 [0.00-0.00] | 1.43 [1.43-1.43] | 31 [26-42] | 275 [271-275] |
| b5 | 3 | 3/3 | never, never, never | 0.162 [0.162-0.162] | 0.00 [0.00-0.00] | 1.43 [1.43-1.43] | 36 [27-36] | 270 [270-272] |
| k4 | 3 | 0/3 | 0, 0, 1 | 0.965 [0.965-0.966] | 1.00 [1.00-1.00] | 1.00 [1.00-1.00] | 102 [99-106] | 107 [105-112] |

Same pattern: B1, B5 and K3 stuck; K4 and B1 plus admission recovered.

## 4. Safe retries: duplicate executions of a non-idempotent POST (`results/m6/idempotency_*`)
Workload: POST /counter at 300 rps, 20% of responses dropped after execution, no `Idempotency-Key`. Duplicates = executions minus distinct request ids at the bottom tier.

| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| b1 | 5 | 0/5 | 0, 0, 0, 0, 0 | 1.000 [1.000-1.000] | n/a | 1.03 [1.03-1.03] | 49 [48-52] | 69 [67-77] |
| k4 | 5 | 0/5 | 0, 0, 0, 0, 0 | 0.900 [0.900-0.900] | n/a | 1.00 [1.00-1.00] | 28 [25-28] | 30 [26-40] |
Duplicate executions: B1 **1877 [1875-1882]** (about 12.7% of 14753 distinct requests); K4 **0** in all 5 runs.

**Loss for K4 on goodput here:** because K4 does not retry an unkeyed POST whose response was lost, its goodput fraction is 0.900 versus 1.000 for B1, which masks the lost responses by retrying at the cost of duplicate writes.

With an `Idempotency-Key` on every POST (`idempotency_keyed`, 3 runs) K4 **does** retry, so it duplicates about as much as B1: B1 1877 [1875-1878], K4 1875 [1874-1876]. This is by design: Brake has no deduplication store (rejected in the spec), so a key is the caller's assertion that repeating the operation is safe. The counter endpoint here is not idempotent.

*Bug found by this experiment:* the first valid run showed K4 duplicating unkeyed POSTs (about 1435 per run). Cause: the sidecar transparently resent a request when a pooled connection closed before any response byte, which cannot distinguish a stale idle connection from a server that executed the request and lost the response. Fixed so only idempotent methods are resent; regression test `test_lost_response_on_pooled_connection_never_duplicates_a_post`. The numbers above are from the fixed binary; earlier runs were discarded.

## 5. Scheduling variants on K4 (`results/m6/scheduling`, 3 runs each)
| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |
|---|---|---|---|---|---|---|---|---|
| k4_alifo_dl | 3 | 0/3 | 3, 1, 0 | 0.937 [0.868-0.938] | 1.00 [0.91-1.00] | 1.01 [1.01-1.03] | 37 [35-467] | 253 [198-638] |
| k4_alifo | 3 | 0/3 | 0, 3, 4 | 0.928 [0.871-0.937] | 0.98 [0.91-1.00] | 1.01 [1.01-1.03] | 183 [40-465] | 464 [181-638] |
| k4_fifo_nodl | 3 | 0/3 | 0, 0, 0 | 0.937 [0.937-0.937] | 1.00 [1.00-1.00] | 1.01 [1.01-1.01] | 64 [44-65] | 77 [74-78] |
| k4 | 3 | 0/3 | 0, 0, 0 | 0.937 [0.937-0.937] | 1.00 [1.00-1.00] | 1.01 [1.01-1.01] | 47 [22-63] | 73 [59-73] |
`k4` = FIFO + deadline-aware, `k4_fifo_nodl` = FIFO only, `k4_alifo` = adaptive LIFO only, `k4_alifo_dl` = adaptive LIFO + deadline-aware. All recovered, but adaptive LIFO was **worse** on tail latency of successful requests (p99.9 of 181-638 ms vs about 75 ms for FIFO variants) and had slower, more variable recovery (up to 4 s). In this testbed FIFO was the better base; the spec's comparison "deadline-aware on top of the better of FIFO / adaptive LIFO" is therefore the `k4` row. The adaptive-LIFO threshold (20 ms) was not tuned.

## 6. False-reject rate (shadow mode, `results/m6/shadow`, 3 runs)
Estimator-rejected requests were admitted and observed: **47 of 3555 (1.3%)** would still have met their deadline. Measured only in shadow mode (counterfactuals cannot be observed when enforcing); load differs from enforcing mode because nothing is shed.

## 7. Depth sweep, 2/3/5 tiers (`results/m6/depth{2,3,5}`, 2 runs each; depth 4 is the head-to-head)
Stuck outcome at every depth: **B1 and B5 stuck (2/2 each); K4 recovered (0/2 stuck)**, recovery 0 s. Only 2 runs per cell, so this shows the qualitative result is unchanged from 2 to 5 tiers, nothing finer. The attempts/request column in these tables is a per-hop average that is diluted by depth, so it is not a measure of path amplification and no depth trend is claimed. See `depth2.md`, `depth3.md`, `depth5.md`.

## 8. Other measurements
- **M3 reproduction** (`docs/m3-reproduction.md`): in-app naive retries stuck at 1200 rps / 6 s (79 s); no-retry control recovered at 51 s; at a longer trigger the control was stuck as well.
- **Healthy-path overhead** (`results/m4/overhead.json`, 3 alternating rounds, 500 rps, 4 tiers): median mean latency added vs no sidecars: +0.75 ms (B0), +0.78 ms (K3), +0.76 ms (K4) over 8 proxy traversals (about 0.09 ms each, derived). Sidecar RSS about 2.1-2.5 MB; `ps %cpu` about 5% per sidecar (coarse decayed average).
- **Correctness**: 56 tests (unit, property, 19 integration) pass on debug, ASan+UBSan and TSan (rerun after the final fix); parser fuzzed 300 s / 48.3M executions, no crash (before the final fix; the fuzz target covers the parser only); TSan run of tier + loadgen clean (short).

## 9. What these results do not show
- Nothing here is Linux, epoll or EC2 (not done).
- The testbed's failure is sustained mainly by deadline-blind queued work. A deployment dominated by retry amplification (deeper fan-out, more aggressive client retries, no tier queues) could behave differently; this testbed does not show the retry budgets mattering for recovery.
- Runs are 90-140 s and "never" means not within 75 s of trigger removal; 2-5 runs per cell; one machine; thermals and laptop sleep affected some runs (invalid ones discarded).
- Default parameters (budget 2, deadline 1 s, 10% ratio, 64-slot queue, 300 ms attempt timeout) were set once and not tuned.
