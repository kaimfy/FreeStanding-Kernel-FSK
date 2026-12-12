#include "kernel/arch.h"

#define PIT_BASE_FREQ 1193182U
#define PIT_CH0_DATA  0x40U
#define PIT_CMD_PORT  0x43U

static fs_atomic_u64_t  g_pit_ticks = { 0ULL };
static uint32_t         g_pit_hz    = 100U;
static pit_tick_hook_fn g_pit_hook  = NULL;

static void pit_irq_handler(isr_frame_t *frame) {
    FS_UNUSED_ARG(frame);
    uint64_t now = fs_atomic_u64_fetch_add(&g_pit_ticks, 1ULL) + 1ULL;
    /* Always acknowledge IRQ0 BEFORE invoking scheduler hook, which may context-switch */
    pic_send_eoi(FSK_IRQ_PIT);
    if (g_pit_hook) {
        g_pit_hook(now);
    }
}

void pit_init(uint32_t hz) {
    if (hz < 19U) hz = 19U;
    if (hz > 1000U) hz = 1000U;
    g_pit_hz = hz;

    uint32_t divisor = PIT_BASE_FREQ / hz;
    if (divisor > 0xFFFFU) divisor = 0xFFFFU;

    fs_atomic_u64_init(&g_pit_ticks, 0ULL);

    /* Channel 0, lobyte/hibyte, mode 2 (rate generator), binary */
    fs_port_out8(PIT_CMD_PORT, 0x34U);
    fs_port_out8(PIT_CH0_DATA, (uint8_t)(divisor & 0xFFU));
    fs_port_out8(PIT_CH0_DATA, (uint8_t)((divisor >> 8) & 0xFFU));

    irq_register(FSK_IRQ_PIT, pit_irq_handler);
    irq_unmask(FSK_IRQ_PIT);
}

void pit_set_hook(pit_tick_hook_fn hook) {
    g_pit_hook = hook;
}

uint64_t pit_ticks(void) {
    return fs_atomic_u64_load(&g_pit_ticks);
}

uint32_t pit_hz(void) {
    return g_pit_hz;
}

uint64_t pit_uptime_ms(void) {
    return (pit_ticks() * 1000ULL) / (uint64_t)g_pit_hz;
}
