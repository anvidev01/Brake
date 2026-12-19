#pragma once
// Minimal HTTP/1.1 server on the EventLoop: one request at a time per connection.
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>

#include "net/event_loop.h"
#include "proto/http.h"

namespace brake::sidecar {

class HttpServer {
 public:
  struct Handlers {
    // After the head is parsed, before the body is read. Returning a response short-circuits the
    // request (used to shed cheaply). If a body was declared the connection is closed afterwards.
    std::function<std::optional<http::Message>(uint64_t conn, const http::Message& head, size_t content_length)> on_head;
    std::function<void(uint64_t conn, http::Message&& req)> on_request;
  };
  HttpServer(net::EventLoop& loop, int listen_fd, Handlers h);
  ~HttpServer();
  // No-op if the connection is gone. Returns false in that case.
  bool respond(uint64_t conn, http::Message resp);
  bool alive(uint64_t conn) const { return by_id_.count(conn) > 0; }
  size_t connections() const { return by_id_.size(); }

 private:
  struct Conn {
    int fd;
    uint64_t id;
    std::string in, out;
    size_t out_off = 0;
    bool busy = false, close_after = false, req_keep_alive = true;
    bool head_parsed = false;
    http::Message head;
    http::Head hinfo;
  };
  void accept_all();
  void on_io(int fd, uint32_t ev);
  void pump(const std::shared_ptr<Conn>& c);
  void flush(const std::shared_ptr<Conn>& c);
  void close_conn(const std::shared_ptr<Conn>& c);

  net::EventLoop& loop_;
  int lfd_;
  Handlers h_;
  uint64_t next_id_ = 1;
  std::unordered_map<int, std::shared_ptr<Conn>> by_fd_;
  std::unordered_map<uint64_t, std::shared_ptr<Conn>> by_id_;
};

}  // namespace brake::sidecar
