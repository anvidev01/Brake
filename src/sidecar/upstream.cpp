#include "sidecar/upstream.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

#include "core/safe_retry.h"
#include "net/socket.h"

namespace brake::sidecar {
using core::OutcomeKind;

struct Upstream::Ex {
  int fd = -1;
  std::string wire;
  size_t off = 0;
  std::string in;
  UpResult res;
  http::Head head;
  bool head_done = false, connecting = false, reused = false, done = false, started = false;
  bool replay_safe = false;  // idempotent method: may be resent if a pooled connection turns out stale
  int64_t start_us = 0, timeout_us = 0;
  net::TimerId timer = 0;
  UpCallback cb;
};

Upstream::~Upstream() {
  for (auto& [fd, ex] : active_) { loop_.unwatch(fd); ::close(fd); }
  for (int fd : idle_set_) { loop_.unwatch(fd); ::close(fd); }
}

void Upstream::send(const http::Message& req, int64_t timeout_us, UpCallback cb) {
  auto ex = std::make_shared<Ex>();
  ex->wire = http::serialize_request(req);
  ex->replay_safe = core::is_idempotent_method(req.method);
  ex->cb = std::move(cb);
  ex->start_us = loop_.now_us();
  ex->timeout_us = timeout_us;
  ex->timer = loop_.schedule(timeout_us, [this, ex] {
    if (ex->done) return;
    finish(ex, (ex->connecting || !ex->started) ? OutcomeKind::ConnectFailed : OutcomeKind::Timeout, false);
  });
  pending_.push_back(ex);
  drain_pending();
}

void Upstream::drain_pending() {
  while (!pending_.empty()) {
    auto ex = pending_.front();
    if (ex->done) { pending_.pop_front(); continue; }  // timed out while waiting
    bool capacity = !idle_set_.empty() || active_.size() + idle_set_.size() < max_conns_;
    if (!capacity) break;
    pending_.pop_front();
    start(ex, true);
  }
}

void Upstream::start(std::shared_ptr<Ex> ex, bool allow_reuse) {
  ex->started = true;
  ex->fd = -1;
  ex->off = 0;
  ex->in.clear();
  ex->head_done = false;
  ex->reused = false;
  while (allow_reuse && !idle_.empty() && ex->fd < 0) {
    int c = idle_.front();
    idle_.pop_front();
    if (idle_set_.erase(c)) { ex->fd = c; ex->reused = true; }
  }
  if (ex->fd < 0) {
    ex->fd = net::connect_nb(host_, port_);
    if (ex->fd < 0) { finish(ex, OutcomeKind::ConnectFailed, false); return; }
    ex->connecting = true;
  } else {
    ex->connecting = false;
  }
  active_[ex->fd] = ex;
  loop_.watch(ex->fd, net::kWrite, [this](int fd, uint32_t ev) { on_io(fd, ev); });
}

bool Upstream::step_write(const std::shared_ptr<Ex>& ex) {
  while (ex->off < ex->wire.size()) {
    ssize_t n = ::send(ex->fd, ex->wire.data() + ex->off, ex->wire.size() - ex->off, 0);
    if (n > 0) { ex->off += static_cast<size_t>(n); continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
    return false;
  }
  return true;
}

void Upstream::on_io(int fd, uint32_t ev) {
  auto it = active_.find(fd);
  if (it == active_.end()) return;
  auto ex = it->second;
  auto restart_fresh = [&] {
    active_.erase(fd);
    loop_.unwatch(fd);
    ::close(fd);
    start(ex, false);
  };
  if (ex->connecting) {
    if (!(ev & (net::kWrite | net::kError | net::kHup))) return;
    if (net::connect_result(fd) != 0) { finish(ex, OutcomeKind::ConnectFailed, false); return; }
    ex->connecting = false;
  }
  if (ex->off < ex->wire.size()) {
    if (!step_write(ex)) {
      if (ex->reused && ex->replay_safe) { restart_fresh(); return; }  // stale keep-alive connection
      finish(ex, OutcomeKind::RecvFailed, false);
      return;
    }
    if (ex->off < ex->wire.size()) return;  // wait for writability
    loop_.watch(fd, net::kRead, [this](int f, uint32_t e) { on_io(f, e); });
    return;
  }
  if (!(ev & (net::kRead | net::kHup | net::kError))) return;
  char buf[16384];
  bool eof = false;
  for (;;) {
    ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n > 0) { ex->in.append(buf, static_cast<size_t>(n)); continue; }
    if (n == 0) { eof = true; break; }
    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
    if (errno == EINTR) continue;
    eof = true;
    break;
  }
  if (!ex->head_done && !ex->in.empty()) {
    auto h = http::parse_head(http::Kind::Response, ex->in, ex->res.resp);
    if (h.status == http::ParseStatus::Ok) { ex->head = h; ex->head_done = true; }
    else if (h.status != http::ParseStatus::NeedMore) { finish(ex, OutcomeKind::RecvFailed, false); return; }
  }
  if (ex->head_done && ex->in.size() >= ex->head.head_len + ex->head.content_length) {
    ex->res.resp.body = ex->in.substr(ex->head.head_len, ex->head.content_length);
    bool clean = ex->res.resp.keep_alive && ex->in.size() == ex->head.head_len + ex->head.content_length && !eof;
    finish(ex, OutcomeKind::Response, clean);
    return;
  }
  if (eof) {
    // Closed before any response byte: could be a stale idle connection OR a server that executed
    // the request and lost the response. Only idempotent requests may be resent transparently.
    if (ex->reused && ex->in.empty() && ex->replay_safe) { restart_fresh(); return; }
    finish(ex, OutcomeKind::RecvFailed, false);
  }
}

void Upstream::park(int fd) {
  idle_.push_back(fd);
  idle_set_.insert(fd);
  loop_.watch(fd, net::kRead, [this](int f, uint32_t) {
    if (!idle_set_.erase(f)) return;
    loop_.unwatch(f);
    ::close(f);
    drain_pending();
  });
}

void Upstream::finish(const std::shared_ptr<Ex>& ex, OutcomeKind kind, bool clean) {
  if (ex->done) return;
  ex->done = true;
  loop_.cancel(ex->timer);
  int fd = ex->fd;
  if (fd >= 0) {
    active_.erase(fd);
    loop_.unwatch(fd);
    if (clean) park(fd);
    else net::close_abort(fd);
  }
  ex->res.kind = kind;
  ex->res.elapsed_us = loop_.now_us() - ex->start_us;
  auto cb = std::move(ex->cb);
  drain_pending();  // a slot may have freed up
  cb(std::move(ex->res));
}

}  // namespace brake::sidecar
