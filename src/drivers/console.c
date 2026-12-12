#include "kernel/console.h"
#include "kernel/vga.h"
#include "kernel/serial.h"
#include "kernel/keyboard.h"

#define CONSOLE_KEY_CAP 512U

static int             g_key_storage[CONSOLE_KEY_CAP];
static fs_ringbuf_t    g_key_rb;
static fs_spinlock_t   g_con_lock = FS_SPINLOCK_INIT;
static uint32_t        g_con_mode = CONSOLE_MODE_ECHO | CONSOLE_MODE_CANONICAL;
static int32_t         g_fg_pid   = 0;

static console_wake_fn g_wake_fn  = NULL;
static console_intr_fn g_intr_fn  = NULL;

/* Serial ANSI escape & CRLF state */
static int             g_esc_state = 0; /* 0=normal, 1=ESC, 2=ESC[ */
static bool            g_last_was_cr = false;

static void console_enqueue_key(int keycode) {
    if (keycode == 0x03) { /* Ctrl+C */
        if (g_intr_fn && g_fg_pid > 0) {
            g_intr_fn(g_fg_pid);
        }
    }

    uint64_t flags = fs_spinlock_lock_irqsave(&g_con_lock);
    fs_ringbuf_enqueue_overwrite(&g_key_rb, &keycode);
    fs_spinlock_unlock_irqrestore(&g_con_lock, flags);

    if (g_wake_fn) {
        g_wake_fn();
    }
}

static void on_serial_byte(uint8_t b) {
    if (g_esc_state == 1) {
        if (b == '[') {
            g_esc_state = 2;
            return;
        }
        g_esc_state = 0;
    } else if (g_esc_state == 2) {
        g_esc_state = 0;
        switch (b) {
            case 'A': console_enqueue_key(KEY_UP);    return;
            case 'B': console_enqueue_key(KEY_DOWN);  return;
            case 'C': console_enqueue_key(KEY_RIGHT); return;
            case 'D': console_enqueue_key(KEY_LEFT);  return;
            case 'H': console_enqueue_key(KEY_HOME);  return;
            case 'F': console_enqueue_key(KEY_END);   return;
            default:  return;
        }
    }

    if (b == 0x1BU) { /* ESC */
        g_esc_state = 1;
        return;
    }

    if (b == '\r') {
        g_last_was_cr = true;
        console_enqueue_key('\n');
        return;
    }
    if (b == '\n') {
        if (g_last_was_cr) {
            g_last_was_cr = false;
            return;
        }
        console_enqueue_key('\n');
        return;
    }
    g_last_was_cr = false;

    if (b == 0x7FU) {
        console_enqueue_key('\b');
        return;
    }

    console_enqueue_key((int)b);
}

static void on_kbd_key(int keycode) {
    console_enqueue_key(keycode);
}

void console_init(void) {
    fs_spinlock_init(&g_con_lock);
    fs_ringbuf_init_static(&g_key_rb, g_key_storage, sizeof(int), CONSOLE_KEY_CAP);
    g_con_mode = CONSOLE_MODE_ECHO | CONSOLE_MODE_CANONICAL;
    g_fg_pid   = 0;
    serial_set_rx_hook(on_serial_byte);
    keyboard_set_hook(on_kbd_key);
}

void console_set_hooks(console_wake_fn wake_fn, console_intr_fn intr_fn) {
    g_wake_fn = wake_fn;
    g_intr_fn = intr_fn;
}

void console_set_mode(uint32_t mode) {
    g_con_mode = mode;
}

uint32_t console_get_mode(void) {
    return g_con_mode;
}

void console_set_fg_pid(int32_t pid) {
    g_fg_pid = pid;
}

int32_t console_get_fg_pid(void) {
    return g_fg_pid;
}

void console_putc(char c) {
    vga_putc(c);
    serial_putc_raw(c);
}

void console_write(const char *buf, size_t len) {
    if (!buf || len == 0U) return;
    vga_write(buf, len);
    serial_write(buf, len);
}

void console_puts(const char *s) {
    if (!s) return;
    console_write(s, strlen(s));
}

static void console_emit_cb(char c, void *ctx) {
    FS_UNUSED_ARG(ctx);
    console_putc(c);
}

int console_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = fs_vformat(console_emit_cb, NULL, fmt, ap);
    va_end(ap);
    return n;
}

void console_set_color(vga_color_t fg, vga_color_t bg) {
    vga_set_color(fg, bg);
}

void console_clear(void) {
    vga_clear();
    serial_puts("\033[2J\033[H");
}

void console_push_key(int keycode) {
    console_enqueue_key(keycode);
}

bool console_has_input(void) {
    serial_poll_rx();
    uint64_t flags = fs_spinlock_lock_irqsave(&g_con_lock);
    bool avail = !fs_ringbuf_is_empty(&g_key_rb);
    fs_spinlock_unlock_irqrestore(&g_con_lock, flags);
    return avail;
}

bool console_try_get_key(int *out_key) {
    if (!out_key) return false;
    serial_poll_rx();
    uint64_t flags = fs_spinlock_lock_irqsave(&g_con_lock);
    bool ok = (fs_ringbuf_dequeue(&g_key_rb, out_key) == FS_OK);
    fs_spinlock_unlock_irqrestore(&g_con_lock, flags);
    return ok;
}

/* Weakly hooked by proc scheduler once multitasking starts */
extern void sched_wait_for_console_input(void) __attribute__((weak));

int console_get_key_blocking(void) {
    int key = 0;
    for (;;) {
        if (console_try_get_key(&key)) {
            return key;
        }
        if (sched_wait_for_console_input) {
            sched_wait_for_console_input();
        } else {
            fs_cpu_sti();
            fs_cpu_hlt();
        }
    }
}
