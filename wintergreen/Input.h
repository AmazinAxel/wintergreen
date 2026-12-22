#pragma once

#include <cstdint>

#include "WintergreenConfig.h"

namespace wintergreen {

// Undo is not a key. The clicker turns the page (or moves the cursor) on the
// press edge, and a press that turns into a hold queues Undo + Back/Confirm:
// the screen reverts its last step without drawing, then acts. Only ever a
// press event, never in `current`.
enum class Button : uint8_t { Button0 = 0, Button1 = 1, Button2 = 2, Button3 = 3, Up = 4, Down = 5, Power = 6, Undo = 7 };

struct ButtonState {
  static constexpr uint8_t kButtonCount = 7;
  static constexpr uint8_t kMaxPressHistory = 16;

  uint8_t current = 0;        // Instantaneous state at last sample
  uint8_t pressed_latch = 0;  // Accumulated rising edges since last poll (backward compat)

  // Ordered history of button presses since the last poll (oldest first).
  // Stores button indices (cast to Button). Capped at kMaxPressHistory entries;
  // excess events are silently dropped.
  uint8_t press_history[kMaxPressHistory] = {};
  uint8_t press_history_count = 0;

  bool is_down(Button button) const {
    const uint8_t mask = static_cast<uint8_t>(1u << static_cast<uint8_t>(button));
    return (current & mask) != 0;
  }

  bool is_pressed(Button button) const {
    const uint8_t mask = static_cast<uint8_t>(1u << static_cast<uint8_t>(button));
    return (pressed_latch & mask) != 0;
  }

  // Consume the next press event in arrival order. Returns false when exhausted.
  // The read cursor is mutable so this works on const ButtonState references.
  bool next_press(Button& out) const {
    if (press_history_pos_ >= press_history_count)
      return false;
    out = static_cast<Button>(press_history[press_history_pos_++]);
    return true;
  }

 private:
  mutable uint8_t press_history_pos_ = 0;
};

struct HoldRepeat { // button holding
  static constexpr uint32_t kMaxPerTick = 4;

  uint32_t held_ms = 0;
  uint32_t fired = 0; // how many repeats this hold

  // Advance one frame and return how many repeats to apply now (0 on a tap)
  // May return >1 after a long frame, so a slow render cannot throttle the rate
  int tick(bool down, uint32_t dt_ms) {
    if (!down) {
      held_ms = 0;
      fired = 0;
      return 0;
    }
    // The frame a hold starts on counts nothing. Its dt is the time since the
    // previous frame, and with the idle loop (B4) that can be a whole second
    // of waiting *before* the press: counted, a quick tap crossed
    // kHoldDelayMs at once and fired repeats (lists skipped, the carousel
    // wrapped the wrong way).
    if (held_ms == 0) {
      held_ms = 1;
      return 0;
    }
    held_ms += dt_ms;
    if (held_ms < config::kHoldDelayMs)
      return 0;
    constexpr uint32_t kInterval = config::kHoldRepeatMs > 0 ? config::kHoldRepeatMs : 1;
    const uint32_t due = 1 + (held_ms - config::kHoldDelayMs) / kInterval;
    if (due <= fired)
      return 0;
    uint32_t n = due - fired;
    fired = due;  // skip any backlog rather than replaying it
    // A frame that ran long (image page, SD access) must not cash in as a burst of
    // repeats — that reads as a freeze followed by a jump.
    return static_cast<int>(n < kMaxPerTick ? n : kMaxPerTick);
  }

  // Milliseconds of further hold until tick() next returns a repeat: the
  // deadline the UI loop blocks until while the key stays down, instead of
  // running 25 ms frames to watch held_ms grow. UINT32_MAX while not held; a
  // release ends any wait through ui_wake (the sampler gives it on every
  // debounced change). Same arithmetic as tick(): repeat number `fired + 1`
  // falls due at kHoldDelayMs + fired * kHoldRepeatMs of hold.
  uint32_t wait_ms() const {
    if (held_ms == 0)
      return UINT32_MAX;
    constexpr uint32_t kInterval = config::kHoldRepeatMs > 0 ? config::kHoldRepeatMs : 1;
    const uint32_t next = config::kHoldDelayMs + fired * kInterval;
    return held_ms < next ? next - held_ms : 1;
  }
};

class IInputSource {
 public:
  virtual ~IInputSource() = default;
  virtual ButtonState poll_buttons() = 0;
};

}  // namespace wintergreen
