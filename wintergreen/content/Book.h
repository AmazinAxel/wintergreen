#pragma once

#include "CoverPaths.h"

#include <memory>
#include <string>

#include "ContentModel.h"
#include "EpubParser.h"
#include "ImageDecoder.h"
#include "ZipReader.h"

namespace wintergreen {

// High-level Book interface — owns the file handle and EPUB parser.
// Provides convenient access to chapters, images, and metadata.
class Book {
 public:
  Book() = default;
  ~Book() {
    close();
  }

  // Open an EPUB file. work_buf (~45KB) and xml_buf (~4KB) are forwarded to
  // the EPUB open/parse pipeline. On ESP32 pass DisplayQueue scratch buffers;
  // on desktop/tests pass nullptr to have Book::open allocate them.
  EpubError open(const char* path, uint8_t* work_buf = nullptr, uint8_t* xml_buf = nullptr, bool parse_css_ncx = true);

  void close(); // release resources

  const EpubMetadata& metadata() const {
    return epub_.metadata();
  }

  size_t chapter_count() const {
    return epub_.chapter_count();
  }

  // Stream-parse a chapter: paragraphs emitted via callback, ~37KB working memory.
  // id_sink (optional): called for each element with id="" in the XHTML source.
  EpubError load_chapter_streaming(size_t index, ParagraphSink sink, void* sink_ctx, uint8_t* work_buf,
                                   uint8_t* xml_buf, IdSink id_sink = nullptr, void* id_sink_ctx = nullptr);

  // Access the underlying EPUB for advanced queries.
  const Epub& epub() const {
    return epub_;
  }

  // Direct access to the underlying ZIP file handle (benchmark/tools only).
  IZipFile& file() {
    return file_;
  }

  // The cover writers touch only the cover's own state and file handle: one
  // thread may write covers while another streams chapters.
  // Extract and write cover image to cover_path as a 1-bit packed bitmap file.
  // Header: uint16_t width, uint16_t height (LE), then packed row data.
  // max_w/max_h cap the output dimensions (aspect-ratio-preserving).
  // Returns true on success, false if no cover or decode failed.
  bool write_cover_bin(const char* cover_path,
                       int max_w, int max_h,
                       uint8_t* work_buf = nullptr, size_t work_buf_size = 0);

  // Write the sleep-screen cover: exactly W x H, artwork scaled to fit and
  // centred, letterbox bars filled at the tone of the artwork edge beside them.
  // The device blits the result 1:1 — see the body for why none of this can be
  // left to runtime.
  bool write_sleep_cover_bin(const char* cover_path, int W, int H,
                             uint8_t* work_buf = nullptr, size_t work_buf_size = 0);

 private:
  // The cover at one of its sizes. A JPEG cover is entropy-decoded once into
  // cover_plane_ and every size dithers that; anything else decodes per call.
  // Covers read through cover_file_, a handle of their own, so the converter
  // can write them on another thread while chapters stream through file_.
  ImageError decode_cover(const ZipEntry& entry, uint16_t max_w, uint16_t max_h, DecodedImage& out,
                          uint8_t* work_buf, size_t work_buf_size, bool scale_to_fill, ToneLut tone_lut,
                          ToneHistogram* tone_hist);
  GrayPlane cover_plane_;
  int cover_plane_state_ = 0;  // 0 not tried, 1 cover_plane_ holds the cover, -1 not a decodable JPEG

  std::string path_;
  StdioZipFile file_;
  StdioZipFile cover_file_;
  Epub epub_;
};

// Derive the cover.bin path for an epub file (small display thumbnail).
// Returns: {data_dir}/cache/{epub_stem}/cover.bin

// Derive the cover_sleep.bin path for an epub file (full-res sleep screen).
// Returns: {data_dir}/cache/{epub_stem}/cover_sleep.bin

}  // namespace wintergreen
