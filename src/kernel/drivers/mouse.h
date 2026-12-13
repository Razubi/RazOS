#pragma once
#include <stdint.h>
#include <arch/i686/isr.h>
#include <syscall/syscall.h>

// PS/2 auxiliary (mouse) driver. Uses IRQ12 and the i8042 second port.
// Tracks an absolute text-cell position (80x25), relative deltas, button
// state, and wheel movement. Wheel events are also delivered to the
// keyboard ring as sentinel bytes (0x8A = up, 0x8B = down) so text-mode
// readers (the shell line editor) can scroll with the wheel -- but only
// while no frame owner (GUI) is active (VGA_FrameOwnerActive() == 0).
// With a frame owner active, one wheel tick reaches exactly one consumer:
// it is delivered only via SyscallMouseEvent.wheel (SYS_MOUSE).

void mouse_initialize(void);
void mouse_irq_handler(Registers* regs);

// Non-blocking event poll: returns 1 and fills *out if movement/wheel/button
// state changed since the last poll, else 0. Fills out->pressed/out->released
// with the button edge masks (bit0=left, bit1=right, bit2=middle) accumulated
// since the last poll; both are cleared by the poll. out->buttons remains the
// currently-held state.
int mouse_poll(SyscallMouseEvent* out);
