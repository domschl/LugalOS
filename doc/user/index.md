# LugalOS User Manual

[Documentation](../README.md) > **User Manual**

---

Welcome to the **LugalOS User Manual**. This guide covers interactive usage, daily shell operation, application software, and runtime tools on LugalOS workstations and terminals.

---

## Manual Chapters

1. **[Shell & Command Environment](shell.md)**
   * Launching commands, path resolution (`/system/bin`), background jobs, pipeline and redirection concepts.
   * Virtual filesystems: inspecting processes via `/proc/ps`, memory via `/proc/meminfo`, and hardware devices in `/dev/`.
2. **[Text Editors: Full-Screen & Line Editors](editors.md)** and **[Markdown Writer & Note Vault (`writer`)](writer.md)**
   * Full-screen interactive editor (`e`): Emacs-style keybindings, buffer editing, search, save, and exit.
   * Teletype line editor (`ed`): Standard line-oriented editing for headless or low-bandwidth serial links.
   * Obsidian-style live-preview Markdown editor (`writer`): single-file editing, directory-tree vaults, quick-switcher, and intra-vault links.
3. **[Window Ribbon & Terminal System](ribbon.md)** and **[The Launcher](launcher.md)**
   * The horizontal tiling window ribbon on 7" LCD displays (RP2350-LCD-7 and ESP32-P4-LCD-7B).
   * Touch gestures: window focus, panning, minimap tapping.
   * Keyboard shortcuts (`Cmd+Left/Right`, window splits), graphical canvases, and PBM screenshots.
   * The launcher's Shortcuts and Files faces: starting applications, browsing volumes, managing shortcuts.
   * The Settings app: backlight, paper warmth, text size, sound, input, power, network, storage.
4. **[LugalOS Chess Computer](chess.md)**
   * Interactive chess engine on RP2350 and display terminals.
   * Dual-core Lazy SMP parallel search, TM1638 keypad/LED controls, game storage, and opening book.
5. **[Computer Algebra System (CAS)](cas.md)**
   * Exact symbolic computation in pure Lisp without floating point.
   * Modular manuals: **[Algebra](algebra.md)** (simplification, equations, matrices), **[Calculus](calculus.md)** (derivatives, integrals, limits), and **[Plotting](plot.md)** (canvas graphics).
6. **[Environmental Sensors & Telemetry](sensors.md)**
   * Reading I2C temperature, humidity, pressure, and gas sensors.
   * Configuring autonomous telemetry nodes, filtering rules, and publishing over MQTT 3.1.1.
7. **[Z-Machine & Interactive Fiction](zmachine.md)**
   * Playing Infocom and modern Version 3 (.z3) interactive fiction classics.
   * Real-time split-screen auto-mapper (`zmap`): dynamic graph discovery, room positioning, detail and zoom overview modes.
   * Save slots (0-9), autosave, persistent sidecar `.map` files, and Lisp expression evaluation at the game prompt.
8. **[Ribbon Reader & Typographic Viewer](reader.md)**
   * Dedicated document reader for long-form Markdown (`.md`) and Gemtext (`.gmi`).
   * Proportional serif typography, Knuth Appendix G mathematical typesetting, tables, and touch navigation.
9. **[Spartan Protocol & Gemtext Hypermedia](spartan.md)**
   * Browsing hypermedia with `gem` and `reader`.
   * Running the sandboxed `spartand` server daemon on port 300.
10. **[Embedded Assistant & AI Agent (`ea`)](ea.md)**
    * Autonomous ReAct reasoning agent loop with on-device tool access (`lisp`, `sh`, `cc`, `help`).
11. **[Graphics & Algorithm Demos](demos.md)**
    * Ready-to-run interactive simulations: Rule 30/90/110 cellular automata and 3D Lorenz strange attractor.
12. **[Ceres Alpha: Subterranean Arcade Scroller](ceres.md)**
    * Fast-paced 2D arcade horizontal scroller on VisionFive 2 HDMI and ESP32-P4 displays (M5Stack Tab5 and LCD-7B).
    * Procedural caverns, search & rescue operations, 6-sector campaign, laser barriers, reactor meltdown, chiptune audio, and high-score persistence.
13. **[Moonbase Lambda: Isometric Lunar Colony Sim](moonbase.md)**
    * Freestanding 2D isometric colony simulation and city-builder on VisionFive 2 HDMI, M5Stack Tab5, ESP32-P4-LCD-7B, and Linux SDL3 host.
    * Fixed-point simulation, day/night solar/battery grid, life support, regolith quarrying, Act I survival and Act II trade/Starship progression.
14. **[SSH-2 & Git Clients](ssh_and_git.md)**
    * Generating Ed25519 keys (`ssh-keygen`), TOFU `known_hosts`, interactive `xterm-256color` SSH sessions and remote `exec`.
    * Local and remote Git workflows (`init`, `clone`, `add`, `commit`, `status`, `diff`, `log`, `checkout`, `fetch`, `pull`, `push`) over HTTP(S) and SSH.
15. **[MicroPython (`mpy` / `python`)](python.md)**
    * Interactive REPL, running `.py` scripts and `-m` modules, soft-float `math`/`json`, `uasyncio`, `urequests` (TLS 1.3 HTTPS), and `mip` package installation.

---

## On-Device Help Access

When working on a physical LugalOS terminal or serial console:
* Type `help` in the shell for a summary of built-in commands.
* Type `man <topic>` or `help <topic>` (e.g. `man chess` or `help shell`) to open the interactive help viewer with single-key link jumping and page scrolling.

---

**Navigation:** [<- Documentation Index](../README.md)
