#include "proto/codec.h"

#include <algorithm>

namespace brake::proto {
namespace {

// Digits only, 1..9 characters, no sign/space/hex. Leading zeros allowed up to the length cap.
bool parse_strict(const std::string& s, int64_t& out) {
  if (s.empty() || s.size() > 9) return false;
  int64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + (c - '0');
  }
  out = v;
  return true;
}

}  // namespace

BrakeContext decode(const http::Message& m, const CodecConfig& cfg) {
  BrakeContext bad;
  bad.retries = 0;
  bad.deadline_ms = cfg.default_deadline_ms;
  bad.well_formed = false;

  if (m.count(kHdrRetries) != 1 || m.count(kHdrDeadline) != 1) return bad;
  int64_t r, d;
  if (!parse_strict(*m.find(kHdrRetries), r) || !parse_strict(*m.find(kHdrDeadline), d)) return bad;

  BrakeContext ok;
  ok.retries = static_cast<int>(std::min<int64_t>(r, cfg.max_retries));
  ok.deadline_ms = std::min<int64_t>(d, cfg.max_deadline_ms);
  ok.well_formed = true;
  return ok;
}

void encode(http::Message& m, int retries, int64_t deadline_ms) {
  m.set(kHdrRetries, std::to_string(std::max(retries, 0)));
  m.set(kHdrDeadline, std::to_string(std::max<int64_t>(deadline_ms, 0)));
}

void strip_and_mint(http::Message& m, const CodecConfig& cfg) {
  m.erase(kHdrRetries);
  m.erase(kHdrDeadline);
  m.erase(kHdrExecuted);
  m.erase(kHdrT0);
  encode(m, cfg.initial_retries, cfg.default_deadline_ms);
}

int outgoing_retries(int incoming, int local_cap, int spent_here) {
  int v = std::min(incoming, local_cap) - std::max(spent_here, 0);
  return std::max(v, 0);
}

}  // namespace brake::proto
