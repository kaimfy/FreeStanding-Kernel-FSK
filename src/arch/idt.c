#include "kernel/arch.h"
#include "kernel/vga.h"
#include "kernel/serial.h"

/* 8259 PIC Ports */
#define PIC1_CMD  0x20U
#define PIC1_DATA 0x21U
#define PIC2_CMD  0xA0U
#define PIC2_DATA 0xA1U
#define PIC_EOI   0x20U

typedef struct FS_PACKED idt_gate64 {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} idt_gate64_t;

FS_STATIC_ASSERT(sizeof(idt_gate64_t) == 16U, "idt_gate64_t size");

extern const uint64_t isr_stub_table[48];

static idt_gate64_t   g_idt[256] FS_ALIGNED(16);
static irq_handler_fn g_irq_handlers[FSK_IRQ_COUNT];
static uint64_t       g_irq_counts[FSK_IRQ_COUNT];

static const char *const g_exc_names[32] = {
    "Divide-by-Zero (#DE)",
    "Debug (#DB)",
    "Non-Maskable Interrupt",
    "Breakpoint (#BP)",
    "Overflow (#OF)",
    "Bound Range Exceeded (#BR)",
    "Invalid Opcode (#UD)",
    "Device Not Available (#NM)",
    "Double Fault (#DF)",
    "Coprocessor Segment Overrun",
    "Invalid TSS (#TS)",
    "Segment Not Present (#NP)",
    "Stack-Segment Fault (#SS)",
    "General Protection Fault (#GP)",
    "Page Fault (#PF)",
    "Reserved (15)",
    "x87 Floating-Point (#MF)",
    "Alignment Check (#AC)",
    "Machine Check (#MC)",
    "SIMD Floating-Point (#XM)",
    "Virtualization (#VE)",
    "Control Protection (#CP)",
    "Reserved (22)",
    "Reserved (23)",
    "Reserved (24)",
    "Reserved (25)",
    "Reserved (26)",
    "Reserved (27)",
    "Hypervisor Injection (#HV)",
    "VMM Communication (#VC)",
    "Security Exception (#SX)",
    "Reserved (31)"
};

static void panic_emit_char(char c, void *ctx) {
    FS_UNUSED_ARG(ctx);
    serial_putc_raw(c);
    vga_putc(c);
}

static void idt_set_gate(uint8_t vector, uint64_t handler, uint8_t ist, uint8_t type_attr) {
    g_idt[vector].offset_low  = (uint16_t)(handler & 0xFFFFULL);
    g_idt[vector].selector    = (uint16_t)FSK_KERNEL_CS;
    g_idt[vector].ist         = (uint8_t)(ist & 0x07U);
    g_idt[vector].type_attr   = type_attr;
    g_idt[vector].offset_mid  = (uint16_t)((handler >> 16) & 0xFFFFULL);
    g_idt[vector].offset_high = (uint32_t)((handler >> 32) & 0xFFFFFFFFULL);
    g_idt[vector].reserved    = 0U;
}

static void pic_remap(void) {
    /* ICW1: start initialization in cascade mode */
    fs_port_out8(PIC1_CMD, 0x11U);
    fs_port_io_wait();
    fs_port_out8(PIC2_CMD, 0x11U);
    fs_port_io_wait();

    /* ICW2: vector offsets (Master: 32..39, Slave: 40..47) */
    fs_port_out8(PIC1_DATA, (uint8_t)FSK_IRQ_BASE);
    fs_port_io_wait();
    fs_port_out8(PIC2_DATA, (uint8_t)(FSK_IRQ_BASE + 8U));
    fs_port_io_wait();

    /* ICW3: cascade wiring (IRQ2 on master <-> slave ID 2) */
    fs_port_out8(PIC1_DATA, 0x04U);
    fs_port_io_wait();
    fs_port_out8(PIC2_DATA, 0x02U);
    fs_port_io_wait();

    /* ICW4: 8086/88 mode */
    fs_port_out8(PIC1_DATA, 0x01U);
    fs_port_io_wait();
    fs_port_out8(PIC2_DATA, 0x01U);
    fs_port_io_wait();

    /* Mask all IRQs initially (except keep cascade line 2 masked until slave IRQ unmasked) */
    fs_port_out8(PIC1_DATA, 0xFFU);
    fs_port_out8(PIC2_DATA, 0xFFU);
}

void pic_send_eoi(uint8_t irq) {
    if (irq >= 8U) {
        fs_port_out8(PIC2_CMD, PIC_EOI);
    }
    fs_port_out8(PIC1_CMD, PIC_EOI);
}

void irq_unmask(uint8_t irq) {
    if (irq >= FSK_IRQ_COUNT) return;
    if (irq < 8U) {
        uint8_t mask = fs_port_in8(PIC1_DATA);
        fs_port_out8(PIC1_DATA, (uint8_t)(mask & ~(1U << irq)));
    } else {
        /* Ensure cascade IRQ2 on master is also unmasked */
        uint8_t m1 = fs_port_in8(PIC1_DATA);
        fs_port_out8(PIC1_DATA, (uint8_t)(m1 & ~(1U << 2)));
        uint8_t m2 = fs_port_in8(PIC2_DATA);
        fs_port_out8(PIC2_DATA, (uint8_t)(m2 & ~(1U << (irq - 8U))));
    }
}

void irq_mask(uint8_t irq) {
    if (irq >= FSK_IRQ_COUNT) return;
    if (irq < 8U) {
        uint8_t mask = fs_port_in8(PIC1_DATA);
        fs_port_out8(PIC1_DATA, (uint8_t)(mask | (1U << irq)));
    } else {
        uint8_t mask = fs_port_in8(PIC2_DATA);
        fs_port_out8(PIC2_DATA, (uint8_t)(mask | (1U << (irq - 8U))));
    }
}

void irq_register(uint8_t irq, irq_handler_fn handler) {
    if (irq < FSK_IRQ_COUNT) {
        g_irq_handlers[irq] = handler;
    }
}

uint64_t arch_irq_count(uint8_t irq) {
    if (irq >= FSK_IRQ_COUNT) return 0ULL;
    return g_irq_counts[irq];
}

void idt_init(void) {
    memset(g_idt, 0, sizeof(g_idt));
    memset(g_irq_handlers, 0, sizeof(g_irq_handlers));
    memset(g_irq_counts, 0, sizeof(g_irq_counts));

    pic_remap();

    for (uint8_t i = 0U; i < 48U; i++) {
        /* Use IST1 dedicated stack for Double Fault (#DF, vector 8) */
        uint8_t ist = (i == 8U) ? 1U : 0U;
        idt_set_gate(i, isr_stub_table[i], ist, 0x8EU); /* Present, DPL=0, Interrupt Gate */
    }

    fs_desc_table_ptr_t idtr;
    idtr.limit = (uint16_t)(sizeof(g_idt) - 1U);
    idtr.base  = (uintptr_t)g_idt;
    fs_cpu_lidt(&idtr);
}

void isr_dispatch(isr_frame_t *frame) {
    if (frame->vector < 32ULL) {
        fs_cpu_cli();
        vga_set_color(VGA_COLOR_WHITE, VGA_COLOR_RED);
        const char *name = g_exc_names[frame->vector];
        fs_format(panic_emit_char, NULL,
                  "\n*** KERNEL EXCEPTION: %s (vec=%llu err=0x%llx) ***\n"
                  "RIP=0x%016llx CS=0x%04llx RFLAGS=0x%016llx\n"
                  "RSP=0x%016llx SS=0x%04llx CR2=0x%016llx\n"
                  "RAX=0x%016llx RBX=0x%016llx RCX=0x%016llx RDX=0x%016llx\n"
                  "RSI=0x%016llx RDI=0x%016llx RBP=0x%016llx\n"
                  "System halted.\n",
                  name,
                  (unsigned long long)frame->vector,
                  (unsigned long long)frame->error_code,
                  (unsigned long long)frame->rip,
                  (unsigned long long)frame->cs,
                  (unsigned long long)frame->rflags,
                  (unsigned long long)frame->rsp,
                  (unsigned long long)frame->ss,
                  (unsigned long long)fs_cpu_read_cr2(),
                  (unsigned long long)frame->rax,
                  (unsigned long long)frame->rbx,
                  (unsigned long long)frame->rcx,
                  (unsigned long long)frame->rdx,
                  (unsigned long long)frame->rsi,
                  (unsigned long long)frame->rdi,
                  (unsigned long long)frame->rbp);
        for (;;) {
            fs_cpu_cli();
            fs_cpu_hlt();
        }
    }

    if (frame->vector >= FSK_IRQ_BASE && frame->vector < FSK_IRQ_BASE + FSK_IRQ_COUNT) {
        uint8_t irq = (uint8_t)(frame->vector - FSK_IRQ_BASE);
        g_irq_counts[irq]++;
        if (g_irq_handlers[irq]) {
            /* Handler is responsible for EOI if it may context-switch (e.g. PIT);
             * otherwise we send EOI after handler returns. */
            if (irq == FSK_IRQ_PIT) {
                g_irq_handlers[irq](frame);
                return;
            }
            g_irq_handlers[irq](frame);
        }
        pic_send_eoi(irq);
    }
}

FS_NORETURN void kernel_panic(const char *fmt, ...) {
    fs_cpu_cli();
    vga_set_color(VGA_COLOR_WHITE, VGA_COLOR_RED);
    fs_format(panic_emit_char, NULL, "\n*** FSK KERNEL PANIC ***\n");
    va_list ap;
    va_start(ap, fmt);
    fs_vformat(panic_emit_char, NULL, fmt, ap);
    va_end(ap);
    fs_format(panic_emit_char, NULL, "\nSystem halted.\n");
    for (;;) {
        fs_cpu_cli();
        fs_cpu_hlt();
    }
}

FS_NORETURN void arch_reboot(void) {
    fs_cpu_cli();
    /* Pulse CPU reset line through 8042 keyboard controller */
    for (int i = 0; i < 10000; i++) {
        if ((fs_port_in8(0x64U) & 0x02U) == 0U) break;
        fs_cpu_pause();
    }
    fs_port_out8(0x64U, 0xFEU);

    /* Fallback: load empty IDT and trigger triple fault */
    fs_desc_table_ptr_t null_idt = { 0U, 0U };
    fs_cpu_lidt(&null_idt);
    __asm__ __volatile__("int $3");
    for (;;) {
        fs_cpu_hlt();
    }
}

FS_NORETURN void arch_shutdown(void) {
    fs_cpu_cli();
    /* QEMU ACPI PM1a_CNT_BLK shutdown (i440FX / PIIX4) */
    fs_port_out16(0x604U, 0x2000U);
    /* Bochs / older QEMU fallback */
    fs_port_out16(0xB004U, 0x2000U);
    /* QEMU isa-debug-exit / VirtualBox fallback */
    fs_port_out16(0x4004U, 0x3400U);
    for (;;) {
        fs_cpu_cli();
        fs_cpu_hlt();
    }
}
