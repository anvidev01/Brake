# Brake: implementation plan (macOS-first)

## Context
Brake is a C++20 HTTP/1.1 sidecar plus testbed that stops retry storms and shows, by measurement, which mechanisms end a metastable failure. The design is fixed in `Brake_Project_Spec_2026-12-18.md`; this plan covers how to build it on a MacBook Air M4 (macOS 15.8, Linux unavailable). The spec names epoll; the prompt overrides that: **kqueue backend now, epoll as a documented future milestone**. This is a scope change and goes in spec section 10 (change log) as 10.5. Nothing here is a result. Numbers come only from recorded runs, and macOS numbers are labelled "dev-only, not Linux/EC2".

## Environment findings
| Item | State | Action |
|---|---|---|
| Apple clang 17, CMake 4.3, 10 cores, 16 GB | OK | use as is |
| ASan, UBSan, TSan | link and run OK with Apple clang | use |
| libFuzzer | **not in Apple clang** | use Homebrew `llvm@15` (already installed; has fuzzer runtime, clang-tidy, clang-format) for the fuzz target only |
| ninja, libpq/postgresql | missing | `brew install ninja libpq` (asks you first) |
| Docker | CLI 28.4 present, **daemon not running** | you start Docker Desktop before M5; Postgres runs in a container |
| perf | n/a on macOS | use `xctrace`/`sample`/`leaks` |
| Repo | empty git repo, no commits, clean | first commit = docs + skeleton |

## Key decisions (with reasons)
1. **Networking abstraction: `EventLoop` interface** (`add/mod/del fd`, `run_once(timeout)`, timers) with `KqueueLoop` now and `EpollLoop` later, selected by CMake on `APPLE`/`UNIX`. Only `src/net/` may include `<sys/event.h>`. Protocol, budgets, retry engine and admission are pure logic: no fds, no clocks (a `Clock` interface is injected), so they are unit-testable and deterministic.
2. **Concurrency: single-threaded event loop per sidecar process** (ingress and egress share one loop). No locks on the hot path, so no data races by construction. The testbed tier service uses a worker thread pool (that is what "configurable worker count" means). TSan covers the tier service, the metrics registry and the load generator. The loop is single-threaded; scaling is by running more sidecar processes. Alternative (thread-per-core) rejected: it adds sharing of budgets and queues for no v1 benefit.
3. **HTTP/1.1: own minimal parser**, not a library. Needs: request line, headers, Content-Length bodies, keep-alive, strict limits, shed-before-reading-body. No chunked encoding in v1 (rejected with 501, documented). Libraries (llhttp etc.) were considered; a 400-line parser is fuzzable and keeps the single static binary small. Fuzzed with libFuzzer.
4. **Upstream connections:** per-destination keep-alive pool, non-blocking connect, per-attempt timeout via loop timers.
5. **Egress model:** the app calls `localhost:<egress_port>` with `x-brake-dest` naming the next hop (config maps names to sidecar addresses). The egress listener forwards headers it received from the app. The app is a testbed tier (our code), so header forwarding is trivial.
6. **Baselines B0–B5 and K1–K4 are policy objects behind one `RetryPolicy` interface** selected by config flag, in the same binary (spec section 6). Admission has `Fifo | AdaptiveLifo | DeadlineAware`.
7. **Deps:** libpq (bottom tier only), GoogleTest (via CMake FetchContent, pinned), nothing else. The sidecar has zero third-party dependencies. Property tests use a small in-tree seeded-random harness (RapidCheck is overkill); seeds are printed on failure.
8. **Load generator/fault injector/runner:** C++ load generator (open-loop, scheduled arrivals, latency measured from *intended* send time to avoid coordinated omission). Fault injector is an admin HTTP endpoint on each tier (`POST /admin/fault {added_latency_ms, workers}`). Experiment runner is Python 3 (stdlib only) for orchestration and CSV/JSON output; analysis script produces tables. Python is glue, not part of Brake.
9. **Metrics:** in-process counters and fixed-bucket log histograms (HdrHistogram-style, own ~100 lines), exported as JSON on `/admin/metrics`. CPU and memory: runner samples `ps` for each process (macOS has no cgroups; CPU limits are not enforceable here, so this is stated as a limitation).
10. **Process orchestration on macOS:** tiers and sidecars run as native processes launched by the runner; only Postgres is in Docker. Docker Compose for the full cluster is provided but Linux-container timings are not used (Docker-on-Mac rule from the spec).

## Architecture
```
 loadgen (open-loop) -> EDGE sidecar -> [tier1 app | sidecar] -> ... -> [bottom svc | sidecar] -> Postgres (docker)
 per sidecar:  ingress listener -> header codec -> admission(queue, EWMA) -> app (localhost)
               app -> egress listener -> retry engine(policy, budgets) -> upstream pool -> next sidecar
 src layers (deps point down only):
   apps/{sidecar,tier,loadgen}  ->  core/{budget,retry,admission,policy}  ->  proto/{http,codec}  ->  net/{EventLoop,kqueue,(epoll stub: not built)}  ->  util/{clock,metrics,config}
```

## Repository layout
```
CLAUDE.md  TASKS.md  PROGRESS.md  README.md  CMakeLists.txt  CMakePresets.json
docs/ spec/(the spec, verbatim)  architecture.md  decisions.md  benchmarking.md  linux-port.md
src/util  src/net  src/proto  src/core  src/sidecar  src/testbed(tier, bottom, loadgen, faultctl)
tests/unit  tests/property  tests/integration  tests/e2e  fuzz/
bench/(runner.py, scenarios/*.json, analyze.py)  docker/(compose.yml, postgres init)  results/(committed run outputs + env record)
```
Presets: `debug`, `release`, `asan-ubsan`, `tsan`, `fuzz` (llvm@15).

## Milestones and acceptance criteria
| M | Scope | Acceptance (all with evidence in PROGRESS.md) |
|---|---|---|
| M0 | Repo skeleton, CMake presets, CLAUDE.md/TASKS/PROGRESS, spec change log 10.5, first commit | `cmake --preset debug && ctest` runs a smoke test; all 4 presets configure |
| M1 | util + `EventLoop`/`KqueueLoop` + HTTP/1.1 parser/serializer + header codec | unit tests; codec property tests (malformed => budget 0 + default deadline, never reject; clamp; no duplicates); fuzz target runs 5 min clean |
| M2 | Testbed: tier service (service time, workers, header forwarding), bottom tier (libpq query + non-idempotent counter endpoint), fault injector, metrics, open-loop loadgen | tier-to-tier chain of 2–5 tiers runs under no sidecar; loadgen hits target rate within tolerance; metrics JSON valid |
| M3 | **Week-1 gate:** reproduce the failure with B1 via a minimal retrying egress path | stuck state measured (goodput < 80% of pre-fault for > 60 s after trigger removed). **If it does not reproduce, stop and report; no sidecar work continues** |
| M4 | Sidecar core: ingress, egress, upstream pool, edge module, retry engine, baselines B0–B5, healthy-path overhead measurement | invariants pass (4.2 property test, monotonicity); baselines run in harness; first baseline table recorded |
| M5 | Brake mechanisms: dual budgets (K1–K3), EWMA estimator, bounded queue, admission (FIFO/adaptive LIFO/deadline-aware), safe-retry rules, shed signalling (503 + `x-brake-executed: no`, terminal at hop), false-reject metric | K1–K4 run; unit/property tests for: expired requests never processed, queue bound, service-wide ratio enforced, unsafe POST never retried without key; ASan/UBSan/TSan clean |
| M6 | Evaluation: full matrix (5+ runs per cell, medians and spread), ablation, scheduling comparison, depth sweep 2–5 (B1, B5, K4), idempotency test, CPU/memory | results committed with env record (hardware, OS, compiler, git sha, config); losses reported |
| M7 | Docs and release prep: README, architecture, Linux/EC2 instructions (`docs/linux-port.md`), epoll interface contract and stubbed test list | README states results and limits honestly; a fresh clone builds and tests from README |

Approximate complexity: M0 trivial, M1 medium, M2 medium, M3 medium (tuning to reproduce is the risk), M4 high, M5 high, M6 medium (mostly run time), M7 low. Roughly 10–12k lines of C++ plus tests.

## Risks
1. **Failure does not reproduce on macOS** (loopback has no real network cost; 10 cores shared by every process). Mitigation: choose service times/worker counts so the bottom tier is the CPU-light bottleneck; pin nothing; leave headroom (tiers sleep instead of burning CPU); M3 gate stops work if it fails.
2. **Noisy timing on a laptop** (thermal throttle, shared cores). Mitigation: plugged in, fixed run lengths, 5+ runs, report spread, label all macOS data dev-only. No claims on absolute numbers; EC2 remains a future milestone.
3. **kqueue/epoll semantic differences** (edge vs level, EOF, `EV_EOF`). Mitigation: `EventLoop` exposes level-triggered readiness only; the epoll port will use the same contract and the same contract tests.
4. **Single-threaded sidecar becomes the bottleneck** and masks results. Mitigation: measure sidecar CPU in M4; throughput budget well above tier capacity.
5. **Open-loop generator accuracy** (timer jitter). Mitigation: schedule against absolute arrival times; record lag.
6. **libFuzzer needs llvm@15** from Homebrew; fallback is a deterministic mutation-based fuzz test under ASan if it will not link.
7. **Docker daemon is off** now; M2 bottom tier needs it.
8. **Spec open items** (read OSDI'22 and the arXiv paper to confirm prior art) are not research I can finish from secondary sources; I will do targeted fetches in M0 and record what was verified; unverified claims stay flagged in the README.

## Workflow notes
- `CLAUDE.md` short: build/test commands, layering rule, invariants, "no fabricated numbers" rule. Decisions in `docs/decisions.md`; status in `TASKS.md`/`PROGRESS.md`.
- Subagents only for: prior-art verification (M0), a concurrency/correctness review after M5, and a C++ review before M7. No custom skills/hooks except an optional pre-commit `clang-format` check.
- Commit per milestone, imperative messages. Nothing pushed anywhere without your say.

## Verification (end of project)
`cmake --preset release && ctest` (unit/property/integration), `--preset asan-ubsan` and `--preset tsan` ctest, `--preset fuzz` run, `python3 bench/runner.py --scenario all` writes `results/<date>/`, `python3 bench/analyze.py` renders tables that the README quotes verbatim.

## Needs your OK during execution
`brew install ninja libpq`; starting Docker Desktop (you do this); `FetchContent` of GoogleTest; fetching the two papers.
