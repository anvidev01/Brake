#pragma once
// Minimal strict HTTP/1.1 message parsing/serialisation. No chunked encoding (501), no
// trailers, no obs-fold, no pipelining. Header names are lowercased on parse.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace brake::http {

struct Header {
  std::string name;  // lowercase
  std::string value;
};

struct Message {
  // request
  std::string method, target;
  // response
  int status = 0;
  std::string reason;
  // common
  std::vector<Header> headers;
  std::string body;
  bool keep_alive = true;

  const std::string* find(std::string_view lname) const;
  int count(std::string_view lname) const;
  void set(std::string_view lname, std::string value);  // replace all occurrences
  void erase(std::string_view lname);
  void add(std::string_view lname, std::string value);
};

enum class Kind { Request, Response };
enum class ParseStatus { NeedMore, Ok, BadRequest, TooLarge, NotImplemented };

struct Limits {
  size_t max_head_bytes = 16 * 1024;
  size_t max_headers = 64;
  size_t max_body_bytes = 1 << 20;
};

struct Head {
  ParseStatus status = ParseStatus::NeedMore;
  size_t head_len = 0;        // bytes consumed by the head (incl. blank line)
  size_t content_length = 0;  // declared body length (0 if none)
};

// Parses the request/response head from buf into msg (body untouched). Does not read the body,
// so callers can shed before receiving it.
Head parse_head(Kind kind, std::string_view buf, Message& msg, const Limits& lim = {});

// Serialises with Content-Length (always set from body.size()) and Connection header.
std::string serialize_request(const Message& m);
std::string serialize_response(const Message& m);

const char* reason_phrase(int status);

}  // namespace brake::http
