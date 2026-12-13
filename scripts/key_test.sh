#!/bin/bash
W=/mnt/c/Users/matth/AppData/Local/Temp/opencode/wsltmp
SOCK="$W/qmon"

python3 /mnt/c/Users/matth/AppData/Local/Temp/opencode/sendkey.py "$SOCK" "$1"
python3 /mnt/c/Users/matth/AppData/Local/Temp/opencode/render.py "$SOCK"
