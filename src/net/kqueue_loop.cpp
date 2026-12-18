// macOS/BSD backend. The ONLY place (with future epoll_loop.cpp) allowed to touch <sys/event.h>.
#include <sys/event.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>

#include "net/loop_base.h"

namespace brake::net {
namespace {

class KqueueLoop final : public LoopBase {
 public:
  KqueueLoop() {
    kq_ = ::kqueue();
    if (kq_ < 0) throw std::runtime_error("kqueue() failed");
    init_wakeup();
  }
  ~KqueueLoop() override { ::close(kq_); }

 protected:
  void backend_set(int fd, uint32_t old_i, uint32_t new_i) override {
    struct kevent ch[2];
    int n = 0;
    auto upd = [&](int16_t filter, uint32_t bit) {
      bool was = old_i & bit, is = new_i & bit;
      if (is && !was) EV_SET(&ch[n++], fd, filter, EV_ADD | EV_ENABLE, 0, 0, nullptr);
      if (!is && was) EV_SET(&ch[n++], fd, filter, EV_DELETE, 0, 0, nullptr);
    };
    upd(EVFILT_READ, kRead);
    upd(EVFILT_WRITE, kWrite);
    // Errors (e.g. EBADF/ENOENT when the fd was already closed) are expected and ignored:
    // closing an fd removes its kevents.
    for (int i = 0; i < n; ++i) (void)::kevent(kq_, &ch[i], 1, nullptr, 0, nullptr);
  }

  void backend_poll(int64_t timeout_us, std::vector<Ready>& out) override {
    struct kevent ev[256];
    struct timespec ts, *tsp = nullptr;
    if (timeout_us >= 0) {
      ts.tv_sec = timeout_us / 1000000;
      ts.tv_nsec = (timeout_us % 1000000) * 1000;
      tsp = &ts;
    }
    int n = ::kevent(kq_, nullptr, 0, ev, 256, tsp);
    if (n < 0) return;  // EINTR
    for (int i = 0; i < n; ++i) {
      uint32_t f = 0;
      if (ev[i].filter == EVFILT_READ) f |= kRead;
      if (ev[i].filter == EVFILT_WRITE) f |= kWrite;
      if (ev[i].flags & EV_EOF) f |= kHup | (ev[i].filter == EVFILT_WRITE ? kWrite : kRead);
      if (ev[i].flags & EV_ERROR) f |= kError | kRead;
      out.push_back({static_cast<int>(ev[i].ident), f});
    }
  }

 private:
  int kq_ = -1;
};

}  // namespace

std::unique_ptr<EventLoop> EventLoop::create() { return std::make_unique<KqueueLoop>(); }

}  // namespace brake::net
