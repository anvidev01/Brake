#include "util/metrics.h"

#include <algorithm>

namespace brake {

int Histogram::index_of(int64_t v) {
  if (v < 0) v = 0;
  if (v < 16) return static_cast<int>(v);
  int e = 63 - __builtin_clzll(static_cast<uint64_t>(v));  // >= 4
  int sub = static_cast<int>((static_cast<uint64_t>(v) >> (e - 3)) & 7);
  int idx = 16 + (e - 4) * 8 + sub;
  return std::min(idx, kBuckets - 1);
}

int64_t Histogram::lower_bound_of(int idx) {
  if (idx < 16) return idx;
  int e = (idx - 16) / 8 + 4;
  int sub = (idx - 16) % 8;
  return (static_cast<int64_t>(8 + sub)) << (e - 3);
}

void Histogram::record(int64_t v) {
  b_[static_cast<size_t>(index_of(v))].fetch_add(1, std::memory_order_relaxed);
  count_.fetch_add(1, std::memory_order_relaxed);
  int64_t cur = max_.load(std::memory_order_relaxed);
  while (v > cur && !max_.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
  }
}

int64_t Histogram::quantile(double q) const {
  uint64_t total = count();
  if (total == 0) return 0;
  uint64_t target = static_cast<uint64_t>(q * static_cast<double>(total));
  if (target >= total) target = total - 1;
  uint64_t acc = 0;
  for (int i = 0; i < kBuckets; ++i) {
    acc += b_[static_cast<size_t>(i)].load(std::memory_order_relaxed);
    if (acc > target) return lower_bound_of(i);
  }
  return max();
}

Counter& Registry::counter(const std::string& n) {
  std::lock_guard<std::mutex> g(mu_);
  auto& p = counters_[n];
  if (!p) p = std::make_unique<Counter>();
  return *p;
}
Gauge& Registry::gauge(const std::string& n) {
  std::lock_guard<std::mutex> g(mu_);
  auto& p = gauges_[n];
  if (!p) p = std::make_unique<Gauge>();
  return *p;
}
Histogram& Registry::histogram(const std::string& n) {
  std::lock_guard<std::mutex> g(mu_);
  auto& p = hists_[n];
  if (!p) p = std::make_unique<Histogram>();
  return *p;
}

std::string Registry::to_json() const {
  std::lock_guard<std::mutex> g(mu_);
  std::string o = "{\"counters\":{";
  bool first = true;
  for (auto& [k, v] : counters_) {
    o += (first ? "\"" : ",\"") + k + "\":" + std::to_string(v->value());
    first = false;
  }
  o += "},\"gauges\":{";
  first = true;
  for (auto& [k, v] : gauges_) {
    o += (first ? "\"" : ",\"") + k + "\":" + std::to_string(v->value());
    first = false;
  }
  o += "},\"histograms\":{";
  first = true;
  for (auto& [k, h] : hists_) {
    o += (first ? "\"" : ",\"") + k + "\":{\"count\":" + std::to_string(h->count()) +
         ",\"p50\":" + std::to_string(h->quantile(0.5)) +
         ",\"p99\":" + std::to_string(h->quantile(0.99)) +
         ",\"p999\":" + std::to_string(h->quantile(0.999)) +
         ",\"max\":" + std::to_string(h->max()) + "}";
    first = false;
  }
  o += "}}";
  return o;
}

}  // namespace brake
