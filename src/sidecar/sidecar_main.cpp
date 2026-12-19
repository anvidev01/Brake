// Brake sidecar: ingress (admission control, forwards to the local app) + egress (retry engine,
// forwards to the next sidecar). With --edge it is the entry point: mints budget/deadline,
// strips client-supplied Brake headers, and runs requests through the retry engine.
// Single-threaded event loop; no locks.
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <random>
#include <unordered_map>

#include "core/admission.h"
#include "core/retry_policy.h"
#include "net/event_loop.h"
#include "net/socket.h"
#include "proto/codec.h"
#include "sidecar/http_server.h"
#include "sidecar/upstream.h"
#include "util/clock.h"
#include "util/metrics.h"

using namespace brake;
using core::AttemptResult;
using core::OutcomeKind;

namespace {

struct Config {
  uint16_t ingress_port = 0, egress_port = 0, app_port = 0;
  std::string downstream;  // host:port of next sidecar (egress target)
  bool edge = false;
  std::string policy = "b0";
  int attempt_timeout_ms = 300;
  int margin_ms = 2;
  // admission (K4 and scheduling experiments)
  bool admission = false;
  int max_inflight = 8;
  size_t queue_cap = 64;
  core::Sched sched = core::Sched::Fifo;
  bool deadline_aware = true;
  bool shadow = false;
  int64_t lifo_threshold_us = 20000;
  size_t max_upstream_conns = 1024;
  uint64_t seed = 42;
  std::string name = "sidecar";
  proto::CodecConfig codec;
  core::RetryParams retry;
};

http::Message make_resp(int status, std::string body = "") {
  http::Message r;
  r.status = status;
  r.body = std::move(body);
  return r;
}
http::Message shed_resp(const char* why) {
  http::Message r = make_resp(503, why);
  r.add(proto::kHdrExecuted, "no");
  return r;
}

class Sidecar {
 public:
  explicit Sidecar(Config c) : cfg_(std::move(c)), loop_(net::EventLoop::create()), rng_(cfg_.seed) {}

  int run() {
    net::ignore_sigpipe();
    net::raise_fd_limit(10240);
    policy_ = core::make_policy(cfg_.policy, cfg_.retry, clk_, [this] { return uni_(rng_); }, cfg_.edge);
    if (!policy_) { std::cerr << "unknown policy " << cfg_.policy << "\n"; return 2; }
    if (!cfg_.downstream.empty()) {
      auto p = cfg_.downstream.rfind(':');
      down_ = std::make_unique<sidecar::Upstream>(*loop_, cfg_.downstream.substr(0, p),
                                                  static_cast<uint16_t>(std::stoi(cfg_.downstream.substr(p + 1))),
                                                  cfg_.max_upstream_conns);
    }
    if (cfg_.app_port) app_ = std::make_unique<sidecar::Upstream>(*loop_, "127.0.0.1", cfg_.app_port, cfg_.max_upstream_conns);
    if (cfg_.admission) {
      core::AdmissionConfig ac;
      ac.max_inflight = cfg_.max_inflight;
      ac.queue_cap = cfg_.queue_cap;
      ac.sched = cfg_.sched;
      ac.deadline_aware = cfg_.deadline_aware;
      ac.shadow = cfg_.shadow;
      ac.lifo_threshold_us = cfg_.lifo_threshold_us;
      adm_ = std::make_unique<core::Admission>(ac);
      sweep();
    }
    uint16_t bound = 0;
    int lfd = net::listen_tcp("127.0.0.1", cfg_.ingress_port, 2048, &bound);
    if (lfd < 0) { std::cerr << "ingress listen failed\n"; return 1; }
    sidecar::HttpServer::Handlers ih;
    ih.on_head = [this](uint64_t, const http::Message& h, size_t) { return ingress_head(h); };
    ih.on_request = [this](uint64_t conn, http::Message&& m) { ingress_request(conn, std::move(m)); };
    ingress_ = std::make_unique<sidecar::HttpServer>(*loop_, lfd, std::move(ih));
    if (cfg_.egress_port) {
      int efd = net::listen_tcp("127.0.0.1", cfg_.egress_port, 2048, nullptr);
      if (efd < 0) { std::cerr << "egress listen failed\n"; return 1; }
      sidecar::HttpServer::Handlers eh;
      eh.on_head = [this](uint64_t, const http::Message& h, size_t) -> std::optional<http::Message> {
        return admin(h);
      };
      eh.on_request = [this](uint64_t conn, http::Message&& m) {
        egress_request(std::move(m), false, [this, conn](http::Message r) { egress_->respond(conn, std::move(r)); });
      };
      egress_ = std::make_unique<sidecar::HttpServer>(*loop_, efd, std::move(eh));
    }
    std::cout << "READY " << cfg_.name << " ingress=" << bound << " policy=" << cfg_.policy
              << (cfg_.edge ? " edge" : "") << (cfg_.admission ? " admission" : "") << std::endl;
    loop_->run();
    return 0;
  }

 private:
  struct InReq {
    uint64_t id, conn;
    http::Message msg;
    int64_t arrival_us = 0, deadline_abs_us = 0, start_us = 0;
    int incoming_retries = 0;
    bool responded = false, would_reject = false;
    net::TimerId deadline_timer = 0;
  };

  int64_t now() const { return clk_.now_us(); }

  std::optional<http::Message> admin(const http::Message& h) {
    if (h.target.rfind("/admin/", 0) != 0) return std::nullopt;
    if (h.target.rfind("/admin/metrics", 0) == 0) {
      if (adm_) {
        reg_.gauge("queue_depth").set(static_cast<int64_t>(adm_->queue_len()));
        reg_.gauge("inflight").set(adm_->inflight());
        reg_.gauge("est_service_us").set(static_cast<int64_t>(adm_->est_service_us()));
        reg_.gauge("est_queue_wait_us").set(static_cast<int64_t>(adm_->est_queue_wait_us()));
      }
      return make_resp(200, reg_.to_json());
    }
    return make_resp(200, "ok");
  }

  // ---------------------------------------------------------------- ingress
  std::optional<http::Message> ingress_head(const http::Message& h) {
    if (auto a = admin(h)) return a;
    if (!adm_ || cfg_.edge) return std::nullopt;
    proto::BrakeContext ctx = proto::decode(h, cfg_.codec);
    core::Item it;
    it.deadline_abs_us = now() + ctx.deadline_ms * 1000;
    auto r = adm_->peek(now(), it);  // cheap shed before the body is read
    if (r.verdict == core::Verdict::ShedQueueFull) { reg_.counter("shed_queue_full").inc(); return shed_resp("queue full"); }
    if (r.verdict == core::Verdict::ShedDeadline) { count_deadline_shed(it.deadline_abs_us); return shed_resp("deadline"); }
    return std::nullopt;
  }

  void count_deadline_shed(int64_t deadline_abs) {
    (deadline_abs <= now() ? reg_.counter("shed_expired_on_arrival") : reg_.counter("shed_deadline")).inc();
  }

  void ingress_request(uint64_t conn, http::Message&& msg) {
    reg_.counter("ingress_requests").inc();
    if (cfg_.edge) {
      proto::strip_and_mint(msg, cfg_.codec);
      int64_t t0 = now();
      egress_request(std::move(msg), true, [this, conn, t0](http::Message r) {
        reg_.histogram("edge_latency_us").record(now() - t0);
        ingress_->respond(conn, std::move(r));
      });
      return;
    }
    proto::BrakeContext ctx = proto::decode(msg, cfg_.codec);
    msg.erase(proto::kHdrT0);  // untrusted on ingress
    auto req = std::make_shared<InReq>();
    req->id = ++next_req_;
    req->conn = conn;
    req->arrival_us = now();
    req->deadline_abs_us = req->arrival_us + ctx.deadline_ms * 1000;
    req->incoming_retries = ctx.retries;
    req->msg = std::move(msg);
    if (!ctx.well_formed) reg_.counter("malformed_brake_headers").inc();
    if (!adm_) { start_app(req); return; }
    core::Item it;
    it.id = req->id;
    it.deadline_abs_us = req->deadline_abs_us;
    auto r = adm_->on_arrival(now(), it);
    if (r.would_reject_deadline) {
      reg_.counter("would_reject_deadline").inc();
      req->would_reject = true;
    }
    switch (r.verdict) {
      case core::Verdict::RunNow: start_app(req); break;
      case core::Verdict::Queued: inreqs_[req->id] = req; break;
      case core::Verdict::ShedQueueFull:
        reg_.counter("shed_queue_full").inc();
        reply(req, shed_resp("queue full"));
        break;
      case core::Verdict::ShedDeadline:
        count_deadline_shed(req->deadline_abs_us);
        reply(req, shed_resp("deadline"));
        break;
    }
  }

  void start_app(const std::shared_ptr<InReq>& req) {
    int64_t t = now();
    req->start_us = t;
    inreqs_[req->id] = req;
    reg_.histogram("queue_wait_us").record(t - req->arrival_us);
    http::Message fwd = req->msg;
    int budget = proto::outgoing_retries(req->incoming_retries, cfg_.codec.max_retries, 0);
    proto::encode(fwd, budget, std::max<int64_t>(0, (req->deadline_abs_us - t) / 1000));
    fwd.set(proto::kHdrT0, std::to_string(t));
    if (adm_) {
      req->deadline_timer = loop_->schedule(std::max<int64_t>(0, req->deadline_abs_us - t), [this, req] {
        if (req->responded) return;
        reg_.counter("deadline_expired_in_app").inc();
        reply(req, make_resp(504, "deadline exceeded"));
      });
    }
    app_->send(fwd, 60'000'000, [this, req](sidecar::UpResult&& r) { app_done(req, std::move(r)); });
  }

  void app_done(const std::shared_ptr<InReq>& req, sidecar::UpResult&& r) {
    int64_t t = now();
    if (adm_) adm_->on_complete(t - req->start_us);
    reg_.histogram("service_us").record(t - req->start_us);
    if (!req->responded) {
      http::Message out;
      if (r.kind == OutcomeKind::Response) {
        out = make_resp(r.resp.status, std::move(r.resp.body));
        if (const std::string* e = r.resp.find(proto::kHdrExecuted)) out.add(proto::kHdrExecuted, *e);
      } else {
        out = make_resp(502, "app unavailable");
      }
      reply(req, std::move(out));
    }
    inreqs_.erase(req->id);
    if (adm_) pump();
  }

  void reply(const std::shared_ptr<InReq>& req, http::Message resp) {
    if (req->responded) return;
    req->responded = true;
    loop_->cancel(req->deadline_timer);
    int64_t t = now();
    if (req->would_reject && resp.status == 200 && t <= req->deadline_abs_us)
      reg_.counter("would_reject_but_met_deadline").inc();  // false reject (meaningful in shadow mode)
    reg_.histogram("ingress_latency_us").record(t - req->arrival_us);
    (resp.status == 200 ? reg_.counter("ingress_ok") : reg_.counter("ingress_err")).inc();
    ingress_->respond(req->conn, std::move(resp));
    if (req->start_us == 0) inreqs_.erase(req->id);  // never started: nothing else holds it
  }

  void pump() {
    std::vector<core::Item> expired;
    while (auto it = adm_->pop_runnable(now(), expired)) {
      auto f = inreqs_.find(it->id);
      if (f == inreqs_.end()) { adm_->release_slot(); continue; }
      start_app(f->second);
    }
    for (auto& e : expired) {
      auto f = inreqs_.find(e.id);
      if (f == inreqs_.end()) continue;
      reg_.counter("dropped_expired").inc();
      auto req = f->second;
      reply(req, shed_resp("expired in queue"));
      inreqs_.erase(e.id);
    }
  }

  void sweep() {  // drop queued requests whose deadline passed even if nothing else is happening
    pump();
    loop_->schedule(5000, [this] { sweep(); });
  }

  // ----------------------------------------------------------------- egress
  struct EgTx {
    http::Message req;
    int64_t deadline_abs_us = 0, start_us = 0;
    int budget = 0, attempts = 0;
    bool has_key = false, edge = false;
    std::function<void(http::Message)> done;
  };

  void egress_request(http::Message&& msg, bool edge, std::function<void(http::Message)> done) {
    auto tx = std::make_shared<EgTx>();
    int64_t t = now();
    proto::BrakeContext ctx = proto::decode(msg, cfg_.codec);
    if (!ctx.well_formed) reg_.counter("malformed_brake_headers").inc();
    int64_t elapsed_us = 0;
    if (const std::string* t0 = msg.find(proto::kHdrT0)) {
      char* end = nullptr;
      long long v = std::strtoll(t0->c_str(), &end, 10);
      if (end && *end == '\0' && v > 0 && v <= t && t - v <= cfg_.codec.max_deadline_ms * 1000) elapsed_us = t - v;
    }
    tx->start_us = t;
    tx->deadline_abs_us = t + ctx.deadline_ms * 1000 - elapsed_us - int64_t{cfg_.margin_ms} * 1000;
    tx->budget = proto::outgoing_retries(ctx.retries, cfg_.codec.max_retries, 0);
    tx->has_key = msg.find(proto::kHdrIdemKey) != nullptr;
    tx->edge = edge;
    tx->done = std::move(done);
    msg.erase(proto::kHdrT0);
    tx->req = std::move(msg);
    reg_.counter("egress_requests").inc();
    policy_->on_original_request();
    if (policy_->respects_deadline() && tx->deadline_abs_us <= t) {
      reg_.counter("egress_expired_before_send").inc();
      tx->done(shed_resp("deadline expired before send"));
      return;
    }
    if (!down_) { tx->done(make_resp(502, "no downstream")); return; }
    attempt(tx);
  }

  void attempt(const std::shared_ptr<EgTx>& tx) {
    if (!policy_->allow_attempt()) {
      AttemptResult ar{OutcomeKind::LocalReject, 0, false};
      reg_.counter("egress_local_reject").inc();
      decide(tx, ar, sidecar::UpResult{OutcomeKind::LocalReject, {}, 0});
      return;
    }
    ++tx->attempts;
    reg_.counter("egress_attempts").inc();
    int64_t t = now();
    int64_t remaining = tx->deadline_abs_us - t;
    int64_t timeout = int64_t{cfg_.attempt_timeout_ms} * 1000;
    if (policy_->respects_deadline()) timeout = std::min(timeout, std::max<int64_t>(remaining, 1000));
    http::Message out = tx->req;
    proto::encode(out, tx->budget, std::max<int64_t>(0, remaining / 1000));
    down_->send(out, timeout, [this, tx](sidecar::UpResult&& r) { attempt_done(tx, std::move(r)); });
  }

  void attempt_done(const std::shared_ptr<EgTx>& tx, sidecar::UpResult&& r) {
    AttemptResult ar;
    ar.kind = r.kind;
    if (r.kind == OutcomeKind::Response) {
      ar.status = r.resp.status;
      const std::string* e = r.resp.find(proto::kHdrExecuted);
      ar.shed = r.resp.status == 503 && e && *e == "no";
    }
    policy_->on_attempt_result(ar);
    if (ar.shed) reg_.counter("shed_received").inc();
    if (ar.success()) {
      reg_.histogram("attempt_ok_us").record(r.elapsed_us);
      est_attempt_us_ = est_attempt_us_ == 0 ? static_cast<double>(r.elapsed_us)
                                             : est_attempt_us_ + 0.2 * (static_cast<double>(r.elapsed_us) - est_attempt_us_);
    }
    if (ar.success()) { finish(tx, std::move(r), ar); return; }
    decide(tx, ar, std::move(r));
  }

  void decide(const std::shared_ptr<EgTx>& tx, const AttemptResult& ar, sidecar::UpResult&& r) {
    core::RetryCtx c;
    c.method = tx->req.method;
    c.has_idempotency_key = tx->has_key;
    c.attempts_made = tx->attempts;
    c.budget_remaining = tx->budget;
    c.remaining_us = tx->deadline_abs_us - now();
    c.est_attempt_us = static_cast<int64_t>(est_attempt_us_);
    c.is_edge = tx->edge;
    core::Decision d = policy_->on_failure(c, ar);
    if (!d.retry) {
      reg_.counter(std::string("retry_denied_") + deny_name(d.deny)).inc();
      finish(tx, std::move(r), ar);
      return;
    }
    if (d.spend_request_unit) --tx->budget;
    reg_.counter("egress_retries").inc();
    loop_->schedule(d.delay_us, [this, tx] { attempt(tx); });
  }

  static const char* deny_name(core::DenyReason r) {
    using R = core::DenyReason;
    switch (r) {
      case R::NotRetryable: return "not_retryable";
      case R::Unsafe: return "unsafe";
      case R::Deadline: return "deadline";
      case R::RequestBudget: return "request_budget";
      case R::ServiceBudget: return "service_budget";
      case R::MaxAttempts: return "max_attempts";
      case R::NotAllowedHere: return "not_allowed_here";
      case R::Throttled: return "throttled";
      default: return "none";
    }
  }

  void finish(const std::shared_ptr<EgTx>& tx, sidecar::UpResult&& r, const AttemptResult& ar) {
    http::Message out;
    switch (r.kind) {
      case OutcomeKind::Response:
        out = make_resp(r.resp.status, std::move(r.resp.body));
        if (const std::string* e = r.resp.find(proto::kHdrExecuted)) out.add(proto::kHdrExecuted, *e);
        break;
      case OutcomeKind::ConnectFailed: out = shed_resp("connect failed"); out.status = 502; break;
      case OutcomeKind::LocalReject: out = shed_resp("throttled locally"); break;
      case OutcomeKind::Timeout: out = make_resp(504, "attempt timeout"); break;
      case OutcomeKind::RecvFailed: out = make_resp(502, "connection broke"); break;
    }
    (void)ar;
    reg_.histogram("egress_latency_us").record(now() - tx->start_us);
    auto done = std::move(tx->done);
    done(std::move(out));
  }

  Config cfg_;
  std::unique_ptr<net::EventLoop> loop_;
  SteadyClock clk_;
  Registry reg_;
  std::mt19937_64 rng_;
  std::uniform_real_distribution<double> uni_{0.0, 1.0};
  std::unique_ptr<core::RetryPolicy> policy_;
  std::unique_ptr<core::Admission> adm_;
  std::unique_ptr<sidecar::Upstream> down_, app_;
  std::unique_ptr<sidecar::HttpServer> ingress_, egress_;
  std::unordered_map<uint64_t, std::shared_ptr<InReq>> inreqs_;
  uint64_t next_req_ = 0;
  double est_attempt_us_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
  Config c;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&] { return std::string(i + 1 < argc ? argv[++i] : ""); };
    auto onoff = [&] { return next() == "on"; };
    if (a == "--ingress-port") c.ingress_port = static_cast<uint16_t>(std::stoi(next()));
    else if (a == "--egress-port") c.egress_port = static_cast<uint16_t>(std::stoi(next()));
    else if (a == "--app-port") c.app_port = static_cast<uint16_t>(std::stoi(next()));
    else if (a == "--downstream") c.downstream = next();
    else if (a == "--edge") c.edge = true;
    else if (a == "--policy") c.policy = next();
    else if (a == "--attempts") c.retry.max_attempts = std::stoi(next());
    else if (a == "--attempt-timeout-ms") c.attempt_timeout_ms = std::stoi(next());
    else if (a == "--margin-ms") c.margin_ms = std::stoi(next());
    else if (a == "--admission") c.admission = onoff();
    else if (a == "--max-inflight") c.max_inflight = std::stoi(next());
    else if (a == "--queue-cap") c.queue_cap = static_cast<size_t>(std::stoi(next()));
    else if (a == "--sched") c.sched = next() == "alifo" ? core::Sched::AdaptiveLifo : core::Sched::Fifo;
    else if (a == "--deadline-aware") c.deadline_aware = onoff();
    else if (a == "--shadow") c.shadow = true;
    else if (a == "--lifo-threshold-ms") c.lifo_threshold_us = std::stoi(next()) * 1000;
    else if (a == "--initial-retries") c.codec.initial_retries = std::stoi(next());
    else if (a == "--default-deadline-ms") c.codec.default_deadline_ms = std::stoi(next());
    else if (a == "--max-upstream-conns") c.max_upstream_conns = static_cast<size_t>(std::stoi(next()));
    else if (a == "--seed") c.seed = std::stoull(next());
    else if (a == "--name") c.name = next();
    else { std::cerr << "unknown arg " << a << "\n"; return 2; }
  }
  return Sidecar(std::move(c)).run();
}
