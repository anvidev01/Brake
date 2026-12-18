#!/bin/bash
# Full M6 evaluation matrix (resumable; completed runs are skipped). Ordered by priority: the spec's
# "never cut" experiments first, the depth sweep (cuttable beyond 4 tiers) last.
set -e
cd "$(dirname "$0")/.."
M="python3 bench/matrix.py"; S=bench/scenarios; O=results/m6
$M $S/latency_spike_bottom.json $O/head_to_head --strategies k3 k4 --reps 5          # completes the 5-rep head-to-head
$M $S/retry_unsafe_post.json $O/idempotency_nokey --strategies b1 k4 --reps 5
$M $S/retry_unsafe_post.json $O/idempotency_keyed --strategies b1 k4 --reps 3 --set idem_key_fraction=1
$M $S/latency_spike_bottom.json $O/controls --strategies b0_adm b1_adm --reps 3        # admission without Brake budgets
$M $S/latency_spike_bottom.json $O/shadow --strategies k4_shadow --reps 3              # false-reject rate
$M $S/capacity_loss_middle.json $O/capacity_loss --strategies b1 b5 k3 k4 b1_adm --reps 3
$M $S/latency_spike_bottom.json $O/scheduling --strategies k4_fifo_nodl k4_alifo k4_alifo_dl k4 --reps 3
$M $S/load_burst.json $O/burst --strategies b1 b5 k4 --reps 3
for d in 2 3 5; do $M $S/latency_spike_bottom.json $O/depth$d --strategies b1 b5 k4 --reps 2 --set depth=$d; done
