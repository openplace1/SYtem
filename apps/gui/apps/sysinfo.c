#include "lib/region.h"
#include "gui.h"

/* /GUI/Apps/SystemInfo.bin: version, processor, memory, disk and display. */

#define WIDTH 460
#define HEIGHT 304
#define ROWS 9
#define VALUE_CAPACITY 64

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "System info",
    .keys = "b1234hs",
    .colors = {0x30363Du, 0x79C0FFu, 0x58A6FFu, 0x388BFDu, 0x1F6FEBu, 0xC8E1FFu, 0x57606Au},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bb11111111111111111111111111bb ",
        " bb11111111111111111111111111bb ",
        " bb11hhhhhhhh1111111111111111bb ",
        " bb11hhhhhhhh1111111111111111bb ",
        " bb11111111111111111111111111bb ",
        " bb22222222222222222222222222bb ",
        " bb22222222222222222222222222bb ",
        " bb22222222222222222222222222bb ",
        " bb22222222222222222222222222bb ",
        " bb33333333333333333333333333bb ",
        " bb33333333333333333333333333bb ",
        " bb33333333333333333333333333bb ",
        " bb33333333333333333333333333bb ",
        " bb44444444444444444444444444bb ",
        " bb44444444444444444444444444bb ",
        " bb44444444444444444444444444bb ",
        " bb44444444444444444444444444bb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "             ssssss             ",
        "             ssssss             ",
        "             ssssss             ",
        "        bbbbbbbbbbbbbbbb        ",
        "       bbbbbbbbbbbbbbbbbb       ",
        "        bbbbbbbbbbbbbbbb        ",
        "                                ",
        "                                ",
    },
};

static const char *const labels[ROWS] = {"Version", "Processor", "Memory",    "Free RAM", "Processes",
                                         "Disk",    "Volume",    "Display", "Date"};
static char values[ROWS][VALUE_CAPACITY];

static char *append_mib(char *target, uint32_t sectors)
{
    target = text_append_number(target, sectors / 2048u);
    return text_append(target, " MiB");
}

static void collect(void)
{
    for (unsigned i = 0; i < ROWS; ++i)
        values[i][0] = '\0';
    text_copy(values[0], VERSION_TEXT, VALUE_CAPACITY);
    text_copy(values[1], "x86-64; programs run in Ring 3", VALUE_CAPACITY);
    /* RAM reaches 1 MiB plus the memory above it; the firmware keeps a little of the top. */
    uint32_t memory_kib = 1024u + app_api->memory_above_1mb_kib;
    if (app_api->has_memory_info)
        text_append(text_append_number(values[2], (memory_kib + 512u) / 1024u), " MiB");
    else
        text_copy(values[2], "Unknown", VALUE_CAPACITY);
    memory_info_t memory;
    app_api->memory_info(&memory);
    text_append(text_append_number(values[3], memory.free_kib / 1024u), " MiB");
    text_append_number(values[4], memory.processes);
    fat32_volume_info_t volume;
    if (app_api->volume_info(&volume))
    {
        const ata_device_t *device = app_api->get_device(volume.disk);
        if (device && device->present)
        {
            char *end = text_append(values[5], device->model[0] ? device->model : "ATA disk");
            append_mib(text_append(end, ", "), device->sectors);
        }
        char *end = text_append(values[6], "FAT32, disk ");
        end = text_append_number(end, volume.disk);
        end = text_append(end, ", partition ");
        end = text_append_number(end, volume.partition);
        append_mib(text_append(end, ", "), volume.total_sectors);
    }
    else
        text_copy(values[6], "Not mounted", VALUE_CAPACITY);
    gui_info_t info;
    app_api->gui_info(&info);
    char *end = text_append_number(values[7], info.width);
    end = text_append(end, " x ");
    end = text_append_number(end, info.height);
    text_append(end, ", 32-bit color");
    rtc_time_t time;
    if (region_now(&time))
    {
        end = text_append_number(values[8], time.year);
        *end++ = '-';
        end = text_append_two_digits(end, time.month);
        *end++ = '-';
        text_append_two_digits(end, time.day);
    }
}

static void paint(void)
{
    gfx_fill(0, 0, WIDTH, HEIGHT, COLOR_WINDOW);
    gfx_icon(22, 18, &app_info, false);
    /* the name large and the number after it, both from VERSION_TEXT ("SYtem 0.7") */
    char name[24];
    text_copy(name, VERSION_TEXT, sizeof(name));
    char *number = name;
    while (*number && *number != ' ')
        ++number;
    if (*number)
        *number++ = '\0';
    gfx_text_scaled(68, 16, name, 2, COLOR_TEXT);
    gfx_text(68 + gfx_text_width(name) * 2 + 10, 32, number, COLOR_MUTED);
    gfx_fill(20, 62, WIDTH - 40, 1, COLOR_LINE);
    for (int i = 0; i < ROWS; ++i)
    {
        gfx_text(22, 76 + i * 24, labels[i], COLOR_MUTED);
        gfx_text_fit(126, 76 + i * 24, values[i], WIDTH - 140, COLOR_TEXT);
    }
}

/* Free memory and the process count change, so they are read again every two seconds. */
static void tick(uint32_t now)
{
    (void)now;
    collect();
    gui_refresh_area(126, 76 + 3 * 24, WIDTH - 126, 2 * 24);
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == 27)
        gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = app_info.name,
                       .width = WIDTH,
                       .height = HEIGHT,
                       .flags = WINDOW_FIXED,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    collect();
    gui_run(&(gui_handlers_t){.paint = paint, .key = key, .tick = tick, .tick_ms = 2000});
    return 0;
}
