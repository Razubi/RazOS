#!/bin/bash
rm -f /tmp/opencode/qtrace.log
setsid qemu-system-i386 -m 64 -display none \
  -monitor unix:/tmp/qmon3,server,nowait \
  -trace ps2_put_keycode=on,ps2_read_data=on > /tmp/opencode/qtrace.log 2>&1 &
echo started
