# Phase 84 — VisionFive 2 Ultrawide (3440×1440) Desktop & Video Optimizations (Native UWQHD, DC8200 Hardware Cursor, SMP Flush & Overlay)

**Status**: COMPLETE  
**Target Hardware**:
- **Primary**: **StarFive VisionFive 2 v1.3B** (`visionfive2` preset: quad SiFive U74 RV64GC @ 1.5 GHz, VeriSilicon DC8200 display controller, Innosilicon HDMI 2.0 TX PHY up to 297.0 MHz pixel clock), paired with the `3440×1440` 34" ultrawide monitor (Samsung `S34C65xU`, 80×34 cm, 109 DPI, V-range 50–100 Hz, H-range 30–151 kHz).
- **Regression Targets**: `esp32p4-lcd7b`, `esp32p4-tab5`, QEMU (`rv64`, `rv64-smp`, `rv32`, `rv32-fold`), and `tools/precommit.py`.

**Goal**: Deliver native, crisp, tear-free `3440×1440` (21:9 UWQHD) desktop operation on VisionFive 2 as the primary high-resolution desktop target (instead of full 4K), with EDID auto-detection, full-width Ribbon multi-pane support, DC8200 hardware cursor, horizontal dirty-span tracking + 4-core SMP parallel flush, and DC8200 Layer-1 hardware overlays. Full 4K (`3840×2160`) / `4k-hidpi` hardware polyphase scaling is deferred to an optional later extension (§3).

---

## 0. Hardware Feasibility, Native `3440×1440` Strategy & Bottleneck Analysis

### Native `3440×1440` Feasibility & Pixel Clock Derivation
On the JH7110 SoC, `DC8200_PIX0` and the Innosilicon HDMI 2.0 TX PHY share a hardware maximum pixel clock of **297.0 MHz** (`PLL2 = 1188 MHz / 4`). Standard `3440×1440 @ 60 Hz` CVT-RB (`319.75 MHz` per the `S34C65xU` B0-DTD1: `3600 × 1481`) exceeds 297.0 MHz, so a naive 60 Hz timing cannot lock on JH7110.

However, **native `3440×1440` IS cleanly supported** within the monitor's EDID range (`V = 50..100 Hz`, `H = 30..151 kHz`) by reusing the already-proven `297.0 MHz` Innosilicon PHY PLL configuration (`k_pll_cfg_297m`, currently `k_pll_cfg_4k30`, `pix_div = 4`):

| Timing Variant | Pixel Clock | Horizontal (`act / ss / se / tot`) | Vertical (`act / ss / se / tot`) | Polarity | Refresh / H-Freq |
| :--- | :---: | :--- | :--- | :---: | :---: |
| **Primary (`uwqhd` / 50 Hz)** | **297.0 MHz** (exact) | `3440 / 3616 / 3704 / 3960` (`H_blank = 520`) | `1440 / 1448 / 1458 / 1500` (`V_blank = 60`) | `+hsync -vsync` | **50.00 Hz** / 75.00 kHz |
| **Alternate (55.71 Hz CVT-RB)** | **297.0 MHz** | `3440 / 3488 / 3520 / 3600` (`H_blank = 160`) | `1440 / 1443 / 1453 / 1481` (`V_blank = 41`) | `+hsync -vsync` | **55.71 Hz** / 82.50 kHz |

* Both timings will be tested against the live `S34C65xU` during Milestone 84.1 bring-up, selecting the cleanest monitor lock.
* **Sync Polarity**: `drivers/hdmi_jh7110.c` (`0x08u = 0x0Du`) and `drivers/dc8200_jh7110.c` (`DC_DISPLAY_H_SYNC` / `DC_DISPLAY_V_SYNC`) currently hardcode `+hsync +vsync`; add per-mode polarity (`+hsync -vsync` for CVT-RB ultrawide and 1440p).

### Why Native 1:1 `3440×1440` (No Scaling Needed)
At 34" (`80×34 cm`), native `3440×1440` is **109 DPI** (comparable to standard 92–96 DPI 1080p desktops). Native 1:1 pixels with the standard 8×16 terminal font and Ribbon chrome are razor-sharp and directly readable without mandatory 2× HiDPI scaling (unlike 4K), giving a 428-column ultrawide workspace ideal for side-by-side Ribbon panes.

### Memory, Alignment & Bandwidth Budget
* **128-Byte DC8200 Stride Alignment**: DC8200 DMA requires **128-byte** pitch alignment. Unpadded `3440 × 2 = 6880 B` is not 128-byte (or 64-byte) aligned and causes DMA shear; padding to **`6912 B`** (`stride_px = 3456 px`, +16 padding pixels per row) satisfies both 128-byte DC8200 DMA alignment and 64-byte L2 cache line alignment.
* **Scanout Framebuffer**: `6912 × 1440 = 9,953,280 B` (**9.49 MB** per buffer; **18.98 MB** double-buffered — 43% smaller than 4K's 16.59 MB / 33.18 MB, and 2.3× 1080p's 4.15 MB).
* **1-bpp Terminal & Dual Shadows**: `3440 / 8 = 430 B/row` × 1440 = **605 KB** × 3 = **1.81 MB**.
* **Cache Flush Volume**: Full-frame `Flush64` count is **155,520** cache lines, fitting comfortably within a **20.0 ms** (50 Hz) / **17.95 ms** (55.71 Hz) frame budget once horizontal dirty-span tracking and 4-core SMP flushing are active.

### Codebase Constraints Identified During Audit
1. **Stride vs. Width Indexing (`drivers/dc8200_jh7110.c`)**: `jh7110_dc8200_flush()`, `dc8200_cursor_restore()`, `jh7110_dc8200_test_pattern()`, `jh7110_dc8200_cmd_bench()`, and `jh7110_dc8200_capture()` index rows by `g_state.width` instead of `stride_px = g_state.stride_bytes / 2u`. At `3440` with `6912 B` stride, every scanline after row 0 would shear without switching row indexing to `stride_px`.
2. **240-Column Ribbon & Screen Cap (`drivers/include/drivers/ribbon.h`, `drivers/include/drivers/screen.h`)**: `RIBBON_COLS_FULL`, `RIBBON_COLS_PAIR`, `SCREEN_TEXT_COLS`, and `SCREEN_GRID_COLS` cap column counts at `240u` (`uint8_t`), clipping a `3440`-px screen (428 usable text cols) to `1920` px. Column fields (`ribbon_win_t.size`, `x_size`, `screen_t.full_cols`, `cap_cols`) and helpers must widen to `uint16_t` with zero SRAM regression on RP2350/C6.
3. **Runtime Resize in `lcdterm_reinit()` (`drivers/lcdterm.c`)**: `g_scr` and its canvas stores are allocated once at boot for the initial resolution. Switching at runtime from `1080p` to `3440×1440` via `display mode uwqhd` requires resize-safe reallocation/re-sizing of `g_scr` and stores.
4. **Mode-Switch Buffer Leak & Bulk Pool Cap (`drivers/dc8200_jh7110.c`, `cmake/board-visionfive2.cmake`)**: `jh7110_dc8200_set_mode()` leaks previous `front_fb`, `back_fb`, and `g_t1` bulk allocations, and `CONFIG_PALLOC_BULK_PAGES` is capped at `16384` (64 MB). Free old buffers on mode switch and raise `CONFIG_PALLOC_BULK_PAGES` to `32768` (128 MB out of 8 GiB LPDDR4).
5. **View AA Buffer Sizing (`drivers/launcher_view.c`, `drivers/reader_view.c`)**: `launcher_open()` hardcodes `max_w = 1920; max_h = 1280;` for VisionFive 2 AA buffers. Size AA buffers dynamically from active screen dimensions and ensure `reader_view.c` handles wide/resized canvases cleanly.

### Capability Summary

| Capability | Current State | Phase 84 Target |
| :--- | :--- | :--- |
| **Native Ultrawide Mode & Auto-Detect** | `720p60`, `1080p60`, `1440p60`, `4K30`; EDID defaults to `1080p60`; hardcoded `+hsync +vsync`. | **Native `3440×1440 @ 50 Hz` (297.0 MHz, `+hsync -vsync`)** via `display mode uwqhd` and EDID auto-detect when DTD1 is `3440×1440`. |
| **Stride Alignment, Wide Ribbon & Views** | `stride_bytes == width * 2`; Ribbon/Screen capped at 240 cols (`uint8_t`); Launcher AA capped at 1920 px; mode switch leaks bulk pages. | **128-byte aligned `stride_bytes` (`6912 B` / `stride_px = 3456`)**; `uint16_t` Ribbon/Screen up to 428 cols; dynamic view buffers; leak-free `set_mode()`. |
| **Mouse Cursor** | Software 16×16 sprite drawn onto back buffer; every move triggers `dc8200_cursor_restore()` + surface re-blit + L2 flush + page flip. | **DC8200 Hardware Cursor Plane 0** (`0x1468u` / `0x146Cu` / `0x1470u`): VBLANK register update with zero framebuffer writes or L2 flushes. |
| **Dirty Span & SMP Flush** | Single-core full-width row conversion + sequential `Flush64` loop. | **Horizontal `[x0..x1]` dirty spans** + **4-core SMP parallel flush** across U74 Harts 1..4 (reusing `kernel/gemm.c` persistent worker pattern). |
| **Overlays & Menus** | Composited in software on top of Layer 0 back buffer. | **DC8200 Layer-1 Hardware Overlay Plane** (`0x1540u`) for title-bar menus and full-screen hints without dirtying Layer 0. |

---

## 1. Milestones

### 84.1 — Native `3440×1440` (UWQHD) Mode, 128-Byte Stride & Wide Desktop Foundation
1. **HDMI TX Timing & EDID Auto-Detection (`drivers/include/drivers/hdmi_jh7110.h`, `drivers/hdmi_jh7110.c`)**:
   - Add `HDMI_RES_3440_1440P_50HZ` (`3440×1440 @ 50.00 Hz`, 297.0 MHz pixel clock, sharing `k_pll_cfg_297m` with `pix_div = 4`).
   - Add `refresh_hz`, `h_sync_pol`, and `v_sync_pol` to `hdmi_mode_desc_t` so `jh7110_hdmi_configure_phy()` programs `+hsync -vsync` (`0x08u`) for CVT-RB ultrawide/1440p and `jh7110_hdmi_cmd_status()` reports exact refresh rate.
   - Update `jh7110_hdmi_parse_edid()` to auto-select `HDMI_RES_3440_1440P_50HZ` when DTD1 reports `3440×1440` (`active_w == 3440 && active_h == 1440`).
2. **DC8200 128-Byte Stride, Sync Polarity & Leak-Free Mode Switch (`drivers/dc8200_jh7110.c`, `cmake/board-visionfive2.cmake`)**:
   - Add `HDMI_RES_3440_1440P_50HZ` to `dc8200_calc_timings()` with per-mode H/V sync polarity in `DC_DISPLAY_H_SYNC` / `DC_DISPLAY_V_SYNC`.
   - Compute `stride_bytes = ((width * 2u) + 127u) & ~127u` (`6912 B`, `stride_px = 3456` for `3440`) and update all row-addressing loops in `jh7110_dc8200_flush()`, `dc8200_cursor_restore()`, `jh7110_dc8200_test_pattern()`, `jh7110_dc8200_cmd_bench()`, and `jh7110_dc8200_capture()` to step by `stride_px`.
   - Free previous `front_fb`, `back_fb`, and `g_t1` bulk allocations in `jh7110_dc8200_set_mode()`, and update `dc8200_pacer_task()` / `cmd_status()` / `cmd_bench()` to use mode-aware refresh timing.
   - Bump `CONFIG_PALLOC_BULK_PAGES` from `16384` to `32768` (128 MB) in `cmake/board-visionfive2.cmake`.
3. **Wide Ribbon, Screen, Views & Shell (`drivers/include/drivers/ribbon.h`, `drivers/ribbon.c`, `drivers/include/drivers/screen.h`, `drivers/screen.c`, `drivers/lcdterm.c`, `drivers/launcher_view.c`, `drivers/reader_view.c`, `kernel/shell.c`)**:
   - Lift the 240-column limit (`uint8_t` -> `uint16_t` for column counts) so `3440×1440` exposes the full 428-column Ribbon workspace while keeping zero SRAM regression on RP2350/C6.
   - Make `lcdterm_reinit()` resize `g_scr` and canvas stores safely when switching up to `3440×1440`.
   - Size Launcher AA buffers dynamically from active screen dimensions in `launcher_open()`, and verify `reader_view.c` handles wide/resized windows cleanly.
   - Add `display mode uwqhd` (plus aliases `3440x1440` and `wide`) to `kernel/shell.c`.

### 84.2 — DC8200 Hardware Cursor Plane (`drivers/dc8200_jh7110.c`)
1. **Hardware Cursor 0 Bring-Up (`0x1468u`, `0x146Cu`, `0x1470u`)**:
   - Upload the 16×16 / 32×32 ARGB8888/indexed cursor sprite into a 128-byte-aligned DRAM buffer (`0x146Cu`) and enable Cursor 0 (`0x1468u`) at `jh7110_dc8200_init()`.
   - Update cursor coordinates via `DC_DISPLAY_CURSOR0_XY` (`0x1470u`, verifying bitfield width supports X up to 3440) on `dc8200_pointer()` / VBLANK instead of `cursor_render()` / `dc8200_cursor_restore()` on the back buffer.
2. **Zero-Cost Pointer Motion**:
   - Moving the USB mouse no longer marks back-buffer rows dirty, triggers `jh7110_flush_l2_range()`, or forces a Layer-0 page flip.
   - Keep stride-aware software cursor compositing in `jh7110_dc8200_capture()` for visual screenshot tests.

### 84.3 — Horizontal Dirty-Span Tracking & 4-Core SMP Parallel Flush (`drivers/dc8200_jh7110.c`)
1. **Horizontal `[x0..x1]` Dirty Spans**:
   - Track dirty byte/pixel ranges per row in `jh7110_dc8200_flush()` (64-byte / 32-pixel aligned) so narrow edits (cursor blink, typing, partial window updates) only convert and `Flush64` the touched horizontal span rather than all 6912 bytes per scanline.
2. **4-Core SMP Parallel Rasterization & `Flush64`**:
   - Partition large dirty band updates (e.g. full-screen terminal scroll or Reader page turn in native `3440×1440`) across persistent worker tasks on Harts 1..4 (reusing the `kernel/gemm.c` atomic sequence pattern), cutting full-frame native `3440×1440` latency by ~3×.

### 84.4 — DC8200 Layer-1 Hardware Overlay Plane (`0x1540u`)
1. **Independent Overlay Scanout**:
   - Route `lcdterm_overlay_rect()` (title-bar menus, full-screen hints, popups) to DC8200 Overlay Plane 0 (`0x1540u`) with 128-byte aligned stride when active, eliminating Layer-0 back-buffer re-blits when menus open/close over Reader, Launcher, or games.

### 84.5 — Benchmarks, Live HIL Verification & Documentation
1. Validate `3440×1440` sync lock on live Samsung `S34C65xU` (50.00 Hz vs 55.71 Hz at 297.0 MHz), and benchmark `display bench` and `uxbench` in `1080p` and native `3440×1440` (`uwqhd`).
2. Verify multi-pane Ribbon layout, Launcher, Reader, and games (`moonbase`, `ceres`) at `3440×1440`.
3. Add `display mode uwqhd`, hardware cursor, and overlay checks to `tests/hw/test_visionfive2.py`.
4. Update `doc/admin/boards/visionfive2.md`, `doc/user/shell.md`, and `doc/dev/visionfive2_acceleration.md`, run `python3 tools/gendocs.py --all`, and pass `python3 tools/precommit.py`.

---

## 2. Verification & Acceptance Criteria

* **Native `3440×1440` Lock & Auto-Detect**: Booting VisionFive 2 attached to `S34C65xU` auto-detects `3440×1440` and locks cleanly with zero scanline shear (128-byte `6912 B` stride verified) and full 428-column Ribbon / full-width Launcher & Reader.
* **Pointer Latency**: Moving the USB mouse in `3440×1440` triggers zero Layer-0 L2 cache flushes and zero back-buffer pixel restores.
* **Native `3440×1440` Performance**: Partial updates complete in < 2 ms, and full-frame SMP flush + `Flush64` fits comfortably within the 20.0 ms (50 Hz) / 17.95 ms (55.71 Hz) frame budget with zero scanout underruns.
* **Leak-Free Mode Switching**: Repeated `display mode 1080p` <-> `display mode uwqhd` switches leave zero leaked bulk pages.
* **No Regressions**: `python3 tools/precommit.py` passes with zero warnings and zero RAM/SRAM regressions on all other presets (`rp2350-*`, `esp32p4-*`, `esp32c6*`, QEMU).

### Measured Live VisionFive 2 Benchmarks (`display bench`, Samsung `S34C65xU`)

| Mode | Buffer Size / Stride | 1-Core Flush + LUT | 4-Core SMP Flush + LUT | Budget |
| :--- | :--- | :--- | :--- | :--- |
| `1080p60` (`1920×1080`) | 4,050 KB / `3840 B` | `5,861 us` (170 FPS) | **`3,409 us` (293 FPS)** | `16,666 us` (60 Hz) |
| `uwqhd` (`3440×1440p50`) | 9,720 KB / `6912 B` | `14,865–15,129 us` (66–67 FPS) | **`9,155–9,255 us` (108–109 FPS)** | `20,000 us` (50 Hz) |

* **Terminal Latency & USB Switch Follow-Up (`0.24.0`)**: Eliminated unaligned `uint64_t` loads on `430 B` rows and deferred 1-bpp terminal flushes out of `console_lock` (`console_lock` holds reduced from `~177 ms` to `< 1 ms` typical / `9.497 ms` max, with `3 SMP workers` active at boot); upgraded `drivers/fbtext.c` to `uintptr_t`-aligned word scrolling; expanded VL805 xHCI (`drivers/xhci_jh7110.c`) to 32 slots, multi-tier hub routing, 4 concurrent keyboards/mice (including composite devices), 64-byte DMA report buffers, and EP0/interrupt stall recovery.

---

## 3. Optional Future Extension: Full 4K (`3840×2160`) & Hardware-Scaled `4k-hidpi`

Full 4K (`3840×2160`) desktop optimization is **deferred** out of Phase 84 core delivery and reserved as an optional later extension:
* **Existing Support Preserved**: Existing Phase 79 `display mode 4k` (`3840×2160 @ 30 Hz`, 16.59 MB/buffer) remains intact and automatically inherits Phase 84.2–84.4 optimizations (hardware cursor, horizontal dirty spans + SMP flush, and Layer-1 overlay).
* **Optional Extension Scope**:
  1. **DC8200 Layer-0 Hardware Polyphase Scaler (`4k-hidpi`)**: Program `DC_DISPLAY_H`/`V` for `3840×2160 @ 30 Hz` while configuring `DC_FRAMEBUFFER_SIZE` / `STRIDE` for `1920×1080` (4.15 MB) and enabling DC8200 polyphase scaling filters (`0x1838u..0x1A10u`, `DC_FRAMEBUFFER_SCALE_CONFIG`).
  2. **Shell & EDID**: Add `display mode 4k-hidpi` and optional EDID auto-detect when a 3840×2160 monitor is attached.
  3. **4K Benchmarks**: Validate `uxbench` and full-screen scroll < 8 ms/frame on a 4K monitor with zero scanout underruns.
