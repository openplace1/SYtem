#ifndef SYTEM_CONSOLE_H
#define SYTEM_CONSOLE_H
#include <stdbool.h>
#include <stdint.h>
void console_init(void);
void console_suspend(void);
void console_resume(void);
void console_clear(void);
void console_putc(char c);
void console_backspace(void);
void console_print(const char *text);
void console_print_u32(uint32_t value);
/* Set while the kernel prints for a program, whose output may wait for a terminal window. */
void console_program_output(bool enabled);
/* UEFI: text drawn into the boot loader's 32-bit framebuffer instead of VGA text mode */
void console_framebuffer(uint32_t physical, uint32_t pitch, uint32_t width, uint32_t height, uint32_t bpp);
void console_framebuffer_start(void);
bool console_has_framebuffer(void);
void console_framebuffer_mode(uint32_t *width, uint32_t *height, uint32_t *bpp);
/* Where that framebuffer lies; false without one */
bool console_framebuffer_place(uint32_t *physical, uint32_t *pitch);
#endif
