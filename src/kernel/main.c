#include <stdint.h>
#include "stdio.h"
#include "memory.h"
#include <memory/paging.h>
#include <memory/pmm.h>
#include <hal/hal.h>
#include <arch/i686/irq.h>
#include <arch/i686/fpu.h>
#include <scheduler/scheduler.h>
#include <userland/loader.h>
#include <memory/heap.h>
#include <drivers/ata.h>
#include <drivers/acpi.h>
#include <drivers/pcspeaker.h>
#include <drivers/ac97.h>
#include <fs/fat.h>
#include <syscall/syscall.h>
#include <debug.h>
#include <boot/bootparams.h>

extern void _init();
extern uint32_t __end;

void task_boot(void* arg);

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

void start(BootParams* bootParams)
{   
    // call global constructors
    _init();

    HAL_Initialize();

    // Enable x87 FPU/SSE so userland/game code can use floating point.
    i686_FPU_Initialize();

    // PC speaker (simple tone/beep for games).
    pcspeaker_init();

    // AC'97 audio (PCM out). Best-effort; /dev/audio works when present.
    ac97_initialize();

    // GDT/IDT/ISR are up at this point, so the page-fault handler can be
    // registered and paging can be enabled before the first task runs.
    paging_initialize();

    // Initialise the kernel heap on top of paging. Usable RAM is taken from
    // the bootloader's memory map.
    mem_init(bootParams);

    // Physical frame allocator (for user process memory).
    pmm_initialize(bootParams, (uint32_t)&__end);

    // ACPI tables for power management (shutdown/reboot). Best-effort: the
    // system keeps running when no tables are found.
    acpi_initialize();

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
    // NOTE: the old ring-3 "task_two" demo task was removed: its code lives
    // in the supervisor-only kernel image, so it faulted on its first
    // instruction and destabilized scheduling. The GUI is the only
    // long-lived user task besides programs it spawns.

    Scheduler_Dispatch();
}
