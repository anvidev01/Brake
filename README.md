# Brake

A C++20 HTTP/1.1 sidecar proxy and reproducible testbed for preventing **retry storms** and ending **metastable failures** in multi-tier services, plus a head-to-head and ablation measurement of which mechanisms actually matter.

> **Status and honesty notes.** Everything here was built and measured on one MacBook Air M4 (macOS 15, kqueue backend, native processes, PostgreSQL in Docker). **Nothing has been built or run on Linux, there is no epoll backend yet, and nothing was run on EC2.** All numbers are dev-only, from a shared laptop with no CPU limits, over loopback, on a synthetic testbed (not production traffic). Where a result is unfavourable to Brake it is reported as such. See [Limitations](#limitations).

## The problem
When a service slows down, callers retry; every layer retries independently, so load multiplies (3 attempts over 4 layers is up to 81 calls for one user request). After the original trigger ends, retries and queued work can keep load above capacity and the system stays broken (a *metastable failure*). Prior art (Finagle/Envoy retry budgets, gRPC retry throttling, Google SRE adaptive throttling, deadline propagation, DAGOR admission control) is established; Brake does not claim a new algorithm. It is an open implementation that combines these mechanisms in one sidecar and measures which ones end the failure.

Background claims about published incident studies (e.g. the OSDI 2022 metastable failures study) are **not independently verified in this repository**; the spec marks them as secondhand. See `docs/spec/`.

## What Brake does
Five mechanisms in one binary (`brake_sidecar`), selected by flags:
1. **Per-request retry budget** in `x-brake-retries`, monotonically non-increasing along the path.
2. **Service-wide retry budget** per egress sidecar (10 s window, 10% of originals plus a small floor), local only.
3. **Deadline propagation + admission control**: `x-brake-deadline-ms`, bounded queue, EWMA estimates, drop-expired-on-dequeue, shed with `503` + `x-brake-executed: no`, FIFO / adaptive-LIFO / deadline-aware scheduling.
4. **Safe-retry rules**: idempotent methods retry; POST only with `Idempotency-Key` or when provably not executed; shed responses are terminal at the hop.
5. **Secure propagation**: the edge sidecar strips client-supplied Brake headers and mints fresh ones; strict parsing (malformed => budget 0 + default deadline, never a rejection); fuzzed.

Apps contain no retry logic; they forward `x-brake-*` headers. See [docs/architecture.md](docs/architecture.md) for the as-built design and the deviations from the spec (kqueue instead of epoll, one downstream per egress, an extra sidecar-local `x-brake-t0` header, shadow-mode false-reject measurement).

## Results (summary; full tables and limits in [docs/results.md](docs/results.md))
Testbed: 4 tiers, 1200 rps open-loop, 1 s deadline, +150 ms at the bottom tier for 6 s. All numbers: macOS dev machine, not Linux/EC2.

- **Failure reproduced.** Naive in-app retries get stuck after the trigger is removed ([docs/m3-reproduction.md](docs/m3-reproduction.md)).
- **Head-to-head (4-5 runs per strategy).** All of B0-B5 (no retries, naive, backoff+jitter, gRPC-style, adaptive throttling, edge-only) and the budget-only Brake variants K1-K3 stayed stuck (no recovery within 75 s of trigger removal, apart from one B0 run at 65 s). **K4 (budgets + admission control) recovered within about 1 s in 4 of 4 runs.**
- **Loss for the retry-budget hypothesis.** B0 with no retries is stuck too, and K1-K3 did nothing beyond B0. In this testbed retry amplification (about 1.4 attempts per request under naive retries) was not what sustained the failure; deadline-blind queued work was. The recovery comes from admission control and queue bounding. The control that separates admission alone from admission plus budgets was **not run**, so the budgets' contribution in combination is unmeasured.
- Healthy-path overhead: about +0.75 ms mean over a 4-tier chain (8 proxy traversals), about 2 MB RSS per sidecar (3 rounds).
- False-reject rate in one shadow run: 1.7% (16/968).

**Not completed:** duplicate-execution measurement under load (testbed bug fixed, no valid run afterwards; mechanism covered by tests only), admission-without-budgets controls, 5-run versions of the other scenarios, the 2-5 tier depth sweep, and everything Linux/EC2. Laptop sleep invalidated late runs. Resume with `bench/run_m6.sh` on AC power.

## Build and test (macOS)
Requirements: Apple clang 17+, CMake 3.20+, Ninja, libpq (`brew install ninja libpq`), Python 3, Docker Desktop (PostgreSQL only). Optional: `brew install llvm@15` for the libFuzzer preset.
```
cmake --preset debug && cmake --build --preset debug && ctest --preset debug      # unit, property, integration
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan && ctest --preset asan-ubsan
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan
cmake --preset fuzz && cmake --build --preset fuzz && ./build/fuzz/fuzz_parser fuzz/corpus -max_total_time=300
```
Test inventory: event-loop backend contract, HTTP parser, header codec, metrics, retry policies, ratio budget, admission, safe-retry rules, seeded property tests (first attempt never gated by budget; retries only when all conditions hold; budget never increases; admission queue bound and no expired work processed), and 18 integration tests that run real sidecar processes against mock apps.

## Run the experiments
```
cmake --preset release && cmake --build --preset release
docker compose -f docker/compose.yml up -d                    # PostgreSQL on :55432
caffeinate -dimsu python3 bench/run_scenario.py bench/scenarios/latency_spike_bottom.json --set policy='"k4"' admission=true
caffeinate -dimsu python3 bench/matrix.py bench/scenarios/latency_spike_bottom.json results/mine --strategies b1 k4 --reps 5
python3 bench/report.py results/mine
```
Methodology, metric definitions and known measurement limits: [docs/benchmarking.md](docs/benchmarking.md). The failure reproduction (milestone gate): [docs/m3-reproduction.md](docs/m3-reproduction.md).

## Repository map
`src/util` clock + metrics, `src/net` event loop (kqueue) + sockets, `src/proto` HTTP + Brake codec, `src/core` policies/budgets/admission (pure logic), `src/sidecar` sidecar, `src/testbed` tier/loadgen, `tests/`, `fuzz/`, `bench/` (runner, analysis, scenarios), `docker/`, `results/` (committed raw runs + environment records), `docs/`.

## Linux and EC2
Not done. [docs/linux-port.md](docs/linux-port.md) lists the epoll backend contract, Linux differences to check, and the EC2 benchmark plan.
