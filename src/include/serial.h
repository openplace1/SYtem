#ifndef SYTEM_SERIAL_H
#define SYTEM_SERIAL_H
void serial_init(void);
void serial_putc(char c);
char serial_poll(void);
#endif
