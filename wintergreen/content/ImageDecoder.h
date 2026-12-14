#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ZipReader.h"

namespace wintergreen {

// Decoded image: 1-bit packed bitmap, MSB first, row-major.
struct DecodedImage {
  uint16_t width = 0;
  uint16_t height = 0;
  std::vector<uint8_t> data;  // packed 1-bit, stride = (width+7)/8 bytes per row

  size_t stride() const {
    return (width + 7) / 8;
  }
};

enum class ImageFormat {
  Unknown,
  Jpeg,
  Png,
};

// Errors from image operations.
enum class ImageError {
  Ok = 0,
  UnsupportedFormat,
  InvalidData,
  ReadError,
  TooLarge,
};

// Guess format from filename extension.
ImageFormat guess_format(const char* filename);

// Optional 256-entry tone map applied to each grayscale sample before it is
// dithered. nullptr = identity. Used by the sleep cover to contrast-stretch a
// low-contrast cover into the panel's 1-bit range; see build_stretch_lut.
using ToneLut = const uint8_t*;

// Build a contrast-stretch LUT from a grayscale histogram.
// hist: 256 bin counts. clip_frac: fraction of pixels allowed to saturate at
// each end (e.g. 0.005 = 0.5%). Returns false when the image already spans a
// usable range, in which case lut is left untouched and should not be applied.
bool build_stretch_lut(const uint32_t hist[256], double clip_frac, uint8_t lut[256]);

// Accumulates a grayscale histogram of the samples a decode passes to the
// ditherer. Non-null = collect; the decode is otherwise unaffected. This is how
// the sleep cover's probe pass learns the source tone range without a separate
// grayscale decode path.
struct ToneHistogram {
  uint32_t bins[256] = {};
};

// A source image's grayscale samples at full resolution, row-major, exactly as
// the ditherer sees them.
struct GrayPlane {
  uint16_t width = 0;
  uint16_t height = 0;
  std::vector<uint8_t> data;  // width * height bytes
};

// Decode a JPEG's luma into a full-resolution plane (work_buf as for
// decode_jpeg_from_entry). On failure the plane is left empty.
ImageError decode_jpeg_gray_plane(IZipFile& file, const ZipEntry& entry, GrayPlane& plane, uint8_t* work_buf = nullptr,
                                  size_t work_buf_size = 0);

// Scale a plane to fit max_w x max_h (same rule and the same nearest-sample +
// Atkinson pass as the decoders) and dither it to 1 bit. Decoding a JPEG cover
// once and dithering the plane at each size gives exactly what decoding it
// once per size gave.
ImageError dither_gray_plane(const GrayPlane& plane, uint16_t max_w, uint16_t max_h, DecodedImage& out,
                             bool scale_to_fill = false, ToneLut tone_lut = nullptr,
                             ToneHistogram* tone_hist = nullptr);

// Decode a JPEG image by streaming directly from a ZIP entry.
// work_buf must be >= ZipEntryInput::kMinWorkBufSize for deflate entries;
// if nullptr (or too small), a buffer is heap-allocated internally.
// scale_to_fill: if true, scale up to fill max_w×max_h even when the source
// is smaller (aspect-ratio-preserving). Default false = cap to max, keep
// natural size for small images.
ImageError decode_jpeg_from_entry(IZipFile& file, const ZipEntry& entry, uint16_t max_w, uint16_t max_h,
                                  DecodedImage& out, uint8_t* work_buf = nullptr, size_t work_buf_size = 0,
                                  bool scale_to_fill = false, ToneLut tone_lut = nullptr,
                                  ToneHistogram* tone_hist = nullptr);

// Decode a PNG image by streaming directly from a ZIP entry.
// Same work_buf and scale_to_fill semantics as decode_jpeg_from_entry.
ImageError decode_png_from_entry(IZipFile& file, const ZipEntry& entry, uint16_t max_w, uint16_t max_h,
                                 DecodedImage& out, uint8_t* work_buf = nullptr, size_t work_buf_size = 0,
                                 bool scale_to_fill = false, ToneLut tone_lut = nullptr,
                                 ToneHistogram* tone_hist = nullptr);

// Decode a JPEG or PNG image by streaming from a ZIP entry.
// Detects format from the first bytes of the entry.
// work_buf: optional caller-provided buffer (>= ZipEntryInput::kMinWorkBufSize).
ImageError decode_image_from_entry(IZipFile& file, const ZipEntry& entry, uint16_t max_w, uint16_t max_h,
                                   DecodedImage& out, uint8_t* work_buf = nullptr, size_t work_buf_size = 0,
                                   bool scale_to_fill = false, ToneLut tone_lut = nullptr,
                                   ToneHistogram* tone_hist = nullptr);

}  // namespace wintergreen
