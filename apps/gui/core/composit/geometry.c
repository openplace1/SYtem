/* The compositor: screens, window frames, the work area and where title capsules and menus are.
   Part of composit.c's translation unit: composit.c includes this file where it stands, so its
   types, state and the helpers above that point are in scope. */

static int min(int a, int b)
{
    return a < b ? a : b;
}

static int max(int a, int b)
{
    return a > b ? a : b;
}

static int absolute(int a)
{
    return a < 0 ? -a : a;
}

static void send(uint32_t pid, const void *message, uint32_t size)
{
    if (pid)
        (void)app_api->msg_send(pid, message, size);
}

static rect_t screen(void)
{
    return (rect_t){0, 0, screen_w, screen_h};
}

/* The screens of the desktop (gui_api.h gui_screens_t; README: Rozszerzony pulpit): the first
   holds the taskbar, Start, notifications and new windows; a window maximizes and snaps on the
   screen that holds its middle. count 0: the one screen of the whole image. */
static gui_screens_t desk_screens;

static int screen_count(void)
{
    return desk_screens.count ? (int)desk_screens.count : 1;
}

static rect_t screen_number(int index)
{
    if (!desk_screens.count || index < 0 || index >= (int)desk_screens.count)
        return screen();
    const gui_screen_t *one = &desk_screens.screens[index];
    return (rect_t){one->x, one->y, one->width, one->height};
}

static rect_t primary(void)
{
    return screen_number(0);
}

/* Programs place things on the screen as if the first screen lay at 0,0 (gui_info gives its
   size); with a monitor left of the panel it does not, so their places move by this much */
static int origin_x(void)
{
    return primary().x;
}

static int origin_y(void)
{
    return primary().y;
}

/* The screen with x, y on it, else the one nearest to it across */
static int screen_index_at(int x, int y)
{
    int best = 0, best_distance = 1 << 30;
    for (int i = 0; i < screen_count(); ++i)
    {
        rect_t one = screen_number(i);
        int dx = x < one.x ? one.x - x : x >= one.x + one.w ? x - (one.x + one.w - 1) : 0;
        int dy = y < one.y ? one.y - y : y >= one.y + one.h ? y - (one.y + one.h - 1) : 0;
        if (dx + dy < best_distance)
        {
            best = i;
            best_distance = dx + dy;
        }
    }
    return best;
}

static rect_t screen_around(rect_t frame)
{
    return screen_number(screen_index_at(frame.x + frame.w / 2, frame.y + frame.h / 2));
}

/* The pointer stays on a screen: below a lower screen there is nothing to show it on */
static void keep_on_screens(int *x, int *y)
{
    if (screen_count() < 2)
        return;
    rect_t one = screen_number(screen_index_at(*x, *y));
    *x = max(one.x, min(*x, one.x + one.w - 1));
    *y = max(one.y, min(*y, one.y + one.h - 1));
}

static bool overlaps(const rect_t *a, const rect_t *b)
{
    return a->x < b->x + b->w && b->x < a->x + a->w && a->y < b->y + b->h && b->y < a->y + a->h;
}

/* Damage */

static void card_damage(rect_t *area);

/* The window whose own picture changed (GUI_REQ_PRESENT), while its damage is taken */
static int damage_source = -1;

static void damage(rect_t area)
{
    rect_t whole = screen();
    area = rect_intersection(&area, &whole);
    if (area.w <= 0 || area.h <= 0)
        return;
    /* The glass of a panel or a glass window blurs all that is below it, so it is drawn again
       as a whole. */
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && !windows[i].minimized &&
            (windows[i].role == WINDOW_PANEL ||
             ((windows[i].role == WINDOW_NORMAL || windows[i].role == WINDOW_POPUP) && (windows[i].flags & WINDOW_GLASS))))
        {
            rect_t zone = rect_intersection(&windows[i].frame, &whole);
            if (zone.w <= 0 || zone.h <= 0 || !overlaps(&zone, &area))
                continue;
            /* a glass window that draws itself again over the same things keeps its blur */
            if (i == damage_source && windows[i].backdrop_ok)
                continue;
            windows[i].backdrop_ok = false;
            area = rect_union(&area, &zone);
        }
    card_damage(&area);
    for (unsigned i = 0; i < dirty_count;)
        if (overlaps(&dirty[i], &area))
        {
            area = rect_union(&dirty[i], &area);
            dirty[i] = dirty[--dirty_count];
            i = 0;
        }
        else
            ++i;
    if (dirty_count == DIRTY_LIMIT)
    {
        for (unsigned i = 1; i < dirty_count; ++i)
            dirty[0] = rect_union(&dirty[0], &dirty[i]);
        area = rect_union(&dirty[0], &area);
        dirty_count = 0;
    }
    dirty[dirty_count++] = area;
}

static bool has_shadow(const window_t *window)
{
    return (window->role == WINDOW_NORMAL && !window->maximized && gui_settings.shadows) ||
           (window->role == WINDOW_POPUP && !(window->flags & WINDOW_GLASS));
}

/* Popups that ask for it have rounded corners. */
static int corner_radius(const window_t *window)
{
    return window->role == WINDOW_POPUP && (window->flags & WINDOW_ROUNDED) ? POPUP_RADIUS : 0;
}

/* Windows have rounded corners unless they fill the screen or a part of it. */
static int window_radius(const window_t *window)
{
    return window->role == WINDOW_NORMAL && !window->maximized && !window->snapped ? WINDOW_RADIUS : 0;
}

/* The frame with the shadow around it */
static rect_t outer_frame(const window_t *window)
{
    rect_t area = window->frame;
    if (corner_radius(window) || (window_radius(window) && has_shadow(window)))
        return (rect_t){area.x - ROUND_SHADOW, area.y - ROUND_SHADOW, area.w + 2 * ROUND_SHADOW,
                        area.h + 2 * ROUND_SHADOW + 3};
    if (has_shadow(window))
    {
        area.w += SHADOW;
        area.h += SHADOW;
    }
    return area;
}

static void damage_window(const window_t *window)
{
    damage(outer_frame(window));
}

static uint32_t sample_row(const window_t *window);

/* When the top of the program changes color, the top row and the border follow. */
static void check_row(window_t *window)
{
    if (window->role != WINDOW_NORMAL)
        return;
    uint32_t row = sample_row(window);
    if (row == window->row)
        return;
    window->row = row;
    if (window->minimized)
        return;
    rect_t frame = window->frame;
    int top = window->content.y - frame.y, bottom = frame.y + frame.h - (window->content.y + window->content.h);
    damage((rect_t){frame.x, frame.y, frame.w, top});
    damage((rect_t){frame.x, window->content.y, window->content.x - frame.x, window->content.h});
    damage((rect_t){window->content.x + window->content.w, window->content.y,
                    frame.x + frame.w - window->content.x - window->content.w, window->content.h});
    if (bottom > 0)
        damage((rect_t){frame.x, frame.y + frame.h - bottom, frame.w, bottom});
}

/* A label a window asked for beside a part of it, such as the name of a dock icon. It goes
   when the pointer is pressed, a key comes or the pointer leaves that window. */
static struct
{
    bool shown;
    int window;
    rect_t area;
    char text[48];
} tip;

static void hide_tip(void)
{
    if (tip.shown)
        damage(tip.area);
    tip.shown = false;
}

/* Geometry */

static bool resizable(const window_t *window)
{
    return window->role == WINDOW_NORMAL && !(window->flags & WINDOW_FIXED) && !window->maximized &&
           !window->shaded;
}

static int border_of(const window_t *window)
{
    if (window->role != WINDOW_NORMAL || window->maximized)
        return 0;
    if (window->flags & WINDOW_FULL) /* the program's pixels almost reach the edges, under
                                        the outline of one pixel; the edges still resize */
        return 1;
    return window->flags & WINDOW_FIXED ? 1 : BORDER;
}

/* How much of the frame height the top row takes from the content */
static int title_of(const window_t *window)
{
    return window->role == WINDOW_NORMAL && !(window->flags & WINDOW_FULL) && !window->fullscreen ? TITLE_HEIGHT : 0;
}

static void layout(window_t *window)
{
    int border = border_of(window);
    int title = title_of(window);
    window->content = (rect_t){window->frame.x + border, window->frame.y + border + title,
                               max(window->frame.w - 2 * border, 1),
                               window->shaded ? 0 : max(window->frame.h - 2 * border - title, 1)};
}

static rect_t frame_around(const window_t *window, int x, int y, int width, int height)
{
    int border = border_of(window);
    return (rect_t){x, y, width + 2 * border, height + 2 * border + title_of(window)};
}

/* The taskbar spans the top or the bottom edge; its rounded parts float PANEL_GAP inside its
   window. A panel that hides itself keeps only a strip of its parts on the screen. */
static rect_t panel_frame(const window_t *panel, bool tucked)
{
    (void)panel;
    rect_t first = primary();
    int height = gui_panel_height();
    int bottom = first.y + first.h;
    int y = gui_settings.taskbar_top ? first.y : bottom - height;
    /* Hidden, the taskbar leaves the edge of its parts on the screen, past the clear gap. */
    if (tucked)
        y = gui_settings.taskbar_top ? first.y + gui_panel_gap() + PANEL_STRIP - height
                                     : bottom - gui_panel_gap() - PANEL_STRIP;
    return (rect_t){first.x, y, first.w, height};
}

/* Panels that hide themselves leave the work area alone, apart from their strips, so
   maximized windows keep their size while a panel comes and goes. */
static rect_t work_area_in(rect_t area)
{
    rect_t work = area;
    rect_t first = primary();
    if (area.x != first.x || area.y != first.y)
        return work; /* the taskbar is on the first screen */
    for (int i = 0; i < order_count; ++i)
    {
        const window_t *panel = &windows[order[i]];
        if (panel->role != WINDOW_PANEL)
            continue;
        rect_t frame = panel_frame(panel, gui_settings.taskbar_autohide);
        if (gui_settings.taskbar_top)
        {
            int bottom = frame.y + frame.h;
            if (bottom > work.y)
            {
                work.h -= bottom - work.y;
                work.y = bottom;
            }
        }
        else if (frame.y < work.y + work.h)
            work.h = frame.y - work.y;
    }
    return work;
}

/* The work area of the first screen: new windows, notifications */
static rect_t work_area(void)
{
    return work_area_in(primary());
}

/* The work area of the screen a window is on */
static rect_t work_area_of(const window_t *window)
{
    return work_area_in(screen_around(window->frame));
}

static rect_t title_area(const window_t *window)
{
    int border = border_of(window);
    return (rect_t){window->frame.x + border, window->frame.y + border,
                    window->frame.w - 2 * border, TITLE_HEIGHT};
}

static int button_count(const window_t *window)
{
    return window->flags & WINDOW_FIXED ? 2 : 3;
}

/* Minimize, maximize and close share one capsule at the right of the top row. */
static rect_t buttons_capsule(const window_t *window)
{
    rect_t title = title_area(window);
    int width = button_count(window) * CAPSULE_BUTTON + 4;
    return (rect_t){title.x + title.w - CAPSULE_GAP - width, title.y + CAPSULE_TOP, width, CAPSULE_HEIGHT};
}

/* Buttons from the left: minimize, maximize (unless the size is fixed), close */
static int button_slot(const window_t *window, int button)
{
    return button == HIT_MINIMIZE ? 0 : button == HIT_MAXIMIZE ? 1 : button_count(window) - 1;
}

static rect_t button_area(const window_t *window, int button)
{
    rect_t capsule = buttons_capsule(window);
    return (rect_t){capsule.x + 2 + button_slot(window, button) * CAPSULE_BUTTON, capsule.y, CAPSULE_BUTTON,
                    CAPSULE_HEIGHT};
}

static void title_text(const window_t *window, char *text)
{
    text[0] = '\0';
    text_append(text_append(text, window->title), window->hung ? " (Not responding)" : "");
}

/* The title capsule at the left: the icon and the name, and the menu titles when it is open */
static int capsule_room(const window_t *window)
{
    rect_t title = title_area(window);
    int room = buttons_capsule(window).x - CAPSULE_GAP - (title.x + CAPSULE_GAP);
    if (window->flags & WINDOW_FULL) /* the middle belongs to the program */
        room = min(room, title.w / 2 - window->center_half - 2 * CAPSULE_GAP);
    return max(room, CAPSULE_HEIGHT);
}

static int menu_width(const window_t *window, int menu)
{
    return gfx_text_width(window->menus[menu]) + 16;
}

static int menus_width(const window_t *window)
{
    int open = MENU_SPACE + 4;
    for (int i = 0; i < window->menu_count; ++i)
        open += menu_width(window, i);
    return open;
}

/* The part with the icon and the name; while the capsule opens, the name gives way to the menus
   when the room is short, down to the icon alone. */
static int capsule_closed(const window_t *window)
{
    char text[GUI_TITLE_CAPACITY + 20];
    title_text(window, text);
    int room = capsule_room(window);
    int width = min(8 + APP_ICON_SIZE / 2 + 7 + (text[0] ? gfx_text_width(text) + 12 : -3), room);
    if (window->menu_count && window->expand)
    {
        int fit = max(room - menus_width(window), GUI_CAPSULE_ICON);
        if (fit < width)
            width -= (width - fit) * window->expand / 256;
    }
    return width;
}

static rect_t title_capsule(const window_t *window)
{
    rect_t title = title_area(window);
    int width = capsule_closed(window);
    if (window->menu_count && window->expand)
        width = min(width + menus_width(window) * window->expand / 256, capsule_room(window));
    return (rect_t){title.x + CAPSULE_GAP, title.y + CAPSULE_TOP, width, CAPSULE_HEIGHT};
}

/* Where a menu title stands once the capsule is open */
static rect_t menu_area(const window_t *window, int menu)
{
    rect_t capsule = title_capsule(window);
    int x = capsule.x + capsule_closed(window) + MENU_SPACE - 6;
    for (int i = 0; i < menu; ++i)
        x += menu_width(window, i);
    return (rect_t){x, capsule.y + 2, menu_width(window, menu), CAPSULE_HEIGHT - 4};
}

static int hit(const window_t *window, int x, int y, int *edges)
{
    *edges = 0;
    if (!rect_contains(&window->frame, x, y))
        return HIT_NONE;
    if (window->role != WINDOW_NORMAL || window->fullscreen)
        return HIT_CONTENT;
    rect_t frame = window->frame;
    if (resizable(window))
    {
        int found = 0;
        if (x < frame.x + BORDER)
            found |= EDGE_LEFT;
        else if (x >= frame.x + frame.w - BORDER)
            found |= EDGE_RIGHT;
        if (y < frame.y + BORDER)
            found |= EDGE_TOP;
        else if (y >= frame.y + frame.h - BORDER)
            found |= EDGE_BOTTOM;
        if (found & (EDGE_LEFT | EDGE_RIGHT))
        {
            if (y < frame.y + CORNER)
                found |= EDGE_TOP;
            else if (y >= frame.y + frame.h - CORNER)
                found |= EDGE_BOTTOM;
        }
        if (found & (EDGE_TOP | EDGE_BOTTOM))
        {
            if (x < frame.x + CORNER)
                found |= EDGE_LEFT;
            else if (x >= frame.x + frame.w - CORNER)
                found |= EDGE_RIGHT;
        }
        if (found)
        {
            *edges = found;
            return HIT_EDGE;
        }
    }
    rect_t title = title_area(window);
    if (rect_contains(&title, x, y))
    {
        static const int list[] = {HIT_CLOSE, HIT_MAXIMIZE, HIT_MINIMIZE};
        for (unsigned i = 0; i < 3; ++i)
        {
            if (list[i] == HIT_MAXIMIZE && (window->flags & WINDOW_FIXED))
                continue;
            rect_t button = button_area(window, list[i]);
            if (rect_contains(&button, x, y))
                return list[i];
        }
        rect_t capsule = title_capsule(window);
        if (!rect_contains(&capsule, x, y))
            return (window->flags & WINDOW_FULL) && absolute(x - (title.x + title.w / 2)) < window->center_half
                       ? HIT_CONTENT
                       : HIT_TITLE;
        if (window->expanded && window->expand == 256)
            for (int i = 0; i < window->menu_count; ++i)
            {
                rect_t menu = menu_area(window, i);
                menu.y = capsule.y;
                menu.h = capsule.h;
                if (rect_contains(&menu, x, y) && menu.x + menu.w <= capsule.x + capsule.w)
                {
                    hit_menu = i;
                    return HIT_APP_MENU;
                }
            }
        return HIT_CAPSULE;
    }
    return rect_contains(&window->content, x, y) ? HIT_CONTENT : HIT_FRAME;
}
