#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace brake {

class Counter {
 public:
  void inc(uint64_t n = 1) { v_.fetch_add(n, std::memory_order_relaxed); }
  uint64_t value() const { return v_.load(std::memory_order_relaxed); }

 private:
  std::atomic<uint64_t> v_{0};
};

class Gauge {
 public:
  void set(int64_t v) { v_.store(v, std::memory_order_relaxed); }
  void add(int64_t d) { v_.fetch_add(d, std::memory_order_relaxed); }
  int64_t value() const { return v_.load(std::memory_order_relaxed); }

 private:
  std::atomic<int64_t> v_{0};
};

// Log-linear histogram (8 sub-buckets per power of two, ~12% worst-case error), values in
// microseconds. Thread-safe recording.
class Histogram {
 public:
  static constexpr int kBuckets = 320;
  void record(int64_t v);
  uint64_t count() const { return count_.load(std::memory_order_relaxed); }
  // Lower bound of the bucket holding quantile q in [0,1]; 0 if empty.
  int64_t quantile(double q) const;
  int64_t max() const { return max_.load(std::memory_order_relaxed); }
  static int index_of(int64_t v);
  static int64_t lower_bound_of(int idx);

 private:
  std::array<std::atomic<uint64_t>, kBuckets> b_{};
  std::atomic<uint64_t> count_{0};
  std::atomic<int64_t> max_{0};
};

class Registry {
 public:
  Counter& counter(const std::string& name);
  Gauge& gauge(const std::string& name);
  Histogram& histogram(const std::string& name);
  std::string to_json() const;

 private:
  mutable std::mutex mu_;
  std::map<std::string, std::unique_ptr<Counter>> counters_;
  std::map<std::string, std::unique_ptr<Gauge>> gauges_;
  std::map<std::string, std::unique_ptr<Histogram>> hists_;
};

}  // namespace brake
