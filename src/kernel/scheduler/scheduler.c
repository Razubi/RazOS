#include "scheduler.h"
#include <arch/i686/gdt.h>
#include <arch/i686/isr.h>
#include <arch/i686/taskswitch.h>
#include <arch/i686/fpu.h>
#include <debug.h>
#include <memory/paging.h>
#include <memory/pmm.h>
#include <memory/heap.h>
#include <hal/vfs.h>
#include <memory.h>

#define MAX_TASKS       16
#define STACK_SIZE      0x4000      // 16 KiB per task stack
#define TASK_QUANTUM    5           // timer ticks per round-robin slice (100 Hz)

void task_boot(void* arg);          // forward decl - boot task entry

typedef enum {
    TASK_STATE_READY = 0,
    TASK_STATE_RUNNING = 1,
    TASK_STATE_BLOCKED = 2,
    TASK_STATE_EXITED = 3,
    TASK_STATE_ZOMBIE = 4,
    TASK_STATE_STOPPED = 5 // SIGSTOP/SIGTSTP: excluded from dispatch until SIGCONT
} TaskState;

// Saved ring-3 execution context of a task. It is captured from (and restored
// into) the interrupt frame when a task is preempted by the timer or by a
// syscall, so a task can be resumed exactly where it left off.
typedef struct {
    uint32_t eip, esp, eflags;
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    int started;
} TaskContext;

#define MAX_VMAS 16

typedef struct {
    uint32_t base;
    uint32_t length;  // page-aligned bytes
    uint32_t prot;
    uint32_t flags;
    uint8_t  used;
} VMA;

typedef struct {
    int pid;
    int parentPid;
    TaskEntry entry;
    void* arg;
    uint32_t stackTop;      // kernel stack top (ring 0)
    uint32_t userStackTop;  // user stack top (ring 3)
    uint32_t kernelStackBase;
    uint32_t userStackBase;
    uint32_t pageDirectoryPhys;
    uint32_t userEsp;       // prepared initial ESP (0 => use default EnterUserMode)
    TaskState state;
    int isUser;
    int exitStatus;
    uint32_t quantumLeft;
    uint32_t sleepUntil;    // tick count when a BLOCKED task wakes
    int* waitStatusPtr;     // user status pointer of a blocked waitpid()
    int waitPidTarget;      // pid argument of a blocked waitpid() (-1 = any)
    char name[TASK_NAME_MAX];
    char cwd[128];          // absolute current working directory ("/" default)
    uint32_t sigPending;    // pending signal mask (bit per signo)
    uint32_t sigBlocked;    // blocked signal mask
    uint32_t sigHandlers[32]; // 0=default, 1=ignore, else handler address
    uint32_t sigRestorer;   // userland signal restorer trampoline address
    uint32_t heapTop;       // user heap break (0 = USER_HEAP_BASE)
    uint32_t userStackPhys; // physical base of contiguous user-stack frames (identity-mapped)
    uint32_t userStackPages;
    TaskContext ctx;
    uint8_t fpu[512] __attribute__((aligned(16))); // FPU/SSE state (fxsave/fxrstor)
    int fpuValid;
    VMA vmas[MAX_VMAS];
    uint32_t mmapNext;      // top-down allocator cursor (0 => USER_MMAP_TOP)
    uint32_t userStackGrowPages; // extra stack pages mapped below original base
} Task;

static Task g_Tasks[MAX_TASKS];

static int g_TaskCount = 0;
static int g_CurrentTaskIndex = -1;
static uint32_t g_TickCount = 0;
static uint32_t g_NextReadyIndex = 0;
static int g_ReschedulePending = 0;

// Set while a ring-3 int 0x80 handler is running. Interrupts may be enabled
// during a slow syscall (e.g. ELF loading) so keyboard/mouse IRQs can keep
// buffering input, but a timer tick must not switch tasks in the middle of a
// syscall: the handler still owns `regs` and the current address space. The
// tick instead sets g_ReschedulePending and the switch happens at syscall exit.
static unsigned int g_InSyscall = 0;
static int g_NextPid = 1;

#define SIG_MAX 31
#define USER_HEAP_BASE 0x41000000u
#define USER_HEAP_MAX  0x44000000u

// Fixed user stack VA region (per-process, mapped in each user page dir).
// Placed above the heap max with a guard page below the stack. 128 KiB gives
// room for game ports (Doom/SDL-style stacks) without eating heap VA space.
#define USER_STACK_PAGES   32u
#define USER_STACK_SIZE    (USER_STACK_PAGES * PAGE_SIZE)
#define USER_STACK_TOP_VA  0x45000000u
#define USER_STACK_BASE_VA (USER_STACK_TOP_VA - USER_STACK_SIZE)
#define USER_STACK_GUARD_VA (USER_STACK_BASE_VA - PAGE_SIZE)
#define USER_STACK_MAX_PAGES 256u  // max growable size (1 MiB)

// Simple anonymous mmap region (per-process VA space, top-down).
#define USER_MMAP_TOP   0x5F000000u
#define USER_MMAP_BASE  0x50000000u

static void scheduler_reset_fpu(Task* t)
{
    const uint8_t* init = (const uint8_t*)i686_FPU_InitialState();
    if (init)
    {
        for (int i = 0; i < 512; i++)
            t->fpu[i] = init[i];
    }
    else
    {
        memset(t->fpu, 0, sizeof(t->fpu));
    }
    t->fpuValid = 1;
}

static void scheduler_reset_vmas(Task* t)
{
    memset(t->vmas, 0, sizeof(t->vmas));
    t->mmapNext = USER_MMAP_TOP;
    t->userStackGrowPages = 0;
}

static void scheduler_release_vmas(Task* t)
{
    if (!t || t->pageDirectoryPhys == 0)
    {
        if (t) scheduler_reset_vmas(t);
        return;
    }
    for (int i = 0; i < MAX_VMAS; i++)
    {
        if (!t->vmas[i].used)
            continue;
        paging_unmap_range_to(t->pageDirectoryPhys, t->vmas[i].base, t->vmas[i].length);
        t->vmas[i].used = 0;
    }
    scheduler_reset_vmas(t);
}

static void scheduler_reset_signal_state(Task* t, int keepIgnored)
{
    t->sigPending = 0;
    t->sigBlocked = 0;
    t->sigRestorer = 0;
    t->heapTop = 0;
    scheduler_reset_vmas(t);
    for (int i = 0; i < 32; i++)
    {
        if (!(keepIgnored && t->sigHandlers[i] == 1))
            t->sigHandlers[i] = 0;
    }
}

void Scheduler_Initialize()
{
    g_TaskCount = 0;
    g_CurrentTaskIndex = -1;
    g_TickCount = 0;
    g_NextReadyIndex = 0;
    g_ReschedulePending = 0;
    g_NextPid = 1;

    // mark all task slots as exited so that they can be taken by new tasks
    for (int i = 0; i < MAX_TASKS; i++)
    {
        g_Tasks[i].state = TASK_STATE_EXITED;
        g_Tasks[i].pid = 0;
        g_Tasks[i].parentPid = 0;
        g_Tasks[i].exitStatus = 0;
        g_Tasks[i].sleepUntil = 0;
        g_Tasks[i].waitStatusPtr = 0;
        g_Tasks[i].waitPidTarget = 0;
        g_Tasks[i].pageDirectoryPhys = 0;
        g_Tasks[i].kernelStackBase = 0;
        g_Tasks[i].userStackBase = 0;
        g_Tasks[i].userStackPhys = 0;
        g_Tasks[i].userStackPages = 0;
        g_Tasks[i].stackTop = 0;
        g_Tasks[i].userStackTop = 0;
        g_Tasks[i].userEsp = 0;
        g_Tasks[i].name[0] = 0;
        g_Tasks[i].cwd[0] = '/';
        g_Tasks[i].cwd[1] = 0;
        g_Tasks[i].fpuValid = 0;
        scheduler_reset_signal_state(&g_Tasks[i], 0);
    }
}

// A task is a "user" task when it should run at ring 3. task_boot is the
// kernel task; everything else runs in user mode.
static int Scheduler_IsUserEntry(TaskEntry entry)
{
    return entry != (TaskEntry)task_boot;
}

static int scheduler_alloc_user_stack(Task* t)
{
    if (t->userStackPhys != 0)
        return 0;
    uint32_t phys = pmm_alloc_frames(USER_STACK_PAGES);
    if (phys == 0)
        return -1;
    uint8_t* p = (uint8_t*)phys;
    for (uint32_t i = 0; i < USER_STACK_SIZE; i++)
        p[i] = 0;
    t->userStackPhys = phys;
    t->userStackPages = USER_STACK_PAGES;
    t->userStackBase = USER_STACK_BASE_VA;
    t->userStackTop = USER_STACK_TOP_VA;
    return 0;
}

static void scheduler_discard_user_stack(Task* t)
{
    // Discard stack bookkeeping WITHOUT freeing frames. Use when the frames
    // are (or will be) freed by paging_destroy_address_space().
    t->userStackPhys = 0;
    t->userStackPages = 0;
    t->userStackBase = 0;
    t->userStackTop = 0;
    t->userEsp = 0;
}

static void scheduler_free_user_stack_frames(Task* t)
{
    if (t->userStackPhys == 0)
    {
        t->userStackBase = 0;
        t->userStackTop = 0;
        t->userEsp = 0;
        return;
    }
    for (uint32_t i = 0; i < t->userStackPages; i++)
        pmm_free_frame(t->userStackPhys + i * PAGE_SIZE);
    scheduler_discard_user_stack(t);
}

static int scheduler_map_user_stack(Task* t, uint32_t pageDirPhys)
{
    if (t == 0 || t->userStackPhys == 0 || pageDirPhys == 0)
        return -1;
    // Guard page left unmapped intentionally.
    for (uint32_t i = 0; i < t->userStackPages; i++)
    {
        uint32_t va = t->userStackBase + i * PAGE_SIZE;
        uint32_t pa = t->userStackPhys + i * PAGE_SIZE;
        if (paging_map_range_to(pageDirPhys, va, pa, PAGE_SIZE,
                                PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0)
            return -1;
    }
    return 0;
}

int Scheduler_MapUserStack(int taskId)
{
    if (taskId < 0 || taskId >= MAX_TASKS)
        return -1;
    Task* t = &g_Tasks[taskId];
    if (t->pageDirectoryPhys == 0)
        return -1;
    if (t->userStackPhys == 0)
    {
        if (scheduler_alloc_user_stack(t) != 0)
            return -1;
    }
    return scheduler_map_user_stack(t, t->pageDirectoryPhys);
}

int Scheduler_PrepareExecStack(int taskId, uint32_t newPageDirPhys)
{
    if (taskId < 0 || taskId >= MAX_TASKS)
        return -1;
    Task* t = &g_Tasks[taskId];

    // Allocate and map a fresh stack in the new address space first. If this
    // fails, keep the old stack bookkeeping intact so the caller can recover.
    uint32_t oldPhys = t->userStackPhys;
    uint32_t oldPages = t->userStackPages;
    uint32_t oldBase = t->userStackBase;
    uint32_t oldTop = t->userStackTop;

    t->userStackPhys = 0;
    t->userStackPages = 0;
    t->userStackBase = 0;
    t->userStackTop = 0;

    if (scheduler_alloc_user_stack(t) != 0)
    {
        t->userStackPhys = oldPhys;
        t->userStackPages = oldPages;
        t->userStackBase = oldBase;
        t->userStackTop = oldTop;
        return -1;
    }
    if (newPageDirPhys != 0)
    {
        if (scheduler_map_user_stack(t, newPageDirPhys) != 0)
        {
            // New frames may be partially mapped in newPageDirPhys; caller will
            // destroy newPageDirPhys. Restore old stack bookkeeping (old frames
            // are still mapped in the old address space).
            scheduler_discard_user_stack(t);
            t->userStackPhys = oldPhys;
            t->userStackPages = oldPages;
            t->userStackBase = oldBase;
            t->userStackTop = oldTop;
            return -1;
        }
    }

    // Success: old frames remain mapped in the old address space and will be
    // freed when that address space is destroyed by the caller/replace path.
    (void)oldPhys; (void)oldPages; (void)oldBase; (void)oldTop;
    return 0;
}

static void scheduler_free_task_resources(Task* task)
{
    if (task->pageDirectoryPhys != 0)
    {
        // Destroys address space and frees mapped user frames (including stack).
        paging_destroy_address_space(task->pageDirectoryPhys);
        task->pageDirectoryPhys = 0;
        // Stack frames were freed as part of the address space.
        scheduler_discard_user_stack(task);
    }
    else
    {
        // No address space: free stack frames directly if we own them.
        scheduler_free_user_stack_frames(task);
    }
    if (task->kernelStackBase != 0)
    {
        kfree((void*)task->kernelStackBase);
        task->kernelStackBase = 0;
    }
    // Legacy: userStackBase used to be a kmalloc pointer. Now it's a VA.
    // Never kfree it.
    task->userStackBase = 0;
    task->userStackTop = 0;
    task->userEsp = 0;
}

static void scheduler_set_task_name(Task* task, const char* name)
{
    int i = 0;
    if (name)
    {
        for (; i < TASK_NAME_MAX - 1 && name[i]; i++)
            task->name[i] = name[i];
    }
    task->name[i] = 0;
}

int Scheduler_AddTask(TaskEntry entry, void* arg)
{
    // reuse a free slot before growing the task table
    int slot = -1;
    for (int i = 0; i < MAX_TASKS; i++)
    {
        if (g_Tasks[i].state == TASK_STATE_EXITED)
        {
            slot = i;
            break;
        }
    }

    if (slot < 0)
        return -1;

    Task* task = &g_Tasks[slot];
    // If reusing a dead slot, free leftover resources.
    if (task->state == TASK_STATE_EXITED || task->state == TASK_STATE_ZOMBIE)
    {
        if (task->kernelStackBase != 0) { kfree((void*)task->kernelStackBase); task->kernelStackBase = 0; }
        if (task->pageDirectoryPhys != 0)
        {
            paging_destroy_address_space(task->pageDirectoryPhys);
            task->pageDirectoryPhys = 0;
            scheduler_discard_user_stack(task); // frames freed with address space
        }
        else
        {
            scheduler_free_user_stack_frames(task);
        }
        // Legacy cleanup if old kmalloc-based stack pointer somehow remained.
        task->userStackBase = 0;
        task->userStackTop = 0;
        task->userStackPhys = 0;
        task->userStackPages = 0;
    }
    scheduler_reset_vmas(task);
    // Fresh per-process FD table (spawn overwrites it with the parent's).
    VFS_ResetProcessFds(slot);

    uint32_t kstack = (uint32_t)kmalloc(STACK_SIZE);
    if (kstack == 0)
        return -1;
    memset((void*)kstack, 0, STACK_SIZE);

    task->pid = g_NextPid++;
    task->parentPid = (g_CurrentTaskIndex >= 0) ? g_Tasks[g_CurrentTaskIndex].pid : 0;
    task->entry = entry;
    task->arg = arg;
    task->kernelStackBase = kstack;
    task->userStackBase = 0;
    task->userStackTop = 0;
    task->userStackPhys = 0;
    task->userStackPages = 0;
    task->userStackGrowPages = 0;
    task->stackTop = kstack + STACK_SIZE;
    task->pageDirectoryPhys = 0; // kernel directory by default
    task->userEsp = 0;
    task->state = TASK_STATE_READY;
    task->isUser = Scheduler_IsUserEntry(entry);
    task->exitStatus = 0;
    task->quantumLeft = TASK_QUANTUM;
    task->sleepUntil = 0;
    task->waitStatusPtr = 0;
    task->waitPidTarget = 0;
    task->ctx.started = 0;
    scheduler_reset_fpu(task);
    scheduler_reset_signal_state(task, 0);
    scheduler_set_task_name(task, task->isUser ? "user" : "kernel");

    // Allocate a real user VA stack (frames identity-mapped for kernel writes).
    // It will be mapped into the task's page directory once one is assigned.
    if (task->isUser)
    {
        if (scheduler_alloc_user_stack(task) != 0)
        {
            kfree((void*)kstack);
            task->kernelStackBase = 0;
            task->stackTop = 0;
            task->state = TASK_STATE_EXITED;
            task->pid = 0;
            return -1;
        }
    }
    // Inherit the parent's CWD (spawn semantics); "/" for parentless tasks.
    task->cwd[0] = '/';
    task->cwd[1] = 0;
    if (g_CurrentTaskIndex >= 0 && g_CurrentTaskIndex != slot)
    {
        const char* pcwd = g_Tasks[g_CurrentTaskIndex].cwd;
        uint32_t i = 0;
        while (pcwd && pcwd[i] && i < sizeof(task->cwd) - 1)
        {
            task->cwd[i] = pcwd[i];
            i++;
        }
        task->cwd[i] = 0;
    }

    if (slot >= g_TaskCount)
        g_TaskCount = slot + 1;

    return slot;
}

int Scheduler_AddUserTask(TaskEntry entry, void* arg)
{
    int slot = Scheduler_AddTask(entry, arg);
    if (slot >= 0)
        g_Tasks[slot].isUser = 1;
    return slot;
}

void Scheduler_ReplaceCurrent(TaskEntry entry, void* arg)
{
    Scheduler_ReplaceCurrentExWithStack(entry, arg, 0, 0);
}

void Scheduler_ReplaceCurrentEx(TaskEntry entry, void* arg, uint32_t pageDirectoryPhys)
{
    Scheduler_ReplaceCurrentExWithStack(entry, arg, pageDirectoryPhys, 0);
}

void Scheduler_ReplaceCurrentExWithStack(TaskEntry entry, void* arg, uint32_t pageDirectoryPhys, uint32_t userEsp)
{
    // In-place exec: reuse the current task slot (keeps PID/PPID/stacks/name).
    if (g_CurrentTaskIndex >= 0)
    {
        Task* cur = &g_Tasks[g_CurrentTaskIndex];
        uint32_t oldDir = cur->pageDirectoryPhys;

        cur->entry = entry;
        cur->arg = arg;
        cur->isUser = 1;
        cur->state = TASK_STATE_RUNNING;
        cur->quantumLeft = TASK_QUANTUM;
        cur->sleepUntil = 0;
        cur->userEsp = userEsp;
        memset(&cur->ctx, 0, sizeof(cur->ctx));
        cur->ctx.started = 0;
        scheduler_reset_fpu(cur);
        // exec semantics: pending/blocked cleared, caught handlers reset to
        // default, ignored dispositions and heap reset for the new image.
        scheduler_reset_signal_state(cur, 1);

        // Switch to new address space; free old one after switching away.
        cur->pageDirectoryPhys = pageDirectoryPhys;
        if (pageDirectoryPhys != 0)
            paging_switch_directory(pageDirectoryPhys);
        else
            paging_switch_to_kernel();

        if (oldDir != 0 && oldDir != pageDirectoryPhys)
            paging_destroy_address_space(oldDir);

        // Keep g_CurrentTaskIndex as-is. When called from a syscall/ISR,
        // rewrite the outgoing frame directly so Scheduler_Dispatch() does not
        // save the old image's registers over this fresh exec context.
        if (g_ISRRegs != NULL)
        {
            i686_GDT_SetTaskStack(i686_GDT_DATA_SEGMENT, cur->stackTop);
            uint32_t esp = cur->userEsp ? cur->userEsp : (cur->userStackTop - 8);
            if (cur->userEsp == 0 && cur->userStackTop >= 8)
            {
                uint32_t* userStack = (uint32_t*)(cur->userStackTop - 8);
                userStack[0] = 0;
                userStack[1] = (uint32_t)cur->arg;
            }
            g_ISRRegs->eip = (uint32_t)cur->entry;
            g_ISRRegs->esp = esp;
            g_ISRRegs->eflags = 0x202;
            g_ISRRegs->eax = g_ISRRegs->ebx = g_ISRRegs->ecx = g_ISRRegs->edx = 0;
            g_ISRRegs->esi = g_ISRRegs->edi = g_ISRRegs->ebp = 0;
            g_ISRRegs->cs = i686_GDT_USER_CODE_SEGMENT;
            g_ISRRegs->ss = i686_GDT_USER_DATA_SEGMENT;
            g_ISRRegs->ds = i686_GDT_USER_DATA_SEGMENT;
            return;
        }

        Scheduler_Dispatch();
        return;
    }

    // No current task: just add and dispatch.
    int slot = Scheduler_AddUserTask(entry, arg);
    if (slot >= 0)
    {
        if (pageDirectoryPhys != 0)
        {
            Scheduler_SetTaskAddressSpace(slot, pageDirectoryPhys);
        }
        else
        {
            // No explicit dir: create one so the VA stack can be mapped.
            uint32_t dir2 = paging_create_address_space();
            if (dir2 != 0)
                Scheduler_SetTaskAddressSpace(slot, dir2);
        }
        if (Scheduler_MapUserStack(slot) != 0)
        {
            // Best effort: task will still be runnable but without a prepared VA stack.
        }
        if (userEsp) g_Tasks[slot].userEsp = userEsp;
    }
    Scheduler_Dispatch();
}

int Scheduler_SetTaskAddressSpace(int taskId, uint32_t pageDirectoryPhys)
{
    if (taskId < 0 || taskId >= MAX_TASKS)
        return -1;
    Task* t = &g_Tasks[taskId];
    t->pageDirectoryPhys = pageDirectoryPhys;
    // If the task already has a user stack allocated, map it into the new dir.
    if (pageDirectoryPhys != 0 && t->userStackPhys != 0)
        return scheduler_map_user_stack(t, pageDirectoryPhys);
    return 0;
}

void Scheduler_RemoveTask(int taskId)
{
    if (taskId < 0 || taskId >= MAX_TASKS)
        return;

    Task* t = &g_Tasks[taskId];
    uint32_t dir = t->pageDirectoryPhys;
    t->pageDirectoryPhys = 0;
    t->state = TASK_STATE_EXITED;
    VFS_CloseAllForSlot(taskId);

    // Only free resources if not the currently active task.
    if (taskId != g_CurrentTaskIndex)
    {
        if (dir != 0)
        {
            paging_destroy_address_space(dir);
            scheduler_discard_user_stack(t); // frames freed with address space
        }
        else
        {
            scheduler_free_user_stack_frames(t);
        }
        if (t->kernelStackBase != 0) { kfree((void*)t->kernelStackBase); t->kernelStackBase = 0; }
        t->stackTop = 0;
        t->userStackBase = 0;
        t->userStackTop = 0;
        t->userEsp = 0;
        t->pid = 0;
    }

    if (taskId == g_CurrentTaskIndex)
        g_CurrentTaskIndex = -1;
}

// Save the interrupted ring-3 context from the stacked frame.
static void Scheduler_SaveContext(Task* task, Registers* regs)
{
    task->ctx.eip = regs->eip;
    task->ctx.esp = regs->esp;
    task->ctx.eflags = regs->eflags;
    task->ctx.eax = regs->eax;
    task->ctx.ebx = regs->ebx;
    task->ctx.ecx = regs->ecx;
    task->ctx.edx = regs->edx;
    task->ctx.esi = regs->esi;
    task->ctx.edi = regs->edi;
    task->ctx.ebp = regs->ebp;
    task->ctx.started = 1;
    if (task->fpuValid)
        i686_FPU_Save(task->fpu);
}

// Rewrite the stacked frame so the outgoing iret enters `task`.
static void Scheduler_LoadContext(Task* task, Registers* regs)
{
    if (!task->ctx.started)
    {
        // First run: set up a call frame on the user stack (return address +
        // argument) so the C entry point receives its argument.
        uint32_t* userStack = (uint32_t*)(task->userStackTop - 8);
        userStack[0] = 0;                    // fake return address
        userStack[1] = (uint32_t)task->arg;  // argument

        regs->eip = (uint32_t)task->entry;
        regs->esp = task->userStackTop - 8;
        regs->eflags = 0x202;                // IF set, ring 3 compatible
        regs->eax = regs->ebx = regs->ecx = regs->edx = 0;
        regs->esi = regs->edi = regs->ebp = 0;
    }
    else
    {
        regs->eip = task->ctx.eip;
        regs->esp = task->ctx.esp;
        regs->eflags = task->ctx.eflags | 0x200;
        regs->eax = task->ctx.eax;
        regs->ebx = task->ctx.ebx;
        regs->ecx = task->ctx.ecx;
        regs->edx = task->ctx.edx;
        regs->esi = task->ctx.esi;
        regs->edi = task->ctx.edi;
        regs->ebp = task->ctx.ebp;
    }

    // Restore FPU/SSE state for the incoming task (or a clean initial state).
    if (task->fpuValid)
        i686_FPU_Restore(task->fpu);
    else
        i686_FPU_Restore(i686_FPU_InitialState());

    regs->cs = i686_GDT_USER_CODE_SEGMENT;
    regs->ss = i686_GDT_USER_DATA_SEGMENT;
    regs->ds = i686_GDT_USER_DATA_SEGMENT;
}

void Scheduler_Dispatch()
{
    int previous = g_CurrentTaskIndex;

    // Called from an interrupt/syscall handler?
    if (g_ISRRegs != NULL)
    {
        if (previous >= 0 && (g_ISRRegs->cs & 3) != 3 &&
            g_Tasks[previous].state == TASK_STATE_RUNNING)
        {
            // Interrupted a ring-0 context: its frame has no ss/esp to rewrite,
            // so it cannot be preempted. Keep it running and refresh its slice.
            g_Tasks[previous].quantumLeft = TASK_QUANTUM;
            return;
        }

        if (previous >= 0 && (g_Tasks[previous].state == TASK_STATE_RUNNING ||
                              g_Tasks[previous].state == TASK_STATE_BLOCKED ||
                              g_Tasks[previous].state == TASK_STATE_STOPPED))
        {
            // Interrupted a ring-3 task: remember where it was.
            Scheduler_SaveContext(&g_Tasks[previous], g_ISRRegs);
            if (g_Tasks[previous].state == TASK_STATE_RUNNING)
                g_Tasks[previous].state = TASK_STATE_READY;
            // BLOCKED stays BLOCKED (e.g. sleeping) until woken.
        }
    }

    // pick the next ready task (round robin)
    int next = -1;
    for (int i = 0; i < MAX_TASKS; i++)
    {
        int index = (g_NextReadyIndex + i) % MAX_TASKS;

        if (g_Tasks[index].state == TASK_STATE_READY)
        {
            next = index;
            g_NextReadyIndex = (index + 1) % MAX_TASKS;
            break;
        }
    }

    // no task ready -> idle. Enable interrupts and halt so the timer keeps
    // ticking (a halted CPU still services interrupts) instead of spinning.
    // Re-scan after each interrupt: timer ticks wake sleepers but will not
    // dispatch when they interrupted ring 0, so we must pick up READY tasks here.
    if (next < 0)
    {
        for (;;)
        {
            __asm__ volatile("sti\nhlt\ncli");
            g_ReschedulePending = 0;
            for (int i = 0; i < MAX_TASKS; i++)
            {
                int index = (g_NextReadyIndex + i) % MAX_TASKS;
                if (g_Tasks[index].state == TASK_STATE_READY)
                {
                    next = index;
                    g_NextReadyIndex = (index + 1) % MAX_TASKS;
                    break;
                }
            }
            if (next >= 0)
                break;
        }
    }

    // only one runnable task: keep it running, no frame rewrite needed
    if (next == previous && g_ISRRegs != NULL)
    {
        g_Tasks[next].state = TASK_STATE_RUNNING;
        g_Tasks[next].quantumLeft = TASK_QUANTUM;
        g_ReschedulePending = 0;
        return;
    }

    g_CurrentTaskIndex = next;
    g_Tasks[next].state = TASK_STATE_RUNNING;
    g_Tasks[next].quantumLeft = TASK_QUANTUM;
    g_ReschedulePending = 0;

    if (next != previous)
        log_debug("SCHED", "switch %d -> %d", previous, next);

    Task* task = &g_Tasks[next];

    // Switch address space if needed (0 means kernel directory).
    uint32_t targetDir = task->pageDirectoryPhys;
    if (targetDir == 0)
        targetDir = paging_get_kernel_directory();
    paging_switch(targetDir);

    // The ring-0 stack in the TSS is used whenever the CPU switches to the
    // kernel from ring 3 (interrupts, syscalls, faults).
    i686_GDT_SetTaskStack(i686_GDT_DATA_SEGMENT, task->stackTop);

    if (task->isUser)
    {
        if (g_ISRRegs != NULL)
        {
            if (!task->ctx.started)
            {
                // First run of this task from ISR context: build initial frame.
                uint32_t esp = task->userEsp ? task->userEsp : (task->userStackTop - 8);
                if (task->userEsp == 0)
                {
                    // default layout: [ret][arg]
                    uint32_t* sp = (uint32_t*)(task->userStackTop - 8);
                    sp[0] = 0;
                    sp[1] = (uint32_t)task->arg;
                }
                g_ISRRegs->eip = (uint32_t)task->entry;
                g_ISRRegs->esp = esp;
                g_ISRRegs->eflags = 0x202;
                g_ISRRegs->eax = g_ISRRegs->ebx = g_ISRRegs->ecx = g_ISRRegs->edx = 0;
                g_ISRRegs->esi = g_ISRRegs->edi = g_ISRRegs->ebp = 0;
                g_ISRRegs->cs = i686_GDT_USER_CODE_SEGMENT;
                g_ISRRegs->ss = i686_GDT_USER_DATA_SEGMENT;
                g_ISRRegs->ds = i686_GDT_USER_DATA_SEGMENT;
                task->ctx.started = 1;
                task->ctx.eip = g_ISRRegs->eip;
                task->ctx.esp = g_ISRRegs->esp;
                task->ctx.eflags = g_ISRRegs->eflags;
                return;
            }
            // Rewrite the stacked frame; isr_common's iret enters the task.
            Scheduler_LoadContext(task, g_ISRRegs);
            return;
        }

        // Not in ISR context (called from start()): enter ring 3 directly.
        if (!task->ctx.started)
        {
            task->ctx.started = 1;
            if (task->userEsp != 0)
                i686_EnterUserModeWithEsp(task->entry, task->userEsp, 0x202);
            else
                i686_EnterUserMode(task->entry, task->arg, task->userStackTop);
        }
        else
            i686_ResumeUserMode(task->ctx.eip, task->ctx.esp, task->ctx.eflags);
    }
    else
    {
        // Kernel task: start it on its own kernel stack (no ring change).
        i686_TaskSwitch(task->entry, task->arg, task->stackTop);
    }
}

void Scheduler_Tick()
{
    g_TickCount++;

    // Wake sleeping tasks whose deadline has passed. Signed-difference
    // comparison is wraparound-safe; 0xFFFFFFFF is the waitpid sentinel
    // and must never be treated as an elapsed deadline.
    for (int i = 0; i < MAX_TASKS; i++)
    {
        if (g_Tasks[i].state == TASK_STATE_BLOCKED &&
            g_Tasks[i].sleepUntil != 0xFFFFFFFF &&
            (int32_t)(g_TickCount - g_Tasks[i].sleepUntil) >= 0)
        {
            g_Tasks[i].state = TASK_STATE_READY;
            g_Tasks[i].sleepUntil = 0;
        }
    }

    if (g_CurrentTaskIndex < 0 || g_Tasks[g_CurrentTaskIndex].state != TASK_STATE_RUNNING)
        return;

    if (g_Tasks[g_CurrentTaskIndex].quantumLeft > 0)
        g_Tasks[g_CurrentTaskIndex].quantumLeft--;

    if (g_Tasks[g_CurrentTaskIndex].quantumLeft > 0)
        return;

    g_ReschedulePending = 1;

    // Preempt only when the timer interrupted ring 3: a ring-0 frame cannot be
    // rewritten into a ring-3 return. Never preempt from inside a syscall: the
    // handler may have re-enabled interrupts and is still using its stacked
    // frame and address space. The pending reschedule is handled at syscall
    // exit by Scheduler_LeaveSyscall().
    if (g_InSyscall == 0 && g_ISRRegs != NULL && (g_ISRRegs->cs & 3) == 3)
        Scheduler_Dispatch();
}

void Scheduler_EnterSyscall(void)
{
    g_InSyscall++;
}

void Scheduler_LeaveSyscall(void)
{
    if (g_InSyscall > 0)
        g_InSyscall--;

    // A tick may have expired during the syscall. Switch now, at a point where
    // the handler no longer touches its Registers structure. Dispatch saves
    // the current task's (still ring-3) frame and rewrites g_ISRRegs for the
    // next task, so the common ISR epilogue iret returns to the right task.
    if (g_InSyscall != 0)
        return; // a nested handler will service (or defer) the pending switch

    if (g_ReschedulePending &&
        g_CurrentTaskIndex >= 0 &&
        g_Tasks[g_CurrentTaskIndex].state == TASK_STATE_RUNNING)
        Scheduler_Dispatch();
    else
        g_ReschedulePending = 0;
}

// Release/reacquire the syscall guard around an intentional context switch
// (sleep/yield/waitpid block). Without this, g_InSyscall would stay set while
// another task runs, preventing timer preemption globally. The dispatch may
// return when this task is rescheduled; reacquire restores the guard so the
// syscall handler can finish and call Scheduler_LeaveSyscall() normally.
void Scheduler_SyscallGuardRelease(void)
{
    if (g_InSyscall > 0)
        g_InSyscall--;
}

void Scheduler_SyscallGuardReacquire(void)
{
    g_InSyscall++;
}

void Scheduler_SyscallGuardReset(void)
{
    g_InSyscall = 0;
    g_ReschedulePending = 0;
}

int Scheduler_ShouldReschedule()
{
    return g_ReschedulePending;
}

uint32_t Scheduler_GetTicks()
{
    return g_TickCount;
}

void Scheduler_Yield()
{
    if (g_CurrentTaskIndex >= 0 && g_Tasks[g_CurrentTaskIndex].state == TASK_STATE_RUNNING)
        g_Tasks[g_CurrentTaskIndex].quantumLeft = 0;

    // From a syscall we can switch tasks by rewriting the stacked frame.
    if (g_ISRRegs != NULL)
    {
        Scheduler_SyscallGuardRelease();
        Scheduler_Dispatch();
        Scheduler_SyscallGuardReacquire();
    }
    else
        g_ReschedulePending = 0;
}

int Scheduler_GetTaskPid(int taskId)
{
    if (taskId < 0 || taskId >= MAX_TASKS)
        return -1;
    return g_Tasks[taskId].pid;
}

int Scheduler_GetPid(void)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    return g_Tasks[g_CurrentTaskIndex].pid;
}

int Scheduler_GetPPid(void)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    return g_Tasks[g_CurrentTaskIndex].parentPid;
}

// Copy the current task's CWD into buf. Returns length, -1 on error.
int Scheduler_GetCwd(char* buf, uint32_t size)
{
    if (g_CurrentTaskIndex < 0 || buf == 0 || size == 0)
        return -1;
    const char* cwd = g_Tasks[g_CurrentTaskIndex].cwd;
    uint32_t i = 0;
    while (cwd[i] && i + 1 < size)
    {
        buf[i] = cwd[i];
        i++;
    }
    buf[i] = 0;
    return (int)i;
}

// Set the current task's CWD (path should already be resolved/validated).
int Scheduler_SetCwd(const char* path)
{
    if (g_CurrentTaskIndex < 0 || path == 0 || path[0] == 0)
        return -1;
    char* cwd = g_Tasks[g_CurrentTaskIndex].cwd;
    uint32_t i = 0;
    while (path[i] && i < sizeof(g_Tasks[g_CurrentTaskIndex].cwd) - 1)
    {
        cwd[i] = path[i];
        i++;
    }
    if (path[i] != 0)
        return -1; // too long
    cwd[i] = 0;
    return 0;
}

int Scheduler_GetCurrentTaskIndex(void)
{
    return g_CurrentTaskIndex;
}

void Scheduler_SetTaskName(int taskId, const char* name)
{
    if (taskId < 0 || taskId >= MAX_TASKS) return;
    scheduler_set_task_name(&g_Tasks[taskId], name);
}

// Reap a zombie: release its stacks and return the slot to EXITED so
// AddTask can reuse it. Single definition used by the waitpid fast path,
// the exit wake path, and the kill wake path (previously the wake paths
// returned the child pid without reaping, leaking the slot forever).
static void scheduler_reap_zombie(Task* t)
{
    t->state = TASK_STATE_EXITED;
    t->pid = 0;
    t->parentPid = 0;
    t->exitStatus = 0;
    t->waitStatusPtr = 0;
    t->waitPidTarget = 0;
    if (t->kernelStackBase != 0) { kfree((void*)t->kernelStackBase); t->kernelStackBase = 0; }
    scheduler_discard_user_stack(t);
    t->stackTop = 0;
    t->userStackTop = 0;
    t->userEsp = 0;
    t->userStackBase = 0;
    t->name[0] = 0;
}

int Scheduler_Kill(int pid, int status)
{
    if (pid <= 0) return -1;
    for (int i = 0; i < MAX_TASKS; i++)
    {
        Task* t = &g_Tasks[i];
        if (t->pid != pid) continue;
        if (t->state == TASK_STATE_EXITED || t->state == TASK_STATE_ZOMBIE) return -1;
        if (i == g_CurrentTaskIndex)
        {
            Scheduler_ExitWithStatus(status);
            return 0;
        }

        int exitedPid = t->pid;
        int parentPid = t->parentPid;

        // Kill another task: close fds, free its address space, mark zombie/exited.
        VFS_CloseAllForSlot(i);
        if (t->pageDirectoryPhys != 0)
        {
            paging_destroy_address_space(t->pageDirectoryPhys);
            t->pageDirectoryPhys = 0;
            scheduler_discard_user_stack(t); // frames freed with address space
        }
        else
        {
            scheduler_free_user_stack_frames(t);
        }
        t->exitStatus = status;

        // Orphan live children and reap zombie children of the killed task.
        for (int j = 0; j < MAX_TASKS; j++)
        {
            Task* c = &g_Tasks[j];
            if (c == t || c->pid == 0) continue;
            if (c->parentPid != exitedPid) continue;
            if (c->state == TASK_STATE_ZOMBIE)
            {
                scheduler_reap_zombie(c);
            }
            else if (c->state != TASK_STATE_EXITED)
            {
                c->parentPid = 0;
            }
        }

        int hasParent = 0;
        if (parentPid != 0)
        {
            for (int j = 0; j < MAX_TASKS; j++)
            {
                if (g_Tasks[j].state != TASK_STATE_EXITED && g_Tasks[j].state != TASK_STATE_ZOMBIE &&
                    g_Tasks[j].pid == parentPid)
                {
                    hasParent = 1;
                    break;
                }
            }
        }

        if (hasParent)
        {
            t->state = TASK_STATE_ZOMBIE; // waitpid will reap stacks
        }
        else
        {
            t->state = TASK_STATE_EXITED;
            if (t->kernelStackBase != 0) { kfree((void*)t->kernelStackBase); t->kernelStackBase = 0; }
            t->stackTop = 0; t->userStackTop = 0; t->userEsp = 0; t->userStackBase = 0;
            t->userStackPhys = 0; t->userStackPages = 0;
            t->pid = 0; t->parentPid = 0; t->name[0] = 0;
        }

        // Wake only the actual parent if it is blocked waiting for this child.
        if (hasParent)
        {
            uint32_t callerDir = paging_get_kernel_directory();
            if (g_CurrentTaskIndex >= 0 && g_Tasks[g_CurrentTaskIndex].pageDirectoryPhys != 0)
                callerDir = g_Tasks[g_CurrentTaskIndex].pageDirectoryPhys;
            int wokeWaiter = 0;
            for (int j = 0; j < MAX_TASKS; j++)
            {
                Task* w = &g_Tasks[j];
                if (w->state != TASK_STATE_BLOCKED || w->sleepUntil != 0xFFFFFFFF)
                    continue;
                if (w->pid != parentPid)
                    continue;
                if (w->waitPidTarget != -1 && w->waitPidTarget != exitedPid)
                    continue;
                if (w->waitStatusPtr != 0)
                {
                    uint32_t pdir = w->pageDirectoryPhys ? w->pageDirectoryPhys : paging_get_kernel_directory();
                    paging_switch(pdir);
                    (void)copy_to_user(w->waitStatusPtr, &status, sizeof(status));
                    paging_switch(callerDir);
                }
                w->waitStatusPtr = 0;
                w->waitPidTarget = 0;
                w->ctx.eax = (uint32_t)exitedPid;
                w->state = TASK_STATE_READY;
                w->sleepUntil = 0;
                wokeWaiter = 1;
                break;
            }
            // The waiter consumed the exit status: reap now instead of
            // leaking the zombie slot until some unrelated cleanup.
            if (wokeWaiter && t->state == TASK_STATE_ZOMBIE)
                scheduler_reap_zombie(t);
        }
        return 0;
    }
    return -1;
}

// --- signals ---

static int scheduler_signal_is_default_ignore(int sig)
{
    return sig == SIGCHLD || sig == SIGCONT || sig == 23 || sig == 28;
}

static int scheduler_signal_is_default_fatal(int sig)
{
    if (scheduler_signal_is_default_ignore(sig))
        return 0;
    return sig >= 1 && sig <= SIG_MAX;
}

int Scheduler_SendSignal(int pid, int sig)
{
    if (pid <= 0 || sig < 0 || sig > SIG_MAX)
        return -1;

    Task* t = 0;
    for (int i = 0; i < MAX_TASKS; i++)
    {
        if (g_Tasks[i].pid == pid &&
            g_Tasks[i].state != TASK_STATE_EXITED &&
            g_Tasks[i].state != TASK_STATE_ZOMBIE)
        {
            t = &g_Tasks[i];
            break;
        }
    }
    if (t == 0)
        return -1;
    if (sig == 0)
        return 0; // existence check

    if (sig == SIGKILL)
        return Scheduler_Kill(pid, 128 + sig);

    // SIGCONT resumes a stopped task (default action; also clears stop).
    if (sig == SIGCONT)
    {
        t->sigPending &= ~(1u << sig);
        if (t->state == TASK_STATE_STOPPED)
        {
            t->state = TASK_STATE_READY;
            t->sleepUntil = 0;
        }
        return 0;
    }

    uint32_t disp = t->sigHandlers[sig];
    if (disp == 1)
        return 0; // ignored
    if (disp == 0)
    {
        if (!scheduler_signal_is_default_fatal(sig))
            return 0; // default ignore
        // Default STOP/TSTP: stop, do not kill.
        if (sig == SIGSTOP || sig == SIGTSTP)
        {
            // Signals may originate outside a task context (timer/early boot),
            // in which case g_CurrentTaskIndex is -1; never index the array.
            int self = (g_CurrentTaskIndex >= 0 && t == &g_Tasks[g_CurrentTaskIndex]);
            t->state = TASK_STATE_STOPPED;
            t->sleepUntil = 0;
            if (self)
                Scheduler_Yield(); // dispatch skips STOPPED; context saved there
            return 0;
        }
        return Scheduler_Kill(pid, 128 + sig);
    }

    // Caught: make pending. Wake blocked tasks only when the signal is
    // actually deliverable (not masked); sleepers return early, waitpid
    // waiters wake with EINTR (-4) instead of hanging until a child exits.
    t->sigPending |= (1u << sig);
    if ((t->sigPending & ~t->sigBlocked) != 0 && t->state == TASK_STATE_BLOCKED)
    {
        if (t->sleepUntil == 0xFFFFFFFF)
        {
            t->waitStatusPtr = 0;
            t->waitPidTarget = 0;
            t->ctx.eax = (uint32_t)-4; // -EINTR for the interrupted waitpid
        }
        t->state = TASK_STATE_READY;
        t->sleepUntil = 0;
    }
    return 0;
}

int Scheduler_SignalCurrent(int sig)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    return Scheduler_SendSignal(g_Tasks[g_CurrentTaskIndex].pid, sig);
}

uint32_t Scheduler_SetSignalHandler(int sig, uint32_t handler, uint32_t restorer)
{
    if (sig < 1 || sig > SIG_MAX || g_CurrentTaskIndex < 0)
        return (uint32_t)-1;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (sig == SIGKILL || sig == SIGSTOP)
        return t->sigHandlers[sig]; // uncatchable
    uint32_t prev = t->sigHandlers[sig];
    t->sigHandlers[sig] = handler;
    if (restorer != 0)
        t->sigRestorer = restorer;
    if (handler == 1)
        t->sigPending &= ~(1u << sig);
    return prev;
}

int Scheduler_SetSignalBlocked(uint32_t set, int how, uint32_t* oldOut)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (oldOut)
        *oldOut = t->sigBlocked;
    uint32_t unblockable = (1u << SIGKILL) | (1u << SIGSTOP);
    if (how == 0)
        t->sigBlocked |= set;
    else if (how == 1)
        t->sigBlocked &= ~set;
    else if (how == 2)
        t->sigBlocked = set;
    else
        return -1;
    t->sigBlocked &= ~unblockable;
    return 0;
}

// Deliver at most one pending caught signal into the stacked user frame.
// Returns 1 if a signal was delivered (or the task was terminated for a
// default-fatal signal), 0 otherwise.
int Scheduler_DeliverSignal(Registers* regs)
{
    if (regs == 0 || (regs->cs & 3) != 3 || g_CurrentTaskIndex < 0)
        return 0;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (t->state != TASK_STATE_RUNNING && t->state != TASK_STATE_READY)
        return 0;

    for (;;)
    {
        uint32_t avail = t->sigPending & ~t->sigBlocked;
        avail &= ~1u; // signo 0 unused
        if (avail == 0)
            return 0;

        int sig = 1;
        while (sig <= SIG_MAX && (avail & (1u << sig)) == 0)
            sig++;
        if (sig > SIG_MAX)
            return 0;

        t->sigPending &= ~(1u << sig);
        uint32_t disp = t->sigHandlers[sig];

        if (disp == 1)
            continue; // became ignored: drop and look for another
        if (disp == 0)
        {
            if (!scheduler_signal_is_default_fatal(sig))
                continue;
            // ExitWithStatus already dispatches and rewrites the outgoing frame.
            Scheduler_ExitWithStatus(128 + sig);
            return 1;
        }

        // Caught: build [restorer][sig][0][ucontext] call frame on user stack.
        uint32_t esp = regs->esp;
        uint32_t frameEsp = (esp - sizeof(SyscallSigFrame) - 16) & ~15u;
        uint32_t frameEnd = frameEsp + 16 + (uint32_t)sizeof(SyscallSigFrame);
        // Reject wrap/underflow and require the whole frame inside the mapped
        // user stack (leave a small guard slack above userStackBase).
        if (t->userStackBase == 0 || t->userStackTop <= t->userStackBase ||
            frameEsp < t->userStackBase + 256 || frameEnd > t->userStackTop ||
            frameEnd < frameEsp)
            continue; // no room: drop

        SyscallSigFrame* f = (SyscallSigFrame*)(frameEsp + 16);
        f->eax = regs->eax;
        f->ebx = regs->ebx;
        f->ecx = regs->ecx;
        f->edx = regs->edx;
        f->esi = regs->esi;
        f->edi = regs->edi;
        f->ebp = regs->ebp;
        f->esp = esp;
        f->eip = regs->eip;
        f->eflags = regs->eflags;

        uint32_t* sp = (uint32_t*)frameEsp;
        sp[0] = t->sigRestorer;
        sp[1] = (uint32_t)sig;
        sp[2] = 0;
        sp[3] = (uint32_t)f;

        regs->esp = frameEsp;
        regs->eip = disp;
        regs->eax = (uint32_t)sig;
        return 1;
    }
}

uint32_t Scheduler_Brk(uint32_t newTop)
{
    if (g_CurrentTaskIndex < 0)
        return (uint32_t)-1;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (t->heapTop == 0)
        t->heapTop = USER_HEAP_BASE;

    uint32_t oldTop = t->heapTop;
    if (newTop == 0)
        return oldTop;

    newTop = (newTop + PAGE_SIZE - 1) & PAGE_MASK;
    if (newTop < USER_HEAP_BASE || newTop > USER_HEAP_MAX)
        return (uint32_t)-1;

    if (newTop > oldTop)
    {
        uint32_t pd = t->pageDirectoryPhys ? t->pageDirectoryPhys
                                            : paging_get_kernel_directory();
        for (uint32_t va = oldTop; va < newTop; va += PAGE_SIZE)
        {
            // Do not grow heap into the fixed user-stack region/guard.
            if (va >= USER_STACK_GUARD_VA)
                return (uint32_t)-1;
            uint32_t frame = pmm_alloc_frame();
            if (frame == 0)
            {
                paging_unmap_range_to(pd, oldTop, va - oldTop);
                return (uint32_t)-1;
            }
            memset((void*)frame, 0, PAGE_SIZE);
            if (paging_map_range_to(pd, va, frame, PAGE_SIZE,
                                    PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0)
            {
                pmm_free_frame(frame);
                paging_unmap_range_to(pd, oldTop, va - oldTop);
                return (uint32_t)-1;
            }
        }
        t->heapTop = newTop;
    }
    else if (newTop < oldTop)
    {
        uint32_t pd = t->pageDirectoryPhys ? t->pageDirectoryPhys
                                            : paging_get_kernel_directory();
        paging_unmap_range_to(pd, newTop, oldTop - newTop);
        t->heapTop = newTop;
    }
    return oldTop;
}

int Scheduler_IsStackGuardFault(uint32_t addr)
{
    if (g_CurrentTaskIndex < 0)
        return 0;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (!t->isUser || t->userStackBase == 0)
        return 0;
    uint32_t guard = t->userStackBase - (t->userStackGrowPages * PAGE_SIZE) - PAGE_SIZE;
    return (addr >= guard && addr < guard + PAGE_SIZE) ? 1 : 0;
}

int Scheduler_GrowUserStack(uint32_t faultAddr)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (!t->isUser || t->userStackBase == 0 || t->pageDirectoryPhys == 0)
        return -1;
    uint32_t guard = t->userStackBase - (t->userStackGrowPages * PAGE_SIZE) - PAGE_SIZE;
    if (faultAddr < guard || faultAddr >= guard + PAGE_SIZE)
        return -1;
    if ((t->userStackPages + t->userStackGrowPages) >= USER_STACK_MAX_PAGES)
        return -1;
    // Don't grow into the heap region.
    if (guard <= USER_HEAP_MAX)
        return -1;

    uint32_t frame = pmm_alloc_frame();
    if (frame == 0)
        return -1;
    memset((void*)frame, 0, PAGE_SIZE);
    if (paging_map_range_to(t->pageDirectoryPhys, guard, frame, PAGE_SIZE,
                            PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0)
    {
        pmm_free_frame(frame);
        return -1;
    }

    // Mapped the guard page as stack; the new guard is implicitly one page lower.
    t->userStackGrowPages++;
    return 0;
}

static int scheduler_va_range_free(Task* t, uint32_t base, uint32_t length)
{
    uint32_t end = base + length;
    if (end < base) return 0;
    // reject overlap with heap
    uint32_t heapTop = t->heapTop ? t->heapTop : USER_HEAP_BASE;
    if (!(end <= USER_HEAP_BASE || base >= heapTop))
        return 0;
    // reject overlap with stack region (including guard and grown pages)
    if (t->userStackBase != 0)
    {
        uint32_t stackLow = t->userStackBase - (t->userStackGrowPages * PAGE_SIZE) - PAGE_SIZE;
        uint32_t stackHigh = USER_STACK_TOP_VA;
        if (!(end <= stackLow || base >= stackHigh))
            return 0;
    }
    // reject overlap with existing VMAs
    for (int i = 0; i < MAX_VMAS; i++)
    {
        if (!t->vmas[i].used) continue;
        uint32_t vbase = t->vmas[i].base;
        uint32_t vend = vbase + t->vmas[i].length;
        if (!(end <= vbase || base >= vend))
            return 0;
    }
    // reject identity-mapped kernel region
    if (base < PAGING_IDENTITY_SIZE)
        return 0;
    return 1;
}

uint32_t Scheduler_Mmap(uint32_t addrHint, uint32_t length, uint32_t prot, uint32_t flags)
{
    (void)prot;
    if (g_CurrentTaskIndex < 0)
        return (uint32_t)-1;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (!t->isUser || t->pageDirectoryPhys == 0)
        return (uint32_t)-1;
    if (length == 0)
        return (uint32_t)-1;
    if (!(flags & 0x20 /*MAP_ANONYMOUS*/))
        return (uint32_t)-1; // file-backed not supported

    uint32_t alignedLen = (length + PAGE_SIZE - 1) & PAGE_MASK;
    if (alignedLen == 0)
        return (uint32_t)-1;

    uint32_t base = 0;
    if (addrHint != 0)
    {
        base = addrHint & PAGE_MASK;
        if (base < USER_MMAP_BASE || base + alignedLen > USER_MMAP_TOP || base + alignedLen < base)
            return (uint32_t)-1;
        if (!scheduler_va_range_free(t, base, alignedLen))
            return (uint32_t)-1;
    }
    else
    {
        if (t->mmapNext == 0) t->mmapNext = USER_MMAP_TOP;
        uint32_t cursor = t->mmapNext;
        int found = 0;
        while (cursor >= USER_MMAP_BASE + alignedLen)
        {
            uint32_t cand = cursor - alignedLen;
            cand &= PAGE_MASK;
            if (cand < USER_MMAP_BASE) break;
            if (scheduler_va_range_free(t, cand, alignedLen))
            {
                base = cand;
                found = 1;
                break;
            }
            if (cursor < PAGE_SIZE * 2) break;
            cursor -= PAGE_SIZE;
        }
        if (!found)
            return (uint32_t)-1;
    }

    // Find free VMA slot
    int slot = -1;
    for (int i = 0; i < MAX_VMAS; i++)
    {
        if (!t->vmas[i].used) { slot = i; break; }
    }
    if (slot < 0)
        return (uint32_t)-1;

    uint32_t pflags = PAGE_PRESENT | PAGE_USER;
    if (prot == 0 || (prot & 0x2 /*PROT_WRITE*/))
        pflags |= PAGE_WRITABLE;

    for (uint32_t va = base; va < base + alignedLen; va += PAGE_SIZE)
    {
        uint32_t frame = pmm_alloc_frame();
        if (frame == 0)
        {
            paging_unmap_range_to(t->pageDirectoryPhys, base, va - base);
            return (uint32_t)-1;
        }
        memset((void*)frame, 0, PAGE_SIZE);
        if (paging_map_range_to(t->pageDirectoryPhys, va, frame, PAGE_SIZE, pflags) != 0)
        {
            pmm_free_frame(frame);
            paging_unmap_range_to(t->pageDirectoryPhys, base, va - base);
            return (uint32_t)-1;
        }
    }

    t->vmas[slot].base = base;
    t->vmas[slot].length = alignedLen;
    t->vmas[slot].prot = prot;
    t->vmas[slot].flags = flags;
    t->vmas[slot].used = 1;
    if (addrHint == 0)
        t->mmapNext = base; // next allocation below this one
    return base;
}

int Scheduler_Munmap(uint32_t addr, uint32_t length)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (!t->isUser || t->pageDirectoryPhys == 0)
        return -1;
    if (length == 0 || (addr & (PAGE_SIZE - 1)) != 0)
        return -1;
    uint32_t alignedLen = (length + PAGE_SIZE - 1) & PAGE_MASK;
    uint32_t end = addr + alignedLen;

    int found = 0;
    for (int i = 0; i < MAX_VMAS; i++)
    {
        if (!t->vmas[i].used) continue;
        uint32_t vbase = t->vmas[i].base;
        uint32_t vend = vbase + t->vmas[i].length;
        // Exact match or full coverage of a VMA: unmap whole VMA.
        if (addr <= vbase && end >= vend)
        {
            paging_unmap_range_to(t->pageDirectoryPhys, vbase, t->vmas[i].length);
            t->vmas[i].used = 0;
            found = 1;
        }
        // Exact single-VMA match
        else if (addr == vbase && alignedLen == t->vmas[i].length)
        {
            paging_unmap_range_to(t->pageDirectoryPhys, vbase, t->vmas[i].length);
            t->vmas[i].used = 0;
            found = 1;
        }
    }

    // Allow unmapping anonymous ranges even without VMA record (best-effort)
    // but only inside mmap region to avoid unmapping kernel/stack/heap by accident.
    if (!found)
    {
        if (addr >= USER_MMAP_BASE && end <= USER_MMAP_TOP && end > addr)
        {
            paging_unmap_range_to(t->pageDirectoryPhys, addr, alignedLen);
            return 0;
        }
        return -1;
    }
    return 0;
}

int Scheduler_ListProcs(SyscallProcInfo* out, int max)
{
    if (!out || max <= 0) return 0;
    int n = 0;
    for (int i = 0; i < MAX_TASKS && n < max; i++)
    {
        Task* t = &g_Tasks[i];
        if (t->state == TASK_STATE_EXITED) continue;
        if (t->pid == 0) continue;
        out[n].pid = t->pid;
        out[n].ppid = t->parentPid;
        out[n].state = (unsigned int)t->state;
        out[n].isUser = (unsigned int)t->isUser;
        for (int k = 0; k < TASK_NAME_MAX; k++) { out[n].name[k] = t->name[k]; if (t->name[k] == 0) break; }
        n++;
    }
    return n;
}

static inline uint32_t scheduler_stack_phys(const Task* t, uint32_t va)
{
    // Translate user VA -> physical using the task's page directory.
    // Page tables are identity-mapped so we can walk them directly.
    uint32_t pd = t->pageDirectoryPhys;
    if (pd == 0) return va;
    uint32_t* dir = (uint32_t*)pd;
    uint32_t pde = dir[va >> 22];
    if (!(pde & PAGE_PRESENT)) return 0;
    uint32_t* table = (uint32_t*)(pde & PAGE_MASK);
    uint32_t pte = table[(va >> 12) & 0x3FF];
    if (!(pte & PAGE_PRESENT)) return 0;
    return (pte & PAGE_MASK) | (va & 0xFFF);
}

static int scheduler_stack_write_u32(Task* t, uint32_t va, uint32_t val)
{
    if (va < t->userStackBase || va + 4 > t->userStackTop || t->userStackPhys == 0)
        return -1;
    *(uint32_t*)scheduler_stack_phys(t, va) = val;
    return 0;
}

static int scheduler_stack_write_bytes(Task* t, uint32_t va, const void* src, uint32_t len)
{
    if (len == 0) return 0;
    if (va < t->userStackBase || va + len > t->userStackTop || t->userStackPhys == 0)
        return -1;
    uint8_t* dst = (uint8_t*)scheduler_stack_phys(t, va);
    const uint8_t* s = (const uint8_t*)src;
    for (uint32_t i = 0; i < len; i++) dst[i] = s[i];
    return 0;
}

static uint32_t push_u32(Task* t, uint32_t sp, uint32_t val, int* ok)
{
    sp -= 4;
    if (scheduler_stack_write_u32(t, sp, val) != 0)
    {
        if (ok) *ok = 0;
        return sp;
    }
    return sp;
}

static int is_user_ptr(const void* p)
{
    uint32_t a = (uint32_t)(uintptr_t)p;
    return a != 0 && a < 0xC0000000u;
}

uint32_t Scheduler_PrepareUserStack(int taskId, const char* const* argv, const char* const* envp)
{
    if (taskId < 0 || taskId >= MAX_TASKS) return 0;
    Task* t = &g_Tasks[taskId];
    if (t->userStackBase == 0 || t->userStackTop == 0 || t->userStackPhys == 0) return 0;

    uint32_t sp = t->userStackTop;
    int argc = 0;
    int envc = 0;
    const char* argvDefault[1] = { 0 };
    const char* envpDefault[1] = { 0 };
    if (!argv || !is_user_ptr(argv)) argv = argvDefault;
    if (!envp || !is_user_ptr(envp)) envp = envpDefault;

    while (argc < 16 && is_user_ptr(argv[argc]) && argv[argc][0] != 0) argc++;
    while (envc < 16 && is_user_ptr(envp[envc]) && envp[envc][0] != 0) envc++;

    uint32_t argvPtrs[17];
    uint32_t envpPtrs[17];
    for (int i = 0; i < 17; i++) { argvPtrs[i] = 0; envpPtrs[i] = 0; }

    // push env strings
    for (int i = envc - 1; i >= 0; i--)
    {
        const char* s = envp[i];
        int len = 0; while (s[len] && len < 255) len++;
        sp -= (uint32_t)(len + 1);
        if (scheduler_stack_write_bytes(t, sp, s, (uint32_t)len + 1) != 0)
        { sp = t->userStackTop; t->userEsp = sp; t->ctx.esp = sp; return sp; }
        envpPtrs[i] = sp;
    }
    envpPtrs[envc] = 0;

    // push argv strings
    for (int i = argc - 1; i >= 0; i--)
    {
        const char* s = argv[i];
        int len = 0; while (s[len] && len < 255) len++;
        sp -= (uint32_t)(len + 1);
        if (scheduler_stack_write_bytes(t, sp, s, (uint32_t)len + 1) != 0)
        { sp = t->userStackTop; t->userEsp = sp; t->ctx.esp = sp; return sp; }
        argvPtrs[i] = sp;
    }
    argvPtrs[argc] = 0;

    // align
    sp &= ~3u;
    if (sp < t->userStackBase + 64) { sp = t->userStackTop; t->userEsp = sp; t->ctx.esp = sp; return sp; }

    int ok = 1;
    // push envp pointers
    sp = push_u32(t, sp, 0, &ok);
    for (int i = envc - 1; i >= 0 && ok; i--) sp = push_u32(t, sp, envpPtrs[i], &ok);
    uint32_t envpPtr = sp;

    // push argv pointers
    sp = push_u32(t, sp, 0, &ok);
    for (int i = argc - 1; i >= 0 && ok; i--) sp = push_u32(t, sp, argvPtrs[i], &ok);
    uint32_t argvPtr = sp;

    // push argc, argv, envp, return address
    sp = push_u32(t, sp, envpPtr, &ok);
    sp = push_u32(t, sp, argvPtr, &ok);
    sp = push_u32(t, sp, (uint32_t)argc, &ok);
    sp = push_u32(t, sp, 0, &ok); // return address
    if (!ok) { sp = t->userStackTop; }

    t->userEsp = sp;
    t->ctx.esp = sp; // keep consistent
    return sp;
}

int Scheduler_WaitPid(int pid, int* statusOut, int options)
{
    if (g_CurrentTaskIndex < 0)
        return -1;
    if (options & ~1) // only WNOHANG supported
        return -1;
    if (pid == 0 || pid < -1)
        return -1;

    int currentPid = g_Tasks[g_CurrentTaskIndex].pid;

    for (;;)
    {
        int foundChild = 0;
        for (int i = 0; i < MAX_TASKS; i++)
        {
            Task* t = &g_Tasks[i];
            if (t->pid == 0) continue;
            if (t->parentPid != currentPid) continue;
            if (pid != -1 && t->pid != pid) continue;

            foundChild = 1;
            if (t->state == TASK_STATE_ZOMBIE)
            {
                int childPid = t->pid;
                int st = t->exitStatus;
                if (statusOut)
                {
                    if (copy_to_user(statusOut, &st, sizeof(st)) != 0)
                        return -1;
                }
                // Reap (user stack frames were already freed with the
                // address space on exit; discard is idempotent).
                scheduler_reap_zombie(t);
                return childPid;
            }
        }

        if (!foundChild)
            return -1;

        if (options & 1) // WNOHANG
            return 0;

        // Block until a matching child exits. Dispatch rewrites the outgoing iret
        // frame to the next task; when this parent is later woken by
        // Scheduler_ExitWithStatus it resumes in user mode right after the
        // int 0x80 with eax = child pid (status written via waitStatusPtr),
        // so we must NOT loop here: returning -2 lets the syscall handler
        // unwind to isr_common's iret which enters the next task.
        g_Tasks[g_CurrentTaskIndex].state = TASK_STATE_BLOCKED;
        g_Tasks[g_CurrentTaskIndex].sleepUntil = 0xFFFFFFFF; // wake on child exit
        g_Tasks[g_CurrentTaskIndex].waitStatusPtr = statusOut;
        g_Tasks[g_CurrentTaskIndex].waitPidTarget = pid;
        Scheduler_SyscallGuardRelease();
        Scheduler_Dispatch();
        Scheduler_SyscallGuardReacquire();
        return -2;
    }
}

void Scheduler_SleepTicks(uint32_t ticks)
{
    if (g_CurrentTaskIndex < 0)
        return;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (t->state != TASK_STATE_RUNNING)
        return;
    // Clamp to signed-positive range so the deadline cannot wrap into
    // the past (or onto the 0xFFFFFFFF waitpid sentinel).
    if (ticks > 0x7FFFFFFFu)
        ticks = 0x7FFFFFFFu;
    t->sleepUntil = g_TickCount + ticks;
    t->state = TASK_STATE_BLOCKED;
    t->quantumLeft = 0;
    if (g_ISRRegs != NULL)
    {
        Scheduler_SyscallGuardRelease();
        Scheduler_Dispatch();
        Scheduler_SyscallGuardReacquire();
    }
}

void Scheduler_Exit(void)
{
    Scheduler_ExitWithStatus(0);
}

void Scheduler_ExitWithStatus(int status)
{
    if (g_CurrentTaskIndex < 0)
        return;
    Task* t = &g_Tasks[g_CurrentTaskIndex];
    if (t->state != TASK_STATE_RUNNING)
        return;

    // A fault or fatal signal can terminate a task from inside a syscall.
    // Clear the guard before dispatching so the next task does not inherit a
    // nonzero syscall depth, which would disable timer preemption for good.
    Scheduler_SyscallGuardReset();

    // Close this process's file descriptors (flushing writable files).
    VFS_CloseAllForSlot(g_CurrentTaskIndex);

    uint32_t dir = t->pageDirectoryPhys;
    int exitedPid = t->pid;
    int parentPid = t->parentPid;
    t->pageDirectoryPhys = 0;
    t->exitStatus = status;

    // Free address space now (switch to kernel dir first).
    if (dir != 0)
    {
        paging_switch(paging_get_kernel_directory());
        paging_destroy_address_space(dir);
        // Stack frames were mapped in this address space and freed with it.
        scheduler_discard_user_stack(t);
    }
    else
    {
        // No address space (kernel-dir task): free stack frames directly if any.
        scheduler_free_user_stack_frames(t);
    }

    // Orphan live children so they self-reap on exit, and reap any zombie
    // children this process never waited for (prevents zombie leaks).
    for (int i = 0; i < MAX_TASKS; i++)
    {
        Task* c = &g_Tasks[i];
        if (c == t || c->pid == 0) continue;
        if (c->parentPid != exitedPid) continue;
        if (c->state == TASK_STATE_ZOMBIE)
        {
            // Parent is exiting without waiting: reap the zombie now.
            scheduler_reap_zombie(c);
        }
        else if (c->state != TASK_STATE_EXITED)
        {
            c->parentPid = 0; // orphan: will self-clean on exit
        }
    }

    // If parent is waiting, make us a zombie so it can collect status.
    // Otherwise mark exited immediately.
    int hasParent = 0;
    if (parentPid != 0)
    {
        for (int i = 0; i < MAX_TASKS; i++)
        {
            if (g_Tasks[i].state != TASK_STATE_EXITED && g_Tasks[i].state != TASK_STATE_ZOMBIE &&
                g_Tasks[i].pid == parentPid)
            {
                hasParent = 1;
                break;
            }
        }
    }
    if (hasParent)
    {
        t->state = TASK_STATE_ZOMBIE;
        // Keep kernel/user stack bookkeeping for waitpid/reap; frames/dir already handled.
    }
    else
    {
        t->state = TASK_STATE_EXITED;
        // Can't free current kernel stack while using it; user stack frames were
        // already freed with the address space above.
        t->userStackBase = 0;
        t->userStackTop = 0;
        t->userEsp = 0;
        t->pid = 0;
        t->parentPid = 0;
        t->name[0] = 0;
        // kernelStackBase remains; AddTask will reclaim on slot reuse.
    }

    // Wake only the parent if it is blocked in waitpid for this child (or any).
    if (hasParent)
    {
        int wokeWaiter = 0;
        for (int i = 0; i < MAX_TASKS; i++)
        {
            Task* w = &g_Tasks[i];
            if (w->state != TASK_STATE_BLOCKED || w->sleepUntil != 0xFFFFFFFF)
                continue;
            if (w->pid != parentPid)
                continue;
            if (w->waitPidTarget != -1 && w->waitPidTarget != exitedPid)
                continue;
            if (w->waitStatusPtr != 0)
            {
                uint32_t pdir = w->pageDirectoryPhys ? w->pageDirectoryPhys : paging_get_kernel_directory();
                paging_switch(pdir);
                (void)copy_to_user(w->waitStatusPtr, &status, sizeof(status));
                paging_switch(paging_get_kernel_directory());
            }
            w->waitStatusPtr = 0;
            w->waitPidTarget = 0;
            w->ctx.eax = (uint32_t)exitedPid;
            w->state = TASK_STATE_READY;
            w->sleepUntil = 0;
            wokeWaiter = 1;
            break; // one waiter consumes this zombie
        }
        if (wokeWaiter && t->state == TASK_STATE_ZOMBIE)
            scheduler_reap_zombie(t);
    }

    Scheduler_Dispatch();
}
