#include "gui.h"
#include "elf_info.h"

/* The header and app info block at the start of a program file. */
static union
{
    uint8_t bytes[APP_INFO_OFFSET + sizeof(app_info_t)];
    uint32_t align;
} head;
static gui_program_t *found;
static unsigned found_count;
static unsigned found_capacity;

static app_info_t default_info = {.magic = APP_INFO_MAGIC};
static bool default_read;

static void default_found(const gui_icon_text_t *icon)
{
    if (!text_same_nocase(icon->name, "program") || icon->size != APP_ICON_SIZE)
        return;
    for (unsigned i = 0; i < icon->key_count && i < sizeof(default_info.keys); ++i)
    {
        default_info.keys[i] = icon->keys[i];
        default_info.colors[i] = icon->colors[i];
    }
    for (unsigned row = 0; row < APP_ICON_SIZE; ++row)
        for (unsigned column = 0; column < APP_ICON_SIZE; ++column)
            default_info.pixels[row][column] = icon->rows[row][column];
}

const app_info_t *gui_default_icon(void)
{
    if (!default_read)
    {
        default_read = true;
        for (unsigned row = 0; row < APP_ICON_SIZE; ++row)
            for (unsigned column = 0; column < APP_ICON_SIZE; ++column)
                default_info.pixels[row][column] = ' ';
        char path[PATH_CAPACITY];
        gui_icon_path(path, "PROGRAM.ICN");
        (void)gui_icon_file(path, default_found);
    }
    return &default_info;
}

static bool program_name(const char *name)
{
    return file_kind(name, false) == KIND_PROGRAM;
}

static void collect(const file_entry_t *entry)
{
    if (entry->directory || !program_name(entry->name) || found_count == found_capacity)
        return;
    text_append(text_append(found[found_count++].path, GUI_APPS "/"), entry->name);
}

static int32_t elf_error(int problem)
{
    switch (problem)
    {
    case ELF_FINE:
        return 0;
    case ELF_32BIT:
        return PROCESS_ELF_32BIT;
    case ELF_SHARED:
        return PROCESS_ELF_DYNAMIC;
    case ELF_THREAD_STORAGE:
        return PROCESS_ELF_TLS;
    default:
        return PROCESS_ELF_UNSUPPORTED;
    }
}

/* 0 when the program can start from the desktop; info gets its name and icon anyway. SYB
   programs keep them after the header, ELF programs in their .app_info section. */
static int32_t check(const char *path, app_info_t *info)
{
    uint32_t count = 0;
    const app_info_t *block = (const app_info_t *)(head.bytes + APP_INFO_OFFSET);
    fat32_result_t result = app_api->read_at(path, 0, head.bytes, sizeof(head.bytes), &count);
    bool elf = result == FAT32_OK && count >= 4 && elf_magic(head.bytes);
    if (elf ? elf_read_app_info(path, info)
            : result == FAT32_OK && count == sizeof(head.bytes) && block->magic == APP_INFO_MAGIC)
    {
        if (!elf)
            *info = *block;
    }
    else
    {
        *info = *gui_default_icon();
        const char *name = path_name(path);
        unsigned i = 0;
        for (; name[i] && name[i] != '.' && i + 1 < sizeof(info->name); ++i)
            info->name[i] = name[i];
        info->name[i] = '\0';
    }
    info->name[sizeof(info->name) - 1] = '\0';
    if (result == FAT32_NOT_FOUND)
        return PROCESS_NOT_FOUND;
    if (result != FAT32_OK)
        return result == FAT32_IS_DIRECTORY ? PROCESS_INVALID : PROCESS_READ_ERROR;
    if (elf)
    {
        int32_t error = elf_error(elf_file_problem(path));
        return error ? error : app_api->level_get(path) ? PROCESS_ELF_KL : 0;
    }
    if (count < 16 || head.bytes[0] != 'S' || head.bytes[1] != 'Y' || head.bytes[2] != 'B')
        return PROCESS_INVALID;
    if (head.bytes[3] != '4')
        return PROCESS_SYB_32BIT;
    if (app_api->level_get(path))
        return PROCESS_NEEDS_TEXT;
    return 0;
}

bool gui_program_info(const char *path, app_info_t *info)
{
    return check(path, info) == 0;
}

unsigned gui_programs(gui_program_t *list, unsigned capacity)
{
    found = list;
    found_count = 0;
    found_capacity = capacity;
    for (unsigned i = 0; i < capacity; ++i)
        list[i].path[0] = '\0';
    if (file_list(GUI_APPS, collect) != FAT32_OK)
        return 0;
    for (unsigned i = 0; i < found_count; ++i)
        list[i].runs = gui_program_info(list[i].path, &list[i].info);
    for (unsigned i = 1; i < found_count; ++i)
        for (unsigned j = i; j > 0 && text_compare_nocase(list[j].info.name, list[j - 1].info.name) < 0;
             --j)
        {
            gui_program_t swap = list[j];
            list[j] = list[j - 1];
            list[j - 1] = swap;
        }
    return found_count;
}

/* The command line starts with the program, like one typed at a shell prompt. Programs that
   do not open windows run in a console window, which /GUI/Core/Console.bin draws. */
int32_t gui_launch(const char *path, const char *argument)
{
    char line[256];
    if (text_length(path) + (argument ? text_length(argument) + 1 : 0) + 24 >= sizeof(line))
        return PROCESS_INVALID;
    app_info_t info;
    int32_t error = check(path, &info);
    if (error)
        return error;
    char *end = text_append(line, path);
    if (argument && argument[0])
        text_append(text_append(end, " "), argument);
    if (info.magic == APP_INFO_MAGIC && (info.flags & APP_INFO_WINDOW))
        return app_api->spawn(path, line, SPAWN_DETACHED);
    char console[288];
    text_append(text_append(text_append(console, GUI_CONSOLE), " "), line);
    return app_api->spawn(GUI_CONSOLE, console, SPAWN_DETACHED);
}

/* Text opens in Notepad and pictures in Viewer and Viewer takes the rest, unless Setup's
   Programs page says otherwise; web pages open in the Browser, ZIP archives in Archives and
   Markdown (.md) in Reader when SYStore installed them. */
static const char *opener(const char *path)
{
    const char *name = path_name(path);
    unsigned length = text_length(name);
    if (length > 4 && text_same_nocase(name + length - 4, ".ZIP") && file_exists(GUI_ARCHIVES, 0))
        return GUI_ARCHIVES;
    if (length > 3 && text_same_nocase(name + length - 3, ".MD") && file_exists(GUI_READER, 0))
        return GUI_READER;
    if (file_web_page(path_name(path)) && file_exists(GUI_BROWSER, 0))
        return GUI_BROWSER;
    if (file_media(path_name(path)) && file_exists(GUI_PLAYER, 0))
        return GUI_PLAYER;
    int kind = file_kind(path_name(path), false);
    bool notepad = kind == KIND_TEXT ? !gui_settings.text_in_viewer
                                     : kind != KIND_IMAGE && gui_settings.others_in_notepad;
    if (notepad && file_exists(GUI_NOTEPAD, 0))
        return GUI_NOTEPAD;
    if (kind == KIND_IMAGE && gui_settings.pictures_in_paint && file_exists(GUI_PAINT, 0))
        return GUI_PAINT;
    return GUI_VIEWER;
}

/* A file of another name that is a program all the same: the system goes by content. */
static bool program_content(const char *path)
{
    uint8_t magic[4] = {0};
    uint32_t count = 0;
    return app_api->read_at(path, 0, magic, sizeof(magic), &count) == FAT32_OK && count == 4 &&
           (elf_magic(magic) || (magic[0] == 'S' && magic[1] == 'Y' && magic[2] == 'B' && magic[3] == '4'));
}

/* The recent list: one path in each line, the newest first, as many as fit GUI_RECENT_BYTES */
void gui_recent_note(const char *path)
{
    if (!gui_settings.recent || !path || path[0] != '/' || !path[1])
        return;
    static char old[GUI_RECENT_BYTES], data[GUI_RECENT_BYTES];
    uint32_t size = 0;
    if (app_api->read_file(GUI_RECENT_FILE, (uint8_t *)old, sizeof(old) - 1, &size) != FAT32_OK)
        size = 0;
    old[size] = '\0';
    unsigned length = text_length(path);
    if (length + 2 >= sizeof(data))
        return;
    char *out = text_append(text_append(data, path), "\n");
    for (char *line = old; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char saved = *end;
        *end = '\0';
        unsigned room = (unsigned)(data + sizeof(data) - out);
        if (line[0] && !text_same_nocase(line, path) && text_length(line) + 2 < room)
            out = text_append(text_append(out, line), "\n");
        *end = saved;
        line = *end ? end + 1 : end;
        while (*line == '\n' || *line == '\r')
            ++line;
    }
    (void)app_api->write_file(GUI_RECENT_FILE, (const uint8_t *)data, text_length(data));
}

unsigned gui_recent(char *paths, unsigned capacity, unsigned limit)
{
    static char data[GUI_RECENT_BYTES];
    uint32_t size = 0;
    if (!limit || app_api->read_file(GUI_RECENT_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return 0;
    data[size] = '\0';
    unsigned count = 0;
    for (char *line = data; *line && count < limit;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char saved = *end;
        *end = '\0';
        fat32_entry_t entry;
        if (line[0] == '/' && text_length(line) < capacity && app_api->stat(line, &entry) == FAT32_OK)
            text_copy(paths + (count++) * capacity, line, capacity);
        *end = saved;
        line = *end ? end + 1 : end;
        while (*line == '\n' || *line == '\r')
            ++line;
    }
    return count;
}

void gui_recent_clear(void)
{
    (void)app_api->write_file(GUI_RECENT_FILE, (const uint8_t *)"", 0);
}

int32_t gui_open_path(const char *path)
{
    fat32_entry_t entry;
    if (text_same(path, "/"))
        return gui_launch(GUI_FILES, "/");
    if (app_api->stat(path, &entry) != FAT32_OK)
        return PROCESS_NOT_FOUND;
    int kind = file_kind(path_name(path), entry.directory);
    /* a link is remembered by what it opens */
    if (kind != KIND_LINK)
        gui_recent_note(path);
    if (kind == KIND_FOLDER)
        return gui_launch(GUI_FILES, path);
    if (kind == KIND_PROGRAM || (kind == KIND_FILE && program_content(path)))
        return gui_launch(path, 0);
    if (kind == KIND_LINK)
    {
        gui_link_t link;
        if (!link_read(path, &link))
            return PROCESS_INVALID;
        fat32_entry_t target;
        if (!text_same(link.target, "/") && app_api->stat(link.target, &target) != FAT32_OK)
            return PROCESS_NOT_FOUND;
        gui_recent_note(link.target);
        if (text_same(link.target, "/") || target.directory)
            return gui_launch(GUI_FILES, link.target);
        int target_kind = file_kind(path_name(link.target), false);
        if (target_kind == KIND_PROGRAM)
            return gui_launch(link.target, link.args);
        return gui_launch(opener(link.target), link.target);
    }
    return gui_launch(opener(path), path);
}
