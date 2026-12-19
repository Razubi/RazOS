#!/bin/bash
rm -f /tmp/opencode/qtest.log
setsid qemu-system-i386 -m 64 -display none -monitor unix:/tmp/qmon2,server,nowait -d int > /tmp/opencode/qtest.log 2>&1 &
echo started
