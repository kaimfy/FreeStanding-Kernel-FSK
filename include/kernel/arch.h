#ifndef FSK_ARCH_H
#define FSK_ARCH_H

#include "freestanding.h"

#define FSK_KERNEL_CS 0x08U
#define FSK_KERNEL_DS 0x10U
#define FSK_USER_DS   0x18U
#define FSK_USER_CS   0x20U
#define FSK_TSS_SEL   0x28U

#define FSK_IRQ_BASE  32U
#define FSK_IRQ_COUNT 16U

#define FSK_IRQ_PIT      0U
#define FSK_IRQ_KEYBOARD 1U
#define FSK_IRQ_COM1     4U

typedef struct FS_PACKED isr_frame {
    uint64_t rax;
    uint64_t rbx;
    uint64_t rcx;
    uint64_t rdx;
    uint64_t rsi;
    uint64_t rdi;
    uint64_t rbp;
    uint64_t r8;
    uint64_t r9;
    uint64_t r10;
    uint64_t r11;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;

    uint64_t vector;
    uint64_t error_code;

    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} isr_frame_t;

typedef void (*irq_handler_fn)(isr_frame_t *frame);
typedef void (*pit_tick_hook_fn)(uint64_t ticks);

/* Descriptor tables & interrupts */
void     gdt_init(void);
void     gdt_set_kernel_stack(uint64_t rsp0);

void     idt_init(void);
void     irq_register(uint8_t irq, irq_handler_fn handler);
void     irq_unmask(uint8_t irq);
void     irq_mask(uint8_t irq);
void     pic_send_eoi(uint8_t irq);
uint64_t arch_irq_count(uint8_t irq);

/* PIT programmable interval timer */
void     pit_init(uint32_t hz);
void     pit_set_hook(pit_tick_hook_fn hook);
uint64_t pit_ticks(void);
uint32_t pit_hz(void);
uint64_t pit_uptime_ms(void);

/* Panic & power control */
FS_NORETURN void kernel_panic(const char *fmt, ...);
FS_NORETURN void arch_reboot(void);
FS_NORETURN void arch_shutdown(void);

#endif /* FSK_ARCH_H */
