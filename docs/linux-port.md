# Linux port and EC2 benchmarking (future milestone, NOT done)

Nothing in this repository has been compiled, run or validated on Linux. The macOS development environment cannot do so. This file is the plan and checklist for when Linux is available.

## 1. epoll backend
Implement `src/net/epoll_loop.cpp` (only place allowed to include `<sys/epoll.h>`) as a subclass of `LoopBase` (`src/net/loop_base.h`):
- `backend_set(fd, old, new)`: `EPOLL_CTL_ADD/MOD/DEL` with `EPOLLIN`/`EPOLLOUT`, **level-triggered** (the contract in `src/net/event_loop.h` is level-triggered; do not use `EPOLLET`).
- `backend_poll(timeout_us, out)`: `epoll_wait` with millisecond timeout rounded **up**; map `EPOLLIN`->`kRead`, `EPOLLOUT`->`kWrite`, `EPOLLHUP`->`kHup|kRead`, `EPOLLERR`->`kError|kRead`, `EPOLLRDHUP`->`kHup|kRead`. Retry on `EINTR`.
- `EventLoop::create()` selects the backend; update `src/CMakeLists.txt` (`elseif(UNIX)` currently aborts with a message) to add `net/epoll_loop.cpp`.
- Gate: `tests/unit/event_loop_test.cpp` must pass unchanged (it is the backend contract suite).
- Linux differences to check: `SO_NOSIGPIPE` does not exist (use `MSG_NOSIGNAL` on `send` or keep `ignore_sigpipe()`), `connect()` to a closed local port can report `ECONNREFUSED` via `SO_ERROR` after `EPOLLOUT|EPOLLERR`, `accept4`, `RLIMIT_NOFILE` is not capped at 10240, ephemeral port range is 32768-60999 by default (widen with `net.ipv4.ip_local_port_range`), `TIME_WAIT` handling differs, `tcp_tw_reuse`.
- The Postgres bottom tier needs `libpq-dev`; the fuzz target needs clang with libFuzzer (`-fsanitize=fuzzer`).

## 2. Validation on Linux
```
cmake --preset release && cmake --build --preset release && ctest --preset debug
cmake --preset asan-ubsan ... && cmake --preset tsan ...          # all green required
cmake --preset fuzz   (clang)  && ./build/fuzz/fuzz_parser fuzz/corpus -max_total_time=600
```
Re-run the whole integration suite (`tests/integration/test_sidecar.py`) and re-measure everything: **no macOS number carries over.**

## 3. EC2 benchmark setup (spec 7.1)
- A handful of small instances with fixed CPU limits. Suggested: 1 instance for load generator, 1 each for tiers (app + sidecar pinned with `taskset`/cgroups to fixed CPU and memory), 1 for PostgreSQL (or RDS). Record instance type, kernel, compiler, git SHA, and sysctls with every result (`bench/cluster.py:env_record` captures a subset; extend it).
- Replace the localhost multi-process launcher in `bench/cluster.py` with per-host launching (ssh or a small agent); ports and flags stay the same.
- Keep `docs/benchmarking.md` methodology: open-loop load, >= 5 runs per cell, medians and spread, report losses.
- Confirm the EC2 budget and instance count (open item 10.4 of the spec).

## 4. Environment differences to document in the results
macOS dev runs: shared 10-core laptop, no CPU limits, loopback networking, 16k ephemeral ports (connection cap in `Upstream`), kqueue. EC2 runs: fixed vCPU limits, real network between hosts, epoll. Expect different absolute numbers and possibly different stuck/recovery behaviour; the qualitative comparison between strategies is what should be re-checked.
