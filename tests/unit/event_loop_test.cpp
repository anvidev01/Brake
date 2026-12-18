// Backend contract tests: any EventLoop implementation (kqueue now, epoll later) must pass.
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <thread>

#include "net/event_loop.h"
#include "net/socket.h"

using namespace brake::net;

namespace {
struct Pipe {
  int r, w;
  Pipe() { int p[2]; EXPECT_EQ(::pipe(p), 0); r = p[0]; w = p[1]; set_nonblocking(r); set_nonblocking(w); }
  ~Pipe() { ::close(r); ::close(w); }
};
}  // namespace

TEST(EventLoop, ReadReadinessIsLevelTriggered) {
  auto loop = EventLoop::create();
  Pipe p;
  int hits = 0;
  loop->watch(p.r, kRead, [&](int, uint32_t f) { EXPECT_TRUE(f & kRead); ++hits; });
  ASSERT_EQ(::write(p.w, "x", 1), 1);
  loop->run_once(100000);
  loop->run_once(100000);  // not drained: still readable
  EXPECT_EQ(hits, 2);
}

TEST(EventLoop, UnwatchStopsDelivery) {
  auto loop = EventLoop::create();
  Pipe p;
  int hits = 0;
  loop->watch(p.r, kRead, [&](int fd, uint32_t) { ++hits; loop->unwatch(fd); });
  ASSERT_EQ(::write(p.w, "x", 1), 1);
  loop->run_once(100000);
  loop->run_once(20000);
  EXPECT_EQ(hits, 1);
}

TEST(EventLoop, WriteInterestAndModify) {
  auto loop = EventLoop::create();
  Pipe p;
  int w = 0, r = 0;
  loop->watch(p.w, kWrite, [&](int, uint32_t f) { if (f & kWrite) ++w; });
  loop->run_once(100000);
  EXPECT_GE(w, 1);
  loop->watch(p.w, kRead, [&](int, uint32_t) { ++r; });  // replace: write interest dropped
  int w_before = w;
  loop->run_once(20000);
  EXPECT_EQ(w, w_before);
  EXPECT_EQ(r, 0);
}

TEST(EventLoop, PeerCloseReportsReadableEof) {
  auto loop = EventLoop::create();
  int sv[2];
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
  set_nonblocking(sv[0]);
  bool eof = false;
  loop->watch(sv[0], kRead, [&](int fd, uint32_t f) {
    EXPECT_TRUE(f & kRead);
    char c;
    if (::read(fd, &c, 1) == 0) eof = true;
  });
  ::close(sv[1]);
  loop->run_once(100000);
  EXPECT_TRUE(eof);
  ::close(sv[0]);
}

TEST(EventLoop, TimersFireInOrderAndCancel) {
  auto loop = EventLoop::create();
  std::vector<int> order;
  loop->schedule(30000, [&] { order.push_back(3); });
  loop->schedule(10000, [&] { order.push_back(1); });
  auto c = loop->schedule(20000, [&] { order.push_back(2); });
  loop->cancel(c);
  loop->schedule(40000, [&] { loop->stop(); });
  loop->run();
  EXPECT_EQ(order, (std::vector<int>{1, 3}));
}

TEST(EventLoop, CallbackMayUnwatchOtherFdInSameBatch) {
  auto loop = EventLoop::create();
  Pipe a, b;
  int hits_b = 0;
  loop->watch(a.r, kRead, [&](int, uint32_t) { loop->unwatch(b.r); });
  loop->watch(b.r, kRead, [&](int, uint32_t) { ++hits_b; });
  ASSERT_EQ(::write(a.w, "x", 1), 1);
  ASSERT_EQ(::write(b.w, "x", 1), 1);
  loop->run_once(100000);
  loop->run_once(20000);
  loop->run_once(20000);
  EXPECT_LE(hits_b, 1);  // at most the event that preceded the unwatch
}

TEST(EventLoop, PostFromOtherThreadWakesLoop) {
  auto loop = EventLoop::create();
  std::atomic<int> ran{0};
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    loop->post([&] { ran++; loop->stop(); });
  });
  loop->run();
  t.join();
  EXPECT_EQ(ran.load(), 1);
}

TEST(EventLoop, TcpAcceptConnectRoundTrip) {
  auto loop = EventLoop::create();
  uint16_t port = 0;
  int lfd = listen_tcp("127.0.0.1", 0, 16, &port);
  ASSERT_GE(lfd, 0);
  std::string got;
  int cfd = -1;
  loop->watch(lfd, kRead, [&](int, uint32_t) {
    int fd = accept_nb(lfd);
    if (fd < 0) return;
    cfd = fd;
    loop->watch(fd, kRead, [&](int f, uint32_t) {
      char buf[16];
      ssize_t n = ::read(f, buf, sizeof buf);
      if (n > 0) got.assign(buf, static_cast<size_t>(n));
      loop->stop();
    });
  });
  int c = connect_nb("127.0.0.1", port);
  ASSERT_GE(c, 0);
  loop->watch(c, kWrite, [&](int fd, uint32_t) {
    EXPECT_EQ(connect_result(fd), 0);
    loop->unwatch(fd);
    ASSERT_EQ(::write(fd, "hello", 5), 5);
  });
  loop->schedule(2000000, [&] { loop->stop(); });
  loop->run();
  EXPECT_EQ(got, "hello");
  ::close(c); ::close(lfd); if (cfd >= 0) ::close(cfd);
}
