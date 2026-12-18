# Brake: Project Specification

**A C++20 sidecar and testbed for preventing retry storms and metastable failures in distributed systems**

Version 1.0 · 2026-12-18 · Owner: Anvi Singh
Status: finalized design. This file is the single source of truth for implementation. Any change to scope or architecture must be recorded in section 10 (Change log) with a reason.

---

## 0. How to read this document

- **[v1]** is built in the four-week window.
- **[Deferred]** is a good idea that is deliberately not built now.
- **[Rejected]** was considered and ruled out, with the reason.
- Numbers marked *(default)* are starting values to be tuned in Week 3 and then frozen. They are not claims.
- Nothing in this document is a result. Results come only from the benchmark runs in section 7.

---

## 1. Problem statement

### 1.1 The problem
When a service slows down or fails, its callers retry. Each retry is extra load on a service that is already struggling. Calls pass through several layers, and each layer retries independently, so the load multiplies: with *A* attempts per layer and *L* layers, the bottom service can receive up to **A^L** calls for one user request (3 attempts across 4 layers is 81).

The result is a **metastable failure**: the original trigger (a slow database, a brief network fault) goes away, but the system stays broken because retries and queued work keep the load above capacity. It does not recover on its own.

### 1.2 Why it matters (evidence)
- An OSDI 2022 study of 22 metastable failures at 11 organisations found retry amplification was the most common sustaining effect, in over 50% of the incidents. (Read the paper before quoting this. It was reached via secondary sources.)
- Amazon's own Builders' Library states that retries can delay recovery by keeping load high after the original problem is resolved, and that there is almost no way to coordinate retries across all clients.
- Public incidents cited in recent surveys (Slack 2022, plus recent AWS and Azure events) fit the pattern. Details are secondhand. Verify against the primary postmortems before citing.

### 1.3 Why existing fixes fall short
Mainstream fixes are mostly **local** to one client or one hop:
- gRPC retry throttling: a per-server token bucket.
- Finagle `RetryBudget` and Envoy retry budgets: per-client ratios and concurrency caps.
- Google SRE adaptive throttling: client-side, based on observed accept ratio.
- Backoff with jitter: spreads retries in time but does not bound them.

A hop that limits only its own retries does not know what the layers above and below it are doing, so retries still compound along the chain. Server-side, overloaded services often spend capacity on requests whose callers have already given up.

### 1.4 Prior art and what Brake does not claim
Service-wide retry budgets, deadline propagation and overload admission control are **all established** (Finagle, Envoy, gRPC, DAGOR at WeChat, IETF Idempotency-Key). Brake does **not** claim a new algorithm.

**Defensible claim:** an open C++20 implementation that combines these mechanisms with a propagated per-request retry budget, plus a reproducible head-to-head and ablation measurement of which mechanisms actually end a metastable failure.

---

## 2. Proposed solution

Brake is a **sidecar proxy** deployed beside each service, plus a **testbed** that reproduces the failure and measures mitigations. Applications contain no retry logic. They forward two headers, the same adoption cost as trace headers.

Brake combines five mechanisms:

1. A **per-request retry budget** carried in a header, so total retries along a path are bounded regardless of depth.
2. A **service-wide retry budget** per sidecar, so aggregate retry traffic stays a small fraction of original traffic even at high volume.
3. **Deadline-aware admission control** with a bounded queue, so overloaded services stop working on requests that cannot finish in time.
4. **Safe-retry rules**, so retries never cause unsafe duplicate execution.
5. **Secure budget propagation**, so budgets cannot increase downstream or be forged by clients.

The two budgets cover different failures. The per-request budget limits depth. The service-wide budget limits aggregate load when every request is failing.

---

## 3. Architecture

### 3.1 Topology
```
 client / load generator
        │  (untrusted headers)
        ▼
 ┌─────────────────┐
 │ EDGE SIDECAR    │  mint budget + deadline, strip client-supplied values
 └────────┬────────┘
          ▼
 ┌─ Service A ─────────────────────────────┐
 │ ingress listener → admission → queue    │
 │        ▼ (localhost)                     │
 │   app A ──► egress listener ──► retry    │
 │            (localhost)         engine    │
 └────────────────────────────┬────────────┘
                              ▼   (network, HTTP/1.1)
 ┌─ Service B ─ same structure ─┐ → … → Service N → PostgreSQL
```

Every service instance is `app + Brake sidecar`. The sidecar has two roles:
- **Ingress:** receives requests from other sidecars, validates headers, applies admission control, and forwards to the local app.
- **Egress:** receives the app's outbound calls on localhost, applies retry policy, and sends them to the destination sidecar.

### 3.2 Components
| Component | Responsibility |
|---|---|
| Header codec | Strict parse, validate, clamp and serialise the Brake headers |
| Budget manager | Per-request budget handling and the per-destination service-wide budget |
| Retry engine | Decides whether a failed attempt may be retried (safety, budgets, deadline) |
| Admission controller | Bounded queue, deadline check on arrival, drop-expired on dequeue, scheduling modes |
| Estimator | EWMA of service time and queue wait, used by admission |
| Edge module | Mints fresh budget and deadline, strips untrusted headers |
| Metrics | Counters and histograms exported for the benchmark harness |
| Testbed tier service | Tiny C++ server with configurable service time and worker count; forwards Brake headers |
| Bottom tier | Service backed by a real PostgreSQL query; also hosts the non-idempotent counter endpoint |
| Load generator | Open-loop (fixed arrival rate) HTTP load |
| Fault injector | Applies and removes a trigger (added latency or reduced capacity at a chosen tier) |
| Experiment runner | Runs the scenario matrix and writes raw results for analysis |

### 3.3 Technology stack
- **Language and build:** C++20, CMake, single static binary for the sidecar.
- **I/O:** epoll-based event loop (Linux). HTTP/1.1 only.
- **Testing:** unit and property tests, libFuzzer for the header parser, TSan and ASan runs, fault-injection scenario tests.
- **Packaging:** Docker and Docker Compose for local clusters.
- **Final benchmarks:** a handful of small EC2 instances with fixed CPU limits.
- **Bottom tier database:** PostgreSQL via libpq.
- **Development environment:** epoll is Linux-only. Develop and test in Docker on the Mac or on the Linux box. Never take timing numbers from Docker-on-Mac.

### 3.4 Wire protocol
| Header | Meaning |
|---|---|
| `x-brake-retries` | Remaining retries for this request path (non-negative integer, capped) |
| `x-brake-deadline-ms` | Remaining time in milliseconds. Each hop subtracts time it spent. No absolute timestamps, so no clock synchronisation is needed |
| `x-brake-executed: no` | Present on a shed (rejected) response. Guarantees the request was **not** executed |
| `Idempotency-Key` | Passed through unchanged. Used only by the safe-retry rules |

Shed responses use HTTP 503.

---

## 4. Core features

### 4.1 [v1] Dual retry budgets

**Per-request budget**
- The edge sidecar sets the initial value *(default 2)*.
- Each retry spends one unit. The remaining value is what the next hop receives.
- Monotonic: `outgoing = min(incoming, local cap)`. It can never increase.

**Service-wide budget (per egress sidecar, per destination)**
- Ratio-based: each original request deposits a fraction of a token; each retry spends one token *(defaults: 10% ratio, 10 s window, small per-second floor, bucket cap)*.
- **Local only.** No cross-sidecar coordination. A ratio needs none.
- A retry requires **both** budgets.

### 4.2 [v1] Correct budget semantics (invariant)
- **The first attempt is never gated by the retry budget.** `retries == 0` means "this hop may not retry", not "reject this request".
- Shedding is decided only by deadline and queue state, never by budget.
- Enforced as a property test: for any header value, including malformed ones, the first attempt reaches the application unless admission control sheds it.

### 4.3 [v1] Deadline-aware admission control and bounded queues
- Each sidecar limits concurrent in-flight requests to its app *(default = app worker count)*. Excess requests wait in a **bounded queue**.
- **On arrival:** reject if `remaining_deadline < estimated_queue_wait + estimated_service_time`. Estimates come from EWMAs.
- **On dequeue:** drop any request whose deadline has already expired.
- **Shed response:** 503 with `x-brake-executed: no`. Cheap: produced before reading the body.
- **Scheduling modes compared in the benchmarks:** (a) bounded FIFO, (b) bounded adaptive LIFO (switches to newest-first when queue delay exceeds a threshold), (c) deadline-aware admission on top of the better of (a) and (b).
- Report the **false-reject rate**: requests rejected that would have met their deadline.

### 4.4 [v1] Safe-retry rules
A retry is allowed only if **all** hold: the per-request budget has a unit left, the service-wide budget has a token, the remaining deadline covers another attempt, and the request is retry-safe:
- **Idempotent methods** (GET, HEAD, PUT, DELETE): retry on retryable failures.
- **POST (and other non-idempotent):** retry only if the caller supplied an `Idempotency-Key`, **or** the request provably did not execute (connection refused before send).
- **Retryable outcomes:** connection failure, per-attempt timeout (idempotent or keyed only), 502, 504, and 503 that is not a Brake shed.
- **Shed responses are terminal at the hop** (see 10.1).

### 4.5 [v1] Secure budget propagation
- **Edge:** mints fresh budget and deadline and strips any client-supplied Brake headers.
- **Interior:** enforces monotonicity (4.1) and clamps to local caps.
- **Strict parsing:** length and range limits, no duplicate headers. A malformed header yields **budget 0 and the default deadline**. The request is **not** rejected.
- The parser is fuzzed (libFuzzer) with sanitizers.
- **Trust boundary:** documented. Interior services are trusted not to strip the headers. A service that drops them is an application bug.

### 4.6 Scope status of everything else
| Item | Status | Reason |
|---|---|---|
| Global or distributed coordination of the service-wide budget | **[Rejected]** | A per-sidecar ratio needs no coordination. A distributed counter adds a hard problem for little gain |
| Server-side idempotency dedup store | **[Rejected]** for Brake. **[Deferred]** as a separate project | Needs shared, durable, consistent storage across replicas. A replica-local cache fails when a retry lands on another replica |
| HMAC-signed budget headers | **[Rejected]** | Key management and per-request cost for a threat that edge reset already covers |
| Priority classes and cross-tenant fairness | **[Deferred]** | DAGOR already covers priority-based admission. It would become a second project |
| EDF scheduling | **[Deferred]**. Optional ablation only if time remains | With similar deadlines it behaves like FIFO and can behave badly under overload |
| Parallel fan-out calls | **[Deferred]** | v1 topology is a linear chain, one downstream call per request |
| gRPC / HTTP/2 support | **[Deferred]** | HTTP/1.1 keeps the sidecar small |
| mTLS between sidecars | **[Deferred]** | Mentioned as the future trust-boundary mechanism |

---

## 5. Working mechanism: life of a request

Example: a 4-tier chain (A → B → C → DB service). Initial budget 2, deadline 1000 ms *(defaults)*.

1. **Client → edge sidecar.** Any `x-brake-*` headers from the client are stripped. The edge sets `x-brake-retries: 2` and `x-brake-deadline-ms: 1000`.
2. **Ingress at A.** The header codec validates. Malformed means budget 0 and default deadline. The admission controller checks `remaining_deadline` against the estimated wait plus service time.
   - Cannot make it: 503 + `x-brake-executed: no`, returned immediately.
   - Otherwise it is queued in the bounded queue. If the queue is full, shed.
3. **Dequeue.** If the deadline expired while waiting, drop it. Otherwise forward to app A on localhost with the headers.
4. **App A calls B.** The app forwards the headers on its outbound call to A's egress listener.
5. **Egress at A.** The retry engine sends the first attempt unconditionally, to B's sidecar, with the remaining deadline decreased by time already spent.
6. **Failure at B.** Suppose the attempt times out. The engine asks: is the request retry-safe (4.4)? Is there a per-request unit left? A service-wide token? Is there deadline left? If all yes, it retries. The budget drops to 1 and the retry carries `x-brake-retries: 1`. If any is no, it returns the failure upward with no retry.
7. **Ingress at B, C, DB service.** Each repeats steps 2 to 6. Because the remaining budget travels with the request, deeper tiers can retry at most what is left, so a path's total retries stay bounded no matter how many layers there are.
8. **Response.** The result returns up the chain. Each sidecar records latency, outcome, queue wait and retry decisions in metrics.

**Shed example:** if C is overloaded, C's sidecar returns 503 with `x-brake-executed: no` before any work happens. B's egress treats it as terminal at that hop and returns the failure upward. No retry is made against C.

---

## 6. Baselines and ablations

All strategies run in the **same sidecar binary** via a config flag, so they share the same code, I/O path and measurement.

| ID | Strategy |
|---|---|
| B0 | No retries |
| B1 | Naive retries (fixed attempts at every layer) |
| B2 | Exponential backoff with full jitter |
| B3 | gRPC-style per-client token bucket |
| B4 | Google-style adaptive throttling |
| B5 | Retry only at the edge |
| K1 | Brake: per-request budget only |
| K2 | Brake: service-wide budget only |
| K3 | Brake: dual budgets |
| K4 | Brake: dual budgets + admission control (full v1) |

Scheduling comparison (on K4): bounded FIFO vs adaptive LIFO vs deadline-aware.

---

## 7. Benchmarking strategy

### 7.1 Testbed
- **Chain depth:** default 4 tiers, swept from 2 to 5.
- **Bottom tier:** a real PostgreSQL-backed service.
- **Load generator:** **open-loop** (fixed arrival rate). Closed-loop load hides overload because clients slow down when the system does.
- **Environment:** development in Docker on Linux; final results from EC2 with fixed CPU limits. Record hardware, kernel, versions and configs with every result.

### 7.2 Fault injection
A scenario is: steady load, then a **trigger** (added latency or reduced capacity at one tier) for a fixed period, then trigger **removed**, then observe. Scenarios:
- Transient latency spike at the bottom tier.
- Capacity loss at a middle tier.
- A load burst without a fault.
- Retry-unsafe workload: POST to the non-idempotent counter endpoint under injected lost responses.

### 7.3 Metrics
| Metric | Meaning |
|---|---|
| Stuck state | Goodput stays below 80% of pre-fault goodput for more than 60 s *(default)* after the trigger is removed |
| Recovery time | Time from trigger removal until goodput returns to the healthy level |
| Goodput | Successful, deadline-meeting requests per second |
| Amplification factor | Calls arriving at the bottom tier per user request |
| Latency | p50, p99, p99.9 of successful requests |
| Healthy-path overhead | Added latency per hop with no faults |
| False-reject rate | Requests shed that would have met their deadline |
| Duplicate executions | Count of over-applied non-idempotent operations |
| Depth sweep | Amplification and recovery versus chain depth, 2 to 5 |

### 7.4 Experiments
1. **Reproduce the failure** with B1. Required gate for Week 1 (section 8).
2. **Head-to-head:** B0 to B5 versus K4, same scenarios, 5 or more runs each, report medians and spread.
3. **Ablation:** K1, K2, K3 and K4, isolating each mechanism.
4. **Scheduling:** FIFO versus adaptive LIFO versus deadline-aware.
5. **Depth sweep** (2 to 5 tiers) for B1, B5 and K4.
6. **Idempotency test:** duplicates under B1 versus K4.
7. **Parser fuzzing and invariant tests** pass, with TSan and ASan clean.

### 7.5 Reporting rules
- Report losses. If B5 or B4 beats Brake in a scenario, say so in the README.
- State that the services are a testbed, not production traffic.
- Do not quote any number that did not come from a recorded run on named hardware.

---

## 8. Four-week roadmap

Start after the exams end on 27 Dec 2026.

| Week | Focus | Deliverables | Exit criterion |
|---|---|---|---|
| **1** | Testbed and failure reproduction | Tier service, Postgres tier, open-loop load generator, fault injector, metrics, Docker Compose cluster | **Naive retries (B1) get stuck after the trigger is removed**, measured. If this will not reproduce, stop and rethink before writing the sidecar |
| **2** | Sidecar and baselines | epoll sidecar, header codec, retry engine with budget semantics, baselines B0 to B5 as config modes, property tests, parser fuzzing | Invariants pass; baselines run in the harness; the first baseline results exist |
| **3** | Brake mechanisms | Dual budgets, admission control, bounded queue, scheduling modes, safe-retry rules, idempotency test, defaults tuned then frozen | K1 to K4 working; sanitizers clean; ablation first pass |
| **4** | Evaluation and release | Full matrix on EC2, depth sweep, write-up, public repo with README and results | All section 7.4 experiments run; README states results and limits honestly |

**Cut list if behind schedule (in order):** EDF ablation, then depth beyond 4 tiers, then B4 (Google-style) baseline.
**Never cut:** the Week 1 reproduction, the ablation (K1 to K4), the overhead and false-reject measurements, the safe-retry test.

---

## 9. Definition of done

- Public repo with build instructions, one-command local cluster, and a README with the problem, design and limits.
- The failure is reproduced, and B0 to B5 and K1 to K4 are measured with recorded configs.
- Invariants (4.2) and monotonicity (4.5) are property-tested; the header parser is fuzzed; TSan and ASan are clean.
- Results tables come from named hardware and are reproducible from the repo.
- Resume bullets are written only from those recorded results.

---

## 10. Change log and clarifications

### 10.1 Clarification made while writing this spec
Two earlier statements appeared to conflict: "a shed response says do not retry" and "a shed is safe to retry even for POST because it never ran". Resolution: **both are true, and they answer different questions.**
- `x-brake-executed: no` answers *is it safe?* (yes, nothing ran).
- Whether to retry is governed by the budgets, and retrying against a service that just shed would amplify load. So **in v1 a shed is terminal at the hop that receives it.**
- The marker still matters: it lets callers and the idempotency test classify the failure as provably non-executed.

### 10.2 Defaults I chose (not previously agreed)
Initial budget 2, deadline 1000 ms, 10% service-wide ratio, 10 s window, stuck threshold 80% for 60 s, 5 or more runs per scenario, open-loop load. These are starting values, to be tuned in Week 3 and then frozen. Change them freely before then.

### 10.3 Stated limitations
- v1 topology is a linear chain. Per-request budgets are per path and are not defined for parallel fan-out.
- Network time between hops is not subtracted from the deadline beyond measured elapsed time. A small safety margin is used.
- Results are from a testbed, not production traffic.

### 10.4 Open items before Week 1
- Read the OSDI 2022 metastable-failure paper and the arXiv paper on adaptive retry budgets (2608.25403), and record what each says, to confirm the prior-art claims in 1.4.
- Confirm EC2 budget and instance count for the final run.

### 10.5 macOS-first backend (added 2026-12-18)
Linux is unavailable for development. The v1 network backend is **kqueue on macOS** behind an `EventLoop` abstraction; the **epoll backend, Linux testing and EC2 benchmarking are documented future milestones** (see `docs/linux-port.md`). Sections 3.1, 3.3 and 7.1 that name epoll or EC2 apply to that future milestone. Until then, all timing data comes from macOS, is labelled dev-only, and is not a Linux/EC2 result. Reason: hardware constraint, not a design change.

### 10.6 As-built deviations (added 2026-12-18; details in docs/architecture.md)
- Egress forwards to one configured downstream (linear chain), not an `x-brake-dest` header.
- Extra sidecar-local header `x-brake-t0` so egress can subtract app time from the deadline; apps forward all `x-brake-*` headers.
- False-reject rate is measured in shadow mode (counterfactuals are unobservable when enforcing).
- Per-request budget bound is polynomial in depth (degree = budget), not a strict path-total cap; the service-wide budget caps aggregate volume.
- Upstream connection cap (1024 per destination) and loadgen cap (3000) because macOS has ~16k ephemeral ports.
- Evaluation scope reduced: see docs/results.md "Not completed".
