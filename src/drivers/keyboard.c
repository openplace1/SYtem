#include "keyboard.h"
#include "input.h"
#include "io.h"
#include "mouse.h"
#include "ps2.h"
#include <stdbool.h>
#include <stdint.h>
static bool left_shift;
static bool right_shift;
static bool control;
static bool alt;
static bool right_alt;
static bool caps_lock;
static bool extended_key;
static bool windows_key;
static bool windows_used; /* another key came while Win was held, so it is a shortcut */
static bool num_lock = true; /* the keypad's digits type digits; NumLock switches them to arrows */
static uint8_t pause_left;   /* bytes of Pause (E1 1D 45, E1 9D C5) still to skip */
static const char keymap[] = {
    [0x02] = '1',  [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',  [0x07] = '6',
    [0x08] = '7',  [0x09] = '8', [0x0A] = '9', [0x0B] = '0', [0x0C] = '-',  [0x0D] = '=',
    [0x10] = 'q',  [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',  [0x15] = 'y',
    [0x16] = 'u',  [0x17] = 'i', [0x18] = 'o', [0x19] = 'p', [0x1A] = '[',  [0x1B] = ']',
    [0x1E] = 'a',  [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',  [0x23] = 'h',
    [0x24] = 'j',  [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'', [0x29] = '`',
    [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v',  [0x30] = 'b',
    [0x31] = 'n',  [0x32] = 'm', [0x33] = ',', [0x34] = '.', [0x35] = '/',  [0x39] = ' ',
    [0x56] = '\\', /* the key next to the left Shift of ISO keyboards */
    [0x37] = '*',  [0x4A] = '-', [0x4E] = '+'}; /* the keypad's operators */
static const char shifted[] = {[0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
                               [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
                               [0x0C] = '_', [0x0D] = '+', [0x1A] = '{', [0x1B] = '}', [0x27] = ':',
                               [0x28] = '"', [0x29] = '~', [0x2B] = '|', [0x33] = '<', [0x34] = '>',
                               [0x35] = '?', [0x56] = '|'};
/* The keypad from 0x47 to 0x53: digits with NumLock, else the keys printed below them */
static const char keypad_digits[13] = {'7', '8', '9', 0, '4', '5', '6', 0, '1', '2', '3', '0', '.'};
static const uint8_t keypad_keys[13] = {KEY_HOME, KEY_UP, KEY_PAGE_UP, 0, KEY_LEFT, 0, KEY_RIGHT, 0,
                                        KEY_END, KEY_DOWN, KEY_PAGE_DOWN, KEY_INSERT, KEY_DELETE};
uint8_t keyboard_modifiers(void)
{
    return (uint8_t)((left_shift || right_shift ? KEY_MOD_SHIFT : 0) | (control ? KEY_MOD_CTRL : 0) |
                     (alt ? KEY_MOD_ALT : 0) | (alt && right_alt ? KEY_MOD_ALTGR : 0) |
                     (windows_key ? KEY_MOD_WIN : 0));
}

static char modifier(uint8_t code)
{
    bool down = !(code & 0x80);
    if ((code & 0x7F) == 0x1D)
        control = down;
    else if (!down && alt)
    {
        alt = false;
        return (char)KEY_ALT_UP;
    }
    else
        alt = down;
    return 0;
}

void keyboard_enable(void)
{
    for (unsigned i = 0; i < 100000 && (inb(PS2_CONTROL) & PS2_INPUT_FULL); ++i)
        ;
    outb(PS2_CONTROL, PS2_KEYBOARD_ON);
}

bool keyboard_pending(void)
{
    return inb(PS2_CONTROL) & PS2_OUTPUT_FULL;
}

static char translate(uint8_t code);

char keyboard_translate(uint8_t code)
{
    char c = translate(code);
    if (c && windows_key)
        windows_used = true;
    return c;
}

char keyboard_poll(void)
{
    uint8_t status = inb(PS2_CONTROL);
    if (!(status & PS2_OUTPUT_FULL))
        return 0;
    uint8_t code = inb(PS2_DATA);
    if (status & PS2_FROM_MOUSE)
    {
        mouse_feed(code);
        return 0;
    }
    return keyboard_translate(code);
}

/* Win alone opens the Start menu when it is released; with another key it is a modifier. */
static char windows(uint8_t code)
{
    if (!(code & 0x80))
    {
        if (!windows_key)
            windows_used = false;
        windows_key = true;
        return 0;
    }
    windows_key = false;
    return windows_used ? 0 : (char)KEY_MENU;
}

static char translate(uint8_t code)
{
    if (code == 0xE1)
    {
        pause_left = 2; /* Pause has no key of its own here: its bytes would look like Ctrl and NumLock */
        return 0;
    }
    if (pause_left)
    {
        --pause_left;
        return 0;
    }
    if (code == 0xE0)
    {
        extended_key = true;
        return 0;
    }
    if (extended_key)
    {
        extended_key = false;
        if ((code & 0x7F) == 0x5B || (code & 0x7F) == 0x5C)
            return windows(code);
        if ((code & 0x7F) == 0x38)
            right_alt = !(code & 0x80);
        if ((code & 0x7F) == 0x1D || (code & 0x7F) == 0x38)
            return modifier(code);
        switch (code)
        {
        case 0x48:
            return (char)KEY_UP;
        case 0x50:
            return (char)KEY_DOWN;
        case 0x4B:
            return (char)KEY_LEFT;
        case 0x4D:
            return (char)KEY_RIGHT;
        case 0x49:
            return (char)KEY_PAGE_UP;
        case 0x51:
            return (char)KEY_PAGE_DOWN;
        case 0x47:
            return (char)KEY_HOME;
        case 0x4F:
            return (char)KEY_END;
        case 0x53:
            return (char)KEY_DELETE;
        case 0x52:
            return (char)KEY_INSERT;
        case 0x1C:
            return '\n';
        case 0x35:
            return '/'; /* the keypad's */
        default:
            return 0;
        }
    }
    if (code == 0x2A)
    {
        left_shift = true;
        return 0;
    }
    if (code == 0x36)
    {
        right_shift = true;
        return 0;
    }
    if (code == 0xAA)
    {
        left_shift = false;
        return 0;
    }
    if (code == 0xB6)
    {
        right_shift = false;
        return 0;
    }
    if ((code & 0x7F) == 0x38)
        right_alt = false;
    if ((code & 0x7F) == 0x1D || (code & 0x7F) == 0x38)
        return modifier(code);
    if (code & 0x80)
        return 0;
    if (code >= 0x3B && code <= 0x44)
        return (char)(KEY_F1 + (code - 0x3B));
    if (code == 0x57 || code == 0x58)
        return (char)(KEY_F11 + (code - 0x57));
    if (code == 0x0F)
        return '\t';
    if (code == 0x3A)
    {
        caps_lock = !caps_lock;
        return 0;
    }
    if (code == 0x45)
    {
        num_lock = !num_lock;
        return 0;
    }
    if (code >= 0x47 && code <= 0x53 && code != 0x4A && code != 0x4E)
    {
        /* Shift with NumLock on gives the keys below the digits, as elsewhere */
        bool digits = num_lock && !(left_shift || right_shift);
        return digits ? keypad_digits[code - 0x47] : (char)keypad_keys[code - 0x47];
    }
    if (code == 0x1C)
        return '\n';
    if (code == 0x0E)
        return '\b';
    if (code == 0x01)
        return 27;
    if (code >= sizeof(keymap))
        return 0;
    char c = keymap[code];
    bool shift = left_shift || right_shift;
    if (c >= 'a' && c <= 'z')
        return shift != caps_lock ? (char)(c - 'a' + 'A') : c;
    if (shift && shifted[code])
        return shifted[code];
    return c;
}
