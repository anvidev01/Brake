#pragma once
// Non-blocking HTTP/1.1 client with a keep-alive pool for ONE destination. Used for
// egress->next sidecar and ingress->local app. Single-threaded: all calls on the loop thread.
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "core/safe_retry.h"
#include "net/event_loop.h"
#include "proto/http.h"

namespace brake::sidecar {

struct UpResult {
  core::OutcomeKind kind = core::OutcomeKind::ConnectFailed;
  http::Message resp;
  int64_t elapsed_us = 0;
};
using UpCallback = std::function<void(UpResult&&)>;

class Upstream {
 public:
  // max_conns bounds concurrent connections (like Envoy's circuit breaker); excess requests wait
  // in a pending queue until a connection frees up or their timeout fires (reported as
  // ConnectFailed: they were never sent).
  Upstream(net::EventLoop& loop, std::string host, uint16_t port, size_t max_conns = 1024)
      : loop_(loop), host_(std::move(host)), port_(port), max_conns_(max_conns) {}
  ~Upstream();
  // Sends req; cb is invoked exactly once. Timeout before the connection is established is
  // reported as ConnectFailed (provably not executed); after sending, as Timeout.
  void send(const http::Message& req, int64_t timeout_us, UpCallback cb);
  size_t idle_count() const { return idle_set_.size(); }
  size_t pending_count() const { return pending_.size(); }

 private:
  struct Ex;
  void start(std::shared_ptr<Ex> ex, bool allow_reuse);
  void on_io(int fd, uint32_t ev);
  void finish(const std::shared_ptr<Ex>& ex, core::OutcomeKind kind, bool clean);
  bool step_write(const std::shared_ptr<Ex>& ex);
  void park(int fd);
  void drain_pending();

  net::EventLoop& loop_;
  std::string host_;
  uint16_t port_;
  std::unordered_map<int, std::shared_ptr<Ex>> active_;
  size_t max_conns_;
  std::deque<std::shared_ptr<Ex>> pending_;
  std::deque<int> idle_;
  std::unordered_set<int> idle_set_;
};

}  // namespace brake::sidecar
