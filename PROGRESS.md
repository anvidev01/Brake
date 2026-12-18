# Progress

(Evidence log. One entry per milestone: what was built, commands run, results.)

## M0 (2026-12-18) — skeleton: DONE
- Built: CMake project, presets (debug, release, asan-ubsan, tsan, fuzz), GoogleTest v1.15.2 via FetchContent (SHA256 verified), smoke test, CLAUDE.md, docs/decisions.md (approved plan), spec copied to docs/spec with change-log 10.5 (kqueue-first).
- Evidence: all 5 presets configure; debug, asan-ubsan, tsan build and pass `ctest` (1/1). Apple clang 17.0.0, CMake 4.3.4, macOS 15.8.3 arm64.
- Not yet verified: fuzz preset build (only configured; no fuzz target exists until M1). Prior-art paper check (spec 10.4) still open.
