"""Process orchestration for the macOS testbed (native processes; only Postgres is in Docker)."""
import json, os, signal, subprocess, sys, time, threading, urllib.request, platform

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DB = "host=127.0.0.1 port=55432 user=brake password=brake dbname=brake"

def bin_path(name, preset):
    return os.path.join(ROOT, "build", preset, "src", name)

def http(port, path, method="GET", timeout=2):
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", method=method, data=b"" if method == "POST" else None)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read().decode()

class Cluster:
    """Linear chain tier1 -> ... -> tierN(bottom, PostgreSQL). Optional sidecars added in M4."""
    def __init__(self, preset, depth, mid_workers, mid_ms, bottom_workers, bottom_ms,
                 attempts=1, backoff_jitter=False, attempt_timeout_ms=500, base_port=8100, logdir=None):
        self.preset, self.depth = preset, depth
        self.procs, self.ports = [], []
        self.logdir = logdir or "/tmp"
        self.base = base_port
        self.cfg = dict(mid_workers=mid_workers, mid_ms=mid_ms, bottom_workers=bottom_workers,
                        bottom_ms=bottom_ms, attempts=attempts, backoff_jitter=backoff_jitter,
                        attempt_timeout_ms=attempt_timeout_ms)

    def _spawn(self, argv, name):
        log = open(os.path.join(self.logdir, f"{name}.log"), "w")
        p = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT)
        self.procs.append(p)
        return p

    def start(self):
        c = self.cfg
        tier_bin = bin_path("brake_tier", self.preset)
        for i in range(self.depth, 0, -1):  # start bottom first
            port = self.base + i
            argv = [tier_bin, "--port", str(port), "--name", f"tier{i}"]
            if i == self.depth:
                argv += ["--workers", str(c["bottom_workers"]), "--service-ms", str(c["bottom_ms"]), "--db", DB]
            else:
                argv += ["--workers", str(c["mid_workers"]), "--service-ms", str(c["mid_ms"]),
                         "--downstream", f"127.0.0.1:{port + 1}", "--attempts", str(c["attempts"]),
                         "--attempt-timeout-ms", str(c["attempt_timeout_ms"])]
                if c["backoff_jitter"]:
                    argv.append("--backoff-jitter")
            self._spawn(argv, f"tier{i}")
        self.ports = [self.base + i for i in range(1, self.depth + 1)]
        deadline = time.time() + 20
        for port in self.ports:
            while True:
                try:
                    http(port, "/admin/health"); break
                except Exception:
                    if time.time() > deadline: raise RuntimeError(f"tier on {port} did not start")
                    time.sleep(0.1)
        time.sleep(1.0)  # let worker DB connections establish

    @property
    def entry_port(self): return self.ports[0]
    @property
    def bottom_port(self): return self.ports[-1]

    def fault(self, port, **kw):
        q = "&".join(f"{k}={v}" for k, v in kw.items())
        http(port, "/admin/fault?" + q, "POST")

    def metrics(self, port):
        return json.loads(http(port, "/admin/metrics"))

    def stop(self):
        for p in self.procs:
            if p.poll() is None: p.send_signal(signal.SIGTERM)
        for p in self.procs:
            try: p.wait(timeout=5)
            except subprocess.TimeoutExpired: p.kill()
        self.procs = []

def env_record():
    def sh(*a):
        try: return subprocess.check_output(a, text=True, stderr=subprocess.DEVNULL).strip()
        except Exception: return "unknown"
    return {"platform": platform.platform(), "machine": platform.machine(),
            "cpu": sh("sysctl", "-n", "machdep.cpu.brand_string"), "ncpu": sh("sysctl", "-n", "hw.ncpu"),
            "mem_bytes": sh("sysctl", "-n", "hw.memsize"), "compiler": sh("c++", "--version").splitlines()[0] if sh("c++", "--version") != "unknown" else "unknown",
            "git_sha": sh("git", "-C", ROOT, "rev-parse", "HEAD"), "git_dirty": bool(sh("git", "-C", ROOT, "status", "--porcelain")),
            "note": "macOS native processes, dev-only; NOT Linux/EC2; no CPU limits enforced"}
