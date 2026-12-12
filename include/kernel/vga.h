#ifndef FSK_VGA_H
#define FSK_VGA_H

#include "freestanding.h"

#define VGA_WIDTH  80U
#define VGA_HEIGHT 25U

typedef enum vga_color {
    VGA_COLOR_BLACK         = 0,
    VGA_COLOR_BLUE          = 1,
    VGA_COLOR_GREEN         = 2,
    VGA_COLOR_CYAN          = 3,
    VGA_COLOR_RED           = 4,
    VGA_COLOR_MAGENTA       = 5,
    VGA_COLOR_BROWN         = 6,
    VGA_COLOR_LIGHT_GREY    = 7,
    VGA_COLOR_DARK_GREY     = 8,
    VGA_COLOR_LIGHT_BLUE    = 9,
    VGA_COLOR_LIGHT_GREEN   = 10,
    VGA_COLOR_LIGHT_CYAN    = 11,
    VGA_COLOR_LIGHT_RED     = 12,
    VGA_COLOR_LIGHT_MAGENTA = 13,
    VGA_COLOR_YELLOW        = 14,
    VGA_COLOR_WHITE         = 15
} vga_color_t;

void    vga_init(void);
void    vga_clear(void);
void    vga_set_color(vga_color_t fg, vga_color_t bg);
uint8_t vga_get_attr(void);
void    vga_putc(char c);
void    vga_write(const char *data, size_t len);
void    vga_puts(const char *s);
void    vga_get_cursor(size_t *out_row, size_t *out_col);

#endif /* FSK_VGA_H */
