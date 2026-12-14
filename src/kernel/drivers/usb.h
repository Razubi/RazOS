#pragma once

// UHCI host-controller bring-up, enumeration and USB HID boot-device
// support (mouse -> mouse_feed_relative, keyboard -> keyboard_enqueue_byte).
// Called once from HAL_Initialize() after PS/2 mouse init; failure is
// non-fatal and every wait is bounded, so boot never hangs on USB.
void usb_initialize(void);

// Cooperative poll fallback: services completed HID interrupt IN TDs and
// resubmits the next one. Primary delivery is the UHCI IRQ11 handler
// (registered in usb_initialize); callers with an idle/yield hook should
// also call this from there (e.g. the SYS_YIELD path in isr.c/scheduler)
// in case IRQ11 does not fire on a given machine/QEMU config. Bounded and
// re-entrancy-guarded; safe to call when no HID device is present.
void usb_poll_hid(void);
