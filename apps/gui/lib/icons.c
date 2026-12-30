#include "gui.h"

/* Icons in the text files of /GUI/Icons: "icon NAME", "color K RRGGBB" lines and rows of
   characters between | marks. An icon is as large as its rows are many (up to 32); a file may
   hold one name in several sizes. Lines that are none of these go to the system log. */

static gui_icon_text_t reading;
static const char *reading_path;
static bool open_icon;
static void (*deliver)(const gui_icon_text_t *icon);

static void finish(void)
{
    if (open_icon && reading.size)
        deliver(&reading);
    open_icon = false;
}

static void icon_line(char *line)
{
    char *cursor = line;
    if (line[0] == '|')
    {
        unsigned length = 1;
        while (line[length] && line[length] != '|')
            ++length;
        if (!open_icon || line[length] != '|' || reading.size == GUI_ICON_LIMIT || length > GUI_ICON_LIMIT + 1)
        {
            gui_data_problem(reading_path, "a row outside an icon, without its closing |, or over 32 pixels; skipped");
            return;
        }
        char *row = reading.rows[reading.size++];
        for (unsigned i = 0; i < GUI_ICON_LIMIT; ++i)
            row[i] = i + 1 < length ? line[i + 1] : ' ';
        return;
    }
    char *word = text_word(&cursor);
    if (text_same_nocase(word, "icon"))
    {
        finish();
        reading = (gui_icon_text_t){0};
        text_copy(reading.name, text_word(&cursor), sizeof(reading.name));
        open_icon = reading.name[0] != '\0';
    }
    else if (open_icon && text_same_nocase(word, "color") &&
             reading.key_count < sizeof(reading.keys))
    {
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        char key = *cursor;
        if (!key || key == ' ' || cursor[1] != ' ')
        {
            gui_data_problem(reading_path, "a color is not understood (color K RRGGBB); skipped");
            return;
        }
        cursor += 2;
        uint32_t color;
        if (!text_parse_hex(text_word(&cursor), &color) || color > 0xFFFFFFu)
        {
            gui_data_problem(reading_path, "a color is not understood (color K RRGGBB); skipped");
            return;
        }
        reading.keys[reading.key_count] = key;
        reading.colors[reading.key_count++] = color;
    }
    else if (word[0] && word[0] != '#' && !text_same_nocase(word, "color"))
        gui_data_problem(reading_path, "not understood; skipped");
}

/* Colour icons: NAME.SIC files of an icon set ("SYIC", u16 count, then u16 size and size*size
   pixels 0xAARRGGBB for each size; tools/make_sic.py). One size is read at a time, shrunk to
   the size drawn if it differs, and kept in a block of shared memory made at the first
   colour icon (the program's own memory has no room); when the block is full it starts over.
   Icons the set does not have are remembered too, so a paint does not look for them again. */
#define COLOR_MEMORY (128u * 1024u)
#define COLOR_SLOTS 96u
#define COLOR_LARGEST 160 /* drawn (SYStore's logos of drivers are 146) */
#define COLOR_SOURCE 64    /* in a file */

typedef struct
{
    uint32_t hash; /* of the file's name */
    uint16_t size;
    bool found;
    uint32_t at; /* in words of the block */
} color_slot_t;

static uint32_t *color_memory;
static bool color_failed;
static uint32_t color_used;
static color_slot_t color_slots[COLOR_SLOTS];
static unsigned color_count;
static char color_set[sizeof(gui_settings.icon_set)];

static uint32_t color_hash(const char *file, int size)
{
    uint32_t hash = 2166136261u ^ (uint32_t)size;
    for (; *file; ++file)
        hash = (hash ^ (uint8_t)*file) * 16777619u;
    return hash;
}

/* The program's name as its file: the first 8 letters and digits in upper case */
static void color_icon_file(char *file, const char *name)
{
    unsigned n = 0;
    for (; *name && n < 8; ++name)
    {
        char c = *name;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            file[n++] = (char)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
    }
    file[n] = '\0';
}

/* Shrinks a square of from pixels to size (box filter over premultiplied colors) */
static void color_shrink(const uint32_t *source, int from, uint32_t *target, int size)
{
    for (int row = 0; row < size; ++row)
        for (int column = 0; column < size; ++column)
        {
            int y0 = row * from / size, y1 = (row + 1) * from / size;
            int x0 = column * from / size, x1 = (column + 1) * from / size;
            if (y1 <= y0)
                y1 = y0 + 1;
            if (x1 <= x0)
                x1 = x0 + 1;
            uint32_t a = 0, r = 0, g = 0, b = 0, n = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x)
                {
                    uint32_t p = source[y * from + x], pa = p >> 24;
                    a += pa;
                    r += (p >> 16 & 255u) * pa;
                    g += (p >> 8 & 255u) * pa;
                    b += (p & 255u) * pa;
                    ++n;
                }
            target[row * size + column] =
                a ? (a / n) << 24 | (r / a) << 16 | (g / a) << 8 | b / a : 0;
        }
}

/* Grows a square of from pixels to size: bilinear over premultiplied colors, so that a large
   logo has no steps. The source lies after the target in the block, never under it. */
static void color_grow(const uint32_t *source, int from, uint32_t *target, int size)
{
    for (int row = 0; row < size; ++row)
    {
        /* the pixel's middle in the source, in 1/256 of a pixel */
        int fy = ((2 * row + 1) * from * 256 / (2 * size)) - 128;
        fy = fy < 0 ? 0 : fy;
        int y0 = fy >> 8, y1 = y0 + 1 < from ? y0 + 1 : y0;
        uint32_t wy = (uint32_t)(fy & 255);
        for (int column = 0; column < size; ++column)
        {
            int fx = ((2 * column + 1) * from * 256 / (2 * size)) - 128;
            fx = fx < 0 ? 0 : fx;
            int x0 = fx >> 8, x1 = x0 + 1 < from ? x0 + 1 : x0;
            uint32_t wx = (uint32_t)(fx & 255);
            const uint32_t corners[4] = {source[y0 * from + x0], source[y0 * from + x1], source[y1 * from + x0],
                                         source[y1 * from + x1]};
            const uint32_t weights[4] = {(256u - wx) * (256u - wy), wx * (256u - wy), (256u - wx) * wy, wx * wy};
            uint32_t a = 0, r = 0, g = 0, b = 0;
            for (int k = 0; k < 4; ++k)
            {
                uint32_t p = corners[k], pa = (p >> 24) * weights[k] >> 8; /* alpha in 1/256 */
                a += pa;
                r += (p >> 16 & 255u) * pa >> 8;
                g += (p >> 8 & 255u) * pa >> 8;
                b += (p & 255u) * pa >> 8;
            }
            /* a in 1/256 of alpha: back to straight colors */
            if (a < 256u)
            {
                target[row * size + column] = 0;
                continue;
            }
            uint32_t sr = r * 256u / a, sg = g * 256u / a, sb = b * 256u / a;
            target[row * size + column] = (a >> 8) << 24 | (sr > 255u ? 255u : sr) << 16 |
                                          (sg > 255u ? 255u : sg) << 8 | (sb > 255u ? 255u : sb);
        }
    }
}

/* Reads the nearest size not smaller than wanted (else the largest) and makes it wanted
   pixels wide at the end of the block; false when the file is not an icon */
static bool color_load(const char *path, int wanted, uint32_t at)
{
    uint8_t header[6];
    uint32_t count = 0;
    if (app_api->read_at(path, 0, header, sizeof(header), &count) != FAT32_OK || count != sizeof(header) ||
        header[0] != 'S' || header[1] != 'Y' || header[2] != 'I' || header[3] != 'C')
        return false;
    unsigned entries = (unsigned)header[4] | (unsigned)header[5] << 8;
    uint32_t offset = 6, best_offset = 0;
    int best = 0;
    for (unsigned i = 0; i < entries && i < 8; ++i)
    {
        uint8_t size_bytes[2];
        if (app_api->read_at(path, offset, size_bytes, 2, &count) != FAT32_OK || count != 2)
            return false;
        int size = size_bytes[0] | size_bytes[1] << 8;
        if (size < 1 || size > COLOR_SOURCE)
            return false;
        bool better = !best || (best < wanted ? size > best : size >= wanted && size < best);
        if (better)
        {
            best = size;
            best_offset = offset + 2;
        }
        offset += 2u + (uint32_t)size * (uint32_t)size * 4u;
    }
    uint32_t words = (uint32_t)wanted * (uint32_t)wanted, source_words = (uint32_t)best * (uint32_t)best;
    if (!best || at + words + source_words > COLOR_MEMORY / 4u)
        return false;
    uint32_t *source = color_memory + at + (best == wanted ? 0u : words);
    if (app_api->read_at(path, best_offset, (uint8_t *)source, source_words * 4u, &count) != FAT32_OK ||
        count != source_words * 4u)
        return false;
    if (best != wanted)
    {
        if (best > wanted)
            color_shrink(source, best, color_memory + at, wanted);
        else
            color_grow(source, best, color_memory + at, wanted);
    }
    return true;
}

bool gui_color_icon_file(int x, int y, const char *file, int size, bool dimmed)
{
    if (!gui_settings.icon_set[0] || !file[0] || size < 4 || size > COLOR_LARGEST || color_failed)
        return false;
    if (!text_same(color_set, gui_settings.icon_set))
    {
        text_copy(color_set, gui_settings.icon_set, sizeof(color_set));
        color_count = 0;
        color_used = 0;
    }
    uint32_t hash = color_hash(file, size);
    color_slot_t *slot = 0;
    for (unsigned i = 0; i < color_count && !slot; ++i)
        if (color_slots[i].hash == hash && color_slots[i].size == size)
            slot = &color_slots[i];
    if (!slot)
    {
        if (!color_memory)
        {
            uintptr_t address = 0;
            if (app_api->shm_create(COLOR_MEMORY, 0, &address) < 0)
            {
                color_failed = true;
                return false;
            }
            color_memory = (uint32_t *)address;
            gfx_record_stable(color_memory, COLOR_MEMORY); /* draw lists point at the icons */
        }
        uint32_t words = (uint32_t)size * (uint32_t)size;
        /* full: everything goes, the icons of this paint come back one by one */
        if (color_count == COLOR_SLOTS || color_used + words + COLOR_SOURCE * COLOR_SOURCE > COLOR_MEMORY / 4u)
        {
            gfx_record_barrier(); /* recorded commands may still point at them */
            color_count = 0;
            color_used = 0;
        }
        char name[16], path[PATH_CAPACITY], folder[PATH_CAPACITY];
        text_append(text_append(name, file), ".SIC");
        text_append(text_append(folder, GUI_ICONS_FOLDER), gui_settings.icon_set);
        slot = &color_slots[color_count++];
        *slot = (color_slot_t){.hash = hash, .size = (uint16_t)size, .at = color_used};
        slot->found = path_child(path, folder, name) && color_load(path, size, color_used);
        if (slot->found)
            color_used += words;
    }
    if (!slot->found)
        return false;
    gfx_argb(x, y, color_memory + slot->at, size, size, dimmed ? 120u : 255u);
    return true;
}

bool gui_color_icon(int x, int y, const char *name, int size, bool dimmed)
{
    char file[12];
    color_icon_file(file, name);
    return gui_color_icon_file(x, y, file, size, dimmed);
}

void gui_icon_path(char *path, const char *file)
{
    if (gui_settings.icon_set[0])
    {
        char folder[PATH_CAPACITY];
        text_append(text_append(folder, GUI_ICONS_FOLDER), gui_settings.icon_set);
        if (path_child(path, folder, file) && file_exists(path, 0))
            return;
    }
    text_append(text_append(path, GUI_ICONS_FOLDER), file);
}

void gui_icon_draw(int x, int y, const gui_icon_text_t *icon, int size)
{
    int own = (int)icon->size;
    if (own <= 0 || size <= 0)
        return;
    for (int row = 0; row < size; ++row)
    {
        const char *pixels = icon->rows[row * own / size];
        /* runs of one color in a row are one fill */
        for (int column = 0; column < size;)
        {
            char key = pixels[column * own / size];
            int end = column + 1;
            while (end < size && pixels[end * own / size] == key)
                ++end;
            for (unsigned k = 0; k < icon->key_count; ++k)
                if (icon->keys[k] == key && key != ' ')
                {
                    gfx_fill(x + column, y + row, end - column, 1, icon->colors[k]);
                    break;
                }
            column = end;
        }
    }
}

bool gui_icon_file(const char *path, void (*found)(const gui_icon_text_t *icon))
{
    deliver = found;
    reading_path = path;
    open_icon = false;
    bool read = gui_data_lines(path, icon_line);
    finish();
    return read;
}
