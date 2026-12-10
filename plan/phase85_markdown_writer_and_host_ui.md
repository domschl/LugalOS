# Phase 85 — Obsidian-Style WYSIWYG Markdown Writer, Shared Renderer & Linux SDL3 Host UI

**Status: COMPLETED**  
**Target Hardware**:
- **Primary**:
  - Waveshare RP2350-LCD-7 (`rp2350-terminal`, 800×480 1-bpp, 8 MB PSRAM)
  - Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (`esp32p4-lcd7b`, 1024×600 `GRAY8`, 32 MB PSRAM)
  - M5Stack Tab5 (`esp32p4-tab5`, 720×1280 2× HiDPI `GRAY8`, 32 MB PSRAM)
  - StarFive VisionFive 2 (`visionfive2`, HDMI up to 3440×1440 `GRAY8`, 8 GiB LPDDR4)
- **Host Target**: Linux x86_64 native SDL3 runner (`host/ui/`, SDL3 3.4+) for `reader` and `writer` with `--profile rp2350|lcd7b|tab5|vf2` simulation and ASan/UBSan/Valgrind support.
- **Regression Targets**: Headless and RAM-constrained presets (`esp32c6`, `rp2350`, `rp2350-clock`, `rp2350-wifi`, `rp2350-gateway`) must incur zero Flash/SRAM regression (`WRITER` disabled), plus QEMU (`rv32`, `rv32-fold`, `rv64`, `rv64-smp`) and `tools/precommit.py`.

**Follows**: Phase 61 (restricted Markdown engine), Phase 71 (view framework, `ugui`, compositor, checkpoints), Phase 78 (TTF engine, OpenType shaping, book reader), Phase 84 (VisionFive 2 wide desktop).

**Goal**: Build a `writer` ribbon application (`RIBBON_WIN_WRITER`) sharing typography, tables, and Knuth Appendix G math rendering with `reader`. It supports both single-file editing (`writer /sd0/notes/todo.md`) and Obsidian-style directory-tree note vaults (`writer /sd0/notes`) with live preview—showing raw Markdown while editing a unit and rendering it as soon as the cursor leaves it—backed by platform-scaled resource limits and a Linux SDL3 host build for `reader` and `writer`.

---

## 0. Hardware Budgets, Codebase Audit & Platform-Dependent Resource Scaling

### Measured Target Budgets (Current Builds)

| Target | Display / Surface | RAM / PSRAM Headroom | Flash / OTA Slot Headroom | Key Design Implication |
| :--- | :--- | :--- | :--- | :--- |
| **`rp2350-terminal`** | 800×480 **1-bpp** (`drivers/lcd7_rp2350.c`) | 512 KB SRAM (~196 KB static `.data`/`.bss`) + **8 MB PSRAM** (~240 KB `BULK_BSS`) | ~1.18 MB / 4 MB Flash | Place document buffer, block index, undo ring, and vault list in `BULK_BSS` / `palloc_pages_bulk()`. **Skip `aa_buf` allocation on 1-bpp panels** (saving ~1.6 MB PSRAM per window and avoiding redundant 8-bpp rasterization). Incremental dirty-band redraws are essential for snappy typing at 150 MHz. |
| **`esp32p4-lcd7b`** | 1024×600 `GRAY8` (1×) | 32 MB PSRAM (~2.0 MB `BULK_BSS`) | ~1.70 MB / 2.00 MB slot A | Ample CPU and PSRAM; ~300 KB OTA slot margin. |
| **`esp32p4-tab5`** | 720×1280 `GRAY8` (2× HiDPI) | 32 MB PSRAM (~2.1 MB `BULK_BSS`) | **1,835,444 B / 1,966,080 B (`LUGALOS_P4_OSIMAGE_SIZE`, ~128 KB headroom)** (`cmake/flash_layout_esp32p4.cmake`) | **Tightest Flash constraint before Milestone 85.0.** Milestone 85.0 frees ~325 KB on Tab5 (~455 KB headroom) and ~258 KB on LCD-7B / VisionFive 2. Sharing `md_render`, `fs/markdown.c`, `fs/latex_math.c`, `drivers/latex_layout.c`, `drivers/ugui.c`, and font tables keeps incremental `.text` to ~25–45 KB with near-zero `.rodata`. |
| **`visionfive2`** | HDMI `GRAY8` (up to 3440×1440), 4× U74 @ 1.5 GHz | 8 GiB LPDDR4 | No Flash constraint | Full multi-window desktop experience with USB keyboard + mouse. |

### Codebase Constraints Identified During Audit

1. **Monolithic Reader Rendering (`drivers/reader_view.c`)**: `reader_view.c` (2,663 lines) interleaves file streaming (`vfs_pread`), EPUB/Spartan/TOC management, and Markdown/table/math layout and rendering (`render_wrapped_spans()`, `render_display_math()`). Extracting the rendering core into a shared module (`drivers/md_render.c`) avoids duplicating ~1,000+ lines of layout/font/math code and guarantees visual parity between `reader` and `writer`.
2. **Hardcoded View Slot Caps (`drivers/include/drivers/screen.h`, compositors)**:
   - `SCREEN_MAX_READERS` is hardcoded to `4u` in `drivers/include/drivers/screen.h`, and that pool is shared across all views (Launcher, Readers, Settings, LispUI, and the new Writer).
   - Both `drivers/dsi_esp32p4.c` (`rids[4]`, `g_mirror[4]`, `sn->rx0[4]`) and `drivers/dc8200_jh7110.c` (`rids[4]`, `g_srf_tag[2][4]`) hardcode visible-view array sizes to `4`.
3. **4-Bit View Tag Encoding (`drivers/include/drivers/lcdterm.h`)**: `LCDTERM_VIEW_TAG(type, inst)` packs `type` (`0..15`) and `inst` (`0..15`) into 8 bits (`uint8_t`). `RIBBON_WIN_WRITER = 8` and up to 16 view slots fit cleanly without changing tag width.
4. **Line-at-a-Time Markdown Parser (`fs/markdown.c`)**: `md_parse_line()` parses one line at a time (`MD_LINE_TABLE_ROW`, `MD_LINE_TABLE_SEP`, etc.) without grouping multi-line table blocks or recording raw `[start, end)` byte offsets on `md_span_t`.

### Platform-Dependent Resource Scaling Matrix

Resource limits should be derived from platform capabilities rather than fixed magic numbers across all boards:

| Parameter | Headless (`esp32c6`, `rp2350` w/o LCD) | `rp2350-terminal` (8 MB PSRAM, 1-bpp) | `esp32p4-lcd7b` / `esp32p4-tab5` (32 MB PSRAM, `GRAY8`) | `visionfive2` (8 GiB LPDDR4) & Linux SDL3 Host |
| :--- | :---: | :---: | :---: | :---: |
| **`SCREEN_MAX_READERS`** (shared view slots) | `1` | `4` | `6` | `8` (or `12` on Host/VF2) |
| **`SCREEN_MAX_VISIBLE_VIEWS`** (compositor arrays) | `1` | `4` | `6` | `8` |
| **`RIBBON_MAX_WINDOWS`** | `4`–`8` | `8` | `8` | `12`–`16` |
| **`READER_MAX_INSTANCES`** | `1` | `2`–`4` | `4` | `8` |
| **`WRITER_MAX_INSTANCES`** | `0` (disabled) | `1` | `2` | `4` |
| **`WRITER_HAS_AA`** (`GRAY8` backing buffer) | `0` | `0` (1-bpp only) | `1` | `1` |
| **`WRITER_MAX_DOC_BYTES`** | `0` | `256 KB` | `1 MB` | `4 MB` (dynamic on Host) |
| **`WRITER_UNDO_BYTES`** | `0` | `16 KB` | `64 KB` | `256 KB` |
| **`WRITER_MAX_BLOCKS`** | `0` | `2048` | `8192` | `32768` |
| **`WRITER_VAULT_MAX_ENTRIES`** | `0` | `256` | `1024` | `4096` |
| **`READER_CP_MAX` / `LINKS_MAX` / `TOC_MAX`** | `1` / `8` / `8` | `64` / `32` / `32` | `512` / `32` / `32` | `1024` / `64` / `64` |

---

## 1. Architecture & Design

### 1.1 Shared Markdown Layout & Rendering Engine (`drivers/md_render.c`, `drivers/include/drivers/md_render.h`)

* **Pure Memory-Slice Interface**: Operates on `(const char *text, size_t len)` slices rather than `vfs_pread()` file descriptors, rendering onto `ugui_surface_t` (`c1` + optional `aa_fb`) in freestanding C with zero FPU.
* **Unified Element Support**:
  * Headings (`H1`–`H4`), standard paragraphs, unordered/ordered lists (`indent_level` `0..2`), blockquotes, GFM alerts (`[!NOTE]`, `[!TIP]`, `[!IMPORTANT]`, `[!WARNING]`, `[!CAUTION]`), horizontal rules, fenced code blocks, footnote definitions, inline spans (bold, italic, inline code, links, footnotes, `$...$` math), and `$$...$$` display math via `drivers/latex_layout.c`.
  * **Grouped Multi-Row GFM Tables**: Measure column widths across header + separator + body rows (respecting alignment markers `|:---|:---:|---:|`) and lay out wrapped cells uniformly.
* **Two Operating Modes**:
  * **Measure mode**: Computes exact pixel height (and optional line-break positions) without painting pixels, used for block layout indexing and scroll-height calculation.
  * **Paint mode**: Draws onto `ugui_surface_t`, invokes an optional link-registration callback `(x0, y0, x1, y1, url)` for clickable/tappable links, and supports an optional `raw` flag per block.
* **Reader Refactor**: Refactor `drivers/reader_view.c` to delegate block/span/math/table measurement and painting to `md_render`, keeping zero duplicated rendering logic.

### 1.2 Live Preview Editing Model (Obsidian Semantics)

* **Logical Block Index (`md_block_t`)**:
  * Partition the document into contiguous blocks `{ uint32_t byte_start, byte_end; int32_t y, h; uint8_t type, flags; bool dirty; }`.
  * Single-line blocks: headings, paragraphs, list items, horizontal rules, footnote definitions.
  * Multi-line atomic units: GFM pipe tables (header + separator + contiguous rows), `$$...$$` display math blocks, fenced code blocks (```` ``` ... ``` ````), and consecutive blockquote/alert lines.
* **Phase 1 — Block-Level Live Preview**:
  * Every block that does **not** contain the caret renders richly through `md_render`.
  * The **active block** containing the caret switches to raw Markdown editing: visible syntax (`#`, `|`, `$$`, `**`, `` ` ``), soft-wrapped to the editor width, with rendered caret, selection highlight, and a subtle active-block left gutter/tint.
  * As soon as the cursor leaves the active block (arrow keys, Enter out of block, click/tap into another block, or `Esc` to preview), that block immediately re-renders.
* **Phase 2 — Optional Inline-Span Live Preview**:
  * Extend `md_span_t` in `fs/include/fs/markdown.h` / `fs/markdown.c` with `uint16_t raw_start, raw_end` byte offsets within the line.
  * Inside an active paragraph or heading, only the inline span (`**bold**`, `*italic*`, `` `code` ``, `[label](url)`, `$math$`) touching the caret reveals its raw delimiters while sibling spans on the same line remain rendered.
* **Document Buffer & Mutation Engine (`drivers/writer_doc.c`)**:
  * Flat UTF-8 page-doubled buffer in `palloc_pages_bulk()` (following `kernel/editor.c`'s proven sub-millisecond `memmove` pattern).
  * Single `writer_doc_replace(at, del_len, ins, ins_len)` mutation primitive so undo/redo, dirty flags, and block index updates stay consistent.
  * Inverse-delta undo/redo ring (`WRITER_UNDO_BYTES` in bulk/PSRAM) with word-boundary typing coalescing.
  * System clipboard integration (`kernel/clipboard.h`), safe VFS save (write + flush, or write-temp + rename where supported), modified indicator (`*`), and unsaved-changes confirmation (`ugui_dialog()`).
* **Responsiveness & Visual Stability**:
  * **Dirty-band redraw**: Typing within block `i` when `h` does not change redraws only block `i`'s vertical band; when `h` changes (line wrap or raw↔rendered transition), blit unchanged pixels below `i` and redraw only the uncovered strip (same pattern as `reader_scroll_step()`).
  * **Scroll anchoring**: Anchor the viewport to the active block's top `y` (or caret screen `y`) across raw↔rendered height transitions so collapsing a tall math block or table never causes a disorienting viewport jump.
  * **Bidirectional hit-testing (`(x, y) <-> byte_offset`)**: Clicking/tapping a rendered block opens it raw at the nearest character/line; clicking inside the active raw block places the caret accurately via `ugui_face_width()` / monospace cell width; vertical arrow movement preserves `goal_x`.

### 1.3 Single-File Mode & Vault (Directory-Tree) Mode

* **Single-File Mode (`writer /sd0/notes/todo.md`)**:
  * Full editor canvas + compact action bar: Sidebar toggle (to browse parent directory if desired), Save button + `*` modified indicator, Mode toggle (`Live` / `Raw` / `Preview`), Outline/TOC, and status indicator.
* **Vault / Directory-Tree Mode (`writer /sd0/notes`)**:
  * **Collapsible Left Sidebar**:
    * Landscape (`rp2350-terminal`, `esp32p4-lcd7b`, `visionfive2`, Host): docked via `ugui_cut_left()`.
    * Narrow windows / Portrait (`esp32p4-tab5`): toggleable overlay drawer so full width remains available for writing.
  * **Tree & Virtual List**: Bounded VFS directory scan (reusing the pattern in `drivers/launcher_view.c`), folders first with expand/collapse state, `.md` notes displaying filename or first `# heading`, virtualized via `ugui_vlist()`.
  * **Vault Operations**: New Note, New Folder, Rename, Delete (confirmed via `ugui_dialog()`), Quick-Switcher / filename filter (`Ctrl+P` / `Cmd+P`), and following relative `[label](other.md)` or `[[wikilink]]` links within the vault (with a Back/Forward note history stack).

### 1.4 LugalOS Ribbon, View & Input Integration

* **View Registration**:
  * Add `RIBBON_WIN_WRITER = 8` in `drivers/include/drivers/ribbon.h` (covered by `ribbon_is_view()`).
  * Register `g_writer_view` in `drivers/view.c` (`view_for_window()`).
  * Add `"writer"` entry in `kernel/apps.c` (`k_apps[]`, keeping alphabetical sort for binary search) and `writer [path]` command in `kernel/shell.c`.
  * Add "Open in Writer" option in `drivers/launcher_view.c` file context sheet for `.md` files and directories.
* **Input & OSK**:
  * Touch panels (`esp32p4-lcd7b`, `esp32p4-tab5`): pop up / dismiss the on-screen keyboard via `console_osk_for_view(RIBBON_WIN_WRITER, slot, want)` (same pattern as `drivers/lispui_view.c`), with scroll-into-view above the OSK.
  * Physical keyboard (`usbkbd`, serial console) & mouse (`visionfive2`, Host): full arrow/word/line navigation, `Ctrl+S`/`Cmd+S` save, `Ctrl+Z`/`Ctrl+Y` undo/redo, `Ctrl+C`/`X`/`V`/`A` clipboard/selection, `Ctrl+P` quick-switcher, `Ctrl+B` sidebar toggle, wheel scroll, and drag selection.
* **Concurrency & RAM Rules**:
  * All view mutations and draws execute on the single `views` task (`single task: views`); large buffers live in `BULK_BSS` or `palloc_pages_bulk()`, annotated for `tools/racescan.py --check`.

### 1.5 Linux SDL3 Host Runner for `reader` & `writer` (`host/ui/`)

* **Focused Scope**: Limited to `reader` and `writer` via a reusable `view_ops_t` + `ugui` host runner. (`ceres` and `moonbase` already have SDL3 runners; hardware-coupled views like `settings_view` and `launcher_view` and the `screen.c`/`vterm.c` compositor stay out of scope.)
* **Host Platform Shim (`host/ui/`)**:
  * **Display**: Converts `GRAY8` `aa_fb` (with optional warm/sepia LUT) or 1-bpp `canvas1_t` (for `--profile rp2350`) into an `SDL_PIXELFORMAT_XRGB8888` streaming texture.
  * **Events**: Translates SDL3 `SDL_EVENT_KEY_DOWN`, `SDL_EVENT_TEXT_INPUT`, mouse button/motion/wheel, window resize, and quit into LugalOS `win_event_t` (`kernel/include/kernel/event.h`) + `kernel/include/kernel/keyseq.h`.
  * **VFS**: Maps `vfs_open`, `vfs_pread`, `vfs_write`, `vfs_fstat`, `vfs_stat`, `vfs_readdir`, `vfs_mkdir`, `vfs_unlink`, `vfs_rename` to POSIX syscalls rooted at a host directory or path.
  * **System Services**: Maps `clipboard_*` to `SDL_GetClipboardText()` / `SDL_SetClipboardText()`, `palloc_pages_bulk()` to `calloc`/`free` (so ASan/UBSan/Valgrind catch every leak or OOB access), and `settings_get()` to CLI flags.
  * **Profiles & Binaries**: Supports `--profile rp2350|lcd7b|tab5|vf2`, `--portrait`, `--font-dir`, `--text-size`, `--sepia`, launching `lugal-reader <file>` or `lugal-writer <file|dir>` compiled directly against `drivers/md_render.c`, `drivers/reader_view.c`, `drivers/writer_view.c`, `drivers/ugui.c`, `fs/markdown.c`, `fs/latex_math.c`, `drivers/latex_layout.c`, `drivers/ttf.c`, `drivers/ttf_cache.c`, and font tables.

---

## 2. Milestones

### 85.0 — Preparations: Move Moonbase Assets & Redundant Bitmap Fonts to `/sd0` [DONE]
* **Moonbase Assets to `/sd0/games/moonbase.pak`**:
  * Add `user/moonbase/tools/pack_assets.py` to pack `user/moonbase/src/moon_sprites.c` (196,608 B) and `user/moonbase/src/moon_textures.c` (24,608 B) into a single `"MPAK"` binary with IEEE CRC-32 (`221,248` B total), staged to `sd_root/games/moonbase.pak` and excluded from 1 MB `flashfs.bin` in `tools/create_flash_fs.py`.
  * Add `user/moonbase/src/moon_assets_sd.c` (`MOONBASE_EXTERNAL_ASSETS`) to load `moonbase.pak` from `/nvme0/games/moonbase.pak` or `/sd0/games/moonbase.pak` into PSRAM (`palloc_pages_bulk()` + `BULK_BSS`) on `moon_platform_init()` and release on `moon_platform_shutdown()`, keeping host `user/moonbase/Makefile` compiled-in unchanged.
* **Omit Redundant `drivers/font_serif_faces.c` on SD/TTF Boards**:
  * Gate `font_serif_faces.c` and its `k_small`/`k_large` bitmap tables behind `UGUI_BITMAP_SERIF_FACES` (enabled where `UGUI_TEXT_SIZES` is set and neither `CONFIG_BOARD_ESP32P4` nor `CONFIG_BOARD_VISIONFIVE2` is defined, so QEMU keeps its bitmap faces when `fonts/` is excluded from `lugalos_sd.img`).
  * Frees ~104 KB on Tab5 and ~37 KB on LCD-7B / VisionFive 2; if `/sd0/fonts/NotoSerif-Regular.ttf` is absent, `ugui_face()` falls back cleanly to the board's built-in medium serif face.
* **Acceptance**: `lugalos-xip.bin` on `esp32p4-tab5` drops by ≥ 300 KB (and `esp32p4-lcd7b` by ≥ 250 KB); `make -C user/moonbase test`, `python3 tests/quick.py reader screen settings`, and `python3 tools/precommit.py` pass with zero SRAM regression.
  * *Measured*: Tab5 `lugalos-xip.bin` `1,835,444 B` → `1,511,580 B` (`-323,864 B`, leaving `~454 KB` XIP headroom); LCD-7B `lugalos-xip.bin` `1,435,124 B`; VisionFive 2 ELF text `2,806,008 B` → `2,549,488 B`; `moonbase.pak` `221,248 B`; `+0 B` internal SRAM (`+16,553 B` `BULK_BSS` PSRAM on P4).

### 85.1 — Platform-Dependent View/Resource Limits & Shared `md_render` Extraction [DONE]
* Make `SCREEN_MAX_READERS`, compositor visible-view arrays (`drivers/dsi_esp32p4.c`, `drivers/dc8200_jh7110.c`), `READER_MAX_INSTANCES`, and view/buffer limits platform-dependent across `screen.h`, `reader_view.h`, and board configs (§0 table).
* Skip `aa_buf` allocation in `reader_view.c` on 1-bpp panels (`rp2350-terminal`) where `GRAY8` is never composited.
* Extract `drivers/md_render.c` and `drivers/include/drivers/md_render.h` from `drivers/reader_view.c` (including grouped multi-row GFM tables and display-math blocks), and refactor `reader_view.c` to use it.
* **Acceptance**: `tests/test_markdown.py` and `tests/hw/lcdterm_shots.py` produce identical output to baseline; RP2350 builds show reduced PSRAM usage and zero SRAM growth.

### 85.2 — Linux SDL3 Host Runner (`host/ui/`) for `reader` & `writer` [DONE]
* Implement `host/ui/` (`view_ops_t` + `ugui` + POSIX VFS + SDL3 display/event/clipboard shim) with `--profile rp2350|lcd7b|tab5|vf2` and ASan/UBSan build target.
* Bring up `lugal-reader` natively on Linux rendering `.md`, `.gmi`, `.epub`, tables, LaTeX math, and `.ttf` fonts.
* **Acceptance**: `lugal-reader` runs cleanly on Linux under ASan/UBSan across all 4 hardware profiles (including 1-bpp RP2350 and 2× HiDPI Tab5) with zero leaks or UB.
  * *Verified*: `make -C host/ui test` passes all 4 profiles (`rp2350`, `lcd7b`, `tab5`, `vf2`) under `SDL_VIDEO_DRIVER=dummy` + `ASAN_OPTIONS=detect_leaks=1:abort_on_error=1` with non-blank PPM screenshots; 6 affected presets (`esp32p4-tab5`, `esp32p4-lcd7b`, `visionfive2`, `rp2350-terminal`, `rv32`, `rv64`) build cleanly; `python3 tests/quick.py reader screen settings` 10/10 on `rv32`; `sizereport.py --check` (`esp32p4-tab5`, `rp2350-terminal`) and `racescan.py --check` pass.

### 85.3 — `writer` Core Engine & Block-Level Live Preview (Developed on SDL3 Host) [DONE]
* Implement `drivers/writer_doc.c` (UTF-8 buffer, `writer_doc_replace()`, undo/redo ring, block indexer) and `drivers/writer_view.c` (raw active block editor, caret/selection, soft wrap, dirty-band redraw, scroll anchoring, `(x, y) <-> byte_offset` hit-testing, toolbar, save).
* Implement block-level Obsidian live preview: cursor-leaving re-renders headings, paragraphs, lists, quotes/alerts, GFM tables, code fences, and `$$...$$` math blocks; entering/clicking opens raw Markdown.
* Add headless ASan/UBSan unit/fuzz tests in `tests/host/writer_host.c` covering edits, UTF-8 boundaries, undo/redo, block indexing, and table/math transitions.
* **Acceptance**: `lugal-writer` edits multi-KB Markdown notes with tables and LaTeX math smoothly on the SDL3 host under ASan/UBSan + Valgrind; `writer_host` passes all fuzz iterations.
  * *Verified*: `writer_host` 6/6 passed (2,000 fuzz iterations under ASan/UBSan; `valgrind` not installed on host); `make -C host/ui test` passes both `lugal-reader` and `lugal-writer --smoke-edit` across all 4 profiles (`rp2350`, `lcd7b`, `tab5`, `vf2`) under `SDL_VIDEO_DRIVER=dummy` + ASan/UBSan/LSan with non-blank PPM screenshots; `build/rv32` and `python3 tools/racescan.py --check` pass.

### 85.4 — Vault (Directory-Tree) Mode & Note Navigation [DONE]
* Add collapsible directory-tree sidebar (`ugui_vlist()`), landscape split (`ugui_cut_left()`) vs. portrait/narrow overlay drawer.
* Add New Note, New Folder, Rename, Delete (with `ugui_dialog()` confirmation), unsaved-changes prompt on note switch/close, `Ctrl+P` quick-switcher, and intra-vault relative Markdown link navigation with history.
* **Acceptance**: Opening a folder of nested `.md` notes on the SDL3 host allows creating, editing, navigating, renaming, and saving notes across subdirectories cleanly.
  * *Verified*: `writer_host` 7/7 passed (vault scan/sort/collapse/CRUD + `../` & `[[wikilink]]` resolution + 2,000 fuzz iterations under ASan/UBSan); `make -C host/ui test` passes `lugal-reader` + `lugal-writer` (`--smoke-edit`, `--smoke-vault` on nested vault, and `rp2350` directory mode) under ASan/UBSan/LSan; `python3 tools/racescan.py --check` passes (`0 shared unmarked`).

### 85.5 — LugalOS On-Device Integration (`rp2350-terminal`, `esp32p4-lcd7b`, `esp32p4-tab5`, `visionfive2`) [DONE]
* Wire `RIBBON_WIN_WRITER`, `drivers/view.c`, `kernel/apps.c`, `kernel/shell.c` (`writer [path]`), `drivers/launcher_view.c` ("Open in Writer"), and touch OSK (`console_osk_for_view()`).
* Tune and verify on all four target boards:
  * `esp32p4-tab5`: verify Flash image fits comfortably within 2.00 MB OTA slot A (`cmake/flash_layout_esp32p4.cmake`).
  * `rp2350-terminal`: verify 1-bpp rendering, zero SRAM regression (`tools/sizereport.py`), and responsive typing via dirty-band redraws.
  * `esp32p4-lcd7b` & `esp32p4-tab5`: verify touch tap-to-edit + OSK workflow.
  * `visionfive2`: verify wide/ultrawide keyboard + mouse editing and NVMe/SD persistence.
* **Acceptance**: All 4 target presets build warning-free and pass on-device smoke tests (plus QEMU regression).
  * *Verified*: All 7 presets (`esp32p4-tab5`, `esp32p4-lcd7b`, `visionfive2`, `rp2350-terminal`, `esp32c6`, `rv32`, `rv64`) build warning-free (`esp32p4-tab5` `lugalos-xip.bin` `1,536,172 B`, `429,908 B` OTA slot A headroom; `esp32p4-lcd7b` `1,459,740 B`); `sizereport.py --check` (`esp32p4-tab5`, `rp2350-terminal`, `esp32c6`), `tests/quick.py reader screen settings` (10/10 on `rv32`), and `tools/racescan.py --check` (`0 shared unmarked`) pass. Hardware smoke tests (`writer /sd0/help/shell.md; writer list`) passed on **M5Stack Tab5** (`p4flash.py` + `p4run.py`) and **StarFive VisionFive 2** (`vf2run.py`); RP2350-LCD-7 did not enter BOOTSEL via 1200-baud touch and requires a manual BOOTSEL button flash.

### 85.6 — Polish, Optional Inline-Span Live Preview, Verification & Documentation [DONE]
* *(Optional enhancement)* Add `raw_start` / `raw_end` byte offsets to `md_span_t` in `fs/markdown.c` for intra-paragraph inline-span live preview and `[[wikilink]]` autocomplete *(deferred to a future enhancement; block-level live preview and `[[wikilink]]` navigation are implemented)*.
* Add Tier 0–3 test coverage: `tests/host/writer_host.c` in `tests/host/Makefile`, a `writer` group in `tests/quick.py`, visual scenarios in `tests/hw/lcdterm_shots.py`, and board checks in `tests/hw/`.
* Write `doc/user/writer.md`, update `doc/user/shell.md`, `doc/user/editors.md`, and `doc/user/index.md`, and run `python3 tools/gendocs.py --all` + `--check`.
* Re-record RAM baselines if needed (`tools/sizereport.py`) and pass `python3 tools/precommit.py`.
  * *Verified*: Added `writer` group to `tests/qemu_groups.py` (`tests/quick.py --build writer reader screen settings launcher` 15/15 on `rv32`, 11/11 on `rv64`); created `doc/user/writer.md` and updated `doc/user/shell.md`, `doc/user/editors.md`, `doc/user/index.md` (`gendocs.py --all` + `--check` passed); `make -C host/ui test`, `writer_host` 7/7 (2,000 fuzz iterations), and `tools/racescan.py --check` (`0 shared unmarked`) all passed.

---

## 3. Verification Strategy & Risk Mitigations

### Key Risks & Mitigations

1. **Tab5 2.00 MB OTA Slot Margin (~160 KB left)**:
   - *Mitigation*: Share 100% of Markdown parsing, layout, math, and font rendering via `md_render`; keep Writer UI strings/icons minimal; track `.text`+`.rodata` growth at every milestone.
2. **RP2350 Typing Latency (150 MHz, PSRAM)**:
   - *Mitigation*: Maintain per-block `y`/`h` cache, redraw only the dirty block band when height is unchanged, scroll-blit below when height changes, and skip `aa_buf` on 1-bpp panels.
3. **Compositor Array Desync When Scaling `SCREEN_MAX_READERS`**:
   - *Mitigation*: Drive `drivers/dsi_esp32p4.c` and `drivers/dc8200_jh7110.c` array sizes from a shared `SCREEN_MAX_VISIBLE_VIEWS` / `SCREEN_MAX_READERS` macro with `_Static_assert` checks against `LCDTERM_VIEW_TAG` bounds (`<= 15`).
4. **Scroll Jumps on Math/Table Collapse**:
   - *Mitigation*: Anchor viewport scroll to active block top `y` (or caret screen `y`) whenever raw↔rendered height changes.
5. **Data Loss on Embedded Storage**:
   - *Mitigation*: Explicit save (`Ctrl+S` / toolbar button) with dirty `*` flag, unsaved-change confirmation dialog before switching/closing, and write-temp + rename where supported.
6. **Concurrency / Race Compliance**:
   - *Mitigation*: Keep all `writer` state single-task (`views` task) and annotate statics for `tools/racescan.py --check`.

### Test Tiers
* **Host**: `make -C tests/host check` (ASan/UBSan + Valgrind including `writer_host` and `markdown_host`), plus interactive testing via `host/ui/` SDL3 runner.
* **Tier 0–1**: `python3 tests/quick.py` (markdown, views, writer groups).
* **Tier 2–3**: `tests/runner.py`, `tests/hw/lcdterm_shots.py`, and board suites (`test_rp2350.py`, `test_esp32p4.py`, `test_visionfive2.py`).
* **Commit Gate**: `python3 tools/precommit.py` (warning-free builds across all presets, `sizereport.py`, `gendocs.py --check`, `racescan.py --check`).

---

## 4. Out of Scope / Future Extensions
* Widening ESP32-P4 OTA slots in `cmake/flash_layout_esp32p4.cmake` (into the ~9.9 MB spare flash) and moving additional compiled-in apps/assets (`drivers/icons_data.c`, `user/chess/`, `user/ceres/`, `user/zmachine/`, `user/chibicc/`) to `/sd0` (deferred to a future optimization phase).
* Full-vault backlink graph or full-text search index across thousands of notes.
* Embedded image pasting/rendering inside Markdown notes.
* Real-time collaborative editing or cloud sync.
* Porting hardware-coupled views (`settings_view`, `launcher_view`, `lispui_view`) or the full `screen.c` / `vterm.c` desktop compositor to SDL3.
