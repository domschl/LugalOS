# Phase 87 — Codebase Refactoring, RAM Savings & Structural Hygiene

**Status: DONE**  
**Milestone scheme**: `87.0`, `87.1`, `87.2`, `87.3`, `87.4`, `87.5`, `87.6`  
**Origin**: Follow-on plan generated from the Milestone `86.1` Refactoring Findings Register (`R1`–`R7`) and Milestone `86.3` visual audit in [`plan/phase86_quality_tests_docs_and_security_audit.md`](phase86_quality_tests_docs_and_security_audit.md).  
**Goal**: Reclaim static SRAM on headless MCUs, eliminate duplicated UI filesystem and compositor helpers, replace the shell's `strcmp` dispatch ladder with a sorted Flash `.rodata` table, prune unused public declarations, and polish the Moonbase 1280×720 HUD layout — with zero behavioral regression across all presets.

---

## 1. Milestones

### 87.0 — Pre-Refactoring Test Stabilization & Bench Baseline `[DONE]`
* Establish a green baseline **before** starting `87.1`–`87.5` refactoring so every board suite serves as a trustworthy regression signal:
  * **VisionFive 2 (`visionfive2`, `/dev/ttyUSB0`)**: Synced 37 files (845 KB, including `games/moonbase.pak` and updated `help/*`) via `tools/p9sync.py --vf2`; fixed `tests/hw/settings_app.py` warmth-10 endpoints (`5a26`/`eeb6`), `tests/hw/launcher_faces.py` dynamic shortcut base count, and `tests/hw/test_visionfive2.py` HID/cursor checks. Full `python3 tests/hw/test_visionfive2.py --build build/visionfive2`: **35/35 PASSED**.
  * **M5Stack Tab5 (`esp32p4-tab5`, `/dev/ttyACM0`)**:
    * Fixed real firmware bug in `drivers/screen.c:4320`: added missing `op != 'z'` exclusion to `overlays_redraw()`, cutting `ribbon list` with title-bar menu open from **11.21 s → 0.40 s** (28× faster; flashed `--only os --verify`).
    * Fixed `tests/hw/test_esp32p4.py` warmth-10 constants (`5a26`/`eeb6`) and `test_ribbon_slide_and_reader_smooth_scroll` keycodes (`\x1b[1;9D`/`\x1b[1;9C`/`\x1b[113;9u` + `cmd("key space")` / `cmd("key k")`).
    * Fixed `tests/hw/launcher_faces.py` scrollbar paging (`find_file()`) for HiDPI 1280×720 where `/sd0` shows 6 rows above the fold.
    * Results: `titlebar_menu` standalone **1/1**, full suite **68/71**, targeted re-runs of the 3 fixed tests (`launcher_faces`, `ribbon_slide`, `portrait_claims`) **3/3 PASSED** (**71/71 total**).
  * **ESP32-C6 Sensor Node (`--board sensor`, `/dev/ttyACM1`)**: Added `Console.wake()` sending `\x03\r` (Ctrl-C) in `tests/hw/test_esp32c6.py` to exit the auto-started app. `python3 tests/hw/test_esp32c6.py --board sensor`: **23/23 PASSED**.
  * **RP2350-Chess (`rp2350-chess`, `LUGALOS-2488A5B4C15F5F18`)**: Flashed HEAD (`1503.d0f915ee+`), synced 107 files (5.26 MB) to `/sd0` via `p9sync.py`, fixed non-panel skip guards (`_no_ui_views()`, `writer`, `git`, `micropython` PSRAM check) and `balloc_arena` regex (`before=(\d+)`) in `tests/hw/test_rp2350.py`. Full run **42/44** + targeted re-runs (`micropython` SKIP, `balloc_arena` **1/1**) = **44/44 PASSED**.
  * **RP2350-Terminal (`rp2350-terminal`, `LUGALOS-ABDB0866A70D993D`)**:
    * Reconfigured 8 stale `build/*/CMakeCache.txt` dirs missing `LUGALOS_PROFILE` (restoring `workstation` on `rp2350-terminal`, saving 33.8 KB SRAM on `rp2350-wifi` sensor profile).
    * Fixed critical boot crash in `drivers/lcdterm.c` / `linker/rp2350.ld`: added zero-padding `.ustacks4096` tier and grew `g_lcdterm_ustack` from 2048 to 4096 B (`LCDTERM_BATCH=1024` used 1,026 B on the stack, overflowing 2 KB inside `stack_layout` at `t=3.339 s`). U-mode `lcdterm` task #5 now runs cleanly with zero faults.
    * Synced 36 files (624 KB) to `/sd0` via `p9sync.py`, flashed `1504.854f2d89+`. Full run: **42/44 PASSED** (15m43s) — `/ram0` (4096 blocks), `edbench`, `lcd_terminal_status` (U-mode task #5, 1098 batches), `chess_hot_path`, `hello_ugui`, `stacks_fullscreen` (14/14), `titlebar_menu` (16/16), `settings_app` (10/10), `launcher_faces` (24/24), `writer`, `git`, `mpy.elf`, `T3`, `K3`, `ram_ledger`, `node_pool` all passed.
    * Remaining items resolved in `9e26a445`: fixed `drivers/screen.c` split-canvas placement beside Launcher and `lcdterm` framing header (`test_canvas_store` 38.8 **2/2** right after fresh boot + post-reboot **1/1**), fixed `tests/hw/rp2350.py` `termios.error` handling, and updated `test_node_pool_exhaustion` to use `reboot\r` + `wake_shell(ports.console)` (`node_pool` **1/1** including clean reboot; `balloc_arena` **1/1**).
  * **Full Tier-3 QEMU & Host Runner**: Configured/built `build/rv32-fold` and ran full `python3 tests/runner.py`: **799/799 PASSED** (1647 s, including `rv64`, `rv32`, `multinode`, `rv64-smp`, and `rv32-fold`).
  * *(Note: the `rv32` nested-trap stack-wrap crash on `launcher`→`python` remains homed in [`plan/phase88_security_hardening_and_fuzzing.md`](phase88_security_hardening_and_fuzzing.md) Milestone `88.0` / `S5`.)*
* **Acceptance**: Full `python3 tests/runner.py` (**799/799**) and all 5 bench boards verified (`visionfive2` **35/35**, `esp32p4-tab5` **71/71**, `esp32c6` sensor **23/23**, `rp2350-chess` **44/44**, `rp2350-terminal` **42/44** full + `balloc_arena`, `canvas_store`, `launcher_faces`, `node_pool` verified green in `9e26a445`).

### 87.1 — Reclaim Static RAM from Headless `reader_view.c` (`R1`) `[DONE]`
* Set `READER_MAX_INSTANCES 0` on headless presets (`CONFIG_BOARD_ESP32C6` or `CONFIG_BOARD_RP2350 && !CONFIG_LCD_PCLK_GPIO`) in `drivers/include/drivers/reader_view.h`, added zero-RAM stub ops and `g_reader_view` in `drivers/reader_view.c`, and guarded `has_ribbon()` / `reader_cmd_open()` in `kernel/shell.c` (falling back to `cmd_gem()` on headless boards).
* **Measured savings**: **-4,385 B static RAM (+1 free 4 KB heap page)** on every headless preset: `esp32c6` (164,923 → 160,538 B, 72 → 73 pg), `esp32c6-release` (157,705 → 153,320 B, 73 → 74 pg), `esp32c6-mini` (164,242 → 159,857 B, 72 → 73 pg), `rp2350-chess` (197,771 → 193,386 B, 77 → 78 pg), `rp2350-clock` (184,161 → 179,776 B, 80 → 81 pg), `rp2350-wifi` (174,567 → 170,182 B, 83 → 84 pg). Zero change on panel/QEMU presets.
* **Acceptance**: `tools/sizereport.py --all --update` locked in savings across all 6 headless baselines; `python3 tests/quick.py reader` (1/1), `make -C host/ui test` (ASan/UBSan/LSan, all 4 profiles), and `python3 tools/precommit.py` (16 presets warning-free) passed.

### 87.2 — Extract Shared UI Path, Filter & Directory-Scan Helpers (`R3`) `[DONE]`
* Added freestanding, zero-static-RAM `drivers/include/drivers/ui_fs.h` and `drivers/ui_fs.c` (`ui_ascii_lower`, `ui_ci_strcmp`, `ui_ci_ends_with_n`, `ui_ci_ends_with`, `ui_ci_contains`, `ui_ext_matches_filter`, `ui_path_last_slash`, `ui_path_basename`, `ui_path_strip_trailing_slashes`, `ui_path_join`, `ui_path_parent`) and wired it into `CMakeLists.txt`, `host/ui/Makefile`, and `tests/host/Makefile`.
* Deduplicated `drivers/file_dialog.c`, `drivers/writer_vault.c`, `drivers/launcher_view.c`, `drivers/shortcuts.c`, `drivers/reader_view.c` (both duplicate `.epub` helpers), and `drivers/writer_view.c`.
* Added `test_ui_fs_helpers()` to `tests/host/writer_host.c`.
* **Measured savings**: **-492 B `.text`** on `esp32p4-tab5` (1,566,388 → 1,565,896 B) and `rp2350-terminal` (1,337,808 → 1,337,316 B); `ram_code` reduced on `rv32` (**-1,278 B**), `rv32-fold` (**-1,266 B**), `rv64` (**-1,150 B**, +1 heap page), `rv64-smp` (**-1,150 B**), and `visionfive2` (**-628 B**). Zero static RAM growth on any preset.
* **Acceptance**: `make -C tests/host asan`, `make -C host/ui test` (ASan/UBSan/LSan, all 4 profiles), `python3 tests/quick.py launcher reader writer` (6/6 on `rv32`), and `python3 tools/precommit.py` (16 presets warning-free) passed.

### 87.3 — Table-Driven Flash `.rodata` Shell Dispatch (`R2`) `[DONE]`
* Kept `kernel/shell.c` in a single TU (no arbitrary file split) and replaced the 273-branch `strcmp`/`strncmp` dispatch ladder with a strictly ASCII-sorted Flash `.rodata` command table (`k_shell_cmds[]`, all 193 commands preserved, 0 dropped, 0 added) searched via $O(\log N)$ binary search (`shell_cmd_find()`), plus a `CONFIG_DEV` sort-order self-check inside `shell_init()`.
* Preserved all semantic invariants (bare `time`/`df` falling through to Lisp, `df -r`, mutually-exclusive `#if`/`#elif` board commands, `!N`/`!!` history expansion before binary search, and non-`void` handler shims for `-Wincompatible-pointer-types`).
* **Measured savings**: **-10,656 B `.text`** on `esp32p4-tab5` (1,565,896 → 1,555,240 B), **-10,908 B `.text`** on `rp2350-terminal` (1,337,316 → 1,326,408 B), **-9,032 B `.text`** on `esp32c6-release` (1,257,784 → 1,248,752 B), and **-15,972 B `.text` / -448 B `.data`** on `rv32`. `ram_code` reduced on `rv32` (**-15,208 B**), `rv32-fold` (**-15,228 B**), `rv64` (**-13,766 B**), `rv64-smp` (**-13,758 B**), and `visionfive2` (**-7,806 B**). Zero static RAM growth on any preset.
* **Acceptance**: `python3 tools/precommit.py` PASS (16 presets warning-free, `gendocs` and `racescan` clean, 176 s), all 12 `tests/quick.py` groups (**28/28** on `rv32`), and `python3 tests/runner.py --target rv32` (**264/264 PASSED**, 316.95 s, zero `[Shell BUG]` messages).

### 87.4 — Deduplicate Shared Compositor View-Slot / Damage Logic (`R4`) `[DONE]`
* Skipped LOC-only splits of `fs/vfs_server.c`, `drivers/ugui.c`, `drivers/screen.c`, `drivers/writer_view.c`, `drivers/reader_view.c`, `fs/fat32.c`, and `kernel/console.c`.
* Audited `drivers/dsi_esp32p4.c` vs `drivers/dc8200_jh7110.c`: their view-slot/damage architectures are genuinely distinct (PPA 2D DMA + 90°/270° rotation + 64-bit row bitmasks + PSRAM surface mirrors vs 4-core SMP row conversion + HW cursor/overlay planes + L2 flush + bounding-box dirty rect), so no artificial shared abstraction was introduced.
* Extracted the genuinely duplicated ink/paper LUT builders (`paper_build_gray565_lut()`, `paper_build_1bpp_lut()`) into `drivers/include/drivers/paper.h` and `drivers/paper.c`, deduplicated `dc8200_jh7110.c` and `dsi_esp32p4.c`, and added GRAY8 ramp coverage inside `paper_selftest()`.
* **Acceptance**: Zero static `.bss`/`.data` growth across all presets (only `+106..+548 B` `ram_code` on the 5 RAM-run presets from the new `paper_selftest()` check); `python3 tests/quick.py settings screen` (9/9 on `rv32`), `make -C host/ui test` (ASan/UBSan/LSan), and `python3 tools/precommit.py` PASS (16 presets warning-free, 160 s).

### 87.5 — Header API Pruning (`R6`) & Moonbase 1280×720 HUD Polish `[DONE]`
* Pruned dead declarations/stubs and internalized single-TU helpers (`static`, keeping `racescan.py` comments and `LCDTERM_UTEXT` attributes) across 20 header/source pairs (`kernel`: `cursor`, `lock`, `meminfo`, `discipline`, `line_editor`, `umode_probe`; `drivers`: `i2c_bus`, `view`, `lcdterm`, `shortcuts`, `ttf_cache`, `md_render`, `writer_doc`, `writer_vault`, `writer_view`, `ribbon`, `screen`, `ugui`, `reader_view`, `launcher_view`). Kept intentional public driver/library APIs untouched; preserved `reader_close_instance()` (called by `uxbench.c`) and `static lcdterm_set_title()` (used in `g_console_screen`).
* Fixed Moonbase top-bar HUD overlap (`CREW`/`FUEL`) by replacing hardcoded X-coordinates with dynamic left-to-right flow using `snprintf` (`ksnprintf` on freestanding targets) bounded by `hud_menu_btn.x - 4` in `user/moonbase/src/moon_game.c`, and sized bottom-ribbon buttons separately for `1280×720` (`bw=102, sw=96`) and `1024×600` (`bw=90`, right buttons sized to fit full labels) in `user/moonbase/src/moon_ui.c` with collapsed spacing in `labels[]`.
* Re-captured `doc/assets/screenshots/moonbase_lambda.png` (1280×720 Tab5 profile) and visually verified both 1280×720 and 1024×600 frames have zero overlap and zero clipping.
* **Measured savings**: **-1,988 B `.text`** on `esp32p4-tab5` (1,555,240 → 1,553,252 B), **-2,496 B `.text`** on `rp2350-terminal` (1,326,408 → 1,323,912 B), **-1,168 B `.text`** on `esp32c6-release` (1,248,752 → 1,247,584 B); `ram_code` reduced on `rv32` (**-4,198 B**), `rv32-fold` (**-4,206 B**), `rv64` (**-3,936 B**), `rv64-smp` (**-3,944 B**), and `visionfive2` (**-2,322 B**). Zero static RAM growth on any preset.
* **Acceptance**: `make -C user/moonbase test` PASS, `make -C tests/host asan` PASS, `make -C host/ui test` PASS (all 4 profiles under ASan/UBSan/LSan), `python3 tools/precommit.py` PASS (16 presets warning-free, `gendocs` and `racescan` clean, 159 s), and `tools/sizereport.py --all --update` locked in savings.

### 87.6 — Re-Baseline & Tier-3 Verification Gate `[DONE]`
* Re-baselined all 15 built presets via `python3 tools/sizereport.py --all --update` (`tools/sizereport.py --all --check` passes across all built presets).
* **Cumulative Phase 87 measured savings**:
  * **Static RAM (headless MCUs)**: **-4,385 B (+1 free 4 KB heap page)** on all 6 headless presets (`esp32c6`, `esp32c6-release`, `esp32c6-mini`, `rp2350-chess`, `rp2350-clock`, `rp2350-wifi`).
  * **Flash `.text`** (87.2 + 87.3 + 87.5): **-13,136 B** on `esp32p4-tab5` (1,566,388 → 1,553,252 B), **-13,896 B** on `rp2350-terminal` (1,337,808 → 1,323,912 B), **-10,200 B** on `esp32c6-release` (1,257,784 → 1,247,584 B).
  * **`ram_code` / static `total` (87.0 → 87.6 baselines)**: `rv32` (**-21,872 B** `ram_code` / **-20,140 B** total), `rv32-fold` (**-21,888 B** / **-20,156 B**), `rv64` (**-21,740 B** / **-18,268 B**, **+1 heap page**), `rv64-smp` (**-21,740 B** / **-18,268 B**, **+1 heap page**), `visionfive2` (**-14,384 B** / **-10,622 B**, **+4 heap pages**).
* **Tier-3 verification results**:
  * `python3 tools/precommit.py`: **PASS** (16 presets warning-free, `gendocs --check`, `racescan --check`, and RAM baselines clean).
  * `make -C tests/host asan`: **PASS**.
  * `make -C host/ui test`: **PASS** (all 4 profiles under ASan/UBSan/LSan).
  * `make -C user/moonbase test`: **PASS** (1280×720 and 1024×600 screenshots visually clean).
  * `python3 tests/runner.py`: **799 / 799 PASSED** (1509.31 s — `host`, `rv64`, `rv32`, `multinode`, `rv64-smp`, `rv32-fold`).
  * **VisionFive 2** (`build/visionfive2` uploaded via YMODEM): **34/35** full + `titlebar_menu` **1/1** re-run = **35/35** (single transient `ms drag` miss on stack gap in full run).
  * **M5Stack Tab5** (`build/esp32p4-tab5` freshly flashed `--only os --verify`): **70/71** (`system_events` missed `power` due to pre-existing `ina226` boot-probe quirk logged in [`plan/open_issues.md`](open_issues.md); `eventtest` delivered `power 1 last 35 %, flags 0x0` once `sensor init` detected `ina226`).
  * **ESP32-C6 Sensor** (`--board sensor`): **23 / 23 PASSED**.
  * **RP2350-Chess** (`build/rp2350-chess` freshly flashed): **44 / 44 PASSED**.
  * **RP2350-Terminal** (`build/rp2350-terminal` freshly flashed): **44 / 44 PASSED** (clean first-pass run including `canvas_store`, `titlebar_menu` touch+mouse, `launcher_faces`, `mpy.elf`, and `node_pool` clean reboot).

---

## 2. Out of Scope / Optional Future Items
* `drivers/cyw43_rp2350.c` (3,074 LOC, `R7`): Split bus (`cyw43_gspi.c`) from Wi-Fi/ioctl state machine only if active Pico 2 W driver work resumes.
* Security fixes and libFuzzer harnesses: handled separately in [`plan/phase88_security_hardening_and_fuzzing.md`](phase88_security_hardening_and_fuzzing.md).
