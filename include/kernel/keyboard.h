#ifndef FSK_KEYBOARD_H
#define FSK_KEYBOARD_H

#include "freestanding.h"

/* Special non-ASCII key codes shared between PS/2 keyboard and serial ANSI parser */
enum {
    KEY_UP     = 0x101,
    KEY_DOWN   = 0x102,
    KEY_LEFT   = 0x103,
    KEY_RIGHT  = 0x104,
    KEY_HOME   = 0x105,
    KEY_END    = 0x106,
    KEY_DELETE = 0x107
};

typedef void (*kbd_key_hook_fn)(int keycode);

void     keyboard_init(void);
void     keyboard_set_hook(kbd_key_hook_fn hook);
uint64_t keyboard_event_count(void);

#endif /* FSK_KEYBOARD_H */
