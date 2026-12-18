#!/usr/bin/env python3
"""Healthy-path overhead: same chain without faults, with and without sidecars (spec 7.3).
Alternates configurations over several rounds. Records exact latency from loadgen plus CPU/RSS of
sidecar processes sampled with ps. macOS dev-only numbers."""
import json, os, re, statistics, subprocess, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cluster as C

def parse(summary):
    return {k: float(v) for k, v in re.findall(r"(\w+)=([0-9.]+)", summary)}

def sample_ps(pids, stop, out):
    while not stop.is_set():
        r = subprocess.run(["ps", "-o", "pid=,%cpu=,rss=", "-p", ",".join(map(str, pids))], capture_output=True, text=True).stdout
        for line in r.split("\n"):
            f = line.split()
            if len(f) == 3: out.setdefault(int(f[0]), []).append((float(f[1]), int(f[2])))
        stop.wait(0.5)

def run_cfg(preset, label, rate, dur, outdir, depth, **kw):
    cl = C.Cluster(preset, depth, 64, 2, 16, 10, logdir=outdir, **kw)
    cl.start()
    try:
        lg = C.bin_path("brake_loadgen", preset)
        tgt = f"127.0.0.1:{cl.entry_port}"
        subprocess.run([lg, "--target", tgt, "--rate", str(rate / 2), "--duration", "4"], capture_output=True)
        side_pids = [p.pid for p in cl.procs if "sidecar" in " ".join(p.args) or "--edge" in p.args] if cl.mode == "sidecar" else []
        samples, stop = {}, threading.Event()
        th = None
        if side_pids:
            th = threading.Thread(target=sample_ps, args=(side_pids, stop, samples)); th.start()
        r = subprocess.run([lg, "--target", tgt, "--rate", str(rate), "--duration", str(dur)], capture_output=True, text=True)
        stop.set()
        if th: th.join()
        res = parse(r.stderr)
        if samples:
            res["sidecar_cpu_pct_mean"] = statistics.mean(statistics.mean(c for c, _ in v) for v in samples.values())
            res["sidecar_rss_mb_mean"] = statistics.mean(max(m for _, m in v) for v in samples.values()) / 1024
        return res
    finally:
        cl.stop()

if __name__ == "__main__":
    preset = sys.argv[1] if len(sys.argv) > 1 else "release"
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 3
    out = os.path.join(C.ROOT, "results", "m4"); os.makedirs(out, exist_ok=True)
    rate, dur, depth = 500, 30, 4
    cfgs = {"no_sidecar": dict(mode="inapp"), "sidecar_b0": dict(mode="sidecar", policy="b0"),
            "sidecar_k3": dict(mode="sidecar", policy="k3"),
            "sidecar_k4": dict(mode="sidecar", policy="k4", admission=True)}
    results = {k: [] for k in cfgs}
    for rnd in range(rounds):
        for name, kw in cfgs.items():
            results[name].append(run_cfg(preset, name, rate, dur, out, depth, **kw))
            print(rnd, name, results[name][-1], flush=True)
    summ = {}
    for name, rs in results.items():
        summ[name] = {k: statistics.median(r[k] for r in rs) for k in rs[0] if all(k in r for r in rs)}
    base = summ["no_sidecar"]
    for name in summ:
        summ[name]["added_mean_ms_vs_no_sidecar"] = summ[name]["mean_ms"] - base["mean_ms"]
    json.dump({"rate": rate, "depth": depth, "duration_s": dur, "rounds": rounds, "per_run": results,
               "median": summ, "env": C.env_record()}, open(os.path.join(out, "overhead.json"), "w"), indent=1)
    print(json.dumps(summ, indent=1))
