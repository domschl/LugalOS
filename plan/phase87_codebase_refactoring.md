# Phase 87 — Codebase Refactoring, RAM Savings & Structural Hygiene

**Status: PLANNED**  
**Milestone scheme**: `87.0`, `87.1`, `87.2`, `87.3`, `87.4`, `87.5`, `87.6`  
**Origin**: Follow-on plan generated from the Milestone `86.1` Refactoring Findings Register (`R1`–`R7`) and Milestone `86.3` visual audit in [`plan/phase86_quality_tests_docs_and_security_audit.md`](phase86_quality_tests_docs_and_security_audit.md).  
**Goal**: Reclaim static SRAM on headless MCUs, eliminate duplicated UI filesystem helpers, break up oversized monolithic files along clean seams, prune unused public declarations, and polish the Moonbase 1280×720 HUD layout — with zero behavioral regression across all presets.

---

## 1. Milestones

### 87.0 — Pre-Refactoring Test Stabilization & Bench Baseline
* Establish a 100% green hardware baseline **before** starting `87.1`–`87.5` refactoring so every board suite serves as a trustworthy regression signal:
  * **VisionFive 2 (5 failures from 86.2)**:
    * Sync `/sd0/games/moonbase.pak` (`tools/p9sync.py`) and verify `moonbase micro`.
    * Update `test_usb_hid_keyboard_mouse` (verify with physical USB kbd/mouse or skip cleanly when no HID device is attached unless `--require-hid`).
    * Fix `test_cursor_engine_and_injection` (`Cursor reported`), `test_settings_app` (`warmth 10, warm ink: 0x3943` mismatch), and `test_launcher_faces` (shortcut tile expectation/order).
  * **M5Stack Tab5**: Diagnose and fix the `test_titlebar_menu` stall inside full `tests/hw/test_esp32p4.py --board tab5`.
  * **Remaining 3 Bench Boards**: Diagnose the `esp32c6` sensor console (`/dev/ttyACM1`, `--board sensor` -- note: board auto-starts an app blocking the shell, so `Ctrl-C` is required to return to `lsh>`, same for `rp2350-chess`) and update/verify `tests/hw/test_sensor.py`; run `tests/hw/test_rp2350.py` on `rp2350-terminal` (including `test_canvas_store` triage from `plan/open_issues.md`) and `rp2350-chess` once enumerated on USB.
  * **Full Tier-3 QEMU Runner**: Run `python3 tests/runner.py` (all targets) and pass cleanly.
  * *(Note: the `rv32` nested-trap stack-wrap crash on `launcher`→`python` remains homed in [`plan/phase88_security_hardening_and_fuzzing.md`](phase88_security_hardening_and_fuzzing.md) Milestone `88.0` / `S5`.)*
* **Acceptance**: Full `python3 tests/runner.py` and all connected bench hardware suites pass before `87.1` refactoring edits begin.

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
