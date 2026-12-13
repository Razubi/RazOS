# Update A-0.1 — display/input architecture

This note records the A-0.1 invariants and the framebuffer/USB follow-up.
The main GUI runs in VGA text mode; the framebuffer is opt-in per task.

## Invariants

- One presentation owner: the GUI composes an 80x25 `SyscallFrame` and
  presents it via `SYS_PRESENT_FRAME`; the kernel diff-copies it to VGA
  text memory against a shadow buffer and sets the hardware cursor once
  per frame.
- Wheel has exactly one consumer in GUI mode (`SYS_MOUSE`); the keyboard
  ring wheel sentinels are suppressed while a frame owner is active.
- Mouse position is kernel-authoritative (`ev.x/ev.y`); counts are host
  pixels scaled by the native text-cell size (9x16).
- There is no pointer highlight/overlay in text mode. Pointer position is
  tracked for click/scrollbar hit-testing only.
- Terminal sessions are PTY-like pipe pairs with stored winsize/termios
  flags (no full line discipline).

## Framebuffer (VBE DISPI, QEMU/Bochs std VGA)

- Kernel driver: `src/kernel/drivers/framebuffer.c` (`fb_probe`,
  `fb_enable`, `fb_put_pixel`, `fb_fill_rect`, `fb_blit`).
- Syscalls: `SYS_FB_INFO` (38), `SYS_FB_ENABLE` (39; mode 0 = 1024x768x32,
  1 = 1280x720x32, -1 = disable and restore text), `SYS_FB_BLIT` (40;
  user `uint32_t` pixels, `0x00RRGGBB`, clipped).
- User wrappers: `fb_info`/`fb_enable`/`fb_blit` in libuser.
- The LFB is mapped supervisor-only into the master and caller page
  directories; user tasks reach it only through blit copies. While a mode
  is set, pointer events are delivered only to the enabling task.
- Demo: `fbtest` (`run fbtest` in the shell; Ctrl+Q exits and restores
  text mode). It draws gradient/window graphics and a pixel arrow cursor
  driven by `mouse_read` deltas.

## USB (PCI + UHCI, enumeration only)

- `src/kernel/drivers/pci.c`: config-space access and device/class search.
- `src/kernel/drivers/usb.c`: UHCI controller reset/run, root-hub port
  reset/enable, and endpoint-0 control transfers (pre-read descriptor for
  `bMaxPacketSize0`, `SET_ADDRESS`, chunked `GET_DESCRIPTOR`). Verified
  against QEMU `-usb -device usb-mouse` (VID 0x0627, PID 0x0001).
- Not yet implemented: hubs beyond the root hub, endpoint configuration,
  HID interrupt polling. PS/2 keyboard/mouse remain the input drivers.

## Verification performed

- `scripts/smoke_test.sh`: 10 passed (debug and release images).
- Framebuffer: `fbtest` under QEMU, monitor `screendump` analyzed
  (1024x768, expected colors), pixel arrow moved via QMP relative-axis
  events.
- USB: boot QEMU with `-usb -device usb-mouse`, debug log shows
  enumeration through `VID/PID` (see `[USB]` lines on `debugcon`).
- Wheel/pointer: VNC/QMP injection verified both wheel directions,
  pixel-accurate highlight (pre-removal) tracking, and scrollbar drag.
