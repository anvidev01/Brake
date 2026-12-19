#include "sidecar/http_server.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

#include "net/socket.h"

namespace brake::sidecar {

HttpServer::HttpServer(net::EventLoop& loop, int lfd, Handlers h) : loop_(loop), lfd_(lfd), h_(std::move(h)) {
  loop_.watch(lfd_, net::kRead, [this](int, uint32_t) { accept_all(); });
}

HttpServer::~HttpServer() {
  loop_.unwatch(lfd_);
  ::close(lfd_);
  for (auto& [fd, c] : by_fd_) { loop_.unwatch(fd); ::close(fd); }
}

void HttpServer::accept_all() {
  for (;;) {
    int fd = net::accept_nb(lfd_);
    if (fd < 0) return;
    auto c = std::make_shared<Conn>();
    c->fd = fd;
    c->id = next_id_++;
    by_fd_[fd] = c;
    by_id_[c->id] = c;
    loop_.watch(fd, net::kRead, [this](int f, uint32_t e) { on_io(f, e); });
  }
}

void HttpServer::close_conn(const std::shared_ptr<Conn>& c) {
  loop_.unwatch(c->fd);
  ::close(c->fd);
  by_fd_.erase(c->fd);
  by_id_.erase(c->id);
}

void HttpServer::on_io(int fd, uint32_t ev) {
  auto it = by_fd_.find(fd);
  if (it == by_fd_.end()) return;
  auto c = it->second;
  if (ev & net::kWrite) {
    flush(c);
    if (!by_fd_.count(fd)) return;
  }
  if (!(ev & (net::kRead | net::kHup | net::kError))) return;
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
  pump(c);
}

void HttpServer::pump(const std::shared_ptr<Conn>& c) {
  if (c->busy || c->in.empty()) return;
  if (!c->head_parsed) {
    http::Head h = http::parse_head(http::Kind::Request, c->in, c->head);
    if (h.status == http::ParseStatus::NeedMore) return;
    if (h.status != http::ParseStatus::Ok) {
      http::Message r;
      r.status = h.status == http::ParseStatus::NotImplemented ? 501 : h.status == http::ParseStatus::TooLarge ? 431 : 400;
      r.keep_alive = false;
      c->busy = true;
      c->out += http::serialize_response(r);
      c->close_after = true;
      flush(c);
      return;
    }
    c->hinfo = h;
    c->head_parsed = true;
    if (h_.on_head) {
      if (auto r = h_.on_head(c->id, c->head, h.content_length)) {
        r->keep_alive = (h.content_length == 0) && c->head.keep_alive;
        c->busy = true;
        c->in.clear();
        c->out += http::serialize_response(*r);
        c->close_after = !r->keep_alive;
        flush(c);
        return;
      }
    }
  }
  if (c->in.size() < c->hinfo.head_len + c->hinfo.content_length) return;
  c->req_keep_alive = c->head.keep_alive;
  http::Message m = std::move(c->head);
  m.body = c->in.substr(c->hinfo.head_len, c->hinfo.content_length);
  c->in.erase(0, c->hinfo.head_len + c->hinfo.content_length);
  c->head_parsed = false;
  c->busy = true;
  uint64_t id = c->id;
  h_.on_request(id, std::move(m));
}

bool HttpServer::respond(uint64_t id, http::Message r) {
  auto it = by_id_.find(id);
  if (it == by_id_.end()) return false;
  auto c = it->second;
  r.keep_alive = c->req_keep_alive;  // honour Connection: close / HTTP/1.0
  c->close_after = !r.keep_alive;
  c->out += http::serialize_response(r);
  flush(c);
  return true;
}

void HttpServer::flush(const std::shared_ptr<Conn>& c) {
  while (c->out_off < c->out.size()) {
    ssize_t n = ::send(c->fd, c->out.data() + c->out_off, c->out.size() - c->out_off, 0);
    if (n > 0) { c->out_off += static_cast<size_t>(n); continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      loop_.watch(c->fd, net::kRead | net::kWrite, [this](int f, uint32_t e) { on_io(f, e); });
      return;
    }
    close_conn(c);
    return;
  }
  c->out.clear();
  c->out_off = 0;
  loop_.watch(c->fd, net::kRead, [this](int f, uint32_t e) { on_io(f, e); });
  if (c->close_after) { close_conn(c); return; }
  c->busy = false;
  pump(c);
}

}  // namespace brake::sidecar
