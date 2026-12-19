#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMG="${1:-$ROOT/build/i686_debug/image.img}"
QEMU="${QEMU:-qemu-system-i386}"
MON_PORT="${MON_PORT:-45454}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-20}"
CMD_TIMEOUT="${CMD_TIMEOUT:-10}"

if [[ ! -f "$IMG" ]]; then
  echo "Image not found: $IMG" >&2
  exit 1
fi

TMPDIR="$(mktemp -d)"
MON_LOG="$TMPDIR/monitor.log"
SER="$TMPDIR/serial.log"
VGA="$TMPDIR/vga.txt"
PY="$TMPDIR/smoke.py"

# Convert paths for native Windows tools (mingw QEMU / Windows Python) when running under MSYS/Cygwin.
to_native_path() {
  if command -v cygpath >/dev/null 2>&1; then
    cygpath -w "$1"
  else
    printf '%s\n' "$1"
  fi
}
SER_NATIVE="$(to_native_path "$SER")"
IMG_NATIVE="$(to_native_path "$IMG")"
VGA_NATIVE="$(to_native_path "$VGA")"
PY_NATIVE="$(to_native_path "$PY")"

cleanup() {
  if [[ -n "${QPID:-}" ]] && kill -0 "$QPID" 2>/dev/null; then
    kill "$QPID" 2>/dev/null || true
    wait "$QPID" 2>/dev/null || true
  fi
  rm -rf "$TMPDIR"
}
trap cleanup EXIT

cat > "$PY" <<'PY'
import socket, sys, time, re, os

host = sys.argv[1]
port = int(sys.argv[2])
vga_path = sys.argv[3]
boot_timeout = float(sys.argv[4])
cmd_timeout = float(sys.argv[5])
# Optional: hex address of kernel g_ShadowCells (text frame mirror). In
# framebuffer graphics mode the 0xb8000 aperture reads back 0xFF garbage,
# so fall back to the shadow, whose byte layout matches the text buffer.
shadow_addr = sys.argv[6] if len(sys.argv) > 6 and sys.argv[6] != "0" else None

def connect():
    deadline = time.time() + 10
    last = None
    while time.time() < deadline:
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.connect((host, port))
            s.settimeout(0.5)
            try:
                s.recv(4096)
            except Exception:
                pass
            return s
        except Exception as e:
            last = e
            time.sleep(0.2)
    raise RuntimeError(f"could not connect to monitor {host}:{port}: {last}")

s = connect()

def send_cmd(c, wait=0.25):
    s.sendall((c + '\n').encode())
    time.sleep(wait)
    data = b''
    while True:
        try:
            d = s.recv(65536)
            if not d:
                break
            data += d
        except Exception:
            break
    return data

def _dump_bytes(addr):
    raw = send_cmd('xp /4000bx %s' % addr, wait=0.35)
    b = raw.decode('latin1', errors='ignore')
    out = []
    for m in re.finditer(r'[0-9a-fA-F]+:\s*((?:0x[0-9a-fA-F]+\s*)+)', b):
        for hx in re.finditer(r'0x([0-9a-fA-F]+)', m.group(1)):
            out.append(int(hx.group(1), 16))
    return out

def dump_vga():
    # Read enough bytes for 80x25 text cells (2 bytes each) = 4000 bytes.
    bytes_list = _dump_bytes('0xb8000')
    if shadow_addr and bytes_list.count(0xFF) > 3000:
        # Graphics mode: text aperture reads back 0xFF; use the kernel
        # shadow frame instead (same char/attr byte layout).
        bytes_list = _dump_bytes(shadow_addr)
    # Each VGA cell is [char, attr]
    chars = []
    for i in range(0, min(len(bytes_list), 4000), 2):
        ch = bytes_list[i]
        if 32 <= ch < 127:
            chars.append(chr(ch))
        elif ch == 0:
            chars.append(' ')
        else:
            chars.append('.')
    # 80 columns x 25 rows
    lines = []
    for row in range(25):
        line = ''.join(chars[row*80:(row+1)*80]).rstrip()
        lines.append(line)
    # trim trailing empty lines for display, but keep full for matching
    return lines

def screen_text(lines):
    # join with \n, also provide a compact form
    return '\n'.join(lines)

def last_nonempty(lines):
    for line in reversed(lines):
        if line.strip():
            return line
    return ''

def save_vga(lines):
    with open(vga_path, 'w', newline='\n') as f:
        f.write(screen_text(lines).rstrip() + '\n')

def wait_for(predicate, timeout, label):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        last = dump_vga()
        if predicate(last):
            return last
        time.sleep(0.3)
    save_vga(last if last is not None else [])
    raise AssertionError(f"timeout waiting for {label}\n--- VGA ---\n{screen_text(last or [])}")

KEYMAP = {
    ' ': 'spc',
    '/': 'slash',
    '.': 'dot',
    '-': 'minus',
    '_': 'shift-minus',
    ':': 'shift-semicolon',
    '=': 'equal',
    '\n': 'ret',
    # Shell operators (US layout): exercise pipelines and redirection.
    '|': 'shift-backslash',
    '>': 'shift-dot',
    '<': 'shift-comma',
    ';': 'semicolon',
    '&': 'shift-7',
    "'": 'apostrophe',
    '"': 'shift-apostrophe',
    '\\': 'backslash',
    '\t': 'tab',
}

def send_keys(text):
    for ch in text:
        if 'a' <= ch <= 'z':
            key = ch
        elif 'A' <= ch <= 'Z':
            key = 'shift-' + ch.lower()
        elif '0' <= ch <= '9':
            key = ch
        elif ch in KEYMAP:
            key = KEYMAP[ch]
        else:
            raise RuntimeError(f"no key mapping for char: {ch!r}")
        send_cmd(f'sendkey {key}', wait=0.05)
    # small settle time so the shell can echo/process
    time.sleep(0.15)

def run_command(cmd, expect, timeout=cmd_timeout, label=None):
    label = label or f"command {cmd!r}"
    before = screen_text(dump_vga())
    send_keys(cmd + '\n')

    def ok(lines):
        txt = screen_text(lines)
        if txt == before:
            return False
        has_expect = all(e in txt for e in expect) if isinstance(expect, (list, tuple)) else (expect in txt)
        if not has_expect:
            return False
        # Ensure the shell is back at a prompt. Under the GUI boot, shell
        # output is rendered inside the terminal window; a '$' prompt line is
        # followed by scrollbar/frame cells, so check for '$' rather than
        # end-of-line. (Prompt is '<cwd>$ '.)
        return any('$' in line for line in lines)

    lines = wait_for(ok, timeout, label)
    save_vga(lines)
    return lines

results = []

def test(name, fn):
    try:
        fn()
        results.append((name, True, ''))
        print(f"PASS: {name}")
    except Exception as e:
        results.append((name, False, str(e)))
        print(f"FAIL: {name}")
        print(str(e))

# --- Boot / banner ---
def t_boot():
    # The desktop boots with the Terminal window open and focused.
    wait_for(lambda l: any('Manta' in line for line in l), boot_timeout, 'desktop')
    lines = wait_for(lambda l: any('$' in line for line in l), boot_timeout, 'shell prompt')
    txt = screen_text(lines)
    # The kernel prints 'RazOS v0.1' before the GUI runs; the GUI then clears
    # the screen, so check the GUI + shell content rather than the banner.
    if 'RazOS Terminal' not in txt:
        raise AssertionError(f"missing GUI title 'RazOS Terminal'\n--- VGA ---\n{txt}")
    if 'RazOS shell' not in txt:
        raise AssertionError(f"missing shell banner 'RazOS shell'\n--- VGA ---\n{txt}")
    save_vga(lines)

test('boot banner + shell prompt', t_boot)

# --- Interactive command checks ---
# Only run command tests if boot succeeded (we need a live prompt).
boot_ok = results and results[0][1]

if boot_ok:
    # Use markers that remain visible in the 80x25 VGA buffer (long output scrolls).
    test('help shows commands', lambda: run_command('help', ['Operators:', 'exit - Exit the shell']))
    test('mem shows memory info', lambda: run_command('mem', 'Memory:'))
    test('ps shows process list', lambda: run_command('ps', ['PID', 'shell']))
    test('uname shows OS name', lambda: run_command('uname', 'RazOS i686'))
    test('ls /bin shows binaries', lambda: run_command('ls /bin', '.elf'))
    test('cat /test.txt shows file contents', lambda: run_command('cat /test.txt', 'Hello'))
    test('unknown command reports error', lambda: run_command('badxyz', 'command not found'))

    # filesystem mutation tests (safe because QEMU runs with -snapshot)
    def fs_roundtrip():
        run_command('mkdir /smktst', '$', label='mkdir /smktst')
        run_command('touch /smktst/a.txt', '$', label='touch /smktst/a.txt')
        run_command('ls /smktst', 'a.txt', label='ls /smktst')
        run_command('cd /smktst', '/smktst', label='cd /smktst')  # prompt/path will include /smktst
        run_command('pwd', '/smktst', label='pwd after cd')
        run_command('rm /smktst/a.txt', '$', label='rm /smktst/a.txt')
        run_command('cd /', '$', label='cd /')
        run_command('pwd', '/', label='pwd back at root')

    test('fs roundtrip (mkdir/touch/ls/rm/cd/pwd)', fs_roundtrip)

    def run_program():
        # Validate spawn + ELF load + user output, and that waitpid returns
        # to the shell after the user ELF exits. Keep this LAST.
        before = screen_text(dump_vga())
        send_keys('run /bin/date.elf\n')
        def ok(lines):
            txt = screen_text(lines)
            if txt == before:
                return False
            return ('[shell] started pid' in txt) and ('RazOS uptime:' in txt)
        lines = wait_for(ok, 15, 'run /bin/date.elf output')
        save_vga(lines)

    test('user pointer validation survives bad pointers',
         lambda: run_command('run /bin/badptr.elf', 'BADPTR PASS', timeout=20,
                             label='bad pointer test'))

    test('run /bin/date.elf spawns and produces output', run_program)

    # Shell language features (operators now mapped in KEYMAP above).
    test('pipeline echo | cat',
         lambda: run_command('echo PIPEMARK | cat', ['PIPEMARK'], label='pipeline echo | cat'))

    def redirection():
        run_command('echo REDIRMARK > /redirtest.txt', '$', label='write > /redirtest.txt')
        run_command('cat /redirtest.txt', ['REDIRMARK'], label='cat redirected file')
    test('redirection > and cat', redirection)

    def sequencing():
        run_command('echo SEQA; echo SEQB', ['SEQA', 'SEQB'], label='sequencing with ;')
    test('sequencing with ;', sequencing)

    def dev_nodes():
        run_command('ls /dev', ['null', 'serial', 'random'], label='ls /dev')
        run_command('echo DEVNULL > /dev/null', '$', label='write > /dev/null')
        run_command('cat /dev/null', '$', label='cat /dev/null')
        run_command('echo DEVZERO > /dev/zero', '$', label='write > /dev/zero')
    test('/dev pseudo-devices', dev_nodes)

    def tmp_proc():
        run_command('echo TMPMARK > /tmp/f.txt', '$', label='write /tmp/f.txt')
        run_command('cat /tmp/f.txt', ['TMPMARK'], label='cat /tmp/f.txt')
        run_command('ls /tmp', 'f.txt', label='ls /tmp')
        run_command('cat /proc/version', 'RazOS v0.1 i686', label='cat /proc/version')
        run_command('cat /proc/meminfo', 'MemTotal:', label='cat /proc/meminfo')
        run_command('cat /proc/ps', 'PID', label='cat /proc/ps')
    test('tmpfs and procfs', tmp_proc)
else:
    print('SKIP: interactive tests because boot failed')

# Quit QEMU cleanly
try:
    send_cmd('quit', wait=0.2)
except Exception:
    pass
try:
    s.close()
except Exception:
    pass

passed = sum(1 for _,ok,_ in results if ok)
failed = sum(1 for _,ok,_ in results if not ok)
print(f"---")
print(f"SMOKE RESULTS: {passed} passed, {failed} failed")
if failed:
    # Print last VGA for debugging
    try:
        lines = dump_vga()
        save_vga(lines)
        print('--- LAST VGA ---')
        print(screen_text(lines))
    except Exception:
        pass
    sys.exit(1)
else:
    sys.exit(0)
PY

# Pick python
if command -v python3 >/dev/null 2>&1; then
  PYTHON=python3
elif command -v python >/dev/null 2>&1; then
  PYTHON=python
else
  echo "python3/python not found" >&2
  exit 1
fi

# Pick a free ephemeral port (avoid Windows TIME_WAIT issues from bind-probe-then-reuse).
MON_PORT="$($PYTHON - <<'PY'
import socket
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', 0))
print(s.getsockname()[1])
s.close()
PY
)"

echo "Using image: $IMG"
echo "Using monitor port: $MON_PORT"

QEMU_LOG="$TMPDIR/qemu.log"
"$QEMU" -m 64 \
  -drive "file=$IMG_NATIVE,format=raw,if=ide" \
  -display none \
  -serial "file:$SER_NATIVE" \
  -monitor "tcp:127.0.0.1:${MON_PORT},server,nowait" \
  -snapshot \
  >"$QEMU_LOG" 2>&1 &
QPID=$!

# Give QEMU a moment to start listening
sleep 1

# Locate kernel g_ShadowCells for the framebuffer-mode dump fallback.
SHADOW_ARG=0
KELF="$(dirname "$IMG")/kernel/kernel.elf"
if command -v nm >/dev/null 2>&1 && [[ -f "$KELF" ]]; then
  SHADOW_HEX="$(nm "$KELF" 2>/dev/null | grep ' g_ShadowCells$' | awk '{print $1}')"
  if [[ -n "$SHADOW_HEX" ]]; then
    SHADOW_ARG="0x$SHADOW_HEX"
    echo "Shadow frame at $SHADOW_ARG (fallback if text buffer is unreadable)"
  fi
fi

set +e
"$PYTHON" "$PY_NATIVE" 127.0.0.1 "$MON_PORT" "$VGA_NATIVE" "$BOOT_TIMEOUT" "$CMD_TIMEOUT" "$SHADOW_ARG"
RC=$?
set -e

if [[ -f "$SER" && -s "$SER" ]]; then
  echo "--- serial log tail ---"
  tail -n 20 "$SER" || true
fi

if [[ "${RC}" -ne 0 && -f "$QEMU_LOG" && -s "$QEMU_LOG" ]]; then
  echo "--- qemu log tail ---"
  tail -n 40 "$QEMU_LOG" || true
fi

exit $RC
