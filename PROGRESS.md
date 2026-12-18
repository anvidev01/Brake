# Progress

(Evidence log. One entry per milestone: what was built, commands run, results.)

## M0 (2026-12-18) — skeleton: DONE
- Built: CMake project, presets (debug, release, asan-ubsan, tsan, fuzz), GoogleTest v1.15.2 via FetchContent (SHA256 verified), smoke test, CLAUDE.md, docs/decisions.md (approved plan), spec copied to docs/spec with change-log 10.5 (kqueue-first).
- Evidence: all 5 presets configure; debug, asan-ubsan, tsan build and pass `ctest` (1/1). Apple clang 17.0.0, CMake 4.3.4, macOS 15.8.3 arm64.
- Not yet verified: fuzz preset build (only configured; no fuzz target exists until M1). Prior-art paper check (spec 10.4) still open.

## M1 (2026-12-18) — util, EventLoop/kqueue, HTTP parser, header codec: DONE
- Built: `util` (Clock, Counter/Gauge/Histogram/Registry JSON), `net` (EventLoop contract, shared LoopBase with timers/post/self-pipe, KqueueLoop, socket helpers), `proto` (strict HTTP/1.1 head parser/serialiser, Brake header codec with strip_and_mint, monotonic outgoing_retries), fuzz target.
- Evidence: 29 tests (unit + property, 20k iterations each, seed overridable via BRAKE_PROP_SEED) pass on debug, asan-ubsan and tsan presets. libFuzzer (llvm@15, ASan+UBSan) ran 300 s, 48.3M executions, no crashes (target asserts the codec invariants). macOS only; epoll backend not implemented or tested.
- Tooling change: presets now use Ninja (installed via brew); libpq installed for M2.
