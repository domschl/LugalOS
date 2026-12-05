# Phase 84 — VisionFive 2 4K Desktop Video Optimizations (DC8200 Hardware Cursor, Polyphase Scaling & SMP Flush)

**Status**: PLANNED  
**Target Hardware**:
- **Primary**: **StarFive VisionFive 2 v1.3B** (`visionfive2` preset: quad SiFive U74 RV64GC @ 1.5 GHz, VeriSilicon DC8200 display controller, Innosilicon HDMI 2.0 TX PHY @ 1080p60 / 1440p60 / 4K30).
- **Regression Targets**: `esp32p4-lcd7b`, `esp32p4-tab5`, QEMU (`rv64`, `rv64-smp`, `rv32`, `rv32-fold`), and `tools/precommit.py`.

**Goal**: Make 4K (`3840x2160`) desktop usage on VisionFive 2 responsive and tear-free by eliminating software mouse cursor re-blits, offering a hardware-scaled 2× HiDPI 4K mode (`1920x1080` Layer 0 scaled in hardware to `3840x2160`), and parallelizing native 4K framebuffer conversion and L2 cache flushing across all 4 SiFive U74 cores.

---

## 0. Bottleneck Analysis & Existing Hardware Foundations

At native `3840x2160` RGB565, a single framebuffer is **16.6 MB** (4× 1080p's 4.15 MB). On every redraw or mouse move, `jh7110_dc8200_flush()` in `drivers/dc8200_jh7110.c` currently:
1. Converts 1-bpp `g_t1` (~1 MB) into 16.6 MB of RGB565 on a single U74 core;
2. Issues ~260,000 MMIO `Flush64` writes (`jh7110_flush_l2_range()`) to push dirty lines out of the SiFive L2 cache to DDR for DC8200 DMA scanout;
3. Performs software cursor background save/restore and GRAY8/RGB565 surface re-blits on every mouse movement.

| Capability | Current State | Phase 84 Target |
| :--- | :--- | :--- |
| **Mouse Cursor** | Software 16x16 sprite drawn onto back buffer; every move triggers `dc8200_cursor_restore()` + surface re-blit + L2 flush + page flip. | **DC8200 Hardware Cursor Plane 0** (`0x1468u` / `0x1470u`): VBLANK register update with zero framebuffer writes or L2 flushes. |
| **4K HiDPI Scaling** | Native `3840x2160` CPU rasterization only; 8×16 font is tiny on 4K monitors and full-screen scroll costs 16.6 MB. | **DC8200 Layer-0 Hardware Polyphase Scaler** (`DC_FRAMEBUFFER_SIZE` vs `DC_DISPLAY_H`/`V`, `DC_FRAMEBUFFER_SCALE_CONFIG`): `1920x1080` framebuffer hardware-scaled 2× to `3840x2160` HDMI timing. |
| **Dirty Span & SMP Flush** | Single-core full-width row conversion + sequential `Flush64` loop. | **Horizontal `[x0..x1]` dirty spans** + **4-core SMP parallel flush** across U74 Harts 1..4 (reusing `kernel/gemm.c` persistent worker pattern). |
| **Overlays & Menus** | Composited in software on top of Layer 0 back buffer. | **DC8200 Layer-1 Hardware Overlay Plane** (`0x1540u`) for title-bar menus and full-screen hints without dirtying Layer 0. |

---

## 1. Milestones

### 84.1 — DC8200 Hardware Cursor Plane (`drivers/dc8200_jh7110.c`)
1. **Hardware Cursor 0 Bring-Up (`0x1468u`, `0x1470u`)**:
   - Upload the 16x16 / 32x32 ARGB8888/indexed cursor sprite into DC8200 Cursor 0 memory at `jh7110_dc8200_init()`.
   - Update cursor coordinates via `DC_DISPLAY_CURSOR0_XY` (`0x1470u`) on `dc8200_pointer()` / VBLANK instead of `cursor_render()` / `dc8200_cursor_restore()` on the back buffer.
2. **Zero-Cost Pointer Motion**:
   - Moving the mouse no longer marks back-buffer rows dirty, triggers `jh7110_flush_l2_range()`, or forces a Layer-0 page flip.
   - Keep `capture()` / screenshot fallback compositing the cursor into the captured buffer if needed for visual tests.

### 84.2 — DC8200 Layer-0 Hardware Polyphase Scaling (`4k-hidpi` Mode)
1. **Hardware 2× Upscaling (`1920x1080` -> `3840x2160`)**:
   - Program `DC_DISPLAY_H`/`V` for `3840x2160 @ 30 Hz` (or `60 Hz` if supported) while configuring `DC_FRAMEBUFFER_SIZE` / `STRIDE` for `1920x1080` (4.15 MB) and enabling DC8200 polyphase scaling filters (`0x2500u..0x2510u`, `DC_FRAMEBUFFER_SCALE_CONFIG`).
   - Add `display mode 4k-hidpi` (and consider making it the default when a 4K monitor is detected via EDID) alongside native `display mode 4k`.
2. **4× Bandwidth & Cache Savings**:
   - Cuts CPU 1-bpp/GRAY8 conversion, `Flush64` MMIO writes, and DDR scanout bandwidth by **4×** while keeping crisp, readable 2× UI scale on 4K displays.

### 84.3 — Horizontal Dirty-Span Tracking & 4-Core SMP Parallel Flush
1. **Horizontal `[x0..x1]` Dirty Spans**:
   - Track dirty byte ranges per row in `jh7110_dc8200_flush()` so narrow edits (cursor blink, typing, partial window updates) only convert and flush the touched horizontal span rather than the full 3840-pixel scanline.
2. **4-Core SMP Parallel Rasterization & `Flush64`**:
   - Partition large dirty band updates (e.g. full-screen terminal scroll or Reader page turn in native `4k` mode) across persistent worker tasks on Harts 1..4, cutting full-frame native 4K latency by ~3×.

### 84.4 — DC8200 Layer-1 Hardware Overlay Plane (`0x1540u`)
1. **Independent Overlay Scanout**:
   - Route `lcdterm_overlay_rect()` (title-bar menus, full-screen hints, popups) to DC8200 Layer 1 (`0x1540u`) when active, eliminating Layer-0 back-buffer re-blits when menus open/close over Reader, Launcher, or games.

### 84.5 — Benchmarks, HIL Verification & Documentation
1. Benchmark `uxbench` and `display` frame times in `1080p`, `4k-hidpi`, and native `4k` on live VisionFive 2 hardware.
2. Add `display mode` and cursor/overlay checks to `tests/hw/test_visionfive2.py`.
3. Update `doc/admin/boards/visionfive2.md` and `doc/dev/visionfive2_acceleration.md`, run `python3 tools/gendocs.py --all`, and pass `python3 tools/precommit.py`.

---

## 2. Verification & Acceptance Criteria

* **Pointer Latency**: Moving the USB mouse in 4K triggers zero Layer-0 L2 cache flushes and zero back-buffer pixel restores.
* **4K HiDPI (`1920x1080 -> 3840x2160`)**: `uxbench` and full-screen scrolling match 1080p frame times (< 8 ms/frame) on a 4K monitor with zero scanout underruns.
* **Native 4K (`3840x2160`)**: SMP flush + horizontal dirty spans achieve smooth interactive scrolling and terminal output without dropping frames on partial updates.
* **No Regressions**: `python3 tools/precommit.py` passes with zero warnings and zero RAM/SRAM regressions on all other presets.
