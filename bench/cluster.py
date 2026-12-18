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
    """Linear chain tier1 -> ... -> tierN (bottom, PostgreSQL).
    mode "inapp":   no sidecars; tiers retry in-app (M3 reproduction harness).
    mode "sidecar": edge sidecar -> [sidecar_i | app_i] ...; apps have no retry logic."""
    def __init__(self, preset, depth, mid_workers, mid_ms, bottom_workers, bottom_ms,
                 mode="inapp", policy="b0", attempts=1, backoff_jitter=False, attempt_timeout_ms=500,
                 admission=False, sched="fifo", deadline_aware=True, shadow=False, queue_cap=64,
                 initial_retries=2, base_port=8100, logdir=None, extra_sidecar_args=None):
        self.preset, self.depth, self.mode, self.policy = preset, depth, mode, policy
        self.procs = []
        self.logdir = logdir or "/tmp"
        self.base = base_port
        self.cfg = dict(mid_workers=mid_workers, mid_ms=mid_ms, bottom_workers=bottom_workers,
                        bottom_ms=bottom_ms, attempts=attempts, backoff_jitter=backoff_jitter,
                        attempt_timeout_ms=attempt_timeout_ms, admission=admission, sched=sched,
                        deadline_aware=deadline_aware, shadow=shadow, queue_cap=queue_cap,
                        initial_retries=initial_retries)
        self.extra = extra_sidecar_args or []
        # port plan
        if mode == "sidecar":
            self.app_ports = [base_port + 10 * i + 1 for i in range(1, depth + 1)]
            self.sidecar_ports = [base_port + 10 * i for i in range(1, depth + 1)]
            self.egress_ports = [base_port + 10 * i + 2 for i in range(1, depth + 1)]
            self.edge_port = base_port
        else:
            self.app_ports = [base_port + i for i in range(1, depth + 1)]
            self.sidecar_ports, self.egress_ports, self.edge_port = [], [], None

    def _spawn(self, argv, name):
        log = open(os.path.join(self.logdir, f"{name}.log"), "w")
        p = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT)
        self.procs.append(p)
        return p

    def _wait(self, port, what):
        deadline = time.time() + 20
        while True:
            try:
                http(port, "/admin/health"); return
            except Exception:
                if time.time() > deadline: raise RuntimeError(f"{what} on {port} did not start")
                time.sleep(0.1)

    def start(self):
        c = self.cfg
        tier_bin = bin_path("brake_tier", self.preset)
        sc_bin = bin_path("brake_sidecar", self.preset)
        for i in range(self.depth, 0, -1):  # bottom first
            idx = i - 1
            bottom = (i == self.depth)
            workers = c["bottom_workers"] if bottom else c["mid_workers"]
            argv = [tier_bin, "--port", str(self.app_ports[idx]), "--name", f"tier{i}", "--workers", str(workers),
                    "--service-ms", str(c["bottom_ms"] if bottom else c["mid_ms"])]
            if bottom:
                argv += ["--db", DB]
            else:
                if self.mode == "sidecar":
                    argv += ["--downstream", f"127.0.0.1:{self.egress_ports[idx]}", "--attempts", "1"]
                else:
                    argv += ["--downstream", f"127.0.0.1:{self.app_ports[idx + 1]}", "--attempts", str(c["attempts"]),
                             "--attempt-timeout-ms", str(c["attempt_timeout_ms"])]
                    if c["backoff_jitter"]: argv.append("--backoff-jitter")
            self._spawn(argv, f"tier{i}")
            if self.mode == "sidecar":
                sa = [sc_bin, "--name", f"sidecar{i}", "--ingress-port", str(self.sidecar_ports[idx]),
                      "--app-port", str(self.app_ports[idx]), "--policy", self.policy,
                      "--attempts", str(c["attempts"]), "--attempt-timeout-ms", str(c["attempt_timeout_ms"]),
                      "--seed", str(i)]
                if not bottom:
                    sa += ["--egress-port", str(self.egress_ports[idx]),
                           "--downstream", f"127.0.0.1:{self.sidecar_ports[idx + 1]}"]
                if c["admission"]:
                    sa += ["--admission", "on", "--max-inflight", str(workers), "--queue-cap", str(c["queue_cap"]),
                           "--sched", c["sched"], "--deadline-aware", "on" if c["deadline_aware"] else "off"]
                    if c["shadow"]: sa.append("--shadow")
                self._spawn(sa + self.extra, f"sidecar{i}")
        if self.mode == "sidecar":
            ea = [sc_bin, "--name", "edge", "--edge", "--ingress-port", str(self.edge_port),
                  "--downstream", f"127.0.0.1:{self.sidecar_ports[0]}", "--policy", self.policy,
                  "--attempts", str(c["attempts"]), "--attempt-timeout-ms", str(c["attempt_timeout_ms"]),
                  "--initial-retries", str(c["initial_retries"]), "--seed", "99"]
            self._spawn(ea + self.extra, "edge")
            self._wait(self.edge_port, "edge")
            for p in self.sidecar_ports: self._wait(p, "sidecar")
        for p in self.app_ports: self._wait(p, "tier")
        time.sleep(1.0)  # let worker DB connections establish

    @property
    def entry_port(self): return self.edge_port if self.mode == "sidecar" else self.app_ports[0]
    @property
    def bottom_port(self): return self.app_ports[-1]
    @property
    def ports(self): return self.app_ports  # fault/metrics targets (apps)

    def fault(self, port, **kw):
        q = "&".join(f"{k}={v}" for k, v in kw.items())
        http(port, "/admin/fault?" + q, "POST")

    def metrics(self, port):
        return json.loads(http(port, "/admin/metrics"))

    def all_metrics(self):
        row = {}
        for i, p in enumerate(self.app_ports, 1):
            try:
                m = self.metrics(p); row[f"tier{i}"] = {**m["counters"], **m["gauges"]}
            except Exception: pass
        if self.mode == "sidecar":
            for name, p in [("edge", self.edge_port)] + [(f"sidecar{i}", q) for i, q in enumerate(self.sidecar_ports, 1)]:
                try:
                    m = self.metrics(p); row[name] = {**m["counters"], **m["gauges"]}
                except Exception: pass
        return row

    def stop(self):
        for p in self.procs:
            if p.poll() is None: p.send_signal(signal.SIGTERM)
        for p in self.procs:
            try: p.wait(timeout=5)
            except subprocess.TimeoutExpired: p.kill()
        self.procs = []

def socket_load():
    out = subprocess.run(["netstat", "-an", "-p", "tcp"], capture_output=True, text=True).stdout
    return sum(1 for l in out.splitlines() if "ESTABLISHED" in l or "TIME_WAIT" in l or "SYN_SENT" in l or "FIN_WAIT" in l)

def wait_quiet(limit=1500, timeout=180):
    """macOS has ~16k ephemeral ports; wait for the previous run's sockets to drain."""
    t = time.time()
    while socket_load() > limit and time.time() - t < timeout: time.sleep(2)
    return socket_load()

def env_record():
    def sh(*a):
        try: return subprocess.check_output(a, text=True, stderr=subprocess.DEVNULL).strip()
        except Exception: return "unknown"
    return {"platform": platform.platform(), "machine": platform.machine(),
            "cpu": sh("sysctl", "-n", "machdep.cpu.brand_string"), "ncpu": sh("sysctl", "-n", "hw.ncpu"),
            "mem_bytes": sh("sysctl", "-n", "hw.memsize"), "compiler": sh("c++", "--version").splitlines()[0] if sh("c++", "--version") != "unknown" else "unknown",
            "git_sha": sh("git", "-C", ROOT, "rev-parse", "HEAD"), "git_dirty": bool(sh("git", "-C", ROOT, "status", "--porcelain")),
            "note": "macOS native processes, dev-only; NOT Linux/EC2; no CPU limits enforced"}
