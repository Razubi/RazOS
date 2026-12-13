#include "hal.h"
#include <arch/i686/gdt.h>
#include <arch/i686/idt.h>
#include <arch/i686/isr.h>
#include <arch/i686/irq.h>
#include <arch/i686/vga_text.h>
#include <arch/i686/timer.h>
#include <drivers/keyboard.h>
#include <drivers/mouse.h>
#include <drivers/usb.h>
#include <arch/i686/serial.h>

void HAL_Initialize()
{
    VGA_clrscr();
    i686_GDT_Initialize();
    i686_IDT_Initialize();
    i686_ISR_Initialize();
    i686_IRQ_Initialize();
    i686_Timer_Initialize(100);

    // Character devices: keyboard feeds stdin (fd 0) via IRQ1, COM1 is
    // available as fd 4 via IRQ4. Order matters: IRQ machinery must already
    // be up before either driver registers its handler.
    keyboard_initialize();
    mouse_initialize();
    usb_initialize(); // after PS/2 so keyboard/mouse keep working if USB stalls
    serial_initialize();
}
