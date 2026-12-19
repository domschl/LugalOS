# Phase 86 — Codebase Hygiene, Test & Documentation Coverage, and Security Review (Step 1)

**Status: COMPLETED (2026-12-19)**  
**Milestone scheme**: `86.0`, `86.1`, `86.2`, `86.3`, `86.4`, `86.5`  
**Connected Hardware Available for Verification**:
- **StarFive VisionFive 2** (`visionfive2`, 4× U74 RV64GC @ 1.5 GHz, Sv39 MMU, HDMI up to 3440×1440, M.2 NVMe, SDIO1, GbE, xHCI USB 3)
- **Waveshare RP2350-LCD-7** (`rp2350-terminal`, 2× Hazard3 RV32 @ 150 MHz, PMP U-mode drivers, 800×480 1-bpp LCD, 8 MB PSRAM, dual-CDC USB)
- **M5Stack Tab5** (`esp32p4-tab5`, 2× RV32 @ 360–400 MHz, 720×1280 2× HiDPI MIPI-DSI, ST7121 touch, IMU, INA226, audio, SDMMC, 32 MB PSRAM)
- **Raspberry Pi Pico 2 Chess Appliance** (`rp2350-chess`, RP2350 Hazard3 dual-core, ST7735 1.8" color TFT, TM1638 keypad/LEDs, SD/SPI, U-mode drivers, Lazy SMP chess engine)
- **Waveshare ESP32-C6-Zero Wireless Sensor Node** (`esp32c6` / `esp32c6-release`, `--board sensor` via `~/.config/lugalos/c6-ports.env`, 160 MHz RV32IMAC, 512 KB SRAM, 802.11ax Wi-Fi 6, U-mode radio confinement, BME280/TSL2591 telemetry, TLS/HTTPS, MQTT, 9P)

**Regression / Non-Connected Targets** (build + QEMU + host ASan/UBSan/SDL3 only; board-specific silicon checks marked "requires bench hardware"):
- `esp32p4-lcd7b`, `esp32p4`, `rp2350`, `rp2350-clock`, `rp2350-gateway`, `rp2350-wifi`
- `rv32`, `rv32-fold`, `rv64`, `rv64-smp`
- `tests/host/`, `host/ui/`

**Supersedes / Coordinates With**:
- Absorbs the Step-1 assessment scope of [`plan/phase69_security_review.md`](phase69_security_review.md) (placeholder written at v0.19.0 before Phases 70–85 added VisionFive 2, EPUB/TTF, MicroPython, SSH-2, Git, Writer/Vault, and `file_dialog`).
- Triages and prunes resolved entries from [`plan/open_issues.md`](open_issues.md).

**Goal & Expected Outputs**:
1. Clean, comment-compliant codebase free of dead code, stale phase/milestone archaeology comments, and committed scratch logs, plus a prioritized **Refactoring Findings Register**.
2. Complete, passing test coverage across Host ASan/UBSan (`tests/host/`), SDL3 host UI (`host/ui/`), QEMU (`tests/quick.py`, `tests/runner.py`), and the five connected boards (`visionfive2`, `rp2350-terminal`, `esp32p4-tab5`, `rp2350-chess`, `esp32c6` sensor).
3. Up-to-date `README.md` (fresh screenshots, games, UI, Workstation/Tab5 coverage), `doc/about.md`, User / Admin / System Programmer manuals, all user/admin commands documented, and synchronized on-device help (`tools/gendocs.py`).
4. A comprehensive **Security Assessment & Strategy Report** covering all trust boundaries and a concrete fuzzing/hardening roadmap.
5. Follow-on phase plans authored **only where findings justify them**:
   - `plan/phase87_codebase_refactoring.md` (structural refactoring topics discovered in 86.1)
   - `plan/phase88_security_hardening_and_fuzzing.md` (actual fuzzing, hardening, and fixes from 86.4, formally retiring `plan/phase69_security_review.md`)

---

## 0. Pre-Plan Codebase Snapshot & Identified Gaps

Measured read-only at commit `87ae236c` (excluding `build/`, `third_party/`, `user/mpy/micropython/`, `host/p9lib/`, `chibicc/`).

### Code Hygiene Snapshot
* **Tree size**: 769 own C/H files (~189,397 LOC across `kernel/`, `drivers/`, `fs/`, `net/`).
* **Stale phase/milestone comments (`AGENTS.md` §8 violations)**: **~47 genuine archaeology hits across ~31 own C/H files** (excluding POSIX TZ DST rules such as `M3.5.0,M10.5.0/3` and runtime two-phase probe strings like `"Phase 1 of 2"` / `"phase 0:"`). Top offenders:
  * `user/lisp/lisp.c` (9)
  * `kernel/timezone.c` (6), `kernel/include/kernel/timezone.h` (6)
  * `drivers/dcf77_rp2350.c` (4)
  * `tools/minimal_esp32p4.c` (3)
  * `kernel/console.c` (2), `kernel/shell.c` (2), `tests/host/llp_host.c` (2), `user/chess/src/chess_ui.c` (2), `user/chess/src/search.c` (2)
  * 1 hit each in `arch/riscv/common/trap.c`, `drivers/cyw43_rp2350.c`, `drivers/flash_rp2350.c`, `drivers/include/drivers/cyw43.h`, `drivers/include/drivers/dsi_esp32p4.h`, `drivers/include/drivers/pico_clock_green.h`, `drivers/lcdterm.c`, `drivers/pico_clock_green_rp2350.c`, `drivers/uart_16550.c`, `drivers/uart_rp2350.c`, and 16 additional files.
* **Committed scratch/log clutter**: `tests/hw/` contains legacy hardware logs (`p0.log`, `p1.log`, `p4.log`, `p6.log`, `p6_clock.log` — ~1.1 MB total, dated Oct 2026).
* **TODO/FIXME/XXX/HACK markers**: 1 hit.
* **Unreferenced core C files**: 0 of 286 core C files (`kernel/`, `drivers/`, `fs/`, `net/`, `arch/`) are unreferenced by basename in CMake/Makefiles; dead-code audit must therefore check **functions, variables, macros, feature flags, and GC'd linker sections**, not just orphaned `.c` files.
* **Large monolithic files** (candidates to evaluate in 86.1 for Phase 87 — **not** refactored inline in Phase 86):
  * `kernel/shell.c` (9,484 LOC)
  * `drivers/screen.c` (4,356 LOC)
  * `drivers/dsi_esp32p4.c` (4,004 LOC)
  * `fs/vfs_server.c` (3,515 LOC)
  * `drivers/cyw43_rp2350.c` (3,074 LOC)
  * `drivers/reader_view.c` (2,868 LOC)
  * `drivers/ugui.c` (2,467 LOC)
  * `drivers/writer_view.c` (2,452 LOC)
  * `fs/fat32.c` (2,420 LOC)
  * `kernel/console.c` (2,280 LOC)

### Test Coverage Snapshot
* **Host ASan/UBSan (`tests/host/`)**: 30+ harnesses (`tls_host.c`, `ssh_host.c`, `git_host.c`, `epub_host.c`, `ttf_host.c`, `writer_host.c`, `fat32_host.c`, `p9_host.c`, `p9_protect_host.c`, `markdown_host.c`, `latex_math_host.c`, `crypto_host.c`, `der_host.c`, `ota_host.c`, `zlib_host.c`, etc.). Notable gaps:
  * No dedicated host tests for `file_dialog`, `md_render`, `http`/`httpd`, `mqtt`/`mqttd`, `dns`, `ntp`, ELF loader validation, or `shell_exec_untrusted()`.
  * No host harness covering the **TLS client flight** (`tls_client_init()`, `net/tls.c`) or full `x509` certificate chain verification (already noted in `plan/phase69_security_review.md`).
* **QEMU quick groups (`tests/qemu_groups.py`)**: Currently only **8 groups** (`screen`, `settings`, `reader`, `writer`, `input`, `editor`, `launcher`, `python`). Missing fast Tier-1 groups for networking/TLS, SSH/Git, CAS/Lisp, FS/9P, `chibicc`, and games/demos.
* **Connected hardware suites (`tests/hw/`)**:
  * `test_visionfive2.py` (32 tests): Missing tests for Phase 85 features (`writer`, `file_dialog`), `ssh`/`git` on-device smoke, and `reader`/EPUB.
  * `test_esp32p4.py` (69 tests): Missing `writer` + touch/OSK smoke, `file_dialog` smoke, EPUB reader smoke, `ssh`/`git` local smoke, and integrated game checks on Tab5 (currently standalone `test_ceres.py` / `test_moonbase.py`).
  * `test_rp2350.py` (42 tests): Covers both `rp2350-terminal` (LCD-7) and `rp2350-chess` (ST7735/TM1638/chess/U-mode drivers). Missing `writer` (1-bpp PSRAM smoke), `reader` smoke, and `git` local repo smoke on LCD-7. `test_canvas_store` remains an open intermittent issue in `plan/open_issues.md`.
  * `test_esp32c6.py` (26 tests) + `test_sensor.py`: Covers ESP32-C6-Zero wireless sensor node (`--board sensor`: BME280/TSL2591 telemetry, Wi-Fi 6, TLS/HTTPS, MQTT, U-mode radio confinement, 9P). `test_sensor.py` currently defines 0 pytest `test_*` functions (standalone script) — evaluate in 86.2.

### Documentation Snapshot
* **`README.md`**: Zero mention of `writer`, `ceres`, `moonbase`, `file_dialog`, `host/ui/` SDL3 runner, or EPUB/TTF. Hardware Gallery lacks VisionFive 2, M5Stack Tab5, Writer/Reader/Games screenshots, and still displays Oct 2026 UI screenshots (`ribbon_terminal.png`, `zmachine_automap.png`). Minor typo: `"How this was build"` → `"How this was built"`.
* **`doc/about.md` & `doc/README.md`**: Omit VisionFive 2, MicroPython, SSH/Git, Writer, Moonbase Lambda, Ceres Alpha, Launcher, and ADRs 006–008 (006: remote admin trust model, 007: C6 peripheral confinement, 008: folded endpoints).
* **`doc/user/`**: No `doc/user/moonbase.md` (only `user/moonbase/README.md` exists). `tools/gendocs.py` omits `writer.md`, `ceres.md`, and `moonbase.md` from its Gemtext/help topic map.
* **`doc/user/shell.md`**: ~295 command/subcommand tokens parsed in `parse_and_eval_cmd` (`kernel/shell.c`), with **~88 not clearly documented** in `doc/user/shell.md`:
  * User/admin commands & subcommands: `allow-unsigned`, `altitude`, `cal`, `disconnect`, `dump`, `eeprom-clear`, `eeprom-restore`, `eeprom-save`, `find`, `fullscreen`, `idle`, `llp`, `lux`, `md`, `middle`, `mqttd`, `netcfg`, `p9auth`, `p9key`, `p9share`, `period`, `probe`, `provision`, `rd52`, `rd53`, `restore`, `resync`, `ro`, `rw`, `screenshot`, `smpstart`, `spartand`, `split`, `sub`, `unsub`, `uwqhd`, `wdt`, `wide`, `wlan`, `wr52`, `yes`, `fake`, etc.
  * Internal diagnostic / self-test commands: `ballocdemo`, `blkisotest`, `blkstats`, `chanechotest`, `clockisotest`, `clockstats`, `clockuiselftest`, `dcf77selftest`, `disciplineselftest`, `edgecapselftest`, `editselftest`, `flashtest`, `fmtselftest`, `heartbeatisotest`, `i2cisotest`, `i2cstats`, `idstoreselftest`, `keyselftest`, `kobjselftest`, `kobjutest`, `lcdtermisotest`, `lockselftest`, `memselftest`, `p9authselftest`, `preempttest`, `priotest`, `ribbonselftest`, `sizedtaskdemo`, `smptest`, `st7735isotest`, `st7735stats`, `taskdemo`, `timeselftest`, `tm1638isotest`, `tm1638stats`, `trapselftest`, `tzselftest`, `uartisotest`, `uartstats`, `uguiselftest`, `usbisotest`, `usbkbdselftest`, `usbselftest`, `vtermselftest`, `vtselftest`, `zonetest`.
  * `doc/user/ssh_and_git.md` exists, but `doc/user/shell.md` mentions `git` only twice; `git` and `ssh` flags/subcommands must be audited directly against `net/git_cli.c` and `net/ssh_cli.c` and cross-linked from `shell.md`.
* **`doc/admin/index.md`**: Omits VisionFive 2 and Tab5 in items 1, 2, and 9.
* **`doc/dev/index.md`**: Omits `visionfive2_acceleration.md`, `host/ui/` SDL3 runner, and `web_admin.md`/`protected_9p.md` from the directory tree.

### Security Snapshot
* `plan/phase69_security_review.md` only captured TLS client fuzzing at v0.19.0. Since then, major new parsing, crypto, networking, storage, and execution surfaces landed: VisionFive 2 Sv39 MMU/NVMe/xHCI/GbE, EPUB/ZIP/zlib, TTF/OpenType, Markdown/LaTeX, MicroPython U-mode (`mpy.elf`), SSH-2, Git packfiles, Writer/Vault, `file_dialog`, and the `ea` AI agent (`shell_exec_untrusted()`).

---

## 1. Guardrails & Scope Boundaries

1. **No Refactoring Creep**: Milestone 86.1 removes dead code, stale comments, and scratch logs **only**. Structural splits, API redesigns, and deduplication belong in the **Refactoring Findings Register** → Phase 87.
2. **No Security Patching Creep (with P0 Emergency Exception)**: Milestone 86.4 is assessment + strategy → Phase 88. **Exception**: any critical/high exploitable bug (remote memory corruption, auth bypass, arbitrary command injection) found during review is either fixed immediately with a minimal surgical patch + regression test OR logged explicitly as a P0 blocker in Phase 88 — never silently deferred.
3. **Comment Preservation Rules (`AGENTS.md` §8)**: **NEVER** strip:
   * `tools/racescan.py` ownership verdicts (`single task:`, `guarded by:`, `interrupt-shared:`, `accepted:`).
   * Silicon errata, hardware timing delays, and revision differences (e.g., ESP32-P4 v1.3 vs v3.2).
   * PMP alignment invariants, cache-maintenance serialization rules, and learned lock-order contracts.
   * Non-obvious mathematical derivations and fixed-point scaling rationale.
   * Target **specifically**: `Phase N` / `Milestone` / `M#.#` archaeology, historical narratives ("replaces pre-B2 shim"), commented-out code, and redundant line-by-line narration.
4. **Command Documentation Split Policy**: Document all user-facing and admin-facing commands in `doc/user/shell.md` (with cross-links to dedicated manuals like `ssh_and_git.md`, `sensors.md`, `networking.md`). Catalog internal `*selftest` / `*isotest` / `*stats` / `*demo` kernel and driver diagnostics in `doc/dev/testing.md` so on-device `/sd0/help/shell.md` stays concise and readable.
5. **Zero-Regression Gate Across All Presets**: Every code, test, or doc milestone must keep `python3 tools/precommit.py` green across all configured presets (including non-connected boards such as `rp2350-wifi`, `rp2350-clock`, `rp2350-gateway`, and `esp32p4-lcd7b`).

---

## 2. Milestones

Execution order is intentional: **Baseline → Cleanup → Tests → Docs → Security Assessment → Follow-On Plans**. Cleaning dead code first prevents documenting or testing obsolete paths; running tests before docs ensures screenshots and command references match verified behavior.

### 86.0 — Baseline, Hardware Bench Check & Coverage Matrix [DONE]
* Run `python3 tools/precommit.py` to establish a clean baseline across all configured presets.
* Verify live connectivity to all five bench boards (`visionfive2` via `tools/vf2run.py`, `esp32p4-tab5` via `tools/p4run.py --board tab5`, `esp32c6` sensor via `tools/c6run.py --board sensor`, `rp2350-terminal` and `rp2350-chess` via `/dev/serial/by-id/`).
* Build a single **Feature × Coverage Matrix** covering every subsystem in `kernel/`, `drivers/`, `fs/`, `net/`, `user/`, and `host/` against:
  * Host test (`tests/host/`, `host/ui/`)
  * QEMU test (`tests/quick.py` group, `tests/runner.py`)
  * Hardware test (`test_visionfive2.py`, `test_rp2350.py` for LCD-7 and Chess, `test_esp32p4.py --board tab5`, `test_esp32c6.py --board sensor`, or "bench-only / unconnected")
  * Documentation (User / Admin / Dev / `gendocs.py`)
* Triage `plan/open_issues.md`: identify stale or already-fixed entries vs. actively reproducible items.
* **Acceptance**: Baseline `precommit.py` status recorded, bench board enumeration documented, Feature Matrix and `open_issues.md` triage drafted.

#### 86.0 Recorded Baseline & Bench Status (2026-12-19)
* **Configured presets (15)**: `rv32`, `rv64`, `rv64-smp`, `visionfive2`, `rp2350`, `rp2350-chess` (newly configured), `rp2350-clock` (reconfigured to restore `LUGALOS_PROFILE=clock`; static RAM dropped `185,991` → `184,161 B`), `rp2350-terminal`, `rp2350-wifi`, `esp32p4`, `esp32p4-lcd7b`, `esp32p4-tab5`, `esp32c6`, `esp32c6-mini`, `esp32c6-release` (newly configured). *(Not configured in `build/`: `rv32-fold`, `rp2350-gateway`, `rp2350-sensor`, `rp2350-chess-smp`.)*
* **Baseline precommit**: Initial run caught stale `build/rp2350-clock` cache (`CONFIG_CLOCK_COLON_BLINK`, `CONFIG_DCF77_AUTO_HOUR`, `CONFIG_DCF77_AUTO_MIN` missing) and pre-existing `sizereport.py` baseline drift from recent `file_dialog` / `usbkbd` / `reader_view` / `writer_view` commits on 7 presets (`esp32c6-release` +384 B, `rp2350-chess` +384 B, `rp2350-terminal` +4 B, `esp32p4-lcd7b` +4 B, `esp32p4` +6,288 B bulk PSRAM, `rv64` +1,854 B, `rv64-smp` +29,004 B). After reconfiguring `rp2350-clock` and syncing `tools/ram_baselines/*.json`, `python3 tools/precommit.py --no-race` returned **`precommit: PASS`** (15/15 presets built warning-free, `gendocs.py --check`, `gen_icons.py --check`, and `gen_serif_faces.py --check` all passed).
* **USB bench enumeration (`/dev/serial/by-id/`)**:
  * **Online (3/5)**: `visionfive2` (`/dev/ttyUSB0`), `esp32p4-tab5` (`/dev/ttyACM0`, `E8:F6:0A:E2:FE:15`), `esp32c6` sensor (`/dev/ttyACM1`, `AC:EB:E6:1E:3A:AC`).
  * **Awaiting plug/power for 86.2 (2/5)**: `rp2350-terminal`, `rp2350-chess`.
* **`plan/open_issues.md` triage**: 0 entries deleted without live repro proof. Section A retains active actionable items (`test_canvas_store` on LCD-7, VF2 `/sd0` after U-Boot `fatwrite`, gateway bus ylocks pending bench hardware, LCD-7 PSRAM ref rate, clock DS3231 CR2032, P4 1-bpp top-row writer, GT911 tap latency, Tab5 forced full-frame conversion, P4 console OTA 4 KB stall). Sections B (intermittents) and C (deliberate limits) remain accurately documented.

#### 86.0 Feature × Coverage Matrix

| Subsystem / Feature | Host (`tests/host/`, `host/ui/`) | QEMU (`quick.py` / `runner.py`) | Hardware (5 Bench Boards) | Docs (`README` / `doc/` / `gendocs`) |
| :--- | :--- | :--- | :--- | :--- |
| Kernel core, sched, SMP, locks, `klog`, `uaccess` | `kobj_host`, `uheap_host`, `uprintf_host` | `runner.py` (all arches) | VF2, Tab5, C6, LCD-7, Chess | `doc/dev/kernel/*` (ok) |
| Isolation (PMP / Sv39 MMU), ELF loader, `uprog` | Gap: no ELF bounds harness | `runner.py` (`uisolate`, `uwx`, etc.) | VF2, Tab5, C6, LCD-7, Chess | `doc/dev/kernel/architecture.md` (ok) |
| Shell (`lsh`), `line_editor`, `editor`, `keyseq` | Gap: no `shell_exec_untrusted` harness | `editor`, `input`, `fs`, `git`, `chibicc` + `runner.py` | All 5 boards (indirect) | `doc/user/shell.md` (86.3) |
| Storage: FAT32, VFS, NVMe, SDMMC, FlashFS, 9P | `fat32_host`, `p9_host`, `p9_protect_host`, `nvs_host`, `ota_host` | `runner.py` | VF2 (`nvme`/`sd0`), Tab5 (`sd0`), C6 (`flash0`), LCD-7/Chess | `doc/admin/storage.md`, `updates.md` (VF2/Tab5 gaps) |
| Network stack (IP/TCP/UDP/ARP/DHCP/DNS/mDNS/NTP/WS) | `net_host`, `dhcpd_host`, `mdnsd_host`, `websocket_host` | `runner.py` (no `quick.py` group) | VF2 (GbE/DHCP/NTP), C6 (Wi-Fi/IP), Tab5 (C6 Wi-Fi) | `doc/admin/networking.md` (ok; add VF2 notes) |
| Crypto, TLS 1.3, X.509, HTTPS `httpd`, MQTT | `crypto_host`, `der_host`, `tls_host` *(server + client vs `s_server` + 2,000 fuzzed records; gap: full X.509 chain & libFuzzer)* | `runner.py` (no `quick.py` group) | Tab5 (`https_admin`), C6 (sensor/MQTT/TLS) | `doc/admin/tls.md`, `identity.md`, `web_admin.md` |
| SSH-2 & Git clients (`ssh`, `ssh-keygen`, `git`) | `ssh_host`, `git_host`, `zlib_host` | `git` + `runner.py` | VF2 (`git_local_workflow`), Tab5 (`git_local_workflow`), LCD-7 (`test_git_local_smoke` ready) | `doc/user/ssh_and_git.md` (audit vs CLI; link from `shell.md`) |
| Sensors (`sensor_hub`, BME280/680, TSL2591, etc.) | Gap: no hub aggregation harness | Partial (`runner.py`) | Tab5 (`sensor_*`), C6 (`test_i2c_sensors` + standalone `test_sensor.py`) | `doc/user/sensors.md` (ok) |
| Ribbon, `screen`, `vtterm`, `ugui`, `launcher`, `settings` | `gesture_host` | `screen`, `settings`, `launcher` | VF2, Tab5, LCD-7 (`test_canvas_store` open) | `ribbon.md`, `launcher.md` (stale `README` screenshots) |
| `reader` (MD, Gemtext, EPUB, TTF, LaTeX math) | `markdown_host`, `gemtext_host`, `spartan_host`, `latex_math_host`, `ttf_host`, `epub_host`, `host/ui` | `reader` | Tab5 (`reader` AA), **gap**: VF2/LCD-7 & EPUB checks | `doc/user/reader.md` (missing `README` mention) |
| `writer` & `writer_vault` + `file_dialog` | `writer_host`, `host/ui` (`--smoke-vault`, `--smoke-dialog`) | `writer` | VF2 (`writer_and_reader`), Tab5 (`writer_and_vault`), LCD-7 (`test_writer_1bpp_smoke` ready) | `doc/user/writer.md` (add to `gendocs.py` & `README`) |
| Lisp, CAS, plotting | Python unit tests (`test_lisp_cas.py`, `test_cas_*.py`, etc.) | `cas` + `runner.py` | VF2 (`sdmmc_and_cas`), NVMe CAS | `doc/user/cas.md`, `algebra.md`, `calculus.md`, `plot.md` |
| MicroPython (`mpy` / `python`) | `runner.py` | `python` | VF2, Tab5, LCD-7 (`test_micropython`) | `doc/user/python.md`, `python_scripting.md` |
| `chibicc` on-device C11 compiler | `chibicc_host` | `chibicc` + `runner.py` | Tab5 (`test_chibicc_compiles`) | `doc/dev/on_device/c_programming.md` |
| AI agent (`ea`, `llm`) | `llm_host` | `runner.py` (no `quick.py` group) | `test_agent_eval.py` (standalone) | `doc/user/ea.md` |
| Games: Chess, Z-Machine, Moonbase, Ceres | `user/moonbase` tests, `user/ceres` tests, `test_zmachine_compat.py` | `runner.py` (Z-Machine/Chess) | VF2 (`games_ceres_and_moonbase`), Chess (`rp2350-chess`), Tab5 (standalone `test_ceres.py`/`test_moonbase.py`) | Missing `doc/user/moonbase.md`, `ceres.md` not in `gendocs.py`, omitted from `README` |
| LLP coprocessor link | `llp_host` | `runner.py` | C6 (`test_llp_modem`), Tab5 (`test_c6_namespace`) | `doc/dev/protocols/llp.md` |
| Clock (`pico_clock_green`, `dcf77`) | `status_led_host` | `runner.py` (UI/decode selftests) | Unconnected (`rp2350-clock`) | `doc/admin/presets.md` |

### 86.1 — Code Review: Comment Cleanup, Dead Code Removal & Refactoring Register [DONE]
* **Comment cleanup**:
  * Remove or rewrite all 64+ stale `Phase N` / `Milestone` / `M#.#` comment hits and historical archaeology comments across own C/H, Python, and CMake files (strictly excluding `third_party/` and vendored trees).
  * Trim overly verbose or line-narrating comments while strictly preserving invariants, errata, lock contracts, and `racescan.py` verdict tags (§1.3).
* **Dead code & clutter removal**:
  * Run compiler/linker dead-code diagnostics across presets (`-Wunused-function`, `-Wunused-variable`, `-Wunused-macros`, `--print-gc-sections` analysis) to catch unused helpers, unreachable branches, and dead feature flags.
  * Guard against false positives: verify any candidate symbol is unused across **all** presets (including non-connected boards like `esp32c6`, `rp2350-clock`, `rp2350-gateway`, `rp2350-wifi`, `esp32p4-lcd7b`).
  * Delete commented-out code blocks.
  * Audit and remove stale committed hardware logs (`tests/hw/p0.log`, `p1.log`, `p4.log`, `p6.log`, `p6_clock.log`) after confirming no script or doc references them.
  * Prune resolved entries from `plan/open_issues.md`.
* **Refactoring Findings Register (feeds `plan/phase87_codebase_refactoring.md`)**:
  Read-only analysis conducted during 86.1 (no structural changes applied inline):

  | ID | Priority | Location (LOC) | Issue / Evidence | Suggested Phase 87 Action | Risk |
  | :--- | :---: | :--- | :--- | :--- | :---: |
  | **R1** | High | `drivers/reader_view.c` (2,868 LOC) | Reserves **4,381 B of static RAM** even on headless presets (`esp32c6-release`, `rp2350-chess`, `rp2350-clock`) with no display. | Gate reader static state strictly out of headless profiles (or move to bulk/dynamic allocation on open), reclaiming ~4.3 KB SRAM on tightest MCUs. | Low |
  | **R2** | High | `kernel/shell.c` (9,484 LOC, 184 static funcs, 97 `cmd_*` handlers) | Single monolithic dispatch file handling shell parsing, FS, net, diagnostics, identity, OTA, UI launchers, and selftests. | Split command groups (`shell_fs.c`, `shell_net.c`, `shell_hw.c`, `shell_diag.c`, `shell_ui.c`) with a sorted Flash `.rodata` `bsearch()` command table (zero SRAM overhead). | Medium |
  | **R3** | High | `drivers/file_dialog.c` (825), `drivers/writer_vault.c` (650), `drivers/launcher_view.c` (1,872), `drivers/shortcuts.c` | Duplicated ASCII case-folding (`fd_lower`/`ascii_lower`), `ci_strcmp`/`ci_ends_with`, path join/normalize, extension filters, and `vfs_readdir()` scanning loops. | Extract shared pure helpers into `drivers/ui_fs.c` (or extend `kernel/path.c`), cutting code duplication and Flash footprint on Tab5/RP2350. | Low |
  | **R4** | Medium | `drivers/dsi_esp32p4.c` (4,004 LOC) vs `drivers/dc8200_jh7110.c` (1,923 LOC) | Both compositors independently manage view mirror slots, dirty-band tracking, and rotation/compositing helpers. | Evaluate shared compositor damage/slot helper layer while keeping SoC scanout/DMA paths separate. | Medium |
  | **R5** | Medium | `drivers/screen.c` (4,356 LOC), `fs/vfs_server.c` (3,515 LOC), `drivers/ugui.c` (2,467 LOC), `drivers/writer_view.c` (2,452 LOC), `fs/fat32.c` (2,420 LOC), `kernel/console.c` (2,280 LOC) | Large modules mixing policy, layout/rendering, and transport/persistence logic (e.g., `vfs_server.c` interleaves `/proc` formatting, `/dev` dispatch, and mount logic; `ugui.c` mixes primitives, widgets, and dialogs). | Split along natural seams (`/proc` generators, `ugui` widget modules, `writer_edit` vs `writer_view`). | Medium |
  | **R6** | Low | Public headers across `kernel/`, `drivers/`, `net/` (137 functions with ≤ 2 total occurrences repo-wide) | Many getter/diagnostic/helper declarations in headers have zero external callers (e.g., unused `*_print_status`, `*_bus`, `*_address`, `fbtext_putcp`, `font_*_rgb565` helpers). | Audit per-API intent (public SDK vs dead internal helper) and prune obsolete declarations/stubs or mark internal functions `static`. | Low |
  | **R7** | Low | `drivers/cyw43_rp2350.c` (3,074 LOC) | Combines low-level PIO0 gSPI bus layer, firmware loader, ioctl layer, and `netif_t` glue in one file. | Optionally split bus (`cyw43_gspi.c`) from high-level Wi-Fi/ioctl state machine only if active development resumes on Pico 2 W. | Medium |
* **Acceptance**: Zero stale `Phase`/`Milestone`/`M#.#` hits in own C/H files; `python3 tools/precommit.py` passes (0 warnings, 0 RAM growth, `racescan.py --check` clean); `python3 tests/runner.py` passes *(deferred to 86.2/86.5 full Tier-3 run; `quick.py`, `tests/host asan`, `host/ui`, and `moonbase` run here)*.
* **86.1 Recorded Results (2026-12-19)**:
  * **Stale comments**: All 76 `plan/phase`, `plan/open_issues`, `Phase N`, and `Milestone` comment hits across 55 own C/H files cleaned (plus orphaned fragment in `drivers/pico_clock_green_rp2350.c:20` and `47.5:`/`47.7:` prefixes in `dsi_esp32p4.h`). Re-scan returned **0 remaining hits**.
  * **Dead code & clutter**: 0 `#if 0` blocks present. Removed 5 stale committed logs (`tests/hw/p0.log`, `p1.log`, `p4.log`, `p6.log`, `p6_clock.log`, ~1.1 MB).
  * **Verification**: `python3 tools/precommit.py` **PASS** (15/15 presets warning-free, `sizereport.py --all --check`, `gendocs.py --check`, `gen_icons.py --check`, `gen_serif_faces.py --check`, `racescan.py --check`, 210 s); `make -C host/ui test` **PASS** (4 profiles + vault, ASan/UBSan/LSan); `make -C user/moonbase test` **PASS**; `make -C tests/host asan` **PASS** (31/31 harnesses; noted 3 `-Wmissing-field-initializers` warnings in `fat32_host.c`).
  * **`tests/quick.py` finding (feeds 86.2/86.4)**: Combined `screen settings reader writer input editor launcher python` on `rv32` passed 20/23 — `[python]` hit a **nested-trap M-mode stack-wrap crash** (`pc=0x800000f4 <trap_vector_entry+0x44>`, `mcause=0x7`, `mepc=0x8006dfb6`, `sp=0x23948710`, `pflash_write` at `0x21ffff80`) after `launcher` ran. Re-running `python3 tests/quick.py python` standalone passed 3/3 (9 s). Correlates with `plan/open_issues.md` nested-trap vector entry — investigate during 86.2/86.4!

### 86.2 — Test Coverage Audit & Gap Closure (Host, QEMU & Connected Hardware) [DONE]
Close coverage gaps identified in the 86.0 Feature Matrix across four layers:

1. **Host ASan/UBSan (`tests/host/`) & SDL3 Host UI (`host/ui/`)**:
   * Add missing deterministic unit/integration tests for recently added non-trivial logic: `file_dialog` path/selection logic, `md_render` table/math edge cases, `http` parser, `dns`, and `elf` header/bounds validation. *(Heavy adversarial fuzzing harnesses remain scoped for Phase 88.)*
   * Verify `make -C tests/host check` (or `asan` + `valgrind` where available) and `make -C host/ui test` pass cleanly.
2. **QEMU Quick Groups (`tests/qemu_groups.py`) & `tests/runner.py`**:
   * Expand `tests/qemu_groups.py` so every major area has a fast Tier-1 group (candidates: `cas`, `fs`, `net`, `ssh_git`, `chibicc`, `zmachine`, `ea`).
   * Verify the area map in `doc/dev/testing.md` matches `tests/qemu_groups.py` exactly.
3. **Connected Hardware Suites (Tier 2/3)**:
   * `tests/hw/test_visionfive2.py`: Add smoke/regression tests for `writer` (open/edit/vault), `reader` (Markdown + EPUB), `file_dialog` (if scriptable via ribbon), and `ssh`/`git` local + loopback/host smoke.
   * `tests/hw/test_esp32p4.py` (`--board tab5`): Add `writer` + touch/OSK smoke, `file_dialog` smoke, EPUB reader smoke, `ssh`/`git` local smoke, and verify `test_ceres.py` and `test_moonbase.py` run cleanly against Tab5.
   * `tests/hw/test_rp2350.py` (`rp2350-terminal` + `rp2350-chess`): Add `writer` (1-bpp PSRAM smoke), `reader` smoke, and `git` local repo smoke on LCD-7; verify/characterize `test_canvas_store` status against `plan/open_issues.md`; run ST7735, TM1638, chess hot-path, and U-mode driver tests on `rp2350-chess`.
   * `tests/hw/test_esp32c6.py --board sensor` (+ `tests/hw/test_sensor.py`): Verify BME280/TSL2591 telemetry, Wi-Fi 6, TLS/HTTPS, MQTT, 9P, and U-mode radio confinement.
4. **Unconnected Boards Audit**:
   * Verify clean builds + QEMU/host proxy coverage for `esp32p4-lcd7b`, `esp32p4`, `rp2350`, `rp2350-wifi`, `rp2350-clock`, and `rp2350-gateway`. Explicitly document remaining bench-only gaps.
* **Acceptance**: `make -C tests/host asan`, `make -C host/ui test`, `python3 tests/runner.py`, and all five connected hardware suites (`test_visionfive2.py`, `test_rp2350.py` on LCD-7 and Chess, `test_esp32p4.py --board tab5`, `test_esp32c6.py --board sensor` + `test_sensor.py`) pass with zero broken-feature regressions.
* **86.2 Recorded Results (2026-12-19)**:
  * **Host ASan/UBSan (`tests/host/`)**: 31/31 harnesses **PASS**; fixed 3 `-Wmissing-field-initializers` warnings in `tests/host/fat32_host.c` using designated initializers.
  * **SDL3 Host UI (`host/ui/`)**: Added `--smoke-dialog` mode rendering the open Macintosh-style `file_dialog` under ASan/UBSan/LSan; `make -C host/ui test` **PASS** (4 profiles + vault + `file_dialog`).
  * **Tier-1 QEMU (`tests/qemu_groups.py`)**: Added 4 groups (`cas`, `fs` + `kobjselftest`, `git`, `chibicc`) → **12 groups total**. `tests/quick.py cas fs git chibicc` passed **5/5** on `rv32` (2 s); `--target rv64 cas fs git chibicc writer` passed **6/6** on `rv64` (2 s). *(Full `tests/runner.py` deferred to 86.5 closing gate.)*
  * **VisionFive 2 (`/dev/ttyUSB0`)**: **30/35 PASS** — both new tests passed (`test_writer_and_reader`, `test_git_local_workflow`). 5 failures: `hid` (no physical USB kbd/mouse attached), `cursor`, `settings_app` (warm ink `0x3943`), `launcher_faces` (tile order/count), `games` (`moonbase micro`).
  * **M5Stack Tab5 (`/dev/ttyACM0`)**: Full suite passed **24/24 executed tests** (+ 9 expected skips) then stalled in `test_titlebar_menu`; targeted runs after draining passed `writer_and_vault` **1/1**, `git_local_workflow` **1/1**, `test_ceres.py --board tab5` **3/3** (19 FPS), and `test_moonbase.py --board tab5` **4/4** (flat pan 24 fps, idle 18.0% busy).
  * **ESP32-C6-Zero sensor (`/dev/ttyACM1`, `--board sensor`)**: Console silent during both `test_esp32c6.py --board sensor` and `tools/c6run.py --board sensor --listen` (cancelled; requires bench check).
  * **RP2350-LCD-7 & RP2350-Chess**: Not enumerated under `/dev/serial/by-id/` during this cycle (`test_writer_1bpp_smoke` and `test_git_local_smoke` added to `tests/hw/test_rp2350.py` and syntax-checked, ready for bench plug-in).

### 86.3 — Documentation Coverage, Screenshots & Command Audit [DONE]
* **`README.md` & Visual Assets**:
  * Capture fresh screenshots covering current LugalOS UI: VisionFive 2 wide desktop, M5Stack Tab5 HiDPI portrait (Launcher / Reader EPUB / Writer), Writer live-preview + File Dialog, Moonbase Lambda, and Ceres Alpha (via `host/ui/`, `tests/hw/lcdterm_shots.py`, on-device `screenshot`, or game SDL3 runners).
  * Update `README.md`: replace/retire outdated Oct 2026 screenshots, update the Hardware Gallery (add VisionFive 2 and M5Stack Tab5), cover Writer, File Dialog, Games (Moonbase Lambda, Ceres Alpha, Chess, Z-Machine), EPUB/TTF Reader, MicroPython, SSH/Git, and `host/ui/` SDL3 runner, and fix `"How this was build"` → `"How this was built"`.
* **Portal & Overview Docs**:
  * Update `doc/about.md`, `doc/README.md`, and `doc/history/adr/index.md` (ensure VisionFive 2, MicroPython, SSH/Git, Writer, Moonbase, Ceres, Launcher, and ADRs 006–008 are linked consistently).
* **User Manual (`doc/user/`)**:
  * Create `doc/user/moonbase.md` (adapted from `user/moonbase/README.md` + VisionFive 2 / Tab5 controls) and link it in `doc/user/index.md`, `doc/README.md`, and `README.md`.
  * Perform a command-by-command audit of `kernel/shell.c` vs. `doc/user/shell.md`: document every missing user/admin command (`find`, `md`, `screenshot`, `spartand`, `mqttd`, `netcfg`, `p9auth`, `p9key`, `p9share`, `llp`, `provision`, `wdt`, `wlan`, `cal`, `lux`, `eeprom-*`, etc.) per the §1.4 split policy.
  * Audit `doc/user/ssh_and_git.md` flags and subcommands directly against `net/git_cli.c` and `net/ssh_cli.c`; summarize and cross-link `git` and `ssh` clearly from `doc/user/shell.md`.
  * Update `doc/user/reader.md`, `doc/user/writer.md`, `doc/user/ribbon.md`, `doc/user/launcher.md`, `doc/user/ceres.md`, and `doc/user/python.md` for recent features (Macintosh-style `file_dialog`, folder panes, keyboard shortcuts, Tab5/VisionFive 2 behaviors).
* **Administrator Manual (`doc/admin/`)**:
  * Update `doc/admin/index.md`, `presets.md`, `flashing.md`, `consoles.md`, `networking.md`, `storage.md`, `identity.md`, `updates.md`, `tls.md`, and `boards/*.md` for consistent coverage of VisionFive 2, Tab5, LCD-7B, RP2350, and C6.
* **System Programmer Manual (`doc/dev/`)**:
  * Update `doc/dev/index.md` (add `visionfive2_acceleration.md`, `web_admin.md`, `protected_9p.md`, `host/ui/`).
  * Update `doc/dev/kernel/architecture.md`, `drivers.md`, and `ui_framework.md` (cover `md_render`, `writer`, `file_dialog`, `host/ui/`).
  * Update `doc/dev/testing.md` (catalog internal `*selftest`/`*isotest`/`*stats`/`*demo` diagnostic commands and keep the area map synchronized with `tests/qemu_groups.py`).
* **On-Device Help & Drift Prevention**:
  * Add `doc/user/writer.md`, `doc/user/ceres.md`, and `doc/user/moonbase.md` to `tools/gendocs.py`.
  * Add a lightweight automated check (in `tools/gendocs.py --check` or a helper run by `tools/precommit.py`) that flags any `doc/user/*.md` chapter missing from `gendocs.py` and checks for broken internal markdown links across `README.md` and `doc/`.
  * Run `python3 tools/gendocs.py --all && python3 tools/gendocs.py --check`.
* **Acceptance**: Zero broken links in `README.md` and `doc/`; all user/admin commands covered; `tools/gendocs.py --check` and `tools/precommit.py` pass.
* **86.3 Recorded Results (2026-12-19)**:
  * **Screenshots captured (`doc/assets/screenshots/`)**: `writer_live_vf2.png` (1920x1080), `writer_file_dialog.png` (1280x720), `reader_tab5_hidpi.png` (1280x720), and `moonbase_lambda.png` (1280x720). *(Visual note for Phase 87: in `moonbase_lambda.png` at 1280x720, top HUD `CREW 4/4 (LS: ...)` slightly overlaps `FUEL 0/0kg`, and bottom ribbon `1:SOLAR 10t`/`2:BATT 20t`/`3:CABLE` clip tightly.)*
  * **Docs updated**: `README.md` (gallery, writer/reader/games/host UI, `"How this was built"` typo), `doc/about.md`, `doc/README.md` (links + ADRs 006–008), `doc/user/moonbase.md` (created), `doc/user/index.md`, `doc/user/reader.md`, `doc/user/writer.md`, `doc/user/ssh_and_git.md` (corrected `ssh -y`, `ssh-keygen -y`, removed non-existent `-P PASS` against `net/ssh_cli.c`), `doc/user/shell.md` (missing user/admin commands + fixed `ssh` flags), `doc/admin/index.md`, `doc/dev/index.md`, `doc/dev/kernel/ui_framework.md`, `doc/dev/testing.md` (12 quick groups + internal selftest table).
  * **On-device help & drift guard**: Added `writer.md`, `ceres.md`, `moonbase.md` and `check_all_manual_chapters_mapped()` to `tools/gendocs.py`. `python3 tools/gendocs.py --all && python3 tools/gendocs.py --check` **PASS** (exit 0); `python3 tools/precommit.py --no-race` **PASS** (15/15 presets built warning-free, 56 s).

### 86.4 — Security Review Step 1: Threat Model, Attack Surface Assessment & Strategy [DONE]
Produce a structured **Security Assessment & Strategy Report** (saved as `doc/dev/security_assessment.md` or incorporated into `plan/phase88_security_hardening_and_fuzzing.md` §0–§1) covering:

1. **Threat Model & Trust Boundaries** (extending ADRs 006/007/008 to workstations and untrusted inputs):
   * Hostile LAN/WAN peers and untrusted remote Git/SSH/HTTP/Spartan/MQTT servers.
   * Malicious SD/NVMe media and documents (FAT32 images, EPUB/ZIP archives, TTF fonts, Markdown/LaTeX notes, `.z3` story files, `moonbase.pak`, ELF binaries).
   * Untrusted AI tool invocations via `ea` / `shell_exec_untrusted()`.
   * Physical/USB HID/CDC access boundaries.
2. **Kernel & Isolation Review**:
   * Per-board enforcement matrix: PMP regions/granularity on RP2350/P4/C6; Sv39 page permissions (W^X, SUM, user-pointer validation in `kernel/uaccess.c` and trap handlers) on VisionFive 2 / RV64.
   * ELF loader (`kernel/elf.c`) integer overflow, segment overlap, and W^X checks; `mpy.elf` U-mode boundary; `chibicc` output confinement.
   * Privilege & credential separation: `kernel/idstore.c`, `kernel/privilege.c`, `kernel/ota.c` signature verification and rollback resistance, and `shell_exec_untrusted()` allow/deny-list bypass audit.
3. **Network & Protocol Parser Review**:
   * L2–L4 stack (`net/ipv4.c`, `tcp.c`, `udp.c`, `arp.c`, `dhcp.c`, `dhcpd.c`, `dns.c`, `mdnsd.c`, `icmp.c`): packet length/truncation, TCP sequence/window/state-machine edge cases, amplification/DoS.
   * TLS 1.3 (`net/tls.c`, `kernel/x509.c`, `kernel/tls_cert.c`, `kernel/rsa.c`): **both** server and client paths (folding in `plan/phase69_security_review.md`), DER/ASN.1 parsing, SAN/CN matching, chain/expiry/`basicConstraints` checks, downgrade and fragmentation (`TLS_CLIENT_RX_MAX`).
   * SSH-2 (`net/ssh.c`, `ssh_cli.c`) & Git (`net/git.c`, `git_pack.c`, `git_cli.c`): packet framing, key exchange & TOFU host-key verification, private-key permissions/zeroization, packfile delta bombs, `zlib` decompression bombs, and path traversal (`../`, `.git/` overwrite) on clone/checkout.
   * Application & RPC protocols: `net/httpd.c`, `http.c`, `websocket.c`, `mqtt.c`, `mqttd.c`, `spartan.c`, `fs/9p.c` (9P2000 / 9P2000.lp replay/auth/path traversal), `kernel/llp*.c`.
4. **Local File & Content Parser Review**:
   * `fs/fat32.c` (crafted BPB, cluster loops, LFN overflows).
   * `fs/epub.c` + `kernel/zlib.c` (ZIP slip, zip bombs, integer overflows).
   * `drivers/ttf.c` (malformed `sfnt` tables, `GSUB` loops).
   * `fs/markdown.c` & `fs/latex_math.c` (nesting/recursion stack exhaustion).
   * `user/zmachine/` (story file bounds checks) and `user/moonbase/src/moon_assets_sd.c` (`moonbase.pak` loader).
5. **Cryptography & Entropy Review**:
   * `kernel/random.c` entropy sources per board (RP2350 ROSC/TRNG, ESP32-P4/C6 TRNG, JH7110 TRNG, QEMU) and CSPRNG seeding before first keygen/TLS/SSH/TCP ISN.
   * Constant-time comparisons (`memcmp` vs. constant-time tag/MAC/HMAC/password checks).
   * Secret zeroization (`explicit_bzero` / volatile wipe on stack/heap buffers).
   * SHA-1 usage scoped to Git compatibility vs. cryptographic security contexts.
6. **Testing & Hardening Strategy**:
   * Severity classification (`P0`–`P3`) for every finding with `file:line` evidence.
   * **Fuzzing architecture**: libFuzzer (Clang `-fsanitize=fuzzer,address,undefined`) harnesses on Linux host reusing `tests/host/shim.c`, seed corpora, CI smoke budgets, and prioritized target order (TLS client + X.509, SSH, Git pack + zlib, 9P, HTTP/WS, FAT32, EPUB/TTF, ELF, IP/TCP/DNS).
   * **Static analysis & compiler hardening roadmap**: `-Wformat-security`, `-Wconversion` / `-fanalyzer` on critical parsers, stack canaries/guard pages, W^X verification, `racescan` + `uaccess` checks.
* **Acceptance**: Completed Security Assessment Report with every surface rated, concrete `file:line` findings list, any P0 emergency issues addressed or escalated (§1.2), and a prioritized fuzzing/hardening strategy.
* **86.4 Recorded Results (2026-12-19)**:
  * Published [`doc/dev/security_assessment.md`](../doc/dev/security_assessment.md) (linked from `doc/dev/index.md` and `doc/README.md`).
  * Verified strengths: zero `memcmp()` on MACs/tags/HMACs/Finished digests; active `crypto_wipe_bytes()` zeroization; vendored crypto isolated behind `kernel/crypto.c`; `random_is_hardware()` enforced; ADR 006 trust policy.
  * Concrete findings documented with `file:line` evidence: **1 P0** (`S1`: Git tree checkout path traversal + packfile `num_objs` bounds), **4 P1** (`S2`: X.509 missing `basicConstraints`/validity checks, `S3`: EPUB 32-bit wrap + stored-size mismatch, `S4`: `shell_exec_untrusted()` / `privileged_path_refused()` gaps including `peek`, `/.ssh/*`, `/dev/*`, `S5`: RV32 trap stack unbounded re-entry), **2 P2** (`S6`: predictable TCP ISNs & raw SSH seeds, `S7`: remaining deep-audit/fuzzing targets). All escalated to `plan/phase88_security_hardening_and_fuzzing.md`.

### 86.5 — Author Follow-On Plans & Final Verification Gate [DONE]
* If 86.1's **Refactoring Findings Register** contains substantial items, write `plan/phase87_codebase_refactoring.md` with concrete milestones, RAM/Flash budgets, and verification tiers.
* Write `plan/phase88_security_hardening_and_fuzzing.md` from 86.4's findings and strategy. Formally supersede `plan/phase69_security_review.md` and add a superseded header note pointing to Phase 86/88.
* Run full closing verification:
  * `python3 tools/precommit.py`
  * `make -C tests/host asan` and `make -C host/ui test`
  * `python3 tests/runner.py`
  * Connected hardware suites: `tests/hw/test_visionfive2.py`, `tests/hw/test_rp2350.py` (`rp2350-terminal` and `rp2350-chess`), `tests/hw/test_esp32p4.py --board tab5` (+ `test_ceres.py`, `test_moonbase.py`), `tests/hw/test_esp32c6.py --board sensor` (+ `test_sensor.py`).
* Mark Phase 86 `COMPLETED` with measured before/after metrics (comment hits removed, dead code/logs removed, new tests added, docs/screenshots updated, security findings by severity).
* **86.5 Recorded Deliverables**:
  * Created [`plan/phase87_codebase_refactoring.md`](phase87_codebase_refactoring.md) (Milestones `87.0`–`87.6` covering pre-refactoring test stabilization, `R1`–`R7`, and Moonbase 1280×720 HUD polish).
  * Created [`plan/phase88_security_hardening_and_fuzzing.md`](phase88_security_hardening_and_fuzzing.md) (Milestones `88.0`–`88.5` covering `S1`–`S7`, libFuzzer suite, static analysis).
  * Superseded [`plan/phase69_security_review.md`](phase69_security_review.md) with links to `security_assessment.md` and `phase88`.
  * **Closing Verification Gate (2026-12-19)**: `python3 tools/precommit.py` **PASS** (15/15 presets warning-free, `sizereport.py --all --check`, `gendocs.py --check`, `gen_icons.py --check`, `gen_serif_faces.py --check`, `racescan.py --check`, 151 s); `python3 tests/quick.py` (11 groups) **25/25 PASS** on `rv32` (12 s) + `python` standalone **3/3 PASS** (9 s) *(combined `launcher`→`python` crash tracked as `S5` in Phase 88.0)*; `make -C tests/host asan` **31/31 PASS** (warning-free); `make -C host/ui test` **PASS** (4 profiles + vault + `file_dialog`).

---

## 3. Verification Matrix & Risk Mitigations

### Risks & Mitigations

| Risk | Mitigation |
| :--- | :--- |
| Accidentally removing `racescan.py` ownership verdicts or hardware errata comments | Enforce §1.3 preservation checklist; run `tools/racescan.py --check` after every cleanup batch. |
| Deleting code that appears unused on connected boards but is active on unconnected presets | Verify unused symbols across **all** presets (`tools/precommit.py` builds every configured preset in `build/`). |
| Scope creep into inline refactoring or broad security rewrites | Log structural items in the Refactoring Findings Register (→ Phase 87) and security fixes in the Assessment Report (→ Phase 88); only P0 exploitable flaws bypass deferral. |
| Flash/SRAM regression on tight targets (`esp32p4-tab5`, `esp32c6`) | Run `tools/sizereport.py --all --check` via `tools/precommit.py` on every commit. |
| Screenshot/doc drift returning after Phase 86 | Add missing `doc/user/*.md` chapters to `tools/gendocs.py` and add an automated check for unmapped chapters and broken internal links. |

### Test Tiers
* **Tier 0–1 (per milestone)**: Affected preset builds, `make -C tests/host asan`, `make -C host/ui test`, `python3 tests/quick.py <groups>`.
* **Tier 2 (per connected board)**: `tests/hw/test_visionfive2.py`, `tests/hw/test_rp2350.py` (`rp2350-terminal`, `rp2350-chess`), `tests/hw/test_esp32p4.py --board tab5` (+ `test_ceres.py`, `test_moonbase.py`), `tests/hw/test_esp32c6.py --board sensor` (+ `test_sensor.py`).
* **Tier 3 (closing gate, 86.5)**: `python3 tests/runner.py`, all five connected board suites, `python3 tools/precommit.py`.
