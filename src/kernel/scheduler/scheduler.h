#pragma once
#include <stdint.h>
#include <arch/i686/gdt.h>
#include <arch/i686/isr.h>
#include <syscall/syscall.h>

typedef void (*TaskEntry)(void* arg);

void Scheduler_Initialize();
int Scheduler_AddTask(TaskEntry entry, void* arg);

// Explicitly add a ring-3 task. Used for user programs loaded from the
// embedded userland image (their entry is not a kernel function).
int Scheduler_AddUserTask(TaskEntry entry, void* arg);

// Set the page directory (physical address) for a task. 0 means kernel directory.
// Also maps the task's user stack into the directory when present. Returns 0 on success.
int Scheduler_SetTaskAddressSpace(int taskId, uint32_t pageDirectoryPhys);

// Replace the currently running task with a new ring-3 task. Used by SYS_EXEC
// to load and start a program from disk, replacing the caller.
void Scheduler_ReplaceCurrent(TaskEntry entry, void* arg);
void Scheduler_ReplaceCurrentEx(TaskEntry entry, void* arg, uint32_t pageDirectoryPhys);
void Scheduler_ReplaceCurrentExWithStack(TaskEntry entry, void* arg, uint32_t pageDirectoryPhys, uint32_t userEsp);

void Scheduler_RemoveTask(int taskId);
void Scheduler_Tick();
void Scheduler_Dispatch();

// Bracket a ring-3 int 0x80 handler. Preemption is deferred until
// Scheduler_LeaveSyscall() so the handler cannot be switched out mid-syscall
// (interrupts may be enabled inside it for keyboard/mouse buffering).
void Scheduler_EnterSyscall(void);
void Scheduler_LeaveSyscall(void);
// Release/reacquire around an intentional dispatch inside a syscall (sleep/yield/wait).
void Scheduler_SyscallGuardRelease(void);
void Scheduler_SyscallGuardReacquire(void);
void Scheduler_SyscallGuardReset(void);
void Scheduler_Yield();
void Scheduler_Exit(void);
void Scheduler_ExitWithStatus(int status);

// Quantum bookkeeping
int Scheduler_ShouldReschedule();
uint32_t Scheduler_GetTicks();

// Process info
int Scheduler_GetPid(void);
int Scheduler_GetPPid(void);
int Scheduler_GetCwd(char* buf, uint32_t size);
int Scheduler_SetCwd(const char* path);
int Scheduler_GetTaskPid(int taskId);
void Scheduler_SetTaskName(int taskId, const char* name);
int Scheduler_GetCurrentTaskIndex(void);
void Scheduler_SleepTicks(uint32_t ticks);

// Kill a task by pid. Returns 0 on success, -1 on error.
int Scheduler_Kill(int pid, int status);

// Signals. SendSignal: sig==0 checks existence; default-fatal signals
// terminate the target, caught signals become pending for delivery at the
// next interrupt/syscall return boundary.
int Scheduler_SendSignal(int pid, int sig);
int Scheduler_SignalCurrent(int sig);
uint32_t Scheduler_SetSignalHandler(int sig, uint32_t handler, uint32_t restorer);
int Scheduler_SetSignalBlocked(uint32_t set, int how, uint32_t* oldOut);
int Scheduler_DeliverSignal(Registers* regs);

// User heap break (SYS_BRK). Returns previous break, or (uint32_t)-1 on error.
uint32_t Scheduler_Brk(uint32_t newTop);

// Returns 1 if addr falls in the current task's user-stack guard page.
int Scheduler_IsStackGuardFault(uint32_t addr);

// Grow the user stack by one page when a guard-page fault is legitimate.
// Returns 0 on success (faulting access can be retried), -1 on failure.
int Scheduler_GrowUserStack(uint32_t faultAddr);

// Anonymous mmap/munmap (SYS_MMAP/SYS_MUNMAP). Returns mapped addr or (uint32_t)-1.
uint32_t Scheduler_Mmap(uint32_t addrHint, uint32_t length, uint32_t prot, uint32_t flags);
int Scheduler_Munmap(uint32_t addr, uint32_t length);

// Copy up to max entries of process info. Returns number copied.
int Scheduler_ListProcs(SyscallProcInfo* out, int max);

// Map the task's user stack (fixed VA, guard page) into its page directory.
// Allocates stack frames if needed. Returns 0 on success.
int Scheduler_MapUserStack(int taskId);

// Prepare a fresh user stack for exec: discard old stack bookkeeping (old
// frames are freed when the old address space is destroyed), allocate new
// frames, and map them into newPageDirPhys. Returns 0 on success.
int Scheduler_PrepareExecStack(int taskId, uint32_t newPageDirPhys);

// Prepare argc/argv/envp on a user stack and return the initial ESP.
// Writes via identity-mapped physical stack frames.
uint32_t Scheduler_PrepareUserStack(int taskId, const char* const* argv, const char* const* envp);

// Wait for a child process to exit. pid==-1 waits for any child.
// options: WNOHANG (1) to return 0 if no child has exited yet.
// Returns child pid, 0 (WNOHANG/no child ready), or -1 on error.
int Scheduler_WaitPid(int pid, int* statusOut, int options);
