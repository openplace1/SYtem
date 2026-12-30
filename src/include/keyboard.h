#ifndef SYTEM_KEYBOARD_H
#define SYTEM_KEYBOARD_H
#include <stdbool.h>
#include <stdint.h>
/* Turns the keyboard on at the controller, e.g. after a driver stopped while it was off. */
void keyboard_enable(void);
bool keyboard_pending(void);
char keyboard_poll(void);
/* One scan code (set 1) from the controller or the input driver: a character, a KEY_*
   value or 0 for codes that only change state, such as Shift. */
char keyboard_translate(uint8_t code);
/* KEY_MOD_* bits of the modifier keys held now. */
uint8_t keyboard_modifiers(void);
#endif
