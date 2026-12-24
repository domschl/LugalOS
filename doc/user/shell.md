# LugalOS Shell & Command Environment

[Documentation](../README.md) > [User Manual](index.md) > **Shell & Command Environment**

---

The interactive shell (`lsh`) is the primary user interface for LugalOS across interactive display terminals and serial consoles. Built around a Plan 9-inspired philosophy, LugalOS exposes system metrics, hardware devices, and IPC channels as hierarchical file namespaces.

---

## 1. Shell Basics & Path Resolution

When you start LugalOS, `lsh` displays the interactive prompt:

```text
lsh> 
```

### Search Path & Binary Execution
To execute a program:
* **Direct Path**: Entering a path containing a slash (e.g. `/sd0/system/bin/hello.elf` or `/ram0/myprog.elf`) runs the executable directly.
* **Search Path**: Entering a bare command name (e.g. `uhello`) searches through the volumes listed in `/proc/path` (typically `/sd0/system/bin/` then `/flash0/system/bin/`).
* **Built-in Commands**: Built-in shell commands are resolved immediately without filesystem access.

---

## 2. Filesystem & Navigation Commands

LugalOS supports multiple mounted FAT32 volumes:
* `/flash0/`: Embedded Flash ROM/XIP filesystem (read-only or flash-backed).
* `/sd0/`: Physical MicroSD card (read/write).
* `/nvme0/`: M.2 NVMe SSD storage (read/write, StarFive VisionFive 2).
* `/ram0/`: In-memory RAM disk (read/write, volatile).
* `/proc/`: Synthetic process and system information filesystem.
* `/dev/`: Hardware device interfaces (`/dev/uart`, `/dev/rtc`, `/dev/sensors`).
* `/srv/`: Named message channels and service endpoints.

### Common File Operations
| Command | Description | Example |
| :--- | :--- | :--- |
| `ls [path]` | List files and directories | `ls /sd0` |
| `cat <path>` | Display file contents to console | `cat /sd0/hello.c` |
| `more <path>` | View file contents with terminal-height paging | `more /sd0/cas/simplify.lisp` |
| `touch <file>` | Create an empty file | `touch /sd0/test.txt` |
| `mkdir <path>` | Create a new directory | `mkdir /sd0/myproject` |
| `rmdir <path>` | Remove an empty directory | `rmdir /sd0/myproject` |
| `cp <src> <dst>` | Copy a file | `cp /flash0/init.lisp /sd0/init.lisp` |
| `mv <src> <dst>` | Rename or move a file or directory within one volume; fails if `<dst>` exists (a change of case alone is a rename). Quote names with spaces. | `mv "/sd0/old notes.md" /sd0/notes/Notes.md` |
| `rm <file>` | Delete a file | `rm /sd0/test.txt` |
| `df [-r]` | Show filesystem disk usage (`-r` recounts FAT) | `df` |
| `fsck [/sd0\|/ram0]` | Read-only FAT32 check: every directory and cluster chain walked; reports cross-linked clusters, chains running into free entries, files whose size does not match their chain, and lost clusters (in use, reached from nowhere). Changes nothing. | `fsck` |
| `format <vol> [label]` / `mkfs.vfat <vol> [label]` | Format a volume as FAT32 (destroys data). `/sd0` gets a card's layout, as `mkfs.vfat` or the SD Association's formatter make it: an MBR with one FAT32 partition from 4 MB, 32 KB clusters, the data area on a 4 MB boundary, FSInfo and backup boot sector; `label` up to 11 characters (default `LUGALOS`). About 20 s for 32 GB. `/ram0` gets a bare volume. | `mkfs.vfat /sd0 MYCARD` |

---

## 3. System & Process Monitoring

### Process & Resource Inspection
* `ps` (alias for `cat /proc/ps`): Lists running tasks, their priority tier, current CPU core (Hart), execution state, memory domain isolation status (`PMP`, `Sv39`, or `-` for a kernel-mode task), and each task's stack high-water mark against its size.
* `svc`: Lists the jobs on the service host, the one task that runs the small periodic jobs (the watchdog's feed, the setup button, the status LED): each job's period, how often it has run, and its longest step in microseconds. A long step delays every other job on the host.
* `top`: Interactive real-time process, CPU, and memory monitor. Press `q` to exit.
* `meminfo` (alias for `cat /proc/meminfo`): Shows total, used, and free page frames in the physical allocator (`palloc`), including bulk PSRAM pools.
* `cat /proc/pages`: Every allocated page run and who asked for it, one line each: zone (`f` SRAM, `b` bulk/PSRAM), base address, pages, the return address into the allocator's caller, and the task when the run is that task's stack. The addresses are named on the host by `tools/ramledger.py`, which sums the pages by subsystem. When the list does not fit one page, its last line says how many runs were left out.
* `uname`: Prints the OS build name, release version, and hardware architecture target.

### Real-Time Clock & Timestamps
* `date`: Displays current date and time.
* `date YYYY-MM-DD HH:MM:SS`: Sets the system time (local time) and the battery-backed hardware RTC: a DS1307/DS3231 module, or the board's own RX8130CE on the M5Stack Tab5.
* `rtc`: Reports the RTC chip and its address, oscillator health, and temperature readback (DS3231 only). At boot the kernel clock is set from the RTC unless the chip reports a power loss or holds a year before 2024 (a clock nobody set).

### Power & Battery
On a board with a battery (the M5Stack Tab5):
* `power`: Pack voltage, current (positive while charging), power, the estimated charge level, and the time to empty or full.
* `power log FILE [s]`: Writes one CSV line a second (`t_s,mv,ma,mw,soc_pm`) to FILE, for `s` seconds or until `power log stop`. Used to measure a full discharge for calibrating the charge estimate.
* `power log` / `power log auto on|off`: The automatic log, on from boot on boards with a battery while LugalOS is in development (`CONFIG_POWER_LOG_AUTO`). One CSV file a day in `/sd0/log/` (`pYYMMDD.csv`, local date; `pnodate.csv` until the clock is set; the folder made again if the card is formatted meanwhile) with `utc_s,uptime_s,mv,ma,mw,soc_pm,chg_stat,why`: a line a minute (`t`), and one at once when the state or the charger's status changes (`s`), the current moves by more than 100 mA (`i`), the voltage by more than 50 mV (`v`) or the charge by 1 % (`q`); `b` marks a boot. `power log` alone shows both logs.
* `power charge [off|slow|fast]`: Shows or sets the charger. `off` stops charging, `slow` and `fast` are the Tab5 charger's two modes (M5Stack's 500 mA and 1 A). The setting is stored and applied at every boot. The default is `fast`, which is how the board starts.
* `power limit [N|off]`: Stops charging at N % and resumes below N-5 %, for a tablet that stays on its charger. `off` (or 100) charges fully.
* `power off`: Switches the board off through its power supervisor. LugalOS does the same by itself when the battery stays below the cut-off voltage (6.2 V on the Tab5) for 30 s while discharging, after stopping a running `power log`. Below 6.6 V the menu bar shows `!` after the charge level.
* `shutdown`: Powers off the board where supported (VisionFive 2 via OpenSBI and the AXP15060 PMIC, M5Stack Tab5 via its PI4IOE power supervisor after dropping peripheral rails).
* `reboot` / `reboot download`: Restarts the board (or enters ROM download mode on supported targets such as ESP32-C6).
* `cat /dev/power`: The same state as `key=value` lines (`mv`, `ma`, `mw`, `state`, `soc_pm` in 0.1 %, `minutes`, `charge`, `held`, `limit`, `chg_stat`), readable over 9P. Writing `charge MODE`, `limit N|off` or `off` to it does what the commands do.
* The menu bar shows the charge level left of the clock, with `+` while charging.

The charge level blends two estimates. One is the pack voltage, corrected for the voltage drop under load and read off a Li-ion discharge curve. The other counts the current in and out against the pack's capacity. The count keeps the number steady from second to second, and the voltage corrects it over several minutes. ([sensors](sensors.md))

### Character LCD (20x4, I2C)
On a board with an HD44780 20x4 display on a PCF8574 backpack (0x27, or 0x3F). The commands write to a frame buffer and then send only the characters that changed, so the slow I2C link carries little.

> [!WARNING]
> **5 V LCD vs. 3.3 V I2C Hardware:** Most HD44780 displays require **5 V** (`VCC`) for contrast and backlight, while LugalOS boards (RP2350, ESP32-C6, ESP32-P4) use **3.3 V** I2C logic. Many PCF8574 I2C backpacks include onboard pull-up resistors to `VCC` (5 V), which will pull SDA/SCL to 5 V and can damage 3.3 V GPIOs. **Remove the I2C pull-up resistors on the backpack before connecting it** (on common backpacks these are `R8` and `R9` -- verify with a multimeter against `VCC` and SDA/SCL) so the bus is pulled up only to 3.3 V by the MCU/board.
* `clcd`: Status of the display (address, cursor, characters sent, bus failures).
* `clcd init [addr]`: Finds the display (0x27, then 0x3F; or the given hex address) and initializes it. The other commands do this on first use.
* `clcd at X Y TEXT`: Dashboard use. Puts `TEXT` at column X, row Y (from 0), cut off at the edge; nothing scrolls and the cursor is left alone.
* `clcd print TEXT` / `clcd type TEXT`: Terminal use. Writes at the cursor, wraps, and scrolls at the bottom; `print` adds a newline. `\n`, `\r`, backspace and form feed work from programs.
* `clcd mirror [on|off]`: Mirrors the console to the display: what you type and what commands print, with the line editor's cursor moves and erases applied. A board file can start it at boot when a display answers (the C6-Zero does). A dashboard that writes with `clcd at` or `lcd-at` should turn it off first.
* `clcd clear`, `clcd cursor on|off`, `clcd bl on|off`: Clear the buffer, show the blinking cursor, switch the backlight.
* `clcd dash [rounds]`: A sensor dashboard on the display: temperature, humidity, pressure, light, CO2, dew point and the date and time, refreshed every 2 s from the sensor cache; Ctrl-C stops it and the mirror comes back. It is a Lisp program (`tools/sd_root/demos/clcd_dash.lisp`) carried in the image, so it runs on a board with no filesystem; edit the file to change the layout.
* `clcd dump`: Prints what the terminal buffer holds, four rows between bars, and the cursor (for checking the mirror).
* `clcd selftest`: Checks the byte encoding, the changed-character search, the scrolling and the escape sequences, without a display.

### A Lisp program in the EEPROM (`script`)
A node with no card (the ESP32-C6-Zero) can start its own program at boot: up to 3828 bytes of Lisp in the I2C EEPROM (AT24C32 at 0x57, as on a DS3231 module). It runs like `usr_init.lisp`: `init.lisp` runs it after that file, and a board with no `init.lisp` runs it from the boot code. When it returns the shell starts; Ctrl-C ends it. A script whose CRC-32 fails is not run.
* `script`: Whether one is stored, and its size. `script show`, `script run`, `script clear`.
* `script save PATH`: Stores a file from a mounted volume.
* `script begin`, `script put HEX`, `script commit`: Store text sent in pieces. `tools/c6script.py FILE --board zero` does this over the serial port (`--show`, `--clear` too).
* `script selftest`: Checks the header and CRC (on QEMU also a write/corrupt/clear cycle).

An agent's tool call (`ea`) cannot run `script` or write the EEPROM.

### CardKB2 keyboard (UART or I2C)
An M5Stack CardKB2 types into the console. On the C6-Zero it is read on UART: set the unit to UART mode (Fn+Sym+2, then RST) and wire GND, 5V (or 3.3V) and its TX, the **yellow** wire (G26), to GPIO2. M5's page labels that pin RX; on this unit the yellow wire drove the line, which `cardkb scope` shows (pull-down test: `HIGH`). The white wire stays free and GPIO0/1 remain the I2C bus. A board without `CONFIG_CARDKB2_RX_GPIO` reads the unit over I2C (Fn+Sym+1, 0x5F), which has no cursor keys or Ctrl.

Keys in UART mode:
* `Aa` tapped: next letter capital; twice: caps lock; held: shifted.
* `Sym` held: the blue punctuation; tapped: stays on until tapped again.
* `Fn` + Z, X, C, D: cursor left, down, right, up. `Fn` + 1: Esc. `Fn` + Backspace: forward delete.
* `Fn` + `Sym` + a letter: Ctrl-letter (Ctrl-C interrupts).

* `cardkb`: Status. `cardkb init`: Start it, or look again over I2C. `cardkb selftest`.
* `cardkb scope [s]`: Counts level changes on the RX pin (default 5 s) while you press keys: edges without packets mean a unit that talks but is not understood.

### Motion (IMU)
On a board with a BMI270 (the M5Stack Tab5, or a module at 0x69):
* `imu`: One reading: acceleration in g, rotation in deg/s, and pitch and roll in degrees.
* `imu watch [s]`: Five readings a second for `s` seconds (default 10); `q` stops.
* `imu reload`: Uploads the chip's configuration again (a diagnostic).
* `orient [auto|off]`: Turns the display with the board. In `auto` the screen follows within about half a second once the board is held in a new position, and keeps its orientation while the board lies flat or is being turned. All four orientations are used (landscape, portrait, and both upside down). It is the setting `display.orient` (`auto`; `orient off` sets `landscape` or `portrait`, whichever way the display is now), saved and applied at boot; the default on the Tab5 is `auto`. Turning the display by hand (`lcd orient`, Super+O, the reader's `o`) pauses `auto` until `orient auto`.

The BMI270 measures nothing until Bosch's configuration microcode (8 KB, BSD-3 licence, `drivers/bmi270_config.c`) has been uploaded to it. That takes about a second after boot, on the sensor task. The readings also appear in `sensor` and `/proc/sensor/bmi270`, not on MQTT.

### Firmware Updates
* `ota`: The update state as a table: the board and its flash layout, the running image's version, each slot's build id and place in flash (marked `RUNNING`, `active`, `pending`), where the loader or partition table, `/flash0`, the boot records and the identity sector are, and whether the trial confirmed. On a P4 with a C6 mounted at `/c6`, the C6's table follows, with the LLP version each end speaks and whether both run the same build. `ota` is read-only; `cat /dev/ota` has the same data as `key=value` lines. From Lisp: `(ota-info)` ([lisp](../dev/on_device/lisp_scripting.md)).
* `cat /dev/ota`: The node's slots, boot record and update state. Commands (`begin`, `commit`, `switch`, `reboot`, ...) are written to it over 9P, usually by `tools/lota.py` ([updates](../admin/updates.md)).
* `sdio ota [path]` (ESP32-P4): Installs LugalOS on a C6 still running the factory esp-hosted-mcu, over SDIO ([updates](../admin/updates.md)).
* `otakey`: The release key update images must be signed with (its key id), or `no release key`. `otakey set <128 hex>` stores the public key printed by `tools/lota.py keygen` or `pubkey`: from then on the node takes only images signed with it. `otakey clear` removes it. `otakey allow-unsigned` lets the next update image begun within 10 minutes be unsigned, once. A console-only command: an `ea` tool call cannot run it ([updates](../admin/updates.md#signed-images)).

---

## 4. Shell History & Command Expansion

LugalOS maintains persistent, bounded command history preserved across reboots and power cycles in `/sd0/system/history.lisp`:
* **Interactive Navigation**: Use `Up-Arrow` and `Down-Arrow` at the shell prompt to recall previously entered commands across boot cycles (last 10 entries retained).
* `history`: Displays numbered command history entries.
* `history clear`: Clears in-memory and on-disk history log.
* `!n`: Re-executes command number $n$ from history (e.g. `!1`).
* `!!`: Re-executes the most recent command.

---

## 5. Shell Pipelines & Text Filters

LugalOS supports Unix-style composability via the pipe operator (`|`). Commands run in sequential buffered stages:

```text
lsh> help | more
lsh> dmesg | grep -i wlan
lsh> cat /proc/meminfo | grep Heap
lsh> ps | wc -l
```

### Core Text Utilities
| Command | Description | Example |
| :--- | :--- | :--- |
| `grep [-i] [-v] <pat> [f]` | Filter lines matching pattern (`-i` case-insensitive, `-v` invert) | `dmesg \| grep klogd` |
| `head [-n N] [file]` | Emit first $N$ lines (default: 10) | `cat /sd0/log.txt \| head -n 5` |
| `tail [-n N] [file]` | Emit last $N$ lines (default: 10) | `dmesg \| tail -n 15` |
| `wc [-l\|-w\|-c] [file]` | Count lines (`-l`), words (`-w`), or bytes (`-c`) | `ls /sd0 \| wc -l` |
| `echo [text]` | Output text to console or pipeline stream | `echo "hello world" \| wc -w` |
| `more [file]` | View file or pipeline stream with terminal paging | `help \| more` |

---

## 6. Kernel Logging & Diagnostics

LugalOS features a ring buffer kernel logging subsystem ([logging](../dev/kernel/logging.md)):
* `dmesg`: Displays kernel diagnostic ring messages. Background logs are silenced at the interactive prompt to keep typing clean.
* `dmesg -c`: Dumps and clears the kernel log ring.
* `dmesg -f`: Live follow mode (streams new kernel logs until `q` or `Ctrl-C`).
* `cat /proc/kmsg`: Reads current kernel logs from the synthetic VFS.
* `klog`: Displays kernel log statistics, total emitted bytes, and attached output sinks.
* `klog detach console`: Detaches console sink permanently.
* `klog attach console`: Re-enables unconditional kernel log echoing to the console.
* `lockcheck [pairs]`: The lock checker since boot: faults (blocking under a spinlock, console writes from a driver's serve callback, wait cycles), the lock order it has learned (`pairs` lists it) and any inversions, and how long `console_lock` was held: a histogram, the longest hold and who held it, and the last holds of 100 ms or more.
> [!NOTE]
> The self-tests, isolation checks (`*isotest`, `usertest`, `isolationtest`, `deputytest`, `umodetest`), scheduler tests, demos and benchmarks below exist only in a **dev image** (`DEV=1` in `/proc/config`, the default). A release image built with `-DLUGALOS_DEV=OFF` leaves them out; diagnostics such as `pmpdump`, `intrdump` and `lockcheck` stay. See [Hardware Presets](../admin/presets.md#2-boards-and-profiles).

* `chanqtest`: Selftest of the channel layer's waiting callers: turns served in arrival order, a back-to-back client handing over to a waiter, deadlines, and refusals. Prints `CHANQ_SELFTEST_OK` or `CHANQ_SELFTEST_FAIL`.
* `stress [s] [norot] [only=PATHS]` / `stress bg [s] ...`: Load test of the paths tasks share (default 60 s): worker tasks pick at random among formatting, files on `/ram0` and `/sd0`, the local 9P server, channel calls into a busy endpoint, log bursts, shell commands and (on the ESP32-P4) cache maintenance on scratch buffers of their own, and check every result; on the Tab5 the panel is turned every 7 s as well (`norot` leaves it). `only=` limits the workers to some paths, comma-separated: `fmt`, `ram`, `sd`, `p9`, `chan`, `log`, `shell`, `cache` (e.g. `stress 600 only=sd,p9`). Reports iterations and errors per path, and the lock faults, lock-order inversions, I2C failures, log gaps and full stacks seen meanwhile; prints `STRESS_OK` or `STRESS_FAIL`. `bg` runs it in the background and prints the report in the terminal that started it. One run at a time. On the P4 boards, `tools/stress.py --board BOARD --minutes N` adds terminals, typing, 9P over TCP and fast sensor sampling around it (`--norot`, `--only`, and `--bare` for no terminals and no typing).

### Storage, Time & Network
* `sdinfo`: The SD card and its controller, re-read on every run (an empty slot is probed again, so a card inserted since boot is found): card identity, bus width and clock, host status, counters for data-path anomalies, and block 0 with its boot signature (separates a blank card from a broken data path).
* `sdbench [kb]`: Sequential SD read throughput; `sdbench w` measures writes. `fsbench <dir>` is the filesystem write/read/verify benchmark; `edbench [kb] [dir]` times the editor's buffer operations.
* `pcie` / `pcie link`: Summary of StarFive JH7110 PCIe root complexes (link status, speed, width, memory windows, and device count).
* `pcie scan`: Scans and enumerates PCIe devices and functions on Bus 0 and Bus 1, listing Vendor/Device IDs, classes, descriptions, and assigned 32-bit/64-bit BARs.
* `pcie info <port>`: Detailed port diagnostics for root complex 0 or 1 (MMIO register base, ECAM configuration base, allocated 32-bit memory window, link speed and lane count).
* `nvme info`: M.2 NVMe SSD controller status (model name, serial number, firmware revision, total capacity, queue depths, BAR0 address, and PCIe Gen2 link status).
* `nvme bench [read|write|all] [size_mb]`: Measures raw sequential read/write throughput and IOPS across the NVMe SSD storage controller.
* `usb`: Summary of xHCI 1.0 USB host controller state, version, and enabled device slots.
* `usb ports`: Operational status, power state, and negotiated speeds for Root Hub ports.
* `usb tree`: Hierarchical topology of all connected USB root hubs, downstream hubs, and active device functions (VID:PID, device class, driver).
* `mouse [test]`: Reports USB HID mouse state, device slot, cursor coordinates, button flags, and scroll wheel; `mouse test` runs interactive live coordinate tracking until keypress.
* `hdmi` / `hdmi info` / `hdmi status`: Innosilicon HDMI 2.0 TX PHY status, TMDS PLL lock state, and active resolution (StarFive VisionFive 2).
* `hdmi mode [720p|1080p|1440p|uwqhd|4k30]`: Switches HDMI transmitter pixel clocks and TMDS PLL timings (StarFive VisionFive 2).
* `hdmi edid`: Reads and parses connected HDMI monitor EDID block over DDC I2C.
* `display` / `display info` / `display status` / `lcd`: VeriSilicon DC8200 display controller status (scanout dimensions, RGB565 stride, front/back framebuffer physical and virtual addresses, scanline, frames flipped, and VSYNC counter).
* `display mode [720p|1080p|1440p|uwqhd|4k30]`: Dynamically reconfigures DC8200 scanout resolution, back/front framebuffers, and terminal layout (StarFive VisionFive 2).
* `display test`: Renders standard 8-color SMPTE test bars to the HDMI display for 3 seconds, then restores the active terminal.
* `display repaint` / `lcd repaint`: Forces a complete re-conversion of terminal lines to both front and back scanout framebuffers.
* `tz [POSIX-TZ]`: Shows the time zone and whether summer time is in force; with a rule (`tz CET-1CEST,M3.5.0,M10.5.0/3`, `tz UTC0`) sets it.
* `ntp [server-ip]`: Sets the clock over NTP; without an argument it asks the gateway.
* `net`: Network interface status, IP address, netmask, gateway, DNS servers, and RX/TX packet counts.
* `dhcp`: Starts the DHCP client on `eth0` to acquire or renew an IPv4 lease.
* `ping IP`: Sends ICMP echo requests to the target IPv4 address.
* `peers [...]`: The LLP peer table. `p9serve`: Runs the local 9P server on the console link (see the networking guide).
* `setup [start | stop | reset-owner | secret TEXT | net A.B.C.D/N | net off]`: Whether this node is claimed (an `admin` grant exists), and the setup window that lets its owner claim it over the network (15 minutes, closed after five wrong secrets). `start` and `stop` open and close the window; `secret TEXT` stores the setup secret (8-32 printable characters; `tools/provision.py --setup-secret-generate` makes one and prints a label and a Wi-Fi QR payload); `reset-owner` wipes the owner part of the identity (name, Wi-Fi, grants) and leaves the node unclaimed with its uid, device key and secret intact. `net` names the one network the claim door opens on (a Pico 2 W's setup access point sets it itself). A build without `CONFIG_NETWORK_CLAIM` says so and offers no window. Console only: the network cannot reset an owner. On a headless board with a button (Pico 2 and 2 W: BOOTSEL; C6-Zero: BOOT) holding it 5 s does `setup start` and holding it 15 s does `reset-owner`. The ESP32-P4 boards have none: the LCD-7B and Tab5 have a screen and a keyboard, and the NANO's BOOT pin is also the Ethernet MAC's TXD1.
* `peers add NAME KEYHEX [ANAME] [ro|rw|admin]`: also takes `admin`, the grant that may change the owner part over 9P.
* `board`: Which board this is, and which software: `preset` (the build directory: `rp2350-wifi`, `esp32p4`), `board` (the board file), `hardware` (e.g. Waveshare ESP32-P4-NANO), `chip` (with its revision where the chip reports one), `version`, `build`, `tainted`, `name` and `uid`. The same text is `/proc/board`, which anyone may read without a key, and the console banner and boot log carry it as one line.
* `httpd [status | start [PORT] | stop | write on|off]`: The admin web server (default port 80): the admin page at `/` and 9P over a WebSocket at `/9p`, authenticated with a granted key exactly like 9P over TCP. A web session that offers the protected-session extension (the admin page and `p9lib` do; see [protected 9P sessions](../dev/protocols/protected_9p.md)) may write, with every frame tagged against alteration and replay. One that does not is read-only unless `httpd write on` says otherwise (allowing plain writes is allowing a hostile network to forge them). On a board with HTTPS (the ESP32-P4 boards) and a certificate from the owner's CA (`tls`, [HTTPS certificates](../admin/tls.md)), the same server speaks TLS 1.3 on port 443: there an `admin` peer may write, plain HTTP only reads, and the page on port 80 redirects to HTTPS; `status` shows `https:`. The page itself is part of the firmware, so it always matches the node (a client that does not take gzip gets `/flash0/www/admin.html` or `/sd0/www/admin.html` instead, if there is one). Not started at boot, except on a claimed node that serves its page by itself (a Pico 2 W after its setup, a C6-Zero or an ESP32-P4 board once it has an address); at most two sessions (one on the RP2350), with buffers taken when it starts and returned when it stops. `host/p9lib` speaks it as `connect_ws()`.
* `cat /dev/tlsca` (boards with `CONFIG_TLS_CLIENT` or `CONFIG_TLS_SERVER`): the CA the node's TLS clients trust (`ca=p256` and its fingerprint, or `ca=none`); an admin peer writes a CA certificate (PEM) or `clear`. `lugalos-ca trust` installs your root there; MQTT over TLS (`mqttcfg tls://IP`) checks the broker against it.
* `tls [status | keygen | rekey | clear | csr | cert]` (boards with `CONFIG_TLS_SERVER`: the ESP32-P4 boards, the RP2350-LCD-7, the sensor nodes and QEMU): The node's HTTPS key and certificate. `status` (also `/dev/tls`) gives the key's fingerprint, the certificate's subject, issuer and dates, whether the two match, and the names a request would carry; `keygen` makes a key when there is none (refused without hardware entropy), `rekey` replaces it (and drops the certificate), `clear` deletes both; `csr` prints the certificate request (`/dev/tlscsr`), `cert` the installed certificate (`/dev/tlscert`, which also takes a new one, admin only). The owner's CA, `host/ca`, does all of this over 9P: see the [HTTPS certificates guide](../admin/tls.md).
* `wifi ap [start SSID PASSPHRASE [CHANNEL] | stop]` (Pico 2 W): The radio as a WPA2 access point at `192.168.4.1/24`, with an address server and a name server for its clients, for trying the radio by hand. A node runs its own setup access point (see the identity guide); do not start this one while that is up.
* `wifi stats` (Pico 2 W): The CYW43439's health: the receive ring, frames over the bus each way, faults the bus latched (FIFO overflow and underflow, command and data errors), frames the receive path dropped and why, transmit-credit waits, and the chip's own packet counts where its firmware has them. `wifi probe`, `wifi join SSID PSKHEX`, `wifi leave`, `wifi recover`, `wifi trace on|off` bring the radio up by hand, join and leave, and debug it.
* `find [DIR] [PATTERN]`: Searches directory trees under `DIR` (default `.`) and prints matching file paths.
* `md <path>`: Renders a local Markdown file directly in the terminal (`reader <path>` opens it in a proportional serif window on panel boards).
* `screenshot PATH`: Captures the active display or RAM screen framebuffer to storage (`.pbm` or `.ppm` path on `/sd0` or `/ram0`).
* `spartand [start|stop|status]`: Starts or inspects the sandboxed Spartan hypermedia server on port 300 ([Spartan guide](spartan.md)).
* `mqttd [start|stop|status]`: Starts or inspects the embedded MQTT 3.1.1 broker/telemetry daemon ([Sensors guide](sensors.md)).
* `netcfg`: Prints or updates persistent network configuration fields (IP, gateway, netmask, DNS, DHCP).
* `wlan [status|join|leave|scan]`: Wireless LAN configuration and diagnostics on Wi-Fi-capable boards.
* `p9auth`, `p9key`, `p9share`: Configures 9P authentication keys, grants, and console-wire 9P sharing (`tools/p9sync.py`; see [Plan 9 Networking](../admin/networking.md)).
* `llp [status|stats]`: Inspects the LugalOS Link Protocol (LLP) coprocessor transport between ESP32-P4 and ESP32-C6 ([LLP protocol](../dev/protocols/llp.md)).
* `provision`: Factory provisioning helper (console-only; see [Identity](../admin/identity.md)).
* `wdt [status|feed|off]`: Queries or controls the hardware watchdog timer where supported.
* `cal` / `lux`: Prints the calendar month or reads ambient light sensor lux value when a light sensor is present.
* `script [eeprom-save|eeprom-restore|eeprom-clear]`: Manages a Lisp program stored in external I2C EEPROM.
* `ssh [-p PORT] [-i KEY] [-y] [USER@]HOST [CMD...]`: Connects to an SSH-2 server (`curve25519-sha256`, `chacha20-poly1305@openssh.com`, `ssh-ed25519` / `ecdsa-sha2-nistp256` host keys) on PSRAM/64-bit workstation and QEMU builds (`CONFIG_SSH_CLIENT`). Without `CMD`, opens an interactive `xterm-256color` PTY; with `CMD`, runs the command remotely and returns its exit status. `-y` auto-accepts unknown host keys. See [SSH-2 & Git Clients](ssh_and_git.md).
* `ssh-keygen [-f PATH] [-C COMMENT] [-y]`: Generates a 32-byte Ed25519 keypair (`<path>` and `<path>.pub`, defaulting to `/sd0/.ssh/id_ed25519` or `/nvme0/.ssh/id_ed25519`) and prints its `SHA256:` fingerprint (`-y` prints the public key and fingerprint of an existing private key). See [SSH-2 & Git Clients](ssh_and_git.md).
* `git [-C DIR] CMD ...` (`init`, `clone`, `status`, `diff`, `add`, `commit`, `log`, `checkout`, `fetch`, `pull`, `push`): Freestanding Git client (`CONFIG_GIT_CLIENT`, PSRAM/64-bit builds) supporting loose objects, `.git/index` v2, packfile v2, and Smart HTTP/HTTPS (`http://`, `https://`) or SSH (`ssh://`) transport. See [SSH-2 & Git Clients](ssh_and_git.md).

### Randomness & Cryptography
* `randtest [bits]`: Measures the hardware entropy source and names it: on the RP2350 the TRNG (output bits, the time one 192-bit sample takes, and its health-test counts since boot) and the ring oscillator; on the ESP32-P4 and ESP32-C6 the RNG register's words. Prints `RANDTEST_OK` or `RANDTEST_WEAK`. On a board whose source is off or failed (QEMU, a C6 with its radio down, a P4 whose ADC noise source did not start, an RP2350 TRNG that failed its health tests), key generation and signing refuse.
* `cryptotest`: Known-answer tests of the primitives behind signed updates, TLS and protected 9P sessions: SHA-1, HKDF-SHA-256, X25519, ChaCha20-Poly1305 and P-256 ECDSA/ECDH, against their standards' vectors, plus tamper checks. Key generation and signing are skipped (and said to be) without hardware entropy. Prints `CRYPTO_SELFTEST_OK` or `CRYPTO_SELFTEST_FAIL`.
* `cryptotest bench`: The time of each operation on this chip, in microseconds.
* `hmacselftest`: SHA-256 and HMAC-SHA-256 against FIPS 180-4 and RFC 4231.
* `privselftest`: Checks that an `ea` tool call cannot run privileged commands or Lisp primitives, nor write under `system/etc/`, and that the same calls work outside one. Prints `PRIV_SELFTEST_OK` or `PRIV_SELFTEST_FAIL`.

### Hardware Bring-up & Diagnostics
These are bring-up aids for developers. They read hardware state, and some change it.
* `peek ADDR [COUNT]` / `poke ADDR VALUE`: Read words from, or write a word to, a physical address (hex, `0x` optional). M-mode and unrestricted: a stray poke can hang the chip.
* `psram [test [MB]|bench]` (ESP32-P4): PSRAM size, speed and tuning window; `test` runs a pattern test, `bench` measures bandwidth.
* `smpinfo`, `clocks` (ESP32-P4, RP2350): second-hart state and the measured clock tree. `cpufreq MHz` (ESP32-P4 only) changes the CPU clock under live drivers: re-check measurements from a clean boot. `xipcycle` (RP2350) exercises the flash/XIP park handshake without writing; `flashinfo` (ESP32-P4) reports the flash chip.
* `intrdump`, `clicdump` (ESP32-P4): Interrupt controller state. `pmpinfo` reports usable PMP regions and granularity; `pmpdump` dumps every PMP register.
* `i2cdiag` (ESP32-P4): I2C controller diagnostics.
* `emac [scan|link|linktest|stats|promisc on/off|loopback|loopback phy [N]|loopback stress [N]]` (ESP32-P4, VisionFive 2): Ethernet MAC diagnostics. `scan` probes PHY addresses on the MDIO bus, `link` checks speed and duplex, `linktest` verifies link down/up detection, `loopback` runs internal MAC and Motorcomm/RTL PHY loopback tests across frame sizes (60 to 1514 bytes), and `stats` prints hardware DMA descriptors and error counters.
* `audiotest [status|init|dump|reg [register] [value]|exp|amp on|off|vol [0-100]|tone [hz] [ms]|chord|melody|click [n]]` (ESP32-P4): Hardware diagnostic tool for audio codecs (ES8388 on Tab5, ES8311 on LCD-7B/NANO), power amplifier control (NS4150B), and I2S0 peripheral AHB-GDMA streaming audio. `reg` reads or writes codec registers, `exp` dumps IO expanders on Tab5, `vol` sets hardware codec output volume (0-100%), `tone` plays a pure fixed-point sine wave, `chord` plays a 4-voice celestial ambient chime chord, and `melody` plays Beethoven Fuer Elise. `click [n]` makes n on-screen keyboard clicks 300 ms apart (5 by default) whatever `ui.click_sound` says, then prints what they did: the click stream's starts and refusals, the clicks played.
* `audio [status|beep|volume|mute|unmute|play]` (ESP32-P4, VisionFive 2): Audio subsystem management and tone generation. `status` reports hardware audio controller, sample rate, mute status, and volume; `beep [freq_hz] [duration_ms]` generates a pure sine tone; `volume [0..100]` sets output volume; `mute` and `unmute` control hardware pin drivers; `play FILE.WAV` streams 16-bit uncompressed PCM audio from the filesystem.
* `volume [0-100]` (ESP32-P4, VisionFive 2): Query or adjust hardware audio volume percentage (0% to 100%).
* `play FILE.WAV` (ESP32-P4, VisionFive 2): Stream and play a WAV audio file through the speaker or 3.5mm headphone jack.
* `gemm [bench|test]` (VisionFive 2): Multicore INT8 General Matrix Multiply (GEMM) engine and neural network quantized layer benchmark across SiFive U74 cores (Harts 1..4). Compares single-core, dual-core, and quad-core throughput and validates 100% numerical accuracy.
* `kbd [desc|on|off]`, `kbdlog [s]`: The USB keyboard host (keyboards and boot mice, behind one hub): state, the devices found (`BOOT KEYBOARD`, `BOOT MOUSE`), descriptors, switching it off to leave the port to `usbprobe`, and a log of reports for `s` seconds (default 30).
* `usbprobe`, `usbprobe loop`, `boardprobe`, `uart1pins`, `uart1test [ms]` (RP2350): PIO-USB and UART1 pin and loopback probes for board bring-up.
* `led R G B` / `led off` (ESP32-C6): The on-board RGB LED, 0-255 per channel.
* `ms` (every board with a panel or HDMI screen): a mouse, injected through the same calls a USB mouse driver makes, so pointer input can be tested without one. `ms move X Y` moves the pointer to screen pixel X,Y (hover: the control under it is outlined); `ms click [X Y] [right|middle]` clicks there (a left click acts as a tap; a right click opens the context menu, as a long press does: a document's action sheet in the launcher); `ms drag X0 Y0 X1 Y1` drags with the left button held; `ms wheel DY [DX]` turns the wheel DY notches away from you (negative: towards you), scrolling the window under the pointer, and tilts it DX notches right or left, moving along the ribbon a window at a time; with natural scrolling (the default) the content follows the wheel: away scrolls down, a left tilt goes to the window on the right. `ms` alone prints the injected pointer's place. On the VisionFive 2 the cursor follows it.
* `cursor`, `cursor show|hide`, `cursor speed PCT` (every board with a panel or HDMI screen): the mouse cursor -- where it is, whether it shows, the pointer speed, whether a mouse is attached. `show` and `hide` act now (the mouse's next motion shows it again, a finger hides it); `speed` sets `input.pointer_speed` (25..400 %).
* `key NAME|TEXT ...` (every board with a panel or HDMI screen): keys for the focused view (a Lisp program's `ui-` window, the launcher, the reader), as a local keyboard sends them, so keyboard use can be tested without one. A NAME is `tab`, `enter`, `esc`, `space`, `bs`, `del`, `left`, `right`, `up`, `down`, `home`, `end`, `pgup` or `pgdn`, with any of the prefixes `shift-`, `ctrl-`, `alt-`, `cmd-` (`shift-tab`, `cmd-c`); anything else is typed character by character, and `"two words"` with its space. The serial console itself types into the focused terminal, not into a view.
* `ui` (the same boards): the Lisp program's `ui-` window -- its size in points and scale, where it is on the screen, each widget's rectangle in screen pixels (`hit ID.INDEX at X Y size W H`, the places `ms click` and `ts tap` reach), the focus, and its text fields' text and lists' scroll. `ui: closed` when no program has one open.
* `ts`, `ts log [s]` (touch boards): the touch controller's state and counters, and a log of presses, taps and swipes. `ts tap X Y` and `ts swipe left|right|up|down|top` inject a tap at screen pixel X,Y or a swipe (`top`: down from the top edge, which leaves full screen), through the same path a finger takes, so touch flows can be driven from the serial console or a test. A tap comes as a finger's does: pressed (the control under it shows pressed), released, tapped; `ts tap X Y hold` keeps it down 150 ms first, as a slow finger would. `ts hold X Y MS` holds a finger there for MS ms: the press, the long press at 500 ms (a title bar's menu, a text field's) and a repeat every 80 ms from then on, the release, and no tap. `ts drag X0 Y0 X1 Y1` presses a finger on what takes a drag there (a column's edge, a stack's gap, a slider), moves it to X1 Y1 and lifts it. `ts stroke X0 Y0 X1 Y1 MS` (the P4 panels) has the touch task play a finger's stroke from X0,Y0 to X1,Y1 over MS ms (40..5000), through the same decisions a finger meets when it touches down -- the edge band, the chrome, the on-screen keyboard, a window that claims the pointer -- and prints them: `edge`, `window manager's` (a vertical stroke that steps the ribbon or the stack), `owner` (the claiming window, or -1) and the swipes, drags and taps it made. `ts osk` prints where the on-screen keyboard is; `ts osk show` opens it on the focused terminal first, `ts osk hide` puts it away. The serial console types into the focused terminal, as the keyboard does.
* `viewtest [open]` (panel boards and QEMU's RAM screen, dev builds): A view of its own window type (`drivers/viewtest.c`) with one button. `open` opens or focuses its window; `viewtest` prints what it has been told: taps (and those on the button), keys, resizes and focus changes. It checks the view framework: a new view is its type, its ops and their entry in `view_for_window()`, with nothing of its own in the screen or the compositor.
* `eventtest start [tilt]`, `eventtest`, `eventtest stop` (panel boards, dev builds): A program with a canvas window `eventtest` beside the terminal that reads its window's events in a task of its own and counts them by type: taps, focus, suspend and resume, resize, and the system's events -- the keyboard attached or gone (input mode), the display's rotation, the battery's charge and charging, a setting changed, and with `tilt` the gravity in the screen's frame while it has the focus (boards with an IMU). Bare: the counts, and the last value of each system event. A new window is told the system's state when it opens. It closes its window when asked, as a program should.
* `closetest`, `closetest done` (panel boards, dev builds): Plays a program that stops answering, for the close protocol ([ribbon](ribbon.md)): opens a canvas window `closetest`, reads its events once, closes it with `Cmd+Q` and then does not read them again; after 600 ms it says whether the window is still there -- the not-responding alert is up over the launcher by then. `closetest done` lets go of the canvas, as the program would when it ends; the alert goes with it. `closetest game`: a program that answers slowly -- ceres in a task of its own, as the launcher starts it, closed with the keyboard's `Cmd+Q`; it says how long ceres took to close its window (about half a second: no alert, it read the request). `launcher status` shows the alert's title and the close watch.
* `uxbench [doc [dir]]` (panel boards, dev builds): Times the ribbon's interactions from input to glass: focus moves and pans, reader line scroll, page scroll and redraw, the launcher's Shortcuts and Files faces redrawn, the Files list dragged a step at a time (in `dir`, default `/sd0`: a directory of 500 entries measures the long list), and a tap on the Settings app's pointer-speed stepper (+ and - in turn, so the setting ends as it was). Prints median and p95 per action; for the launcher and the Settings app the view's drawing passes per action and their stages (its own drawing, its picture copied to the screen, the wait for the compositor's buffer); and, on the ESP32-P4, the converted frames' stages (snapshot, 1-bpp conversion, reader -- the views' GRAY8 surfaces composited --, canvas, terminal cells, cache write-back). Opens a reader on `doc` (default `shell.md`), the launcher and the Settings app (at Input) if they are not open, and closes them afterwards; the launcher's face and directory are put back. `lcd stats live on|off` (ESP32-P4) prints frames per second and frame time once a second while the panel converts; `lcd stats reset` empties the frame record. `lcd check` (ESP32-P4, double-buffered) compares the frame as drawn incrementally against a forced full redraw of the same state and reports the pixels that differ; `uxbench` runs it after each scenario.
* `ramscreen W H`: Resizes the RAM screen (boards without a panel), e.g. `ramscreen 1024 600` to test layouts under QEMU. The screen built so far is dropped.
* `ramscreen turn`: Turns the RAM screen a quarter (800 x 480 becomes 480 x 800), its windows kept, as the Tab5's panel turns -- so the portrait ribbon (`doc/user/ribbon.md`) is tested under QEMU. Not on the RP2350, which has no portrait ribbon.
* `vterm`: Lists the virtual terminals. `radioosi` (ESP32-C6): Self-test of the radio blob's OS interface.
* `priostress`, `smpload`, `pinall`, `flashpark`: Scheduler and SMP test loads (equal-priority fairness, background load on every hart, pinning every task to hart 0, the flash-write park handshake).

---

## 7. Built-in Applications & Languages

From `lsh`, you can immediately invoke native applications:
* `lisp`: Starts the interactive Scheme/Lisp REPL environment ([Lisp scripting](cas.md)).
* `e [file]`: Opens the full-screen Emacs editor ([editors](editors.md)).
* `ed [file]`: Opens the teletype line editor ([editors](editors.md)).
* `writer [file | dir | list]` (panel boards): Opens the Obsidian-style WYSIWYG Markdown writer and note vault ([writer](writer.md)) on a single file or a directory tree of notes (`writer list` lists active windows).
* `chess [touch]`: Launches the chess computer UI ([chess](chess.md)). Running bare `chess` opens the split-terminal keyboard REPL; running `chess touch` opens the standalone touch-first graphical board with tap piece selection and Classic Mac toolbar controls.
* `moonbase [bench|micro]`: Launches Moonbase Lambda, a 2D isometric lunar city-builder simulation ([Moonbase Lambda](moonbase.md); ESP32-P4, VisionFive 2, and SDL3 host).
* `ceres` (or `scroller`): Launches Ceres Alpha, a 2D horizontal arcade scroller set in the subterranean cavern network of dwarf planet Ceres ([Ceres Alpha](ceres.md); ESP32-P4 and VisionFive 2). Controls: Arrow keys or `W`/`A`/`S`/`D` (thrust), `Space` (laser), `B` / `K` / `Enter` (bomb), `P` (pause), `R` (retry), `Q` / `Esc` (quit).
* `open <path>`: Opens a file with the application its extension names -- Markdown, Gemtext, and EPUB (`.epub`) in the reader, Lisp, C, headers and text in the editor -- as that application's own command would (`reader <path>`, `e <path>`). The same resolver serves the launcher.
* `shortcuts`, `shortcuts add app|doc|dir|book TARGET [LABEL]`, `shortcuts remove N`, `shortcuts move N BY`, `shortcuts rename N LABEL`, `shortcuts reset` (boards with a screen): The launcher's shortcuts ([The Launcher](launcher.md)). Bare: each one's index, type, label, target and icon. `add` appends one (an app's id or a path; the label defaults to the app's title or the file's name; one already there is not added twice), `remove` and `move` take its index (`move 3 -1`: one to the left), `rename` its index and the new label, `reset` brings the defaults back and removes the file. Each change is written to `/sd0/system/shortcuts` (`/flash0/system/shortcuts` without a card) at once.
* `settings`, `settings get KEY`, `settings set KEY VALUE`, `settings reset KEY`, `settings check`, `settings open [SECTION]`, `settings view`: The settings store. Bare: every setting with its value, default and range or choices -- `audio.volume` (0..100), `display.brightness` (10..100), `display.orient` (landscape, portrait, auto; the Tab5, default auto), `display.warmth` (0..10: the paper from white to a light warm paper at 5, then on to a deep sepia at 10), `display.warm_ink` (on: the ink warms with the paper, from black to dark brown by 5; off: black ink), `input.natural_scroll` (on: the content follows the mouse wheel, as on a Macintosh; off: the wheel moves the view), `input.pointer_speed` (25..400 %: how far the pointer moves for a mouse's motion), `launcher.face`, `ui.click_sound`, `ui.osk_preview`, `ui.text_size` (small, medium, large: the reader's body text -- 13, 16 and 24 px on the 7B, 24, 32 and 40 px on the Tab5; the RP2350 has one size). `set` takes a number, a choice's name, or on/off; it applies at once (volume, backlight, rotation) and is saved to `/sd0/system/settings` (`/flash0/system/settings` without a card) about two seconds after the last change -- the settings that differ from their defaults, so a new default reaches a card saved before it; the file is read and applied at boot. Each change is told to every window. `check` verifies the table and the warmth colours. `open` opens the Settings app at the section it was left at, or at SECTION (`display`, `sound`, `input`, `power`, `network`, `storage`, `about`) (panel boards; also its tile in the launcher, the menu bar's gear, `Cmd+,`): Display, Sound, Input, Power, Network, Storage and About, by touch, mouse or keys -- Tab and the arrows move the focus, Enter acts, Left / Right step a slider, Esc goes back from a section in a narrow window. `view` prints the app's state and its controls' hit-boxes (window coordinates), and the ink and paper colours applied.
* `icons`, `icons check`: The built-in icons' names (each at 32 x 32 and 64 x 64; `launcher gallery` shows them on its Icons tab); `check` verifies their table is in order and complete. They are generated from `assets/icons/*.png` by `tools/gen_icons.py` (a first set drawn by `tools/draw_icons.py`; any PNG may be replaced by drawn art).
* `apps`, `apps info ID`, `apps check`: The application registry: each application's id, title and command line; one application's icon, capabilities (touch, keyboard, full-screen, single-instance) and the file types it opens; `check` verifies the registry's tables are in order (the lookups search them).
* `ribbon [list|focus N|left|right|move left|move right|selftest]` (panel boards and QEMU's RAM screen): The ribbon's windows. Bare or `list`: the ribbon's axis (`X` across, `Y` down a portrait screen) and view, each window's type, id, size (columns across, rows down) and place along the ribbon, the focused one marked `*`, whether a window is full screen (and the hint or the revealed bars over it), a stacked window's place in its stack (`stack: 2 of 2, 13 rows, y 244..471`, its text rows and its frame's first and last pixel row), an open title-bar menu's items with their places on the screen (`menu [1] 1/2 Width at 549 61 size 248 20`, and `(dimmed)` / `(ticked)`), the menu bar's status area as the screen x ranges a tap there opens the Settings app at (`status: sd 715..737 settings 738..799`; `settings` the gear and the clock, `sd`, `wifi`, `p9`, `battery` their sections), and what the window was last told about itself -- whether it has the focus and whether it shows on the screen (the events a program or a view gets when either changes; a blanked panel shows nothing). `focus N` focuses window N, `left` / `right` the one beside the focused one, `move left` / `move right` moves the focused window; `selftest` checks the ribbon's layout code.
* `launcher [open|close|status|gallery]`: Opens, focuses, closes, or queries the Touch Launcher (`RIBBON_WIN_LAUNCHER`) window on the ribbon; `status` also lists its widgets' hit-boxes, relative to the window, and their touch areas, an alert's title if one is up, and the close watch: the program windows asked to close and not yet closed, and how many not-responding alerts were shown. `gallery` shows the toolkit's controls in its place -- tab bar, toggle, checkbox, slider, progress bar, path bar, text field, dialog, action sheet -- to try by touch and by keys; its Done button returns. Automatically opened on terminal boards when no USB keyboard is attached at boot or when a keyboard is unplugged ([ribbon](ribbon.md)).
* `zmachine [story]`: Launches the Z-machine Version 3 interactive fiction interpreter with canvas auto-mapping ([interactive fiction](zmachine.md)).
* `cc <src> <dst>`: Compiles a C11 source file on-device to a native RISC-V ELF binary using `chibicc` ([C programming](../dev/on_device/c_programming.md)).
* `mpy [-c code | -m mod | script.py]` / `python`: Runs the U-mode MicroPython v1.24.1 interpreter (`mpy.elf`) with soft-float math, `uasyncio`, `urequests` (HTTPS), `mip`, and `lugal.*` bindings ([MicroPython](python.md)).
* `exec <elf>`: Loads and executes a RISC-V ELF binary confined to a U-mode PMP memory domain.

---

## 8. On-Device Help Commands

* `help`: Displays a quick command reference categorized by topic.
* `help test`: Displays internal hardware verification and self-test commands.
* `help <topic>` or `man <topic>`: Opens the interactive topic viewer (e.g. `man editors`, `man ribbon`, `man cas`).

---

**Navigation:** [<- User Manual](index.md) | [Documentation Index](../README.md)
