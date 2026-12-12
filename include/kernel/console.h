#ifndef FSK_CONSOLE_H
#define FSK_CONSOLE_H

#include "freestanding.h"
#include "kernel/vga.h"

#define CONSOLE_MODE_ECHO      FS_BIT32(0)
#define CONSOLE_MODE_MASKED    FS_BIT32(1)
#define CONSOLE_MODE_CANONICAL FS_BIT32(2)

typedef void (*console_wake_fn)(void);
typedef void (*console_intr_fn)(int32_t fg_pid);

void     console_init(void);
void     console_set_hooks(console_wake_fn wake_fn, console_intr_fn intr_fn);
void     console_set_mode(uint32_t mode);
uint32_t console_get_mode(void);
void     console_set_fg_pid(int32_t pid);
int32_t  console_get_fg_pid(void);

void     console_putc(char c);
void     console_write(const char *buf, size_t len);
void     console_puts(const char *s);
int      console_printf(const char *fmt, ...);
void     console_set_color(vga_color_t fg, vga_color_t bg);
void     console_clear(void);

/* Non-blocking / blocking input API */
void     console_push_key(int keycode);
bool     console_try_get_key(int *out_key);
int      console_get_key_blocking(void);
bool     console_has_input(void);

#endif /* FSK_CONSOLE_H */
