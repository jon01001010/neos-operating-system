# NEos modules, in plain words

Every part of NEos you can see or use is a **module**: one `.nb` text file on the card
(NB is a WebAssembly-like language written as text). How to read a module and an entry below:

- **cas9 header**: the `// key: value` lines at the top: `name`, `category` (app, service, ...), `description`.
- **exports** (`// public:` / `export func`): the functions other modules may call. Calls go through the
  kernel by **function name only**; the kernel finds the module that has it.
- **externs** (`// extern ...`): the functions this module calls. Names starting `host_` are services of the
  C kernel/shell (drawing, the card, the network, keys, the clock); every other name is another module.
- **data blocks** (`// data NAME` ... `// end NAME`): text or hex kept inside the file (a picture, a note, help).
  A block named `~something` is a working block made while running, not saved.
- **cas10 footer**: the `key: value` settings at the end (window place, colours, `view`, `interval`, ...).
  `view: show ~screen` means "winedit draws my block ~screen as text": most apps write text and never draw.
- Each entry: **What** it is for, **Main** functions, **Uses** (other modules / host services), and notable **Blocks**.

Facts come from each module's own header (2026-12-08). Paths are under `modules/`. 271 modules in all.

## Contents

1. [Apps](#apps) (16): what a person opens from an icon
2. [System tools](#system-tools) (15): windows for looking after the machine
3. [Services](#services) (38): shared behaviour other modules call (one place per behaviour)
4. [Devices, firmware, input](#devices-firmware-input) (6)
5. [Libraries and building blocks](#libraries-and-building-blocks) (38): library, math, data, translate, ui
6. [Documents and texts](#documents-and-texts) (4)
7. [Pictures, fonts, frame slices](#pictures-fonts-frame-slices) (27)
8. [Programs and demo](#programs-and-demo) (4)
9. [Watch faces](#watch-faces) (3)
10. [Opcode examples](#opcode-examples) (29)
11. [Tests](#tests) (37)
12. [Stubs (plans)](#stubs-plans) (54)

---

## Apps

### bargraph (shell/bargraph.nb, app)
- What: an animated bar chart; a small demo of a window that only writes numbers.
- Main: `bg_tick` moves 16 bars of a triangle wave one step and writes them into `~values`.
- Uses: card block write only; the footer's `view: bars ~values` makes winedit draw the bars.

### browser (shell/browser.nb, app)
- What: a small web browser: a page's text, its links and form controls as buttons, its pictures drawn in the page.
- Main: `web_open(url)` fetches and lays out a page; `web_click` follows a tapped link/button; `web_back`.
- Uses: http (all requests), field (typed boxes), jpeg/png (`*_rows` for pictures), wrap (a picture opened as a module),
  desktop_open, term_print. Host: card files (WEB/ temp), draws pixels for pictures.

### calc (shell/calc.nb, app)
- What: a simple two-number calculator.
- Main: `calc_key` takes digits and + - * /, writes the sum being typed into `~screen`.
- Uses: nothing but its own block (footer `keyboard: 1` brings the on-screen keyboard on the watch).

### chat (shell/chat.nb, app)
- What: talk with the Claude agent in a window (the watch, where there is no terminal): answers above, typing below.
- Main: `chat_key`/`chat_click`; `agent_print` receives the agent's lines; `chat_say` sends text as if typed.
- Uses: claudeapi (`api_say`, `api_tick`, `api_stop`, `api_set_key`, `api_grant`...), field, confirm, desktop_again.

### memcheck (shell/memcheck.nb, app)
- What: shows free RAM and PSRAM in KB (made on the watch by the agent).
- Main: `memcheck_tick` writes "label value" lines each second while open.
- Uses: host memory stats.

### notes (shell/notes.nb, app)
- What: a note pad; the text is the file's own block `notes`; toolbar NEW, SAVE-AS (a note of its own), OPEN.
- Main: `notes_button` (toolbar), `notes_click` (a file chosen in the Open list).
- Uses: doc (`doc_new`, `doc_save_as`, `doc_open`, `doc_files`, `doc_list`), desktop_open.
- Blocks: `notes` (the text, typed into by winedit).

### paint (shell/paint.nb, app)
- What: a pixel scratch pad; also the editor for frame slices (`decoder: paint`).
- Main: `paint_tap`/`paint_cell` colour a cell, `paint_key` changes the colour.
- Uses: card block read/write, footer values. Blocks: `picture` (one character per cell), `palette`.

### paste (shell/paste.nb, app)
- What: text from a phone: the window shows a QR code; the phone opens the page and pastes; then Copy (for the keyboard's paste key) or Send to chat.
- Main: `paste_tick` serves the one page; `paste_char(i)` hands the text out; `paste_draw_line` draws the QR.
- Uses: the port's network (`net_listen`...), http (server side: `http_head_*`, `http_reply`), qr, chat_say, power_hold, desktop_open.

### poker (shell/poker.nb, app)
- What: tiny video poker, jacks or better: Deal, tap cards to hold, Draw. Credits kept in its footer.
- Main: `poker_click`/`poker_key`.
- Uses: footer values, clock (host time) for shuffling.

### receive (shell/receive.nb, app)
- What: on the watch, receives a module over wifi from a paired sender (the Pi's send, or tools/sendmod.py), checked piece by piece with a pairing code.
- Main: `receive_tick` listens while the window shows; also receives the Claude key.
- Uses: port network (`net_*`), crypto_hmac_sha1, screenfit_module, api_set_key, power_hold, desktop_open. Host: loads module text.

### repl (shell/repl.nb, app)
- What: a console: type `function arg arg` and Enter; the kernel finds and calls it, the answer is shown.
- Main: `repl_key`.
- Uses: field (the typed line), host_call.

### sdinspect (shell/sdinspect.nb, app)
- What: the SD card's files and folders, read only: tap a folder to go in, a file to see it as text or hex; also lists modules that did not load.
- Main: `sdinspect_click`/`sdinspect_key`.
- Uses: list, wrap_file (tap a file to make it a module). Host: card list/read/status/volumes.

### send (shell/send.nb, app)
- What: on the Pi, sends a module (or the Claude key) to the watch over wifi, each piece signed with the pairing code; can first ask the watch what it has.
- Main: `send_pair`, `send_module(name, addr)`, `send_ask`, `send_api_key`.
- Uses: field, ip, crypto_hmac_sha1, term_print. Host: TCP, module text.

### sheet (shell/sheet.nb, app)
- What: a small spreadsheet: 5 columns x 9 rows, whole-number formulas (`=A1+B2`, `SUM(A1:A5)`); New, Save as, Open.
- Main: `sheet_click`/`sheet_key`/`sheet_button`; `sheet_launch(name)` opens a saved sheet.
- Uses: field (typing a cell), exprcalc (formulas), doc (saving), desktop_open. Blocks: `draft` (`A1=raw` lines).

### weather (shell/weather.nb, app)
- What: tomorrow's weather in Vancouver (open-meteo), fetched once when the window opens.
- Main: `weather_get`.
- Uses: http (begin/status/read/close).

### zones (shell/zones.nb, app)
- What: a world clock: "HH:MM Name" for each place.
- Main: `zones_tick`.
- Uses: host time (UTC). Blocks: `zones` (offset in minutes + name per line).

---

## System tools

### clock (shell/clock.nb, system)
- What: the clock window ("HH:MM:SS" and the date); and the time for everyone else.
- Main: `clock_minutes` (for the bar), `clock_local`, `clock_daysec`/`clock_day` (for faces), `clock_date` (YYYYMMDD).
- Uses: host time (since boot, and network time where known); footer `tz` for the time zone.

### devices (shell/devices.nb, system)
- What: display, SD card, keyboard, mouse and USB devices, as text.
- Main: `devices_tick`.
- Uses: host screen size, card stat, input stats, USB device list.

### files (shell/files.nb, system)
- What: browse the modules, which are the files: name, header, lines, blocks.
- Main: `files_click`/`files_key`.
- Uses: list. Host: module names, headers, lines.

### guard (shell/guard.nb, system)
- What: trust and clamps: which module calls what, and how far each may go; shows a HELD line when a module hits its clamp.
- Main: `guard_step` (on change), `guard_trust`, `guard_view`.
- Uses: desktop_open. Host: kernel call counts, clamp settings. Blocks: `allow`, `trust`.

### help (shell/help.nb, system)
- What: the keys that work the desktop. No code: its block `text` is shown by winedit.

### ide (shell/ide.nb, system)
- What: the forge: write a module in the Opcode language, RUN it, SAVE it as a module of the system; an Open list of examples and your programs.
- Main: `ide_handle_key`, `ide_button`, `ide_run`, `ide_save`, `ide_panel_click`, `ide_background` (autosave).
- Uses: opcode compiler (via host), doc (draft and save), desktop_open/close. Host: load/run source. Blocks: `kw`, `help`.

### inspect (shell/inspect.nb, system)
- What: everything about one module: header, the functions it declares and exports, parameters, data blocks.
- Main: `inspect_click`/`inspect_key`.
- Uses: list. Host: header, footer, kernel function lists, module lines.

### openlist (shell/openlist.nb, system)
- What: the open windows (a long press on the NEos badge, or Ctrl-K): each name to the front, `...` its parameters, `x` closes.
- Main: `openlist_click`/`openlist_key`.
- Uses: desktop (`desktop_win`, `desktop_win_front`, `desktop_win_close`, `desktop_open_editor`), list.

### settings (shell/settings.nb, system)
- What: the shared defaults every module starts with; a quick first page (text size, keyboard size, ...) with - / + buttons.
- Main: `settings_click`/`settings_key`.
- Uses: cas10 (`defaults_*`), field, list, desktop_open. Blocks: `quick` (the quick rows).

### sys_canary (shell/sys_canary.nb, system)
- What: a second watcher behind the guard: decoy functions (`trust_all`, `root_shell`...) and a bait block; logs anyone who touches them.
- Main: `canary_step`.
- Uses: host caller id, change events. Blocks: `bait`, `log`.

### sys_watchdog (shell/sys_watchdog.nb, system)
- What: a second watcher: notices calls that stopped and whether the guard and canary are still there.
- Main: `watchdog_step`.
- Uses: kernel stats, hardware watchdog. Blocks: `log`.

### sysinfo (shell/sysinfo.nb, system)
- What: system summary: modules, functions, uptime, memory, card, USB, power, last restart.
- Main: `sysinfo_tick` (once a second while open).
- Uses: many host stats.

### tasks (shell/tasks.nb, system)
- What: loaded modules with their function counts; unload one (asked first).
- Main: `tasks_click`/`tasks_key`.
- Uses: list, confirm. Host: module list, unload.

### terminal (shell/terminal.nb, system)
- What: the Pi's terminal with a line editor and 500 lines of history: commands, `call`, `read`, `web`, and `> text` to the agent.
- Main: `term_handle_key`, `term_print` (others print here), `term_run` (the agent's tool).
- Uses: claudeapi (`api_*`, `agent_info`), browser (`web_open`), field, confirm. Host: calls, module lists and lines.

### todo (shell/todo.nb, system)
- What: lists every module that is still a stub (its footer has a `stub` line).
- Main: `todo_tick`.
- Uses: host footer reads.

---

## Services

Shared behaviour. Most have no window; other modules call them.

### agentdo (shell/agentdo.nb, service)
- What: the agent's hands where there is no terminal (the watch): list, read, set parameters, write or edit a module, undo, call any function.
- Main: `agent_run(line)`.
- Uses: claudeapi (`api_tool_line`). Host: module text, replace source, call any function.

### battery (shell/battery.nb, service)
- What: the battery: percent, charging, USB power, from the watch's power chip; a small window.
- Main: `battery_status` (-1 where there is no chip).
- Uses: host battery.

### bootscreen (shell/bootscreen.nb, service)
- What: the boot screen: the NEos picture fades in at power-on and out as the desktop appears.
- Main: `boot_phase(phase, n, total)`, called by the shell during boot.
- Uses: png (through host_call), host drawing and time. Blocks: `image` (the PNG).

### button (shell/button.nb, service)
- What: how anything tappable looks and is hit: one place for every module's buttons.
- Main: `button_draw`, `button_hit` (grows to a finger size on touch), `button_touch` (is the pointer a finger?), `button_min`.
- Uses: host drawing, pointer kind.

### cas10 (shell/cas10.nb, service)
- What: the parameters every module starts with (the shared footer keys and their defaults).
- Main: `defaults_count`/`defaults_key`/`defaults_value`, `defaults_set`, `defaults_add`.
- Blocks: `defaults`.

### claudeapi (shell/claudeapi.nb, service)
- What: the agent: NEos talks to the Claude API (or a local server); its tool is the terminal (Pi) or agentdo (watch).
- Main: `api_say(text)`, `api_tick` (one step per paint), `api_set_key`, `api_stop`, `agent_info`.
- Uses: http, cjson (reading answers on the Pi), term_run/agent_run, term_print/agent_print, confirm, desktop_again. Host: card (the key file). Blocks: `system` (prompt).

### confirm (shell/confirm.nb, service)
- What: asking yes or no: the `[ Yes ] [ No ]` row, the keys and typed words that answer.
- Main: `confirm_line`, `confirm_key`, `confirm_tap`, `confirm_word`.

### crypto (shell/crypto.nb, service)
- What: SHA-1, HMAC-SHA1, the 802.11 PRF, PBKDF2 and AES key unwrap: what WPA2 wifi and pairing need.
- Main: `crypto_hmac_sha1`, `crypto_pmk`, `crypto_selftest`.
- Uses: host PBKDF2 where the device has it.

### desktop (shell/desktop.nb, service)
- What: the screen's owner: window compositor, key and click router, launcher, home grid, background jobs.
- Main: `desktop_pump` (the boot loop calls it), `desktop_open(name)`, `desktop_close`, `desktop_again`, `desktop_win*`.
- Uses: button_touch, and nearly every drawing service by name through host_call (frame, winedit, icon, taskbar, scroller, wallpaper...). Host: drawing, keys, footers.

### doc (shell/doc.nb, service)
- What: one way for every editor to keep its work: New, the draft, autosave, Save as a module of its own, Open.
- Main: `doc_new`, `doc_due`, `doc_save_as`, `doc_open`, `doc_files`, `doc_free_name`.
- Uses: clock_date. Host: card append/read/rescan, block writes.

### field (shell/field.nb, service)
- What: a line you type into (password, address, command): editing and showing it, for every text box.
- Main: `field_key` (one key), `field_show` (stars when hidden, the cursor), `field_put`.

### filetypes (shell/filetypes.nb, service)
- What: the one table of file types: which extensions are text, JPEG or PNG.
- Main: `filetypes_format(name)`.

### folder (shell/folder.nb, service)
- What: folders: shows the modules whose `group` names the folder; makes, renames, merges folders.
- Main: `folder_paint`, `folder_click`, `folder_merge`, `folder_sync`.
- Uses: host drawing, footers, load source / delete module.

### fonts (shell/fonts.nb, service)
- What: at start, hands every font module's glyphs to the drawing host.
- Main: `fonts_init`.
- Uses: host font define.

### frame (shell/frame.nb, service)
- What: draws the frame of any window (sides, colours, glow, shadow, slices) from its footer.
- Main: `frame_draw`, `frame_body`, `frame_hit`, `frame_span`.
- Uses: host drawing.

### http (shell/http.nb, service)
- What: HTTP for every module: requests out (http and https, wifi or serial relay, redirects, chunked) and the server side's request head.
- Main: `http_begin`, `http_header`, `http_write`, `http_status`, `http_read`, `http_close`, `http_reply`.
- Uses: ip (`ip_state`, `ip_pump`), relay (`https_*`). Host: TCP and TLS.

### icon (shell/icon.nb, service)
- What: draws any module's desktop icon, and the icon grid for home and folders.
- Main: `icon_draw`, `icon_hit`, `icon_grid_cols/x/y`.
- Uses: host drawing.

### ip (shell/ip.nb, service)
- What: the IP network over wifi on the Pi: carries frames between lwIP (in the kernel) and the wifi chip; DHCP.
- Main: `ip_start`, `ip_pump`, `ip_state`, `ip_text`.
- Uses: cyw43 (`wl_send`, `wl_recv`, `wl_state`, `wl_mac`), term_print. Host: net input/output.

### jpeg (shell/jpeg.nb, service)
- What: decodes and draws JPEG photos; the decoder of every `format: jpeg` module.
- Main: `jpeg_paint`, `jpeg_rows` (row by row, for the browser).
- Uses: host block reads, pixel drawing.

### keyboard (shell/keyboard.nb, service)
- What: the on-screen keyboard: draws the keys and says which one a tap is on.
- Main: `keyboard_height`, `keyboard_draw`, `keyboard_hit`.
- Uses: button_draw, host drawing.

### launcher (shell/launcher.nb, service)
- What: draws the module menu (Ctrl-L): panel, rows, selection, tags.
- Main: `launcher_full`, `launcher_row`, `launcher_hit`.
- Uses: button_draw, host drawing.

### list (shell/list.nb, service)
- What: a list with a chosen item: which keys move the choice and which take it, and which item a tap chose.
- Main: `list_key`, `list_tap`.

### meter (shell/meter.nb, service)
- What: rate limits per module a second (pixels, card read/write, network in/out); built, not yet wired in.
- Main: `meter_use`, `meter_ask`, `meter_allow`, `meter_held`.

### pane (shell/pane.nb, service)
- What: lays out and draws pages in the Pane page format; decoder of `format: pane` modules.
- Main: `pane_paint`.
- Uses: host block read, drawing.

### png (shell/png.nb, service)
- What: decodes and draws PNG pictures, streaming; decoder of `format: png` modules; also blended drawing for the boot screen.
- Main: `png_paint`, `png_paint_blend`, `png_rows`, `png_pixel`.
- Uses: host block reads, pixel drawing.

### pointer (shell/pointer.nb, service)
- What: the shape of the mouse pointer (none on touch).
- Main: `pointer_shape`.
- Uses: button_touch. Blocks: `shape`.

### power (shell/power.nb, service)
- What: screen brightness by time since the last touch: dim, then off (the watch's battery).
- Main: `power_level(idle_s)`, `power_next`, `power_hold` (keep the screen on).

### register (shell/register.nb, service)
- What: gives each newly registered module its shared footer parameters.
- Main: `register_module`.
- Uses: cas10 (`defaults_*`).

### relay (shell/relay.nb, service)
- What: the network over the serial line: a relay program on a computer makes the real connection.
- Main: `https_open`, `https_write`, `https_read`, `https_close`.
- Uses: host serial.

### runner (shell/runner.nb, service)
- What: parses and runs `<fn> [args]` lines from the IDE.
- Main: `run_focused_line`.
- Uses: ide (`ide_newline`, `ide_insert_char`), host_call.

### screenfit (shell/screenfit.nb, service)
- What: per screen size, sets other modules' footer keys from a profile (what opens, sizes, icons).
- Main: `screenfit_start`, `screenfit_apply`, `screenfit_module(name)` (for a module that arrives later).
- Blocks: `p410x502` (the watch), `p800x480` (the Pi's screen).

### scroller (shell/scroller.nb, service)
- What: scrolls every window, both ways: offsets, finger drag, wheel, scrollbars.
- Main: `scroller_touch`/`scroller_pan`/`scroller_drop` (finger), `scroller_by`, `scroller_draw`, `scroller_hit`.
- Uses: button_touch, host drawing.

### source (shell/source.nb, service)
- What: shows any module's .nb text with line numbers (`show_source: 1`), with a Back button.
- Main: `source_paint`, `source_back`.
- Uses: button (draw/label/hit), host module lines.

### taskbar (shell/taskbar.nb, service)
- What: draws the bar: NEos badge, a button per window, key hints, status icons, time.
- Main: `taskbar_begin`/`taskbar_button`/`taskbar_end`, `taskbar_hit`.
- Uses: button (draw/hit), clock (by name), host drawing.

### timesync (shell/timesync.nb, service)
- What: the Pi's time and date from the network (a web server's Date line).
- Main: `timesync_background`; answers `host_time_unix`/`host_time_ok` like the watch's port.
- Uses: http (HEAD request).

### wallpaper (shell/wallpaper.nb, service)
- What: draws the desktop background, the empty-desktop hint and the page dots.
- Main: `wallpaper_draw`, `wallpaper_hint`, `wallpaper_dots`.
- Uses: a picture's decoder through host_call, host drawing.

### winedit (shell/winedit.nb, service)
- What: draws any module's window from its footer: text views, button rows, lists, the parameter form, the text editor.
- Main: `winedit_paint`, `winedit_key`, `winedit_click`, `winedit_open`.
- Uses: button, field, list, host drawing and footers.

### wrap (shell/wrap.nb, service)
- What: makes any file a module: text becomes a document, a picture a picture module (bytes as hex); files dropped in DROP.
- Main: `wrap_file(name)`.
- Uses: filetypes, doc_free_name, desktop_open. Host: card list/read/append/delete/rescan.

---

## Devices, firmware, input

### cardtest (shell/cardtest.nb, device)
- What: tries the SD card on the other controller (SDHOST), read only. Terminal: `call card_test`.
- Uses: term_print, host card test.

### cyw43 (shell/cyw43.nb, device)
- What: the Pi's wifi chip: power, firmware, scan and join.
- Main: `wl_start`, `wl_scan`, `wl_join`, `wl_send`/`wl_recv`.
- Uses: sdio (the bus), crypto (WPA2), wifi_say, cyw43455_fw (data). Host: registers.

### cyw43455_fw (shell/cyw43455_fw.nb, firmware)
- What: the Pi 3B+ wifi chip's firmware files, unchanged. No code. Blocks: `firmware`, `clm`, `nvram`.

### sdio (shell/sdio.nb, device)
- What: the SDIO bus on the Pi's EMMC controller, used by the wifi chip.
- Main: `sdio_start`, `sdio_rw8`, `sdio_get`/`sdio_put`.
- Uses: wifi_say. Host: registers, firmware properties.

### wifi (shell/wifi.nb, device)
- What: the wifi window: finds networks, joins one (password typed as stars), remembers it, bar icon.
- Main: `wifi_scan`, `wifi_join`, `wifi_background` (rejoin at boot), `wifi_forget`.
- Uses: cyw43 (`wl_*`) or the watch port, ip, crypto_pmk, field, list, confirm, button_touch, term_print.

### input (genesis/genesis_input.nb, input)
- What: an older keyboard/mouse/gamepad/touch state table (genesis set).
- Main: `key_down`, `mouse_x`, `clicked`, `touch_count`.

---

## Libraries and building blocks

### Libraries made from C by the pipeline (translated, not compiled)

### cjson (shell/cjson.nb, library)
- What: cJSON (C JSON library) translated: validate, pretty, minify, get/set by path, patch, diff, merge.
- Main: `cjson_get`, `cjson_pretty`, `cjson_append`/`cjson_result` (long text).
- Uses: f64, i64, term_print.

### f64 (shell/f64.nb, library)
- What: double-precision numbers in software, as two 32-bit halves: maths, compares, conversions, text.
- Main: `f64_add`/`f64_mul`/`f64_div`..., `f64_hi` (the high half of the last answer).

### i64 (shell/i64.nb, library)
- What: 64-bit whole numbers as two 32-bit halves: add, multiply, divide, shift, compare, text.
- Main: `i64_add`/`i64_mul`/`i64_div_s`..., `i64_hi`.

### js (shell/js.nb, library)
- What: MuJS, a JavaScript (ES5) interpreter, translated from C.
- Main: `js_eval(code, out, max)`, `js_append`/`js_result`, `js_reset`.
- Uses: libm, f64, i64, term_print; host card reads, time.

### libm (shell/libm.nb, library)
- What: C's maths library (musl): pow, exp, log, sin, cos, atan2, ... shared by translated modules.
- Main: `libm_<name>`.
- Uses: f64, i64.

### qr (shell/qr.nb, library)
- What: makes and draws QR codes (Nayuki's generator, translated).
- Main: `qr_make(text)`, `qr_draw(x, y, w, h)`.
- Uses: i64, host drawing.

### cdemo (demo/cdemo.nb, library)
- What: a small C demo library (gcd, isqrt, crc8...) translated by the pipeline.

### dstats (demo/dstats.nb, library)
- What: doubles in C (square root, mean, variance, Simpson's rule) translated; maths through f64/i64.

### exprcalc (demo/exprcalc.nb, library)
- What: an expression calculator in C (parser + bytecode machine) translated; the spreadsheet's formulas.
- Main: `exprcalc_calc(text)`, `exprcalc_calc_error`.

### hash64 (demo/hash64.nb, library)
- What: 64-bit hashes (FNV-1a, xorshift, splitmix) translated; maths through i64.

### jsonfmt (demo/jsonfmt.nb, library)
- What: a JSON pretty-printer with a numbers report, translated with its C library (printf, malloc).
- Main: `jsonfmt_pretty`, `jsonfmt_report`.
- Uses: libm, f64, i64, term_print.

### Genesis set (modules/genesis/, early hand-written NB; file name genesis_X, module name X)

### alloc (genesis/genesis_alloc.nb, library)
- What: a free-list heap allocator. Main: `mem_alloc`, `mem_free`.

### array (genesis/genesis_array.nb, data)
- What: growable arrays in memory. Main: `arr_new`, `arr_push`, `arr_get`.

### bitstream (genesis/genesis_bitstream.nb, data)
- What: reads bits from bytes, lowest bit first (for DEFLATE). Main: `bits_read`, `bits_init`.

### canary (genesis/genesis_canary.nb, library)
- What: plants known patterns in memory and checks them for damage. Main: `cn_place`, `cn_check_all`.

### cortex (genesis/genesis_cortex.nb, library)
- What: runs programs (plans of calls to any function of any module); the decoder of `program_*` modules.
- Main: `cortex_run_file`, `cortex_tick`, `cortex_view`. Uses: detect, host plan running and weights.

### cursor (genesis/genesis_cursor.nb, data)
- What: a text cursor with selection and word jumps. Main: `cur_set`, `cur_select`, `cur_word_left`.

### deflate (genesis/genesis_deflate.nb, data)
- What: unpacks DEFLATE data. Main: `df_inflate`. Uses: bitstream, huffman.

### detect (genesis/genesis_detect.nb, translate)
- What: names a binary format from its first bytes. Main: `detect_format`.

### elfhdr (genesis/genesis_elfhdr.nb, translate)
- What: reads ELF file headers. Main: `elf_parse`, `elf_entry`.

### epoch (genesis/genesis_epoch.nb, library)
- What: date and time from millisecond timestamps. Main: `epoch_year` ... `epoch_sec`.

### fmt (genesis/genesis_fmt.nb, data)
- What: numbers to text. Main: `fmt_int`, `fmt_hex`, `fmt_float`.

### hash (genesis/genesis_hash.nb, data)
- What: FNV-1a string hash and a hash map. Main: `hash_str`, `map_set`, `map_get`.

### huffman (genesis/genesis_huffman.nb, data)
- What: Huffman code tables for DEFLATE. Main: `hf_build`, `hf_decode_sym`. Uses: bitstream.

### json (genesis/genesis_json.nb, data)
- What: a small JSON token parser. Main: `json_parse`, `json_key`, `json_val`.

### math (genesis/genesis_math.nb, math)
- What: sin, cos, sqrt, abs, clamp, lerp. Main: `sin_f`, `abs_i`, `clamp_i`.

### memcpy (genesis/genesis_memcpy.nb, data)
- What: copy, fill, move, compare memory. Main: `mcpy`, `mset`, `mcmp`.

### opcode (genesis/genesis_opcode.nb, library)
- What: the Opcode language compiler: Opcode source in, NB text out (used by the IDE).
- Main: `oc_compile`, `oc_output`, `oc_errmsg`. Blocks: `runtime`.

### regex (genesis/genesis_regex.nb, data)
- What: simple byte pattern matching. Main: `rx_match`, `rx_find`.

### rng (genesis/genesis_rng.nb, math)
- What: random numbers (xorshift128+) with separate streams. Main: `rng_next`, `rng_range`.

### scroll (genesis/genesis_scroll.nb, ui)
- What: an older scrollable region with inertia (the scroller service does scrolling now). Main: `scr_scroll`, `scr_drag`.

### sort (genesis/genesis_sort.nb, data)
- What: insertion sort on numbers in memory. Main: `sort_asc`, `sort_desc`.

### string (genesis/genesis_string.nb, data)
- What: string length, memset, atoi. Main: `str_len`, `atoi`.

### text (genesis/genesis_text.nb, data)
- What: a gap-buffer text store for an editor. Main: `txt_insert`, `txt_delete`, `txt_line`.

### timer (genesis/genesis_timer.nb, library)
- What: frame timing. Main: `dt`, `now`, `frame`.

### wasmhdr (genesis/genesis_wasmhdr.nb, translate)
- What: reads WebAssembly binary headers and sections. Main: `wasm_parse`, `wasm_find_section`.

### watchdog (genesis/genesis_watchdog.nb, library)
- What: timeouts for ticking tasks. Main: `wd_set`, `wd_pet`, `wd_check`.

### zlib (genesis/genesis_zlib.nb, data)
- What: unpacks a zlib stream (header, DEFLATE, checksum). Main: `zlib_inflate`. Uses: bitstream, deflate.

---

## Documents and texts

### agentinfo (shell/agentinfo.nb, data)
- What: the brief the agent reads first (`agent info`). No code. Blocks: `brief`, `notes1` (written by tools/agent_notes.py).

### guide (shell/guide.nb, data)
- What: the agent's guide to NEos by topic, with an index; read with `read guide LINE`. No code.

### pane_welcome (demo/pane_welcome.nb, document)
- What: a welcome page in the Pane format; drawn by pane. Blocks: `page`.

### sdk (shell/sdk.nb, document)
- What: how to make a NEos app: the shared modules, their calls and settings, the clamps. Written by tools/sdk.py; do not edit by hand.

---

## Pictures, fonts, frame slices

These have no code: the data is in a block, and the header names the module that draws it (`decoder`).

**Pictures** (PNG bytes as hex in block `image`, drawn by png):

| module | path | what |
|---|---|---|
| angel | demo/angel.nb | wallpaper picture: a golden many-eyed angel in clouds |
| testpic | demo/testpic.nb | 64x48 test picture: gradient, shapes, every PNG filter |
| tinypic | demo/tinypic.nb | 32x32: a red N on dark blue |
| pic_cut | tests/pic_cut.nb | test: a PNG cut short (must fail cleanly) |
| pic_damaged | tests/pic_damaged.nb | test: a changed byte in the data |
| pic_deep | tests/pic_deep.nb | test: RGB, 16 bits a channel |
| pic_grey | tests/pic_grey.nb | test: 8-bit grey |
| pic_grey2 | tests/pic_grey2.nb | test: 2-bit grey, one level transparent |
| pic_greya | tests/pic_greya.nb | test: grey + alpha |
| pic_laced | tests/pic_laced.nb | test: interlaced (Adam7) |
| pic_notpng | tests/pic_notpng.nb | test: not a PNG at all |
| pic_pal1 | tests/pic_pal1.nb | test: 1-bit palette, 19 wide |
| pic_pal4 | tests/pic_pal4.nb | test: 4-bit palette with transparency |
| pic_pal8 | tests/pic_pal8.nb | test: 8-bit palette |
| pic_rgb | tests/pic_rgb.nb | test: RGB, fixed Huffman codes |
| pic_rgba | tests/pic_rgba.nb | test: RGBA in three chunks |
| pic_rgbkey | tests/pic_rgbkey.nb | test: RGB, one colour transparent |
| pic_stored | tests/pic_stored.nb | test: stored (unpacked) DEFLATE blocks |

**Fonts** (8x16 glyphs, space to ~, in block `glyphs`; handed to the drawing host by fonts):
font_regular (DejaVu Sans Mono), font_oblique, font_boldobl (bold oblique), font_sans (DejaVu Sans), font_serif (DejaVu Serif); all in `shell/`.

**Frame slices** (a small picture repeated along every side of a window whose footer says `frame_slice: NAME`; drawn by frame, edited in paint; blocks `picture`, `palette`; folder `frames`):
slice_beads (round beads), slice_gold (gold bevel with beads), slice_neon (neon tube glow), slice_rope (twisted rope); all in `shell/`.

---

## Programs and demo

### program_math, program_text, program_time (demo/, program)
- What: programs run by cortex: steps in block `program`, one call per line. Open one, press r or Enter to run.
  program_math: whole-number maths with two deliberate mistakes; program_text: text arguments and a note written into its own file; program_time: the clock taken apart, the module count, a kept weight.

### gfx_demo (demo/gfx_demo.nb, demo)
- What: the first bare-metal graphics check: a blue background, a red rectangle, circles and pixels.
- Uses: host drawing only.

---

## Watch faces

Opcode programs shipped with their compiled NB (no compiler needed on the watch); they draw themselves and take the time from clock (`clock_daysec`, `clock_day`). A sideways swipe changes face.

### face_analog (shell/face_analog.nb, face)
- What: hour, minute and second hands, the date at three o'clock. Main: `face_analog_tick`.

### face_digital (shell/face_digital.nb, face)
- What: the time in big digits, seconds and date under them. Main: `face_digital_tick`.

### face_rings (shell/face_rings.nb, face)
- What: rings of dots fill with the minutes and hours, the time in the middle. Main: `face_rings_tick`.

---

## Opcode examples

All in `examples/`, category example, folder `examples`. Each is an Opcode program (block `source`) shipped with
the NB the compiler made from it; the IDE's examples tab opens the text. Exports `NAME_init`, `NAME_tick`
(draws a frame), `NAME_handle_key`, `NAME_set_size`. Uses host drawing, time, the pointer; some keys held and beeps.

| module | what |
|---|---|
| example_adventure | DnD-style text adventure |
| example_analog_clock | analog clock (sin/cos, frame timing) |
| example_asteroids | Asteroids arcade game |
| example_bitflag | bit flags: bitwise operations shown |
| example_boids | flocking birds simulation |
| example_bouncing | bouncing balls |
| example_calculator | calculator: type numbers and + - * /, Enter |
| example_drawing | draw with the mouse |
| example_dungeon | dungeon crawler: textured walls, water, a wand |
| example_fireworks | fireworks |
| example_fractal_tree | fractal tree swaying in wind |
| example_game_of_life | Conway's Game of Life: click cells, space pauses |
| example_gems | gems: triangles, ovals, shapes |
| example_lava_lamp | lava lamp |
| example_matrix_rain | "digital rain" effect |
| example_nbody | 48 bodies pulling on each other by gravity |
| example_particle_sim | particles (structs and arrays) |
| example_pie_chart | pie chart |
| example_planet | rotating sphere |
| example_platformer | platform game: arrows move, up jumps |
| example_pong | Pong against the computer |
| example_rainbow | rainbow colour bands |
| example_raycaster | Wolfenstein-style 3D maze |
| example_sequencer | music sequencer: click the grid, space plays |
| example_snake | Snake: arrows move, eat, grow |
| example_space_invaders | Space Invaders |
| example_spaceship | spaceship (sprites, triangles) |
| example_starfield | starfield warp |
| example_strdemo | text functions: compare, length, substring |

---

## Tests

All in `tests/`, category test. Run by `make check` (and the native-code tests), never opened by a person.

**Module checks** (call another module and return a known number when it works):

| module | checks | answer when right |
|---|---|---|
| bitstream_test | bitstream | `bits_run_test` = 42118 |
| deflate_test | deflate (each block kind) | `df_run_test` = 1111 |
| huffman_test | huffman | `hf_run_test` = 1023 |
| zlib_test | zlib (and a bad checksum refused) | `zlib_run_test` = 1 |
| memgrow | memory size and growth | `probe` |
| watchhello | the first module on the watch: calls math (`abs_i`, `clamp_i`) through the kernel | `watchhello_run` = 10 or 20 |

**Runtime test programs** (small C functions translated to NB; check the interpreter and native code give the same answer):
test_4args (`spread`, four arguments), test_bigimm (big constants), test_chain (`inc`/`dbl`/`chain` calls),
test_cmp (compares), test_conv (int/float conversion), test_deeprec (deep recursion), test_deepspill (many values held),
test_divmod (divide and remainder), test_earlyret (early return), test_fcall (float calls), test_fchain (float call chain),
test_fcmp (float compares), test_fib (Fibonacci), test_flit (float constants), test_float (float add),
test_floop (float loop), test_for (for loop: power), test_frange (float range), test_if (if: max), test_loop (loop: sum),
test_manylocal (many locals), test_mixed (int and float mixed), test_multi (several exports), test_mutual (mutual recursion: even/odd),
test_nan (NaN), test_neg (negation), test_nested (nested loops), test_overflow (overflow wraps), test_recur (factorial),
test_rtrip (round trip), test_shift (shifts).

The PNG test pictures (pic_*) are listed under [Pictures](#pictures-fonts-frame-slices).

---

## Stubs (plans)

A stub is a plan written as a module: its window is the plan's text (`read NAME` in the terminal), and the To Do list
(todo) shows its footer `stub` line. All in `shell/`.

- **agentdomain**: the agent in a domain of its own, so outside text cannot use the whole system.
- **android**: a third port, NEos on Android, talking to the watch and the Pi.
- **appcards**: open windows as cards tiled over each other, like a phone's recent apps.
- **appgroup**: the files an app makes go into that app's folder by themselves.
- **bluetooth**: Bluetooth on the watch: text from the phone into any text box.
- **bootspeed**: a faster boot: where the time goes; quicker card reading and update merge.
- **cas10split**: a footer in two parts: the shared keys and the app's own.
- **clocksync**: the clock asks a time server once wifi is up (date, time, time zone).
- **conntemp**: one temporary module per network connection, its own domain, gone when it closes.
- **domainroll**: domain lifetimes: fresh numbers, never reused, wiped when they leave.
- **drawbatch**: games make many draw calls a second: batch them or adjust the clamp.
- **drivers**: drivers as modules; the kernel keeps only booting and loading.
- **filesort**: grouping and sorting modules with labels specific enough to find anything.
- **fit**: the layout tuned for the two screens NEos runs on.
- **flatstore**: the card as a flat space of modules by name; FAT kept for boot and exchange.
- **flipper**: a programmable pocket tool: the ESP32 board with the IDE, apps in NB.
- **forgeexport**: the IDE keeps a program's source; export a module from the Pi, import elsewhere.
- **forgelist**: the IDE's compiler takes callable functions from the kernel's list, not a fixed table.
- **frameslice**: window frames from a repeated slice, and text filling a many-sided window.
- **gguf**: a small language model runner in NB, loading a quantized model from the card.
- **hardening**: security: readable modules, signed text, memory walls, smaller C, owned connections.
- **hwgrant**: hardware access granted by the kernel, not by a line in the module.
- **iconsize**: one icon size setting in the icon module; the grid follows.
- **instances**: every NEos different under its text: names, rights, a seal.
- **iot**: a fork of NEos for small IoT machines (ESP32), later.
- **kernelout**: move the C out of the kernel into modules, one tested piece at a time.
- **keycheck**: every footer key checked to work on every device.
- **keypad**: 4x4 membrane keypads on I2C as keys.
- **limits**: the default maxima (calls a second, call depth, memory, functions, drawing), measured.
- **livewall**: a moving wallpaper: a looping picture or a live program.
- **motion**: the watch's motion sensor: steps, raise to wake.
- **nbdata**: a `data` line in NB: starting memory written in the text, placed at load.
- **netfilter**: only expected packets reach the network code; no answer to ping.
- **network**: a window with connection status and addresses.
- **pipefast**: faster 64-bit maths in translated C: fewer kernel calls per operation.
- **prove**: CBMC proofs of the small C that protections rest on (`make prove`).
- **qrcode**: reading QR codes in NEos (and showing them).
- **quiet**: the quietest machine: user driven only, least RAM and background work.
- **ramload**: only what runs is in RAM: load on first call, unload when idle.
- **recovery**: the whole system saved encrypted anywhere and restored as it was.
- **rings**: a tiny kernel at EL1, every module at EL0 in its own domain.
- **roadmap**: what a real-ish OS still needs, grouped, in a suggested order.
- **rollback**: keep every module's small changes so the system can be undone or reset.
- **sheetsize**: the spreadsheet window opens big enough for its whole grid.
- **statusicons**: the bar's status icons (wifi, battery, Bluetooth) drawn from each module's footer.
- **swapcard**: the card stands in for RAM when memory runs low.
- **trash**: deleted modules go to a trash can until it is emptied.
- **volume**: volume and a test tone.
- **watch**: NEos on the Waveshare ESP32-S3 watch: which modules it keeps.
- **watchsd**: the watch's SD card and IDE examples problem (examples fixed; the card now says why).
- **watchui**: sizes and gestures for the watch's small curved screen, from published guidelines and studies.
- **webvideo**: what a page's video becomes in the browser, and how it could play later.
- **wifirefresh**: a Refresh button on the wifi window (done by [ Look again ]).
- **wifisave**: wifi remembers joined networks and rejoins at boot (done in wifi).
