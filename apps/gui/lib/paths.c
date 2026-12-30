#include "gui.h"

/* Paths, file kinds and their icons, file operations that take care of name clashes, and
   shortcut files (.LNK): NAME=, TARGET= and ARGS= lines. */

#define TREE_ENTRY_LIMIT 128u
#define TREE_DEPTH 8

const char *path_name(const char *path)
{
    const char *name = path;
    for (const char *c = path; *c; ++c)
        if (*c == '/' && c[1])
            name = c + 1;
    return name;
}

void path_parent(char *path)
{
    unsigned slash = 0;
    for (unsigned i = 0; path[i]; ++i)
        if (path[i] == '/' && path[i + 1])
            slash = i;
    path[slash ? slash : 1] = '\0';
    if (!slash)
        path[0] = '/';
}

bool path_child(char *target, const char *folder, const char *name)
{
    unsigned length = text_length(folder);
    if (length + text_length(name) + 2 > PATH_CAPACITY)
        return false;
    char *end = text_append(target, folder);
    if (!length || folder[length - 1] != '/')
        end = text_append(end, "/");
    text_append(end, name);
    return true;
}

bool path_inside(const char *path, const char *folder)
{
    unsigned i = 0;
    while (folder[i] && text_upper(path[i]) == text_upper(folder[i]))
        ++i;
    if (folder[i])
        return false;
    return !path[i] || path[i] == '/' || (i && folder[i - 1] == '/');
}

bool path_normalize(const char *base, const char *input, char *output)
{
    unsigned used = 1;
    output[0] = '/';
    output[1] = '\0';
    const char *parts[2] = {input[0] == '/' ? "" : base, input};
    for (unsigned part = 0; part < 2; ++part)
    {
        const char *c = parts[part];
        while (*c)
        {
            while (*c == '/' || *c == ' ')
                ++c;
            if (!*c)
                break;
            char component[NAME_CAPACITY];
            unsigned count = 0;
            while (*c && *c != '/')
            {
                if (count + 1 >= sizeof(component))
                    return false;
                component[count++] = *c++;
            }
            while (count && component[count - 1] == ' ')
                --count;
            component[count] = '\0';
            if (!count || text_same(component, "."))
                continue;
            if (text_same(component, ".."))
            {
                while (used > 1 && output[used - 1] != '/')
                    --used;
                if (used > 1)
                    --used;
                output[used] = '\0';
                continue;
            }
            if (used + count + 2 > PATH_CAPACITY)
                return false;
            if (used > 1)
                output[used++] = '/';
            for (unsigned i = 0; i < count; ++i)
                output[used++] = component[i];
            output[used] = '\0';
        }
    }
    return true;
}

static const char *extension(const char *name)
{
    const char *dot = 0;
    for (; *name; ++name)
        if (*name == '.')
            dot = name + 1;
    return dot ? dot : "";
}

/* Extensions of documents from /GUI/TYPES.CFG, read once */
#define TYPE_LIMIT 64
#define KIND_WEB_PAGE 100 /* a file to the system, but the Browser opens it */
#define KIND_MEDIA_FILE 101 /* a file to the system, but the Player opens it */
static struct
{
    char extension[8];
    uint8_t kind;
} types[TYPE_LIMIT];
static unsigned type_count;
static bool types_loaded;

static void types_line(char *line)
{
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (line[0] == '#' || !*value)
        return;
    *value++ = '\0';
    uint8_t kind = text_same_nocase(line, "TEXT")      ? KIND_TEXT
                   : text_same_nocase(line, "PICTURE") ? KIND_IMAGE
                   : text_same_nocase(line, "WEB")     ? KIND_WEB_PAGE
                   : text_same_nocase(line, "MEDIA")   ? KIND_MEDIA_FILE
                                                       : KIND_FILE;
    while (kind != KIND_FILE && *value && type_count < TYPE_LIMIT)
    {
        while (*value == ' ' || *value == ',')
            ++value;
        unsigned length = 0;
        while (value[length] && value[length] != ',' && value[length] != ' ')
            ++length;
        if (length && length < sizeof(types[0].extension))
        {
            text_copy(types[type_count].extension, value, length + 1);
            types[type_count++].kind = kind;
        }
        value += length;
    }
}

static int document_kind(const char *name)
{
    if (!types_loaded)
    {
        types_loaded = true;
        (void)gui_data_lines(GUI_TYPES_FILE, types_line);
    }
    const char *type = extension(name);
    for (unsigned i = 0; i < type_count; ++i)
        if (text_same_nocase(type, types[i].extension))
            return types[i].kind;
    return KIND_FILE;
}

int file_kind(const char *name, bool directory)
{
    if (directory)
        return KIND_FOLDER;
    const char *type = extension(name);
    if (text_same_nocase(type, "BIN") || text_same_nocase(type, "ELF") || text_same_nocase(type, "DRV"))
        return KIND_PROGRAM;
    if (text_same_nocase(type, "LNK"))
        return KIND_LINK;
    int kind = document_kind(name);
    return kind == KIND_WEB_PAGE || kind == KIND_MEDIA_FILE ? KIND_FILE : kind;
}

bool file_media(const char *name)
{
    return document_kind(name) == KIND_MEDIA_FILE;
}

bool file_web_page(const char *name)
{
    return document_kind(name) == KIND_WEB_PAGE;
}

const char *file_kind_text(int kind)
{
    static const char *const names[] = {"File", "Folder", "Program", "Shortcut", "Text document",
                                        "Picture"};
    return kind >= 0 && kind <= KIND_IMAGE ? names[kind] : names[0];
}

static void part(int x, int y, int left, int top, int w, int h, uint32_t color, bool small)
{
    if (small)
        gfx_fill(x + left / 2, y + top / 2, w > 1 ? w / 2 : 1, h > 1 ? h / 2 : 1, color);
    else
        gfx_fill(x + left, y + top, w, h, color);
}

static void page(int x, int y, bool small)
{
    part(x, y, 7, 3, 18, 27, 0x8C959Fu, small);
    part(x, y, 8, 4, 16, 25, 0xFFFFFFu, small);
    part(x, y, 19, 3, 6, 6, 0xD0D7DEu, small);
}

/* The icons of folders and files of the chosen icon set (its FILES.ICN): icon folder, text,
   image, link, program or file, 32 and 16 pixels; the ones it lacks are drawn below. */
#define KIND_ICON_LIMIT 14
static gui_icon_text_t kind_icons[KIND_ICON_LIMIT];
static unsigned kind_icon_count;
static char kind_set[sizeof(gui_settings.icon_set)];
static bool kind_read;

static void kind_found(const gui_icon_text_t *icon)
{
    if (kind_icon_count < KIND_ICON_LIMIT)
        kind_icons[kind_icon_count++] = *icon;
}

static const gui_icon_text_t *kind_icon(int kind, int size)
{
    if (!kind_read || !text_same(kind_set, gui_settings.icon_set))
    {
        kind_read = true;
        text_copy(kind_set, gui_settings.icon_set, sizeof(kind_set));
        kind_icon_count = 0;
        char folder[PATH_CAPACITY], path[PATH_CAPACITY];
        text_append(text_append(folder, GUI_ICONS_FOLDER), kind_set);
        if (kind_set[0] && path_child(path, folder, "FILES.ICN") && file_exists(path, 0))
            (void)gui_icon_file(path, kind_found);
    }
    static const char *const names[] = {"file", "folder", "program", "link", "text", "image"};
    const char *name = kind >= 0 && kind <= KIND_IMAGE ? names[kind] : names[0];
    const gui_icon_text_t *best = 0;
    for (unsigned i = 0; i < kind_icon_count; ++i)
        if (text_same_nocase(kind_icons[i].name, name))
        {
            if ((int)kind_icons[i].size == size)
                return &kind_icons[i];
            if (!best || kind_icons[i].size > best->size)
                best = &kind_icons[i];
        }
    return best;
}

/* Folders, documents, pictures and other files; shortcuts get an arrow in the corner. */
void gfx_file_icon(int x, int y, int kind, bool small)
{
    const gui_icon_text_t *own = kind_icon(kind, small ? 16 : 32);
    if (own)
    {
        gui_icon_draw(x, y, own, small ? 16 : 32);
        return;
    }
    /* the colour icons of the set: TFOLDER.SIC... */
    static const char *const color_files[] = {[KIND_FILE] = "TFILE", [KIND_FOLDER] = "TFOLDER",
                                              [KIND_PROGRAM] = "TPROGRAM", [KIND_LINK] = "TLINK",
                                              [KIND_TEXT] = "TTEXT", [KIND_IMAGE] = "TIMAGE"};
    if (kind >= 0 && kind < (int)(sizeof(color_files) / sizeof(color_files[0])) && color_files[kind] &&
        gui_color_icon_file(x, y, color_files[kind], small ? 16 : 32, false))
        return;
    switch (kind)
    {
    case KIND_FOLDER:
        part(x, y, 3, 6, 11, 5, 0xD4A72Cu, small);
        part(x, y, 3, 9, 26, 18, 0xD4A72Cu, small);
        part(x, y, 4, 11, 24, 15, 0xF2CC60u, small);
        part(x, y, 4, 11, 24, 2, 0xF7DC8Cu, small);
        break;
    case KIND_TEXT:
        page(x, y, small);
        for (int line = 0; line < 6; ++line)
            part(x, y, 11, 10 + line * 3, line % 3 == 2 ? 8 : 11, 1, 0x8C959Fu, small);
        break;
    case KIND_IMAGE:
        page(x, y, small);
        part(x, y, 10, 10, 12, 14, 0x9ECBFFu, small);
        part(x, y, 10, 19, 12, 5, 0x3FB950u, small);
        part(x, y, 17, 12, 3, 3, 0xF2CC60u, small);
        break;
    case KIND_LINK:
        page(x, y, small);
        break;
    default:
        page(x, y, small);
        part(x, y, 11, 13, 10, 10, 0xD0D7DEu, small);
        break;
    }
    if (kind == KIND_LINK)
    {
        part(x, y, 2, 20, 11, 11, 0x1F2328u, small);
        part(x, y, 3, 21, 9, 9, 0xFFFFFFu, small);
        part(x, y, 6, 23, 5, 2, 0x2F81F7u, small);
        part(x, y, 9, 23, 2, 5, 0x2F81F7u, small);
        part(x, y, 5, 26, 2, 2, 0x2F81F7u, small);
    }
}

bool file_exists(const char *path, bool *directory)
{
    fat32_entry_t entry;
    if (app_api->stat(path, &entry) != FAT32_OK)
        return false;
    if (directory)
        *directory = entry.directory;
    return true;
}

static bool text_has_char(const char *text, char c)
{
    for (; *text; ++text)
        if (*text == c)
            return true;
    return false;
}

bool file_short_name(const char *name)
{
    unsigned base = 0, type = 0;
    bool dot = false;
    for (const char *c = name; *c; ++c)
    {
        char ch = *c;
        if (ch == '.')
        {
            if (dot || !base)
                return false;
            dot = true;
            continue;
        }
        if ((unsigned char)ch <= ' ' || (unsigned char)ch >= 0x7F || (ch >= 'a' && ch <= 'z') ||
            text_has_char("\"*+,/:;<=>?[\\]|", ch))
            return false;
        if (dot ? ++type > 3 : ++base > 8)
            return false;
    }
    return base && (!dot || type);
}

bool file_name_valid(const char *name)
{
    unsigned length = text_length(name);
    if (!length || length >= NAME_CAPACITY || text_same(name, ".") || text_same(name, "..") ||
        name[length - 1] == ' ' || name[length - 1] == '.')
        return false;
    for (const char *c = name; *c; ++c)
        if ((unsigned char)*c < 32 || *c == 127 || text_has_char("\"*/:<>?\\|", *c))
            return false;
    return true;
}

void path_spelling(char *path, unsigned capacity)
{
    if (path[0] != '/' || app_api->version < 13)
        return;
    static char result[PATH_CAPACITY];
    static fs_entry_t entry;
    unsigned used = 0;
    const char *rest = path;
    while (*rest == '/')
    {
        const char *name = ++rest;
        while (*rest && *rest != '/')
            ++rest;
        unsigned length = (unsigned)(rest - name);
        if (!length)
            continue;
        if (used + 1 + length >= PATH_CAPACITY)
            return;
        result[used++] = '/';
        for (unsigned i = 0; i < length; ++i)
            result[used + i] = name[i];
        result[used + length] = '\0';
        unsigned found = 0;
        if (app_api->stat_long(result, &entry) == FAT32_OK)
            found = text_length(entry.name);
        if (found && used + found < PATH_CAPACITY && !text_same(entry.name, ".") && !text_same(entry.name, ".."))
        {
            text_copy(result + used, entry.name, PATH_CAPACITY - used);
            used += found;
        }
        else
            used += length;
        result[used] = '\0'; /* an old folder name: the rest is looked up under the new one */
    }
    if (used && used < capacity)
        text_copy(path, result, capacity);
}

fat32_result_t file_list(const char *folder, void (*visit)(const file_entry_t *entry))
{
    static fs_entry_t batch[8];
    static file_entry_t entry;
    uint32_t skip = 0;
    for (;;)
    {
        uint32_t count = 0;
        fat32_result_t result = app_api->list_long(folder, skip, batch, 8, &count);
        if (result != FAT32_OK)
            return result;
        for (uint32_t i = 0; i < count; ++i)
        {
            const fs_entry_t *found = &batch[i];
            if (text_same(found->name, ".") || text_same(found->name, "..") ||
                (found->flags & FS_ENTRY_VOLUME))
                continue;
            text_copy(entry.name, found->name, sizeof(entry.name));
            entry.size = found->size_high ? 0xFFFFFFFFu : found->size;
            entry.directory = (found->flags & FS_ENTRY_DIRECTORY) != 0;
            visit(&entry);
        }
        if (count < 8)
            return FAT32_OK;
        skip += count;
    }
}

bool file_free_long_name(const char *folder, const char *wanted, char *name)
{
    if (!wanted[0])
        wanted = "New";
    unsigned length = text_length(wanted);
    if (!length || length >= NAME_CAPACITY - 8)
        return false;
    const char *dot = 0;
    for (const char *c = wanted + 1; *c; ++c)
        if (*c == '.')
            dot = c;
    unsigned base = dot ? (unsigned)(dot - wanted) : length;
    for (unsigned number = 1; number < 100; ++number)
    {
        char candidate[NAME_CAPACITY];
        char *end = candidate;
        for (unsigned i = 0; i < base; ++i)
            *end++ = wanted[i];
        *end = '\0';
        if (number > 1)
            end = text_append(text_append_number(text_append(end, " ("), number), ")");
        if (dot)
            text_append(end, dot);
        char path[PATH_CAPACITY];
        if (!path_child(path, folder, candidate))
            return false;
        if (!file_exists(path, 0))
        {
            text_copy(name, candidate, NAME_CAPACITY);
            return true;
        }
    }
    return false;
}

/* The entry at index of a folder, without "." and ".."; false at the end */
static bool tree_entry(const char *path, uint32_t *index, fs_entry_t *entry)
{
    for (;;)
    {
        uint32_t count = 0;
        if (app_api->list_long(path, *index, entry, 1, &count) != FAT32_OK || !count)
            return false;
        ++*index;
        if (!text_same(entry->name, ".") && !text_same(entry->name, ".."))
            return true;
    }
}

static fat32_result_t copy_tree(const char *source, const char *target, int depth)
{
    if (depth > TREE_DEPTH)
        return FAT32_TOO_LARGE;
    fat32_result_t result = app_api->make_directory(target);
    if (result != FAT32_OK)
        return result;
    static fs_entry_t entry; /* only its name and kind are used before the next level */
    uint32_t index = 0;
    while (result == FAT32_OK && tree_entry(source, &index, &entry))
    {
        char from[PATH_CAPACITY];
        char to[PATH_CAPACITY];
        if (!path_child(from, source, entry.name) || !path_child(to, target, entry.name))
            return FAT32_INVALID_NAME;
        result = (entry.flags & FS_ENTRY_DIRECTORY) ? copy_tree(from, to, depth + 1) : app_api->copy(from, to);
    }
    return result;
}

static fat32_result_t remove_tree(const char *path, int depth)
{
    fat32_entry_t entry;
    fat32_result_t result = app_api->stat(path, &entry);
    if (result != FAT32_OK)
        return result;
    if (!entry.directory)
        return app_api->remove(path, false);
    if (depth > TREE_DEPTH)
        return FAT32_TOO_LARGE;
    static fs_entry_t inner;
    uint32_t index = 0;
    while (result == FAT32_OK && tree_entry(path, &index, &inner))
    {
        char child[PATH_CAPACITY];
        if (!path_child(child, path, inner.name))
            return FAT32_INVALID_NAME;
        result = remove_tree(child, depth + 1);
        index = 0; /* the folder lost that entry */
    }
    return result == FAT32_OK ? app_api->remove(path, true) : result;
}

fat32_result_t file_remove_tree(const char *path)
{
    return remove_tree(path, 0);
}

fat32_result_t file_transfer(const char *source, const char *folder, bool copy, char *final_path)
{
    fat32_entry_t entry;
    fat32_result_t result = app_api->stat(source, &entry);
    if (result != FAT32_OK)
        return result;
    char parent[PATH_CAPACITY];
    text_copy(parent, source, sizeof(parent));
    path_parent(parent);
    if (!copy && text_same_nocase(parent, folder))
    {
        if (final_path)
            text_copy(final_path, source, PATH_CAPACITY);
        return FAT32_OK;
    }
    if (entry.directory && path_inside(folder, source))
        return FAT32_UNSUPPORTED;
    char name[NAME_CAPACITY];
    char target[PATH_CAPACITY];
    if (!file_free_long_name(folder, path_name(source), name))
        return FAT32_EXISTS;
    if (!path_child(target, folder, name))
        return FAT32_INVALID_NAME;
    if (!copy)
        result = app_api->move(source, target);
    else if (entry.directory)
        result = copy_tree(source, target, 0);
    else
        result = app_api->copy(source, target);
    if (result == FAT32_OK && final_path)
        text_copy(final_path, target, PATH_CAPACITY);
    return result;
}

const char *items_next(const char *data, char *line, unsigned capacity)
{
    if (!data || !*data)
        return 0;
    unsigned length = 0;
    while (*data && *data != '\n')
    {
        if (length + 1 < capacity)
            line[length++] = *data;
        ++data;
    }
    line[length] = '\0';
    return *data ? data + 1 : data;
}

static void field(char *target, unsigned capacity, const char *line, const char *key)
{
    if (text_starts_with(line, key))
        text_copy(target, line + text_length(key), capacity);
}

bool link_read(const char *path, gui_link_t *link)
{
    char data[512];
    uint32_t size = 0;
    *link = (gui_link_t){.name = ""};
    if (app_api->read_file(path, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return false;
    data[size] = '\0';
    const char *next = data;
    char line[160];
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        unsigned length = text_length(line);
        if (length && line[length - 1] == '\r')
            line[length - 1] = '\0';
        field(link->name, sizeof(link->name), line, "NAME=");
        field(link->target, sizeof(link->target), line, "TARGET=");
        field(link->args, sizeof(link->args), line, "ARGS=");
    }
    if (!link->name[0])
    {
        const char *name = path_name(path);
        unsigned i = 0;
        for (; name[i] && name[i] != '.' && i + 1 < sizeof(link->name); ++i)
            link->name[i] = name[i];
        link->name[i] = '\0';
    }
    return link->target[0] == '/';
}

bool link_write(const char *path, const gui_link_t *link)
{
    char data[320];
    char *end = text_append(text_append(text_append(data, "NAME="), link->name), "\n");
    end = text_append(text_append(text_append(end, "TARGET="), link->target), "\n");
    if (link->args[0])
        text_append(text_append(text_append(end, "ARGS="), link->args), "\n");
    return app_api->write_file(path, (const uint8_t *)data, text_length(data)) == FAT32_OK;
}

void link_describe(const char *path, gui_link_t *link)
{
    *link = (gui_link_t){.name = ""};
    text_copy(link->target, path, sizeof(link->target));
    bool directory = false;
    (void)file_exists(path, &directory);
    if (text_same(path, "/"))
        text_copy(link->name, "Disk", sizeof(link->name));
    else if (!directory && file_kind(path, false) == KIND_PROGRAM)
    {
        app_info_t info;
        (void)gui_program_info(path, &info);
        text_copy(link->name, info.name, sizeof(link->name));
    }
    else if (!directory && file_kind(path, false) == KIND_LINK)
    {
        gui_link_t inner;
        if (link_read(path, &inner))
            *link = inner;
    }
    else
        text_copy(link->name, path_name(path), sizeof(link->name));
}

/* Shortcut names stay unique in their folder: a second "Viewer" becomes "Viewer 2". */

#define LINK_NAME_LIMIT 128

static uint32_t link_names[LINK_NAME_LIMIT]; /* hashes of the names already there */
static unsigned link_name_count;
static const char *link_folder;

static uint32_t name_hash(const char *text)
{
    uint32_t hash = 2166136261u;
    for (; *text; ++text)
        hash = (hash ^ (uint8_t)text_upper(*text)) * 16777619u;
    return hash;
}

static void link_name_visit(const fat32_entry_t *entry)
{
    char path[PATH_CAPACITY];
    gui_link_t other;
    if (!entry->directory && link_name_count < LINK_NAME_LIMIT && file_kind(entry->name, false) == KIND_LINK &&
        path_child(path, link_folder, entry->name) && link_read(path, &other))
        link_names[link_name_count++] = name_hash(other.name);
}

static bool link_name_taken(const char *name)
{
    uint32_t hash = name_hash(name);
    for (unsigned i = 0; i < link_name_count; ++i)
        if (link_names[i] == hash)
            return true;
    return false;
}

static void unique_link_name(const char *folder, char *name)
{
    link_folder = folder;
    link_name_count = 0;
    (void)app_api->list(folder, link_name_visit);
    if (!link_name_taken(name))
        return;
    char base[GUI_TITLE_CAPACITY - 4];
    text_copy(base, name, sizeof(base));
    for (uint32_t number = 2; number < 100; ++number)
    {
        text_append_number(text_append(text_append(name, base), " "), number);
        if (!link_name_taken(name))
            return;
    }
}

bool link_create(const char *folder, const gui_link_t *link, char *final_path)
{
    gui_link_t named = *link;
    unique_link_name(folder, named.name);
    /* the name of the target without its type: SETUP.LNK, My notes.lnk */
    char wanted[NAME_CAPACITY];
    const char *name = text_same(link->target, "/") ? "DISK" : path_name(link->target);
    unsigned length = 0;
    const char *dot = 0;
    for (const char *c = name + 1; *c; ++c)
        if (*c == '.')
            dot = c;
    bool lower = false;
    for (; name[length] && name + length != dot && length < NAME_CAPACITY - 5; ++length)
    {
        wanted[length] = name[length];
        lower |= name[length] >= 'a' && name[length] <= 'z';
    }
    text_copy(wanted + length, lower ? ".lnk" : ".LNK", sizeof(wanted) - length);
    char free_name[NAME_CAPACITY];
    char path[PATH_CAPACITY];
    if (!file_free_long_name(folder, wanted, free_name) || !path_child(path, folder, free_name) ||
        !link_write(path, &named))
        return false;
    if (final_path)
        text_copy(final_path, path, PATH_CAPACITY);
    return true;
}
