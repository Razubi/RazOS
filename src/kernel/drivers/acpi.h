#pragma once
#include <stdint.h>

// Minimal ACPI support: locate the RSDP/FADT (and DSDT) and use them for
// power management (shutdown / reboot). All tables live in the identity map.
//
// acpi_initialize() is safe to call once at boot; it is best-effort and never
// fatal (returns 0 when ACPI tables were found, -1 otherwise). The power
// functions always terminate the machine: with ACPI they request S5/reset,
// otherwise they fall back to QEMU debug-exit, the 8042 reset line, or a
// triple fault.

int acpi_initialize(void);

// 1 when the FADT (PM1a control block) was found.
int acpi_available(void);

// Power off (ACPI S5). Does not return on success; falls back to halting.
void acpi_shutdown(void) __attribute__((noreturn));

// Reset the machine. Does not return.
void acpi_reboot(void) __attribute__((noreturn));
