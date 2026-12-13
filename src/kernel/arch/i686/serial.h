#pragma once
#include <stdint.h>
#include <stddef.h>

// 16550-compatible UART driver for COM1 (0x3F8). Polled TX, IRQ4 RX into a
// small ring buffer. Works with QEMU's `-serial` and real hardware.

#define SERIAL_BUFFER_SIZE  256

#define SERIAL_COM1_PORT    0x3F8

#include <arch/i686/isr.h>

void serial_initialize(void);
void serial_irq_handler(Registers* regs);

size_t serial_read(uint8_t* data, size_t size);
size_t serial_write(const uint8_t* data, size_t size);
size_t serial_available(void);
void serial_flush(void);

// Blocking single-character output (used before interrupts are up).
void serial_putc(char c);

// Blocking NUL-terminated string output.
void serial_puts(const char* str);
