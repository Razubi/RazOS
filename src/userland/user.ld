ENTRY(_start)
OUTPUT_FORMAT("elf32-i386")

/* User programs are linked at 0x40000000. The kernel maps that virtual range
   onto real low RAM before copying the image in (see userland/loader.c). */
phys = 0x40000000;

/* Separate PT_LOAD segments for text (RX) and data/bss (RW) */
PHDRS
{
    text PT_LOAD FLAGS(5);      /* R E */
    data PT_LOAD FLAGS(6);      /* RW  */
}

SECTIONS
{
    . = phys;

    .text       : { *(.text*)       } :text
    .rodata     : { *(.rodata*)     } :text
    . = ALIGN(0x1000);
    .data       : { *(.data*)       } :data
    .bss        : { *(.bss*) *(COMMON) } :data

    __user_end = .;

    /DISCARD/ : { *(.eh_frame) *(.comment) *(.note*) }
}