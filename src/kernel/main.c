#include <stdint.h>
#include "stdio.h"
#include "memory.h"
#include <memory/paging.h>
#include <memory/pmm.h>
#include <hal/hal.h>
#include <arch/i686/irq.h>
#include <scheduler/scheduler.h>
#include <userland/loader.h>
#include <memory/heap.h>
#include <drivers/ata.h>
#include <fs/fat.h>
#include <syscall/syscall.h>
#include <debug.h>
#include <boot/bootparams.h>

extern void _init();
extern uint32_t __end;

void task_boot(void* arg);
void task_two(void* arg);

void task_boot(void* arg)
{
    BootParams* bootParams = (BootParams*)arg;

    log_debug("Main", "Boot device: %x", bootParams->BootDevice);
    log_debug("Main", "Memory region count: %d", bootParams->Memory.RegionCount);
    for (int i = 0; i < bootParams->Memory.RegionCount; i++) 
    {
        log_debug("Main", "MEM: start=0x%llx length=0x%llx type=%x", 
            bootParams->Memory.Regions[i].Begin,
            bootParams->Memory.Regions[i].Length,
            bootParams->Memory.Regions[i].Type);
    }


    log_info("Main", "This is an info msg!");
    log_warn("Main", "This is a warning msg!");
    log_err("Main", "This is an error msg!");
    log_crit("Main", "This is a critical msg!");
    printf("\x1b[1;36mRazOS v0.1\x1b[0m\n");
    printf("\x1b[90mThis operating system is under construction.\x1b[0m\n");

    // boot task finished -> mark it exited and hand off to the scheduler loop
    Scheduler_Exit();

    // the far jump transfers control away, so this never returns to the scheduler
    Scheduler_Dispatch();
}

void task_two(void* arg)
{
    // This task runs at ring 3, so it may not touch hardware directly.
    // Everything goes through int 0x80. It yields between iterations so the
    // scheduler can round-robin it with the loaded user program.
    static const char* const msgs[] = {
        "[TASK2] iteration 0\n", "[TASK2] iteration 1\n",
        "[TASK2] iteration 2\n", "[TASK2] iteration 3\n",
        "[TASK2] iteration 4\n", "[TASK2] iteration 5\n",
        "[TASK2] iteration 6\n", "[TASK2] iteration 7\n",
    };

    for (int i = 0; i < 8; i++)
    {
        const char* msg = msgs[i];
        int len = 0;
        while (msg[len])
            len++;

        int ret;
        __asm__ volatile("int $0x80"
                         : "=a"(ret)
                         : "a"(SYS_WRITE), "b"(FD_DEBUG), "c"(msg), "d"(len)
                         : "memory");
        (void)ret;

        // SYS_YIELD -> switch to the next ready task
        __asm__ volatile("int $0x80" : : "a"(SYS_YIELD) : "memory");
    }

    // SYS_EXIT -> the kernel drops this task and dispatches the next one
    __asm__ volatile("int $0x80" : : "a"(SYS_EXIT));

    for (;;);
}

void start(BootParams* bootParams)
{   
    // call global constructors
    _init();

    HAL_Initialize();

    // GDT/IDT/ISR are up at this point, so the page-fault handler can be
    // registered and paging can be enabled before the first task runs.
    paging_initialize();

    // Initialise the kernel heap on top of paging. Usable RAM is taken from
    // the bootloader's memory map.
    mem_init(bootParams);

    // Physical frame allocator (for user process memory).
    pmm_initialize(bootParams, (uint32_t)&__end);

    // Initialise the ATA disk driver and FAT filesystem so programs can be
    // loaded from disk at runtime. Non-fatal if the image/drive is not FAT.
    if (ata_initialize(bootParams->BootDevice))
    {
        if (!fat_initialize())
            log_warn("Main", "FAT not available; continuing without disk FS");
    }
    else
    {
        log_warn("Main", "ATA init failed; continuing without disk FS");
    }

    log_info("Main", "Init scheduler");

    Scheduler_Initialize();
    Scheduler_AddTask(task_boot, bootParams);
    log_info("Main", "Scheduler ready, loading userland");

    // Load the embedded userland program and run it at ring 3 alongside the
    // minimal ring-3 worker task, so round-robin preemption is observable.
    UserProgram userProgram = userland_load_program();
    log_info("Main", "userland_load_program returned entry=0x%x dir=0x%x",
             (uint32_t)userProgram.entry, userProgram.pageDirectoryPhys);
    if (userProgram.entry != 0)
    {
        int slot = Scheduler_AddUserTask(userProgram.entry, 0);
        if (slot >= 0)
        {
            Scheduler_SetTaskAddressSpace(slot, userProgram.pageDirectoryPhys);
            Scheduler_SetTaskName(slot, "gui");
            // Ensure user stack is mapped in the program's address space before writing argv.
            if (Scheduler_MapUserStack(slot) == 0)
            {
                const char* argv[] = { "gui", 0 };
                Scheduler_PrepareUserStack(slot, argv, 0);
            }
        }
    }
    // task_two runs as a ring-3 demo task in its own address space.
    int t2 = Scheduler_AddUserTask(task_two, 0);
    if (t2 >= 0)
    {
        uint32_t dir = paging_create_address_space();
        if (dir != 0)
        {
            Scheduler_SetTaskAddressSpace(t2, dir);
            Scheduler_MapUserStack(t2);
        }
        Scheduler_SetTaskName(t2, "worker");
    }

    Scheduler_Dispatch();
}
