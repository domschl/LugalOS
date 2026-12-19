# Markdown Writer & Note Vault (`writer`)

[Documentation](../README.md) > [User Manual](index.md) > **Markdown Writer & Note Vault**

---

`writer` is an Obsidian-style WYSIWYG Markdown editor (`RIBBON_WIN_WRITER`) for LugalOS display terminals (`rp2350-terminal`, `esp32p4-lcd7b`, `esp32p4-tab5`, `visionfive2`) and the Linux SDL3 host runner (`host/ui/`). It shares typography, GFM pipe tables, and Knuth Appendix G LaTeX math rendering with [Reader](reader.md) (`drivers/md_render.c`).

---

## 1. Launching `writer`

From the shell (`lsh`), pass either a Markdown file or a directory (note vault):

```text
lsh> writer /sd0/Notes/todo.md      # Single-file mode
lsh> writer /sd0/Notes              # Directory-tree vault mode
lsh> writer                         # New untitled note
lsh> writer list                    # List active Writer windows
```

From the [Launcher](launcher.md), tap **Writer** to open `/sd0/Notes` (or `/nvme0/Notes`), or long-press / right-click any `.md`/`.txt` file or folder and choose **Open in Writer**.

---

## 2. Block-Level Live Preview

`writer` supports three display modes toggled from the top-right action bar button (`Live` / `Raw` / `View`):

* **`Live` (Default)**: Every Markdown block that does **not** contain the caret renders richly (headings, paragraphs, lists, blockquotes/alerts, GFM tables, code fences, and `$$...$$` display math). The **active block** containing the caret switches to soft-wrapped raw Markdown so you can edit `#`, `|`, `$$`, or `**` directly; as soon as the caret leaves that block (via arrow keys, clicking another block, or pressing `Esc`), it re-renders immediately.
* **`Raw`**: Displays the entire document in soft-wrapped raw Markdown.
* **`View`**: Read-only full rendered preview of the document.

---

## 3. Vault (Directory-Tree) Mode & Navigation

Opening a directory (`writer /sd0/notes`) or pressing `Ctrl+B` (or tapping **Files**) opens the collapsible directory-tree sidebar:

* **Landscape / Wide Screens**: Docked left column with `+Note`, `+Dir`, `Ren`, and `Del` actions.
* **Narrow / Portrait Screens**: Overlay drawer that dismisses when tapping outside or selecting a note.
* **Quick Switcher (`Ctrl+P` / `Find`)**: Fuzzy/substring filter across all notes in the vault; press `Enter` to open.
* **Intra-Vault Links**: Clicking a relative Markdown link (to another `.md` file in the vault) or a wikilink (`[[note]]`) in a rendered block navigates directly to that note, pushing onto the Back/Forward history stack (`<` / `>` buttons or `Alt+Left` / `Alt+Right`).
* **Unsaved Changes Guard**: Switching notes or closing with unsaved edits (`*`) prompts to **Save**, **Discard**, or **Cancel**.

---

## 4. Keyboard & Touch Reference

| Shortcut / Control | Action |
| :--- | :--- |
| `Ctrl+S` / **Save** | Save current note to VFS (opens **Save As** if untitled) |
| `Ctrl+Shift+S` / `Alt+A` | Open Macintosh-style **Save As** File Dialog (volume switcher, `..`, `+Dir`, filename input) |
| `Ctrl+O` / `Alt+O` / **Open** | Open Macintosh-style **File Dialog** (volume switcher, `..`, `+Dir`, **Open Dir**, arrow/Enter/Esc nav) |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo (with word-boundary coalescing) |
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` / `Ctrl+A` | Copy, Cut, Paste (system clipboard), Select All |
| `Ctrl+Left` / `Ctrl+Right` | Jump by word |
| `Ctrl+Home` / `Ctrl+End` | Jump to start / end of document |
| `Ctrl+B` / `Alt+F` / **Files** | Toggle vault directory-tree sidebar (keyboard focuses pane) |
| `Ctrl+Tab` | Toggle focus between file-pane and document (opens pane if closed) |
| `Ctrl+P` / `Alt+I` / **Find** | Open Quick Switcher |
| `Ctrl+N` / `Alt+N` | Create a new note in the selected vault folder |
| `Alt+D` | Create a new folder (`+Dir`) |
| `Alt+S` / `Alt+M` | Save (`&Save`) / cycle mode (`&Live` / `&Raw` / `&View`; or `Alt+L`/`R`/`V`) |
| `Alt+Left` / `Alt+Right` | Navigate Back / Forward in note history |
| `Up`/`Down`/`j`/`k`, `PgUp`/`PgDn`, `Home`/`End` | Move selection when file-pane is focused |
| `Right` / `Left` | Expand/collapse folder or jump to parent in file-pane |
| `Enter` / `Space` / `Del` / `a`..`z` | Open note or toggle folder / delete / type-ahead in file-pane |
| `Esc` | Unfocus file-pane (closing overlay drawer), or collapse active block to preview (`Live` mode) |
| Tap / Click block | Open block in raw edit mode at tapped character |
| Touch OSK | Automatically appears when editing on touch panels (`esp32p4-lcd7b`, `esp32p4-tab5`) |

---

## 5. Linux SDL3 Host Runner (`host/ui/`)

For rapid desktop editing and testing with AddressSanitizer/UBSan, build the native Linux SDL3 binaries:

```bash
make -C host/ui
./host/ui/bin/lugal-writer --profile tab5 doc/user/cas.md
./host/ui/bin/lugal-writer --profile vf2 doc/user
./host/ui/bin/lugal-reader --profile rp2350 doc/user/shell.md
```

Supported profiles: `rp2350` (800x480 1-bpp), `lcd7b` (1024x600 1x AA), `tab5` (1280x720 2x HiDPI AA), `vf2` (1920x1080 2x HiDPI AA).
