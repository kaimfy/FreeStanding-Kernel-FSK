#ifndef FSK_SERIAL_H
#define FSK_SERIAL_H

#include "freestanding.h"

#define SERIAL_COM1_PORT 0x3F8U

typedef void (*serial_rx_hook_fn)(uint8_t byte);

void     serial_init(void);
void     serial_enable_irq(void);
void     serial_set_rx_hook(serial_rx_hook_fn hook);
void     serial_putc_raw(char c);
void     serial_write(const char *data, size_t len);
void     serial_puts(const char *s);
void     serial_poll_rx(void);
bool     serial_try_getc(uint8_t *out_byte);
uint64_t serial_tx_bytes(void);
uint64_t serial_rx_bytes(void);

#endif /* FSK_SERIAL_H */
