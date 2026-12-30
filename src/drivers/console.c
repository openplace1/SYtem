#include "console.h"
#include "io.h"
#include "pty.h"
#include "serial.h"
#include "video.h"
#include "vmm.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define WIDTH 80
#define HEIGHT 25
#define COLOR 0x0F
static volatile uint16_t *const text_screen = (volatile uint16_t *)0xB8000;
/* While a graphics mode owns the display, text goes to this copy of the screen. */
static uint16_t shadow[WIDTH * HEIGHT];
static volatile uint16_t *video = text_screen;
static bool suspended;
static size_t row;
static size_t column;

/* A UEFI start has no text mode: the 80x25 text lives in the shadow copy and is drawn, scaled,
   into the framebuffer the boot loader set up. */
static struct
{
    bool present;
    bool mapped;
    uint32_t physical, pitch, width, height, size, bytes; /* bytes per pixel: 3 or 4 */
    uint32_t scale, left, top;
    size_t cursor; /* the cell that shows the cursor */
} fb;

static volatile uint8_t *fb_row(uint32_t y)
{
    return (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + (fb.physical & 0xFFFu) + y * fb.pitch);
}

static void fb_put(volatile uint8_t *pixel, uint8_t value)
{
    pixel[0] = pixel[1] = pixel[2] = value;
    if (fb.bytes == 4)
        pixel[3] = 0;
}

static void fb_cell(size_t index)
{
    if (!fb.mapped || suspended)
        return;
    const uint8_t *font = video_text_font();
    uint16_t value = shadow[index];
    uint8_t c = (uint8_t)value;
    uint32_t x0 = fb.left + (uint32_t)(index % WIDTH) * 8 * fb.scale;
    uint32_t y0 = fb.top + (uint32_t)(index / WIDTH) * 16 * fb.scale;
    bool cursor = index == fb.cursor;
    for (uint32_t y = 0; y < 16 * fb.scale; ++y)
    {
        uint32_t line = y / fb.scale;
        uint8_t bits = font ? font[c * 16 + line] : 0;
        if (cursor && line >= 14)
            bits = 0xFF;
        volatile uint8_t *pixel = fb_row(y0 + y) + x0 * fb.bytes;
        for (uint32_t x = 0; x < 8 * fb.scale; ++x)
            fb_put(pixel + x * fb.bytes, (bits >> (7 - x / fb.scale)) & 1 ? 0xFF : 0);
    }
}

static void fb_redraw(void)
{
    if (!fb.mapped || suspended)
        return;
    for (uint32_t y = 0; y < fb.height; ++y)
    {
        volatile uint8_t *pixel = fb_row(y);
        for (uint32_t x = 0; x < fb.width * fb.bytes; ++x)
            pixel[x] = 0;
    }
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
        fb_cell(i);
}

static bool fb_map(void)
{
    fb.mapped = vmm_ready() && vmm_map_device(0, fb.physical & ~0xFFFu, fb.size + (fb.physical & 0xFFFu));
    return fb.mapped;
}

void console_framebuffer(uint32_t physical, uint32_t pitch, uint32_t width, uint32_t height, uint32_t bpp)
{
    if (!physical || width < 640 || height < 400 || (bpp != 24 && bpp != 32) || pitch < width * (bpp / 8))
        return;
    fb.bytes = bpp / 8;
    fb.present = true;
    fb.physical = physical;
    fb.pitch = pitch;
    fb.width = width;
    fb.height = height;
    fb.size = pitch * height;
    if (fb.size > 15u * 1024u * 1024u)
        return (void)(fb.present = false);
    fb.scale = width / (WIDTH * 8) < height / (HEIGHT * 16) ? width / (WIDTH * 8) : height / (HEIGHT * 16);
    fb.left = (width - WIDTH * 8 * fb.scale) / 2;
    fb.top = (height - HEIGHT * 16 * fb.scale) / 2;
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
        shadow[i] = text_screen == video ? text_screen[i] : video[i];
    video = shadow;
}

bool console_has_framebuffer(void)
{
    return fb.present;
}

bool console_framebuffer_place(uint32_t *physical, uint32_t *pitch)
{
    *physical = fb.physical;
    *pitch = fb.pitch;
    return fb.present;
}

void console_framebuffer_mode(uint32_t *width, uint32_t *height, uint32_t *bpp)
{
    *width = fb.width;
    *height = fb.height;
    *bpp = fb.bytes * 8;
}

/* After paging is on (and again when a graphics mode let the display go) */
void console_framebuffer_start(void)
{
    if (fb.present && fb_map())
    {
        fb_redraw();
    }
}

static void update_cursor(void)
{
    if (suspended)
        return;
    if (fb.present)
    {
        size_t old = fb.cursor;
        fb.cursor = row * WIDTH + column;
        fb_cell(old);
        fb_cell(fb.cursor);
        return;
    }
    uint16_t pos = (uint16_t)(row * WIDTH + column);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)pos);
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(pos >> 8));
}
/* A program in a terminal window writes to its pseudo-terminal instead of the screen; COM1
   always gets a copy. Output a program asks for may wait until the window takes it. */
static bool program_output;

void console_clear(void)
{
    if (pty_putc('\f', program_output))
        return;
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
        video[i] = ((uint16_t)COLOR << 8) | ' ';
    row = column = 0;
    fb_redraw();
    update_cursor();
}
void console_init(void)
{
    console_clear();
}
void console_suspend(void)
{
    if (suspended)
        return;
    if (fb.present)
    {
        suspended = true;
        fb.mapped = false; /* the graphics mode maps the display itself */
        return;
    }
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
        shadow[i] = text_screen[i];
    video = shadow;
    suspended = true;
}
void console_resume(void)
{
    if (!suspended)
        return;
    if (fb.present)
    {
        suspended = false;
        console_framebuffer_start();
        return;
    }
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
        text_screen[i] = shadow[i];
    video = text_screen;
    suspended = false;
    update_cursor();
}
static void scroll_if_needed(void)
{
    if (row < HEIGHT)
        return;
    for (size_t y = 1; y < HEIGHT; ++y)
        for (size_t x = 0; x < WIDTH; ++x)
            video[(y - 1) * WIDTH + x] = video[y * WIDTH + x];
    for (size_t x = 0; x < WIDTH; ++x)
        video[(HEIGHT - 1) * WIDTH + x] = ((uint16_t)COLOR << 8) | ' ';
    row = HEIGHT - 1;
    if (fb.present)
        for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
            fb_cell(i);
}
/* UTF-8 on the text screen: characters CP437 has (the VGA font and the console font are in
   its order) take their cell, Polish and other accented letters their plain letter, others '?'.
   Bytes that are no UTF-8 show as they are, as CP437. The serial line and terminal windows
   get the bytes unchanged. */
static const struct
{
    uint16_t code;
    uint8_t cell;
} unicode_cells[] = {
    {0x00A0, 0xFF}, {0x00A1, 0xAD}, {0x00A2, 0x9B}, {0x00A3, 0x9C}, {0x00A5, 0x9D}, {0x00AA, 0xA6},
    {0x00AB, 0xAE}, {0x00AC, 0xAA}, {0x00B0, 0xF8}, {0x00B1, 0xF1}, {0x00B2, 0xFD}, {0x00B5, 0xE6},
    {0x00B7, 0xFA}, {0x00BA, 0xA7}, {0x00BB, 0xAF}, {0x00BC, 0xAC}, {0x00BD, 0xAB}, {0x00BF, 0xA8},
    {0x00C0, 0x41}, {0x00C1, 0x41}, {0x00C2, 0x41}, {0x00C3, 0x41}, {0x00C4, 0x8E}, {0x00C5, 0x8F},
    {0x00C6, 0x92}, {0x00C7, 0x80}, {0x00C8, 0x45}, {0x00C9, 0x90}, {0x00CA, 0x45}, {0x00CB, 0x45},
    {0x00CC, 0x49}, {0x00CD, 0x49}, {0x00CE, 0x49}, {0x00CF, 0x49}, {0x00D1, 0xA5}, {0x00D2, 0x4F},
    {0x00D3, 0x4F}, {0x00D4, 0x4F}, {0x00D5, 0x4F}, {0x00D6, 0x99}, {0x00D9, 0x55}, {0x00DA, 0x55},
    {0x00DB, 0x55}, {0x00DC, 0x9A}, {0x00DD, 0x59}, {0x00DF, 0xE1}, {0x00E0, 0x85}, {0x00E1, 0xA0},
    {0x00E2, 0x83}, {0x00E3, 0x61}, {0x00E4, 0x84}, {0x00E5, 0x86}, {0x00E6, 0x91}, {0x00E7, 0x87},
    {0x00E8, 0x8A}, {0x00E9, 0x82}, {0x00EA, 0x88}, {0x00EB, 0x89}, {0x00EC, 0x8D}, {0x00ED, 0xA1},
    {0x00EE, 0x8C}, {0x00EF, 0x8B}, {0x00F1, 0xA4}, {0x00F2, 0x95}, {0x00F3, 0xA2}, {0x00F4, 0x93},
    {0x00F5, 0x6F}, {0x00F6, 0x94}, {0x00F7, 0xF6}, {0x00F9, 0x97}, {0x00FA, 0xA3}, {0x00FB, 0x96},
    {0x00FC, 0x81}, {0x00FD, 0x79}, {0x00FF, 0x98}, {0x0104, 0x41}, {0x0105, 0x61}, {0x0106, 0x43},
    {0x0107, 0x63}, {0x010C, 0x43}, {0x010D, 0x63}, {0x0118, 0x45}, {0x0119, 0x65}, {0x011A, 0x45},
    {0x011B, 0x65}, {0x0141, 0x4C}, {0x0142, 0x6C}, {0x0143, 0x4E}, {0x0144, 0x6E}, {0x0158, 0x52},
    {0x0159, 0x72}, {0x015A, 0x53}, {0x015B, 0x73}, {0x0160, 0x53}, {0x0161, 0x73}, {0x0179, 0x5A},
    {0x017A, 0x7A}, {0x017B, 0x5A}, {0x017C, 0x7A}, {0x017D, 0x5A}, {0x017E, 0x7A}, {0x0192, 0x9F},
    {0x0393, 0xE2}, {0x0398, 0xE9}, {0x03A3, 0xE4}, {0x03A6, 0xE8}, {0x03A9, 0xEA}, {0x03B1, 0xE0},
    {0x03B4, 0xEB}, {0x03B5, 0xEE}, {0x03C0, 0xE3}, {0x03C3, 0xE5}, {0x03C4, 0xE7}, {0x03C6, 0xED},
    {0x2013, 0x2D}, {0x2014, 0x2D}, {0x2018, 0x27}, {0x2019, 0x27}, {0x201C, 0x22}, {0x201D, 0x22},
    {0x201E, 0x22}, {0x2022, 0xF9}, {0x2026, 0x2E}, {0x207F, 0xFC}, {0x20A7, 0x9E}, {0x20AC, 0x45},
    {0x2219, 0xF9}, {0x221A, 0xFB}, {0x221E, 0xEC}, {0x2229, 0xEF}, {0x2248, 0xF7}, {0x2261, 0xF0},
    {0x2264, 0xF3}, {0x2265, 0xF2}, {0x2310, 0xA9}, {0x2320, 0xF4}, {0x2321, 0xF5}, {0x2500, 0xC4},
    {0x2502, 0xB3}, {0x250C, 0xDA}, {0x2510, 0xBF}, {0x2514, 0xC0}, {0x2518, 0xD9}, {0x251C, 0xC3},
    {0x2524, 0xB4}, {0x252C, 0xC2}, {0x2534, 0xC1}, {0x253C, 0xC5}, {0x2550, 0xCD}, {0x2551, 0xBA},
    {0x2552, 0xD5}, {0x2553, 0xD6}, {0x2554, 0xC9}, {0x2555, 0xB8}, {0x2556, 0xB7}, {0x2557, 0xBB},
    {0x2558, 0xD4}, {0x2559, 0xD3}, {0x255A, 0xC8}, {0x255B, 0xBE}, {0x255C, 0xBD}, {0x255D, 0xBC},
    {0x255E, 0xC6}, {0x255F, 0xC7}, {0x2560, 0xCC}, {0x2561, 0xB5}, {0x2562, 0xB6}, {0x2563, 0xB9},
    {0x2564, 0xD1}, {0x2565, 0xD2}, {0x2566, 0xCB}, {0x2567, 0xCF}, {0x2568, 0xD0}, {0x2569, 0xCA},
    {0x256A, 0xD8}, {0x256B, 0xD7}, {0x256C, 0xCE}, {0x2580, 0xDF}, {0x2584, 0xDC}, {0x2588, 0xDB},
    {0x258C, 0xDD}, {0x2590, 0xDE}, {0x2591, 0xB0}, {0x2592, 0xB1}, {0x2593, 0xB2}, {0x25A0, 0xFE}};

static uint8_t utf8_pending[4];
static unsigned utf8_have, utf8_need;

static uint8_t cell_of(uint32_t code)
{
    unsigned low = 0, high = sizeof(unicode_cells) / sizeof(unicode_cells[0]);
    while (low < high)
    {
        unsigned middle = (low + high) / 2;
        if (unicode_cells[middle].code == code)
            return unicode_cells[middle].cell;
        if (unicode_cells[middle].code < code)
            low = middle + 1;
        else
            high = middle;
    }
    return '?';
}

static void put_cell(uint8_t c);

/* The bytes of an unfinished sequence, shown as CP437 */
static void utf8_flush(void)
{
    for (unsigned i = 0; i < utf8_have; ++i)
        put_cell(utf8_pending[i]);
    utf8_have = utf8_need = 0;
}

static void screen_byte(uint8_t c)
{
    if (utf8_need)
    {
        if ((c & 0xC0) == 0x80)
        {
            utf8_pending[utf8_have++] = c;
            if (utf8_have == utf8_need)
            {
                uint32_t code = utf8_need == 2 ? (uint32_t)(utf8_pending[0] & 0x1F) << 6 | (c & 0x3F)
                                : utf8_need == 3 ? (uint32_t)(utf8_pending[0] & 0x0F) << 12 |
                                                       (uint32_t)(utf8_pending[1] & 0x3F) << 6 | (c & 0x3F)
                                                 : 0x10000u;
                utf8_have = utf8_need = 0;
                put_cell(code < 0x10000u ? cell_of(code) : '?');
            }
            return;
        }
        utf8_flush();
    }
    if (c >= 0xC2 && c <= 0xF4)
    {
        utf8_pending[0] = c;
        utf8_have = 1;
        utf8_need = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        return;
    }
    put_cell(c);
}

void console_putc(char c)
{
    if (c == '\n')
        serial_putc('\r');
    serial_putc(c);
    if (pty_putc(c, program_output))
        return;
    if (c == '\n')
    {
        utf8_flush();
        column = 0;
        ++row;
        scroll_if_needed();
        update_cursor();
    }
    else
        screen_byte((uint8_t)c);
}

static void put_cell(uint8_t c)
{
    video[row * WIDTH + column] = ((uint16_t)COLOR << 8) | c;
    fb_cell(row * WIDTH + column);
    if (++column == WIDTH)
    {
        column = 0;
        ++row;
    }
    scroll_if_needed();
    update_cursor();
}
void console_backspace(void)
{
    serial_putc('\b');
    serial_putc(' ');
    serial_putc('\b');
    if (pty_putc('\b', program_output) || (column == 0 && row == 0))
        return;
    if (column == 0)
    {
        --row;
        column = WIDTH - 1;
    }
    else
        --column;
    video[row * WIDTH + column] = ((uint16_t)COLOR << 8) | ' ';
    fb_cell(row * WIDTH + column);
    update_cursor();
}
void console_print(const char *text)
{
    while (*text)
        console_putc(*text++);
}

void console_program_output(bool enabled)
{
    program_output = enabled;
}
void console_print_u32(uint32_t value)
{
    char digits[10];
    size_t count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count)
        console_putc(digits[--count]);
}
