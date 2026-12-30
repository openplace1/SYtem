#include "lib/region.h"
#include "gui.h"
#include "gui_internal.h"
#include "console.h"
#include "disk/installer.h"

/* /GUI/Apps/Install.bin: the installer of the desktop. The live USB stick opens it when it
   starts; it takes the steps one at a time:
     Welcome   Install SYtem, or try it first
     Disk      the disks of the computer; the one the system runs from cannot be chosen
     Method    erase the disk, use its free space, or choose partitions (and the file system)
     Partitions (the third way) the table of the disk: new partitions, deletion, what each is for
     Ready     what will happen, with the disk's name; Install begins
     Copying   the steps and the bar while the system is copied
     Done      restart, or what went wrong
   The disk tools need the DISKS ticket (an administrator, or the live system). Nothing is
   written before Install on the Ready page. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Install SYtem",
    .keys = "bdga",
    .colors = {0x57606Au, 0xD0D7DEu, 0x3FB950u, 0x2F81F7u},
    .pixels =
        {
            "                                ", "                                ",
            "              aaaa              ", "              aaaa              ",
            "              aaaa              ", "              aaaa              ",
            "              aaaa              ", "              aaaa              ",
            "          aaaaaaaaaaaa          ", "           aaaaaaaaaa           ",
            "            aaaaaaaa            ", "             aaaaaa             ",
            "              aaaa              ", "               aa               ",
            "                                ", "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
            "   bddddddddddddddddddddddddb   ", "   bddddddddddddddddddddddddb   ",
            "   bddddddddddddddddddddddddb   ", "   bddddddddddddddddddddddddb   ",
            "   bddddddddddddddddddddddddb   ", "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
            "   bddddddddddddddddddddddddb   ", "   bddddddddddddddddddgggdddb   ",
            "   bddddddddddddddddddgggdddb   ", "   bddddddddddddddddddddddddb   ",
            "    bbbbbbbbbbbbbbbbbbbbbbbb    ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
        },
};

#define COLUMN 560
#define CARD_H 64
#define ROW_H 30
#define BUTTON_H 34
#define DISK_LIMIT 16

enum
{
    PAGE_WELCOME,
    PAGE_DISK,
    PAGE_METHOD,
    PAGE_PARTITIONS,
    PAGE_READY,
    PAGE_COPYING,
    PAGE_DONE
};

static int page;
static int hover = -1;
static int pressed = -1;

/* disks */
static unsigned disks[DISK_LIMIT];
static disk_info_t infos[DISK_LIMIT];
static unsigned disk_count;
static int chosen_disk = -1;

/* the way */
static install_plan_t plan = {.mode = INSTALL_WHOLE_DISK, .kind = MKFS_FAT32};
static uint32_t free_sectors;
static disk_table_t table; /* the third way: changed here, written by Install */
static bool table_changed;
static int chosen_row = -1;
static unsigned new_size = 3; /* index of sizes[] */
static const uint32_t sizes[] = {1, 64, 512, 0};
static const char *const size_names[] = {"1 MiB", "64 MiB", "512 MiB", "All free space"};
static unsigned new_kind = 0;
static const char *const kind_names[] = {"SYtem", "EFI system", "BIOS boot", "Data"};

/* copying */
static char step_text[96];
static unsigned percent;
static const char *failure;

/* Hit areas, made while painting */
#define AREA_LIMIT 48
typedef struct
{
    rect_t area;
    int id;
} spot_t;
static spot_t spots[AREA_LIMIT];
static unsigned spot_count;

enum
{
    ID_NEXT = 1000,
    ID_BACK,
    ID_TRY,
    ID_RESTART,
    ID_CLOSE,
    ID_DISK = 2000,
    ID_METHOD = 3000,
    ID_FS = 3100,
    ID_ROW = 4000,
    ID_NEW = 5000,
    ID_DELETE,
    ID_KIND = 5100,
    ID_SIZE = 5200,
    ID_USE_SYSTEM = 5300
};

static void spot(int x, int y, int w, int h, int id)
{
    if (spot_count < AREA_LIMIT)
        spots[spot_count++] = (spot_t){{x, y, w, h}, id};
}

static int spot_at(int x, int y)
{
    for (unsigned i = spot_count; i-- > 0;)
        if (rect_contains(&spots[i].area, x, y))
            return spots[i].id;
    return -1;
}

/* Drawing helpers */

static int column_x(void)
{
    int width = gui_width() < COLUMN + 48 ? gui_width() - 48 : COLUMN;
    return (gui_width() - width) / 2;
}

static int column_w(void)
{
    return gui_width() < COLUMN + 48 ? gui_width() - 48 : COLUMN;
}

static void heading(int y, const char *title, const char *line)
{
    int x = column_x();
    gfx_text_scaled(x, y, tr(title), 2, COLOR_TEXT);
    if (line)
        gfx_text_wrap(x, y + 2 * FONT_HEIGHT + 10, tr(line), column_w(), 18, COLOR_MUTED);
}

static void pill_button(int x, int y, int w, const char *text, int id, bool primary, bool enabled)
{
    text = tr(text);
    bool lit = enabled && hover == id;
    bool down = enabled && pressed == id;
    uint32_t back = primary ? (enabled ? COLOR_ACCENT : COLOR_LINE) : theme->field;
    if (lit)
        back = primary ? theme->accent_hover : theme->button;
    int inset = down ? 1 : 0;
    gfx_soft_round(x + inset, y + inset, w - 2 * inset, BUTTON_H - 2 * inset, BUTTON_H / 2, back, 255);
    if (!primary)
        gfx_soft_edge(x + inset, y + inset, w - 2 * inset, BUTTON_H - 2 * inset, BUTTON_H / 2, COLOR_LINE, 255);
    int previous = gfx_font(GFX_FONT_BOLD);
    int tw = gfx_text_width(text);
    gfx_text(x + (w - tw) / 2, y + (BUTTON_H - FONT_HEIGHT) / 2, text,
             primary ? (enabled ? COLOR_ON_ACCENT : COLOR_MUTED) : (enabled ? COLOR_TEXT : COLOR_MUTED));
    gfx_font(previous);
    if (enabled)
        spot(x, y, w, BUTTON_H, id);
}

/* The buttons at the bottom right of the column: Back and the main one */
static void bottom_buttons(const char *main, bool enabled, bool back)
{
    int y = gui_height() - BUTTON_H - 28;
    int right = column_x() + column_w();
    pill_button(right - 130, y, 130, main, ID_NEXT, true, enabled);
    if (back)
        pill_button(right - 130 - 12 - 110, y, 110, "Back", ID_BACK, false, true);
}

/* A choice on a card: a title, a line below it, a ring that fills when chosen */
static void card(int y, int id, const char *title, const char *line, bool chosen, bool enabled)
{
    title = tr(title);
    line = tr(line);
    int x = column_x(), w = column_w();
    bool lit = enabled && hover == id;
    gfx_soft_round(x, y, w, CARD_H, 14, lit ? theme->button : theme->field, 255);
    gfx_soft_edge(x, y, w, CARD_H, 14, chosen ? COLOR_ACCENT : COLOR_LINE, 255);
    if (chosen)
        gfx_soft_edge(x + 1, y + 1, w - 2, CARD_H - 2, 13, COLOR_ACCENT, 255);
    int cx = x + 26, cy = y + CARD_H / 2;
    gfx_soft_round(cx - 9, cy - 9, 18, 18, 9, chosen ? COLOR_ACCENT : COLOR_LINE, 255);
    gfx_soft_round(cx - 7, cy - 7, 14, 14, 7, chosen ? COLOR_ACCENT : theme->field, 255);
    if (chosen)
        gfx_soft_round(cx - 3, cy - 3, 6, 6, 3, COLOR_ON_ACCENT, 255);
    int previous = gfx_font(GFX_FONT_BOLD);
    gfx_text_fit(x + 50, y + 13, title, w - 64, enabled ? COLOR_TEXT : COLOR_MUTED);
    gfx_font(previous);
    gfx_text_fit(x + 50, y + 33, line, w - 64, COLOR_MUTED);
    if (enabled)
        spot(x, y, w, CARD_H, id);
}

/* Segments of one pill, as the tabs */
static int segments(int x, int y, const char *const *names, unsigned count, unsigned chosen, int id)
{
    int widths[8], total = 8;
    for (unsigned i = 0; i < count && i < 8; ++i)
        total += (widths[i] = gfx_text_width(tr(names[i])) + 28);
    gfx_soft_round(x, y, total, 30, 15, theme->field, 255);
    gfx_soft_edge(x, y, total, 30, 15, COLOR_LINE, 255);
    int at = x + 4;
    for (unsigned i = 0; i < count && i < 8; ++i)
    {
        if (i == chosen)
            gfx_soft_round(at, y + 3, widths[i], 24, 12, COLOR_ACCENT, 255);
        else if (hover == id + (int)i)
            gfx_soft_round(at, y + 3, widths[i], 24, 12, theme->button, 255);
        gfx_text(at + 14, y + 7, tr(names[i]), i == chosen ? COLOR_ON_ACCENT : COLOR_TEXT);
        spot(at, y + 3, widths[i], 24, id + (int)i);
        at += widths[i];
    }
    return total;
}

/* Adds more at the end of text */
static void add(char *text, const char *more)
{
    (void)text_append(text + text_length(text), more);
}

/* Adds the size at the end of out: "512 MiB", "3.5 GiB", "120 GiB" */
static void size_text(char *out, uint32_t sectors)
{
    uint32_t mib = sectors / 2048u;
    out += text_length(out);
    if (mib >= 10240)
        (void)text_append(text_append_number(out, mib / 1024), " GiB");
    else if (mib >= 1024)
    {
        char *end = text_append_number(out, mib / 1024);
        end = text_append(end, ".");
        (void)text_append(text_append_number(end, (mib % 1024) * 10 / 1024), " GiB");
    }
    else
        (void)text_append(text_append_number(out, mib), " MiB");
}

static void disk_name(char *out, unsigned index)
{
    out[0] = '\0';
    add(out, infos[index].model[0] ? infos[index].model : "Disk");
    add(out, " (");
    size_text(out, infos[index].sectors);
    add(out, ")");
}

/* The dots of the steps, under the top row */
static void step_dots(void)
{
    static const int steps[] = {PAGE_WELCOME, PAGE_DISK, PAGE_METHOD, PAGE_READY, PAGE_COPYING, PAGE_DONE};
    int shown = page == PAGE_PARTITIONS ? PAGE_METHOD : page;
    int x = gui_width() / 2 - 6 * 14 / 2;
    for (int i = 0; i < 6; ++i)
    {
        bool now = steps[i] == shown;
        int w = now ? 22 : 8;
        gfx_soft_round(x, GUI_TOP_ROW + 10, w, 8, 4, now ? COLOR_ACCENT : COLOR_LINE, 255);
        x += w + 6;
    }
}

/* Pages */

static void paint_welcome(int top)
{
    heading(top, "Install SYtem",
            "SYtem runs from this USB stick now, in memory: nothing on the computer changes while you "
            "try it. The installer puts it on a disk of this computer, which then starts with it.");
    int y = gui_height() - BUTTON_H - 28;
    int right = column_x() + column_w();
    pill_button(right - 130, y, 130, "Install", ID_NEXT, true, !install_check_source());
    pill_button(right - 130 - 12 - 130, y, 130, "Try SYtem", ID_TRY, false, true);
    if (install_check_source())
        gfx_text_wrap(column_x(), top + 140, tr(install_check_source()), column_w(), 18, COLOR_ERROR);
}

static bool disk_usable(unsigned i)
{
    return !infos[i].boot && infos[i].sectors >= INSTALL_MIN_SECTORS + INSTALL_ESP_SECTORS &&
           infos[i].kind != DISK_KIND_RAM;
}

static bool free_usable(void)
{
    return free_sectors >= INSTALL_BIOS_SECTORS + INSTALL_ESP_SECTORS + INSTALL_MIN_SECTORS;
}

static void paint_disk(int top)
{
    heading(top, "Choose a disk", "SYtem goes on the disk you choose here.");
    int y = top + 100;
    for (unsigned i = 0; i < disk_count; ++i)
    {
        char title[80], line[80] = "";
        disk_name(title, i);
        bool usable = disk_usable(i);
        static const char *const kinds[] = {"Disk", "IDE disk", "SATA disk", "Memory", "NVMe disk", "USB disk"};
        add(line, tr(kinds[infos[i].kind < 6 ? infos[i].kind : 0]));
        if (infos[i].boot)
            add(line, tr(", the system runs from it"));
        else if (infos[i].sectors < INSTALL_MIN_SECTORS + INSTALL_ESP_SECTORS)
            add(line, tr(", too small"));
        else
            add(line, infos[i].gpt ? ", GPT" : ", no GPT");
        card(y, ID_DISK + (int)i, title, line, chosen_disk == (int)i, usable);
        y += CARD_H + 10;
    }
    if (!disk_count)
        gfx_text(column_x(), y, tr("No disk was found."), COLOR_MUTED);
    bottom_buttons("Continue", chosen_disk >= 0, true);
}

static void paint_method(int top)
{
    char name[80];
    disk_name(name, (unsigned)chosen_disk);
    heading(top, "How to install", name);
    int y = top + 100;
    card(y, ID_METHOD + INSTALL_WHOLE_DISK, "Erase the disk and install",
         "Everything on the disk is lost. Recommended for a new or spare disk.", plan.mode == INSTALL_WHOLE_DISK,
         true);
    y += CARD_H + 10;
    char free_line[128] = "";
    add(free_line, tr("Keeps what is on the disk; "));
    if (free_usable())
    {
        size_text(free_line, free_sectors);
        add(free_line, tr(" are free."));
    }
    else
        add(free_line, tr(infos[chosen_disk].gpt ? "not enough free space." : "needs a GPT disk."));
    card(y, ID_METHOD + INSTALL_FREE_SPACE, "Install in the free space", free_line, plan.mode == INSTALL_FREE_SPACE,
         free_usable());
    y += CARD_H + 10;
    card(y, ID_METHOD + INSTALL_PARTITIONS, "Choose partitions",
         "Make, delete and pick partitions yourself (advanced).", plan.mode == INSTALL_PARTITIONS, true);
    y += CARD_H + 22;
    gfx_text(column_x(), y + 7, tr("File system"), COLOR_TEXT);
    static const char *const systems[] = {"FAT32", "exFAT", "ext4"};
    unsigned kind = plan.kind == MKFS_EXFAT ? 1 : plan.kind == MKFS_EXT4 ? 2 : 0;
    segments(column_x() + 110, y, systems, 3, kind, ID_FS);
    bottom_buttons("Continue", true, true);
}

static const char *part_use(const disk_part_t *part)
{
    if (part->number == plan.system)
        return "SYtem";
    if (part->kind == PART_EFI)
        return "EFI system";
    if (part->kind == PART_BIOS_BOOT)
        return "BIOS boot";
    return "";
}

/* The roles follow the kinds: the first EFI and BIOS boot partitions; the system is chosen */
static void assign_roles(void)
{
    plan.esp = plan.bios = 0;
    bool system_found = false;
    for (unsigned i = 0; i < table.count; ++i)
    {
        const disk_part_t *part = &table.parts[i];
        if (part->kind == PART_EFI && !plan.esp)
            plan.esp = part->number;
        if (part->kind == PART_BIOS_BOOT && !plan.bios)
            plan.bios = part->number;
        if (part->number == plan.system && part->kind != PART_EFI && part->kind != PART_BIOS_BOOT)
            system_found = true;
    }
    if (!system_found)
        plan.system = 0;
}

static void paint_partitions(int top)
{
    const char *missing = !plan.system ? "Choose the partition for SYtem, then Continue."
                          : !plan.esp  ? "An EFI system partition is needed (64 MiB at least)."
                                       : 0;
    heading(top, "Partitions", missing ? missing : "Changes are written to the disk only when you install.");
    /* from the bottom: the buttons, the size and the kind of a new partition, the table above */
    int x = column_x(), w = column_w();
    int buttons_y = gui_height() - BUTTON_H - 28;
    int size_y = buttons_y - 46, kind_y = size_y - 38;
    int table_y = top + 70, table_h = kind_y - 14 - table_y;
    if (table_h < ROW_H * 3)
        table_h = ROW_H * 3;
    gfx_soft_round(x, table_y, w, table_h, 14, theme->field, 255);
    gfx_soft_edge(x, table_y, w, table_h, 14, COLOR_LINE, 255);
    gfx_text(x + 16, table_y + 8, tr("#"), COLOR_MUTED);
    gfx_text(x + 48, table_y + 8, tr("Kind"), COLOR_MUTED);
    gfx_text(x + 220, table_y + 8, tr("Size"), COLOR_MUTED);
    gfx_text(x + 330, table_y + 8, tr("Use"), COLOR_MUTED);
    char free_text[64] = "";
    add(free_text, tr("Free:"));
    add(free_text, " ");
    size_text(free_text, install_free_space(&table));
    gfx_text(x + w - 16 - gfx_text_width(free_text), table_y + 8, free_text, COLOR_MUTED);
    int row_y = table_y + 6 + ROW_H;
    unsigned rows = (unsigned)((table_y + table_h - 6 - row_y) / ROW_H);
    for (unsigned i = 0; i < table.count && i < rows; ++i)
    {
        const disk_part_t *part = &table.parts[i];
        bool chosen = chosen_row == (int)i;
        if (chosen || hover == ID_ROW + (int)i)
            gfx_soft_round(x + 6, row_y, w - 12, ROW_H - 4, (ROW_H - 4) / 2, chosen ? COLOR_ACCENT : theme->button, 255);
        uint32_t color = chosen ? COLOR_ON_ACCENT : COLOR_TEXT;
        char number[8] = "";
        (void)text_append_number(number, part->number);
        gfx_text(x + 16, row_y + 5, number, color);
        gfx_text(x + 48, row_y + 5, tr(disk_kind_name(part->kind)), color);
        char size[24] = "";
        size_text(size, part->sectors);
        gfx_text(x + 220, row_y + 5, size, color);
        gfx_text(x + 330, row_y + 5, tr(part_use(part)), color);
        spot(x + 6, row_y, w - 12, ROW_H - 4, ID_ROW + (int)i);
        row_y += ROW_H;
    }
    if (!table.count)
        gfx_text(x + 48, row_y + 5, tr("No partitions: make them below."), COLOR_MUTED);
    /* a new partition: its kind, its size and the button */
    segments(x, kind_y, kind_names, 4, new_kind, ID_KIND);
    segments(x, size_y, size_names, 4, new_size, ID_SIZE);
    pill_button(x + w - 110, kind_y - 2, 110, "New", ID_NEW, false, install_free_space(&table) >= 2048);
    bool can_use = chosen_row >= 0 && table.parts[chosen_row].kind != PART_EFI &&
                   table.parts[chosen_row].kind != PART_BIOS_BOOT;
    pill_button(x, buttons_y, 90, "Delete", ID_DELETE, false, chosen_row >= 0);
    pill_button(x + 98, buttons_y, 150, "Use for SYtem", ID_USE_SYSTEM, false, can_use);
    bottom_buttons("Continue", !missing, true);
}

static void paint_ready(int top)
{
    char name[80];
    disk_name(name, (unsigned)chosen_disk);
    heading(top, "Ready to install", 0);
    int x = column_x(), y = top + 60;
    gfx_text(x, y, tr("Disk:"), COLOR_MUTED);
    gfx_text(x + 110, y, name, COLOR_TEXT);
    y += 24;
    gfx_text(x, y, tr("Way:"), COLOR_MUTED);
    gfx_text(x + 110, y,
             tr(plan.mode == INSTALL_WHOLE_DISK   ? "Erase the disk and install"
                : plan.mode == INSTALL_FREE_SPACE ? "New partitions in the free space"
                                                  : "The partitions you chose"),
             COLOR_TEXT);
    y += 24;
    gfx_text(x, y, tr("File system:"), COLOR_MUTED);
    gfx_text(x + 110, y, plan.kind == MKFS_EXFAT ? "exFAT" : plan.kind == MKFS_EXT4 ? "ext4" : "FAT32", COLOR_TEXT);
    y += 40;
    const char *warning = plan.mode == INSTALL_WHOLE_DISK
                              ? "Every partition and file on this disk will be erased. This cannot be undone."
                          : plan.mode == INSTALL_FREE_SPACE
                              ? "The other partitions stay. A computer that starts with BIOS starts SYtem from "
                                "now on; the other system starts from the firmware's boot menu."
                          : plan.bios
                              ? "The SYtem partition is formatted; its files are lost. The new partition table is "
                                "written first."
                              : "The SYtem partition is formatted; its files are lost. Without a BIOS boot partition "
                                "the disk starts only on UEFI computers.";
    gfx_soft_round(x, y, column_w(), 64, 14, plan.mode == INSTALL_FREE_SPACE ? theme->field : COLOR_ERROR,
                   plan.mode == INSTALL_FREE_SPACE ? 255 : 28);
    gfx_text_wrap(x + 16, y + 12, tr(warning), column_w() - 32, 18,
                  plan.mode == INSTALL_FREE_SPACE ? COLOR_TEXT : COLOR_ERROR);
    bottom_buttons("Install", true, true);
}

static void paint_copying(int top)
{
    heading(top, "Installing", "This takes a few minutes. Do not turn the computer off.");
    int x = column_x(), w = column_w(), y = gui_height() / 2;
    gfx_text_fit(x, y - 28, tr(step_text), w, COLOR_TEXT);
    gfx_soft_round(x, y, w, 8, 4, COLOR_LINE, 255);
    gfx_soft_round(x, y, (w * (int)percent / 100 > 8 ? w * (int)percent / 100 : 8), 8, 4, COLOR_ACCENT, 255);
    char text[8] = "";
    (void)text_append(text_append_number(text, percent), "%");
    gfx_text(x + w - gfx_text_width(text), y + 16, text, COLOR_MUTED);
}

static void paint_done(int top)
{
    if (failure)
    {
        heading(top, "The installation failed", failure);
        int y = gui_height() - BUTTON_H - 28;
        pill_button(column_x() + column_w() - 130, y, 130, "Close", ID_CLOSE, true, true);
        return;
    }
    heading(top, "SYtem is installed",
            "Remove the USB stick and restart. The first start asks for your account, your language and "
            "your wallpaper.");
    int cx = gui_width() / 2, cy = top + 170;
    gfx_soft_round(cx - 36, cy - 36, 72, 72, 36, 0x2EA043u, 255);
    gfx_soft_line((cx - 15) * 16, (cy + 1) * 16, (cx - 4) * 16, (cy + 11) * 16, 56, 0xFFFFFFu, 255);
    gfx_soft_line((cx - 4) * 16, (cy + 11) * 16, (cx + 17) * 16, (cy - 12) * 16, 56, 0xFFFFFFu, 255);
    int y = gui_height() - BUTTON_H - 28;
    int right = column_x() + column_w();
    pill_button(right - 130, y, 130, "Restart", ID_RESTART, true, true);
    pill_button(right - 130 - 12 - 110, y, 110, "Close", ID_CLOSE, false, true);
}

static void paint(void)
{
    spot_count = 0;
    gfx_fill(0, 0, gui_width(), gui_height(), COLOR_WINDOW);
    step_dots();
    int top = GUI_TOP_ROW + 48;
    switch (page)
    {
    case PAGE_WELCOME:
        paint_welcome(top);
        break;
    case PAGE_DISK:
        paint_disk(top);
        break;
    case PAGE_METHOD:
        paint_method(top);
        break;
    case PAGE_PARTITIONS:
        paint_partitions(top);
        break;
    case PAGE_READY:
        paint_ready(top);
        break;
    case PAGE_COPYING:
        paint_copying(top);
        break;
    default:
        paint_done(top);
        break;
    }
}

/* Actions */

static void find_disks(void)
{
    disk_count = 0;
    for (unsigned disk = 0; disk < 16 && disk_count < DISK_LIMIT; ++disk)
        if (sys_disk_info(disk, &infos[disk_count]) && infos[disk_count].present && infos[disk_count].sectors)
            disks[disk_count++] = disk;
}

/* The copy keeps the window answering: each report paints the bar and hears the compositor */
static void progress(const char *step, unsigned value)
{
    text_copy(step_text, step, sizeof(step_text));
    percent = value;
    gui_refresh();
    gui_paint_main();
    static uint8_t message[MSG_SIZE_LIMIT];
    uint32_t sender = 0;
    int32_t size;
    while ((size = app_api->msg_receive(message, sizeof(message), &sender, 0)) > 0)
        gui_background(message, (uint32_t)size, sender);
}

static void install(void)
{
    page = PAGE_COPYING;
    progress("Starting", 0);
    plan.disk = disks[chosen_disk];
    if (plan.mode == INSTALL_PARTITIONS && table_changed)
    {
        progress("Writing the partition table", 1);
        const char *problem = install_prepare(plan.disk);
        if (problem || !disk_write_table(&table))
            failure = problem ? problem : "the partition table cannot be written";
    }
    if (!failure)
        failure = install_run(&plan, progress);
    page = PAGE_DONE;
    /* the log of the console (and of the serial port) keeps the result */
    console_print("Installer: ");
    if (failure)
    {
        console_print("the installation failed: ");
        console_print(failure);
    }
    else
    {
        console_print("SYtem is installed on disk ");
        console_print_u32(plan.disk);
        console_print(".");
    }
    console_print("\n");
    gui_refresh();
}

static void go(int to)
{
    page = to;
    hover = -1;
    gui_refresh();
}

static void next(void)
{
    switch (page)
    {
    case PAGE_WELCOME:
        find_disks();
        /* one disk that can take the system is chosen already */
        for (unsigned i = 0, usable = 0; i < disk_count; ++i)
            if (disk_usable(i))
                chosen_disk = usable++ ? -1 : (int)i;
        go(PAGE_DISK);
        break;
    case PAGE_DISK:
        if (chosen_disk < 0)
            return;
        free_sectors = 0;
        if (disk_read_table(disks[chosen_disk], &table))
            free_sectors = install_free_space(&table);
        else
            disk_new_table(&table, disks[chosen_disk], infos[chosen_disk].sectors, true);
        table_changed = false;
        chosen_row = -1;
        plan.system = 0;
        assign_roles();
        if (plan.mode == INSTALL_FREE_SPACE && !free_usable())
            plan.mode = INSTALL_WHOLE_DISK;
        go(PAGE_METHOD);
        break;
    case PAGE_METHOD:
        if (plan.mode == INSTALL_PARTITIONS)
        {
            if (!table.gpt)
            {
                disk_new_table(&table, disks[chosen_disk], infos[chosen_disk].sectors, true);
                table_changed = true;
            }
            go(PAGE_PARTITIONS);
        }
        else
            go(PAGE_READY);
        break;
    case PAGE_PARTITIONS:
        if (plan.system && plan.esp)
            go(PAGE_READY);
        break;
    case PAGE_READY:
        install();
        break;
    default:
        break;
    }
}

static void back(void)
{
    if (page == PAGE_READY && plan.mode == INSTALL_PARTITIONS)
        go(PAGE_PARTITIONS);
    else if (page == PAGE_PARTITIONS)
        go(PAGE_METHOD);
    else if (page > PAGE_WELCOME && page <= PAGE_READY)
        go(page == PAGE_READY ? PAGE_METHOD : page - 1);
}

static void new_partition(void)
{
    static const uint8_t kinds[] = {0, PART_EFI, PART_BIOS_BOOT, PART_DATA};
    uint8_t kind = kinds[new_kind];
    if (!kind)
        kind = plan.kind == MKFS_EXT4 ? PART_LINUX : plan.kind == MKFS_EXFAT ? PART_EXFAT : PART_FAT32;
    uint32_t sectors = sizes[new_size] * 2048u;
    disk_part_t added;
    if (!disk_add_partition(&table, sectors, kind, &added))
        return;
    table_changed = true;
    if (new_kind == 0)
        plan.system = added.number;
    assign_roles();
    gui_refresh();
}

static void act(int id)
{
    if (id == ID_NEXT)
        next();
    else if (id == ID_BACK)
        back();
    else if (id == ID_TRY || id == ID_CLOSE)
        gui_quit();
    else if (id == ID_RESTART)
        app_api->reboot();
    else if (id >= ID_DISK && id < ID_DISK + DISK_LIMIT)
    {
        chosen_disk = id - ID_DISK;
        gui_refresh();
    }
    else if (id >= ID_METHOD && id <= ID_METHOD + INSTALL_PARTITIONS)
    {
        plan.mode = id - ID_METHOD;
        gui_refresh();
    }
    else if (id >= ID_FS && id < ID_FS + 3)
    {
        static const int kinds[] = {MKFS_FAT32, MKFS_EXFAT, MKFS_EXT4};
        plan.kind = kinds[id - ID_FS];
        gui_refresh();
    }
    else if (id >= ID_ROW && id < ID_ROW + 128)
    {
        chosen_row = id - ID_ROW;
        gui_refresh();
    }
    else if (id >= ID_KIND && id < ID_KIND + 4)
    {
        new_kind = (unsigned)(id - ID_KIND);
        gui_refresh();
    }
    else if (id >= ID_SIZE && id < ID_SIZE + 4)
    {
        new_size = (unsigned)(id - ID_SIZE);
        gui_refresh();
    }
    else if (id == ID_NEW)
        new_partition();
    else if (id == ID_DELETE && chosen_row >= 0)
    {
        if (disk_remove_partition(&table, table.parts[chosen_row].number))
            table_changed = true;
        chosen_row = -1;
        assign_roles();
        gui_refresh();
    }
    else if (id == ID_USE_SYSTEM && chosen_row >= 0)
    {
        plan.system = table.parts[chosen_row].number;
        assign_roles();
        gui_refresh();
    }
}

static void press(int x, int y, bool twice)
{
    (void)twice;
    pressed = spot_at(x, y);
    gui_refresh();
}

static void release(int x, int y)
{
    int id = spot_at(x, y);
    bool same = id == pressed;
    pressed = -1;
    if (same && id >= 0)
        act(id);
    else
        gui_refresh();
}

static void move(int x, int y)
{
    int id = spot_at(x, y);
    if (id != hover)
    {
        hover = id;
        gui_refresh();
    }
}

static void leave(void)
{
    move(-1, -1);
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (page == PAGE_COPYING)
        return;
    if (key == '\n')
        act(page == PAGE_DONE ? (failure ? ID_CLOSE : ID_RESTART) : ID_NEXT);
    else if (key == 27)
        back();
    else if ((key == KEY_UP || key == KEY_DOWN) && page == PAGE_DISK && disk_count)
    {
        /* the next usable disk up or down, around the list */
        int step = key == KEY_DOWN ? 1 : -1, at = chosen_disk;
        for (unsigned tries = 0; tries < disk_count; ++tries)
        {
            at = at < 0 ? (step > 0 ? 0 : (int)disk_count - 1) : (at + step + (int)disk_count) % (int)disk_count;
            if (disk_usable((unsigned)at))
            {
                chosen_disk = at;
                break;
            }
        }
        gui_refresh();
    }
    else if ((key == KEY_UP || key == KEY_DOWN) && page == PAGE_METHOD)
    {
        int step = key == KEY_DOWN ? 1 : -1;
        int mode = (plan.mode + step + 3) % 3;
        if (mode == INSTALL_FREE_SPACE && !free_usable())
            mode = (mode + step + 3) % 3;
        plan.mode = mode;
        gui_refresh();
    }
}

static void close_window(void)
{
    if (page != PAGE_COPYING)
        gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    gui_spec_t spec = {.title = "Install SYtem",
                       .width = 720,
                       .height = 540,
                       .min_width = 520,
                       .min_height = 480,
                       .role = WINDOW_NORMAL,
                       .flags = WINDOW_FULL | WINDOW_MAXIMIZED,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    gui_set_center(0);
    gui_run(&(gui_handlers_t){.paint = paint,
                              .press = press,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .key = key,
                              .close = close_window});
    return 0;
}
