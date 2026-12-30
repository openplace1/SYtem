/* The compositor: moving, resizing, snapping, drag and drop and the mouse. Part of composit.c's
   translation unit: composit.c includes this file where it stands, so its types, state and the
   helpers above that point are in scope. */

static void collapse_all(int except)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (i != except && windows[i].used)
            collapse(i);
}

static int edge_cursor(int edges)
{
    if ((edges & EDGE_LEFT && edges & EDGE_TOP) || (edges & EDGE_RIGHT && edges & EDGE_BOTTOM))
        return CURSOR_NWSE;
    if ((edges & EDGE_RIGHT && edges & EDGE_TOP) || (edges & EDGE_LEFT && edges & EDGE_BOTTOM))
        return CURSOR_NESW;
    if (edges & (EDGE_LEFT | EDGE_RIGHT))
        return CURSOR_EW;
    return edges ? CURSOR_NS : CURSOR_ARROW;
}

static void show_snap(bool shown, rect_t area)
{
    if (snap_shown == shown && (!shown || (area.x == snap_rect.x && area.w == snap_rect.w &&
                                           area.y == snap_rect.y && area.h == snap_rect.h)))
        return;
    if (snap_shown)
        damage(snap_rect);
    snap_shown = shown;
    snap_rect = area;
    if (shown)
        damage(snap_rect);
}

/* A window dragged to a screen edge snaps to that half, near a corner to that quarter; the
   top edge maximizes it. */
static int snap_side(void)
{
    rect_t work = work_area_in(screen_number(screen_index_at(pointer_x, pointer_y)));
    if (!gui_settings.window_snap || (windows[active].flags & WINDOW_FIXED))
        return SNAP_NONE;
    bool left = pointer_x <= 0;
    bool right = pointer_x >= screen_w - 1;
    bool top = pointer_y <= work.y;
    bool bottom = pointer_y >= work.y + work.h - 1;
    bool near_left = pointer_x < SNAP_CORNER;
    bool near_right = pointer_x >= screen_w - SNAP_CORNER;
    bool near_top = pointer_y < work.y + SNAP_CORNER;
    bool near_bottom = pointer_y >= work.y + work.h - SNAP_CORNER;
    if ((left && near_top) || (top && near_left))
        return SNAP_TOP_LEFT;
    if ((right && near_top) || (top && near_right))
        return SNAP_TOP_RIGHT;
    if ((left && near_bottom) || (bottom && near_left))
        return SNAP_BOTTOM_LEFT;
    if ((right && near_bottom) || (bottom && near_right))
        return SNAP_BOTTOM_RIGHT;
    return left ? SNAP_LEFT : right ? SNAP_RIGHT : top ? SNAP_MAXIMIZE : SNAP_NONE;
}

static void move_to(void)
{
    window_t *window = &windows[active];
    if (window->maximized || window->snapped)
    {
        if (absolute(pointer_x - grab_x - window->frame.x) < 6 &&
            absolute(pointer_y - grab_y - window->frame.y) < 6)
            return;
        /* The window comes back to its size under the pointer. */
        rect_t restore = window->restore;
        int share = window->frame.w ? grab_x * 1000 / window->frame.w : 500;
        grab_x = restore.w * share / 1000;
        grab_y = min(grab_y, TITLE_HEIGHT);
        damage_window(window);
        window->maximized = false;
        window->snapped = false;
        restore.x = pointer_x - grab_x;
        restore.y = pointer_y - grab_y;
        set_frame(window, restore);
    }
    rect_t frame = window->frame;
    frame.x = pointer_x - grab_x;
    frame.y = pointer_y - grab_y;
    frame = keep_reachable(frame);
    if (frame.x != window->frame.x || frame.y != window->frame.y)
    {
        damage_window(window);
        window->frame = frame;
        layout(window);
        damage_window(window);
    }
    int side = snap_side();
    show_snap(side != SNAP_NONE, side ? snap_target(side, window) : snap_rect);
}

static void end_move(void)
{
    if (capsule_grab && absolute(pointer_x - capsule_x) < 4 && absolute(pointer_y - capsule_y) < 4)
    {
        window_t *window = &windows[active];
        capsule_grab = false;
        mode = MODE_NONE;
        active = -1;
        window->expanded = !window->expanded;
        damage(title_area(window));
        return;
    }
    capsule_grab = false;
    int side = snap_side();
    show_snap(false, snap_rect);
    if (side == SNAP_MAXIMIZE)
        maximize(active, true);
    else if (side != SNAP_NONE)
        snap(active, side);
    if (side != SNAP_NONE)
        windows[active].restore = grab_restore;
    remember(&windows[active]);
    mode = MODE_NONE;
    active = -1;
}

static void resize_to(void)
{
    window_t *window = &windows[active];
    int border = border_of(window);
    int min_w = max(window->min_width + 2 * border, CAPSULE_BUTTON * 3 + 80);
    int min_h = window->min_height + 2 * border + title_of(window);
    int dx = pointer_x - grab_x;
    int dy = pointer_y - grab_y;
    rect_t frame = grab_frame;
    if (grab_edges & EDGE_LEFT)
    {
        int width = max(min(grab_frame.w - dx, screen_w), min_w);
        frame.x = grab_frame.x + grab_frame.w - width;
        frame.w = width;
    }
    if (grab_edges & EDGE_RIGHT)
        frame.w = max(min(grab_frame.w + dx, screen_w), min_w);
    if (grab_edges & EDGE_TOP)
    {
        int height = max(min(grab_frame.h - dy, screen_h), min_h);
        frame.y = grab_frame.y + grab_frame.h - height;
        frame.h = height;
    }
    if (grab_edges & EDGE_BOTTOM)
        frame.h = max(min(grab_frame.h + dy, screen_h), min_h);
    if (frame.x != window->frame.x || frame.y != window->frame.y || frame.w != window->frame.w ||
        frame.h != window->frame.h)
        set_frame(window, frame);
}

static void begin(int index, int kind)
{
    const window_t *window = &windows[index];
    mode = kind;
    active = index;
    grab_button = MOUSE_LEFT;
    grab_x = pointer_x - window->frame.x;
    grab_y = pointer_y - window->frame.y;
    grab_frame = window->frame;
    grab_restore = window->maximized || window->snapped ? window->restore : window->frame;
    if (window->shaded)
        grab_restore.h = window->shade_height;
}

/* Items carried over the taskbar may land anywhere along its parts, also between them. */
static int drop_window_at(int x, int y)
{
    int under = window_at(x, y);
    if (under >= 0 && windows[under].role != WINDOW_NORMAL && windows[under].role != WINDOW_DESKTOP)
        return under;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        const window_t *panel = &windows[i];
        if (panel->used && panel->role == WINDOW_PANEL && !panel->minimized && rect_contains(&panel->frame, x, y) &&
            y >= panel->frame.y + gui_panel_gap() - 4 && y < panel->frame.y + panel->frame.h - gui_panel_gap() + 4)
            return i;
    }
    return under;
}

static void drag_motion(void)
{
    damage(drag_area());
    int under = drop_window_at(pointer_x, pointer_y);
    if (under >= 0 && windows[under].role == WINDOW_NORMAL &&
        !rect_contains(&windows[under].content, pointer_x, pointer_y))
        under = -1;
    if (drag.target != under && drag.target >= 0)
        send_pointer(drag.target, GUI_EVT_LEAVE, 0, GUI_MOUSE_DRAG);
    drag.target = under;
    if (under >= 0)
        send_pointer(under, GUI_EVT_MOUSE, 0, GUI_MOUSE_DRAG);
}

static void drag_drop(void)
{
    static gui_drop_t drop;
    damage(drag_area());
    mode = MODE_NONE;
    gui_drag_end_t end = {.type = GUI_EVT_DRAG_END, .window = drag.window};
    if (drag.target >= 0)
    {
        const window_t *window = &windows[drag.target];
        drop = (gui_drop_t){.type = GUI_EVT_DROP,
                            .window = window->id,
                            .x = (int16_t)(pointer_x - window->content.x),
                            .y = (int16_t)(pointer_y - window->content.y),
                            .mods = modifiers,
                            .source = drag.source,
                            .kind = drag.request.kind,
                            .count = drag.request.count};
        text_copy(drop.data, drag.request.data, sizeof(drop.data));
        send(window->owner, &drop, sizeof(drop));
        end.target_pid = window->owner;
        end.target_window = window->id;
    }
    send(drag.source, &end, sizeof(end));
    drag.target = -1;
}

static void press(int under, uint8_t pressed)
{
    click_x = pointer_x;
    click_y = pointer_y;
    click_time = app_api->milliseconds();
    int edges = 0;
    int area = under >= 0 ? hit(&windows[under], pointer_x, pointer_y, &edges) : HIT_NONE;
    int menu = hit_menu;
    collapse_all(area == HIT_CAPSULE || area == HIT_APP_MENU ? under : -1);
    int popup = top_popup();
    if (popup >= 0)
    {
        if (under < 0 || windows[under].role != WINDOW_POPUP)
        {
            close_popups(-1);
            /* Another title of the open capsule opens its menu instead. */
            if (area == HIT_APP_MENU && (pressed & MOUSE_LEFT) && windows[under].menu_open != menu)
                send_app_menu(under, menu);
            return;
        }
        close_popups(under);
    }
    if (under < 0)
        return;
    window_t *window = &windows[under];
    if (window->role == WINDOW_NORMAL || window->role == WINDOW_DESKTOP)
        activate(under);
    if ((pressed & MOUSE_LEFT) && window->role == WINDOW_NORMAL && (modifiers & KEY_MOD_ALT))
    {
        begin(under, MODE_MOVE);
        return;
    }
    if ((pressed & MOUSE_RIGHT) && (modifiers & KEY_MOD_ALT) && resizable(window))
    {
        /* Alt and the right button resize from the nearest corner. */
        begin(under, MODE_RESIZE);
        grab_button = MOUSE_RIGHT;
        grab_x = pointer_x;
        grab_y = pointer_y;
        grab_edges = (pointer_x < window->frame.x + window->frame.w / 2 ? EDGE_LEFT : EDGE_RIGHT) |
                     (pointer_y < window->frame.y + window->frame.h / 2 ? EDGE_TOP : EDGE_BOTTOM);
        set_cursor(edge_cursor(grab_edges));
        return;
    }
    if ((pressed & MOUSE_RIGHT) && window->role == WINDOW_NORMAL && (area == HIT_TITLE || area == HIT_FRAME))
    {
        open_window_menu(under, pointer_x, pointer_y);
        return;
    }
    if ((pressed & MOUSE_MIDDLE) && window->role == WINDOW_NORMAL && area == HIT_TITLE)
    {
        lower(under);
        if (focus == under)
            focus_next();
        return;
    }
    if (pressed & MOUSE_LEFT)
    {
        if (area == HIT_EDGE)
        {
            begin(under, MODE_RESIZE);
            grab_x = pointer_x;
            grab_y = pointer_y;
            grab_edges = edges;
            return;
        }
        if (area == HIT_CLOSE || area == HIT_MAXIMIZE || area == HIT_MINIMIZE)
        {
            /* The button goes down now and acts when it is let go over it. */
            mode = MODE_BUTTON;
            pressed_window = under;
            pressed_button = area;
            set_hover_button(under, area, -1);
            return;
        }
        if (area == HIT_APP_MENU)
        {
            send_app_menu(under, menu);
            return;
        }
        if (area == HIT_TITLE || area == HIT_FRAME || area == HIT_CAPSULE)
        {
            uint32_t now = app_api->milliseconds();
            if (title_click_id == window->id && now - title_click_time < gui_settings.double_click_ms)
            {
                title_click_id = 0;
                window->expanded = false;
                title_action(under);
                return;
            }
            title_click_id = window->id;
            title_click_time = now;
            begin(under, MODE_MOVE);
            /* Without moving, a click on the title capsule opens or closes it. */
            capsule_grab = area == HIT_CAPSULE && window->menu_count > 0;
            capsule_x = pointer_x;
            capsule_y = pointer_y;
            return;
        }
    }
    if (area == HIT_CONTENT)
    {
        mode = MODE_CAPTURE;
        active = under;
        hovered = under;
        send_pointer(under, GUI_EVT_MOUSE, 0, 0);
    }
}

static void start_saver(int kind);

/* Touching a corner of the screen does what Setup chose for it, once until the pointer leaves. */
static void hot_corner(void)
{
    static int inside = -1;
    bool left = pointer_x <= 0;
    bool right = pointer_x >= screen_w - 1;
    bool top = pointer_y <= 0;
    bool bottom = pointer_y >= screen_h - 1;
    int corner = top && left ? 0 : top && right ? 1 : bottom && left ? 2 : bottom && right ? 3 : -1;
    if (corner == inside)
        return;
    inside = corner;
    if (corner < 0)
        return;
    switch (gui_settings.corners[corner])
    {
    case CORNER_START:
        notify_panels(GUI_EVT_MENU);
        break;
    case CORNER_DESKTOP:
        show_desktop();
        break;
    case CORNER_SAVER:
        start_saver(gui_settings.screensaver != SAVER_NONE ? gui_settings.screensaver : SAVER_STARS);
        break;
    case CORNER_FILES:
        (void)gui_launch(GUI_FILES, 0);
        break;
    case CORNER_RUN:
        (void)gui_launch(GUI_RUN, 0);
        break;
    case CORNER_LOCK:
        lock_begin();
        break;
    default:
        break;
    }
}

static uint8_t event_buttons(const input_event_t *event)
{
    uint8_t held = event->buttons;
    if (gui_settings.swap_buttons)
        held = (uint8_t)((held & ~(MOUSE_LEFT | MOUSE_RIGHT)) | (held & MOUSE_LEFT ? MOUSE_RIGHT : 0) |
                         (held & MOUSE_RIGHT ? MOUSE_LEFT : 0));
    return held;
}

static void mouse_input(const input_event_t *event)
{
    uint8_t previous = buttons;
    buttons = event_buttons(event);
    int steps = event->wheel * (1 + gui_settings.wheel_speed);
    int8_t wheel = (int8_t)max(min(steps, 127), -127);
    modifiers = event->key;
    int x = min((int)event->x, screen_w - 1);
    int y = min((int)event->y, screen_h - 1);
    keep_on_screens(&x, &y);
    if (pointer_hidden && (x != pointer_x || y != pointer_y || buttons != previous || event->wheel))
    {
        pointer_hidden = false;
        damage(cursor_area());
    }
    if (x != pointer_x || y != pointer_y)
    {
        damage(cursor_area());
        if (mode == MODE_DRAG)
            damage(drag_area());
        pointer_x = x;
        pointer_y = y;
        damage(cursor_area());
        lens_pointer();
    }
    uint8_t pressed = buttons & ~previous;
    if (window_menu.open)
    {
        menu_mouse(pressed);
        return;
    }
    if (keys_mode && pressed)
        end_keys(true);
    if (mode == MODE_DRAG)
    {
        drag_motion();
        if (!(buttons & MOUSE_LEFT))
            drag_drop();
        return;
    }
    if (mode == MODE_MOVE || mode == MODE_RESIZE)
    {
        if (!(buttons & grab_button))
        {
            if (mode == MODE_MOVE)
                end_move();
            else
            {
                remember(&windows[active]);
                mode = MODE_NONE;
                active = -1;
                if (grab_button != MOUSE_LEFT)
                    set_cursor(CURSOR_ARROW);
            }
        }
        else if (mode == MODE_MOVE)
            move_to();
        else
            resize_to();
        return;
    }
    if (mode == MODE_BUTTON)
    {
        int edges = 0;
        bool over = pressed_window >= 0 && windows[pressed_window].used &&
                    hit(&windows[pressed_window], pointer_x, pointer_y, &edges) == pressed_button;
        set_hover_button(over ? pressed_window : -1, over ? pressed_button : HIT_NONE, -1);
        if (!(buttons & MOUSE_LEFT))
        {
            int index = pressed_window, button = pressed_button;
            mode = MODE_NONE;
            pressed_window = -1;
            pressed_button = HIT_NONE;
            if (over && button == HIT_CLOSE)
                close_window(&windows[index]);
            else if (over && button == HIT_MAXIMIZE)
                maximize(index, !windows[index].maximized);
            else if (over && button == HIT_MINIMIZE)
                minimize(index);
        }
        return;
    }
    if (mode == MODE_CAPTURE)
    {
        send_pointer(active, GUI_EVT_MOUSE, wheel, 0);
        if (!buttons)
        {
            mode = MODE_NONE;
            active = -1;
        }
        return;
    }
    if (!buttons)
        hot_corner();
    if (pressed && toast.shown && rect_contains(&toast.area, pointer_x, pointer_y))
    {
        hide_toast();
        if ((pressed & MOUSE_LEFT) && toast.path[0])
            (void)gui_open_path(toast.path);
        return;
    }
    int under = window_at(pointer_x, pointer_y);
    int edges = 0;
    int area = under >= 0 ? hit(&windows[under], pointer_x, pointer_y, &edges) : HIT_NONE;
    bool on_button = area >= HIT_CLOSE && area <= HIT_MINIMIZE;
    set_hover_button(on_button || area == HIT_APP_MENU ? under : -1, on_button ? area : HIT_NONE,
                     area == HIT_APP_MENU ? hit_menu : -1);
    /* While a menu of the capsule is open, the pointer moving to another title opens that one. */
    if (!pressed && area == HIT_APP_MENU && windows[under].menu_open >= 0 &&
        windows[under].menu_open != hit_menu && windows[under].menu_wanted < 0)
    {
        close_popups(-1);
        send_app_menu(under, hit_menu);
    }
    set_cursor(area == HIT_EDGE ? edge_cursor(edges) : CURSOR_ARROW);
    if (pressed)
    {
        hide_tip();
        press(under, pressed);
        return;
    }
    int target = area == HIT_CONTENT ? under : -1;
    if (tip.shown && tip.window != target)
        hide_tip();
    if (hovered >= 0 && hovered != target)
        send_pointer(hovered, GUI_EVT_LEAVE, 0, 0);
    hovered = target;
    if (target >= 0)
        send_pointer(target, GUI_EVT_MOUSE, wheel, 0);
}

/* Requests */

static void attach(int index, const gui_attach_t *request)
{
    window_t *window = &windows[index];
    uintptr_t address = 0;
    uint32_t size = 0;
    if (request->shm != window->shm)
    {
        if (!request->width || !request->height || request->width > 4096 || request->height > 4096 ||
            app_api->shm_map(request->shm, &address, &size) < 0)
            return;
        if (size < request->width * request->height * 4u)
        {
            (void)app_api->shm_unmap(request->shm);
            return;
        }
        gfx_gpu_forget(window->pixels);
        (void)app_api->shm_unmap(window->shm);
        window->shm = request->shm;
        window->pixels = (const uint32_t *)(uintptr_t)address;
        gfx_gpu_surface(window->pixels, size, request->shm);
        window->surface_width = (int)request->width;
        window->surface_height = (int)request->height;
    }
    window->resize_pending = false;
    window->row = sample_row(window);
    damage_window(window);
    if (window->content.w != window->asked_width || window->content.h != window->asked_height)
        request_resize(window);
}

static void show_desktop(void);

static void command(uint32_t sender, const gui_command_t *request)
{
    if (!request->window && request->command == WINDOW_SHOW_DESKTOP && core_process(sender))
    {
        show_desktop();
        return;
    }
    int index = find(request->window);
    if (index < 0 || (windows[index].owner != sender && !core_process(sender)))
        return;
    switch (request->command)
    {
    case WINDOW_ACTIVATE:
        activate(index);
        break;
    case WINDOW_MINIMIZE:
        minimize(index);
        break;
    case WINDOW_MAXIMIZE:
        maximize(index, true);
        break;
    case WINDOW_RESTORE:
        if (windows[index].minimized)
            activate(index);
        else if (windows[index].fullscreen)
            fullscreen(index, false);
        else
            maximize(index, false);
        break;
    case WINDOW_FULLSCREEN:
        fullscreen(index, true);
        activate(index);
        break;
    case WINDOW_CLOSE:
        close_window(&windows[index]);
        break;
    default:
        break;
    }
}

static void geometry(uint32_t sender, const gui_area_t *request)
{
    int index = owned(request->window, sender);
    if (index < 0 || request->width <= 0 || request->height <= 0)
        return;
    window_t *window = &windows[index];
    int width = min(request->width, screen_w);
    int height = min(request->height, screen_h);
    if (window->role == WINDOW_DESKTOP || window->maximized || window->shaded)
        return;
    rect_t frame = frame_around(window, request->x == GUI_PLACE ? window->frame.x : request->x + origin_x(),
                                request->y == GUI_PLACE ? window->frame.y : request->y + origin_y(), width, height);
    if (window->role == WINDOW_PANEL)
    {
        /* Only the dock chooses its width; panel_frame chooses the rest. */
        damage_window(window);
        window->frame.w = width;
        window->frame.h = height;
        place_panel(window);
        damage_window(window);
        request_resize(window);
        return;
    }
    if (window->role == WINDOW_POPUP)
    {
        frame.x = max(min(frame.x, screen_w - frame.w), 0);
        frame.y = max(min(frame.y, screen_h - frame.h), 0);
    }
    else if (request->x == GUI_PLACE && request->y == GUI_PLACE)
    {
        /* A window that grows in place moves back inside the work area, as when a
           calculator switches to a larger mode near the taskbar. */
        rect_t work = work_area_of(window);
        frame.x = max(min(frame.x, work.x + work.w - frame.w), work.x);
        frame.y = max(min(frame.y, work.y + work.h - frame.h), work.y);
    }
    set_frame(window, frame);
}

static void start_drag(uint32_t sender, const gui_drag_t *request)
{
    int index = owned(request->window, sender);
    if (index < 0 || mode == MODE_DRAG)
        return;
    drag.source = sender;
    drag.window = request->window;
    drag.target = -1;
    drag.request = *request;
    drag.request.label[sizeof(drag.request.label) - 1] = '\0';
    drag.request.data[sizeof(drag.request.data) - 1] = '\0';
    if (hovered >= 0)
        send_pointer(hovered, GUI_EVT_LEAVE, 0, 0);
    hovered = -1;
    mode = MODE_DRAG;
    active = -1;
    set_cursor(CURSOR_ARROW);
    drag_motion();
    if (!(buttons & MOUSE_LEFT))
        drag_drop();
}

static bool open_display(int width, int height)
{
    uintptr_t address = 0;
    if (app_api->display_open((uint32_t)width, (uint32_t)height) != 0)
        return false;
    /* A display with one mode (the firmware's framebuffer) keeps its own size; an extended
       desktop is as wide as its screens */
    desk_screens = (gui_screens_t){0};
    if (app_api->version >= 20 && app_api->gui_screens)
        app_api->gui_screens(&desk_screens);
    if (desk_screens.count > GUI_SCREENS_LIMIT || !desk_screens.width || !desk_screens.height)
        desk_screens = (gui_screens_t){0};
    gui_info_t shown;
    app_api->gui_info(&shown);
    if (desk_screens.count)
    {
        width = (int)desk_screens.width;
        height = (int)desk_screens.height;
    }
    else if (shown.width && shown.height)
    {
        width = (int)shown.width;
        height = (int)shown.height;
    }
    int32_t shm = app_api->shm_create((uint32_t)(width * height) * 4u, 0, &address);
    if (shm < 0)
        return false;
    if (back_shm)
    {
        gfx_gpu_forget(back);
        (void)app_api->shm_unmap(back_shm);
    }
    back = (uint32_t *)(uintptr_t)address;
    back_shm = (uint32_t)shm;
    gfx_gpu_surface(back, (uint32_t)(width * height) * 4u, back_shm); /* the GPU may draw the screen */
    screen_w = width;
    screen_h = height;
    pointer_x = primary().x + primary().w / 2;
    pointer_y = primary().y + primary().h / 2;
    dirty_count = 0;
    damage(screen());
    return true;
}
