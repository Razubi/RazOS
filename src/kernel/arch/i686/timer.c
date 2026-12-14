#include "timer.h"
#include <arch/i686/io.h>
#include <arch/i686/irq.h>
#include <arch/i686/i8259.h>
#include <scheduler/scheduler.h>
#include <debug.h>

#define MODULE              "TIMER"

#define PIT_CHANNEL         0
#define PIT_CLOCK_HZ       1193182   // 8253/8254 timer clock
#define PIT_CONTROL_PORT   0x43
#define PIT_COUNTER_PORT   0x40

void i686_Timer_Initialize(uint32_t frequencyHz)
{
    // Validate/clamp: 0 would divide by zero; reload must fit in 16 bits
    // (65536 is encodable as 0, but keep the divisor range explicit).
    if (frequencyHz == 0)
        frequencyHz = 100;
    if (frequencyHz > PIT_CLOCK_HZ)
        frequencyHz = PIT_CLOCK_HZ;
    uint32_t reload = (PIT_CLOCK_HZ + frequencyHz / 2) / frequencyHz;

    if (reload == 0)
        reload = 1;
    if (reload > 65536)
        reload = 65536;

    // Program channel 0 as mode 3 (square wave) with lobyte/hibyte access.
    // Send the control word first: data-port writes are only latched as a
    // 16-bit reload once the channel's access mode is selected.
    i686_outb(PIT_CONTROL_PORT, 0x36);
    i686_outb(PIT_COUNTER_PORT, (uint8_t)(reload & 0xFF));
    i686_outb(PIT_COUNTER_PORT, (uint8_t)((reload >> 8) & 0xFF));

    // Register the timer tick through the generic IRQ dispatcher (IRQ0), not
    // directly on vector 0x20: i686_IRQ_Handler sends the EOI after the
    // handler. Registering on the raw vector bypasses that EOI and leaves
    // IRQ0 in service after the first tick, stopping all timer preemption.
    i686_IRQ_RegisterHandler(0, i686_Timer_Tick);

    // enable the timer interrupt line (IRQ0) on the PIC
    i8259_GetDriver()->Unmask(0);
}

void i686_Timer_Tick(Registers* regs)
{
    (void)regs;
    // The generic IRQ dispatcher (i686_IRQ_Handler) already sends EOI for
    // this IRQ; a second EOI here can clear another IRQ's in-service bit.
    Scheduler_Tick();
}
