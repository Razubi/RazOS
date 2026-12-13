#pragma once
#include <stdint.h>
#include <arch/i686/isr.h>

void i686_Timer_Initialize(uint32_t frequencyHz);
void i686_Timer_Tick(Registers* regs);
