#pragma once
// Safe-retry rules (spec 4.4). Pure logic.
#include <string_view>

namespace brake::core {

enum class OutcomeKind {
  Response,        // got an HTTP response (see status/shed)
  ConnectFailed,   // never connected: provably not executed
  Timeout,         // per-attempt timeout: may have executed
  RecvFailed,      // sent, then connection broke without a response: may have executed
  LocalReject,     // rejected locally before sending (baseline B4): not executed
};

struct AttemptResult {
  OutcomeKind kind = OutcomeKind::Response;
  int status = 0;
  bool shed = false;  // 503 carrying x-brake-executed: no
  bool success() const { return kind == OutcomeKind::Response && status < 500; }
};

bool is_idempotent_method(std::string_view method);  // GET, HEAD, PUT, DELETE (OPTIONS/TRACE too)

// Brake's rule: may this failed attempt be retried without risking unsafe duplicate execution?
// Shed responses are terminal at the hop (spec 10.1). 500 is not retryable.
bool brake_retry_safe(std::string_view method, bool has_idempotency_key, const AttemptResult& r);

// Naive baselines retry anything that looks like a failure, including sheds and non-idempotent
// requests (that is what makes them dangerous).
bool naive_retryable(const AttemptResult& r);

}  // namespace brake::core
