#pragma once
#include <stdint.h>
#include <stddef.h>
#include <arch/i686/isr.h>

// PS/2 keyboard driver. Uses IRQ1 (vector 0x21) and a small ring buffer so
// that keystrokes can be consumed by the VFS as fd 0 (stdin).

#define KEYBOARD_BUFFER_SIZE    1024

// Initialize the driver: flush the controller, register the IRQ1 handler and
// unmask the line on the PIC. Safe to call more than once (no-op afterwards).
void keyboard_initialize(void);

// IRQ1 handler. Do not call directly; registered with i686_IRQ_RegisterHandler.
void keyboard_irq_handler(Registers* regs);

// Read up to `size` decoded ASCII bytes into `data`. Returns the number of
// bytes actually read (0 when no input is pending).
size_t keyboard_read(uint8_t* data, size_t size);

// Number of bytes currently available in the input buffer.
size_t keyboard_available(void);

// Extended sentinel bytes delivered through the stdin ring for GUI-level
// shortcuts: 0x90 Alt+Tab, 0x91 Alt+Shift+Tab, 0x92 Alt+F4, 0x93 F10,
// 0x94 Ctrl+Shift+C (copy), 0x95 Ctrl+Shift+V (paste). Userspace keyboard
// codes also use 0x81..0x89 (arrows/Home/End/PgUp/PgDn/Delete) and mouse
// wheel 0x8A/0x8B.

// Drop all buffered keystrokes.
void keyboard_flush(void);

// Enqueue a raw byte into the stdin ring (used by the mouse driver to
// deliver wheel sentinels 0x8A (up) / 0x8B (down) to text-mode readers).
// The mouse driver only enqueues a sentinel while no frame owner (GUI) is
// active; with a frame owner active the wheel arrives solely via SYS_MOUSE.
// Ring semantics are otherwise unchanged.
void keyboard_enqueue_byte(uint8_t byte);

// Minimal console termios (SYS_IOCTL TCGETS/TCSETS on fd 0).
// Flags: ICANON=1 (line-buffered input), ECHO=2, ISIG=4 (Ctrl+C -> SIGINT
// instead of a 0x03 byte). Defaults are all clear (raw byte delivery).
uint32_t keyboard_termios_flags(void);
void keyboard_set_termios_flags(uint32_t flags);
