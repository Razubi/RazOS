#pragma once

void VGA_clrscr();
void VGA_putc(char c);

// Presentation boundary for SYS_PRESENT_FRAME: blit a full 80x25 frame
// (2000 cells, low byte = char, high byte = VGA attr) to 0xB8000, writing
// only cells that differ from the kernel shadow buffer, then set the
// hardware cursor exactly once. Returns 0 on success, -1 if cells is NULL.
int VGA_present_frame(const unsigned short* cells, int cursor_x, int cursor_y, int cursor_visible);

// Frame-owner flag: set while a userland presenter (the GUI) owns the screen
// via VGA_present_frame, so legacy console writers can back off if they wish.
void VGA_SetFrameOwnerActive(int active);
int VGA_FrameOwnerActive(void);
