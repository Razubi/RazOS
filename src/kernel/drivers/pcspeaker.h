#pragma once
#include <stdint.h>

// Simple PC speaker driver (PIT channel 2 + port 0x61).
void pcspeaker_init(void);
void pcspeaker_on(uint32_t freq_hz);
void pcspeaker_off(void);
void pcspeaker_beep(uint32_t freq_hz, uint32_t duration_ms);
