// The image and zip decoders on hostile input. JPEG headers: a scan range past
// the 64 coefficients, table ids past the four tables and absurd sampling
// factors used to index off the end of the block (a stack write), the zigzag
// table and the table arrays.
// PNG and zip entries: a deflate block with an empty code table makes tinfl
// emit zeros forever. EPUBs come from anywhere, so every byte is untrusted. The
// mutation loop is deterministic; ASan/UBSan (run.sh) do the judging.
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "wintergreen/content/ImageDecoder.h"
#include "wintergreen/content/ZipReader.h"

using namespace wintergreen;
using Bytes = std::vector<uint8_t>;

// A stored zip entry: 30 byte local header, then the data.
struct MemZip : IZipFile {
  Bytes b;
  int64_t pos = 0;
  explicit MemZip(const Bytes& data) : b(30) {
    std::memcpy(b.data(), "PK\3\4", 4);
    b.insert(b.end(), data.begin(), data.end());
  }
  bool seek(int64_t off, int whence) override {
    pos = whence == SEEK_SET ? off : whence == SEEK_CUR ? pos + off : static_cast<int64_t>(b.size()) + off;
    return true;
  }
  int64_t tell() override { return pos; }
  size_t read(void* buf, size_t n) override {
    n = std::min(n, b.size() - std::min(b.size(), static_cast<size_t>(pos)));
    std::memcpy(buf, b.data() + pos, n);
    pos += static_cast<int64_t>(n);
    return n;
  }
};

static ImageError decode(const Bytes& jpeg, GrayPlane* out = nullptr) {
  MemZip zip(jpeg);
  ZipEntry e;
  e.compressed_size = e.uncompressed_size = static_cast<uint32_t>(jpeg.size());
  GrayPlane plane;
  const ImageError err = decode_jpeg_gray_plane(zip, e, plane);
  if (err == ImageError::Ok) {
    DecodedImage img;
    assert(dither_gray_plane(plane, 5, 7, img, true, nullptr, nullptr) == ImageError::Ok);
  }
  if (out)
    *out = std::move(plane);
  return err;
}

struct Header {
  uint8_t sof = 0xC0, samp = 0x11, qt = 0, tables = 0, ss = 0, se = 63, al = 0;
};

// An 8x8 gray image. Huffman codes: DC 0 = no difference; AC 0 = one
// coefficient of size 1, 10 = end of block. The entropy bytes are the caller's.
static Bytes jpeg(const Header& h, uint8_t fill) {
  Bytes j = {0xFF, 0xD8, 0xFF, 0xDB, 0, 67, 0};
  j.insert(j.end(), 64, 1);
  const Bytes rest = {0xFF, 0xC4, 0, 20, 0x00, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,     // DC table
                      0xFF, 0xC4, 0, 21, 0x10, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0,  // AC table
                      0xFF, h.sof, 0, 11, 8, 0, 8, 0, 8, 1, 1, h.samp, h.qt,
                      0xFF, 0xDA, 0, 8, 1, 1, h.tables, h.ss, h.se, h.al};
  j.insert(j.end(), rest.begin(), rest.end());
  j.insert(j.end(), 256, fill);
  return j;
}

// One non-final dynamic block, every literal/length code absent, then padding.
static const Bytes kEndless = {0x04, 0x00, 0x80, 0xC0, 0x5F, 0x1B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static Bytes endless_png(uint8_t interlace, uint32_t w = 8, uint32_t h = 8, uint8_t depth = 8, uint8_t color = 0) {
  Bytes p = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
  for (const uint32_t v : {w, h})
    for (int shift = 24; shift >= 0; shift -= 8)
      p.push_back(static_cast<uint8_t>(v >> shift));
  p.insert(p.end(), {depth, color, 0, 0, interlace, 0, 0, 0, 0});
  const Bytes idat = {0, 0, 0, static_cast<uint8_t>(kEndless.size() + 2), 'I', 'D', 'A', 'T', 0x78, 0x01};
  p.insert(p.end(), idat.begin(), idat.end());
  p.insert(p.end(), kEndless.begin(), kEndless.end());
  p.insert(p.end(), 4, 0);  // CRC
  return p;
}

static void endless_streams() {
  for (uint8_t interlace : {0, 1}) {
    const Bytes png = endless_png(interlace);
    MemZip zip(png);
    ZipEntry e;
    e.compressed_size = e.uncompressed_size = static_cast<uint32_t>(png.size());
    DecodedImage img;
    assert(decode_png_from_entry(zip, e, 8, 8, img) == ImageError::Ok && img.height == 8);
  }
  MemZip zip(kEndless);
  ZipEntry e;
  e.compression = 8;
  e.compressed_size = static_cast<uint32_t>(kEndless.size());
  e.uncompressed_size = 100000;
  Bytes work(ZipEntryInput::kMinWorkBufSize), buf(4096);
  ZipEntryInput in;
  assert(in.open(zip, e, work.data(), work.size()) == ZipError::Ok);
  size_t total = 0;
  while (const size_t n = in.read(buf.data(), buf.size()))
    total += n;
  assert(total == e.uncompressed_size);
}

// 2^26 pixels in one 16 bit RGBA line are within the pixel limit, but the line's
// length in bits wraps a 32 bit size_t to nothing: the row buffer was one byte.
static void long_sides() {
  auto png = [](uint8_t interlace, uint32_t w, uint32_t h) {
    const Bytes b = endless_png(interlace, w, h, 16, 6);
    MemZip zip(b);
    ZipEntry e;
    e.compressed_size = e.uncompressed_size = static_cast<uint32_t>(b.size());
    DecodedImage img;
    return decode_png_from_entry(zip, e, 8, 8, img);
  };
  for (uint8_t interlace : {0, 1}) {
    assert(png(interlace, 1u << 26, 1) == ImageError::TooLarge);
    assert(png(interlace, 1, 1u << 26) == ImageError::TooLarge);
    assert(png(interlace, 0x10000, 1) == ImageError::TooLarge);
    assert(png(interlace, 0xFFFF, 1) == ImageError::Ok);
  }
}

int main() {
  alarm(60);  // a decoder that never returns
  endless_streams();
  long_sides();

  constexpr uint8_t kEob = 0x55;  // 0 10 ...: DC 0, end of block
  constexpr uint8_t kRun = 0x00;  // a coefficient at every index, up to Se
  Header h;

  // The well-formed ones decode: flat gray, and all 63 coefficients set.
  GrayPlane p;
  assert(decode(jpeg(h, kEob), &p) == ImageError::Ok);
  assert(p.data == Bytes(64, 128));
  assert(decode(jpeg(h, kRun)) == ImageError::Ok);
  h.sof = 0xC2;
  assert(decode(jpeg(h, kRun)) == ImageError::Ok);

  // Se past 63: a progressive scan is refused, a baseline one is always 0..63.
  for (int se = 64; se < 256; ++se) {
    h.se = static_cast<uint8_t>(se);
    h.sof = 0xC2;
    assert(decode(jpeg(h, kRun)) == ImageError::InvalidData);
    h.sof = 0xC0;
    assert(decode(jpeg(h, kRun)) == ImageError::Ok);
  }
  h = {};
  for (int i = 0; i < 256; ++i) {
    Header t;
    t.tables = static_cast<uint8_t>(i);
    assert((decode(jpeg(t, kRun)) == ImageError::Ok) == (i == 0));
    t = {};
    t.qt = static_cast<uint8_t>(i);
    assert((decode(jpeg(t, kRun)) == ImageError::Ok) == (i == 0));
    t = {};
    t.samp = static_cast<uint8_t>(i);
    const bool ok = i >> 4 >= 1 && i >> 4 <= 4 && (i & 15) >= 1 && (i & 15) <= 4;
    assert((decode(jpeg(t, kRun)) == ImageError::Ok) == ok);
  }

  uint32_t x = 1;
  auto rnd = [&x](uint32_t n) {
    x = x * 1664525u + 1013904223u;
    return static_cast<uint32_t>((static_cast<uint64_t>(x) * n) >> 32);
  };
  for (int n = 0; n < 30000; ++n) {
    Header t;
    t.sof = rnd(2) ? 0xC0 : 0xC2;
    Bytes j = jpeg(t, static_cast<uint8_t>(rnd(256)));
    for (uint32_t k = 1 + rnd(6); k; --k)
      j[rnd(static_cast<uint32_t>(j.size()))] = static_cast<uint8_t>(rnd(256));
    // Not the size: a huge canvas is legal and only slow here.
    const uint8_t dims[] = {0, 8, 0, 8};
    for (size_t i = 0; i + 9 < j.size(); ++i)
      if (j[i] == 0xFF && (j[i + 1] == 0xC0 || j[i + 1] == 0xC2))
        std::memcpy(&j[i + 5], dims, 4);
    decode(j);
  }
  std::printf("decode ok\n");
}
