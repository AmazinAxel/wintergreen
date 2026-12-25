// Self-check for the hand-rolled JSON scanning in
// platforms/esp32/wifi_sync.h. It runs on a device with no way to report a
// crash and the reply is plain HTTP, so the truncation loop and the refused
// names matter more than the happy path.
//
// It cannot include wifi_sync.h (that pulls in ESP-IDF), so the "Tiny JSON
// scanning" section (find_key_, safe_dir_, parse_string_array_, append_escaped_) is
// extracted by line range. Re-extract if it moves:
//
//   sed -n '199,275p' platforms/esp32/wifi_sync.h > tools/tests/frag.inc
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

  // Names become paths on the card: anything but one plain component is
  // dropped, and the rest of the array still reads.
  const std::string bad =
    R"({"get":["..",".","","../x","a/b","/etc",".wintergreen","A \"quoted\" book","back\\slash","well... actually"]})";
  auto g2 = parse_string_array_(bad, find_key_(bad, "get"));
  assert(g2.size() == 1 && g2[0] == "well... actually");
  assert(!safe_dir_("tab\there") && !safe_dir_(std::string("nul\0in", 6)) && !safe_dir_("caf\xc3\xa9"));
  assert(safe_dir_(std::string(127, 'a')) && !safe_dir_(std::string(128, 'a')));

  // Truncated input must terminate rather than run off the end.
  for (size_t n = 0; n < r.size(); ++n) {
    const std::string cut = r.substr(0, n);
    for (const auto& name : parse_string_array_(cut, find_key_(cut, "get")))
      assert(name == "Snow Crash" || name == "The Hobbit");  // never half a name
    for (const auto& name : parse_string_array_(cut, find_key_(cut, "delete")))
      assert(name == "Dune");
  }
  // As many names as a full reply holds: the rest waits for the next sync.
  std::string many = "{\"get\":[";
  for (int i = 0; i < 5000; ++i)
    many += "\"a\",";
  assert(parse_string_array_(many, find_key_(many, "get")).size() == kMaxDirs);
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
  std::printf("json ok\n");
}
