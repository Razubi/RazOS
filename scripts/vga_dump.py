import socket, sys, time

SOCK = sys.argv[1] if len(sys.argv) > 1 else "/tmp/qmon"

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

s.sendall(b"xp /400cx 0xb8000\n")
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
out = []
for line in text.splitlines():
    line = line.strip()
    if not line.startswith("0x"):
        continue
    toks = line.split()
    if len(toks) >= 2:
        for tok in toks[1:]:
            if len(tok) >= 8:
                out.append(tok[-8:])
print("".join(out))
