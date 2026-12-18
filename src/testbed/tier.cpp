// Testbed tier service: HTTP server with configurable service time, worker count and optional
// downstream call. The bottom tier (--db) serves a real PostgreSQL query. Contains NO Brake retry
// logic; --attempts/--backoff exist only to emulate in-app retries for the B1/B2 reproduction
// (milestone M3). Under the sidecar the app uses --attempts 1 and forwards x-brake-* headers.
#ifdef BRAKE_HAVE_PG
#include <libpq-fe.h>
#endif

#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "net/event_loop.h"
#include "net/socket.h"
#include "proto/http.h"
#include "testbed/blocking_client.h"
#include "util/metrics.h"

using namespace brake;
using Clock = std::chrono::steady_clock;

namespace {

struct Config {
  uint16_t port = 8100;
  int workers = 8;
  int service_ms = 10;
  std::string downstream;  // host:port or empty
  int attempts = 1;        // in-app attempts (testbed emulation of client retries)
  bool backoff_jitter = false;
  int attempt_timeout_ms = 500;
  std::string db;          // libpq conninfo; non-empty => bottom tier
  std::string name = "tier";
};

struct Faults {
  std::atomic<int> latency_ms{0};
  std::atomic<int> capacity{-1};   // -1 = all workers
  std::atomic<int> lose_pct{0};    // % of POST /counter responses dropped after execution
};

struct Job {
  uint64_t conn_id;
  http::Message req;
};

struct Conn {
  int fd;
  uint64_t id;
  std::string in, out;
  size_t out_off = 0;
  bool busy = false, close_after = false;
};

class Tier {
 public:
  explicit Tier(Config c) : cfg_(std::move(c)), loop_(net::EventLoop::create()) {
    if (!cfg_.downstream.empty()) {
      auto p = cfg_.downstream.rfind(':');
      ds_host_ = cfg_.downstream.substr(0, p);
      ds_port_ = static_cast<uint16_t>(std::stoi(cfg_.downstream.substr(p + 1)));
    }
  }

  int run() {
    net::ignore_sigpipe();
    net::raise_fd_limit(10240);
    uint16_t bound = 0;
    lfd_ = net::listen_tcp("127.0.0.1", cfg_.port, 1024, &bound);
    if (lfd_ < 0) { std::cerr << "listen failed\n"; return 1; }
    for (int i = 0; i < cfg_.workers; ++i) threads_.emplace_back([this, i] { worker(i); });
    loop_->watch(lfd_, net::kRead, [this](int, uint32_t) { accept_all(); });
    std::cout << "READY " << cfg_.name << " port=" << bound << std::endl;
    loop_->run();
    return 0;
  }

 private:
  // ---------- event-loop side ----------
  void accept_all() {
    for (;;) {
      int fd = net::accept_nb(lfd_);
      if (fd < 0) return;
      auto c = std::make_shared<Conn>();
      c->fd = fd;
      c->id = next_conn_++;
      conns_[fd] = c;
      by_id_[c->id] = c;
      loop_->watch(fd, net::kRead, [this](int f, uint32_t ev) { on_io(f, ev); });
    }
  }

  void close_conn(const std::shared_ptr<Conn>& c) {
    loop_->unwatch(c->fd);
    ::close(c->fd);
    conns_.erase(c->fd);
    by_id_.erase(c->id);
  }

  void on_io(int fd, uint32_t ev) {
    auto it = conns_.find(fd);
    if (it == conns_.end()) return;
    auto c = it->second;
    if (ev & net::kWrite) flush(c);
    if (!conns_.count(fd)) return;
    if (!(ev & net::kRead)) return;
    char buf[16384];
    for (;;) {
      ssize_t n = ::recv(fd, buf, sizeof buf, 0);
      if (n > 0) { if (!c->busy) c->in.append(buf, static_cast<size_t>(n)); continue; }
      if (n == 0) { close_conn(c); return; }
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      if (errno == EINTR) continue;
      close_conn(c);
      return;
    }
    try_dispatch(c);
  }

  void try_dispatch(const std::shared_ptr<Conn>& c) {
    if (c->busy || c->in.empty()) return;
    http::Message m;
    http::Head h = http::parse_head(http::Kind::Request, c->in, m);
    if (h.status == http::ParseStatus::NeedMore) return;
    if (h.status != http::ParseStatus::Ok) { close_conn(c); return; }
    if (c->in.size() < h.head_len + h.content_length) return;
    m.body = c->in.substr(h.head_len, h.content_length);
    c->in.erase(0, h.head_len + h.content_length);
    if (m.target.rfind("/admin/", 0) == 0) { admin(c, m); return; }
    c->busy = true;
    reg_.counter("arrivals").inc();
    {
      std::lock_guard<std::mutex> g(mu_);
      queue_.push_back(Job{c->id, std::move(m)});
      reg_.gauge("queue_depth").set(static_cast<int64_t>(queue_.size()));
    }
    cv_.notify_one();
  }

  void respond(const std::shared_ptr<Conn>& c, http::Message r, bool keep) {
    r.keep_alive = keep;
    c->out += http::serialize_response(r);
    c->close_after = !keep;
    flush(c);
  }

  void flush(const std::shared_ptr<Conn>& c) {
    while (c->out_off < c->out.size()) {
      ssize_t n = ::send(c->fd, c->out.data() + c->out_off, c->out.size() - c->out_off, 0);
      if (n > 0) { c->out_off += static_cast<size_t>(n); continue; }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        loop_->watch(c->fd, net::kRead | net::kWrite, [this](int f, uint32_t e) { on_io(f, e); });
        return;
      }
      close_conn(c);
      return;
    }
    c->out.clear();
    c->out_off = 0;
    loop_->watch(c->fd, net::kRead, [this](int f, uint32_t e) { on_io(f, e); });
    if (c->close_after) { close_conn(c); return; }
    c->busy = false;
    try_dispatch(c);
  }

  static http::Message text(int status, std::string body) {
    http::Message r;
    r.status = status;
    r.body = std::move(body);
    return r;
  }

  void admin(const std::shared_ptr<Conn>& c, const http::Message& m) {
    auto arg = [&](const char* k, int def) {
      std::string key = std::string(k) + "=";
      size_t p = m.target.find(key);
      return p == std::string::npos ? def : std::atoi(m.target.c_str() + p + key.size());
    };
    if (m.target.rfind("/admin/metrics", 0) == 0) {
      reg_.gauge("post_distinct").set(static_cast<int64_t>(distinct_count()));
      respond(c, text(200, reg_.to_json()), true);
    } else if (m.target.rfind("/admin/fault", 0) == 0) {
      if (arg("reset", 0)) { faults_.latency_ms = 0; faults_.capacity = -1; faults_.lose_pct = 0; }
      else {
        faults_.latency_ms = arg("latency_ms", faults_.latency_ms);
        faults_.capacity = arg("capacity", faults_.capacity);
        faults_.lose_pct = arg("lose_pct", faults_.lose_pct);
      }
      cv_.notify_all();
      respond(c, text(200, "ok"), true);
    } else if (m.target.rfind("/admin/health", 0) == 0) {
      respond(c, text(200, "ok"), true);
    } else {
      respond(c, text(404, "no"), true);
    }
  }

  // ---------- worker side ----------
  size_t distinct_count() {
    std::lock_guard<std::mutex> g(ids_mu_);
    return ids_.size();
  }

  void worker(int idx) {
    testbed::BlockingClient client;
    std::mt19937 rng(static_cast<unsigned>(idx) * 7919u + 13u);
#ifdef BRAKE_HAVE_PG
    PGconn* pg = nullptr;
    if (!cfg_.db.empty()) pg = PQconnectdb(cfg_.db.c_str());
#endif
    for (;;) {
      Job job;
      {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [&] {
          int cap = faults_.capacity.load();
          return stop_ || (!queue_.empty() && (cap < 0 || idx < cap));
        });
        if (stop_) return;
        job = std::move(queue_.front());
        queue_.pop_front();
        reg_.gauge("queue_depth").set(static_cast<int64_t>(queue_.size()));
      }
      reg_.gauge("inflight").add(1);
      auto t0 = Clock::now();
      bool drop_response = false;
      http::Message resp;
#ifdef BRAKE_HAVE_PG
      resp = handle(job.req, client, rng, pg, drop_response);
#else
      resp = handle(job.req, client, rng, nullptr, drop_response);
#endif
      reg_.histogram("latency_us").record(
          std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count());
      reg_.gauge("inflight").add(-1);
      (resp.status == 200 ? reg_.counter("completed_ok") : reg_.counter("completed_err")).inc();
      uint64_t id = job.conn_id;
      loop_->post([this, id, resp = std::move(resp), drop_response]() mutable {
        auto it = by_id_.find(id);
        if (it == by_id_.end()) { reg_.counter("orphaned").inc(); return; }  // caller gave up
        auto c = it->second;
        if (drop_response) { reg_.counter("lost_responses").inc(); close_conn(c); return; }
        respond(c, std::move(resp), true);
      });
    }
  }

  void sleep_ms(int ms) {
    if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  }

  http::Message handle(const http::Message& req, testbed::BlockingClient& client, std::mt19937& rng,
                       void* pg, bool& drop_response) {
    int extra = faults_.latency_ms.load();
    if (!cfg_.db.empty()) return handle_db(req, rng, pg, extra, drop_response);
    sleep_ms(cfg_.service_ms + extra);
    if (cfg_.downstream.empty()) return text(200, "ok");
    return call_downstream(req, client, rng);
  }

  http::Message call_downstream(const http::Message& in, testbed::BlockingClient& client,
                                std::mt19937& rng) {
    using O = testbed::CallResult::Outcome;
    http::Message out;
    out.method = in.method;
    out.target = in.target;
    out.body = in.body;
    for (auto& h : in.headers)  // forward Brake headers, idempotency key, request id (spec 3.4)
      if (h.name.rfind("x-brake-", 0) == 0 || h.name == "idempotency-key" || h.name == "x-request-id")
        out.headers.push_back(h);
    int last_status = 502;
    for (int a = 0; a < cfg_.attempts; ++a) {
      if (a > 0) {
        reg_.counter("downstream_retries").inc();
        if (cfg_.backoff_jitter) {
          int cap = std::min(1000, 20 << std::min(a, 6));
          sleep_ms(static_cast<int>(rng() % static_cast<unsigned>(cap + 1)));
        }
      }
      reg_.counter("downstream_calls").inc();
      auto r = client.call(ds_host_, ds_port_, out, cfg_.attempt_timeout_ms);
      if (r.outcome == O::Ok && r.resp.status < 500) return text(r.resp.status, r.resp.body);
      last_status = (r.outcome == O::Timeout) ? 504 : 502;
    }
    return text(last_status, "downstream failed");
  }

  http::Message handle_db(const http::Message& req, std::mt19937& rng, void* pgv, int extra,
                          bool& drop_response) {
#ifdef BRAKE_HAVE_PG
    PGconn* pg = static_cast<PGconn*>(pgv);
    if (!pg || PQstatus(pg) != CONNECTION_OK) {
      if (pg) PQreset(pg);
      if (!pg || PQstatus(pg) != CONNECTION_OK) return text(500, "db unavailable");
    }
    double secs = (cfg_.service_ms + extra) / 1000.0;
    if (req.method == "POST" && req.target.rfind("/counter", 0) == 0) {
      reg_.counter("post_exec").inc();
      if (const std::string* id = req.find("x-request-id")) {
        std::lock_guard<std::mutex> g(ids_mu_);
        ids_.insert(*id);
      }
      std::string s = std::to_string(secs);
      const char* v[1] = {s.c_str()};
      // Service time first (outside the row lock), then the quick non-idempotent write.
      PGresult* sl = PQexecParams(pg, "SELECT pg_sleep($1::float8)", 1, nullptr, v, nullptr, nullptr, 0);
      PQclear(sl);
      PGresult* r = PQexec(pg, "UPDATE counter SET n = n + 1 WHERE id = 1");
      bool ok = PQresultStatus(r) == PGRES_COMMAND_OK;
      PQclear(r);
      if (!ok) return text(500, "db error");
      int pct = faults_.lose_pct.load();
      if (pct > 0 && static_cast<int>(rng() % 100) < pct) drop_response = true;
      return text(200, "ok");
    }
    std::string id = std::to_string(1 + rng() % 10000), s = std::to_string(secs);
    const char* v[2] = {id.c_str(), s.c_str()};
    PGresult* r = PQexecParams(pg, "SELECT payload, pg_sleep($2::float8) FROM items WHERE id = $1::int",
                               2, nullptr, v, nullptr, nullptr, 0);
    bool ok = PQresultStatus(r) == PGRES_TUPLES_OK;
    PQclear(r);
    return ok ? text(200, "ok") : text(500, "db error");
#else
    (void)req; (void)rng; (void)pgv; (void)extra; (void)drop_response;
    return text(500, "built without PostgreSQL");
#endif
  }

  Config cfg_;
  std::unique_ptr<net::EventLoop> loop_;
  int lfd_ = -1;
  std::string ds_host_;
  uint16_t ds_port_ = 0;
  Faults faults_;
  Registry reg_;
  // loop-thread state
  uint64_t next_conn_ = 1;
  std::unordered_map<int, std::shared_ptr<Conn>> conns_;
  std::unordered_map<uint64_t, std::shared_ptr<Conn>> by_id_;
  // worker queue
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Job> queue_;
  bool stop_ = false;
  std::vector<std::thread> threads_;
  // testbed instrumentation (does not alter behaviour)
  std::mutex ids_mu_;
  std::unordered_set<std::string> ids_;
};

}  // namespace

int main(int argc, char** argv) {
  Config c;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&] { return std::string(i + 1 < argc ? argv[++i] : ""); };
    if (a == "--port") c.port = static_cast<uint16_t>(std::stoi(next()));
    else if (a == "--workers") c.workers = std::stoi(next());
    else if (a == "--service-ms") c.service_ms = std::stoi(next());
    else if (a == "--downstream") c.downstream = next();
    else if (a == "--attempts") c.attempts = std::stoi(next());
    else if (a == "--backoff-jitter") c.backoff_jitter = true;
    else if (a == "--attempt-timeout-ms") c.attempt_timeout_ms = std::stoi(next());
    else if (a == "--db") c.db = next();
    else if (a == "--name") c.name = next();
    else { std::cerr << "unknown arg " << a << "\n"; return 2; }
  }
  return Tier(std::move(c)).run();
}
