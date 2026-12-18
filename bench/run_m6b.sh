#!/bin/bash
# Controls added after seeing the head-to-head: admission control without Brake's budgets.
set -e
cd "$(dirname "$0")/.."
python3 bench/matrix.py bench/scenarios/latency_spike_bottom.json results/m6/controls --strategies b0_adm b1_adm --reps 3
python3 bench/matrix.py bench/scenarios/capacity_loss_middle.json results/m6/controls_capacity --strategies b1_adm --reps 3
