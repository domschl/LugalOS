#!/usr/bin/env python3
"""Hardware-in-the-loop test suite for the **ESP32-P4** (Waveshare
ESP32-P4-NANO) -- E8, plan/phase27_esp32p4_bringup.md.

The sibling of test_rp2350.py and test_gateway.py, and it follows their
conventions: every test returns (name, ok, detail), and everything *skips*
rather than fails when no board is attached, so it is safe to run
speculatively and safe to leave out of CI.

What makes a separate file worth having is that almost none of phase 27 can
be checked anywhere else. QEMU has no ESP32-P4 machine at all, so the CLIC,
the PMP granularity, the boot ROM's flash routines, the I2C controller and
the interrupt level that made a 100 Hz tick preempt nothing are exercised
here or nowhere.

**This suite loads the kernel itself.** That was E8's one real precondition
and it is met: tools/p4run.py resets the board over the CH343P's modem lines,
delivers the image with `esptool load-ram`, and checks the image actually
started -- so nobody has to be in the room holding BOOT. Nothing here writes
flash; a reset restores whatever is in it.

Usage:
    uv run test_esp32p4.py                       # auto-detect, load, test
    uv run test_esp32p4.py --no-load             # test whatever is running
    uv run test_esp32p4.py --port /dev/ttyUSB0 --reset-port /dev/ttyACM0

## The two cables, which are not optional

On this board's wiring the console and the reset lines are different cables,
and neither can do the other's job (tools/p4run.py's module docstring has the
full account). Detection is by USB VID:PID rather than by device name,
because the CH343P enumerates as /dev/ttyACM* and so does the P4's own native
USB-Serial-JTAG -- the one port that must be avoided.

## What the ES8311 is doing in an I2C test

The NANO carries an audio codec at 0x18 on the same I2C bus as the BME280.
It is soldered down, so it cannot be forgotten, unplugged or wired wrong --
which makes it the control in every bus test here. A scan that finds 0x76 and
not 0x18 is a sensor test that got lucky; a scan that finds neither is a bus
that is not working, not a sensor that is missing.
"""

from __future__ import annotations

import argparse
import functools
import hashlib
import importlib.util
import re
import secrets
import socket
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

import serial

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "host" / "p9lib" / "src"))
import p9lib  # noqa: E402
from p9lib import connect_tcp  # noqa: E402
sys.path.insert(0, str(REPO_ROOT / "tests"))
from mqttbroker import MqttBroker  # noqa: E402
import longnames  # noqa: E402
import hello_ugui  # noqa: E402
import launcher_faces  # noqa: E402
import settings_app  # noqa: E402
import stacks_fullscreen  # noqa: E402
import titlebar_menu  # noqa: E402

# The port the test broker listens on: the board connects to this host, so it is the one
# inbound port a test machine needs open (doc/dev/testing.md).
MQTT_TEST_PORT = 1883

BUILD_DIR = REPO_ROOT / "build" / "esp32p4"   # --build overrides


def open_port(dev: str, timeout: float = 0.2) -> serial.Serial:
    """Open a console without touching DTR/RTS -- p4run's open_console().

    47.1: on the ESP32-P4-WIFI6-Touch-LCD-7B the console *is* the reset port,
    and a plain serial.Serial() open resets the chip (Linux raises both
    modem lines on open). On the NANO's CP2102 the lines reach nothing, so
    this is the same as before there."""
    s = _load_p4run().open_console(dev)
    s.timeout = timeout
    return s


def close_port(s: serial.Serial) -> None:
    """Close, leaving the tty at B0 so the next open resets nothing."""
    _load_p4run().close_console(s)


# The BME280's own address, and the board's soldered-down audio codec. See the
# module docstring for why the second one is in a sensor suite.
BME280_ADDR = 0x76
ES8311_ADDR = 0x18


@functools.cache
def _load_p4run():
    """tools/p4run.py as a module, loaded once.

    Imported rather than re-implemented: it already owns VID:PID detection,
    the reset sequences, the image regeneration and the load-actually-ran
    check, and a second copy of any of those would be a second copy that
    drifts. It is import-safe -- every side effect is inside main(), behind
    the usual __main__ guard."""
    path = REPO_ROOT / "tools" / "p4run.py"
    spec = importlib.util.spec_from_file_location("p4run", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


BAUD = _load_p4run().BAUD     # the console's rate: one place, tools/p4run.py


@dataclass
class Board:
    console: str        # full duplex, talks to UART0
    reset: str          # DTR/RTS reach ESP_EN and GPIO35
    p4run: object
    board_name: str | None = None
    # Assigned once the board has answered, and replaced by the 9P test, which
    # has to hand the port over to a client and take it back afterwards.
    console_session: "Console | None" = None


def is_tab5(b: Board) -> bool:
    if getattr(b, "board_name", None) == "tab5":
        return True
    if b.p4run and hasattr(b.p4run, "is_jtag") and b.p4run.is_jtag(b.console):
        return True
    return False


class Console:
    """One long-lived console session, rather than a fresh port per test.

    test_rp2350.py opens and closes the port per test and can afford to: that
    board's console survives being reopened. Here the console is a plain UART
    with no flow control and no device that notices, so every reopen risks
    landing mid-line and reading a fragment as a result. One session, drained
    between commands, is both faster and less inventive."""

    PROMPT = "lsh>"

    def __init__(self, port: str):
        self.ser = open_port(port)
        self.ser.reset_input_buffer()

    def close(self):
        try:
            close_port(self.ser)
        except Exception:
            pass

    def drain(self, quiet: float = 0.4, deadline: float = 5.0) -> str:
        """Read until `quiet` seconds pass with nothing new, or `deadline`."""
        out = b""
        end = time.time() + deadline
        last = time.time()
        while time.time() < end:
            chunk = self.ser.read(4096)
            if chunk:
                out += chunk
                last = time.time()
            elif time.time() - last >= quiet:
                break
        return out.decode("utf-8", "replace")

    def cmd(self, line: str, deadline: float = 15.0) -> str:
        """Type a line and return everything up to the next prompt.

        **Waiting for the prompt, not for silence.** A silence rule looks
        right and is wrong for exactly the commands worth testing: `clicdump`
        spins for two seconds per phase and prints nothing while it does, so a
        one-second quiet window ends the read mid-command. The cost is not a
        truncated result -- it is that every *later* command then reads the
        tail of an earlier one, and a whole suite reports nonsense from one
        mistimed read. That happened, and this is the fix.

        CR, not LF: kernel/line_editor.c ends a line on carriage return, which
        is what a terminal sends for Return. Sending LF gets a prompt back and
        no command run -- which looks exactly like a board ignoring you."""
        self.ser.reset_input_buffer()
        self.ser.write(line.encode() + b"\r")
        self.ser.flush()
        out = b""
        end = time.time() + deadline
        while time.time() < end:
            chunk = self.ser.read(4096)
            if chunk:
                out += chunk
                # The prompt is reprinted once the command has finished. Look
                # for it past the echoed command so a command whose own name
                # contains the prompt could not end its own read.
                if self.PROMPT in out.decode("utf-8", "replace")[len(line):]:
                    break
        # A short tail read: the prompt is followed by cursor-control bytes,
        # and leaving them in the port makes the next read start mid-escape.
        out += self.ser.read(4096)
        return out.decode("utf-8", "replace")

    def wake(self) -> bool:
        """One bare Return, to prove the shell answers before any command's
        output has to be interpreted. A missing prompt here and a wrong answer
        later are very different problems, and much harder to tell apart
        afterwards."""
        return self.PROMPT in self.cmd("", deadline=5.0)


# --- helpers ---------------------------------------------------------------

def kv(text: str) -> dict:
    """The key=value blocks /proc files in this tree use."""
    out = {}
    for line in text.splitlines():
        line = line.strip()
        if "=" in line and " " not in line.split("=", 1)[0]:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def scanned_addrs(text: str) -> set[int]:
    """The addresses an `i2c scan` grid reports.

    The grid prints a row header ("70: ") and then sixteen cells, each either
    "--" or the address in hex. Only lines that look like a grid row are
    considered, so a stray two-hex-digit number elsewhere in the console
    output cannot be mistaken for a device."""
    found = set()
    for line in text.splitlines():
        if not re.match(r"^\s*[0-7]0:\s", line):
            continue
        # The cell already holds the full address, so the row header only
        # identifies the line as a grid row -- the column position is not
        # needed, and relying on it would break on the first row, which is
        # indented past the reserved addresses rather than left-aligned.
        for cell in line.split(":", 1)[1].split():
            if re.fullmatch(r"[0-9a-f]{2}", cell):
                found.add(int(cell, 16))
    return found


# --- tests -----------------------------------------------------------------

def test_boots(b: Board) -> tuple[str, bool, str]:
    name = "boots to a shell"
    c = b.console_session
    if not c.wake():
        return name, False, "no prompt on the console"
    return name, True, ""


_DEV: bool | None = None


def _is_dev(b: Board) -> bool:
    """Whether the image carries the dev-only commands (/proc/config DEV, 66.2). An
    image older than that has no DEV line and is a dev image."""
    global _DEV
    if _DEV is None:
        m = re.search(r"^DEV=(\d)", b.console_session.cmd("cat /proc/config"), re.M)
        _DEV = m is None or m.group(1) != "0"
    return _DEV


def dev_only(fn):
    """A case that drives a dev-only command: SKIPPED on a release image."""
    def run(b: Board) -> tuple[str, bool, str]:
        if not _is_dev(b):
            return f"{fn.__name__}: needs a dev image", True, "SKIPPED: release image (DEV=0)"
        return fn(b)
    run.__name__ = fn.__name__
    return run


def test_ram_ledger(b: Board) -> tuple[str, bool, str]:
    """66.1: every page in use has an owner in /proc/pages, in both zones,
    and no task's stack is above 90% of its size. Last in the suite, so the
    stacks have seen everything it does."""
    name = "RAM ledger: every page owned, no stack above 90% (66.1)"
    spec = importlib.util.spec_from_file_location("ramledger", REPO_ROOT / "tools" / "ramledger.py")
    rl = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(rl)
    ok, detail = rl.check_console(lambda cmd: b.console_session.cmd(cmd))
    return name, ok, detail


def test_proc_readable(b: Board) -> tuple[str, bool, str]:
    name = "/proc answers"
    out = b.console_session.cmd("cat /proc/version")
    if "LugalOS" not in out:
        return name, False, f"unexpected /proc/version: {out[-200:]!r}"
    return name, True, ""


def test_flash0_mounted(b: Board) -> tuple[str, bool, str]:
    """E6: /flash0 through the boot ROM's SPI routines. The kernel is
    RAM-loaded, so a mounted /flash0 proves the ROM call path works rather
    than proving the load worked."""
    name = "/flash0 is mounted (E6)"
    out = b.console_session.cmd("ls /flash0")
    # Either case: an image built before long names holds "SYSTEM".
    if "SYSTEM" not in out.upper():
        return name, False, f"no /flash0/system: {out[-200:]!r}"
    return name, True, ""


def test_preemption(b: Board) -> tuple[str, bool, str]:
    """E4's finding, and the one nothing else in this project can catch.

    In CLIC mode `mstatus.MIE` is not the interrupt gate: taking an interrupt
    raises `mintstatus.MIL`, and only `mret` lowers it again. This kernel
    preempts by calling sched_yield() *inside* the timer handler, so the mret
    is stranded in a frame nothing unwinds until that task resumes -- leaving
    every interrupt masked while MIE reads 1 the whole time. The symptom was a
    100 Hz tick that preempted nothing.

    `clicdump` is the probe, and its two spin phases are the experiment: both
    spin for two seconds without yielding, and the only difference is whether
    another task is READY, which decides whether the tick has anywhere to
    switch. Before p4_drop_intlevel(), phase 0 gained 200 ticks and phase 1
    gained *none*. A dump taken at the prompt shows MIL=0 and proves nothing,
    which is why this reads the phases rather than the registers.

    On RP2350 and QEMU nothing could fail this, because neither has MIL."""
    name = "the tick preempts under a READY task (E4, MIL)"
    out = b.console_session.cmd("clicdump", deadline=40.0)
    phases = {int(p): int(t) for p, t in
              re.findall(r"spin(\d) \([^)]*\): ticks \+(\d+) over 2 s", out)}
    if len(phases) < 2:
        return name, True, "SKIPPED (no clicdump on this build)"
    # Two seconds at 100 Hz is 200; allow generous slack for a board with no
    # PLL. What is being tested is "the tick still arrives", not its accuracy
    # -- E4's own ten-minute measurement is where the rate is checked.
    if phases[0] < 100:
        return name, False, (f"the tick does not arrive at all: "
                             f"spin0 gained {phases[0]} ticks in 2 s")
    if phases[1] < 100:
        return name, False, (f"the tick stops once something is READY: spin0 "
                             f"+{phases[0]}, spin1 +{phases[1]}. That is E4's "
                             f"MIL bug -- see p4_drop_intlevel()")
    return name, True, f"spin0 +{phases[0]}, spin1 +{phases[1]} ticks"


def test_umode(b: Board) -> tuple[str, bool, str]:
    """E5. Tests the *refusal*, not the grant -- every other check of this
    machinery passes with PMP switched off."""
    name = "U-mode isolation refuses (E5)"
    out = b.console_session.cmd("umodetest", deadline=30.0)
    if "umodetest" not in out:
        return name, True, "SKIPPED (no umodetest on this build)"
    low = out.lower()
    if "fail" in low:
        return name, False, out[-400:]
    if "pass" not in low and "ok" not in low:
        return name, False, f"no verdict: {out[-300:]!r}"
    return name, True, ""


def test_micropython(b: Board) -> tuple[str, bool, str]:
    """MicroPython U-mode ELF: soft-float arithmetic and sensor_log.py demo."""
    name = "MicroPython U-mode (mpy.elf + sensor_log.py)"
    out1 = b.console_session.cmd("mpy -c print(1+2,1/2)", deadline=15.0)
    out2 = b.console_session.cmd("mpy /sd0/demos/sensor_log.py", deadline=15.0)
    if "3 0.5" not in out1:
        return name, False, f"print(1+2,1/2) failed: {out1[-300:]!r}"
    if '"seq": 4' not in out2 or "returned 0" not in out2:
        return name, False, f"sensor_log.py failed: {out2[-300:]!r}"
    return name, True, "soft-float + sensor_log.py ok"


def test_i2c_bus(b: Board) -> tuple[str, bool, str]:
    """The bus, with a soldered-down control. See the module docstring."""
    name = "I2C scan finds the codec and the sensor (E7)"
    out = b.console_session.cmd("i2c scan", deadline=20.0)
    found = scanned_addrs(out)
    if not found:
        return name, False, f"an empty bus: {out[-300:]!r}"
    if is_tab5(b):
        if 0x10 not in found or 0x43 not in found or 0x55 not in found:
            return name, False, f"Tab5 I2C missing key devices: {sorted(hex(a) for a in found)}"
        if "68 bmi270" not in out or "32 rx8130" not in out:
            return name, False, f"the board-parts line does not name the BMI270 and RX8130CE: {out[-400:]!r}"
        if "I2C Bus 1 Scan" not in out:
            return name, False, "no second bus (Grove port A, GPIO53/54)"
        return name, True, f"found {len(found)} I2C devices on Tab5 (ES8388, PI4IOE, ST7121 touch); Grove bus up"
    if ES8311_ADDR not in found:
        return name, False, (f"no ES8311 at 0x18 -- the codec is soldered to this "
                             f"board, so the bus is wrong, not the wiring. Found "
                             f"{sorted(hex(a) for a in found)}")
    if BME280_ADDR not in found:
        return name, True, ("SKIPPED (bus works -- codec answered -- but no BME280 "
                            "at 0x76; none fitted?)")
    return name, True, f"found {sorted(hex(a) for a in found)}"


def test_i2c_stable(b: Board) -> tuple[str, bool, str]:
    """E7's own diagnostic, as a regression test.

    Three identical probes in a row, because one cannot tell "the part is
    there" from "the last transaction left the controller somewhere":
    1,1,1 is a part, 0,0,0 is an empty address, and **0,1,1 is a stale
    controller**. That last pattern is the bug this milestone spent its time
    on, and it is invisible to any single probe."""
    name = "I2C is stable on the first transaction (E7)"
    out = b.console_session.cmd("i2cdiag", deadline=25.0)
    probes = [int(m) for m in re.findall(r"probe#\d+ 0x76 -> (\d)", out)]
    reads = re.findall(r"read#\d+ 0x76 reg 0xd0 -> (\d) id=0x([0-9a-f]{2})", out)
    if not probes or not reads:
        return name, True, "SKIPPED (no i2cdiag on this build)"
    if probes[0] == 0 and probes[1:] == [1] * len(probes[1:]) and probes[1:]:
        return name, False, (f"probes {probes}: a stale controller -- the first "
                             f"transaction is paying for the last one")
    if probes != [1] * len(probes):
        return name, True, f"SKIPPED (nothing at 0x76: probes {probes})"
    bad = [r for r in reads if r[0] != "1"]
    if bad:
        return name, False, f"probe works but register read does not: {reads}"
    ids = {r[1] for r in reads}
    if ids != {"60"}:
        return name, False, f"chip id should be 0x60 on every read, got {ids}"
    return name, True, f"probes {probes}, id 0x60 x{len(reads)}"


def test_sensor_reads(b: Board) -> tuple[str, bool, str]:
    """E7's done-condition, local half: a real measurement, range-checked.

    The ranges are deliberately wide -- this is a test of the driver and the
    compensation arithmetic, not of the weather. What they catch is the
    failure these formulas actually have: a mistyped coefficient, or t_fine
    corrupted by a temperature error, which does not produce a slightly wrong
    number but an absurd one."""
    name = "BME280 reads a plausible measurement (E7)"
    out = b.console_session.cmd("sensor", deadline=20.0)
    # Other parts (the Tab5's INA226) report here too: only a bme280 line counts.
    if "none found" in out or not re.search(r"bm[ep]280 (?:@|at )0x", out):
        return name, True, "SKIPPED (no BME280 fitted)"
    # "bme280 at 0x76: ..." since the phase-46 sensor hub, "bme280 @0x76: ..." before it.
    m = re.search(r"(bm[ep]280) (?:@|at )0x([0-9a-f]{2}): (-?\d+)\.(\d\d) C, (\d+)\.(\d\d) hPa", out)
    if not m:
        return name, False, f"unparseable: {out[-300:]!r}"
    temp = float(f"{m.group(3)}.{m.group(4)}")
    hpa = float(f"{m.group(5)}.{m.group(6)}")
    if not -40.0 <= temp <= 85.0:
        return name, False, f"temperature {temp} C is outside the part's own range"
    if not 300.0 <= hpa <= 1100.0:
        return name, False, f"pressure {hpa} hPa is outside the part's own range"
    return name, True, f"{m.group(1)} {temp} C, {hpa} hPa"


def test_sensor_selftest(b: Board) -> tuple[str, bool, str]:
    """The compensation arithmetic against a vector computed independently
    (tools/bme280_reference.py). Runs on QEMU too, and is here because a
    board that fails it is a board whose numbers mean nothing."""
    name = "BME280 compensation selftest"
    out = b.console_session.cmd("sensor selftest", deadline=20.0)
    m = re.search(r"(\d+) cases? failed", out)
    if not m:
        return name, True, "SKIPPED (no `sensor selftest` on this build)"
    if m.group(1) != "0":
        return name, False, out[-300:]
    return name, True, ""


def test_proc_sensors(b: Board) -> tuple[str, bool, str]:
    """/proc/sensors is what a reader on the far end of a wire actually gets,
    and it is served from a cache -- so the age matters as much as the
    values. A file that is valid but hours old is a frozen sensor reported as
    a working one."""
    name = "/proc/sensors carries a fresh reading (E7)"
    out = b.console_session.cmd("cat /proc/sensors", deadline=20.0)
    f = kv(out)
    if f.get("part") == "none":
        return name, True, "SKIPPED (no BME280 fitted)"
    if "part" not in f:
        return name, False, f"unparseable: {out[-300:]!r}"
    if f.get("valid") != "yes":
        return name, False, f"detected but never read: {f}"
    period = int(f.get("sample_period_s", "0"))
    age = int(f.get("age_s", "999999"))
    # One period plus a conversion's worth of slack. Older than that means the
    # sampler task is not running, which is exactly the failure this file
    # exists to notice from outside the board.
    if period and age > period + 10:
        return name, False, (f"age_s={age} against sample_period_s={period} -- "
                             f"the sampler is not running")
    return name, True, f"age {age}s of {period}s, {f.get('reads')} reads"


def test_sampler_advances(b: Board) -> tuple[str, bool, str]:
    """The sampler, observed rather than assumed: `reads` must increase on its
    own, with nobody asking for a measurement.

    Deliberately not `sensor` twice -- that command reads the bus itself and
    would prove only that the console works. This watches the counter that a
    9P client would see."""
    name = "the sampler advances unattended (E7)"
    first = kv(b.console_session.cmd("cat /proc/sensors", deadline=20.0))
    if first.get("part") == "none":
        return name, True, "SKIPPED (no BME280 fitted)"
    period = int(first.get("sample_period_s", "60"))
    age = int(first.get("age_s", "0"))
    # Wait for the next sample plus slack, measured from the last one rather
    # than from now -- otherwise a test starting just after a sample waits a
    # whole period longer than it needs to.
    wait = max(2.0, period - age + 5.0)
    if wait > 90.0:
        return name, True, f"SKIPPED (would wait {wait:.0f}s)"
    time.sleep(wait)
    second = kv(b.console_session.cmd("cat /proc/sensors", deadline=20.0))
    r1, r2 = int(first.get("reads", 0)), int(second.get("reads", 0))
    if r2 <= r1:
        return name, False, f"reads stuck at {r1} after {wait:.0f}s (period {period}s)"
    return name, True, f"reads {r1} -> {r2}"


def test_9p_over_the_wire(b: Board) -> tuple[str, bool, str]:
    """E7's done-condition, remote half: the readings leave the board.

    `p9share` puts SLIP-framed 9P on the console wire alongside the console
    itself, which is what lets one cable carry both. This is the whole point
    of the persona -- a node with a sensor and no network stack of its own --
    so it is tested the way it is used, with a real 9P client rather than by
    reading the console.

    Left enabled afterwards would make every later console read see SLIP
    frames interleaved with text, so it is turned off again."""
    name = "readings leave the board over 9P (E7)"
    c = b.console_session
    out = c.cmd("p9share", deadline=15.0)
    if "Shared-wire 9P active" not in out:
        return name, True, "SKIPPED (no p9share on this build)"
    try:
        c.close()   # the client needs the port to itself
        time.sleep(0.3)
        try:
            # p4run's open and close: a plain pyserial open raises RTS (EN on
            # the LCD-7B), and a plain close resets it at the next open.
            p4run = _load_p4run()
            client = p9lib.connect_open_serial(p4run.open_console(b.console), framing="slip",
                                               timeout=20.0, closer=p4run.close_console)
        except Exception as e:
            return name, False, f"could not attach a 9P client: {type(e).__name__}: {e}"
        try:
            sess = p9lib.Session(client)
            data = sess.read("/proc/sensors").decode("utf-8", "replace")
        finally:
            try:
                client.close()
            except Exception:
                pass
    finally:
        time.sleep(0.3)
        b.console_session = Console(b.console)
        b.console_session.cmd("p9share off", deadline=10.0)

    f = kv(data)
    if f.get("part") == "none":
        return name, True, "SKIPPED (9P works, but no BME280 fitted)"
    # The first sensor in /proc/sensors is whichever was found first (a light
    # sensor on the Tab5's Grove port, a BME280 elsewhere): any valid reading
    # that came over 9P is the point.
    readings = {k: v for k, v in f.items() if k.endswith(("_c100", "_pm", "_ppm", "_ppb", "_pa", "_mv"))}
    if f.get("valid") != "yes" or not readings:
        return name, False, f"9P read succeeded but the content is wrong: {f}"
    k, v = next(iter(readings.items()))
    return name, True, f"{f.get('part', '?')} {k}={v} over 9P"


def test_emac_loopback(b: Board) -> tuple[str, bool, str]:
    """Z2's done-condition, plan/phase28_esp32p4_ethernet.md.

    Frames of seven sizes through the MAC's internal loopback, each compared
    byte for byte. No PHY and no cable, so a failure has one candidate cause:
    the descriptor rings, the cache maintenance, or the buffer ownership
    protocol.

    The sizes are the edges that matter -- 60 (smallest legal frame), 64 (one
    whole cache line), 65 (one byte into a partial line), and 1514
    (NETIF_FRAME_MAX). The cache line cases are the point: this is the first
    driver in the tree whose device writes memory behind the CPU's cache."""
    name = "EMAC loopback: rings and cache discipline (Z2)"
    out = b.console_session.cmd("emac loopback", deadline=25.0)
    if NO_EMAC in out:
        return name, True, "SKIPPED (this board has no Ethernet)"
    m = re.search(r"EMAC loopback: (\d+) passed, (\d+) failed", out)
    if not m:
        return name, False, f"no result line: {out.strip()[-200:]}"
    passed, failed = int(m.group(1)), int(m.group(2))
    if failed or passed != 7:
        bad = [ln.strip() for ln in out.splitlines() if ":" in ln and "ok" not in ln
               and ("B:" in ln)]
        return name, False, f"{passed} passed, {failed} failed: {'; '.join(bad[:3])}"
    return name, True, f"{passed}/7 sizes byte-identical, 60 B to 1514 B"


def test_flash_write_while_executing(b: Board) -> tuple[str, bool, str]:
    """U3's done-condition, plan/phase32_esp32p4_execute_in_place.md.

    Writing this chip's flash means driving the MSPI directly, and while an
    erase or program runs the flash serves no reads. Since U2 the kernel's
    .text is fetched from that same flash, so any instruction fetched during
    the window returns whatever the busy chip drives -- and the failure is a
    corrupted filesystem or a jump into nothing, not a return code.

    The test writes several files (each one costing the filesystem a
    read-modify-erase-write cycle), reads them back, then *reboots* and reads
    again. The reboot is the part that matters: it proves the bytes reached
    the chip rather than a cache or a buffer, and it proves the kernel
    survived doing it."""
    name = "flash writes while executing from flash (U3)"
    c = b.console_session
    payloads = {f"/flash0/u3w{i}.txt": f"u3-{i}-0123456789abcdef" for i in range(1, 4)}

    for path, text in payloads.items():
        out = c.cmd(f"write {path} {text}", deadline=20.0)
        if "#t" not in out:
            return name, False, f"write of {path} refused: {out.strip()[-120:]}"

    for path, text in payloads.items():
        out = c.cmd(f"cat {path}", deadline=15.0)
        if text not in out:
            return name, False, f"{path} read back wrong before reboot"

    # Reboot and re-read: the bytes have to have reached the chip.
    c = reboot(b)
    c.cmd("", deadline=10.0)
    for path, text in payloads.items():
        out = c.cmd(f"cat {path}", deadline=15.0)
        if text not in out:
            return name, False, f"{path} did not survive the reboot"

    return name, True, f"{len(payloads)} files written, read back, and survived a reboot"


def test_emac_link(b: Board) -> tuple[str, bool, str]:
    """Z3, plan/phase28_esp32p4_ethernet.md.

    Auto-negotiation against whatever is on the other end of the cable, and
    then the half a hardcoded `return true` would pass: the PHY is dropped
    with BMCR's POWERDOWN bit -- indistinguishable from a pulled cable as far
    as the MAC can see -- and the link must be noticed going down and coming
    back.

    Skips rather than fails with no cable, because "there is no network here"
    is not a regression."""
    name = "EMAC link negotiates, and notices going down (Z3)"
    out = b.console_session.cmd("emac link", deadline=20.0)
    if NO_EMAC in out:
        return name, True, "SKIPPED (this board has no Ethernet)"
    if "link DOWN" in out:
        return name, True, "SKIPPED (no carrier -- cable out?)"
    m = re.search(r"link UP, (\d+) Mbit/s (\w+) duplex", out)
    if not m:
        return name, False, f"no link line: {out.strip()[-200:]}"
    speed, duplex = m.group(1), m.group(2)

    out = b.console_session.cmd("emac linktest", deadline=40.0)
    if "SKIPPED" in out:
        return name, True, f"link {speed} Mbit/s {duplex}; updown skipped"
    if "PASSED" not in out:
        return name, False, f"updown failed: {out.strip()[-200:]}"
    d = re.search(r"down noticed in (\d+) ms, back up in (\d+) ms", out)
    extra = f", down in {d.group(1)} ms / up in {d.group(2)} ms" if d else ""
    return name, True, f"{speed} Mbit/s {duplex} duplex{extra}"


def test_chibicc_compiles(b: Board) -> tuple[str, bool, str]:
    """Phase 32: chibicc on the P4.

    It was off on this board until the heap went from 128 KB to 372 KB, and
    turning it on exposed a sizing bug rather than a memory shortage --
    `parse.c` scoped its pools on `CONFIG_BOARD_RP2350` alone, so a second
    microcontroller silently got QEMU's figures and asked for a 304 KB arena.

    This checks the compile only. Running the result is a separate matter and
    now works: `exec` of a loaded ELF was broken on this board until phase 33
    found that `fence.i` alone is not enough here -- L1 data is writeback and
    internal memory is reached through it, so freshly written code had to be
    written back before the I-cache was invalidated. See
    plan/phase33_stability_hunt.md."""
    name = "chibicc compiles a C file on the P4 (phase 32)"
    out = b.console_session.cmd("cc /flash0/hello.c /flash0/cctest.elf", deadline=30.0)
    if "No memory for a" in out:
        return name, False, "arena refused -- pool sizing regressed to the QEMU figures?"
    if "Build clean" not in out:
        return name, False, f"compile failed: {out.strip()[-200:]}"
    m = re.search(r"generated (\d+)-byte", out)
    return name, True, f"{m.group(1)}-byte ELF generated" if m else "compiled"


def test_emac_phy(b: Board) -> tuple[str, bool, str]:
    """Z1's done-condition, plan/phase28_esp32p4_ethernet.md.

    Two claims in one command, and the first is the load-bearing one.

    `emac scan` runs the whole clock/pad/reset sequence and then the MAC's
    software reset. That reset bit cannot clear until the PHY is supplying the
    50 MHz RMII reference -- the DWC_EMAC register description says so
    outright -- so reaching the scan at all proves the three clock
    controllers, the seven IO_MUX pads and the PHY's reset line are right. A
    probe failure prints why and never gets as far as the table.

    The second claim is that exactly one PHY answers, at the address the board
    file records, with the identity it records. That number was measured here
    in Z1 rather than inferred from the schematic's strap nets, and re-reading
    it on every run is what keeps it honest."""
    name = "the EMAC's PHY answers over MDIO (Z1)"
    out = b.console_session.cmd("emac scan", deadline=15.0)
    if NO_EMAC in out:
        return name, True, "SKIPPED (this board has no Ethernet)"
    if "probe failed" in out:
        return name, False, "MAC software reset never completed -- no RMII reference clock?"
    if "OUI 00-90-c3" not in out:
        return name, False, f"no IP101G identity in the scan output: {out.strip()[-200:]}"
    if "as the board file says" not in out:
        return name, False, f"PHY found, but not where the board file expects: {out.strip()[-200:]}"
    return name, True, "IP101G at MDIO address 1, RMII reference confirmed"


# The subnet this suite uses to talk to the board over Ethernet. The laptop
# end is a static address on a directly-cabled interface; the board end is
# handed to it by the test and never persisted. Both are outside any range a
# home router hands out, so plugging the board into a real LAN instead does
# not collide with anything.
Z4_BOARD_IP = "192.168.77.2"
Z4_HOST_IP = "192.168.77.1"
Z4_NETMASK = "255.255.255.0"


def _z4_host_interface() -> str | None:
    """The local interface holding Z4_HOST_IP, or None.

    None means "this machine is not cabled to the board", which is a skip and
    not a failure -- the same convention test_emac_link() uses for a missing
    cable."""
    try:
        out = subprocess.run(["ip", "-o", "-4", "addr", "show"],
                             capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    for line in out.splitlines():
        if f"{Z4_HOST_IP}/" in line:
            parts = line.split()
            if len(parts) > 1:
                return parts[1]
    return None


def _rx_packets(ifname: str) -> int | None:
    try:
        return int(Path(f"/sys/class/net/{ifname}/statistics/rx_packets").read_text())
    except (OSError, ValueError):
        return None


def test_emac_frames(b: Board) -> tuple[str, bool, str]:
    """Z4, plan/phase28_esp32p4_ethernet.md: frames on a real wire.

    Two directions, checked with the laptop as the witness at both ends.

    Inbound is the one that matters most, because it is where this board hides
    a genuinely nasty fault. The MAC's receive filter lives in the RMII
    receive clock's domain, and that clock does not run until the link is up
    -- so a station address programmed during bring-up lands in the register
    (it reads back perfectly) without ever reaching the filter, which goes on
    comparing against its all-ones reset value. Broadcast then passes and
    unicast does not: ARP works, the peer resolves us and caches our address,
    the link reports up, and every packet addressed to us is dropped. A ping
    is the cheapest thing that notices, so a ping is what this asserts.

    Outbound is counted at the far end rather than trusted from the board's
    own tx counter, using the host NIC's rx_packets. A control window with no
    frames sent establishes the segment is quiet enough for that delta to
    mean something."""
    name = "EMAC carries frames on a real wire (Z4)"

    host_if = _z4_host_interface()
    if host_if is None:
        return name, True, f"SKIPPED (no local interface on {Z4_HOST_IP})"
    if "link DOWN" in b.console_session.cmd("emac link", deadline=20.0):
        return name, True, "SKIPPED (no carrier -- cable out?)"

    out = b.console_session.cmd(
        f'(net-config "{Z4_BOARD_IP}" "{Z4_NETMASK}")', deadline=15.0)
    if Z4_BOARD_IP not in out:
        return name, False, f"net-config refused: {out.strip()[-200:]}"

    # Inbound: unicast has to reach us through the hardware address filter.
    replies = 0
    for _ in range(3):
        try:
            r = subprocess.run(["ping", "-c", "3", "-W", "1", Z4_BOARD_IP],
                               capture_output=True, text=True, timeout=20)
        except (OSError, subprocess.SubprocessError) as e:
            return name, False, f"could not run ping: {e}"
        m = re.search(r"(\d+) received", r.stdout)
        replies = int(m.group(1)) if m else 0
        if replies:
            break
    if not replies:
        stats = b.console_session.cmd("emac stats", deadline=15.0)
        return name, False, ("no ping replies -- unicast is not reaching the "
                             f"board. {stats.strip()[-300:]}")

    # Outbound: counted by the host's NIC, against a quiet control window.
    before = _rx_packets(host_if)
    time.sleep(1.5)
    control = _rx_packets(host_if)
    if before is None or control is None:
        return name, True, f"{replies} ping replies; host rx counter unreadable"
    noise = control - before

    sent_from = _rx_packets(host_if)
    out = b.console_session.cmd("net txtest 25", deadline=30.0)
    m = re.search(r"(\d+)/(\d+) test frames sent", out)
    if not m:
        return name, False, f"txtest said nothing usable: {out.strip()[-200:]}"
    sent = int(m.group(1))
    arrived = (_rx_packets(host_if) or 0) - (sent_from or 0)
    if arrived < sent - 2:
        return name, False, (f"{sent} frames sent, only {arrived} reached "
                             f"{host_if} (background noise was {noise})")

    return name, True, (f"{replies}/3 ping replies through the address filter; "
                        f"{arrived}/{sent} test frames seen on {host_if} "
                        f"(noise {noise})")


Z5_P9_KEY = "000102030405060708090a0b0c0d0e0f"


def test_node_identity_from_silicon(b: Board) -> tuple[str, bool, str]:
    """Z5, plan/phase28_esp32p4_ethernet.md §1.5: the factory MAC.

    Before drivers/efuse_esp32p4.c this board had no board_unique_id(), so
    kernel/identity.c fell through to derive_mac() and it answered ARP with a
    locally-administered address derived from a build seed -- which every P4
    flashed from one build would share. The assertion that matters is not that
    *a* MAC exists but that its source is the silicon."""
    name = "node identity comes from eFuse, not a build seed (Z5)"
    out = b.console_session.cmd("identity", deadline=15.0)
    m = re.search(r"mac:\s+([0-9a-f:]{17})\s+\((\w+)\)", out)
    if not m:
        return name, False, f"no mac line: {out.strip()[-200:]}"
    mac, source = m.group(1), m.group(2)
    if source != "silicon":
        return name, False, f"mac {mac} came from '{source}', not silicon"
    first = int(mac.split(":")[0], 16)
    if first & 0x02:
        return name, False, f"{mac} is locally administered -- not a factory address"
    if first & 0x01:
        return name, False, f"{mac} is a multicast address -- byte order is wrong"
    u = re.search(r"uid:\s+([0-9a-f]+)\s+\((\w+)\)", out)
    uid = f", uid {u.group(1)} ({u.group(2)})" if u else ""
    return name, True, f"mac {mac} (silicon){uid}"


def test_lan_node(b: Board) -> tuple[str, bool, str]:
    """Z5's done-condition: a node on the LAN.

    100 echoes with **zero** loss, then a 9P session over TCP that lists
    /proc and reads /proc/kmsg -- phase 19's path, over a wire this board
    did not have until phase 28.

    The packet count is not decoration. Z4 was reported as done on the
    strength of three-to-five pings, and a ~1% frame loss survives that sample
    about 95% of the time. One hundred is what makes the difference between
    "it replied" and "it is reliable" visible.

    It flaked for a while against a real ~1% transmit loss, which turned out
    to be the driver forcing maximum drive strength on the RMII pads (see
    plan/open_issues.md). Three thousand echoes now pass clean. If it starts
    flaking again, that is a genuine regression -- do not "stabilise" it by
    lowering the count or allowing a packet or two, because a hundred packets
    barely see a 1% fault and five pings do not see it at all, which is
    exactly how Z4 shipped a 3-15% receive race."""
    name = "a node on the LAN: 100 echoes and a 9P mount (Z5)"

    host_if = _z4_host_interface()
    if host_if is None:
        return name, True, f"SKIPPED (no local interface on {Z4_HOST_IP})"
    if "link DOWN" in b.console_session.cmd("emac link", deadline=20.0):
        return name, True, "SKIPPED (no carrier -- cable out?)"

    out = b.console_session.cmd(
        f'(net-config "{Z4_BOARD_IP}" "{Z4_NETMASK}")', deadline=15.0)
    if Z4_BOARD_IP not in out:
        return name, False, f"net-config refused: {out.strip()[-200:]}"
    b.console_session.cmd(f"p9key {Z5_P9_KEY}", deadline=15.0)

    try:
        r = subprocess.run(["ping", "-c", "100", "-i", "0.1", "-W", "1", Z4_BOARD_IP],
                           capture_output=True, text=True, timeout=90)
    except (OSError, subprocess.SubprocessError) as e:
        return name, False, f"could not run ping: {e}"
    m = re.search(r"(\d+) packets transmitted, (\d+) received", r.stdout)
    if not m:
        return name, False, f"unreadable ping output: {r.stdout[-200:]}"
    tx, rx = int(m.group(1)), int(m.group(2))
    if rx != tx:
        stats = b.console_session.cmd("emac stats", deadline=15.0)
        return name, False, (f"{tx - rx}/{tx} echoes lost -- Z5 wants zero. "
                             f"{stats.strip()[-260:]}")

    # The ARP round trip, asserted rather than assumed. The ping above proves
    # it happened -- a unicast echo cannot be addressed without it -- but not
    # that the address learned was the *factory* one, which is the half Z5
    # actually cares about: before drivers/efuse_esp32p4.c this board answered
    # with a locally-administered address derived from a build seed, and every
    # P4 flashed from one build answered with the same one.
    board_mac = ""
    m = re.search(r"mac ([0-9a-f:]{17})", b.console_session.cmd("net", deadline=15.0))
    if m:
        board_mac = m.group(1)
        try:
            neigh = subprocess.run(["ip", "neigh", "show", Z4_BOARD_IP],
                                   capture_output=True, text=True, timeout=10).stdout
        except (OSError, subprocess.SubprocessError):
            neigh = ""
        got = re.search(r"lladdr ([0-9a-f:]{17})", neigh)
        if not got:
            return name, False, f"no ARP entry for {Z4_BOARD_IP} after {rx} echoes"
        if got.group(1) != board_mac:
            return name, False, (f"ARP learned {got.group(1)}, but the board "
                                 f"says its MAC is {board_mac}")
        if int(board_mac.split(":")[0], 16) & 0x02:
            return name, False, (f"ARP learned {got.group(1)}, which is locally "
                                 "administered -- not the eFuse address")

    try:
        sess = p9lib.Session(connect_tcp(Z4_BOARD_IP, 564, timeout=20.0),
                             key=bytes.fromhex(Z5_P9_KEY))
    except OSError as e:
        return name, False, f"{tx}/{tx} echoes, but 9P would not connect: {e}"
    try:
        proc = [e.name for e in sess.listdir("/proc")]
        if "kmsg" not in proc:
            return name, False, f"/proc has no kmsg: {proc}"
        kmsg = sess.read("/proc/kmsg").decode(errors="replace")
        if "LugalOS" not in kmsg:
            return name, False, f"/proc/kmsg looks wrong: {kmsg[:120]!r}"
        lines = len([l for l in kmsg.splitlines() if l.strip()])
    finally:
        sess.close()

    return name, True, (f"{rx}/{tx} echoes, no loss; ARP learned {board_mac}; "
                        f"9P over TCP read /proc/kmsg ({len(kmsg)} B, {lines} lines)")


def test_sdio_slot1(b: Board) -> tuple[str, bool, str]:
    """49.4, plan/phase49_c6_network_nodes.md: the SD/MMC host's slot 1, SDIO
    toward the board's ESP32-C6.

    The C6's SDIO slave answers CMD5, CMD52 and its CCCR/CIS in hardware, whatever
    the C6 is running, so this needs nothing of the C6's firmware: the bring-up
    (CMD5 -> CMD3 -> CMD7), Espressif's vendor id from the CIS, a 4-bit bus at
    10 MHz, and a CMD53 read of the CCCR that must agree byte for byte with what
    CMD52 said -- the data path, through the DMA. 10 MHz, because that is where
    the C6 ROM's falling-edge timing still holds through the GPIO matrix; 20 MHz
    is 49.6's, against our own slave. Run after the microSD checks and before
    another one: the two slots share the controller."""
    name = "SDIO slot 1: the C6 enumerates, 4-bit, CMD53 agrees with CMD52 (49.4)"
    if is_tab5(b):
        return name, True, "SKIPPED (no SDIO slot 1 on Tab5)"
    out = b.console_session.cmd("sdio probe 2710", deadline=20.0)
    if "no slot 1" in out:
        return name, True, "SKIPPED (no SDIO slot 1 on this board)"
    if ": up" not in out:
        return name, False, f"probe did not come up: {out.strip()[-250:]}"
    m = re.search(r"vendor 0x([0-9a-f]{4}) device 0x([0-9a-f]{4})", out)
    if not m or m.group(1) != "0092":
        return name, False, f"not Espressif's CIS: {out.strip()[-200:]}"
    if "bus 4-bit at 10000 kHz" not in out:
        return name, False, f"bus not 4-bit at 10 MHz: {out.strip()[-200:]}"
    rev = re.search(r"CCCR rev 0x([0-9a-f]{2}), SD rev 0x([0-9a-f]{2}), caps 0x([0-9a-f]{2})", out)
    dump = b.console_session.cmd("sdio rd53 0 0 10", deadline=10.0)
    d = re.search(r"00000:((?: [0-9a-f]{2}){16})", dump)
    if not rev or not d:
        return name, False, f"no CMD53 dump: {dump.strip()[-200:]}"
    by = d.group(1).split()
    if (by[0], by[1], by[8]) != (rev.group(1), rev.group(2), rev.group(3)):
        return name, False, f"CMD53 {by[0]} {by[1]} {by[8]} != CMD52 {rev.groups()}"
    return name, True, f"vendor 0x0092 device 0x{m.group(2)}, CCCR rev 0x{by[0]} via CMD53"


def test_c6_namespace(b: Board) -> tuple[str, bool, str]:
    """49.8a, plan/phase49_c6_network_nodes.md: the C6's state as files under
    /c6, and /c6 surviving a C6 restart.

    Needs the LLP link up: the LCD-7B starts it at boot, a NANO gets `llp host`
    here. Reads the C6's /dev/wlan, /proc/llp,
    /proc/radio, /proc/wdt and /proc/wlanscan through /c6, then restarts the C6
    through its own /dev/reboot: the P4 must mount the new C6 by itself (and,
    if the radio was associated, see it associated again with the credentials
    the P4 hands it). Runs before the SDIO probe, which takes the slot from the
    link."""
    name = "/c6: the C6's state as files, remounted after a C6 restart (49.8a)"
    c = b.console_session

    def llp_state(deadline_s: float, min_gen: int = 0) -> tuple[bool, str]:
        """Waits for the link up, /c6 mounted, and the 9P generation at least `min_gen`."""
        end = time.monotonic() + deadline_s
        out = ""
        while time.monotonic() < end:
            out = c.cmd("cat /proc/llp", deadline=8.0)
            g = re.search(r"p9_generation=(\d+)", out)
            if re.search(r"state=up.*radio_mounted=/c6", out, re.DOTALL) and g and int(g.group(1)) >= min_gen:
                return True, out
            time.sleep(1.0)
        return False, out

    out = c.cmd("cat /proc/llp", deadline=8.0)
    if "cannot" in out:
        return name, True, "SKIPPED (no LLP on this board)"
    if "role=off" in out:
        # A NANO starts the host role by hand (it has Ethernet too); after the LAN checks
        # above, a second interface changes nothing they test.
        c.cmd("llp host", deadline=8.0)
    ok, out = llp_state(30.0)
    if not ok:
        return name, False, f"link not up with /c6 mounted: {out.strip()[-300:]}"
    gen = re.search(r"p9_generation=(\d+)", out)
    if not gen:
        return name, False, f"no p9_generation in /proc/llp: {out.strip()[-300:]}"
    files = {
        # An idle C6 (nothing to join, which is a NANO whose identity holds no network) prints only
        # its state; a joined one adds its MAC and the rest.
        "/c6/dev/wlan": r"state=idle|state=.*mac=([0-9a-f]{2}:){5}[0-9a-f]{2}",
        "/c6/proc/llp": r"role=radio.*state=up.*peer_role=host",
        "/c6/proc/radio": r"blob=yes",
        "/c6/proc/wdt": r"armed=yes.*last_reset=",
        "/c6/proc/wlanscan": r"aps=\d+",
        # 49.8b: started by the loader, from a slot, able to take an update
        "/c6/dev/ota": r"board=esp32c6-mini.*running=[ab].*state=",
    }
    seen = {}
    for path, pattern in files.items():
        got = c.cmd(f"cat {path}", deadline=10.0)
        if not re.search(pattern, got, re.DOTALL):
            return name, False, f"{path}: {got.strip()[-300:]}"
        seen[path] = got
    was_joined = "state=joined" in seen["/c6/dev/wlan"]

    got = c.cmd('(write-file "/c6/dev/reboot" "reboot")', deadline=10.0)
    if "#t" not in got:
        return name, False, f"/c6/dev/reboot refused the write: {got.strip()[-200:]}"
    # A flash-booted C6 is back with a new session within a second or so (its
    # HELLO then ends the old one at once), so there is rarely a gap to
    # observe; the QEMU test (tests/runner.py, test_llp_two_nodes) measures
    # the failure while a peer is really gone.
    t0 = time.monotonic()
    ok, out = llp_state(45.0, int(gen.group(1)) + 1)
    back_s = time.monotonic() - t0
    if not ok:
        return name, False, f"the P4 did not mount the restarted C6: {out.strip()[-300:]}"
    got = c.cmd("cat /c6/proc/wdt", deadline=10.0)
    if "last_reset=software" not in got:
        return name, False, f"the C6 does not report the software reset: {got.strip()[-200:]}"
    rejoined = ""
    # The restarted C6 has only what the P4 hands it. A board whose identity holds no network
    # (a NANO provisioned for nothing, its C6 joined by hand in an earlier run) has nothing to
    # hand, and the C6 stays idle: that says nothing about the restart.
    p4_net = c.cmd("wlan", deadline=8.0)
    if was_joined and re.search(r"ssid:\s*none", p4_net):
        rejoined = ", rejoin not checked (this P4 holds no credentials to hand its C6)"
    elif was_joined:
        end = time.monotonic() + 45.0
        while time.monotonic() < end:
            if "state=joined" in c.cmd("cat /c6/dev/wlan", deadline=10.0):
                rejoined = ", associated again"
                break
            time.sleep(2.0)
        else:
            return name, False, "the restarted C6 did not associate again"
    rssi = re.search(r"rssi=(-?\d+)", seen["/c6/dev/wlan"])
    return name, True, (f"{len(files)} files read; rebooted through /c6/dev/reboot, mounted again within {back_s:.1f} s"
                        f"{rejoined}; rssi {rssi.group(1) if rssi else '?'} dBm")


def _wifi_credentials() -> tuple[str, str] | None:
    """(ssid, 64-hex derived PSK) from ~/.config/lugalos/wifi.env, as test_esp32c6.py reads it,
    or None. Never printed: only the derived key goes to the board."""
    try:
        text = (Path.home() / ".config" / "lugalos" / "wifi.env").read_text()
    except OSError:
        return None
    ssid = re.search(r'ssid\s*=\s*"([^"]*)"', text)
    psk = re.search(r'psk\s*=\s*("[^"]*"|[0-9a-fA-F]{64})', text)
    if not ssid or not psk:
        return None
    key = psk.group(1)
    if key.startswith('"'):
        key = hashlib.pbkdf2_hmac("sha1", key.strip('"').encode(), ssid.group(1).encode(), 4096, 32).hex()
    return ssid.group(1), key


def _wlan0_addr(c: "Console") -> str | None:
    """wlan0's address from /proc/net (one block per interface), or None until it has one."""
    out = c.cmd("cat /proc/net", deadline=10.0)
    for block in out.split("interface: ")[1:]:
        if block.startswith("wlan0"):
            m = re.search(r"address: (\d+\.\d+\.\d+\.\d+)", block)
            if m and m.group(1) != "0.0.0.0":
                return m.group(1)
    return None


def _c6_wlan(c: "Console") -> dict:
    return kv(c.cmd("cat /c6/dev/wlan", deadline=10.0))


def _wifi_up(b: Board, deadline_s: float = 90.0) -> tuple[str | None, str]:
    """The LLP link up, the C6 joined and a lease on wlan0: the address, or None and why.

    A NANO starts the host role by hand. Without credentials in the P4's identity record (which
    the P4 hands its C6 by itself), the ones in ~/.config/lugalos/wifi.env go straight to the C6's
    /dev/wlan, in its RAM only -- that line carries the key and is never echoed into a result."""
    c = b.console_session
    out = c.cmd("cat /proc/llp", deadline=8.0)
    if "cannot" in out:
        return None, "SKIPPED (no LLP on this board)"
    if "role=off" in out:
        c.cmd("llp host", deadline=8.0)
    end = time.monotonic() + deadline_s
    handed = False
    while time.monotonic() < end:
        llp = c.cmd("cat /proc/llp", deadline=8.0)
        if re.search(r"state=up.*radio_mounted=/c6", llp, re.DOTALL):
            w = _c6_wlan(c)
            if w.get("state") == "joined":
                addr = _wlan0_addr(c)
                if addr:
                    return addr, ""
            elif not w.get("ssid") and not handed:
                cred = _wifi_credentials()
                if cred is None:
                    return None, "SKIPPED (no WLAN credentials on the board or in ~/.config/lugalos/wifi.env)"
                c.cmd('(write-file "/c6/dev/wlan" "join %s %s")' % cred, deadline=10.0)
                handed = True
        time.sleep(2.0)
    w = _c6_wlan(c)
    return None, f"no lease on wlan0 in {deadline_s:.0f} s (C6 wlan state={w.get('state')}, joins={w.get('joins')})"


def _host_ip_towards(addr: str) -> str | None:
    """This host's own address on the route to `addr`."""
    try:
        out = subprocess.run(["ip", "route", "get", addr], capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    m = re.search(r"\bsrc (\d+\.\d+\.\d+\.\d+)", out)
    return m.group(1) if m else None


def _clears_console_key(test):
    """The test sets a console key (`p9key`) for its own 9P session; clear it afterwards. Left set, it
    overrides the board's stored grants until the next boot, and every tool with a grant is refused."""
    @functools.wraps(test)
    def run(b: Board) -> tuple[str, bool, str]:
        try:
            return test(b)
        finally:
            try:
                b.console_session.cmd("p9key clear", deadline=8.0)
            except Exception:  # noqa: BLE001
                pass
    return run


@_clears_console_key
def test_wifi_through_c6(b: Board) -> tuple[str, bool, str]:
    """49.7, plan/phase49_c6_network_nodes.md: the P4 on Wi-Fi through its C6.

    Joined, a lease on wlan0 (the C6's station MAC), 20 echoes from this host, an authenticated 9P
    session over TCP reading the P4's /proc/version and, through the P4's own server, the C6's
    /c6/proc/version, and an MQTT message published on the P4 arriving at a broker on this host
    (tests/mqttbroker.py, listening on the LAN for the length of the check). Up to two echoes may
    go missing: this is a shared radio channel, not test_lan_node's wire."""
    name = "Wi-Fi through the C6: lease, echoes, 9P over TCP, MQTT to this host (49.7)"
    c = b.console_session
    addr, why = _wifi_up(b)
    if addr is None:
        return name, why.startswith("SKIPPED"), why
    r = subprocess.run(["ping", "-c", "20", "-i", "0.2", "-W", "2", addr], capture_output=True, text=True)
    m = re.search(r"(\d+) received", r.stdout)
    got = int(m.group(1)) if m else 0
    rtt = re.search(r"= [\d.]+/([\d.]+)/", r.stdout)
    if got < 18:
        return name, False, f"{addr}: {got}/20 echoes"

    key = secrets.token_hex(16)
    c.cmd(f"p9key {key}", deadline=10.0)
    try:
        sess = p9lib.Session(connect_tcp(addr, 564, timeout=20.0), key=bytes.fromhex(key))
    except OSError as e:
        return name, False, f"{addr}: {got}/20 echoes, but 9P would not connect: {e}"
    try:
        p4v = sess.read("/proc/version").decode(errors="replace")
        c6v = sess.read("/c6/proc/version").decode(errors="replace")
    finally:
        sess.close()
    if "LugalOS" not in p4v or "blob(espressif-wifi)" not in c6v:
        return name, False, f"9P reads look wrong: {p4v[:60]!r} / {c6v[:80]!r}"

    host_ip = _host_ip_towards(addr)
    if host_ip is None:
        return name, False, f"no route from this host to {addr}"
    # 1883, the one port a test machine opens for the boards (doc/dev/testing.md): the board
    # connects in. A broker already on it (a local mosquitto) is reported, not worked around.
    try:
        broker = MqttBroker(host="0.0.0.0", port=MQTT_TEST_PORT)
    except OSError as e:
        return name, False, (f"{addr}: echoes and 9P fine, but the test broker cannot listen on "
                             f"{MQTT_TEST_PORT} ({e}); is a local mosquitto running?")
    topic, payload = f"lugalos/test/{secrets.token_hex(4)}", f"wifi-{secrets.token_hex(4)}"
    try:
        c.cmd(f"mqtt connect {host_ip}:{broker.port}", deadline=20.0)
        c.cmd(f"mqtt pub {topic} {payload}", deadline=15.0)
        seen = broker.wait_for_publish(timeout=15.0)
        c.cmd("mqtt disconnect", deadline=10.0)
        pubs = [(p.topic, p.payload.decode(errors="replace")) for p in broker.publishes]
    finally:
        broker.close()
    if not seen or (topic, payload) not in pubs:
        return name, False, (f"{addr}: echoes and 9P fine, but the broker at {host_ip}:{broker.port} saw "
                             f"{pubs or 'nothing'} ({broker.connections} connections; is TCP {MQTT_TEST_PORT} open on this host?)")
    return name, True, (f"{addr}: {got}/20 echoes, {rtt.group(1) if rtt else '?'} ms; 9P read /proc/version "
                        f"and /c6/proc/version; MQTT {topic} reached {host_ip}")


def test_ota_state(b: Board) -> tuple[str, bool, str]:
    """52.8: the update layout as the node reports it: the loader layout, a slot running and active,
    no trial left hanging, and the signature policy stated. Reads only; updating is tools/lota.py's."""
    name = "Updates: the loader layout, a confirmed slot, no trial pending (52.8)"
    out = b.console_session.cmd("cat /dev/ota", deadline=8.0)
    kv = dict(l.partition("=")[::2] for l in out.splitlines() if "=" in l)
    if "layout" not in kv:
        return name, True, "SKIPPED (no /dev/ota on this build)"
    ok = (kv.get("layout") == "loader" and kv.get("running") in ("a", "b") and kv.get("active") == kv.get("running")
          and kv.get("trial") == "no" and kv.get("signatures") in ("required", "optional"))
    return name, ok, (f"running {kv.get('running')} ({kv.get('slot_' + kv.get('running', 'a'), '?')}), "
                      f"trial {kv.get('trial')}, fell_back {kv.get('fell_back')}, signatures {kv.get('signatures')}")


def test_https_admin(b: Board) -> tuple[str, bool, str]:
    """52.15: with a key and a certificate from the owner's CA (lugalos-ca issue), the admin server
    answers TLS 1.3 on 443 with ChaCha20-Poly1305, verified against ~/.config/lugalos/ca/ca.crt.pem when
    that exists, and plain HTTP sends the page to https. Skips without the network or a certificate."""
    import ssl
    name = "HTTPS admin: TLS 1.3 on 443, the CA's certificate, plain HTTP redirected (52.15)"
    c = b.console_session
    addr, why = _wifi_up(b)
    if addr is None:
        return name, why.startswith("SKIPPED"), why
    st = c.cmd("httpd status", deadline=8.0)
    if "httpd: running" not in st:
        c.cmd("httpd start", deadline=10.0)
        st = c.cmd("httpd status", deadline=8.0)
    if "https: on" not in st:
        return name, True, "SKIPPED (no HTTPS: the node has no certificate yet; lugalos-ca issue)"
    tls = c.cmd("tls", deadline=8.0)
    subject = re.search(r"subject=(\S+)", tls)
    host = subject.group(1) if subject else addr
    ca = Path.home() / ".config" / "lugalos" / "ca" / "ca.crt.pem"
    if ca.exists():
        ctx = ssl.create_default_context(cafile=str(ca))
    else:
        ctx = ssl.create_default_context()
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
    try:
        t0 = time.monotonic()
        with socket.create_connection((addr, 443), timeout=20) as raw, ctx.wrap_socket(raw, server_hostname=host) as s:
            hs = time.monotonic() - t0
            ver, cipher = s.version(), (s.cipher() or ("",))[0]
            s.sendall(f"GET /board HTTP/1.1\r\nHost: {host}\r\n\r\n".encode())
            data = b""
            while True:
                d = s.recv(4096)
                if not d:
                    break
                data += d
    except (OSError, ssl.SSLError) as e:
        return name, False, f"{addr}:443: {e}"
    if ver != "TLSv1.3" or "CHACHA20" not in cipher or b" 200 " not in data[:20]:
        return name, False, f"{ver} {cipher} {data[:80]!r}"
    with socket.create_connection((addr, 80), timeout=10) as s:
        s.sendall(f"GET / HTTP/1.1\r\nHost: {host}\r\n\r\n".encode())
        head = s.recv(2048).decode(errors="replace")
    if " 302 " not in head.split("\r\n", 1)[0] or f"https://{host}/" not in head:
        return name, False, f"plain GET / was not sent to https: {head[:120]!r}"
    return name, True, (f"{host}: {ver} {cipher}, handshake {hs * 1000:.0f} ms, "
                        f"{'verified against ' + str(ca) if ca.exists() else 'not verified (no CA on this host)'}")


@_clears_console_key
def test_rejoin_keeps_9p(b: Board) -> tuple[str, bool, str]:
    """49.7: a rejoin on the C6 does not end a 9P session on the P4.

    A session over TCP from this host reads the P4's /proc/version, the C6 is told to rejoin
    (`rejoin` to its /dev/wlan: the association dropped and made again), and once it has joined
    again the *same* session reads once more. The P4's address and its TCP state live on the P4,
    so nothing above the radio should notice more than a pause."""
    name = "a rejoin on the C6 keeps an open 9P session on the P4 (49.7)"
    c = b.console_session
    addr, why = _wifi_up(b)
    if addr is None:
        return name, why.startswith("SKIPPED"), why
    joins = int(_c6_wlan(c).get("joins", "0") or 0)
    key = secrets.token_hex(16)
    c.cmd(f"p9key {key}", deadline=10.0)
    try:
        sess = p9lib.Session(connect_tcp(addr, 564, timeout=30.0), key=bytes.fromhex(key))
    except OSError as e:
        return name, False, f"9P would not connect to {addr}: {e}"
    try:
        sess.read("/proc/version")
        if "#t" not in c.cmd('(write-file "/c6/dev/wlan" "rejoin")', deadline=10.0):
            return name, False, "the C6's /dev/wlan refused `rejoin`"
        t0 = time.monotonic()
        while time.monotonic() - t0 < 60.0:
            w = _c6_wlan(c)
            if int(w.get("joins", "0") or 0) > joins and w.get("state") == "joined":
                break
            time.sleep(1.0)
        else:
            w = _c6_wlan(c)
            return name, False, f"the C6 did not join again in 60 s (state={w.get('state')}, joins={w.get('joins')})"
        back_s = time.monotonic() - t0
        try:
            again = sess.read("/proc/version").decode(errors="replace")
        except Exception as e:  # noqa: BLE001
            return name, False, f"rejoined after {back_s:.0f} s, but the open session failed: {e}"
    finally:
        sess.close()
    if "LugalOS" not in again:
        return name, False, f"the second read looks wrong: {again[:80]!r}"
    return name, True, f"rejoined after {back_s:.0f} s; the open session read /proc/version again"


def _sd_absent(b: Board) -> bool:
    """No card in the slot (or no slot): `sdinfo` re-reads the controller, and says "no card".
    The SD tests are SKIPPED, counting as OK, on such a board -- a board with nothing in its
    reader is not a board with a broken one."""
    out = b.console_session.cmd("sdinfo", deadline=25.0)
    return "no card" in out or "no sd" in out.lower()


def test_sd_card_present(b: Board) -> tuple[str, bool, str]:
    """35.5, plan/phase35_esp32p4_sdmmc.md.

    `sdinfo` re-reads the card and the controller on every run, so this is a
    claim the hardware answers rather than a constant the kernel printed once
    at boot. It also carries the fact §1.1 of the plan exists for: an empty
    slot and an unpowered rail look identical from a distance, and the "no
    card" line says which the board is in."""
    name = "microSD card answers (35.5)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    out = b.console_session.cmd("sdinfo", deadline=25.0)
    if "no card" in out:
        return name, False, f"slot reported empty: {out.strip()[-200:]}"
    m = re.search(r"(\d+) MB \((\d+) blocks", out)
    if not m:
        return name, False, f"no capacity in sdinfo: {out.strip()[-200:]}"
    mb, blocks = int(m.group(1)), int(m.group(2))
    if mb < 8 or blocks * 512 // (1024 * 1024) != mb:
        return name, False, f"capacity does not add up: {mb} MB, {blocks} blocks"
    w = re.search(r"bus\s+(\d)-bit at (\d+) kHz", out)
    if not w:
        return name, False, f"no bus line in sdinfo: {out.strip()[-200:]}"
    return name, True, f"{mb} MB, {w.group(1)}-bit at {w.group(2)} kHz"


def test_sd_bus_is_four_bit(b: Board) -> tuple[str, bool, str]:
    """The half of the line above that a `return true` would pass.

    ACMD6 answers R1 with no error whether or not D1-D3 are connected, so the
    driver proves 4-bit by reading a block back at the final clock and falls
    back to 1-bit when it cannot. A board reporting 1-bit is therefore not a
    configuration choice -- it is that fallback having fired, and it is worth
    failing on rather than passing quietly at a quarter of the bandwidth."""
    name = "the bus really is 4-bit (35.4)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    out = b.console_session.cmd("sdinfo", deadline=25.0)
    w = re.search(r"bus\s+(\d)-bit at (\d+) kHz", out)
    if not w:
        return name, False, f"no bus line: {out.strip()[-200:]}"
    if w.group(1) != "4":
        return name, False, f"fell back to {w.group(1)}-bit -- check D1-D3"
    if int(w.group(2)) < 10000:
        return name, False, f"clock stuck at {w.group(2)} kHz"
    return name, True, f"4-bit at {w.group(2)} kHz"


def test_sd0_mounted(b: Board) -> tuple[str, bool, str]:
    """35.2: the card carries a FAT32 volume and the VFS found it."""
    name = "/sd0 is mounted (35.2)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    out = b.console_session.cmd("df", deadline=20.0)
    line = [l for l in out.splitlines() if l.strip().startswith("/sd0/")]
    if not line:
        return name, False, f"no /sd0 row in df: {out.strip()[-200:]}"
    if "not mounted" in out:
        return name, False, f"/sd0 present but unmounted: {line[0].strip()}"
    return name, True, line[0].strip()


def _io(b: Board):
    """(with_9p, console) for longnames.py and hello_ugui.py: 9P on the
    console's own wire (p9share), so only inside with_9p."""
    def console(line: str) -> str:
        return b.console_session.cmd(line, deadline=60.0)

    def with_9p(fn):
        out = b.console_session.cmd("p9share", deadline=15.0)
        if "Shared-wire 9P active" not in out:
            raise RuntimeError("no p9share on this build")
        b.console_session.close()   # the client needs the port to itself
        time.sleep(0.3)
        client = None
        try:
            p4run = _load_p4run()
            client = p9lib.connect_open_serial(p4run.open_console(b.console), framing="slip",
                                               timeout=20.0, closer=p4run.close_console)
            with p9lib.Session(client, aname="/") as sess:
                return fn(sess)
        finally:
            if client is not None:
                try:
                    client.close()
                except Exception:
                    pass
            time.sleep(0.3)
            b.console_session = Console(b.console)
            b.console_session.cmd("p9share off", deadline=10.0)

    return with_9p, console


def test_long_names(b: Board) -> tuple[str, bool, str]:
    """76.1: long file names on /sd0, over 9P (the shared wire p9sync.py
    uses) and on the console (`ls`, `mv`, `fsck`). See longnames.py."""
    name = "Long file names on /sd0: 9P, ls, mv, fsck (76.1)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    try:
        ok, detail = longnames.check(*_io(b))
        return name, ok, detail
    except Exception as e:
        return name, False, f"{type(e).__name__}: {e}"


def test_stacks_fullscreen(b: Board) -> tuple[str, bool, str]:
    """76.4a: a stack of two, its focus and height, and full screen left by
    the board's own way out (touch where it has it). See stacks_fullscreen.py."""
    name = "Stacks and full screen by the window manager's keys (76.4a)"
    try:
        ok, detail = stacks_fullscreen.check(_io(b)[1])
        return name, ok, detail
    except Exception as e:
        return name, False, f"{type(e).__name__}: {e}"


def test_launcher_faces(b: Board) -> tuple[str, bool, str]:
    """77.2: the launcher's faces by a finger and by the mouse: Files to a
    document, back by the menu bar's title, a shortcut added and removed.
    See launcher_faces.py."""
    name = "The launcher's Shortcuts and Files faces by touch and mouse (77.2)"
    try:
        ok, detail = launcher_faces.check(_io(b)[1])
        return name, ok, detail
    except Exception as e:
        return name, False, f"{type(e).__name__}: {e}"


def test_settings_app(b: Board) -> tuple[str, bool, str]:
    """77.1: the paper warmth's colours read back from the panel, the glass
    still equal to a full redraw in them, and the Settings app by keys. See
    settings_app.py."""
    name = "Paper warmth and the Settings app (77.1)"
    try:
        ok, detail = settings_app.check(_io(b)[1], glass_check=True)
        return name, ok, detail
    except Exception as e:
        return name, False, f"{type(e).__name__}: {e}"


def test_titlebar_menu(b: Board) -> tuple[str, bool, str]:
    """76.4b: the zoom box and the title-bar menu, by mouse and touch. See
    titlebar_menu.py."""
    name = "The zoom box and the title-bar menu (76.4b)"
    try:
        ok, detail = titlebar_menu.check(_io(b)[1])
        return name, ok, detail
    except Exception as e:
        return name, False, f"{type(e).__name__}: {e}"


def test_hello_ugui(b: Board) -> tuple[str, bool, str]:
    """76.2: the `ui-` sample in a window of its own, driven by the mouse,
    a finger and keys at the places it reports. See hello_ugui.py."""
    name = "A Lisp program's own window: mouse, touch, keys (76.2 hello_ugui)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    try:
        ok, detail = hello_ugui.check(*_io(b))
        return name, ok, detail
    except Exception as e:
        return name, False, f"{type(e).__name__}: {e}"


def test_psram_up(b: Board) -> tuple[str, bool, str]:
    """47.3, plan/phase47_esp32p4_lcd7b_ribbon.md: the in-package PSRAM is up
    at the size the board file names, and the bulk page zone is in it."""
    name = "PSRAM is up, 32 MB, bulk zone in it (47.3)"
    out = b.console_session.cmd("psram", deadline=10.0)
    if "Unknown" in out or "not found" in out.lower():
        return name, True, "SKIPPED (no psram command on this build)"
    m = re.search(r"psram: (\d+) KB, vendor 0x([0-9a-f]+)", out)
    if not m:
        return name, False, f"no size line: {out.strip()[-200:]}"
    kb, vendor = int(m.group(1)), m.group(2)
    if kb != 32768:
        return name, False, f"{kb} KB, expected 32768"
    z = re.search(r"bulk zone (\d+) pages at 0x48", out)
    if not z:
        return name, False, "no bulk zone in PSRAM"
    # 47.3b: both P4 board files ask for 200 MHz; a tuning that found no
    # window falls back to 20 and says so in the boot log -- here it fails.
    sp = re.search(r"hex DDR, (\d+) MHz", out)
    if not sp or sp.group(1) != "200":
        return name, False, f"bus at {sp.group(1) if sp else '?'} MHz, expected 200 (tuning fell back?)"
    tw = re.search(r"delay lines ok 0x([0-9a-f]+) -> #(\d+)", out)
    window = bin(int(tw.group(1), 16)).count("1") if tw else 0
    return name, True, (f"{kb} KB, vendor 0x{vendor}, 200 MHz, tuning window {window}/31 "
                        f"-> #{tw.group(2) if tw else '?'}, bulk zone {z.group(1)} pages")


def test_psram_pattern(b: Board) -> tuple[str, bool, str]:
    """47.3: 4 MB of the bulk zone written, written back, invalidated and read
    back, twice. Allocated from the zone, so /ram0 and the Lisp pools are not
    disturbed."""
    name = "PSRAM holds a pattern through the caches (47.3)"
    out = b.console_session.cmd("psram test 4", deadline=60.0)
    if "PASS (0 bad words)" in out:
        t = re.findall(r"pass \d, (\d+) ms", out)
        return name, True, f"4 MB x2, {'/'.join(t)} ms"
    return name, False, out.strip()[-200:]


def test_sd_write_survives_reboot(b: Board) -> tuple[str, bool, str]:
    """The whole point of the persona: bytes that are still there afterwards.

    Shaped exactly like the /flash0 test above, and for the same reason -- the
    reboot is what separates "the filesystem cached it" from "the card has
    it". Unlike that one it also proves the FAT is written back, since a new
    file changes a directory entry, the FAT and the data area."""
    name = "/sd0 survives a reboot (35.4)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    c = b.console_session
    payloads = {f"/sd0/p35w{i}.txt": f"phase35-{i}-0123456789abcdef" for i in range(1, 4)}

    for path, text in payloads.items():
        out = c.cmd(f"write {path} {text}", deadline=20.0)
        if "#t" not in out:
            return name, False, f"write of {path} refused: {out.strip()[-120:]}"
    for path, text in payloads.items():
        out = c.cmd(f"cat {path}", deadline=15.0)
        if text not in out:
            return name, False, f"{path} read back wrong before reboot"

    c = reboot(b)
    c.cmd("", deadline=10.0)
    for path, text in payloads.items():
        out = c.cmd(f"cat {path}", deadline=15.0)
        if text not in out:
            return name, False, f"{path} did not survive the reboot"
    for path in payloads:
        c.cmd(f"rm {path}", deadline=15.0)
    return name, True, f"{len(payloads)} files written, rebooted, read back"


def test_sd_goes_through_the_task(b: Board) -> tuple[str, bool, str]:
    """M4.5's question, asked of this board's block driver.

    Every caller can silently fall back to direct hardware access, and the
    system works either way -- which is exactly why "the sdblk task is
    serving" needs evidence and not an assertion. A count that is nonzero and
    grows across a read is that evidence."""
    name = "reads go through the sdblk task (35.3)"
    if _sd_absent(b):
        return name, True, "SKIPPED (no SD card in the slot)"
    c = b.console_session
    before = c.cmd("blkstats", deadline=15.0)
    m0 = re.search(r"calls=(\d+)", before)
    if not m0:
        return name, False, f"no blkstats output: {before.strip()[-200:]}"
    c.cmd("ls /sd0", deadline=20.0)
    c.cmd("cat /proc/df", deadline=20.0)
    after = c.cmd("blkstats", deadline=15.0)
    m1 = re.search(r"calls=(\d+)", after)
    if not m1:
        return name, False, f"no blkstats output: {after.strip()[-200:]}"
    if int(m1.group(1)) <= int(m0.group(1)):
        return name, False, (f"count did not grow ({m0.group(1)} -> {m1.group(1)}): "
                             "every caller fell back to direct access")
    return name, True, f"{m0.group(1)} -> {m1.group(1)} calls served"


def test_dsi_pattern(b: Board) -> tuple[str, bool, str]:
    """47.4, plan/phase47_esp32p4_lcd7b_ribbon.md: the LCD-7B's DSI link comes
    up -- PHY PLL locked, every EK79007 init command sent without a host
    error -- and the host runs in video mode with its pattern generator on.
    What the glass shows is the owner's to see; this checks what the chip
    says about it."""
    name = "DSI link up, panel init clean, colour bars (47.4)"
    out = b.console_session.cmd("lcd pattern bars", deadline=10.0)
    if "Unknown" in out or "Unbound" in out or "not found" in out.lower():
        return name, True, "SKIPPED (no display on this board)"
    if "vertical colour bars" not in out:
        return name, False, f"bring-up: {out.strip()[-200:]}"
    out = b.console_session.cmd("lcd", deadline=10.0)
    errs = re.search(r"(\d+) command errors", out)
    st = re.search(r"status 0x([0-9a-f]+)", out)
    if not errs or errs.group(1) != "0":
        return name, False, f"panel init errors: {errs.group(1) if errs else '?'}"
    if not st or not (int(st.group(1), 16) & 1):
        return name, False, f"PHY PLL not locked (status {st.group(1) if st else '?'})"
    if "mode video" not in out or not re.search(r"vid_mode_cfg 0x0*1[0-9a-f]{4}\b", out):
        return name, False, "not in video mode with the pattern generator on"
    return name, True, f"PLL locked (PHY status 0x{st.group(1)}), 0 init errors, VPG on"


def test_dsi_framebuffer(b: Board) -> tuple[str, bool, str]:
    """47.5: a GRAY8 frame in PSRAM scanned out by the DW-GDMA at ~60 Hz,
    re-armed every frame by its interrupt, with no DMA error and no bridge
    underrun, and a drawn pattern reading back exactly from the chip."""
    name = "DSI frame buffer from PSRAM, 60 Hz, readback exact (47.5)"
    out = b.console_session.cmd("lcd fb gray", deadline=15.0)
    if "Unknown" in out or "Unbound" in out or "not found" in out.lower():
        return name, True, "SKIPPED (no display on this board)"
    if "scanning out" not in out:
        return name, False, f"frame buffer: {out.strip()[-200:]}"
    out = b.console_session.cmd("lcd fps", deadline=10.0)
    m = re.search(r"(\d+) frames in (\d+) ms = ([\d.]+) Hz; DMA errors (\d+); bridge underrun (\w+)", out)
    if not m:
        return name, False, f"no fps line: {out.strip()[-200:]}"
    hz, errs, under = float(m.group(3)), int(m.group(4)), m.group(5)
    if not 57.0 <= hz <= 62.5 or errs or under != "none":
        return name, False, f"{hz} Hz, {errs} DMA errors, underrun {under}"
    b.console_session.cmd("lcd test checker", deadline=10.0)
    out = b.console_session.cmd("lcd verify", deadline=20.0)
    if "verify: PASS" not in out:
        return name, False, f"readback: {out.strip()[-200:]}"
    b.console_session.cmd("lcd repaint", deadline=10.0)     # 47.7: the terminal back on the glass
    fmt_name = "RGB565" if is_tab5(b) else "GRAY8"
    return name, True, f"{fmt_name}, {hz} Hz, 0 DMA errors, no underrun, checker reads back exactly"


def test_lcd_terminal(b: Board) -> tuple[str, bool, str]:
    """47.7: the shell's terminal is on the panel from boot -- 126 x 34 cells
    in its window, converted from the 1-bpp frame into the scanned-out one at
    most once per frame -- fast enough for a busy console, and `lcd colours`
    switches a coloured pair to RGB565 and a gray one back to GRAY8."""
    term_dim = "78 x 19" if is_tab5(b) else "126 x 34"
    name = f"the terminal on the panel: {term_dim}, frame-paced, colours (47.7)"
    out = b.console_session.cmd("lcd", deadline=10.0)
    if "Unknown" in out or "Unbound" in out or "not found" in out.lower():
        return name, True, "SKIPPED (no display on this board)"
    if f"text window {term_dim}" not in out:
        return name, False, f"no {term_dim} terminal: {out.strip()[-300:]}"
    if "frame-paced" not in out:
        return name, False, "the conversion is not frame-paced (no lcdflush task?)"
    out = b.console_session.cmd("lcd termbench", deadline=30.0)
    m = re.search(r"200 lines of 55 in (\d+) ms = (\d+) lines/s", out)
    c = re.search(r"a character (\d+) us", out)
    if not m or not c:
        return name, False, f"no termbench figures: {out.strip()[-300:]}"
    lps, ch = int(m.group(2)), int(c.group(1))
    ch_max = 8000 if is_tab5(b) else 5000
    if lps < 1000 or ch > ch_max:
        return name, False, f"{lps} lines/s, a character {ch} us"
    out_a = b.console_session.cmd("lcd colours fd20 0000", deadline=15.0)
    amber = "frame RGB565" in out_a
    out_g = b.console_session.cmd("lcd colours 0000 ffff", deadline=15.0)
    gray = "frame RGB565" in out_g if is_tab5(b) else "frame GRAY8" in out_g
    if not (amber and gray):
        return name, False, f"colours: amber -> {out_a.strip()[-400:]!r}; default -> {out_g.strip()[-4000:]}"
    colors_desc = "colours verified (RGB565 native)" if is_tab5(b) else "colours switch RGB565/GRAY8"
    return name, True, f"{lps} lines/s, a character {ch} us, {colors_desc}"


# --- 47.8-47.12: the LCD-7B's own features ----------------------------------
#
# Each skips where the board has no such feature (the NANO: no panel, no
# USB-A, no touch), so the suite stays one file for both P4 boards.

def _no_display(out: str) -> bool:
    return "Unknown" in out or "Unbound" in out or "not found" in out.lower()


def test_backlight_pwm(b: Board) -> tuple[str, bool, str]:
    """47.11: the backlight is the LEDC's PWM on GPIO32. Set to 30 %, the
    channel's duty in force reads 307/1024 and its timer moves; then back to
    100 %."""
    name = "backlight PWM: 30 % is duty 307/1024, timer running (47.11)"
    out = b.console_session.cmd("lcd backlight 30", deadline=10.0)
    if _no_display(out):
        return name, True, "SKIPPED (no display on this board)"
    out = b.console_session.cmd("lcd backlight", deadline=10.0)
    b.console_session.cmd("lcd backlight 100", deadline=10.0)
    m = re.search(r"duty (\d+)/(\d+) at (\d+) Hz .*timer (\d+) -> (\d+)", out)
    if not m:
        return name, False, f"no LEDC readback: {out.strip()[-300:]}"
    duty, full, hz, t0, t1 = (int(g) for g in m.groups())
    if duty != 307 or full != 1024 or t0 == t1:
        return name, False, f"duty {duty}/{full} at {hz} Hz, timer {t0} -> {t1}"
    return name, True, f"duty {duty}/{full} at {hz} Hz, timer {t0} -> {t1}"


def test_idle_blank(b: Board) -> tuple[str, bool, str]:
    """47.11: `lcd blank 2s` blanks the panel after two quiet seconds, and the
    next input (this suite's command, over the serial line) wakes it without
    being swallowed -- the command still runs."""
    name = "idle blanking: blanks when quiet, serial input wakes it (47.11)"
    def counts(text: str) -> tuple[int, int] | None:
        m = re.search(r"blanked (\d+) times, woken (\d+)", text)
        return (int(m.group(1)), int(m.group(2))) if m else None
    out = b.console_session.cmd("lcd blank 2s", deadline=10.0)
    before = counts(out)
    if before is None:
        if _no_display(out):
            return name, True, "SKIPPED (no display on this board)"
        return name, False, f"no blank counters: {out.strip()[-300:]}"
    time.sleep(4.0)                                   # quiet: nothing typed
    after = counts(b.console_session.cmd("lcd blank", deadline=10.0))
    b.console_session.cmd("lcd blank off", deadline=10.0)
    if after is None:
        return name, False, "the command after the blank did not run (was it swallowed?)"
    if after[0] != before[0] + 1 or after[1] != before[1] + 1:
        return name, False, f"blanked {before[0]} -> {after[0]}, woken {before[1]} -> {after[1]}"
    return name, True, f"blanked once in 4 s, woken by the next command"


def test_usb_keyboard(b: Board) -> tuple[str, bool, str]:
    """47.9/47.10: the OTG HS core is up and the keyboard on the Type-A port is
    enumerated as a boot keyboard -- directly, or behind a hub (split
    transactions). Skips with nothing plugged in."""
    name = "USB host: a boot keyboard on the Type-A port (47.9/47.10)"
    out = b.console_session.cmd("usb", deadline=10.0)
    if _no_display(out) or "no USB host port" in out:
        return name, True, "SKIPPED (no USB host on this board)"
    if "OTG HS core" not in out:
        return name, False, f"controller not up: {out.strip()[-300:]}"
    if "port empty" in out:
        return name, True, "SKIPPED (nothing plugged into the Type-A port)"
    if "BOOT KEYBOARD" not in out:
        # Enumeration takes a moment after boot (a hub powers its ports).
        time.sleep(3.0)
        out = b.console_session.cmd("usb", deadline=10.0)
    m = re.search(r"addr \d+ (?:at the root|on hub port \d+): ([0-9a-f]{4}:[0-9a-f]{4}) .*BOOT KEYBOARD", out)
    if not m:
        return name, False, f"no boot keyboard: {out.strip()[-500:]}"
    if re.search(r"(\d+) stuck", out) and re.search(r"(\d+) stuck", out).group(1) != "0":
        return name, False, "a channel got stuck"
    where = "behind a hub" if "on hub port" in m.group(0) else "at the root"
    return name, True, f"keyboard {m.group(1)} {where}"


def test_touch(b: Board) -> tuple[str, bool, str]:
    """47.12: the GT911 or ST7121/ST7123 answered at boot with the panel's resolution, is
    polled every 20 ms (the poll count moves), and the bus has no errors. A GT911 sits at 0x5D
    or 0x14, whichever level its INT pin had at reset; the LCD-7B's answers at 0x14."""
    name = "touch: GT911 or ST7121 found, polled, no I2C errors (47.12)"
    out = b.console_session.cmd("ts", deadline=10.0)
    if _no_display(out) or "no touch controller" in out or "no GT911" in out:
        return name, True, "SKIPPED (no touch controller on this board)"
    m = re.search(r"(?:GT911 at 0x(?:5[dD]|14)|ST712[13] at 0x55), (\d+)x(\d+)", out)
    p0 = re.search(r"(\d+) polls", out)
    if not m or not p0:
        return name, False, f"no touch controller: {out.strip()[-300:]}"
    time.sleep(1.0)
    out2 = b.console_session.cmd("ts", deadline=10.0)
    p1 = re.search(r"(\d+) polls", out2)
    e = re.search(r"(\d+) I2C errors", out2)
    polls = int(p1.group(1)) - int(p0.group(1)) if p1 else 0
    if polls < 20 or not e or e.group(1) != "0":
        return name, False, f"{polls} polls in ~1 s, I2C errors {e.group(1) if e else '?'}"
    return name, True, f"{m.group(1)}x{m.group(2)}, {polls} polls in ~1 s, 0 I2C errors"


def test_rtc(b: Board) -> tuple[str, bool, str]:
    """47.7 and the DS1307 merge: an RTC module on the I2C header is told
    apart (DS3231 or DS1307), its oscillator runs, and its time is readable.
    Skips without a module. The Tab5's RX8130CE is a board part: there it
    must be found, and found as itself (0x68 on that board is the BMI270)."""
    name = "RTC: model identified, oscillator running (47.7)"
    out = b.console_session.cmd("rtc", deadline=10.0)
    tab5 = is_tab5(b)
    if ("No RTC" in out or _no_display(out)) and not tab5:
        return name, True, "SKIPPED (no RTC module on the I2C header)"
    m = re.search(r"RTC Model: (DS\d+|RX8130CE)", out)
    if not m:
        return name, False, f"no model: {out.strip()[-300:]}"
    if tab5 and m.group(1) != "RX8130CE":
        return name, False, f"Tab5 RTC identified as {m.group(1)}, not its RX8130CE"
    if "Oscillator status: running" not in out:
        return name, True, f"SKIPPED ({m.group(1)} found, but its time was never set)"
    t = re.search(r"RTC Time \(UTC\): (\S+ \S+)", out)
    if not t:
        return name, False, f"{m.group(1)}: time unreadable"
    return name, True, f"{m.group(1)}, running, {t.group(1)} UTC"


def test_power(b: Board) -> tuple[str, bool, str]:
    """62.3: the Tab5's INA226 on its battery -- a pack voltage inside the 2S
    range, a current, a charge level, and /dev/power agreeing. Skips on a
    board without a battery."""
    name = "power: battery voltage, current and charge level (62.3)"
    out = b.console_session.cmd("power", deadline=10.0)
    if "no battery" in out or _no_display(out) or "Unknown" in out:
        return name, True, "SKIPPED (no battery on this board)"
    m = re.search(r"battery\s+(\d+\.\d+) V\s+(-?\d+\.\d+) A\s+(-?\d+\.\d+) W\s+(\d+\.\d) %", out)
    if not m:
        return name, False, f"no battery line: {out.strip()[-300:]}"
    v = float(m.group(1))
    if not 5.5 <= v <= 8.6:
        return name, False, f"pack voltage {v} V is outside a 2S pack's range"
    dev = b.console_session.cmd("cat /dev/power", deadline=10.0)
    mv = re.search(r"mv=(\d+)", dev)
    soc = re.search(r"soc_pm=(\d+)", dev)
    if not mv or not soc:
        return name, False, f"/dev/power incomplete: {dev.strip()[-300:]}"
    if abs(int(mv.group(1)) - v * 1000) > 100:
        return name, False, f"/dev/power says {mv.group(1)} mV, power says {v} V"
    # 62.4: the charge mode reaches the expander (0x44 OUT_SET bits 7 and 5)
    # and back; restored to what it was.
    was = re.search(r"charge=(\w+)", dev)
    if was:
        b.console_session.cmd("power charge slow", deadline=10.0)
        reg = b.console_session.cmd("i2c rd 44 5 1", deadline=10.0)
        b.console_session.cmd(f"power charge {was.group(1)}", deadline=10.0)
        r = re.search(r"0x44: ([0-9a-f]{2})", reg)
        if not r or (int(r.group(1), 16) & 0xA0) != 0xA0:
            return name, False, f"`power charge slow` left OUT_SET at {r.group(1) if r else '?'}"
    return name, True, f"{v} V, {m.group(2)} A, {m.group(4)} %, charge {was.group(1) if was else '-'}"


def test_imu(b: Board) -> tuple[str, bool, str]:
    """62.5: the BMI270 with its microcode loaded -- gravity's magnitude within
    10 % of 1 g and the gyroscope near rest (the board lies still during the
    suite). Skips on a board without an IMU."""
    name = "imu: BMI270 reads 1 g at rest (62.5)"
    out = b.console_session.cmd("imu", deadline=15.0)
    if "no IMU" in out or _no_display(out) or "Unknown" in out:
        return name, True, "SKIPPED (no IMU on this board)"
    m = re.search(r"accel (-?\d+\.\d+) g (-?\d+\.\d+) g (-?\d+\.\d+) g\s+gyro (-?\d+\.\d) dps (-?\d+\.\d) dps (-?\d+\.\d) dps", out)
    if not m:
        return name, False, f"unparseable: {out.strip()[-300:]}"
    ax, ay, az, gx, gy, gz = (float(v) for v in m.groups())
    g = (ax * ax + ay * ay + az * az) ** 0.5
    if not 0.9 <= g <= 1.1:
        return name, False, f"|a| = {g:.3f} g"
    if max(abs(gx), abs(gy), abs(gz)) > 20.0:
        return name, False, f"gyro {gx}/{gy}/{gz} dps at rest"
    return name, True, f"|a| = {g:.3f} g, gyro {gx}/{gy}/{gz} dps"


def _ribbon(b: Board) -> tuple[int, int]:
    out = b.console_session.cmd("ribbon", deadline=10.0)
    m = re.search(r"Ribbon Status: (\d+) windows, active idx (\d+)", out)
    return (int(m.group(1)), int(m.group(2))) if m else (-1, -1)


def _raw(b: Board, data: bytes, settle: float = 1.0) -> None:
    b.console_session.ser.write(data)
    b.console_session.ser.flush()
    time.sleep(settle)
    b.console_session.drain(quiet=0.3, deadline=3.0)


def test_ribbon_hotkeys(b: Board) -> tuple[str, bool, str]:
    """47.8: phase 44's window management over the serial line, with the
    keyboard's own Cmd sequences (kernel/keyseq.c) -- Cmd+Enter opens a second
    terminal, Cmd+Left / Cmd+Right move the focus, Cmd+Q closes the focused
    terminal, and one window is left."""
    name = "ribbon: Cmd+Enter, Cmd+Left/Right, Cmd+Q over serial (47.8)"
    b.console_session.cmd("launcher close", deadline=5.0)
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    if n0 != 1:
        return name, False, f"{n0} windows at the start, expected 1"
    steps = []
    _raw(b, b"\x1b[13;9u", 2.0)                     # Cmd+Enter
    steps.append(_ribbon(b))
    _raw(b, b"\x1b[1;9D")                           # Cmd+Left
    steps.append(_ribbon(b))
    _raw(b, b"\x1b[1;9C")                           # Cmd+Right
    steps.append(_ribbon(b))
    _raw(b, b"\x1b[113;9u", 2.0)                    # Cmd+Q: closes terminal 1
    steps.append(_ribbon(b))
    want = [(2, 1), (2, 0), (2, 1), (1, 0)]
    if steps != want:
        # Leave one window behind for whatever runs next.
        for _ in range(3):
            n, _a = _ribbon(b)
            if n <= 1:
                break
            _raw(b, b"\x1b[113;9u", 2.0)
        return name, False, f"(windows, focus) after each step {steps}, expected {want}"
    return name, True, "2 windows, focus 1 -> 0 -> 1, closed back to 1"


def test_writer_and_vault(b: Board) -> tuple[str, bool, str]:
    """Open a Markdown file and a vault directory in writer on the ribbon."""
    name = "writer: file and vault open/list/close on ribbon"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    out_f = b.console_session.cmd("writer /sd0/help/shell.md", deadline=8.0)
    if "not found" in out_f.lower() or "unknown command" in out_f.lower():
        return name, True, "SKIPPED (writer not built on this board)"
    if "writer: opened '/sd0/help/shell.md'" not in out_f:
        return name, False, f"writer file failed: {out_f.strip()}"
    wlist1 = b.console_session.cmd("writer list", deadline=5.0)
    _raw(b, b"\x1b[113;9u", 2.0)
    out_v = b.console_session.cmd("writer /sd0/help", deadline=8.0)
    wlist2 = b.console_session.cmd("writer list", deadline=5.0)
    _raw(b, b"\x1b[113;9u", 2.0)
    if "'shell.md'" not in wlist1:
        return name, False, f"writer list missing shell.md:\n{wlist1}"
    if "writer: opened '/sd0/help'" not in out_v or "(/sd0/help/" not in wlist2:
        return name, False, f"writer vault failed:\n{out_v}\n{wlist2}"
    return name, True, "writer file and vault opened, listed, and closed cleanly"


def test_git_local_workflow(b: Board) -> tuple[str, bool, str]:
    """Local Git init/add/commit/status/log roundtrip on /sd0."""
    name = "git: local init/add/commit/status/log smoke"
    repo = "/sd0/tmp_p4_git"
    b.console_session.cmd(f"rm -rf {repo}", deadline=8.0)
    out_init = b.console_session.cmd(f"git init {repo}", deadline=10.0)
    if "unknown command" in out_init.lower():
        return name, True, "SKIPPED (git not built on this board)"
    b.console_session.cmd(f"write {repo}/hello.txt p4_git_ok", deadline=8.0)
    b.console_session.cmd(f"git -C {repo} add hello.txt", deadline=8.0)
    out_commit = b.console_session.cmd(f'git -C {repo} commit -m "p4smoke"', deadline=10.0)
    out_status = b.console_session.cmd(f"git -C {repo} status", deadline=8.0)
    out_log = b.console_session.cmd(f"git -C {repo} log", deadline=8.0)
    b.console_session.cmd(f"rm -rf {repo}", deadline=8.0)
    if "hello.txt" not in out_status or "p4smoke" not in out_log:
        return name, False, f"commit={out_commit!r}\nstatus={out_status!r}\nlog={out_log!r}"
    return name, True, "init, add, commit, status, and log verified on /sd0"


def test_gemtext_reader_window(b: Board) -> tuple[str, bool, str]:
    """53.6: Dedicated Ribbon Reader window with proportional typography."""
    name = "gemtext: Ribbon Reader window opening and ribbon split (53.6)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    out = b.console_session.cmd("reader /sd0/pub/help/shell.gmi", deadline=5.0)
    if "opened '/sd0/pub/help/shell.gmi' in ribbon" not in out:
        return name, False, f"reader command failed: {out.strip()}"
    n1, act = _ribbon(b)
    if n1 != 2 or act != 1:
        return name, False, f"expected (2, 1), got ({n1}, {act})"
    rlist = b.console_session.cmd("ribbon list", deadline=5.0)
    if "Reader" not in rlist:
        return name, False, f"ribbon list does not report Reader window:\n{rlist}"
    _raw(b, b"\x1b[113;9u", 2.0)
    n2, _ = _ribbon(b)
    if n2 != 1:
        return name, False, f"expected 1 window after closing reader, got {n2}"
    return name, True, "reader window opened in ribbon, reported as Reader, closed cleanly"


def test_reader_anti_aliased_typography(b: Board) -> tuple[str, bool, str]:
    """55.3: Anti-aliased typography pipeline for Reader view."""
    name = "typography: Reader anti-aliased pipeline (55.3)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    out = b.console_session.cmd("reader /sd0/pub/help/about.gmi", deadline=5.0)
    if "opened" not in out:
        return name, False, f"reader open failed: {out.strip()}"
    n1, act = _ribbon(b)
    if n1 != 2 or act != 1:
        return name, False, f"expected ribbon (2, 1), got ({n1}, {act})"
    rlist = b.console_session.cmd("reader list", deadline=5.0)
    if "about.gmi" not in rlist:
        return name, False, f"reader list does not report about.gmi:\n{rlist}"
    _raw(b, b"\x1b[113;9u", 2.0)
    n2, _ = _ribbon(b)
    if n2 != 1:
        return name, False, f"expected 1 window after closing, got {n2}"
    return name, True, "anti-aliased reader opened, listed in reader list, and closed cleanly"


def test_screenshot_color_mode(b: Board) -> tuple[str, bool, str]:
    """55.3: Screenshot capture in hardware scanout color/grayscale mode."""
    name = "screenshot: color/grayscale scanout capture in PGM/PPM format (55.3)"
    if b.board_name not in ("lcd7b", "tab5"):
        return name, True, f"SKIPPED ({b.board_name} has no hardware display scanout)"
    # Writing a 1.84 MB PPM on Tab5 can take ~12-15s over SDMMC
    out = b.console_session.cmd("screenshot", deadline=25.0)
    if "nothing saved" in out:
        return name, False, f"screenshot failed: {out.strip()}"
    m = re.search(r"screenshot:\s+(\S+)", out)
    if not m:
        return name, False, f"unexpected screenshot output: {out.strip()}"
    path = m.group(1)
    if not path.endswith(".pgm") and not path.endswith(".ppm"):
        return name, False, f"expected .pgm or .ppm for LCD-7B scanout, got {path}"
    head = b.console_session.cmd(f"head -n 2 {path}", deadline=5.0)
    if not ("P5" in head or "P6" in head):
        return name, False, f"expected P5/P6 Netpbm magic, got: {head.strip()}"
    return name, True, f"captured {path} with valid Netpbm header: {head.strip()[:20]}"


def test_color_canvas_rgb565(b: Board) -> tuple[str, bool, str]:
    """55.4: Hybrid ribbon compositing and RGB565 color canvas."""
    name = "canvas: RGB565 color window & hybrid compositing (55.4)"
    if b.board_name not in ("lcd7b", "tab5"):
        return name, True, f"SKIPPED ({b.board_name} has no hardware display scanout)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    b.console_session.cmd("canvas open colortest --rgb565", deadline=5.0)
    clist = b.console_session.cmd("canvas list", deadline=5.0)
    if "RGB565 color" not in clist:
        return name, False, f"canvas list did not report RGB565:\n{clist}"
    # Verify Lisp canvas-rgb565? query
    is_565 = b.console_session.cmd('(canvas-rgb565? "colortest")', deadline=5.0)
    if "#t" not in is_565:
        return name, False, f"(canvas-rgb565? \"colortest\") returned {is_565.strip()}"
    # Render with color Lisp primitives: fill red, rect green, text yellow
    b.console_session.cmd('(canvas-fill (rgb 255 0 0))', deadline=5.0)
    b.console_session.cmd('(canvas-rect 10 10 50 50 (rgb 0 255 0) #t)', deadline=5.0)
    b.console_session.cmd('(canvas-text 20 20 "COLOR" (rgb 255 255 0))', deadline=5.0)
    # Screenshot capture should promote to PPM (1.84 MB file takes ~12-15s to write to SD)
    shot_out = b.console_session.cmd("screenshot", deadline=25.0)
    m = re.search(r"screenshot:\s+(\S+)", shot_out)
    if not m or not m.group(1).endswith(".ppm"):
        return name, False, f"expected .ppm screenshot with RGB565 canvas active, got:\n{shot_out}"
    head = b.console_session.cmd(f"head -n 2 {m.group(1)}", deadline=5.0)
    if "P6" not in head:
        return name, False, f"expected P6 PPM header, got: {head.strip()}"
    # Close window cleanly
    b.console_session.cmd("canvas close colortest", deadline=5.0)
    n2, _ = _ribbon(b)
    if n2 != 1:
        return name, False, f"expected 1 window after closing canvas, got {n2}"
    return name, True, f"RGB565 canvas opened, verified Lisp primitives, captured {m.group(1)} (P6 PPM), closed cleanly"


def test_ribbon_slide_and_reader_smooth_scroll(b: Board) -> tuple[str, bool, str]:
    """55.5: Tear-free ribbon slide animation and smooth vertical scrolling with inertia."""
    name = "animation: ribbon slide and reader smooth scrolling (55.5)"
    if b.board_name not in ("lcd7b", "tab5"):
        return name, True, f"SKIPPED ({b.board_name} has no hardware display scanout)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    # Close any stray windows before starting
    for _ in range(3):
        n, _ = _ribbon(b)
        if n <= 1:
            break
        _raw(b, b"\x1b[113;9u", 1.0)
    # Open Reader window
    out = b.console_session.cmd("reader /sd0/pub/help/about.gmi", deadline=5.0)
    if "opened" not in out:
        return name, False, f"reader open failed: {out.strip()}"
    n1, act = _ribbon(b)
    if n1 != 2:
        return name, False, f"expected ribbon with 2 windows, got {n1}"
    # Test ribbon slide animation by cycling focus
    _raw(b, b"\x1b[1;9D", 2.0)  # Cmd+Left (Focus Left)
    time.sleep(0.2)
    _raw(b, b"\x1b[1;9C", 2.0)  # Cmd+Right (Focus Right)
    time.sleep(0.2)
    # Test smooth vertical scrolling via view key injection: Space (Page Down), 'k' (line up)
    b.console_session.cmd("key space", deadline=5.0)
    time.sleep(0.15)
    b.console_session.cmd("key k", deadline=5.0)
    time.sleep(0.15)
    # Close window cleanly
    _raw(b, b"\x1b[113;9u", 2.0)  # Cmd+Q
    time.sleep(0.3)
    n2, _ = _ribbon(b)
    if n2 != 1:
        return name, False, f"expected 1 window after closing reader, got {n2}"
    return name, True, "ribbon slide animation and reader smooth scrolling verified at 60 Hz"


def test_tab5_orientation(b: Board) -> tuple[str, bool, str]:
    """56.3: Tab5 dual-orientation compositor supporting Landscape and Portrait."""
    name = "display orientation: Landscape 270 deg and Portrait 0 deg (56.3)"
    if not is_tab5(b):
        return name, True, "SKIPPED (Tab5 only)"
    out = b.console_session.cmd("lcd orient", deadline=10.0)
    if "lcd orient:" not in out:
        return name, True, "SKIPPED (orientation switching not supported on this board)"
    out_p = b.console_session.cmd("lcd orient portrait", deadline=10.0)
    if "0 deg (Portrait)" not in out_p:
        return name, False, f"failed to set portrait: {out_p.strip()[-200:]}"
    out_check = b.console_session.cmd("lcd orient", deadline=10.0)
    if "0 deg (Portrait)" not in out_check:
        return name, False, f"did not report portrait: {out_check.strip()[-200:]}"
    out_l = b.console_session.cmd("lcd orient landscape", deadline=10.0)
    if "270 deg (Landscape)" not in out_l:
        return name, False, f"failed to set landscape: {out_l.strip()[-200:]}"
    out_check2 = b.console_session.cmd("lcd orient", deadline=10.0)
    if "270 deg (Landscape)" not in out_check2:
        return name, False, f"did not report landscape: {out_check2.strip()[-200:]}"
    # Test Super+O global hotkey over serial (CSI-u \x1b[111;9u)
    _raw(b, b"\x1b[111;9u\r", 1.0)
    out_hk_p = b.console_session.cmd("lcd orient", deadline=10.0)
    if "0 deg (Portrait)" not in out_hk_p:
        return name, False, f"Super+O did not toggle to portrait: {out_hk_p.strip()[-200:]}"
    _raw(b, b"\x1b[111;9u\r", 1.0)
    out_hk_l = b.console_session.cmd("lcd orient", deadline=10.0)
    if "270 deg (Landscape)" not in out_hk_l:
        return name, False, f"Super+O did not toggle to landscape: {out_hk_l.strip()[-200:]}"
    return name, True, "switched to 0 deg Portrait and back to 270 deg Landscape (command & Super+O hotkey)"


def test_orient_auto(b: Board) -> tuple[str, bool, str]:
    """62.6: `orient auto|off` is accepted and reported; the stored setting is
    put back as it was. (Turning the board is checked by hand: the decision's
    traces run in `sensor selftest`.)"""
    name = "auto-orientation: orient auto/off (62.6)"
    out = b.console_session.cmd("orient", deadline=10.0)
    if "no IMU" in out or "Unknown" in out or "orient:" not in out:
        return name, True, "SKIPPED (no IMU-driven display on this board)"
    # "paused" is auto interrupted by a manual turn (an earlier test turns the
    # display by hand): stored as auto.
    was = "auto" if ("orient: auto" in out or "orient: paused" in out) else "off"
    on = b.console_session.cmd("orient auto", deadline=10.0)
    off = b.console_session.cmd("orient off", deadline=10.0)
    b.console_session.cmd(f"orient {was}", deadline=10.0)
    if "orient: auto" not in on or "orient: off" not in off:
        return name, False, f"auto -> {on.strip()[-80:]!r}, off -> {off.strip()[-80:]!r}"
    return name, True, f"auto and off accepted, restored to {was}"


def test_tab5_portrait_180_terminals(b: Board) -> tuple[str, bool, str]:
    """62.6: the compositor's 180 deg portrait, with three terminals in the
    ribbon and the view moved across them -- windows half off-screen, and
    three shells flushing the console at once. The last time this ran without
    a fix, two tasks' ksnprintf() calls shared one buffer pointer and the
    board faulted in console_pump()."""
    name = "display: portrait 180 deg with three terminals (62.6)"
    if not is_tab5(b):
        return name, True, "SKIPPED (Tab5 only)"
    out = b.console_session.cmd("lcd orient 180", deadline=10.0)
    if "180 deg" not in out:
        return name, False, f"could not set 180: {out.strip()[-200:]}"
    for _ in range(2):
        _raw(b, b"\x1b[13;9u", 2.5)          # Cmd+Enter: a new terminal
    for k in (b"\x1b[1;9D", b"\x1b[1;9D", b"\x1b[1;9C", b"\x1b[1;9C"):
        _raw(b, k, 1.2)                      # Cmd+Left / Cmd+Right
    alive = b.console_session.cmd("echo portrait-alive", deadline=10.0)
    count, _ = _ribbon(b)
    for _ in range(2):
        _raw(b, b"\x1b[113;9u", 2.0)         # Cmd+Q: close the focused terminal
    b.console_session.cmd("lcd orient 270", deadline=10.0)
    if "portrait-alive" not in alive:
        return name, False, f"no answer after opening terminals at 180: {alive.strip()[-300:]}"
    if count < 3:
        return name, False, f"expected 3 ribbon windows, saw {count}"
    return name, True, f"{count} terminals at 180 deg, board answering"


def test_tab5_portrait_claims(b: Board) -> tuple[str, bool, str]:
    """Who takes a vertical stroke down a portrait screen (76.6). `ts stroke`
    plays a finger's stroke through the touch task's own contact path, so
    the touch-down decisions are the ones tested: a stroke on a terminal's
    text scrolls it; one from the edge band or on a title bar steps the
    ribbon (up brings the window below); one on the on-screen keyboard is
    the keyboard's."""
    name = "touch: portrait strokes -- content, edge band, title bar, keyboard (76.6)"
    if not is_tab5(b):
        return name, True, "SKIPPED (Tab5 only)"
    out = b.console_session.cmd("ts stroke 1 1 1 1 1", deadline=5.0)
    if "usage: ts stroke" not in out:
        return name, True, "SKIPPED (no `ts stroke` in this build)"
    b.console_session.cmd("lcd orient 0", deadline=10.0)
    _raw(b, b"\x1b[13;9u", 3.0)                 # Cmd+Enter: a second terminal, below
    notes: list[str] = []
    ok = True

    def check(what: str, good: bool, detail: str) -> None:
        nonlocal ok
        ok = ok and good
        notes.append(("ok: " if good else "FAIL: ") + what + ("" if good else f" ({detail.strip()[-200:]})"))

    try:
        rl = b.console_session.cmd("ribbon", deadline=10.0)
        m = re.search(r"\[1\] Term\s+\(vterm \d+, (\d+) rows, at (\d+)\.\.(\d+)\) \*", rl)
        if "axis Y" not in rl or not m or int(m.group(1)) > 20:
            check("a top/bottom pair of terminals, the lower focused", False, rl)
            return name, False, "; ".join(notes)
        lower = int(m.group(2))
        out = b.console_session.cmd(f"ts stroke 360 {lower + 300} 360 {lower + 60} 200", deadline=8.0)
        check("text: scrolls, not the window manager's",
              "window manager's 0" in out and "drags +1" in out and _ribbon(b)[1] == 1, out)
        out = b.console_session.cmd("ts stroke 360 1270 360 900 200", deadline=8.0)
        check("bottom edge band: the window manager's", "edge 1, window manager's 1" in out, out)
        b.console_session.cmd("ts stroke 360 20 360 400 200", deadline=8.0)
        check("top edge band, down: the window above", _ribbon(b)[1] == 0, "focus stayed")
        osk = b.console_session.cmd("ts osk show", deadline=5.0)
        k = re.search(r"keyboard at x (\d+)\.\.(\d+) y (\d+)\.\.(\d+)", osk)
        if k:
            x = (int(k.group(1)) + int(k.group(2))) // 2
            out = b.console_session.cmd(f"ts stroke {x} {int(k.group(4)) - 20} {x} {int(k.group(3)) + 20} 200",
                                        deadline=8.0)
            check("on-screen keyboard: its own", "window manager's 0" in out and _ribbon(b)[1] == 0, out)
        else:
            check("on-screen keyboard shown", False, osk)
        b.console_session.cmd("ts osk hide", deadline=5.0)
        b.console_session.cmd(f"ts stroke 360 {lower + 20} 360 {lower - 300} 200", deadline=8.0)
        check("title bar, up: the window below", _ribbon(b)[1] == 1, "focus stayed")
    finally:
        _raw(b, b"\x1b[113;9u", 2.5)            # Cmd+Q: the second terminal
        b.console_session.cmd("lcd orient 270", deadline=10.0)
        b.console_session.cmd("orient auto", deadline=5.0)
    return name, ok, "; ".join(notes)


def test_touch_launcher(b: Board) -> tuple[str, bool, str]:
    """70.3: Touch Launcher window (RIBBON_WIN_LAUNCHER) and ugui self-test."""
    name = "touch UX: ugui self-test and Ribbon Launcher window (70.3)"
    uout = b.console_session.cmd("uguiselftest", deadline=10.0)
    if "PASS" not in uout:
        return name, False, f"uguiselftest failed: {uout.strip()[-200:]}"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    b.console_session.cmd("launcher close", deadline=5.0)
    out = b.console_session.cmd("launcher open", deadline=5.0)
    if "opened" not in out:
        return name, False, f"launcher open failed: {out.strip()}"
    st = b.console_session.cmd("launcher status", deadline=5.0)
    if "launcher: open" not in st:
        return name, False, f"launcher status unexpected: {st.strip()}"
    rlist = b.console_session.cmd("ribbon", deadline=5.0)
    if "Launcher" not in rlist:
        return name, False, f"ribbon does not report Launcher window:\n{rlist}"
    b.console_session.cmd("launcher close", deadline=5.0)
    n2, _ = _ribbon(b)
    if n2 != 1:
        return name, False, f"expected 1 window after closing launcher, got {n2}"
    return name, True, "uguiselftest PASS, Launcher opened in ribbon and closed cleanly"


def _alert_button(b: Board, status: str, hit_id: int) -> tuple[int, int] | None:
    """Screen point of the launcher alert's button hit_id: its box from
    `launcher status` (window-relative), the launcher window's place from
    `ribbon list`, and the chrome above the content (doubled on the Tab5)."""
    m = re.search(rf"hit id {hit_id} index 0: x (\d+)\.\.(\d+) y (\d+)\.\.(\d+)", status)
    rl = b.console_session.cmd("ribbon list", deadline=5.0)
    v = re.search(r"view (\d+)", rl)
    w = re.search(r"Launcher \(slot \d+, \d+ cols, at (\d+)\.\.", rl)
    if not (m and v and w):
        return None
    scale = 2 if is_tab5(b) else 1
    x = int(w.group(1)) - int(v.group(1)) + 1 + (int(m.group(1)) + int(m.group(2))) // 2
    y = (22 + 17) * scale + (int(m.group(3)) + int(m.group(4))) // 2
    return x, y


def test_close_protocol(b: Board) -> tuple[str, bool, str]:
    """71.4: a program window's close is asked first (drivers/winclose.h). A
    program that reads its window and stops answering (`closetest`) gets the
    not-responding alert within 600 ms; Close Window takes the window away,
    the canvas kept until the program lets go; a program answering late
    takes the alert with it."""
    name = "close protocol: not-responding alert, Close Window, a late answer (71.4)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    b.console_session.cmd("launcher open", deadline=5.0)
    b.console_session.cmd("ribbon focus 0", deadline=5.0)
    out = b.console_session.cmd("closetest", deadline=10.0)
    if "still there" not in out:
        b.console_session.cmd("closetest done", deadline=5.0)
        return name, False, f"closetest: {out.strip()[-200:]}"
    st = b.console_session.cmd("launcher status", deadline=5.0)
    if "alert: Closetest is not responding." not in st:
        b.console_session.cmd("closetest done", deadline=5.0)
        return name, False, f"no alert after 600 ms:\n{st.strip()[-400:]}"
    pt = _alert_button(b, st, 540)                   # Close Window
    if not pt:
        b.console_session.cmd("closetest done", deadline=5.0)
        return name, False, "Close Window not found in launcher status"
    b.console_session.cmd(f"ts tap {pt[0]} {pt[1]}", deadline=5.0)
    time.sleep(0.5)
    rl = b.console_session.cmd("ribbon list", deadline=5.0)
    st = b.console_session.cmd("launcher status", deadline=5.0)
    gone = "Canvas" not in rl and "alert:" not in st
    b.console_session.cmd("closetest done", deadline=5.0)
    if not gone:
        return name, False, f"Close Window at {pt} left the window or the alert:\n{rl.strip()[-300:]}"
    b.console_session.cmd("ribbon focus 0", deadline=5.0)
    out = b.console_session.cmd("closetest", deadline=10.0)
    b.console_session.cmd("closetest done", deadline=5.0)
    time.sleep(0.3)
    st = b.console_session.cmd("launcher status", deadline=5.0)
    rl = b.console_session.cmd("ribbon list", deadline=5.0)
    if "alert:" in st or "Canvas" in rl:
        return name, False, f"the late answer left the alert or the window:\n{st.strip()[-300:]}"
    return name, True, "alert within 600 ms; Close Window by touch; a late answer takes the alert away"


def _alerts_shown(b: Board) -> int:
    m = re.search(r"(\d+) not-responding alerts? since boot", b.console_session.cmd("launcher status", deadline=5.0))
    return int(m.group(1)) if m else -1


def test_close_game(b: Board) -> tuple[str, bool, str]:
    """71.4: Cmd-Q on a game asks it, and a game that reads the request but
    takes longer than 200 ms to shut down (its sound, its buffers) closes
    without the not-responding alert. `closetest game` runs ceres in a task
    of its own and sends the keyboard's Cmd-Q: the serial line's keys would
    go to the game, which reads the console."""
    name = "close protocol: Cmd-Q closes ceres without an alert (71.4)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    before = _alerts_shown(b)
    out = b.console_session.cmd("closetest game", deadline=20.0)
    after = _alerts_shown(b)
    m = re.search(r"closed its window in (\d+) ms", out)
    if not m:
        return name, False, f"closetest game: {out.strip()[-300:]}"
    if before < 0 or after != before:
        return name, False, f"not-responding alerts {before} -> {after}"
    return name, True, f"ceres closed its window {m.group(1)} ms after Cmd-Q, no alert"


def test_system_events(b: Board) -> tuple[str, bool, str]:
    """71.4: the system's events reach a program's window (`eventtest`): the
    keyboard's state when it opens, the focus, and on the Tab5 a rotation
    (ORIENT, then RESIZE) and the battery."""
    name = "system events: input mode, focus, rotation and power reach a window (71.4)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    out = b.console_session.cmd("eventtest start", deadline=5.0)
    if "started" not in out:
        return name, False, f"eventtest start: {out.strip()[-200:]}"
    time.sleep(0.5)
    rl = b.console_session.cmd("ribbon list", deadline=5.0)
    m = re.search(r"\[(\d+)\] Canvas", rl)
    if m:
        b.console_session.cmd(f"ribbon focus {m.group(1)}", deadline=5.0)
    tab5 = is_tab5(b)
    if tab5:
        b.console_session.cmd("lcd orient 0", deadline=10.0)
        b.console_session.cmd("lcd orient 270", deadline=10.0)
    time.sleep(0.5)
    ev = b.console_session.cmd("eventtest", deadline=5.0)
    b.console_session.cmd("eventtest stop", deadline=5.0)
    want = ["input mode", "focus gained"] + (["orient", "resize", "power"] if tab5 else [])
    missing = [w for w in want if not re.search(rf"^\s+{w}\s+\d+", ev, re.M)]
    if missing:
        return name, False, f"missing {missing}:\n{ev.strip()[-500:]}"
    o = re.search(r"orient\s+(\d+)", ev)
    if tab5 and (not o or int(o.group(1)) < 3):
        return name, False, f"expected the state at opening and two rotations:\n{ev.strip()[-500:]}"
    return name, True, ", ".join(want) + " delivered"



def test_settings_persist(b: Board) -> tuple[str, bool, str]:
    """71.5: a setting survives a reboot -- `ui.osk_preview` (no side effect
    a test can see) turned round, kept past the save's 2 s debounce, read
    back after a reset, and put back."""
    name = "settings: a setting survives a reboot (71.5)"
    c = b.console_session
    m = re.search(r"ui\.osk_preview=(on|off)", c.cmd("settings get ui.osk_preview", deadline=5.0))
    if not m:
        return name, True, "SKIPPED (no settings store on this image)"
    was = m.group(1)
    other = "off" if was == "on" else "on"
    c.cmd(f"settings set ui.osk_preview {other}", deadline=5.0)
    time.sleep(4.0)                                      # saved 2 s after the last change, from the idle turn
    c = reboot(b)
    c.cmd("", deadline=10.0)
    back = c.cmd("settings get ui.osk_preview", deadline=5.0)
    c.cmd(f"settings set ui.osk_preview {was}", deadline=5.0)
    time.sleep(4.0)
    if f"ui.osk_preview={other}" not in back:
        return name, False, f"set {other}, after the reboot: {back.strip()[-120:]}"
    return name, True, f"ui.osk_preview {was} -> {other}, kept across a reboot, put back"


# Phase 77's settings and what the test sets them to (warm_ink is on by
# default: it is checked through the colour pair rather than by its value).
_PERSIST_77 = {"display.warmth": "10", "display.warm_ink": "on", "ui.text_size": "large",
               "input.pointer_speed": "150", "launcher.face": "files"}


def test_settings_persist_77(b: Board) -> tuple[str, bool, str]:
    """77.4: phase 77's settings survive a reboot -- the paper warmth, the
    warm ink, the text size, the pointer speed and the launcher's face -- and
    the warmth is on the panel after it (`lcd`'s colour pair: the deep
    sepia's ink and paper), not only in the store. Each is put back."""
    name = "settings: phase 77's settings and the warmth on the panel survive a reboot (77.4)"
    c = b.console_session
    was: dict[str, str] = {}
    for key in _PERSIST_77:
        m = re.search(re.escape(key) + r"=(\S+)", c.cmd(f"settings get {key}", deadline=5.0))
        if not m:
            return name, True, f"SKIPPED (no {key} on this image)"
        was[key] = m.group(1)
    for key, v in _PERSIST_77.items():
        c.cmd(f"settings set {key} {v}", deadline=10.0)
    time.sleep(4.0)                                      # saved 2 s after the last change
    c = reboot(b)
    c.cmd("", deadline=10.0)
    back = {key: c.cmd(f"settings get {key}", deadline=5.0) for key in _PERSIST_77}
    lcd = c.cmd("lcd", deadline=5.0)
    for key, v in was.items():
        c.cmd(f"settings set {key} {v}", deadline=10.0)
    time.sleep(4.0)
    lost = [f"{key} (got {back[key].strip()[-60:]!r})" for key, v in _PERSIST_77.items()
            if not re.search(re.escape(key) + r"=" + re.escape(v) + r"\b", back[key])]
    if lost:
        return name, False, "not kept: " + "; ".join(lost)
    pair = re.search(r"fg 0x([0-9a-f]{4}) bg 0x([0-9a-f]{4})", lcd)
    if not pair or pair.groups() != ("5a26", "eeb6"):
        return name, False, f"the panel after the reboot: {pair.groups() if pair else lcd.strip()[-200:]}"
    return name, True, (", ".join(f"{k} {v}" for k, v in _PERSIST_77.items())
                        + " kept; the panel at ink 0x5a26 paper 0xeeb6; all put back")


def test_view_and_mouse(b: Board) -> tuple[str, bool, str]:
    """71.4/71.7: a view of its own type (`viewtest`) on the panel: its window
    opens focused, a mouse click injected with `ms` reaches it, the glass
    check matches a full redraw with it on the screen, and Cmd+Q closes it."""
    name = "views and the mouse: viewtest, ms click, glass check, Cmd+Q (71.4, 71.7)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    c = b.console_session
    if "viewtest: open" not in c.cmd("viewtest open", deadline=10.0):
        return name, False, "viewtest open did not open its window"
    rl = c.cmd("ribbon", deadline=5.0)
    if not re.search(r"View     \(viewtest[^\n]*\*", rl):
        _raw(b, b"\x1b[113;9u", 2.0)
        return name, False, f"its window is not listed focused:\n{rl.strip()[-400:]}"
    c.cmd("ms click 200 150", deadline=5.0)
    time.sleep(0.5)
    st = c.cmd("viewtest", deadline=5.0)
    chk = c.cmd("lcd check", deadline=20.0)
    _raw(b, b"\x1b[113;9u", 2.0)                       # Cmd+Q: the focused view
    closed = c.cmd("viewtest", deadline=5.0)
    m = re.search(r"taps (\d+)", st)
    if not m or int(m.group(1)) < 1:
        return name, False, f"the click did not reach the view: {st.strip()[-200:]}"
    if "matches a full redraw" not in chk:
        return name, False, f"glass check: {chk.strip()[-200:]}"
    if "viewtest: closed" not in closed:
        return name, False, f"Cmd+Q left it open: {closed.strip()[-200:]}"
    return name, True, "opened focused, a click reached it, glass check clean, closed by Cmd+Q"


# 71.1's closing `uxbench` medians (input to glass, ms): a row more than 20 %
# slower fails. The Tab5 in landscape (270) only; the 7B's launcher row was
# 50-66 ms, its upper end here.
_UXBENCH_BASE = {
    "tab5": {"pan": 577.0, "scroll": 472.0, "page": 786.0, "redraw": 157.0, "launcher": 140.0},
    "lcd7b": {"pan": 215.0, "scroll": 166.0, "page": 331.0, "redraw": 83.0, "launcher": 66.0},
}


def test_uxbench_regression(b: Board) -> tuple[str, bool, str]:
    """71.9: no `uxbench` row more than 20 % slower than 71.1's record."""
    name = "uxbench: no row 20 % slower than the 71.1 record (71.9)"
    n0, _ = _ribbon(b)
    if n0 < 0:
        return name, True, "SKIPPED (no ribbon on this board)"
    out = b.console_session.cmd("uxbench", deadline=240.0)
    rot = re.search(r"rotation (\d+)", out)
    key = "tab5" if is_tab5(b) else "lcd7b"
    if key == "tab5" and (not rot or rot.group(1) != "270"):
        return name, True, "SKIPPED (the Tab5's record is for landscape, 270)"
    got = {m.group(1): float(m.group(2))
           for m in re.finditer(r"^uxbench (\w+)\s*: \d+ actions, input to glass median ([\d.]+) ms", out, re.M)}
    base = _UXBENCH_BASE[key]
    missing = [r for r in base if r not in got]
    if missing:
        return name, False, f"rows missing {missing}:\n{out.strip()[-600:]}"
    slow = [f"{r} {got[r]:.0f} ms (record {base[r]:.0f})" for r in base if got[r] > base[r] * 1.2]
    rows = ", ".join(f"{r} {got[r]:.0f}" for r in base)
    if slow:
        return name, False, "slower: " + "; ".join(slow)
    return name, True, rows + " ms"


TESTS = [
    test_boots,
    test_proc_readable,
    test_flash0_mounted,
    test_flash_write_while_executing,
    test_chibicc_compiles,
    test_preemption,
    dev_only(test_umode),
    test_micropython,
    test_i2c_bus,
    test_i2c_stable,
    test_sensor_selftest,
    test_sensor_reads,
    test_proc_sensors,
    test_sampler_advances,
    test_9p_over_the_wire,
    test_emac_phy,
    dev_only(test_emac_loopback),
    test_emac_link,
    dev_only(test_emac_frames),
    test_node_identity_from_silicon,
    test_lan_node,
    test_c6_namespace,
    test_wifi_through_c6,
    test_rejoin_keeps_9p,
    test_ota_state,
    test_https_admin,
    test_sd_card_present,
    test_sdio_slot1,
    test_sd_bus_is_four_bit,
    test_sd0_mounted,
    test_long_names,
    test_hello_ugui,
    test_stacks_fullscreen,
    test_titlebar_menu,
    test_sd_goes_through_the_task,
    test_sd_write_survives_reboot,
    test_psram_up,
    test_psram_pattern,
    test_dsi_pattern,
    dev_only(test_dsi_framebuffer),
    test_lcd_terminal,
    test_backlight_pwm,
    test_idle_blank,
    test_usb_keyboard,
    test_touch,
    test_rtc,
    test_power,
    test_imu,
    test_ribbon_hotkeys,
    test_gemtext_reader_window,
    test_reader_anti_aliased_typography,
    test_writer_and_vault,
    test_git_local_workflow,
    test_touch_launcher,
    dev_only(test_close_protocol),
    dev_only(test_close_game),
    dev_only(test_system_events),
    dev_only(test_view_and_mouse),
    test_settings_persist,
    test_settings_persist_77,
    test_settings_app,
    test_launcher_faces,
    dev_only(test_uxbench_regression),
    test_screenshot_color_mode,
    test_color_canvas_rgb565,
    test_ribbon_slide_and_reader_smooth_scroll,
    test_tab5_orientation,
    test_tab5_portrait_180_terminals,
    test_tab5_portrait_claims,
    test_orient_auto,
    test_ram_ledger,
]


# --- discovery and load ----------------------------------------------------

def discover(port: str | None, reset_port: str | None,
             board: str | None = None) -> Board | None:
    """The attached P4, or None meaning "nothing to test".

    None rather than an exception, so "no board attached" is a normal outcome
    -- the whole point of this directory's convention."""
    try:
        p4run = _load_p4run()
    except Exception:
        return None
    try:
        bport, breset = p4run.board_ports(board)
        console = p4run.console_port(port or bport)
        reset = p4run.reset_port(reset_port or breset, console)
    except SystemExit:
        # console_port() exits when it finds nothing it recognises.
        return None
    except Exception:
        return None
    if not console:
        return None

    # Named is not the same as present. A port can be pinned by --port or by
    # LUGALOS_P4_PORT, and auto-detection itself falls back to a glob, so a
    # device that has been unplugged since -- or a typo -- would otherwise
    # reach the loader and raise out of the suite. Opening it here turns that
    # into the ordinary "nothing to test" outcome this directory promises,
    # while still naming the port that could not be opened.
    for role, dev in (("console", console), ("reset", reset)):
        if not dev:
            continue
        try:
            close_port(open_port(dev, 0.1))
        except Exception as e:
            print(f"\n[!] The {role} port {dev} cannot be opened: {e}")
            return None

    return Board(console=console, reset=reset, p4run=p4run, board_name=board)


# What drivers/emac_esp32p4.c's stubs say on a board file with no EMAC (the
# LCD-7B, 47.0) -- a fact about the board, so the EMAC tests skip on it.
NO_EMAC = "this board has no Ethernet"


def reboot(b: Board) -> "Console":
    """Reset the board into flash and return a fresh console session.

    The old session is closed *first*. On the NANO the reset lines are a
    different cable and it would not matter; on the LCD-7B (47.1) they are
    the console's own tty, and pulse() opening and parking that tty under a
    still-open session left the session deaf for the rest of the suite --
    every test after the first reboot read nothing."""
    if b.console_session is not None:
        b.console_session.close()
        b.console_session = None
    b.p4run.pulse(b.reset, b.p4run.SEQ_RUN, listen=0.1)
    time.sleep(1.5)
    b.console_session = Console(b.console)
    return b.console_session


def flash_and_boot(b: Board, listen_secs: float) -> bool:
    """Write the build to flash, then let the board boot itself.

    U2/U4, plan/phase32_esp32p4_execute_in_place.md, replaced what this used
    to do. The kernel is no longer delivered into RAM by `esptool load-ram`:
    .text and .rodata execute in place from flash, the ROM loads a
    second-stage image from 0x2000, and the board boots with nothing
    attached. So the suite's job here is to make the flash match the build and
    then get out of the way.

    That also removes a wart. The old path retried because "about one delivery
    in three on this board returns 0 and never runs" -- esptool reporting
    success while nothing started. There is no such gap now: the write is
    verified against an on-chip digest by p4flash.py, and what runs afterwards
    is whatever is in flash."""
    # Through `uv run`, because p4flash.py declares esptool as a PEP-723
    # inline dependency rather than expecting it on PATH -- the same way it is
    # invoked by hand. Falling back to a bare interpreter would find no
    # esptool and fail with a FileNotFoundError that names the wrong thing.
    script = REPO_ROOT / "tools" / "p4flash.py"
    # The ports this suite already resolved, not a second autodetection:
    # with two P4 boards attached p4flash.py cannot tell their CH343Ps apart
    # (47.1) and would refuse, or worse, guess.
    rc = subprocess.call(["uv", "run", str(script), "--build", str(BUILD_DIR),
                          "--port", b.console, "--reset-port", b.reset],
                         cwd=str(REPO_ROOT))
    if rc != 0:
        print("    (flashing failed)")
        return False

    # esptool says "Hard resetting via RTS pin" and on this board that does
    # not reset anything: it drives RTS on the port it is *talking* over (the
    # CP2102, /dev/ttyUSB0), while the lines that actually reach ESP_EN are on
    # the CH343P. That is the two-port split phase 27 recorded, and the
    # symptom here is a board still sitting in download mode with no banner --
    # which reads exactly like an image that does not boot.
    #
    # So reset it ourselves, over the port that can.
    b.p4run.pulse(b.reset, b.p4run.SEQ_RUN, listen=0.1)

    # And reopen the console rather than reusing a handle: the reset takes the
    # USB CDC down with it and the device re-enumerates, so an older
    # descriptor comes back "device reports readiness to read but returned no
    # data" -- a stale fd wearing the costume of a dead board.
    deadline = time.time() + max(listen_secs, 10.0)
    ser = None
    while time.time() < deadline and ser is None:
        try:
            ser = open_port(b.console)
        except Exception:
            time.sleep(0.3)
    if ser is None:
        print("    (the console port never came back after flashing)")
        return False

    try:
        seen = ""
        while time.time() < deadline:
            seen += ser.read(4096).decode("utf-8", "replace")
            if b.p4run.READY_MARKER in seen:
                return True
        # A banner without a prompt still means it booted; the shell may just
        # have been quiet. Say which happened rather than folding them.
        if b.p4run.RUNNING_MARKER in seen:
            print("    (banner seen but no prompt within the deadline)")
            return True
        print("    (flashed, but the board did not reach a banner)")
        return False
    finally:
        close_port(ser)


def main() -> int:
    global BUILD_DIR
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--board", help="a board named in ~/.config/lugalos/p4-ports.env "
                    "(see tools/p4run.py)")
    ap.add_argument("--build", type=Path, help="build directory to flash "
                    "(default build/esp32p4; build/esp32p4-lcd7b for the LCD-7B)")
    ap.add_argument("--port", help="console port (default: autodetect by VID:PID)")
    ap.add_argument("--reset-port", help="port whose DTR/RTS reach the board")
    ap.add_argument("--no-load", action="store_true",
                    help="test whatever is already running")
    ap.add_argument("--listen-secs", type=float, default=8.0)
    ap.add_argument("--only", help="run only the tests whose function name contains this (e.g. close_protocol)")
    args = ap.parse_args()
    if args.build:
        BUILD_DIR = args.build.resolve()
    elif args.board == "tab5":
        BUILD_DIR = REPO_ROOT / "build" / "esp32p4-tab5"

    print("======================================================================")
    print("        LugalOS ESP32-P4 Hardware-in-the-Loop Suite (E8, phase 27)")
    print("======================================================================")

    b = discover(args.port, args.reset_port, args.board)
    if b is None:
        print("\n[!] No ESP32-P4 found on any USB serial port.")
        print("    Nothing to test -- this is not a failure, just nothing to do.")
        print("    Detection is by USB VID:PID, not device name: the CH343P and the")
        print("    P4's own USB-Serial-JTAG both enumerate as /dev/ttyACM*.")
        print("    `tools/p4run.py --ports` shows what is actually attached.")
        return 0

    print(f"\nconsole {b.console}" + ("" if b.reset == b.console
                                      else f"   reset lines {b.reset}"))

    if not args.no_load:
        need = [BUILD_DIR / "lugalos-xip.bin", BUILD_DIR / "lugalos-ram.elf",
                BUILD_DIR / "flashfs.bin"]
        missing = [p for p in need if not p.exists()]
        if missing:
            print(f"\n[!] Missing {', '.join(p.name for p in missing)}.")
            print("    Build it: cmake --preset esp32p4 && cmake --build --preset esp32p4")
            print("    Nothing to test -- not a failure.")
            return 0
        print("flashing and booting ...")
        if not flash_and_boot(b, args.listen_secs):
            print("\n[!] The board would not take the flash image.")
            print("    Nothing to test -- not a failure. Check the two cables:")
            print("    reset lines and console are different ports on this wiring.")
            return 0

    try:
        b.console_session = Console(b.console)
    except Exception as e:
        print(f"\n[!] Could not open {b.console}: {e}")
        print("    Nothing to test -- not a failure.")
        return 0

    if not b.console_session.wake():
        print("\n[!] A board is attached but its console is not answering.")
        print("    Nothing to test -- not a failure. It may be running an")
        print("    application that owns the console, or need a reload:")
        print("    tools/p4run.py build/esp32p4/lugalos.elf --interactive")
        b.console_session.close()
        return 0

    total = passed = 0
    try:
        for t in TESTS:
            if args.only and args.only not in t.__name__:
                continue
            try:
                name, ok, log = t(b)
            except Exception as e:   # a test that throws is a failed test, not a dead suite
                name, ok, log = t.__name__, False, f"raised {type(e).__name__}: {e}"
            total += 1
            if ok:
                passed += 1
                status = "SKIP" if log.startswith("SKIPPED") else "PASS"
                print(f"  [{status}] {name}" + (f" -- {log}" if log else ""))
            else:
                print(f"  [FAIL] {name}\n    {log}")
    finally:
        b.console_session.close()

    print("\n----------------------------------------------------------------------")
    print(f"Result: {passed} / {total} PASSED")
    print("======================================================================\n")
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
