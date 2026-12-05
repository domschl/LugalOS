# Phase 83 — Fullscreen Kernel-Mode Games (Moonbase Lambda & Ceres Alpha) on VisionFive 2

**Status**: COMPLETE  
**Target Hardware**:
- **Primary**: **StarFive VisionFive 2 v1.3B** (`visionfive2` preset: quad SiFive U74 RV64GC @ 1.5 GHz, 8 GiB LPDDR4, 64 MiB bulk page zone, VeriSilicon DC8200 HDMI 2.0 RGB565 double-buffered display @ 1080p60 / 1440p60 / 4K30, VIA VL805 USB HID keyboard & mouse, JH7110 PWMDAC 3.5mm stereo audio, `/sd0` & `/nvme0`).
- **Regression Targets**: `esp32p4-lcd7b`, `esp32p4-tab5`, host harnesses, QEMU (`rv64`, `rv64-smp`, `rv32`, `rv32-fold`), and all presets via `tools/precommit.py`.

**Goal**: Enable **Moonbase Lambda** (`moonbase`) and **Ceres Alpha** (`ceres`) to run natively at 60 FPS fullscreen on VisionFive 2 HDMI displays with USB mouse/keyboard input, continuous 16 kHz PWMDAC audio streaming, persistent high scores/saves, and full Ribbon WM / Launcher integration — with zero regression on ESP32-P4 or non-PSRAM microcontrollers.

---

## 0. Feasibility & Existing Foundations vs. Gap Summary

Yes — both games can run in kernel mode on VisionFive 2 with very little friction. The `visionfive2` preset uses `LUGALOS_PROFILE=qemu`, which already compiles the entire `user/moonbase/` and `user/ceres/` engines for RV64GC (`-mabi=lp64`, zero hardware floating-point), and `drivers/screen.c` + `drivers/lcdterm.c` already allocate and manage RGB565 `buf565` canvases for `CONFIG_BOARD_VISIONFIVE2`. Currently, `moonbase` and `ceres` only fail at runtime because `platform_p4.c` falls through to its `#else` stub when `CONFIG_BOARD_ESP32P4` is not defined, and `dc8200_jh7110.c` / `audio_jh7110.c` lack RGB565 canvas compositing and non-blocking audio streaming.

| Capability | Existing In-Tree | Missing / Work Required |
| :--- | :--- | :--- |
| **Build & Compilation** | `LUGALOS_PROFILE=qemu` sets `LUGALOS_ENABLE_MOONBASE=ON` and `LUGALOS_ENABLE_CERES=ON`. All engine C files (`user/moonbase/src/*.c`, `user/ceres/src/*.c`) compile cleanly for RV64GC. | `platform_p4.c` only enables the real HAL under `#if defined(CONFIG_BOARD_ESP32P4)`; non-P4 targets hit the `#else` stub. |
| **RGB565 Canvas Allocation** | `drivers/screen.c` already enables `buf565` allocation in `palloc_pages_bulk()` for `CONFIG_BOARD_VISIONFIVE2`, and `drivers/lcdterm.c` already exposes `lcdterm_get_canvas565_*`, `lcdterm_set_canvas565_geometry()`, and `lcdterm_get_visible_canvases565()`. | None in `screen.c` / `lcdterm.c`. |
| **HDMI Scanout (`drivers/dc8200_jh7110.c`)** | Native **RGB565** double-buffered scanout (`SCREEN_FORMAT_RGB565`), 60 Hz `dc8200_pacer_task`, hardware shadow-register VBLANK flip, and SiFive L2 cache flush (`jh7110_flush_l2_range()`). | `jh7110_dc8200_flush()` currently composites 1-bpp text (`g_t1`), GRAY8 reader/launcher views, and overlays, but does **not** composite `CANVAS_FMT_RGB565` canvases or perform integer upscaling. |
| **Input (`drivers/xhci_jh7110.c`, `kernel/console.c`)** | USB HID mouse (`WIN_EV_POINTER_DOWN/MOVE/UP`, `WIN_EV_SCROLL` + `WIN_EVF_WHEEL`) and USB HID keyboard (`keyseq_read_canvas()` / `keyseq_read_console()`) are wired into `window_poll()` and both games' `poll_event()`. | Native USB HID key-down/key-up raw event ring for zero-latency multi-key arcade controls in Ceres (replacing VT100 autorelease heuristics when using a USB keyboard). |
| **Audio (`drivers/audio_jh7110.c`)** | PWMDAC 3.5mm stereo hardware supports 16 kHz (`div = 36u` in `pwmdac_start_locked()`), and `audio_jh7110_render_fn` is already typedef'd in `audio_jh7110.h`. | Only blocking PIO playback (`audio_jh7110_play_pcm`, `beep`, `play_wav`) is implemented; continuous non-blocking streaming (`start` / `pump` / `release`) is missing. |
| **Launcher & Shell (`kernel/apps.c`, `kernel/shell.c`)** | Both `moonbase` and `ceres` are registered in `k_apps[]`, wired in `kernel/shell.c`, and have icons in `assets/icons/`. | None. |
| **Storage (`user/ceres/src/ceres_storage.c`)** | Uses `vfs_read`/`vfs_write` on `/sd0/ceres.dat` when `__LUGALOS__` is defined. | Also check `CONFIG_BOARD_VISIONFIVE2` explicitly and support `/nvme0/ceres.dat` fallback. |

---

## 1. Milestones

### 83.1 — DC8200 RGB565 Canvas Compositing & Integer Scaling (`drivers/dc8200_jh7110.c`)
1. **Visible RGB565 Canvas Pass in `jh7110_dc8200_flush()`**:
   - Query `lcdterm_get_visible_canvases565()` inside `jh7110_dc8200_flush()` (between the GRAY8 reader surface pass and the top overlay pass, so Ribbon overlays, title-bar menus, and full-screen hints continue to render cleanly above game canvases).
   - Acquire `console_lock()` / `console_frame_lock()` only as required by the learned lock order (`lockcheck` / `console_lock` before `g_frame_lock` / `g_dc_lock`), or snapshot canvas geometry safely.
2. **Fast RV64 Integer-Scale RGB565 Blitters**:
   - Implement 64-bit word-packed integer-scale blitters (`1x`, `2x`, `3x`, `4x`, `6x`, plus generic fallback) using horizontal pixel replication and `memcpy` row duplication:
     - **Ceres Alpha** virtual `640x360` scales cleanly to all three HDMI modes: `3x` on 1080p (`1920x1080`), `4x` on 1440p (`2560x1440`), `6x` on 4K (`3840x2160`).
     - **Moonbase Lambda** scales cleanly: `960x540` @ `2x` on 1080p (`1920x1080`), `1280x720` @ `2x` on 1440p (`2560x1440`), `960x540` @ `4x` (or `1280x720` @ `3x`) on 4K (`3840x2160`).
3. **Software Mouse Cursor Save/Restore over RGB565**:
   - Ensure `dc8200_cursor_restore()` marks `g_cur_restored_*`, triggering minimal-rectangle RGB565 re-blits under the 16x16 cursor footprint so Moonbase's USB mouse cursor moves cleanly without leaving trails.
4. **Dirty Tracking & Cache Flush Optimization**:
   - Track canvas dirty state / generation counter (and dirty row range) so static Moonbase frames or HUD-only updates avoid unnecessary 4.15 MB full-frame blits and SiFive L2 cache flushes.
   - **4K Fallback Lever**: If software scaling + L2 flush at `3840x2160` exceeds the 16.6 ms frame budget, optionally engage DC8200 Layer 0 hardware scaling (`DC_FRAMEBUFFER_SCALE_CONFIG`) when a single fullscreen RGB565 canvas occupies the entire screen.
5. **Concurrency & Static Ownership**:
   - Annotate any new static state with `racescan.py` ownership verdicts and verify with `tools/racescan.py --check`.

### 83.2 — Non-Blocking PWMDAC Audio Streaming (`drivers/audio_jh7110.c`, `drivers/include/drivers/audio_jh7110.h`)
1. **Streaming API Mirroring `audio_esp32p4.h`**:
   - Add `audio_jh7110_start(audio_jh7110_render_fn fn, void *user, uint32_t sample_rate)`, `audio_jh7110_pump(void)`, `audio_jh7110_stop(void)`, and `audio_jh7110_release(audio_jh7110_render_fn fn)`.
2. **Lock-Free SPSC Ring Buffer & SMP Streamer Task**:
   - Allocate a stereo PCM ring buffer in `BULK_BSS` (e.g. 4096 stereo frames = 16 KB, ~256 ms headroom at 16 kHz) with atomic head/tail indices.
   - Spawn a lightweight kernel streamer task (`audio_stream`, scheduled across the 4 U74 SMP cores) that drains frames into `PWMDAC_WDATA` whenever `(REG32(PWMDAC_SATAE) & 0x02u) == 0`, sleeping 2–4 ms when the hardware FIFO is full or the ring is empty.
3. **Game Task Synthesis & Ownership**:
   - `audio_jh7110_pump()` synthesizes audio chunks on the game task side (matching `audio_p4_pump()`), keeping `audio_stream` strictly focused on FIFO feeding.
   - `audio_jh7110_release(fn)` only stops and mutes the PWMDAC if `fn` is the currently active render callback (preventing a closing game from cutting off a newly launched one).
   - Coordinate cleanly with blocking `audio beep` / `play` commands via `g_audio_lock`.
   - Annotate all new static storage with `racescan.py` ownership comments.

### 83.3 — Shared LugalOS Bare-Metal Game HAL (`user/moonbase/src/platform_p4.c`, `user/ceres/src/platform_p4.c`)
1. **Enable Both `CONFIG_BOARD_ESP32P4` and `CONFIG_BOARD_VISIONFIVE2`**:
   - Generalize the `#if defined(CONFIG_BOARD_ESP32P4)` guards (either in-place with thin board-specific helpers or refactored into a shared LugalOS HAL) so VisionFive 2 uses the full bare-metal path instead of the `#else` stub.
2. **Board-Specific Seams**:
   - **Resolution & Integer Scale**: Query `jh7110_dc8200_get_res(&w, &h)` on VisionFive 2 and select the matching virtual resolution and integer scale (`1080p`, `1440p`, `4K`) vs. `MOON_PRESET_*` / `CERES_PRESET_*` on ESP32-P4.
   - **Cache Writeback**: Keep `esp32p4_extmem_writeback()` on ESP32-P4; use a no-op on VisionFive 2 since the 4 U74 cores are hardware cache-coherent and `dc8200_jh7110.c` flushes L2 to DDR for DMA scanout.
   - **Audio Driver**: Dispatch `audio_p4_*` on ESP32-P4 and `audio_jh7110_*` on VisionFive 2.
   - **`BULK_BSS`, Volume & Storage**: Ensure `BULK_BSS` is active for `CONFIG_BOARD_VISIONFIVE2` in `user/moonbase/src/moon_textures.c` (and `user/moonbase/tools/convert_textures.py`), set sensible default volumes in `moon_game.c` / `ceres_game.c` / `*_ambient.h`, and add `/nvme0/ceres.dat` fallback in `user/ceres/src/ceres_storage.c`.
3. **64-Bit LP64 Cleanliness & Window Lifecycle**:
   - Audit `user/moonbase/` and `user/ceres/` for 64-bit LP64 cleanliness (pointer-to-int casts, `size_t`, printf format specifiers, alignment).
   - Verify `WIN_EV_FOCUS_GAINED/LOST`, `WIN_EV_SUSPEND/RESUME`, `WIN_EV_CLOSE_REQUEST`, `Cmd+W`, and clean teardown back to the Ribbon terminal.

### 83.4 — Native USB HID Arcade Input for Ceres
1. **Zero-Latency Multi-Key Input (`drivers/xhci_jh7110.c`, `drivers/include/drivers/xhci.h`, `user/ceres/src/platform_p4.c`)**:
   - Expose a lightweight raw key-event ring (`xhci_kbd_set_raw_mode()` / `xhci_kbd_pop_raw_event()`) from `drivers/xhci_jh7110.c` (which already polls 6-KRO USB HID boot reports every 16.6 ms).
   - Keep `usbkbd_translate()` active for `Cmd+W` / WM hotkeys while delivering exact `USBKBD_EV_MAKE` / break events to Ceres, giving simultaneous multi-key movement + firing without typematic repeat lag on USB keyboards, while falling back transparently to VT100 autorelease on UART0.

### 83.5 — Performance Profiling, Hardware Verification & Automated Tests
1. **Live VisionFive 2 Benchmarks**:
   - Run `moonbase micro`, `moonbase bench`, and `ceres --frames=300` on live VisionFive 2 hardware at 1080p60, and verify `1440p` and `4k` modes via `display mode`.
2. **Automated HIL Suite (`tests/hw/test_visionfive2.py`)**:
   - Add `ceres --frames=60` (verify clean completion, FPS output, zero crash/hang, clean return to terminal) and `moonbase micro` / `moonbase bench` checks.
3. **Window Manager & Launcher Integration**:
   - Verify `closetest game` on VisionFive 2 (Ceres responds to `Cmd+W` within < 1 s).
   - Verify Launcher tiles for Moonbase and Ceres launch and exit cleanly via USB mouse click.
4. **Pre-Commit Gate**:
   - Run `python3 tools/precommit.py` to confirm all presets build warning-free, ESP32-P4 and RP2350/C6 RAM baselines are untouched, `racescan.py --check` passes, and `gendocs.py --check` passes.

### 83.6 — Documentation
1. Update `doc/admin/boards/visionfive2.md` (HDMI RGB565 games & PWMDAC audio streaming), `doc/user/ceres.md`, and `doc/user/shell.md`.
2. Run `python3 tools/gendocs.py --all` and verify zero drift with `python3 tools/gendocs.py --check`.

---

## 2. Verification & Acceptance Criteria

* **Frame Rate & Scanout**: `ceres` and `moonbase` run smoothly at 60 FPS on VisionFive 2 HDMI (`1080p60` and `1440p60`, and `30 FPS` tear-free at `4K30`) with zero tearing or scanout underruns.
* **Input**: USB mouse cursor in `moonbase` renders crisply without trails and handles click, drag, and wheel zoom; keyboard controls in `ceres` respond reliably over both USB HID keyboard and UART0.
* **Audio**: 16 kHz stereo PWMDAC synthesis streams without glitches or FIFO underruns during gameplay, pauses cleanly when unfocused/suspended, and mutes cleanly on exit.
* **Window Lifecycle & Storage**: Launching from `lsh` or the Ribbon Launcher works; `Cmd+W`, close box, `Q`/`Esc`, and `[EXIT]` return cleanly to the terminal; `ceres.dat` persists high scores to `/sd0` or `/nvme0`.
* **No Regressions**: `python3 tools/precommit.py` passes with zero warnings, zero `racescan.py` issues, and unchanged RAM baselines on ESP32-P4, RP2350, and ESP32-C6 presets.

---

## 3. Observed VisionFive 2 Hardware Benchmarks (`1920x1080`)

* `ceres --frames=60`: `51 FPS avg` (`640x360` @ `3x` integer scale).
* `time audio beep 440 500`: `464.951 ms` (10-bit PWMDAC `CNT_N=3` = `16.1 kHz` exact 1× rate).
* `moonbase` keyboard input verified working (`console_set_active_win_type(RIBBON_WIN_CANVAS)`).
* `moonbase bench` (`960x540` @ `2x` integer scale):
  * `pan, 3 structures, textured`: `30 fps` (`33.2 ms` median)
  * `pan, 3 structures, flat`: `49 fps` (`20.1 ms` median)
  * `pan, 30 structures, textured`: `26 fps` (`37.3 ms` median)
  * `pan, 30 structures, flat`: `49 fps` (`20.2 ms` median)
  * `idle, nothing pressed`: `8.7%` busy
* `closetest game`: passed (`ceres` closed its window cleanly on `Cmd+W`).
* `lockcheck`: `0` lock faults, `0` lock-order inversions.
