#pragma once
// Blocking HTTP/1.1 client for tier worker threads (testbed app code). One cached keep-alive
// connection per destination per thread. Not used by the sidecar (which is non-blocking).
#include <cstdint>
#include <map>
#include <string>

#include "proto/http.h"

namespace brake::testbed {

struct CallResult {
  enum class Outcome { Ok, ConnectFailed, SendFailed, Timeout, RecvFailed, BadResponse };
  Outcome outcome = Outcome::ConnectFailed;
  http::Message resp;
  int64_t elapsed_us = 0;
};

class BlockingClient {
 public:
  ~BlockingClient();
  CallResult call(const std::string& host, uint16_t port, const http::Message& req, int timeout_ms);

 private:
  int connect_to(const std::string& host, uint16_t port, int64_t deadline_us);
  std::map<std::string, int> cache_;
};

}  // namespace brake::testbed
