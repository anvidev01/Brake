#include "testbed/blocking_client.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>

#include "net/socket.h"

namespace brake::testbed {
namespace {
int64_t mono_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}
// Wait for fd readiness until deadline; returns true if ready.
bool wait_fd(int fd, short ev, int64_t deadline_us) {
  for (;;) {
    int64_t left = deadline_us - mono_us();
    if (left <= 0) return false;
    pollfd p{fd, ev, 0};
    int r = ::poll(&p, 1, static_cast<int>((left + 999) / 1000));
    if (r > 0) return true;
    if (r < 0 && errno != EINTR) return false;
  }
}
}  // namespace

BlockingClient::~BlockingClient() {
  for (auto& [k, fd] : cache_) ::close(fd);
}

int BlockingClient::connect_to(const std::string& host, uint16_t port, int64_t deadline_us) {
  int fd = net::connect_nb(host, port);
  if (fd < 0) return -1;
  if (!wait_fd(fd, POLLOUT, deadline_us) || net::connect_result(fd) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

CallResult BlockingClient::call(const std::string& host, uint16_t port, const http::Message& req,
                                int timeout_ms) {
  using O = CallResult::Outcome;
  CallResult res;
  int64_t start = mono_us(), deadline = start + int64_t{timeout_ms} * 1000;
  std::string wire = http::serialize_request(req);
  std::string key = host + ":" + std::to_string(port);
  const bool replay_safe = req.method == "GET" || req.method == "HEAD" || req.method == "PUT" || req.method == "DELETE";

  for (int attempt = 0; attempt < 2; ++attempt) {
    bool reused = false;
    int fd;
    auto it = cache_.find(key);
    if (it != cache_.end()) {
      fd = it->second;
      cache_.erase(it);
      reused = true;
    } else {
      fd = connect_to(host, port, deadline);
      if (fd < 0) {
        res.outcome = (mono_us() >= deadline) ? O::Timeout : O::ConnectFailed;
        res.elapsed_us = mono_us() - start;
        return res;
      }
    }
    // send
    size_t off = 0;
    bool send_ok = true;
    while (off < wire.size()) {
      ssize_t n = ::send(fd, wire.data() + off, wire.size() - off, 0);
      if (n > 0) { off += static_cast<size_t>(n); continue; }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        if (wait_fd(fd, POLLOUT, deadline)) continue;
        net::close_abort(fd);
        res.outcome = O::Timeout;
        res.elapsed_us = mono_us() - start;
        return res;
      }
      send_ok = false;
      break;
    }
    if (!send_ok) {
      ::close(fd);
      if (reused && replay_safe) continue;  // stale cached connection: retry once on a fresh one
      res.outcome = O::SendFailed;
      res.elapsed_us = mono_us() - start;
      return res;
    }
    // receive
    std::string in;
    http::Head head;
    bool head_done = false, stale_eof = false;
    char buf[8192];
    for (;;) {
      if (head_done && in.size() >= head.head_len + head.content_length) break;
      if (!wait_fd(fd, POLLIN, deadline)) {
        net::close_abort(fd);
        res.outcome = O::Timeout;
        res.elapsed_us = mono_us() - start;
        return res;
      }
      ssize_t n = ::recv(fd, buf, sizeof buf, 0);
      if (n > 0) {
        in.append(buf, static_cast<size_t>(n));
        if (!head_done) {
          head = http::parse_head(http::Kind::Response, in, res.resp);
          if (head.status == http::ParseStatus::Ok) head_done = true;
          else if (head.status != http::ParseStatus::NeedMore) {
            ::close(fd);
            res.outcome = O::BadResponse;
            res.elapsed_us = mono_us() - start;
            return res;
          }
        }
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
      stale_eof = in.empty();  // closed before any byte: likely a stale keep-alive
      break;
    }
    if (!head_done || in.size() < head.head_len + head.content_length) {
      ::close(fd);
      if (reused && stale_eof && replay_safe) continue;
      res.outcome = O::RecvFailed;
      res.elapsed_us = mono_us() - start;
      return res;
    }
    res.resp.body = in.substr(head.head_len, head.content_length);
    if (res.resp.keep_alive) cache_[key] = fd; else ::close(fd);
    res.outcome = O::Ok;
    res.elapsed_us = mono_us() - start;
    return res;
  }
  res.outcome = O::SendFailed;
  res.elapsed_us = mono_us() - start;
  return res;
}

}  // namespace brake::testbed
