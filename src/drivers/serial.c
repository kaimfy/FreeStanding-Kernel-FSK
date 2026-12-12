#include "kernel/serial.h"
#include "kernel/arch.h"

#define UART_DATA 0U
#define UART_IER  1U
#define UART_IIR  2U
#define UART_FCR  2U
#define UART_LCR  3U
#define UART_MCR  4U
#define UART_LSR  5U

#define UART_LSR_DR   0x01U
#define UART_LSR_THRE 0x20U

#define SERIAL_RX_BUF_CAP 1024U

static uint8_t          g_rx_storage[SERIAL_RX_BUF_CAP];
static fs_ringbuf_t     g_rx_rb;
static fs_spinlock_t    g_serial_lock = FS_SPINLOCK_INIT;
static serial_rx_hook_fn g_rx_hook = NULL;
static uint64_t         g_tx_bytes = 0ULL;
static uint64_t         g_rx_bytes = 0ULL;
static bool             g_serial_ready = false;

static void serial_drain_hw(void) {
    while ((fs_port_in8((uint16_t)(SERIAL_COM1_PORT + UART_LSR)) & UART_LSR_DR) != 0U) {
        uint8_t ch = fs_port_in8((uint16_t)(SERIAL_COM1_PORT + UART_DATA));
        g_rx_bytes++;
        if (g_rx_hook) {
            g_rx_hook(ch);
        } else {
            fs_ringbuf_enqueue_overwrite(&g_rx_rb, &ch);
        }
    }
}

static void serial_irq_handler(isr_frame_t *frame) {
    FS_UNUSED_ARG(frame);
    serial_drain_hw();
}

void serial_init(void) {
    fs_spinlock_init(&g_serial_lock);
    fs_ringbuf_init_static(&g_rx_rb, g_rx_storage, sizeof(uint8_t), SERIAL_RX_BUF_CAP);

    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_IER), 0x00U); /* Disable IRQs */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_LCR), 0x80U); /* Enable DLAB */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + 0U),       0x03U); /* 38400 baud lo */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + 1U),       0x00U); /* 38400 baud hi */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_LCR), 0x03U); /* 8N1 */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_FCR), 0xC7U); /* Enable & clear FIFO */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_MCR), 0x0BU); /* OUT2 + RTS + DTR */

    /* Enable Received Data Available interrupt (IRQ4) */
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_IER), 0x01U);
    g_serial_ready = true;
}

void serial_enable_irq(void) {
    if (!g_serial_ready) return;
    irq_register(FSK_IRQ_COM1, serial_irq_handler);
    irq_unmask(FSK_IRQ_COM1);
    /* Drain any bytes that arrived before IRQ4 was unmasked */
    serial_drain_hw();
}

void serial_set_rx_hook(serial_rx_hook_fn hook) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_serial_lock);
    g_rx_hook = hook;
    /* Flush any bytes queued before hook installation */
    if (hook) {
        uint8_t b = 0U;
        while (fs_ringbuf_dequeue(&g_rx_rb, &b) == FS_OK) {
            hook(b);
        }
    }
    fs_spinlock_unlock_irqrestore(&g_serial_lock, flags);
}

static void serial_tx_byte(uint8_t b) {
    for (uint32_t spin = 0U; spin < 100000U; spin++) {
        if ((fs_port_in8((uint16_t)(SERIAL_COM1_PORT + UART_LSR)) & UART_LSR_THRE) != 0U) {
            break;
        }
        fs_cpu_pause();
    }
    fs_port_out8((uint16_t)(SERIAL_COM1_PORT + UART_DATA), b);
    g_tx_bytes++;
}

void serial_putc_raw(char c) {
    if (!g_serial_ready) return;
    if (c == '\n') {
        serial_tx_byte('\r');
    }
    serial_tx_byte((uint8_t)c);
}

void serial_write(const char *data, size_t len) {
    if (!data || !g_serial_ready) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_serial_lock);
    for (size_t i = 0U; i < len; i++) {
        if (data[i] == '\n') {
            serial_tx_byte('\r');
        }
        serial_tx_byte((uint8_t)data[i]);
    }
    fs_spinlock_unlock_irqrestore(&g_serial_lock, flags);
}

void serial_puts(const char *s) {
    if (!s) return;
    serial_write(s, strlen(s));
}

void serial_poll_rx(void) {
    if (!g_serial_ready) return;
    uint64_t flags = fs_cpu_irq_save();
    serial_drain_hw();
    fs_cpu_irq_restore(flags);
}

bool serial_try_getc(uint8_t *out_byte) {
    if (!out_byte) return false;
    serial_poll_rx();
    uint64_t flags = fs_spinlock_lock_irqsave(&g_serial_lock);
    bool ok = (fs_ringbuf_dequeue(&g_rx_rb, out_byte) == FS_OK);
    fs_spinlock_unlock_irqrestore(&g_serial_lock, flags);
    return ok;
}

uint64_t serial_tx_bytes(void) { return g_tx_bytes; }
uint64_t serial_rx_bytes(void) { return g_rx_bytes; }
