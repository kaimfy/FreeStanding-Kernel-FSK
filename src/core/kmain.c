#include "freestanding.h"
#include "kernel/boot.h"
#include "kernel/arch.h"
#include "kernel/kmem.h"
#include "kernel/vga.h"
#include "kernel/serial.h"
#include "kernel/keyboard.h"
#include "kernel/console.h"
#include "kernel/klog.h"
#include "kernel/io.h"
#include "kernel/vfs.h"
#include "kernel/user.h"
#include "kernel/proc.h"
#include "kernel/ipc.h"
#include "kernel/shell.h"

void kmain(uint64_t mb_magic, const multiboot_info_t *mb_info) {
    /* 1. Early display & serial output + kernel log */
    vga_init();
    serial_init();
    klog_init();

    klog(KLOG_INFO, "boot", "FSK v0.1 x86_64 booting (Multiboot magic=0x%08llx)",
         (unsigned long long)mb_magic);

    /* 2. CPU descriptor tables, interrupts, PIC & PIT 100 Hz timer */
    gdt_init();
    idt_init();
    pit_init(100U);
    serial_enable_irq();
    klog(KLOG_OK, "arch", "GDT/TSS, 256-entry IDT, 8259 PIC, and 100 Hz PIT initialized");

    /* 3. Input drivers & unified TTY console */
    keyboard_init();
    console_init();
    klog(KLOG_OK, "tty", "VGA 80x25, COM1 UART (IRQ4), and PS/2 keyboard (IRQ1) online");

    /* 4. Memory management (freestanding_lib fs_heap_t + fs_frame_alloc_t PMM) */
    kmem_init(mb_magic, mb_info);
    kmem_stats_t ms;
    kmem_get_stats(&ms);
    klog(KLOG_OK, "mm", "RAM=%zu MiB, Heap=%zu MiB, PMM=%zu frames (%zu MiB)",
         ms.total_ram_bytes / (1024U * 1024U),
         ms.heap.total_bytes / (1024U * 1024U),
         ms.pmm_total_frames,
         (ms.pmm_total_frames * ms.pmm_frame_size) / (1024U * 1024U));

    /* 5. Unified I/O device control layer */
    io_init();
    klog(KLOG_OK, "io", "Registered %zu I/O devices (including fs_reg_bank ioctrl0)",
         io_device_count());

    /* 6. Virtual File System, /dev, multi-user accounts, IPC & /proc */
    vfs_init();
    vfs_mount_devices();
    user_init();
    ipc_init();
    vfs_mount_procfs();
    klog(KLOG_OK, "vfs", "Hierarchical VFS (fs_ntree_t), /dev, /proc, and %zu user accounts ready",
         user_count());

    /* 7. Preemptive/cooperative multitasking scheduler */
    proc_init();
    klog(KLOG_OK, "sched", "Multitasking scheduler online (4 priority queues, FXSAVE/FXRSTOR)");

    /* 8. Stop mirroring klog to console once interactive login takes over */
    klog_set_console_mirror(false);

    /* 9. Spawn PID 1 interactive terminal shell & cooperating background daemons */
    int32_t sh_pid = proc_spawn("fsh", shell_process_main, NULL, PROC_PRIO_NORMAL, NULL);
    if (sh_pid < 0) {
        kernel_panic("Failed to spawn initial shell process");
    }
    ipc_start_daemons();

    /* 10. Enable hardware interrupts and enter PID 0 idle loop */
    fs_cpu_sti();
    for (;;) {
        proc_reap_detached();
        proc_yield();
        fs_cpu_hlt();
    }
}
