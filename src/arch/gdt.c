#include "kernel/arch.h"

typedef struct FS_PACKED gdt_entry64 {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} gdt_entry64_t;

typedef struct FS_PACKED tss_desc64 {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  limit_high_flags;
    uint8_t  base_high;
    uint32_t base_upper;
    uint32_t reserved;
} tss_desc64_t;

typedef struct FS_PACKED tss64 {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iopb_offset;
} tss64_t;

typedef struct FS_PACKED gdt_table {
    gdt_entry64_t null_desc;   /* 0x00 */
    gdt_entry64_t kcode_desc;  /* 0x08 */
    gdt_entry64_t kdata_desc;  /* 0x10 */
    gdt_entry64_t udata_desc;  /* 0x18 */
    gdt_entry64_t ucode_desc;  /* 0x20 */
    tss_desc64_t  tss_desc;    /* 0x28 */
} gdt_table_t;

FS_STATIC_ASSERT(sizeof(gdt_entry64_t) == 8U, "gdt_entry64_t size");
FS_STATIC_ASSERT(sizeof(tss_desc64_t)  == 16U, "tss_desc64_t size");
FS_STATIC_ASSERT(sizeof(tss64_t)       == 104U, "tss64_t size");

static gdt_table_t g_gdt FS_ALIGNED(16);
static tss64_t     g_tss FS_ALIGNED(16);
static uint8_t     g_ist1_stack[8192] FS_ALIGNED(16);

static gdt_entry64_t make_seg(uint8_t access, uint8_t flags) {
    gdt_entry64_t e;
    e.limit_low   = 0xFFFFU;
    e.base_low    = 0U;
    e.base_mid    = 0U;
    e.access      = access;
    e.granularity = (uint8_t)((flags & 0xF0U) | 0x0FU);
    e.base_high   = 0U;
    return e;
}

static void gdt_reload_segments(void) {
    __asm__ __volatile__(
        "pushq %[kcs]\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "movw %[kds], %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%fs\n"
        "movw %%ax, %%gs\n"
        "movw %%ax, %%ss\n"
        :
        : [kcs] "i"(FSK_KERNEL_CS), [kds] "i"(FSK_KERNEL_DS)
        : "rax", "memory"
    );
}

void gdt_init(void) {
    memset(&g_gdt, 0, sizeof(g_gdt));
    memset(&g_tss, 0, sizeof(g_tss));

    g_gdt.kcode_desc = make_seg(0x9AU, 0xA0U); /* Ring 0, 64-bit code (L=1) */
    g_gdt.kdata_desc = make_seg(0x92U, 0xC0U); /* Ring 0, data */
    g_gdt.udata_desc = make_seg(0xF2U, 0xC0U); /* Ring 3, data */
    g_gdt.ucode_desc = make_seg(0xFAU, 0xA0U); /* Ring 3, 64-bit code */

    g_tss.ist1        = (uint64_t)(uintptr_t)(g_ist1_stack + sizeof(g_ist1_stack));
    g_tss.iopb_offset = (uint16_t)sizeof(tss64_t);

    uintptr_t tss_base  = (uintptr_t)&g_tss;
    uint32_t  tss_limit = (uint32_t)(sizeof(tss64_t) - 1U);

    g_gdt.tss_desc.limit_low        = (uint16_t)(tss_limit & 0xFFFFU);
    g_gdt.tss_desc.base_low         = (uint16_t)(tss_base & 0xFFFFU);
    g_gdt.tss_desc.base_mid         = (uint8_t)((tss_base >> 16) & 0xFFU);
    g_gdt.tss_desc.access           = 0x89U; /* Present, 64-bit Available TSS */
    g_gdt.tss_desc.limit_high_flags = (uint8_t)((tss_limit >> 16) & 0x0FU);
    g_gdt.tss_desc.base_high        = (uint8_t)((tss_base >> 24) & 0xFFU);
    g_gdt.tss_desc.base_upper       = (uint32_t)((tss_base >> 32) & 0xFFFFFFFFULL);
    g_gdt.tss_desc.reserved         = 0U;

    fs_desc_table_ptr_t gdtr;
    gdtr.limit = (uint16_t)(sizeof(g_gdt) - 1U);
    gdtr.base  = (uintptr_t)&g_gdt;

    fs_cpu_lgdt(&gdtr);
    gdt_reload_segments();
    fs_cpu_ltr((uint16_t)FSK_TSS_SEL);
}

void gdt_set_kernel_stack(uint64_t rsp0) {
    g_tss.rsp0 = rsp0;
}
