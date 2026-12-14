#pragma once

// Books over USB: the `books` tool writes baked book folders straight to the
// card through the native USB Serial/JTAG port, for when Wi-Fi sync is not an
// option. Upload only: no console, no commands, nothing read back.
//
// Session (host → device, device replies in quotes):
//   "WGBK"                                              → 'R'
//   per book:  'B' [u8 len][folder] [u8 file count]
//     per file:  [u8 len][name] [u32 LE size]           → 'A'
//                data in kChunk pieces, each            → 'A'
//                (the last one once read back off the card and
//                 renamed into place; 'X' = mismatch, file dropped)
//     after the last file: indexed                      → 'O', unreadable book → 'X'
//   'E': index saved                                    → 'O'
//
// Flow control is the per-chunk 'A': the driver's ISR drops whatever does not
// fit its RX ring, so the host never has more than one chunk in flight and the
// ring holds a chunk plus slack.
//
// Event-driven: the receiver task blocks on the driver with no timeout until a
// host writes. Inside a session every read is bounded by kStallMs; that bound is
// the only way out of a session whose host died mid-file (killed `books`,
// unplugged cable), which would otherwise leave every button dead for good.
//
// Same rules as a Wi-Fi sync (wifi_sync.h): files land as .tmp and are renamed
// only once their declared size arrived; wait_panel_idle() before every card
// access (SD shares SPI2); the index is mutated in memory and saved once; all
// buttons are dead and auto-sleep is held off while a session runs.

#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "driver/usb_serial_jtag.h"
#include "esp_pm.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ui_wake.h"
#include "verify_file.h"
#include "wintergreen/Application.h"
#include "wintergreen/content/BookIndex.h"
#include "wintergreen/display/DrawBuffer.h"
#include "wintergreen/screens/MainMenu.h"

namespace wg_usb {

inline constexpr uint8_t kMagic[4] = {'W', 'G', 'B', 'K'};
inline constexpr size_t kChunk = 4096;
inline constexpr uint32_t kStallMs = 5000;

inline wintergreen::Application* g_app = nullptr;
inline wintergreen::DrawBuffer* g_buf = nullptr;
inline volatile bool g_busy = false;
// The receiver saw the magic and waits on g_go: poll() starts the session from
// the UI thread, between frames (see poll()).
inline volatile bool g_want = false;
inline SemaphoreHandle_t g_go = nullptr;

inline bool read_(void* dst, size_t n) {
  auto* p = static_cast<uint8_t*>(dst);
  while (n) {
    const int r = usb_serial_jtag_read_bytes(p, n, pdMS_TO_TICKS(kStallMs));
    if (r <= 0)
      return false;
    p += r;
    n -= static_cast<size_t>(r);
  }
  return true;
}

inline void reply_(char c) {
  usb_serial_jtag_write_bytes(&c, 1, pdMS_TO_TICKS(kStallMs));
}

// [u8 len][bytes]: one plain path component, never hidden or a parent.
inline bool read_name_(std::string& out) {
  uint8_t len = 0;
  if (!read_(&len, 1) || len == 0)
    return false;
  out.resize(len);
  if (!read_(out.data(), len))
    return false;
  return out[0] != '.' && out.find('/') == std::string::npos && out.find('\0') == std::string::npos;
}

// One file into dest via dest.tmp. False = the session is lost (stream out of
// step or host gone); the .tmp is removed.
inline bool receive_file_(const std::string& dest, uint8_t* chunk) {
  uint8_t sz[4];
  if (!read_(sz, 4))
    return false;
  uint32_t left = sz[0] | sz[1] << 8 | sz[2] << 16 | static_cast<uint32_t>(sz[3]) << 24;
  const uint32_t size = left;
  uint32_t crc = 0;  // of the bytes as received, before each write (verify_file.h)
  const std::string tmp = dest + ".tmp";
  g_buf->wait_panel_idle();
  // "wb" truncates a stale .tmp itself (FA_CREATE_ALWAYS): no remove() first.
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (!f)
    return false;
  reply_('A');
  bool ok = true;
  while (ok && left) {
    const size_t n = left < kChunk ? left : kChunk;
    ok = read_(chunk, n);
    if (ok) {
      g_buf->wait_panel_idle();
      crc = wg_verify::crc_(crc, chunk, n);
      ok = std::fwrite(chunk, 1, n, f) == n;
    }
    left -= ok ? n : 0;
    if (ok && left)  // the last chunk is answered once verified and in place
      reply_('A');
  }
  g_buf->wait_panel_idle();
  if (std::fclose(f) != 0)
    ok = false;
  // Read back: what is on the card must be what arrived (verify_file.h). The
  // last chunk's reply waits for this: 'A' = verified and renamed into
  // place, 'X' = dropped (the old file stays); either way the host knows.
  if (ok)
    ok = wg_verify::file_matches_([] { g_buf->wait_panel_idle(); }, tmp.c_str(), size, crc, chunk, kChunk);
  if (ok) {
    // FatFs f_rename does not replace, unlike POSIX: the target must go first.
    std::remove(dest.c_str());
    ok = std::rename(tmp.c_str(), dest.c_str()) == 0;
  }
  if (!ok)
    std::remove(tmp.c_str());
  if (size)
    reply_(ok ? 'A' : 'X');
  return ok;
}

// One 'B' record. False = the session is lost; a book that arrived whole but
// does not open is answered 'X' and the session goes on.
inline bool receive_book_(uint8_t* chunk, bool& index_changed) {
  using wintergreen::BookIndex;
  std::string dir, name;
  uint8_t files = 0;
  if (!read_name_(dir) || !read_(&files, 1))
    return false;
  const std::string book_dir = std::string(wintergreen::kCardRoot) + "/" + dir;
  g_buf->wait_panel_idle();
  ::mkdir(book_dir.c_str(), 0777);
  for (uint8_t i = 0; i < files; ++i)
    if (!read_name_(name) || !receive_file_(book_dir + "/" + name, chunk))
      return false;

  // Never index a book that does not open (see run_sync_ in wifi_sync.h).
  auto& index = BookIndex::instance();
  const std::string wgb = book_dir + "/book.wgb";
  std::string title, author;
  g_buf->wait_panel_idle();
  if (!wintergreen::read_book_meta(wgb, title, author)) {
    reply_('X');
    return true;
  }
  index.remove_entry(wgb);
  index.add_entry(wgb, title, author);
  index_changed = true;
  reply_('O');
  return true;
}

inline void session_() {
  using wintergreen::BookIndex;
  esp_pm_lock_handle_t cpu_lock = nullptr;
  if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "usb", &cpu_lock) == ESP_OK)
    esp_pm_lock_acquire(cpu_lock);

  auto& index = BookIndex::instance();  // loaded by poll() before the hand-over
  bool index_changed = false;
  auto* chunk = static_cast<uint8_t*>(std::malloc(kChunk));
  if (chunk) {
    reply_('R');
    uint8_t cmd = 0;
    while (read_(&cmd, 1) && cmd == 'B' && receive_book_(chunk, index_changed)) {
    }
    std::free(chunk);
    // Books finished before a lost session are on the card: index them anyway.
    if (index_changed) {
      g_buf->wait_panel_idle();
      index.save(g_app->index_path());
      index.bump_generation();
    }
    if (cmd == 'E')
      reply_('O');
  }

  if (cpu_lock) {
    esp_pm_lock_release(cpu_lock);
    esp_pm_lock_delete(cpu_lock);
  }
}

inline void task_(void*) {
  size_t matched = 0;
  for (;;) {
    uint8_t b = 0;
    if (usb_serial_jtag_read_bytes(&b, 1, portMAX_DELAY) != 1)
      continue;
    matched = b == kMagic[matched] ? matched + 1 : (b == kMagic[0] ? 1 : 0);
    if (matched < sizeof(kMagic))
      continue;
    matched = 0;
    g_want = true;
    ui_wake();  // poll() hands the index over at once, between frames
    xSemaphoreTake(g_go, portMAX_DELAY);
    session_();
    g_busy = false;
    ui_wake();  // the book list repaints with the new books now
  }
}

// Once at boot, after the card is mounted. The ring holds one chunk plus slack
// (the ISR moves 64-byte packets).
inline void start(wintergreen::Application& app, wintergreen::DrawBuffer& buf) {
  g_app = &app;
  g_buf = &buf;
  usb_serial_jtag_driver_config_t cfg = {};
  cfg.tx_buffer_size = 256;
  cfg.rx_buffer_size = kChunk + 1024;
  g_go = xSemaphoreCreateBinary();
  if (!g_go || usb_serial_jtag_driver_install(&cfg) != ESP_OK)
    return;
  xTaskCreate(task_, "wg_usb", 4096, nullptr, 4, nullptr);
}

// Every UI frame, before input: no auto-sleep or low-battery cutoff mid-file.
//
// **The session starts here, on the UI thread, not on the receiver's.** The
// receiver mutates and saves BookIndex from its own task; when it set g_busy
// itself the UI thread could be mid-frame, still taking input and possibly
// inside BookIndex: a deferred flush_persist() saving the index, or loading it,
// while the receiver loaded or added to it. Between frames nothing of the UI's
// is: what the UI owes the card is written now (a reader close's progress
// would otherwise be overwritten by the session's save), the index is loaded
// if nothing has yet, and g_busy is set before this frame's input is read, so
// that frame's buttons are already dead. `defer` (a Wi-Fi sync running, which
// owns the index too) holds the hand-over until it ends; the host gives up
// waiting for 'R' after 3 s and the receiver's first read then times out.
inline void poll(bool defer = false) {
  if (g_want && !defer && g_app && g_buf) {
    g_want = false;
    g_buf->wait_panel_idle();  // card access below (SD shares SPI2)
    g_app->flush_persist();
    auto& index = wintergreen::BookIndex::instance();
    if (index.entries().empty())
      index.load(g_app->index_path());
    g_busy = true;
    xSemaphoreGive(g_go);
  }
  if (g_busy && g_app)
    g_app->keep_awake();
}

inline bool active() {
  return g_busy;
}

}  // namespace wg_usb
