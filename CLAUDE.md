# Wintergreen

Xteink X4 e-reader firmware (ESP32-C3, 16 MB flash, e-ink). Fork of Nous ← Microreader. Goal: zero config surface; all fixed at compile time, boots straight into book.

Mostly negative knowledge: hardware-tested failures. "Don't" = cost a debug session. Reopening needs a device, not an argument.

## Notes index (read matching `docs/` file before touching area)
| File | Covers | Never break |
|---|---|---|
| `docs/power-and-input.md` | idle power, DFS, input sampling, holds, power button | no tickless idle / light sleep (kills ADC buttons on battery); `min_freq_mhz` stays 80; never measure hold in frames; first down frame of a hold adds no dt (idle loop: dt = wait before press); async state change → `ui_wake()` or it shows at next deadline (≤1 s); the loop keeps a 25 ms cadence only while a transition is queued, for one frame after a key-down screen change, or while a key is down on a screen whose `hold_wait_ms()` is 0; otherwise a key down waits for the next hold deadline (`HoldRepeat::wait_ms`, power hold), release = sampler `ui_wake()` (busy panel = BUSY edge wakes it; radios/USB wake it; `keep_awake()` is a latch); new per-frame timing while a key is down → override `IScreen::hold_wait_ms()` or keep its default 0; `pdMS_TO_TICKS(1)` = 0 ticks; wait GPIO3 HIGH before deep sleep; no pin holds in deep sleep |
| `docs/display.md` | refresh latency, paging, spare framebuffer, gray reader pages, panel health | every `EInkDisplay` entry starts `wakeIfNeeded(); waitWhileBusy();` (BUSY falling-edge ISR, not tick poll); SD shares SPI2 → `wait_panel_idle()` before card access; keep half-refresh `0x5A` temp write; no idle rail power-down; device never lays out: page = one baked display list read into `ReaderScreen::page_buf_`, both neighbours read ahead into `ahead_[2]` on the first idle frame (never under a waveform; every card read waits the panel); custom Turn LUT for reader pages only (`GrayPage`), every other screen OTP 1-bit (custom LUT elsewhere ghosted, reverted `a83a0f3`); `gray_fire` never LUT_LOAD; leaving a gray page → `GrayPage::handoff` rewrites RED before the OTP update; OTP update / controller init → `turn_loaded_ = false`; panel transactions queued (HW CS): `finish_writes()` before any polled send, card access, fire; gray send pairs alternate per window sent, not per strip |
| `docs/architecture.md` | screens, stack, home/list/quick menu, sorting | `ScreenManager::pop()` keeps last screen; screens pushed from press inherit held button; no `std::sort` (34 KB) |
| `docs/bluetooth.md` | BLE clicker host, heap | raw NimBLE, no esp_hidh (removed): encrypt, then own CCCD writes, keys = notifications in `conn_cb`; `L2CAP_UPDATE_REQ` has null `self_params` (edit `peer_params`); waits on events only (event group); NimBLE never torn down; never `esp_bt_controller_deinit` (clicker gone till reboot); nothing freed for radios (index, page buffer stay; spare only lent to sync downloads, see docs/sync.md) |
| `docs/sync.md` | NAS sync over HTTP | radio teardown scope-bound (`WifiGuard`); never call saving `BookIndex` mutators per book; downloads → `.tmp`, must match Content-Length, resume via Range; folder names in the reply pass `safe_dir_`; all buttons dead while syncing; download serial (writer task measured no faster, single core); clicker dropped via `begin_sync()`, reconnected by `wg_sync::poll()` |
| `docs/content.md` | EPUB→WGB, WGB/WGF formats, books on card, fonts, size budget | no magic/version in any format (WGB, WGF, WGFS, MGR2, index); WGF layout change = regenerate assets same commit; font bundle / `TextLayout` / `PageGeometry.h` / hyphenation change = rebake library same commit (pages fully baked to display lists, unchecked); covers beside literal `book.wgb`; font presets mirror `make_font.py --sizes` |
| `docs/history.md` | open, rejected, removed | don't resurrect without asking |

## Build / flash
```
pio run                 # only env: esp32c3
pio run -t upload
pio device monitor      # 115200
```
- `/dev/ttyACM0`, `303A:1001` (native USB JTAG/serial). `upload_port` unset on purpose (autodetect).
- No desktop build. Only host build = `tools/books` (its `core_*` libraries + `books_core`; `tools/tests/CMakeLists.txt` links the same libraries). It and `platforms/esp32/CMakeLists.txt` list core sources explicitly: add/delete core `.cpp` → edit both (in tools/books, into the `core_*` group the tests link, if they need it), else CMake fails at generate naming `idf_component_register`. Exception: `display/DrawBuffer.cpp` and `display/GrayPage.cpp` are firmware-only (converter includes `DrawBuffer.h` for constants, never draws); host tests compile them (`gray` library in `tools/tests/CMakeLists.txt`).
- `flake.nix` packages `books` from a fileset (tools/books, convert_epubs.cpp, wintergreen/content, FontManager.h, display/*.h, miniz, Libron.bin): other edits keep its hash. A new include outside it → add it there, or the nix build fails while the local one works.
- `platforms/esp32/CMakeLists.txt` REQUIRES lists every IDF component the firmware includes (esp_timer, esp_adc, esp_pm, bt, esp_driver_usb_serial_jtag, ...); a plain ESP-IDF build fails on a missing one even where PlatformIO links it.
- `ESP_PLATFORM` (IDF macro) = firmware/host-converter seam. Stays.
- Flash DIO @ 80 MHz (`sdkconfig.defaults`). QIO bricks boot (bootloader quad self-upgrade never finishes). DIO@80 = QIO@40 = 20 MB/s. `board_build.flash_mode` inert under espidf.
- SD clock (`platforms/esp32/sdcard.h`) divides 80 MHz APB: 80/40/26.7/20 only. 40 fails (12.5 ns half-period < 14 ns card output delay; panel fine at 40, write-only). 26.67 fails (empty book list). 20 = ceiling. Card `input_delay` unreachable via `sdspi_device_config_t` (would need IDF patch).

Gotchas:
- `sdkconfig.defaults` change ignored → delete generated `sdkconfig.esp32c3` (not committed).
- `.pio/build/<env>/{memory,sections}.ld` generated, not always regenerated. Linker-script-shaped error (`region 'rtc_reserved_seg' overflowed`) → `rm -rf .pio/build/<env>` first.
- `CONFIG_FATFS_CODEPAGE_437`: dynamic codepage links all OEM tables (+4 CJK) = 478 KB. LFN UTF-8 regardless.
- `display/ui_font_*.h` arrays `inline constexpr`, not `static` (static in header = copy per TU; small font linked 4×, 96 KB).
- Nix machine, no system `python3`/`perl`; scripts run under PlatformIO's interpreter.

## Low-battery cutoff
- Live at 3200 mV: `wintergreen::kLowBatteryCutoffMv` in `Application.h`, NOT `WintergreenConfig.h` (cell/brownout property; wrong value looks bricked). Header documents bounds: protection IC ~2500, damage ~3000, curve zero 3300.
- Below: save state, wordmark, deep sleep; `verify_battery()` in `main.cpp` refuses boot until charged. Depends on `Esp32Runtime::battery_millivolts()`; on-screen % wrong → suspect it first.

Guards. First two: absence bricked device (boot, one frame, sleep screen, loop; USB Serial/JTAG off between, esptool can't connect).
1. No USB bypass (removed 2026-11-11, owner's call; nothing USB decides power: `usb_books.h` only receives books). Old bypass read GPIO20, always "no host" on native USB. Plugged-in flat cell refuses boot until charger lifts it past cutoff.
2. Low reading must persist wall-clock `kLowBatteryHoldMs` (4 s), not frames (5 frames ≈ 125 ms < one refresh = biggest spike).
3. Never sample while panel busy (`display().is_busy()`).
4. 0 = can't measure (no battery / uncalibrated ADC), also anything < `kImplausibleMv` (2500). `battery_millivolts()` returns 0, not raw count, without calibration.
5. Boot check before `epd.begin()`: refused boot never lights panel or mounts card.

- Shipped default 3300 = 0% on `battery_percentage()` polynomial; normal sag crossed it. Pick below curve zero.
- Recovery: leave on USB (charger IC independent of SoC). Flashing instantly-sleeping device: start upload, hold power. Wake level-triggered GPIO3 LOW, non-`ESP_RST_POWERON` → `verify_wakeup_press()` returns immediately → boot-loops while held, enumerating USB each pass → esptool retry window.
- Charge health (4.2 V hold, thermal) = charger IC; unreachable from firmware.

## SD wear
Writes rare, all deduplicated:

| File | Written | Guard |
|---|---|---|
| `.wintergreen` (settings) | reader/quickmenu pop, sleep | byte-compare vs `settings_written_` |
| `.wintergreen-index` | reader close, library scan, sync | `BookIndex::dirty_` |
| `<book dir>/book.pos` | reader close | `ReaderScreen::pos_written_` |
| `.wintergreen-thumbs` | index save after add/remove (sync, scan) | `BookIndex::thumbs_dirty_` |

A session can write nothing: same book, read, sleep → `mark_opened` / `set_progress` don't move values → index clean; pos only if moved; settings only if byte changed.
- `BookIndex` dirty flag: `save()` returns if clean; `mark_opened`/`set_progress` set it only on real change.
- One index write per session, from `record_book_progress()` on reader close (`record_book_opened()` no longer saves).
- Nothing written on book open: all put-downs route via `do_sleep_()` (saves settings); power loss resumes at start position + previous book.
- Settings saved after pop: `save_settings_()` writes `book_path` only while reader on stack; saving first persisted a just-closed book.
- Never add a write to page-turn path (10× wear). `.pos` queued only from `ReaderScreen::stop()` (`Application::queue_book_pos`), written by `flush_persist()` after the next screen is up, or by the next `ReaderScreen::start()` first.

## Configuration
`WintergreenConfig.h` (root, on include path for both builds) = only tunables.

| Constant | Default | Notes |
|---|---|---|
| `WG_BLUETOOTH_PAGE_TURNER` | defined | `#define`, clicker MAC `"AA:BB:CC:DD:EE:FF"`. Undefined = no NimBLE, no quick-menu row. |
| `WG_WIFI_SYNC` | defined | `#define`. Undefined drops Wi-Fi, lwIP, `esp_http_client` and the book list's Sync row. |
| `kWifiName` / `kWifiPassword` / `syncServer` | `""` | Read by `platforms/esp32/wifi_sync.h`. `syncServer`: literal IP, router-DNS name, or `.local` (lwIP one-shot mDNS query, `CONFIG_LWIP_DNS_SUPPORT_MDNS_QUERIES`; no `esp_mdns`). Resolved IP cached in NVS per name; failed sync re-resolves once. Prefer the IP: a name can be answered by anyone on the LAN (docs/sync.md). |
| `kSyncToken` | `""` | `Authorization: Bearer` on every sync request (homelab `BOOKSYNC_TOKEN`); `""` sends none. `wifi_sync.h` `sync_once_()`. |
| `kAutoSleepMinutes` | `1` | `Application::update`. Quick-menu "Longer autosleep" → 5 min until next sleep (`long_sleep_`, never saved; row hidden while on). |
| `kHoldDelayMs` | `250` | Hold before nav auto-repeat; also power hold before sleep. < ~250 ms tap reads as two. |
| `kBluetoothHoldDelayMs` | `100` | Clicker hold → Undo + Back/Confirm (page already turned on press). Tap held longer reads as hold. `bluetooth_clicker.h`. |
| `kHoldRepeatMs` | `100` | Repeat gap. |

- All `inline constexpr` except the two `#define`s (only preprocessor can drop an IDF stack). `#if config::kBluetoothPageTurner[0] != '\0'` fails (`#if` can't eval C++; error names `::`).
- Must open with `#include <cstdint>`. Gitignored (Wi-Fi password); fresh clone won't build until README block pasted. README block = canonical defaults; keep in step with this table.

Everything else hardcoded at call site. Removed `Application` `static constexpr` getters (`rotate_display()`, `show_sleep_text()`, `list_align()`, `menu_font_size()`, `invert_menu_buttons()`, `invert_bottom_paging()`, `invert_side_buttons()`); don't reintroduce.
- Lists always portrait (`buf.set_rotation(Rotation::Deg90)`), menu font = 32 px header; `ListMenuScreen` `font_size_idx_`/`set_font_size()`/`font_size()`/`apply_ui_font()`/`list_align_` gone.
- No sleep caption. Sleep shows cover of currently open book unless in `/.hidden/` (hidden books never advertised); else embedded wordmark.
- Battery = header %, never icon. Converted-book marker gone (all books WGB).
- Images always render; `images_enabled` gone.
- One reader font (Libron, `font` partition), no picker.
- Book list title-only, most-recently-opened first, hairline before never-opened.
- No placeholder/empty-state/error text anywhere ("No items", "No books", "Failed to open book" all gone). Empty = blank; failed book open pops silently.
- Two rotations only: `Rotation::Deg0` (reader landscape) / `Deg90`. Reversed ones and their draw branches gone.
- Fixed geometry: `kReaderHPadding`/`kReaderVPadding` (`PageGeometry.h`, baked); alignment, spacing, sizes from book CSS.

Runtime state: `ReaderSettings::font_size_idx`, `Application::rotate_reader_`, reading position. Hyphenation always on at bake time (English; unknown tag → none); device has none.

## Repo map
Flattened in `18fa42b`: core `lib/wintergreen/` → `wintergreen/`, `platforms/desktop/` deleted, `LyraExtScreen` → `HomeScreen`, `ReaderOptionsScreen` → `QuickmenuScreen`. Anything saying `lib/` is stale.

```
WintergreenConfig.h        only tunables (gitignored)
CMakeLists.txt             IDF stub; real source list in platforms/esp32/
platformio.ini             env esp32c3; pre-build tools/generate_assets.py
sdkconfig.defaults         checked in; sdkconfig.esp32c3 generated
resources/                 Libron.bin (reader font), sleep.mgr (wordmark)

platforms/esp32/           entry + all drivers, header-only
  main.cpp                 app_main: boot gate, init order, while() loop
  epd.h                    EInkDisplay: SPI2 panel (HW CS, DC pre-callback), OTP refresh modes, Turn LUT upload + queued gray strip windows (temp band)
  panel_lut.h              Turn waveform table from named frame counts (from 5942a93; host-tested)
  input.h                  Esp32InputSource: 5 ms ADC-ladder sampler, press ring
  runtime.h                Esp32Runtime: frame pacing, battery %
  sdcard.h                 sd_init(): SDSPI on SPI2, 20 MHz
  bluetooth_clicker.h      BLE HID host page-turner; compiled out by default
  wifi_sync.h              NAS sync; #ifdef WG_WIFI_SYNC
  usb_books.h              USB book receiver (`books --usb`), own task
  font_manager.h           ESP32 FontManager: mmaps font partition
  font_partition.h         RawPartition: find + esp_partition_mmap
  default_16MB.csv         partition table

wintergreen/               portable core
  Application.{h,cpp}      screen ownership, ScreenId, settings I/O, sleep screen
  ScreenManager.h          8-deep stack, start/stop/pause/resume
  Input.h                  Button, ButtonState, HoldRepeat
  Runtime.h                IRuntime
  FontManager.h            WGFS bundle → BitmapFontSet
  screens/
    IScreen.h
    ListMenuScreen.{h,cpp} base list: header, rows, scroll, hold-repeat, fit_prefix
    HomeScreen.{h,cpp}     recents carousel; overrides draw_all_
    MainMenu.{h,cpp}       book list + Sync row + hidden-books mode
    ReaderScreen.{h,cpp}   page index, hands baked display lists to GrayPage, image slices, .pos
    QuickmenuScreen.{h,cpp} in-book menu + numbered chapter grid
  display/
    DrawBuffer.h           IDisplay + draw buffer + fills/spare (host-safe constants)
    DrawBuffer.cpp         text + 1-bit blit (byte-packed, both rotations; column-major path for portrait); firmware CMake only
    GrayPage.{h,cpp}       gray reader pages: glass as hi/lo planes in buf_/spare_, new list per strip, Turn slots, dirty strips, OTP handoff
    ui_font_{large,header}.h   Iosevka Slab Medium 24/32 px
    ui_font_digits.h       Iosevka Slab Medium 40 px, 0-9 only (`make_font.py header --digits`): quick-menu chapter numbers
  content/
    BitmapFont.h, WgfFormat.h  WGF reader (one- or two-plane) / format doc
    ContentModel.h         Paragraph/Run/TextStyle; kMaxFontSizes = 8
    TextLayout.{h,cpp}     host-only: line breaking, page fitting, next_page_start
    PageGeometry.h         host-only: reader page options the paginator bakes with
    IParagraphSource.h     host-only: what TextLayout pages over
    BookIndex.{h,cpp}      singleton index + StringPool, binary .wintergreen-index, thumbnail pack
    StringPool.h           StringRef arena
    CoverPaths.{h,cpp}     cover_*.bin + book.pos paths, kHomeCover/kSleepCover
    wgb/WgbFormat.h        on-disk WGB (no magic, no version field), page records, display lists
    wgb/WgbReader.{h,cpp}  device read path: header, page records, display lists, image refs on demand
    wgb/WgbPageView.h      parses one display list in place (device draw, bake check, tests)
    wgb/WgbParagraphs.*    host-only: paragraph stream of the bake's intermediate file, WgbPageSource
    wgb/WgbPaginator.*     host-only: lays out the 4 layouts, writes final file (no paragraph stream)
    wgb/WgbWriter.{h,cpp}  host-only
    wgb/WgbConverter.*     host-only EPUB → WGB
    Book/EpubParser/CssParser/XmlReader/HtmlEntities   host-only
    ZipReader.{h,cpp}      host-only
    ImageDecoder/JpegDecoder/PngDecoder   host-only (streaming; no stb_image)
    hyphenation/           host-only: Liang, English only (27 KB trie)

docs/                      deep-dive notes (index above)

tools/
  generate_assets.py       pre-build: font/sleep flash images
  make_font.py             TTF → WGF / WGFS; header = hinted 1-bit, bundle = two planes (light hinting + stem darkening)
  wgf_columns.py           append column-major glyph copy to WGFs (Libron.bin two planes, ui_font_*.h one); idempotent
  check_font.py            validate bundle, ASCII-render sample
  make_sleep_image.py      PNG → MGR2
  merge-bin.sh             single flash-at-0x0 release image
  books/                   `books` (flake package): review every EPUB in ~/Downloads/books (title/author/cover sixel/chapters), bake, one tar | ssh: WGB → `/media/books/<slug>/`, reviewed EPUB (wg.ncx, dropped = class="wgdrop") → `/media/books/.epubs/<Title> by <Author>.epub`; uploaded EPUBs then deleted locally (failed ones stay). Nothing kept on PC. Own CMakeLists, explicit sources. `--usb`: also copy books to the reader over USB (before ssh). `--reuse`: first fetch `.epubs` minus `.sync.json` `finished` into ~/Downloads/books to rebake, unpacked in a fresh dir and only the plain files asked for moved out (`fetched.h`). Neither by default
  tests/                   host checks; run.sh + CMakeLists.txt (pulls in tools/books)
```

### Where behaviour lives
| Question | Read |
|---|---|
| Boot order, deep-sleep entry, main loop | `platforms/esp32/main.cpp` |
| Power button, auto-sleep, transitions, settings file | `Application::update` / `save_settings_` |
| List look + scroll | `ListMenuScreen::draw_list_` + `wintergreen_visible_from_` |
| Page turn latency | `EInkDisplay::partial_refresh` + `ReaderScreen::render_page_` |
| Button behavior | `input.h` thresholds → `Application::update` → screen `update()` |
| Cover look | `HomeScreen::load_cover_`, `Application::show_book_cover_sleep_` |

## USB = flashing + book upload
- Only protocol: `platforms/esp32/usb_books.h` (owner's call, 2026-11-19), upload-only (`books --usb`): magic `WGBK`, book folders → card via `.tmp`+rename, one 4 KB chunk in flight (driver ISR drops what exceeds its RX ring), index saved once, buttons dead + `keep_awake()` during a session. Receiver task blocks with no timeout; in-session reads bounded 5 s (only exit from a dead host). Its card writes run on its own task: `wait_panel_idle()` there waits the waveform only (never touches the UI task's SPI queue). No console, no commands, nothing read back; old `serial_communication.h` (delete/rename/open/inject, `g_index_op`) stays gone.
- Session starts on the UI thread: the receiver raises `g_want` and blocks; `wg_usb::poll()` (top of the loop) waits the panel, `flush_persist()`s, loads the index if empty, sets `g_busy`, then releases it. Deferred while a Wi-Fi sync runs (`poll(wg_sync::active())`).
- No USB detection at all (removed 2026-11-11): auto-sleep and low-battery cutoff run while plugged. Flash within `kAutoSleepMinutes` of waking, or start upload and hold power. `keep_awake()` = sync + USB upload only.

## No logging
- No log statements anywhere (`ESP_LOGx`, `MR_LOGI`, `HEAP_LOG`; `wintergreen/HeapLog.h` deleted). Temporary ones must be removed.
- With `CONFIG_LOG_DEFAULT_LEVEL_NONE` macros were already empty (format strings not in `firmware.bin`); savings came from removed diagnostic commands + timing scaffolding.
- Removing a log that was sole body of unbraced `if`/`else` re-points branch to next statement: 9 places, compiler caught 2. Bulk strip → scan original source for control statement followed by log macro.

## Assets flashed, not embedded
Raw partitions in `platforms/esp32/default_16MB.csv`:

| Partition | Offset | Size | Holds |
|---|---|---|---|
| `font` | `0xC90000` | 2 MB | inflated WGFS (Libron) two planes incl. column-major copy, 1,027,406 B |
| `sleep` | `0xE90000` | 128 KB | `resources/sleep.mgr` verbatim, 96,004 B |

- `tools/generate_assets.py` pre-build: inflates `resources/Libron.bin` (`[uint32 raw size][zlib]`) on build machine, copies `sleep.mgr`, writes to `$BUILD_DIR`, checks partition size, appends to `FLASH_EXTRA_IMAGES` (one esptool run, 4 images). Rewrites only on byte change.
- Runtime: `RawPartition::map()` (`font_partition.h`) = `esp_partition_find_first` + `esp_partition_mmap`; no header/CRC/copy/inflate. `FontManager::init()` parses WGFS from mapping; `main.cpp` passes sleep mapping to `DrawBuffer::set_sleep_image()`.
- Replaced first-boot provisioning (~15 s "Installing fonts...", font stored twice).
- New asset = CSV row + its name in `generate_assets.py` (`_partitions((...))` and the image loop) + `map()` call site. Offsets/sizes are read from the CSV. Python asserts fit.
- Font partition holds inflated 1.03 MB, not compressed. Intentional. Grown 1 → 2 MB 2026-11-25 (two-plane Libron; sleep moved to `0xE90000`).
- Libron = two planes per glyph (`hi` gray-or-black, `lo` black, set = ink, `lo` ⊆ `hi`), drawn only by `GrayPage`; `ui_font_*.h` stay one 1-bit plane (clear = ink). Nothing in a WGF says which: `BitmapFont::init(..., planes)`, `FontManager` passes 2.
- Every WGF (Libron bundle, `ui_font_*.h`) carries each glyph twice: row-major + column-major (`col_bitmap_offset`/`col_index_offset`, appended by `tools/wgf_columns.py`, idempotent, derived from existing bitmaps so pixels never change). Portrait glyphs = `blit_cols_` byte copy (UI) / column copy (`GrayPage`, required: no transpose path). `make_font.py` calls `add_columns()`.

## Persistence
No firmware-made dirs on card. Three hidden root files, one in `.hidden/`, + one per book:

| What | Where | Written |
|---|---|---|
| settings | `/sdcard/.wintergreen` | sleep, reader/quickmenu pop |
| index | `/sdcard/.wintergreen-index` | reader close, library scan, sync |
| hidden titles | `/sdcard/.hidden/.wintergreen-index` | hidden reveal, only when hidden set changed |
| thumbnail pack | `/sdcard/.wintergreen-thumbs` | index save after books added/removed (sync, scan) only |
| position | `<book dir>/book.pos` | reader close |

- Index is binary (`BookIndex.cpp` `kIndexRecordBytes`): `[u16 count][count × {u16 path/title/author len, u32 last_open_order, u8 pct}][strings]`. Sizes must sum to file size, else `load()` false → list rescans (old text index after update = one rescan). Strings may now contain `|`.
- Hidden titles (`MainMenu::scan_hidden_`): text `path|title|author` cache; folder walk still runs (finds hand-added/removed books); only uncached WGBs opened. Book replaced in place under same path keeps old title until set changes.
- Thumbnail pack (`BookIndex.h`): all `cover_list.bin` in index order, one slot each, keyed by path FNV. Book list opens it once per draw (`end_thumbs()` closes), not one root-dir walk per row. Cache only: key mismatch or missing pack → book's own `cover_list.bin`. Never written on reader close (`thumbs_dirty_` only from add/remove/rescan). Old slots copied; books added since last pack (`fresh_keys_`) re-read from their file (re-synced cover). Missing after firmware update until next sync with changes.

- No `.wintergreen/` folder; `main.cpp` mkdirs nothing.
- Position needs no key: was `.wintergreen/<fnv1a>.pos` (opaque names, collision risk, reset on metadata edit). `book_pos_path()` = book's folder; travels/deletes with book. `make_book_key()`, `fnv1a_32` gone.
- Settings + index stay two files: settings tiny every sleep, index ~30 KB once per session.
- `save_settings_`/`load_settings_`: flat `key=value`, three keys: `book_path`, `font_size`, `rotate_reader`. `book_path` written only while reader on stack; presence = resume on boot.
- Book-list cursor not persisted: `MainMenu::stop()` keeps `initial_selection_` in-session; deep-sleep wake = full boot; row 0 is last-read anyway.
- Removed, don't re-add: `v=1`, `screen`, `last_version`, `open_counter`. `open_counter` was a bug (settings counter feeding index `last_open_order`; drift reset sorting). `BookIndex::mark_opened()` now uses `max(last_open_order)` in same pass.
- `.pos` = two numbers: page start's paragraph record offset + text offset (layout-independent; `find_page` maps to current font/rotation). Queued only from `ReaderScreen::stop()`, written by `flush_persist()` (or the next reader start). Safe because auto-sleep + power both route via `Application::do_sleep_()`, which stops the screen, and explicitly stops reader when quick menu on top (`screen_mgr_.top()->stop()` alone misses it). Skipped if unmoved (`pos_written_`).
- `rename()` doesn't replace here: `vfs_fat_rename` → `f_rename` → `FR_EXIST` if dest exists. Both save paths `remove()` target right before rename. Without it only first save worked; later failed silently leaving `.tmp`. `.tmp` beside target on card = this symptom.
- Remove→rename window: `load_settings_()` falls back to `settings.tmp` (always complete).
- `.tmp` + `rename()` is atomic replace, not backup. No `.bak.N` (removed). Never direct `fopen(path, "w")` on either file (truncates before write; settings saved on auto-sleep = low battery). RAM staging doesn't help (truncate at `fopen`; FAT data/chain/dirent separate writes).
- `save_settings_()` builds `std::string`, compares `settings_written_`, skips if same (called every sleep/open/pop). Starts empty → first save after boot always writes (normalises old files).

## Conventions
- No `std::deque`/`std::queue` (libstdc++ allocates a 512 B node + map at construction; none left in the image). Directory walks use a vector walked by index.
- Two-space indent, `snake_case_` private members, `k` constants, `Deg90` = portrait.
- Screens are `Application` members, not heap; `free_items_storage()` in `stop()` frees list RAM, keeps cursor.
- Hyphenation English only, host-only (`content/hyphenation/Liang/`); `HyphenationLang` = `None`, `English`.
- Open work: `docs/history.md` "Still open".
- README attribution to Nous/Microreader intentional; keep.

### Text truncation
`fit_prefix()` (`screens/ListMenuScreen.h`) = only place measuring how much string fits a width. Old inlined loops were:
- O(n²): re-measured prefix via `word_width(text, fit + cb)` each step. `fit_prefix` sums `char_width` per codepoint.
- Unbounded: `while (*p)` on `string_view`s into `StringPool` (not NUL-terminated; see docs/content.md "Books on the card").

Per-char sum slightly wider than `word_width()` (which applies class kerning, mostly negative) → cuts ≤1 char early, never overruns. Need exact kerned width → `word_width` once on final byte count (draw path does).

### Tests
Host-side, no framework, one `main()` + asserts each, ASan/UBSan at -O1. `tools/tests/run.sh` builds all through one CMake project (`tools/tests/CMakeLists.txt`, which pulls in `tools/books`: each source compiled once for tests and bake) into `.build/tests` (gitignored, kept: reruns are incremental, ~2 s without books; `WG_TEST_BUILD=<dir>` builds elsewhere; another compiler path wipes it), then runs tests, one sanitized `convert_epubs` per EPUB and the book checks in parallel. Pass books (`.wgb`, `.epub`, or dir) for the page-section test (EPUBs baked by sanitized `convert_epubs`, the books pipeline without prompts). New test = `wg_test(name libs...)` + `UNIT_TESTS` in `tools/tests/CMakeLists.txt` + `TESTS` in run.sh. No system compiler:
```
nix shell nixpkgs#gcc nixpkgs#cmake nixpkgs#gnumake -c tools/tests/run.sh ~/books
```

| Test | Covers |
|---|---|
| `json_scan_test.cpp` | sync reply scanner, every truncation of a valid reply, folder names that are not one plain path component dropped; request string escaping (every byte, control chars) |
| `baked_line_test.cpp` | `GrayPage` page = independent 3-level per-pixel render of the PageContent: every font/style/valign, long words, rules, images, bar, both rotations, real reader font + kept planes = glass |
| `gray_page_test.cpp` | `DrawBuffer` + `GrayPage` on a simulated controller (`gray_sim.h`, OTP + Turn semantics, queued windows applied late): random turns / OTP screens / repeats from a garbage glass; glass = intent after every update (handoff), no white/gray re-driven, unchanged page sends nothing (dirty strips) |
| `hold_wait_test.cpp` | `HoldRepeat::wait_ms`: a loop sleeping to each deadline (tick round-up, frame work) fires the 25 ms cadence's repeats, never early, ≤1 tick late; never 0 while held, `UINT32_MAX` when not |
| `lut_test.cpp` | `panel_lut.h`: 105-byte layout, HOLD idle, temperature bands + hysteresis + clamp, vendor voltages |
| `font_test.cpp` | Libron: `lo` ⊆ `hi`, column copy = transpose of rows |
| `paginate_book_test.cpp` | final book: every display list reads, fits `kWgbMaxPageBytes`, parses to its end, valid image keys, no blank page, records advance, `find_page` round trip, chapter pages ordered; prints max list size |
| `book_index_test.cpp` | index parse/save round trip; thumbnail pack built only on add/remove, slots copied, re-added book re-read |
| `blank_para_test.cpp` | empty paragraphs |
| `stretch_lut_test.cpp` | cover scaler stretch tables |
| `blit_test.cpp` | `DrawBuffer::blit_1bit` / `blit_1bit_cols` + glyph ink (column-major in portrait) vs per-pixel reference, both rotations, all clipping |
| `decode_test.cpp` | JPEG decoder: scan range, table ids, sampling factors out of bounds, 30k mutated headers; PNG and zip entry on a deflate stream that never ends |
| `hostile_book_test.cpp` | `books` input: control characters in titles/labels, sizes a zip only claims, 1M nested tags, 60 KB title, links and directories in a `--reuse` stream |
| `labels_test.cpp` | `books` keep/drop heuristics (`tidy`, matter/junk, `key`, `slug`); labels raw, no chapter-number parsing |
