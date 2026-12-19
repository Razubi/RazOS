#!/usr/bin/env bash
# Launch /bin/arakio.elf from the RazOS shell and verify its output
# appears on screen. Mirrors smoke_test.sh's monitor-driven approach.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMG="${1:-$ROOT/build/i686_debug/image.img}"
QEMU="${QEMU:-qemu-system-i386}"

TMPDIR="$(mktemp -d)"
PY="$TMPDIR/arakio_test.py"
VGA="$TMPDIR/vga.txt"

cleanup() {
  if [[ -n "${QPID:-}" ]] && kill -0 "$QPID" 2>/dev/null; then
    kill "$QPID" 2>/dev/null || true
    wait "$QPID" 2>/dev/null || true
  fi
  rm -rf "$TMPDIR"
}
trap cleanup EXIT

# Shadow frame address (framebuffer mode makes 0xb8000 read back 0xFF).
SHADOW_ARG=0
KELF="$(dirname "$IMG")/kernel/kernel.elf"
if command -v nm >/dev/null 2>&1 && [[ -f "$KELF" ]]; then
  SHADOW_HEX="$(nm "$KELF" 2>/dev/null | grep ' g_ShadowCells$' | awk '{print $1}')"
  [[ -n "$SHADOW_HEX" ]] && SHADOW_ARG="0x$SHADOW_HEX"
fi

cat > "$PY" <<'PY'
import socket, sys, time, re

host, port = sys.argv[1], int(sys.argv[2])
shadow = sys.argv[3] if len(sys.argv) > 3 and sys.argv[3] != '0' else None

def connect():
    deadline = time.time() + 10
    while time.time() < deadline:
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.connect((host, port)); s.settimeout(0.5)
            try: s.recv(4096)
            except Exception: pass
            return s
        except Exception:
            time.sleep(0.2)
    raise RuntimeError('could not connect to monitor')

s = connect()

def send_cmd(c, wait=0.25):
    s.sendall((c + '\n').encode()); time.sleep(wait)
    data = b''
    while True:
        try:
            d = s.recv(65536)
            if not d: break
            data += d
        except Exception: break
    return data

def dump_vga():
    raw = send_cmd('xp /4000bx 0xb8000', wait=0.35).decode('latin1', 'ignore')
    out = []
    for m in re.finditer(r'[0-9a-fA-F]+:\s*((?:0x[0-9a-fA-F]+\s*)+)', raw):
        for hx in re.finditer(r'0x([0-9a-fA-F]+)', m.group(1)):
            out.append(int(hx.group(1), 16))
    if shadow and out.count(0xFF) > 3000:
        raw = send_cmd('xp /4000bx %s' % shadow, wait=0.35).decode('latin1', 'ignore')
        out = []
        for m in re.finditer(r'[0-9a-fA-F]+:\s*((?:0x[0-9a-fA-F]+\s*)+)', raw):
            for hx in re.finditer(r'0x([0-9a-fA-F]+)', m.group(1)):
                out.append(int(hx.group(1), 16))
    chars = []
    for i in range(0, min(len(out), 4000), 2):
        ch = out[i]
        chars.append(chr(ch) if 32 <= ch < 127 else (' ' if ch == 0 else '.'))
    return [''.join(chars[r*80:(r+1)*80]).rstrip() for r in range(25)]

def screen(lines): return '\n'.join(lines)

def wait_for(pred, timeout, label):
    deadline = time.time() + timeout
    last = []
    while time.time() < deadline:
        last = dump_vga()
        if pred(last): return last
        time.sleep(0.3)
    raise AssertionError('timeout waiting for %s\n--- VGA ---\n%s' % (label, screen(last)))

KEYMAP = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus', '\n': 'ret'}

def send_keys(text):
    for ch in text:
        if 'a' <= ch <= 'z': key = ch
        elif 'A' <= ch <= 'Z': key = 'shift-' + ch.lower()
        elif '0' <= ch <= '9': key = ch
        elif ch in KEYMAP: key = KEYMAP[ch]
        else: raise RuntimeError('no key mapping for %r' % ch)
        send_cmd('sendkey ' + key, wait=0.05)
    time.sleep(0.15)

# 1. Wait for the shell prompt
wait_for(lambda l: any('$' in x for x in l), 20, 'shell prompt')

# 2. Launch arakio
before = screen(dump_vga())
send_keys('run /bin/arakio.elf\n')

def has_arakio(lines):
    txt = screen(lines)
    return txt != before and 'ARAKIO' in txt and 'Turn' in txt

lines = wait_for(has_arakio, 20, 'arakio title screen')

# 3. Confirm the game keeps running (turn counter should advance)
def advancing(lines):
    txt = screen(lines)
    m = re.search(r'Turn (\d+)', txt)
    return m is not None and int(m.group(1)) >= 5

lines = wait_for(advancing, 30, 'arakio turn counter advancing')
print('PASS: arakio launched and is running')

# 4. Assign a task to settler 2 (keys '2' then 'g') and check the log line
send_keys('2g')
def task_assigned(lines):
    return 'Borin now GATHER' in screen(lines)

lines = wait_for(task_assigned, 10, 'task assignment feedback')
print('PASS: task assignment works')

# 5. Quit with 'q' and confirm we return to the shell
send_keys('q')
def back_to_shell(lines):
    return 'left the camp' in screen(lines)

lines = wait_for(back_to_shell, 10, 'arakio quit message')
print('PASS: arakio quits cleanly')
print('--- screen ---')
print(screen(lines))

try: send_cmd('quit', wait=0.2)
except Exception: pass
sys.exit(0)
PY

MON_PORT="$(python3 - <<'PY'
import socket
s = socket.socket(); s.bind(('127.0.0.1', 0)); print(s.getsockname()[1]); s.close()
PY
)"

echo "Using image: $IMG"
echo "Using monitor port: $MON_PORT"

"$QEMU" -m 64 \
  -drive "file=$IMG,format=raw,if=ide" \
  -display none \
  -monitor "tcp:127.0.0.1:${MON_PORT},server,nowait" \
  -snapshot \
  >"$TMPDIR/qemu.log" 2>&1 &
QPID=$!

sleep 1

set +e
python3 "$PY" 127.0.0.1 "$MON_PORT" "$SHADOW_ARG"
RC=$?
set -e

if [[ $RC -ne 0 ]]; then
  echo "--- qemu log tail ---"
  tail -n 40 "$TMPDIR/qemu.log" || true
fi

exit $RC
