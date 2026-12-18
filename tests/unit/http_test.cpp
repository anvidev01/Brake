#include <gtest/gtest.h>

#include "proto/http.h"

using namespace brake::http;

TEST(Http, ParsesRequestHeadAndLowercasesNames) {
  Message m;
  std::string raw = "POST /a?b=1 HTTP/1.1\r\nHost: x\r\nX-Foo:   bar  \r\nContent-Length: 3\r\n\r\nabc";
  Head h = parse_head(Kind::Request, raw, m);
  ASSERT_EQ(h.status, ParseStatus::Ok);
  EXPECT_EQ(m.method, "POST");
  EXPECT_EQ(m.target, "/a?b=1");
  EXPECT_EQ(*m.find("x-foo"), "bar");
  EXPECT_EQ(h.content_length, 3u);
  EXPECT_EQ(raw.substr(h.head_len), "abc");
}

TEST(Http, NeedMoreUntilBlankLine) {
  Message m;
  EXPECT_EQ(parse_head(Kind::Request, "GET / HTTP/1.1\r\nHost: x\r\n", m).status, ParseStatus::NeedMore);
}

TEST(Http, RejectsMalformed) {
  Message m;
  for (const char* raw : {
           "GET / HTTP/2.0\r\n\r\n", "GET\r\n\r\n", "GET / HTTP/1.1\r\n bad: fold\r\n\r\n",
           "GET / HTTP/1.1\r\nNoColon\r\n\r\n", "GET / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\n",
           "GET / HTTP/1.1\r\nContent-Length: -1\r\n\r\n", "GET / HTTP/1.1\r\nbad name: x\r\n\r\n"})
    EXPECT_EQ(parse_head(Kind::Request, raw, m).status, ParseStatus::BadRequest) << raw;
}

TEST(Http, ChunkedIsNotImplemented) {
  Message m;
  EXPECT_EQ(parse_head(Kind::Request, "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", m).status,
            ParseStatus::NotImplemented);
}

TEST(Http, EnforcesLimits) {
  Message m;
  Limits lim;
  lim.max_head_bytes = 64;
  EXPECT_EQ(parse_head(Kind::Request, std::string(100, 'a'), m, lim).status, ParseStatus::TooLarge);
  lim = {};
  lim.max_body_bytes = 10;
  EXPECT_EQ(parse_head(Kind::Request, "POST / HTTP/1.1\r\nContent-Length: 11\r\n\r\n", m, lim).status,
            ParseStatus::TooLarge);
}

TEST(Http, ResponseRoundTrip) {
  Message r;
  r.status = 503;
  r.keep_alive = true;
  r.add("x-brake-executed", "no");
  r.body = "shed";
  std::string wire = serialize_response(r);
  Message p;
  Head h = parse_head(Kind::Response, wire, p);
  ASSERT_EQ(h.status, ParseStatus::Ok);
  EXPECT_EQ(p.status, 503);
  EXPECT_EQ(*p.find("x-brake-executed"), "no");
  EXPECT_EQ(h.content_length, 4u);
}

TEST(Http, ConnectionClose) {
  Message m;
  parse_head(Kind::Request, "GET / HTTP/1.1\r\nConnection: close\r\n\r\n", m);
  EXPECT_FALSE(m.keep_alive);
  parse_head(Kind::Request, "GET / HTTP/1.0\r\n\r\n", m);
  EXPECT_FALSE(m.keep_alive);
}
