#pragma once

#include <cstdint>

#include "Input.h"
#include "Runtime.h"
#include "ScreenManager.h"
#include "display/DrawBuffer.h"
#include "screens/IScreen.h"
#include "screens/HomeScreen.h"
#include "screens/MainMenu.h"
#include "screens/QuickmenuScreen.h"
#include "screens/ReaderScreen.h"
#include "WintergreenConfig.h"

namespace wintergreen {

// All navigable screens in the application.
enum class ScreenId : uint8_t {
  None = 0,
  MainMenu,
  Reader,
  Quickmenu,
  HomeScreen,
};

// Terminal battery voltage. Below this the device saves state, shows the
// wordmark and deep-sleeps, and main.cpp's verify_battery() refuses to boot
// again until the cell has been charged.
//
// **Not a config option, on purpose.** It is a property of the cell and the
// board's brownout margin, not a preference, and getting it wrong makes the
// device look bricked — read "Low-battery cutoff" in CLAUDE.md before touching
// it. Three numbers bound the choice:
//
//   ~2500 mV  the cell's own protection IC, far past where damage starts
//   ~3000 mV  where deep-discharge begins costing permanent capacity
//    3300 mV  0% on battery_percentage()'s discharge polynomial
//
// 3200 sits just under the curve's zero and just above the damage point. There
// is almost nothing left to win by going lower: on a Li-ion discharge curve the
// last 200 mV before 3.0 V is one or two percent of capacity, and the reading is
// taken with the panel *idle*, so the loaded voltage during a refresh is already
// lower than what is measured here.
inline constexpr uint16_t kLowBatteryCutoffMv = 3200;
// Readings below this are a broken or uncalibrated ADC, not a cell (one that
// far gone is past its protection IC): both cutoff checks ignore them.
inline constexpr int kImplausibleMv = 2500;

// Where sdcard.h mounts the card (SD_MOUNT): books, settings and index.
inline constexpr const char* kCardRoot = "/sdcard";

// Two orientations only. The reversed ones were dropped, and with them every
// drawing branch for them: they are the same physical hold as their
// counterparts, so they earned a settings toggle that did nothing a user could
// see except confuse the paging maps.
inline Rotation rotation_from_setting(uint8_t v) {
  return v == 1 ? Rotation::Deg0 : Rotation::Deg90;
}

inline const char* rotation_label(uint8_t v) {
  return v == 1 ? "Landscape" : "Portrait";
}

class Application {
 public:
  Application() = default;
  // Persistent state: two hidden files at kCardRoot, no
  // directory. They stay two files because they are written on different
  // schedules: settings is a few dozen bytes saved whenever the device sleeps,
  // the index ~30 KB once a session. Positions live beside their books
  // (book_pos_path).
  const std::string& index_path() const {
    return index_path_;
  }

  const std::string settings_path_ = std::string(kCardRoot) + "/.wintergreen";
  const std::string index_path_ = std::string(kCardRoot) + "/.wintergreen-index";
  std::string settings_written_;
  std::string pending_book_path_;

  void save_settings_();
  void load_settings_();
  void do_sleep_(DrawBuffer& buf, bool wordmark_image = false);

  void set_reader_font(const BitmapFontSet* fonts) {
    reader_font_ = fonts;
    reader_.set_fonts(fonts);
  }
  // Null only when the font partition is missing, in which case no book opens.
  const BitmapFontSet* reader_font() const {
    return reader_font_;
  }

  ReaderScreen* reader() {
    return &reader_;
  }
  bool confirm_from_power() const {
    return power_confirm_;
  }
  QuickmenuScreen* quickmenu() {
    return &quickmenu_;
  }
  MainMenu* main_menu() {
    return &menu_;
  }

  // Only the reader has an orientation setting (the in-book quick menu flips
  // it); every list screen is portrait.
  uint8_t rotate_reader() const {
    return rotate_reader_;
  }
  // Not saved here: this runs on the quick menu's press path, where a settings
  // write would share SPI2 with the waveform the press just started. The pop
  // back to the reader sets persist_pending_ and flush_persist() saves it once
  // the panel is idle; sleeping from the menu saves it in do_sleep_(). Font size
  // has always worked this way.
  void set_rotate_reader(uint8_t v) {
    rotate_reader_ = v == 1 ? 1 : 0;
  }

  // Called when a book is opened: bumps the open-order counter in the in-memory
  // index (nothing written). The index itself is written once per session,
  // by flush_persist() after the reader closes.
  void record_book_opened(const std::string& path);

  // Called by ReaderScreen when it closes: caches the reading percentage in the
  // index so the book list can show it without reopening every book.
  void record_book_progress(const std::string& path, int pct);

  // The reader's .pos line for `path`, written by flush_persist() once the
  // next screen is up (it was an SD write between Back and the home screen).
  // write_pending_pos() writes it now: a reader start, before reading .pos.
  void queue_book_pos(const std::string& path, std::string line);
  void write_pending_pos();

  // Reader idle (panel idle, after the read-ahead): a session resumed straight
  // into a book reads the index now instead of on Back.
  void load_deferred_index();

  // Navigate to a screen: push on top of the current screen (current stays on stack).
  // Or replace the current screen (pop it first, then push the new one).
  // safe to call from within a screen's update(); the transition happens after update() returns.
  void push_screen(ScreenId id) {
    pending_push_ = id;
    pending_replace_ = ScreenId::None;
    pending_pop_count_ = 0;
  }
  void replace_screen(ScreenId id) {
    pending_push_ = ScreenId::None;
    pending_replace_ = id;
    pending_pop_count_ = 0;
  }
  void pop_screen(int count = 1) {
    pending_push_ = ScreenId::None;
    pending_replace_ = ScreenId::None;
    pending_pop_count_ = count;
  }

  // True when the top screen is the only one on the stack.
  bool at_root() const {
    return screen_mgr_.depth() <= 1;
  }

  bool has_pending_transition() const {
    return pending_push_ != ScreenId::None || pending_replace_ != ScreenId::None || pending_pop_count_ > 0;
  }

  void start(DrawBuffer& buf, IRuntime& runtime);

  // Quick menu "Longer autosleep": 5 min auto-sleep until the next sleep. Not
  // saved; deep-sleep wake is a full boot, which clears it.
  bool long_sleep() const { return long_sleep_; }
  void set_long_sleep() { long_sleep_ = true; }

  // Hold off auto-sleep and the low-battery cutoff for this frame. Called each
  // frame the loop runs while a sync or USB upload is in flight (wg_*::poll),
  // so a transfer is never cut mid-file. A latch, consumed by update(): the loop
  // does not run frames for it, so the frame after a long wait must not count
  // that wait as inactivity.
  void keep_awake() {
    inactivity_ms_ = 0;
    low_battery_ms_ = 0;
    awake_held_ = true;
  }
  // Open a book by path, bypassing the menu: the boot resume path.
  void auto_open_book(const char* epub_path, DrawBuffer& buf, IRuntime& runtime);
  // Write what persist_pending_ says is owed (index, settings) now rather than at
  // the next quiet moment. For anything about to reload the index from disk.
  void flush_persist();
  void update(const ButtonState& buttons, uint32_t dt_ms, DrawBuffer& buf, IRuntime& runtime);
  bool running() const;
  // How long the UI loop may block before update() has work again, or 0 for
  // ordinary frame cadence (a queued transition; a key down on a screen that
  // times nothing it can name, or on a screen put up this frame). Otherwise
  // the nearest deadline: a hold repeat or long press, the power hold, the perf
  // hold release, a deferred card write, the 1 s battery poll or auto-sleep.
  // Input, the panel's BUSY edge, clicker, sync and USB end the wait early
  // through ui_wake, so this is a ceiling, never a delay on anything that happens.
  uint32_t idle_wait_ms(DrawBuffer& buf) const;

 private:
  bool started_ = false;
  bool running_ = true;

  uint32_t inactivity_ms_ = 0;
  // Milliseconds since the UI last did anything; drives the DFS performance hold.
  uint32_t perf_idle_ms_ = 0;
  bool awake_held_ = false;  // keep_awake() this frame; see there
  static constexpr uint32_t kPerfHoldMs = 300;
  // Any button held at the last update(). Holds are deadlines (the top
  // screen's hold_wait_ms(), the power hold), so this no longer keeps the frame
  // cadence by itself; see idle_wait_ms().
  bool buttons_down_ = false;
  // The last update() changed the top screen: it has not had a frame with the
  // held key yet, so idle_wait_ms() gives it one at cadence.
  bool top_changed_ = false;

  // Low-battery cutoff state — see Application::update.
  // Wall time the battery must stay below the cutoff before acting. Comfortably
  // longer than a full refresh, which sags the rail hardest.
  static constexpr uint32_t kLowBatteryHoldMs = 4000;
  uint32_t low_battery_ms_ = 0;
  uint32_t battery_poll_ms_ = 0;
  static constexpr uint32_t kBatteryPollMs = 1000;

  // Power button: armed on a rising edge only, so the press that woke us from
  // deep sleep (cleared by main.cpp) can never register as an action.
  bool power_armed_ = false;
  bool power_down_ = false;  // at the last update(); see idle_wait_ms()
  uint32_t power_hold_ms_ = 0;

  // True for the frame whose Confirm is a power-button tap rather than the front
  // select key. The reader opens its quick menu on the top setting for the one
  // and on the current chapter for the other.
  bool power_confirm_ = false;

  // Set by start() when it resumes straight into a book: the home screen sits
  // underneath unstarted and the book index is not read until something needs
  // it. See record_book_progress().
  bool index_deferred_ = false;
  std::string pending_pos_path_;  // queue_book_pos
  std::string pending_pos_line_;

  // Index and settings writes owed by a reader close or a pop from the reader
  // stack, held back so the next screen draws first. See the end of update().
  bool persist_pending_ = false;
  static constexpr uint32_t kPersistQuietMs = 400;
  uint32_t persist_quiet_ms_ = 0;

  uint8_t rotate_reader_ = 0;   // independent reader rotation, same encoding
  bool long_sleep_ = false;     // quick menu "Longer autosleep": this wake only

  ScreenManager screen_mgr_;

  HomeScreen home_;
  MainMenu menu_;
  ReaderScreen reader_;
  QuickmenuScreen quickmenu_;

  ScreenId pending_push_ = ScreenId::None;
  ScreenId pending_replace_ = ScreenId::None;

  int pending_pop_count_ = 0;

  const BitmapFontSet* reader_font_ = nullptr;

  IScreen* screen_for_(ScreenId id);
};

}  // namespace wintergreen
