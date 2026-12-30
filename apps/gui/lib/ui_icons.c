#include "ui.h"

/* Icons of the usual commands for toolbars, from /GUI/Icons/TOOLS.ICN, read when the first
   is drawn; without the file the buttons stay empty but keep their tips. */

ui_icon_t ui_icon_new;
ui_icon_t ui_icon_open;
ui_icon_t ui_icon_save;
ui_icon_t ui_icon_cut;
ui_icon_t ui_icon_copy;
ui_icon_t ui_icon_paste;
ui_icon_t ui_icon_undo;
ui_icon_t ui_icon_redo;
ui_icon_t ui_icon_find;
ui_icon_t ui_icon_up;
ui_icon_t ui_icon_folder_new;

static const char *const tool_names[] = {"new",  "open", "save", "cut", "copy",      "paste",
                                         "undo", "redo", "find", "up",  "folder_new"};
static ui_icon_t *const tool_icons[] = {
    &ui_icon_new,  &ui_icon_open, &ui_icon_save, &ui_icon_cut, &ui_icon_copy,      &ui_icon_paste,
    &ui_icon_undo, &ui_icon_redo, &ui_icon_find, &ui_icon_up,  &ui_icon_folder_new};

static const char *const *wanted_names;
static ui_icon_t *const *wanted_icons;
static unsigned wanted_count;

static void found(const gui_icon_text_t *icon)
{
    for (unsigned i = 0; i < wanted_count; ++i)
    {
        if (!text_same_nocase(icon->name, wanted_names[i]) || icon->size != 16)
            continue;
        ui_icon_t *made = wanted_icons[i];
        *made = (ui_icon_t){0};
        for (unsigned k = 0; k < icon->key_count && k < sizeof(made->keys); ++k)
        {
            made->keys[k] = icon->keys[k];
            made->colors[k] = icon->colors[k];
        }
        for (unsigned row = 0; row < 16; ++row)
            for (unsigned column = 0; column < 16; ++column)
                made->pixels[row][column] = icon->rows[row][column];
    }
}

void ui_icons_read(const char *path, const char *const *names, ui_icon_t *const *icons,
                   unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        for (unsigned row = 0; row < 16; ++row)
            for (unsigned column = 0; column < 16; ++column)
                icons[i]->pixels[row][column] = ' ';
    wanted_names = names;
    wanted_icons = icons;
    wanted_count = count;
    (void)gui_icon_file(path, found);
}

void ui_tool_icons_ready(void)
{
    static bool read;
    static char read_set[sizeof(gui_settings.icon_set)];
    if (read && text_same(read_set, gui_settings.icon_set))
        return;
    read = true;
    text_copy(read_set, gui_settings.icon_set, sizeof(read_set));
    char path[PATH_CAPACITY];
    gui_icon_path(path, "TOOLS.ICN");
    ui_icons_read(path, tool_names, tool_icons, sizeof(tool_icons) / sizeof(tool_icons[0]));
}
