#pragma once

// Read-back check for every file a transfer writes to the card (sync and USB).
//
// A book once landed with ~60,000 single-bit flips (The Martian, 2026-12-13):
// garbage letters on many pages, permanent because they were in the file. The
// transports already carry checksums (TCP/CCMP, USB packet CRC) and SDSPI runs
// data CRC16, so the flips came in between: RAM or the write itself. So the
// sender's bytes are CRC'd as they arrive, before fwrite, and the finished .tmp
// is read back from the card and must match before it is renamed into place.
// A mismatch drops the .tmp; the old file (if any) stays.

#include <cstdint>
#include <cstdio>

#include "esp_rom_crc.h"

namespace wg_verify {

inline uint32_t crc_(uint32_t crc, const uint8_t* p, size_t n) {
  return esp_rom_crc32_le(crc, p, static_cast<uint32_t>(n));
}

// True when `path` is exactly `size` bytes and its CRC32 is `crc`. `scratch`
// (cap bytes) is overwritten. `idle()` runs before every card read (SD shares
// SPI2 with the panel: wait_panel_idle).
template <typename Idle>
inline bool file_matches_(Idle idle, const char* path, uint64_t size, uint32_t crc, uint8_t* scratch, size_t cap) {
  idle();
  FILE* f = std::fopen(path, "rb");
  if (!f)
    return false;
  uint32_t got = 0;
  uint64_t total = 0;
  size_t n;
  while ((idle(), n = std::fread(scratch, 1, cap, f)) > 0) {
    got = crc_(got, scratch, n);
    total += n;
  }
  const bool err = std::ferror(f) != 0;
  std::fclose(f);
  return !err && total == size && got == crc;
}

}  // namespace wg_verify
