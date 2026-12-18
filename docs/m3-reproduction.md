# M3 gate: reproducing the failure (macOS, dev-only)

Environment: MacBook Air M4 (10 cores), macOS 15.8, native processes, PostgreSQL 16 in Docker for the bottom tier. **Not Linux/EC2. No CPU limits.** Each row below is a **single run**; spread is not yet known (5+ runs come in M6).

Topology: 4 tiers (3 middle tiers, 64 workers, 2 ms service; bottom tier 16 workers, 10 ms real PostgreSQL query). Healthy bottom capacity is about 1600 req/s. Open-loop load, client deadline 1 s. Trigger: +150 ms latency at the bottom tier. B1 = each of the 3 upper tiers makes up to 3 attempts (300 ms attempt timeout, no backoff). Tier queues are unbounded and ignore deadlines. B0 = same with 1 attempt.

| Rate | Trigger | B1 (naive retries) | B0 (no retries) | Note |
|---|---|---|---|---|
| 800 rps | 10 s | goodput 0 for ~23 s, then recovers | not run | below the stuck threshold |
| 1000 rps | 5 s | recovers after 23 s | recovers after 15 s | not stuck |
| 1200 rps | 3 s | recovers after 40 s | recovers after 24 s | not stuck |
| **1200 rps** | **6 s** | **stuck: recovers only after 79 s** | recovers after 51 s | **chosen gate point** (`results/m3/`) |
| 1200 rps | 10 s | stuck for the full 101 s observed | **also stuck** | queues alone sustain it |
| 1400 rps | 10 s | invalid | invalid | system unhealthy before any fault |

Stuck = goodput below 80% of pre-fault goodput for 60 s after the trigger is removed (spec 7.3).

## What this shows, and what it does not
- B1 meets the Week-1 gate at 1200 rps / 6 s: it stayed below 80% of its pre-fault goodput (1200/s) for more than 60 s after the trigger was removed.
- Retries lengthen the outage (79 s vs 51 s for B0 in the single pair of runs at the gate point), but **unbounded, deadline-blind queues alone also cause a long outage**, and at a longer trigger B0 is stuck too. Brake's admission control and deadline handling target that second mechanism; the budgets target the first. The ablation (K1–K4) will separate them.
- The 28-second difference comes from one run per arm; it is not a statistical claim.

## Testbed bug found on the way
The first harness opened a new connection per request and exhausted macOS's ~16k ephemeral ports (TIME_WAIT), producing spurious failures unrelated to retries. Fixed with keep-alive reuse and RST-on-abandon (`net::close_abort`). Earlier results from that harness were discarded.

Reproduce: `cmake --preset release && cmake --build --preset release && docker compose -f docker/compose.yml up -d && python3 bench/run_scenario.py bench/scenarios/m3_gate_b1.json --out results/m3/b1` (about 2.5 min per run).
