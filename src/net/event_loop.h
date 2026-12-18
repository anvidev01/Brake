#pragma once
// Portable event-loop contract. Backends: KqueueLoop (macOS, implemented), EpollLoop (Linux,
// future milestone; see docs/linux-port.md). Only src/net/ may include OS event headers.
//
// Contract (every backend must satisfy it; tests/unit/event_loop_test.cpp checks it):
//  * Readiness is LEVEL-triggered.
//  * Callbacks run on the thread calling run()/run_once(). They may call watch/unwatch/
//    schedule/cancel (including on their own fd/timer). Handlers must tolerate spurious
//    readiness (non-blocking I/O returning EAGAIN), e.g. after an fd number is reused.
//  * EOF/error is reported as kRead (read() then returns 0/-1) plus kHup/kError flags.
//  * post() and stop() are thread-safe; everything else is loop-thread only.
#include <cstdint>
#include <functional>
#include <memory>

namespace brake::net {

enum Event : uint32_t { kRead = 1, kWrite = 2, kHup = 4, kError = 8 };

using IoCallback = std::function<void(int fd, uint32_t ready)>;
using TimerId = uint64_t;

class EventLoop {
 public:
  virtual ~EventLoop() = default;
  // Add or replace the watch for fd. interest is a mask of kRead|kWrite.
  virtual void watch(int fd, uint32_t interest, IoCallback cb) = 0;
  virtual void unwatch(int fd) = 0;
  virtual TimerId schedule(int64_t delay_us, std::function<void()> fn) = 0;
  virtual void cancel(TimerId id) = 0;
  virtual void post(std::function<void()> fn) = 0;  // thread-safe
  virtual void run_once(int64_t max_wait_us) = 0;   // -1 = block until something happens
  virtual void run() = 0;
  virtual void stop() = 0;  // thread-safe; run() returns
  virtual int64_t now_us() const = 0;

  // Platform default backend (kqueue on macOS).
  static std::unique_ptr<EventLoop> create();
};

}  // namespace brake::net
