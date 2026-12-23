// HoldRepeat::wait_ms (wintergreen/Input.h): the deadline the UI loop blocks
// until while a key is down, instead of running 25 ms frames. A loop that
// sleeps exactly that long (rounded up to whole 10 ms ticks, plus the frame's
// own work) must fire the same repeats as the old 25 ms cadence, never early,
// at most a tick late; the wait is never 0 while held (0 would mean "keep the
// cadence") and UINT32_MAX when not held.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "wintergreen/Input.h"

using wintergreen::HoldRepeat;

namespace {

constexpr uint32_t kTickMs = 10;  // FREERTOS_HZ = 100

uint32_t round_to_tick(uint32_t ms) {
  return (ms + kTickMs - 1) / kTickMs * kTickMs;
}

// Hold-relative times (ms since the press frame) at which repeats fire, for a
// hold of `hold_ms` driven by frames of `next_dt(h)` ms.
template <typename NextDt>
std::vector<uint32_t> run(uint32_t hold_ms, NextDt next_dt) {
  HoldRepeat h;
  std::vector<uint32_t> fired;
  uint32_t t = 0;
  // The press frame: its dt is the idle wait before it, counted as nothing.
  assert(h.wait_ms() == UINT32_MAX);
  assert(h.tick(true, 1000) == 0);
  for (;;) {
    const uint32_t w = h.wait_ms();
    assert(w != 0);
    assert(w != UINT32_MAX);
    const uint32_t dt = next_dt(h);
    if (t + dt > hold_ms)
      break;
    t += dt;
    const int n = h.tick(true, dt);
    for (int i = 0; i < n; ++i)
      fired.push_back(t);
  }
  assert(h.tick(false, 5) == 0);
  assert(h.wait_ms() == UINT32_MAX);
  return fired;
}

}  // namespace

int main() {
  using wintergreen::config::kHoldDelayMs;
  using wintergreen::config::kHoldRepeatMs;

  // Right after the press frame the whole delay is still to come (the press
  // frame counts 1 ms as its "started" marker).
  {
    HoldRepeat h;
    h.tick(true, 700);
    assert(h.wait_ms() == kHoldDelayMs - 1);
    h.tick(true, kHoldDelayMs - 1);  // exactly at the deadline: the first repeat
    assert(h.fired == 1);
    assert(h.wait_ms() == kHoldRepeatMs);
  }

  for (uint32_t work : {0u, 1u, 3u, 9u}) {
    for (uint32_t hold : {100u, 249u, 250u, 251u, 400u, 1000u, 3000u, 10000u}) {
      const auto cadence = run(hold, [](const HoldRepeat&) { return 25u; });
      const auto deadline = run(hold, [&](const HoldRepeat& h) { return round_to_tick(h.wait_ms()) + work; });
      // Same repeats, give or take the one whose deadline the hold ends inside.
      const size_t a = cadence.size(), b = deadline.size();
      assert(a == b || a + 1 == b || b + 1 == a);
      const size_t n = a < b ? a : b;
      for (size_t i = 0; i < n; ++i) {
        // Repeat i falls due at kHoldDelayMs + i * kHoldRepeatMs of counted hold
        // (counting starts after the press frame); never before, and at most one
        // tick plus the frame's work after.
        const uint32_t due = kHoldDelayMs - 1 + static_cast<uint32_t>(i) * kHoldRepeatMs;
        assert(deadline[i] >= due);
        assert(deadline[i] <= due + kTickMs + work);
      }
      // The point of it: far fewer frames.
      if (hold >= 1000) {
        uint32_t frames_cadence = hold / 25, frames_deadline = 0, t = 0;
        HoldRepeat h;
        h.tick(true, 0);
        while (true) {
          const uint32_t dt = round_to_tick(h.wait_ms()) + work;
          if (t + dt > hold)
            break;
          t += dt;
          h.tick(true, dt);
          ++frames_deadline;
        }
        assert(frames_deadline * 2 < frames_cadence);
      }
    }
  }

  // A long frame (image page, card read) still cashes in at most kMaxPerTick,
  // and the wait after it points at the next repeat, not into the past.
  {
    HoldRepeat h;
    h.tick(true, 0);
    assert(h.tick(true, 2000) == static_cast<int>(HoldRepeat::kMaxPerTick));
    const uint32_t w = h.wait_ms();
    assert(w >= 1 && w <= kHoldRepeatMs);
  }

  std::printf("hold_wait_test: ok\n");
  return 0;
}
