#!/usr/bin/env python3
"""Hardware-in-the-loop test suite for the **ESP32-C6** (Waveshare ESP32-C6-Zero)
-- 45.4, plan/phase45_esp32c6.md.

The sibling of test_esp32p4.py and test_rp2350.py and it follows their
conventions: every test returns (name, ok, detail), and everything *skips* rather
than fails when no board is attached, so it is safe to run speculatively.

QEMU has no ESP32-C6 machine, so the things this chip does differently from every
other target -- the interrupt matrix and PLIC, the 256-byte-aligned vectored
mtvec, the flash MMU, a PMP with 16 entries at 4-byte granularity, the ROM's data
at the top of SRAM -- are exercised here or nowhere. The portable kernel
(scheduler, locks, kernel objects, the U-mode isolation proofs) is also run, on
the silicon, because what QEMU cannot show is that it behaves the same on a core
that is not QEMU's.

**This suite can load the kernel itself** (--clobber-slot-a): like
tools/c6run.py --kernel it writes the flash-resident half (only if it changed),
into slot A, and delivers the RAM half over the board's one USB cable; nobody has
to press BOOT. Slot A then no longer boots by itself until tools/c6flash.py BUILD
--only slot writes it again, so this is for development boards. Without the flag
it tests whatever is already running.

Usage:
    uv run test_esp32c6.py                 # auto-detect, test what is running
    uv run test_esp32c6.py --clobber-slot-a  # load this build first (slot A overwritten)
    uv run test_esp32c6.py --port /dev/serial/by-id/usb-Espressif_...
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import re
import sys
import time
from pathlib import Path

import serial

REPO_ROOT = Path(__file__).resolve().parents[2]
BUILD_DIR = REPO_ROOT / "build" / "esp32c6"


def _load_c6run():
    """tools/c6run.py as a module: it already owns port detection, the flash-if-
    changed logic and the RAM load, and a second copy would be a second copy that
    drifts. Import-safe (everything is inside main())."""
    path = REPO_ROOT / "tools" / "c6run.py"
    spec = importlib.util.spec_from_file_location("c6run", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Console:
    """The board's console. Opened with DTR high and RTS low: on USB-Serial/JTAG
    DTR low while RTS is high is the chip's reset line (plan §45.1)."""

    def __init__(self, port: str):
        self.s = serial.Serial()
        self.s.port, self.s.baudrate, self.s.timeout = port, 115200, 0.1
        self.s.dtr, self.s.rts = True, False
        self.s.open()
        self.log = ""

    def close(self):
        self.s.close()

    def _pump(self, secs: float) -> str:
        end, got = time.time() + secs, ""
        while time.time() < end:
            d = self.s.read(512)
            if d:
                got += d.decode("utf-8", "replace")
        self.log += got
        return got

    def wake(self, attempts: int = 5) -> bool:
        """Send Ctrl-C + CR to exit an auto-started app (e.g. sensor) and reach `lsh>`."""
        for _ in range(attempts):
            self.s.reset_input_buffer()
            self.s.write(b"\x03\r")
            self.s.flush()
            out = self._pump(0.8)
            if "lsh>" in out:
                return True
        return False

    def run(self, cmd: str, until: str, timeout: float = 10.0) -> tuple[bool, str]:
        """Type a command, collect output until `until` (a regex) appears."""
        self.s.reset_input_buffer()
        self.s.write(cmd.encode() + b"\r")
        out, end = "", time.time() + timeout
        while time.time() < end:
            out += self._pump(0.2)
            if re.search(until, out):
                return True, out
        return False, out


def _t(name, ok, detail=""):
    return name, bool(ok), detail


def _load_ramledger():
    spec = importlib.util.spec_from_file_location("ramledger", REPO_ROOT / "tools" / "ramledger.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_ram_ledger(c: Console):
    """66.1: every page in use has an owner in /proc/pages, and no task's stack
    is above 90% of its size. Late in the suite, so the stacks have seen it; before
    test_llp_modem, which ends in a reset."""
    rl = _load_ramledger()
    ok, detail = rl.check_console(lambda cmd: c.run(cmd, r"lsh>", 8)[1])
    return _t("RAM ledger: every page owned, no stack above 90% (66.1)", ok, detail)


_DEV: bool | None = None


def _is_dev(c: Console) -> bool:
    """Whether the image carries the dev-only commands (/proc/config DEV, 66.2). An
    image older than that has no DEV line and is a dev image."""
    global _DEV
    if _DEV is None:
        _, out = c.run("cat /proc/config", r"lsh>", 5)
        m = re.search(r"^DEV=(\d)", out, re.M)
        _DEV = m is None or m.group(1) != "0"
    return _DEV


def dev_only(fn):
    """A case that drives a dev-only command: SKIPPED on a release image."""
    def run(c: Console):
        if not _is_dev(c):
            return _t(f"{fn.__name__}: needs a dev image", True, "SKIPPED: release image (DEV=0)")
        return fn(c)
    run.__name__ = fn.__name__
    return run


def test_boots(c: Console):
    ok, out = c.run("version", r"LugalOS v[\d.]+", 5)
    return _t("boots to a shell and answers `version`", ok, out[-120:])


def test_heap(c: Console):
    ok, out = c.run("cat /proc/meminfo", r"Heap: (\d+) KB managed", 5)
    m = re.search(r"Heap: (\d+) KB managed", out)
    kb = int(m.group(1)) if m else 0
    return _t("heap above the 128 KB floor, SRAM below the ROM's data", ok and kb >= 128 and "496 KB total" in out, "%d KB" % kb)


def test_tick_rate(c: Console):
    ok, out = c.run("intrdump", r"ticks after 200 ms of spinning: \d+ \(\+(\d+)\)", 8)
    m = re.search(r"\(\+(\d+)\)", out)
    n = int(m.group(1)) if m else -1
    return _t("system-timer tick through matrix+PLIC at 100 Hz (20 per 200 ms)", ok and 18 <= n <= 22, "+%d" % n)


def test_preemption(c: Console):
    ok, out = c.run("preempttest", r"\[Preempt\] ticks=\d+ flag=\d", 30)
    return _t("a spinning task is preempted by the tick", ok and "PREEMPTED" in out and "NOT PREEMPTED" not in out, out[-110:])


def test_locks(c: Console):
    ok, out = c.run("lockselftest", r"LOCK_SELFTEST_(OK|FAIL)", 30)
    return _t("lock primitives (16 checks)", ok and "LOCK_SELFTEST_OK" in out, out[-100:])


def test_priostress(c: Console):
    ok, out = c.run("priostress", r"PrioStress\] done=.*", 90)
    return _t("same-tier tasks share the CPU fairly", ok and "FAIR" in out, out[-110:])


def test_pmp(c: Console):
    ok, out = c.run("pmpinfo", r"Free for B3: \d+", 5)
    return _t("PMP: 16 entries, 8-byte minimum region, nothing locked",
              ok and "writable=16" in out and "min_region=8 bytes" in out and "locked=no" in out, out[-130:])


def test_umode(c: Console):
    ok, out = c.run("usertest", r"task ended cleanly|FAIL", 10)
    return _t("a task really drops to U-mode (ecall cause 8)", ok and "cause: 8" in out, out[-100:])


def test_isolation(c: Console):
    ok, out = c.run("isolationtest", r"ISOLATED|NOT ISOLATED|FAIL", 10)
    return _t("a U-mode store into kernel memory faults and the canary survives", ok and "ISOLATED (kernel memory untouched)" in out, out[-110:])


def test_deputy(c: Console):
    ok, out = c.run("deputytest", r"UNTOUCHED|CORRUPTED|FAIL", 10)
    return _t("the kernel refuses to write kernel memory on a U-mode task's behalf", ok and "DEPUTY_REFUSED" in out and "UNTOUCHED" in out, out[-110:])


def test_kobj_kernel(c: Console):
    ok, out = c.run("kobjselftest", r"KOBJSELFTEST_(OK|FAIL)", 60)
    m = re.search(r"(\d+) granted, (\d+) left", out)
    race = bool(m) and int(m.group(1)) > 5 and int(m.group(2)) > 5
    return _t("kernel objects under real tasks, timeouts and a 100-round race that goes both ways",
              ok and "KOBJSELFTEST_OK" in out and race, m.group(0) if m else out[-80:])


def test_kobj_umode(c: Console):
    ok, out = c.run("kobjutest", r"KOBJUTEST_(OK|FAIL)", 30)
    return _t("every kernel-object syscall from a U-mode task (29 checks, boundary included)",
              ok and "KOBJUTEST_OK" in out and out.count("PASS") >= 29, "%d PASS" % out.count("PASS"))


def test_radio_shim(c: Console):
    ok, out = c.run("radioosi", r"RADIOOSI_(OK|FAIL|SKIP)", 30)
    if "RADIOOSI_SKIP" in out:
        return _t("the Wi-Fi OS-table shim (skipped: the radio is running -- the shim state is its own)", True, "skipped")
    return _t("the Wi-Fi OS-table shim in a confined U-mode domain (22 checks)",
              ok and "RADIOOSI_OK" in out and out.count("PASS") >= 22, "%d PASS" % out.count("PASS"))


def test_led(c: Console):
    """The frame must complete (the RMT's end-of-transmission flag). That the LED
    shows the right colour only an eye can say; confirmed once, 45.5."""
    ok1, o1 = c.run("led 0 0 20", r"lsh>", 4)
    ok2, o2 = c.run("led off", r"lsh>", 4)
    bad = "never finished" in o1 + o2 or "usage" in o1 + o2
    return _t("a WS2812 frame goes out through the RMT and completes (led R G B / off)", ok1 and ok2 and not bad)


def _wifi_credentials() -> tuple[str, str] | None:
    """(ssid, 64-hex derived PSK) from ~/.config/lugalos/wifi.env (wpa_supplicant.conf style:
    network={ ssid="..." psk=... }), or None. A quoted psk is a passphrase and is derived here
    (PBKDF2-HMAC-SHA1, 4096 rounds, the SSID as salt); the board only ever sees the derived key."""
    path = Path.home() / ".config" / "lugalos" / "wifi.env"
    try:
        text = path.read_text()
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


def test_radio_join(c: Console):
    """Associate with the configured network: WPA2-PSK 4-way handshake through the supplicant.
    The command (which carries the derived key) is never printed. Needs a reboot-fresh radio, so
    it replaces the scan test's run when credentials exist (see TESTS)."""
    cred = _wifi_credentials()
    if cred is None:
        return _t("associate with ~/.config/lugalos/wifi.env (skipped: no credentials)", True, "skipped")
    ok, out = c.run("radio join %s %s" % cred, r"radio: stage \d", 90)
    return _t("WPA2-PSK association through the supplicant", ok and "stage 7" in out,
              "joined" if "stage 7" in out else "; ".join(re.findall(r"radio3\] radio: (?:join|event)[^\n]*", out))[:140])


def test_radio_scan(c: Console):
    """The Wi-Fi blob in its U-mode domain: init, PHY calibration, interrupts through the
    interrupt thread, a scan of all 14 channels. One start per boot, and it needs at least
    one access point in range -- a test that depends on the room, said so in its name."""
    ok, out = c.run("radio", r"radio: stage \d", 60)
    m = re.search(r"scan found (\d+) access points", out)
    n = int(m.group(1)) if m else 0
    fired = re.search(r"fired (\d+) times", out)
    return _t("Wi-Fi scan through the blob: interrupts delivered, access points found (needs one in range)",
              ok and "stage 6" in out and n >= 1 and bool(fired) and int(fired.group(1)) > 0,
              "%d APs, %s irqs" % (n, fired.group(1) if fired else "?"))


def _record_ssid(c: Console) -> str | None:
    """The SSID in the board's identity record, or None: credentials there are the intent to join,
    and the kernel's autostart task (45.8) has started the radio by itself."""
    ok, out = c.run("cat /proc/node", r"9P uname[^\n]*", 8)
    m = re.search(r"wlan ssid: (\S+)", out)
    return m.group(1) if m else None


def test_radio_autojoin(c: Console, ssid: str):
    """45.8: a board with WLAN credentials in its identity record joins at boot with no command
    typed -- the radio is then already running, so this waits for the association instead."""
    for _ in range(30):
        ok, out = c.run("radio stats", r"rx_cb=\d+", 8)
        if re.search(r"joins=[1-9]\d* connected=1", out):
            return _t("joins \"%s\" by itself at boot (credentials in the identity record)" % ssid, True, "joined")
        time.sleep(2)
    return _t("joins \"%s\" by itself at boot (credentials in the identity record)" % ssid, False,
              "; ".join(re.findall(r"radio: joins[^\n]*", out))[:140])


def test_radio_scan_or_join(c: Console):
    """The radio starts once per boot, so one test covers both: with credentials it scans *and*
    joins (the scan runs first either way), without them just scans. With credentials in the
    identity record the kernel has already started it (45.8), and the test watches that join."""
    ssid = _record_ssid(c)
    if ssid:
        return test_radio_autojoin(c, ssid)
    if _wifi_credentials() is None:
        return test_radio_scan(c)
    return test_radio_join(c)


def test_radio_ip(c: Console):
    """After the join, IP over the encrypted link (45.7): a DHCP lease on wlan0, then the host pings
    that address. Association alone proves nothing about data -- the board joined for days while every
    protected frame was en-/decrypted with a mangled key. Skips without credentials, and the ping part
    when the host is not on the board's subnet."""
    if _wifi_credentials() is None and _record_ssid(c) is None:
        return _t("IP over Wi-Fi (skipped: no credentials)", True, "skipped")
    addr = None
    for _ in range(10):
        ok, out = c.run("cat /proc/net", r"arp cache[^\n]*", 8)
        m = re.search(r"address: (\d+\.\d+\.\d+\.\d+)", out)
        if m and m.group(1) != "0.0.0.0":
            addr = m.group(1)
            break
        time.sleep(2)
    if addr is None:
        return _t("DHCP lease on wlan0, then the host pings it", False, "no address")
    import subprocess
    r = subprocess.run(["ping", "-c", "3", "-W", "2", addr], capture_output=True, text=True)
    got = re.search(r"(\d+) received", r.stdout)
    n = int(got.group(1)) if got else 0
    if n == 0 and re.search(r"Network is unreachable|Destination Host Unreachable", r.stdout + r.stderr):
        return _t("DHCP lease on wlan0 (host not on its subnet: ping skipped)", True, addr)
    return _t("DHCP lease on wlan0, then the host pings it", n >= 2, "%s, %d/3 replies" % (addr, n))


def test_i2c_sensors(c: Console):
    """45.10: the C6's I2C controller (GPIO0 SDA, GPIO1 SCL) and the phase-46 sensor hub on it. A bus
    with nothing attached is a skip, not a failure; anything that answers must be one the hub knows
    and give a valid reading."""
    ok, scan = c.run("i2c scan", r"Found \d+[^\n]*", 15)
    m = re.search(r"Found (\d+)", scan)
    n = int(m.group(1)) if m else -1
    if n == 0:
        return _t("I2C bus and sensors (skipped: nothing on GPIO0/GPIO1)", True, "skipped")
    ok2, sens = c.run("cat /proc/sensors", r"lsh>", 10)
    parts = re.findall(r"part=(\w+)", sens)
    valid = "valid=yes" in sens
    readings = re.findall(r"(temperature_c100|pressure_pa|humidity_rh1000|lux_c100|eco2_ppm)=(-?\d+)", sens)
    good = n > 0 and bool(parts) and valid and bool(readings)
    return _t("I2C bus and sensors (%d device(s) answering)" % max(n, 0), good,
              "parts %s, %s" % (",".join(parts) or "none", " ".join("%s=%s" % r for r in readings[:4])))


def test_taint(c: Console):
    """45.9 (plan §2): a build that links Espressif's Wi-Fi libraries says so -- in /proc/version and
    machine-readably in /proc/node -- and a build without them says "none"."""
    ok1, ver = c.run("version", r"LugalOS v[^\n]*", 8)
    ok2, node = c.run("cat /proc/node", r"9P uname[^\n]*", 8)
    m = re.search(r"taint: (\S+)", node)
    taint = m.group(1) if m else None
    if taint == "blob(espressif-wifi)":
        good = "tainted: blob(espressif-wifi)" in ver
    else:
        good = taint == "none" and "tainted" not in ver
    return _t("taint reported (/proc/version, /proc/node)", good and taint is not None, "taint: %s" % taint)


def test_watchdog(c: Console):
    """45.8: the hardware watchdog is armed and its feeder runs (the feed count advances). That it
    really resets a hung board is `wdt test` -- deliberately not run here: it reboots the board."""
    ok1, out1 = c.run("wdt", r"last reset[^\n]*", 8)
    m1 = re.search(r"watchdog: armed, timeout (\d+) s, (\d+) feeds", out1)
    time.sleep(9)
    ok2, out2 = c.run("wdt", r"last reset[^\n]*", 8)
    m2 = re.search(r"watchdog: armed, timeout (\d+) s, (\d+) feeds", out2)
    reason = re.search(r"last reset: ([^\r\n]*)", out2)
    good = bool(m1 and m2 and int(m2.group(2)) > int(m1.group(2)))
    return _t("hardware watchdog armed and fed", good,
              "%s s, feeds %s -> %s, last reset: %s" % (m2.group(1) if m2 else "?", m1.group(2) if m1 else "?",
                                                         m2.group(2) if m2 else "?", reason.group(1) if reason else "?"))


def test_service_host(c: Console):
    """66.6: the watchdog's feed, the setup button and the status LED are jobs on one task
    (kernel/svchost.c), each running, none with a task of its own."""
    _, out = c.run("svc", r"lsh>", 6)
    jobs = {m.group(1): (int(m.group(2)), int(m.group(3)), int(m.group(4)))
            for m in re.finditer(r"^\s+(\S+)\s+every\s+(\d+) ms\s+(\d+) runs\s+longest (\d+) us", out, re.M)}
    _, ps = c.run("ps", r"lsh>", 6)
    own = [n for n in ("wdog", "setupbtn", "statusled") if re.search(r"\b%s\b" % n, ps)]
    want = {"wdog", "setupbtn", "statusled"}
    good = want <= set(jobs) and all(jobs[n][1] > 0 for n in want) and not own and "svchost" in ps
    longest = max((v[2] for v in jobs.values()), default=0)
    return _t("one service host runs the watchdog feed, setup button and status LED", good,
              "%s; longest step %d us%s" % (", ".join("%s %d runs" % (n, jobs[n][1]) for n in sorted(jobs)),
                                           longest, "; own tasks: " + ",".join(own) if own else ""))


def test_still_alive(c: Console):
    """A kernel that boots and then resets (the flash-boot watchdogs, a crash) looks
    perfect to every quick test above and dies minutes later -- the P4's phase 32
    learned that the expensive way. So wait until the kernel's own clock says it has
    survived a minute, and check it is still counting."""
    t = 0.0
    for _ in range(3):
        ok, out = c.run("intrdump", r"\[\s*(\d+\.\d+)\] \[INTC\] ticks=", 8)
        m = re.search(r"\[\s*(\d+\.\d+)\] \[INTC\] ticks=", out)
        t = float(m.group(1)) if m else 0.0
        if not ok or t > 65:
            break
        time.sleep(min(70.0 - t, 65.0))
    return _t("no watchdog or crash reset in a minute (the kernel clock keeps counting)", t > 65, "up %.0f s" % t)


def test_llp_modem(c: Console):
    """49.3 (plan/phase49_c6_network_nodes.md): the C6 as a host's network card. This PC plays the
    host -- host/llp's reference node -- over the board's one USB port, LLP's frames sharing it with
    the console: `llp radio`, the handshake (the station MAC must be the board's, its Wi-Fi up), a DHCP
    lease *for the board's MAC* from the router through the bridge, the gateway pinged, a file read from
    the board over 9P on the same link, and the heap left in the radio role.

    Last in the suite: the role lasts until the next reset, so every stand-alone check above has run
    with no host attached. Skips without Wi-Fi."""
    if _wifi_credentials() is None and _record_ssid(c) is None:
        return _t("LLP radio role (skipped: no Wi-Fi credentials)", True, "skipped")
    ok, out = c.run("cat /proc/net", r"arp cache[^\n]*", 8)
    m = re.search(r"mac: ([0-9a-f:]{17})", out)
    if not (ok and m and re.search(r"link: up", out)):
        return _t("LLP radio role (skipped: Wi-Fi not up)", True, "skipped")
    mac = bytes.fromhex(m.group(1).replace(":", ""))
    # A C6 beside a P4 (the C6-MINI) arms the radio role at boot, over SDIO toward its P4:
    # its USB carries no LLP, so this PC cannot play the host there.
    ok, out = c.run("llp", r"llp: [^\n]*", 5)
    if "llp: off" not in out:
        return _t("LLP radio role (skipped: armed at boot toward the board's P4, not over USB)", True, "skipped")
    sys.path.insert(0, str(REPO_ROOT / "host" / "llp" / "src"))
    sys.path.insert(0, str(REPO_ROOT / "host" / "p9lib" / "src"))
    from llp.net import Host, ip_str
    from llp.node import SerialNode
    import p9lib

    node = SerialNode(c.s)
    try:
        node.type_line("")
        node.type_line("llp radio")
        if not node.wait_console("llp: radio", 5.0):
            return _t("LLP radio role: `llp radio` arms", False, node.console_text()[-200:])
        lk = node.start()
        if not node.wait_up(10.0):
            return _t("LLP radio role: handshake", False, node.console_text()[-200:])
        if lk.peer_mac != mac:
            return _t("LLP radio role: the station MAC in HELLO", False, lk.peer_mac.hex(":"))
        t = time.time() + 10
        while not lk.peer_link and time.time() < t:
            time.sleep(0.05)
        if not lk.peer_link:
            return _t("LLP radio role: STATE says Wi-Fi up", False, "link down")
        host = Host(mac, node.send_eth, node.recv_eth, log=lambda s: None)
        lease = host.dhcp()
        if lease is None:
            return _t("LLP radio role: a DHCP lease through the bridge", False, "no lease")
        rtts = host.ping(lease.gw, count=3)
        if len(rtts) < 2:
            return _t("LLP radio role: the gateway answers through the bridge", False,
                      "%s, %d/3 replies" % (ip_str(lease.ip), len(rtts)))
        client = p9lib.P9Client(node.p9_socket(), framing="raw")
        client.version()
        client.attach(1)
        version = client.cat("/proc/version")
        if b"tainted" not in version:
            return _t("LLP radio role: 9P over the link", False, repr(version[:60]))
        mark = len(node.console)
        node.type_line("cat /proc/meminfo")
        time.sleep(1.5)
        heap = re.search(r"Heap Free: (\d+) KB", node.console[mark:].decode("utf-8", "replace"))
        st = lk.st
        return _t("LLP radio role: lease, ping and 9P through the board, for its MAC", True,
                  "%s, ping %.0f ms, %d/%d frames, %s KB heap free" % (
                      ip_str(lease.ip), min(rtts), st.tx_frames, st.rx_frames, heap.group(1) if heap else "?"))
    finally:
        # The role lasts until a reset: restart, or a stand-alone node tested with --no-load stays off
        # its own network (no interface of its own) until someone resets it.
        try:
            node.type_line("reboot")
        except Exception:
            pass
        node.close()


TESTS = [test_boots, test_heap, test_tick_rate, dev_only(test_preemption), dev_only(test_locks), dev_only(test_priostress),
         test_pmp, dev_only(test_umode), dev_only(test_isolation), dev_only(test_deputy), dev_only(test_kobj_kernel), dev_only(test_kobj_umode),
         dev_only(test_radio_shim), test_led, test_radio_scan_or_join, test_radio_ip, test_i2c_sensors, test_taint, test_watchdog, test_service_host, test_still_alive,
         test_ram_ledger, test_llp_modem]   # last: the radio role lasts until a reset, which the test then does


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port")
    ap.add_argument("--board", help="zero, nano, ... -- a port from ~/.config/lugalos/c6-ports.env")
    ap.add_argument("--clobber-slot-a", action="store_true",
                    help="load the build first: its flash half overwrites slot A (restore with "
                         "tools/c6flash.py BUILD --only slot)")
    ap.add_argument("--no-load", action="store_true", help="test whatever is running (the default)")
    ap.add_argument("--build", type=Path, default=BUILD_DIR,
                    help="the build to load (default build/esp32c6; the NANO's C6: build/esp32c6-mini)")
    a = ap.parse_args()
    build = a.build if a.build.is_absolute() else (Path.cwd() / a.build).resolve()

    c6run = _load_c6run()
    try:
        port = c6run.find_port(a.port, a.board)
    except SystemExit as e:
        print("SKIP: %s" % e)
        return 0

    if a.clobber_slot_a and not a.no_load:
        if not (build / "lugalos-ram.elf").exists():
            print("SKIP: %s is not built (ninja -C %s)" % (build, build))
            return 0
        c6run.kernel_flash_if_changed(port, str(build), clobber_slot=True)
        if not c6run.load(port, c6run.image_for(str(build / "lugalos-ram.elf"))):
            print("FAIL: could not load the kernel")
            return 1
        time.sleep(1.5)

    c = Console(port)
    c._pump(1.0)
    if not c.wake():
        print("FAIL: console did not answer `lsh>` after Ctrl-C wake")
        c.close()
        return 1
    failed = 0
    try:
        for fn in TESTS:
            name, ok, detail = fn(c)
            print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  -- " + detail.strip().replace("\n", " ")[:110]) if detail else ""))
            failed += not ok
    finally:
        c.close()
    print("\n%d / %d passed" % (len(TESTS) - failed, len(TESTS)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
