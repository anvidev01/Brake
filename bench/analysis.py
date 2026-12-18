"""Pure analysis helpers (stdlib only). Definitions follow spec 7.3."""
import csv, statistics

def load_goodput(path):
    rows = list(csv.DictReader(open(path)))
    n = max(int(r["t"]) for r in rows) + 1
    g = [0] * n
    for r in rows:
        g[int(r["t"])] = int(r["ok"])
    return g, rows

def pre_fault_goodput(g, warm_skip, trigger_start):
    window = g[warm_skip:trigger_start]
    return statistics.median(window) if window else 0.0

def stuck_and_recovery(g, pre, trigger_end, stuck_threshold=0.8, stuck_window_s=60, sustain_s=5):
    """Returns dict(stuck, recovery_s, post_goodput_median).
    stuck: goodput stays below threshold*pre for every second in (trigger_end, trigger_end+stuck_window_s]
    (requires that much observed data). recovery_s: first t >= trigger_end where goodput >= threshold*pre
    for sustain_s consecutive seconds; None if never within observed data."""
    thr = stuck_threshold * pre
    post = g[trigger_end:]
    rec = None
    for i in range(len(post) - sustain_s + 1):
        if all(x >= thr for x in post[i:i + sustain_s]):
            rec = i
            break
    window = post[:stuck_window_s]
    observed_enough = len(post) >= stuck_window_s
    stuck = observed_enough and all(x < thr for x in window[5:] or window)
    return {"pre_goodput": pre, "threshold": thr, "stuck": stuck, "recovery_s": rec,
            "post_goodput_median_first60": statistics.median(window) if window else None,
            "observed_post_s": len(post)}
