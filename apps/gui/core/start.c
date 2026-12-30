#include "lib/region.h"
#include "accounts.h"
#include "gui.h"
#include "ui.h"
#include "calc.h"

/* /GUI/Core/Start.bin: the Start panel, one card of frosted glass over the Start button.
     - the search field at the top: typing anywhere searches the programs and entries;
     - Pinned: the entries and folders of /GUI/START.CFG as a grid of icons. Entries are
       dragged to other places, into folders (held over a folder, it opens), onto the desktop
       or the taskbar; files dropped here become entries. A folder opens inside the panel;
     - All programs: /GUI/Apps in name order with their first letters;
     - at the bottom the account (Accounts, Log out) and the power button (Shut down, Restart,
       Log out), which ask the session leader (GUI_MSG_POWER).
   The compositor grows the card out of the Start button (GUI_REQ_ANCHOR). The right button renames,
   removes and makes folders. A number argument centers it over that x.
     - Recent, under Pinned: the files and programs opened last (gui_recent, RECENT= in
       SETUP.CFG);
     - the search finds programs, entries, pages of Setup and works out sums (12*7+1), which
       Enter copies;
     - lists and the grid glide with the wheel and bounce at their ends, and the light under
       the pointer flows from one tile or row to the next. */

#define CARD_RADIUS 20
#define SHADE 18         /* room for the shadow around the card */
#define PAD 18
#define SEARCH_H 36
#define HEADER_H 28
#define ROW_H 34         /* All programs and the search results */
#define BOTTOM_H 58
#define SCREEN_MARGIN 8
#define DRAG_DISTANCE 5
#define EXPAND_MS 650u
#define VIEW_MS 240u
#define TILE_LIMIT ((int)(START_ITEM_LIMIT + START_FOLDER_LIMIT))
#define LIST_LIMIT ((int)(GUI_PROGRAM_LIMIT + START_ITEM_LIMIT + 32))
#define SEARCH_CAPACITY 48
#define GLASS 205u
#define RECENT_SHOWN 4  /* two rows of two, which the card always has room for */
#define RECENT_LIMIT 8  /* with few pinned entries Recent takes the rows they leave */
#define RECENT_ROWS(count) (((count) + 1) / 2)
#define RECENT_H(rows) (HEADER_H + (rows) * ROW_H + 10)

enum
{
    VIEW_PINNED,
    VIEW_FOLDER,
    VIEW_ALL,
    VIEW_SEARCH
};

/* What is under the pointer or chosen */
enum
{
    HIT_NONE,
    HIT_TILE,    /* index: tiles */
    HIT_ROW,     /* index: list */
    HIT_ALL,     /* the All programs button */
    HIT_BACK,
    HIT_ACCOUNT,
    HIT_POWER,
    HIT_SEARCH,
    HIT_RECENT,  /* index: recent */
    HIT_OUTSIDE
};

typedef struct
{
    uint8_t kind;
    int16_t index;
} hit_t;

/* A tile of the grid: a folder (index: its number from 1) or an entry (index: menu.items) */
typedef struct
{
    bool folder;
    int16_t index;
} tile_t;

/* A row of a list: a program (index: programs), an entry, or a first letter */
enum
{
    LINE_PROGRAM,
    LINE_ITEM,
    LINE_LETTER,
    LINE_SETTING, /* index: setting_pages */
    LINE_SUM      /* the result of a sum typed into the search */
};

typedef struct
{
    uint8_t kind;
    int16_t index;
    int16_t score;
    char letter;
} line_t;

typedef struct
{
    char path[PATH_CAPACITY];
    app_info_t info;
    int kind;
    bool runs;
} info_t;
#define INFO_LIMIT 48

static start_menu_t menu;
static gui_program_t programs[GUI_PROGRAM_LIMIT];
static int program_count;
static info_t infos[INFO_LIMIT];
static unsigned info_next;

static tile_t tiles[TILE_LIMIT];
static int tile_count;
static line_t lines[LIST_LIMIT];
static int line_count;

static int view = VIEW_PINNED, old_view = -1;
static unsigned open_folder; /* VIEW_FOLDER: its number from 1 */
static int scroll;           /* rows of the grid, or lines of a list, scrolled away */
static glide_t glide;        /* where the body shows now, in pixels: it glides towards scroll */
static uint32_t glide_at;
/* The light under the pointer flows between tiles and rows */
static spring_t light_x, light_y, light_w, light_h;
static bool light_shown;
static rect_t light_painted; /* where the light was drawn last, in card places */
static bool light_was_painted;
static char recent[RECENT_LIMIT][PATH_CAPACITY];
static int recent_count;
static char sum_text[40]; /* "= 91" while the search is a sum */
static char search[SEARCH_CAPACITY];
static hit_t hover = {HIT_NONE, 0}, pressed = {HIT_NONE, 0};
static int chosen = -1; /* the tile or line chosen with the keyboard */
static bool power_chosen; /* Up with nothing chosen goes to the power button */
static int press_x, press_y;
static bool dragging, folder_moving;
static int drag_index = -1; /* the entry dragged from here */
static hit_t drop_at = {HIT_NONE, 0};
static bool drop_after;
static uint32_t drop_since;
static const char *error;

/* Places: the window holds the card and room for its shadow */
static int window_x, window_y, window_w, window_h;
/* Where the card is in the window and how round: SHADE from each side for its shadow, or, with
   the flat taskbar, square and touching the screen side and the taskbar */
static int card_x = SHADE, card_y = SHADE, card_radius = CARD_RADIUS;
static int card_w, card_h;
static int screen_w, screen_h;
static uint32_t leader;
static account_info_t self;
static bool accounts;

/* The look is drawn into frame and copied into the window */
static uint32_t *frame, *old_frame;
static bool frame_stale = true;
/* Only this part of the frame is old (window places): the light under the pointer moved. Drawing
   the whole card for each step of the light's spring made the pointer stutter on slow
   computers. */
static rect_t stale_part;
static uint32_t view_at;
static int view_direction;

/* Targets */

static const info_t *info_for(const char *path)
{
    for (unsigned i = 0; i < INFO_LIMIT; ++i)
        if (infos[i].path[0] && text_same_nocase(infos[i].path, path))
            return &infos[i];
    info_t *info = &infos[info_next++ % INFO_LIMIT];
    text_copy(info->path, path, sizeof(info->path));
    bool directory = false;
    bool exists = text_same(path, "/") || file_exists(path, &directory);
    info->kind = text_same(path, "/") || directory ? KIND_FOLDER : file_kind(path_name(path), false);
    info->info = *gui_default_icon();
    info->runs = info->kind == KIND_PROGRAM ? gui_program_info(path, &info->info) : exists;
    return info;
}

/* Names of entries that carry the program's own English name are shown translated */
static const char *item_name(const start_item_t *item)
{
    const info_t *info = info_for(item->target);
    if (info->kind == KIND_PROGRAM && (!item->name[0] || text_same(item->name, info->info.name)))
        return tr(info->info.name);
    return item->name[0] ? tr(item->name) : path_name(item->target);
}

static const char *program_name(int index)
{
    return programs[index].info.name[0] ? tr(programs[index].info.name) : path_name(programs[index].path);
}

/* Geometry, in card places (the card is at card_x, card_y in the window) */

/* Setup's Start page: Wide menu gives six columns, Small icons a tighter grid */
static int columns(void)
{
    return gui_settings.start_wide ? 6 : 5;
}

static int cell_h(void)
{
    return gui_settings.small_start_icons ? 70 : 84;
}

static int cell_w(void)
{
    return (card_w - 2 * PAD) / columns();
}

static int header_y(void)
{
    return PAD + SEARCH_H + 12;
}

static int body_y(void)
{
    return header_y() + HEADER_H + 8;
}

/* The rows of Recent: two (or one) as the card was sized for, more when Pinned leaves rows free */
static int recent_rows(void)
{
    if (view != VIEW_PINNED || !recent_count)
        return 0;
    int least = RECENT_ROWS(recent_count < RECENT_SHOWN ? recent_count : RECENT_SHOWN);
    int pinned = (tile_count + columns() - 1) / columns();
    int free_h = card_h - BOTTOM_H - 8 - body_y() - (pinned > 2 ? pinned : 2) * cell_h() - RECENT_H(0);
    int rows = free_h / ROW_H;
    if (rows > RECENT_ROWS(recent_count))
        rows = RECENT_ROWS(recent_count);
    return rows > least ? rows : least;
}

static int recent_room(void)
{
    int rows = recent_rows();
    return rows ? RECENT_H(rows) : 0;
}

/* How many of the recent files and programs show */
static int recent_shown(void)
{
    int shown = recent_rows() * 2;
    return shown < recent_count ? shown : recent_count;
}

static int body_h(void)
{
    return card_h - BOTTOM_H - 8 - body_y() - recent_room();
}

static int visible_rows(void)
{
    int rows = body_h() / cell_h();
    return rows < 1 ? 1 : rows;
}

static int visible_lines(void)
{
    int rows = body_h() / ROW_H;
    return rows < 1 ? 1 : rows;
}

static bool is_list(void);

/* The pixels the body is scrolled by now */
static int offset(void)
{
    return glide_offset(&glide);
}

static int unit(void)
{
    return is_list() ? ROW_H : cell_h();
}

static rect_t tile_rect(int index)
{
    int row = index / columns(), column = index % columns();
    return (rect_t){PAD + column * cell_w(), body_y() + row * cell_h() - offset(), cell_w(), cell_h()};
}

static rect_t line_rect(int index)
{
    return (rect_t){PAD - 6, body_y() + index * ROW_H - offset(), card_w - 2 * PAD + 12, ROW_H};
}

/* The body glides to scroll (whole rows or lines) */
static void scroll_glide(void)
{
    glide_to(&glide, scroll * unit());
    glide_at = app_api->milliseconds();
}

static rect_t recent_rect(int index)
{
    int top = body_y() + body_h() + 8 + HEADER_H;
    int width = (card_w - 2 * PAD) / 2;
    return (rect_t){PAD - 6 + (index % 2) * (width + 6), top + (index / 2) * ROW_H, width, ROW_H};
}

static rect_t search_rect(void)
{
    return (rect_t){PAD, PAD, card_w - 2 * PAD, SEARCH_H};
}

static rect_t all_rect(void)
{
    const char *label = view == VIEW_PINNED ? tr("All programs") : tr("Back");
    int width = gfx_text_width(label) + 40;
    return (rect_t){card_w - PAD - width, header_y(), width, HEADER_H};
}

static rect_t back_rect(void)
{
    return (rect_t){PAD - 4, header_y(), HEADER_H, HEADER_H};
}

static rect_t account_rect(void)
{
    const char *name = self.name;
    int width = 30 + 10 + gfx_text_width(name) + 22;
    if (width > card_w / 2)
        width = card_w / 2;
    return (rect_t){PAD - 6, card_h - BOTTOM_H + (BOTTOM_H - 40) / 2, width, 40};
}

static rect_t power_rect(void)
{
    return (rect_t){card_w - PAD - 36, card_h - BOTTOM_H + (BOTTOM_H - 36) / 2, 36, 36};
}

static bool is_list(void)
{
    return view == VIEW_ALL || view == VIEW_SEARCH;
}

static int item_count(void)
{
    return is_list() ? line_count : tile_count;
}

/* Contents */

static void build_tiles(void)
{
    tile_count = 0;
    if (view == VIEW_PINNED)
        for (unsigned folder = 1; folder <= menu.folder_count && tile_count < TILE_LIMIT; ++folder)
            tiles[tile_count++] = (tile_t){true, (int16_t)folder};
    unsigned folder = view == VIEW_FOLDER ? open_folder : 0;
    for (unsigned i = 0; i < menu.item_count && tile_count < TILE_LIMIT; ++i)
        if (menu.items[i].folder == folder)
            tiles[tile_count++] = (tile_t){false, (int16_t)i};
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static void build_all(void)
{
    static int order[GUI_PROGRAM_LIMIT];
    int count = 0;
    for (int i = 0; i < program_count; ++i)
    {
        int at = count++;
        while (at > 0 && text_compare_nocase(program_name(order[at - 1]), program_name(i)) > 0)
        {
            order[at] = order[at - 1];
            --at;
        }
        order[at] = i;
    }
    line_count = 0;
    char letter = 0;
    for (int i = 0; i < count && line_count + 2 < LIST_LIMIT; ++i)
    {
        char first = upper(program_name(order[i])[0]);
        if ((unsigned char)first >= 0x80)
            first = '#';
        if (first != letter)
        {
            letter = first;
            lines[line_count++] = (line_t){.kind = LINE_LETTER, .letter = first};
        }
        lines[line_count++] = (line_t){.kind = LINE_PROGRAM, .index = (int16_t)order[i]};
    }
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* -1 when the text does not hold the search; 0 when it starts with it, 1 when a word does */
static int match(const char *text, const char *wanted)
{
    for (int at = 0; text[at]; ++at)
    {
        int i = 0;
        while (wanted[i] && lower(text[at + i]) == lower(wanted[i]))
            ++i;
        if (!wanted[i])
            return at == 0 ? 0 : text[at - 1] == ' ' ? 1 : 2;
    }
    return -1;
}

static int best(int a, int b)
{
    return a < 0 ? b : b < 0 ? a : a < b ? a : b;
}

static void add_found(uint8_t kind, int index, int score)
{
    if (line_count >= LIST_LIMIT)
        return;
    int at = line_count++;
    while (at > 0 && lines[at - 1].score > score)
    {
        lines[at] = lines[at - 1];
        --at;
    }
    lines[at] = (line_t){.kind = kind, .index = (int16_t)index, .score = (int16_t)score};
}

/* Pages of Setup the search finds, with words in English and Polish */
static const struct
{
    const char *title, *page, *words;
} setting_pages[] = {
    {"Display", "display", "screen resolution size monitor power battery lid sleep ekran rozdzielczosc zasilanie bateria pokrywa"},
    {"Appearance", "appearance",
     "theme colors accent dark light animations speed frame counter wyglad motyw kolory animacje"},
    {"Liquid Glass", "appearance", "glass lens blur refraction transparency effects szklo rozmycie efekty"},
    {"Desktop", "desktop", "wallpaper picture icons screen saver hot corners pulpit tapeta ikony wygaszacz"},
    {"Taskbar", "taskbar", "clock pinned battery autohide pasek zadan zegar bateria"},
    {"Sound", "sound", "volume mute speaker dzwiek glosnosc"},
    {"Start menu", "start", "pinned folders recent menu start ostatnie"},
    {"Windows", "windows", "snap shadows placement okna cienie"},
    {"Programs", "programs", "open with default startup programy otwieraj"},
    {"Shortcuts", "shortcuts", "keys keyboard skroty klawisze"},
    {"Internet", "internet", "network address dns dhcp ip siec adres"},
    {"Region", "region", "language keyboard time zone date polish jezyk klawiatura strefa czasowa data"},
};

/* "= 91" when the search is a sum (calc.c) */
static bool make_sum(void)
{
    int64_t value;
    sum_text[0] = '\0';
    if (!calc_eval(search, &value))
        return false;
    calc_format(value, text_append(sum_text, "= "), sizeof(sum_text) - 2);
    return true;
}

static void build_search(void)
{
    line_count = 0;
    if (make_sum())
        add_found(LINE_SUM, 0, -1);
    for (int i = 0; i < (int)(sizeof(setting_pages) / sizeof(setting_pages[0])); ++i)
    {
        int score = best(best(match(tr(setting_pages[i].title), search), match(setting_pages[i].title, search)),
                         match(setting_pages[i].words, search));
        if (score >= 0)
            add_found(LINE_SETTING, i, score + 2);
    }
    for (int i = 0; i < program_count; ++i)
    {
        int score = best(best(match(program_name(i), search), match(programs[i].info.name, search)),
                         match(path_name(programs[i].path), search));
        if (score >= 0)
            add_found(LINE_PROGRAM, i, score);
    }
    /* entries that are not programs of /GUI/Apps: files, folders, programs elsewhere */
    for (unsigned i = 0; i < menu.item_count; ++i)
    {
        bool listed = false;
        for (int p = 0; p < program_count && !listed; ++p)
            listed = text_same_nocase(programs[p].path, menu.items[i].target);
        int score = best(match(item_name(&menu.items[i]), search), match(menu.items[i].name, search));
        if (!listed && score >= 0)
            add_found(LINE_ITEM, (int)i, score + 1);
    }
}

static void build(void)
{
    if (view == VIEW_FOLDER && (!open_folder || open_folder > menu.folder_count))
        view = VIEW_PINNED;
    if (view == VIEW_ALL)
        build_all();
    else if (view == VIEW_SEARCH)
        build_search();
    else
        build_tiles();
    int limit = is_list() ? line_count - visible_lines()
                          : (tile_count + columns() - 1) / columns() - visible_rows();
    if (scroll > limit)
        scroll = limit;
    if (scroll < 0)
        scroll = 0;
    glide_set_limit(&glide, (limit > 0 ? limit : 0) * unit());
    if (!glide.moving && glide_offset(&glide) != scroll * unit())
        glide_jump(&glide, scroll * unit());
    if (chosen >= item_count())
        chosen = item_count() - 1;
    if (view == VIEW_SEARCH && chosen < 0 && line_count)
        chosen = 0;
}

static void changed(void)
{
    frame_stale = true;
    gui_refresh();
}

static void rebuild(void)
{
    build();
    changed();
}

/* Changing the view keeps a picture of the old one, which the new one slides over */
static void set_view(int to, int direction)
{
    if (frame && old_frame)
        for (int i = 0; i < window_w * window_h; ++i)
            old_frame[i] = frame[i];
    old_view = view;
    view = to;
    view_at = app_api->milliseconds();
    view_direction = direction;
    scroll = 0;
    glide = (glide_t){0};
    light_shown = false;
    chosen = -1;
    hover = (hit_t){HIT_NONE, 0};
    build();
    gui_set_tick(16);
    changed();
}

/* Drawing */

static uint32_t ink(void)
{
    return theme->bar_text;
}

static uint32_t dim(void)
{
    return theme->bar_dim;
}

static void light(rect_t area, int radius)
{
    gfx_soft_round(area.x, area.y, area.w, area.h, radius, theme->task_hover, 255);
}

static bool same_hit(hit_t a, uint8_t kind, int index)
{
    return a.kind == kind && a.index == index;
}

static void draw_chevron(int cx, int cy, int direction, uint32_t color)
{
    gfx_soft_line((cx - 2 * direction) * 16, (cy - 5) * 16, (cx + 3 * direction) * 16, cy * 16, 30, color, 255);
    gfx_soft_line((cx + 3 * direction) * 16, cy * 16, (cx - 2 * direction) * 16, (cy + 5) * 16, 30, color, 255);
}

static void draw_search(void)
{
    rect_t area = search_rect();
    bool lit = same_hit(hover, HIT_SEARCH, 0);
    if (gui_panel_flat()) /* square and without an outline; typing shows a line in the accent below */
    {
        gfx_soft_round(area.x, area.y, area.w, area.h, 0, theme->task, lit ? 255 : 220);
        if (search[0])
            gfx_soft_round(area.x, area.y + area.h - 2, area.w, 2, 0, theme->accent, 255);
    }
    else
    {
        gfx_soft_round(area.x, area.y, area.w, area.h, area.h / 2, theme->task, lit ? 255 : 220);
        gfx_soft_edge(area.x, area.y, area.w, area.h, area.h / 2, search[0] ? theme->accent : theme->bar_edge,
                      search[0] ? 255 : 160);
    }
    /* the magnifier */
    int mx = area.x + 20, my = area.y + area.h / 2 - 1;
    for (int i = 0; i < 16; ++i)
    {
        static const int8_t ring[16][2] = {{5, 0}, {5, 2}, {4, 4}, {2, 5}, {0, 5}, {-2, 5}, {-4, 4}, {-5, 2},
                                           {-5, 0}, {-5, -2}, {-4, -4}, {-2, -5}, {0, -5}, {2, -5}, {4, -4}, {5, -2}};
        int j = (i + 1) % 16;
        gfx_soft_line((mx + ring[i][0]) * 16, (my + ring[i][1]) * 16, (mx + ring[j][0]) * 16, (my + ring[j][1]) * 16,
                      24, dim(), 255);
    }
    gfx_soft_line((mx + 4) * 16, (my + 4) * 16, (mx + 8) * 16, (my + 8) * 16, 30, dim(), 255);
    int tx = area.x + 38, ty = area.y + (area.h - FONT_HEIGHT) / 2;
    if (search[0])
    {
        int end = gfx_text_fit(tx, ty, search, area.w - 56, ink());
        gfx_fill(end + 1, area.y + 9, 2, area.h - 18, theme->accent);
    }
    else
        gfx_text_fit(tx, ty, tr("Search programs"), area.w - 56, dim());
}

static void draw_header(void)
{
    int previous = gfx_font(GFX_FONT_BOLD);
    int y = header_y() + (HEADER_H - FONT_HEIGHT) / 2;
    if (view == VIEW_PINNED || view == VIEW_SEARCH)
        gfx_text(PAD + 2, y, view == VIEW_PINNED ? tr("Pinned") : tr("Best match"), ink());
    else
    {
        rect_t back = back_rect();
        if (same_hit(hover, HIT_BACK, 0))
            light(back, back.h / 2);
        draw_chevron(back.x + back.w / 2, back.y + back.h / 2, -1, ink());
        const char *title = view == VIEW_ALL ? tr("All programs") : tr(menu.folders[open_folder - 1]);
        gfx_text_fit(back.x + back.w + 6, y, title, card_w / 2, ink());
    }
    gfx_font(previous);
    if (view == VIEW_PINNED)
    {
        rect_t all = all_rect();
        bool lit = same_hit(hover, HIT_ALL, 0);
        gfx_soft_round(all.x, all.y, all.w, all.h, all.h / 2, lit ? theme->task_hover : theme->task, 255);
        gfx_text(all.x + 14, all.y + (all.h - FONT_HEIGHT) / 2, tr("All programs"), ink());
        draw_chevron(all.x + all.w - 15, all.y + all.h / 2, 1, ink());
    }
}

/* A folder: a rounded square with the first four icons inside */
static void draw_folder_tile(int x, int y, unsigned folder, bool open)
{
    gfx_soft_round(x, y, 40, 40, 11, open ? theme->accent : theme->task, 255);
    if (!gui_panel_flat())
        gfx_soft_edge(x, y, 40, 40, 11, theme->bar_edge, 160);
    int shown = 0;
    for (unsigned i = 0; i < menu.item_count && shown < 4; ++i)
        if (menu.items[i].folder == folder)
        {
            const info_t *info = info_for(menu.items[i].target);
            int ix = x + 4 + (shown % 2) * 17, iy = y + 4 + (shown / 2) * 17;
            if (info->kind == KIND_PROGRAM)
                gfx_icon_sized(ix, iy, &info->info, 15, !info->runs);
            else
                gfx_file_icon(ix, iy, info->kind, true);
            ++shown;
        }
}

static void draw_tile(int index)
{
    rect_t area = tile_rect(index);
    if (area.y + area.h <= body_y() || area.y >= body_y() + body_h())
        return;
    const tile_t *tile = &tiles[index];
    bool target = drop_at.kind == HIT_TILE && drop_at.index == index;
    rect_t inner = {area.x + 3, area.y + 2, area.w - 6, area.h - 4};
    if (target && tile->folder)
        light(inner, 14);
    if (index == chosen)
        gfx_soft_edge(inner.x, inner.y, inner.w, inner.h, 14, theme->accent, 255);
    int icon_x = area.x + (area.w - 40) / 2, icon_y = area.y + (gui_settings.small_start_icons ? 4 : 10);
    const char *name;
    bool faded = dragging && !tile->folder && tile->index == drag_index;
    if (tile->folder)
    {
        draw_folder_tile(icon_x, icon_y, (unsigned)tile->index, target);
        name = tr(menu.folders[tile->index - 1]);
    }
    else
    {
        const start_item_t *item = &menu.items[tile->index];
        const info_t *info = info_for(item->target);
        if (info->kind == KIND_PROGRAM)
            gfx_icon(icon_x + 4, icon_y + 4, &info->info, !info->runs || faded);
        else
            gfx_file_icon(icon_x + 4, icon_y + 4, info->kind, false);
        name = item_name(item);
    }
    /* the name under the icon, cut to the cell */
    int room = area.w - 10;
    int width = gfx_text_width(name);
    int tx = area.x + (area.w - (width < room ? width : room)) / 2;
    gfx_text_fit(tx, icon_y + 48, name, room, faded ? dim() : ink());
    if (target && !tile->folder)
    {
        int bar_x = drop_after ? area.x + area.w - 2 : area.x;
        gfx_soft_round(bar_x - 1, area.y + 8, 3, area.h - 16, 1, theme->accent, 255);
    }
}

static void draw_line(int index)
{
    rect_t area = line_rect(index);
    if (area.y + area.h <= body_y() || area.y >= body_y() + body_h())
        return;
    const line_t *line = &lines[index];
    if (line->kind == LINE_LETTER)
    {
        char text[2] = {line->letter, 0};
        int previous = gfx_font(GFX_FONT_BOLD);
        gfx_text(area.x + 12, area.y + area.h - FONT_HEIGHT - 6, text, theme->accent);
        gfx_font(previous);
        return;
    }
    if (index == chosen && view == VIEW_SEARCH)
        gfx_soft_edge(area.x, area.y + 1, area.w, area.h - 2, 10, theme->accent, 255);
    int icon_y = area.y + (area.h - 16) / 2;
    const char *name, *note = "";
    if (line->kind == LINE_SUM)
    {
        /* a round "=" badge and the result */
        gfx_soft_round(area.x + 8, icon_y - 2, 20, 20, 10, theme->accent, 255);
        gfx_text(area.x + 14, icon_y, "=", theme->on_accent);
        name = sum_text;
        note = tr("Enter copies");
    }
    else if (line->kind == LINE_SETTING)
    {
        static app_info_t setup;
        static bool setup_known;
        if (!setup_known)
            setup_known = gui_program_info(GUI_SETUP, &setup);
        if (setup_known)
            gfx_icon_small(area.x + 10, icon_y, &setup, false);
        name = tr(setting_pages[line->index].title);
        note = tr("Settings");
    }
    else if (line->kind == LINE_PROGRAM)
    {
        gfx_icon_small(area.x + 10, icon_y, &programs[line->index].info, !programs[line->index].runs);
        name = program_name(line->index);
        note = view == VIEW_SEARCH ? tr("Program") : "";
    }
    else
    {
        const start_item_t *item = &menu.items[line->index];
        const info_t *info = info_for(item->target);
        if (info->kind == KIND_PROGRAM)
            gfx_icon_small(area.x + 10, icon_y, &info->info, !info->runs);
        else
            gfx_file_icon(area.x + 10, icon_y, info->kind, true);
        name = item_name(item);
        note = item->target;
    }
    int ty = area.y + (area.h - FONT_HEIGHT) / 2;
    int note_room = note[0] ? area.w / 3 : 0;
    gfx_text_fit(area.x + 36, ty, name, area.w - 46 - note_room, ink());
    if (note[0])
        gfx_text_fit(area.x + area.w - note_room - 8, ty, note, note_room, dim());
}

/* Recent: the files and programs opened last, two to a row */
static void draw_recent(void)
{
    int top = body_y() + body_h() + 8;
    gfx_fill(14, top - 4, card_w - 28, 1, theme->bar_edge);
    int previous = gfx_font(GFX_FONT_BOLD);
    gfx_text(PAD + 2, top + (HEADER_H - FONT_HEIGHT) / 2, tr("Recent"), ink());
    gfx_font(previous);
    for (int i = 0; i < recent_shown(); ++i)
    {
        rect_t area = recent_rect(i);
        if (same_hit(hover, HIT_RECENT, i))
            light((rect_t){area.x, area.y + 1, area.w, area.h - 2}, 10);
        const info_t *info = info_for(recent[i]);
        int icon_y = area.y + (area.h - 16) / 2;
        if (info->kind == KIND_PROGRAM)
            gfx_icon_small(area.x + 8, icon_y, &info->info, false);
        else
            gfx_file_icon(area.x + 8, icon_y, info->kind, true);
        const char *name = info->kind == KIND_PROGRAM && info->info.name[0] ? tr(info->info.name) : path_name(recent[i]);
        gfx_text_fit(area.x + 32, area.y + (area.h - FONT_HEIGHT) / 2, name, area.w - 40, ink());
    }
}

static void draw_body(void)
{
    rect_t clip = gfx_get_clip();
    rect_t body = {0, body_y(), card_w, body_h()};
    rect_t inside = rect_intersection(&clip, &body);
    gfx_set_clip(&inside);
    if (light_shown)
        light((rect_t){spring_value(&light_x), spring_value(&light_y), spring_value(&light_w), spring_value(&light_h)},
              is_list() ? 10 : 14);
    if (is_list())
    {
        if (!line_count)
            gfx_text(PAD + 4, body_y() + 10, tr(view == VIEW_SEARCH ? "Nothing found." : "No programs."), dim());
        int first = offset() > 0 ? offset() / ROW_H : 0;
        for (int i = first; i < line_count && i < first + visible_lines() + 2; ++i)
            draw_line(i);
    }
    else
    {
        if (!tile_count)
            gfx_text(PAD + 4, body_y() + 10,
                     tr(view == VIEW_FOLDER ? "The folder is empty. Drop programs here." : "Drop programs here to pin them."),
                     dim());
        int first = offset() > 0 ? offset() / cell_h() : 0;
        for (int i = first * columns(); i < tile_count && i < (first + visible_rows() + 2) * columns(); ++i)
            draw_tile(i);
    }
    gfx_set_clip(&clip);
    /* a scroll bar when not all fits */
    int total = is_list() ? line_count : (tile_count + columns() - 1) / columns();
    int shown = is_list() ? visible_lines() : visible_rows();
    if (total > shown)
    {
        int track = body_h() - 8;
        int knob = track * shown / total;
        int range = (total - shown) * unit();
        int at = offset() < 0 ? 0 : offset() > range ? range : offset();
        int top = body_y() + 4 + (track - knob) * at / (range > 0 ? range : 1);
        gfx_soft_round(card_w - 8, top, 4, knob, 2, theme->bar_dim, 160);
    }
    if (recent_room())
        draw_recent();
}

static void draw_power_icon(int cx, int cy, uint32_t color)
{
    static const int16_t arc[][2] = {{72, -86}, {97, -56}, {110, -19}, {110, 19}, {97, 56},
                                     {72, 86},  {38, 105}, {0, 112},  {-38, 105}, {-72, 86},
                                     {-97, 56}, {-110, 19}, {-110, -19}, {-97, -56}, {-72, -86}};
    for (unsigned i = 0; i + 1 < sizeof(arc) / sizeof(arc[0]); ++i)
        gfx_soft_line(cx * 16 + arc[i][0], cy * 16 + arc[i][1], cx * 16 + arc[i + 1][0], cy * 16 + arc[i + 1][1], 28,
                      color, 255);
    gfx_soft_line(cx * 16, (cy - 9) * 16, cx * 16, (cy - 1) * 16, 30, color, 255);
}

static void draw_bottom(void)
{
    int top = card_h - BOTTOM_H;
    /* a darker band of glass along the bottom of the card */
    gfx_fill(14, top, card_w - 28, 1, theme->bar_edge);
    rect_t account = account_rect();
    if (same_hit(hover, HIT_ACCOUNT, 0))
        light(account, account.h / 2);
    int ax = account.x + 6, ay = account.y + (account.h - 30) / 2;
    gfx_soft_round(ax, ay, 30, 30, 15, theme->accent, 255);
    char initial[2] = {upper(self.name[0] ? self.name[0] : 's'), 0};
    int previous = gfx_font(GFX_FONT_BOLD);
    gfx_text(ax + (30 - gfx_text_width(initial)) / 2, ay + (30 - FONT_HEIGHT) / 2, initial, theme->on_accent);
    gfx_font(previous);
    gfx_text_fit(ax + 40, account.y + (account.h - FONT_HEIGHT) / 2, accounts ? self.name : "SYtem",
                 account.w - 52, ink());
    rect_t power = power_rect();
    if (same_hit(hover, HIT_POWER, 0) || power_chosen)
        light(power, power.h / 2);
    if (power_chosen)
        gfx_soft_edge(power.x, power.y, power.w, power.h, power.h / 2, theme->accent, 255);
    draw_power_icon(power.x + power.w / 2, power.y + power.h / 2 + 1, ink());
    if (error)
        gfx_text_fit(account.x + account.w + 8, top + (BOTTOM_H - FONT_HEIGHT) / 2, tr(error),
                     power.x - account.x - account.w - 16, theme->error);
}

/* The card is drawn in card places: the window is bound with an offset of card_x, card_y */
static void draw_card(void)
{
    gfx_fill(0, 0, window_w, window_h, PANEL_CLEAR);
    gfx_soft_shadow(card_x, card_y + 4, card_w, card_h, card_radius, 14, 90);
    gfx_soft_round(card_x, card_y, card_w, card_h, card_radius, theme->bar, GLASS);
    if (!gui_panel_flat()) /* the flat taskbar's Start has no outline */
        gfx_soft_edge(card_x, card_y, card_w, card_h, card_radius, theme->bar_edge, 170);
}

/* gfx has no origin: the card's parts are drawn into the frame bound at the card's corner,
   with the stride of the window */
static void paint_frame_part(rect_t part)
{
    rect_t whole = {0, 0, window_w, window_h};
    part = rect_intersection(&part, &whole);
    if (part.w <= 0 || part.h <= 0)
        return;
    gfx_draw_into(frame, window_w, window_h);
    gfx_set_clip(&part);
    draw_card();
    /* the parts: bound at the card's corner, the stride stays the window's */
    gfx_draw_into(frame + card_y * window_w + card_x, window_w, window_h - card_y);
    rect_t card = {0, 0, card_w, card_h};
    rect_t inside = {part.x - card_x, part.y - card_y, part.w, part.h};
    card = rect_intersection(&card, &inside);
    if (card.w <= 0 || card.h <= 0)
        return;
    gfx_set_clip(&card);
    draw_search();
    draw_header();
    draw_body();
    draw_bottom();
}

static void paint_frame(void)
{
    paint_frame_part((rect_t){0, 0, window_w, window_h});
    frame_stale = false;
    stale_part = (rect_t){0, 0, 0, 0};
    light_was_painted = light_shown;
    if (light_shown)
        light_painted = (rect_t){spring_value(&light_x), spring_value(&light_y), spring_value(&light_w),
                                 spring_value(&light_h)};
}

static uint32_t lerp(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
    {
        uint32_t x = a >> shift & 255u, y = b >> shift & 255u;
        out |= ((x * (256u - t) + y * t) >> 8) << shift;
    }
    return out;
}

static unsigned ease_out(uint32_t passed, uint32_t length)
{
    if (passed >= length)
        return 256;
    uint32_t t = passed * 256u / length, u = 256u - t;
    return 256u - u * u / 256u * u / 256u;
}

static void paint(void)
{
    if (!frame)
        return;
    int target_w, target_h;
    uint32_t *window = gfx_target(&target_w, &target_h);
    rect_t clip = gfx_get_clip();
    if (frame_stale)
        paint_frame();
    else if (stale_part.w > 0)
    {
        paint_frame_part(stale_part);
        stale_part = (rect_t){0, 0, 0, 0};
        gfx_draw_into(window, target_w, target_h);
        gfx_set_clip(&clip);
    }
    uint32_t now = app_api->milliseconds();
    /* the compositor grows the card out of the Start button (GUI_REQ_ANCHOR) */
    unsigned slide = old_view >= 0 ? ease_out(now - view_at, VIEW_MS) : 256;
    gui_lens_add(card_x, card_y, card_w, card_h, card_radius, theme->bar, GLASS, GUI_LENS_TONE, 0);
    int body_top = card_y + body_y(), body_bottom = card_y + body_y() + body_h();
    int shift = (int)(256 - slide) * 28 / 256 * view_direction;
    for (int y = clip.y; y < clip.y + clip.h; ++y)
    {
        uint32_t *out = window + y * target_w;
        bool in_body = slide < 256 && y >= body_top && y < body_bottom;
        int sy = y;
        for (int x = clip.x; x < clip.x + clip.w; ++x)
        {
            int sx = x;
            if (sx >= window_w || sy >= window_h)
            {
                out[x] = PANEL_CLEAR;
                continue;
            }
            uint32_t pixel = frame[sy * window_w + sx];
            if (in_body && sx >= card_x + 2 && sx < card_x + card_w - 10)
            {
                /* the new view slides in over the old one, inside the card */
                int nx = sx - shift;
                uint32_t now_pixel = nx >= card_x + 2 && nx < card_x + card_w - 10 ? frame[sy * window_w + nx]
                                                                                 : old_frame[sy * window_w + sx];
                pixel = lerp(old_frame[sy * window_w + sx], now_pixel, slide);
            }
            out[x] = pixel;
        }
    }
}

/* Hits */

static hit_t hit_at(int x, int y)
{
    x -= card_x;
    y -= card_y;
    rect_t card = {0, 0, card_w, card_h};
    if (!rect_contains(&card, x, y))
        return (hit_t){HIT_OUTSIDE, 0};
    rect_t area = search_rect();
    if (rect_contains(&area, x, y))
        return (hit_t){HIT_SEARCH, 0};
    area = all_rect();
    if (view == VIEW_PINNED && rect_contains(&area, x, y))
        return (hit_t){HIT_ALL, 0};
    area = back_rect();
    area.w += 120;
    if ((view == VIEW_FOLDER || view == VIEW_ALL) && rect_contains(&area, x, y))
        return (hit_t){HIT_BACK, 0};
    area = account_rect();
    if (rect_contains(&area, x, y))
        return (hit_t){HIT_ACCOUNT, 0};
    area = power_rect();
    if (rect_contains(&area, x, y))
        return (hit_t){HIT_POWER, 0};
    for (int i = 0; i < recent_shown(); ++i)
    {
        rect_t place = recent_rect(i);
        if (rect_contains(&place, x, y))
            return (hit_t){HIT_RECENT, (int16_t)i};
    }
    if (y < body_y() || y >= body_y() + body_h())
        return (hit_t){HIT_NONE, 0};
    if (is_list())
    {
        int index = (y - body_y() + offset()) / ROW_H;
        if (y - body_y() + offset() < 0)
            return (hit_t){HIT_NONE, 0};
        if (index < line_count && lines[index].kind != LINE_LETTER)
            return (hit_t){HIT_ROW, (int16_t)index};
        return (hit_t){HIT_NONE, 0};
    }
    if (x < PAD || x >= PAD + columns() * cell_w())
        return (hit_t){HIT_NONE, 0};
    if (y - body_y() + offset() < 0)
        return (hit_t){HIT_NONE, 0};
    int index = ((y - body_y() + offset()) / cell_h()) * columns() + (x - PAD) / cell_w();
    return index < tile_count ? (hit_t){HIT_TILE, (int16_t)index} : (hit_t){HIT_NONE, 0};
}

static bool glide_step_all(uint32_t now);

/* Only the light moves: what it covered and covers now is drawn again, the rest of the card
   (and the glass below it in the compositor) stays as it is */
static bool light_only(void)
{
    return old_view < 0 && !glide.moving && !dragging;
}

static void refresh_light(void)
{
    rect_t area = {0, 0, 0, 0};
    if (light_shown)
        area = (rect_t){spring_value(&light_x), spring_value(&light_y), spring_value(&light_w), spring_value(&light_h)};
    rect_t both = light_was_painted ? (area.w > 0 ? rect_union(&area, &light_painted) : light_painted) : area;
    light_painted = area;
    light_was_painted = light_shown;
    rect_t body = {0, body_y(), card_w, body_h()};
    both = (rect_t){both.x - 2, both.y - 2, both.w + 4, both.h + 4};
    both = rect_intersection(&both, &body);
    if (both.w > 0 && both.h > 0)
    {
        rect_t part = {card_x + both.x, card_y + both.y, both.w, both.h};
        stale_part = stale_part.w > 0 ? rect_union(&stale_part, &part) : part;
        gui_refresh_area(part.x, part.y, part.w, part.h);
    }
}

static bool light_kind(uint8_t kind)
{
    return kind == HIT_TILE || kind == HIT_ROW || kind == HIT_NONE || kind == HIT_OUTSIDE;
}

static void set_hover(hit_t hit)
{
    if (hit.kind == hover.kind && hit.index == hover.index)
        return;
    bool light = light_kind(hit.kind) && light_kind(hover.kind) && light_only();
    hover = hit;
    glide_at = app_api->milliseconds();
    (void)glide_step_all(glide_at);
    gui_set_tick(16);
    if (light)
        refresh_light();
    else
        changed();
}

/* Changes of the menu */

static void show_error(const char *text)
{
    error = text;
    changed();
}

static void save(void)
{
    if (!start_save(&menu))
        show_error("The Start menu cannot be saved.");
    gui_notify_files(GUI_START_FILE);
}

static void place_item(int index, unsigned folder, int before)
{
    start_item_t item = menu.items[index];
    item.folder = (uint8_t)folder;
    for (unsigned i = (unsigned)index; i + 1 < menu.item_count; ++i)
        menu.items[i] = menu.items[i + 1];
    --menu.item_count;
    if (before > index)
        --before;
    int position = before < 0 || before > (int)menu.item_count ? (int)menu.item_count : before;
    for (int i = (int)menu.item_count; i > position; --i)
        menu.items[i] = menu.items[i - 1];
    menu.items[position] = item;
    ++menu.item_count;
}

static void remove_item(int index)
{
    for (unsigned i = (unsigned)index; i + 1 < menu.item_count; ++i)
        menu.items[i] = menu.items[i + 1];
    --menu.item_count;
}

static void remove_folder(unsigned folder)
{
    for (unsigned i = 0; i < menu.item_count;)
        if (menu.items[i].folder == folder)
            remove_item((int)i);
        else
        {
            if (menu.items[i].folder > folder)
                --menu.items[i].folder;
            ++i;
        }
    for (unsigned i = folder; i < menu.folder_count; ++i)
        text_copy(menu.folders[i - 1], menu.folders[i], START_NAME_CAPACITY);
    --menu.folder_count;
    if (open_folder == folder)
        open_folder = 0;
    else if (open_folder > folder)
        --open_folder;
}

static void swap_folders(unsigned a, unsigned b)
{
    char name[START_NAME_CAPACITY];
    text_copy(name, menu.folders[a - 1], sizeof(name));
    text_copy(menu.folders[a - 1], menu.folders[b - 1], START_NAME_CAPACITY);
    text_copy(menu.folders[b - 1], name, START_NAME_CAPACITY);
    if (open_folder == a || open_folder == b)
        open_folder = open_folder == a ? b : a;
    for (unsigned i = 0; i < menu.item_count; ++i)
        if (menu.items[i].folder == a)
            menu.items[i].folder = (uint8_t)b;
        else if (menu.items[i].folder == b)
            menu.items[i].folder = (uint8_t)a;
}

static void sort_menu(int folder)
{
    static start_item_t item;
    unsigned slots[START_ITEM_LIMIT];
    unsigned count = 0;
    for (unsigned i = 0; i < menu.item_count; ++i)
        if (folder < 0 || menu.items[i].folder == (unsigned)folder)
            slots[count++] = i;
    for (unsigned i = 1; i < count; ++i)
    {
        item = menu.items[slots[i]];
        unsigned j = i;
        for (; j > 0 && text_compare_nocase(item_name(&menu.items[slots[j - 1]]), item_name(&item)) > 0; --j)
            menu.items[slots[j]] = menu.items[slots[j - 1]];
        menu.items[slots[j]] = item;
    }
    for (unsigned i = 1; folder < 0 && i < menu.folder_count; ++i)
        for (unsigned j = i; j > 0 && text_compare_nocase(menu.folders[j - 1], menu.folders[j]) > 0; --j)
            swap_folders(j, j + 1);
    save();
    rebuild();
}

static bool ask_name(const char *title, char *name)
{
    if (!gui_prompt(title, "Name (up to 24 characters):", name, START_NAME_CAPACITY))
        return false;
    while (name[0] == ' ')
        for (unsigned i = 0; name[i]; ++i)
            name[i] = name[i + 1];
    for (char *c = name; *c; ++c)
        if (*c == '[' || *c == ']' || *c == '=' || *c == '\t')
            *c = ' ';
    return name[0] != '\0';
}

static void new_folder(void)
{
    if (menu.folder_count >= START_FOLDER_LIMIT)
    {
        gui_alert("Start menu", "The Start menu has 16 folders, the most it can hold.");
        return;
    }
    char name[START_NAME_CAPACITY];
    text_copy(name, tr("New folder"), sizeof(name));
    if (!ask_name("New folder", name))
        return;
    if (start_folder_find(&menu, name) >= 0)
    {
        gui_alert("New folder", "A folder with this name is already there.");
        return;
    }
    text_copy(menu.folders[menu.folder_count], name, START_NAME_CAPACITY);
    ++menu.folder_count;
    save();
    rebuild();
}

static void rename_folder(unsigned folder)
{
    char name[START_NAME_CAPACITY];
    text_copy(name, tr(menu.folders[folder - 1]), sizeof(name));
    if (!ask_name("Rename folder", name) || text_same(name, tr(menu.folders[folder - 1])))
        return;
    int other = start_folder_find(&menu, name);
    if (other >= 0 && (unsigned)other + 1 != folder)
    {
        gui_alert("Rename folder", "A folder with this name is already there.");
        return;
    }
    text_copy(menu.folders[folder - 1], name, START_NAME_CAPACITY);
    save();
    rebuild();
}

static unsigned folder_size(unsigned folder)
{
    unsigned count = 0;
    for (unsigned i = 0; i < menu.item_count; ++i)
        count += menu.items[i].folder == folder;
    return count;
}

static void delete_folder(unsigned folder)
{
    char text[160];
    char *out = text_append(text_append(text_append(text, tr("Delete the folder")), " \""),
                            tr(menu.folders[folder - 1]));
    out = text_append(out, "\"");
    unsigned count = folder_size(folder);
    if (count)
        out = text_append(text_append_number(text_append(out, " ("), count), ")");
    text_append(text_append(out, "? "), tr("The programs stay on the disk."));
    if (!gui_confirm("Delete folder", text))
        return;
    remove_folder(folder);
    save();
    rebuild();
}

static void rename_item(int index)
{
    char name[START_NAME_CAPACITY];
    text_copy(name, item_name(&menu.items[index]), sizeof(name));
    if (!ask_name("Rename", name))
        return;
    text_copy(menu.items[index].name, name, START_NAME_CAPACITY);
    save();
    rebuild();
}

static void desktop_shortcut(const char *name, const char *target, const char *args)
{
    gui_link_t link = {.name = ""};
    text_copy(link.name, name, sizeof(link.name));
    text_copy(link.target, target, sizeof(link.target));
    text_copy(link.args, args, sizeof(link.args));
    if (link_create(GUI_DESKTOP_FOLDER, &link, 0))
        gui_notify_files(GUI_DESKTOP_FOLDER);
    else
        show_error("The shortcut cannot be made.");
}

static void pin(const char *target, const char *args)
{
    static char data[PIN_FILE_BYTES + 512];
    uint32_t size = 0;
    fat32_result_t got = app_api->read_file(GUI_PINS_FILE, (uint8_t *)data, sizeof(data) - 512, &size);
    if (got != FAT32_OK && got != FAT32_NOT_FOUND)
    {
        show_error("The taskbar's pins cannot be read, so nothing is pinned.");
        return;
    }
    if (got != FAT32_OK)
        size = 0;
    data[size] = '\0';
    char line[PATH_CAPACITY + 100];
    char *out = text_append(line, target);
    if (args[0])
        text_append(text_append(out, " "), args);
    const char *next = data;
    char existing[PATH_CAPACITY + 100];
    while ((next = items_next(next, existing, sizeof(existing))) != 0)
        if (text_same_nocase(existing, line))
            return;
    out = data + size;
    if (size && data[size - 1] != '\n')
        out = text_append(out, "\n");
    text_append(text_append(out, line), "\n");
    if (app_api->write_file(GUI_PINS_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK)
        gui_notify_files(GUI_PINS_FILE);
}

/* Opening */

static void open_target(const char *target, const char *args)
{
    const info_t *info = info_for(target);
    if (info->kind == KIND_PROGRAM)
        gui_recent_note(target);
    int32_t result = info->kind == KIND_PROGRAM ? gui_launch(target, args[0] ? args : 0) : gui_open_path(target);
    if (result > 0)
        gui_quit();
    else
        show_error(gui_error_text(result));
}

static void open_folder_view(unsigned folder)
{
    open_folder = folder;
    set_view(VIEW_FOLDER, 1);
}

static void activate_tile(int index)
{
    if (index < 0 || index >= tile_count)
        return;
    if (tiles[index].folder)
        open_folder_view((unsigned)tiles[index].index);
    else
        open_target(menu.items[tiles[index].index].target, menu.items[tiles[index].index].args);
}

static void activate_line(int index)
{
    if (index < 0 || index >= line_count)
        return;
    const line_t *line = &lines[index];
    if (line->kind == LINE_SUM)
    {
        ui_copy(sum_text + 2, text_length(sum_text + 2));
        gui_quit();
    }
    else if (line->kind == LINE_SETTING)
    {
        int32_t result = gui_launch(GUI_SETUP, setting_pages[line->index].page);
        if (result > 0)
            gui_quit();
        else
            show_error(gui_error_text(result));
    }
    else if (line->kind == LINE_PROGRAM && programs[line->index].runs)
        open_target(programs[line->index].path, "");
    else if (line->kind == LINE_ITEM)
        open_target(menu.items[line->index].target, menu.items[line->index].args);
}

static void go_back(void)
{
    if (view == VIEW_SEARCH)
    {
        search[0] = '\0';
        set_view(VIEW_PINNED, -1);
    }
    else if (view != VIEW_PINNED)
        set_view(VIEW_PINNED, -1);
    else
        gui_quit();
}

static void power(uint32_t what)
{
    gui_command_t request = {.type = GUI_MSG_POWER, .command = what};
    if (app_api->msg_send(leader, &request, sizeof(request)) >= 0)
    {
        /* The leader checks who asks, so this program must still run when it reads the
           message: wait for the session to end, and quit after two seconds if it does not. */
        for (unsigned i = 0; i < 40; ++i)
        {
            gui_info_t info;
            app_api->gui_info(&info);
            if (info.state != GUI_RUNNING)
                break;
            app_api->sleep(50);
        }
        gui_quit();
    }
    else
        show_error("The desktop does not answer.");
}

static bool booted_desktop(void)
{
    const char *boot = app_api->env_get("BOOT");
    return boot && boot[0] == 'd';
}

static void log_out(void)
{
    if (booted_desktop())
        power(GUI_POWER_LOGOUT);
    else
    {
        (void)app_api->gui_end();
        gui_quit();
    }
}

/* Sleep only when the kernel allows it (S3=1 in BOOT.CFG) */
static bool sleep_offered(void)
{
    power_status_t status;
    return app_api->version >= 17 && app_api->power(POWER_STATUS, (uintptr_t)&status) == 0 &&
           (status.flags & POWER_S3_ENABLED);
}

static void sleep_now(void)
{
    gui_command_t request = {.type = GUI_MSG_POWER, .command = GUI_POWER_SUSPEND};
    if (app_api->msg_send(leader, &request, sizeof(request)) < 0)
    {
        show_error("The desktop does not answer.");
        return;
    }
    /* the leader checks who asks: Start goes once it has read the request */
    app_api->sleep(300);
    gui_quit();
}

static void power_menu(int x, int y)
{
    bool sleeps = sleep_offered();
    gui_menu_item_t items[] = {
        {"Sleep", 0},
        {"Shut down", 0},
        {"Restart", 0},
        {booted_desktop() ? "Log out" : "Exit to shell", MENU_SEPARATOR},
    };
    int choice = gui_menu(x, y, items + (sleeps ? 0 : 1), sleeps ? 4 : 3);
    if (choice >= 0 && !sleeps)
        ++choice;
    switch (choice)
    {
    case 0:
        sleep_now();
        break;
    case 1:
        power(GUI_POWER_OFF);
        break;
    case 2:
        power(GUI_POWER_RESTART);
        break;
    case 3:
        log_out();
        break;
    default:
        break;
    }
}

static void account_menu(int x, int y)
{
    gui_menu_item_t items[] = {
        {"Accounts...", 0},
        {"Settings...", 0},
        {"Lock\tWin+L", MENU_SEPARATOR},
        {booted_desktop() ? "Log out" : "Exit to shell", 0},
    };
    switch (gui_menu(x, y, items, 4))
    {
    case 0:
        open_target("/GUI/Apps/Accounts.bin", "");
        break;
    case 1:
        open_target(GUI_SETUP, "");
        break;
    case 2:
        gui_lock();
        gui_quit();
        break;
    case 3:
        log_out();
        break;
    default:
        break;
    }
}

/* Menus of the right button */

static int choice_x, choice_y;

static int folder_choice(void)
{
    gui_menu_item_t items[START_FOLDER_LIMIT + 1];
    items[0] = (gui_menu_item_t){"(Top level)", 0};
    for (unsigned i = 0; i < menu.folder_count; ++i)
        items[i + 1] = (gui_menu_item_t){menu.folders[i], i == 0 ? MENU_SEPARATOR : 0};
    return gui_menu(choice_x, choice_y, items, menu.folder_count + 1);
}

static void item_menu(int index, int x, int y)
{
    start_item_t *item = &menu.items[index];
    bool program = info_for(item->target)->kind == KIND_PROGRAM;
    gui_menu_item_t items[] = {
        {"Open", 0},
        {"Rename", MENU_SEPARATOR},
        {"Move to folder...", menu.folder_count ? 0 : MENU_DISABLED},
        {"Remove from Start menu", 0},
        {"Desktop shortcut", MENU_SEPARATOR},
        {"Pin to taskbar", program ? 0 : MENU_DISABLED},
        {"New folder", MENU_SEPARATOR},
        {"Sort by name", 0},
    };
    choice_x = x;
    choice_y = y;
    switch (gui_menu(x, y, items, sizeof(items) / sizeof(items[0])))
    {
    case 0:
        open_target(item->target, item->args);
        break;
    case 1:
        rename_item(index);
        break;
    case 2:
    {
        int folder = folder_choice();
        if (folder >= 0 && (unsigned)folder != item->folder)
        {
            place_item(index, (unsigned)folder, -1);
            save();
            rebuild();
        }
        break;
    }
    case 3:
        remove_item(index);
        save();
        rebuild();
        break;
    case 4:
        desktop_shortcut(item_name(item), item->target, item->args);
        break;
    case 5:
        pin(item->target, item->args);
        break;
    case 6:
        new_folder();
        break;
    case 7:
        sort_menu(item->folder);
        break;
    default:
        break;
    }
}

static void program_menu(int index, int x, int y)
{
    const gui_program_t *program = &programs[index];
    gui_menu_item_t items[] = {
        {"Open", program->runs ? 0 : MENU_DISABLED},
        {"Pin to Start", MENU_SEPARATOR},
        {"Desktop shortcut", 0},
        {"Pin to taskbar", 0},
    };
    switch (gui_menu(x, y, items, 4))
    {
    case 0:
        open_target(program->path, "");
        break;
    case 1:
        if (start_add(&menu, 0, program->info.name, program->path, ""))
        {
            save();
            rebuild();
        }
        else
            show_error("It is in the Start menu already.");
        break;
    case 2:
        desktop_shortcut(program_name(index), program->path, "");
        break;
    case 3:
        pin(program->path, "");
        break;
    default:
        break;
    }
}

static void folder_menu(unsigned folder, int x, int y)
{
    gui_menu_item_t items[] = {
        {"Open", 0},
        {"Rename", MENU_SEPARATOR},
        {"Delete", 0},
        {"Move left", MENU_SEPARATOR | (folder > 1 ? 0 : MENU_DISABLED)},
        {"Move right", folder < menu.folder_count ? 0 : MENU_DISABLED},
        {"New folder", MENU_SEPARATOR},
        {"Sort by name", folder_size(folder) > 1 ? 0 : MENU_DISABLED},
    };
    int choice = gui_menu(x, y, items, sizeof(items) / sizeof(items[0]));
    switch (choice)
    {
    case 0:
        open_folder_view(folder);
        break;
    case 1:
        rename_folder(folder);
        break;
    case 2:
        delete_folder(folder);
        break;
    case 3:
    case 4:
        swap_folders(folder, choice == 3 ? folder - 1 : folder + 1);
        save();
        rebuild();
        break;
    case 5:
        new_folder();
        break;
    case 6:
        sort_menu((int)folder);
        break;
    default:
        break;
    }
}

static void context(int x, int y)
{
    hit_t hit = hit_at(x, y);
    pressed = (hit_t){HIT_NONE, 0};
    set_hover(hit);
    if (hit.kind == HIT_TILE && tiles[hit.index].folder)
        folder_menu((unsigned)tiles[hit.index].index, x, y);
    else if (hit.kind == HIT_TILE)
        item_menu(tiles[hit.index].index, x, y);
    else if (hit.kind == HIT_ROW && lines[hit.index].kind == LINE_PROGRAM)
        program_menu(lines[hit.index].index, x, y);
    else if (hit.kind == HIT_ROW && lines[hit.index].kind == LINE_ITEM)
        item_menu(lines[hit.index].index, x, y);
    else if (hit.kind == HIT_NONE)
    {
        gui_menu_item_t items[] = {
            {"New folder", 0},
            {"Sort all by name", 0},
            {"Settings...", MENU_SEPARATOR},
        };
        int choice = gui_menu(x, y, items, 3);
        if (choice == 0)
            new_folder();
        else if (choice == 1)
            sort_menu(-1);
        else if (choice == 2)
            open_target(GUI_SETUP, "start");
    }
}

/* Mouse */

static void press(int x, int y, bool twice)
{
    (void)twice;
    pressed = hit_at(x, y);
    press_x = x;
    press_y = y;
    folder_moving = false;
    if (pressed.kind == HIT_OUTSIDE)
        gui_quit();
}

static void begin_drag(const char *name, const char *target, const char *args, int index)
{
    char data[GUI_PAYLOAD_CAPACITY];
    char *out = text_append(text_append(text_append(data, name), "\t"), target);
    text_append(text_append(text_append(out, "\t"), args), "\n");
    dragging = true;
    drag_index = index;
    changed();
    gui_drag(GUI_ITEMS_LINKS, 1, name, data);
}

static void drag(int x, int y)
{
    if (pressed.kind != HIT_TILE && pressed.kind != HIT_ROW)
        return;
    int dx = x - press_x, dy = y - press_y;
    if (!folder_moving && dx * dx + dy * dy < DRAG_DISTANCE * DRAG_DISTANCE)
        return;
    if (pressed.kind == HIT_TILE && tiles[pressed.index].folder)
    {
        /* folders change places while they are dragged */
        folder_moving = true;
        hit_t under = hit_at(x, y);
        if (under.kind == HIT_TILE && tiles[under.index].folder && under.index != pressed.index)
        {
            unsigned from = (unsigned)tiles[pressed.index].index, to = (unsigned)tiles[under.index].index;
            while (from != to)
            {
                unsigned next = from < to ? from + 1 : from - 1;
                swap_folders(from, next);
                from = next;
            }
            build();
            pressed = under;
            hover = under;
            changed();
        }
        return;
    }
    hit_t from = pressed;
    pressed = (hit_t){HIT_NONE, 0};
    if (from.kind == HIT_TILE)
    {
        const start_item_t *item = &menu.items[tiles[from.index].index];
        begin_drag(item_name(item), item->target, item->args, tiles[from.index].index);
    }
    else if (lines[from.index].kind == LINE_PROGRAM)
    {
        int index = lines[from.index].index;
        begin_drag(program_name(index), programs[index].path, "", -1);
    }
    else if (lines[from.index].kind == LINE_ITEM)
    {
        const start_item_t *item = &menu.items[lines[from.index].index];
        begin_drag(item_name(item), item->target, item->args, lines[from.index].index);
    }
}

static void release(int x, int y)
{
    hit_t was = pressed;
    pressed = (hit_t){HIT_NONE, 0};
    if (folder_moving)
    {
        folder_moving = false;
        save();
        rebuild();
        return;
    }
    hit_t now = hit_at(x, y);
    if (now.kind != was.kind || now.index != was.index)
        return;
    switch (was.kind)
    {
    case HIT_TILE:
        activate_tile(was.index);
        break;
    case HIT_ROW:
        activate_line(was.index);
        break;
    case HIT_RECENT:
    {
        int32_t result = gui_open_path(recent[was.index]);
        if (result > 0)
            gui_quit();
        else
            show_error(gui_error_text(result));
        break;
    }
    case HIT_ALL:
        set_view(VIEW_ALL, 1);
        break;
    case HIT_BACK:
        go_back();
        break;
    case HIT_ACCOUNT:
        account_menu(x, y);
        break;
    case HIT_POWER:
        power_menu(x, y);
        break;
    default:
        break;
    }
}

static void move(int x, int y)
{
    set_hover(hit_at(x, y));
}

static void leave(void)
{
    set_hover((hit_t){HIT_NONE, 0});
}

static void wheel(int steps)
{
    int before = scroll;
    scroll += steps * (is_list() ? 3 : 1);
    build();
    if (scroll != before)
        scroll_glide();
    else
        glide_by(&glide, steps * unit()); /* at an end: a little bounce */
    glide_at = app_api->milliseconds();
    gui_set_tick(16);
    changed();
}

/* Dropping */

static void drag_over(int x, int y)
{
    hit_t hit = x < 0 ? (hit_t){HIT_NONE, 0} : hit_at(x, y);
    bool after = false;
    if (hit.kind == HIT_TILE)
    {
        rect_t area = tile_rect(hit.index);
        after = x - card_x >= area.x + area.w / 2;
        if (tiles[hit.index].folder)
        {
            /* on a folder: into it, unless near its sides */
            int inside = x - card_x - area.x;
            if (inside < area.w / 5 || inside > area.w * 4 / 5)
                hit.kind = HIT_TILE;
        }
    }
    else if (hit.kind != HIT_BACK)
        hit = (hit_t){HIT_NONE, 0};
    if (hit.kind == drop_at.kind && hit.index == drop_at.index && after == drop_after)
        return;
    if (hit.kind != drop_at.kind || hit.index != drop_at.index)
        drop_since = app_api->milliseconds();
    drop_at = hit;
    drop_after = after;
    changed();
    /* near the ends the grid scrolls */
    if (x >= 0 && y - card_y < body_y() + 10 && scroll > 0)
    {
        --scroll;
        scroll_glide();
        changed();
    }
    else if (x >= 0 && y - card_y > body_y() + body_h() - 10)
    {
        ++scroll;
        build();
        scroll_glide();
        changed();
    }
}

static void drop_items(const gui_drop_t *dropped, unsigned folder, int before)
{
    bool own = dropped->source == app_api->get_pid();
    if (own && dragging && drag_index >= 0)
    {
        if (before != drag_index)
            place_item(drag_index, folder, before);
    }
    else
    {
        unsigned first_new = menu.item_count;
        unsigned added = start_add_items(&menu, folder, dropped);
        if (!added)
        {
            dragging = false;
            show_error("It is in the Start menu already.");
            return;
        }
        for (unsigned i = 0; i < added && before >= 0; ++i)
            place_item((int)(first_new + i), folder, before + (int)i);
    }
    dragging = false;
    save();
    rebuild();
}

static void drop(const gui_drop_t *dropped)
{
    unsigned folder = view == VIEW_FOLDER ? open_folder : 0;
    int before = -1;
    if (drop_at.kind == HIT_TILE && drop_at.index < tile_count)
    {
        const tile_t *tile = &tiles[drop_at.index];
        if (tile->folder)
            folder = (unsigned)tile->index;
        else
        {
            before = tile->index;
            if (drop_after)
            {
                before = -1;
                for (unsigned i = (unsigned)tile->index + 1; i < menu.item_count; ++i)
                    if (menu.items[i].folder == folder)
                    {
                        before = (int)i;
                        break;
                    }
            }
        }
    }
    else if (drop_at.kind == HIT_BACK)
        folder = 0;
    drop_at = (hit_t){HIT_NONE, 0};
    drop_items(dropped, folder, before);
}

static void drag_end(const gui_drag_end_t *end)
{
    bool elsewhere = end->target_pid && end->target_pid != app_api->get_pid();
    dragging = false;
    drag_index = -1;
    drop_at = (hit_t){HIT_NONE, 0};
    changed();
    if (elsewhere)
        gui_quit();
}

/* Keyboard */

static void choose(int index)
{
    int count = item_count();
    if (!count)
        return;
    index = index < 0 ? 0 : index >= count ? count - 1 : index;
    if (is_list())
    {
        /* letters are passed over */
        int step = index >= chosen ? 1 : -1;
        while (index >= 0 && index < count && lines[index].kind == LINE_LETTER)
            index += step;
        if (index < 0 || index >= count)
            return;
        if (index < scroll)
            scroll = index > 0 && lines[index - 1].kind == LINE_LETTER ? index - 1 : index;
        else if (index >= scroll + visible_lines())
            scroll = index - visible_lines() + 1;
    }
    else
    {
        int row = index / columns();
        if (row < scroll)
            scroll = row;
        else if (row >= scroll + visible_rows())
            scroll = row - visible_rows() + 1;
    }
    chosen = index;
    scroll_glide();
    changed();
}

static void search_changed(void)
{
    if (search[0] && view != VIEW_SEARCH)
    {
        set_view(VIEW_SEARCH, 1);
        return;
    }
    if (!search[0] && view == VIEW_SEARCH)
    {
        set_view(VIEW_PINNED, -1);
        return;
    }
    chosen = -1;
    scroll = 0;
    glide_jump(&glide, 0);
    rebuild();
}

static void type(const char *text)
{
    unsigned length = text_length(search), more = text_length(text);
    if (!more || length + more + 1 > sizeof(search))
        return;
    text_copy(search + length, text, sizeof(search) - length);
    search_changed();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == 27)
    {
        if (power_chosen)
        {
            power_chosen = false;
            changed();
        }
        else if (search[0])
        {
            search[0] = '\0';
            search_changed();
        }
        else
            go_back();
        return;
    }
    if (power_chosen && (key == '\n' || key == '\r'))
    {
        rect_t power = power_rect();
        power_menu(card_x + power.x, card_y + power.y);
        return;
    }
    if (power_chosen && key != 27)
    {
        power_chosen = false;
        changed();
        if (key == KEY_UP || key == KEY_DOWN)
            return;
    }
    if (key == '\n' || key == '\r')
    {
        if (is_list())
            activate_line(chosen >= 0 ? chosen : 0);
        else if (chosen >= 0)
            activate_tile(chosen);
        return;
    }
    if (key == '\b')
    {
        unsigned length = text_length(search);
        if (!length)
        {
            if (view != VIEW_PINNED)
                go_back();
            return;
        }
        /* a whole UTF-8 letter */
        do
            --length;
        while (length && ((unsigned char)search[length] & 0xC0u) == 0x80u);
        search[length] = '\0';
        search_changed();
        return;
    }
    int across = is_list() ? 1 : columns();
    if (key == KEY_DOWN)
        choose(chosen < 0 ? 0 : chosen + across);
    else if (key == KEY_UP)
    {
        if (chosen < 0)
        {
            power_chosen = true;
            changed();
        }
        else if (chosen - across >= 0)
            choose(chosen - across);
    }
    else if (key == KEY_RIGHT && !is_list())
        choose(chosen + 1);
    else if (key == KEY_LEFT && !is_list())
        choose(chosen > 0 ? chosen - 1 : 0);
    else if (key == '\t')
        set_view(view == VIEW_ALL ? VIEW_PINNED : VIEW_ALL, view == VIEW_ALL ? -1 : 1);
    else if (key >= 32 && key < 127)
    {
        char text[2] = {(char)key, 0};
        type(text);
    }
}

/* Events */

/* Where the light should be: under the tile or row under the pointer, or the chosen one */
static bool light_target(rect_t *area)
{
    if (dragging)
        return false;
    if (hover.kind == HIT_TILE && hover.index < tile_count)
    {
        rect_t tile = tile_rect(hover.index);
        *area = (rect_t){tile.x + 3, tile.y + 2, tile.w - 6, tile.h - 4};
        return true;
    }
    if (hover.kind == HIT_ROW && hover.index < line_count)
    {
        rect_t row = line_rect(hover.index);
        *area = (rect_t){row.x, row.y + 1, row.w, row.h - 2};
        return true;
    }
    if (chosen >= 0 && chosen < item_count())
    {
        rect_t at = is_list() ? line_rect(chosen) : tile_rect(chosen);
        *area = is_list() ? (rect_t){at.x, at.y + 1, at.w, at.h - 2} : (rect_t){at.x + 3, at.y + 2, at.w - 6, at.h - 4};
        return true;
    }
    return false;
}

/* Moves the light and the body; true while either moves */
static bool glide_step_all(uint32_t now)
{
    uint32_t passed = now - glide_at;
    glide_at = now;
    bool moving = glide_step(&glide, passed);
    rect_t area;
    if (light_target(&area))
    {
        if (!light_shown || glide.moving)
        {
            /* it appears where it goes, and follows the body while it glides */
            spring_set(&light_x, area.x);
            spring_set(&light_y, area.y);
            spring_set(&light_w, area.w);
            spring_set(&light_h, area.h);
        }
        else
        {
            spring_to(&light_x, area.x);
            spring_to(&light_y, area.y);
            spring_to(&light_w, area.w);
            spring_to(&light_h, area.h);
        }
        light_shown = true;
        moving |= spring_step(&light_x, &motion_theme.press, passed);
        moving |= spring_step(&light_y, &motion_theme.press, passed);
        moving |= spring_step(&light_w, &motion_theme.press, passed);
        moving |= spring_step(&light_h, &motion_theme.press, passed);
    }
    else
        light_shown = false;
    return moving;
}

static void tick(uint32_t now)
{
    bool moving = old_view >= 0 && now - view_at < VIEW_MS + 30;
    bool light = !moving && light_only();
    bool lit = false;
    if (glide_step_all(now))
    {
        if (light && !glide.moving)
        {
            refresh_light(); /* only the light's part of the frame */
            lit = true;
        }
        else
        {
            frame_stale = true;
            moving = true;
        }
    }
    if (old_view >= 0 && now - view_at >= VIEW_MS + 30)
    {
        old_view = -1;
        gui_refresh();
    }
    /* things held over a folder open it */
    if (drop_at.kind == HIT_TILE && drop_at.index < tile_count && tiles[drop_at.index].folder &&
        now - drop_since >= EXPAND_MS)
    {
        unsigned folder = (unsigned)tiles[drop_at.index].index;
        drop_at = (hit_t){HIT_NONE, 0};
        open_folder_view(folder);
        moving = true;
    }
    if (moving)
        gui_refresh();
    gui_set_tick(moving || lit ? 16 : 250);
}

static void message(uint32_t sender, const void *data, uint32_t size)
{
    process_info_t me;
    uint32_t pid = app_api->get_pid();
    if (size >= sizeof(gui_header_t) && ((const gui_header_t *)data)->type == GUI_MSG_CLOSE &&
        app_api->process_next(pid - 1, &me) && me.pid == pid && me.parent == sender)
        gui_quit();
}

static void files(const char *path)
{
    if (text_same_nocase(path, GUI_START_FILE) && !dragging)
    {
        start_load(&menu);
        rebuild();
    }
}

static void settings(void)
{
    changed();
}

static void close_menu(void)
{
    gui_quit();
}

static void place(void)
{
    gui_info_t info;
    app_api->gui_info(&info);
    leader = info.leader;
    screen_w = (int)info.width;
    screen_h = (int)info.height;
    int band = gui_panel_band();
    int work_top = gui_settings.taskbar_top ? band : 0;
    int work_bottom = screen_h - (gui_settings.taskbar_top ? 0 : band);
    int wanted = gui_settings.start_wide ? 560 : 460;
    card_w = wanted < screen_w - 2 * SCREEN_MARGIN ? wanted : screen_w - 2 * SCREEN_MARGIN;
    int recent_least = recent_count < RECENT_SHOWN ? recent_count : RECENT_SHOWN;
    card_h = body_y() + 4 * cell_h() + BOTTOM_H + 8 + (recent_count ? RECENT_H(RECENT_ROWS(recent_least)) : 0);
    int room = work_bottom - work_top - (gui_panel_flat() ? SCREEN_MARGIN : 2 * SCREEN_MARGIN);
    if (card_h > room)
        card_h = room;
    bool flat = gui_panel_flat();
    card_x = flat ? 0 : SHADE;
    card_y = flat && gui_settings.taskbar_top ? 0 : SHADE;
    card_radius = flat ? 0 : CARD_RADIUS;
    window_w = card_w + (flat ? SHADE : 2 * SHADE);
    window_h = card_h + (flat ? SHADE : 2 * SHADE);
    rect_t start, search_part, clock;
    gui_panel_parts(screen_w, &start, &search_part, &clock);
    int center = start.x + start.w / 2;
    uint32_t anchor;
    const char *argument = text_arguments();
    if (argument && text_parse_number(argument, &anchor) && anchor < info.width)
        center = (int)anchor;
    int left = center - card_w / 6;
    if (left > screen_w - SCREEN_MARGIN - card_w)
        left = screen_w - SCREEN_MARGIN - card_w;
    if (left < SCREEN_MARGIN)
        left = SCREEN_MARGIN;
    window_x = left - SHADE;
    window_y = gui_settings.taskbar_top ? work_top + SCREEN_MARGIN - SHADE : work_bottom - SCREEN_MARGIN - card_h - SHADE;
    if (flat) /* in the corner by Start, on the taskbar */
    {
        window_x = 0;
        window_y = gui_settings.taskbar_top ? work_top : work_bottom - card_h - SHADE;
    }
}

static void *shared(uint32_t bytes)
{
    uintptr_t address = 0;
    return app_api->shm_create(bytes, 0, &address) < 0 ? 0 : (void *)address;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    accounts = api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&self, 0, 0) == 1;
    if (!accounts)
        text_copy(self.name, "SYtem", sizeof(self.name));
    start_load(&menu);
    program_count = (int)gui_programs(programs, GUI_PROGRAM_LIMIT);
    if (gui_settings.recent)
        recent_count = (int)gui_recent(&recent[0][0], PATH_CAPACITY, RECENT_LIMIT);
    place();
    build();
    gui_spec_t spec = {.title = "Start",
                       .width = window_w,
                       .height = window_h,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | WINDOW_GLASS,
                       .x = window_x,
                       .y = window_y};
    frame = shared((uint32_t)(window_w * window_h) * 4u);
    old_frame = shared((uint32_t)(window_w * window_h) * 4u);
    if (!gui_open(&spec))
        return 1;
    gui_info_t screen_info;
    api->gui_info(&screen_info);
    rect_t button, search_part, clock_part;
    gui_panel_parts((int)screen_info.width, &button, &search_part, &clock_part);
    gui_set_anchor(gui_panel_on_screen((int)screen_info.height, button));
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .text = type,
                              .press = press,
                              .drag = drag,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .wheel = wheel,
                              .context = context,
                              .close = close_menu,
                              .drop = drop,
                              .drag_over = drag_over,
                              .drag_end = drag_end,
                              .settings = settings,
                              .files = files,
                              .message = message,
                              .tick = tick,
                              .tick_ms = 16});
    return 0;
}
