# LugalOS Text Editors

[Documentation](../README.md) > [User Manual](index.md) > **Text Editors**

---

LugalOS provides two built-in terminal text editors designed for different interaction environments, plus a graphical WYSIWYG Markdown writer:
1. **`e`**: An interactive full-screen editor with classic Emacs keybindings, designed for display terminals (RP2350-LCD-7, ESP32-P4-LCD-7B) and VT100-compatible serial terminals.
2. **`ed`**: A standard teletype line editor, ideal for low-bandwidth serial lines, teletypes, or scripting.
3. **`writer`**: An Obsidian-style live-preview Markdown editor and directory-tree note vault for graphical ribbon boards and Linux SDL3 ([Markdown Writer & Note Vault](writer.md)).

---

## 1. Full-Screen Editor (`e`)

To launch the full-screen editor:
```text
lsh> e /sd0/hello.c
```
If the file exists, it will be loaded into the working buffer. If no argument is given, a new empty buffer is created.

### Dynamic Memory Management
The editor dynamically allocates its text buffer from the physical page heap on entry and releases all memory back to `palloc` immediately upon exiting, ensuring zero permanent SRAM footprint.

### Keybinding Reference

#### Cursor Movement
| Keybinding | Function |
| :--- | :--- |
| `Ctrl+P` or `Up Arrow` | Move cursor up one line |
| `Ctrl+N` or `Down Arrow` | Move cursor down one line |
| `Ctrl+B` or `Left Arrow` | Move cursor left one character |
| `Ctrl+F` or `Right Arrow` | Move cursor right one character |
| `Ctrl+A` or `Home` | Move to beginning of current line |
| `Ctrl+E` or `End` | Move to end of current line |
| `Ctrl+V` or `Page Down` | Scroll forward one screen |
| `Alt+V` or `Page Up` | Scroll backward one screen |
| `Alt+<` | Move to beginning of buffer |
| `Alt+>` | Move to end of buffer |

#### Text Editing & Clipboard
| Keybinding | Function |
| :--- | :--- |
| `Backspace` or `Ctrl+H` | Delete character before cursor |
| `Ctrl+D` or `Delete` | Delete character under cursor |
| `Ctrl+K` | Kill (cut) from cursor to end of line |
| `Ctrl+Y` | Yank (paste) the most recently killed text |
| `Enter` | Insert newline |
| `Tab` | Insert spaces / tab indentation |

`Ctrl+K` / `Ctrl+Y` and the Cmd keys below use the one system clipboard, shared with the line editor, Lisp, text fields and `/dev/clipboard`.

#### The System's Cmd Keys
`e` takes the shortcuts every LugalOS text field takes, beside its Emacs keys (`Cmd` is the keyboard's Super / Windows key, or the on-screen keyboard's Cmd). The other Cmd keys are the window manager's ([ribbon](ribbon.md#keyboard-shortcuts)): search, replace and opening a file are the Emacs keys below.

| Keybinding | Function |
| :--- | :--- |
| `Cmd+A` | Select all |
| `Cmd+C` | Copy the selection |
| `Cmd+X` | Cut the selection |
| `Cmd+V` | Paste |
| `Cmd+Z` | Undo |
| `Cmd+G` / `Shift+Cmd+G` | Find next; find previous (after a search) |
| `Cmd+S` / `Shift+Cmd+S` | Save; save as |
| `Cmd+L` | Go to line |
| `Cmd+E` | Evaluate (Lisp) |
| `Cmd+Q` | Quit (asks if there are unsaved changes) |

#### File Operations & Exit
| Keybinding | Function |
| :--- | :--- |
| `Ctrl+X Ctrl+S` | Save current buffer to disk |
| `Ctrl+X Ctrl+W` | Write buffer to a new filename (Save As) |
| `Ctrl+X Ctrl+F` | Open a file |
| `Ctrl+X Ctrl+C` | Exit editor (prompts if unsaved changes exist) |
| `Ctrl+G` | Cancel current command or search prompt |

#### Search
| Keybinding | Function |
| :--- | :--- |
| `Ctrl+S` | Incremental forward search (enter search string in status bar); again for the next match |
| `Ctrl+R` | Incremental backward search |
| `Alt+%` | Replace |
| `Alt+G` | Go to line |

---

## 2. Teletype Line Editor (`ed`)

For environments where ANSI cursor addressing is unavailable or over noisy serial lines, LugalOS includes `ed`:

```text
lsh> ed /sd0/notes.txt
```

### Basic Commands
* `a`: Append text after current line (terminate input by typing `.` on an empty line).
* `i`: Insert text before current line.
* `p`: Print current line (or range, e.g. `1,$p` to print all lines).
* `n`: Print lines preceded by line numbers (`1,$n`).
* `d`: Delete current line (or range, e.g. `3,5d`).
* `s/old/new/`: Substitute string on current line (`1,$s/old/new/g` across all lines).
* `w [file]`: Write buffer to disk.
* `q`: Quit editor (will warn if unsaved changes exist; use `q` twice to force exit).

---

## 3. Recommended Workflow

* Use **`e`** for writing C programs ([C programming](../dev/on_device/c_programming.md)), modifying Lisp scripts, and interactive editing on terminals.
* Use **`ed`** when connecting over low-baud wireless or raw UART serial links.

---

**Navigation:** [<- User Manual](index.md) | [Documentation Index](../README.md)
