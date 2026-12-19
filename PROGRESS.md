# Progress

(Evidence log. One entry per milestone: what was built, commands run, results.)

## M0 (2026-12-18) — skeleton: DONE
- Built: CMake project, presets (debug, release, asan-ubsan, tsan, fuzz), GoogleTest v1.15.2 via FetchContent (SHA256 verified), smoke test, CLAUDE.md, docs/decisions.md (approved plan), spec copied to docs/spec with change-log 10.5 (kqueue-first).
- Evidence: all 5 presets configure; debug, asan-ubsan, tsan build and pass `ctest` (1/1). Apple clang 17.0.0, CMake 4.3.4, macOS 15.8.3 arm64.
- Not yet verified: fuzz preset build (only configured; no fuzz target exists until M1). Prior-art paper check (spec 10.4) still open.

## M1 (2026-12-18) — util, EventLoop/kqueue, HTTP parser, header codec: DONE
- Built: `util` (Clock, Counter/Gauge/Histogram/Registry JSON), `net` (EventLoop contract, shared LoopBase with timers/post/self-pipe, KqueueLoop, socket helpers), `proto` (strict HTTP/1.1 head parser/serialiser, Brake header codec with strip_and_mint, monotonic outgoing_retries), fuzz target.
- Evidence: 29 tests (unit + property, 20k iterations each, seed overridable via BRAKE_PROP_SEED) pass on debug, asan-ubsan and tsan presets. libFuzzer (llvm@15, ASan+UBSan) ran 300 s, 48.3M executions, no crashes (target asserts the codec invariants). macOS only; epoll backend not implemented or tested.
- Tooling change: presets now use Ninja (installed via brew); libpq installed for M2.

## M2 + M3 (2026-12-18) — testbed and failure reproduction: DONE (with a caveat, see below)
- Built: `brake_tier` (configurable service time/workers/downstream, real PostgreSQL bottom tier incl. non-idempotent POST /counter with lost-response fault, admin fault/metrics endpoints), `brake_loadgen` (open-loop, latency from intended send time, per-second CSV, keep-alive reuse), blocking client, Python runner/analysis (`bench/`), Postgres compose file.
- M2 evidence: 4-tier chain + Postgres runs at 800–1200 rps; loadgen max schedule lag 20–105 ms (single-run observation); POST test: 600 executed, 297 responses dropped by fault, DB counter 600 = distinct request ids 600.
- M3 evidence: see `docs/m3-reproduction.md` and `results/m3/`. B1 stuck at 1200 rps / 6 s trigger (recovery 79 s > 60 s); B0 recovered at 51 s. Single runs.
- Caveat: no-retry B0 also gets stuck at a longer trigger because of unbounded deadline-blind queues, so the failure at this operating point is not purely retry-driven. Reported honestly; the K1–K4 ablation will isolate mechanisms.
- Not covered by automated tests yet: tier/loadgen have only manual smoke tests (integration tests come with the sidecar in M4).
- Design deviation (to log in spec 10.6 at M4): egress forwards to one configured downstream instead of `x-brake-dest`; app forwards all `x-brake-*` headers (adds a sidecar-local timestamp header so egress can subtract app time from the deadline).

## M4 (2026-12-18) — sidecar core, baselines B0–B5: DONE
- Built: `core/` (safe-retry rules, RatioBudget, policies B0–B5 + K1–K3(K4), Admission with FIFO/adaptive-LIFO/deadline-aware/shadow), `sidecar/` (HttpServer, Upstream with connection cap, brake_sidecar edge+interior), harness (`bench/cluster.py` sidecar mode, `matrix.py`, `report.py`, `overhead.py`).
- Tests (debug, asan-ubsan, tsan all green at 56 tests; integration now 18): codec/policy/admission unit + property tests (first attempt never blocked by budget; retry only if all Brake conditions hold; budget never increases; admission queue bound / no expired item processed), plus 18 integration tests with real sidecar processes (edge strip+mint, zero/malformed budget still delivers first attempt, decreasing budget header, POST needs key, shed terminal, expired deadline not sent, connection-refused retryable, service-wide cap, attempt timeout, queue bound + `x-brake-executed: no`, expired-in-queue never reaches app, deadline reduced by app time, upstream connection cap).
- Healthy-path overhead (3 alternating rounds, 500 rps, 4 tiers, `results/m4/overhead.json`): see docs/m4 results below. CPU numbers come from `ps %cpu` (decayed average, coarse).
- First baseline results (single run each, latency spike at bottom, 1200 rps, 6 s trigger): `results/m4/baselines_single_run.md`. All six baselines were stuck by the 60 s definition (B0 and B3 recover after 65 and 68 s; B1, B2, B4, B5 did not recover within the 75 s window).
- Testbed fixes found while measuring (all discarded affected data): ephemeral-port exhaustion (macOS has ~16k) from unbounded connections => per-upstream connection cap (default 1024, like Envoy's circuit breaker), loadgen cap 3000, runner waits for sockets to drain; the machine slept during one run (loadgen lag 721 s) => runs now under `caffeinate`.
- Caveat: B0 recovered in 9 s in an earlier run before the connection cap and in 65 s after it; the recovery time of deadline-blind configurations is sensitive to queueing/connection behaviour of the testbed. Single runs; no statistical claim.
- Spec deviations recorded in docs/architecture.md (to be added to spec 10.6 at M7).

## M5 (2026-12-18) — Brake mechanisms K1–K4: DONE (first pass; single runs)
- The mechanisms were implemented in M4's code (policies K1–K3, K4 = K3 + admission with bounded queue, EWMA estimator, FIFO / adaptive LIFO / deadline-aware, safe-retry rules, `x-brake-executed: no` sheds terminal at the hop, shadow mode for false-reject measurement). M5 verification: sanitizer runs and ablation first pass.
- Evidence: ctest 56/56 on debug, asan-ubsan, tsan (includes 18 sidecar integration tests); TSan run of the multithreaded tier + loadgen (0 reports; short run, single machine); first-pass ablation in `results/m5/ablation_single_run.md`: K1, K2, K3 stuck (attempts/request about 1.0, i.e. retries are not what sustains the failure in this scenario), K4 recovered within the first 5 s after the trigger. Other single runs: scheduling variants (fifo without deadline-awareness, adaptive LIFO, both with deadline-aware) all recovered; shadow run: 16 of 968 estimator rejects would still have met their deadline (1.7%); capacity loss at a middle tier and a load burst: B1 stuck, K4 recovered.
- Honest reading: in this testbed, what ends the failure is bounded queues + dropping expired work (admission); per-request and service-wide retry budgets alone did not. The ablation with 5 runs (M6) decides how firmly this can be stated.
- Bug fixed: the POST /counter query slept inside the row lock (serialising to 100 rps); idempotency scenario data from before the fix was discarded.

## M6 (2026-12-18) — evaluation: PARTIAL
- Valid data: head-to-head B0-B5, K1-K4 (5 runs each; K3 and K4 4 each), table in `results/m6/head_to_head.md`, raw runs in `results/m6/head_to_head/`; earlier single runs (M3, M4 baselines + overhead, M5 ablation/scheduling/shadow/capacity-loss/burst).
- Key finding (documented, unfavourable to the retry-budget hypothesis): B0 and K1-K3 are stuck like the naive baselines; only K4 (admission control) recovers. See `docs/results.md`.
- NOT done: idempotency duplicate measurement under load (bug fixed, no valid run), admission-without-budgets controls, 5-rep other scenarios, depth sweep 2-5. Cause: macOS maintenance sleep on battery repeatedly paused the machine (`caffeinate` cannot prevent it); the runner discards runs with generator pauses > 1 s. `bench/run_m6.sh` resumes the rest.
- Process findings along the way (all affected data discarded): ephemeral-port exhaustion (connection caps added), machine sleep (validity check added), counter query holding a row lock.

## M7 (2026-12-18) — docs and release prep: DONE except Linux/EC2 execution
- README, docs/architecture.md, docs/benchmarking.md, docs/results.md, docs/linux-port.md, spec change-log 10.6. Linux/epoll/EC2 not done (documented future milestone).

## Checkpoint (paused by user; resume tomorrow)
- Found and fixed a real bug via the idempotency test: `Upstream` (and the testbed BlockingClient) transparently resent a request on a pooled connection that closed before any response byte, which duplicated executed POSTs. Now only idempotent methods are resent. Regression test added (19 integration tests). Idempotency runs made before the fix were discarded.
- Valid data now in `results/m6/`: head_to_head (5 runs each, all 10 strategies), idempotency_nokey (5 each: B1 about 1877 duplicate executions per run, K4 0), idempotency_keyed (3 each: both about 1875, by design: no dedup store), controls (b0_adm, b1_adm x3: admission alone recovers), shadow (x3), capacity_loss (x3), scheduling (partly, resumable).
- Not yet run: rest of scheduling, load_burst, depth sweep. Resume: `caffeinate -dimsu bench/run_m6.sh` (skips completed runs).
- TO DO after the matrix: regenerate tables (`bench/report.py` per directory), update docs/results.md and README (they still say the idempotency test, controls and other scenarios were not completed), rerun asan/tsan test presets after the Upstream fix, then push.
- NOT pushed: this checkpoint is committed locally only.

## M6 completed (2026-12-19)
- Remaining stages finished: scheduling (3 runs), load burst (3), depth sweep 2/3/5 (2 runs each), shadow (3 runs), controls, idempotency (5 no-key, 3 keyed). Tables in `results/m6/*.md`; write-up in `docs/results.md`.
- Sanitizer suites rerun after the Upstream fix: debug, asan-ubsan, tsan all 56/56.
- Key finding: admission control alone recovers; retry budgets reduce retry volume but are not needed for recovery in this testbed.

## Bug fixes (2026-12-19)
- `HttpServer` now honours `Connection: close` / HTTP/1.0 on responses (new integration test; 20 integration tests).
- Admission: a queued request that vanished no longer feeds a 0 us sample into the service-time EWMA (`release_slot()`).
- Fuzz rerun after changes: 121 s, 18.4M executions, no crash. ctest 56/56 on debug, asan-ubsan, tsan.
- Not re-run: the M6 benchmark matrix (results/ were produced before these two small fixes; neither affects the keep-alive GET/POST paths those runs used, but this is an argument, not a re-measurement).
