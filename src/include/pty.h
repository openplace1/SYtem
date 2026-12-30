#ifndef SYTEM_PTY_H
#define SYTEM_PTY_H
#include "input.h"
#include "process.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * A pseudo-terminal joins text programs to the desktop program that shows them
 * (/GUI/Core/Console.bin). Their console output collects here and the owner reads it; the
 * owner passes keys back. Programs inherit the terminal of the program that started them.
 * The stream uses '\b' to erase the previous character and '\f' to clear the screen.
 */
struct pty;

int32_t pty_open(void);
int32_t pty_read(uint32_t id, char *buffer, uint32_t capacity, uint32_t *state);
int32_t pty_input(uint32_t id, const uint8_t *keys, uint32_t count);
/* Console output of the current process; false when it has no pseudo-terminal. Output
   from a program may wait for the owner to make room; kernel messages never wait. */
bool pty_putc(char c, bool may_wait);
/* False when the current process has no pseudo-terminal. */
bool pty_read_line(const char *prompt, char *line, uint32_t capacity);
/* 1: a key was taken, 0: none is waiting, -1: no pseudo-terminal. */
int pty_poll(input_event_t *event);
void pty_attach(process_t *process, struct pty *pty);
/* On exit; when the owner leaves, the programs still using the terminal are stopped. */
void pty_detach(process_t *process);

#endif
