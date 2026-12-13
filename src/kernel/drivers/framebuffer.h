#pragma once
#include <stdint.h>
#include <syscall/syscall.h>

// Bochs/QEMU std-VGA (VBE DISPI) linear framebuffer driver.
// Lazy: nothing touches the video mode at boot (the text-mode GUI must keep
// working); the mode is programmed only by fb_enable() (SYS_FB_ENABLE).

#define FB_BPP          32

// Supported modes.
#define FB_MODE_1024x768x32 0
#define FB_MODE_1280x720x32 1

// Probe DISPI ports + PCI BAR0 for the linear framebuffer base. Idempotent.
// Returns 1 when a VBE display + LFB base were found, else 0.
int fb_probe(void);

// 1 when hardware was probed OK (fb_active), 1 after fb_enable() succeeded.
int fb_is_active(void);
int fb_is_mode_set(void);

// Pointer ownership: scheduler task index of the task that enabled the
// framebuffer. While a mode is set, SYS_MOUSE delivers events only to the
// owner (set by the syscall layer), so the text GUI cannot steal deltas
// from a graphics-mode application. -1 = no owner.
void fb_set_owner(int taskIdx);
int fb_owner(void);

// Program 1024x768x32 (mode must be FB_MODE_1024x768x32) and map the LFB
// physical range into the master page directory and the current task's page
// directory (supervisor, present, writable; identity virtual == physical).
// Safe to call repeatedly: each call (re)maps into the caller's directory.
// Returns 0 on success, -1 on error/no framebuffer.
int fb_enable(int mode);

// Fill *out (kernel pointer; the syscall layer copies it to user space).
// Returns 0, or -1 when out is NULL. Fields describe the mode fb_enable()
// would set; fb_active/mode_set reflect the current state.
int fb_info(SyscallFbInfo* out);

void fb_put_pixel(int x, int y, uint32_t color);
void fb_fill_rect(int x, int y, int w, int h, uint32_t color);

// Blit a w*h row-major kernel pixel buffer at (x, y), clipped to the screen
// (negative x/y clip into the source). Returns 0 on success, -1 on error.
int fb_blit(int x, int y, int w, int h, const uint32_t* pixels);
