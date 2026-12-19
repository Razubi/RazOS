#pragma once
#include <stdint.h>
#include <stddef.h>

// Minimal Intel AC'97 audio (PCM out) driver.
// QEMU: add `-device AC97` (or -audio driver). Supports 48kHz s16le stereo.

int ac97_initialize(void);
int ac97_is_available(void);

// Play PCM data (signed 16-bit little-endian, stereo, 48000 Hz).
// Blocks until the transfer completes. Returns bytes written or -1.
int ac97_play(const void* data, uint32_t bytes);
