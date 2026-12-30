#include "ui.h"
#include "disk/disk.h"

/* /GUI/Apps/Disks.bin: disks, their partitions and volumes. Makes partition tables and
   partitions, formats (FAT12/16/32, exFAT, ext4), checks and repairs, mounts and unmounts.
   It shares apps/disk/disk.c with fdisk, format and fsck; the kernel gives the DISKS ticket to
   this file only, and it changes a disk only after the user confirms. The system disk's
   table and the system volume cannot be changed. */

#define BOTTOM_ROW (-(UI_STATUS_HEIGHT + 8 + UI_ROW))
#define MAX_ROWS 96

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Disks",
    .keys = "bdgl",
    .colors = {0x57606Au, 0xD0D7DEu, 0x3FB950u, 0x8C959Fu},
    .pixels =
        {
            "                                ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
            "    bbbbbbbbbbbbbbbbbbbbbbbb    ", "   bddddddddddddddddddddddddb   ",
            "   bddddddddddddddddddddddddb   ", "   bdddddddddllllllldddddddddb  ",
            "   bdddddddllldddddllldddddddb  ", "   bddddddlldddddddddllddddddb  ",
            "   bdddddlldddddbddddddlldddddb ", "   bdddddldddddbbbdddddldddddb  ",
            "   bdddddlldddddbddddddlldddddb ", "   bddddddlldddddddddllddddddb  ",
            "   bdddddddllldddddllldddddddb  ", "   bdddddddddllllllldddddddddb  ",
            "   bddddddddddddddddddddddddb   ", "   bddddddddddddddddddddddddb   ",
            "   bdddddddddddddddddddgggddb   ", "   bddddddddddddddddddddddddb   ",
            "    bbbbbbbbbbbbbbbbbbbbbbbb    ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
        },
};

typedef struct
{
    unsigned disk;
    int part;           /* index into the table's parts, -1 for the disk itself */
    char letter;        /* volume letter, '/' for the system volume, 0 when none */
    fs_volume_t volume; /* when letter */
} row_t;

#define DISK_SLOTS 16
static disk_table_t tables[DISK_SLOTS];
static bool present[DISK_SLOTS];
static row_t rows[MAX_ROWS];
static int row_count;

static ui_widget_t widgets[16];
static ui_widget_t *list;
static ui_widget_t *table_button, *add_button, *delete_button, *format_button, *check_button, *mount_button;
static char status_text[160];
static ui_widget_t *status;

static void set_status(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    ui_refresh(status);
}

static const row_t *chosen(void)
{
    return list->value >= 0 && list->value < row_count ? &rows[list->value] : 0;
}

static bool system_disk(unsigned disk)
{
    fs_volume_t v;
    for (unsigned i = 0; vfs_volume(i, &v); ++i)
        if (v.letter == '/' && v.disk == disk)
            return true;
    return false;
}

static bool disk_mounted(unsigned disk)
{
    fs_volume_t v;
    for (unsigned i = 0; vfs_volume(i, &v); ++i)
        if (v.disk == disk)
            return true;
    return false;
}

static void update_controls(void)
{
    const row_t *r = chosen();
    bool partition = r && r->part >= 0;
    bool whole = r && r->part < 0;
    bool system = r && r->letter == '/';
    ui_enable(table_button, whole && !disk_mounted(r->disk));
    ui_enable(add_button, whole && tables[r->disk].table);
    ui_enable(delete_button, partition && !r->letter);
    ui_enable(format_button, (partition || (whole && !tables[r->disk].table)) && !system);
    ui_enable(check_button, r && r->letter != '/' && (partition || !tables[r->disk].table));
    ui_enable(mount_button, r && !system && (partition || !tables[r->disk].table));
    ui_set_text(mount_button, r && r->letter ? "Unmount" : "Mount");
}

static void refresh(void)
{
    int keep = list->value;
    row_count = 0;
    for (unsigned d = 0; d < DISK_SLOTS && row_count < MAX_ROWS; ++d)
    {
        disk_info_t info;
        present[d] = sys_disk_info(d, &info) && info.sectors && disk_read_table(d, &tables[d]);
        if (!present[d])
            continue;
        row_t *r = &rows[row_count++];
        *r = (row_t){.disk = d, .part = -1};
        if (!tables[d].table)
            r->letter = disk_volume_letter(d, 0, &r->volume);
        for (unsigned p = 0; p < tables[d].count && row_count < MAX_ROWS; ++p)
        {
            row_t *q = &rows[row_count++];
            *q = (row_t){.disk = d, .part = (int)p};
            q->letter = disk_volume_letter(d, tables[d].parts[p].number, &q->volume);
        }
    }
    ui_set_items(list, 0, row_count);
    if (keep >= row_count)
        keep = row_count - 1;
    ui_set_value(list, keep < 0 && row_count ? 0 : keep);
    update_controls();
}

static char *append_size(char *out, uint32_t sectors)
{
    uint32_t mib = sectors / 2048u;
    if (mib >= 10240)
        return text_append(text_append_number(out, mib / 1024), " GiB");
    return text_append(text_append_number(out, mib), " MiB");
}

static char *append_volume(char *out, const row_t *r)
{
    if (!r->letter)
        return out;
    out = text_append(out, fs_type_name(r->volume.type));
    out = text_append(out, r->letter == '/' ? ", system volume /" : ", /");
    if (r->letter != '/')
        *out++ = r->letter, *out = '\0';
    if (r->volume.label[0])
        out = text_append(text_append(text_append(out, " \""), r->volume.label), "\"");
    out = text_append(out, ", free ");
    out = append_size(out, r->volume.free_kib * 2u);
    if (r->volume.read_only)
        out = text_append(out, ", read-only");
    return out;
}

static void draw_row(ui_widget_t *widget, int index, const rect_t *area, uint32_t color)
{
    (void)widget;
    const row_t *r = &rows[index];
    int y = area->y + (area->h - FONT_HEIGHT) / 2;
    char text[200];
    char *out = text;
    if (r->part < 0)
    {
        disk_info_t info;
        out = text_append_number(text_append(out, "Disk "), r->disk);
        if (sys_disk_info(r->disk, &info))
            out = text_append(text_append(out, "  "), info.model);
        out = append_size(text_append(out, "  "), tables[r->disk].sectors);
        out = text_append(out, tables[r->disk].gpt ? "  GPT" : tables[r->disk].table ? "  MBR" : "  no partition table");
        if (r->letter)
            append_volume(text_append(out, "  "), r);
        gfx_text_fit(area->x + 8, y, text, area->w - 16, color);
        return;
    }
    const disk_part_t *p = &tables[r->disk].parts[r->part];
    out = text_append_number(text_append(out, "    "), p->number);
    out = text_append(text_append(out, "  "), disk_kind_name(p->kind));
    out = append_size(text_append(out, "  "), p->sectors);
    if (r->letter)
        append_volume(text_append(out, "  "), r);
    gfx_text_fit(area->x + 8, y, text, area->w - 16, r->letter ? color : theme->muted);
}

static const char *row_text(ui_widget_t *widget, int index)
{
    (void)widget;
    static char text[16];
    text_append_number(text_append(text, "Disk "), rows[index].disk);
    return text;
}

static void row_chosen(ui_widget_t *widget)
{
    (void)widget;
    update_controls();
}

/* Where a row's file system lies */
static void place_of(const row_t *r, unsigned *partition, uint32_t *start, uint32_t *sectors)
{
    if (r->part < 0)
    {
        *partition = 0;
        *start = 0;
        *sectors = tables[r->disk].sectors;
        return;
    }
    const disk_part_t *p = &tables[r->disk].parts[r->part];
    *partition = p->number;
    *start = p->start;
    *sectors = p->sectors;
}

static void new_table(ui_widget_t *widget)
{
    const row_t *r = chosen();
    if (!r || system_disk(r->disk) || disk_mounted(r->disk))
        return;
    static const gui_menu_item_t kinds[] = {{"GPT (UEFI, large disks)", 0}, {"MBR (older computers)", 0}};
    int kind = gui_menu(widget->area.x, widget->area.y + widget->area.h, kinds, 2);
    if (kind < 0)
        return;
    char text[96];
    text_append(text_append_number(text_append(text, "Erase every partition of disk "), r->disk), "?");
    if (!gui_confirm("New partition table", text))
        return;
    disk_table_t *t = &tables[r->disk];
    disk_new_table(t, r->disk, t->sectors, kind == 0);
    set_status(disk_write_table(t) ? "A new partition table was written." : "The table could not be written.");
    refresh();
}

static const gui_menu_item_t types[] = {{"FAT32", 0}, {"exFAT", 0}, {"Linux (ext4)", 0}, {"EFI system", 0}};
static const uint8_t type_kinds[] = {PART_FAT32, PART_EXFAT, PART_LINUX, PART_EFI};

static void add_partition(ui_widget_t *widget)
{
    const row_t *r = chosen();
    if (!r || r->part >= 0 || disk_mounted(r->disk))
    {
        set_status("Unmount the volumes of this disk first.");
        return;
    }
    char size[16] = "";
    if (!gui_prompt("New partition", "Size in MiB (empty: all free space):", size, sizeof(size)))
        return;
    uint32_t mib = 0;
    if (size[0] && (!parse_number(size, &mib) || !mib))
    {
        set_status("Not a size.");
        return;
    }
    int type = gui_menu(widget->area.x, widget->area.y + widget->area.h, types, 4);
    if (type < 0)
        return;
    disk_table_t *t = &tables[r->disk];
    disk_part_t added;
    if (!disk_add_partition(t, mib * 2048u, type_kinds[type], &added))
        set_status("There is no room for it.");
    else if (!disk_write_table(t))
        set_status("The table could not be written.");
    else
        set_status("The partition was added; format it to use it.");
    refresh();
}

static void delete_partition(ui_widget_t *widget)
{
    (void)widget;
    const row_t *r = chosen();
    if (!r || r->part < 0 || r->letter)
        return;
    if (disk_mounted(r->disk))
    {
        set_status("Unmount the volumes of this disk first.");
        return;
    }
    disk_table_t *t = &tables[r->disk];
    char text[96];
    text_append(text_append_number(text_append(text, "Delete partition "), t->parts[r->part].number), " and its data?");
    if (!gui_confirm("Delete partition", text))
        return;
    if (!disk_remove_partition(t, t->parts[r->part].number) || !disk_write_table(t))
        set_status("The partition could not be deleted.");
    else
        set_status("The partition was deleted.");
    refresh();
}

static void format_volume(ui_widget_t *widget)
{
    const row_t *r = chosen();
    if (!r || r->letter == '/')
        return;
    static const gui_menu_item_t systems[] = {{"FAT32", 0}, {"FAT (by size)", 0}, {"exFAT", 0}, {"ext4", 0}};
    static const int system_kinds[] = {MKFS_FAT32, MKFS_FAT_AUTO, MKFS_EXFAT, MKFS_EXT4};
    int choice = gui_menu(widget->area.x, widget->area.y + widget->area.h, systems, 4);
    if (choice < 0)
        return;
    char label[16] = "";
    if (!gui_prompt("Format", "Volume name:", label, sizeof(label)))
        return;
    if (!gui_confirm("Format", "Everything on this volume will be erased. Format it?"))
        return;
    unsigned partition;
    uint32_t start, sectors;
    place_of(r, &partition, &start, &sectors);
    char letter = r->letter;
    if (letter && vfs_unmount(letter) != FAT32_OK)
    {
        set_status("The volume cannot be unmounted (files may be open).");
        return;
    }
    set_status("Formatting...");
    gui_refresh();
    mkfs_result_t made = disk_format(r->disk, start, sectors, system_kinds[choice], label[0] ? label : 0);
    char text[96];
    if (made == MKFS_OK)
    {
        char got = vfs_mount(r->disk, partition, letter, false);
        char *out = text_append(text, "Formatted");
        if (got)
        {
            out = text_append(out, " and mounted as /");
            *out++ = got;
            *out = '\0';
        }
        text_append(out, ".");
    }
    else
        text_append(text_append(text, "Formatting failed: "), mkfs_error_text(made));
    set_status(text);
    gui_notify_files("/");
    refresh();
}

static void check_volume(ui_widget_t *widget)
{
    (void)widget;
    const row_t *r = chosen();
    if (!r || r->letter == '/')
        return;
    bool repair = gui_confirm("Check", "Repair the problems the check finds? (No only reports them)");
    unsigned partition;
    uint32_t start, sectors;
    place_of(r, &partition, &start, &sectors);
    char letter = r->letter;
    if (letter && vfs_unmount(letter) != FAT32_OK)
    {
        set_status("The volume cannot be unmounted (files may be open).");
        return;
    }
    set_status("Checking...");
    gui_refresh();
    static fs_check_t check;
    check = (fs_check_t){.disk = r->disk, .partition = partition, .repair = repair};
    fat32_result_t result = sys_fs_check(&check);
    if (letter)
        (void)vfs_mount(r->disk, partition, letter, false);
    static char text[2200];
    char *out = text_append(text, check.report);
    if (result == FAT32_UNSUPPORTED)
        text_append(out, "This file system cannot be checked here.");
    else if (result != FAT32_OK)
        text_append(out, "The check could not finish.");
    else
        text_append(text_append_number(out, check.problems),
                    repair && check.problems ? " problems found and repaired." : " problems found.");
    gui_alert("Check", text);
    set_status("");
    refresh();
}

static void mount_volume(ui_widget_t *widget)
{
    (void)widget;
    const row_t *r = chosen();
    if (!r || r->letter == '/')
        return;
    unsigned partition;
    uint32_t start, sectors;
    place_of(r, &partition, &start, &sectors);
    if (r->letter)
        set_status(vfs_unmount(r->letter) == FAT32_OK ? "Unmounted." : "It cannot be unmounted (files may be open).");
    else
    {
        char got = vfs_mount(r->disk, partition, 0, false);
        char text[48];
        if (got)
        {
            char *out = text_append(text, "Mounted as /");
            *out++ = got;
            *out = '\0';
        }
        else
            text_copy(text, "No known file system there.", sizeof(text));
        set_status(text);
    }
    gui_notify_files("/");
    refresh();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == KEY_F5)
        refresh();
    else if (key == 27)
        gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = app_info.name,
                       .width = 640,
                       .height = 380,
                       .min_width = 600,
                       .min_height = 240,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    list = ui_list(8, GUI_TOP_ROW + 4, -8, BOTTOM_ROW - 8, 0, 0, row_chosen);
    list->item = row_text;
    list->draw = draw_row;
    table_button = ui_button(8, BOTTOM_ROW, 92, "New table", new_table);
    add_button = ui_button(106, BOTTOM_ROW, 92, "Add", add_partition);
    delete_button = ui_button(204, BOTTOM_ROW, 92, "Delete", delete_partition);
    format_button = ui_button(302, BOTTOM_ROW, 92, "Format", format_volume);
    check_button = ui_button(400, BOTTOM_ROW, 92, "Check", check_volume);
    mount_button = ui_button(498, BOTTOM_ROW, 92, "Mount", mount_volume);
    status = ui_status(status_text);
    refresh();
    ui_focus(list);
    ui_run(&(gui_handlers_t){.key = key});
    return 0;
}
