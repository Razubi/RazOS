#include "isr.h"
#include "idt.h"
#include "gdt.h"
#include "io.h"
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <debug.h>
#include <scheduler/scheduler.h>
#include <syscall/syscall.h>
#include <hal/vfs.h>
#include <drivers/keyboard.h>
#include <drivers/mouse.h>
#include <drivers/mouse.h>
#include <drivers/framebuffer.h>
#include <drivers/input.h>
#include <drivers/usb.h> // usb_poll_hid() cooperative HID polling hook
#include <drivers/rtc.h>
#include <drivers/acpi.h>
#include <arch/i686/vga_text.h>

uint32_t keyboard_termios_flags(void);
void keyboard_set_termios_flags(uint32_t flags);
#include <fs/fat.h>
#include <fs/elf.h>
#include <memory/paging.h>
#include <memory/pmm.h>

#define MODULE          "ISR"

ISRHandler g_ISRHandlers[256];

// Set for the duration of an interrupt/syscall so the scheduler can rewrite
// the stacked context when switching tasks from within an interrupt handler.
Registers* g_ISRRegs = NULL;

#define USER_ADDR_LIMIT 0xC0000000u
#define USER_ADDR_BASE  0x40000000u

static int user_range_ok(const void* ptr, uint32_t len)
{
    if (ptr == NULL) return 0;
    uint32_t start = (uint32_t)(uintptr_t)ptr;
    if (start < USER_ADDR_BASE || start >= USER_ADDR_LIMIT) return 0;
    if (len == 0) return 1;
    uint32_t end = start + len;
    if (end < start) return 0; // overflow
    if (end > USER_ADDR_LIMIT) return 0;
    // Range is plausible: also require the pages to be mapped user-accessible
    // in the current address space, so callers that hand the pointer to code
    // without a fault-recovery hook cannot fault the kernel.
    return paging_is_user_range_mapped(start, len);
}

static int user_cstr_ok(const char* s, uint32_t maxLen)
{
    if (s == NULL) return 0;
    uint32_t start = (uint32_t)(uintptr_t)s;
    if (start < USER_ADDR_BASE || start >= USER_ADDR_LIMIT) return 0;
    const volatile char* vs = (const volatile char*)s;
    uint32_t prevHook = g_user_copy_recovery_eip;
    g_user_copy_fault_addr = 0;
    g_user_copy_recovery_eip = (uint32_t)&&fault;
    // bounded scan
    for (uint32_t i = 0; i < maxLen; i++)
    {
        uint32_t addr = start + i;
        if (addr < start || addr < USER_ADDR_BASE || addr >= USER_ADDR_LIMIT) { g_user_copy_recovery_eip = prevHook; return 0; }
        if (vs[i] == '\0') { g_user_copy_recovery_eip = prevHook; return 1; }
    }
    g_user_copy_recovery_eip = prevHook;
    return 0; // not terminated within limit
fault:
    g_user_copy_recovery_eip = prevHook;
    return 0;
}

// Fault-safe probe: touches pages with a page-fault recovery hook so an
// unmapped user address returns 0 instead of killing the task mid-syscall.
static int user_probe_read(const void* ptr, uint32_t len)
{
    if (len == 0) return 1;
    if (!user_range_ok(ptr, len)) return 0;
    const volatile uint8_t* p = (const volatile uint8_t*)ptr;
    uint32_t prevHook = g_user_copy_recovery_eip;
    g_user_copy_fault_addr = 0;
    g_user_copy_recovery_eip = (uint32_t)&&fault;
    for (uint32_t i = 0; i < len; i += 4096)
    {
        (void)p[i];
    }
    (void)p[len - 1];
    g_user_copy_recovery_eip = prevHook;
    return 1;
fault:
    g_user_copy_recovery_eip = prevHook;
    return 0;
}

static int user_probe_write(void* ptr, uint32_t len)
{
    if (len == 0) return 1;
    if (!user_range_ok(ptr, len)) return 0;
    volatile uint8_t* p = (volatile uint8_t*)ptr;
    uint32_t prevHook = g_user_copy_recovery_eip;
    g_user_copy_fault_addr = 0;
    g_user_copy_recovery_eip = (uint32_t)&&fault;
    for (uint32_t i = 0; i < len; i += 4096)
    {
        uint8_t v = p[i];
        p[i] = v;
    }
    {
        uint8_t v = p[len - 1];
        p[len - 1] = v;
    }
    g_user_copy_recovery_eip = prevHook;
    return 1;
fault:
    g_user_copy_recovery_eip = prevHook;
    return 0;
}

// Copy bytes from user space into a kernel buffer. Returns 0 on success, -1 on fault/invalid range.
int copy_from_user(void* dst, const void* user_src, uint32_t len)
{
    if (len == 0) return 0;
    if (!user_range_ok(user_src, len)) return -1;
    volatile uint8_t* d = (volatile uint8_t*)dst;
    const volatile uint8_t* s = (const volatile uint8_t*)user_src;
    uint32_t prevHook = g_user_copy_recovery_eip;
    g_user_copy_fault_addr = 0;
    g_user_copy_recovery_eip = (uint32_t)&&fault;
    for (uint32_t i = 0; i < len; i++)
        d[i] = s[i];
    g_user_copy_recovery_eip = prevHook;
    return 0;
fault:
    g_user_copy_recovery_eip = prevHook;
    return -1;
}

// Copy bytes from a kernel buffer into user space. Returns 0 on success, -1 on fault/invalid range.
int copy_to_user(void* user_dst, const void* src, uint32_t len)
{
    if (len == 0) return 0;
    if (!user_range_ok(user_dst, len)) return -1;
    volatile uint8_t* d = (volatile uint8_t*)user_dst;
    const volatile uint8_t* s = (const volatile uint8_t*)src;
    uint32_t prevHook = g_user_copy_recovery_eip;
    g_user_copy_fault_addr = 0;
    g_user_copy_recovery_eip = (uint32_t)&&fault;
    for (uint32_t i = 0; i < len; i++)
        d[i] = s[i];
    g_user_copy_recovery_eip = prevHook;
    return 0;
fault:
    g_user_copy_recovery_eip = prevHook;
    return -1;
}

// Copy a NUL-terminated string from user space into a kernel buffer.
// Returns 0 on success, -1 on fault/invalid/unterminated.
static int copy_user_string(char* dst, const char* user_src, uint32_t dstSize)
{
    if (dst == NULL || dstSize == 0) return -1;
    if (user_src == NULL) return -1;
    uint32_t start = (uint32_t)(uintptr_t)user_src;
    if (start < USER_ADDR_BASE || start >= USER_ADDR_LIMIT) return -1;
    const volatile char* s = (const volatile char*)user_src;
    uint32_t prevHook = g_user_copy_recovery_eip;
    g_user_copy_fault_addr = 0;
    g_user_copy_recovery_eip = (uint32_t)&&fault;
    for (uint32_t i = 0; i < dstSize; i++)
    {
        uint32_t addr = start + i;
        if (addr < start || addr < USER_ADDR_BASE || addr >= USER_ADDR_LIMIT) { g_user_copy_recovery_eip = prevHook; return -1; }
        char c = s[i];
        dst[i] = c;
        if (c == '\0') { g_user_copy_recovery_eip = prevHook; return 0; }
    }
    g_user_copy_recovery_eip = prevHook;
    dst[dstSize - 1] = '\0';
    return -1; // not terminated within dstSize
fault:
    g_user_copy_recovery_eip = prevHook;
    return -1;
}

#define KARG_MAX_ARGS 16
#define KARG_MAX_STR  128

typedef struct {
    char storage[KARG_MAX_ARGS + 1][KARG_MAX_STR];
    const char* ptrs[KARG_MAX_ARGS + 1];
    int argc;
} KernelArgs;

static void kargs_clear(KernelArgs* out)
{
    uint8_t* p = (uint8_t*)out;
    for (uint32_t i = 0; i < sizeof(*out); i++) p[i] = 0;
}

static void kstr_copy(char* dst, const char* src, uint32_t max)
{
    uint32_t i = 0;
    if (!dst || max == 0) return;
    if (!src) { dst[0] = 0; return; }
    while (src[i] && i + 1 < max) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

// Copy argv-style user string array into kernel-owned buffers so exec/spawn
// never dereferences user argv/envp pointers or strings after this point.
static int copy_user_argv(KernelArgs* out, const char* const* user_argv, const char* fallback0)
{
    if (!out) return -1;
    kargs_clear(out);
    if (user_argv == NULL)
    {
        if (fallback0)
        {
            kstr_copy(out->storage[0], fallback0, KARG_MAX_STR);
            out->ptrs[0] = out->storage[0];
            out->ptrs[1] = NULL;
            out->argc = 1;
        }
        else
        {
            out->ptrs[0] = NULL;
            out->argc = 0;
        }
        return 0;
    }
    if (!user_range_ok(user_argv, sizeof(char*) * (KARG_MAX_ARGS + 1)))
        return -1;

    for (int i = 0; i < KARG_MAX_ARGS; i++)
    {
        const char* uptr = NULL;
        if (copy_from_user(&uptr, &user_argv[i], sizeof(uptr)) != 0)
            return -1;
        if (uptr == NULL)
        {
            out->ptrs[i] = NULL;
            out->argc = i;
            return 0;
        }
        if (copy_user_string(out->storage[i], uptr, KARG_MAX_STR) != 0)
            return -1;
        out->ptrs[i] = out->storage[i];
    }
    out->ptrs[KARG_MAX_ARGS] = NULL;
    out->argc = KARG_MAX_ARGS;
    {
        const char* uptr = (const char*)1;
        if (copy_from_user(&uptr, &user_argv[KARG_MAX_ARGS], sizeof(uptr)) != 0)
            return -1;
        if (uptr != NULL)
            return -1;
    }
    return 0;
}

static const char* const g_Exceptions[] = {
    "Divide by zero error",
    "Debug",
    "Non-maskable Interrupt",
    "Breakpoint",
    "Overflow",
    "Bound Range Exceeded",
    "Invalid Opcode",
    "Device Not Available",
    "Double Fault",
    "Coprocessor Segment Overrun",
    "Invalid TSS",
    "Segment Not Present",
    "Stack-Segment Fault",
    "General Protection Fault",
    "Page Fault",
    "",
    "x87 Floating-Point Exception",
    "Alignment Check",
    "Machine Check",
    "SIMD Floating-Point Exception",
    "Virtualization Exception",
    "Control Protection Exception ",
    "",
    "",
    "",
    "",
    "",
    "",
    "Hypervisor Injection Exception",
    "VMM Communication Exception",
    "Security Exception",
    ""
};

void i686_ISR_InitializeGates();
extern void i686_ISR128();   // vector 0x80 (stubs are named by decimal vector)

extern void i686_Halt();

void i686_Panic()
{
    // Fatal kernel error: halt the system.
    i686_Halt();
}

void __attribute__((cdecl)) i686_Syscall_Handler(Registers* regs);

void i686_ISR_Initialize()
{
    i686_ISR_InitializeGates();
    for (int i = 0; i < 256; i++)
        i686_IDT_EnableGate(i);

    // int 0x80 must be callable from ring 3, so give its gate DPL 3
    i686_IDT_SetGate(0x80, i686_ISR128, i686_GDT_CODE_SEGMENT, IDT_FLAG_RING3 | IDT_FLAG_GATE_32BIT_INT);

    // register the syscall handler for int 0x80
    i686_ISR_RegisterHandler(0x80, i686_Syscall_Handler);
}

void __attribute__((cdecl)) i686_Syscall_Handler(Registers* regs)
{
    // i386 syscall interface: int 0x80, syscall number in eax, arguments in ebx/ecx/edx/esi/edi/ebp
    int syscall = regs->eax;
    int arg1 = regs->ebx;
    int arg2 = regs->ecx;
    int arg3 = regs->edx;

    // Defer preemption for the duration of this handler. SYS_EXEC/SYS_SPAWN
    // re-enable interrupts around the slow ELF load so IRQs can buffer typed
    // input; without this guard a timer tick could switch tasks mid-syscall
    // while we still own `regs` and the current address space.
    Scheduler_EnterSyscall();

    switch (syscall)
    {
        case SYS_EXIT:
            if ((regs->cs & 3) == 3)
            {
                // Scheduler_ExitWithStatus dispatches and rewrites the stacked
                // frame for the next task. Return to the ISR epilogue so its
                // iret enters that task; dispatching again or halting here
                // would freeze the whole machine.
                // Releasing frame ownership on any user exit is safe: the
                // presenter (GUI) re-acquires it with its next present, and
                // until then wheel sentinels merely reach the keyboard ring
                // (which the GUI swallows while it is alive).
                VGA_SetFrameOwnerActive(0);
                // Exiting graphics owner: restore the text console.
                if (Scheduler_GetCurrentTaskIndex() == fb_owner())
                    (void)fb_enable(-1);
                Scheduler_ExitWithStatus((int)arg1);
                break;
            }
            // Ring-0 exit has no user frame to return to.
            i686_Halt();
            break;

        case SYS_WRITE:
        {
            // Chunked copy_from_user to avoid faulting inside VFS on a bad user buffer.
            if (arg3 < 0) { regs->eax = (uint32_t)-1; break; }
            uint32_t remaining = (uint32_t)arg3;
            uint32_t offset = 0;
            int total = 0;
            uint8_t kbuf[256];
            if (remaining == 0)
            {
                regs->eax = (uint32_t)VFS_Write((fd_t)arg1, (uint8_t*)(uint32_t)arg2, 0);
                break;
            }
            if (!user_range_ok((const void*)(uintptr_t)arg2, remaining)) { regs->eax = (uint32_t)-1; break; }
            while (remaining > 0)
            {
                uint32_t chunk = remaining < sizeof(kbuf) ? remaining : sizeof(kbuf);
                if (copy_from_user(kbuf, (const uint8_t*)(uintptr_t)arg2 + offset, chunk) != 0)
                {
                    regs->eax = (uint32_t)(total > 0 ? total : -1);
                    total = -2; /* sentinel: done */
                    break;
                }
                int w = VFS_Write((fd_t)arg1, kbuf, (size_t)chunk);
                if (w < 0)
                {
                    regs->eax = (uint32_t)(total > 0 ? total : w);
                    total = -2;
                    break;
                }
                total += w;
                offset += (uint32_t)w;
                remaining -= (uint32_t)w;
                if ((uint32_t)w < chunk) break;
            }
            if (total != -2)
                regs->eax = (uint32_t)total;
            break;
        }

        case SYS_READ:
        {
            // Chunked VFS_Read + copy_to_user to avoid faulting inside VFS on a bad user buffer.
            if (arg3 < 0) { regs->eax = (uint32_t)-1; break; }
            uint32_t remaining = (uint32_t)arg3;
            uint32_t offset = 0;
            int total = 0;
            uint8_t kbuf[256];
            if (remaining == 0)
            {
                regs->eax = (uint32_t)VFS_Read((fd_t)arg1, (uint8_t*)(uintptr_t)arg2, 0);
                break;
            }
            if (!user_range_ok((void*)(uintptr_t)arg2, remaining)) { regs->eax = (uint32_t)-1; break; }
            while (remaining > 0)
            {
                uint32_t chunk = remaining < sizeof(kbuf) ? remaining : sizeof(kbuf);
                int r = VFS_Read((fd_t)arg1, kbuf, (size_t)chunk);
                if (r < 0)
                {
                    regs->eax = (uint32_t)(total > 0 ? total : r);
                    total = -2;
                    break;
                }
                if (r == 0) break;
                if (copy_to_user((uint8_t*)(uintptr_t)arg2 + offset, kbuf, (uint32_t)r) != 0)
                {
                    regs->eax = (uint32_t)(total > 0 ? total : -1);
                    total = -2;
                    break;
                }
                total += r;
                offset += (uint32_t)r;
                remaining -= (uint32_t)r;
                if ((uint32_t)r < chunk) break;
            }
            if (total != -2)
                regs->eax = (uint32_t)total;
            break;
        }

        case SYS_GET_TICKS:
            regs->eax = Scheduler_GetTicks();
            break;

        case SYS_YIELD:
            // Cooperative HID polling point (GUI/fbtest/shell poll loops
            // yield constantly): give USB HID one bounded poll per yield.
            usb_poll_hid();
            // Write the return value before dispatching: Dispatch rewrites
            // regs for the next task, and SaveContext must capture eax=0 for
            // this task when it is later resumed.
            regs->eax = 0;
            Scheduler_Yield();
            break;

        case SYS_GETPID:
            regs->eax = (uint32_t)Scheduler_GetPid();
            break;

        case SYS_SLEEP:
            // Set return value before dispatching: SleepTicks may switch away,
            // and writing regs after dispatch would corrupt the next task.
            regs->eax = 0;
            Scheduler_SleepTicks((uint32_t)arg1);
            break;

        case SYS_OPEN:
        {
            char kpath[256];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Open(kpath, (int)arg2);
            break;
        }

        case SYS_CLOSE:
        {
            fd_t fd = (fd_t)arg1;
            regs->eax = (uint32_t)VFS_Close(fd);
            break;
        }

        case SYS_DUP2:
            regs->eax = (uint32_t)VFS_Dup2((fd_t)arg1, (fd_t)arg2);
            break;

        case SYS_PIPE:
        {
            fd_t kfds[2];
            if (!user_range_ok((void*)(uintptr_t)arg1, sizeof(kfds))) { regs->eax = (uint32_t)-1; break; }
            int rc = VFS_Pipe(kfds);
            if (rc == 0)
            {
                if (copy_to_user((void*)(uintptr_t)arg1, kfds, sizeof(kfds)) != 0)
                {
                    // Best-effort rollback: close the created fds.
                    VFS_Close(kfds[0]);
                    VFS_Close(kfds[1]);
                    regs->eax = (uint32_t)-1;
                    break;
                }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_EXEC:
        {
            const char* const* argv = (const char* const*)(uintptr_t)arg2;
            const char* const* envp = (const char* const*)(uintptr_t)arg3;
            char kpath[256];
            char resolved[VFS_PATH_MAX];
            uint32_t entry = 0;
            uint32_t dir = 0;
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            KernelArgs kargv, kenvp;
            if (copy_user_argv(&kargv, argv, kpath) != 0) { regs->eax = (uint32_t)-1; break; }
            if (copy_user_argv(&kenvp, envp, NULL) != 0) { regs->eax = (uint32_t)-1; break; }
            int loadOk = 0;
            if (VFS_ResolvePath(kpath, resolved, sizeof(resolved)) == 0)
            {
                // Allow keyboard/mouse IRQs to buffer typed-ahead keys while
                // the (slow) ELF load runs with interrupts otherwise masked.
                // Preemption is deferred by Scheduler_EnterSyscall() until
                // Scheduler_LeaveSyscall() at the end of this handler.
                i686_EnableInterrupts();
                loadOk = (elf_load(resolved, &entry, &dir) == 0);
                i686_DisableInterrupts();
            }
            if (loadOk)
            {
                const char* name = kpath;
                for (const char* p = kpath; *p; p++) if (*p == '/') name = p + 1;
                int cur = Scheduler_GetCurrentTaskIndex();
                Scheduler_SetTaskName(cur, name);
                // Fresh user VA stack mapped in the new address space.
                if (Scheduler_PrepareExecStack(cur, dir) != 0)
                {
                    paging_destroy_address_space(dir);
                    regs->eax = (uint32_t)-1;
                    break;
                }
                uint32_t userEsp = Scheduler_PrepareUserStack(cur, kargv.ptrs, kenvp.ptrs);
                // Exec replaces the process image: close inherited FAT handles,
                // pipes and terminal ends. VFS_ResetProcessFds releases those
                // entries and restores the standard device fds 0..4.
                VFS_ResetProcessFds(cur);
                Scheduler_ReplaceCurrentExWithStack((TaskEntry)(uintptr_t)entry, 0, dir, userEsp);
                regs->eax = 0;
            }
            else
            {
                regs->eax = (uint32_t)-1;
            }
            break;
        }

        case SYS_SPAWN:
        {
            const char* const* argv = (const char* const*)(uintptr_t)arg2;
            const char* const* envp = (const char* const*)(uintptr_t)arg3;
            uint32_t entry = 0;
            uint32_t dir = 0;
            char kpath[256];
            char resolved[VFS_PATH_MAX];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            KernelArgs kargv, kenvp;
            if (copy_user_argv(&kargv, argv, kpath) != 0) { regs->eax = (uint32_t)-1; break; }
            if (copy_user_argv(&kenvp, envp, NULL) != 0) { regs->eax = (uint32_t)-1; break; }
            if (VFS_ResolvePath(kpath, resolved, sizeof(resolved)) != 0) { regs->eax = (uint32_t)-1; break; }
            i686_EnableInterrupts();
            int loadRc = elf_load(resolved, &entry, &dir);
            i686_DisableInterrupts();
            if (loadRc == 0)
            {
                int slot = Scheduler_AddUserTask((TaskEntry)(uintptr_t)entry, 0);
                if (slot >= 0)
                {
                    if (Scheduler_SetTaskAddressSpace(slot, dir) != 0)
                    {
                        // SetTaskAddressSpace may have partially mapped; free slot/dir.
                        Scheduler_RemoveTask(slot);
                        regs->eax = (uint32_t)-1;
                        break;
                    }
                    // Child inherits the parent's FD table (shared descriptions).
                    VFS_InheritFds(Scheduler_GetCurrentTaskIndex(), slot);
                    // name from path
                    const char* name = resolved;
                    for (const char* p = resolved; *p; p++) if (*p == '/') name = p + 1;
                    Scheduler_SetTaskName(slot, name);
                    // Map the pre-allocated user stack into the child's address space,
                    // then write argv/envp. Without the mapping the child faults on
                    // first stack access (and unhandled user faults panic the kernel).
                    if (Scheduler_MapUserStack(slot) != 0)
                    {
                        // RemoveTask destroys the task-owned address space.
                        Scheduler_RemoveTask(slot);
                        regs->eax = (uint32_t)-1;
                        break;
                    }
                    Scheduler_PrepareUserStack(slot, kargv.ptrs, kenvp.ptrs);
                    regs->eax = (uint32_t)Scheduler_GetTaskPid(slot);
                }
                else
                {
                    paging_destroy_address_space(dir);
                    regs->eax = (uint32_t)-1;
                }
            }
            else
            {
                regs->eax = (uint32_t)-1;
            }
            break;
        }

        case SYS_WAITPID:
        {
            int pid = (int)arg1;
            int* statusOut = (int*)(uintptr_t)arg2;
            int options = (int)arg3;
            if (statusOut && !user_probe_write(statusOut, sizeof(*statusOut))) { regs->eax = (uint32_t)-1; break; }
            int result = Scheduler_WaitPid(pid, statusOut, options);
            // -2: caller blocked and dispatch already rewrote the outgoing
            // frame; the wake path delivers (pid in eax, status via pointer).
            // Touching regs->eax here would corrupt the next task's frame.
            if (result != -2)
                regs->eax = (uint32_t)result;
            break;
        }

        case SYS_READDIR:
        {
            char kpath[256];
            // VFS_Readdir writes the filename into out->name. Use a kernel
            // buffer and copy out: a user pointer whose name field crosses an
            // unmapped page would otherwise fault inside fat_format_short_name
            // with no recovery hook and panic the kernel.
            SyscallDirent kd;
            uint32_t index = arg2;
            SyscallDirent* out = (SyscallDirent*)(uintptr_t)arg3;
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            if (!user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            int rc = VFS_Readdir(kpath, index, &kd);
            if (rc == 1)
            {
                if (copy_to_user(out, &kd, sizeof(kd)) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_FDREADDIR:
        {
            SyscallDirent kd;
            SyscallDirent* out = (SyscallDirent*)(uintptr_t)arg2;
            if (!user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            int rc = VFS_FdReaddir((fd_t)arg1, &kd);
            if (rc == 1)
            {
                if (copy_to_user(out, &kd, sizeof(kd)) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_LSEEK:
            regs->eax = (uint32_t)VFS_Lseek((fd_t)arg1, (int)arg2, (int)arg3);
            break;

        case SYS_STAT:
        {
            char kpath[256];
            SyscallStat st;
            SyscallStat* out = (SyscallStat*)(uintptr_t)arg2;
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            if (!user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            int rc = VFS_Stat(kpath, &st);
            if (rc == 0)
            {
                if (copy_to_user(out, &st, sizeof(st)) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_FSTAT:
        {
            SyscallStat st;
            SyscallStat* out = (SyscallStat*)(uintptr_t)arg2;
            if (!user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            int rc = VFS_Fstat((fd_t)arg1, &st);
            if (rc == 0)
            {
                if (copy_to_user(out, &st, sizeof(st)) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_GETCWD:
        {
            char* buf = (char*)(uintptr_t)arg1;
            size_t size = (size_t)arg2;
            char kbuf[VFS_PATH_MAX];
            if (size == 0 || size > VFS_PATH_MAX) { regs->eax = (uint32_t)-1; break; }
            if (!user_range_ok(buf, (uint32_t)size)) { regs->eax = (uint32_t)-1; break; }
            int rc = VFS_GetCwd(kbuf, size);
            if (rc == 0)
            {
                uint32_t n = 0;
                while (n < size && kbuf[n]) n++;
                if (n >= size) { regs->eax = (uint32_t)-1; break; }
                if (copy_to_user(buf, kbuf, n + 1) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_CHDIR:
        {
            char kpath[256];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Chdir(kpath);
            break;
        }

        case SYS_UNLINK:
        {
            char kpath[256];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Unlink(kpath);
            break;
        }

        case SYS_MKDIR:
        {
            char kpath[256];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Mkdir(kpath);
            break;
        }

        case SYS_RMDIR:
        {
            char kpath[256];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Rmdir(kpath);
            break;
        }

        case SYS_RENAME:
        {
            char kold[256];
            char knew[256];
            if (copy_user_string(kold, (const char*)(uintptr_t)arg1, sizeof(kold)) != 0) { regs->eax = (uint32_t)-1; break; }
            if (copy_user_string(knew, (const char*)(uintptr_t)arg2, sizeof(knew)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Rename(kold, knew);
            break;
        }

        case SYS_TRUNCATE:
        {
            char kpath[256];
            if (copy_user_string(kpath, (const char*)(uintptr_t)arg1, sizeof(kpath)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)VFS_Truncate(kpath, (uint32_t)arg2);
            break;
        }

        case SYS_GET_TIME:
        {
            RtcTime kt;
            RtcTime* out = (RtcTime*)(uintptr_t)arg1;
            if (out && !user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            rtc_get_time(&kt);
            if (out && copy_to_user(out, &kt, sizeof(kt)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = 0;
            break;
        }

        case SYS_MEMINFO:
        {
            uint32_t* total = (uint32_t*)(uintptr_t)arg1;
            uint32_t* freep = (uint32_t*)(uintptr_t)arg2;
            uint32_t ktotal = pmm_total_frames();
            uint32_t kfree = pmm_free_frames();
            if (total && !user_range_ok(total, sizeof(*total))) { regs->eax = (uint32_t)-1; break; }
            if (freep && !user_range_ok(freep, sizeof(*freep))) { regs->eax = (uint32_t)-1; break; }
            if (total && copy_to_user(total, &ktotal, sizeof(ktotal)) != 0) { regs->eax = (uint32_t)-1; break; }
            if (freep && copy_to_user(freep, &kfree, sizeof(kfree)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = 0;
            break;
        }

        case SYS_GETPPID:
            regs->eax = (uint32_t)Scheduler_GetPPid();
            break;

        case SYS_KILL:
        {
            // kill(pid, sig): sig==0 is an existence check. Default-fatal
            // signals terminate the target; caught signals become pending.
            int pid = (int)arg1;
            int sig = (int)arg2;
            int curPid = Scheduler_GetPid();
            int rc = Scheduler_SendSignal(pid, sig);
            // A self-directed fatal signal exits and dispatches to another
            // task, rewriting regs; don't clobber the next task's frame.
            if (Scheduler_GetPid() == curPid)
                regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_SIGNAL:
        {
            // signal(sig, handler, restorer) -> previous disposition
            regs->eax = Scheduler_SetSignalHandler((int)arg1, (uint32_t)arg2, (uint32_t)arg3);
            break;
        }

        case SYS_SIGRETURN:
        {
            SyscallSigFrame kf;
            if (copy_from_user(&kf, (const void*)(uintptr_t)arg1, sizeof(kf)) != 0) { regs->eax = (uint32_t)-1; break; }
            // Never let userland install privilege-sensitive flags (IOPL
            // would grant ring-3 port I/O) or a non-user code/stack frame.
            if (kf.eip < 0x40000000u || kf.eip >= 0xC0000000u ||
                kf.esp < 0x40000000u || kf.esp > 0xC0000000u)
            {
                regs->eax = (uint32_t)-1;
                break;
            }
            regs->eax = kf.eax;
            regs->ebx = kf.ebx;
            regs->ecx = kf.ecx;
            regs->edx = kf.edx;
            regs->esi = kf.esi;
            regs->edi = kf.edi;
            regs->ebp = kf.ebp;
            regs->esp = kf.esp;
            regs->eip = kf.eip;
            regs->eflags = (kf.eflags & ~0x3000u) | 0x200u;
            break;
        }

        case SYS_SIGPROCMASK:
        {
            uint32_t* oldOut = (uint32_t*)(uintptr_t)arg3;
            uint32_t kold = 0;
            if (oldOut && !user_range_ok(oldOut, sizeof(*oldOut))) { regs->eax = (uint32_t)-1; break; }
            uint32_t rc = (uint32_t)Scheduler_SetSignalBlocked((uint32_t)arg1, (int)arg2, oldOut ? &kold : NULL);
            if (oldOut && rc == 0)
            {
                if (copy_to_user(oldOut, &kold, sizeof(kold)) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = rc;
            break;
        }

        case SYS_IOCTL:
        {
            // Terminal-session fds (PTY-like slave/master ends) first:
            // TIOCGWINSZ/TIOCSWINSZ + TCGETS/TCSETS against stored session state.
            if (VFS_TerminalIsTerminal((fd_t)arg1))
            {
                void* uarg = (void*)(uintptr_t)arg3;
                if (uarg == NULL) { regs->eax = (uint32_t)-1; break; }
                if ((int)arg2 == TIOCGWINSZ)
                {
                    VFS_WinSize kws;
                    if (!user_range_ok(uarg, sizeof(kws)) || VFS_Ioctl((fd_t)arg1, (unsigned long)TIOCGWINSZ, &kws) != 0 ||
                        copy_to_user(uarg, &kws, sizeof(kws)) != 0)
                        regs->eax = (uint32_t)-1;
                    else
                        regs->eax = 0;
                }
                else if ((int)arg2 == TIOCSWINSZ)
                {
                    VFS_WinSize kws;
                    if (!user_range_ok(uarg, sizeof(kws)) || copy_from_user(&kws, uarg, sizeof(kws)) != 0 ||
                        VFS_Ioctl((fd_t)arg1, (unsigned long)TIOCSWINSZ, &kws) != 0)
                        regs->eax = (uint32_t)-1;
                    else
                        regs->eax = 0;
                }
                else if ((int)arg2 == TCGETS)
                {
                    uint32_t kflags = 0;
                    if (!user_range_ok(uarg, sizeof(kflags)) || VFS_Ioctl((fd_t)arg1, (unsigned long)TCGETS, &kflags) != 0 ||
                        copy_to_user(uarg, &kflags, sizeof(kflags)) != 0)
                        regs->eax = (uint32_t)-1;
                    else
                        regs->eax = 0;
                }
                else if ((int)arg2 == TCSETS)
                {
                    uint32_t kflags = 0;
                    if (!user_range_ok(uarg, sizeof(kflags)) || copy_from_user(&kflags, uarg, sizeof(kflags)) != 0 ||
                        VFS_Ioctl((fd_t)arg1, (unsigned long)TCSETS, &kflags) != 0)
                        regs->eax = (uint32_t)-1;
                    else
                        regs->eax = 0;
                }
                else
                {
                    regs->eax = (uint32_t)-1;
                }
                break;
            }
            // Minimal termios: TCGETS/TCSETS on fd 0 (console input).
            uint32_t* flagsPtr = (uint32_t*)(uintptr_t)arg3;
            if ((fd_t)arg1 != 0 || flagsPtr == NULL || !user_range_ok(flagsPtr, sizeof(uint32_t)))
            {
                regs->eax = (uint32_t)-1;
                break;
            }
            if ((int)arg2 == TCGETS)
            {
                uint32_t kflags = keyboard_termios_flags();
                if (copy_to_user(flagsPtr, &kflags, sizeof(kflags)) != 0) { regs->eax = (uint32_t)-1; break; }
                regs->eax = 0;
            }
            else if ((int)arg2 == TCSETS)
            {
                uint32_t kflags = 0;
                if (copy_from_user(&kflags, flagsPtr, sizeof(kflags)) != 0) { regs->eax = (uint32_t)-1; break; }
                keyboard_set_termios_flags(kflags);
                regs->eax = 0;
            }
            else
            {
                regs->eax = (uint32_t)-1;
            }
            break;
        }

        case SYS_BRK:
            regs->eax = Scheduler_Brk((uint32_t)arg1);
            break;

        case SYS_MOUSE:
        {
            SyscallMouseEvent* out = (SyscallMouseEvent*)(uintptr_t)arg1;
            if (out == NULL || !user_probe_write(out, sizeof(*out)))
                regs->eax = (uint32_t)-1;
            else if (fb_is_mode_set() && Scheduler_GetCurrentTaskIndex() != fb_owner())
                regs->eax = 0; // graphics-mode owner consumes pointer events
            else
                regs->eax = (uint32_t)mouse_poll(out);
            break;
        }

        case SYS_PRESENT_FRAME:
        {
            // Static kernel buffer: SyscallFrame is ~4KB, too large to risk
            // on the kernel stack. Safe because presentation is only done
            // from syscall context with preemption deferred (single CPU).
            static SyscallFrame kframe;
            if (!user_range_ok((const void*)(uintptr_t)arg1, sizeof(kframe))) { regs->eax = (uint32_t)-1; break; }
            if (copy_from_user(&kframe, (const void*)(uintptr_t)arg1, sizeof(kframe)) != 0) { regs->eax = (uint32_t)-1; break; }
            // Returns 0 on success, -1 on error.
            regs->eax = (uint32_t)VGA_present_frame(kframe.cells, kframe.cursor_x, kframe.cursor_y, kframe.cursor_visible);
            break;
        }

        case SYS_TERMINAL_SESSION:
        {
            SyscallTerminalSession k;
            if (!user_range_ok((void*)(uintptr_t)arg1, sizeof(k)) ||
                copy_from_user(&k, (void*)(uintptr_t)arg1, sizeof(k)) != 0)
                regs->eax = (uint32_t)-1;
            else
                regs->eax = (uint32_t)VFS_MarkTerminalSession(k.master_write_fd, k.master_read_fd, k.cols, k.rows);
            break;
        }

        case SYS_FB_INFO:
        {
            SyscallFbInfo kinfo;
            if (fb_info(&kinfo) != 0 ||
                copy_to_user((void*)(uintptr_t)arg1, &kinfo, sizeof(kinfo)) != 0)
                regs->eax = (uint32_t)-1;
            else
                regs->eax = 0;
            break;
        }

        case SYS_FB_ENABLE:
            // arg1 = mode (0 = 1024x768x32, -1 = disable/restore text). Returns 0/-1.
            {
                int rc = fb_enable((int)arg1);
                if (rc == 0 && (int)arg1 != -1)
                    fb_set_owner(Scheduler_GetCurrentTaskIndex());
                regs->eax = (uint32_t)rc;
            }
            break;

        case SYS_FB_BLIT:
        {
            // Copy pixels into a static kernel row-chunk buffer (blits can be
            // screen-sized; the kernel stack is not) and blit row by row.
            // Safe like SYS_PRESENT_FRAME: preemption deferred, single CPU.
            static uint32_t krow[256];
            SyscallFbBlit kb;
            if (copy_from_user(&kb, (const void*)(uintptr_t)arg1, sizeof(kb)) != 0)
            { regs->eax = (uint32_t)-1; break; }
            if (kb.w <= 0 || kb.h <= 0 || kb.w > 4096 || kb.h > 4096 || kb.pixels == NULL ||
                kb.x < -8192 || kb.x > 8192 || kb.y < -8192 || kb.y > 8192)
            { regs->eax = (uint32_t)-1; break; }
            uint32_t pixelsBytes = (uint32_t)kb.w * (uint32_t)kb.h * 4u;
            if (!user_range_ok(kb.pixels, pixelsBytes))
            { regs->eax = (uint32_t)-1; break; }

            int rc = 0;
            for (int row = 0; row < kb.h && rc == 0; row++)
            {
                for (int off = 0; off < kb.w; off += (int)(sizeof(krow) / sizeof(krow[0])))
                {
                    int chunkW = kb.w - off;
                    int maxChunk = (int)(sizeof(krow) / sizeof(krow[0]));
                    if (chunkW > maxChunk) chunkW = maxChunk;
                    const uint32_t* usrc = kb.pixels + (uint32_t)row * (uint32_t)kb.w + (uint32_t)off;
                    if (copy_from_user(krow, usrc, (uint32_t)chunkW * 4u) != 0 ||
                        fb_blit(kb.x + off, kb.y + row, chunkW, 1, krow) != 0)
                    {
                        rc = -1;
                        break;
                    }
                }
            }
            regs->eax = (uint32_t)rc;
            break;
        }

        case SYS_FB_TEXT:
        {
            // Text-frame presentation into the framebuffer. Cells are copied
            // into a static kernel buffer (the kernel stack is too small for a
            // full frame); the framebuffer driver renders them with the VGA
            // font. Safe like SYS_PRESENT_FRAME (preemption deferred, 1 CPU).
            static unsigned short kcells[2048];
            SyscallFbText t;
            if (copy_from_user(&t, (const void*)(uintptr_t)arg1, sizeof(t)) != 0)
            { regs->eax = (uint32_t)-1; break; }
            // Validate dimensions individually + product in 64-bit before
            // multiplying: cols*rows in 32-bit signed can wrap past the cap.
            int total = (t.cols > 0 && t.rows > 0 &&
                         t.cols <= 256 && t.rows <= 256 &&
                         (int64_t)t.cols * (int64_t)t.rows <= 2048)
                            ? t.cols * t.rows : 0;
            if (t.cells == NULL || total <= 0 ||
                total > (int)(sizeof(kcells) / sizeof(kcells[0])) ||
                !user_range_ok(t.cells, (uint32_t)total * 2u) ||
                copy_from_user(kcells, t.cells, (uint32_t)total * 2u) != 0)
            { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)fb_present_text(kcells, t.cols, t.rows, t.scale,
                                                 t.cursor_x, t.cursor_y, t.cursor_visible);
            break;
        }

        case SYS_FB_GET_FONT:
        {
            // Copy the captured 8x16 VGA font (256*32 bytes) to userland so
            // the GUI's ARGB compositor can render text with exact parity.
            static uint8_t kfont[256 * 32];
            uint8_t* out = (uint8_t*)(uintptr_t)arg1;
            if (out == NULL || !user_range_ok(out, sizeof(kfont))) { regs->eax = (uint32_t)-1; break; }
            if (fb_get_font(kfont) != 0) { regs->eax = (uint32_t)-1; break; }
            if (copy_to_user(out, kfont, sizeof(kfont)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = 0;
            break;
        }

        case SYS_FB_MAP:
        {
            SyscallFbMap* out = (SyscallFbMap*)(uintptr_t)arg1;
            if (out == NULL || !user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            SyscallFbMap m;
            if (fb_map_user(&m) != 0) { regs->eax = (uint32_t)-1; break; }
            if (copy_to_user(out, &m, sizeof(m)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = 0;
            break;
        }

        case SYS_MMAP:
        {
            SyscallMmap* u = (SyscallMmap*)(uintptr_t)arg1;
            if (u == NULL || !user_range_ok(u, sizeof(*u))) { regs->eax = (uint32_t)-1; break; }
            SyscallMmap k;
            if (copy_from_user(&k, u, sizeof(k)) != 0) { regs->eax = (uint32_t)-1; break; }
            uint32_t addr = Scheduler_Mmap(k.addr, k.length, k.prot, k.flags);
            if (addr == (uint32_t)-1) { regs->eax = (uint32_t)-1; break; }
            k.result = addr;
            if (copy_to_user(u, &k, sizeof(k)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = 0;
            break;
        }

        case SYS_MUNMAP:
        {
            SyscallMunmap* u = (SyscallMunmap*)(uintptr_t)arg1;
            if (u == NULL || !user_range_ok(u, sizeof(*u))) { regs->eax = (uint32_t)-1; break; }
            SyscallMunmap k;
            if (copy_from_user(&k, u, sizeof(k)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = (uint32_t)Scheduler_Munmap(k.addr, k.length);
            break;
        }

        case SYS_SHUTDOWN:
            // Power off (ACPI S5, with hardware fallbacks). Never returns.
            acpi_shutdown();
            regs->eax = 0;
            break;

        case SYS_REBOOT:
            // Reset the machine. Never returns.
            acpi_reboot();
            regs->eax = 0;
            break;

        case SYS_INPUT_NEXT:
        {
            InputEvent* out = (InputEvent*)(uintptr_t)arg1;
            if (out == NULL || !user_range_ok(out, sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            InputEvent ev;
            if (input_next(&ev) == 0) { regs->eax = 0; break; } // queue empty
            if (copy_to_user(out, &ev, sizeof(ev)) != 0) { regs->eax = (uint32_t)-1; break; }
            regs->eax = 1;
            break;
        }

        case SYS_PS:
        {
            SyscallProcInfo* out = (SyscallProcInfo*)(uintptr_t)arg1;
            int max = (int)arg2;
            if (out == NULL || max <= 0 || max > 64) { regs->eax = (uint32_t)-1; break; }
            if (!user_range_ok(out, (uint32_t)max * sizeof(*out))) { regs->eax = (uint32_t)-1; break; }
            // Use a kernel temp buffer to avoid faults while Scheduler writes.
            SyscallProcInfo kprocs[64];
            int n = Scheduler_ListProcs(kprocs, max);
            if (n > 0)
            {
                if (copy_to_user(out, kprocs, (uint32_t)n * sizeof(*out)) != 0) { regs->eax = (uint32_t)-1; break; }
            }
            regs->eax = (uint32_t)n;
            break;
        }

        default:
            log_warn(MODULE, "Syscall %d not implemented", syscall);
            regs->eax = (uint32_t)-1;
            break;
    }

    // Must be the last statement: a deferred switch rewrites `regs` for the
    // next task, so nothing may touch the outgoing frame after this point.
    Scheduler_LeaveSyscall();
}

void __attribute__((cdecl)) i686_ISR_Handler(Registers* regs)
{
    // Expose the stacked context so the scheduler can rewrite it when switching
    // tasks from within an interrupt/syscall handler. Save/restore the previous
    // value so nested handlers (e.g. a fault inside a syscall) stay correct.
    Registers* previousRegs = g_ISRRegs;
    g_ISRRegs = regs;

    // A double fault means the CPU already recovered from a fault while
    // dispatching the handler of another one; it is always fatal.
    if (regs->interrupt == 8)
    {
        log_crit(MODULE, "Double fault, halting");
        i686_Panic();
    }

    if (g_ISRHandlers[regs->interrupt] != NULL)
        g_ISRHandlers[regs->interrupt](regs);

    else if (regs->interrupt >= 32)
        log_err(MODULE, "Unhandled interrupt %d!", regs->interrupt);
    
    else 
    {
        log_crit(MODULE, "Unhandled exception %d %s", regs->interrupt, g_Exceptions[regs->interrupt]);
        
        log_crit(MODULE, "  eax=%x  ebx=%x  ecx=%x  edx=%x  esi=%x  edi=%x",
               regs->eax, regs->ebx, regs->ecx, regs->edx, regs->esi, regs->edi);

        log_crit(MODULE, "  esp=%x  ebp=%x  eip=%x  eflags=%x  cs=%x  ds=%x  ss=%x",
               regs->esp, regs->ebp, regs->eip, regs->eflags, regs->cs, regs->ds, regs->ss);

        {
            uint32_t cr2 = 0;
            __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
            log_crit(MODULE, "  interrupt=%x  errorcode=%x  cr2=%x", regs->interrupt, regs->error, cr2);
        }

        if ((regs->cs & 3) == 3)
        {
            // User-mode page fault on the stack guard: grow the stack and retry.
            uint32_t cr2 = 0;
            __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
            if (regs->interrupt == 14 && Scheduler_IsStackGuardFault(cr2))
            {
                if (Scheduler_GrowUserStack(cr2) == 0)
                {
                    // Mapped a new stack page; retry the faulting instruction.
                    g_ISRRegs = previousRegs;
                    return;
                }
                log_err(MODULE, "User stack overflow (guard page hit) at 0x%x", cr2);
            }
            else if (regs->interrupt == 14)
            {
                log_err(MODULE, "User page fault at 0x%x (eip=0x%x err=0x%x)", cr2, regs->eip, regs->error);
            }
            // User-mode fault: kill the offending task, keep the kernel/GUI alive.
            log_err(MODULE, "Killing user task after exception %d", regs->interrupt);
            Scheduler_SyscallGuardReset();
            Scheduler_ExitWithStatus(128 + (int)regs->interrupt);
            g_ISRRegs = previousRegs;
            return;
        }

        log_crit(MODULE, "KERNEL PANIC!");
        printf("KERNEL PANIC!");

        i686_Panic();
    }

    // Deliver a pending caught signal into the outgoing user frame (if any).
    // If the handler above dispatched to another task, regs now describes
    // that task's context, which is exactly who should receive it.
    Scheduler_DeliverSignal(regs);

    g_ISRRegs = previousRegs;
}

void i686_ISR_RegisterHandler(int interrupt, ISRHandler handler)
{
    g_ISRHandlers[interrupt] = handler;
    i686_IDT_EnableGate(interrupt);
}
