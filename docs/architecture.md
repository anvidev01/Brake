# Brake architecture (as built)

Authoritative scope/design: `docs/spec/Brake_Project_Spec_2026-12-18.md`. This file describes what the code does today and where it deviates.

## Layers (dependencies point down only)
```
apps:   brake_sidecar   brake_tier   brake_loadgen
          |                |             |
sidecar/: HttpServer, Upstream (non-blocking pools)      testbed/: BlockingClient
core/:    safe_retry, budget (RatioBudget), retry_policy (B0-B5,K1-K4), admission   <- pure logic
proto/:   http (head parser/serialiser), codec (Brake headers)
net/:     EventLoop contract, LoopBase (timers/post), KqueueLoop (macOS), socket helpers
util/:    Clock (injected), metrics (counters, gauges, log-linear histograms)
```
`core/` and `proto/` never touch file descriptors or the OS clock; tests drive them with `ManualClock`. Only `net/kqueue_loop.cpp` includes `<sys/event.h>`. An epoll backend must implement `LoopBase::backend_set/backend_poll` and pass `tests/unit/event_loop_test.cpp` unchanged (see `docs/linux-port.md`).

## Sidecar request lifecycle
Interior sidecar (one process per service instance, single-threaded loop):
1. **Ingress** receives a request from the previous sidecar. After the head is parsed (before the body) the admission controller *peeks*: queue full or deadline cannot be met => `503` + `x-brake-executed: no`, body unread (connection closed if a body was declared).
2. `proto::decode` (never rejects): missing/duplicate/malformed Brake headers => budget 0 + default deadline; valid values clamped. The untrusted `x-brake-t0` is stripped.
3. `Admission::on_arrival`: run now (inflight < app workers), queue (bounded), or shed. Dequeue drops expired items (never processed); scheduling is FIFO or adaptive LIFO (switches when the EWMA of queue wait exceeds a threshold).
4. The request is forwarded to the app on localhost with remaining deadline and budget, plus `x-brake-t0` (sidecar-local monotonic stamp). A timer answers 504 at the deadline but the slot is only released when the app finishes (the app cannot be cancelled).
5. The app calls its **egress** listener, forwarding all `x-brake-*` headers. The retry engine computes the remaining deadline (`deadline - (now - t0) - margin`), sends the first attempt unconditionally, and on failure asks the policy. Brake policies check, in order: retry-safe (method / Idempotency-Key / provably not executed; sheds are terminal), deadline covers another attempt, per-request budget > 0, service-wide token (consumed last). A retry spends one budget unit; the next attempt carries the decremented value.
6. **Edge sidecar** (`--edge`): strips every client Brake header, mints `retries=2` and `deadline=1000 ms` (defaults), then runs the same retry engine toward service A.

## Retry budget semantics
- Per-request budget: `outgoing = min(incoming, local cap) - spent here`, never negative, never above incoming (`proto::outgoing_retries`, property-tested).
- Service-wide budget: sliding 10 s window per egress; retries allowed while `withdrawals < 1/s * 10 s + 10% * originals`. Local only.
- **Bound on amplification.** The spec says path retries are bounded regardless of depth. Precisely: with budget `R` and `L` layers the worst-case calls to the bottom is polynomial in `L` (degree `R`), not `A^L`, because a retry carries a smaller budget than the first attempt. Responses do not carry back how much budget the callee spent, so it is not a strict "total retries <= R" cap; the service-wide budget provides the aggregate cap. `tests/unit/core_test.cpp` and the amplification measurements in `results/` are the evidence.

## Concurrency
Sidecar: one loop thread, no locks. Tier service: loop thread + worker pool (mutex/condvar queue, results posted back via `EventLoop::post`). Metrics registry and histograms are thread-safe (atomics).

## Deviations from the spec
1. kqueue backend instead of epoll (spec 10.5).
2. Egress forwards to one configured downstream (linear chain) instead of an `x-brake-dest` header.
3. Extra sidecar-local header `x-brake-t0` so egress can subtract app processing time from the deadline (the app must forward all `x-brake-*` headers; the testbed tier does).
4. False-reject rate is measured in **shadow mode** (`--shadow`): requests the estimator would reject are admitted and tagged; the metric is how many of them met their deadline. Counterfactuals cannot be observed when enforcing.
5. Baselines B0-B5 and K1-K4 are runtime flags of one binary, as specified. B4 (adaptive throttling) rejects any attempt locally, including first attempts, like the original; this is the opposite of Brake's first-attempt invariant by design.

6. `Upstream` resends a request on a stale pooled connection **only for idempotent methods** (a connection that closes before any response byte may be a server that executed the request and lost the response).
