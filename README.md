# Wintergreen

**DISCLAIMER: You should not flash this on an locked device!! This firmware does _not_ offer network or SD card flashing, so you will be softlocked on this firmware if you flash it. Please use a developer model!**

This project uses Platformio, so you can simply run `pio run -t upload` to build and upload the firmware to the device over USB!

Paste and fill the following settings into the `WintergreenConfig.h` file in your project root. These are what the default firmware come compiled with, you will definitely want to change these:

```c
#pragma once

#include <cstdint>
#define WG_BLUETOOTH_PAGE_TURNER "7B:70:25:80:D8:27" // you need a mac address like this one!
#define WG_WIFI_SYNC // comment this out to build without wifi sync

namespace wintergreen::config {
  inline constexpr const char* kWifiName = "";
  inline constexpr const char* kWifiPassword = "";
  inline constexpr const char* syncServer = ""; // an IP, a hostname, or a .local name
  inline constexpr const char* kSyncToken = ""; // the server's BOOKSYNC_TOKEN, "" sends none

  inline constexpr uint8_t kAutoSleepMinutes = 1;

  inline constexpr uint32_t kHoldDelayMs = 250;
  inline constexpr uint32_t kHoldRepeatMs = 100;
  inline constexpr uint32_t kBluetoothHoldDelayMs = 100;
}
```
