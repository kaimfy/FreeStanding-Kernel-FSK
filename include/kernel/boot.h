#ifndef FSK_BOOT_H
#define FSK_BOOT_H

#include "freestanding.h"

#define FSK_MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002U

#define FSK_MB_FLAG_MEM     FS_BIT32(0)
#define FSK_MB_FLAG_CMDLINE FS_BIT32(2)
#define FSK_MB_FLAG_MMAP    FS_BIT32(6)

#define FSK_MB_MMAP_AVAILABLE 1U

typedef struct FS_PACKED multiboot_info {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
} multiboot_info_t;

typedef struct FS_PACKED multiboot_mmap_entry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} multiboot_mmap_entry_t;

extern uint8_t __kernel_start[];
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];
extern uint8_t __kernel_end[];

#endif /* FSK_BOOT_H */
