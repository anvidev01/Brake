# Benchmark methodology

All numbers in this repository come from `bench/` runs on a MacBook Air M4 (macOS 15, native processes, PostgreSQL 16 in Docker for the bottom tier). They are **dev-only**: not Linux, not EC2, no CPU limits, a shared laptop. Every `results/**/result.json` embeds the environment (`env`), git SHA and whether the tree was dirty.

## Testbed
Linear chain of 4 tiers by default (2-5 in the depth sweep). Middle tiers: 64 workers, 2 ms service time, thread-per-request blocking on the downstream call. Bottom tier: 16 workers, 10 ms real PostgreSQL query (`SELECT ... pg_sleep`), healthy capacity about 1600 req/s. Sidecar per tier plus an edge sidecar. Open-loop load, client deadline 1 s, latency measured from the *intended* send time. Tier queues and app behaviour are identical across strategies; only the sidecar `--policy` (and admission flags for K4) differ.

## Scenario shape (spec 7.2)
`pre_s` of steady load, a trigger for `duration_s`, trigger removed, `post_s` observed. Triggers: +150 ms latency at the bottom tier (`latency_spike_bottom`), middle-tier capacity loss to 8 workers (`capacity_loss_middle`), a 2500 rps burst on top of the base load with no fault (`load_burst`), and 20% lost responses on a non-idempotent POST (`retry_unsafe_post`).

## Metrics (spec 7.3, as computed in `bench/analysis.py` / `bench/report.py`)
- **Goodput**: responses 200 within the deadline, per second of completion.
- **Pre-fault goodput**: median goodput over `[5 s, pre_s)`.
- **Stuck**: goodput below 80% of pre-fault goodput for the whole 60 s window after trigger removal (first 5 s ignored). **Recovery time**: first second after trigger removal at which goodput is at least 80% of pre-fault for 5 consecutive seconds; `never` if not within the observed window (75 s after trigger removal for the main scenarios, so a recovery between 60 and 75 s is reported with its value, later is `never`).
- **Amplification**: sum of `egress_attempts` over all sidecars divided by `egress_requests` ("attempts/request"), and bottom-tier arrivals per user request during the trigger (limited by the saturated upper tiers, so read with care).
- **Latency**: exact p50/p99/p99.9 of successful requests from the load generator.
- **Healthy-path overhead**: `bench/overhead.py`, alternating configurations, median of rounds; CPU is `ps %cpu` (coarse).
- **False-reject rate**: only measurable in shadow mode (`k4_shadow`): requests the estimator would reject are admitted; the rate is how many of them still met their deadline.
- **Duplicate executions**: `post_exec - post_distinct` at the bottom tier (testbed instrumentation counts executions and distinct `x-request-id`s; it does not change behaviour).

## Reproduce
```
cmake --preset release && cmake --build --preset release
docker compose -f docker/compose.yml up -d
caffeinate -dimsu python3 bench/matrix.py bench/scenarios/latency_spike_bottom.json results/mine --strategies b0 b1 k4 --reps 5
python3 bench/report.py results/mine
```
Use `caffeinate` (a laptop that sleeps mid-run invalidates it; one early run lost 12 minutes this way and was discarded). `bench/cluster.py:wait_quiet` waits for the previous run's sockets to drain.

## Known measurement limits
Single machine, shared cores; loopback has no network cost; macOS has ~16k ephemeral ports so upstream connections are capped (1024 per destination) and the load generator is capped (3000 in-flight; excess counted as `dropped`); runs are 90-140 s so "never" means "not within 75 s of trigger removal".

## Run validity
The generator records the worst delay between an arrival's intended time and when it could issue it (`max_lag_ms`). Twice during development a laptop suspension (lid/OS sleep overrides `caffeinate`) paused all processes for ~12 minutes. `bench/matrix.py` therefore discards and reruns (up to 3 attempts) any run with `max_lag_ms > 1000`. Keep the machine plugged in, lid open and awake during a matrix.
