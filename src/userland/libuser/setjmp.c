#include <setjmp.h>

/* i386 setjmp/longjmp. Weak: compat.c provides strong versions for the
 * on-OS TCC runtime libc. Layout: ebx, esi, edi, ebp, esp, eip. */

__attribute__((weak, naked)) int setjmp(jmp_buf env)
{
    __asm__ volatile(
        "mov 4(%esp), %ecx\n\t"
        "mov %ebx, 0(%ecx)\n\t"
        "mov %esi, 4(%ecx)\n\t"
        "mov %edi, 8(%ecx)\n\t"
        "mov %ebp, 12(%ecx)\n\t"
        "lea 4(%esp), %eax\n\t"
        "mov %eax, 16(%ecx)\n\t"
        "mov (%esp), %eax\n\t"
        "mov %eax, 20(%ecx)\n\t"
        "xor %eax, %eax\n\t"
        "ret\n\t");
}

__attribute__((weak, naked, noreturn)) void longjmp(jmp_buf env, int val)
{
    __asm__ volatile(
        "mov 4(%esp), %ecx\n\t"
        "mov 8(%esp), %eax\n\t"
        "test %eax, %eax\n\t"
        "jnz 1f\n\t"
        "mov $1, %eax\n\t"
        "1:\n\t"
        "mov 0(%ecx), %ebx\n\t"
        "mov 4(%ecx), %esi\n\t"
        "mov 8(%ecx), %edi\n\t"
        "mov 12(%ecx), %ebp\n\t"
        "mov 16(%ecx), %esp\n\t"
        "jmp *20(%ecx)\n\t");
}
