#!/usr/bin/env bash
# Boot RazOS headless, wait for the GUI desktop, capture the 80x25 text frame
# (char + attribute grid) to a file, then quit QEMU.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMG="${1:-$ROOT/build/i686_debug/image.img}"
OUT="${2:-$ROOT/gui_baseline.txt}"
QEMU="${QEMU:-qemu-system-i386}"

PORT=45991

"$QEMU" -m 64 \
  -drive "file=$IMG,format=raw,if=ide" \
  -display none \
  -monitor "tcp:127.0.0.1:${PORT},server,nowait" \
  -snapshot >/tmp/qcap.log 2>&1 &
QPID=$!
sleep 1

KELF="$(dirname "$IMG")/kernel/kernel.elf"
SHADOW=0
if command -v nm >/dev/null 2>&1 && [[ -f "$KELF" ]]; then
  HEX="$(nm "$KELF" 2>/dev/null | grep ' g_ShadowCells$' | awk '{print $1}' || true)"
  [[ -n "$HEX" ]] && SHADOW="0x$HEX"
fi

python3 - "$PORT" "$SHADOW" "$OUT" <<'PY'
import socket, sys, time, re
port, shadow, out = sys.argv[1], sys.argv[2], sys.argv[3]
s = socket.socket()
for _ in range(50):
    try:
        s.connect(('127.0.0.1', int(port))); break
    except Exception:
        time.sleep(0.2)
s.settimeout(0.3)
try: s.recv(4096)
except Exception: pass

def send(c, wait=0.35):
    s.sendall((c+'\n').encode()); time.sleep(wait)
    d=b''
    while True:
        try:
            x=s.recv(65536)
            if not x: break
            d+=x
        except Exception: break
    return d.decode('latin1','ignore')

def dump(addr):
    raw=send('xp /4000bx %s'%addr, 0.35)
    out=[]
    for m in re.finditer(r'[0-9a-fA-F]+:\s*((?:0x[0-9a-fA-F]+\s*)+)', raw):
        for hx in re.finditer(r'0x([0-9a-fA-F]+)', m.group(1)):
            out.append(int(hx.group(1),16))
    return out

def screen():
    b=dump('0xb8000')
    if shadow!='0' and b.count(0xFF)>3000: b=dump(shadow)
    # VGA cell layout is [char, attr] pairs; only even bytes are characters.
    ch=[chr(b[i]) if 32<=b[i]<127 else ' ' for i in range(0,min(len(b),4000),2)]
    at=['%02X'%b[i] for i in range(1,min(len(b),4000),2)]
    txt='\n'.join(''.join(ch[r*80:(r+1)*80]).rstrip() for r in range(25))
    attrs='\n'.join(' '.join(at[r*80:(r+1)*80]) for r in range(25))
    return txt, attrs

deadline=time.time()+25
txt=attrs=''
while time.time()<deadline:
    txt, attrs = screen()
    if 'Manta' in txt and '$' in txt:
        break
    time.sleep(0.3)
else:
    print('TIMEOUT waiting for desktop'); print(txt); sys.exit(1)

with open(out,'w',newline='\n') as f: f.write(txt.rstrip()+'\n')
with open(out+'.attr','w',newline='\n') as f: f.write(attrs.rstrip()+'\n')
print('Captured to', out)
PY

python3 - "$PORT" <<'PY'
import socket, sys, time
s=socket.socket(); s.connect(('127.0.0.1',int(sys.argv[1])))
s.sendall(b'quit\n'); time.sleep(0.2); s.close()
PY
kill "$QPID" 2>/dev/null || true
wait "$QPID" 2>/dev/null || true
