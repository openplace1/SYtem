/* The compositor: the window switcher, the window menu, the dragged picture and glass cards. Part
   of composit.c's translation unit: composit.c includes this file where it stands, so its types,
   state and the helpers above that point are in scope. */

/* Alt+Tab (README: Przełączanie okien): places of SWITCH_CELL, smaller while they do not fit */
static void switch_layout(int *columns, int *rows, int *cell_w, int *cell_h)
{
    int count = max(switch_count, 1);
    for (int width = SWITCH_CELL;; width -= 16)
    {
        *cell_w = width;
        *cell_h = width * 5 / 8 + FONT_HEIGHT + 18;
        *columns = max(1, min(count, (primary().w - 64) / width));
        *rows = (count + *columns - 1) / *columns;
        if (*rows * *cell_h + 28 <= primary().h - 40 || width <= 96)
            return;
    }
}

static rect_t switch_area(void)
{
    int columns, rows, cell_w, cell_h;
    switch_layout(&columns, &rows, &cell_w, &cell_h);
    int width = max(columns * cell_w + 28, 240);
    int height = rows * cell_h + 28;
    rect_t first = primary();
    return (rect_t){first.x + (first.w - width) / 2, first.y + (first.h - height) / 2, width, height};
}

/* The card with its soft shadow */
static rect_t switch_outer(void)
{
    rect_t area = switch_area();
    return (rect_t){area.x - ROUND_SHADOW - 2, area.y - ROUND_SHADOW, area.w + 2 * ROUND_SHADOW + 4,
                    area.h + 2 * ROUND_SHADOW + 6};
}

static bool glass_card(rect_t area, int radius, uint32_t tint, unsigned amount);
static void card_shine(rect_t area, int radius);

static void draw_switcher(void)
{
    rect_t area = switch_area();
    gfx_soft_shadow(area.x, area.y + 4, area.w, area.h, SWITCH_RADIUS, ROUND_SHADOW, 90);
    bool glass = glass_card(area, SWITCH_RADIUS, theme->menu, 165u);
    if (!glass)
        gfx_soft_round(area.x, area.y, area.w, area.h, SWITCH_RADIUS, theme->menu, 255);
    gfx_soft_edge(area.x, area.y, area.w, area.h, SWITCH_RADIUS, theme->menu_edge, 160);
    if (glass)
        card_shine(area, SWITCH_RADIUS);
    int columns, rows, cell_w, cell_h;
    switch_layout(&columns, &rows, &cell_w, &cell_h);
    int left = area.x + (area.w - columns * cell_w) / 2;
    rect_t clip = gfx_get_clip();
    for (int i = 0; i < switch_count; ++i)
    {
        const window_t *window = &windows[switch_list[i]];
        int x = left + (i % columns) * cell_w;
        int y = area.y + 14 + (i / columns) * cell_h;
        bool chosen = i == switch_index;
        if (chosen)
        {
            gfx_soft_round(x + 3, y, cell_w - 6, cell_h - 6, 12, theme->accent, 60);
            gfx_soft_edge(x + 3, y, cell_w - 6, cell_h - 6, 12, theme->accent, 255);
        }
        /* the window's picture as it is now, in its own shape */
        rect_t box = {x + 12, y + 9, cell_w - 24, cell_w * 5 / 8 - 10};
        int width = min(window->surface_width, window->content.w);
        int height = min(window->surface_height, window->content.h);
        if (window->pixels && width > 0 && height > 0)
        {
            int place_w = box.w, place_h = height * box.w / width;
            if (place_h > box.h)
                place_h = box.h, place_w = width * box.h / height;
            rect_t place = {box.x + (box.w - place_w) / 2, box.y + (box.h - place_h) / 2, max(place_w, 1),
                            max(place_h, 1)};
            gfx_soft_round(place.x, place.y, place.w, place.h, 6, theme->window, 255);
            draw_scaled(window->pixels, width, height, window->surface_width, place, window->minimized ? 150u : 255u,
                        6, &clip);
            gfx_set_clip(&clip);
            gfx_icon(place.x - 6, place.y + place.h - APP_ICON_SIZE + 8, icon_of(window), false);
        }
        else
            gfx_icon(box.x + (box.w - APP_ICON_SIZE) / 2, box.y + (box.h - APP_ICON_SIZE) / 2, icon_of(window),
                     window->minimized);
        const char *title = window->title;
        int title_width = min(gfx_text_width(title), cell_w - 20);
        gfx_text_fit(x + (cell_w - title_width) / 2, y + cell_w * 5 / 8 + 6, title, cell_w - 20,
                     chosen ? theme->bar_text : theme->bar_dim);
    }
}

/* The window menu */

static const char *const item_labels[ITEM_COUNT] = {
    "Restore", "Move", "Size", "Minimize", "Maximize", "Roll up", "Always on top",
    "Move to the previous desktop", "Move to the next desktop", "Close"};

static bool item_separated(int item)
{
    return item == ITEM_ROLL_UP || item == ITEM_DESK_LEFT || item == ITEM_CLOSE;
}

static bool item_enabled(int item)
{
    const window_t *window = &windows[window_menu.window];
    bool fixed = (window->flags & WINDOW_FIXED) != 0;
    switch (item)
    {
    case ITEM_RESTORE:
        return window->maximized || window->snapped || window->shaded;
    case ITEM_MOVE:
        return !window->maximized;
    case ITEM_SIZE:
        return resizable(window);
    case ITEM_MAXIMIZE:
        return !fixed && !window->maximized;
    case ITEM_ROLL_UP:
        return !window->maximized;
    case ITEM_DESK_LEFT:
        return window->desk > 0;
    case ITEM_DESK_RIGHT:
        return window->desk + 1 < DESK_COUNT;
    default:
        return true;
    }
}

static bool item_checked(int item)
{
    const window_t *window = &windows[window_menu.window];
    return (item == ITEM_ROLL_UP && window->shaded) || (item == ITEM_ON_TOP && window->topmost);
}

static int item_top(int item)
{
    int y = window_menu.area.y + MENU_PAD;
    for (int i = 1; i <= item; ++i)
        y += MENU_ROW + (item_separated(i) ? MENU_GAP : 0);
    return y;
}

static int item_at(int x, int y)
{
    if (!rect_contains(&window_menu.area, x, y))
        return -1;
    for (int item = 0; item < ITEM_COUNT; ++item)
        if (y >= item_top(item) && y < item_top(item) + MENU_ROW)
            return item;
    return -1;
}

#define MENU_RADIUS 10

/* The menu with its soft shadow */
static rect_t menu_outer(void)
{
    rect_t area = window_menu.area;
    return (rect_t){area.x - ROUND_SHADOW, area.y - ROUND_SHADOW + 3, area.w + 2 * ROUND_SHADOW,
                    area.h + 2 * ROUND_SHADOW};
}

static void draw_window_menu(void)
{
    rect_t area = window_menu.area;
    /* rounded like the menus of programs, with a soft shadow and a rounded light */
    gfx_soft_shadow(area.x, area.y + 3, area.w, area.h, MENU_RADIUS, ROUND_SHADOW, 70);
    gfx_soft_round(area.x, area.y, area.w, area.h, MENU_RADIUS, theme->field, 255);
    gfx_soft_edge(area.x, area.y, area.w, area.h, MENU_RADIUS, theme->button_edge, 200);
    for (int item = 0; item < ITEM_COUNT; ++item)
        if (item_separated(item))
            gfx_fill(area.x + 10, item_top(item) - MENU_GAP / 2 - 1, area.w - 20, 1, theme->line);
    int light = spring_value(&window_menu.light);
    if (window_menu.lit)
        gfx_soft_round(area.x + 4, light, area.w - 8, MENU_ROW, 6, theme->accent, 255);
    /* the text twice: as it is, then light where the highlight is (cut at its edges) */
    rect_t saved = gfx_get_clip();
    for (int pass = 0; pass < (window_menu.lit ? 2 : 1); ++pass)
    {
        if (pass)
        {
            rect_t band = {area.x + 4, light, area.w - 8, MENU_ROW};
            rect_t limit = rect_intersection(&saved, &band);
            gfx_set_clip(&limit);
        }
        for (int item = 0; item < ITEM_COUNT; ++item)
        {
            int top = item_top(item);
            if (pass && (light - top >= MENU_ROW || top - light >= MENU_ROW))
                continue;
            uint32_t color = !item_enabled(item) ? theme->muted : pass ? theme->on_accent : theme->text;
            if (item_checked(item))
                gfx_text(area.x + 8, top + 4, "√", color);
            bool end = item == ITEM_CLOSE && windows[window_menu.window].hung;
            gfx_text(area.x + 26, top + 4, tr(end ? "End task" : item_labels[item]), color);
            if (item == ITEM_CLOSE)
                gfx_text(area.x + area.w - 10 - gfx_text_width("Alt+F4"), top + 4, "Alt+F4",
                         pass ? theme->on_accent : theme->muted);
        }
    }
    gfx_set_clip(&saved);
}

static rect_t drag_area(void)
{
    int width = min(gfx_text_width(drag.request.label), 200) + 34;
    return (rect_t){pointer_x + 14, pointer_y + 14, width, 24};
}

static void draw_drag(void)
{
    rect_t area = drag_area();
    gfx_blend(area.x, area.y, area.w, area.h, theme->accent, 200);
    gfx_frame(area.x, area.y, area.w, area.h, theme->accent_open);
    gfx_file_icon(area.x + 4, area.y + 4, drag.request.kind == GUI_ITEMS_LINKS ? KIND_LINK : KIND_FILE,
                  true);
    gfx_text_fit(area.x + 26, area.y + 4, drag.request.label, area.w - 30, theme->on_accent);
}

/* A note in the corner above the taskbar, such as where a screenshot went; a click on it opens
   that file. */
static struct
{
    bool shown;
    char title[48];
    char text[96];
    char path[64];
    rect_t area;
    uint32_t time;
} toast;
/* Screenshots leave out the pointer and the note. */
static bool capturing;
/* The screen saver covers everything while it is on. */
static struct
{
    bool on;
    uint32_t started;
    uint32_t next_frame;
} saver;
static uint32_t idle_since;

/* The lock screen (README: Blokada ekranu). Win+L, Lock in Start's account menu, a hot corner,
   GUI_REQ_LOCK or the screen saver with SAVERLOCK=ON lock the desktop: the compositor draws the
   wallpaper blurred and dimmed, the clock and the account, and every key and
   click comes here, not to the windows. With accounts the password of the desktop's account
   unlocks it (the kernel checks it, ACCOUNT_UNLOCK, and waits longer after each wrong one);
   without accounts a click or a key does. Screenshots show the lock too. */
#define LOCK_SMALL_W 200
#define LOCK_SMALL_H 128
#define LOCK_AVATAR 92
#define LOCK_FIELD_W 240
#define LOCK_FIELD_H 34
#define LOCK_SHAKE_MS 420u
static struct
{
    bool on;
    bool asks;     /* there is a password to type */
    bool checking; /* the kernel checks it now */
    bool wrong;
    account_info_t account;
    char password[ACCOUNT_PASSWORD_CAPACITY];
    unsigned length;
    uint32_t shake_at; /* 0: still */
    char clock[16];
    int small_w, small_h;
    uint32_t small[LOCK_SMALL_W * LOCK_SMALL_H];
} lock;
static void lock_draw(const rect_t *clip);
static void lock_input(const input_event_t *event);
static void lock_begin(void);
static void lock_tick(uint32_t now);

static void show_tip(int index, const gui_tooltip_t *request)
{
    hide_tip();
    if (!request->text[0])
        return;
    const window_t *window = &windows[index];
    text_copy(tip.text, request->text, sizeof(tip.text));
    int width = min(gfx_text_width(tip.text) + 16, screen_w - 8);
    int height = FONT_HEIGHT + 8;
    int x = window->content.x + request->x + request->width / 2 - width / 2;
    int y = window->content.y + request->y - height - 6;
    if (y < 2)
        y = window->content.y + request->y + request->height + 6;
    tip.area = (rect_t){max(4, min(x, screen_w - width - 4)), max(2, min(y, screen_h - height - 2)), width, height};
    tip.window = index;
    tip.shown = true;
    damage(tip.area);
}

/* Tooltips and notes are small cards of liquid glass over what the screen shows already
   (README: Wygląd szkła): what is below them is copied, blurred and bent by the lens, tinted with
   the card's color, more solid where that is needed for the text. False when the card is to be
   drawn flat: Simple glass, too big a card or no memory for the maps. */
#define CARD_LIMIT (720 * 240) /* the Alt+Tab card of a few windows fits */
static uint32_t *card_pixels, *card_spare; /* shared memory of their own, made at the first card */

static bool glass_card(rect_t area, int radius, uint32_t tint, unsigned amount)
{
    const ui_glass_t *style = ui_glass();
    if (glass_quality() == GLASS_SIMPLE || !lens_ready())
        return false;
    if (!card_pixels)
    {
        uintptr_t address = 0;
        int32_t shm = app_api->shm_create(2u * CARD_LIMIT * sizeof(uint32_t), 0, &address);
        if (shm < 0)
            return false;
        card_pixels = (uint32_t *)address;
        gfx_gpu_surface(card_pixels, 2u * CARD_LIMIT * sizeof(uint32_t), (uint32_t)shm); /* the GPU's lens reads it */
        card_spare = card_pixels + CARD_LIMIT;
    }
    const glass_map_t *map = glass_map(area.w, area.h, radius, &style->control);
    if (!map)
        return false;
    int reach = map->rim_height + 6;
    rect_t from = {area.x - reach, area.y - reach, area.w + 2 * reach, area.h + 2 * reach};
    rect_t whole = {0, 0, screen_w, screen_h};
    from = rect_intersection(&from, &whole);
    rect_t clip = gfx_get_clip();
    rect_t cut = rect_intersection(&area, &clip);
    if (from.w <= 0 || from.h <= 0 || from.w * from.h > CARD_LIMIT || cut.w <= 0 || cut.h <= 0)
        return cut.w > 0 && cut.h > 0 ? false : true;
    for (int y = 0; y < from.h; ++y)
        for (int x = 0; x < from.w; ++x)
            card_pixels[y * from.w + x] = back[(from.y + y) * screen_w + from.x + x] & 0xFFFFFFu;
    for (int y = 0; y < from.h; ++y)
        frost_line(card_pixels + y * from.w, card_spare + y * from.w, from.w, 1);
    for (int x = 0; x < from.w; ++x)
        frost_line(card_spare + x, card_pixels + x, from.h, from.w);
    glass_source_t source = {card_pixels, from.w, from.h, from.w, from.x, from.y, 0};
    glass_look_t look;
    lens_look(&look);
    look.quality = glass_quality();
    look.tint = tint & 0xFFFFFFu;
    look.tint_amount = glass_contrast_amount(amount, look.tint, glass_backdrop(&source, area.x, area.y, area.w, area.h));
    glass_target_t target = {back, screen_w, screen_h, screen_w, cut.x, cut.y, cut.w, cut.h};
    gfx_glass_draw(map, area.x, area.y, &source, &target, &look);
    return true;
}

/* A card of glass blurs what is around it too, so it is drawn again as a whole */
static void card_damage(rect_t *area)
{
    if (tip.shown && overlaps(&tip.area, area))
        *area = rect_union(area, &tip.area);
    if (toast.shown && overlaps(&toast.area, area))
        *area = rect_union(area, &toast.area);
}

/* The light along the edge of a card, after its text */
static void card_shine(rect_t area, int radius)
{
    const glass_map_t *map = glass_map(area.w, area.h, radius, &ui_glass()->control);
    if (!map)
        return;
    rect_t clip = gfx_get_clip();
    glass_look_t look;
    lens_look(&look);
    look.quality = glass_quality();
    look.specular = look.specular * 3u / 5u;
    glass_target_t target = {back, screen_w, screen_h, screen_w, clip.x, clip.y, clip.w, clip.h};
    glass_shine(map, area.x, area.y, &target, &look);
}

static void draw_tip(void)
{
    rect_t area = tip.area;
    int radius = area.h / 2;
    if (glass_card(area, radius, theme->menu, 215u))
    {
        gfx_soft_edge(area.x, area.y, area.w, area.h, radius, theme->menu_edge, 110);
        gfx_text_fit(area.x + 8, area.y + 4, tip.text, area.w - 12, theme->bar_text);
        card_shine(area, radius);
        return;
    }
    gfx_round_box(area.x, area.y, area.w, area.h, 4, theme->menu, theme->menu_edge);
    gfx_text_fit(area.x + 8, area.y + 4, tip.text, area.w - 12, theme->bar_text);
}
