# Function census

A count of every function NEos has, and a note on what can be made with them.
Taken 2026-11-23 from the `modules/` tree (220 `.nb` files) and the kernel's
host functions (`host/*.c`, `shell/shell_host.c`).

## Totals

| | count |
|---|---|
| module files | 221 |
| exported module functions | 1,232 |
| host (kernel) functions | 147 |
| host functions that are **stubs** (return 0, do nothing yet) | 45 |

Module functions by category:

| category | modules | functions | what it is |
|---|---|---|---|
| library | 58 | 502 | OS building blocks: processes, scheduling, IPC, files, security, game parts |
| data | 33 | 265 | data structures, parsers, codecs (deflate, zlib, json, utf8) |
| translate | 28 | 137 | binary readers and translators: ELF, PE, DEX, JVM class, WASM, ARM64, x86 → NB |
| service | 16 | 78 | the desktop and its parts (frame, icon, scroller, winedit, png, source) |
| math | 8 | 72 | vectors, matrices, trig, colour, easing, random numbers |
| system | 15 | 54 | the system windows (files, inspect, guard, ide, terminal, settings, ...) |
| ml | 4 | 28 | tensors, loss, gradients, training loop |
| ui | 3 | 26 | menus, modal dialogs, scroll regions |
| device | 2 | 21 | generic I/O channels, serial byte stream |
| input | 1 | 20 | keyboard, mouse, gamepad axis state |
| network | 2 | 18 | fetch, WebSocket client |
| app | 5 | 9 | calc, notes, paint, repl, bargraph |
| demo | 1 | 2 | gfx_demo |
| example | 29 | 0 | Opcode examples (their functions are made when RUN) |
| stub | 6 | 0 | to-do placeholders (iot, keypad, flipper, fit, network, volume) |
| font / picture / program | 10 | 0 | data only: font faces, PNGs, cortex programs |

## Host functions — what the kernel really gives

What a module can reach outside itself. Everything else is built on these.

**Working (102):**

- **Drawing (35)** — `host_draw_*`: rect, rects (batched), rrect, rect_stroke, circle,
  circle_stroke, line, tri, poly via clip_poly, pixel, pixels (blit), fill, stroke,
  stroke_color, hsl, alpha, clear, clip, limit, origin, camera, text, str, textnum,
  text_scale, font, font_define, face, width, height, present.
- **Input and time (8)** — `host_key_poll`, `host_key_held`, `host_pointer`,
  `host_pointer_event`, `host_input_stat`, `host_screen_stat`, `host_time_ms`.
- **Own file / persistence** — `host_data_read/write` (a module's data block),
  `host_cas10_*` (12: get, set, put, num, str, val, key, has, count, default),
  `host_cas9_get`, `host_persist_*` (11: save, load, list, delete, events).
- **Kernel registry (12)** — `host_kmod_*`, `host_kfn_*` (list every module and
  function and its parameters), `host_kstat*` (call counts, time, faults),
  `host_caller`, `host_clamp_set/allow`.
- **Calling (4)** — `host_call`, `host_call_ok`, `host_post`, `host_providers`:
  call any function by name, check it exists, find who provides it.
- **Modules as files** — `host_load_source` (make a module from text),
  `host_run_source` (temporary module), `host_load_last`, `host_mod_unload`,
  `host_mod_lines/line` (read any module's .nb text), `host_on_change`,
  `host_dirty_seq`.
- **Plans** — `host_plan_run/step/result`, `host_hash_name`, `host_weight_get/set`,
  `host_module_count`: what the cortex runs programs with.
- **Machine** — `host_mem_request/reset`, `host_mem_copy`, `host_power`
  (restart/off), `host_hw_watchdog`, `host_usb_device`, `host_card_stat`.
- **Sound (3)** — `host_audio_beep/tone/stop` (the Pi's PWM audio).
- **Clipboard (4)** — `host_clip_read/write/len/clear`.
- **Log (3)** — `host_print`, `host_print_str`, `host_printnum`.

**Stubs (45)** — these exist so modules load, but do nothing on the Pi yet:

| group | functions | modules that wait on them |
|---|---|---|
| network | `host_net_open/send/recv/close/status`, `host_fetch*` (6) | net, fetch, network |
| serial | `host_ser_open/tx/rx/avail/close` | serial |
| synth | `host_snd_note/off/master`, `host_sound` | sound |
| windows | `host_win_open/close/focus/move/resize/title/count` | win |
| gfx batch | `host_gfx`, `host_gfx_flush`, `host_gfx_load_sheet` | gfx |
| gpu | `host_gpu_*` (6) | gpu |
| workers | `host_worker_*` (4) | worker |

These are left over from the browser version, where JavaScript gave them.

## What can be made — today

These need only working functions. Each line names the modules that do the work.

**Games**
- 2D action and arcade: `input` + `vec` + `phys` + `spatial` (broad phase) +
  `anim` + `camera` + `tween` + `rng`, drawn with `host_draw_rects` / `host_draw_pixels`.
  The examples asteroids, pong, snake, platformer and space_invaders already work this way.
- Tile and grid games (roguelike, puzzle, sokoban, minesweeper): `grid` + `graph`
  (BFS paths) + `heap` (A*) + `bitmap` + `scene` + `state` (game states).
- Pseudo-3D: raycaster and dungeon show it works natively at ~12 fps;
  `trig` (lookup) + `matrix` + `host_draw_tri` / `host_draw_face`.
- Entity-heavy games: `ecs` + `pool` + `spatial`.
- Saved games and high scores: the module's own data block (`host_data_write`) or `persist`.

**Tools and apps**
- Text editor and code tools: `text` (gap buffer) + `cursor` + `rich` (styled
  spans) + `regex` + `utf8` + `clip`. winedit, ide and notes already use parts of this.
- Spreadsheet or database: `table` + `fmt` + `sort` + `json` / `ini` + `hash`.
- Paint program and icon editor: `bitmap` (blit, flip) + `color` (hsl, blend) +
  `host_draw_pixels`; save to the data block. (The planned icon editor fits here.)
- Image viewer: `png` + `zlib` + `deflate` + `huffman` already decode PNGs.
- Charts and dashboards: `bargraph` style + `host_kstat_*` — e.g. live CPU/call
  graph per module.
- Music: `seq` (16x8 step grid) + `mixer` state + `host_audio_tone` for single
  notes. A drum machine or tracker is possible, one voice at a time.
- Calendar, alarms, timers: `epoch` (date from ms) + `cron` + `host_time_ms`.
- File manager and archive tools: `treefs` / `fsys` + `path` + `deflate`
  (zip reading) + `checksum` (CRC32).

**System and learning**
- Automation: `cortex` runs plans that call any function in any module —
  macros, scripted tests, scheduled jobs (`cron`).
- Module inspectors and debuggers: `host_kfn_*`, `host_mod_line`, `host_kstat`,
  `tombstone`, `fence`, `canary` — profilers, call tracers, memory viewers.
- Security tools: `acl` + `cap` + `quota` + `host_clamp_*` + `host_caller`.
- Binary explorer: `detect` + `elfhdr`/`pehdr`/`dexhdr`/`wasmhdr` + `armop`/`x86op`
  decoders — a disassembler or a "what is this file" viewer.
- Translators into modules: `wasmnb`, `jvmnb`, `dalvnb`, `armnb`, `x86nb` emit NB
  text; `host_load_source` turns it into a running module. Small programs only
  (the shims are stubs of libc, Win32, POSIX, Android).
- Small neural nets: `tensor` + `loss` + `grad` + `train` — e.g. a digit
  recogniser trained on a drawn 8x8 grid from the paint pad, or learning
  weights for `host_weight_set`.
- Teaching: the forge (ide) + 29 examples + `source` / inspect showing any
  module's code.

## What needs a stub filled first

| want | fill | gives |
|---|---|---|
| network apps (chat, MQTT dashboards, web fetch, clock sync) | `host_net_*`, `host_fetch*` | `net`, `fetch`, `http`, `mqtt`, `websock` already hold the protocol state |
| ESP32 link / keypads over UART | `host_ser_*` | `serial` is ready; the iot, keypad and flipper to-dos start here |
| polyphonic music | `host_snd_*` | `sound`, `mixer`, `seq` are ready |
| programs opening their own windows | `host_win_*` | `win` module; desktop could provide these by name instead of the kernel |
| background compute | `host_worker_*` | `worker`, `task`; could map onto the Pi's spare cores |
| GPU compute | `host_gpu_*` | the VideoCore is not reachable this way; likely stays a stub |

## Overlaps worth cleaning

Pairs that do the same job; one of each could go, or one could call the other:

- `rand` and `rng`; `math` (sin_f) and `trig` (table); `memcpy` and `string` (memset).
- `io`, `event` and `msgbus` (three queues); `fs`, `fsys` and `treefs` (three file systems,
  none on the SD card — the real files are the modules).
- `canary` library and `sys_canary`; `watchdog` library and `sys_watchdog`;
  `clip` library and `host_clip_*`.
- `proc`, `sched`, `signal`, `pipe`, `lock` model processes the kernel does not have
  (the kernel is a trampoline: modules are not processes). They are useful as a
  teaching OS or for simulation, not as the real scheduler.
- `persist` still says "IndexedDB" — on the Pi it is `host_persist_*` on the card.

## Every module function

### library

- **acl** — access control lists per resource. `acl_init(0)`, `acl_grant(3)`, `acl_revoke(2)`, `acl_check(3)`, `acl_count(0)`, `acl_clear(0)`
- **alloc** — free-list heap allocator. `mem_init(0)`, `mem_alloc(1)`, `mem_free(1)`
- **anim** — sprite animation frame sequences. `anim_init(0)`, `anim_new(1)`, `anim_add(2)`, `anim_tick(2)`, `anim_frame(1)`, `anim_play(1)`, `anim_stop(1)`, `anim_loop(2)`, `anim_done(1)`, `anim_reset(0)`, `anim_count(0)`
- **camera** — viewport camera with follow zoom bounds. `cam_init(0)`, `cam_set(2)`, `cam_x(0)`, `cam_y(0)`, `cam_zoom(1)`, `cam_follow(3)`, `cam_bounds(4)`, `cam_update(1)`, `cam_reset(0)`
- **canary** — stack heap corruption detector with known patterns. `cn_init(0)`, `cn_place(1)`, `cn_check(1)`, `cn_check_all(1)`, `cn_count(0)`, `cn_violations(0)`, `cn_clear(0)`
- **canvas** — per-process virtual framebuffer for window isolation. `cvs_init(0)`, `cvs_new(2)`, `cvs_pixel(7)`, `cvs_clear(5)`, `cvs_width(1)`, `cvs_height(1)`, `cvs_read(3)`, `cvs_blit(2)`, `cvs_reset(0)`, `cvs_count(0)`
- **cap** — capability tokens for permission enforcement. `cap_init(0)`, `cap_grant(2)`, `cap_revoke(2)`, `cap_check(2)`, `cap_list(1)`, `cap_reset(0)`, `cap_count(0)`
- **clip** — clipboard read write via byte buffer. `clip_init(0)`, `clip_push(1)`, `clip_copy(0)`, `clip_paste(0)`, `clip_len(0)`, `clip_read(1)`, `clip_clear(0)`
- **compat** — version negotiation and signature checking. `compat_init(0)`, `compat_register(3)`, `compat_check(2)`, `compat_version(1)`, `compat_count(0)`, `compat_name(1)`, `compat_ver(1)`, `compat_clear(0)`
- **cortex** — controller: runs programs (plans of calls to any function of any module). `cortex_init(0)`, `cortex_run_file(2)`, `cortex_tick(0)`, `cortex_status(0)`, `cortex_run(1)`, `cortex_view(1)`, `cortex_key(2)`
- **cron** — timed job scheduler with intervals and one-shots. `cron_init(0)`, `cron_after(1)`, `cron_every(1)`, `cron_tick(1)`, `cron_cancel(1)`, `cron_fired(0)`, `cron_active(0)`, `cron_reset(0)`, `cron_count(0)`
- **debug** — memory inspection utilities. `dbg_fill(3)`, `dbg_checksum(2)`
- **dns** — name resolution service registry. `dns_init(0)`, `dns_register(2)`, `dns_lookup(1)`, `dns_count(0)`, `dns_name(1)`, `dns_value(1)`, `dns_clear(0)`
- **ecs** — entity component system. `ecs_init(0)`, `ecs_reset(0)`, `ecs_create(0)`, `ecs_destroy(1)`, `ecs_add(4)`, `ecs_get(3)`, `ecs_set(4)`, `ecs_has(2)`, `ecs_each(1)`, `ecs_at(1)`, `ecs_count(0)`
- **env** — key-value environment variables. `env_init(0)`, `env_set(2)`, `env_get(1)`, `env_has(1)`, `env_del(1)`, `env_count(0)`, `env_clear(0)`
- **epoch** — date time from millisecond timestamps. `epoch_from_ms(1)`, `epoch_sec(1)`, `epoch_min(1)`, `epoch_hour(1)`, `epoch_dow(1)`, `epoch_day(1)`, `epoch_month(1)`, `epoch_year(1)`
- **event** — typed event queue with fields. `ev_init(0)`, `ev_push(4)`, `ev_poll(0)`, `ev_type(0)`, `ev_a(0)`, `ev_b(0)`, `ev_c(0)`, `ev_consume(0)`, `ev_count(0)`, `ev_clear(0)`, `ev_reset(0)`
- **fence** — memory bounds checking and diagnostics. `fence_init(0)`, `fence_add(2)`, `fence_check(2)`, `fence_log(0)`, `fence_count(0)`, `fence_addr(1)`, `fence_size(1)`, `fence_clear(0)`
- **font** — bitmap font atlas with glyph metrics. `font_init(0)`, `font_set_glyph(2)`, `font_glyph_w(0)`, `font_glyph_h(0)`, `font_char_w(0)`, `font_draw_char(4)`, `font_draw_str(4)`, `font_reset(0)`
- **fs** — virtual block filesystem. `fs_init(0)`, `fs_open(2)`, `fs_write_byte(2)`, `fs_read_byte(1)`, `fs_seek(2)`, `fs_size(1)`, `fs_close(1)`, `fs_count(0)`
- **fsys** — named virtual filesystem with directories. `vfs_init(0)`, `vfs_create(2)`, `vfs_open(1)`, `vfs_write(2)`, `vfs_read(2)`, `vfs_size(1)`, `vfs_delete(1)`, `vfs_exists(1)`, `vfs_count(0)`, `vfs_reset(0)`
- **gfx** — batched draw — sprites tiles layers scroll. `gfx_init(0)`, `gfx_clear(0)`, `gfx_color(3)`, `gfx_sprite(7)`, `gfx_tile(6)`, `gfx_rect(4)`, `gfx_circle(3)`, `gfx_line(4)`, `gfx_layer(1)`, `gfx_scroll(2)`, `gfx_count(0)`, `gfx_flush(0)`
- **gpu** — WebGPU compute dispatch. `gpu_init(0)`, `gpu_available(0)`, `gpu_status(0)`, `gpu_set_status(1)`, `gpu_upload(2)`, `gpu_dispatch(2)`, `gpu_download(2)`, `gpu_shader(2)`
- **http** — HTTP request builder with method headers body status. `http_init(0)`, `http_new(0)`, `http_method(2)`, `http_header(3)`, `http_body(3)`, `http_status(1)`, `http_send(1)`, `http_count(0)`, `http_reset(0)`
- **io** — event ring buffer. `io_init(0)`, `io_push(5)`, `io_poll(0)`, `io_next(0)`, `io_count(0)`, `io_flush(0)`
- **layout** — box model layout engine. `lay_init(0)`, `lay_box(2)`, `lay_set(3)`, `lay_get(2)`, `lay_calc(1)`, `lay_x(1)`, `lay_y(1)`, `lay_w(1)`, `lay_h(1)`, `lay_reset(0)`, `lay_count(0)`
- **lock** — mutex and semaphore synchronization. `lock_init(0)`, `mtx_new(0)`, `mtx_lock(2)`, `mtx_unlock(1)`, `mtx_trylock(2)`, `mtx_owner(1)`, `sem_new(2)`, `sem_wait(1)`, `sem_post(1)`, `sem_val(1)`, `lock_reset(0)`, `lock_count(0)`
- **log** — structured logging with levels and ring buffer. `log_init(0)`, `log_write(3)`, `log_read(2)`, `log_count(0)`, `log_level(1)`, `log_clear(0)`, `log_reset(0)`
- **mixer** — multi-channel audio mixer state. `mix_init(0)`, `mix_new(2)`, `mix_vol(2)`, `mix_pan(2)`, `mix_mute(2)`, `mix_solo(1)`, `mix_get_vol(1)`, `mix_get_pan(1)`, `mix_active(1)`, `mix_reset(0)`, `mix_count(0)`
- **mqtt** — MQTT pub/sub protocol state machine. `mq_init(0)`, `mq_connect(1)`, `mq_subscribe(2)`, `mq_publish(2)`, `mq_poll(0)`, `mq_topic(1)`, `mq_payload(1)`, `mq_state(1)`, `mq_disconnect(1)`, `mq_reset(0)`, `mq_count(0)`
- **msgbus** — publish subscribe message bus. `msg_init(0)`, `msg_pub(2)`, `msg_sub(1)`, `msg_poll(1)`, `msg_read(1)`, `msg_unsub(1)`, `msg_clear(1)`, `msg_count(1)`
- **opcode** — Opcode language compiler - turns Opcode source into NB text. `oc_init(0)`, `oc_input(0)`, `oc_inmax(0)`, `oc_compile(2)`, `oc_output(0)`, `oc_outlen(0)`, `oc_error(0)`, `oc_errmsg(0)`
- **overflow** — checked integer arithmetic with overflow detection. `ov_init(0)`, `ov_add(2)`, `ov_sub(2)`, `ov_mul(2)`, `ov_flag(0)`, `ov_clear(0)`, `ov_abs_diff(2)`, `ov_clamp_add(4)`, `ov_clamp_mul(4)`
- **peer** — WebRTC peer connection state machine. `peer_init(0)`, `peer_new(0)`, `peer_offer(1)`, `peer_answer(1)`, `peer_ice(2)`, `peer_send(2)`, `peer_recv(1)`, `peer_state(1)`, `peer_close(1)`, `peer_count(0)`, `peer_reset(0)`
- **persist** — save restore state via IndexedDB. `persist_save(2)`, `persist_load(1)`, `persist_list(0)`, `persist_delete(1)`
- **phys** — collision detection AABB and circle. `phys_init(0)`, `phys_reset(0)`, `phys_gravity(1)`, `phys_aabb(5)`, `phys_circle(4)`, `phys_check(2)`, `phys_overlap(1)`, `phys_hit(1)`, `phys_count(0)`
- **pipe** — byte stream IPC between processes. `pipe_init(0)`, `pipe_open(0)`, `pipe_write(2)`, `pipe_read(1)`, `pipe_avail(1)`, `pipe_close(1)`, `pipe_reset(0)`, `pipe_count(0)`
- **proc** — process management. `proc_init(0)`, `proc_count(0)`, `proc_status(1)`, `proc_pid(0)`, `proc_register(3)`, `proc_set_state(2)`, `proc_set_active(1)`
- **quota** — resource limits per process. `qt_init(0)`, `qt_set(3)`, `qt_use(3)`, `qt_check(2)`, `qt_remaining(2)`, `qt_used(2)`, `qt_limit(2)`, `qt_reset(0)`, `qt_count(0)`
- **retry** — fault-tolerant call state with retry and backoff. `rt_init(0)`, `rt_new(2)`, `rt_attempt(1)`, `rt_success(1)`, `rt_fail(1)`, `rt_should_retry(1)`, `rt_attempts(1)`, `rt_state(1)`, `rt_delay(1)`, `rt_reset(0)`, `rt_count(0)`
- **scene** — scene/state management. `scene_init(0)`, `scene_set(1)`, `scene_get(0)`, `scene_prev(0)`, `scene_timer(0)`, `scene_count(0)`
- **sched** — round-robin scheduler with priority levels. `sched_init(0)`, `sched_add(2)`, `sched_remove(1)`, `sched_next(0)`, `sched_pri(2)`, `sched_pause(1)`, `sched_resume(1)`, `sched_count(0)`, `sched_active(0)`, `sched_reset(0)`
- **seq** — step sequencer grid 16 steps x 8 tracks. `seq_init(0)`, `seq_set(3)`, `seq_get(2)`, `seq_step(0)`, `seq_tick(1)`, `seq_pos(0)`, `seq_tempo(1)`, `seq_len(1)`, `seq_clear(0)`, `seq_reset(0)`, `seq_count(0)`
- **shell** — shell state variables history and pipe buffer. `sh_init(0)`, `sh_set(2)`, `sh_get(1)`, `sh_has(1)`, `sh_hist_push(1)`, `sh_hist_get(1)`, `sh_hist_len(0)`, `sh_pipe_in(1)`, `sh_pipe_out(1)`, `sh_pipe_len(0)`, `sh_pipe_clear(0)`, `sh_reset(0)`, `sh_count(0)`
- **signal** — process signals kill pause resume user-defined. `sig_init(0)`, `sig_send(2)`, `sig_poll(2)`, `sig_clear(2)`, `sig_mask(2)`, `sig_unmask(2)`, `sig_pending(1)`, `sig_reset(0)`
- **sound** — note sequencer with tempo and volume. `snd_init(0)`, `snd_tempo(1)`, `snd_vol(1)`, `snd_note(3)`, `snd_seq_add(2)`, `snd_seq_play(0)`, `snd_seq_clear(0)`, `snd_seq_len(0)`
- **spatial** — spatial hash grid for broad-phase collision. `sp_init(0)`, `sp_clear(0)`, `sp_insert(3)`, `sp_query(3)`, `sp_at(1)`, `sp_count(0)`, `sp_cell_size(1)`
- **state** — finite state machine with transitions. `fsm_init(0)`, `fsm_new(1)`, `fsm_trans(3)`, `fsm_go(2)`, `fsm_cur(1)`, `fsm_prev(1)`, `fsm_ticks(1)`, `fsm_check(2)`, `fsm_reset(0)`, `fsm_count(0)`
- **task** — cooperative coroutine-style task scheduler. `task_init(0)`, `task_new(1)`, `task_yield(2)`, `task_resume(1)`, `task_done(1)`, `task_kill(1)`, `task_active(0)`, `task_state(1)`, `task_data(3)`, `task_reset(0)`, `task_count(0)`
- **theme** — centralized color font spacing tokens. `thm_init(0)`, `thm_set(2)`, `thm_get(1)`, `thm_bg(0)`, `thm_fg(0)`, `thm_accent(0)`, `thm_font(0)`, `thm_pad(0)`, `thm_preset(1)`, `thm_count(0)`, `thm_reset(0)`
- **timer** — frame timing dt now. `timer_init(0)`, `timer_update(2)`, `dt(0)`, `now(0)`, `frame(0)`
- **tombstone** — crash dump recorder. `ts_init(0)`, `ts_record(4)`, `ts_count(0)`, `ts_pid(1)`, `ts_code(1)`, `ts_val(1)`, `ts_time(1)`, `ts_clear(0)`
- **treefs** — tree filesystem with directories and metadata. `tfs_init(0)`, `tfs_mkdir(2)`, `tfs_touch(2)`, `tfs_write(2)`, `tfs_read(2)`, `tfs_size(1)`, `tfs_delete(1)`, `tfs_isdir(1)`, `tfs_parent(1)`, `tfs_child(2)`, `tfs_children(1)`, `tfs_exists(2)`, `tfs_count(0)`, `tfs_reset(0)`
- **ui** — buttons labels panels with hit testing. `ui_init(0)`, `ui_reset(0)`, `ui_btn(4)`, `ui_label(3)`, `ui_panel(4)`, `ui_check(2)`, `ui_clicked(1)`, `ui_hot(1)`, `ui_count(0)`
- **watchdog** — timeout guardian for process ticks. `wd_init(0)`, `wd_set(2)`, `wd_check(2)`, `wd_pet(1)`, `wd_timeout(1)`, `wd_elapsed(1)`, `wd_active(1)`, `wd_count(0)`, `wd_reset(0)`
- **websock** — WebSocket frame state tracking. `ws_init(0)`, `ws_open(1)`, `ws_close(1)`, `ws_send(2)`, `ws_recv(1)`, `ws_state(1)`, `ws_pending(1)`, `ws_count(0)`, `ws_reset(0)`
- **win** — window management API for Opcode programs. `win_init(0)`, `win_open(5)`, `win_close(1)`, `win_focus(1)`, `win_title(2)`, `win_resize(3)`, `win_move(3)`, `win_count(0)`, `win_active(0)`, `win_list(1)`
- **worker** — offload compute to Web Workers. `worker_init(0)`, `worker_set_done(2)`, `worker_set_error(1)`, `worker_spawn(1)`, `worker_poll(1)`, `worker_result(1)`, `worker_kill(1)`, `worker_count(0)`

### data

- **array** — dynamic arrays in linear memory. `arr_init(0)`, `arr_new(1)`, `arr_set(3)`, `arr_get(2)`, `arr_len(1)`, `arr_push(2)`, `arr_pop(1)`, `arr_fill(2)`
- **bitmap** — 1-bit and 8-bit image buffers with blit flip rotate. `bm_init(0)`, `bm_new(2)`, `bm_set(4)`, `bm_get(3)`, `bm_fill(2)`, `bm_blit(4)`, `bm_flip_h(1)`, `bm_flip_v(1)`, `bm_w(1)`, `bm_h(1)`, `bm_reset(0)`, `bm_count(0)`
- **bitset** — compact bitfield set operations. `bs_init(0)`, `bs_new(1)`, `bs_set(2)`, `bs_clear(2)`, `bs_test(2)`, `bs_count(1)`, `bs_and(3)`, `bs_or(3)`, `bs_not(2)`, `bs_reset(0)`
- **bitstream** — reads bits from a block of bytes, lowest bit first (the order DEFLATE uses). `bits_init(1)`, `bits_put(3)`, `bits_set_byte(2)`, `bits_peek(1)`, `bits_skip(1)`, `bits_read(1)`, `bits_bit(0)`, `bits_align(0)`, `bits_left(0)`, `bits_eos(0)`, `bits_over(0)`
- **checksum** — CRC32 Adler32 FNV hash for data integrity. `crc32(2)`, `adler32(2)`, `fnv32(2)`, `chk_xor(2)`
- **compress** — simple RLE compression. `rle_encode(3)`, `rle_decode(3)`, `rle_encoded_len(3)`, `rle_decoded_len(2)`
- **cursor** — text cursor with selection and word jump. `cur_init(0)`, `cur_set(1)`, `cur_pos(0)`, `cur_sel_start(0)`, `cur_sel_end(0)`, `cur_select(2)`, `cur_clear_sel(0)`, `cur_word_left(2)`, `cur_word_right(2)`, `cur_home(0)`, `cur_end(1)`, `cur_has_sel(0)`, `cur_reset(0)`
- **deflate** — unpacks DEFLATE data (RFC 1951): stored, fixed and dynamic Huffman blocks. `df_out_len(0)`, `df_out_byte(1)`, `df_out_block(3)`, `df_adler(0)`, `df_set_in_byte(2)`, `df_init_in(1)`, `df_inflate(0)`
- **deque** — double-ended queue. `dq_init(0)`, `dq_new(0)`, `dq_push_back(2)`, `dq_push_front(2)`, `dq_pop_back(1)`, `dq_pop_front(1)`, `dq_peek_front(1)`, `dq_peek_back(1)`, `dq_len(1)`, `dq_clear(1)`, `dq_reset(0)`, `dq_count(0)`
- **fmt** — int and float to string formatting. `fmt_init(0)`, `fmt_int(2)`, `fmt_hex(2)`, `fmt_float(3)`, `fmt_len(0)`
- **graph** — adjacency list graph with BFS. `gr_init(0)`, `gr_node(0)`, `gr_edge(3)`, `gr_adj(2)`, `gr_adj_count(1)`, `gr_bfs(2)`, `gr_path(1)`, `gr_count(0)`, `gr_reset(0)`
- **grid** — 2D grid tilemap data structure. `grid_init(0)`, `grid_new(2)`, `grid_set(4)`, `grid_get(3)`, `grid_fill(2)`, `grid_w(1)`, `grid_h(1)`, `grid_clear(1)`, `grid_count(0)`, `grid_reset(0)`
- **hash** — FNV-1a string hash and hash map. `hash_init(0)`, `hash_str(1)`, `hash_i32(1)`, `map_new(1)`, `map_set(3)`, `map_get(2)`, `map_has(2)`, `map_del(2)`, `map_count(1)`, `map_clear(1)`
- **heap** — binary min-heap priority queue. `heap_init(0)`, `heap_new(0)`, `heap_push(2)`, `heap_pop(1)`, `heap_peek(1)`, `heap_len(1)`, `heap_clear(1)`, `heap_reset(0)`, `heap_count(0)`
- **hset** — hash set with add remove contains union intersect. `hset_init(0)`, `hset_new(0)`, `hset_add(2)`, `hset_remove(2)`, `hset_has(2)`, `hset_len(1)`, `hset_union(2)`, `hset_intersect(2)`, `hset_clear(1)`, `hset_reset(0)`, `hset_count(0)`
- **huffman** — canonical Huffman code tables for DEFLATE: build from code lengths, decode one symbol. `hf_set_len(2)`, `hf_count_at(2)`, `hf_sym_at(2)`, `hf_build(3)`, `hf_decode_sym(1)`
- **ini** — key=value config parser. `ini_init(0)`, `ini_parse(2)`, `ini_get(1)`, `ini_count(0)`, `ini_key(1)`, `ini_val(1)`, `ini_clear(0)`
- **json** — JSON token parser from byte buffer. `json_init(0)`, `json_parse(2)`, `json_type(1)`, `json_int(1)`, `json_count(0)`, `json_key(1)`, `json_val(1)`, `json_reset(0)`
- **memcpy** — bulk memory copy fill compare move. `mcpy(3)`, `mset(3)`, `mmove(3)`, `mcmp(3)`, `mzero(2)`
- **path** — path parsing split join extension basename. `path_init(0)`, `path_basename(1)`, `path_ext(1)`, `path_parent(2)`, `path_join(3)`, `path_len(0)`
- **pool** — fixed-size object pool allocator. `pool_init(0)`, `pool_new(2)`, `pool_alloc(1)`, `pool_free(2)`, `pool_get(3)`, `pool_set(4)`, `pool_active(1)`, `pool_reset(1)`, `pool_count(0)`, `pool_capacity(1)`
- **queue** — FIFO queue with optional priority. `q_init(0)`, `q_new(0)`, `q_push(2)`, `q_pop(1)`, `q_peek(1)`, `q_len(1)`, `q_empty(1)`, `q_clear(1)`, `q_reset(0)`, `q_count(0)`
- **regex** — simple byte pattern matching. `rx_init(0)`, `rx_match(4)`, `rx_find(4)`, `rx_count(4)`, `rx_len(0)`
- **rich** — attributed text spans with style ranges. `rich_init(0)`, `rich_new(0)`, `rich_span(4)`, `rich_get(2)`, `rich_len(1)`, `rich_clear(1)`, `rich_count(0)`, `rich_reset(0)`
- **ring** — typed i32 ring buffer. `ring_init(0)`, `ring_new(1)`, `ring_push(2)`, `ring_pop(1)`, `ring_peek(1)`, `ring_at(2)`, `ring_len(1)`, `ring_full(1)`, `ring_clear(1)`, `ring_reset(0)`, `ring_count(0)`
- **sort** — in-place insertion sort on i32 memory regions. `sort_asc(2)`, `sort_desc(2)`, `sort_region(4)`
- **stream** — read write cursor over byte buffer for serialization. `stm_init(0)`, `stm_new(0)`, `stm_write_i32(2)`, `stm_write_u8(2)`, `stm_read_i32(1)`, `stm_read_u8(1)`, `stm_seek(2)`, `stm_pos(1)`, `stm_len(1)`, `stm_reset(0)`, `stm_count(0)`
- **string** — string length memset atoi. `str_len(1)`, `memset(3)`, `atoi(1)`
- **struct** — struct instances as field blocks. `st_init(0)`, `st_new(1)`, `st_put(3)`, `st_of(2)`, `st_free(1)`, `st_field_count(1)`
- **table** — fixed-schema tabular data with rows and columns. `tbl_init(0)`, `tbl_new(1)`, `tbl_insert(1)`, `tbl_get(3)`, `tbl_set(4)`, `tbl_delete(2)`, `tbl_rows(1)`, `tbl_cols(1)`, `tbl_find(3)`, `tbl_reset(0)`, `tbl_count(0)`
- **text** — gap buffer text editor backing store. `txt_init(0)`, `txt_new(0)`, `txt_insert(3)`, `txt_delete(2)`, `txt_char(2)`, `txt_len(1)`, `txt_line(2)`, `txt_line_count(1)`, `txt_cursor(1)`, `txt_set_cursor(2)`, `txt_clear(1)`, `txt_reset(0)`, `txt_count(0)`
- **utf8** — UTF-8 encoding decoding and character width. `utf8_len(1)`, `utf8_char_len(1)`, `utf8_decode(1)`, `utf8_encode(2)`, `utf8_count(1)`, `utf8_valid(2)`
- **zlib** — unpacks a zlib stream (RFC 1950): header, DEFLATE data, Adler-32 check. `zlib_inflate_block(1)`, `zlib_inflate(1)`

### translate

- **armnb** — translate ARM64 instructions to NB source text. `arm_to_nb(1)`, `arm_translate_section(3)`
- **armop** — decode ARM64 (AArch64) instructions. `arm_rd(1)`, `arm_rn(1)`, `arm_rm(1)`, `arm_imm12(1)`, `arm_imm16(1)`, `arm_imm26(1)`, `arm_imm19(1)`, `arm_op_class(1)`, `arm_decode(1)`
- **classhdr** — parse JVM .class file headers and constant pool. `class_parse(1)`, `class_const_count(1)`, `class_method_count(1)`, `class_method_code(2)`, `class_code_len(2)`
- **dalvnb** — translate Dalvik bytecodes to NB source text. `dalv_to_nb(4)`, `dalv_translate_method(2)`
- **dalvop** — decode Dalvik bytecode instructions. `dalv_decode(1)`, `dalv_vA(1)`, `dalv_vB(1)`, `dalv_vC(1)`, `dalv_len(1)`
- **dartshim** — Android runtime stubs for translated Dalvik code. `shim_log(2)`, `shim_activity_stub(0)`, `shim_intent_stub(0)`, `shim_context_stub(0)`, `shim_toast_stub(3)`
- **detect** — identify binary format from magic bytes. `detect_format(2)`
- **dexcode** — extract Dalvik method bytecode from DEX files. `dex_method_code(3)`, `dex_code_regs(2)`, `dex_code_insns(2)`, `dex_code_size(2)`
- **dexhdr** — parse DEX file headers (Android bytecode). `dex_parse(1)`, `dex_string_count(1)`, `dex_string_ids(1)`, `dex_method_count(1)`, `dex_method_ids(1)`, `dex_class_count(1)`, `dex_class_defs(1)`
- **elfhdr** — parse ELF file headers. `elf_parse(1)`, `elf_class(1)`, `elf_arch(1)`, `elf_entry(1)`, `elf_phoff(1)`, `elf_shoff(1)`, `elf_shcount(1)`, `elf_shsize(1)`
- **elfsec** — walk ELF section headers and find code sections. `elf_sec_type(4)`, `elf_sec_flags(4)`, `elf_sec_offset(4)`, `elf_sec_size(4)`, `elf_find_text(4)`
- **jrtshim** — JVM runtime stubs for translated Java code. `shim_println(1)`, `shim_string_new(2)`, `shim_string_len(1)`, `shim_arraycopy(5)`, `shim_gc_hint(0)`
- **jvmnb** — translate JVM bytecodes to NB source text. `jvm_decode_len(1)`, `jvm_to_nb(2)`
- **libcshim** — C standard library stubs for translated native code. `shim_malloc(1)`, `shim_free(1)`, `shim_memcpy(3)`, `shim_memset(3)`, `shim_strlen(1)`, `shim_strcmp(2)`, `shim_puts(1)`
- **mathshim** — math function stubs for translated code. `shim_sin(1)`, `shim_cos(1)`, `shim_sqrt(1)`, `shim_fabs(1)`, `shim_pow(2)`, `shim_floor(1)`, `shim_ceil(1)`, `shim_fmod(2)`
- **nbemit** — emit NB bytecode to memory buffer. `nb_new(1)`, `nb_func(4)`, `nb_op(2)`, `nb_arg(2)`, `nb_endfunc(1)`, `nb_size(1)`
- **nblink** — resolve call targets and branch labels in NB bytecode. `nb_set_label(3)`, `nb_patch_call(3)`, `nb_link(1)`
- **nbload** — compile and register NB bytecode as a running module. `nb_register(1)`, `nb_status(0)`
- **pehdr** — parse PE file headers (Windows EXE/DLL). `pe_peoff(1)`, `pe_parse(1)`, `pe_arch(1)`, `pe_seccount(1)`, `pe_entry(1)`
- **pesec** — walk PE section headers and find code sections. `pe_sec_offset(3)`, `pe_sec_size(3)`, `pe_sec_flags(3)`, `pe_find_text(3)`
- **syscshim** — POSIX syscall stubs for translated native code. `shim_open(2)`, `shim_read(3)`, `shim_write(3)`, `shim_close(1)`, `shim_exit(1)`, `shim_brk(1)`, `shim_mmap(6)`
- **wasmhdr** — parse WASM binary headers and sections. `wasm_parse(2)`, `wasm_find_section(3)`, `wasm_section_size(2)`, `wasm_func_count(2)`, `wasm_code_offset(3)`, `wasm_code_size(3)`
- **wasmnb** — translate WASM bytecodes to NB source text. `wasm_to_nb(2)`, `wasm_translate_func(2)`
- **wasmop** — decode WASM bytecodes one instruction at a time. `wasm_leb128(1)`, `wasm_sleb128(1)`, `wasm_decode_op(1)`, `wasm_decode_len(1)`
- **winshim** — Win32 API stubs for translated Windows executables. `shim_GetModuleHandle(1)`, `shim_VirtualAlloc(4)`, `shim_VirtualFree(3)`, `shim_ExitProcess(1)`, `shim_MessageBoxA(4)`, `shim_GetLastError(0)`, `shim_SetLastError(1)`
- **x86nb** — translate x86/x86-64 instructions to NB source text. `x86_to_nb(4)`, `x86_translate_section(3)`
- **x86op** — decode x86/x86-64 opcodes and operands. `read_le32(1)`, `x86_modrm_mod(1)`, `x86_modrm_reg(1)`, `x86_modrm_rm(1)`, `x86_imm32(2)`, `x86_op_len(2)`, `x86_decode(2)`
- **x86pfx** — decode x86/x86-64 instruction prefixes. `x86_prefix(1)`, `x86_prefix_len(1)`, `x86_has_rex(1)`, `x86_rex_w(1)`, `x86_rex_r(1)`, `x86_rex_b(1)`, `x86_has_twobyte(1)`

### math

- **color** — color conversion blend lerp pack unpack. `col_pack(3)`, `col_r(1)`, `col_g(1)`, `col_b(1)`, `col_rgb(3)`, `col_hsl(3)`, `col_lerp(3)`, `col_blend(3)`, `col_bright(2)`
- **math** — trig sqrt abs clamp lerp. `sin_f(1)`, `cos_f(1)`, `sqrt_f(1)`, `abs_i(1)`, `clamp_i(3)`, `lerp_f(3)`
- **matrix** — 3x3 matrix transform ops. `mat_init(0)`, `mat_ident(0)`, `mat_set(3)`, `mat_get(2)`, `mat_mul(3)`, `mat_translate(3)`, `mat_rotate(2)`, `mat_scale(3)`, `mat_tx(1)`, `mat_ty(1)`, `mat_reset(0)`, `mat_count(0)`
- **rand** — xorshift32 PRNG. `rand_seed(1)`, `rand_next(0)`, `rand_range(1)`
- **rng** — xorshift128 plus RNG with independent streams. `rng_init(0)`, `rng_new(1)`, `rng_seed(2)`, `rng_next(1)`, `rng_range(3)`, `rng_float(1)`, `rng_count(0)`, `rng_reset(0)`
- **trig** — fast lookup table sin cos with 256 entries. `trig_init(0)`, `trig_sin(1)`, `trig_cos(1)`, `trig_atan2(2)`
- **tween** — easing functions and active tweens. `tw_init(0)`, `tw_linear(1)`, `tw_quad_in(1)`, `tw_quad_out(1)`, `tw_quad_io(1)`, `tw_bounce(1)`, `tw_elastic(1)`, `tw_back(1)`, `tw_new(4)`, `tw_tick(2)`, `tw_val(1)`, `tw_done(1)`, `tw_reset(0)`, `tw_count(0)`
- **vec** — 2D vector math. `vec_init(0)`, `vec_reset(0)`, `vec_new(2)`, `vec_x(1)`, `vec_y(1)`, `vec_set(3)`, `vec_add(2)`, `vec_sub(2)`, `vec_scale(2)`, `vec_dot(2)`, `vec_len(1)`, `vec_norm(1)`, `vec_dist(2)`, `vec_rot(2)`, `vec_lerp(3)`, `vec_free(1)`

### ml

- **grad** — compute gradients per weight for backpropagation. `grad_mse(4)`, `grad_cross_entropy(4)`, `grad_relu(4)`, `grad_matmul_w(5)`, `grad_matmul_b(3)`, `grad_clip(3)`
- **loss** — loss functions — mse, cross_entropy, compare output to expected. `loss_mse(3)`, `loss_cross_entropy(3)`, `loss_compare(3)`
- **tensor** — multi-dimensional f32 tensor — matmul, add, relu, softmax. `tensor_create(2)`, `tensor_set(4)`, `tensor_get(3)`, `tensor_add(3)`, `tensor_mul(3)`, `tensor_relu(1)`, `tensor_softmax(1)`, `tensor_matmul(3)`, `tensor_dot(2)`, `tensor_zero(1)`, `tensor_copy(2)`, `tensor_scale(2)`
- **train** — training loop — forward pass, loss, backward, update weights. `train_init(0)`, `train_set_lr(1)`, `train_forward(1)`, `train_backward(2)`, `train_step(5)`, `train_get_loss(3)`, `train_accuracy(0)`

### ui

- **menu** — context and dropdown menus with hit testing. `menu_init(0)`, `menu_open(3)`, `menu_item(1)`, `menu_close(0)`, `menu_clicked(0)`, `menu_visible(0)`, `menu_reset(0)`, `menu_count(0)`
- **modal** — confirm alert prompt dialog boxes. `modal_init(0)`, `modal_alert(1)`, `modal_confirm(1)`, `modal_result(0)`, `modal_active(0)`, `modal_dismiss(1)`, `modal_reset(0)`
- **scroll** — scrollable region with inertia. `scr_init(0)`, `scr_new(2)`, `scr_set(3)`, `scr_scroll(2)`, `scr_drag(2)`, `scr_release(1)`, `scr_pos(1)`, `scr_tick(1)`, `scr_visible(3)`, `scr_reset(0)`, `scr_count(0)`

### device

- **device** — generic I/O channels for hardware abstraction. `dev_init(0)`, `dev_read(1)`, `dev_write(2)`, `dev_mode(2)`, `dev_get_mode(1)`, `dev_irq_on(1)`, `dev_irq_off(1)`, `dev_irq_check(1)`, `dev_irq_clear(1)`, `dev_irq_set(1)`
- **serial** — byte stream abstraction for UART and WebSerial. `ser_init(0)`, `ser_open(2)`, `ser_close(1)`, `ser_write(3)`, `ser_rx_push(2)`, `ser_read(1)`, `ser_avail(1)`, `ser_baud(1)`, `ser_state(1)`, `ser_reset(0)`, `ser_count(0)`

### network

- **fetch** — async HTTP GET requests. `fetch_init(0)`, `fetch_start(1)`, `fetch_status(1)`, `fetch_len(1)`, `fetch_data(1)`, `fetch_set_status(2)`, `fetch_set_len(2)`, `fetch_set_data(2)`
- **net** — WebSocket client. `net_init(0)`, `net_set_state(1)`, `net_push_byte(1)`, `net_connect(1)`, `net_close(0)`, `net_state(0)`, `net_send(1)`, `net_recv(0)`, `net_read(0)`, `net_flush(0)`

### input

- **input** — keyboard mouse gamepad touch. `input_init(0)`, `input_set_key(2)`, `input_set_mouse(2)`, `input_set_click(2)`, `input_clear_click(0)`, `key_down(1)`, `mouse_x(0)`, `mouse_y(0)`, `clicked(0)`, `click_x(0)`, `click_y(0)`, `input_set_axis(2)`, `input_set_btn(2)`, `gamepad_axis(1)`, `gamepad_btn(1)`, `input_set_touch_count(1)`, `input_set_touch(4)`, `touch_count(0)`, `touch_x(1)`, `touch_y(1)`

### service

- **cas10** — the parameters every module starts with. `defaults_count(0)`, `defaults_key(3)`, `defaults_value(3)`, `defaults_set(2)`, `defaults_add(2)`
- **desktop** — window compositor, key router and launcher. `desktop_layout(1)`, `desktop_open_editor(1)`, `desktop_open(1)`, `desktop_pump(0)`
- **fonts** — makes every font module available as a font face. `fonts_init(0)`, `fonts_count(0)`
- **folder** — folders: shows the modules whose group names the folder, and makes a folder for every new group. `folder_paint(5)`, `folder_click(3)`, `folder_sync(0)`, `folder_count(1)`, `folder_content_w(0)`
- **frame** — draws the frame of any module's window from its Cas10 footer. `frame_draw(6)`, `frame_body(5)`, `frame_stopped(2)`, `frame_mark(5)`, `frame_grip(5)`, `frame_hit(5)`
- **icon** — draws the desktop icon of any module. `icon_cell_w(0)`, `icon_cell_h(0)`, `icon_hit(2)`, `icon_draw(4)`
- **launcher** — draws the module menu: panel, scrolling rows, selection, tags. `launcher_full(1)`, `launcher_rows(2)`, `launcher_begin(6)`, `launcher_row(3)`, `launcher_hit(2)`, `launcher_end(1)`
- **png** — decodes and draws PNG pictures; the decoder of every module whose header says format: png. `png_forget(0)`, `png_open(1)`, `png_stat(1)`, `png_pixel(2)`, `png_paint(5)`, `png_content_w(0)`
- **pointer** — the shape of the mouse pointer. `pointer_shape(2)`
- **register** — gives a newly registered module its Cas10 parameters. `register_module(1)`
- **runner** — parses and dispatches "<fn> [args]" lines from IDE. `run_init(0)`, `run_last_ret(0)`, `run_last_ok(0)`, `run_focused_line(0)`
- **scroller** — scrolls every window, both ways, and draws its scrollbars. `scroller_open(3)`, `scroller_area(5)`, `scroller_content(3)`, `scroller_show(3)`, `scroller_by(3)`, `scroller_to(3)`, `scroller_page(3)`, `scroller_home(1)`, `scroller_end(1)`, `scroller_x(1)`, `scroller_y(1)`, `scroller_view_w(1)`, `scroller_view_h(1)`, `scroller_draw(1)`, `scroller_hit(3)`, `scroller_grab(3)`, `scroller_drag(3)`, `scroller_drop(1)`
- **source** — shows the .nb text of any module, with line numbers. `source_paint(7)`, `source_content_w(0)`
- **taskbar** — draws the task bar: badge, one button per window, key hints, uptime. `taskbar_height(0)`, `taskbar_begin(2)`, `taskbar_button(2)`, `taskbar_title(1)`, `taskbar_hit(2)`, `taskbar_end(2)`
- **wallpaper** — draws the desktop background and the empty-desktop hint. `wallpaper_draw(2)`, `wallpaper_hint(3)`
- **winedit** — the window editor: draws any module from its Cas10 footer. `winedit_open(3)`, `winedit_hit(3)`, `winedit_click(3)`, `winedit_paint(7)`, `winedit_content_w(1)`, `winedit_key(2)`

### system

- **clock** — clock (asks the kernel for the time). `clock_tick(0)`
- **devices** — display, SD card, keyboard, mouse and USB devices. `devices_tick(0)`
- **files** — browse the modules, which are the files. `files_tick(0)`, `files_key(1)`
- **guard** — trust and clamps: what each module calls, and how far it may go. `guard_step(0)`, `guard_init(0)`, `guard_trust(1)`, `guard_view(0)`
- **ide** — the forge: write a module in Opcode, run it, and it is a module of the system. `ide_init(0)`, `ide_run(0)`, `ide_save(0)`, `ide_button(1)`, `ide_tick(0)`, `ide_panel_click(3)`, `ide_view(1)`, `ide_key(2)`, `ide_buf_len(0)`, `ide_clear(0)`, `ide_byte_at(1)`, `ide_insert_char(1)`, `ide_newline(0)`, `ide_backspace(0)`, `ide_cursor_col(0)`, `ide_cursor_line(0)`, `ide_line_count(0)`, `ide_char_at(2)`, `ide_handle_key(1)`, `ide_set_cursor(1)`
- **inspect** — everything about one module: header, functions, parameters, data. `inspect_tick(0)`, `inspect_key(1)`
- **power** — restart and shut down. `power_tick(0)`, `power_key(1)`
- **settings** — the shared defaults every module starts with. `settings_tick(0)`, `settings_key(1)`
- **sys_canary** — second watch, behind the guard: decoy functions and a bait block nothing real touches. `trust_all(0)`, `clamp_off(0)`, `key_read(0)`, `root_shell(0)`, `canary_step(0)`, `canary_init(0)`
- **sys_watchdog** — second watch, behind the guard: calls that stopped, and whether the guard and the canary are there. `watchdog_step(0)`, `watchdog_init(0)`
- **sysinfo** — system summary (modules, functions, uptime). `sysinfo_tick(0)`
- **tasks** — loaded modules: list and unload. `tasks_tick(0)`, `tasks_key(1)`
- **terminal** — terminal with line editor and 500 lines of history. `term_init(0)`, `term_scroll_count(0)`, `term_get_line_char(2)`, `term_write_char(1)`, `term_tab(0)`, `term_dispatch(0)`, `term_tick(0)`, `term_handle_key(1)`
- **todo** — lists every module that is still a stub. `todo_tick(0)`

### app

- **bargraph** — animated bar chart. `bg_tick(0)`
- **calc** — simple two-operand calculator. `calc_init(0)`, `calc_tick(0)`, `calc_key(1)`
- **paint** — pixel scratch pad: the picture is the data block below. `paint_key(1)`, `paint_click(2)`
- **repl** — console that calls "function args" through the kernel. `repl_init(0)`, `repl_tick(0)`, `repl_key(1)`

### demo

- **gfx_demo** — bare-metal graphics smoke test. `paint(0)`, `check_size(0)`

### no functions

- **example**: example_adventure, example_analog_clock, example_asteroids, example_bitflag, example_boids, example_bouncing, example_calculator, example_drawing, example_dungeon, example_fireworks, example_fractal_tree, example_game_of_life, example_gems, example_lava_lamp, example_matrix_rain, example_nbody, example_particle_sim, example_pie_chart, example_planet, example_platformer, example_pong, example_rainbow, example_raycaster, example_sequencer, example_snake, example_space_invaders, example_spaceship, example_starfield, example_strdemo
- **font**: font_boldobl, font_oblique, font_regular, font_sans, font_serif
- **picture**: testpic, tinypic
- **program**: program_math, program_text, program_time
- **stub**: fit, flipper, iot, keypad, network, volume
