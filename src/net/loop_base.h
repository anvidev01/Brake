#pragma once
// Shared logic for backends: watch table, timers, post queue (self-pipe), run/stop.
#include <atomic>
#include <map>
#include <mutex>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "net/event_loop.h"

namespace brake::net {

class LoopBase : public EventLoop {
 public:
  LoopBase();
  ~LoopBase() override;
  void watch(int fd, uint32_t interest, IoCallback cb) final;
  void unwatch(int fd) final;
  TimerId schedule(int64_t delay_us, std::function<void()> fn) final;
  void cancel(TimerId id) final;
  void post(std::function<void()> fn) final;
  void run_once(int64_t max_wait_us) final;
  void run() final;
  void stop() final;
  int64_t now_us() const final;

 protected:
  struct Ready {
    int fd;
    uint32_t flags;
  };
  // Backend hooks. Called from the loop thread only.
  virtual void backend_set(int fd, uint32_t old_interest, uint32_t new_interest) = 0;
  virtual void backend_poll(int64_t timeout_us, std::vector<Ready>& out) = 0;
  void init_wakeup();  // derived constructors call this after the backend is ready

 private:
  struct Watch {
    uint32_t interest;
    std::shared_ptr<IoCallback> cb;
  };
  struct Timer {
    int64_t when;
    TimerId id;
    bool operator>(const Timer& o) const { return when != o.when ? when > o.when : id > o.id; }
  };
  void drain_wakeup();
  void run_posted();
  int64_t run_timers();

  std::unordered_map<int, Watch> watches_;
  std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>> timers_;
  std::unordered_map<TimerId, std::function<void()>> timer_fns_;
  TimerId next_timer_ = 1;
  std::mutex post_mu_;
  std::vector<std::function<void()>> posted_;
  int wake_r_ = -1, wake_w_ = -1;
  std::atomic<bool> stop_{false};
};

}  // namespace brake::net
