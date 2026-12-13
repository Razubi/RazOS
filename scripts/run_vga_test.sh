#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT" || exit 1

IMG="build/i686_debug/image.img"

if [[ ! -f "$IMG" ]]; then
  echo "Image not found: $IMG" >&2
  exit 1
fi

# Check the MBR boot signature: bytes 510/511 of sector 0 must be 0x55 0xAA.
IMG_PATH="$IMG" python3 - <<PY
import os
path = os.environ["IMG_PATH"]
with open(path, "rb") as f:
    data = f.read(512)
print("image sector0 size", len(data))
sig = data[510:512] if len(data) >= 512 else b""
print("bytes 510-511:", " ".join(f"{b:02x}" for b in sig))
if sig != b"\x55\xAA":
    print("FAIL: MBR 0x55AA signature missing at bytes 510-511", flush=True)
    raise SystemExit(1)
print("PASS: MBR 0x55AA signature at bytes 510-511", flush=True)
PY
