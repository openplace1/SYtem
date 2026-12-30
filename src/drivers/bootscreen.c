#include "bootscreen.h"
#include "console.h"
#include "fat32.h"
#include "io.h"
#include "video.h"
#include <stdbool.h>
#include <stdint.h>

#include "boot_logo.h"

/* The boot screen: from the mounting of the system volume until the compositor takes the
   display, the screen shows the word SYtem and a thin bar of progress on a dark background,
   while the text of the console waits in its copy (and goes to COM1 as always). The bar
   grows with the steps of the start: the volume, the drivers, every program started. A
   program that waits for a line of the console, a CPU exception of the kernel or a start in
   text mode brings the text back. */

#define BACK_TOP 0x12161Eu
#define BACK_BOTTOM 0x07090Du
#define BAR_WIDTH 180
#define BAR_HEIGHT 4
#define BAR_GAP 40 /* below the logo */
#define DEFAULT_WIDTH 800u
#define DEFAULT_HEIGHT 600u

static bool text_mode;
static bool showing;
static unsigned progress; /* 0 to 100 */
static video_info_t screen;
static unsigned scale; /* 1, or 2 on large screens */

/* Boot options */

static bool word_in(const char *text, uint32_t length, const char *word)
{
    for (uint32_t at = 0; at < length; ++at)
    {
        if (at && text[at - 1] != ' ')
            continue;
        uint32_t i = 0;
        while (word[i] && at + i < length && text[at + i] == word[i])
            ++i;
        if (!word[i] && (at + i == length || text[at + i] == ' ' || !text[at + i]))
            return true;
    }
    return false;
}

/* The words of the boot loader's line and of QEMU's, one after the other */
static char options[384];
static uint32_t options_length;

static void options_of(const char *text, uint32_t length)
{
    if (word_in(text, length, "text") || word_in(text, length, "recovery"))
        text_mode = true;
    for (uint32_t i = 0; i < length && text[i] && options_length + 2u < sizeof(options); ++i)
        options[options_length++] = text[i];
    if (options_length + 1u < sizeof(options))
        options[options_length++] = ' ';
}

bool boot_option(const char *word)
{
    return word_in(options, options_length, word);
}

/* QEMU's firmware configuration may add words (-fw_cfg name=opt/sytem/cmdline,string=...):
   the tests start the system in text mode this way, whatever the boot loader says. */
#define FW_CFG_SELECT 0x510
#define FW_CFG_DATA 0x511

static uint32_t fw_cfg_be32(void)
{
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i)
        value = value << 8 | inb(FW_CFG_DATA);
    return value;
}

static void fw_cfg_options(void)
{
    outw(FW_CFG_SELECT, 0);
    if (inb(FW_CFG_DATA) != 'Q' || inb(FW_CFG_DATA) != 'E' || inb(FW_CFG_DATA) != 'M' || inb(FW_CFG_DATA) != 'U')
        return;
    outw(FW_CFG_SELECT, 0x19);
    uint32_t count = fw_cfg_be32();
    static const char wanted[] = "opt/sytem/cmdline";
    for (uint32_t i = 0; i < count && i < 256; ++i)
    {
        uint32_t size = fw_cfg_be32();
        uint16_t select = (uint16_t)(inb(FW_CFG_DATA) << 8);
        select |= inb(FW_CFG_DATA);
        (void)inb(FW_CFG_DATA);
        (void)inb(FW_CFG_DATA);
        char name[56];
        for (int j = 0; j < 56; ++j)
            name[j] = (char)inb(FW_CFG_DATA);
        bool same = true;
        for (unsigned j = 0; j < sizeof(wanted); ++j)
            same = same && name[j] == wanted[j];
        if (!same)
            continue;
        char value[128];
        uint32_t length = size < sizeof(value) ? size : sizeof(value);
        outw(FW_CFG_SELECT, select);
        for (uint32_t j = 0; j < length; ++j)
            value[j] = (char)inb(FW_CFG_DATA);
        options_of(value, length);
        return;
    }
}

void boot_options(const char *cmdline)
{
    if (cmdline)
    {
        uint32_t length = 0;
        while (cmdline[length] && length < 512)
            ++length;
        options_of(cmdline, length);
    }
    fw_cfg_options();
}

bool boot_text_mode(void)
{
    return text_mode;
}

/* Drawing */

static uint32_t mix(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8)
    {
        uint32_t x = a >> shift & 255u, y = b >> shift & 255u;
        out |= ((x * (255u - t) + y * t + 127u) / 255u) << shift;
    }
    return out;
}

static uint32_t back_at(uint32_t y)
{
    return mix(BACK_TOP, BACK_BOTTOM, screen.height ? y * 255u / screen.height : 0);
}

static void put(uint32_t x, uint32_t y, uint32_t color)
{
    if (x >= screen.width || y >= screen.height)
        return;
    uint8_t *pixel = (uint8_t *)(screen.framebuffer + y * screen.pitch + x * (screen.bpp / 8u));
    if (screen.bpp == 32)
        *(volatile uint32_t *)pixel = color;
    else
    {
        pixel[0] = (uint8_t)color;
        pixel[1] = (uint8_t)(color >> 8);
        pixel[2] = (uint8_t)(color >> 16);
    }
}

/* The logo of this size: its width and height and where its coverage starts */
static const unsigned char *logo(unsigned *width, unsigned *height)
{
    const unsigned char *at = boot_logo + 4;
    for (unsigned i = 1; i < scale; ++i)
        at += 4 + (unsigned)(at[0] | at[1] << 8) * (unsigned)(at[2] | at[3] << 8);
    *width = (unsigned)(at[0] | at[1] << 8);
    *height = (unsigned)(at[2] | at[3] << 8);
    return at + 4;
}

static uint32_t bar_top(void)
{
    unsigned width, height;
    (void)logo(&width, &height);
    return screen.height / 2 - height / 2 + height + BAR_GAP * scale;
}

/* A pill of the bar: coverage at its round ends by the distance from their middles */
static void draw_bar(void)
{
    uint32_t w = BAR_WIDTH * scale, h = BAR_HEIGHT * scale;
    uint32_t left = (screen.width - w) / 2, top = bar_top();
    uint32_t filled = w * progress / 100u;
    int radius2 = (int)h; /* radius h/2, in halves */
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
        {
            /* in half pixels from the nearest middle of an end */
            int cy = (int)(2 * y + 1) - (int)h;
            int ex = (int)(2 * x + 1);
            int cx = ex < radius2 ? ex - radius2 : ex > (int)(2 * w) - radius2 ? ex - ((int)(2 * w) - radius2) : 0;
            int d2 = cx * cx + cy * cy, r2 = radius2 * radius2;
            unsigned cover = d2 <= r2 - 2 * radius2 ? 255u : d2 >= r2 + 2 * radius2 ? 0u
                             : (unsigned)(255 * (r2 + 2 * radius2 - d2) / (4 * radius2));
            uint32_t back = back_at(top + y);
            uint32_t color = x < filled ? 0xF0F3F6u : mix(back, 0xFFFFFFu, 46);
            put(left + x, top + y, mix(back, color, cover));
        }
}

static void draw_all(void)
{
    for (uint32_t y = 0; y < screen.height; ++y)
    {
        uint32_t color = back_at(y);
        for (uint32_t x = 0; x < screen.width; ++x)
            put(x, y, color);
    }
    unsigned width, height;
    const unsigned char *cover = logo(&width, &height);
    uint32_t left = (screen.width - width) / 2, top = screen.height / 2 - height / 2;
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
            if (cover[y * width + x])
                put(left + x, top + y, mix(back_at(top + y), 0xFFFFFFu, cover[y * width + x]));
    draw_bar();
}

/* RESOLUTION=WxH of /GUI/SETUP.CFG, so the desktop starts in the same mode */
static void desktop_mode(uint32_t *width, uint32_t *height)
{
    static uint8_t data[4096];
    uint32_t size = 0;
    *width = DEFAULT_WIDTH;
    *height = DEFAULT_HEIGHT;
    if (fat32_read_file("/GUI/SETUP.CFG", data, sizeof(data), &size) != FAT32_OK)
        return;
    static const char key[] = "RESOLUTION=";
    for (uint32_t at = 0; at + sizeof(key) < size; ++at)
    {
        if (at && data[at - 1] != '\n')
            continue;
        uint32_t i = 0;
        while (key[i] && data[at + i] == (uint8_t)key[i])
            ++i;
        if (key[i])
            continue;
        uint32_t w = 0, h = 0, p = at + i;
        while (p < size && data[p] >= '0' && data[p] <= '9')
            w = w * 10 + (data[p++] - '0');
        if (p >= size || (data[p] != 'x' && data[p] != 'X'))
            return;
        ++p;
        while (p < size && data[p] >= '0' && data[p] <= '9')
            h = h * 10 + (data[p++] - '0');
        if (w >= 640 && w <= 1920 && h >= 480 && h <= 1200)
        {
            *width = w;
            *height = h;
        }
        return;
    }
}

void bootscreen_begin(void)
{
    if (text_mode || showing || !video_available())
        return;
    uint32_t width, height;
    desktop_mode(&width, &height);
    if (!video_mode_kernel(width, height, &screen) || (screen.bpp != 32 && screen.bpp != 24))
        return;
    scale = screen.height >= 1400 ? 2 : 1;
    showing = true;
    progress = 8;
    draw_all();
}

void bootscreen_step(unsigned percent)
{
    if (!showing || percent <= progress)
        return;
    progress = percent > 100 ? 100 : percent;
    draw_bar();
}

void bootscreen_program(void)
{
    if (showing && progress < 70)
        bootscreen_step(progress + 4);
}

bool bootscreen_showing(void)
{
    return showing;
}

void bootscreen_end(void)
{
    if (!showing)
        return;
    showing = false;
    video_close();
}

void bootscreen_handover(void)
{
    showing = false;
}

bool bootscreen_resume(const video_info_t *video)
{
    if (text_mode || !video || (video->bpp != 32 && video->bpp != 24))
        return false;
    screen = *video;
    scale = screen.height >= 1400 ? 2 : 1;
    showing = true;
    progress = 60;
    draw_all();
    return true;
}

unsigned bootscreen_progress(void)
{
    return progress;
}
