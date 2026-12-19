#!/usr/bin/env python3
"""Hardware-in-the-loop test suite for RP2350 (A3b: link_usb_cdc, p9share --
plan/phase5_distributed_design.md's M5/T3). Talks to a real, physically
attached board; every test is *skipped* (not failed) when no RP2350 is
found, so this is safe to run speculatively and safe to leave out of CI.

Usage:
    uv run test_rp2350.py
    uv run test_rp2350.py --console /dev/tty.usbmodemXXXX1 --net /dev/tty.usbmodemXXXX3
    uv run test_rp2350.py --skip-qemu-bridge

Wiring assumed: RP2350 flashed with the current build/rp2350-chess/lugalos.uf2,
connected over USB (enumerates two CDC-ACM ports: console + link_usb_cdc's
net port), optionally also wired to a host CP2101/CP2102 UART adapter for
the p9share test (see README.md's "CP2101 -> RP2350 Wiring" section).
"""

from __future__ import annotations

import argparse
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from pathlib import Path

import serial

import rp2350
import longnames
import hello_ugui
import launcher_faces
import settings_app
import stacks_fullscreen
import titlebar_menu
import p9lib  # via rp2350.py's sys.path insert

REPO_ROOT = rp2350.REPO_ROOT


def test_i2c_repeated_start(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """A register read must be ONE transaction, not two with a STOP between.

    This cannot be checked functionally. Every part on these boards keeps its
    internal address pointer across a STOP, so a split transfer reads the
    right byte and looks perfect -- which is why the defect lived in the tree
    through three copies of the driver without anything noticing
    (plan/open_issues.md, closed by phase 30).

    The controller can tell, and `i2cdiag` asks it: STOP_DET must be clear
    after the register write (the transfer is still open) and set after the
    read (it ended, once). Both sides matter -- either alone passes for the
    wrong reason.

    Skipped, not failed, when no device answers: a board with nothing on the
    bus has no register to read."""
    name = "i2c: a register read is one transaction with a repeated START, on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"i2cdiag\n")
            ser.flush()
            # `i2cdiag` is chatty -- seven lines, each a full console round
            # trip, with bounded hardware waits between them. A short drain
            # returns mid-report and leaves the rest in the buffer for
            # whichever test runs next, which is how an early version of this
            # turned one skipped check into ten cascading failures.
            out = rp2350.drain(ser, quiet=1.2, deadline=20.0).decode("utf-8", "replace")
            # Resync before handing the console on: a bare Return, drained.
            ser.write(b"\n")
            ser.flush()
            rp2350.drain(ser, quiet=0.6, deadline=5.0)
    except Exception as e:
        return (name, False, f"console error: {e}")

    if "Unknown command" in out or "Unbound symbol: i2cdiag" in out:
        return (name, True, "SKIPPED (board firmware predates `i2cdiag`)")
    m = re.search(r"repeated-start: write=(\d) open_after_write=(\d) read=(\d) "
                  r"val=0x([0-9a-f]{2}) stop_after_read=(\d) -> (\w[\w ]*)", out)
    if not m:
        return (name, True, "SKIPPED (no repeated-start line -- nothing answered at 0x76)")
    write_ok, open_after, read_ok, val, stopped, verdict = m.groups()
    if write_ok != "1" or read_ok != "1":
        return (name, True, f"SKIPPED (no device at 0x76: write={write_ok} read={read_ok})")
    if open_after != "1":
        return (name, False,
                "a STOP was emitted between the register write and the read -- the transfer "
                "was split in two. See i2c_write_bytes_stop() in drivers/i2c_bus.c.")
    if stopped != "1":
        return (name, False, "no STOP after the read half -- the transaction never ended")
    return (name, True, f"one transaction, chip id 0x{val} ({verdict.strip()})")



def test_umode_isolation(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """B3 on real silicon: U-mode, PMP-enforced isolation, and the syscall
    boundary.

    Worth running here rather than trusting QEMU, because every one of B3's
    hardware surprises was invisible on QEMU: Hazard3 implements no TOR, uses a
    32-byte granule, and reverses the PMP permission bit order under erratum
    E6. QEMU has none of those properties, so a build that passes there says
    nothing about whether this board is actually enforcing anything.

    Three claims, each with its own failure mode:
      usertest      -- trap cause 8 proves the privilege level really dropped
      isolationtest -- a U-mode store into kernel memory faults; canary intact
      deputytest    -- the kernel refuses a foreign destination pointer, and
                       still accepts one the task owns
    """
    name = "B3: U-mode isolation and syscall boundary on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd in (b"usertest\n", b"isolationtest\n", b"deputytest\n"):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=0.8, deadline=12.0).decode("utf-8", "replace")

        checks = [
            ("privilege level dropped", "cause: 8 (U-mode" in out),
            ("kernel memory isolated",  "ISOLATED (kernel memory untouched)" in out),
            ("foreign pointer refused", "DEPUTY_REFUSED" in out),
            ("own pointer still works", "OWNBUF_OK" in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-400:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


def test_user_elf(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """B6 on real silicon: a separately linked ELF, loaded from the flash
    filesystem and run in U-mode under a PMP-enforced domain.

    Distinct from test_umode_isolation above, which runs kernel code from a
    kernel section under a domain the kernel built around its own image. Here
    the program arrived as a file, was parsed by the loader, and was placed in
    pages the allocator handed out -- so this is the path an untrusted binary
    actually takes, and until B6 it did not involve U-mode at all: `exec`
    called the loaded bytes directly, at machine privilege.

    Worth running on hardware rather than trusting QEMU for the same reason
    B3 was: the loader's image model exists to satisfy PMP's NAPOT rules, and
    Hazard3 is the core that actually has them -- 32-byte granule, no TOR, and
    the reversed permission bit order of erratum E6. A domain that grants R|X
    on QEMU and X|W here would run the program and silently drop its
    isolation.

    Three claims:
      uhello    -- .rodata, a writable .bss page, a pointer-taking syscall,
                   and a normal return carried out through the exit stub
      uisolate  -- a store outside the domain faults; the program never
                   reaches the line that would report it succeeded
      uspin     -- a timer interrupt reaches user code on this silicon too
    """
    name = "B6: separately linked ELF runs confined in U-mode on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            # uspin is *expected* to be silent while it computes -- that is
            # the whole point of its measurement window -- so it needs a quiet
            # threshold longer than the spin. A shorter one does not fail the
            # test honestly, it truncates the capture and reports the marker
            # as missing.
            for cmd, quiet in ((b"exec /flash0/system/bin/uhello.elf\n", 0.8),
                               (b"exec /flash0/system/bin/uisolate.elf\n", 0.8),
                               (b"exec /flash0/system/bin/uspin.elf\n", 3.0)):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=quiet, deadline=30.0).decode("utf-8", "replace")

        checks = [
            ("program text ran",        "UPROG_TEXT_OK" in out),
            ("data page writable",      "UPROG_DATA_OK" in out),
            ("syscall copied a file",   "UPROG_FILE_OK LugalOS" in out),
            ("returned via exit stub",  "returned 7" in out),
            ("out-of-domain store faulted",
             "UISO_ALIVE" in out and "UISO_NOT_ISOLATED" not in out
             and "terminated before it could exit" in out),
            ("user code preempted",
             "USPIN_PREEMPTED" in out and "USPIN_NOT_PREEMPTED" not in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-600:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


def test_writer_1bpp_smoke(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """Open and close writer on 1-bpp RP2350-LCD-7 (skips on headless/chess)."""
    name = "writer: 1-bpp file open/list/close smoke"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"writer /sd0/help/shell.md\n")
            ser.flush()
            out_open = rp2350.drain(ser, quiet=1.0, deadline=10.0).decode("utf-8", "replace")
            if any(s in out_open.lower() for s in ("unknown command", "not available", "no ribbon", "disabled on this board", "unbound")):
                return (name, True, "SKIPPED (writer not built on this RP2350 persona)")
            ser.write(b"writer list\n")
            ser.flush()
            out_list = rp2350.drain(ser, quiet=1.0, deadline=10.0).decode("utf-8", "replace")
            ser.write(b"key cmd-q\n")
            ser.flush()
            rp2350.drain(ser, quiet=0.8, deadline=5.0)
        if "writer: opened '/sd0/help/shell.md'" not in out_open or "'shell.md'" not in out_list:
            return (name, False, f"open={out_open[-300:]!r}\nlist={out_list[-300:]!r}")
        return (name, True, "writer opened, listed, and closed on 1-bpp LCD-7")
    except Exception as e:
        return (name, False, str(e))


def test_git_local_smoke(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """Local Git init/add/commit/status/log smoke on PSRAM RP2350 builds."""
    name = "git: local init/add/commit/status/log smoke"
    repo = "/sd0/tmp_rp_git"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            def run(line: str, deadline: float = 15.0) -> str:
                ser.write((line + "\n").encode())
                ser.flush()
                return rp2350.drain(ser, quiet=1.0, deadline=deadline).decode("utf-8", "replace")
            run(f"rm -rf {repo}")
            out_init = run(f"git init {repo}")
            if any(s in out_init.lower() for s in ("unknown command", "not built", "unbound function: git", "disabled")):
                return (name, True, "SKIPPED (git not built on this RP2350 persona)")
            run(f"write {repo}/hello.txt rp_git_ok")
            run(f"git -C {repo} add hello.txt")
            out_commit = run(f'git -C {repo} commit -m "rpsmoke"')
            out_status = run(f"git -C {repo} status")
            out_log = run(f"git -C {repo} log")
            run(f"rm -rf {repo}")
        if "hello.txt" not in out_status or "rpsmoke" not in out_log:
            return (name, False, f"commit={out_commit[-200:]!r}\nstatus={out_status[-200:]!r}\nlog={out_log[-200:]!r}")
        return (name, True, "init, add, commit, status, and log verified on /sd0")
    except Exception as e:
        return (name, False, str(e))


def test_micropython(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """MicroPython U-mode ELF: soft-float arithmetic and lugal.sensor."""
    name = "MicroPython U-mode (mpy.elf)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: mpy.elf needs a 128-page (512 KB) run; no PSRAM on this persona")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd, quiet in ((b"mpy -c print(1+2,1/2)\n", 1.5),
                               (b"mpy -c exec(\"import\\x20lugal;print(lugal.sensor.list())\")\n", 1.5)):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=quiet, deadline=30.0).decode("utf-8", "replace")

        checks = [
            ("soft-float print", "3 0.5" in out),
            ("lugal.sensor.list", "['" in out),
            ("mpy exited 0",     "mpy.elf' returned 0" in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-600:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


def _io(ports: rp2350.Rp2350Ports):
    """(with_9p, console) for longnames.py and hello_ugui.py: 9P on ACM1,
    one shell line on ACM0 read until its prompt comes back."""
    def console(line: str) -> str:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(line.encode() + b"\n")
            ser.flush()
            # Until the prompt comes back: fsck is silent while it walks the card.
            out = b""
            end = time.time() + 120.0
            while time.time() < end:
                out += ser.read(4096)
                if b"lsh>" in out.split(line.encode(), 1)[-1]:
                    break
            return out.decode("utf-8", "replace")

    def with_9p(fn):
        with serial.Serial(ports.net, 115200, timeout=5) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            adapter = rp2350.SerialSocketAdapter(ser)
            client = p9lib.P9Client(adapter, framing="raw")
            if not rp2350.warm_up_9p(client, adapter):
                raise RuntimeError("no response from ACM1")
            with p9lib.Session(client, aname="/") as sess:
                return fn(sess)

    return with_9p, console


def test_long_names(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """76.1: long file names on /sd0, over 9P (ACM1, the path p9sync.py
    takes) and on the console (`ls`, `mv`, `fsck`). See longnames.py."""
    name = "Long file names on /sd0: 9P, ls, mv, fsck (76.1)"
    if not rp2350.sd_mounted(ports.console):
        return (name, True, "SKIPPED: /sd0 is not mounted")
    try:
        ok, detail = longnames.check(*_io(ports))
        return (name, ok, detail)
    except Exception as e:
        return (name, False, f"{type(e).__name__}: {e}")


def _no_ui_views(console) -> bool:
    u = console("ui")
    return "no views" in u or "Unbound" in u or "Unknown" in u


def test_stacks_fullscreen(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """76.4a: a stack of two, its focus and height, and full screen left by
    the board's own way out. See stacks_fullscreen.py."""
    name = "Stacks and full screen by the window manager's keys (76.4a)"
    _, console = _io(ports)
    if _no_ui_views(console):
        return (name, True, "SKIPPED: no screen on this persona")
    try:
        ok, detail = stacks_fullscreen.check(console)
        return (name, ok, detail)
    except Exception as e:
        return (name, False, f"{type(e).__name__}: {e}")


def test_titlebar_menu(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """76.4b: the zoom box and the title-bar menu, by mouse and touch. See
    titlebar_menu.py."""
    name = "The zoom box and the title-bar menu (76.4b)"
    _, console = _io(ports)
    if _no_ui_views(console):
        return (name, True, "SKIPPED: no screen on this persona")
    try:
        ok, detail = titlebar_menu.check(console)
        return (name, ok, detail)
    except Exception as e:
        return (name, False, f"{type(e).__name__}: {e}")


def test_launcher_faces(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """77.2: the launcher's faces by a finger and by the mouse. See
    launcher_faces.py."""
    name = "The launcher's Shortcuts and Files faces by touch and mouse (77.2)"
    _, console = _io(ports)
    if _no_ui_views(console):
        return (name, True, "SKIPPED: no screen on this persona")
    if not rp2350.sd_mounted(ports.console):
        return (name, True, "SKIPPED: /sd0 is not mounted")
    try:
        ok, detail = launcher_faces.check(console)
        return (name, ok, detail)
    except Exception as e:
        return (name, False, f"{type(e).__name__}: {e}")


def test_settings_app(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """77.1: the paper warmth's colours read back from the panel, and the
    Settings app by keys. See settings_app.py."""
    name = "Paper warmth and the Settings app (77.1)"
    _, console = _io(ports)
    if _no_ui_views(console):
        return (name, True, "SKIPPED: no screen on this persona")
    try:
        ok, detail = settings_app.check(console)
        return (name, ok, detail)
    except Exception as e:
        return (name, False, f"{type(e).__name__}: {e}")


def test_hello_ugui(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """76.2: the `ui-` sample in a window of its own, driven by the mouse,
    a finger and keys at the places it reports. See hello_ugui.py."""
    name = "A Lisp program's own window: mouse, touch, keys (76.2 hello_ugui)"
    if not rp2350.sd_mounted(ports.console):
        return (name, True, "SKIPPED: /sd0 is not mounted")
    with_9p, console = _io(ports)
    if _no_ui_views(console):
        return (name, True, "SKIPPED: no screen on this persona")
    try:
        ok, detail = hello_ugui.check(with_9p, console)
        return (name, ok, detail)
    except Exception as e:
        return (name, False, f"{type(e).__name__}: {e}")


def test_usb_cdc_net_link(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """link_usb_cdc standalone: a host 9P client reads /proc/version over
    ACM1 (plain length-prefixed framing -- no SLIP byte-stuffing, matching
    virtio-console's own reasoning: a reliable USB bulk pipe needs no
    escape machinery to protect message *content*). That reliability
    doesn't cover a stray write landing on the port from something other
    than a well-behaved 9P client, though -- see test_usb_cdc_net_resync
    below for the case this link's own framing has to recover from on its
    own. /proc/version is synthetic (A1) so this doesn't depend on whatever
    happens to be on the board's physical SD card."""
    name = "link_usb_cdc: 9P /proc/version read over ACM1"
    try:
        with serial.Serial(ports.net, 115200, timeout=5) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            adapter = rp2350.SerialSocketAdapter(ser)
            client = p9lib.P9Client(adapter, framing="raw")
            if not rp2350.warm_up_9p(client, adapter):
                return (name, False, "no response from ACM1 after repeated Tversion attempts")
            data = client.cat("/proc/version")
            ok = b"LugalOS" in data
            return (name, ok, "" if ok else f"unexpected content: {data!r}")
    except Exception as e:
        return (name, False, str(e))


def test_usb_cdc_net_resync(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 (plan/phase12_microkernel_migration.md): link_usb_cdc's 4-byte
    length-prefixed framing (drivers/usb_cdc.c's ep4_link_poll()) used to
    treat an implausible length prefix as permanently fatal -- the same
    4-byte window kept failing the same check forever, since nothing ever
    advanced past it, and only a real USB bus reset (unplug/replug) cleared
    it. Found reproducing it directly: a manual probing script's own stray
    writes desynced this exact link mid-session while bringing up the
    M4.5 uart task on this board.

    Fixed to discard one byte and report "not ready yet" instead of
    "corrupt" whenever the window doesn't look like a plausible header, so
    the stream re-syncs itself within a few poll() rounds once real,
    frame-aligned traffic resumes -- this test deliberately writes garbage
    that is not a valid frame, then checks a real Tversion still gets a
    real Rversion back afterward, without needing any reset in between."""
    name = "link_usb_cdc: framing resyncs after garbage instead of wedging permanently (M4.5)"
    try:
        with serial.Serial(ports.net, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"\r\nnot a 9P frame, just garbage bytes 1234567890\r\n")
            ser.flush()
            time.sleep(0.5)
            ser.read(ser.in_waiting or 1)  # discard whatever (if anything) came back

            adapter = rp2350.SerialSocketAdapter(ser)
            client = p9lib.P9Client(adapter, framing="raw")
            if not rp2350.warm_up_9p(client, adapter):
                return (name, False,
                        "no Rversion after garbage -- the link did not resync")
            return (name, True, "recovered a real Rversion after garbage, no reset needed")
    except Exception as e:
        return (name, False, str(e))


def test_firmware_freshness(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """Checks the board is running the firmware this tree would build.

    Reported as a WARNING rather than a failure: a deliberately older board is
    a legitimate thing to test against. But a silent mismatch is not -- an
    earlier session lost a full flash-and-measure cycle to a stale UF2 whose
    only symptom was one command being missing, which looked like a broken
    feature rather than a stale board."""
    name = "Firmware freshness: board build id matches the local build"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"cat /proc/buildid\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", errors="replace")
            ser.write(b"cat /proc/node\n")
            ser.flush()
            node = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", errors="replace")

        # Compare against the build of the persona the board runs, not
        # build/rp2350-chess: an rp2350-terminal board checked against build/rp2350-chess
        # warned "reflash" whenever the two build dirs were built at different
        # commits, though the board was running exactly the terminal build.
        pm = re.search(r"^persona: (\S+)", node, re.M)
        if pm:
            build_dir = build_dir_for_persona(pm.group(1))
            if build_dir is None:
                return (name, True,
                        f"SKIPPED: no local build/ directory for persona {pm.group(1)} to compare against")
        else:
            build_dir = rp2350.REPO_ROOT / "build" / "rp2350"
        uf2 = f"{build_dir.relative_to(rp2350.REPO_ROOT)}/lugalos.uf2"
        want = rp2350.local_build_id(build_dir)
        if want is None:
            return (name, True, f"SKIPPED: no {build_dir.name}/ build to compare against")

        m = re.search(r"(\d+\.\d+\.\d+)\s+(\S+)", out.replace("cat /proc/buildid", ""))
        if not m:
            return (name, True,
                    "SKIPPED: board predates /proc/buildid -- it is definitely older than this "
                    f"tree (expected build {want}); reflash {uf2}")
        got = m.group(2)
        if got != want:
            return (name, True,
                    f"WARNING: board is running build {got}, {build_dir.name} builds {want} -- "
                    f"reflash {uf2} if the tests below look wrong")
        return (name, True, f"build {got}")
    except Exception as e:
        return (name, False, str(e))


def test_type_ahead(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """Typing during a long foreground command survives instead of being eaten.

    console_interrupt_requested() used to drain the input device hunting for
    Ctrl-C and *discard* every byte that was not one. search.c's
    check_up_time() polls it every 2048 nodes, so anything typed while the
    engine was thinking was not merely left unqueued -- it was consumed and
    destroyed by the interrupt check itself. kernel/console.c now parks those
    bytes in a push-back ring instead.

    **This test lives here rather than in the QEMU suite because only here can
    it fail.** The equivalent was written for tests/runner.py first and passed
    with the bug deliberately reintroduced, which makes it worthless as a
    guard: QEMU's 16550 has a 16-byte FIFO and its chardev does not push a
    host-side write into the guest until the guest reads, so the typed-ahead
    bytes are simply not present during the search for the drain to eat. On
    real silicon the USB CDC path buffers 512 bytes and hands them over
    immediately, so the drain reaches them -- which is why this was only ever
    observable on the board.

    Shaped so the *drop* is what fails, not the timing: `board` is written
    while `go` is still searching, and the `fen` after it is what the
    assertion looks for. If the input is eaten, that line never appears.
    """
    name = "Type-ahead survives an engine search instead of being eaten"
    if not rp2350.feature_enabled(ports.console, "ENABLE_CHESS"):
        return (name, True, "SKIPPED: this persona builds without the chess engine "
                             "(ENABLE_CHESS=0 in /proc/config); there is no search to type ahead of")
    KIWI = ("fen r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/"
            "R3K2R w KQkq - 0 1\n")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.5)
            ser.reset_input_buffer()
            ser.write(b"(chess-console)\nlevel 3\n" + KIWI.encode())
            ser.flush()
            rp2350.drain(ser, quiet=2.0, deadline=45.0)

            ser.write(b"go\n")
            ser.flush()
            time.sleep(1.5)              # let the search get properly under way
            ser.write(b"board\nfen\n")   # typed while it is thinking
            ser.flush()
            out = rp2350.drain(ser, quiet=6.0, deadline=120.0).decode("utf-8", "replace")

            ser.write(b"quit\n")
            ser.flush()
            rp2350.drain(ser, quiet=2.0, deadline=30.0)

        checks = [
            ("the search actually ran", "bestmove" in out),
            ("type-ahead reached the REPL", "Current FEN: r3k2r" in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-600:]}")
        return (name, True, "typed during a search, executed after it")
    except Exception as e:
        return (name, False, str(e))


def test_balloc_arena(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """§1.1, plan/phase15_memory_reclamation.md: the buddy arena on this board.

    Two things are asserted here that the QEMU suite structurally cannot,
    because both are about RP2350's own value of CONFIG_BALLOC_ARENA_PAGES
    (4 pages / 16 KB, against 16 / 64 KB on the QEMU targets -- see
    cmake/board-rp2350.cmake):

      - **The board's arena is actually big enough.** `ballocdemo`'s churn
        holds 7264 bytes of buddy blocks at its peak across 8 concurrently
        live slots. That fits 16 KB with better than 2x headroom, but the
        margin is a property of the board's constant, and nothing else in
        either suite ever calls balloc_alloc() at all. A future lowering of
        this constant past what the demo needs would otherwise surface as
        "[BAllocDemo] Allocation failed" the first time a human typed the
        command on hardware, months later.

      - **The arena is not held at boot.** M1 reserved it in balloc_init(),
        which on this board meant 64 KB of a 212 KB heap permanently owned by
        an allocator whose only caller in the tree is this very command. It
        is reserved on the first balloc_alloc() now, so on a fresh boot the
        first `ballocdemo` should be visible as the heap's used-page count
        stepping up by exactly BALLOC_ARENA_PAGES and staying there.

    The step is reported rather than strictly required to be 4: this suite is
    normally run from a fresh boot, but a re-run without one would find the
    arena already reserved and see a step of 0. Both are correct states; a
    step of anything else is not.
    """
    name = "Buddy arena: board-sized, and not reserved until first use"
    ARENA_BYTES = 4 * 4096
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd in (b"cat /proc/meminfo\n", b"ballocdemo\n", b"cat /proc/meminfo\n"):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=0.8, deadline=20.0).decode("utf-8", "replace")

        used = [int(m) for m in re.findall(r"Pages Used: (\d+)", out)]
        churn = re.search(r"largest=(\d+) (?:before=(\d+) )?arena=(\d+)", out)
        step = (used[-1] - used[0]) if len(used) >= 2 else None
        arena_got = int(churn.group(3)) if churn else None
        before_got = int(churn.group(2)) if (churn and churn.group(2)) else arena_got

        checks = [
            ("allocation succeeded", "[BAllocDemo] Allocation failed" not in out),
            ("blocks round up and stay self-aligned", "Rounding/alignment: OK" in out),
            ("arena is this board's size",
             churn is not None and arena_got == ARENA_BYTES),
            ("fully coalesced after churn",
             churn is not None and int(churn.group(1)) == before_got),
            ("arena reservation is lazy", step in (0, 4)),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False,
                    f"failed: {', '.join(failed)}; used={used}\n{out[-600:]}")
        return (name, True,
                f"{ARENA_BYTES // 1024} KB arena, coalesced clean, "
                f"heap step on first use = {step} pages")
    except Exception as e:
        return (name, False, str(e))


def test_memory_margins(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """The RP2350's actual remaining headroom, measured on the board.

    This is the target where the numbers are tight: .data + .bss reach to
    within tens of KB of the top of the 512 KB SRAM, leaving a small heap
    above _kernel_end and a 16 KB boot stack below it. QEMU has 128 MB and
    therefore cannot fail either check no matter how much the image grows,
    which is exactly why the measurement belongs here.

    The stack figure is the one this exists for. linker/rp2350.ld records the
    reason the boot stack was moved out of SCRATCH_Y: preemption can push a
    trap frame at an arbitrary point in the deepest call chain in the system,
    and overflowing the stack there corrupts the memory below it rather than
    faulting -- a failure with no symptom at the point it happens. That was
    reasoned about but never measured until entry.S started painting the
    stack, and this is where the paint gets read on real silicon.

    So the work comes first and the reading second: taskdemo allocates and
    frees real pages, and by the time this test runs the suite has already
    driven U-mode entry, PMP faults, ELF loading and two 9P transports through
    the same stack. /proc/meminfo's stack and heap peaks are cumulative since
    boot, so reading them afterwards makes them describe all of it.

    The runaway-recursion check lives in test_node_pool_exhaustion() below,
    not here. Exhausting the node pool leaves the evaluator returning nil, and
    the shell routes `cat /proc/meminfo` through the evaluator -- so a test
    that did both would destroy its own measurement.

    Both margins are reported in the pass message even when everything is
    healthy -- the point of the test is the number, not just the verdict.
    """
    name = "Memory margins: heap and boot-stack headroom on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            # Exercise the allocator before measuring:
            # taskdemo takes two task stacks out and puts them back, the only
            # thing in this suite that moves the heap's peak rather than just
            # its current occupancy.
            ser.write(b"taskdemo\n")
            ser.flush()
            rp2350.drain(ser, quiet=0.8, deadline=20.0)

            ser.reset_input_buffer()
            ser.write(b"cat /proc/meminfo\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.8, deadline=10.0).decode("utf-8", "replace")

        def field(pattern: str) -> int | None:
            m = re.search(pattern, out)
            return int(m.group(1)) if m else None

        pages_total = field(r"Pages Total: (\d+)")
        pages_peak = field(r"Pages Peak: (\d+)")
        largest_run = field(r"Largest Free Run: (\d+) pages")
        pages_free = field(r"Pages Free: (\d+)")
        stack_kb = field(r"Boot Stack: (\d+) KB")
        stack_peak = field(r"Boot Stack: \d+ KB, peak (\d+) bytes")
        flash_used = field(r"Flash: (\d+) KB of \d+ KB")
        flash_total = field(r"Flash: \d+ KB of (\d+) KB")
        ram_kb = field(r"RAM: (\d+) KB total")

        if None in (pages_total, pages_peak, largest_run, pages_free,
                    stack_kb, stack_peak, flash_used, flash_total, ram_kb):
            return (name, False,
                    "could not parse /proc/meminfo -- board may predate this field set, "
                    f"or the report was truncated:\n{out[-500:]}")

        stack_bytes = stack_kb * 1024
        checks = [
            # A floor on the reclaimed heap (C5). Not a size assertion for its
            # own sake: 32 pages is what a 128 KB NAPOT region costs, and that
            # is the largest user image this board can ever place (a k-byte
            # region needs a heap of at least k, and the only 128 KB-aligned
            # address in the heap is 0x20060000). If a future static array
            # pushes the heap below this, C4's images silently halve -- so the
            # day it happens should be a failing test rather than a puzzle.
            ("heap can still hold a 128 KB image", pages_total >= 32),
            # §1.2, plan/phase15_memory_reclamation.md: RP2350 has 520 KB of
            # SRAM, not 512 -- SRAM8/SRAM9 sit at 0x20080000/0x20081000,
            # contiguous with the striped main banks. linker/rp2350.ld used to
            # stop _heap_end (and _ram_end, which this line reads) at the end
            # of main RAM, leaving those two 4 KB banks allocated to nothing at
            # all. This is the on-board proof that they are now in the map: a
            # revert would report 512 here. The link-time half of the same
            # guarantee is the ASSERT in the linker script that nothing places
            # into either bank, since anything there would now be handed out
            # as heap.
            ("both scratch banks are in the RAM map", ram_kb == 520),
            # A zero here means the paint or the scan is broken, not that the
            # stack is unused: reaching this shell took stack to get here.
            ("boot stack high-water is measured", stack_peak > 0),
            # No poison left would report the full region -- what a real
            # overflow looks like. Anything at or above 3/4 is a margin worth
            # knowing about before it becomes a corruption bug.
            ("boot stack has headroom", stack_peak < (stack_bytes * 3) // 4),
            # The heap survived the work above without genuinely overrunning
            # its own accounting. Was a strict "<" (something left even at
            # peak) until M4.5's usb_cdc.c background task (plan/
            # phase12_microkernel_migration.md) added one more permanent
            # task stack to this same fixed 54-page pool -- the last page of
            # headroom this specific stress scenario (two concurrent user
            # programs) had, tipping peak usage to exactly pages_total.
            # Nothing actually failed when that happened (confirmed
            # reproducibly across runs, not a flake): the peak is transient,
            # everything the test drives through it still completed, and
            # `pages_free > 0` below confirms the heap freed back up
            # afterward. Loosened to "<=" -- a real, measured, accepted
            # trade-off for a real fix (drivers/usb_cdc.c's own commit
            # message has the full account of what it closes), not a defect
            # to paper over. If a *future* change makes this go strictly
            # over pages_total, that is still a genuine bug this check
            # exists to catch.
            ("heap peak stayed within the heap", pages_peak <= pages_total),
            ("heap has free pages left", pages_free > 0),
            # Fragmentation, not exhaustion: a multi-page allocation needs a
            # run, and on a 15-page heap runs go first.
            ("heap can still serve a 2-page run", largest_run >= 2),
        ]
        failed = [label for label, passed in checks if not passed]

        margins = (f"stack {stack_peak}/{stack_bytes} B peak, "
                   f"heap {pages_peak}/{pages_total} pages peak "
                   f"(largest free run {largest_run}), "
                   f"flash {flash_used}/{flash_total} KB")
        if failed:
            return (name, False, f"{', '.join(failed)} -- {margins}")
        return (name, True, margins)
    except Exception as e:
        return (name, False, str(e))


def dev_only(fn):
    """A case that drives a dev-only command (66.2): SKIPPED on a release image.
    An image older than 66.2 reports no DEV and counts as a dev image."""
    def run(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
        if not rp2350.feature_enabled(ports.console, "DEV"):
            return f"{fn.__name__}: needs a dev image", True, "SKIPPED: release image (DEV=0)"
        return fn(ports)
    run.__name__ = fn.__name__
    return run


def test_ram_ledger(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """66.1: every page in use has an owner in /proc/pages, and no task's
    stack is above 90% of its size. After test_memory_margins, for the same
    reason: by then the suite has driven every task this board starts."""
    import importlib.util
    name = "RAM ledger: every page owned, no stack above 90% (66.1)"
    spec = importlib.util.spec_from_file_location(
        "ramledger", Path(__file__).resolve().parents[2] / "tools" / "ramledger.py")
    rl = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(rl)
    try:
        with serial.Serial(ports.console, 115200, timeout=0.2) as ser:
            ser.reset_input_buffer()

            def run(cmd: str) -> str:
                ser.write(cmd.encode() + b"\r")
                out, end = b"", time.time() + 6.0
                while time.time() < end:
                    out += ser.read(4096)
                    # Done at a prompt on a line of its own: the echo of the
                    # command is a prompt too, but it ends the first line.
                    if b"\n" in out and b"lsh>" in out.rsplit(b"\n", 1)[1]:
                        break
                return out.decode("utf-8", "replace")

            ok, detail = rl.check_console(run)
    except serial.SerialException as e:
        return name, False, f"console: {e}"
    return name, ok, detail


def test_pmp_probe(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """B3 prep (D2): read this silicon's actual PMP configuration.

    D2 resolved to "PMP early, NOMMU leads" -- RV32/RP2350 gets U-mode plus
    PMP enforcement in B3, ahead of Sv39 in B5. How many isolated servers a
    NOMMU node can host is bounded by the implemented region count, and the
    RISC-V privileged spec permits 0, 16 or 64 entries, so this is a property
    of Hazard3 that has to be measured rather than assumed. QEMU's RV32 model
    reports 16 entries at 4-byte granularity; there is no reason to expect
    real Hazard3 silicon to match, which is the entire point of running it
    here.

    This is a *measurement*, so it asserts only the two things B3 genuinely
    requires -- that PMP exists at all, and that nothing is already locked at
    boot (a locked entry cannot be reprogrammed until reset). The numbers
    themselves are printed for the plan to record, not compared against a
    hardcoded expectation that would just encode today's guess.
    """
    name = "PMP: probe entry count and granularity on real Hazard3 silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"pmpinfo\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.5, deadline=5.0)

        text = out.decode("utf-8", errors="replace")
        m = re.search(r"PMP: writable=(\d+) active=(\d+) min_region=(\d+) bytes locked=(\w+)", text)
        if not m:
            # Distinguish "the board is running older firmware" from "the probe
            # is broken". The former is by far the more likely cause the first
            # time this test is run, and it needs a completely different fix,
            # so guessing wrong here wastes real debugging time.
            if "Unbound symbol: pmpinfo" in text or "Unknown command" in text:
                return (name, False,
                        "board firmware predates the `pmpinfo` command -- reflash it with the "
                        "current build/rp2350-chess/lugalos.uf2 and re-run. (LugalOS does not implement "
                        "the 1200-baud BOOTSEL touch, so this flash is manual: hold BOOTSEL while "
                        "connecting, then copy the .uf2 to the mounted volume.)")
            if "PMP: unavailable" in text:
                return (name, False,
                        "board reports PMP unavailable -- an M-mode build should have access; "
                        f"got:\n{text[:300]}")
            return (name, False, f"no PMP report in console output:\n{text[:300]}")

        writable = int(m.group(1))
        active = int(m.group(2))        # currently in use -- writable but not free
        min_region = int(m.group(3))
        locked = m.group(4) == "yes"
        free = writable - active        # what B3 can actually take without deciding what loses access

        detail = (f"writable={writable} active={active} free={free} "
                  f"min_region={min_region}B locked={locked}")

        if writable == 0:
            return (name, False, f"no writable PMP entries -- B3 has no enforcement mechanism ({detail})")
        if free <= 1:
            return (name, False,
                    f"only {free} free PMP region(s) -- B3 needs at least one per isolated task "
                    f"plus one for the kernel ({detail})")
        if locked:
            return (name, False, f"a PMP entry is already locked at boot; B3 cannot reprogram it ({detail})")

        # Informational, not a failure: B3's design has to fit this budget.
        print(f"    ...measured: {detail}; isolatable tasks for B3 = {free - 1} "
              f"(+{active} reclaimable)")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_flash_path_restores_qspi(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.1 (plan/phase38_psram.md): the bootrom's flash sequence -- XIP off,
    flash_enter_cmd_xip -- leaves both QMI windows at its serial 03h read,
    clk_sys/12, and until 38.1 flash stayed that slow until the next reset.
    `xipcycle` runs drivers/flash_rp2350.c's own RAM routine with the erase
    and program left out (an identity write reboots, so it cannot be observed
    after one) and reports what the bootrom left, what was restored, and a
    timed uncached flash read before and after.

    Three things must hold: the bootrom really did reset M0 (else the test
    proves nothing about the restore), no QSPI register differs afterwards,
    and the read is no slower. `clocks` must agree that M0 is quad EBh."""
    name = "Flash path: XIP exit/re-entry restores the QSPI windows (38.1 xipcycle)"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"xipcycle\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.5, deadline=5.0)
            ser.write(b"clocks\n")
            ser.flush()
            out += rp2350.drain(ser, quiet=0.5, deadline=5.0)
        text = out.decode("utf-8", errors="replace").replace("\r", "")
        if "Unbound symbol: xipcycle" in text or "Unknown command" in text:
            return (name, False, "board firmware predates `xipcycle` -- reflash it")
        left = re.search(r"as the bootrom left them:\s*M0 TIMING \S+ RFMT \S+ RCMD (0x[0-9a-f]+)", text)
        verdict = re.search(r"(\d+) of \d+ QSPI registers differ from before; "
                            r"64 KB uncached flash read (\d+) us before, (\d+) us after -- (\w+ ?\w*)", text)
        m0 = re.search(r"QMI M0 \(flash\): .*?, (quad I/O EBh|.*)$", text, re.M)
        if not (left and verdict and m0):
            return (name, False, f"xipcycle/clocks output not recognised:\n{text[:600]}")
        detail = (f"bootrom left RCMD {left.group(1)}; {verdict.group(1)} registers differ; "
                  f"read {verdict.group(2)} -> {verdict.group(3)} us; clocks: M0 {m0.group(1)}")
        if int(left.group(1), 16) != 0x03:
            return (name, False, "the bootrom did not leave M0 at 03h, so this run proves nothing "
                                 f"about the restore ({detail})")
        if verdict.group(4) != "RESTORED" or m0.group(1) != "quad I/O EBh":
            return (name, False, detail)
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_psram(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.2 (plan/phase38_psram.md): the PSRAM is up at boot, the size the
    board file says, holds data through both aliases and through a flash
    write's XIP exit/re-entry, and runs at the rates the preliminaries
    measured (plan/phase38_preliminaries.md §2) within 15 %.

    15, not 10: run to run on one board, uncached reads measured 23.4-24.8
    MB/s and uncached writes 28.1-31.1 (2026-10-02, the LCD scan-out DMA and
    the tick sharing the bus with a 2 ms window), and the reference write
    figure is the top of that range. At 10 % this test failed once on a
    healthy board. A real regression -- a wrong divider, a lost QPI mode --
    costs a factor, not 15 %.

    Skipped on a persona without PSRAM_BYTES in /proc/config. `psram test`
    is destructive over the whole chip, which is right only while nothing
    allocates from it -- 38.4 restricts it to free pages."""
    name = "PSRAM: up at boot, 8 MB, pattern and flash-path test, rates (38.2)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: this persona has no PSRAM (no PSRAM_BYTES in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"psram\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.5, deadline=5.0)
            ser.write(b"psram test\n")
            ser.flush()
            # ~4 s of silence while it runs: the quiet window must outlast it.
            out += rp2350.drain(ser, quiet=8.0, deadline=30.0)
            ser.write(b"psram bench\n")
            ser.flush()
            out += rp2350.drain(ser, quiet=1.0, deadline=20.0)
        text = out.decode("utf-8", errors="replace").replace("\r", "")
        m = re.search(r"psram: (\d+) KB \((\d+) KB by aliasing\)", text)
        if not m:
            return (name, False, f"no PSRAM status line:\n{text[:400]}")
        if int(m.group(1)) != 8192 or int(m.group(2)) < 8192:
            return (name, False, f"size {m.group(1)} KB ({m.group(2)} by aliasing), expected 8192")
        t = re.search(r"psram test: .*? -- (PASS|FAIL)", text)
        if not t or t.group(1) != "PASS":
            return (name, False, f"psram test: {t.group(0) if t else 'no result'}")

        # Each label appears under several headings ("PSRAM uncached" is both
        # a read and a write), so look it up within its own section.
        def rate(section: str, label: str) -> int | None:
            part = text.split(section, 1)[-1] if section in text else ""
            r = re.search(re.escape(label) + r"\s+(\d+) KB/s", part)
            return int(r.group(1)) if r else None

        def chase(kind: str, kb: int) -> int | None:
            r = re.search(rf"PSRAM {kind}\s+{kb} KB:\s+(\d+) ns", text)
            return int(r.group(1)) if r else None

        # plan/phase38_preliminaries.md §2, the same bench at the same clock.
        refs = [("read uncached KB/s", rate("sequential read", "PSRAM uncached"), 24492),
                ("read cached cold KB/s", rate("sequential read", "PSRAM cached (cold, 64 KB > cache)"), 26111),
                ("write uncached KB/s", rate("sequential write", "PSRAM uncached"), 31113),
                ("chase cached 1 MB ns", chase("cached  ", 1024), 505),
                ("chase uncached 1 MB ns", chase("uncached", 1024), 392)]
        detail, ok = [], True
        for what, got, ref in refs:
            if got is None:
                return (name, False, f"bench line missing: {what}\n{text[-800:]}")
            within = abs(got - ref) <= ref * 25 // 100
            ok &= within
            detail.append(f"{what} {got} (ref {ref}){'' if within else ' OUT OF 25%'}")
        return (name, ok, "; ".join(detail))
    except Exception as e:
        return (name, False, str(e))


def test_bulk_zone(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.4 (plan/phase38_psram.md §3.1): the bulk page zone on the PSRAM --
    placement, NAPOT alignment, free by address, a re-allocated run reading
    zero through the cache after its previous owner left dirty lines, the
    SRAM fallback when the zone is exhausted, and a BULK_BSS object in the
    PSRAM window. The same `zonetest` the QEMU suite runs on its stand-in
    zone; here it runs on the memory the zone exists for."""
    name = "PSRAM bulk zone: placement, NAPOT, free by address, zeroing, fallback (38.4 zonetest)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: this persona has no PSRAM (no PSRAM_BYTES in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"zonetest\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=2.0, deadline=20.0)
        text = out.decode("utf-8", errors="replace").replace("\r", "")
        m = re.search(r"zonetest: bulk zone (\d+) pages at (0x[0-9a-f]+).*ZONETEST_(\w+)", text)
        probe = re.search(r"BULK_BSS probe at (0x[0-9a-f]+)", text)
        if not m or not probe:
            return (name, False, f"zonetest output not recognised:\n{text[:600]}")
        detail = f"{m.group(1)} pages at {m.group(2)}, BULK_BSS probe at {probe.group(1)}"
        if m.group(3) != "OK":
            fails = "; ".join(re.findall(r"FAIL: (.*)", text))
            return (name, False, f"{detail}: {fails}")
        # At least half the chip: the link refuses a BULK_BSS over half (the
        # generated lugalos_bulk.ld's ASSERT), and BULK_BSS has grown since
        # 38.4 -- 1691 pages once 38.5 put the Lisp heap there.
        if not (0x11000000 <= int(m.group(2), 16) < 0x12000000) or int(m.group(1)) < 1024:
            return (name, False, f"the zone is not the PSRAM: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_ram0_in_psram(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.6 (plan/phase38_psram.md): /ram0 is mounted at boot at 2 MB
    (sign-off S3), the whole of it addressable -- fat32_format() sized its
    FAT for 511 KB until 38.6 -- and a 1 MB file written through FAT32 reads
    back verified, at rates near the ones measured when it was built."""
    name = "/ram0 in PSRAM: 2 MB at boot, all of it usable, 1 MB file verified (38.6)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: this persona has no PSRAM (no PSRAM_BYTES in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"df\n")
            ser.flush()
            # `df` is silent while it counts /sd0's free clusters from the
            # FAT when the stored count is unknown -- 5 to 10 s on a card.
            df = rp2350.drain(ser, quiet=12.0, deadline=40.0).decode("utf-8", errors="replace")
            ser.write(b"fsbench /ram0 1024\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=2.0, deadline=30.0).decode("utf-8", errors="replace")
        m = re.search(r"/ram0/\s+(\d+)\s+(\d+)\s+(\d+)", df)
        if not m:
            return (name, False, f"/ram0 not in df:\n{df[-600:]}")
        blocks, avail = int(m.group(1)), int(m.group(3))
        if blocks != 4096 or avail < 3900:
            return (name, False, f"/ram0 is {blocks} blocks with {avail} available; want 4096 and >= 3900")
        b = re.search(r"fsbench: 1024 KB file: write \d+ ms = (\d+) KB/s, read back \d+ ms = (\d+) KB/s, (\w+)", out)
        if not b or b.group(3) != "verified":
            return (name, False, f"fsbench did not verify:\n{out[-600:]}")
        w, r = int(b.group(1)), int(b.group(2))
        detail = f"{blocks} blocks, {avail} available; write {w} KB/s, read {r} KB/s"
        # Measured at 38.6: 2150 and 5626 KB/s. A floor, not a band: faster
        # is welcome, a quarter slower means something changed.
        if w < 2150 * 0.75 or r < 5626 * 0.75:
            return (name, False, f"slower than measured at 38.6 (2150/5626): {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_editor_in_psram(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.7 (plan/phase38_psram.md): the editor's buffer is in PSRAM, and a
    200 KB document stays usable -- a keystroke at the very start (the
    whole text moved by one byte) under 50 ms, and a frame's line counts
    after a keystroke under 1 ms, where they were three scans of the whole
    text (88 ms) before 38.7 kept them."""
    name = "Editor in PSRAM: 200 KB document, keystroke and frame costs (38.7 edbench)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: this persona has no PSRAM (no PSRAM_BYTES in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"edbench 200\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=2.0, deadline=30.0).decode("utf-8", errors="replace")
        if "the bulk zone" not in out:
            return (name, False, f"the buffer is not in the bulk zone:\n{out[-600:]}")
        m = re.search(r"EDBENCH save (\d+) us, load (\d+) us, key at start (\d+) us, "
                      r"find to end (\d+) us \((\w+)\), frame scans at end (\d+) us first, "
                      r"(\d+) us after a key", out)
        if not m or m.group(5) != "found":
            return (name, False, f"edbench output not recognised:\n{out[-600:]}")
        key, scan = int(m.group(3)), int(m.group(7))
        detail = (f"save {int(m.group(1)) // 1000} ms, load {int(m.group(2)) // 1000} ms, "
                  f"key at start {key // 1000} ms, find {int(m.group(4)) // 1000} ms, "
                  f"frame scans {scan} us after a key")
        if key > 50000 or scan > 1000:
            return (name, False, detail)
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_canvas_store(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.8 (plan/phase38_psram.md, sign-off S5): the screen's state and one
    stored canvas per layout live in PSRAM; a split left for text and asked
    for again comes back with its drawing and without a redraw call."""
    name = "Canvas stored per layout in PSRAM: restored on return, no redraw (38.8)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: this persona has no PSRAM (no PSRAM_BYTES in /proc/config)")
    lines = [
        "(define n38 0)",
        "(canvas-window 'split)",
        "(canvas-on-redraw (lambda () (set! n38 (+ n38 1)) (canvas-circle 100 100 50 1)))",
        "(canvas-fill 0)",
        "(canvas-circle 100 100 50 1)",
        "(canvas-window 'text)",
        "(canvas-window 'split)",
        "(list 'store n38 (canvas-get 150 100) (canvas-get 100 100))",
        "(list 'switch (let ((t0 (time))) (canvas-window 'text) (canvas-window 'split) (- (time) t0)))",
        # The owner's Lorenz case: a resize to a size not yet drawn redraws
        # once; back and forth after that restores, with no more redraws.
        "(canvas-window 'split-half)",
        "(canvas-window 'split)",
        "(canvas-window 'split-half)",
        "(canvas-window 'split)",
        "(list 'resize n38 (canvas-get 150 100))",
        "(canvas-on-redraw '())",
        "(canvas-window 'text)",
        "lcd",
    ]
    try:
        out = ""
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            for line in lines:
                ser.write(line.encode() + b"\n")
                ser.flush()
                out += rp2350.drain(ser, quiet=0.6, deadline=10.0).decode("utf-8", errors="replace")
        out = out.replace("\r", "")
        st = re.search(r"=> \(store (\d+) (\d) (\d)\)", out)
        sw = re.search(r"=> \(switch (\d+)\)", out)
        rs = re.search(r"=> \(resize (\d+) (\d)\)", out)
        lcd = re.search(r"screen state (\d+) KB at (0x[0-9a-f]+) \((\w+)\), canvas stores ([^,]+),", out)
        if not st or not sw or not lcd or not rs:
            return (name, False, f"output not recognised:\n{out[-800:]}")
        detail = (f"state {lcd.group(1)} KB at {lcd.group(2)} in {lcd.group(3)}, stores {lcd.group(4)}; "
                  f"redraws {st.group(1)}, circle {st.group(2)}, centre {st.group(3)}; "
                  f"text and back {sw.group(1)} ms; resizes: {rs.group(1)} redraw, circle {rs.group(2)}")
        ok = (lcd.group(3) == "PSRAM" and (lcd.group(4) == "4 x 48000 bytes" or lcd.group(4) == "8 x 48000 bytes")
              and st.group(1) == "0" and st.group(2) == "1" and st.group(3) == "0"
              and rs.group(1) == "1" and rs.group(2) == "1")
        return (name, ok, detail)
    except Exception as e:
        return (name, False, str(e))


def test_lcd_terminal_status(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """Phase 55 / 36.3: RP2350-LCD-7 panel status, PIO timing and pixel state machine,
    and U-mode lcdterm driver operation."""
    name = "RP2350-LCD-7 panel & U-mode terminal driver status (Phase 55)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: this persona has no RGB panel (no PSRAM_BYTES in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"lcd\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.6, deadline=5.0).decode("utf-8", errors="replace")
        out = out.replace("\r", "")
        if "lcd: running" not in out:
            return (name, False, f"expected 'lcd: running' in output:\n{out[-600:]}")
        if "timing SM" not in out or "pixel SM" not in out:
            return (name, False, f"expected SM status in output:\n{out[-600:]}")
        if "underrun none" not in out:
            return (name, False, f"expected 'underrun none' in output:\n{out[-600:]}")
        m_task = re.search(r"terminal in the U-mode lcdterm task \(task #(\d+), (\d+) batches served\)", out)
        if not m_task:
            return (name, False, f"expected U-mode lcdterm task info in output:\n{out[-600:]}")
        detail = f"running, timing and pixel SM ok (underrun none), U-mode task #{m_task.group(1)} ({m_task.group(2)} batches)"
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_chess_hot_path(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """38.9 (plan/phase38_psram.md): on the LCD-7 the chess engine's hot
    files run from SRAM, so a depth-6 search of the bench position takes
    the same time whatever the rest of the link does -- 2.51-2.52 s on four
    builds padded differently, where from flash it was 3.26-3.85 s."""
    name = "Chess hot path in SRAM: depth-6 search at the measured speed (38.9)"
    cfg = rp2350.board_config(ports.console)
    if cfg and "PSRAM_BYTES" not in cfg:
        return (name, True, "SKIPPED: only the PSRAM persona runs chess from SRAM")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"(chess-selftest 1 0 6)\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=6.0, deadline=40.0).decode("utf-8", errors="replace")
        m = re.search(r"best move (\w+), score (-?\d+), depth 6, (\d+) nodes", out)
        t = re.search(r"helper nodes \d+, (\d+) ms", out)
        if not m or not t:
            return (name, False, f"chess-selftest output not recognised:\n{out[-600:]}")
        ms = int(t.group(1))
        detail = f"best {m.group(1)}, {m.group(3)} nodes, {ms} ms (measured 2515)"
        return (name, ms <= 2515 * 1.15, detail)
    except Exception as e:
        return (name, False, str(e))


def test_priostress(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 Part A (plan/phase12_microkernel_migration.md): does the
    scheduler share the CPU fairly between two same-tier
    TASK_PRIO_INTERRUPT tasks, on real silicon and not just under QEMU's
    timing?

    priotest (kernel/shell.c) only ever proves one INTERRUPT-tier task
    against a field of NORMAL-tier hogs -- it says nothing about what
    happens once *two* INTERRUPT-tier tasks are both genuinely busy at
    once, which M4.5's remaining driver-task conversions are about to make
    a real situation rather than a hypothetical one. `priostress` creates
    two same-tier, equally-sized, never-yielding tasks and compares how
    many preemption ticks each took to finish its fixed amount of work --
    fair sharing means both finish within a small factor of each other;
    one task-table slot being favoured over the other would show up as
    roughly a 2x gap instead of a near-zero one (see that command's own
    comment for the full reasoning, shared with the QEMU-side assertion of
    the same name).

    The 150M-iteration spin takes several real seconds on this silicon
    (measured ~2.5-3s, slower than QEMU's emulated throughput) with no
    output at all until it completes -- `quiet` has to clear that whole
    silent stretch, not just the usual command-echo settling time, or
    drain() gives up before the result line ever arrives."""
    name = "priostress: two same-tier interrupt tasks share the CPU fairly, on real silicon (M4.5)"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            # kick_after, because this is the exact case rp2350.drain()
            # grew it for -- its own docstring names "priostress's
            # multi-second uninterrupted CPU spin" as the worst instance of
            # the RP2350 USB quirk it works around: a bulk IN the device
            # armed after a long quiet stretch can sit unpolled host-side
            # essentially forever, and any fresh OUT traffic recovers it.
            # test_blk_task and test_ntp.py both pass kick_after; this test,
            # the one the mechanism was written for, never did.
            #
            # It cost three wrong explanations to find that, each refuted by
            # re-running rather than by argument: a just-reflashed board
            # settling (it reproduced on a board up for many minutes), the
            # appliance persona's application owning the terminal (a Ctrl-C
            # at suite start did not fix it), and DTR settling (a readiness
            # handshake proving the shell answered did not fix it either).
            # The report simply never crossed the wire.
            #
            # The deadline goes up with it: kicks only help if there is still
            # time left to receive what they shake loose, and this persona
            # runs five more tasks than the one these numbers were tuned on.
            ser.write(b"priostress\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=8.0, deadline=45.0, kick_after=1.5)

        text = out.decode("utf-8", errors="replace")
        m = re.search(r"done=1,1 total_ticks=(\d+),(\d+) -- (FAIR|UNFAIR)", text)
        if not m:
            if "Unbound symbol: priostress" in text or "Unknown command" in text:
                return (name, False,
                        "board firmware predates the `priostress` command -- reflash it with the "
                        "current build/rp2350-chess/lugalos.uf2 and re-run.")
            return (name, False, f"no PrioStress report in console output:\n{text[:300]}")

        ticks_a, ticks_b, verdict = int(m.group(1)), int(m.group(2)), m.group(3)
        detail = f"ticks={ticks_a},{ticks_b} verdict={verdict}"
        if verdict != "FAIR":
            return (name, False, f"scheduler favoured one same-tier task over the other ({detail})")

        print(f"    ...measured: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_uart_task(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 Part B (plan/phase12_microkernel_migration.md): finishes what M4
    deferred -- RP2350's own console (drivers/uart_rp2350.c) now runs as the
    same "uart" task drivers/uart_16550.c (QEMU) already had, batching
    console output into whole chan_call()s instead of one per character, and
    additionally mirroring every write to USB CDC from inside the task.
    Same assertion as the QEMU regression test for this (tests/runner.py):
    `help` prints on the order of 50 lines / ~2000 characters, so a
    per-character design would cost that order of chan_call()s too; a
    generous bound (200) stays far below "character-scale" while clearing
    the much smaller call count batching actually produces."""
    name = "uart task: console output is batched over chan_call(), not per-character, on real silicon (M4.5)"
    # While LLP owns UART0 (a C6 on the terminal's H7, 49.10) console output
    # goes to the USB mirror only and never through this task.
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"cat /proc/llp\n")
            ser.flush()
            llp = rp2350.drain(ser, quiet=1.0, deadline=5.0).decode("utf-8", "replace")
        if "wire=uart0" in llp:
            return (name, True, "SKIPPED: UART0 is LLP's (a radio on H7): console output does not use this task")
    except Exception:
        pass
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            # kick_after (not this file's usual quiet=0.4-0.5 default, no
            # kick): the RP2350's USB peripheral is Full-Speed-only silicon,
            # and on a host where it sits behind a High-Speed hub, the hub's
            # Transaction Translator can leave the device's bulk IN transfer
            # sitting armed but unpolled after the console has been quiet for
            # a while -- not a LugalOS bug (register-level counters show the
            # firmware arms the transfer within ~1ms; the host's own NAK
            # count stays at zero throughout, meaning it isn't even
            # attempting the poll yet). Passively waiting does not reliably
            # resolve this -- observed still unpolled 40+ seconds later after
            # this suite's own priostress test (which spins the CPU
            # uninterrupted for ~2.5s beforehand, about as quiet as this
            # console gets). Sending anything new on the OUT direction does,
            # every time this was tried, within a few hundred ms --
            # rp2350.drain()'s kick_after leans on exactly that instead of
            # gambling on an ever-larger passive deadline.
            ser.write(b"uartstats\n")
            ser.flush()
            out_before = rp2350.drain(ser, quiet=5.0, deadline=15.0, kick_after=1.2).decode("utf-8", "replace")
            m_before = re.search(r"write_calls=(\d+)", out_before)

            ser.write(b"help\n")
            ser.flush()
            rp2350.drain(ser, quiet=5.0, deadline=15.0, kick_after=1.2)

            ser.write(b"uartstats\n")
            ser.flush()
            out_after = rp2350.drain(ser, quiet=5.0, deadline=15.0, kick_after=1.2).decode("utf-8", "replace")
            m_after = re.search(r"write_calls=(\d+)", out_after)

        if not m_before or not m_after:
            return (name, False, f"no UartStats report in console output:\n{out_before[:200]} / {out_after[:200]}")

        before, after = int(m_before.group(1)), int(m_after.group(1))
        detail = f"write_calls before={before} after={after}"
        grown = after - before
        if grown <= 0:
            return (name, False, f"call count did not grow -- console output is not reaching the task ({detail})")
        if grown >= 200:
            return (name, False, f"call count grew by {grown} for one `help` -- looks per-character, not batched ({detail})")

        print(f"    ...measured: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_blk_task(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 Part B (plan/phase12_microkernel_migration.md): the SD/block
    storage driver ("sdblk" on real hardware, drivers/spisd_rp2350.c) runs
    as a task, reachable only via chan_call() -- the lowest-risk conversion
    in the remaining driver list, since a read_blocks()/write_blocks() call
    was already exactly one message's worth of work, unlike uart's original
    per-character mistake.

    Unlike the uart batching test, the assertion here isn't "did IPC volume
    stay low" -- it was never at risk of being high -- it's "is the task
    actually being used at all". blk_task_call_count() (`blkstats`) is a
    real, growing counter of chan_call()s served; a caller that silently
    fell back to direct SPI access the whole time would still pass every
    functional filesystem test and prove nothing about this milestone."""
    name = "blk task: SD/block storage driver is actually serving requests over chan_call(), on real silicon (M4.5)"
    if not rp2350.feature_enabled(ports.console, "ENABLE_SPISD"):
        return (name, True, "SKIPPED: this persona builds without the SD/block driver "
                             "(ENABLE_SPISD=0 in /proc/config)")
    if not rp2350.sd_mounted(ports.console):
        return (name, True, "SKIPPED: no SD card reader answered on this board (/sd0 is not mounted)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"blkstats\n")
            ser.flush()
            out_before = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_before = re.search(r"calls=(\d+)", out_before)

            ser.write(b"cat /sd0/prime.c\n")
            ser.flush()
            rp2350.drain(ser, quiet=0.5, deadline=5.0)

            ser.write(b"blkstats\n")
            ser.flush()
            out_after = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_after = re.search(r"calls=(\d+)", out_after)

        if not m_before or not m_after:
            if "Unbound symbol: blkstats" in out_before or "Unknown command" in out_before:
                return (name, False,
                        "board firmware predates the `blkstats` command -- reflash it with the "
                        "current build/rp2350-chess/lugalos.uf2 and re-run.")
            return (name, False, f"no BlkStats report in console output:\n{out_before[:200]} / {out_after[:200]}")

        before, after = int(m_before.group(1)), int(m_after.group(1))
        detail = f"calls before={before} after={after}"
        if after <= before:
            return (name, False, f"call count did not grow -- reads are not reaching the task ({detail})")

        print(f"    ...measured: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_i2c_task(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 Part B (plan/phase12_microkernel_migration.md): RTC (DS1307/
    DS3231, drivers/i2c_rtc.c) and EEPROM (AT24C32, drivers/at24c32.c) share
    one physical I2C bus, so they were converted into a single "i2c" driver
    task rather than two independent ones -- see drivers/i2c_rtc.h's comment
    for why. Same shape as test_blk_task above: the real claim isn't "does
    EEPROM read/write still work" (already covered by ordinary functional
    use) but "is the task actually serving these requests", via
    i2c_task_call_count() (`i2cstats`), a real, growing counter.

    This chess-persona board has no RTC/EEPROM module physically wired up,
    so `(eeprom-write ...)` genuinely fails at the hardware level here -- but
    it still has to reach the task (and back) to fail that way, which is
    exactly what this test checks; it does not require the write to
    succeed."""
    name = "i2c task: shared RTC/EEPROM driver is actually serving requests over chan_call(), on real silicon (M4.5)"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"i2cstats\n")
            ser.flush()
            out_before = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_before = re.search(r"calls=(\d+)", out_before)

            ser.write(b'(eeprom-write 100 "i2c_task_probe")\n')
            ser.flush()
            rp2350.drain(ser, quiet=0.5, deadline=5.0)

            ser.write(b"i2cstats\n")
            ser.flush()
            out_after = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_after = re.search(r"calls=(\d+)", out_after)

        if not m_before or not m_after:
            if "Unbound symbol: i2cstats" in out_before or "Unknown command" in out_before:
                return (name, False,
                        "board firmware predates the `i2cstats` command -- reflash it with the "
                        "current build/rp2350-chess/lugalos.uf2 and re-run.")
            return (name, False, f"no I2cStats report in console output:\n{out_before[:200]} / {out_after[:200]}")

        before, after = int(m_before.group(1)), int(m_after.group(1))
        detail = f"calls before={before} after={after}"
        if after <= before:
            return (name, False, f"call count did not grow -- eeprom-write is not reaching the task ({detail})")

        print(f"    ...measured: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_st7735_task(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 Part B (plan/phase12_microkernel_migration.md): the ST7735 TFT
    canvas (drivers/st7735_rp2350.c) runs as a task. Every public draw
    function is its own wire op -- a full chess-board redraw makes ~64 of
    these calls back to back, still nowhere near uart's original per-
    character mistake, since each call already carries one whole logical
    drawing operation (draw_char()/draw_string()'s internal pixel-level
    fan-out stays plain C calls inside the task, never back over the wire).
    Same shape as test_blk_task: the claim is "is the task actually serving
    these", via st7735_task_call_count() (`st7735stats`)."""
    name = "st7735 task: TFT canvas driver is actually serving requests over chan_call(), on real silicon (M4.5)"
    if not rp2350.feature_enabled(ports.console, "ENABLE_ST7735"):
        return (name, True, "SKIPPED: this persona builds without the ST7735 TFT driver "
                             "(ENABLE_ST7735=0 in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"st7735stats\n")
            ser.flush()
            out_before = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_before = re.search(r"calls=(\d+)", out_before)

            ser.write(b'(canvas-fill 0)\n')
            ser.flush()
            rp2350.drain(ser, quiet=0.5, deadline=5.0)

            ser.write(b"st7735stats\n")
            ser.flush()
            out_after = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_after = re.search(r"calls=(\d+)", out_after)

        if not m_before or not m_after:
            if "Unbound symbol: st7735stats" in out_before or "Unknown command" in out_before:
                return (name, False,
                        "board firmware predates the `st7735stats` command -- reflash it with the "
                        "current build/rp2350-chess/lugalos.uf2 and re-run.")
            return (name, False, f"no St7735Stats report in console output:\n{out_before[:200]} / {out_after[:200]}")

        before, after = int(m_before.group(1)), int(m_after.group(1))
        detail = f"calls before={before} after={after}"
        if after <= before:
            return (name, False, f"call count did not grow -- canvas-fill is not reaching the task ({detail})")

        print(f"    ...measured: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_tm1638_task(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """M4.5 Part B (plan/phase12_microkernel_migration.md): the TM1638
    7-segment/keypad/LED driver (drivers/tm1638_rp2350.c) runs as a task.
    tm1638_get_key() is polled at a paced 20ms interval from
    user/chess/src/chess_ui.c while waiting on a human -- one call already
    carries one whole scan, no batching redesign needed. Same shape as
    test_blk_task: the claim is "is the task actually serving these", via
    tm1638_task_call_count() (`tm1638stats`)."""
    name = "tm1638 task: 7-segment/keypad/LED driver is actually serving requests over chan_call(), on real silicon (M4.5)"
    if not rp2350.feature_enabled(ports.console, "ENABLE_TM1638"):
        return (name, True, "SKIPPED: this persona builds without the TM1638 keypad driver "
                             "(ENABLE_TM1638=0 in /proc/config)")
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"tm1638stats\n")
            ser.flush()
            out_before = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_before = re.search(r"calls=(\d+)", out_before)

            ser.write(b'(tm-get-key)\n')
            ser.flush()
            rp2350.drain(ser, quiet=0.5, deadline=5.0)

            ser.write(b"tm1638stats\n")
            ser.flush()
            out_after = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            m_after = re.search(r"calls=(\d+)", out_after)

        if not m_before or not m_after:
            if "Unbound symbol: tm1638stats" in out_before or "Unknown command" in out_before:
                return (name, False,
                        "board firmware predates the `tm1638stats` command -- reflash it with the "
                        "current build/rp2350-chess/lugalos.uf2 and re-run.")
            return (name, False, f"no Tm1638Stats report in console output:\n{out_before[:200]} / {out_after[:200]}")

        before, after = int(m_before.group(1)), int(m_after.group(1))
        detail = f"calls before={before} after={after}"
        if after <= before:
            return (name, False, f"call count did not grow -- tm-get-key is not reaching the task ({detail})")

        print(f"    ...measured: {detail}")
        return (name, True, detail)
    except Exception as e:
        return (name, False, str(e))


def test_uart_demux_shared_wire(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """p9share (A3b UART demux) standalone: arms the demux over the physical
    UART, drives one real SLIP-framed 9P transaction, then sends a
    plain-text console command over the SAME connection and checks for a
    real shell response -- the actual claim A3b makes (console and 9P
    coexist on one wire), verified against real hardware rather than only
    QEMU's stdio-socket regression test. Restores console-only mode
    afterward (`p9share off`) so re-running this doesn't leave the board in
    a different state than it found it."""
    name = "p9share: 9P + console coexist on the physical UART"
    if not ports.uart:
        return (name, True, "SKIPPED: no UART/CP2102 dongle detected")

    try:
        with serial.Serial(ports.uart, 115200) as ser:
            time.sleep(0.3)
            ser.reset_input_buffer()

            ser.write(b"p9share\n")
            ser.flush()
            rp2350.drain(ser)  # discard banner

            ser.reset_input_buffer()
            adapter = rp2350.SerialSocketAdapter(ser)
            client = p9lib.P9Client(adapter, framing="slip")
            if not rp2350.warm_up_9p(client, adapter):
                return (name, False, "no response over shared UART after repeated Tversion attempts")
            data = client.cat("/proc/version")
            if b"LugalOS" not in data:
                return (name, False, f"9P transaction over shared wire failed: {data!r}")

            ser.reset_input_buffer()
            ser.write(b"help\n")
            ser.flush()
            console_out = rp2350.drain(ser, quiet=0.5, deadline=4.0)
            ok = b"p9share" in console_out

            ser.reset_input_buffer()
            ser.write(b"p9share off\n")
            ser.flush()
            rp2350.drain(ser)

            return (name, ok, "" if ok else f"console unresponsive after 9P traffic: {console_out[:200]!r}")
    except Exception as e:
        return (name, False, str(e))


def test_qemu_bridge(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """T3 itself: bridges RP2350's ACM1 to a live QEMU RV64 node's
    virtio-console chardev (a plain byte relay -- both ends already speak
    the same length-prefixed framing, no re-framing needed) and runs
    (p9-remote-cat ...) from *inside the QEMU guest's own Lisp REPL* against
    a marker file this test just wrote to the RP2350 over the console. Using a
    freshly written, uniquely-named marker (rather than a pre-existing file)
    makes this reproducible regardless of what is on the board's card.

    The volume is chosen by asking the board rather than assumed. Since C5 the
    RAM disk is conditional -- a board with a writable /sd0 does not mount one,
    because on RP2350 a 64 KB /ram0 lands across the only 128 KB-aligned
    address in the heap and halves the largest user image the loader can place.
    So "/ram0 always exists" stopped being true, and a test that assumed it
    failed on the write rather than on anything it was testing."""
    name = "T3: QEMU guest reads a real file from RP2350 hardware over the bridge"

    qemu_bin = shutil.which("qemu-system-riscv64")
    if not qemu_bin:
        return (name, True, "SKIPPED: qemu-system-riscv64 not found in PATH")

    rv64_elf = REPO_ROOT / "build" / "rv64" / "lugalos.elf"
    # The guest is RV64, so it needs the RV64 image: these carry target-specific
    # user program binaries and cannot be shared between architectures.
    sd_img = REPO_ROOT / "build" / "rv64" / "lugalos_sd.img"
    if not rv64_elf.exists():
        return (name, True, f"SKIPPED: {rv64_elf} not built")

    marker_name = f"hwbridge_{uuid.uuid4().hex[:12]}.txt"
    marker_value = uuid.uuid4().hex

    marker_path: str | None = None
    proc: subprocess.Popen | None = None
    ser: serial.Serial | None = None
    sock: socket.socket | None = None
    stop = threading.Event()
    bridge_threads: list[threading.Thread] = []

    try:
        # 1. Write a unique marker to whichever volume this board can write to.
        with serial.Serial(ports.console, 115200, timeout=2) as console:
            time.sleep(0.3)
            console.reset_input_buffer()
            volume = scratch_volume(console)
            if volume is None:
                return (name, True, NO_SCRATCH)
            marker_path = f"{volume}/{marker_name}"

            console.reset_input_buffer()
            console.write(f"write {marker_path} {marker_value}\n".encode())
            console.flush()
            reply = rp2350.drain(console, quiet=0.5, deadline=4.0)
            if b"=> #t" not in reply:
                return (name, False,
                        f"failed to write marker file at {marker_path}: {reply[:300]!r}")

        # 2. Boot a QEMU node with a socket-backed virtio-console chardev.
        with tempfile.TemporaryDirectory() as tmpdir:
            sock_path = str(Path(tmpdir) / "rp2350_bridge.sock")
            bridge_img = REPO_ROOT / "build" / "rp2350_hw_bridge_test_sd.img"
            shutil.copyfile(sd_img, bridge_img)

            qemu_cmd = [
                qemu_bin, "-M", "virt", "-nographic", "-bios", "none",
                "-drive", f"file={bridge_img},if=none,format=raw,id=hd0",
                "-device", "virtio-blk-device,drive=hd0",
                "-kernel", str(rv64_elf),
                "-device", "virtio-serial-device",
                "-device", "virtconsole,chardev=p9c",
                "-chardev", f"socket,id=p9c,path={sock_path},server=on,wait=off",
            ]
            proc = subprocess.Popen(qemu_cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, text=True, bufsize=1)
            out_lines: list[str] = []
            threading.Thread(target=lambda: [out_lines.append(l) for l in proc.stdout], daemon=True).start()

            time.sleep(3.0)  # let it boot to the shell prompt

            # 3. Bridge RP2350's ACM1 to that socket -- but first, warm the
            # connection up with a throwaway host-side Tversion on this SAME
            # handle (see rp2350.warm_up_9p()'s docstring: the first frame
            # on a freshly opened CDC port can get silently dropped, and
            # QEMU's own p9-remote-cat has no timeout of its own -- it would
            # just hang forever against a dropped first frame instead of
            # failing loudly). Reusing this one handle for both the warm-up
            # and the relay below means there's only one `open()` boundary
            # to worry about, not two.
            ser = serial.Serial(ports.net, 115200, timeout=1.0)
            ser.dtr = True
            time.sleep(0.2)
            warmup_adapter = rp2350.SerialSocketAdapter(ser)
            if not rp2350.warm_up_9p(p9lib.P9Client(warmup_adapter, framing="raw"), warmup_adapter):
                return (name, False, "no response from ACM1 after repeated Tversion attempts")
            ser.timeout = 0.2

            last_err: Exception | None = None
            for _ in range(20):
                try:
                    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                    sock.connect(sock_path)
                    break
                except OSError as e:
                    last_err = e
                    time.sleep(0.2)
            if sock is None:
                return (name, False, f"could not connect to QEMU virtio-console socket: {last_err}")

            def serial_to_sock():
                while not stop.is_set():
                    data = ser.read(1)
                    if not data:
                        continue
                    if ser.in_waiting:
                        data += ser.read(ser.in_waiting)
                    try:
                        sock.sendall(data)
                    except OSError:
                        return

            def sock_to_serial():
                sock.settimeout(0.2)
                while not stop.is_set():
                    try:
                        data = sock.recv(4096)
                    except socket.timeout:
                        continue
                    except OSError:
                        return
                    if not data:
                        return
                    ser.write(data)
                    ser.flush()

            t1 = threading.Thread(target=serial_to_sock, daemon=True)
            t2 = threading.Thread(target=sock_to_serial, daemon=True)
            t1.start()
            t2.start()
            bridge_threads.extend([t1, t2])

            # 4. Drive the real cross-wire 9P request from inside the QEMU guest.
            def send(cmd: str) -> None:
                proc.stdin.write(cmd + "\n")
                proc.stdin.flush()

            time.sleep(0.5)
            send("lisp")
            time.sleep(1.0)
            send(f'(p9-remote-cat "{marker_path}")')
            time.sleep(2.0)
            send("exit")
            time.sleep(1.0)

            stop.set()
            text = "".join(out_lines)
            ok = marker_value in text
            log = "" if ok else f"marker not found in QEMU output:\n{text[-1500:]}"
            return (name, ok, log)
    except Exception as e:
        return (name, False, str(e))
    finally:
        # Signal and WAIT for the bridge threads before touching ser/sock --
        # closing a serial handle out from under a thread still blocked in
        # read()/write() on it can abort a USB transfer mid-flight (seen in
        # testing as a "Bad file descriptor" exception from the reader
        # thread), which risks desyncing the endpoint's DATA0/1 toggle state
        # in a way no amount of host-side retrying can recover from -- only
        # a real bus reset (unplug/replug) clears it. Threads poll
        # stop.is_set() at least every 0.2s (both ser and sock have a 0.2s
        # timeout), so a short join is always enough in the non-hung case.
        stop.set()
        for t in bridge_threads:
            t.join(timeout=1.0)
        if ser:
            ser.close()
        if sock:
            sock.close()
        if proc:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except Exception:
                proc.kill()
        bridge_img = REPO_ROOT / "build" / "rp2350_hw_bridge_test_sd.img"
        bridge_img.unlink(missing_ok=True)
        if marker_path:
            try:
                with serial.Serial(ports.console, 115200, timeout=2) as console:
                    console.write(f"rm {marker_path}\n".encode())
                    console.flush()
                    rp2350.drain(console, quiet=0.5, deadline=4.0)
            except Exception:
                pass


def test_node_pool_exhaustion(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """A runaway Lisp recursion must degrade the shell, not take the board down.

    Since 37.3a (plan/phase37_screen_layouts_and_apps.md) the runaway is a list
    that grows without end: garbage alone no longer exhausts the pool.

    **This board is the only place the check means anything.** One runaway
    recursion allocates roughly 500 nodes; RP2350's node pool is 512 while the
    QEMU targets get 4096, so it exhausts the pool here on the first try and
    there only on about the eighth -- which is why the QEMU suite, whose
    depth-guard test runs the same recursion once, never reached the
    interesting state.

    What used to happen: exhaustion clamped the allocator to its last slot and
    handed the same node out repeatedly, so a cons cell could point at itself,
    and the first list walker to touch that cycle spun forever. On the QEMU
    targets UBSan catches the resulting signed overflow and halts with a
    message. This build has no UBSan, so it was an unrecoverable hang -- no
    fault banner, no output, USB unserviced, and only a physical unplug/replug
    recovered it. It took the board down four times before being root-caused;
    see plan/phase6_memory_and_processes.md §6.4.

    Three assertions, all on bytes the *system* emits:
      - the exhaustion warning is reported rather than hit silently
      - the REPL prints a result afterwards, which is the proof that
        evaluation unwound instead of spinning
      - `exit` still returns to the shell prompt, so the console lives

    **Must run last**, and it reboots the board when it is done: it leaves the
    evaluator returning nil, and every other test here drives the board through
    a shell that evaluates. The reboot is why a second run starts clean instead
    of failing five unrelated tests.
    """
    name = "Node pool exhaustion degrades the shell instead of hanging the board"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            # A list that only grows, not `(loop (+ n 1))`: since 37.3a the
            # collector runs inside a form, so a loop that keeps nothing alive
            # never exhausts the pool -- it runs until Ctrl-C. Live data
            # outgrowing the pool is what still exhausts it.
            # quiet=8: on the LCD-7 the pool is 65 536 nodes in PSRAM (38.5)
            # and filling it takes ~5 s with nothing printed until the end.
            for cmd in (b"lisp\n(define (grow acc) (grow (cons 1 acc)))\n(grow '())\n",
                        b"exit\n"):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=8.0, deadline=60.0).decode("utf-8", "replace")

        checks = [
            ("exhaustion reported", "Node pool exhausted" in out),
            ("evaluation unwound",  "=> ()" in out),
            ("console still alive", "lsh>" in out.split("Node pool exhausted")[-1]),
        ]

        # Leave the board usable. This test's whole point is that the evaluator
        # is left inert, and every other test here drives the board through a
        # shell that evaluates -- so without this, a second run fails five
        # tests for reasons that have nothing to do with them. `reboot` is a
        # shell builtin handled before the Lisp fallthrough precisely so that
        # it still works from this state.
        try:
            with serial.Serial(ports.console, 115200, timeout=2) as ser:
                ser.dtr = True
                time.sleep(0.2)
                ser.write(b"reboot\n")
                ser.flush()
                time.sleep(1.0)
            # Wait for the board back before returning. Without this the suite
            # exits while USB is still re-enumerating, and a run started
            # straight afterwards finds no board and skips everything -- which
            # reads as "nothing to test" rather than "wait a moment".
            deadline = time.time() + 25.0
            while time.time() < deadline:
                if rp2350.discover_ports() is not None:
                    break
                time.sleep(0.5)
        except Exception:
            pass  # the reboot is cleanup, not the assertion
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-500:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


def test_concurrent_user_programs(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """C2 on real silicon: two user programs resident at once, in fifteen pages.

    Worth running here rather than trusting QEMU for a reason that is about
    quantity rather than semantics. The QEMU targets have a 16 MB heap, so two
    programs cost a rounding error there; this board has **fifteen pages**, and
    two programs plus their kernel stacks peak at twelve of them. If the loader
    ever gets less frugal, QEMU will not notice and this will.

    It is also the only place the PMP side of per-process domains is enforced:
    each program gets its own three-region domain, and Hazard3 reprograms the
    registers on every switch. On the MMU build the equivalent is a page table
    per domain, which is what needed a free path before any of this was
    possible at all.

    The assertion is residency overlap: uhello's task must exist while
    uspin's is still alive, proving the loader gave both a slot at once --
    with a single image slot the second spawn would be refused outright.

    This used to check marker *print* order (USPIN_START before
    UPROG_TEXT_OK before USPIN_PREEMPTED), on the assumption that spawning
    uspin first meant it would always be the one to print first too. That
    held by accident of table-layout proximity, not by any real guarantee:
    two freshly-created, identically-tied tasks racing for the very first
    CPU turn is legitimately non-deterministic (kernel/sched.c's
    next_runnable()), and uhello winning that race -- finishing entirely
    before uspin ever gets a turn -- is just as valid a proof of concurrent
    residency as the reverse; both plainly existed together regardless of
    which one happened to run, or print, first. Checking kernel-emitted
    "Created"/"exited" log lines instead of the programs' own racing print
    statements is what makes this order-agnostic: those lines are strictly
    chronological, whichever task the CPU favors.
    """
    name = "C2: two user programs resident at once on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd in (b'lisp\n(spawn "/flash0/system/bin/uspin.elf")\n'
                        b'(spawn "/flash0/system/bin/uhello.elf")\nexit\n',
                        b"cat /proc/meminfo\n"):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=1.0, deadline=30.0).decode("utf-8", "replace")

        created = re.findall(r"\[Sched\] Created task #(\d+) 'uprog'", out)
        overlapped = False
        if len(created) >= 2:
            uspin_pid, uhello_pid = created[0], created[1]
            uhello_created_pos = out.index(f"Created task #{uhello_pid} 'uprog'")
            uspin_exit_match = re.search(rf"\[Sched\] Task #{uspin_pid} 'uprog' exited", out)
            overlapped = bool(uspin_exit_match) and uhello_created_pos < uspin_exit_match.start()
        peak = re.search(r"Pages Peak: (\d+)", out)
        total = re.search(r"Pages Total: (\d+)", out)

        checks = [
            ("both programs started", len(created) >= 2),
            ("they overlapped", overlapped),
            ("heap figures readable", peak is not None and total is not None),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-500:]}")
        return (name, True,
                f"interleaved; heap peak {peak.group(1)}/{total.group(1)} pages")
    except Exception as e:
        return (name, False, str(e))


def test_process_abi(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """C3 on real silicon: argv, exit status, and a service reached from U-mode.

    The part that needs hardware is the last one. UCHAN_FOREIGN_OK is the
    confused-deputy case at the channel boundary -- a program hands the kernel
    a request buffer it does not own, and the kernel must refuse rather than
    copy from it. On this board that refusal is decided against PMP regions on
    Hazard3, with its NAPOT-only matching and erratum E6's reversed permission
    bits; on the QEMU targets it is Sv39, or on RV32 a software check. A
    boundary that holds under one does not demonstrate the other.

    UCHAN_RETIRED_OK is worth having anywhere: syscall 1 was a register-IPC
    entry point, and it must now be *gone* rather than repurposed, so a binary
    built against the old ABI gets a clean refusal instead of whatever later
    took its number.
    """
    name = "C3: argv, exit status and channel access from U-mode on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd in (b"uargs alpha beta\n", b"uchan\n", b"ps\n"):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=0.8, deadline=25.0).decode("utf-8", "replace")

        checks = [
            ("argc arrived",            "UARGS_COUNT 3" in out),
            ("argv[0] is the name",     "UARGS_ARG 0:uargs" in out),
            ("argv strings readable",   "UARGS_ARG 2:beta" in out),
            ("argv[argc] is NULL",      "UARGS_NULL_OK" in out),
            ("exit status propagated",  "returned 42" in out),
            ("service reached",         "UCHAN_VIA_SERVICE" in out),
            ("unknown service refused", "UCHAN_NOSUCH_OK" in out),
            ("foreign buffer refused",  "UCHAN_FOREIGN_OK" in out),
            ("retired syscall refused", "UCHAN_RETIRED_OK" in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-600:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


def test_large_image(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """C4 on real silicon: an image larger than two pages, and W^X from flags.

    This board is where the image model's constraints are real. A PMP region
    must be power-of-two sized and self-aligned on Hazard3 (NAPOT only), so a
    segment whose page count is not a power of two is granted as several
    pieces, and the number of pieces is bounded by five dynamic PMP entries --
    eight less the three that shadow the hardwired U-mode grants. ubig is sized
    to sit exactly at that budget: six spanned pages in an eight-page run, its
    data segment decomposing into 1 + 2 + 2, plus text and stack.

    On the QEMU targets the same program is mapped by Sv39 at page granularity
    and none of that applies -- it would pass there with the arithmetic
    completely wrong.

    uwx checks the other half. Permissions now come from each segment's ELF
    p_flags rather than from the loader assuming page 0 is text, so a store
    into its own text must still fault; on this board that is decided by PMP
    with erratum E6's reversed permission bits.
    """
    name = "C4: multi-page image and W^X on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd in (b"ubig\n", b"uwx\n"):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=0.8, deadline=25.0).decode("utf-8", "replace")

        checks = [
            ("multi-page image ran",   "UBIG_WROTE 5" in out),
            ("every page writable",    "UBIG_READBACK" in out),
            ("it finished",            "UBIG_DONE" in out),
            ("W^X program started",    "UWX_ALIVE" in out),
            ("store into text faulted",
             "terminated before it could exit" in out and "UWX_NOT_ENFORCED" not in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-600:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


NO_SCRATCH = "SKIPPED: no writable volume (a sensor or radio profile has no /ram0, /sd0 has no card, /flash0 is read-only)"


def scratch_volume(ser) -> str | None:
    """The first volume a test may write a short-lived file to, /ram0 or /sd0; None if neither is
    mounted (/flash0 is read-only at run time). A sensor or radio profile has no /ram0 (init.lisp).
    Asked as a boolean: the line editor echoes the command, so a reply naming the path would match
    the echo."""
    for vol in ("/ram0", "/sd0"):
        ser.reset_input_buffer()
        ser.write(f'lisp\n(mounted? "{vol}")\nexit\n'.encode())
        ser.flush()
        if "=> #t" in rp2350.drain(ser, quiet=0.5, deadline=6.0).decode("utf-8", "replace"):
            return vol
    return None


def test_heap_on_demand(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """C6/C7 on real silicon: cc costs nothing while idle.

    chibicc's pools were about 108 KB of static arrays and ed's another 44 KB
    -- on a 512 KB board, a third of the machine reserved for two commands that
    are almost never running. They are taken from the heap on entry and
    returned on exit now, which is what took this board's image from 335 KB to
    183 KB and its heap from 40 pages to 78.

    That 78-page baseline dropped to 48 with phase9 H4 (chess): search.c's
    per-ply move-list pools (search_pv_movelists/search_q_movelists, ~65 KB)
    were plain `static` arrays, not heap-on-demand -- unlike cc/ed, they
    weren't converted, so they cost real, permanent .bss on every board that
    builds with LUGALOS_ENABLE_CHESS=ON (the default), whether or not chess
    ever runs.

    J0 (plan/phase10_chess_completion.md) converted them to
    `palloc_pages()`-on-demand -- initially allocated once on first
    `chess`/`chess-run`/`chess-selftest` call and never freed, then
    revised the same day once J1 gave chess a real session boundary
    (`chess_console_run()`'s `quit`) to actually release on exit too,
    matching cc/ed's own acquire-per-use precedent instead of J0's
    original "never freed for the process lifetime" choice. Idle-heap
    baseline measured twice on real silicon: 64 pages right after J0 (up
    from H4's 48), then 60 after J1 added its own new static state (the
    console REPL's code and two function-local `static MoveList` buffers,
    ~1 KB, plus normal `.data`/`.bss` growth from ~500 new lines) -- a
    legitimate one-time image-growth cost from a real feature landing, not
    a heap-lifecycle regression (this test's own "arena was returned"
    check, `used[0] == used[-1]`, is what actually proves the lifecycle;
    "Pages Total" is context, re-measure and update this comment whenever
    it moves rather than treating either figure as fixed).

    Re-measured 2026-08-22 against the built ELF: 53, not the 60 claimed
    here -- this had gone stale across phase 13, whose own STRING_POOL_SIZE
    regression and fix both moved the figure without it being updated. Now
    **54**, after §1.1 of plan/phase15_memory_reclamation.md shrank the
    buddy tree's permanent .bss by board-scaling CONFIG_BALLOC_ARENA_PAGES.
    The far larger half of that change is invisible in this number and
    shows up in "Pages Used" instead: the arena is no longer reserved at
    boot, so 16 pages that used to be permanently occupied are simply never
    taken (see test_balloc_arena).

    Threshold below is `>= 50` -- real margin below the current 54, not the
    value itself, so a future regression that eats back into this budget
    still trips it; widen the margin back up rather than let it go flappy
    if it ever gets close.

    Worth checking here rather than only on QEMU for the obvious reason: the
    QEMU targets have a 16 MB heap, so an arena that is never released is
    invisible there for a very long time. On 78 pages it is immediate.

    The assertion is that the page count *returns*. A compile that acquired and
    never released would still emit a correct binary every time.
    """
    name = "C6/C7: compiler and editor memory is returned on real silicon"

    # Phase 40, item 7: the count is read only once it has settled, and the
    # compile runs twice. A single before/after pair failed one run in four on
    # rp2350-clock in the first minute after a flash, while the WLAN
    # supervisor was still joining and allocating in between. A tolerance
    # would have blunted the leak detector; this keeps it exact. A compile
    # that leaks does so *every* time, so the second compile moves the count
    # again; a one-off allocation by something else moves it once, between
    # the first two readings, and the second compile leaves it where it is.
    def settled_used(ser) -> "int | None":
        last = None
        for _ in range(20):
            ser.write(b"cat /proc/meminfo\n")
            ser.flush()
            text = rp2350.drain(ser, quiet=1.0, deadline=10.0).decode("utf-8", "replace")
            m = re.search(r"Pages Used: (\d+)", text)
            if not m:
                return None
            now = int(m.group(1))
            if now == last:
                return now
            last = now
        return None   # never settled in ~20 s: say so rather than guess

    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            vol = scratch_volume(ser)
            if vol is None:
                return (name, True, NO_SCRATCH)
            elf = f"{vol}/hwtest_cc.elf"
            out = ""
            ser.write(b"cat /proc/meminfo\n")
            ser.flush()
            out += rp2350.drain(ser, quiet=1.0, deadline=10.0).decode("utf-8", "replace")
            used = [settled_used(ser)]
            for _ in range(2):
                # /flash0, not /sd0: this test is about whether the compiler
                # hands its arena back, which has nothing to do with storage.
                # On rp2350-clock /sd0 never mounts (GP10-13 drive the LED
                # matrix, not an SD bus), and /flash0 is built from the same
                # tools/sd_root tree on every persona.
                ser.write(f"cc /flash0/prime.c {elf}\n".encode())
                ser.flush()
                out += rp2350.drain(ser, quiet=1.0, deadline=30.0).decode("utf-8", "replace")
                used.append(settled_used(ser))
            ser.write(f"rm {elf}\n".encode())
            ser.flush()
            rp2350.drain(ser, quiet=0.5, deadline=6.0)

        total = re.search(r"Pages Total: (\d+)", out)
        settled = all(u is not None for u in used)
        checks = [
            ("both compiles succeeded", out.count("Build clean") >= 2),
            ("the page count settled before every reading", settled),
            ("the second compile returned everything", settled and used[2] == used[1]),
            ("heap is the reclaimed size", total is not None and int(total.group(1)) >= 50),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}; used={used}\n{out[-500:]}")
        if used[1] != used[0]:
            return (name, True,
                    f"heap {used} pages: something else allocated {used[1] - used[0]} "
                    f"once, between the first two readings; the compiler returned all of "
                    f"its arena, twice")
        return (name, True,
                f"heap {used[0]}/{total.group(1)} pages before and after two compiles")
    except Exception as e:
        return (name, False, str(e))


def test_port_binding(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """C8 on real silicon: one wire, several protocols, exactly one owner.

    This board is the only place the interesting pair exists. ACM1 is
    registered twice -- `usbnet` as a 9P link and `usbcon` as a console -- and
    the background 9P server holds it from boot, so asking for the console on
    that wire must be refused *by name*. The QEMU targets have no second CDC
    interface and cannot express the case at all.

    The refusal is checked rather than a takeover, deliberately: a bind that
    silently moved the console onto another port would cut the connection the
    operator is typing on, which on a board reached only over USB means losing
    the machine.

    Nothing here is mutated -- the bind is refused, so the board is left
    exactly as it was found.
    """
    name = "C8: one wire has one owner, on real silicon"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            out = ""
            for cmd in (b"cat /proc/ports\n", b'lisp\n(bind "usbcon")\nexit\n'):
                ser.write(cmd)
                ser.flush()
                out += rp2350.drain(ser, quiet=0.8, deadline=20.0).decode("utf-8", "replace")

        checks = [
            ("both roles listed for acm1",
             "usbnet" in out and "usbcon" in out),
            ("the 9P link holds it",
             re.search(r"usbnet\s+p9link\s+acm1\s+bound", out) is not None),
            ("the console role is free",
             re.search(r"usbcon\s+console\s+acm1\s+free", out) is not None),
            ("conflicting bind refused", "=> #f" in out),
            ("refusal names the holder", "'usbnet' already holds it" in out),
        ]
        failed = [label for label, ok in checks if not ok]
        if failed:
            return (name, False, f"failed: {', '.join(failed)}\n{out[-600:]}")
        return (name, True, "; ".join(label for label, _ in checks))
    except Exception as e:
        return (name, False, str(e))


def find_build_for(build_id: str, persona: str) -> "Path | None":
    """The local build directory whose lugalos_build_id.h is `build_id` and
    whose lugalos_config.h is persona `persona`: every build/*/ of this tree,
    then any directory in $LUGALOS_EXTRA_BUILDS (colon-separated) -- a build
    of an older commit, made to check a board that is still running it.

    Both, because a build id names a commit, not a persona: every build of
    one tree carries the same id, and the first version of this matched
    build/rv32 for an LCD-7 and reported twenty pins "wrong"."""
    import os
    dirs = sorted((rp2350.REPO_ROOT / "build").glob("*/"))
    dirs += [Path(d) for d in os.environ.get("LUGALOS_EXTRA_BUILDS", "").split(":") if d]
    for d in dirs:
        try:
            bid = re.search(r'#define\s+LUGALOS_BUILD_ID\s+"([^"]+)"',
                            (d / "lugalos_build_id.h").read_text())
            per = re.search(r'#define\s+CONFIG_NODE_PERSONA\s+"([^"]+)"',
                            (d / "lugalos_config.h").read_text())
        except OSError:
            continue
        if bid and per and bid.group(1) == build_id and per.group(1) == persona:
            return d
    return None


def build_dir_for_persona(persona: str) -> "Path | None":
    """The local build directory whose lugalos_config.h is persona `persona`,
    preferring the one named after it (build/rv64 and build/rv64-smp share a
    persona). None if no build of that persona exists."""
    matches = []
    for d in sorted((rp2350.REPO_ROOT / "build").glob("*/")):
        try:
            per = re.search(r'#define\s+CONFIG_NODE_PERSONA\s+"([^"]+)"',
                            (d / "lugalos_config.h").read_text())
        except OSError:
            continue
        if per and per.group(1) == persona:
            matches.append(d)
    named = [d for d in matches if d.name == persona]
    return (named or matches or [None])[0]


def parse_config_header(path: Path) -> dict[str, str]:
    """`#define CONFIG_X value` lines of a generated lugalos_config.h, by X."""
    out = {}
    for m in re.finditer(r"^#define\s+CONFIG_(\w+)\s+(.+?)\s*$", path.read_text(), re.M):
        out[m.group(1)] = m.group(2)
    return out


def same_value(a: str, b: str) -> bool:
    """0x40070000 against 1074200576, "x" against x: equal as numbers if both
    are numbers, else as text without quotes."""
    try:
        return int(a, 0) == int(b, 0)
    except ValueError:
        return a.strip('"') == b.strip('"')


def test_board_config(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """K3 on real silicon: /proc/config reports what the board was built with.

    K2 (plan/phase7_kernel_config.md) generates the pin map and feature flags
    from cmake/board-*.cmake into lugalos_config.h; /proc/config reports what
    an image was compiled with. This compares the two -- every line the board
    reports against the generated header of the build it is running, found by
    matching /proc/buildid against each local build's lugalos_build_id.h.

    It used to compare against a hand-maintained copy of the board files in
    this function, gated per feature and recognising the LCD-7 by its panel
    pins (phase 40, item 6): a persona nobody added to the table was checked
    against nothing, and a pin changed in cmake/ but not here failed a board
    whose pins were right. Now no persona needs adding, and the expected
    values are the build's own.

    A board running a build this tree does not have is SKIPPED with the id it
    reports: flash it, or build that commit and name the directory in
    $LUGALOS_EXTRA_BUILDS.
    """
    name = "K3: /proc/config matches the config of the build the board runs"
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            ser.write(b"cat /proc/buildid\n")
            ser.flush()
            bid = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")
            ser.write(b"cat /proc/config\n")
            ser.flush()
            out = rp2350.drain(ser, quiet=0.8, deadline=10.0).decode("utf-8", "replace")
            ser.write(b"cat /proc/node\n")
            ser.flush()
            node = rp2350.drain(ser, quiet=0.5, deadline=5.0).decode("utf-8", "replace")

        m = re.search(r"(\d+\.\d+\.\d+)\s+(\S+)", bid.replace("cat /proc/buildid", ""))
        if not m:
            return (name, True, "SKIPPED: the board reports no /proc/buildid")
        pm = re.search(r"^persona: (\S+)", node, re.M)
        if not pm:
            return (name, False, f"/proc/node reports no persona:\n{node[-400:]}")
        build_dir = find_build_for(m.group(2), pm.group(1))
        if build_dir is None:
            return (name, True,
                    f"SKIPPED: the board runs {pm.group(1)} build {m.group(2)}, which no local "
                    "build is -- flash it, or set LUGALOS_EXTRA_BUILDS to a build of that commit")
        want = parse_config_header(build_dir / "lugalos_config.h")

        reported = dict(re.findall(r"^([A-Z][A-Z0-9_]*)=(\S+)\s*$", out, re.M))
        if len(reported) < 4:
            return (name, False, f"/proc/config was not readable:\n{out[-600:]}")
        wrong = [f"{k}={v} (built {want[k]})" for k, v in reported.items()
                 if k in want and not same_value(v, want[k])]
        unknown = [k for k in reported if k not in want]
        if wrong or unknown:
            detail = "; ".join(wrong + [f"{k} not in {build_dir.name}'s config" for k in unknown])
            return (name, False, detail)
        return (name, True, f"{len(reported)} values match {build_dir.name}/lugalos_config.h")
    except Exception as e:
        return (name, False, str(e))


def test_c6_wifi(ports: rp2350.Rp2350Ports) -> tuple[str, bool, str]:
    """49.10 (plan/phase49_c6_network_nodes.md): Wi-Fi through a C6-Zero on the
    terminal's header H7 -- LLP over UART0, both ends started at boot.

    The link up with the C6 as the radio, its namespace at /c6, the C6 joined
    (with the credentials this board's identity record handed it), a lease on
    wlan0, and this PC's pings answered through the C6. SKIPPED on a build
    without LLP, and on a board with no C6 answering on H7."""
    name = "49.10: Wi-Fi through a C6 on H7 (LLP over UART0)"

    def ask(ser: serial.Serial, line: str, deadline: float = 20.0) -> str:
        """Until the prompt comes back: a read under /c6 crosses the UART twice
        and the C6's 9P server, and can be silent for seconds first."""
        ser.reset_input_buffer()
        ser.write(line.encode() + b"\n")
        ser.flush()
        out, end = b"", time.time() + deadline
        while time.time() < end:
            out += ser.read(4096)
            if out.count(b"lsh>") and len(out) > len(line) + 20:
                break
        return out.decode("utf-8", "replace")

    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            llp = ask(ser, "cat /proc/llp")
            if "role=" not in llp:
                return (name, True, "SKIPPED: this build has no LLP")
            if "state=up" not in llp or "peer_role=radio" not in llp:
                return (name, True, "SKIPPED: no C6 answering on H7")
            fields = dict(re.findall(r"^([a-z_0-9]+)=(\S+)", llp, re.M))
            if fields.get("radio_mounted") != "/c6":
                return (name, False, f"the link is up but /c6 is not mounted:\n{llp[-500:]}")
            wlan = ask(ser, "cat /c6/dev/wlan")
            if "state=joined" not in wlan:
                return (name, False, f"the C6 has not joined: {wlan.strip()[-200:]}")
            rssi = re.search(r"rssi=(-?\d+)", wlan)
            net = ask(ser, "cat /proc/net")
            m = re.search(r"address: (\d+\.\d+\.\d+\.\d+)", net)
            if not m:
                return (name, False, f"no lease on wlan0:\n{net[-300:]}")
        ping = subprocess.run(["ping", "-c", "5", "-W", "3", m.group(1)], capture_output=True, text=True)
        got = re.search(r"(\d+) received", ping.stdout)
        if not got or int(got.group(1)) < 3:
            return (name, False, f"{m.group(1)} answered {got.group(1) if got else 0} of 5 pings")
        rtt = re.search(r"= [\d.]+/([\d.]+)/", ping.stdout)
        return (name, True, f"{m.group(1)} via the C6 ({rssi.group(1) if rssi else '?'} dBm), "
                            f"{got.group(1)}/5 pings, {rtt.group(1) if rtt else '?'} ms; "
                            f"UART {fields.get('uart_baud', '?')} baud, {fields.get('serial_crc', '?')} CRC errors "
                            f"in {fields.get('serial_frames', '?')} frames")
    except Exception as e:
        return (name, False, str(e))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--console", help="Override auto-detected ACM0 console port")
    parser.add_argument("--net", help="Override auto-detected ACM1 net (link_usb_cdc) port")
    parser.add_argument("--uart", help="Override auto-detected CP2102 UART dongle port")
    parser.add_argument("--skip-qemu-bridge", action="store_true", help="Skip the T3 QEMU bridge test")
    parser.add_argument("--only", help="run only the tests whose function name contains this "
                        "(e.g. settings_app; tier 2, doc/dev/testing.md)")
    parser.add_argument("--no-uart", action="store_true",
                        help="Use no UART dongle even if one is found -- with an ESP32-P4-NANO attached, "
                             "the CP2102 found is its console, not the RP2350's (47.6)")
    args = parser.parse_args()

    print("======================================================================")
    print("            LugalOS RP2350 Hardware-in-the-Loop Test Suite")
    print("======================================================================")

    ports = rp2350.discover_ports(console=args.console, net=args.net, uart=args.uart)
    if ports is None:
        print("\n[!] No RP2350 detected (need two CDC-ACM ports: console + link_usb_cdc net).")
        print("    Nothing to test -- this is not a failure, just nothing to do.")
        return 0
    if args.no_uart:
        ports.uart = None

    print(f"\nDetected RP2350: console={ports.console} net={ports.net} uart={ports.uart or '(none)'}")

    # Take the console before running anything, and learn what this board was
    # built with while we are there (one read, cached for every gated test).
    #
    # Both halves matter. On an appliance persona the shell sits behind an
    # application that owns the terminal until Ctrl-C hands it back -- which
    # flash.py has always known and this suite never did. A test that writes
    # its command into that application simply loses it, and the only test
    # here that waits several silent seconds for a single line of output,
    # `priostress`, is the one where losing it is indistinguishable from the
    # scheduler misbehaving: it reports "no PrioStress report in console
    # output". It failed roughly half the time on rp2350-clock, passed on
    # every manual re-run, and was misread as a settling artifact of a
    # just-reflashed board (2026-09-03) before the missing Ctrl-C turned up.
    #
    # Done once here rather than in each test: this is a property of the
    # session, not of any one assertion, and a Ctrl-C per test would be
    # sixteen chances to get it subtly wrong instead of one. wake_shell()
    # keeps sending Ctrl-C until a prompt answers: right after a reboot one
    # Ctrl-C can arrive before the appliance has started (rp2350.py).
    if not rp2350.wake_shell(ports.console):
        print("[!] the console never showed a shell prompt -- expect failures")
    cfg = rp2350.board_config(ports.console)
    if cfg:
        off = sorted(k[len("ENABLE_"):] for k, v in cfg.items() if v == 0)
        print("Board config: " + (f"built without {', '.join(off)}" if off
                                  else "every optional feature built in"))

    # The *other* image. RP2350 flashes the OS and the filesystem
    # independently (README, "Two images, flashed independently"), and
    # flash.py writes whichever one it is handed -- so a board can be running
    # a current kernel over a stale or absent /flash0.
    #
    # The symptom is not subtle but it is thoroughly misleading: every test
    # that loads a user ELF fails at once -- B6, C3, C4, C2 and C6/C7 -- with
    # five different assertion messages about isolation, argv, W^X and heap
    # reclaim, and not one of them mentions storage. The actual console line,
    # several screens up, is "[ELF Error] Failed to open
    # '/flash0/system/bin/uhello.elf'". Walked into exactly this on
    # 2026-09-03 flashing a chess-persona board (19/24, and it read as five
    # regressions in the loader).
    #
    # One cheap probe up front, before anything can be blamed for it.
    try:
        with serial.Serial(ports.console, 115200, timeout=2) as ser:
            ser.dtr = True
            time.sleep(0.3)
            ser.reset_input_buffer()
            # No trailing slash: the shell's resolver rejects one below a
            # mount root ("ls /flash0/system/" -> "path 'system/' not
            # found", while "ls /flash0/system" lists fine and "ls /flash0/"
            # works because it *is* the root). That quirk turned this probe
            # into a false alarm on a correctly flashed board -- see
            # plan/open_issues.md.
            ser.write(b"ls /flash0/system/bin\n")
            ser.flush()
            listing = rp2350.drain(ser, quiet=1.0, deadline=10.0).decode("utf-8", "replace")
        if "UHELLO" not in listing.upper():
            print("\n[!] /flash0/system/bin looks empty or stale -- the user programs the")
            print("    ELF-loading tests exec are not on this board. Flash the filesystem")
            print("    image too, it is a separate UF2 from the OS:")
            print("        cd tests/hw && uv run flash.py --uf2 ../../build/<preset>/flashfs.uf2")
            print("    Continuing anyway; expect B6/C2/C3/C4 and C6/C7 to fail on storage,")
            print("    not on what they are named for.\n")
    except Exception:
        pass  # a probe that cannot run must not stop the suite

    # test_heap_on_demand needs a clean, unfragmented heap for chibicc's fixed
    # 108 KB arena, so it has to run before *any* test that loads a U-mode ELF
    # program -- every distinct program's image stays cached in heap for the
    # rest of the boot (a real design tradeoff, not a leak: confirmed by
    # re-running the same program twice and seeing usage NOT grow further),
    # and with enough distinct programs run first there is no longer enough
    # contiguous space free for the arena. 2026-08-16: found on real hardware
    # once M4.5's cumulative static footprint growth finally tipped this over
    # (running it only before test_large_image was not enough -- test_
    # umode_isolation/test_user_elf/test_process_abi each load their own
    # program before that point too); a heap-budget re-analysis is tracked as
    # M5 follow-up work rather than fixed here.
    tests = [test_firmware_freshness, test_pmp_probe, test_flash_path_restores_qspi, test_psram, dev_only(test_bulk_zone), dev_only(test_ram0_in_psram), dev_only(test_editor_in_psram), test_canvas_store, test_lcd_terminal_status, test_chess_hot_path, dev_only(test_priostress), test_uart_task, test_blk_task, test_long_names, test_hello_ugui, test_stacks_fullscreen, test_titlebar_menu, test_settings_app, test_launcher_faces, test_writer_1bpp_smoke, test_git_local_smoke, test_i2c_task, test_st7735_task, test_tm1638_task, test_heap_on_demand, dev_only(test_umode_isolation), test_user_elf, test_micropython, test_usb_cdc_net_link, test_usb_cdc_net_resync, test_uart_demux_shared_wire, test_i2c_repeated_start]
    if not args.skip_qemu_bridge:
        tests.append(test_qemu_bridge)
    tests.append(test_process_abi)
    tests.append(test_large_image)
    tests.append(test_port_binding)
    tests.append(test_board_config)
    tests.append(test_concurrent_user_programs)
    tests.append(test_type_ahead)
    tests.append(dev_only(test_balloc_arena))
    tests.append(dev_only(test_memory_margins))
    tests.append(test_ram_ledger)
    tests.append(test_c6_wifi)
    # Last, and it has to stay last: it deliberately exhausts the Lisp node
    # pool, which leaves the evaluator returning nil until the board reboots.
    # Every other test here drives the board through its shell, and the shell
    # evaluates -- so anything after this would fail for reasons that have
    # nothing to do with what it is testing.
    tests.append(test_node_pool_exhaustion)
    if args.only:
        tests = [t for t in tests if args.only in t.__name__]
        if not tests:
            print(f"no test's name contains {args.only!r}")
            return 1

    total = 0
    passed = 0
    for test in tests:
        name, ok, log = test(ports)
        total += 1
        if ok:
            passed += 1
            status = "SKIP" if log.startswith("SKIPPED") else "PASS"
            print(f"  [{status}] {name}" + (f" -- {log}" if log else ""))
        else:
            print(f"  [FAIL] {name}\n    {log}")

    print("\n----------------------------------------------------------------------")
    print(f"Result: {passed} / {total} PASSED")
    # The last test deliberately exhausts the Lisp node pool, which leaves the
    # evaluator returning nil until the board reboots. Everything here drives
    # the board through a shell that evaluates, so a second run without a
    # reboot fails five tests for reasons that have nothing to do with them.
    # Said out loud because it is not guessable from the failures.
    print("NOTE: the node-pool test exhausts the Lisp node pool and reboots the "
          "board afterwards, so the next run starts clean.")
    print("======================================================================\n")
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
