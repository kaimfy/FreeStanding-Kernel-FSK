#include "kernel/vfs.h"
#include "kernel/arch.h"
#include "kernel/kmem.h"
#include "kernel/io.h"
#include "kernel/serial.h"
#include "kernel/keyboard.h"
#include "kernel/proc.h"
#include "kernel/ipc.h"
#include "kernel/user.h"

static size_t proc_gen_uptime(char *buf, size_t cap, void *ctx) {
    FS_UNUSED_ARG(ctx);
    uint64_t ticks = pit_ticks();
    uint64_t ms    = pit_uptime_ms();
    int n = snprintf(buf, cap,
                     "uptime_ms: %llu\nuptime_s:  %llu.%02llu\nticks:     %llu (%u Hz)\n",
                     (unsigned long long)ms,
                     (unsigned long long)(ms / 1000ULL),
                     (unsigned long long)((ms % 1000ULL) / 10ULL),
                     (unsigned long long)ticks,
                     pit_hz());
    return (n > 0) ? FS_MIN((size_t)n, cap - 1U) : 0U;
}

static size_t proc_gen_meminfo(char *buf, size_t cap, void *ctx) {
    FS_UNUSED_ARG(ctx);
    kmem_stats_t st;
    kmem_get_stats(&st);
    bool heap_ok = fs_heap_validate(fs_heap_get_default());
    int n = snprintf(buf, cap,
                     "RAM Total:      %zu KiB (%zu MiB)\n"
                     "Kernel Image:   %zu KiB\n"
                     "PMM Frames:     %zu free / %zu total (%zu B/frame)\n"
                     "Heap Total:     %zu KiB\n"
                     "Heap Used:      %zu B (%zu allocs)\n"
                     "Heap Free:      %zu KiB (largest block: %zu KiB)\n"
                     "Heap Integrity: %s\n",
                     st.total_ram_bytes / 1024U, st.total_ram_bytes / (1024U * 1024U),
                     st.kernel_image_bytes / 1024U,
                     st.pmm_free_frames, st.pmm_total_frames, st.pmm_frame_size,
                     st.heap.total_bytes / 1024U,
                     st.heap.used_bytes, st.heap.alloc_count,
                     st.heap.free_bytes / 1024U, st.heap.largest_free_block / 1024U,
                     heap_ok ? "VALID" : "CORRUPT");
    return (n > 0) ? FS_MIN((size_t)n, cap - 1U) : 0U;
}

static size_t proc_gen_cpuinfo(char *buf, size_t cap, void *ctx) {
    FS_UNUSED_ARG(ctx);
    char vendor[13];
    fs_cpu_vendor_string(vendor);

    fs_cpuid_t leaf1;
    fs_cpu_cpuid(1U, 0U, &leaf1);

    char brand[49];
    memset(brand, 0, sizeof(brand));
    fs_cpuid_t ext;
    fs_cpu_cpuid(0x80000000U, 0U, &ext);
    if (ext.eax >= 0x80000004U) {
        for (uint32_t i = 0U; i < 3U; i++) {
            fs_cpuid_t b;
            fs_cpu_cpuid(0x80000002U + i, 0U, &b);
            memcpy(brand + i * 16U + 0U,  &b.eax, 4U);
            memcpy(brand + i * 16U + 4U,  &b.ebx, 4U);
            memcpy(brand + i * 16U + 8U,  &b.ecx, 4U);
            memcpy(brand + i * 16U + 12U, &b.edx, 4U);
        }
    } else {
        strlcpy(brand, "x86_64 Generic CPU", sizeof(brand));
    }

    int n = snprintf(buf, cap,
                     "Architecture: x86_64 (%d-bit Long Mode)\n"
                     "Vendor:       %s\n"
                     "Brand:        %s\n"
                     "TSC:          %llu\n"
                     "CR0:          0x%016llx\n"
                     "CR4:          0x%016llx\n"
                     "RFLAGS:       0x%016llx\n"
                     "MXCSR:        0x%08x\n"
                     "CPUID.01 EDX: 0x%08x  ECX: 0x%08x\n",
                     FS_ARCH_BITS,
                     vendor,
                     brand,
                     (unsigned long long)fs_cpu_read_tsc(),
                     (unsigned long long)fs_cpu_read_cr0(),
                     (unsigned long long)fs_cpu_read_cr4(),
                     (unsigned long long)fs_cpu_read_flags(),
                     fs_cpu_read_mxcsr(),
                     leaf1.edx, leaf1.ecx);
    return (n > 0) ? FS_MIN((size_t)n, cap - 1U) : 0U;
}

static size_t proc_gen_procs(char *buf, size_t cap, void *ctx) {
    FS_UNUSED_ARG(ctx);
    return proc_format_table(buf, cap);
}

static size_t proc_gen_io(char *buf, size_t cap, void *ctx) {
    FS_UNUSED_ARG(ctx);
    size_t pos = 0U;
    int h = snprintf(buf, cap,
                     "IRQ Counters: PIT(0)=%llu  KBD(1)=%llu  COM1(4)=%llu\n"
                     "Serial COM1:  TX=%llu B  RX=%llu B  |  PS/2 KBD events=%llu\n\n"
                     "%-10s %-4s %-7s %-10s %-10s %-8s %s\n",
                     (unsigned long long)arch_irq_count(FSK_IRQ_PIT),
                     (unsigned long long)arch_irq_count(FSK_IRQ_KEYBOARD),
                     (unsigned long long)arch_irq_count(FSK_IRQ_COM1),
                     (unsigned long long)serial_tx_bytes(),
                     (unsigned long long)serial_rx_bytes(),
                     (unsigned long long)keyboard_event_count(),
                     "DEVICE", "TYPE", "MAJ:MIN", "RX_BYTES", "TX_BYTES", "OPS", "DESCRIPTION");
    if (h > 0 && (size_t)h < cap) pos = (size_t)h;

    size_t count = io_device_count();
    for (size_t i = 0U; i < count && pos + 96U < cap; i++) {
        io_device_t *d = io_device_at(i);
        if (!d) continue;
        const char *tstr = (d->type == IO_DEV_CHAR) ? "CHR"
                         : (d->type == IO_DEV_BLOCK ? "BLK" : "CTL");
        int w = snprintf(buf + pos, cap - pos,
                         "%-10s %-4s %2u:%-4u %-10llu %-10llu %-8llu %s\n",
                         d->name, tstr, d->major, d->minor,
                         (unsigned long long)d->rx_bytes,
                         (unsigned long long)d->tx_bytes,
                         (unsigned long long)d->op_count,
                         d->desc);
        if (w > 0 && pos + (size_t)w < cap) pos += (size_t)w;
    }
    return pos;
}

static size_t proc_gen_ipc(char *buf, size_t cap, void *ctx) {
    FS_UNUSED_ARG(ctx);
    return ipc_format_status(buf, cap);
}

void vfs_mount_procfs(void) {
    vfs_register_proc_file("uptime",  proc_gen_uptime,  NULL);
    vfs_register_proc_file("meminfo", proc_gen_meminfo, NULL);
    vfs_register_proc_file("cpuinfo", proc_gen_cpuinfo, NULL);
    vfs_register_proc_file("procs",   proc_gen_procs,   NULL);
    vfs_register_proc_file("io",      proc_gen_io,      NULL);
    vfs_register_proc_file("ipc",     proc_gen_ipc,     NULL);
}
