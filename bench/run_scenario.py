#!/usr/bin/env python3
"""Run one fault-injection scenario against the in-app-retry cluster (M3) and write raw results.
usage: run_scenario.py scenario.json [--preset release] [--out results/DIR] [--set key=value ...]"""
import argparse, json, os, subprocess, sys, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cluster as C, analysis as A

def poll_metrics(cl, stop, out, t0):
    with open(out, "w") as f:
        while not stop.is_set():
            row = {"t": round(time.time() - t0, 2)}
            for i, p in enumerate(cl.ports, 1):
                try:
                    m = cl.metrics(p)
                    row[f"tier{i}"] = {**m["counters"], **m["gauges"]}
                except Exception: pass
            f.write(json.dumps(row) + "\n"); f.flush()
            stop.wait(1.0)

def run(sc, preset, outdir):
    os.makedirs(outdir, exist_ok=True)
    cl = C.Cluster(preset, sc["depth"], sc["mid_workers"], sc["mid_ms"], sc["bottom_workers"], sc["bottom_ms"],
                   attempts=sc.get("attempts", 1), backoff_jitter=sc.get("backoff_jitter", False),
                   attempt_timeout_ms=sc.get("attempt_timeout_ms", 500), logdir=outdir)
    cl.start()
    try:
        lg = C.bin_path("brake_loadgen", preset)
        target = f"127.0.0.1:{sc.get('target_port', cl.entry_port)}"
        # warm-up (discarded)
        subprocess.run([lg, "--target", target, "--rate", str(sc["rate"] / 2), "--duration", "4",
                        "--deadline-ms", str(sc["deadline_ms"])], capture_output=True)
        time.sleep(2)
        for p in cl.ports: cl.fault(p, reset=1)
        trig = sc["trigger"]
        total = sc["pre_s"] + trig["duration_s"] + sc["post_s"]
        csv_path = os.path.join(outdir, "loadgen.csv")
        t0 = time.time()
        th = None
        stop = threading.Event()
        th = threading.Thread(target=poll_metrics, args=(cl, stop, os.path.join(outdir, "tiers.jsonl"), t0))
        th.start()
        args = [lg, "--target", target, "--rate", str(sc["rate"]), "--duration", str(total),
                "--deadline-ms", str(sc["deadline_ms"]), "--out", csv_path]
        if sc.get("post_fraction"): args += ["--post-fraction", str(sc["post_fraction"])]
        lgp = subprocess.Popen(args, stderr=subprocess.PIPE, text=True)
        tport = cl.ports[trig["tier"] - 1] if trig["tier"] > 0 else cl.bottom_port
        time.sleep(0.2 + sc["pre_s"])
        cl.fault(tport, **trig["fault"])
        time.sleep(trig["duration_s"])
        cl.fault(tport, reset=1)
        try:
            _, err = lgp.communicate()
        finally:
            stop.set(); th.join()
        g, _ = A.load_goodput(csv_path)
        pre = A.pre_fault_goodput(g, 5, sc["pre_s"])
        res = A.stuck_and_recovery(g, pre, sc["pre_s"] + trig["duration_s"])
        res["loadgen_summary"] = err.strip()
        res["scenario"] = sc
        res["env"] = C.env_record()
        json.dump(res, open(os.path.join(outdir, "result.json"), "w"), indent=1)
        return res
    finally:
        cl.stop()

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("scenario"); ap.add_argument("--preset", default="release")
    ap.add_argument("--out", default=None); ap.add_argument("--set", nargs="*", default=[])
    a = ap.parse_args()
    sc = json.load(open(a.scenario))
    for kv in a.set:
        k, v = kv.split("=", 1)
        try: v = json.loads(v)
        except Exception: pass
        d = sc
        *path, last = k.split('.')
        for q in path: d = d[q]
        d[last] = v
    out = a.out or os.path.join(C.ROOT, "results", "scratch", sc["name"])
    r = run(sc, a.preset, out)
    print(json.dumps({k: r[k] for k in ("pre_goodput", "stuck", "recovery_s", "post_goodput_median_first60", "observed_post_s")}))
    print(r["loadgen_summary"])
