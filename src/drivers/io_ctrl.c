#include "kernel/io.h"
#include "kernel/console.h"
#include "kernel/vga.h"
#include "kernel/serial.h"
#include "kernel/klog.h"
#include "kernel/kmem.h"

static fs_hashmap_t g_dev_map;
static fs_array_t   g_dev_list;
static fs_rng_t     g_dev_rng;
static bool         g_io_ready = false;

/* Declarative Virtual I/O Controller using freestanding_lib's fs_reg_bank_t */
enum {
    IOCTRL_REG_CTRL      = 0,
    IOCTRL_REG_STATUS    = 1,
    IOCTRL_REG_IRQ_MASK  = 2,
    IOCTRL_REG_IRQ_STAT  = 3,
    IOCTRL_REG_OPS_COUNT = 4,
    IOCTRL_REG_THROTTLE  = 5,
    IOCTRL_REG_COUNT     = 6
};

static const fs_reg_desc_t g_ioctrl_descs[IOCTRL_REG_COUNT] = {
    { "CTRL",      FS_REG_ACCESS_RW,  0x00000001U, 0x000000FFU },
    { "STATUS",    FS_REG_ACCESS_RO,  0x00000001U, 0x00000000U },
    { "IRQ_MASK",  FS_REG_ACCESS_W1S, 0x00000003U, 0x000000FFU },
    { "IRQ_STAT",  FS_REG_ACCESS_W1C, 0x00000000U, 0x000000FFU },
    { "OPS_COUNT", FS_REG_ACCESS_RO,  0x00000000U, 0x00000000U },
    { "THROTTLE",  FS_REG_ACCESS_RW,  0x00000000U, 0x0000FFFFU }
};

static volatile uint32_t g_ioctrl_storage[IOCTRL_REG_COUNT];
static fs_reg_bank_t     g_ioctrl_bank;

static void ioctrl_write_hook(size_t reg_index, uint32_t old_val, uint32_t new_val, void *ctx) {
    FS_UNUSED_ARG(old_val);
    FS_UNUSED_ARG(ctx);
    if (reg_index == IOCTRL_REG_CTRL) {
        /* Mirror enable bit into RO STATUS register via hw_write32 */
        uint32_t st = (new_val & 0x1U) ? 0x1U : 0x0U;
        fs_reg_bank_hw_write32(&g_ioctrl_bank, IOCTRL_REG_STATUS, st);
        fs_reg_bank_hw_set_bits32(&g_ioctrl_bank, IOCTRL_REG_IRQ_STAT, 0x1U);
    }
}

/* =========================================================================
 * Built-in Device Drivers
 * ========================================================================= */
static ptrdiff_t dev_tty_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    FS_UNUSED_ARG(offset);
    if (!buf || len == 0U) return 0;
    char *out = (char *)buf;
    size_t pos = 0U;
    uint32_t mode = console_get_mode();
    while (pos < len) {
        int k = console_get_key_blocking();
        if (k == 0x04) { /* Ctrl+D EOF */
            break;
        }
        if (k == 0x03) { /* Ctrl+C */
            return (ptrdiff_t)FS_ERR_INTERRUPTED;
        }
        if (k > 0xFF) {
            continue;
        }
        char ch = (char)k;
        if ((mode & CONSOLE_MODE_CANONICAL) != 0U) {
            if (ch == '\b') {
                if (pos > 0U) {
                    pos--;
                    if ((mode & (CONSOLE_MODE_ECHO | CONSOLE_MODE_MASKED)) != 0U) {
                        console_puts("\b \b");
                    }
                }
                continue;
            }
            out[pos++] = ch;
            if ((mode & CONSOLE_MODE_MASKED) != 0U) {
                console_putc((ch == '\n') ? '\n' : '*');
            } else if ((mode & CONSOLE_MODE_ECHO) != 0U) {
                console_putc(ch);
            }
            if (ch == '\n') {
                break;
            }
        } else {
            out[pos++] = ch;
            if ((mode & CONSOLE_MODE_ECHO) != 0U) {
                console_putc(ch);
            }
            break;
        }
    }
    return (ptrdiff_t)pos;
}

static ptrdiff_t dev_tty_write(io_device_t *dev, const void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    FS_UNUSED_ARG(offset);
    if (!buf || len == 0U) return 0;
    console_write((const char *)buf, len);
    return (ptrdiff_t)len;
}

static fs_status_t dev_tty_ioctl(io_device_t *dev, uint32_t req, uintptr_t arg) {
    FS_UNUSED_ARG(dev);
    switch (req) {
        case IOCTL_TTY_SET_MODE:
            console_set_mode((uint32_t)arg);
            return FS_OK;
        case IOCTL_TTY_GET_MODE:
            if (!arg) return FS_ERR_INVALID_ARG;
            *(uint32_t *)arg = console_get_mode();
            return FS_OK;
        case IOCTL_TTY_CLEAR:
            console_clear();
            return FS_OK;
        default:
            return FS_ERR_UNSUPPORTED;
    }
}

static ptrdiff_t dev_vga_write(io_device_t *dev, const void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    FS_UNUSED_ARG(offset);
    if (!buf) return 0;
    vga_write((const char *)buf, len);
    return (ptrdiff_t)len;
}

static fs_status_t dev_vga_ioctl(io_device_t *dev, uint32_t req, uintptr_t arg) {
    FS_UNUSED_ARG(dev);
    switch (req) {
        case IOCTL_VGA_SET_COLOR: {
            vga_color_t fg = (vga_color_t)(arg & 0x0FU);
            vga_color_t bg = (vga_color_t)((arg >> 8) & 0x0FU);
            vga_set_color(fg, bg);
            return FS_OK;
        }
        case IOCTL_VGA_CLEAR:
            vga_clear();
            return FS_OK;
        case IOCTL_VGA_GET_ATTR:
            if (!arg) return FS_ERR_INVALID_ARG;
            *(uint8_t *)arg = vga_get_attr();
            return FS_OK;
        default:
            return FS_ERR_UNSUPPORTED;
    }
}

static ptrdiff_t dev_serial_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    FS_UNUSED_ARG(offset);
    if (!buf || len == 0U) return 0;
    uint8_t *out = (uint8_t *)buf;
    size_t count = 0U;
    while (count < len && serial_try_getc(&out[count])) {
        count++;
    }
    return (ptrdiff_t)count;
}

static ptrdiff_t dev_serial_write(io_device_t *dev, const void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    FS_UNUSED_ARG(offset);
    if (!buf) return 0;
    serial_write((const char *)buf, len);
    return (ptrdiff_t)len;
}

static ptrdiff_t dev_null_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev); FS_UNUSED_ARG(buf); FS_UNUSED_ARG(len); FS_UNUSED_ARG(offset);
    return 0;
}

static ptrdiff_t dev_null_write(io_device_t *dev, const void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev); FS_UNUSED_ARG(buf); FS_UNUSED_ARG(offset);
    return (ptrdiff_t)len;
}

static ptrdiff_t dev_zero_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev); FS_UNUSED_ARG(offset);
    if (!buf) return 0;
    memset(buf, 0, len);
    return (ptrdiff_t)len;
}

static ptrdiff_t dev_random_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev); FS_UNUSED_ARG(offset);
    if (!buf) return 0;
    uint8_t *p = (uint8_t *)buf;
    size_t i = 0U;
    while (i < len) {
        uint64_t v = fs_rng_next_u64(&g_dev_rng) ^ fs_cpu_read_tsc();
        size_t take = FS_MIN(len - i, sizeof(v));
        memcpy(p + i, &v, take);
        i += take;
    }
    return (ptrdiff_t)len;
}

static ptrdiff_t dev_klog_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    if (!buf || len == 0U) return 0;
    char *tmp = (char *)malloc(8192U);
    if (!tmp) return (ptrdiff_t)FS_ERR_NO_MEM;
    size_t total = klog_copy_buffer(tmp, 8192U);
    if (offset >= total) {
        free(tmp);
        return 0;
    }
    size_t take = FS_MIN(len, total - offset);
    memcpy(buf, tmp + offset, take);
    free(tmp);
    return (ptrdiff_t)take;
}

static ptrdiff_t dev_ioctrl_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    FS_UNUSED_ARG(dev);
    if (!buf || len == 0U) return 0;
    char text[512];
    size_t pos = 0U;
    for (size_t i = 0U; i < g_ioctrl_bank.reg_count; i++) {
        uint32_t val = 0U;
        fs_status_t st = fs_reg_bank_read32(&g_ioctrl_bank, i, &val);
        int n = snprintf(text + pos, sizeof(text) - pos,
                         "reg[%zu] %-10s = 0x%08x (%s)\n",
                         i, g_ioctrl_bank.descs[i].name, val, fs_status_str(st));
        if (n > 0 && pos + (size_t)n < sizeof(text)) {
            pos += (size_t)n;
        }
    }
    if (offset >= pos) return 0;
    size_t take = FS_MIN(len, pos - offset);
    memcpy(buf, text + offset, take);
    return (ptrdiff_t)take;
}

static fs_status_t dev_ioctrl_ioctl(io_device_t *dev, uint32_t req, uintptr_t arg) {
    FS_UNUSED_ARG(dev);
    if (req == IOCTL_REG_RESET) {
        fs_reg_bank_reset(&g_ioctrl_bank);
        return FS_OK;
    }
    if (!arg) return FS_ERR_INVALID_ARG;
    io_reg_req_t *r = (io_reg_req_t *)arg;
    if (req == IOCTL_REG_READ) {
        return fs_reg_bank_read32(&g_ioctrl_bank, r->reg_index, &r->value);
    }
    if (req == IOCTL_REG_WRITE) {
        return fs_reg_bank_write32(&g_ioctrl_bank, r->reg_index, r->value);
    }
    return FS_ERR_UNSUPPORTED;
}

/* =========================================================================
 * Device Registry API
 * ========================================================================= */
void io_init(void) {
    fs_allocator_t *alloc = kmem_allocator();
    fs_hashmap_init(&g_dev_map, IO_DEV_NAME_MAX, sizeof(io_device_t *),
                    NULL, NULL, NULL, alloc);
    fs_array_init(&g_dev_list, sizeof(io_device_t *), alloc);
    fs_rng_seed(&g_dev_rng, fs_cpu_read_tsc() ^ 0x517CC1B727220A95ULL);

    fs_reg_bank_init(&g_ioctrl_bank, g_ioctrl_descs, g_ioctrl_storage,
                     IOCTRL_REG_COUNT, ioctrl_write_hook, NULL);
    g_io_ready = true;

    io_register_device("tty", "Unified Interactive Console (VGA + COM1 + PS/2)",
                       IO_DEV_CHAR, 4, 0,
                       (io_device_ops_t){ dev_tty_read, dev_tty_write, dev_tty_ioctl }, NULL);
    io_register_device("vga", "VGA 80x25 Text Mode Framebuffer",
                       IO_DEV_CHAR, 4, 1,
                       (io_device_ops_t){ NULL, dev_vga_write, dev_vga_ioctl }, NULL);
    io_register_device("serial0", "COM1 16550 UART Serial Port (0x3F8)",
                       IO_DEV_CHAR, 4, 64,
                       (io_device_ops_t){ dev_serial_read, dev_serial_write, NULL }, NULL);
    io_register_device("null", "Null Byte Sink",
                       IO_DEV_CHAR, 1, 3,
                       (io_device_ops_t){ dev_null_read, dev_null_write, NULL }, NULL);
    io_register_device("zero", "Zero Byte Generator",
                       IO_DEV_CHAR, 1, 5,
                       (io_device_ops_t){ dev_zero_read, dev_null_write, NULL }, NULL);
    io_register_device("random", "xoshiro256** + TSC Entropy Stream",
                       IO_DEV_CHAR, 1, 8,
                       (io_device_ops_t){ dev_random_read, dev_null_write, NULL }, NULL);
    io_register_device("klog", "Kernel Diagnostic Ring Buffer",
                       IO_DEV_CHAR, 1, 11,
                       (io_device_ops_t){ dev_klog_read, NULL, NULL }, NULL);
    io_register_device("ioctrl0", "Declarative fs_reg_bank I/O Controller",
                       IO_DEV_CONTROLLER, 10, 0,
                       (io_device_ops_t){ dev_ioctrl_read, NULL, dev_ioctrl_ioctl }, NULL);
}

fs_status_t io_register_device(const char *name, const char *desc,
                               io_dev_type_t type, uint32_t major, uint32_t minor,
                               io_device_ops_t ops, void *priv) {
    if (!g_io_ready || !name || name[0] == '\0') return FS_ERR_INVALID_ARG;

    char key[IO_DEV_NAME_MAX];
    memset(key, 0, sizeof(key));
    strlcpy(key, name, sizeof(key));

    if (fs_hashmap_contains(&g_dev_map, key)) {
        return FS_ERR_DUPLICATE;
    }

    io_device_t *dev = (io_device_t *)calloc(1U, sizeof(io_device_t));
    if (!dev) return FS_ERR_NO_MEM;

    strlcpy(dev->name, name, sizeof(dev->name));
    strlcpy(dev->desc, desc ? desc : "", sizeof(dev->desc));
    dev->type  = type;
    dev->major = major;
    dev->minor = minor;
    dev->ops   = ops;
    dev->priv  = priv;

    fs_status_t st = fs_hashmap_put(&g_dev_map, key, &dev);
    if (st != FS_OK) {
        free(dev);
        return st;
    }
    st = fs_array_push_back(&g_dev_list, &dev);
    if (st != FS_OK) {
        fs_hashmap_remove(&g_dev_map, key, NULL);
        free(dev);
        return st;
    }
    return FS_OK;
}

io_device_t *io_find_device(const char *name) {
    if (!g_io_ready || !name) return NULL;
    char key[IO_DEV_NAME_MAX];
    memset(key, 0, sizeof(key));
    strlcpy(key, name, sizeof(key));
    io_device_t **slot = (io_device_t **)fs_hashmap_get(&g_dev_map, key);
    return slot ? *slot : NULL;
}

size_t io_device_count(void) {
    return g_io_ready ? fs_array_len(&g_dev_list) : 0U;
}

io_device_t *io_device_at(size_t index) {
    if (!g_io_ready) return NULL;
    io_device_t **slot = (io_device_t **)fs_array_get(&g_dev_list, index);
    return slot ? *slot : NULL;
}

static void bump_ioctrl_ops(void) {
    uint32_t cur = 0U;
    if (fs_reg_bank_read32(&g_ioctrl_bank, IOCTRL_REG_OPS_COUNT, &cur) == FS_OK) {
        fs_reg_bank_hw_write32(&g_ioctrl_bank, IOCTRL_REG_OPS_COUNT, cur + 1U);
    }
}

ptrdiff_t io_dev_read(io_device_t *dev, void *buf, size_t len, size_t offset) {
    if (!dev) return (ptrdiff_t)FS_ERR_INVALID_ARG;
    if (!dev->ops.read) return (ptrdiff_t)FS_ERR_UNSUPPORTED;
    ptrdiff_t n = dev->ops.read(dev, buf, len, offset);
    dev->op_count++;
    bump_ioctrl_ops();
    if (n > 0) dev->rx_bytes += (uint64_t)n;
    return n;
}

ptrdiff_t io_dev_write(io_device_t *dev, const void *buf, size_t len, size_t offset) {
    if (!dev) return (ptrdiff_t)FS_ERR_INVALID_ARG;
    if (!dev->ops.write) return (ptrdiff_t)FS_ERR_UNSUPPORTED;
    ptrdiff_t n = dev->ops.write(dev, buf, len, offset);
    dev->op_count++;
    bump_ioctrl_ops();
    if (n > 0) dev->tx_bytes += (uint64_t)n;
    return n;
}

fs_status_t io_dev_ioctl(io_device_t *dev, uint32_t req, uintptr_t arg) {
    if (!dev) return FS_ERR_INVALID_ARG;
    if (!dev->ops.ioctl) return FS_ERR_UNSUPPORTED;
    dev->op_count++;
    bump_ioctrl_ops();
    return dev->ops.ioctl(dev, req, arg);
}

const fs_reg_bank_t *io_ctrl_reg_bank(void) {
    return &g_ioctrl_bank;
}
