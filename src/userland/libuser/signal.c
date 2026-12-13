#include <signal.h>
#include <syscall.h>
#include <unistd.h>
#include <stddef.h>

// Signal restorer: entered as the handler's return address. At entry the
// stack is [signo][0][ucontext*]; pass the ucontext to SYS_SIGRETURN.
__asm__(
    ".global __signal_restorer\n"
    "__signal_restorer:\n"
    "    mov 8(%esp), %ebx\n"
    "    mov $31, %eax\n" // SYS_SIGRETURN
    "    int $0x80\n"
    "1:  jmp 1b\n"
);

extern void __signal_restorer(void);

static int sig_syscall3(int number, int arg1, int arg2, int arg3)
{
    int result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "b"(arg1), "c"(arg2), "d"(arg3)
                     : "memory");
    return result;
}

sighandler_t signal(int sig, sighandler_t handler)
{
    if (sig < 1 || sig > 31)
        return SIG_ERR;
    uint32_t prev = (uint32_t)sig_syscall3(SYS_SIGNAL, sig,
                                           (int)(uintptr_t)handler,
                                           (int)(uintptr_t)__signal_restorer);
    if (prev == (uint32_t)-1)
        return SIG_ERR;
    if (prev == 0)
        return SIG_DFL;
    if (prev == 1)
        return SIG_IGN;
    return (sighandler_t)(uintptr_t)prev;
}

int sigprocmask(int how, const sigset_t* set, sigset_t* oldset)
{
    uint32_t mask = set ? *set : 0;
    return sig_syscall3(SYS_SIGPROCMASK, (int)mask, how, (int)(uintptr_t)oldset);
}

int raise(int sig)
{
    return kill(getpid(), sig);
}
