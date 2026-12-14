#pragma once

/* i386 setjmp/longjmp for RazOS.
 *
 * The saved context is (ebx, esi, edi, ebp, esp, eip): callee-saved registers
 * plus the return stack. Implemented in assembler in
 * src/userland/tcc/razos/compat.c; setjmp and longjmp must agree on it. */

typedef unsigned int jmp_buf[6];

int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int val) __attribute__((noreturn));

/* POSIX aliases used by some code. */
#define _setjmp setjmp
#define _longjmp longjmp
