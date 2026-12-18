#pragma once
// Brake header codec (spec 3.4, 4.5). decode() never rejects a request.
#include <cstdint>

#include "proto/http.h"

namespace brake::proto {

inline constexpr const char* kHdrRetries = "x-brake-retries";
inline constexpr const char* kHdrDeadline = "x-brake-deadline-ms";
inline constexpr const char* kHdrExecuted = "x-brake-executed";
// Sidecar-local: ingress stamps the monotonic time (us) at which it handed the request to the app,
// so the same sidecar's egress can subtract app time from the deadline. Never leaves the host.
inline constexpr const char* kHdrT0 = "x-brake-t0";
inline constexpr const char* kHdrIdemKey = "idempotency-key";

struct CodecConfig {
  int initial_retries = 2;           // minted at the edge
  int64_t default_deadline_ms = 1000;
  int max_retries = 4;               // clamp for incoming values
  int64_t max_deadline_ms = 60000;
};

struct BrakeContext {
  int retries = 0;
  int64_t deadline_ms = 1000;
  bool well_formed = false;  // both headers present, valid and non-duplicated
};

// Strict parse. Missing, duplicated, malformed or out-of-grammar headers yield retries = 0 and
// the default deadline (well_formed = false). Valid values are clamped to the local caps.
BrakeContext decode(const http::Message& m, const CodecConfig& cfg);

// Writes both headers (replacing any existing).
void encode(http::Message& m, int retries, int64_t deadline_ms);

// Edge: remove every client-supplied Brake header, then mint fresh values.
void strip_and_mint(http::Message& m, const CodecConfig& cfg);

// Monotonic budget for the next hop: never above incoming, never above the local cap, never
// below zero, minus any units this hop spent.
int outgoing_retries(int incoming, int local_cap, int spent_here);

}  // namespace brake::proto
