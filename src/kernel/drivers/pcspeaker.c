#include "pcspeaker.h"
#include <arch/i686/io.h>
#include <stdint.h>

#define PIT_CH2_PORT  0x42
#define PIT_CMD_PORT  0x43
#define PIT_CTRL_PORT 0x61
#define PIT_BASE_HZ   1193182u

void pcspeaker_init(void)
{
    pcspeaker_off();
}

void pcspeaker_on(uint32_t freq_hz)
{
    if (freq_hz < 20) freq_hz = 20;
    uint32_t div = PIT_BASE_HZ / freq_hz;
    if (div == 0) div = 1;
    if (div > 0xFFFF) div = 0xFFFF;

    // Channel 2, lobyte/hibyte, mode 3 (square wave)
    i686_outb(PIT_CMD_PORT, 0xB6);
    i686_outb(PIT_CH2_PORT, (uint8_t)(div & 0xFF));
    i686_outb(PIT_CH2_PORT, (uint8_t)((div >> 8) & 0xFF));

    uint8_t ctrl = i686_inb(PIT_CTRL_PORT);
    if ((ctrl & 0x03) != 0x03)
        i686_outb(PIT_CTRL_PORT, ctrl | 0x03);
}

void pcspeaker_off(void)
{
    uint8_t ctrl = i686_inb(PIT_CTRL_PORT);
    i686_outb(PIT_CTRL_PORT, ctrl & 0xFC);
}

void pcspeaker_beep(uint32_t freq_hz, uint32_t duration_ms)
{
    (void)duration_ms; // non-blocking; caller controls duration via off/stop
    if (freq_hz == 0)
    {
        pcspeaker_off();
        return;
    }
    pcspeaker_on(freq_hz);
}
