// libFuzzer target: HTTP head parser + Brake header codec. Build with the `fuzz` preset.
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "proto/codec.h"
#include "proto/http.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  std::string_view in(reinterpret_cast<const char*>(data), size);
  for (auto kind : {brake::http::Kind::Request, brake::http::Kind::Response}) {
    brake::http::Message m;
    auto h = brake::http::parse_head(kind, in, m);
    if (h.status == brake::http::ParseStatus::Ok) {
      brake::proto::CodecConfig cfg;
      auto b = brake::proto::decode(m, cfg);
      if (b.retries < 0 || b.retries > cfg.max_retries) __builtin_trap();
      if (!b.well_formed && (b.retries != 0 || b.deadline_ms != cfg.default_deadline_ms)) __builtin_trap();
      (void)brake::http::serialize_request(m);
    }
  }
  return 0;
}
