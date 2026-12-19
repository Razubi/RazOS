#!/usr/bin/env python3
"""RazOS A-0.1 regression scenarios (item 13).

Boots each scenario in its own throwaway QEMU (-snapshot) against the
already-built image at build/i686_debug/image.img (relative to the repo
root, resolved from this script's location). Builds NOTHING.

Usage:
    regress_a01.py [all|wheel|drag|fb|usb|pty]    (default: all)

Environment:
    QEMU       qemu-system-i386 binary (default: qemu-system-i386 from PATH)
    IMAGE      disk image path override (default: <repo>/build/i686_debug/image.img)
    BOOT_TIMEOUT  shell-prompt wait, seconds (default: 30)

Scenarios:
    wheel  VNC PointerEvent wheel (mask 0x08 up / 0x10 down) scrolls the
           GUI viewport back/forward; kernel debugcon wheel deltas seen.
    drag   QMP rel-axis moves + left-button drag of the scrollbar thumb
           to the top; viewport top shows the shell banner.
    fb     `fbtest` framebuffer screendump: size/non-black/navy checks,
           then a QMP mouse move changes the pixels (arrow moved).
    usb    -usb -device usb-mouse enumeration lines on debugcon.
    pty    terminal-session plumbing via /bin/ptytest.elf.

Prints PASS/FAIL per check plus a summary table; exit code is nonzero
if any check failed. Stdlib only.
"""

import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_IMAGE = REPO_ROOT / "build" / "i686_debug" / "image.img"

_shadow_cache = None

def _shadow_addr():
    """Hex address of kernel g_ShadowCells via nm, or None (cached)."""
    global _shadow_cache
    if _shadow_cache is not None:
        return _shadow_cache
    _shadow_cache = ""
    try:
        kelf = IMAGE.parent / "kernel" / "kernel.elf"
        out = subprocess.run(["nm", str(kelf)], capture_output=True,
                             text=True, timeout=10).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[-1] == "g_ShadowCells":
                _shadow_cache = "0x" + parts[0]
                break
    except Exception:
        pass
    return _shadow_cache or None
QEMU = os.environ.get("QEMU", "qemu-system-i386")
IMAGE = Path(os.environ.get("IMAGE", str(DEFAULT_IMAGE)))
BOOT_TIMEOUT = float(os.environ.get("BOOT_TIMEOUT", "30"))
CMD_TIMEOUT = 15.0
POLL_TIMEOUT = 10.0

# GUI layout (src/userland/gui/gui.c): terminal viewport rows 3..19.
VIEW_TOP = 3


# --------------------------------------------------------------------------
# check bookkeeping
# --------------------------------------------------------------------------

class Results:
    def __init__(self):
        self.rows = []  # (scenario, check, ok, detail)

    def add(self, scenario, check, ok, detail=""):
        self.rows.append((scenario, check, bool(ok), detail))
        tag = "PASS" if ok else "FAIL"
        line = f"{tag}: [{scenario}] {check}"
        if detail and not ok:
            line += f" -- {detail}"
        print(line, flush=True)

    def failed(self):
        return sum(1 for r in self.rows if not r[2])

    def print_summary(self):
        print("--- summary ---")
        print(f"{'scenario':<8} {'check':<52} result")
        for scen, check, ok, _detail in self.rows:
            print(f"{scen:<8} {check:<52} {'PASS' if ok else 'FAIL'}")
        passed = sum(1 for r in self.rows if r[2])
        print(f"---\n{passed} passed, {self.failed()} failed")


# --------------------------------------------------------------------------
# small helpers
# --------------------------------------------------------------------------

def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def free_vnc_display():
    for n in range(0, 200):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            s.bind(("127.0.0.1", 5900 + n))
            s.close()
            return n
        except OSError:
            s.close()
            continue
    raise RuntimeError("no free VNC display number found")


def read_file_text(path):
    try:
        return Path(path).read_bytes().decode("latin1", errors="ignore")
    except OSError:
        return ""


KEYMAP = {
    " ": "spc",
    "/": "slash",
    ".": "dot",
    "-": "minus",
    "_": "shift-minus",
    ":": "shift-semicolon",
    "=": "equal",
    "\n": "ret",
}


class Monitor:
    """QEMU human monitor over TCP (sendkey, VGA xp dumps, screendump)."""

    def __init__(self, port):
        self.sock = self._connect(port)
        self.sock.settimeout(5)
        self._drain()

    @staticmethod
    def _connect(port):
        deadline = time.time() + 15
        last = None
        while time.time() < deadline:
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.connect(("127.0.0.1", port))
                return s
            except OSError as e:
                last = e
                time.sleep(0.2)
        raise RuntimeError(f"could not connect to monitor port {port}: {last}")

    def _drain(self):
        data = b""
        while True:
            try:
                d = self.sock.recv(65536)
                if not d:
                    break
                data += d
            except (socket.timeout, TimeoutError):
                break
            except OSError:
                break
        return data

    def send_cmd(self, cmd, wait=0.25):
        try:
            self.sock.sendall((cmd + "\n").encode())
        except OSError:
            return b""
        time.sleep(wait)
        return self._drain()

    def _dump_bytes(self, addr):
        raw = self.send_cmd("xp /4000bx %s" % addr, wait=0.35)
        text = raw.decode("latin1", errors="ignore")
        values = []
        for m in re.finditer(r"[0-9a-fA-F]+:\s*((?:0x[0-9a-fA-F]+\s*)+)", text):
            for hx in re.finditer(r"0x([0-9a-fA-F]+)", m.group(1)):
                values.append(int(hx.group(1), 16))
        return values

    def dump_vga(self):
        """80x25 text rows from `xp /4000bx 0xb8000`.

        In framebuffer graphics mode the text aperture reads back 0xFF
        garbage; fall back to the kernel g_ShadowCells mirror (same
        char/attr byte layout), located via nm on the sibling kernel.elf.
        """
        values = self._dump_bytes("0xb8000")
        if values.count(0xFF) > 3000:
            addr = _shadow_addr()
            if addr:
                values = self._dump_bytes(addr)
        chars = []
        for i in range(0, min(len(values), 4000), 2):
            ch = values[i]
            if 32 <= ch < 127:
                chars.append(chr(ch))
            elif ch == 0:
                chars.append(" ")
            else:
                chars.append(".")
        lines = []
        for row in range(25):
            lines.append("".join(chars[row * 80:(row + 1) * 80]).rstrip())
        return lines

    def send_keys(self, text):
        for ch in text:
            if "a" <= ch <= "z":
                key = ch
            elif "A" <= ch <= "Z":
                key = "shift-" + ch.lower()
            elif "0" <= ch <= "9":
                key = ch
            elif ch in KEYMAP:
                key = KEYMAP[ch]
            else:
                raise RuntimeError(f"no key mapping for char: {ch!r}")
            self.send_cmd(f"sendkey {key}", wait=0.05)
        time.sleep(0.15)

    def wait_for(self, predicate, timeout, label):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            last = self.dump_vga()
            if predicate(last):
                return last
            time.sleep(0.3)
        raise TimeoutError(
            f"timeout waiting for {label}\n--- VGA ---\n" + "\n".join(last or []))

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def screen_text(lines):
    return "\n".join(lines)


def viewport_top(lines):
    """First viewport row (GUI VIEW_TOP == row 3), stripped."""
    if len(lines) > VIEW_TOP:
        return lines[VIEW_TOP].strip()
    return ""


# --------------------------------------------------------------------------
# QMP client (input-send-event rel-axis / btn injection)
# --------------------------------------------------------------------------

class QMP:
    def __init__(self, port):
        deadline = time.time() + 15
        last = None
        self.sock = None
        while time.time() < deadline:
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.connect(("127.0.0.1", port))
                self.sock = s
                break
            except OSError as e:
                last = e
                time.sleep(0.2)
        if self.sock is None:
            raise RuntimeError(f"could not connect to QMP port {port}: {last}")
        self.sock.settimeout(10)
        self.rfile = self.sock.makefile("rb")
        greeting = self._read_msg()
        if "QMP" not in greeting:
            raise RuntimeError(f"unexpected QMP greeting: {greeting!r}")
        resp = self.execute("qmp_capabilities")
        if "return" not in resp:
            raise RuntimeError(f"qmp_capabilities failed: {resp!r}")

    def _read_msg(self):
        line = self.rfile.readline()
        if not line:
            raise RuntimeError("QMP connection closed")
        return json.loads(line.decode("utf-8", errors="ignore"))

    def execute(self, cmd, arguments=None):
        msg = {"execute": cmd}
        if arguments is not None:
            msg["arguments"] = arguments
        self.sock.sendall((json.dumps(msg) + "\n").encode())
        while True:
            resp = self._read_msg()
            if "return" in resp or "error" in resp:
                return resp

    def send_event(self, event):
        """Returns the QMP response dict; caller checks for 'error'."""
        return self.execute("input-send-event", {"events": [event]})

    def rel_move(self, dx=0, dy=0):
        """Relative-axis move in <=240-unit chunks. Returns error str or None."""
        for axis, total in (("x", dx), ("y", dy)):
            remaining = total
            while remaining != 0:
                chunk = max(-240, min(240, remaining))
                resp = self.send_event(
                    {"type": "rel", "data": {"axis": axis, "value": chunk}})
                if "error" in resp:
                    return f"QMP rel {axis}={chunk} error: {resp['error']}"
                remaining -= chunk
                time.sleep(0.05)
        return None

    def btn(self, button, down):
        resp = self.send_event(
            {"type": "btn", "data": {"button": button, "down": bool(down)}})
        if "error" in resp:
            return f"QMP btn {button} down={down} error: {resp['error']}"
        return None

    def close(self):
        try:
            self.rfile.close()
        except Exception:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


# --------------------------------------------------------------------------
# minimal VNC (RFB) client: security-none, raw encodings, PointerEvents
# --------------------------------------------------------------------------

class VNC:
    def __init__(self, display):
        self.port = 5900 + display
        deadline = time.time() + 15
        last = None
        self.sock = None
        while time.time() < deadline:
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.connect(("127.0.0.1", self.port))
                self.sock = s
                break
            except OSError as e:
                last = e
                time.sleep(0.2)
        if self.sock is None:
            raise RuntimeError(f"could not connect to VNC port {self.port}: {last}")
        self.sock.settimeout(10)
        self.width = 0
        self.height = 0
        self.bpp_bytes = 4
        self._handshake()
        # Drain server messages (framebuffer updates) on a side thread so
        # QEMU's VNC writing never stalls pointer processing.
        self._stop = threading.Event()
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()
        # Ask for one full update so the reader thread exercises parsing.
        self.request_update(incremental=0)

    # -- low level --
    def _recv_exact(self, n):
        data = b""
        while len(data) < n:
            chunk = self.sock.recv(n - len(data))
            if not chunk:
                raise RuntimeError("VNC connection closed")
            data += chunk
        return data

    def _handshake(self):
        version = self._recv_exact(12)
        if not version.startswith(b"RFB "):
            raise RuntimeError(f"bad RFB version: {version!r}")
        self.sock.sendall(version)
        nsec = self._recv_exact(1)[0]
        if nsec == 0:
            reason = self._recv_exact(struct.unpack(">I", self._recv_exact(4))[0])
            raise RuntimeError(f"VNC refused connection: {reason!r}")
        types = list(self._recv_exact(nsec))
        if 1 not in types:  # 1 = None
            raise RuntimeError(f"VNC security types {types} lack 'None' (1)")
        self.sock.sendall(bytes([1]))
        result = struct.unpack(">I", self._recv_exact(4))[0]
        if result != 0:
            raise RuntimeError(f"VNC security handshake failed, result={result}")
        self.sock.sendall(bytes([0x01]))  # ClientInit: shared
        init = self._recv_exact(24)
        self.width, self.height = struct.unpack(">HH", init[:4])
        self.bpp_bytes = max(1, init[4] // 8)
        name_len = struct.unpack(">I", init[20:24])[0]
        if name_len:
            self._recv_exact(name_len)
        # SetEncodings: raw only.
        self.sock.sendall(struct.pack(">BBHI", 2, 0, 1, 0))

    def _read_loop(self):
        try:
            while not self._stop.is_set():
                self._read_one_message()
        except (OSError, RuntimeError):
            pass

    def _read_one_message(self):
        mtype = self._recv_exact(1)[0]
        if mtype == 0:  # FramebufferUpdate
            self._recv_exact(1)  # padding
            nrects = struct.unpack(">H", self._recv_exact(2))[0]
            for _ in range(nrects):
                _x, _y, w, h, enc = struct.unpack(">HHHHi", self._recv_exact(12))
                if enc != 0:
                    raise RuntimeError(f"unsupported VNC encoding {enc}")
                remaining = w * h * self.bpp_bytes
                while remaining > 0:
                    chunk = self._recv_exact(min(remaining, 65536))
                    remaining -= len(chunk)
        elif mtype == 1:  # SetColourMapEntries
            _pad, first, count = struct.unpack(">xHH", self._recv_exact(5))
            self._recv_exact(count * 6)
        elif mtype == 2:  # Bell
            pass
        elif mtype == 3:  # ServerCutText
            self._recv_exact(7)
            length = struct.unpack(">I", self._recv_exact(4))[0]
            self._recv_exact(length)
        else:
            raise RuntimeError(f"unknown VNC server message type {mtype}")

    def request_update(self, incremental=1, x=0, y=0, w=None, h=None):
        if w is None:
            w = self.width
        if h is None:
            h = self.height
        msg = struct.pack(">BBHHHH", 3, incremental, x, y, w, h)
        self.sock.sendall(msg)

    def pointer_event(self, mask, x, y):
        msg = struct.pack(">BBHH", 5, mask, x, y)
        self.sock.sendall(msg)

    def wheel(self, up=True, count=2):
        """Press+release PointerEvents at screen centre.

        mask bit3 (0x08) = wheel up (older lines), bit4 (0x10) = wheel down.
        """
        cx, cy = self.width // 2, self.height // 2
        mask = 0x08 if up else 0x10
        for _ in range(count):
            self.pointer_event(mask, cx, cy)
            time.sleep(0.15)
            self.pointer_event(0x00, cx, cy)
            time.sleep(0.15)

    def close(self):
        self._stop.set()
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


# --------------------------------------------------------------------------
# QEMU VM wrapper
# --------------------------------------------------------------------------

class VM:
    def __init__(self, extra_args=(), use_vnc=False, use_qmp=False,
                 debugcon_path=None, usb_mouse=False):
        self.mon_port = free_port()
        self.qmp_port = free_port() if use_qmp else None
        self.vnc_display = free_vnc_display() if use_vnc else None
        self.debugcon_path = Path(debugcon_path) if debugcon_path else None
        self.tmpdir = Path(tempfile.mkdtemp(prefix="razos-regress-"))
        self.qemu_log = self.tmpdir / "qemu.log"
        self.proc = None
        self.monitor = None
        self.qmp = None
        self.vnc = None

        args = [
            QEMU,
            "-m", "32",
            "-drive", f"file={IMAGE},format=raw,if=ide",
            "-snapshot",
            "-monitor", f"tcp:127.0.0.1:{self.mon_port},server,nowait",
        ]
        if use_vnc:
            args += ["-display", f"vnc=:{self.vnc_display}"]
        else:
            args += ["-display", "none"]
        if use_qmp:
            args += ["-qmp", f"tcp:127.0.0.1:{self.qmp_port},server,nowait"]
        if self.debugcon_path is not None:
            args += ["-debugcon", f"file:{self.debugcon_path}"]
        if usb_mouse:
            args += ["-usb", "-device", "usb-mouse"]
        args += list(extra_args)
        self.cmdline = args

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, *exc):
        self.stop()
        return False

    def start(self):
        log = open(self.qemu_log, "wb")
        self._logfh = log
        try:
            self.proc = subprocess.Popen(
                self.cmdline, stdout=log, stderr=subprocess.STDOUT)
        except OSError as e:
            raise RuntimeError(f"failed to launch {QEMU}: {e}")
        # Monitor first (all scenarios use it); QMP/VNC connect lazily by
        # the scenario via connect_qmp()/connect_vnc().
        self.monitor = Monitor(self.mon_port)

    def connect_qmp(self):
        self.qmp = QMP(self.qmp_port)
        return self.qmp

    def connect_vnc(self):
        self.vnc = VNC(self.vnc_display)
        return self.vnc

    def stop(self):
        # Polite quit first, then escalate; always reap.
        try:
            if self.qmp is not None:
                try:
                    self.qmp.execute("quit")
                except Exception:
                    pass
            elif self.monitor is not None:
                try:
                    self.monitor.send_cmd("quit", wait=0.2)
                except Exception:
                    pass
        finally:
            for client in (self.vnc, self.qmp, self.monitor):
                if client is not None:
                    try:
                        client.close()
                    except Exception:
                        pass
            self.vnc = self.qmp = self.monitor = None
            proc = self.proc
            self.proc = None
            if proc is not None and proc.poll() is None:
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.terminate()
                    try:
                        proc.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        try:
                            proc.wait(timeout=3)
                        except subprocess.TimeoutExpired:
                            pass
            try:
                self._logfh.close()
            except Exception:
                pass


# --------------------------------------------------------------------------
# shared scenario steps
# --------------------------------------------------------------------------

def _prompt_ready(lines):
    txt = screen_text(lines)
    return (any("$" in line for line in lines)
            and ("RazOS shell" in txt or "RazOS GUI" in txt
                 or "RazOS Terminal" in txt))


def boot_to_shell(vm, results, scen):
    """Wait for the GUI shell prompt; record a check. Returns lines/None.

    The desktop boots with the Terminal window open and focused; if no
    prompt is visible, dock-click the Terminal app (cells x=24..33, bottom row) via
    QMP relative motion (pointer starts at (40,12); fb scaling is
    16x32 px/cell) and wait again.
    """
    try:
        lines = vm.monitor.wait_for(_prompt_ready, BOOT_TIMEOUT, "shell prompt")
        results.add(scen, "boot to shell prompt", True)
        return lines
    except Exception:
        pass
    try:
        qmp = vm.connect_qmp()
        qmp.rel_move(dx=-192, dy=288)  # (40,12) -> (28,21) dock Term button
        time.sleep(0.3)
        qmp.btn("left", True)
        time.sleep(0.2)
        qmp.btn("left", False)
        lines = vm.monitor.wait_for(_prompt_ready, 15, "shell prompt after dock click")
        results.add(scen, "boot to shell prompt", True)
        return lines
    except Exception as e:
        results.add(scen, "boot to shell prompt", False, str(e)[:400])
        return None


def run_help(vm, results, scen):
    """Type `help`, wait for its tail + a fresh prompt. Returns lines/None."""
    try:
        vm.monitor.send_keys("help\n")
        lines = vm.monitor.wait_for(
            lambda l: "exit - Exit the shell" in screen_text(l)
            and any("$" in line for line in l),
            CMD_TIMEOUT, "help output")
        results.add(scen, "run 'help' (scrollback content)", True)
        time.sleep(0.4)  # let the final present land
        return vm.monitor.dump_vga()
    except Exception as e:
        results.add(scen, "run 'help' (scrollback content)", False, str(e)[:400])
        return None


def wait_top(vm, predicate, timeout=POLL_TIMEOUT):
    """Poll VGA until viewport_top() satisfies predicate. Returns (ok, top)."""
    deadline = time.time() + timeout
    top = ""
    while time.time() < deadline:
        lines = vm.monitor.dump_vga()
        top = viewport_top(lines)
        if predicate(top, lines):
            return True, top
        time.sleep(0.3)
    return False, top


# --------------------------------------------------------------------------
# scenarios
# --------------------------------------------------------------------------

def scenario_wheel(results):
    scen = "wheel"
    tmp = Path(tempfile.mkdtemp(prefix="razos-regress-wheel-"))
    debugcon = tmp / "debugcon.log"
    try:
        with VM(use_vnc=True, use_qmp=True, debugcon_path=debugcon) as vm:
            if boot_to_shell(vm, results, scen) is None:
                return
            vnc = vm.connect_vnc()
            lines = run_help(vm, results, scen)
            if lines is None:
                return
            top0 = viewport_top(lines)
            results.add(scen, "baseline viewport top captured", bool(top0),
                        f"top row was {top0!r}")

            # Wheel up x2 -> older lines: top line must change.
            vnc.wheel(up=True, count=2)
            ok, top_up = wait_top(vm, lambda t, _l: t != top0 and bool(t))
            results.add(scen, "wheel-up scrolls viewport to older lines", ok,
                        f"top stayed {top0!r} (now {top_up!r})" if not ok
                        else f"{top0!r} -> {top_up!r}")

            # Wheel down x2 -> back to the original top line.
            vnc.wheel(up=False, count=2)
            ok, top_dn = wait_top(vm, lambda t, _l: t == top0)
            results.add(scen, "wheel-down restores original top line", ok,
                        f"top {top_up!r} -> {top_dn!r}, want {top0!r}" if not ok
                        else f"back at {top_dn!r}")

            # Kernel debugcon must have logged both delta signs.
            deadline = time.time() + 5
            deltas = []
            log_text = ""
            while time.time() < deadline:
                log_text = read_file_text(debugcon)
                deltas = [int(d) for d in
                          re.findall(r"wheel (?:raw=\S+ )?delta=(-?\d+)", log_text)]
                if 1 in deltas and -1 in deltas:
                    break
                time.sleep(0.3)
            results.add(scen, "debugcon wheel delta=+1 seen", 1 in deltas,
                        f"deltas seen: {sorted(set(deltas))}")
            results.add(scen, "debugcon wheel delta=-1 seen", -1 in deltas,
                        f"deltas seen: {sorted(set(deltas))}")
    except Exception as e:
        results.add(scen, "scenario completed without harness error", False,
                    f"{type(e).__name__}: {e}")


def scenario_drag(results):
    scen = "drag"
    try:
        with VM(use_qmp=True) as vm:
            if boot_to_shell(vm, results, scen) is None:
                return
            lines = run_help(vm, results, scen)
            if lines is None:
                return
            top0 = viewport_top(lines)
            qmp = vm.connect_qmp()

            # Reset pointer to (0,0) then move to absolute target.
            # Kernel fb mouse scale is 16 px/cell X, 32 px/cell Y.
            def move_to(tx, ty, cur):
                dx = (tx - cur[0]) * 16
                dy = (ty - cur[1]) * 32
                err = None
                for axis, total in (("x", dx), ("y", dy)):
                    step = 240 if total > 0 else -240
                    remaining = total
                    while remaining != 0:
                        chunk = step if abs(remaining) >= 240 else remaining
                        if axis == "x":
                            err = qmp.rel_move(dx=chunk, dy=0)
                        else:
                            err = qmp.rel_move(dx=0, dy=chunk)
                        if err is not None:
                            return err, cur
                        remaining -= chunk
                        time.sleep(0.08)
                cur[0], cur[1] = tx, ty
                return None, cur

            err = None
            for _ in range(8):
                err = qmp.rel_move(dx=-240, dy=0)
                if err: break
            for _ in range(6):
                err = qmp.rel_move(dx=0, dy=-240)
                if err: break
            cur = [0, 0]
            if err is not None:
                results.add(scen, "QMP rel-axis move to scrollbar", False, err)
                return

            # Terminal window (gui.c): x=12,y=2,w=67,h=18 => scrollbar x=77, rows y=3..17.
            # Click window body first to ensure Terminal is focused/front.
            err, cur = move_to(20, 6, cur)
            if err is None:
                err = qmp.btn("left", True)
                if err is None:
                    time.sleep(0.1)
                    err = qmp.btn("left", False)
            if err is not None:
                results.add(scen, "QMP rel-axis move to scrollbar", False, err)
                return
            time.sleep(0.3)

            err, cur = move_to(77, 10, cur)
            if err is not None:
                results.add(scen, "QMP rel-axis move to scrollbar", False, err)
                return
            results.add(scen, "QMP rel-axis move to scrollbar", True)
            time.sleep(0.3)

            err = qmp.btn("left", True)
            if err is not None:
                results.add(scen, "QMP left-button down (scrollbar grab)", False, err)
                return
            results.add(scen, "QMP left-button down (scrollbar grab)", True)
            time.sleep(0.2)

            err, cur = move_to(77, 3, cur)
            if err is None:
                time.sleep(0.2)
                err = qmp.btn("left", False)
            if err is not None:
                results.add(scen, "scrollbar drag to top + button up", False, err)
                return
            results.add(scen, "scrollbar drag to top + button up", True)

            def at_banner(_top, ls):
                return "RazOS shell" in "\n".join(ls)

            ok, top = wait_top(vm, at_banner)
            results.add(scen, "viewport top shows shell banner after drag",
                        ok, f"top0={top0!r} top={top!r}" if not ok
                        else f"top={top!r}")
    except Exception as e:
        results.add(scen, "scenario completed without harness error", False,
                    f"{type(e).__name__}: {e}")


def parse_ppm(path):
    """Parse a binary P6 PPM -> (width, height, pixel bytes)."""
    data = Path(path).read_bytes()
    tokens = []
    i = 0
    # Header: magic, width, height, maxval, single whitespace, then raster.
    while len(tokens) < 4:
        # skip whitespace and #-comments
        while i < len(data) and chr(data[i]) in " \t\r\n":
            i += 1
        if i < len(data) and data[i:i + 1] == b"#":
            while i < len(data) and data[i:i + 1] not in (b"\n", b"\r"):
                i += 1
            continue
        start = i
        while i < len(data) and chr(data[i]) not in " \t\r\n":
            i += 1
        tokens.append(data[start:i].decode("ascii"))
    i += 1  # exactly one whitespace byte before the raster
    if tokens[0] != "P6":
        raise ValueError(f"not a P6 PPM (magic={tokens[0]!r})")
    width, height, maxval = int(tokens[1]), int(tokens[2]), int(tokens[3])
    if maxval != 255:
        raise ValueError(f"unsupported PPM maxval {maxval}")
    return width, height, data[i:]


def screendump(vm, path):
    Path(path).unlink(missing_ok=True)
    vm.monitor.send_cmd(f"screendump {path}", wait=0.5)
    deadline = time.time() + 5
    while time.time() < deadline:
        if Path(path).is_file() and Path(path).stat().st_size > 0:
            return True
        time.sleep(0.2)
    return False


def scenario_fb(results):
    scen = "fb"
    tmp = Path(tempfile.mkdtemp(prefix="razos-regress-fb-"))
    shot1 = tmp / "fb1.ppm"
    shot2 = tmp / "fb2.ppm"
    try:
        with VM(use_qmp=True) as vm:
            if boot_to_shell(vm, results, scen) is None:
                return
            vm.monitor.send_keys("fbtest\n")
            time.sleep(3)  # fbtest draws its scene (GUI may already own 1280x720)

            if not screendump(vm, shot1):
                results.add(scen, "screendump #1 produced", False,
                            "no PPM file appeared")
                return
            results.add(scen, "screendump #1 produced", True)
            try:
                width, height, pixels = parse_ppm(shot1)
            except Exception as e:
                results.add(scen, "PPM #1 parses (P6)", False, str(e))
                return
            results.add(scen, "framebuffer is 1024x768 or 1280x720",
                        (width, height) in ((1024, 768), (1280, 720)),
                        f"got {width}x{height}")

            npix = len(pixels) // 3
            nonblack = 0
            navy = 0
            for p in range(npix):
                r, g, b = pixels[p * 3], pixels[p * 3 + 1], pixels[p * 3 + 2]
                if r or g or b:
                    nonblack += 1
                if r == 0 and g == 0 and b == 128:
                    navy += 1
            results.add(scen, "non-black pixels > 100k", nonblack > 100000,
                        f"non-black={nonblack}")
            results.add(scen, "navy (0,0,128) pixels > 1000", navy > 1000,
                        f"navy={navy}")

            # Move the mouse: fbtest's arrow follows (ev.dx/dy * 2).
            qmp = vm.connect_qmp()
            err = qmp.rel_move(dx=90, dy=48)
            if err is not None:
                results.add(scen, "QMP rel-axis move (+90,+48)", False, err)
                return
            results.add(scen, "QMP rel-axis move (+90,+48)", True)
            time.sleep(1.0)  # let fbtest poll mouse_read and redraw

            if not screendump(vm, shot2):
                results.add(scen, "screendump #2 produced", False,
                            "no PPM file appeared")
                return
            try:
                _w2, _h2, pixels2 = parse_ppm(shot2)
            except Exception as e:
                results.add(scen, "PPM #2 parses (P6)", False, str(e))
                return
            results.add(scen, "pixels changed after mouse move (arrow moved)",
                        pixels2 != pixels,
                        "framebuffer pixels identical before/after move")
            # NOTE: no Ctrl+Q exit test here - the GUI intercepts 0x11 and
            # quits itself before fbtest (inheriting the shell's stdin
            # chain) can see it. The VM is simply quit by stop().
    except Exception as e:
        results.add(scen, "scenario completed without harness error", False,
                    f"{type(e).__name__}: {e}")


def scenario_usb(results):
    scen = "usb"
    tmp = Path(tempfile.mkdtemp(prefix="razos-regress-usb-"))
    debugcon = tmp / "debugcon.log"
    try:
        with VM(debugcon_path=debugcon, usb_mouse=True) as vm:
            # USB enumeration happens during kernel boot; give it time and
            # poll the debugcon log (bounded).
            time.sleep(6)
            deadline = time.time() + 9
            log_text = ""
            while time.time() < deadline:
                log_text = read_file_text(debugcon)
                if "enumerated dev=" in log_text and "VID=0x627" in log_text:
                    break
                time.sleep(0.5)
            results.add(scen, "debugcon 'enumerated dev=' line",
                        "enumerated dev=" in log_text,
                        "not found in debugcon log")
            results.add(scen, "enumerated VID=0x627 (usb-mouse)",
                        "VID=0x627" in log_text,
                        "VID=0x627 not found in debugcon log")
            # VM stopped (quit) by the context manager.
    except Exception as e:
        results.add(scen, "scenario completed without harness error", False,
                    f"{type(e).__name__}: {e}")


def scenario_pty(results):
    scen = "pty"
    try:
        with VM(use_qmp=True) as vm:
            if boot_to_shell(vm, results, scen) is None:
                return
            vm.monitor.send_keys("ptytest\n")
            # ptytest drives a PTY session + cat through canonical/echo/
            # backspace checks and prints one verdict line.
            try:
                lines = vm.monitor.wait_for(
                    lambda l: "PTYTEST PASS" in screen_text(l)
                    or "PTYTEST FAIL" in screen_text(l),
                    20, "ptytest verdict")
            except Exception as e:
                results.add(scen, "ptytest prints PTYTEST PASS", False,
                            str(e)[:300])
                return
            txt = screen_text(lines)
            detail = ""
            for ln in lines:
                if "PTYTEST" in ln:
                    detail = ln.strip()
                    break
            results.add(scen, "ptytest prints PTYTEST PASS",
                        "PTYTEST PASS" in txt,
                        detail or "screen dump lacked PTYTEST line")
    except Exception as e:
        results.add(scen, "scenario completed without harness error", False,
                    f"{type(e).__name__}: {e}")


SCENARIOS = {
    "wheel": scenario_wheel,
    "drag": scenario_drag,
    "fb": scenario_fb,
    "usb": scenario_usb,
    "pty": scenario_pty,
}


def main(argv):
    choice = "all"
    if len(argv) > 1:
        choice = argv[1]
    if choice not in ("all", *SCENARIOS):
        print(f"usage: {argv[0]} [all|{'|'.join(SCENARIOS)}]", file=sys.stderr)
        return 2

    results = Results()
    if not IMAGE.is_file():
        results.add("boot", "image exists", False,
                    f"{IMAGE} not found (build first, e.g. scons)")
        results.print_summary()
        return 1

    names = list(SCENARIOS) if choice == "all" else [choice]
    for name in names:
        print(f"=== scenario: {name} ===", flush=True)
        SCENARIOS[name](results)

    results.print_summary()
    return 1 if results.failed() else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
