#include "net/loop_base.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

#include "net/socket.h"

namespace brake::net {

LoopBase::LoopBase() {
  int p[2];
  if (::pipe(p) == 0) {
    wake_r_ = p[0];
    wake_w_ = p[1];
    set_nonblocking(wake_r_);
    set_nonblocking(wake_w_);
  }
}

LoopBase::~LoopBase() {
  if (wake_r_ >= 0) ::close(wake_r_);
  if (wake_w_ >= 0) ::close(wake_w_);
}

void LoopBase::init_wakeup() {
  // The wakeup pipe is registered like any other fd but bypasses the user watch table.
  backend_set(wake_r_, 0, kRead);
}

int64_t LoopBase::now_us() const {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void LoopBase::watch(int fd, uint32_t interest, IoCallback cb) {
  uint32_t old = 0;
  auto it = watches_.find(fd);
  if (it != watches_.end()) old = it->second.interest;
  watches_[fd] = Watch{interest, std::make_shared<IoCallback>(std::move(cb))};
  backend_set(fd, old, interest);
}

void LoopBase::unwatch(int fd) {
  auto it = watches_.find(fd);
  if (it == watches_.end()) return;
  uint32_t old = it->second.interest;
  watches_.erase(it);
  backend_set(fd, old, 0);
}

TimerId LoopBase::schedule(int64_t delay_us, std::function<void()> fn) {
  TimerId id = next_timer_++;
  timers_.push(Timer{now_us() + std::max<int64_t>(delay_us, 0), id});
  timer_fns_.emplace(id, std::move(fn));
  return id;
}

void LoopBase::cancel(TimerId id) { timer_fns_.erase(id); }

void LoopBase::post(std::function<void()> fn) {
  {
    std::lock_guard<std::mutex> g(post_mu_);
    posted_.push_back(std::move(fn));
  }
  char b = 1;
  (void)!::write(wake_w_, &b, 1);  // EAGAIN means a wakeup is already pending
}

void LoopBase::stop() {
  stop_.store(true);
  char b = 1;
  (void)!::write(wake_w_, &b, 1);
}

void LoopBase::drain_wakeup() {
  char buf[256];
  while (::read(wake_r_, buf, sizeof buf) > 0) {
  }
}

void LoopBase::run_posted() {
  std::vector<std::function<void()>> batch;
  {
    std::lock_guard<std::mutex> g(post_mu_);
    batch.swap(posted_);
  }
  for (auto& f : batch) f();
}

// Runs due timers; returns microseconds until the next live timer or -1.
int64_t LoopBase::run_timers() {
  for (;;) {
    while (!timers_.empty() && !timer_fns_.count(timers_.top().id)) timers_.pop();  // cancelled
    if (timers_.empty()) return -1;
    int64_t now = now_us();
    if (timers_.top().when > now) return timers_.top().when - now;
    TimerId id = timers_.top().id;
    timers_.pop();
    auto it = timer_fns_.find(id);
    if (it == timer_fns_.end()) continue;
    auto fn = std::move(it->second);
    timer_fns_.erase(it);
    fn();
  }
}

void LoopBase::run_once(int64_t max_wait_us) {
  int64_t next = run_timers();
  int64_t wait = max_wait_us;
  if (next >= 0 && (wait < 0 || next < wait)) wait = next;
  std::vector<Ready> ready;
  backend_poll(wait, ready);
  for (auto& r : ready) {
    if (r.fd == wake_r_) {
      drain_wakeup();
      continue;
    }
    auto it = watches_.find(r.fd);
    if (it == watches_.end()) continue;  // unwatched earlier in this batch
    auto cb = it->second.cb;             // keep alive if callback re-watches
    (*cb)(r.fd, r.flags);
  }
  run_posted();
  run_timers();
}

void LoopBase::run() {
  stop_.store(false);
  while (!stop_.load()) run_once(-1);
}

}  // namespace brake::net
