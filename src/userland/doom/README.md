# Doom on RazOS

A port of [doomgeneric](https://github.com/ozkl/doomgeneric) (a portable
Doom engine) to RazOS.

## Layout

- `doomgeneric/` - upstream doomgeneric sources (GPL-2.0, see `LICENSE`),
  unmodified.
- `doomgeneric_razos.c` - the RazOS backend (`DG_Init`, `DG_DrawFrame`,
  `DG_GetKey`, timing) plus `main()`.
- `w_file_memory.c` - WAD I/O: preloads the WAD into memory once and serves
  all lump reads from RAM (it replaces upstream `w_file_stdc.c`).

## Backend notes

- Video: `fb_enable(1280x720x32)` + `fb_map()`, writing directly into the
  linear framebuffer (`SYS_FB_MAP`). Doom renders at 320x200 (its native
  resolution); each frame is stretched to the full 1280x720 screen
  (4x horizontally, 3.6x vertically).
- Input: raw bytes from stdin. Special keys arrive as sentinels >= 0x80
  (`0x81`..`0x89` = arrows/Home/End/PgUp/PgDn/Delete). The kernel delivers
  key presses only (with hardware auto-repeat), so a held key is turned
  into a key-up once no repeat arrives for 300 ms.
- Timing: the 100 Hz PIT tick drives `DG_GetTicksMs`/`DG_SleepMs`.
- The zone allocator is given 16 MiB (`-mb 16`, appended in `main()`), since
  the WAD itself lives in the zone.

## The WAD

The shareware `doom1.wad` is installed at the image root (`/doom1.wad`).
Run from the shell:

    run /bin/doom.elf -iwad /doom1.wad

## Known limitations

- Doom runs fullscreen over the GUI; the desktop returns when it exits,
  but the GUI stays in text mode afterwards (it does not re-enable the
  framebuffer by itself).
- Startup is dominated by disk I/O under emulation (the 4 MiB WAD preload
  goes through the FAT/ATA PIO path); once loaded, the in-game loop is
  much lighter.
- No sound backend yet.
