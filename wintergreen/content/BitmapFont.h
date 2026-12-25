#pragma once

// BitmapFont — proportional bitmap font loaded from WGF binary data.
//
// Implements IFont for the TextLayout engine. Reads glyph metrics and
// bitmap data directly from a `const uint8_t*` pointer (works for both
// firmware-embedded constexpr data and memory-mapped flash partitions).
// Zero heap allocations.
//
// Supports multi-style WGF files: Regular + optional Bold, Italic, BoldItalic.
// Style-specific glyph_data() and char_width() select the right style table.
// Missing styles fall back to Regular.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "WgfFormat.h"
#include "Font.h"

namespace wintergreen {

// Result of a glyph lookup — points into the WGF data buffer.
struct GlyphData {
  const uint8_t* bits;           // 1-bit bitmap, clear = ink; two-plane fonts: hi plane then lo plane, set = ink (nullptr if no bitmap)
  uint8_t bitmap_width;          // bitmap width in pixels
  uint8_t bitmap_height;         // bitmap height in pixels
  uint8_t advance_width;         // horizontal cursor advance
  int8_t x_offset;               // offset from cursor to bitmap left edge
  int8_t y_offset;               // offset from baseline to bitmap top (negative = above)
  const uint8_t* cols;           // same bitmap column-major (see WgfFormat.h), or nullptr
};

class BitmapFont : public IFont {
 public:
  BitmapFont() = default;

  BitmapFont(const uint8_t* data, size_t size, int planes = 1) {
    init(data, size, planes);
  }

  // `planes`: 1 = the UI fonts (one 1-bit bitmap per glyph, clear = ink); 2 = the
  // reader bundle (hi = gray or black, lo = black, set = ink, lo inside hi), drawn
  // only by GrayPage. Nothing in the file says which: the caller knows.
  void init(const uint8_t* data, size_t size, int planes = 1) {
    planes_ = planes == 2 ? 2 : 1;
    data_ = nullptr;
    size_ = 0;
    header_ = nullptr;
    bitmaps_ = nullptr;
    cols_ = nullptr;
    for (auto& s : styles_)
      s = {};

    if (!data || size < sizeof(WgfHeader))
      return;

    auto* hdr = reinterpret_cast<const WgfHeader*>(data);

    // Validate Regular style data
    const size_t ranges_start = sizeof(WgfHeader);
    const size_t ranges_end = ranges_start + static_cast<size_t>(hdr->num_ranges) * sizeof(WgfRange);
    const size_t glyphs_end = ranges_end + static_cast<size_t>(hdr->num_glyphs) * sizeof(WgfGlyph);
    if (glyphs_end > size || hdr->bitmap_data_offset > size)
      return;

    data_ = data;
    size_ = size;
    header_ = hdr;
    bitmaps_ = data + hdr->bitmap_data_offset;

    // Regular style (always present)
    styles_[0].ranges = reinterpret_cast<const WgfRange*>(data + ranges_start);
    styles_[0].glyphs = reinterpret_cast<const WgfGlyph*>(data + ranges_end);
    styles_[0].num_ranges = hdr->num_ranges;
    styles_[0].num_glyphs = hdr->num_glyphs;
    styles_[0].kerning_length = hdr->kerning_length;
    styles_[0].fallback_glyph_idx = find_glyph_index_in(styles_[0], 0xFFFD);

    if (hdr->kerning_offset && styles_[0].kerning_length >= sizeof(WgfClassKerning)) {
      size_t kern_end = hdr->kerning_offset + styles_[0].kerning_length;
      if (kern_end <= size) {
        styles_[0].kerning = reinterpret_cast<const WgfClassKerning*>(data + hdr->kerning_offset);
        styles_[0].l_class_map = data + hdr->kerning_offset + sizeof(WgfClassKerning);
        styles_[0].r_class_map = styles_[0].l_class_map + styles_[0].num_glyphs;
        styles_[0].kerning_matrix = reinterpret_cast<const int8_t*>(styles_[0].r_class_map + styles_[0].num_glyphs);
      }
    }

    // Load additional styles if present
    load_style_(data, size, hdr->bold_offset, styles_[1]);
    load_style_(data, size, hdr->italic_offset, styles_[2]);
    load_style_(data, size, hdr->bold_italic_offset, styles_[3]);
#ifndef ESP_PLATFORM
    // Host only (the bake measures and resolves every character of a book
    // several times): ASCII resolved once, exactly as glyph_index_in_ would.
    for (auto& sd : styles_) {
      if (!sd.ranges)
        continue;
      for (char32_t cp = 0; cp < 128; ++cp) {
        const int idx = find_glyph_index_in(sd, cp);
        sd.ascii[cp] = idx >= 0 ? idx : sd.fallback_glyph_idx;
      }
      sd.ascii_ready = true;
    }
#endif

    // Column bitmaps: one index for all styles, in header order.
    if (hdr->col_bitmap_offset && hdr->col_index_offset && hdr->col_bitmap_offset < size) {
      uint32_t base = 0;
      const uint32_t style_offsets[4] = {sizeof(WgfHeader), hdr->bold_offset, hdr->italic_offset,
                                         hdr->bold_italic_offset};
      for (int s = 0; s < 4; ++s) {
        if (!style_offsets[s])
          continue;
        uint32_t n = hdr->num_glyphs;
        if (s > 0) {
          if (style_offsets[s] + sizeof(WgfStyleSection) > size)
            break;
          n = reinterpret_cast<const WgfStyleSection*>(data + style_offsets[s])->num_glyphs;
        }
        if (hdr->col_index_offset + 4ull * (base + n) > size)
          break;
        if (styles_[s].glyphs && styles_[s].num_glyphs == n)
          styles_[s].col_index = data + hdr->col_index_offset + 4ull * base;
        base += n;
      }
      cols_ = data + hdr->col_bitmap_offset;
    }
  }

  bool valid() const {
    return header_ != nullptr;
  }

  // ── IFont interface ─────────────────────────────────────────────────────

  uint16_t char_width(char32_t ch, FontStyle style, uint8_t /*size_pct*/ = 100) const override {
    const StyleData& sd = resolve_style_(style);
    const int idx = glyph_index_in_(sd, ch);
    if (idx < 0)
      return header_ ? (header_->default_advance + 2) / 4 : 0;
    return (sd.glyphs[idx].advance_width + 2) / 4;
  }

  uint16_t word_width(const char* text, size_t len, FontStyle style, uint8_t size_pct = 100) const override {
    int w_q = 0;  // accumulated width in quarter-pixels
    const char* p = text;
    const char* end = text + len;
    const StyleData& sd = resolve_style_(style);
    int prev_idx = -1;

    while (p < end) {
      const int idx = glyph_index_in_(sd, decode_utf8(p, end));
      w_q += kerning_in_(sd, prev_idx, idx);

      if (idx < 0) {
        w_q += header_ ? header_->default_advance : 0;
      } else {
        w_q += sd.glyphs[idx].advance_width;
      }
      // Snap to full pixel after each advance, matching draw_text_impl_'s
      // per-character snap. Without this, word_width() can produce a different
      // pixel width than the renderer, causing words to overlap or have gaps.
      w_q = ((w_q + 2) / 4) * 4;
      prev_idx = idx;
    }
    return w_q / 4;
  }

  uint16_t y_advance(uint8_t /*size_pct*/ = 100) const override {
    return header_ ? header_->y_advance : 0;
  }

  uint16_t baseline(uint8_t /*size_pct*/ = 100) const override {
    return header_ ? header_->baseline : 0;
  }

  // ── Glyph data access (for rendering) ───────────────────────────────────
  //
  // The draw loop works in glyph indices, exactly as word_width() does: one
  // range lookup per character, with the previous index carried for kerning.
  // Looking kerning up by codepoint cost two more searches per character and,
  // unlike word_width(), skipped the U+FFFD fallback, so drawn and measured
  // widths could disagree around a missing glyph. The style is resolved once
  // per string (styled()), not once per call.
  class Styled;
  Styled styled(FontStyle style) const;

  // Decode one UTF-8 codepoint, advance p.
  static char32_t decode_utf8(const char*& p, const char* end) {
    if (p >= end)
      return 0;
    uint8_t b = static_cast<uint8_t>(*p);
    if (b < 0x80) {
      ++p;
      return b;
    }
    if (b < 0xE0 && p + 1 < end) {
      char32_t cp = (static_cast<char32_t>(b & 0x1F) << 6) | (static_cast<uint8_t>(p[1]) & 0x3F);
      p += 2;
      return cp;
    }
    if (b < 0xF0 && p + 2 < end) {
      char32_t cp = (static_cast<char32_t>(b & 0x0F) << 12) |
                    (static_cast<char32_t>(static_cast<uint8_t>(p[1]) & 0x3F) << 6) |
                    (static_cast<uint8_t>(p[2]) & 0x3F);
      p += 3;
      return cp;
    }
    if (b < 0xF8 && p + 3 < end) {
      char32_t cp =
          (static_cast<char32_t>(b & 0x07) << 18) | (static_cast<char32_t>(static_cast<uint8_t>(p[1]) & 0x3F) << 12) |
          (static_cast<char32_t>(static_cast<uint8_t>(p[2]) & 0x3F) << 6) | (static_cast<uint8_t>(p[3]) & 0x3F);
      p += 4;
      return cp;
    }
    ++p;
    return 0xFFFD;
  }

  uint16_t nominal_size() const {
    return header_ ? header_->nominal_size : 0;
  }

  uint16_t glyph_height() const {
    return header_ ? header_->glyph_height : 0;
  }

  int planes() const {
    return static_cast<int>(planes_);
  }

  uint16_t num_glyphs() const {
    return header_ ? header_->num_glyphs : 0;
  }

 private:
  struct StyleData {
    const WgfRange* ranges = nullptr;
    const WgfGlyph* glyphs = nullptr;
    const WgfClassKerning* kerning = nullptr;
    const uint8_t* l_class_map = nullptr;
    const uint8_t* r_class_map = nullptr;
    const int8_t* kerning_matrix = nullptr;
    const uint8_t* col_index = nullptr;  // u32 per glyph into cols_
    uint32_t kerning_length = 0;
    uint16_t num_ranges = 0;
    uint16_t num_glyphs = 0;
    int fallback_glyph_idx = -1;
#ifndef ESP_PLATFORM
    bool ascii_ready = false;
    int ascii[128];
#endif
  };

  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  const WgfHeader* header_ = nullptr;
  const uint8_t* bitmaps_ = nullptr;
  const uint8_t* cols_ = nullptr;
  size_t planes_ = 1;
  StyleData styles_[4] = {};  // indexed by FontStyle enum value

  static int glyph_index_in_(const StyleData& sd, char32_t cp) {
#ifndef ESP_PLATFORM
    if (cp < 128 && sd.ascii_ready)
      return sd.ascii[cp];
#endif
    const int idx = find_glyph_index_in(sd, cp);
    return idx >= 0 ? idx : sd.fallback_glyph_idx;
  }

  static int kerning_in_(const StyleData& sd, int l_idx, int r_idx) {
    if (l_idx < 0 || r_idx < 0 || !sd.kerning_matrix)
      return 0;
    const uint8_t lc = sd.l_class_map[l_idx];
    const uint8_t rc = sd.r_class_map[r_idx];
    const uint8_t max_lc = sd.kerning->num_l_classes_minus_1;
    const uint8_t max_rc = sd.kerning->num_r_classes_minus_1;
    if (lc > max_lc || rc > max_rc)
      return 0;
    return sd.kerning_matrix[lc * (max_rc + 1) + rc];
  }

  GlyphData glyph_at_(const StyleData& sd, int idx) const {
    if (idx < 0 || idx >= sd.num_glyphs)  // baked pages carry indices as they were written
      return {nullptr, 0, 0, header_ ? header_->default_advance : static_cast<uint8_t>(0), 0, 0, nullptr};
    const WgfGlyph& g = sd.glyphs[idx];
    const uint8_t* bits = nullptr;
    const uint8_t* cols = nullptr;
    if (g.bitmap_width > 0 && g.bitmap_height > 0) {
      const size_t row_bytes = static_cast<size_t>((g.bitmap_width + 7) / 8);
      const size_t needed = planes_ * row_bytes * static_cast<size_t>(g.bitmap_height);
      if (bitmaps_ && g.bitmap_offset + needed <= size_)
        bits = bitmaps_ + g.bitmap_offset;
      if (sd.col_index) {
        const uint8_t* e = sd.col_index + 4 * static_cast<size_t>(idx);
        const size_t off = e[0] | (e[1] << 8) | (e[2] << 16) | (static_cast<size_t>(e[3]) << 24);
        const size_t col_bytes = planes_ * static_cast<size_t>((g.bitmap_height + 7) / 8) * g.bitmap_width;
        if (static_cast<size_t>(cols_ - data_) + off + col_bytes <= size_)
          cols = cols_ + off;
      }
    }
    return {bits, g.bitmap_width, g.bitmap_height, g.advance_width, g.x_offset, g.y_offset, cols};
  }

 public:
  // A font with one style already resolved, for the per-character draw loop.
  class Styled {
   public:
    // Glyph table index for `ch` (U+FFFD when missing), or -1.
    int glyph_index(char32_t ch) const { return glyph_index_in_(*sd_, ch); }
    // Kerning in quarter pixels between two glyph indices; 0 if either is -1.
    int kerning_q(int left_idx, int right_idx) const { return kerning_in_(*sd_, left_idx, right_idx); }
    GlyphData glyph_data_at(int idx) const { return font_->glyph_at_(*sd_, idx); }

   private:
    friend class BitmapFont;
    Styled(const BitmapFont* font, const StyleData* sd) : font_(font), sd_(sd) {}
    const BitmapFont* font_;
    const StyleData* sd_;
  };

 private:

  // Resolve a FontStyle to its StyleData, falling back to Regular.
  const StyleData& resolve_style_(FontStyle style) const {
    uint8_t idx = static_cast<uint8_t>(style);
    if (idx < 4 && styles_[idx].ranges)
      return styles_[idx];
    return styles_[0];  // fallback to Regular
  }

  // Load a style section from the given file offset.
  static void load_style_(const uint8_t* data, size_t size, uint32_t offset, StyleData& out) {
    if (offset == 0 || offset + sizeof(WgfStyleSection) > size)
      return;
    auto* sec = reinterpret_cast<const WgfStyleSection*>(data + offset);
    size_t ranges_start = offset + sizeof(WgfStyleSection);
    size_t ranges_end = ranges_start + static_cast<size_t>(sec->num_ranges) * sizeof(WgfRange);
    size_t glyphs_end = ranges_end + static_cast<size_t>(sec->num_glyphs) * sizeof(WgfGlyph);
    if (glyphs_end > size)
      return;
    out.ranges = reinterpret_cast<const WgfRange*>(data + ranges_start);
    out.glyphs = reinterpret_cast<const WgfGlyph*>(data + ranges_end);
    out.num_ranges = sec->num_ranges;
    out.num_glyphs = sec->num_glyphs;
    out.kerning_length = sec->kerning_length;
    out.fallback_glyph_idx = find_glyph_index_in(out, 0xFFFD);

    if (out.kerning_length >= sizeof(WgfClassKerning)) {
      size_t kern_end = glyphs_end + out.kerning_length;
      if (kern_end <= size) {
        out.kerning = reinterpret_cast<const WgfClassKerning*>(data + glyphs_end);
        out.l_class_map = data + glyphs_end + sizeof(WgfClassKerning);
        out.r_class_map = out.l_class_map + out.num_glyphs;
        out.kerning_matrix = reinterpret_cast<const int8_t*>(out.r_class_map + out.num_glyphs);
      }
    }
  }

  // Find glyph table index for a codepoint within a style. Returns -1 if not found.
  static int find_glyph_index_in(const StyleData& sd, char32_t cp) {
    if (!sd.ranges || sd.num_ranges == 0)
      return -1;
    int lo = 0;
    int hi = static_cast<int>(sd.num_ranges) - 1;
    while (lo <= hi) {
      int mid = lo + (hi - lo) / 2;
      const WgfRange& r = sd.ranges[mid];
      uint32_t range_end = r.first_codepoint + r.count;
      if (cp < r.first_codepoint) {
        hi = mid - 1;
      } else if (cp >= range_end) {
        lo = mid + 1;
      } else {
        uint16_t glyph_idx = r.glyph_table_start + static_cast<uint16_t>(cp - r.first_codepoint);
        if (glyph_idx < sd.num_glyphs)
          return glyph_idx;
        return -1;
      }
    }
    return -1;
  }
};

inline BitmapFont::Styled BitmapFont::styled(FontStyle style) const {
  return Styled(this, &resolve_style_(style));
}

// ---------------------------------------------------------------------------
// BitmapFontSet — manages multiple dynamically loaded fonts.
// Dispatches IFont methods to the font matching the requested percentage.
// Missing sizes fall back toward the best matching pixel height.
// Also provides glyph_data() for rendering at a specific size.
// ---------------------------------------------------------------------------

class BitmapFontSet : public IFont {
 public:
  BitmapFontSet() = default;

  void add(const BitmapFont* font) {
    if (num_fonts_ < kMaxFontSizes && font && font->valid()) {
      fonts_[num_fonts_++] = font;
    }
  }

  void set_base_size_index(int base_idx) {
    if (base_idx >= 0 && base_idx < num_fonts_) {
      base_idx_ = base_idx;
    }
  }

  int num_fonts() const {
    return num_fonts_;
  }

  const BitmapFont* get_font(int idx) const {
    if (idx >= 0 && idx < num_fonts_)
      return fonts_[idx];
    return nullptr;
  }

  const BitmapFont* get(uint8_t size_pct) const {
    return resolve_(size_pct);
  }

  bool valid() const {
    return num_fonts_ > 0 && fonts_[base_idx_] != nullptr && fonts_[base_idx_]->valid();
  }

  // ── IFont interface ─────────────────────────────────────────────────────

  uint16_t char_width(char32_t ch, FontStyle style, uint8_t size_pct = 100) const override {
    return resolve_(size_pct)->char_width(ch, style, 100);
  }

  uint16_t word_width(const char* text, size_t len, FontStyle style, uint8_t size_pct = 100) const override {
    return resolve_(size_pct)->word_width(text, len, style, 100);
  }

  uint16_t y_advance(uint8_t size_pct = 100) const override {
    const BitmapFont* best = resolve_(size_pct);
    return best ? best->y_advance(100) : 0;
  }

  uint16_t baseline(uint8_t size_pct = 100) const override {
    const BitmapFont* best = resolve_(size_pct);
    return best ? best->baseline(100) : 0;
  }

 private:
  const BitmapFont* fonts_[kMaxFontSizes] = {};
  int num_fonts_ = 0;
  int base_idx_ = 0;  // Index of 100% font

  const BitmapFont* resolve_(uint8_t size_pct) const {
    if (num_fonts_ == 0)
      return nullptr;
    const BitmapFont* base_font = fonts_[base_idx_];
    if (size_pct == 100)
      return base_font;

    // Find font with closest matching nominal_size (using x100 scaled math to avoid rounding loss)
    int target_height_x100 = static_cast<int>(base_font->nominal_size()) * size_pct;

    const BitmapFont* best_font = base_font;
    int min_diff = 999999;

    for (int i = 0; i < num_fonts_; ++i) {
      int h_x100 = fonts_[i]->nominal_size() * 100;
      int diff = target_height_x100 - h_x100;
      if (diff < 0)
        diff = -diff;
      if (diff < min_diff) {
        min_diff = diff;
        best_font = fonts_[i];
      }
    }
    return best_font;
  }
};

}  // namespace wintergreen
