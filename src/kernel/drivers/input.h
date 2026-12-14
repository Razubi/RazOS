#pragma once
#include <stdint.h>
#include <syscall/syscall.h>

// Unified input event queue (SYS_INPUT_NEXT). Producers (keyboard IRQ1
// funnel, PS/2 + USB mouse feed) enqueue here; consumers dequeue one event
// at a time. Fixed 256-event ring; on overflow the newest event is dropped
// and counted (input_dropped_count), never blocks the producer (IRQ-safe).

#define INPUT_QUEUE_SIZE 256

void input_initialize(void);

// Enqueue a KEY event: `key` is the byte delivered to the keyboard ring
// (ASCII/control byte or a sentinel >= 0x80, incl. wheel sentinels).
void input_enqueue_key(uint8_t key);

// Enqueue a MOUSE event with the post-packet snapshot: x/y absolute cells,
// dx/dy raw counts of that packet (dy positive = down), wheel delta,
// current button state and this-packet press/release edge masks.
void input_enqueue_mouse(int x, int y, int dx, int dy, int wheel,
                         int buttons, int pressed, int released);

// Dequeue the oldest event into *out. Returns 1 if filled, 0 if empty.
int input_next(InputEvent* out);

// Number of events dropped on overflow since boot (debug/telemetry).
uint32_t input_dropped_count(void);
