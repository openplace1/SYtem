#ifndef SYTEM_INPUT_H
#define SYTEM_INPUT_H
#include "driver_api.h"
#include <stdbool.h>
#include <stdint.h>

/* Keys without an ASCII code; the keyboard driver returns them as char values >= 0x80. */
enum
{
    KEY_UP = 0x80,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_HOME,
    KEY_END,
    KEY_MENU,
    KEY_DELETE,
    KEY_INSERT,
    KEY_F1,
    KEY_F2,
    KEY_F3,
    KEY_F4,
    KEY_F5,
    KEY_F6,
    KEY_F7,
    KEY_F8,
    KEY_F9,
    KEY_F10,
    KEY_F11,
    KEY_F12,
    KEY_ALT_UP /* Alt was released; ends Alt+Tab */
};

/* Modifier keys held during a key event (input_event_t.buttons). */
#define KEY_MOD_SHIFT 1u
#define KEY_MOD_CTRL 2u
#define KEY_MOD_ALT 4u
#define KEY_MOD_WIN 8u /* KEY_MENU comes when Win is released without another key */
#define KEY_MOD_ALTGR 16u /* the right Alt, which is also KEY_MOD_ALT: AltGr of the Polish layout */

enum
{
    INPUT_KEY = 1,
    INPUT_MOUSE
};

#define MOUSE_LEFT 1u
#define MOUSE_RIGHT 2u
#define MOUSE_MIDDLE 4u

typedef struct
{
    uint8_t type;
    uint8_t key;     /* INPUT_KEY: ASCII or KEY_*; INPUT_MOUSE: KEY_MOD_* bits */
    uint8_t buttons; /* INPUT_MOUSE: MOUSE_* bits; INPUT_KEY: KEY_MOD_* bits */
    int8_t wheel;    /* INPUT_MOUSE: positive scrolls down */
    uint16_t x;      /* INPUT_MOUSE: pointer position in pixels */
    uint16_t y;
} input_event_t;

bool input_poll(input_event_t *event);
/* Kernel: moves bytes from the serial port, keyboard and mouse into the input queue. */
void input_pump(void);
bool input_take(input_event_t *event);
/* Wakes programs waiting for text input, e.g. when the desktop returns the keyboard. */
void input_wake(void);
/* Milliseconds since the last key or mouse event (any program's, the desktop's too) */
uint32_t input_idle_ms(void);
/* A video plays: as if a key came, for the screens' rest (POWER_AWAKE) */
void input_awake(void);
/* Kernel: the input driver starts (true) or stops (false). While it runs, input_pump leaves
   the keyboard controller alone; when it stops, the kernel turns the keyboard on again and
   drives both devices itself. */
void input_handover(bool to_driver);
/* Kernel: what the input driver read (driver_publish). */
void input_driver_keys(const uint8_t *codes, uint32_t count);
void input_driver_mouse(const driver_mouse_t *mouse);
void kernel_read_line(const char *prompt, char *line, uint32_t capacity);
/* Tab in a line being read (complete.h); back() gives where the character before length starts */
uint32_t input_tab(const char *prompt, char *line, uint32_t length, uint32_t capacity,
                   uint32_t (*back)(const char *line, uint32_t length));
/* The same, showing stars for the characters: for passwords */
void kernel_read_secret(const char *prompt, char *line, uint32_t capacity);
extern bool input_hidden;
#endif
