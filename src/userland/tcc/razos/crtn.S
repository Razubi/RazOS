// crtn - closes the .init/.fini sections opened by crti (see crti.S).

.section .init
    ret

.section .fini
    ret
