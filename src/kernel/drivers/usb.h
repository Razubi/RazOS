#pragma once

// Minimal UHCI host-controller bring-up + enumeration (best effort).
// Called once from HAL_Initialize() after PS/2 mouse init; failure is
// non-fatal and every wait is bounded, so boot never hangs on USB.
void usb_initialize(void);
