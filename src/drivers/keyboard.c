#include "kernel/keyboard.h"
#include "kernel/arch.h"

#define KBD_DATA_PORT   0x60U
#define KBD_STATUS_PORT 0x64U

static bool            g_shift_down = false;
static bool            g_ctrl_down  = false;
static bool            g_caps_lock  = false;
static bool            g_ext_prefix = false;
static uint64_t        g_events     = 0ULL;
static kbd_key_hook_fn g_key_hook   = NULL;

static const char g_map_normal[128] = {
    0,  27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
    'a','s','d','f','g','h','j','k','l',';','\'','`', 0, '\\',
    'z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' ', 0
};

static const char g_map_shift[128] = {
    0,  27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
    'A','S','D','F','G','H','J','K','L',':','"','~', 0, '|',
    'Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' ', 0
};

static void keyboard_irq_handler(isr_frame_t *frame) {
    FS_UNUSED_ARG(frame);
    uint8_t sc = fs_port_in8(KBD_DATA_PORT);
    g_events++;

    if (sc == 0xE0U) {
        g_ext_prefix = true;
        return;
    }

    bool released = (sc & 0x80U) != 0U;
    uint8_t code  = (uint8_t)(sc & 0x7FU);

    if (g_ext_prefix) {
        g_ext_prefix = false;
        if (!released && g_key_hook) {
            switch (code) {
                case 0x48U: g_key_hook(KEY_UP);     break;
                case 0x50U: g_key_hook(KEY_DOWN);   break;
                case 0x4BU: g_key_hook(KEY_LEFT);   break;
                case 0x4DU: g_key_hook(KEY_RIGHT);  break;
                case 0x47U: g_key_hook(KEY_HOME);   break;
                case 0x4FU: g_key_hook(KEY_END);    break;
                case 0x53U: g_key_hook(KEY_DELETE); break;
                default: break;
            }
        }
        return;
    }

    if (code == 0x2AU || code == 0x36U) {
        g_shift_down = !released;
        return;
    }
    if (code == 0x1DU) {
        g_ctrl_down = !released;
        return;
    }
    if (code == 0x3AU && !released) {
        g_caps_lock = !g_caps_lock;
        return;
    }

    if (released || !g_key_hook) {
        return;
    }

    char ch = g_shift_down ? g_map_shift[code] : g_map_normal[code];
    if (ch == 0) return;

    if (g_caps_lock && isalpha((unsigned char)ch)) {
        ch = g_shift_down ? (char)tolower((unsigned char)ch)
                          : (char)toupper((unsigned char)ch);
    }

    if (g_ctrl_down && isalpha((unsigned char)ch)) {
        int ctrl_code = (tolower((unsigned char)ch) - 'a') + 1;
        g_key_hook(ctrl_code);
        return;
    }

    g_key_hook((int)(unsigned char)ch);
}

void keyboard_init(void) {
    /* Drain any pending bytes in 8042 output buffer */
    while ((fs_port_in8(KBD_STATUS_PORT) & 0x01U) != 0U) {
        (void)fs_port_in8(KBD_DATA_PORT);
    }
    irq_register(FSK_IRQ_KEYBOARD, keyboard_irq_handler);
    irq_unmask(FSK_IRQ_KEYBOARD);
}

void keyboard_set_hook(kbd_key_hook_fn hook) {
    g_key_hook = hook;
}

uint64_t keyboard_event_count(void) {
    return g_events;
}
