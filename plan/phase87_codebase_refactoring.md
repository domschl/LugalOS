# Phase 87 — Codebase Refactoring, RAM Savings & Structural Hygiene

**Status: IN PROGRESS**  
**Milestone scheme**: `87.0`, `87.1`, `87.2`, `87.3`, `87.4`, `87.5`, `87.6`  
**Origin**: Follow-on plan generated from the Milestone `86.1` Refactoring Findings Register (`R1`–`R7`) and Milestone `86.3` visual audit in [`plan/phase86_quality_tests_docs_and_security_audit.md`](phase86_quality_tests_docs_and_security_audit.md).  
**Goal**: Reclaim static SRAM on headless MCUs, eliminate duplicated UI filesystem helpers, break up oversized monolithic files along clean seams, prune unused public declarations, and polish the Moonbase 1280×720 HUD layout — with zero behavioral regression across all presets.

---

## 1. Milestones

### 87.0 — Pre-Refactoring Test Stabilization & Bench Baseline `[DONE — available targets; RP2350 pending USB]`
* Establish a 100% green baseline **before** starting `87.1`–`87.5` refactoring so every board suite serves as a trustworthy regression signal:
  * **VisionFive 2 (`visionfive2`, `/dev/ttyUSB0`)**: Synced 37 files (845 KB, including `games/moonbase.pak` and updated `help/*`) via `tools/p9sync.py --vf2`; fixed `tests/hw/settings_app.py` warmth-10 endpoints (`5a26`/`eeb6`), `tests/hw/launcher_faces.py` dynamic shortcut base count, and `tests/hw/test_visionfive2.py` HID/cursor checks. Full `python3 tests/hw/test_visionfive2.py --build build/visionfive2`: **35/35 PASSED**.
  * **M5Stack Tab5 (`esp32p4-tab5`, `/dev/ttyACM0`)**:
    * Fixed real firmware bug in `drivers/screen.c:4320`: added missing `op != 'z'` exclusion to `overlays_redraw()`, cutting `ribbon list` with title-bar menu open from **11.21 s → 0.40 s** (28× faster; flashed `--only os --verify`).
    * Fixed `tests/hw/test_esp32p4.py` warmth-10 constants (`5a26`/`eeb6`) and `test_ribbon_slide_and_reader_smooth_scroll` keycodes (`\x1b[1;9D`/`\x1b[1;9C`/`\x1b[113;9u` + `cmd("key space")` / `cmd("key k")`).
    * Fixed `tests/hw/launcher_faces.py` scrollbar paging (`find_file()`) for HiDPI 1280×720 where `/sd0` shows 6 rows above the fold.
    * Results: `titlebar_menu` standalone **1/1**, full suite **68/71**, targeted re-runs of the 3 fixed tests (`launcher_faces`, `ribbon_slide`, `portrait_claims`) **3/3 PASSED** (**71/71 total**).
  * **ESP32-C6 Sensor Node (`--board sensor`, `/dev/ttyACM1`)**: Added `Console.wake()` sending `\x03\r` (Ctrl-C) in `tests/hw/test_esp32c6.py` to exit the auto-started app. `python3 tests/hw/test_esp32c6.py --board sensor`: **23/23 PASSED**.
  * **RP2350 Bench Boards (`rp2350-terminal`, `rp2350-chess`)**: *Not enumerated under `/dev/serial/by-id/`* — pending physical USB check before running `tests/hw/test_rp2350.py` and `tests/hw/test_sensor.py`.
  * **Full Tier-3 QEMU & Host Runner**: Configured/built `build/rv32-fold` and ran full `python3 tests/runner.py`: **799/799 PASSED** (1647 s, including `rv64`, `rv32`, `multinode`, `rv64-smp`, and `rv32-fold`).
  * *(Note: the `rv32` nested-trap stack-wrap crash on `launcher`→`python` remains homed in [`plan/phase88_security_hardening_and_fuzzing.md`](phase88_security_hardening_and_fuzzing.md) Milestone `88.0` / `S5`.)*
* **Acceptance**: Full `python3 tests/runner.py` (**799/799**) and all 3 connected bench boards (`visionfive2` **35/35**, `esp32p4-tab5` **71/71**, `esp32c6` sensor **23/23**) passed; `rp2350-terminal` and `rp2350-chess` pending USB attachment.

### 87.1 — Reclaim Static RAM from Headless `reader_view.c` (`R1`)
* `drivers/reader_view.c` (2,868 LOC) currently reserves **4,381 B of static RAM** even on headless presets (`esp32c6-release`, `rp2350-chess`, `rp2350-clock`) where no display reader exists.
* Gate `reader_view.c` static state strictly out of headless profiles (or move per-instance state to bulk/on-open allocation).
* **Acceptance**: `tools/sizereport.py --all --check` shows ~4.3 KB static RAM reduction on `esp32c6-release`, `rp2350-chess`, and `rp2350-clock`; `tests/quick.py reader` and `host/ui` pass.

### 87.2 — Extract Shared UI Path, Filter & Directory-Scan Helpers (`R3`)
* Deduplicate ASCII case-folding (`fd_lower`/`ascii_lower`), `ci_strcmp`/`ci_ends_with`, path join/normalize, extension filters, and `vfs_readdir()` scanning loops currently copied across:
  * `drivers/file_dialog.c` (825 LOC)
  * `drivers/writer_vault.c` (650 LOC)
  * `drivers/launcher_view.c` (1,872 LOC)
  * `drivers/shortcuts.c`
* Extract pure helpers into `drivers/ui_fs.c` (or extend `kernel/path.c`), keeping zero static RAM overhead.
* **Acceptance**: Reduced `.text` on `esp32p4-tab5` and `rp2350-terminal`; `make -C tests/host asan`, `make -C host/ui test`, and `tests/quick.py launcher reader writer` pass.

### 87.3 — Modularize Monolithic `kernel/shell.c` (`R2`)
* `kernel/shell.c` is 9,484 LOC with 184 static functions and 97 `cmd_*` handlers.
* Split command groups into focused modules (`shell_fs.c`, `shell_net.c`, `shell_hw.c`, `shell_diag.c`, `shell_ui.c`) dispatched via a sorted Flash `.rodata` command table searched with `bsearch()` (preserving zero SRAM overhead and `AGENTS.md` §1/§8 rules).
* **Acceptance**: All 15 presets build warning-free, `racescan.py --check` clean, `tests/quick.py` (all 12 groups) and `tests/runner.py` pass with zero behavioral change.

### 87.4 — Compositor & Core Module Seam Splits (`R4`, `R5`)
* Evaluate shared view-slot/damage-tracking helpers between `drivers/dsi_esp32p4.c` (4,004 LOC) and `drivers/dc8200_jh7110.c` (1,923 LOC), keeping SoC DMA/scanout paths cleanly separated.
* Split high-churn monolithic seams where beneficial:
  * `fs/vfs_server.c` (3,515 LOC): `/proc` formatters vs mount/dispatch core.
  * `drivers/ugui.c` (2,467 LOC): drawing primitives vs widgets/dialogs.
  * `drivers/screen.c` (4,356 LOC), `drivers/writer_view.c` (2,452 LOC), `drivers/reader_view.c` (2,868 LOC), `fs/fat32.c` (2,420 LOC), `kernel/console.c` (2,280 LOC) — split only where coupling actually impedes testing or maintenance.
* **Acceptance**: No Flash/SRAM regression; `make -C host/ui test`, `tests/quick.py`, and panel board suites pass.

### 87.5 — Header API Pruning (`R6`) & Moonbase 1280×720 HUD Polish
* Audit the 137 header-declared functions with ≤ 2 total occurrences repo-wide: distinguish intentional public APIs from dead internal helpers; make internal-only helpers `static` and remove genuinely dead stubs across all presets.
* Fix the minor HUD/ribbon label overlap captured in `doc/assets/screenshots/moonbase_lambda.png` (1280×720 Tab5 profile): top bar `CREW 4/4 (LS: ...)` overlapping `FUEL 0/0kg`, and bottom ribbon `1:SOLAR 10t`/`2:BATT 20t`/`3:CABLE` tight clipping.
* Re-capture `doc/assets/screenshots/moonbase_lambda.png` after fixing.
* **Acceptance**: `make -C user/moonbase test` passes; updated screenshot visually clean.

### 87.6 — Re-Baseline & Tier-3 Verification Gate
* Re-baseline improved static RAM / PSRAM footprints via `python3 tools/sizereport.py --all --update`.
* Run full Tier-3 verification: `python3 tools/precommit.py`, `make -C tests/host asan`, `make -C host/ui test`, `python3 tests/runner.py`, and all connected board suites (`test_visionfive2.py`, `test_esp32p4.py --board tab5`, `test_rp2350.py`, `test_esp32c6.py --board sensor`).

---

## 2. Out of Scope / Optional Future Items
* `drivers/cyw43_rp2350.c` (3,074 LOC, `R7`): Split bus (`cyw43_gspi.c`) from Wi-Fi/ioctl state machine only if active Pico 2 W driver work resumes.
* Security fixes and libFuzzer harnesses: handled separately in [`plan/phase88_security_hardening_and_fuzzing.md`](phase88_security_hardening_and_fuzzing.md).
