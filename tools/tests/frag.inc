// Find `"key"` at the top level and return the offset just past its colon.
inline size_t find_key_(const std::string& s, const char* key) {
  const std::string needle = std::string("\"") + key + "\"";
  const size_t k = s.find(needle);
  if (k == std::string::npos)
    return std::string::npos;
  const size_t colon = s.find(':', k + needle.size());
  return colon == std::string::npos ? std::string::npos : colon + 1;
}

// A folder name from the reply is used as a path on the card: one plain
// component, never hidden or a parent. Plain HTTP on the LAN means the reply
// may not be from our server (the server's own rule: booksync.js safeName).
inline bool safe_dir_(const std::string& s) {
  if (s.empty() || s.size() >= 128 || s[0] == '.')
    return false;
  for (const char c : s) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' ||
                    c == '.' || c == '_' || c == '-';
    if (!ok)
      return false;
  }
  return true;
}

// Safe strings (safe_dir_) out of the array starting at `pos`. Handles \" and \\ escapes only —
// the server never emits anything else in a book directory name. The reply is
// untrusted and heap is ~44 KB: at most kMaxDirs names (the server offers the
// rest again next sync), and a string the reply cuts off is not a name.
inline constexpr size_t kMaxDirs = 256;
inline std::vector<std::string> parse_string_array_(const std::string& s, size_t pos) {
  std::vector<std::string> out;
  if (pos == std::string::npos)
    return out;
  const size_t open = s.find('[', pos);
  if (open == std::string::npos)
    return out;
  size_t i = open + 1;
  while (i < s.size() && s[i] != ']' && out.size() < kMaxDirs) {
    if (s[i] != '"') { ++i; continue; }
    std::string item;
    for (++i; i < s.size() && s[i] != '"'; ++i) {
      if (s[i] == '\\' && i + 1 < s.size())
        ++i;
      if (item.size() < 128)
        item.push_back(s[i]);
    }
    if (i++ >= s.size())  // closing quote
      break;
    if (safe_dir_(item))
      out.push_back(std::move(item));
  }
  return out;
}

// One JSON string literal for the request. Control characters (< 0x20) are
// escaped too: one raw tab or newline in a finished book's title (EPUB metadata)
// made the whole POST invalid JSON, so every sync failed for as long as that
// book was in done[]. Bytes >= 0x80 (UTF-8) pass through as they are.
inline void append_escaped_(std::string& out, std::string_view s) {
  static const char kHex[] = "0123456789abcdef";
  out.push_back('"');
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(ch);
    } else if (c < 0x20) {
      out += "\\u00";
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    } else {
      out.push_back(ch);
    }
  }
  out.push_back('"');
}
