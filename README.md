# FSK — FreeStanding Kernel

A bare-metal x86_64 terminal-based monolithic Operating System built exclusively on top of [`freestanding_lib`](../freestanding_lib) (`-ffreestanding -nostdlib -nostdinc -fno-builtin`, zero host libc or external libraries).

## Architecture Overview

| Subsystem | Implementation | `freestanding_lib` Primitives Used |
|---|---|---|
| **Boot & Arch** | Multiboot1 32→64-bit Long Mode bootstrap, 1 GiB 4-level identity paging, GDT/TSS, 256-entry IDT, 8259 PIC, 100 Hz PIT | `registers.h` (`fs_cpu_lgdt`, `fs_cpu_lidt`, `fs_cpu_ltr`, `fs_port_*`, `fs_cpu_cpuid`, `fs_cpu_irq_save`) |
| **Memory Manager** | Multiboot mmap parser, 16 MiB kernel heap + 4 KiB physical frame allocator | `fs_heap_t` (`fs_heap_set_default_region`, `fs_heap_validate`), `fs_frame_alloc_t`, `fs_spinlock_t` |
| **I/O Control** | Unified device registry (`/dev/tty`, `/dev/vga`, `/dev/serial0`, `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/klog`, `/dev/ioctrl0`) | `fs_mmio_*`, `fs_ringbuf_t`, `fs_hashmap_t`, `fs_array_t`, `fs_reg_bank_t`, `fs_rng_t`, `fs_format` |
| **FileSystem** | Hierarchical VFS with permissions, FDs, `/dev` device nodes, and dynamic `/proc` files | `fs_ntree_t`, `fs_array_t`, `fs_refcount_t`, `fs_rwlock_t`, `fs_crc32` |
| **User Management** | Multi-user accounts (`root`, `guest`, `daemon`), salted iterated SHA-256 credentials, UNIX `rwx` permission checks | `fs_pbkdf_sha256`, `fs_consttime_eq`, `memzero_explicit`, `fs_array_t` |
| **Flow & Process Cooperation** | Preemptive/cooperative priority scheduler, wait queues, mutexes, semaphores, signals, pipes, named IPC channels, `klogd` & `sysmon` daemons | `fs_context_t` (`fs_context_switch`), `fs_fpu_state_t` (`fxsave64`/`fxrstor64`), `fs_ilist_node_t`, `fs_atomic*`, `fs_spinlock_t`, `fs_ringbuf_t`, `fs_hashmap_t` |
| **Terminal Shell (`fsh`)** | Interactive login, history, `$VAR` expansion, `\|` pipes, `>`/`>>`/`<` redirection, `;`/`&&`/`\|\|` chaining, `&` background jobs | `string.h`, `stdlib.h`, `stdio.h`, `ctype.h`, `crypto.h` |

## Building & Running (WSL / Linux with GCC, NASM, QEMU)

```bash
# Build bare-metal kernel (compiles freestanding_lib kernel archive automatically)
make

# Run interactively in headless serial terminal (Ctrl-A X to exit QEMU)
make run

# Run with VGA graphical window + serial mirrored to stdio
make run-gui

# Audit zero undefined external symbols
make audit
```

Default login credentials:
- `root` / `root` (UID 0, full administrative privileges)
- `guest` / `guest` (UID 1000, unprivileged user)
