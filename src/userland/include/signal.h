#pragma once
#include <stdint.h>
#include <syscall.h> // signal numbers + SyscallSigFrame

typedef void (*sighandler_t)(int);
typedef uint32_t sigset_t;

#undef SIG_DFL
#undef SIG_IGN
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

sighandler_t signal(int sig, sighandler_t handler);
int sigprocmask(int how, const sigset_t* set, sigset_t* oldset);
int raise(int sig);

static inline void sigemptyset(sigset_t* set) { *set = 0; }
static inline void sigfillset(sigset_t* set) { *set = 0xFFFFFFFEu; }
static inline void sigaddset(sigset_t* set, int sig) { *set |= (1u << sig); }
static inline void sigdelset(sigset_t* set, int sig) { *set &= ~(1u << sig); }
static inline int sigismember(const sigset_t* set, int sig) { return (*set & (1u << sig)) != 0; }
