#include "prop.h"
#include "proto/http.h"

using namespace brake;

// parse_head must be total: any bytes -> a status, never a crash; Ok implies head_len <= size.
BRAKE_PROPERTY(HttpProp, ParseHeadTotal, 20000, g) {
  std::string s;
  if (g.coin(0.7)) s = "GET /x HTTP/1.1\r\n";
  s += g.junk(80);
  if (g.coin(0.5)) s += "\r\n\r\n";
  http::Message m;
  http::Head h = http::parse_head(http::Kind::Request, s, m);
  if (h.status == http::ParseStatus::Ok) EXPECT_LE(h.head_len, s.size());
}
