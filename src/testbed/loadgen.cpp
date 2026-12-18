// Open-loop HTTP load generator. Arrivals follow a fixed schedule independent of responses
// (closed-loop load hides overload). Latency is measured from the INTENDED send time, so a
// saturated generator cannot hide delay (no coordinated omission). The client gives up at the
// deadline. Writes one CSV row per second (by completion time) and a summary to stderr.
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "net/event_loop.h"
#include "net/socket.h"
#include "proto/http.h"
#include "util/metrics.h"

using namespace brake;

namespace {

struct Config {
  std::string host = "127.0.0.1";
  uint16_t port = 8100;
  double rate = 100;
  int duration_s = 10;
  int deadline_ms = 1000;
  std::string path = "/work";
  double post_fraction = 0;  // fraction of requests sent as POST /counter (non-idempotent)
  double idem_key_fraction = 0;
  std::string out = "";
  int max_conns = 3000;  // generator-side cap (macOS has ~16k ephemeral ports in total); excess counted as dropped
};

struct Bucket {
  uint64_t sent = 0, ok = 0, late = 0, err = 0, timeout = 0, dropped = 0;
  Histogram lat;
};

struct Req {
  int fd = -1;
  uint64_t id = 0;
  int64_t intended_us = 0;
  std::string out;
  size_t off = 0;
  std::string in;
  bool connecting = true, head_done = false;
  http::Message resp;
  http::Head head;
  net::TimerId timer = 0;
  bool is_post = false;
};

class LoadGen {
 public:
  explicit LoadGen(Config c) : cfg_(std::move(c)), loop_(net::EventLoop::create()) {}

  int run() {
    net::ignore_sigpipe();
    long lim = net::raise_fd_limit(10240);
    cfg_.max_conns = static_cast<int>(std::min<long>(cfg_.max_conns, lim - 200));
    nb_ = static_cast<size_t>(cfg_.duration_s) + 10;
    buckets_ = std::make_unique<Bucket[]>(nb_);
    start_us_ = loop_->now_us() + 200000;
    total_ = static_cast<uint64_t>(cfg_.rate * cfg_.duration_s);
    loop_->schedule(200000, [this] { tick(); });
    loop_->run();
    return report();
  }

 private:
  size_t bucket_for(int64_t now) {
    int64_t s = (now - start_us_) / 1000000;
    return static_cast<size_t>(std::clamp<int64_t>(s, 0, static_cast<int64_t>(nb_) - 1));
  }

  void tick() {
    int64_t now = loop_->now_us();
    while (issued_ < total_) {
      int64_t intended = start_us_ + static_cast<int64_t>(static_cast<double>(issued_) * 1e6 / cfg_.rate);
      if (intended > now) break;
      max_lag_us_ = std::max(max_lag_us_, now - intended);
      issue(intended);
      ++issued_;
    }
    if (issued_ >= total_ && inflight_ == 0) { loop_->stop(); return; }
    if (issued_ >= total_ && now > start_us_ + (int64_t{cfg_.duration_s} * 1000000) + int64_t{cfg_.deadline_ms} * 1000 + 2000000) {
      loop_->stop();
      return;
    }
    loop_->schedule(1000, [this] { tick(); });
  }

  void issue(int64_t intended) {
    Bucket& b = buckets_[bucket_for(intended)];
    b.sent++;
    if (inflight_ >= cfg_.max_conns) { b.dropped++; return; }  // generator limit; reported
    auto r = std::make_shared<Req>();
    r->id = ++next_id_;
    r->intended_us = intended;
    std::uniform_real_distribution<double> u(0, 1);
    http::Message m;
    r->is_post = u(rng_) < cfg_.post_fraction;
    m.method = r->is_post ? "POST" : "GET";
    m.target = r->is_post ? "/counter" : cfg_.path;
    m.add("host", "loadgen");
    m.add("x-request-id", std::to_string(r->id));
    if (r->is_post && u(rng_) < cfg_.idem_key_fraction) m.add("idempotency-key", "k" + std::to_string(r->id));
    if (r->is_post) m.body = "1";
    r->out = http::serialize_request(m);
    r->fd = -1;
    while (!idle_.empty() && r->fd < 0) {  // reuse a keep-alive connection if one is still idle
      int cand = idle_.front();
      idle_.pop_front();
      if (idle_set_.erase(cand)) r->fd = cand;
    }
    bool reused = r->fd >= 0;
    if (!reused) r->fd = net::connect_nb(cfg_.host, cfg_.port);
    if (r->fd < 0) { b.err++; return; }
    r->connecting = !reused;
    inflight_++;
    reqs_[r->fd] = r;
    loop_->watch(r->fd, net::kWrite, [this](int fd, uint32_t ev) { on_io(fd, ev); });
    int64_t left = intended + int64_t{cfg_.deadline_ms} * 1000 - loop_->now_us();
    int fd = r->fd;
    r->timer = loop_->schedule(left, [this, fd, r] {
      if (reqs_.count(fd) && reqs_[fd] == r) finish(r, Outcome::Timeout);
    });
  }

  enum class Outcome { Ok, Err, Timeout };

  void finish(const std::shared_ptr<Req>& r, Outcome o) {
    int64_t now = loop_->now_us();
    Bucket& b = buckets_[bucket_for(now)];
    int64_t lat = now - r->intended_us;
    if (o == Outcome::Ok) {
      if (lat <= int64_t{cfg_.deadline_ms} * 1000) { b.ok++; b.lat.record(lat); all_lat_.record(lat); lat_vec_.push_back(lat); }
      else b.late++;
    } else if (o == Outcome::Timeout) b.timeout++;
    else b.err++;
    loop_->cancel(r->timer);
    loop_->unwatch(r->fd);
    int fd = r->fd;
    reqs_.erase(fd);
    inflight_--;
    bool clean = (o == Outcome::Ok || (o == Outcome::Err && r->head_done)) && r->resp.keep_alive &&
                 r->in.size() == r->head.head_len + r->head.content_length;
    if (clean) {  // park for reuse; watch for peer close while idle
      idle_.push_back(fd);
      idle_set_.insert(fd);
      loop_->watch(fd, net::kRead, [this](int f, uint32_t) {
        if (!idle_set_.erase(f)) return;
        loop_->unwatch(f);
        ::close(f);
      });
    } else {
      net::close_abort(fd);  // abandoned/failed: RST, no TIME_WAIT
    }
  }

  void on_io(int fd, uint32_t ev) {
    auto it = reqs_.find(fd);
    if (it == reqs_.end()) return;
    auto r = it->second;
    if (r->connecting && (ev & net::kWrite)) {
      if (net::connect_result(fd) != 0) { finish(r, Outcome::Err); return; }
      r->connecting = false;
    }
    if (!r->connecting && r->off < r->out.size()) {
      while (r->off < r->out.size()) {
        ssize_t n = ::send(fd, r->out.data() + r->off, r->out.size() - r->off, 0);
        if (n > 0) { r->off += static_cast<size_t>(n); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        finish(r, Outcome::Err);
        return;
      }
      loop_->watch(fd, net::kRead, [this](int f, uint32_t e) { on_io(f, e); });
      return;
    }
    if (ev & net::kRead) {
      char buf[8192];
      for (;;) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n > 0) { r->in.append(buf, static_cast<size_t>(n)); continue; }
        if (n == 0) { if (!complete(r)) { finish(r, Outcome::Err); return; } break; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        finish(r, Outcome::Err);
        return;
      }
      if (complete(r)) finish(r, r->resp.status == 200 ? Outcome::Ok : Outcome::Err);
    }
  }

  bool complete(const std::shared_ptr<Req>& r) {
    if (!r->head_done) {
      r->head = http::parse_head(http::Kind::Response, r->in, r->resp);
      if (r->head.status != http::ParseStatus::Ok) return false;
      r->head_done = true;
    }
    return r->in.size() >= r->head.head_len + r->head.content_length;
  }

  int report() {
    std::ostream* os = &std::cout;
    std::ofstream f;
    if (!cfg_.out.empty()) { f.open(cfg_.out); os = &f; }
    *os << "t,sent,ok,late,err,timeout,dropped,p50_ms,p99_ms,p999_ms\n";
    uint64_t sent = 0, ok = 0, to = 0, er = 0, late = 0, dr = 0;
    for (size_t i = 0; i < nb_; ++i) {
      auto& b = buckets_[i];
      if (!b.sent && !b.ok && !b.late && !b.err && !b.timeout) continue;
      *os << i << "," << b.sent << "," << b.ok << "," << b.late << "," << b.err << "," << b.timeout << ","
          << b.dropped << "," << b.lat.quantile(0.5) / 1000.0 << "," << b.lat.quantile(0.99) / 1000.0 << ","
          << b.lat.quantile(0.999) / 1000.0 << "\n";
      sent += b.sent; ok += b.ok; to += b.timeout; er += b.err; late += b.late; dr += b.dropped;
    }
    std::sort(lat_vec_.begin(), lat_vec_.end());
    auto q = [&](double p) { return lat_vec_.empty() ? 0.0 : static_cast<double>(lat_vec_[std::min(lat_vec_.size() - 1, static_cast<size_t>(p * static_cast<double>(lat_vec_.size())))]) / 1000.0; };
    double sum = 0;
    for (auto v : lat_vec_) sum += static_cast<double>(v);
    std::cerr << "summary sent=" << sent << " ok=" << ok << " late=" << late << " err=" << er
              << " timeout=" << to << " dropped=" << dr << " max_lag_ms=" << max_lag_us_ / 1000.0
              << " mean_ms=" << (lat_vec_.empty() ? 0.0 : sum / static_cast<double>(lat_vec_.size()) / 1000.0)
              << " p50_ms=" << q(0.5) << " p99_ms=" << q(0.99) << " p999_ms=" << q(0.999) << "\n";
    return 0;
  }

  Config cfg_;
  std::unique_ptr<net::EventLoop> loop_;
  std::mt19937_64 rng_{12345};
  int64_t start_us_ = 0, max_lag_us_ = 0;
  uint64_t total_ = 0, issued_ = 0, next_id_ = 0;
  int inflight_ = 0;
  std::unordered_map<int, std::shared_ptr<Req>> reqs_;
  std::deque<int> idle_;
  std::unordered_set<int> idle_set_;
  std::unique_ptr<Bucket[]> buckets_;
  size_t nb_ = 0;
  Histogram all_lat_;
  std::vector<int64_t> lat_vec_;
};

}  // namespace

int main(int argc, char** argv) {
  Config c;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&] { return std::string(i + 1 < argc ? argv[++i] : ""); };
    if (a == "--target") { auto s = next(); auto p = s.rfind(':'); c.host = s.substr(0, p); c.port = static_cast<uint16_t>(std::stoi(s.substr(p + 1))); }
    else if (a == "--rate") c.rate = std::stod(next());
    else if (a == "--duration") c.duration_s = std::stoi(next());
    else if (a == "--deadline-ms") c.deadline_ms = std::stoi(next());
    else if (a == "--path") c.path = next();
    else if (a == "--post-fraction") c.post_fraction = std::stod(next());
    else if (a == "--idem-key-fraction") c.idem_key_fraction = std::stod(next());
    else if (a == "--out") c.out = next();
    else { std::cerr << "unknown arg " << a << "\n"; return 2; }
  }
  return LoadGen(std::move(c)).run();
}
