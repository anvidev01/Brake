#!/usr/bin/env python3
"""Run strategies x repetitions of one scenario; resumable (skips runs with an existing result.json).
usage: matrix.py scenario.json OUTDIR --strategies b0 b1 ... [--reps N] [--set key=value ...]"""
import argparse, json, os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cluster as C, run_scenario as R

STRATS = {s: {"mode": "sidecar", "policy": s} for s in ["b0", "b1", "b2", "b3", "b4", "b5", "k1", "k2", "k3"]}
STRATS["k4"] = {"mode": "sidecar", "policy": "k4", "admission": True, "sched": "fifo", "deadline_aware": True}
# scheduling experiments (on K4)
STRATS["k4_alifo"] = {"mode": "sidecar", "policy": "k4", "admission": True, "sched": "alifo", "deadline_aware": False}
STRATS["k4_fifo_nodl"] = {"mode": "sidecar", "policy": "k4", "admission": True, "sched": "fifo", "deadline_aware": False}
STRATS["k4_alifo_dl"] = {"mode": "sidecar", "policy": "k4", "admission": True, "sched": "alifo", "deadline_aware": True}
STRATS["k4_shadow"] = {"mode": "sidecar", "policy": "k4", "admission": True, "sched": "fifo", "deadline_aware": True, "shadow": True}

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("scenario"); ap.add_argument("out")
    ap.add_argument("--strategies", nargs="+", required=True); ap.add_argument("--reps", type=int, default=1)
    ap.add_argument("--preset", default="release"); ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    base = json.load(open(a.scenario))
    for kv in a.set:
        k, v = kv.split("=", 1)
        try: v = json.loads(v)
        except Exception: pass
        d = base; *path, last = k.split("."); 
        for q in path: d = d[q]
        d[last] = v
    for rep in range(1, a.reps + 1):
        for st in a.strategies:
            d = os.path.join(a.out, f"{st}_r{rep}")
            if os.path.exists(os.path.join(d, "result.json")): continue
            sc = json.loads(json.dumps(base)); sc.update(STRATS[st]); sc["name"] = f"{base['name']}_{st}"
            t = time.time()
            try:
                r = R.run(sc, a.preset, d)
                print(f"{st} r{rep}: stuck={r['stuck']} recovery_s={r['recovery_s']} amp_trig={r.get('amplification_during_trigger')} "
                      f"({time.time()-t:.0f}s)", flush=True)
            except Exception as e:
                print(f"{st} r{rep}: FAILED {e!r}", flush=True)
