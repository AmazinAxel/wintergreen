#include "WgbPaginator.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "../PageGeometry.h"
#include "../hyphenation/Hyphenation.h"
#include "WgbPageView.h"
#include "WgbParagraphs.h"

namespace wintergreen {

namespace {

struct UnitPos {
  uint16_t unit;
  PagePosition pos;
};

bool before_or_at(const UnitPos& a, uint16_t unit, uint16_t para) {
  if (a.unit != unit)
    return a.unit < unit;
  return a.pos <= PagePosition{para, 0, 0};
}

bool fits_u16(int v) {
  return v >= 0 && v <= 0xFFFF;
}

// Byte appender for the display list: the inline fast path is a store, the
// growth path is out of line (std::vector::push_back is not inlined here and
// was ~20% of serialize_page per byte).
class Bytes {
 public:
  explicit Bytes(std::vector<uint8_t>& v) : v_(v) {
    if (v_.size() < 8192)
      v_.resize(8192);
  }
  void u8(uint8_t b) {
    if (n_ == v_.size())
      grow_(1);
    v_[n_++] = b;
  }
  void u16(uint16_t x) {
    if (n_ + 2 > v_.size())
      grow_(2);
    v_[n_++] = static_cast<uint8_t>(x);
    v_[n_++] = static_cast<uint8_t>(x >> 8);
  }
  // k zero bytes at `at`, moving what follows.
  void open_gap(size_t at, size_t k) {
    if (n_ + k > v_.size())
      grow_(k);
    std::memmove(v_.data() + at + k, v_.data() + at, n_ - at);
    std::memset(v_.data() + at, 0, k);
    n_ += k;
  }
  void skip(size_t k) {
    if (n_ + k > v_.size())
      grow_(k);
    n_ += k;
  }
  size_t size() const {
    return n_;
  }
  uint8_t* data() {
    return v_.data();
  }

 private:
  [[gnu::noinline]] void grow_(size_t k) {
    v_.resize(std::max(v_.size() * 2, n_ + k));
  }
  std::vector<uint8_t>& v_;
  size_t n_ = 0;
};

// One page as a display list (WgbFormat.h), in the order the device draws:
// lines, rules, images. Mirrors what ReaderScreen's draw did with the
// PageContent: words of zero length and images with no size or a key past the
// table were never drawn, so they are not stored.
bool serialize_page(const PageContent& pc, const BitmapFontSet& fset, uint16_t image_count, std::vector<uint8_t>& dst,
                    std::string& err) {
  thread_local std::vector<uint8_t> out_buf;
  Bytes out(out_buf);
  out.u16(0);
  uint16_t items = 0;
  uint8_t cur_flags = 0;  // word flags in force; carried across lines

  for (const PageContentItem& ci : pc.items) {
    const PageTextItem* ti = std::get_if<PageTextItem>(&ci);
    if (!ti)
      continue;
    const int baseline = static_cast<int>(ti->y_offset) + ti->baseline;
    size_t nwords = 0;
    for (const LayoutWord& w : ti->line.words)
      nwords += w.len > 0 ? 1 : 0;
    if (nwords == 0)
      continue;
    if (nwords > 0xFF || !fits_u16(baseline)) {
      err = "line does not fit its display-list record";
      return false;
    }
    out.u8(kWgbItemLine);
    out.u16(static_cast<uint16_t>(baseline));
    const size_t ink_at = out.size();  // ink_up, ink_down: known once the words are
    out.u8(0);
    out.u8(0);
    out.u8(static_cast<uint8_t>(nwords));
    int ink_up = 0, ink_down = 0;
    int prev_x = 0;
    for (const LayoutWord& w : ti->line.words) {
      if (w.len == 0)
        continue;
      const BitmapFont* f = fset.get(w.size_pct);
      int font = -1;
      for (int i = 0; i < fset.num_fonts(); ++i)
        if (fset.get_font(i) == f)
          font = i;
      const int x = static_cast<int>(kReaderHPadding) + w.x;
      if (font < 0 || font > 7 || !fits_u16(x)) {
        err = "word does not fit its display-list record";
        return false;
      }
      if (x >= prev_x && x - prev_x < kWgbAbsX) {
        out.u8(static_cast<uint8_t>(x - prev_x));
      } else {
        out.u8(kWgbAbsX);
        out.u16(static_cast<uint16_t>(x));
      }
      prev_x = x;
      const uint8_t flags = static_cast<uint8_t>((static_cast<uint8_t>(w.style) & 0x03) | (font << 2) |
                                                 ((static_cast<uint8_t>(w.vertical_align) & 0x03) << 5));
      // Glyph indices exactly as the device's UTF-8 draw resolved them: same
      // font object, same style fallback, U+FFFD included. Pens as the 1-bit
      // draw placed them (quarter-pixel cursor, class kerning, snapped per
      // glyph), stored as steps; the ink box as their bitmaps cover it.
      int base = baseline;
      if (w.vertical_align == VerticalAlign::Super)
        base -= static_cast<int>(f->y_advance(100)) * 20 / 100;
      else if (w.vertical_align == VerticalAlign::Sub)
        base += static_cast<int>(f->y_advance(100)) * 20 / 100;
      // The word's header (length, flags if they change, ink columns) is
      // reserved in its short form and filled in once the glyphs are written
      // straight after it.
      const uint8_t new_flags = flags != cur_flags ? kWgbFlagsFollow : 0;
      const size_t hdr_at = out.size();
      const size_t hdr_len = 1 + (new_flags ? 1 : 0) + 3;
      out.skip(hdr_len);
      const size_t glyphs_at = out.size();
      const BitmapFont::Styled sf = f->styled(w.style);
      int cursor_q = x * 4, prev_idx = -1, prev_pen = x;
      int ink_l = INT_MAX, ink_r = INT_MIN;
      for (const char *p = w.text, *e = w.text + w.len; p < e;) {
        const int idx = sf.glyph_index(BitmapFont::decode_utf8(p, e));
        if (idx >= kWgbNoGlyph) {
          err = "glyph index does not fit its display-list record";
          return false;
        }
        cursor_q += sf.kerning_q(prev_idx, idx);
        const int pen = (cursor_q + 2) / 4;
        if (out.size() != glyphs_at) {
          if (pen - prev_pen < -128 || pen - prev_pen > 127) {
            err = "glyph step does not fit its display-list record";
            return false;
          }
          out.u8(static_cast<uint8_t>(static_cast<int8_t>(pen - prev_pen)));
        }
        const GlyphData g = sf.glyph_data_at(idx);
        if (g.bits) {
          ink_l = std::min(ink_l, pen + g.x_offset - x);
          ink_r = std::max(ink_r, pen + g.x_offset + g.bitmap_width - x);
          ink_up = std::max(ink_up, baseline - (base + g.y_offset));
          ink_down = std::max(ink_down, base + g.y_offset + g.bitmap_height - baseline);
        }
        const int v = idx < 0 ? kWgbNoGlyph : idx;
        if (v < 0x80) {
          out.u8(static_cast<uint8_t>(v));
        } else {
          out.u8(static_cast<uint8_t>(0x80 | (v >> 8)));
          out.u8(static_cast<uint8_t>(v));
        }
        cursor_q += g.advance_width;
        cursor_q = ((cursor_q + 2) / 4) * 4;
        prev_idx = idx;
        prev_pen = pen;
      }
      if (ink_r == INT_MIN)
        ink_l = ink_r = 0;  // no ink at all
      if (ink_r > 0xFFFF) {
        err = "word does not fit its display-list record";
        return false;
      }
      // Conservative clamp: a box only ever grows.
      ink_l = std::max(-128, std::min(ink_l, 127));
      const size_t nglyphs = out.size() - glyphs_at;
      if (nglyphs > 0xFFFF) {
        err = "word does not fit its display-list record";
        return false;
      }
      uint8_t* h = out.data() + hdr_at;
      if (nglyphs >= kWgbLongWord) {
        out.open_gap(hdr_at + 1, 2);  // the length's two bytes
        h = out.data() + hdr_at;
        *h++ = kWgbLongWord | new_flags;
        wgb_write_u16(h, static_cast<uint16_t>(nglyphs));
        h += 2;
      } else {
        *h++ = static_cast<uint8_t>(nglyphs) | new_flags;
      }
      if (new_flags) {
        *h++ = flags;
        cur_flags = flags;
      }
      *h++ = static_cast<uint8_t>(static_cast<int8_t>(ink_l));
      wgb_write_u16(h, static_cast<uint16_t>(std::max(ink_r, 0)));
    }
    if (ink_up > 0xFF || ink_down > 0xFF) {
      err = "line does not fit its display-list record";
      return false;
    }
    out.data()[ink_at] = static_cast<uint8_t>(std::max(ink_up, 0));
    out.data()[ink_at + 1] = static_cast<uint8_t>(std::max(ink_down, 0));
    ++items;
  }

  for (const PageContentItem& ci : pc.items) {
    const PageHrItem* h = std::get_if<PageHrItem>(&ci);
    if (!h)
      continue;
    out.u8(kWgbItemRule);
    out.u16(h->x_offset);
    out.u16(h->y_offset);
    out.u16(h->width);
    out.u16(h->height);
    ++items;
  }

  auto image = [&](const PageImageItem& img) {
    if (img.width == 0 || img.height == 0 || img.key >= image_count)
      return;
    out.u8(kWgbItemImage);
    out.u16(img.key);
    out.u16(img.x_offset);
    out.u16(img.y_offset);
    out.u16(img.width);
    out.u16(img.full_height > 0 ? img.full_height : img.height);
    out.u16(img.y_crop);
    out.u16(img.height);
    ++items;
  };
  for (const PageContentItem& ci : pc.items) {
    if (const PageImageItem* img = std::get_if<PageImageItem>(&ci))
      image(*img);
    else if (const PageTextItem* ti = std::get_if<PageTextItem>(&ci))
      if (ti->inline_image.has_value())
        image(*ti->inline_image);
  }

  wgb_write_u16(out.data(), items);
  dst.assign(out.data(), out.data() + out.size());
  if (dst.size() > kWgbMaxPageBytes) {
    err = "page display list larger than kWgbMaxPageBytes";
    return false;
  }
  // Self-check: what the device will parse is exactly what was written.
  WgbPageView v(dst.data(), dst.size());
  while (v.skip()) {
  }
  if (!v.at_end()) {
    err = "page display list does not parse back";
    return false;
  }
  return true;
}

// Every page's display list of one layout, back to back, in 1 MiB blocks. One
// growing vector copied (and page-faulted in) the lists written so far at
// every doubling: ~6% of the time baking War and Peace.
class ListStore {
 public:
  uint64_t size() const {
    return size_;
  }
  void append(const uint8_t* p, size_t n) {
    if (blocks_.empty() || blocks_.back().size() + n > blocks_.back().capacity()) {
      blocks_.emplace_back();
      blocks_.back().reserve(std::max(kBlock, n));
    }
    blocks_.back().insert(blocks_.back().end(), p, p + n);
    size_ += n;
  }
  bool write(FILE* out) const {
    for (const std::vector<uint8_t>& b : blocks_)
      if (std::fwrite(b.data(), 1, b.size(), out) != b.size())
        return false;
    return true;
  }

 private:
  static constexpr size_t kBlock = size_t{1} << 20;
  std::vector<std::vector<uint8_t>> blocks_;
  uint64_t size_ = 0;
};

bool copy_range(FILE* in, FILE* out, uint32_t from, uint32_t size) {
  if (std::fseek(in, static_cast<long>(from), SEEK_SET) != 0)
    return false;
  uint8_t buf[16 * 1024];
  while (size > 0) {
    const size_t n = size < sizeof(buf) ? size : sizeof(buf);
    if (std::fread(buf, 1, n, in) != n || std::fwrite(buf, 1, n, out) != n)
      return false;
    size -= static_cast<uint32_t>(n);
  }
  return true;
}

}  // namespace

bool serialize_wgb_page(const PageContent& pc, const BitmapFontSet& fset, uint16_t image_count,
                        std::vector<uint8_t>& out, std::string& err) {
  return serialize_page(pc, fset, image_count, out, err);
}

bool paginate_wgb(const char* path, const std::vector<std::vector<uint32_t>>& units,
                  const std::vector<WgbChapterStart>& starts, const BitmapFontSet& fonts, std::string& err) {
  if (starts.size() > 0xFFFF) {
    err = "too many chapters";
    return false;
  }
  if (fonts.num_fonts() < kWgbFontSizes) {
    err = "reader font bundle has fewer sizes than the format";
    return false;
  }

  WgbReader reader;
  if (!reader.open(path)) {
    err = "unpaginated book does not open";
    return false;
  }
  const HyphenationLang lang = detect_language(reader.metadata().language);

  std::vector<WgbPage> pages[kWgbLayouts];
  ListStore lists[kWgbLayouts];  // every page's display list, back to back
  std::vector<uint32_t> chapter_pages[kWgbLayouts];
  std::string errs[kWgbLayouts];

  // The layouts are independent: one thread each. Each opens its own reader,
  // since WgbParagraphs caches paragraphs (mutable, not shareable); fonts and
  // hyphenation tables are read-only. Output is the same as one at a time.
  auto bake = [&](uint8_t l) -> bool {
    std::string& err = errs[l];
    WgbReader reader;
    if (!reader.open(path)) {
      err = "unpaginated book does not open";
      return false;
    }
    WgbParagraphs paras(reader);
    const ImageSizeQuery size_fn = make_image_size_query(paras);
    std::vector<uint8_t> dl;
    BitmapFontSet fset = fonts;
    fset.set_base_size_index(l / 2);
    TextLayout engine;
    engine.set_font(fset);
    engine.set_options(reader_page_options(l % 2 == 1));
    engine.set_image_size_fn(size_fn);
    engine.set_hyphenation_lang(lang);

    std::vector<UnitPos> where;
    for (size_t u = 0; u < units.size(); ++u) {
      const std::vector<uint32_t>& offs = units[u];
      if (offs.empty())
        continue;
      if (offs.size() > kWgbMaxUnitParagraphs || u > 0xFFFF) {
        err = "spine file too large to paginate";
        return false;
      }
      // One source for the whole spine file: its paragraphs are read once and
      // the engine's laid-out paragraph cache carries from page to page (a
      // fresh source per page re-read and re-laid out the paragraph each page
      // starts in). Positions are then unit-relative, as the page records are.
      PagePosition pos{0, 0, 0};
      WgbPageSource src(paras, offs[0], static_cast<uint16_t>(offs.size()), true);
      engine.set_source(src);
      for (;;) {
        if (pos.text_offset > 0xFFFF) {
          err = "paragraph text offset does not fit a page record";
          return false;
        }
        engine.set_position(pos);
        const PageContent pc = engine.layout();
        if (pc.items.empty() && pc.at_chapter_end)
          break;
        if (!serialize_page(pc, fset, reader.image_count(), dl, err))
          return false;
        pages[l].push_back(WgbPage{offs[pos.paragraph], pos.offset, static_cast<uint16_t>(pos.text_offset),
                                   static_cast<uint32_t>(lists[l].size()), static_cast<uint16_t>(dl.size())});
        lists[l].append(dl.data(), dl.size());
        where.push_back({static_cast<uint16_t>(u), pos});
        if (pc.at_chapter_end)
          break;
        const PagePosition next = engine.next_page_start(pos, pc.end);
        if (next <= pos) {
          err = "page would stall";
          return false;
        }
        pos = next;
        if (pos.paragraph >= offs.size())
          break;
      }
    }
    if (pages[l].empty()) {
      err = "no pages";
      return false;
    }

    for (const WgbChapterStart& s : starts) {
      uint16_t unit = s.unit, para = s.para;
      if (unit < units.size() && para >= units[unit].size()) {
        ++unit;
        para = 0;
      }
      // The last page starting at or before the chapter (page 0 if none):
      // `where` is in reading order, so a binary search finds it.
      const size_t after = static_cast<size_t>(
          std::partition_point(where.begin(), where.end(),
                               [&](const UnitPos& w) { return before_or_at(w, unit, para); }) -
          where.begin());
      chapter_pages[l].push_back(after > 0 ? static_cast<uint32_t>(after - 1) : 0);
    }
    return true;
  };
  bool baked[kWgbLayouts] = {};
  std::thread workers[kWgbLayouts - 1];
  for (uint8_t l = 1; l < kWgbLayouts; ++l)
    workers[l - 1] = std::thread([&, l] { baked[l] = bake(l); });
  baked[0] = bake(0);
  for (std::thread& t : workers)
    t.join();
  for (uint8_t l = 0; l < kWgbLayouts; ++l)
    if (!baked[l]) {
      err = errs[l];
      return false;
    }

  // --- Write the final file: no paragraph stream ------------------------------
  // The image bitmaps sit contiguously right after the paragraphs, so dropping
  // the stream moves everything from them to the end of the metadata down by
  // the same amount.
  WgbHeader hdr = reader.header();
  uint64_t blob_bytes = 0;
  std::vector<WgbImageRef> refs(hdr.image_count);
  for (uint16_t i = 0; i < hdr.image_count; ++i) {
    if (!reader.image_ref(i, refs[i])) {
      err = "reading the image table failed";
      return false;
    }
    blob_bytes += refs[i].data_size;
  }
  if (blob_bytes > hdr.image_offset - kWgbFirstParagraph) {
    err = "image bitmaps overlap the paragraph stream";
    return false;
  }
  const uint32_t blob_start = hdr.image_offset - static_cast<uint32_t>(blob_bytes);
  const uint32_t shift = blob_start - static_cast<uint32_t>(sizeof(WgbHeader));

  WgbHeader out_hdr = hdr;
  out_hdr.image_offset -= shift;
  out_hdr.meta_offset -= shift;
  out_hdr.pages_offset -= shift;
  out_hdr.chapter_count = static_cast<uint16_t>(starts.size());
  uint64_t lists_at = out_hdr.pages_offset;
  for (uint8_t l = 0; l < kWgbLayouts; ++l) {
    out_hdr.page_count[l] = static_cast<uint32_t>(pages[l].size());
    lists_at += starts.size() * 4u + pages[l].size() * kWgbPageSize;
  }
  uint64_t total = lists_at;
  for (uint8_t l = 0; l < kWgbLayouts; ++l)
    total += lists[l].size();
  if (total > 0xFFFFFFFFu) {
    err = "book larger than 4 GB";
    return false;
  }

  const std::string tmp = std::string(path) + ".tmp";
  FILE* out = std::fopen(tmp.c_str(), "wb");
  if (!out) {
    err = "cannot write the baked book";
    return false;
  }
  bool ok = std::fwrite(&out_hdr, sizeof(out_hdr), 1, out) == 1 &&
            copy_range(reader.file(), out, blob_start, static_cast<uint32_t>(blob_bytes));
  for (const WgbImageRef& r : refs) {
    uint8_t b[12];
    wgb_write_u32(b, r.data_size ? r.data_offset - shift : 0);
    wgb_write_u32(b + 4, r.data_size);
    wgb_write_u16(b + 8, r.width);
    wgb_write_u16(b + 10, r.height);
    ok = ok && std::fwrite(b, sizeof(b), 1, out) == 1;
  }
  ok = ok && copy_range(reader.file(), out, hdr.meta_offset, hdr.pages_offset - hdr.meta_offset);

  uint32_t list_base = static_cast<uint32_t>(lists_at);
  for (uint8_t l = 0; ok && l < kWgbLayouts; ++l) {
    for (uint32_t p : chapter_pages[l]) {
      uint8_t b[4];
      wgb_write_u32(b, p);
      ok = ok && std::fwrite(b, sizeof(b), 1, out) == 1;
    }
    for (const WgbPage& p : pages[l]) {
      uint8_t b[kWgbPageSize];
      wgb_write_u32(b, p.para_offset);
      wgb_write_u16(b + 4, p.offset);
      wgb_write_u16(b + 6, p.text_offset);
      wgb_write_u32(b + 8, list_base + p.dl_offset);
      wgb_write_u16(b + 12, p.dl_size);
      ok = ok && std::fwrite(b, sizeof(b), 1, out) == 1;
    }
    list_base += static_cast<uint32_t>(lists[l].size());
  }
  for (uint8_t l = 0; ok && l < kWgbLayouts; ++l)
    ok = lists[l].write(out);
  ok = std::fclose(out) == 0 && ok;
  reader.close();
  ok = ok && std::remove(path) == 0 && std::rename(tmp.c_str(), path) == 0;
  if (!ok) {
    std::remove(tmp.c_str());
    err = "writing the baked book failed";
  }
  return ok;
}

}  // namespace wintergreen
