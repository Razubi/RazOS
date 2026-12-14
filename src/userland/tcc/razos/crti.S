// crti - opens the .init/.fini sections for TCC-linked RazOS programs.
// TCC links crt1.o, crti.o, <program>, libc.a, crtn.o; crt0 never calls these,
// so they only need to exist and be well-formed.

.section .init
.globl _init
_init:
    ret

.section .fini
.globl _fini
_fini:
    ret
