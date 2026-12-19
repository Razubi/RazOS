#!/bin/bash

QEMU_ARGS="-S -gdb stdio -m 64"

if [ "$#" -le 1 ]; then
    echo "Usage: ./debug.sh <image_type> <image>"
    exit 1
fi

case "$1" in
    "floppy")   QEMU_ARGS="${QEMU_ARGS} -drive file=$PWD/$2,format=raw,if=floppy"
    ;;
    "disk")     QEMU_ARGS="${QEMU_ARGS} -drive file=$PWD/$2,format=raw,if=ide"
    ;;
    *)          echo "Unknown image type $1."
                exit 2
esac

# b *0x7c00
# layout asm
# Create the directory if a fresh clone doesn't have it.
mkdir -p .vscode
cat > .vscode/.gdb_script.gdb << EOF
    symbol-file $PWD/build/i686_debug/kernel/kernel.elf
    set disassembly-flavor intel
    target remote | qemu-system-i386 $QEMU_ARGS
EOF

gdb -x .vscode/.gdb_script.gdb
