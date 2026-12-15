#include "labels.h"

#include <initializer_list>
#include <string_view>
#include <vector>

#include "wintergreen/content/HtmlEntities.h"

namespace books {

namespace {

// ── UTF-8 and a small case table (Latin, Greek, Cyrillic) ──────────────────

uint32_t next_cp(std::string_view s, size_t& i) {
  const auto c = static_cast<unsigned char>(s[i]);
  int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
  if (i + n > s.size())
    n = 1;
  uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
  for (int k = 1; k < n; ++k)
    cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
  i += n;
  return cp;
}

bool cp_upper(uint32_t c) {
  if (c >= 'A' && c <= 'Z')
    return true;
  if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
    return true;
  if (c >= 0x100 && c <= 0x17F) {
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
      return c % 2 == 1;
    return c == 0x178 || (c % 2 == 0 && c != 0x138);
  }
  return (c >= 0x391 && c <= 0x3A9) || (c >= 0x400 && c <= 0x42F);
}

bool cp_lower(uint32_t c) {
  if (c >= 'a' && c <= 'z')
    return true;
  if (c >= 0xDF && c <= 0xFF && c != 0xF7)
    return true;
  if (c >= 0x100 && c <= 0x17F)
    return !cp_upper(c);
  return (c >= 0x3B1 && c <= 0x3C9) || (c >= 0x430 && c <= 0x45F);
}

bool cp_letter(uint32_t c) {
  if (cp_upper(c) || cp_lower(c))
    return true;
  return (c >= 0x180 && c <= 0x24F) || (c >= 0x370 && c <= 0x52F) || c >= 0x3040;
}

uint32_t cp_to_lower(uint32_t c) {
  if (!cp_upper(c))
    return c;
  if (c < 0x100)
    return c + 0x20;
  if (c == 0x178)
    return 0xFF;
  if (c < 0x180)
    return c + 1;
  if (c >= 0x400 && c <= 0x40F)
    return c + 0x50;
  return c + 0x20;
}

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

// For matching against the ASCII patterns: curly apostrophes as straight ones,
// so "Author’s Note" matches "author.?s note" the way PCRE's UTF mode did.
std::string ascii_quotes(std::string_view s) {
  std::string out(s);
  for (const char* q : {"\xE2\x80\x99", "\xE2\x80\x98"}) {
    for (size_t p; (p = out.find(q)) != std::string::npos;)
      out.replace(p, 3, "'");
  }
  return out;
}

// Matchers for chapter labels: ASCII case-insensitive, anchored at the start.
// Hand-written (std::regex cost ~5 s of compile per translation unit).
char ascii_lower(char c) {
  return c >= 'A' && c <= 'Z' ? char(c + 0x20) : c;
}

// s starts with p (p lowercase ASCII); returns the rest or npos.
size_t after(std::string_view s, std::string_view p, size_t at = 0) {
  if (s.size() - at < p.size())
    return std::string_view::npos;
  for (size_t i = 0; i < p.size(); ++i)
    if (ascii_lower(s[at + i]) != p[i])
      return std::string_view::npos;
  return at + p.size();
}

bool starts(std::string_view s, std::string_view p) {
  return after(s, p) != std::string_view::npos;
}

bool equals(std::string_view s, std::string_view p) {
  return after(s, p) == s.size();
}

bool any_starts(std::string_view s, std::initializer_list<std::string_view> ps) {
  for (auto p : ps)
    if (starts(s, p))
      return true;
  return false;
}

bool any_equals(std::string_view s, std::initializer_list<std::string_view> ps) {
  for (auto p : ps)
    if (equals(s, p))
      return true;
  return false;
}

bool contains(std::string_view s, std::string_view p) {
  for (size_t i = 0; i + p.size() <= s.size(); ++i)
    if (after(s, p, i) != std::string_view::npos)
      return true;
  return false;
}

// "author.?s note": word, at most one any char, "s note".
bool possessive_note(std::string_view s, std::string_view word) {
  const size_t a = after(s, word);
  if (a == std::string_view::npos)
    return false;
  return after(s, "s note", a) != std::string_view::npos ||
         (a < s.size() && after(s, "s note", a + 1) != std::string_view::npos);
}

// "(part|book|...)\s+[^\s:.]+([:.]|$)".
bool numbered_division(std::string_view s) {
  for (std::string_view w : {"part", "book", "volume", "letter", "section", "act", "scene", "canto"}) {
    size_t i = after(s, w);
    if (i == std::string_view::npos || i == s.size() || !is_space(s[i]))
      continue;
    while (i < s.size() && is_space(s[i]))
      ++i;
    const size_t start = i;
    while (i < s.size() && !is_space(s[i]) && s[i] != ':' && s[i] != '.')
      ++i;
    if (i > start && (i == s.size() || s[i] == ':' || s[i] == '.'))
      return true;
  }
  return false;
}

bool is_contents_ascii(std::string_view s) {
  return any_equals(s, {"contents", "table of contents"});
}

// Shared by matter and junk.
bool junk_ascii(std::string_view s) {
  return any_equals(s, {"cover", "title", "title page", "index"}) || is_contents_ascii(s) ||
         any_starts(s, {"half-title", "half title", "copyright", "also by", "by the same", "other books",
                        "other titles", "praise", "newsletter", "sign up", "join ", "excerpt", "preview",
                        "sneak peek", "bonus"}) ||
         contains(s, "project gutenberg");
}

}  // namespace

std::string tidy(std::string_view in) {
  std::string s;
  bool pending = false;
  for (char c : in) {
    if (is_space(c)) {
      pending = !s.empty();
      continue;
    }
    if (pending)
      s += ' ';
    pending = false;
    s += c;
  }
  return s;
}

bool is_matter(std::string_view label) {
  const std::string s = ascii_quotes(label);
  return junk_ascii(s) ||
         any_equals(s, {"notes", "references", "map", "maps", "coda"}) ||
         any_starts(s, {"dedication", "epigraph", "acknowledg", "about the", "endnotes", "glossary",
                        "bibliography", "map of", "cast of characters", "dramatis", "foreword", "preface",
                        "introduction", "prologue", "epilogue", "afterword", "postscript", "interlude",
                        "appendix", "a note on", "translator"}) ||
         possessive_note(s, "author") || possessive_note(s, "editor") || numbered_division(s);
}

bool is_junk(std::string_view label) {
  const std::string s = ascii_quotes(label);
  return junk_ascii(s) || starts(s, "about the publisher");
}

bool is_contents(std::string_view label) {
  return is_contents_ascii(label);
}

std::string key(std::string_view s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    const size_t a = i;
    const uint32_t cp = next_cp(s, i);
    if ((cp >= '0' && cp <= '9') || cp_letter(cp)) {
      if (cp < 0x80 || cp_upper(cp))
        wintergreen::append_utf8(out, cp_to_lower(cp));
      else
        out.append(s.substr(a, i - a));
    }
  }
  return out;
}

std::string slug(std::string_view in) {
  std::string s;
  bool pending = false;
  for (char c : in) {
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c + 32);
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    if (is_space(c)) {
      pending = true;
      continue;
    }
    if (!ok)
      continue;
    if (pending && !s.empty())
      s += ' ';
    pending = false;
    s += c;
  }
  size_t a = 0, b = s.size();
  auto trimmed = [](char c) { return c == ' ' || c == '.' || c == '-'; };
  while (a < b && trimmed(s[a]))
    ++a;
  while (b > a && trimmed(s[b - 1]))
    --b;
  s = s.substr(a, b - a);
  if (s.empty())
    s = "book";
  return s.substr(0, 100);
}

}  // namespace books
