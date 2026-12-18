#include "core/safe_retry.h"

namespace brake::core {

bool is_idempotent_method(std::string_view m) {
  return m == "GET" || m == "HEAD" || m == "PUT" || m == "DELETE" || m == "OPTIONS" || m == "TRACE";
}

bool brake_retry_safe(std::string_view method, bool has_key, const AttemptResult& r) {
  bool safe_to_repeat = is_idempotent_method(method) || has_key;
  switch (r.kind) {
    case OutcomeKind::ConnectFailed:
    case OutcomeKind::LocalReject:
      return true;  // provably not executed, any method
    case OutcomeKind::Timeout:
    case OutcomeKind::RecvFailed:
      return safe_to_repeat;
    case OutcomeKind::Response:
      if (r.shed) return false;  // terminal at this hop
      if (r.status == 502 || r.status == 504 || r.status == 503) return safe_to_repeat;
      return false;
  }
  return false;
}

bool naive_retryable(const AttemptResult& r) {
  return r.kind != OutcomeKind::Response || r.status >= 500;
}

}  // namespace brake::core
