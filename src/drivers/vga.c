#include "kernel/vga.h"

#define VGA_MMIO_ADDR   ((volatile uint16_t *)0xB8000UL)
#define VGA_CRTC_INDEX  0x3D4U
#define VGA_CRTC_DATA   0x3D5U

static size_t        g_row  = 0U;
static size_t        g_col  = 0U;
static uint8_t       g_attr = 0x07U;
static fs_spinlock_t g_vga_lock = FS_SPINLOCK_INIT;

static uint16_t vga_entry(char c, uint8_t attr) {
    return (uint16_t)((uint16_t)(unsigned char)c | ((uint16_t)attr << 8));
}

static void vga_update_hw_cursor(void) {
    uint16_t pos = (uint16_t)(g_row * VGA_WIDTH + g_col);
    fs_port_out8(VGA_CRTC_INDEX, 0x0FU);
    fs_port_out8(VGA_CRTC_DATA, (uint8_t)(pos & 0xFFU));
    fs_port_out8(VGA_CRTC_INDEX, 0x0EU);
    fs_port_out8(VGA_CRTC_DATA, (uint8_t)((pos >> 8) & 0xFFU));
}

static void vga_scroll_locked(void) {
    volatile uint16_t *vram = VGA_MMIO_ADDR;
    for (size_t y = 1U; y < VGA_HEIGHT; y++) {
        for (size_t x = 0U; x < VGA_WIDTH; x++) {
            uint16_t cell = fs_mmio_read16(&vram[y * VGA_WIDTH + x]);
            fs_mmio_write16(&vram[(y - 1U) * VGA_WIDTH + x], cell);
        }
    }
    uint16_t blank = vga_entry(' ', g_attr);
    for (size_t x = 0U; x < VGA_WIDTH; x++) {
        fs_mmio_write16(&vram[(VGA_HEIGHT - 1U) * VGA_WIDTH + x], blank);
    }
    g_row = VGA_HEIGHT - 1U;
}

static void vga_putc_locked(char c) {
    volatile uint16_t *vram = VGA_MMIO_ADDR;

    if (c == '\n') {
        g_col = 0U;
        g_row++;
        if (g_row >= VGA_HEIGHT) {
            vga_scroll_locked();
        }
    } else if (c == '\r') {
        g_col = 0U;
    } else if (c == '\b') {
        if (g_col > 0U) {
            g_col--;
        } else if (g_row > 0U) {
            g_row--;
            g_col = VGA_WIDTH - 1U;
        }
        fs_mmio_write16(&vram[g_row * VGA_WIDTH + g_col], vga_entry(' ', g_attr));
    } else if (c == '\t') {
        size_t next = (g_col + 4U) & ~(size_t)3U;
        while (g_col < next && g_col < VGA_WIDTH) {
            fs_mmio_write16(&vram[g_row * VGA_WIDTH + g_col], vga_entry(' ', g_attr));
            g_col++;
        }
        if (g_col >= VGA_WIDTH) {
            g_col = 0U;
            g_row++;
            if (g_row >= VGA_HEIGHT) {
                vga_scroll_locked();
            }
        }
    } else if ((unsigned char)c >= 0x20U) {
        fs_mmio_write16(&vram[g_row * VGA_WIDTH + g_col], vga_entry(c, g_attr));
        g_col++;
        if (g_col >= VGA_WIDTH) {
            g_col = 0U;
            g_row++;
            if (g_row >= VGA_HEIGHT) {
                vga_scroll_locked();
            }
        }
    }
    vga_update_hw_cursor();
}

void vga_init(void) {
    fs_spinlock_init(&g_vga_lock);
    g_attr = (uint8_t)VGA_COLOR_LIGHT_GREY | (uint8_t)(VGA_COLOR_BLACK << 4);
    /* Enable hardware underline cursor (scanlines 14..15) */
    fs_port_out8(VGA_CRTC_INDEX, 0x0AU);
    fs_port_out8(VGA_CRTC_DATA, (uint8_t)((fs_port_in8(VGA_CRTC_DATA) & 0xC0U) | 14U));
    fs_port_out8(VGA_CRTC_INDEX, 0x0BU);
    fs_port_out8(VGA_CRTC_DATA, (uint8_t)((fs_port_in8(VGA_CRTC_DATA) & 0xE0U) | 15U));
    vga_clear();
}

void vga_clear(void) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_vga_lock);
    volatile uint16_t *vram = VGA_MMIO_ADDR;
    uint16_t blank = vga_entry(' ', g_attr);
    for (size_t i = 0U; i < VGA_WIDTH * VGA_HEIGHT; i++) {
        fs_mmio_write16(&vram[i], blank);
    }
    g_row = 0U;
    g_col = 0U;
    vga_update_hw_cursor();
    fs_spinlock_unlock_irqrestore(&g_vga_lock, flags);
}

void vga_set_color(vga_color_t fg, vga_color_t bg) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_vga_lock);
    g_attr = (uint8_t)(((uint8_t)fg & 0x0FU) | (((uint8_t)bg & 0x0FU) << 4));
    fs_spinlock_unlock_irqrestore(&g_vga_lock, flags);
}

uint8_t vga_get_attr(void) {
    return g_attr;
}

void vga_putc(char c) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_vga_lock);
    vga_putc_locked(c);
    fs_spinlock_unlock_irqrestore(&g_vga_lock, flags);
}

void vga_write(const char *data, size_t len) {
    if (!data) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_vga_lock);
    for (size_t i = 0U; i < len; i++) {
        vga_putc_locked(data[i]);
    }
    fs_spinlock_unlock_irqrestore(&g_vga_lock, flags);
}

void vga_puts(const char *s) {
    if (!s) return;
    vga_write(s, strlen(s));
}

void vga_get_cursor(size_t *out_row, size_t *out_col) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_vga_lock);
    if (out_row) *out_row = g_row;
    if (out_col) *out_col = g_col;
    fs_spinlock_unlock_irqrestore(&g_vga_lock, flags);
}
