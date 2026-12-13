import socket, sys, time, re

SOCK = sys.argv[1] if len(sys.argv) > 1 else "/tmp/qmon"
CMDS = sys.argv[2:] + ["xp /400cx 0xb8000"]

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(SOCK)
s.settimeout(1)

buf = b""
try:
    while b"qemu" not in buf.lower() and b"(qemu)" not in buf:
        data = s.recv(4096)
        if not data:
            break
        buf += data
except socket.timeout:
    pass

for c in CMDS:
    s.sendall(c.encode() + b"\n")
    time.sleep(0.3)

time.sleep(1)
s.settimeout(2)
try:
    while True:
        data = s.recv(65536)
        if not data:
            break
        buf += data
except socket.timeout:
    pass
s.close()

text = buf.decode("utf-8", "replace")
vals = []
for line in text.splitlines():
    m = re.match(r"^[0-9a-f]+:\s+(.*)$", line.strip())
    if not m:
        continue
    for t in m.group(1).split():
        m2 = re.match(r"^0x([0-9a-f]{8})$", t)
        if m2:
            vals.append(int(t[2:], 16))

cells = []
for v in vals:
    b = v.to_bytes(4, "little")
    for i in range(0, 4, 2):
        cells.append((b[i], b[i + 1]))

rows = []
cur = []
for c, a in cells:
    if c == 0 and a == 0:
        break
    ch = chr(c) if 32 <= c < 127 else " "
    cur.append(ch)
    if len(cur) == 80:
        rows.append("".join(cur))
        cur = []
if cur:
    rows.append("".join(cur))

for r in rows:
    print(r.rstrip())
