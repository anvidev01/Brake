# Brake

C++20 HTTP/1.1 sidecar + testbed that bounds retry amplification. Source of truth: `docs/spec/Brake_Project_Spec_2026-12-18.md` (scope changes go in its section 10). Approved plan: `docs/decisions.md`. Status: `TASKS.md`, `PROGRESS.md`.

## Commands
- Configure/build/test: `cmake --preset <debug|release|asan-ubsan|tsan> && cmake --build --preset <p> && ctest --preset <p>`
- Fuzz preset uses Homebrew `llvm@15` clang (Apple clang has no libFuzzer).

## Rules
- Layering (deps point down only): apps -> core -> proto -> net -> util. Only `src/net/` may include OS event headers (`<sys/event.h>`, later `<sys/epoll.h>`). core/proto are pure logic with an injected `Clock`.
- Sidecar is a single-threaded event loop; no locks on the hot path.
- Invariants (property-tested): first attempt never gated by retry budget; budget never increases downstream; malformed headers => budget 0 + default deadline, never reject; expired requests never processed; queue bounded; unsafe POST not retried without Idempotency-Key; shed (503 + `x-brake-executed: no`) is terminal at the hop.
- Not in scope: global budget coordination, dedup store, header signing, priorities, fan-out, gRPC/HTTP2, mTLS.
- Never fabricate or round up results. macOS numbers are dev-only; no Linux/epoll/EC2 claims until actually run there.
- Mark a task done only with build + test evidence recorded in PROGRESS.md.
