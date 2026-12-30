#include "gui.h"

/* /GUI/START.CFG holds the Start menu: "Name=/path arguments" lines, and "[Folder]" lines that
   put the following entries into a folder. Folders have one level. */

static const char *const default_menu[][2] = {
    {"", "/GUI/Apps/Files.bin"},           {"", "/GUI/Apps/Notepad.bin"},
    {"", "/GUI/Apps/Paint.bin"},           {"", "/GUI/Apps/Terminal.bin"},
    {"", "/GUI/Apps/Viewer.bin"},          {"Accessories", "/GUI/Apps/Calculator.bin"},
    {"Accessories", "/GUI/Apps/Calendar.bin"}, {"Accessories", "/GUI/Apps/CharacterMap.bin"},
    {"Accessories", "/GUI/Apps/Clock.bin"}, {"Accessories", "/GUI/Apps/Controls.bin"},
    {"Games", "/GUI/Apps/Mines.bin"},      {"Games", "/GUI/Apps/Snake.bin"},
    {"Games", "/GUI/Apps/2048.bin"},       {"System", "/GUI/Apps/Setup.bin"},
    {"System", "/GUI/Apps/SystemInfo.bin"},   {"System", "/GUI/Apps/Tasks.bin"},
    {"System", "/GUI/Apps/Drivers.bin"},   {"System", "/GUI/Apps/Run.bin"},
    {"System", "/GUI/Apps/Disks.bin"},     {"System", "/GUI/Apps/Accounts.bin"},
    {"System", "/GUI/Apps/Install.bin"},
};

int start_folder_find(const start_menu_t *menu, const char *name)
{
    for (unsigned i = 0; i < menu->folder_count; ++i)
        if (text_same_nocase(menu->folders[i], name))
            return (int)i;
    return -1;
}

static unsigned folder_for(start_menu_t *menu, const char *name)
{
    if (!name[0])
        return 0;
    int index = start_folder_find(menu, name);
    if (index < 0 && menu->folder_count < START_FOLDER_LIMIT)
    {
        index = (int)menu->folder_count++;
        text_copy(menu->folders[index], name, START_NAME_CAPACITY);
    }
    return index < 0 ? 0 : (unsigned)index + 1;
}

bool start_add(start_menu_t *menu, unsigned folder, const char *name, const char *target,
               const char *args)
{
    if (menu->item_count >= START_ITEM_LIMIT || target[0] != '/' || folder > menu->folder_count)
        return false;
    for (unsigned i = 0; i < menu->item_count; ++i)
        if (menu->items[i].folder == folder && text_same_nocase(menu->items[i].target, target) &&
            text_same(menu->items[i].args, args))
            return false;
    start_item_t *item = &menu->items[menu->item_count++];
    *item = (start_item_t){.folder = (uint8_t)folder};
    text_copy(item->name, name[0] ? name : path_name(target), sizeof(item->name));
    text_copy(item->target, target, sizeof(item->target));
    text_copy(item->args, args, sizeof(item->args));
    return true;
}

static void parse(start_menu_t *menu, char *data)
{
    unsigned folder = 0;
    char *line = data;
    while (*line)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        while (*line == ' ')
            ++line;
        if (line[0] == '[')
        {
            char *close = line + 1;
            while (*close && *close != ']')
                ++close;
            *close = '\0';
            folder = folder_for(menu, line + 1);
        }
        else if (line[0] && line[0] != '#')
        {
            char *equals = line;
            while (*equals && *equals != '=')
                ++equals;
            if (*equals == '=')
            {
                *equals = '\0';
                char *target = equals + 1;
                char *args = target;
                while (*args && *args != ' ')
                    ++args;
                if (*args)
                    *args++ = '\0';
                (void)start_add(menu, folder, line, target, args);
            }
        }
        line = next;
    }
}

void start_load(start_menu_t *menu)
{
    static char data[12288];
    uint32_t size = 0;
    *menu = (start_menu_t){0};
    if (app_api->read_file(GUI_START_FILE, (uint8_t *)data, sizeof(data) - 1, &size) == FAT32_OK)
    {
        data[size] = '\0';
        parse(menu, data);
        return;
    }
    for (unsigned i = 0; i < sizeof(default_menu) / sizeof(default_menu[0]); ++i)
    {
        if (!file_exists(default_menu[i][1], 0))
            continue;
        gui_link_t link;
        link_describe(default_menu[i][1], &link);
        (void)start_add(menu, folder_for(menu, default_menu[i][0]), link.name, link.target, "");
    }
    (void)start_save(menu);
}

static char *put_item(char *out, const start_item_t *item)
{
    out = text_append(text_append(text_append(out, item->name), "="), item->target);
    if (item->args[0])
        out = text_append(text_append(out, " "), item->args);
    return text_append(out, "\n");
}

bool start_save(const start_menu_t *menu)
{
    static char data[12288];
    char *out = text_append(data, "# SYtem Start menu: Name=/path [arguments]; [Folder] starts a folder.\n");
    for (unsigned i = 0; i < menu->item_count; ++i)
        if (!menu->items[i].folder)
            out = put_item(out, &menu->items[i]);
    for (unsigned folder = 1; folder <= menu->folder_count; ++folder)
    {
        out = text_append(text_append(text_append(out, "["), menu->folders[folder - 1]), "]\n");
        for (unsigned i = 0; i < menu->item_count; ++i)
            if (menu->items[i].folder == folder)
                out = put_item(out, &menu->items[i]);
    }
    return app_api->write_file(GUI_START_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK;
}

/* Programs keep their own name, shortcuts their name and target, other files and folders
   open with the program that suits them. */
unsigned start_add_items(start_menu_t *menu, unsigned folder, const gui_drop_t *drop)
{
    unsigned added = 0;
    char line[PATH_CAPACITY + 128];
    const char *next = items_next(drop->data, line, sizeof(line));
    if (drop->kind == GUI_ITEMS_LINKS)
    {
        for (next = drop->data; (next = items_next(next, line, sizeof(line))) != 0;)
        {
            static char empty[1];
            char *fields[3] = {line, empty, empty};
            unsigned count = 1;
            for (char *c = line; *c && count < 3; ++c)
                if (*c == '\t')
                {
                    *c = '\0';
                    fields[count++] = c + 1;
                }
            for (char *c = fields[count - 1]; *c; ++c)
                if (*c == '\t')
                    *c = '\0';
            added += start_add(menu, folder, fields[0], fields[1], fields[2]);
        }
        return added;
    }
    if (!next)
        return 0;
    char base[PATH_CAPACITY];
    text_copy(base, line, sizeof(base));
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char path[PATH_CAPACITY];
        if (!path_child(path, base, line))
            continue;
        gui_link_t link;
        link_describe(path, &link);
        added += start_add(menu, folder, link.name, link.target, link.args);
    }
    return added;
}
