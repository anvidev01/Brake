#include "proto/http.h"

#include <algorithm>
#include <cctype>

namespace brake::http {

const std::string* Message::find(std::string_view n) const {
  for (auto& h : headers)
    if (h.name == n) return &h.value;
  return nullptr;
}
int Message::count(std::string_view n) const {
  int c = 0;
  for (auto& h : headers) c += (h.name == n);
  return c;
}
void Message::erase(std::string_view n) {
  headers.erase(std::remove_if(headers.begin(), headers.end(),
                               [&](const Header& h) { return h.name == n; }),
                headers.end());
}
void Message::add(std::string_view n, std::string v) {
  headers.push_back({std::string(n), std::move(v)});
}
void Message::set(std::string_view n, std::string v) {
  erase(n);
  add(n, std::move(v));
}

namespace {

bool is_token_char(unsigned char c) {
  if (std::isalnum(c)) return true;
  return std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) != std::string_view::npos;
}

std::string_view trim_ows(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}

bool parse_uint(std::string_view s, size_t& out) {
  if (s.empty() || s.size() > 15) return false;
  size_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + static_cast<size_t>(c - '0');
  }
  out = v;
  return true;
}

}  // namespace

Head parse_head(Kind kind, std::string_view buf, Message& m, const Limits& lim) {
  Head h;
  size_t end = buf.find("\r\n\r\n");
  if (end == std::string_view::npos) {
    h.status = buf.size() > lim.max_head_bytes ? ParseStatus::TooLarge : ParseStatus::NeedMore;
    return h;
  }
  if (end + 4 > lim.max_head_bytes) {
    h.status = ParseStatus::TooLarge;
    return h;
  }
  h.head_len = end + 4;
  std::string_view head = buf.substr(0, end);
  auto bad = [&](ParseStatus s = ParseStatus::BadRequest) {
    h.status = s;
    return h;
  };

  m = Message{};
  size_t eol = head.find("\r\n");
  std::string_view line = head.substr(0, eol);
  size_t p1 = line.find(' ');
  if (p1 == std::string_view::npos) return bad();
  size_t p2 = line.find(' ', p1 + 1);
  if (kind == Kind::Request) {
    if (p2 == std::string_view::npos) return bad();
    std::string_view ver = line.substr(p2 + 1);
    if (ver != "HTTP/1.1" && ver != "HTTP/1.0") return bad();
    m.keep_alive = (ver == "HTTP/1.1");
    std::string_view method = line.substr(0, p1), target = line.substr(p1 + 1, p2 - p1 - 1);
    if (method.empty() || target.empty() || target.find(' ') != std::string_view::npos) return bad();
    for (char c : method)
      if (!is_token_char(static_cast<unsigned char>(c))) return bad();
    m.method = std::string(method);
    m.target = std::string(target);
  } else {
    std::string_view ver = line.substr(0, p1);
    if (ver != "HTTP/1.1" && ver != "HTTP/1.0") return bad();
    m.keep_alive = (ver == "HTTP/1.1");
    std::string_view code = p2 == std::string_view::npos ? line.substr(p1 + 1)
                                                         : line.substr(p1 + 1, p2 - p1 - 1);
    size_t st;
    if (code.size() != 3 || !parse_uint(code, st) || st < 100 || st > 599) return bad();
    m.status = static_cast<int>(st);
    if (p2 != std::string_view::npos) m.reason = std::string(line.substr(p2 + 1));
  }

  size_t pos = (eol == std::string_view::npos) ? head.size() : eol + 2;
  while (pos < head.size()) {
    size_t e = head.find("\r\n", pos);
    std::string_view hl = head.substr(pos, e == std::string_view::npos ? std::string_view::npos : e - pos);
    pos = (e == std::string_view::npos) ? head.size() : e + 2;
    if (hl.empty() || hl.front() == ' ' || hl.front() == '\t') return bad();  // obs-fold rejected
    size_t colon = hl.find(':');
    if (colon == std::string_view::npos || colon == 0) return bad();
    std::string name(hl.substr(0, colon));
    for (char& c : name) {
      if (!is_token_char(static_cast<unsigned char>(c))) return bad();
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    std::string_view val = trim_ows(hl.substr(colon + 1));
    for (char c : val)
      if (c == '\r' || c == '\n' || c == '\0') return bad();
    if (m.headers.size() >= lim.max_headers) return bad(ParseStatus::TooLarge);
    m.headers.push_back({std::move(name), std::string(val)});
  }

  if (m.find("transfer-encoding")) return bad(ParseStatus::NotImplemented);
  if (m.count("content-length") > 1) return bad();
  if (const std::string* cl = m.find("content-length")) {
    if (!parse_uint(*cl, h.content_length)) return bad();
    if (h.content_length > lim.max_body_bytes) return bad(ParseStatus::TooLarge);
  }
  if (const std::string* c = m.find("connection")) {
    std::string v = *c;
    for (char& ch : v) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (v.find("close") != std::string::npos) m.keep_alive = false;
    else if (v.find("keep-alive") != std::string::npos) m.keep_alive = true;
  }
  h.status = ParseStatus::Ok;
  return h;
}

const char* reason_phrase(int s) {
  switch (s) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "Status";
  }
}

static void write_headers(std::string& o, const Message& m) {
  for (auto& h : m.headers) {
    if (h.name == "content-length" || h.name == "connection") continue;
    o += h.name + ": " + h.value + "\r\n";
  }
  o += "content-length: " + std::to_string(m.body.size()) + "\r\n";
  o += m.keep_alive ? "connection: keep-alive\r\n\r\n" : "connection: close\r\n\r\n";
  o += m.body;
}

std::string serialize_request(const Message& m) {
  std::string o = m.method + " " + m.target + " HTTP/1.1\r\n";
  write_headers(o, m);
  return o;
}

std::string serialize_response(const Message& m) {
  std::string o = "HTTP/1.1 " + std::to_string(m.status) + " " +
                  (m.reason.empty() ? reason_phrase(m.status) : m.reason) + "\r\n";
  write_headers(o, m);
  return o;
}

}  // namespace brake::http
