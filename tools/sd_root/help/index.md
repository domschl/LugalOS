# LugalOS Documentation

Welcome to the documentation for **LugalOS**, a bare-metal, capability-isolated RISC-V microkernel operating system with Plan 9 IPC, exact Lisp algebra, on-device compilation, and horizontal tiling window ribbons.

---

## Documentation Structure

The documentation is organized into three comprehensive manuals, an Architecture Decision Record (ADR) repository, and a generated on-device help system:

```
doc/
|-- user/             User Manual: Day-to-day operation, shell, and applications
|-- admin/            Administrator Manual: Hardware presets, flashing, and networking
|-- dev/              System Programmer Manual: C & Lisp APIs, kernel internals, and testing
|-- history/          Architecture Decision Records (ADRs)
\-- assets/           Hardware photographs, diagrams, and terminal screenshots
```

* **[About LugalOS](about.md)**: High-level architecture overview, hardware targets, on-device tools, and system concepts.

---

## 1. [User Manual](user.md)

Guides for operating LugalOS interactively via terminals and serial consoles:

* **[Shell & Commands](shell.md)**: Interactive `lsh` shell, file manipulation, pipeline & redirection model, procfs/devfs navigation, job control.
* **[Text Editors](editors.md)** and **[Markdown Writer & Note Vault](writer.md)**: Full-screen Emacs editor (`e`), teletype line editor (`ed`), and Obsidian-style live-preview Markdown editor (`writer`).
* **[Window Ribbon & Terminal](ribbon.md)** and **[The Launcher](launcher.md)**: Horizontal tiling window manager, touch gestures, keyboard navigation (`Cmd+Left/Right`), Shortcuts/Files launcher, Settings app, split canvases, and screenshots.
* **[Chess Computer](chess.md)**: Operating the chess engine on RP2350 and display terminals, Lazy SMP dual-core search, TM1638 keypad controls, and game history.
* **[Computer Algebra System (CAS)](cas.md)**: Exact symbolic mathematics, canonical polynomial simplification, equation solving, series expansion, and plotting.
* **[Environmental Sensors & Telemetry](sensors.md)**: Autonomous sensor node operation, I2C environmental telemetry (BME280/BMP280), and MQTT 3.1.1 publishing.
* **[Z-Machine & Interactive Fiction](zmachine.md)**: Playing Infocom and v3 stories, split-screen canvas auto-mapper, and save slot persistence.
* **[Moonbase Lambda](moonbase.md)** & **[Ceres Alpha](ceres.md)**: 2D isometric lunar colony simulator and subterranean arcade scroller for ESP32-P4, VisionFive 2 HDMI, and Linux SDL3 host.
* **[Embedded Assistant (`ea`)](ea.md)**: Autonomous ReAct reasoning agent with on-device tool access (`lisp`, `sh`, `cc`, `help`).
* **[Ribbon Reader](reader.md)** & **[Spartan / Gemtext](spartan.md)**: Typographic Markdown/Gemtext/EPUB viewer and `spartand` hypermedia server.
* **[SSH-2 & Git Clients](ssh_and_git.md)**: Ed25519 keys, interactive SSH sessions, and Git over HTTP(S)/SSH.
* **[MicroPython (`mpy` / `python`)](python.md)**: Interactive REPL, soft-float `math`/`json`, `uasyncio`, `urequests` (HTTPS), `mip`, and `lugal.*` demos.

---

## 2. [Administrator Manual](admin.md)

Guides for hardware provisioning, flashing, networking, and storage:

* **[Hardware Presets Matrix](presets.md)**: Comparison of all supported silicon targets (RP2350, ESP32-P4, ESP32-C6, QEMU RV32/RV64).
* **[Firmware Flashing Guide](flashing.md)**: Step-by-step flashing procedures via `picotool`, `p4flash.py`, and `c6flash.py`.
* **[Consoles & Serial Connections](consoles.md)**: Dynamic TTY port mapping, CDC-ACM dual ports, CH343P/CP2102 baud rates (921600 on ESP32-P4), and modem control (DTR/RTS).
* **[Networking & Plan 9 Services](networking.md)**: 9P filesystem protocol, `p9sync.py` synchronization, `fuse-p9` host mounts, SLIP demultiplexing, and Wi-Fi / Ethernet setups.
* **[Identity & Security Records](identity.md)**: Board provisioning, credential storage (`idstore`), Wi-Fi PSK derivation, and mutual authentication.
* **[Storage & Filesystems](storage.md)**: MicroSD FAT32 formatting, flashfs ROM disks, and RAM disks.
* **[Updating Nodes over 9P](updates.md)**: A/B partition updates, trial booting, and rollback.
* **[HTTPS Certificates](tls.md)**: Your own certificate authority (`host/ca`), a node's key and certificate, and trusting the root on each system.
* **[Target Hardware & Board Reference Guides](boards.md)**: Operational guides for [VisionFive 2](visionfive2.md), [ESP32-P4-LCD-7B](esp32p4_lcd7b.md), [M5Stack Tab5](esp32p4_tab5.md), [ESP32-C6](esp32c6.md), and [RP2350](rp2350.md).

---

## 3. [System Programmer Manual](dev.md)

Guides for developing user-space applications and extending the LugalOS kernel:

### Part A: On-Device Application Development
* **[C Programming on LugalOS](c_programming.md)**: On-device compilation with `chibicc`, freestanding C subset (`lugal.h`), system call ABI, and ELF execution under PMP domains.
* **[Lisp Scripting & Extensions](lisp.md)**: LugalOS Scheme/Lisp dialect, zero-SRAM builtins in Flash `.rodata`, standard library modules, macros, and CAS extensions.
* **[Python Scripting (`mpy`)](python_scripting.md)**: MicroPython v1.24.1 U-mode runtime, soft-float ABI, and API reference for `lugal.*`, `machine`, and `socket`.

### Part B: Kernel & Driver Architecture
* **[Microkernel Architecture](architecture.md)**: Capability-style memory domains (PMP on NOMMU, Sv39 page tables on MMU), copy-always message channels (`chan_t`), and U-mode task isolation.
* **[Scheduler & SMP Multicore](scheduler.md)** & **[Concurrency](concurrency.md)**: Priority tiers, preemptive timer scheduling, cross-hart scheduler lock hand-off, ownership comments, `racescan.py`, and atomic primitives (`spinlock_t`, `ylock_t`).
* **[Tokenized Kernel Logging](logging.md)**: High-efficiency dictionary logging, `.rodata` format string pointers, varargs capturing in `klog_emit_tok()`, and deferred expansion via `klogd`.
* **[Driver Framework](drivers.md)** & **[UI Framework](ui_framework.md)**: Confined U-mode driver tasks, views, window events, input routing, `ugui`, `md_render`, `writer`, `file_dialog`, and `host/ui/` SDL3 runner.
* **[VisionFive 2 Acceleration](visionfive2_acceleration.md)**: DC8200 scanout, 4-core GEMM, HDMI/xHCI/NVMe tuning.
* **[Security Assessment & Strategy](security_assessment.md)**: Threat model, per-board isolation matrix, findings (`S1`-`S7`), and fuzzing/hardening roadmap.
* **[Board Porting Guide](porting.md)**: Adding new SoCs and boards, linker layouts, clock trees, stage 2 bootloaders, and XIP flash mapping.

### Part C: Testing Framework & QA
* **[Testing Guide](testing.md)**: Unit tests, ASan/UBSan host harnesses, automated QEMU regression runner (`tests/runner.py`), and hardware-in-the-loop silicon suites (`tests/hw/`).

### Part D: Wire & Interconnect Protocols
* **[The web admin transport](web_admin.md)**: 9P over WebSocket on HTTP and HTTPS, the endpoints, and the TLS 1.3 profile (`net/tls.c`).
* **[Protected 9P sessions](protected_9p.md)**: Integrity for 9P over TCP and WebSocket without TLS (`9P2000.lp`): key derivation, per-frame tags, test vectors, and why secrets stay off a readable link.
* **[LugalOS Link Protocol (LLP)](llp.md)**: Point-to-point link protocol multiplexing 9P filesystem calls and raw 802.3 Ethernet frames between coprocessors with credit-based flow control.

---

## 4. [Architecture Decision Records (ADRs)](adr.md)

Formal records documenting critical architectural choices, trade-offs, and historical rationale:

* **[ADR 001: Zero Floating-Point in Kernel / M-Mode](001_zero_floating_point.md)**
* **[ADR 002: Scheduler Lock Hand-Off Across Context Switches](002_sched_lock_handoff.md)**
* **[ADR 003: Tokenized Dictionary Logging in Kernel Ring](003_tokenized_kernel_logging.md)**
* **[ADR 004: Copy-Always Message Channels for IPC](004_copy_always_channels.md)**
* **[ADR 005: Zero SRAM Builtins in Flash .rodata](005_zero_sram_builtins.md)**
* **[ADR 006: Remote Administration Trust Model](006_remote_admin_trust_model.md)**
* **[ADR 007: Confining U-mode on the ESP32-C6 with the APM](007_c6_peripheral_confinement.md)**
* **[ADR 008: Folded Endpoints: a Driver Served in Its Callers' Context](008_folded_endpoints.md)**

---

## 5. On-Device Help System

All chapters from the User and Administrator manuals are automatically compiled by `tools/gendocs.py` into 78-column plain-text help files stored on device storage at `/sd0/help/` (and `/flash0/help/`).

On a running LugalOS terminal or serial console:
* Type `help` for an overview of shell commands.
* Type `help <topic>` or `man <topic>` to read interactive help with terminal paging and single-key `[1..9]` link jumps.
