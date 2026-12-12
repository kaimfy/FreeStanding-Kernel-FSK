#include "kernel/klog.h"
#include "kernel/arch.h"
#include "kernel/console.h"

#define KLOG_BUF_CAP 8192U

static char          g_klog_storage[KLOG_BUF_CAP];
static fs_ringbuf_t  g_klog_rb;
static fs_spinlock_t g_klog_lock = FS_SPINLOCK_INIT;
static bool          g_mirror_console = true;
static size_t        g_total_written = 0U;

void klog_init(void) {
    fs_spinlock_init(&g_klog_lock);
    fs_ringbuf_init_static(&g_klog_rb, g_klog_storage, sizeof(char), KLOG_BUF_CAP);
    g_mirror_console = true;
    g_total_written = 0U;
}

void klog_set_console_mirror(bool enabled) {
    g_mirror_console = enabled;
}

static void klog_push_str(const char *s, size_t len) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_klog_lock);
    for (size_t i = 0U; i < len; i++) {
        fs_ringbuf_enqueue_overwrite(&g_klog_rb, &s[i]);
        g_total_written++;
    }
    fs_spinlock_unlock_irqrestore(&g_klog_lock, flags);
}

void klog(klog_level_t level, const char *subsys, const char *fmt, ...) {
    static const char *const tags[4] = { "INFO", " OK ", "WARN", "ERR " };
    static const vga_color_t colors[4] = {
        VGA_COLOR_LIGHT_CYAN,
        VGA_COLOR_LIGHT_GREEN,
        VGA_COLOR_YELLOW,
        VGA_COLOR_LIGHT_RED
    };

    uint64_t ms = pit_uptime_ms();
    uint64_t sec = ms / 1000ULL;
    uint64_t rem = (ms % 1000ULL) / 10ULL;

    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[320];
    int n = snprintf(line, sizeof(line), "[%4llu.%02llu] [%s] [%-6s] %s\n",
                     (unsigned long long)sec,
                     (unsigned long long)rem,
                     tags[(unsigned)level & 3U],
                     subsys ? subsys : "kern",
                     msg);
    if (n <= 0) return;
    size_t len = ((size_t)n < sizeof(line)) ? (size_t)n : (sizeof(line) - 1U);

    klog_push_str(line, len);

    if (g_mirror_console) {
        uint8_t old_attr = vga_get_attr();
        console_set_color(colors[(unsigned)level & 3U], VGA_COLOR_BLACK);
        console_write(line, len);
        vga_set_color((vga_color_t)(old_attr & 0x0FU),
                      (vga_color_t)((old_attr >> 4) & 0x0FU));
    }
}

size_t klog_copy_buffer(char *out, size_t max_len) {
    if (!out || max_len == 0U) return 0U;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_klog_lock);
    size_t avail = fs_ringbuf_len(&g_klog_rb);
    size_t count = (avail < max_len) ? avail : max_len;
    size_t head  = g_klog_rb.head;
    size_t cap   = g_klog_rb.cap;
    for (size_t i = 0U; i < count; i++) {
        out[i] = g_klog_storage[(head + i) % cap];
    }
    fs_spinlock_unlock_irqrestore(&g_klog_lock, flags);
    return count;
}

size_t klog_total_bytes(void) {
    return g_total_written;
}
