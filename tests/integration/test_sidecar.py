#!/usr/bin/env python3
"""Integration tests: real brake_sidecar processes against Python mock apps/downstreams.
usage: test_sidecar.py <path-to-brake_sidecar>"""
import http.client, json, socket, subprocess, sys, threading, time, unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SIDECAR = sys.argv.pop(1) if len(sys.argv) > 1 else "build/debug/src/brake_sidecar"

def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p

class Mock:
    """Records requests; `script` is a callable(req_index, headers, method) -> (status, headers, delay_s)."""
    def __init__(self, script=None):
        self.reqs, self.lock = [], threading.Lock()
        self.script = script or (lambda i, h, m: (200, {}, 0))
        outer = self
        class H(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            def log_message(self, *a): pass
            def _do(self):
                n = int(self.headers.get("content-length") or 0)
                if n: self.rfile.read(n)
                with outer.lock:
                    i = len(outer.reqs)
                    outer.reqs.append({"method": self.command, "path": self.path, "h": {k.lower(): v for k, v in self.headers.items()}, "t": time.time()})
                status, hdrs, delay = outer.script(i, outer.reqs[i]["h"], self.command)
                if status == -1:  # executed, but the response is lost: drop the connection silently
                    self.close_connection = True; return
                if delay: time.sleep(delay)
                self.send_response(status)
                for k, v in hdrs.items(): self.send_header(k, v)
                self.send_header("content-length", "2"); self.end_headers(); self.wfile.write(b"ok")
            do_GET = do_POST = do_PUT = do_DELETE = _do
        self.srv = ThreadingHTTPServer(("127.0.0.1", 0), H)
        self.srv.daemon_threads = True
        self.port = self.srv.server_address[1]
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
    def close(self): self.srv.shutdown(); self.srv.server_close()

class Side:
    def __init__(self, *args):
        self.ingress = free_port()
        self.p = subprocess.Popen([SIDECAR, "--ingress-port", str(self.ingress), *map(str, args)], stdout=subprocess.PIPE, text=True)
        line = self.p.stdout.readline()
        assert line.startswith("READY"), line
    def close(self): self.p.terminate(); self.p.wait(timeout=5); self.p.stdout.close()
    def metrics(self):
        c = http.client.HTTPConnection("127.0.0.1", self.ingress, timeout=5); c.request("GET", "/admin/metrics")
        return json.loads(c.getresponse().read())["counters"]

def req(port, method="GET", path="/x", headers=None, body=None, timeout=10):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    c.request(method, path, body=body, headers=headers or {})
    r = c.getresponse(); data = r.read()
    out = (r.status, {k.lower(): v for k, v in r.getheaders()}, data); c.close(); return out

class T(unittest.TestCase):
    def setUp(self): self.cleanup = []
    def tearDown(self):
        for x in reversed(self.cleanup): x.close()
    def mock(self, script=None): m = Mock(script); self.cleanup.append(m); return m
    def side(self, *a): s = Side(*a); self.cleanup.append(s); return s
    def egress_sidecar(self, policy, mock, **kw):
        eg = free_port()
        s = self.side("--policy", policy, "--egress-port", eg, "--downstream", f"127.0.0.1:{mock.port}",
                      "--attempts", kw.get("attempts", 3), "--attempt-timeout-ms", kw.get("timeout", 300))
        return s, eg

    def test_edge_strips_client_headers_and_mints(self):
        m = self.mock()
        s = self.side("--edge", "--policy", "k3", "--downstream", f"127.0.0.1:{m.port}")
        st, _, _ = req(s.ingress, headers={"x-brake-retries": "99", "x-brake-deadline-ms": "5",
                                           "x-brake-executed": "yes", "x-brake-t0": "1", "idempotency-key": "k1"})
        self.assertEqual(st, 200)
        h = m.reqs[0]["h"]
        self.assertEqual(h["x-brake-retries"], "2")
        self.assertTrue(990 <= int(h["x-brake-deadline-ms"]) <= 1000)
        self.assertNotIn("x-brake-executed", h); self.assertNotIn("x-brake-t0", h)
        self.assertEqual(h["idempotency-key"], "k1")

    def test_zero_or_malformed_budget_never_blocks_first_attempt(self):
        for bad in ["0", "abc", "-1", "99999999999", ""]:
            m = self.mock()
            s = self.side("--policy", "k3", "--app-port", m.port, "--admission", "on", "--max-inflight", 4)
            st, _, _ = req(s.ingress, headers={"x-brake-retries": bad, "x-brake-deadline-ms": "500"})
            self.assertEqual(st, 200, bad)
            self.assertEqual(len(m.reqs), 1, bad)
            self.assertEqual(m.reqs[0]["h"]["x-brake-retries"], "0", bad)

    def test_malformed_deadline_gets_default_and_zero_budget(self):
        m = self.mock(); s = self.side("--policy", "k3", "--app-port", m.port)
        st, _, _ = req(s.ingress, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "xyz"})
        self.assertEqual(st, 200)
        h = m.reqs[0]["h"]
        self.assertEqual(h["x-brake-retries"], "0"); self.assertTrue(900 <= int(h["x-brake-deadline-ms"]) <= 1000)

    def test_get_retried_on_502_with_decreasing_budget(self):
        m = self.mock(lambda i, h, mt: (502, {}, 0))
        s, eg = self.egress_sidecar("k1", m)
        st, _, _ = req(eg, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(st, 502)
        self.assertEqual([r["h"]["x-brake-retries"] for r in m.reqs], ["2", "1", "0"])  # 1 + 2 retries
        dl = [int(r["h"]["x-brake-deadline-ms"]) for r in m.reqs]
        self.assertEqual(dl, sorted(dl, reverse=True))

    def test_zero_budget_means_no_retry_but_first_attempt_is_sent(self):
        m = self.mock(lambda i, h, mt: (502, {}, 0))
        s, eg = self.egress_sidecar("k3", m)
        req(eg, headers={"x-brake-retries": "0", "x-brake-deadline-ms": "1000"})
        self.assertEqual(len(m.reqs), 1)

    def test_post_without_key_not_retried_with_key_retried(self):
        m = self.mock(lambda i, h, mt: (502, {}, 0))
        s, eg = self.egress_sidecar("k3", m)
        req(eg, "POST", body="x", headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(len(m.reqs), 1)
        req(eg, "POST", body="x", headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000", "idempotency-key": "abc"})
        self.assertEqual(len(m.reqs), 4)  # +3 attempts
        self.assertTrue(all(r["h"].get("idempotency-key") == "abc" for r in m.reqs[1:]))

    def test_naive_b1_retries_post_without_key(self):
        m = self.mock(lambda i, h, mt: (502, {}, 0))
        s, eg = self.egress_sidecar("b1", m)
        req(eg, "POST", body="x", headers={"x-brake-retries": "0", "x-brake-deadline-ms": "1000"})
        self.assertEqual(len(m.reqs), 3)  # the danger Brake avoids

    def test_shed_is_terminal_and_marker_passes_through(self):
        m = self.mock(lambda i, h, mt: (503, {"x-brake-executed": "no"}, 0))
        s, eg = self.egress_sidecar("k3", m)
        st, hd, _ = req(eg, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(st, 503); self.assertEqual(hd.get("x-brake-executed"), "no")
        self.assertEqual(len(m.reqs), 1)
        self.assertEqual(s.metrics().get("shed_received"), 1)

    def test_plain_503_is_retried(self):
        m = self.mock(lambda i, h, mt: (503, {}, 0) if i == 0 else (200, {}, 0))
        s, eg = self.egress_sidecar("k3", m)
        st, _, _ = req(eg, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(st, 200); self.assertEqual(len(m.reqs), 2)

    def test_expired_deadline_is_not_sent(self):
        m = self.mock()
        s, eg = self.egress_sidecar("k3", m)
        st, hd, _ = req(eg, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "0"})
        self.assertEqual(len(m.reqs), 0); self.assertEqual(st, 503); self.assertEqual(hd.get("x-brake-executed"), "no")

    def test_connection_refused_is_retryable_even_for_post(self):
        dead = free_port()
        eg = free_port()
        s = self.side("--policy", "k3", "--egress-port", eg, "--downstream", f"127.0.0.1:{dead}")
        st, _, _ = req(eg, "POST", body="x", headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(st, 502)
        self.assertEqual(s.metrics().get("egress_attempts"), 3)  # provably not executed => safe

    def test_service_wide_budget_caps_retry_volume_k2(self):
        m = self.mock(lambda i, h, mt: (502, {}, 0))
        s, eg = self.egress_sidecar("k2", m)
        n = 200
        for _ in range(n): req(eg, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        retries = len(m.reqs) - n
        self.assertLessEqual(retries, 10 + 0.1 * n + 1)   # floor*window + ratio*requests
        self.assertGreater(retries, 10)

    def test_per_attempt_timeout_then_retry(self):
        m = self.mock(lambda i, h, mt: (200, {}, 1.0 if i == 0 else 0))
        s, eg = self.egress_sidecar("k3", m, timeout=150)
        t = time.time()
        st, _, _ = req(eg, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(st, 200); self.assertEqual(len(m.reqs), 2); self.assertLess(time.time() - t, 0.9)

    def test_admission_bounds_queue_and_sheds_with_not_executed_marker(self):
        m = self.mock(lambda i, h, mt: (200, {}, 0.4))
        s = self.side("--policy", "k4", "--app-port", m.port, "--admission", "on", "--max-inflight", 1,
                      "--queue-cap", 1, "--deadline-aware", "off")
        res = []
        def go(): res.append(req(s.ingress, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "5000"}))
        ts = [threading.Thread(target=go) for _ in range(5)]
        for t in ts: t.start(); time.sleep(0.03)
        for t in ts: t.join()
        statuses = sorted(r[0] for r in res)
        self.assertEqual(statuses.count(200), 2)  # one running + one queued
        shed = [r for r in res if r[0] == 503]
        self.assertEqual(len(shed), 3)
        self.assertTrue(all(r[1].get("x-brake-executed") == "no" for r in shed))
        self.assertEqual(len(m.reqs), 2)  # shed requests never reached the app

    def test_expired_in_queue_is_never_processed(self):
        m = self.mock(lambda i, h, mt: (200, {}, 0.5))
        s = self.side("--policy", "k4", "--app-port", m.port, "--admission", "on", "--max-inflight", 1,
                      "--queue-cap", 10, "--deadline-aware", "off")
        res = []
        t1 = threading.Thread(target=lambda: res.append(req(s.ingress, headers={"x-brake-retries": "0", "x-brake-deadline-ms": "5000"})))
        t1.start(); time.sleep(0.05)
        st, hd, _ = req(s.ingress, headers={"x-brake-retries": "0", "x-brake-deadline-ms": "150"})
        t1.join()
        self.assertEqual(st, 503); self.assertEqual(hd.get("x-brake-executed"), "no")
        self.assertEqual(len(m.reqs), 1)  # the expired request never reached the app
        self.assertEqual(s.metrics().get("dropped_expired"), 1)

    def test_deadline_is_reduced_by_time_spent_in_app(self):
        down = self.mock()
        eg = free_port()
        s = self.side("--policy", "k3", "--egress-port", eg, "--downstream", f"127.0.0.1:{down.port}", "--app-port", 1)
        # Emulate an app that sleeps, then calls the egress forwarding all x-brake-* headers.
        seen = {}
        def app_script(i, h, mt):
            seen.update(h); time.sleep(0.2)
            fwd = {k: v for k, v in h.items() if k.startswith("x-brake-")}
            req(eg, headers=fwd); return (200, {}, 0)
        app = self.mock(app_script)
        s2 = self.side("--policy", "k3", "--egress-port", free_port(), "--app-port", app.port)
        # use s (egress to downstream) for the app's outbound call instead:
        def app_script2(i, h, mt):
            time.sleep(0.2)
            req(eg, headers={k: v for k, v in h.items() if k.startswith("x-brake-")}); return (200, {}, 0)
        app.script = app_script2
        st, _, _ = req(s2.ingress, headers={"x-brake-retries": "2", "x-brake-deadline-ms": "1000"})
        self.assertEqual(st, 200)
        dl = int(down.reqs[0]["h"]["x-brake-deadline-ms"])
        self.assertLess(dl, 810); self.assertGreater(dl, 700)  # ~1000 - 200ms app time - margin

    def test_upstream_connection_cap_queues_instead_of_opening_more(self):
        active, peak, lock = [0], [0], threading.Lock()
        def script(i, h, mt):
            with lock: active[0] += 1; peak[0] = max(peak[0], active[0])
            time.sleep(0.2)
            with lock: active[0] -= 1
            return (200, {}, 0)
        m = self.mock(script)
        eg = free_port()
        s = self.side("--policy", "b0", "--egress-port", eg, "--downstream", f"127.0.0.1:{m.port}", "--max-upstream-conns", 1, "--attempt-timeout-ms", 3000)
        res = []
        ts = [threading.Thread(target=lambda: res.append(req(eg, headers={"x-brake-retries": "0", "x-brake-deadline-ms": "5000"})[0])) for _ in range(3)]
        t = time.time()
        for x in ts: x.start()
        for x in ts: x.join()
        self.assertEqual(res, [200, 200, 200]); self.assertEqual(peak[0], 1); self.assertGreater(time.time() - t, 0.55)

    def test_lost_response_on_pooled_connection_never_duplicates_a_post(self):
        m = self.mock(lambda i, h, mt: (200, {}, 0) if i == 0 else (-1, {}, 0))
        eg = free_port()
        s = self.side("--policy", "k3", "--egress-port", eg, "--downstream", f"127.0.0.1:{m.port}")
        hdr = {"x-brake-retries": "2", "x-brake-deadline-ms": "1000"}
        self.assertEqual(req(eg, "GET", headers=hdr)[0], 200)          # leaves a pooled keep-alive connection
        st, _, _ = req(eg, "POST", body="x", headers=hdr)              # executed downstream, response lost
        self.assertEqual(st, 502)
        self.assertEqual(len(m.reqs), 2)                               # no transparent resend of the POST

    def test_connection_close_is_honoured(self):
        m = self.mock(); s = self.side("--policy", "k3", "--app-port", m.port)
        c = http.client.HTTPConnection("127.0.0.1", s.ingress, timeout=5)
        c.request("GET", "/x", headers={"Connection": "close"})
        r = c.getresponse(); r.read()
        self.assertEqual(r.status, 200); self.assertEqual((r.getheader("connection") or "").lower(), "close")
        c.close()

    def test_unknown_policy_rejected(self):
        p = subprocess.run([SIDECAR, "--policy", "nope", "--ingress-port", "0"], capture_output=True, text=True, timeout=5)
        self.assertNotEqual(p.returncode, 0)

if __name__ == "__main__":
    unittest.main(verbosity=2)
