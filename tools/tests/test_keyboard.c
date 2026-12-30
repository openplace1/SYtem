/* Host test of the kernel's scan code translation (src/drivers/keyboard.c), which turns the
   set 1 codes of PS2.DRV and USB.DRV into characters and keys: letters with Shift and Caps
   Lock, the keypad with and without NumLock, Pause skipped, Win alone, modifiers. */
#include "input.h"
#include "keyboard.h"
#include <stdio.h>
#include <string.h>

void mouse_feed(uint8_t code)
{
    (void)code;
}

static int checks, failures;

static void check(bool ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

/* The characters the codes give, keys as their numbers */
static int type(const uint8_t *codes, unsigned count, char *out)
{
    int n = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        char c = keyboard_translate(codes[i]);
        if (c)
            out[n++] = c;
    }
    out[n] = '\0';
    return n;
}

#define TYPE(out, ...) type((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}), out)

int main(void)
{
    char out[64];
    TYPE(out, 0x23, 0xA3, 0x17, 0x97); /* h i */
    check(strcmp(out, "hi") == 0, "letters");
    TYPE(out, 0x2A, 0x23, 0xA3, 0xAA, 0x17, 0x97, 0x2A, 0x02, 0x82, 0xAA);
    check(strcmp(out, "Hi!") == 0, "Shift makes capitals and symbols");
    TYPE(out, 0x3A, 0xBA, 0x23, 0x2A, 0x23, 0xAA, 0x3A, 0xBA);
    check(strcmp(out, "Hh") == 0, "Caps Lock, and Shift with it");

    /* the keypad: digits with NumLock (on from the start), operators always */
    TYPE(out, 0x4F, 0xCF, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53);
    check(strcmp(out, "1234567890.") == 0, "the keypad's digits and point");
    TYPE(out, 0x37, 0xB7, 0x4A, 0x4E, 0xE0, 0x35, 0xE0, 0xB5, 0xE0, 0x1C);
    check(strcmp(out, "*-+/\n") == 0, "the keypad's operators and Enter");
    TYPE(out, 0x45, 0xC5, 0x48, 0x50, 0x4B, 0x4D, 0x47, 0x4F, 0x49, 0x51, 0x52, 0x53, 0x4C, 0x37);
    const char keys[] = {(char)KEY_UP, (char)KEY_DOWN, (char)KEY_LEFT, (char)KEY_RIGHT, (char)KEY_HOME, (char)KEY_END,
                         (char)KEY_PAGE_UP, (char)KEY_PAGE_DOWN, (char)KEY_INSERT, (char)KEY_DELETE, '*', 0};
    check(strcmp(out, keys) == 0, "without NumLock the keypad moves (5 gives nothing), * stays");
    TYPE(out, 0x45, 0xC5, 0x2A, 0x48, 0xAA, 0x48);
    check((unsigned char)out[0] == KEY_UP && out[1] == '8' && !out[2], "Shift with NumLock on moves");

    /* Pause: its six bytes give nothing, and Ctrl is not left held */
    TYPE(out, 0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5, 0x4F);
    check(strcmp(out, "1") == 0 && !(keyboard_modifiers() & KEY_MOD_CTRL), "Pause is skipped without Ctrl or NumLock");

    /* arrows of their own keys, with the fake Shift a keyboard sends around them */
    TYPE(out, 0xE0, 0x2A, 0xE0, 0x48, 0xE0, 0xC8, 0xE0, 0xAA);
    check((unsigned char)out[0] == KEY_UP && !out[1] && !(keyboard_modifiers() & KEY_MOD_SHIFT), "an arrow key");

    TYPE(out, 0x56, 0x2A, 0x56, 0xAA);
    check(strcmp(out, "\\|") == 0, "the ISO key next to the left Shift");

    /* modifiers */
    (void)TYPE(out, 0x1D);
    check(keyboard_modifiers() & KEY_MOD_CTRL, "Ctrl held");
    (void)TYPE(out, 0x9D);
    check(!(keyboard_modifiers() & KEY_MOD_CTRL), "Ctrl let go");
    TYPE(out, 0xE0, 0x5B, 0xE0, 0xDB);
    check((unsigned char)out[0] == KEY_MENU && !out[1], "Win alone opens the menu");
    TYPE(out, 0xE0, 0x5B, 0x13, 0x93, 0xE0, 0xDB);
    check(strcmp(out, "r") == 0 && !(keyboard_modifiers() & KEY_MOD_WIN), "Win with a key is a shortcut");
    TYPE(out, 0x3B, 0x44, 0x57, 0x58);
    check((unsigned char)out[0] == KEY_F1 && (unsigned char)out[1] == KEY_F10 && (unsigned char)out[2] == KEY_F11 &&
              (unsigned char)out[3] == KEY_F12,
          "function keys");
    TYPE(out, 0x60, 0x7F, 0xFF);
    check(!out[0], "unknown codes give nothing");

    printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
