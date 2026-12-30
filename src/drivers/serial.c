#include "serial.h"
#include "io.h"
#include <stdbool.h>
#include <stdint.h>
#define COM1 0x3F8
static bool ready;
static bool previous_cr;
void serial_init(void)
{
    outb(COM1 + 1, 0);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 1);
    outb(COM1 + 1, 0);
    outb(COM1 + 3, 3);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x1E);
    outb(COM1, 0xAE);
    ready = inb(COM1) == 0xAE;
    outb(COM1 + 4, 0x0F);
}
void serial_putc(char c)
{
    if (!ready)
        return;
    for (unsigned i = 0; i < 100000; ++i)
    {
        if (inb(COM1 + 5) & 0x20)
        {
            outb(COM1, (uint8_t)c);
            return;
        }
    }
}
char serial_poll(void)
{
    if (!ready || !(inb(COM1 + 5) & 1))
        return 0;
    char c = (char)inb(COM1);
    if (c == '\r')
    {
        previous_cr = true;
        return '\n';
    }
    if (c == '\n' && previous_cr)
    {
        previous_cr = false;
        return 0;
    }
    previous_cr = false;
    return c == 0x7F ? '\b' : c;
}
