/* The compositor: the stacking order, focus, shading, maximizing, snapping, remembered places,
   creating and destroying windows. Part of composit.c's translation unit: composit.c includes this
   file where it stands, so its types, state and the helpers above that point are in scope. */

/* Windows and the stacking order */

static int layer(const window_t *window)
{
    switch (window->role)
    {
    case WINDOW_DESKTOP:
        return 0;
    case WINDOW_NORMAL:
        return window->topmost ? 2 : 1;
    case WINDOW_PANEL:
        return 3;
    default:
        return 4;
    }
}

static void stack_remove(int index)
{
    int position = 0;
    while (position < order_count && order[position] != index)
        ++position;
    if (position == order_count)
        return;
    for (; position + 1 < order_count; ++position)
        order[position] = order[position + 1];
    --order_count;
}

static void stack_insert(int index)
{
    int rank = layer(&windows[index]);
    int position = order_count;
    while (position > 0 && layer(&windows[order[position - 1]]) > rank)
        --position;
    for (int i = order_count; i > position; --i)
        order[i] = order[i - 1];
    order[position] = index;
    ++order_count;
}

static void raise(int index)
{
    if (order_count && order[order_count - 1] == index)
        return;
    stack_remove(index);
    stack_insert(index);
    damage_window(&windows[index]);
}

/* The window goes below the others of its layer. */
static void lower(int index)
{
    stack_remove(index);
    int rank = layer(&windows[index]);
    int position = 0;
    while (position < order_count && layer(&windows[order[position]]) < rank)
        ++position;
    for (int i = order_count; i > position; --i)
        order[i] = order[i - 1];
    order[position] = index;
    ++order_count;
    damage_window(&windows[index]);
}

static int find(uint32_t id)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].id == id)
            return i;
    return -1;
}

static int owned(uint32_t id, uint32_t pid)
{
    int index = find(id);
    return index >= 0 && windows[index].owner == pid ? index : -1;
}

/* The clear pixels of a panel let the pointer through to what is below. */
static bool clear_at(const window_t *window, int x, int y)
{
    if (window->role != WINDOW_PANEL || !window->pixels)
        return false;
    int column = x - window->frame.x, row = y - window->frame.y;
    if (column < 0 || row < 0 || column >= window->surface_width || row >= window->surface_height)
        return true;
    return (window->pixels[row * window->surface_width + column] >> 24) >= 200u; /* shadows too */
}

/* A fullscreen window on top of the other normal ones hides the taskbar */
static bool panels_hidden(void)
{
    for (int i = order_count - 1; i >= 0; --i)
    {
        const window_t *window = &windows[order[i]];
        if (window->role == WINDOW_NORMAL && !window->minimized)
            return window->fullscreen;
    }
    return false;
}

static int window_at(int x, int y)
{
    bool hidden = panels_hidden();
    for (int i = order_count - 1; i >= 0; --i)
    {
        const window_t *window = &windows[order[i]];
        if (hidden && window->role == WINDOW_PANEL)
            continue;
        if (!window->minimized && rect_contains(&window->frame, x, y) && !clear_at(window, x, y))
            return order[i];
    }
    return -1;
}

static int top_popup(void)
{
    for (int i = order_count - 1; i >= 0; --i)
        if (windows[order[i]].role == WINDOW_POPUP)
            return order[i];
    return -1;
}

static void send_simple(const window_t *window, uint32_t type)
{
    gui_header_t event = {.type = type, .window = window->id};
    send(window->owner, &event, sizeof(event));
}

static void send_focus(int index, bool focused)
{
    if (index < 0 || !windows[index].used)
        return;
    gui_command_t event = {.type = GUI_EVT_FOCUS, .window = windows[index].id, .command = focused};
    send(windows[index].owner, &event, sizeof(event));
}

static void collapse(int index);

static void set_focus(int index)
{
    if (index == focus)
        return;
    int old = focus;
    focus = index;
    if (old >= 0 && windows[old].used)
        collapse(old);
    if (old >= 0 && windows[old].used)
    {
        if (windows[old].role == WINDOW_NORMAL)
            damage(title_area(&windows[old]));
        damage_window(&windows[old]);
        send_focus(old, false);
    }
    if (index >= 0)
    {
        windows[index].stamp = ++next_stamp;
        damage_window(&windows[index]);
        send_focus(index, true);
    }
    panels_dirty = true;
}

/* Normal windows come to the front; the desktop only takes the keyboard. */
static bool has_shadow_alpha(unsigned alpha)
{
    return gui_settings.shadows && alpha > 24;
}

/* Where windows shrink to: the taskbar (its middle), or the bottom of the screen */
static rect_t taskbar_spot(void)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_PANEL && !windows[i].tucked)
        {
            rect_t f = windows[i].frame;
            return (rect_t){f.x + f.w / 2 - 40, f.y + f.h / 2 - 25, 80, 50};
        }
    return (rect_t){screen_w / 2 - 40, screen_h - 60, 80, 50};
}

/* A small frame around where the window was started from: the last press when it was a
   moment ago, else the middle of the window */
static rect_t start_spot(const window_t *window)
{
    rect_t f = window->frame;
    int x = f.x + f.w / 2, y = f.y + f.h / 2;
    if (app_api->milliseconds() - click_time < 2000u)
    {
        x = click_x;
        y = click_y;
    }
    int w = max(f.w / 5, 40), h = max(f.h / 5, 30);
    /* from the press, grown a fifth of the way towards the window: it seems to come out of it */
    return (rect_t){x + (f.x + f.w / 2 - x) / 5 - w / 2, y + (f.y + f.h / 2 - y) / 5 - h / 2, w, h};
}

static rect_t shrunk(rect_t f, int percent)
{
    int w = f.w * percent / 100, h = f.h * percent / 100;
    return (rect_t){f.x + (f.w - w) / 2, f.y + (f.h - h) / 2, w, h};
}

/* Where a popup's glass ends: its card (the largest lens) or else its content, and the corners */
static rect_t morph_target(const window_t *window, int *radius)
{
    int best = -1;
    for (int i = 0; i < window->lens_count; ++i)
        if (best < 0 || window->lens[i].w * window->lens[i].h > window->lens[best].w * window->lens[best].h)
            best = i;
    if (best >= 0)
    {
        const gui_lens_shape_t *shape = &window->lens[best];
        *radius = shape->radius;
        return (rect_t){window->content.x + shape->x, window->content.y + shape->y, shape->w, shape->h};
    }
    *radius = max(window_radius(window), corner_radius(window));
    return window->content;
}

static void transition(window_t *window, int kind)
{
    transition_t *fx = &window->fx;
    uint32_t now = app_api->milliseconds();
    uint32_t base = kind == FX_OPEN || kind == FX_REVEAL  ? motion_theme.window_open_ms
                    : kind == FX_MORPH                    ? motion_theme.window_open_ms + 80u
                    : kind == FX_SLIDE || kind == FX_POP ? motion_theme.switch_ms
                                                          : motion_theme.minimize_ms;
    uint32_t length = motion_ms(base);
    if (!length || window->shaded)
    {
        if (fx->kind)
            damage(fx->drawn);
        fx->kind = FX_NONE;
        return;
    }
    /* a transition under way turns around from where it is */
    rect_t now_frame = fx->kind ? fx_frame(fx, now, 0) : window->frame;
    unsigned now_alpha = 256;
    if (fx->kind)
        (void)fx_frame(fx, now, &now_alpha);
    rect_t frame = window->frame;
    transition_t next = {.kind = (uint8_t)kind, .curve = TWEEN_EASE_OUT, .start = now, .length = length,
                         .drawn = fx->kind ? fx->drawn : frame};
    switch (kind)
    {
    case FX_OPEN:
        next.from = start_spot(window);
        next.to = frame;
        next.alpha_from = 0;
        next.alpha_to = 256;
        break;
    case FX_MINIMIZE:
        next.from = now_frame;
        next.to = taskbar_spot();
        next.alpha_from = fx->kind ? now_alpha : 256;
        next.alpha_to = 0;
        next.curve = TWEEN_EASE_IN;
        break;
    case FX_RESTORE:
        next.from = fx->kind ? now_frame : taskbar_spot();
        next.to = frame;
        next.alpha_from = fx->kind ? now_alpha : 0;
        next.alpha_to = 256;
        break;
    case FX_POP:
        next.from = shrunk(frame, 94);
        next.from.y -= 4;
        next.to = frame;
        next.alpha_from = 0;
        next.alpha_to = 256;
        break;
    case FX_MORPH:
    {
        int radius = 0;
        next.from = window->anchor;
        next.to = morph_target(window, &radius);
        next.radius_from = (int16_t)(min(window->anchor.w, window->anchor.h) / 2);
        next.radius_to = (int16_t)radius;
        next.alpha_from = next.alpha_to = 256;
        next.drawn = window->anchor;
        break;
    }
    case FX_REVEAL:
        next.from = frame;
        next.from.y += gui_settings.taskbar_top ? -frame.h : frame.h;
        next.to = frame;
        next.alpha_from = next.alpha_to = 256;
        break;
    default: /* FX_SLIDE */
        next.from = (rect_t){frame.x, frame.y + 10, frame.w, frame.h};
        next.to = frame;
        next.alpha_from = next.alpha_to = 256;
        break;
    }
    *fx = next;
}

/* A closing window leaves a picture of itself that fades and shrinks a little */
static void fade_out(window_t *window)
{
    uint32_t length = motion_ms(motion_theme.window_close_ms);
    if (!length || window->role != WINDOW_NORMAL || window->minimized || !window->pixels || window->shaded)
        return;
    int slot = -1;
    for (int i = 0; i < GHOST_LIMIT && slot < 0; ++i)
        if (!ghosts[i].used)
            slot = i;
    if (slot < 0)
        return;
    int sw = window->surface_width, sh = window->surface_height;
    int w = min(sw, GHOST_WIDTH), h = max(sh * w / max(sw, 1), 1);
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)(w * h) * 4u, 0, &address);
    if (shm < 0 || !address)
        return;
    uint32_t *picture = (uint32_t *)address;
    for (int y = 0; y < h; ++y)
    {
        const uint32_t *row = window->pixels + (y * sh / h) * sw;
        for (int x = 0; x < w; ++x)
            picture[y * w + x] = row[x * sw / w];
    }
    gfx_gpu_surface(picture, (uint32_t)(w * h) * 4u, (uint32_t)shm);
    rect_t from = window->fx.kind ? fx_frame(&window->fx, app_api->milliseconds(), 0) : window->content;
    ghosts[slot] = (ghost_t){.used = true, .pixels = picture, .width = w, .height = h, .shm = (uint32_t)shm,
                                          .fx = {.kind = FX_CLOSE, .curve = TWEEN_EASE_IN,
                                                 .start = app_api->milliseconds(), .length = length,
                                                 .from = from, .to = shrunk(from, 92), .alpha_from = 256,
                                                 .alpha_to = 0, .drawn = from}};
}

static void activate(int index)
{
    window_t *window = &windows[index];
    if (window->role != WINDOW_NORMAL && window->role != WINDOW_DESKTOP)
        return;
    if (window->role == WINDOW_NORMAL && window->desk != desk)
        switch_desk(window->desk, false); /* its desktop comes into view */
    if (window->minimized)
    {
        window->minimized = false;
        if (window->role == WINDOW_NORMAL)
            transition(window, FX_RESTORE);
        damage_window(window);
    }
    if (window->role == WINDOW_NORMAL)
        raise(index);
    set_focus(index);
}

static void focus_next(void)
{
    for (int i = order_count - 1; i >= 0; --i)
    {
        const window_t *window = &windows[order[i]];
        if (window->role == WINDOW_NORMAL && !window->minimized)
        {
            set_focus(order[i]);
            return;
        }
    }
    for (int i = 0; i < order_count; ++i)
        if (windows[order[i]].role == WINDOW_DESKTOP)
        {
            set_focus(order[i]);
            return;
        }
    set_focus(-1);
}

static void minimize(int index)
{
    window_t *window = &windows[index];
    if (window->role != WINDOW_NORMAL || window->minimized)
        return;
    window->minimized = true;
    transition(window, FX_MINIMIZE);
    damage_window(window);
    if (focus == index)
        focus_next();
    panels_dirty = true;
}

static void request_resize(window_t *window)
{
    if (window->resize_pending || window->shaded)
        return;
    if (window->content.w == window->surface_width && window->content.h == window->surface_height)
        return;
    window->resize_pending = true;
    window->asked_width = window->content.w;
    window->asked_height = window->content.h;
    gui_size_t event = {.type = GUI_EVT_RESIZE,
                        .window = window->id,
                        .width = (uint32_t)window->content.w,
                        .height = (uint32_t)window->content.h};
    send(window->owner, &event, sizeof(event));
}

static void set_frame(window_t *window, rect_t frame)
{
    damage_window(window);
    /* a window that opens or pops while it changes its size opens into the new frame */
    if (window->fx.kind == FX_OPEN || window->fx.kind == FX_POP || window->fx.kind == FX_SLIDE)
    {
        damage(window->fx.drawn);
        int dx = frame.x - window->frame.x, dy = frame.y - window->frame.y;
        int dw = frame.w - window->frame.w, dh = frame.h - window->frame.h;
        window->fx.from = (rect_t){window->fx.from.x + dx, window->fx.from.y + dy,
                                   max(1, window->fx.from.w + dw), max(1, window->fx.from.h + dh)};
        window->fx.to = frame;
    }
    window->frame = frame;
    layout(window);
    if (window->fx.kind == FX_REVEAL)
    {
        window->fx.from = frame;
        window->fx.from.y += gui_settings.taskbar_top ? -frame.h : frame.h;
        window->fx.to = frame;
    }
    if (window->fx.kind == FX_MORPH)
    {
        int radius = 0;
        window->fx.to = morph_target(window, &radius);
        window->fx.radius_to = (int16_t)radius;
    }
    damage_window(window);
    request_resize(window);
}

/* Rolling up keeps only the title bar; the program keeps its size meanwhile. */
static void shade(int index, bool on)
{
    window_t *window = &windows[index];
    if (window->role != WINDOW_NORMAL || window->shaded == on || (on && window->maximized))
        return;
    damage_window(window);
    if (on)
    {
        window->shade_height = window->frame.h;
        window->shaded = true;
        window->frame.h = 2 * border_of(window) + TITLE_HEIGHT;
    }
    else
    {
        window->shaded = false;
        window->frame.h = window->shade_height;
    }
    layout(window);
    damage_window(window);
    request_resize(window);
}

static void fullscreen(int index, bool on)
{
    window_t *window = &windows[index];
    if (window->role != WINDOW_NORMAL || window->fullscreen == on)
        return;
    shade(index, false);
    damage(screen());
    if (on)
    {
        if (!window->maximized && !window->snapped)
            window->restore = window->frame;
        window->snapped = false;
        window->maximized = true;
        window->fullscreen = true;
        set_frame(window, screen());
    }
    else
    {
        window->fullscreen = false;
        window->maximized = false;
        set_frame(window, window->restore);
    }
    damage(screen());
    places_dirty = true;
    places_time = app_api->milliseconds();
}

static void maximize(int index, bool on)
{
    window_t *window = &windows[index];
    if (window->role != WINDOW_NORMAL || (window->flags & WINDOW_FIXED) || window->maximized == on)
        return;
    shade(index, false);
    if (on)
    {
        if (!window->snapped)
            window->restore = window->frame;
        window->snapped = false;
        damage_window(window);
        window->maximized = true;
        set_frame(window, work_area_of(window));
    }
    else
    {
        damage_window(window);
        window->maximized = false;
        window->snapped = false;
        set_frame(window, window->restore);
    }
    places_dirty = true;
    places_time = app_api->milliseconds();
}

static rect_t snap_target(int side, const window_t *window)
{
    rect_t work = work_area_of(window);
    int half_w = work.w / 2;
    int half_h = work.h / 2;
    bool right = side == SNAP_RIGHT || side == SNAP_TOP_RIGHT || side == SNAP_BOTTOM_RIGHT;
    bool bottom = side == SNAP_BOTTOM_LEFT || side == SNAP_BOTTOM_RIGHT;
    rect_t target = {right ? work.x + half_w : work.x, bottom ? work.y + half_h : work.y,
                     right ? work.w - half_w : half_w, bottom ? work.h - half_h : half_h};
    if (side == SNAP_LEFT || side == SNAP_RIGHT)
    {
        target.y = work.y;
        target.h = work.h;
    }
    else if (side == SNAP_TALL)
        target = (rect_t){window->frame.x, work.y, window->frame.w, work.h};
    else if (side == SNAP_MAXIMIZE)
        target = work;
    return target;
}

static void snap(int index, int side)
{
    window_t *window = &windows[index];
    if (window->role != WINDOW_NORMAL || (window->flags & WINDOW_FIXED))
        return;
    shade(index, false);
    if (!window->snapped && !window->maximized)
        window->restore = window->frame;
    rect_t target = snap_target(side, window);
    damage_window(window);
    window->maximized = false;
    window->snapped = true;
    window->snap_side = side;
    set_frame(window, target);
}

static void unsnap(int index)
{
    window_t *window = &windows[index];
    if (!window->snapped)
        return;
    window->snapped = false;
    set_frame(window, window->restore);
}

/* Win+Up and Win+Down walk from a half to its quarters and on to a maximized or restored
   window; with Shift, Win+Up gives the full height. */
static void window_up(int index, bool tall)
{
    window_t *window = &windows[index];
    if (tall)
    {
        if (!window->maximized)
            snap(index, SNAP_TALL);
        return;
    }
    int side = window->snapped ? window->snap_side : SNAP_NONE;
    if (side == SNAP_LEFT || side == SNAP_RIGHT)
        snap(index, side == SNAP_LEFT ? SNAP_TOP_LEFT : SNAP_TOP_RIGHT);
    else if (side == SNAP_BOTTOM_LEFT || side == SNAP_BOTTOM_RIGHT)
        snap(index, side == SNAP_BOTTOM_LEFT ? SNAP_LEFT : SNAP_RIGHT);
    else
        maximize(index, true);
}

static void window_down(int index)
{
    window_t *window = &windows[index];
    int side = window->snapped ? window->snap_side : SNAP_NONE;
    if (window->maximized)
        maximize(index, false);
    else if (side == SNAP_LEFT || side == SNAP_RIGHT)
        snap(index, side == SNAP_LEFT ? SNAP_BOTTOM_LEFT : SNAP_BOTTOM_RIGHT);
    else if (side == SNAP_TOP_LEFT || side == SNAP_TOP_RIGHT)
        snap(index, side == SNAP_TOP_LEFT ? SNAP_LEFT : SNAP_RIGHT);
    else if (side != SNAP_NONE)
        unsnap(index);
    else
        minimize(index);
}

/* Win+Left and Win+Right keep a quarter in its row. */
static rect_t keep_reachable(rect_t frame);

/* Win+Shift+Left/Right with two screens: the window goes to the nearest screen that way (-1
   left, 1 right), at the same place in it; maximized or snapped it stays so there */
static void move_to_screen(int index, int step)
{
    window_t *window = &windows[index];
    int from = screen_index_at(window->frame.x + window->frame.w / 2, window->frame.y + window->frame.h / 2);
    rect_t here = screen_number(from);
    int to = -1, nearest = 1 << 30;
    for (int i = 0; i < screen_count(); ++i)
    {
        rect_t one = screen_number(i);
        int distance = (one.x - here.x) * step;
        if (i != from && distance > 0 && distance < nearest)
        {
            to = i;
            nearest = distance;
        }
    }
    if (to < 0)
        return;
    rect_t a = screen_number(from), b = screen_number(to);
    int dx = b.x - a.x, dy = b.y - a.y;
    window->restore.x += dx;
    window->restore.y += dy;
    rect_t moved = window->frame;
    moved.x += dx;
    moved.y += dy;
    if (window->maximized)
        set_frame(window, work_area_in(b));
    else if (window->snapped)
    {
        damage_window(window);
        window->frame = moved; /* snap_target looks at the screen the window is on */
        set_frame(window, snap_target(window->snap_side, window));
    }
    else
    {
        moved.w = min(moved.w, b.w);
        moved.h = min(moved.h, b.h);
        moved.x = max(b.x, min(moved.x, b.x + b.w - moved.w));
        moved.y = max(b.y, min(moved.y, b.y + b.h - moved.h));
        set_frame(window, keep_reachable(moved));
    }
    places_dirty = true;
}

static void window_across(int index, bool left)
{
    const window_t *window = &windows[index];
    int side = window->snapped ? window->snap_side : SNAP_NONE;
    if (side == SNAP_TOP_LEFT || side == SNAP_TOP_RIGHT)
        snap(index, left ? SNAP_TOP_LEFT : SNAP_TOP_RIGHT);
    else if (side == SNAP_BOTTOM_LEFT || side == SNAP_BOTTOM_RIGHT)
        snap(index, left ? SNAP_BOTTOM_LEFT : SNAP_BOTTOM_RIGHT);
    else
        snap(index, left ? SNAP_LEFT : SNAP_RIGHT);
}

static void set_topmost(int index, bool on)
{
    windows[index].topmost = on;
    stack_remove(index);
    stack_insert(index);
    damage_window(&windows[index]);
}

/* The title bar stays where the pointer can reach it. */
static rect_t keep_reachable(rect_t frame)
{
    rect_t work = work_area_in(screen_around(frame));
    frame.x = max(min(frame.x, screen_w - 80), 80 - frame.w);
    frame.y = max(min(frame.y, work.y + work.h - TITLE_HEIGHT - 4), work.y);
    return frame;
}

/* Remembered places */

static int place_find(const char *program)
{
    for (unsigned i = 0; i < place_count; ++i)
        if (text_same_nocase(places[i].program, program))
            return (int)i;
    return -1;
}

static bool parse_int(const char **text, int *value)
{
    bool negative = **text == '-';
    if (negative)
        ++*text;
    if (**text < '0' || **text > '9')
        return false;
    int result = 0;
    while (**text >= '0' && **text <= '9')
        result = result * 10 + (*(*text)++ - '0');
    *value = negative ? -result : result;
    if (**text == ',')
        ++*text;
    return true;
}

static void places_load(void)
{
    static char data[4096];
    uint32_t size = 0;
    if (app_api->read_file(PLACES_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    const char *next = data;
    char line[160];
    while ((next = items_next(next, line, sizeof(line))) != 0 && place_count < PLACE_LIMIT)
    {
        char *equals = line;
        while (*equals && *equals != '=')
            ++equals;
        if (*equals != '=')
            continue;
        *equals = '\0';
        const char *values = equals + 1;
        place_t place = {.program = ""};
        int numbers[5];
        bool ok = true;
        for (int i = 0; i < 5 && ok; ++i)
            ok = parse_int(&values, &numbers[i]);
        if (!ok || line[0] != '/')
            continue;
        text_copy(place.program, line, sizeof(place.program));
        place.frame = (rect_t){numbers[0], numbers[1], numbers[2], numbers[3]};
        place.maximized = numbers[4] != 0;
        places[place_count++] = place;
    }
}

static char *append_int(char *out, int value)
{
    if (value < 0)
    {
        *out++ = '-';
        value = -value;
    }
    return text_append_number(out, (uint32_t)value);
}

static void places_save(void)
{
    static char data[4096];
    char *out = data;
    *out = '\0';
    for (unsigned i = 0; i < place_count; ++i)
    {
        out = text_append(text_append(out, places[i].program), "=");
        out = text_append(append_int(out, places[i].frame.x), ",");
        out = text_append(append_int(out, places[i].frame.y), ",");
        out = text_append(append_int(out, places[i].frame.w), ",");
        out = text_append(append_int(out, places[i].frame.h), ",");
        out = text_append(append_int(out, places[i].maximized), "\n");
    }
    (void)app_api->write_file(PLACES_FILE, (const uint8_t *)data, text_length(data));
    places_dirty = false;
}

static void remember(const window_t *window)
{
    if (window->role != WINDOW_NORMAL || !window->program[0])
        return;
    rect_t frame = window->maximized || window->snapped ? window->restore : window->frame;
    if (window->shaded && !window->snapped)
        frame.h = window->shade_height;
    window_t probe = *window;
    probe.maximized = false;
    int border = border_of(&probe);
    int index = place_find(window->program);
    if (index < 0)
    {
        if (place_count == PLACE_LIMIT)
        {
            for (unsigned i = 1; i < place_count; ++i)
                places[i - 1] = places[i];
            --place_count;
        }
        index = (int)place_count++;
        text_copy(places[index].program, window->program, sizeof(places[index].program));
    }
    places[index].frame = (rect_t){frame.x, frame.y, frame.w - 2 * border,
                                   frame.h - 2 * border - title_of(window)};
    places[index].maximized = window->maximized;
    places_dirty = true;
    places_time = app_api->milliseconds();
}

/* Icons */

static const app_info_t *icon_of(const window_t *window)
{
    for (unsigned i = 0; i < ICON_LIMIT; ++i)
        if (icons[i].program[0] && text_same_nocase(icons[i].program, window->program))
            return &icons[i].info;
    unsigned slot = icon_next++ % ICON_LIMIT;
    text_copy(icons[slot].program, window->program, sizeof(icons[slot].program));
    (void)gui_program_info(window->program, &icons[slot].info);
    return &icons[slot].info;
}

/* Creating windows */

static bool core_process(uint32_t pid)
{
    process_info_t info;
    return app_api->process_next(pid - 1, &info) && info.pid == pid &&
           (info.flags & PROCESS_INFO_CORE);
}

static void place_panel(window_t *window)
{
    window->frame = panel_frame(window, gui_settings.taskbar_autohide && window->tucked);
    layout(window);
}

/* Menus of a panel and of the programs it starts, such as Start, bring a hidden panel out. */
static bool panel_family(uint32_t pid)
{
    process_info_t info;
    uint32_t parent = app_api->process_next(pid - 1, &info) && info.pid == pid ? info.parent : 0;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_PANEL &&
            (windows[i].owner == pid || windows[i].owner == parent))
            return true;
    return false;
}

static void place_normal(window_t *window, const gui_create_t *request)
{
    rect_t work = work_area();
    int width = min((int)request->width, work.w - 2 * BORDER);
    int height = min((int)request->height, work.h - 2 * BORDER - title_of(window));
    if (window->flags & WINDOW_FIXED)
    {
        width = (int)request->width;
        height = (int)request->height;
    }
    int remembered = gui_settings.remember && window->program[0] ? place_find(window->program) : -1;
    bool maximize_now = (request->flags & WINDOW_MAXIMIZED) != 0;
    int x;
    int y;
    if (remembered >= 0 && request->x == GUI_PLACE)
    {
        const place_t *place = &places[remembered];
        if (!(window->flags & WINDOW_FIXED))
        {
            width = min(max(place->frame.w, window->min_width), work.w - 2 * BORDER);
            height = min(max(place->frame.h, window->min_height), work.h - 2 * BORDER - title_of(window));
        }
        x = place->frame.x;
        y = place->frame.y;
        maximize_now |= place->maximized;
    }
    else if (request->x == GUI_PLACE || request->y == GUI_PLACE)
    {
        unsigned step = placed++ % 8;
        x = work.x + 40 + (int)step * 28;
        y = work.y + 24 + (int)step * 28;
    }
    else
    {
        x = request->x + origin_x();
        y = request->y + origin_y();
    }
    rect_t frame = frame_around(window, x, y, max(width, 1), max(height, 1));
    if (frame.x + frame.w > work.x + work.w)
        frame.x = max(work.x, work.x + work.w - frame.w);
    if (frame.y + frame.h > work.y + work.h)
        frame.y = max(work.y, work.y + work.h - frame.h);
    window->frame = keep_reachable(frame);
    layout(window);
    window->restore = window->frame;
    if (maximize_now && !(window->flags & WINDOW_FIXED))
    {
        window->maximized = true;
        window->frame = work_area();
        layout(window);
    }
}

static void place_popup(window_t *window, const gui_create_t *request)
{
    int x = request->x;
    int y = request->y;
    int parent = request->parent ? find(request->parent) : -1;
    if (x == GUI_PLACE || y == GUI_PLACE)
    {
        rect_t first = primary();
        x = first.x + (first.w - (int)request->width) / 2;
        y = first.y + (first.h - (int)request->height) / 2;
    }
    else if (parent >= 0)
    {
        x += windows[parent].content.x;
        y += windows[parent].content.y;
    }
    else
    {
        x += origin_x();
        y += origin_y();
    }
    window->asked_x = x, window->asked_y = y;
    x = max(min(x, screen_w - (int)request->width), 0);
    y = max(min(y, screen_h - (int)request->height), 0);
    window->frame = (rect_t){x, y, (int)request->width, (int)request->height};
    layout(window);
}

static void release_keys(void);

/* GLYPHS.DAT in shared memory every program may read: Noto Sans, the cells and emoji of desktop text */
static uint32_t glyphs_shm;

static void glyphs_load(void)
{
    static const char path[] = "/GUI/Fonts/GLYPHS.DAT";
    uint32_t head[8], count = 0;
    if (app_api->read_at(path, 0, (uint8_t *)head, sizeof(head), &count) != FAT32_OK ||
        count != sizeof(head) || head[0] != 0x34594C47u /* "GLY4" */ || head[7] < sizeof(head) ||
        head[7] > 16u * 1024u * 1024u)
        return;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(head[7], 0xFFFFFFFFu, &address);
    if (shm < 0)
        return;
    uint8_t *data = (uint8_t *)(uintptr_t)address;
    for (uint32_t offset = 0; offset < head[7]; offset += count)
        if (app_api->read_at(path, offset, data + offset, head[7] - offset, &count) != FAT32_OK ||
            !count)
        {
            (void)app_api->shm_unmap((uint32_t)shm);
            return;
        }
    glyphs_shm = (uint32_t)shm;
    gfx_glyphs_at(data, head[7]);
}

static void create(uint32_t sender, const gui_create_t *request)
{
    gui_created_t reply = {.type = GUI_EVT_CREATED, .tag = request->tag, .glyphs = glyphs_shm};
    int index = 0;
    while (index < WINDOW_LIMIT && windows[index].used)
        ++index;
    bool allowed = request->role == WINDOW_NORMAL || request->role == WINDOW_POPUP ||
                   ((request->role == WINDOW_DESKTOP || request->role == WINDOW_PANEL) &&
                    core_process(sender));
    uintptr_t address = 0;
    uint32_t size = 0;
    if (index == WINDOW_LIMIT || !allowed || request->role > WINDOW_POPUP || !request->width ||
        !request->height || request->width > 4096 || request->height > 4096 ||
        app_api->shm_map(request->shm, &address, &size) < 0)
    {
        send(sender, &reply, sizeof(reply));
        return;
    }
    if (size < request->width * request->height * 4u)
    {
        (void)app_api->shm_unmap(request->shm);
        send(sender, &reply, sizeof(reply));
        return;
    }
    window_t *window = &windows[index];
    *window = (window_t){.used = true,
                         .id = ++next_id,
                         .owner = sender,
                         .role = request->role,
                         .flags = request->flags,
                         .shm = request->shm,
                         .pixels = (const uint32_t *)(uintptr_t)address,
                         .surface_width = (int)request->width,
                         .surface_height = (int)request->height,
                         .min_width = max((int)request->min_width, 1),
                         .min_height = max((int)request->min_height, 1),
                         .menu_open = -1,
                         .menu_wanted = -1,
                         .center_half = GUI_CENTER_HALF};
    gfx_gpu_surface(window->pixels, size, request->shm); /* the GPU may copy it (README: Grafika na GPU) */
    text_copy(window->title, request->title, sizeof(window->title));
    window->row = sample_row(window);
    window->desk = (uint8_t)desk; /* new windows open on the desktop in view */
    if (request->program[0])
        text_copy(window->program, request->program, sizeof(window->program));
    else
    {
        process_info_t info;
        if (app_api->process_next(sender - 1, &info) && info.pid == sender)
            text_copy(window->program, info.name, sizeof(window->program));
    }
    if (window->flags & WINDOW_FIXED)
    {
        window->min_width = (int)request->width;
        window->min_height = (int)request->height;
    }
    window->min_width = min(window->min_width, (int)request->width);
    window->min_height = min(window->min_height, (int)request->height);
    if (window->role == WINDOW_DESKTOP)
    {
        window->frame = screen();
        layout(window);
    }
    else if (window->role == WINDOW_PANEL)
    {
        /* A panel that hides itself shows for a moment first. The dock asks for its width. */
        window->frame.w = (int)request->width;
        window->frame.h = (int)request->height;
        window->idle = app_api->milliseconds();
        place_panel(window);
    }
    else if (window->role == WINDOW_POPUP)
    {
        window->panel_menu = panel_family(sender);
        place_popup(window, request);
    }
    else
        place_normal(window, request);
    stack_insert(index);
    damage_window(window);
    reply.window = window->id;
    reply.width = (uint32_t)window->content.w;
    reply.height = (uint32_t)window->content.h;
    window->resize_pending = (int)reply.width != window->surface_width ||
                             (int)reply.height != window->surface_height;
    window->asked_width = window->content.w;
    window->asked_height = window->content.h;
    send(sender, &reply, sizeof(reply));
    if (window->role == WINDOW_NORMAL || window->role == WINDOW_DESKTOP)
    {
        if (window->role == WINDOW_NORMAL || focus < 0)
            set_focus(index);
    }
    if (window->role == WINDOW_POPUP && window->panel_menu)
    {
        /* One panel of the taskbar at a time: Search opened over the Start menu closes it */
        for (int i = 0; i < WINDOW_LIMIT; ++i)
            if (i != index && windows[i].used && windows[i].role == WINDOW_POPUP && windows[i].panel_menu &&
                windows[i].owner != sender)
                send_simple(&windows[i], GUI_EVT_CLOSE);
        release_keys(); /* the Start menu came: the keys typed meanwhile are for it */
    }
    if (window->role == WINDOW_PANEL)
    {
        /* Maximized windows follow the work area. */
        for (int i = 0; i < WINDOW_LIMIT; ++i)
            if (windows[i].used && windows[i].maximized)
                set_frame(&windows[i], work_area_of(&windows[i]));
    }
    panels_dirty = true;
}

static void cancel_switch(void);
static void close_window_menu(void);

/* A popup of the floating taskbar closes into its button: its glass shrinks back */
static void shrink_back(const window_t *window)
{
    uint32_t length = motion_ms(motion_theme.window_close_ms + 40u);
    if (!window->anchored || !window->presented || window->role != WINDOW_POPUP ||
        (gui_panel_flat() && !window->anchor_point) || !length)
        return;
    int slot = -1;
    for (int i = 0; i < SHRINK_LIMIT && slot < 0; ++i)
        if (!shrinks[i].kind)
            slot = i;
    if (slot < 0)
        return;
    int radius = 0;
    rect_t from = morph_target(window, &radius);
    if (window->fx.kind == FX_MORPH)
    {
        /* closed while it grows: it turns around from where it is */
        uint32_t passed = app_api->milliseconds() - window->fx.start;
        unsigned amount = motion_ease(passed, window->fx.length);
        from = motion_rect(window->fx.from, window->fx.to, amount);
        radius = window->fx.radius_from + (window->fx.radius_to - window->fx.radius_from) * (int)amount / 256;
    }
    shrinks[slot] = (transition_t){.kind = FX_MORPH, .curve = TWEEN_EASE_OUT, .start = app_api->milliseconds(),
                                   .length = length, .from = from, .to = window->anchor, .alpha_from = 256,
                                   .alpha_to = 140, .radius_from = (int16_t)radius,
                                   .radius_to = (int16_t)(min(window->anchor.w, window->anchor.h) / 2)};
    /* what it covers at first, its shadow too, as fx_step counts it: the next step clears all of it */
    shrinks[slot].drawn = (rect_t){from.x - ROUND_SHADOW, from.y - ROUND_SHADOW, from.w + 2 * ROUND_SHADOW,
                                   from.h + 2 * ROUND_SHADOW + 3};
    damage(shrinks[slot].drawn);
}

static void destroy(int index)
{
    window_t *window = &windows[index];
    remember(window);
    shrink_back(window);
    fade_out(window);
    damage_window(window);
    /* a window closed while it opens: its animation drew outside the frame (a popup starts 4
       pixels higher), and no later step damages that */
    if (window->fx.kind)
    {
        damage(window->fx.drawn);
        window->fx.kind = FX_NONE;
    }
    stack_remove(index);
    gfx_gpu_forget(window->pixels);
    if (window->shm)
        (void)app_api->shm_unmap(window->shm);
    if (window->kept_out)
        (void)app_api->shm_unmap((uint32_t)window->kept_shm);
    window->kept_in = window->kept_out = 0;
    window->kept_room = window->kept_words = 0;
    window->backdrop_ok = false;
    if (active == index)
    {
        mode = MODE_NONE;
        active = -1;
    }
    if (hovered == index)
        hovered = -1;
    if (tip.shown && tip.window == index)
        hide_tip();
    if (hover_window == index)
        hover_window = -1;
    if (drag.target == index)
        drag.target = -1;
    if (switching)
        cancel_switch();
    if (keys_window == index)
    {
        keys_mode = KEYS_NONE;
        keys_window = -1;
    }
    if (window_menu.open && window_menu.window == index)
        close_window_menu();
    window->used = false;
    if (focus == index)
    {
        focus = -1;
        focus_next();
    }
    if (snap_shown && mode == MODE_NONE)
    {
        snap_shown = false;
        damage(snap_rect);
    }
    panels_dirty = true;
}

/* Panels */

static void send_windows(void)
{
    static gui_windows_t list;
    int normal[WINDOW_LIMIT];
    int count = 0;
    unsigned popups = 0;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_NORMAL && windows[i].desk == desk)
            normal[count++] = i;
        else if (windows[i].used && windows[i].role == WINDOW_POPUP)
            ++popups;
    for (int i = 1; i < count; ++i)
        for (int j = i; j > 0 && windows[normal[j]].id < windows[normal[j - 1]].id; --j)
        {
            int swap = normal[j];
            normal[j] = normal[j - 1];
            normal[j - 1] = swap;
        }
    for (int p = 0; p < WINDOW_LIMIT; ++p)
    {
        if (!windows[p].used || windows[p].role != WINDOW_PANEL)
            continue;
        int first = 0;
        do
        {
            list = (gui_windows_t){.type = GUI_EVT_WINDOWS,
                                   .window = windows[p].id,
                                   .total = (uint32_t)count,
                                   .first = (uint32_t)first,
                                   .popups = popups};
            for (int i = 0; i < (int)GUI_ENTRY_PART && first + i < count; ++i)
            {
                const window_t *window = &windows[normal[first + i]];
                gui_entry_t *entry = &list.entries[list.count++];
                entry->id = window->id;
                entry->pid = window->owner;
                entry->flags = (focus == normal[first + i] ? WINDOW_FOCUSED : 0) |
                               (window->minimized ? WINDOW_HIDDEN : 0);
                text_copy(entry->title, window->title, sizeof(entry->title));
                text_copy(entry->program, window->program, sizeof(entry->program));
            }
            send(windows[p].owner, &list, sizeof(list));
            first += (int)GUI_ENTRY_PART;
        } while (first < count);
    }
    panels_dirty = false;
}

static void broadcast(const void *message, uint32_t size)
{
    uint32_t sent[WINDOW_LIMIT];
    unsigned count = 0;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        if (!windows[i].used)
            continue;
        bool done = false;
        for (unsigned j = 0; j < count && !done; ++j)
            done = sent[j] == windows[i].owner;
        if (done)
            continue;
        sent[count++] = windows[i].owner;
        send(windows[i].owner, message, size);
    }
}

static void close_popups(int keep)
{
    bool above = keep < 0;
    for (int i = 0; i < order_count; ++i)
    {
        if (order[i] == keep)
            above = true;
        else if (above && windows[order[i]].role == WINDOW_POPUP)
            send_simple(&windows[order[i]], GUI_EVT_CLOSE);
    }
}
