#!/usr/bin/env python3
"""Aggregate a matrix directory (strategy_rN/) into a markdown table: median [min-max] over reps.
usage: report.py RESULTS_DIR [--md out.md]"""
import glob, json, os, re, statistics, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analysis as A

def last_row(path):
    rows = [json.loads(l) for l in open(path)]
    return rows[-1]

def run_metrics(d):
    r = json.load(open(os.path.join(d, "result.json")))
    sc = r["scenario"]
    out = {"stuck": r["stuck"], "recovery_s": r["recovery_s"], "pre": r["pre_goodput"]}
    lg = r.get("loadgen", {})
    sent, ok = lg.get("sent", 0), lg.get("ok", 0)
    out["goodput_frac"] = ok / sent if sent else None
    for k in ("p50_ms", "p99_ms", "p999_ms"): out[k] = lg.get(k)
    out["amp_bottom"] = r.get("amplification_during_trigger")
    out["amp_bottom_overall"] = r.get("amplification_overall")
    # attempts per original request across all sidecars (retry storm indicator), whole run
    row = last_row(os.path.join(d, "tiers.jsonl"))
    att = sum(v.get("egress_attempts", 0) for k, v in row.items() if k != "t" and isinstance(v, dict))
    req = sum(v.get("egress_requests", 0) for k, v in row.items() if k != "t" and isinstance(v, dict))
    out["attempts_per_req"] = att / req if req else None
    # post-trigger goodput in the first 60 s
    g, _ = A.load_goodput(os.path.join(d, "loadgen.csv"))
    t_end = sc["pre_s"] + sc["trigger"]["duration_s"]
    post = g[t_end:t_end + 60]
    out["post60_goodput_frac"] = (statistics.mean(post) / r["pre_goodput"]) if post and r["pre_goodput"] else None
    # false rejects (shadow runs)
    tot = sum(v.get("would_reject_deadline", 0) for k, v in row.items() if isinstance(v, dict) and k != "t")
    fr = sum(v.get("would_reject_but_met_deadline", 0) for k, v in row.items() if isinstance(v, dict) and k != "t")
    out["would_reject"], out["false_reject"] = tot, fr
    # duplicates (non-idempotent test): executions beyond distinct request ids at the bottom
    bt = row.get(f"tier{sc['depth']}", {})
    if "post_exec" in bt:
        out["post_exec"], out["post_distinct"] = bt["post_exec"], bt.get("post_distinct", 0)
        out["duplicates"] = bt["post_exec"] - bt.get("post_distinct", 0)
    return out

def fmt(vals, f="{:.1f}"):
    vals = [v for v in vals if v is not None]
    if not vals: return "n/a"
    if len(vals) == 1: return f.format(vals[0])
    return f"{f.format(statistics.median(vals))} [{f.format(min(vals))}-{f.format(max(vals))}]"

def main(root, md=None):
    groups = {}
    for d in sorted(glob.glob(os.path.join(root, "*_r*"))):
        if not os.path.exists(os.path.join(d, "result.json")): continue
        name = re.sub(r"_r\d+$", "", os.path.basename(d))
        groups.setdefault(name, []).append(run_metrics(d))
    lines = ["| strategy | runs | stuck runs | recovery s (None = not within window) | goodput during+after (frac of sent) | goodput 60s after trigger (frac of pre) | attempts/request | p99 ms (ok) | p99.9 ms (ok) |",
             "|---|---|---|---|---|---|---|---|---|"]
    for name, ms in groups.items():
        rec = [m["recovery_s"] for m in ms]
        rec_s = ", ".join("never" if x is None else str(x) for x in rec)
        lines.append(f"| {name} | {len(ms)} | {sum(m['stuck'] for m in ms)}/{len(ms)} | {rec_s} | {fmt([m['goodput_frac'] for m in ms], '{:.3f}')} | "
                     f"{fmt([m['post60_goodput_frac'] for m in ms], '{:.2f}')} | {fmt([m['attempts_per_req'] for m in ms], '{:.2f}')} | "
                     f"{fmt([m['p99_ms'] for m in ms], '{:.0f}')} | {fmt([m['p999_ms'] for m in ms], '{:.0f}')} |")
    text = "\n".join(lines)
    sh = {n: ms for n, ms in groups.items() if "shadow" in n and any(m["would_reject"] for m in ms)}
    if sh:  # only meaningful in shadow runs: estimator-rejected requests were admitted and observed
        text += "\n\nShadow-mode estimator rejects that would have met their deadline (false rejects) / all estimator rejects: " + "; ".join(
            f"{n}: {sum(m['false_reject'] for m in ms)}/{sum(m['would_reject'] for m in ms)}" for n, ms in sh.items())
    if any("duplicates" in m for ms in groups.values() for m in ms):
        text += "\n\nDuplicate executions (POST /counter): " + "; ".join(
            f"{n}: {fmt([m.get('duplicates') for m in ms], '{:.0f}')} of {fmt([m.get('post_distinct') for m in ms], '{:.0f}')} distinct" for n, ms in groups.items())
    print(text)
    if md: open(md, "w").write(text + "\n")

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[sys.argv.index("--md") + 1] if "--md" in sys.argv else None)
