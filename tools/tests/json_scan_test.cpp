// Self-check for the hand-rolled JSON scanning in
// platforms/esp32/wifi_sync.h. That code only ever parses replies from our own
// server, but it runs on a device with no way to report a crash, so the
// truncation loop at the bottom matters more than the happy path.
//
// It cannot include wifi_sync.h (that pulls in ESP-IDF), so the "Tiny JSON
// scanning" section (find_key_, parse_string_array_, append_escaped_) is
// extracted by line range. Re-extract if it moves:
//
//   sed -n '191,246p' platforms/esp32/wifi_sync.h > tools/tests/frag.inc
//
// Run:
//   nix-shell -p gcc --run \
//     'g++ -std=c++17 -fsanitize=address,undefined -o /tmp/t tools/tests/json_scan_test.cpp && /tmp/t'
#include <cstdint>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include "frag.inc"
int main() {
  // A realistic server reply.
  const std::string r =
    R"({"get":["Snow Crash","The Hobbit"],"delete":["Dune"]})";

  auto get = parse_string_array_(r, find_key_(r, "get"));
  assert(get.size() == 2);
  assert(get[0] == "Snow Crash");
  assert(get[1] == "The Hobbit");

  auto del = parse_string_array_(r, find_key_(r, "delete"));
  assert(del.size() == 1 && del[0] == "Dune");

  // Empty everything — the no-op sync response.
  const std::string e = R"({"get":[],"delete":[]})";
  assert(parse_string_array_(e, find_key_(e, "get")).empty());
  assert(parse_string_array_(e, find_key_(e, "delete")).empty());

  // Missing keys must not crash or invent entries.
  const std::string m = R"({})";
  assert(parse_string_array_(m, find_key_(m, "get")).empty());

  // Escapes in a book name.
  const std::string esc = R"({"get":["A \"quoted\" book","back\\slash"]})";
  auto g2 = parse_string_array_(esc, find_key_(esc, "get"));
  assert(g2.size() == 2);
  assert(g2[0] == "A \"quoted\" book");
  assert(g2[1] == "back\\slash");

  // Truncated input must terminate rather than run off the end.
  for (size_t n = 0; n < r.size(); ++n) {
    const std::string cut = r.substr(0, n);
    parse_string_array_(cut, find_key_(cut, "get"));
    parse_string_array_(cut, find_key_(cut, "delete"));
  }
  // append_escaped_: every output is a valid JSON string literal that decodes
  // back to the input. A raw control character (a tab or newline in a book
  // title) used to pass through and make the whole request invalid JSON.
  auto check_escape = [](const std::string& in) {
    std::string out;
    append_escaped_(out, in);
    assert(out.size() >= 2 && out.front() == '"' && out.back() == '"');
    std::string dec;
    for (size_t i = 1; i + 1 < out.size(); ++i) {
      const auto c = static_cast<unsigned char>(out[i]);
      assert(c >= 0x20 && c != '"');  // JSON forbids both unescaped
      if (c != '\\') {
        dec.push_back(out[i]);
        continue;
      }
      assert(i + 2 < out.size());
      const char e = out[++i];
      if (e == '"' || e == '\\') {
        dec.push_back(e);
      } else {
        assert(e == 'u' && i + 4 < out.size());
        const std::string hex = out.substr(i + 1, 4);
        for (char h : hex)
          assert((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f'));
        const long v = std::strtol(hex.c_str(), nullptr, 16);
        assert(v < 0x20);
        dec.push_back(static_cast<char>(v));
        i += 4;
      }
    }
    assert(dec == in);
    return out;
  };
  for (int c = 0; c < 256; ++c)
    check_escape(std::string(1, static_cast<char>(c)));
  assert(check_escape("plain") == "\"plain\"");
  assert(check_escape("a\tb\nc") == "\"a\\u0009b\\u000ac\"");
  assert(check_escape("say \"hi\" \\ bye") == "\"say \\\"hi\\\" \\\\ bye\"");
  assert(check_escape("caf\xc3\xa9 \x1f") == "\"caf\xc3\xa9 \\u001f\"");  // UTF-8 kept
  assert(check_escape(std::string("nul\0in", 6)) == "\"nul\\u0000in\"");
  {
    unsigned x = 12345;
    for (int n = 0; n < 2000; ++n) {
      std::string in;
      for (int k = static_cast<int>((x = x * 1103515245u + 12345u) >> 27); k > 0; --k)
        in.push_back(static_cast<char>((x = x * 1103515245u + 12345u) >> 24));
      check_escape(in);
    }
  }
  // Escaped output reads back through the reply scanner too (\" and \\ only).
  {
    std::string arr = "{\"get\":[";
    append_escaped_(arr, "A \"quoted\" back\\slash");
    arr += "]}";
    auto g = parse_string_array_(arr, find_key_(arr, "get"));
    assert(g.size() == 1 && g[0] == "A \"quoted\" back\\slash");
  }
  std::printf("json ok\n");
}
