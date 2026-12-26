// What `books` does with a book or a homelab that means harm: control
// characters in titles, labels and file names (printed on a terminal), sizes a
// zip only claims, very deep markup, an endless title, and a `--reuse` stream
// that brings links and directories instead of books.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "fetched.h"
#include "miniz.h"
#include "review.h"
#include "wintergreen/content/ZipReader.h"
#include "wintergreen/content/wgb/WgbReader.h"

namespace fs = std::filesystem;
using namespace books;

static fs::path g_dir;

static void put(const fs::path& p, const std::string& s) {
  std::ofstream(p, std::ios::binary) << s;
}

static std::string epub(const std::string& title, const std::string& author, const std::string& body,
                        const std::string& in_container = "") {
  const std::string p = (g_dir / "t.epub").string();
  fs::remove(p);
  mz_zip_archive w{};
  assert(mz_zip_writer_init_file(&w, p.c_str(), 0));
  auto add = [&](const char* n, const std::string& s) {
    assert(mz_zip_writer_add_mem(&w, n, s.data(), s.size(), MZ_DEFAULT_LEVEL));
  };
  add("META-INF/container.xml", "<container>" + in_container + "<rootfiles><rootfile full-path=\"c.opf\"/></rootfiles></container>");
  add("c.opf", "<package><metadata><dc:title>" + title + "</dc:title><dc:creator>" + author +
                   "</dc:creator></metadata><manifest><item id=\"a\" href=\"a.xhtml\" "
                   "media-type=\"application/xhtml+xml\"/></manifest><spine><itemref idref=\"a\"/></spine></package>");
  add("a.xhtml", "<html><body>" + body + "</body></html>");
  assert(mz_zip_writer_finalize_archive(&w) && mz_zip_writer_end(&w));
  return p;
}

static bool clean(const std::string& s) {
  for (size_t i = 0; i < s.size(); ++i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (c < 0x20 || c == 0x7F)
      return false;
    if (i && s[i - 1] == '\xC2' && c >= 0x80 && c < 0xA0)
      return false;
  }
  return true;
}

static void control_characters() {
  assert(printable("Caf\xC3\xA9 \xC2\xA0\xE2\x80\x99") == "Caf\xC3\xA9 \xC2\xA0\xE2\x80\x99");
  assert(printable("a\x1b]52;c;x\x07" "b\x7f\xC2\x9B" "c\n") == "a]52;c;xbc");
  assert(clean(printable("\xC2\xC2\x9B\x9B")) && clean(printable("\xC2\x01\x9B")));
  unsigned x = 1;
  for (int n = 0; n < 20000; ++n) {
    static const char kBytes[] = "\xC2\x9B\x80\x1b\x7f \na\xE2";
    std::string s;
    for (int k = 0; k < 8; ++k)
      s += kBytes[((x = x * 1103515245u + 12345u) >> 16) % (sizeof kBytes - 1)];
    assert(clean(printable(s)) && clean(normalize_space(s)));
  }

  Review r;
  assert(r.open(epub("Nice&#27;]52;c;eA==&#7; book", "A\x1b[31m&#x9b;2J B",
                     "<h1>One&#27;]52;c;eA==&#7;</h1><p>x</p>")).empty());
  r.propose_chapters();
  assert(r.title == "Nice]52;c;eA== book" && r.author == "A[31m2J B" && !r.chapters.empty());
  for (const auto& c : r.chapters)
    assert(clean(c.label));
}

static void claimed_sizes() {
  // An empty archive's directory record, claiming 3.9 GB of directory.
  std::string z("PK\5\6\0\0\0\0\1\0\1\0", 12);
  const uint32_t size = 3900000000u, at = 0;
  z.append(reinterpret_cast<const char*>(&size), 4).append(reinterpret_cast<const char*>(&at), 4).append(2, '\0');
  put(g_dir / "z", z);
  wintergreen::StdioZipFile f;
  assert(f.open((g_dir / "z").c_str()));
  wintergreen::ZipReader zip;
  assert(zip.open(f) == wintergreen::ZipError::InvalidData);
  wintergreen::ZipEntry e;
  e.uncompressed_size = size;
  std::vector<uint8_t> out;
  assert(zip.extract(f, e, out) != wintergreen::ZipError::Ok && out.empty());

  // 64 MB of spaces in a chapter packs into 64 KB: not read.
  Review r;
  assert(r.open(epub("t", "a", "<h1>x</h1>" + std::string(64u << 20, ' '))).empty());
  r.propose_chapters();
}

static void long_container() {
  // More compressed container.xml than Book::open's buffer held: written past its end.
  std::string noise;
  unsigned x = 1;
  for (int n = 0; n < 8000; ++n) {
    if (n % 50 == 0)
      noise += "</a><a>";
    noise += static_cast<char>('a' + ((x = x * 1103515245u + 12345u) >> 16) % 26);
  }
  Review r;
  assert(r.open(epub("t", "a", "<p>x</p>", "<a>" + noise + "</a>")).empty() && r.title == "t");
}

static void deep_markup() {
  std::string deep;
  for (int i = 0; i < 1000000; ++i)
    deep += "<b>";
  const auto d = parse("<html><h1>a</h1>" + deep + "x");
  assert(d->root.text_content() == "ax");
  std::string pairs = "<html>", close;
  for (int i = 0; i < 400; ++i)
    pairs += "<i>", close += "</i>";
  const auto k = parse(pairs + "x" + close + "<p>y</p></html>");
  assert(k->all().size() == 402 && k->root.elements()[0]->elements().size() == 2);
}

static void long_title() {
  Review r;
  assert(r.open(epub(std::string(60000, 't'), "author", "<h1>One</h1><p>text</p>")).empty());
  r.propose_chapters();
  for (auto& c : r.chapters)
    c.keep = true;
  std::string summary;
  const std::string rev = (g_dir / "rev.epub").string();
  assert(r.write_epub(rev, true));
  const std::string name = r.bake(rev, (g_dir / "out").string(), summary);
  assert(!name.empty());
  wintergreen::WgbReader w;
  assert(w.open((g_dir / "out" / name / "book.wgb").c_str()));
  assert(w.metadata().title.size() == 1024 && w.metadata().author == "author");
}

static void reuse_stream() {
  const fs::path from = g_dir / "from", to = g_dir / "to", other = g_dir / "other";
  fs::create_directories(from / "dir.epub");
  fs::create_directories(to);
  fs::create_directories(other);
  put(other / "config", "mine");
  put(from / "dir.epub" / "config", "theirs");
  put(from / "good.epub", "book");
  put(from / "again.epub", "new");
  put(from / "extra.epub", "not asked for");
  put(from / "linked.epub", "two names");
  fs::create_hard_link(from / "linked.epub", from / "x");
  fs::create_symlink(other, from / "link.epub");
  fs::create_symlink(other / "config", from / "file.epub");
  assert(mkfifo((from / "fifo.epub").c_str(), 0600) == 0);
  // Left by an earlier run: a link where a book goes.
  fs::create_symlink(other / "config", to / "again.epub");

  const size_t n = take_epubs(from, to, {"good.epub", "again.epub", "dir.epub", "link.epub", "file.epub", "fifo.epub",
                                         "linked.epub", "missing.epub", "../other/config", "dir.epub/config", ".epub"});
  assert(n == 2);
  size_t left = 0;
  for (const auto& e : fs::directory_iterator(to)) {
    assert(fs::symlink_status(e).type() == fs::file_type::regular);
    ++left;
  }
  assert(left == 2);
  std::ifstream f(other / "config");
  std::string s;
  assert(f >> s && s == "mine");
}

int main() {
  alarm(60);
  std::string tmpl = (fs::temp_directory_path() / "hostile.XXXXXX").string();
  assert(mkdtemp(tmpl.data()));
  g_dir = tmpl;
  control_characters();
  claimed_sizes();
  long_container();
  deep_markup();
  long_title();
  reuse_stream();
  fs::remove_all(g_dir);
  std::printf("ok\n");
}
