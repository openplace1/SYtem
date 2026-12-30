/* The compositor: virtual desks, the window menu, keys, typing and the windows' menus. Part of
   composit.c's translation unit: composit.c includes this file where it stands, so its types, state
   and the helpers above that point are in scope. */

static void step_switch(int direction)
{
    close_window_menu();
    if (!switching)
    {
        switch_count = 0;
        for (int i = 0; i < WINDOW_LIMIT; ++i)
            if (windows[i].used && windows[i].role == WINDOW_NORMAL && windows[i].desk == desk)
                switch_list[switch_count++] = i;
        if (!switch_count)
            return;
        for (int i = 1; i < switch_count; ++i)
            for (int j = i; j > 0 && windows[switch_list[j]].stamp > windows[switch_list[j - 1]].stamp; --j)
            {
                int swap = switch_list[j];
                switch_list[j] = switch_list[j - 1];
                switch_list[j - 1] = swap;
            }
        switching = true;
        bool current = focus == switch_list[0] && !windows[switch_list[0]].minimized;
        switch_index = current ? 0 : -1;
    }
    switch_index = (switch_index + direction + switch_count) % switch_count;
    damage(switch_outer());
}

static void finish_switch(void)
{
    int chosen = switch_list[switch_index];
    cancel_switch();
    if (windows[chosen].used)
        activate(chosen);
}

/* Virtual desktops. The windows of the desktop left go away (minimized without a picture of
   it, away set); those of the new one that went away come back. With carry the focused window
   goes along. A capsule with the desktop's name shows at the top for a moment. */
static rect_t desk_area(void)
{
    char name[32];
    text_append_number(text_append(text_append(name, tr("Desktop")), " "), (uint32_t)desk + 1);
    int width = gfx_text_width(name) + 40 + DESK_COUNT * 14;
    return (rect_t){(screen().w - width) / 2, 28, width, 36};
}

static void draw_desk(void)
{
    rect_t area = desk_area();
    gfx_soft_shadow(area.x, area.y + 3, area.w, area.h, area.h / 2, ROUND_SHADOW, 80);
    bool glass = glass_card(area, area.h / 2, theme->menu, 175u);
    if (!glass)
        gfx_soft_round(area.x, area.y, area.w, area.h, area.h / 2, theme->menu, 255);
    gfx_soft_edge(area.x, area.y, area.w, area.h, area.h / 2, theme->menu_edge, 160);
    if (glass)
        card_shine(area, area.h / 2);
    char name[32];
    text_append_number(text_append(text_append(name, tr("Desktop")), " "), (uint32_t)desk + 1);
    gfx_text(area.x + 18, area.y + (area.h - FONT_HEIGHT) / 2, name, theme->bar_text);
    int x = area.x + area.w - 16 - DESK_COUNT * 14 + 4;
    for (int i = 0; i < DESK_COUNT; ++i, x += 14)
        gfx_soft_round(x, area.y + area.h / 2 - 4, 8, 8, 4, i == desk ? theme->accent : theme->bar_text,
                       i == desk ? 255 : 70);
}

static void switch_desk(int to, bool carry)
{
    if (to < 0 || to >= DESK_COUNT || to == desk)
        return;
    cancel_switch();
    int carried = carry && focus >= 0 && windows[focus].role == WINDOW_NORMAL ? focus : -1;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *window = &windows[i];
        if (!window->used || window->role != WINDOW_NORMAL || i == carried)
            continue;
        if (window->desk == desk && !window->minimized)
        {
            window->minimized = window->away = true;
            damage_window(window);
        }
        else if (window->desk == to && window->away)
        {
            window->minimized = window->away = false;
            damage_window(window);
        }
    }
    rect_t old = desk_area();
    desk = to;
    if (carried >= 0)
        windows[carried].desk = (uint8_t)to;
    hidden_count = other_count = 0;
    if (carried >= 0)
        raise(carried);
    else
        focus_next();
    panels_dirty = true;
    desk_shown_until = app_api->milliseconds() + DESK_SHOWN_MS;
    rect_t now = desk_area();
    rect_t both = rect_union(&old, &now);
    damage((rect_t){both.x - 12, both.y - 8, both.w + 24, both.h + 24});
}

/* The window menu sends a window to another desktop; the view stays */
static void move_to_desk(int index, int to)
{
    window_t *window = &windows[index];
    if (to < 0 || to >= DESK_COUNT || to == window->desk || window->role != WINDOW_NORMAL)
        return;
    window->desk = (uint8_t)to;
    if (!window->minimized)
    {
        window->minimized = window->away = true;
        damage_window(window);
    }
    if (focus == index)
        focus_next();
    panels_dirty = true;
}

/* Win+D shows the desktop; pressed again it brings the windows back. */
static void show_desktop(void)
{
    unsigned visible = 0;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_NORMAL && !windows[i].minimized)
            ++visible;
    if (!visible)
    {
        for (unsigned i = 0; i < hidden_count; ++i)
        {
            int index = find(hidden_ids[i]);
            if (index >= 0)
                activate(index);
        }
        hidden_count = 0;
        return;
    }
    hidden_count = 0;
    for (int i = 0; i < order_count; ++i)
    {
        int index = order[i];
        if (windows[index].role == WINDOW_NORMAL && !windows[index].minimized)
        {
            hidden_ids[hidden_count++] = windows[index].id;
            minimize(index);
        }
    }
}

/* Win+Home minimizes every window but the focused one; pressed again it brings them back. */
static void minimize_others(void)
{
    if (focus < 0 || windows[focus].role != WINDOW_NORMAL)
        return;
    int keep = focus;
    unsigned visible = 0;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (i != keep && windows[i].used && windows[i].role == WINDOW_NORMAL && !windows[i].minimized)
            ++visible;
    if (!visible)
    {
        for (unsigned i = 0; i < other_count; ++i)
        {
            int index = find(other_ids[i]);
            if (index >= 0 && windows[index].minimized)
            {
                windows[index].minimized = false;
                damage_window(&windows[index]);
            }
        }
        other_count = 0;
        raise(keep);
        panels_dirty = true;
        return;
    }
    other_count = 0;
    for (int i = 0; i < order_count; ++i)
    {
        int index = order[i];
        if (index != keep && windows[index].role == WINDOW_NORMAL && !windows[index].minimized)
        {
            other_ids[other_count++] = windows[index].id;
            minimize(index);
        }
    }
}

/* Window menu input */

static void open_window_menu(int index, int x, int y)
{
    close_window_menu();
    cancel_switch();
    window_menu.window = index;
    window_menu.hover = -1;
    window_menu.lit = false;
    int width = 0;
    for (int item = 0; item < ITEM_COUNT; ++item)
        width = max(width, gfx_text_width(tr(item_labels[item])));
    width = max(width, gfx_text_width(tr("End task")));
    width += 26 + 16 + gfx_text_width("Alt+F4") + 10;
    window_menu.area = (rect_t){0, 0, width, 0};
    window_menu.area.h = item_top(ITEM_COUNT - 1) + MENU_ROW + MENU_PAD;
    window_menu.area.x = max(min(x, screen_w - width - SHADOW), 0);
    window_menu.area.y = max(min(y, screen_h - window_menu.area.h - SHADOW), 0);
    window_menu.open = true;
    damage(menu_outer());
}

static void close_window_menu(void)
{
    if (!window_menu.open)
        return;
    damage(menu_outer());
    window_menu.open = false;
}

static void set_menu_hover(int item)
{
    if (item == window_menu.hover)
        return;
    window_menu.hover = item;
    if (item < 0)
        window_menu.lit = false;
    else if (!window_menu.lit || !motion_enabled())
    {
        spring_set(&window_menu.light, item_top(item));
        window_menu.lit = true;
    }
    else
        spring_to(&window_menu.light, item_top(item));
    damage(menu_outer());
}

/* Move and Size from the window menu: arrows change the window by 8 pixels (Ctrl: 1),
   Enter keeps the change and Esc takes it back. */
static void begin_keys(int index, int kind)
{
    window_t *window = &windows[index];
    if (kind == KEYS_SIZE ? !resizable(window) : window->maximized)
        return;
    keys_mode = kind;
    keys_window = index;
    keys_start = window->frame;
    keys_snapped = window->snapped;
    window->snapped = false;
    activate(index);
}

static void end_keys(bool keep)
{
    window_t *window = &windows[keys_window];
    if (!keep)
    {
        set_frame(window, keys_start);
        window->snapped = keys_snapped;
    }
    remember(window);
    keys_mode = KEYS_NONE;
    keys_window = -1;
}

static void keys_key(uint8_t key, uint8_t mods)
{
    window_t *window = &windows[keys_window];
    if (key == '\n' || key == 27)
    {
        end_keys(key == '\n');
        return;
    }
    int step = mods & KEY_MOD_CTRL ? 1 : 8;
    int dx = ((key == KEY_RIGHT) - (key == KEY_LEFT)) * step;
    int dy = ((key == KEY_DOWN) - (key == KEY_UP)) * step;
    if (!dx && !dy)
        return;
    rect_t frame = window->frame;
    if (keys_mode == KEYS_MOVE)
    {
        frame.x += dx;
        frame.y += dy;
        frame = keep_reachable(frame);
        damage_window(window);
        window->frame = frame;
        layout(window);
        damage_window(window);
        return;
    }
    int border = border_of(window);
    frame.w = max(min(frame.w + dx, screen_w), max(window->min_width + 2 * border, CAPSULE_BUTTON * 3 + 80));
    frame.h = max(min(frame.h + dy, screen_h), window->min_height + 2 * border + title_of(window));
    set_frame(window, frame);
}

/* A program that does not respond cannot close its window, so closing ends it. */
static void close_window(window_t *window)
{
    if (window->hung)
        (void)app_api->kill((int32_t)window->owner);
    else
        send_simple(window, GUI_EVT_CLOSE);
}

static void choose_item(int item)
{
    int index = window_menu.window;
    if (item < 0 || !item_enabled(item))
        return;
    close_window_menu();
    window_t *window = &windows[index];
    switch (item)
    {
    case ITEM_RESTORE:
        if (window->shaded)
            shade(index, false);
        else if (window->maximized)
            maximize(index, false);
        else
            unsnap(index);
        break;
    case ITEM_MOVE:
    case ITEM_SIZE:
        begin_keys(index, item == ITEM_MOVE ? KEYS_MOVE : KEYS_SIZE);
        break;
    case ITEM_MINIMIZE:
        minimize(index);
        break;
    case ITEM_MAXIMIZE:
        maximize(index, true);
        break;
    case ITEM_ROLL_UP:
        shade(index, !window->shaded);
        break;
    case ITEM_ON_TOP:
        set_topmost(index, !window->topmost);
        break;
    case ITEM_DESK_LEFT:
    case ITEM_DESK_RIGHT:
        move_to_desk(index, window->desk + (item == ITEM_DESK_LEFT ? -1 : 1));
        break;
    default:
        close_window(window);
        break;
    }
}

/* A letter: the next item whose label (in the language of the desktop) starts with it; when it
   is the only one, it is chosen, as in the menus of programs */
static void menu_letter(uint8_t key)
{
    char wanted = (char)(key >= 'A' && key <= 'Z' ? key - 'A' + 'a' : key);
    int found = -1, matches = 0;
    for (int step = 1; step <= ITEM_COUNT; ++step)
    {
        int item = (window_menu.hover + step + ITEM_COUNT) % ITEM_COUNT;
        char first = tr(item_labels[item])[0];
        if (first >= 'A' && first <= 'Z')
            first = (char)(first - 'A' + 'a');
        if (first != wanted || !item_enabled(item))
            continue;
        if (found < 0)
            found = item;
        ++matches;
    }
    if (found < 0)
        return;
    if (matches == 1)
        choose_item(found);
    else
        set_menu_hover(found);
}

static void menu_key(uint8_t key)
{
    if ((key >= 'a' && key <= 'z') || (key >= 'A' && key <= 'Z'))
        menu_letter(key);
    else if (key == 27)
        close_window_menu();
    else if (key == '\n')
        choose_item(window_menu.hover);
    else if (key == KEY_UP || key == KEY_DOWN)
    {
        int item = window_menu.hover;
        for (int tries = 0; tries < ITEM_COUNT; ++tries)
        {
            item = key == KEY_DOWN ? (item + 1) % ITEM_COUNT : (item <= 0 ? ITEM_COUNT - 1 : item - 1);
            if (item_enabled(item))
            {
                set_menu_hover(item);
                break;
            }
        }
    }
}

static void menu_mouse(uint8_t pressed)
{
    int item = item_at(pointer_x, pointer_y);
    set_menu_hover(item >= 0 && item_enabled(item) ? item : -1);
    if (!pressed)
        return;
    if (item < 0)
        close_window_menu();
    else
        choose_item(item);
}

/* Double click on a title bar */
static void title_action(int index)
{
    maximize(index, !windows[index].maximized);
}

/* Input */

static uint32_t input_time; /* when the kernel took the input being handled; 0 between inputs */

static void send_pointer(int index, uint32_t type, int8_t wheel, uint8_t flags)
{
    const window_t *window = &windows[index];
    gui_mouse_t event = {.type = type,
                         .window = window->id,
                         .x = (int16_t)(pointer_x - window->content.x),
                         .y = (int16_t)(pointer_y - window->content.y),
                         .buttons = buttons,
                         .mods = modifiers,
                         .wheel = wheel,
                         .flags = flags,
                         .time = (input_time ? input_time : app_api->milliseconds()) | 1u};
    if (type == GUI_EVT_MOUSE)
    {
        sent_window = index;
        sent_x = event.x;
        sent_y = event.y;
    }
    send(window->owner, &event, sizeof(event));
}

/* When windows open, close, move or change size under a still pointer, the window under it
   hears where the pointer now is, as if it had moved, so that highlights follow. */
static void recheck_pointer(void)
{
    if (mode != MODE_NONE || buttons || window_menu.open || switching)
        return;
    int under = window_at(pointer_x, pointer_y);
    int edges = 0;
    int target = under >= 0 && hit(&windows[under], pointer_x, pointer_y, &edges) == HIT_CONTENT ? under : -1;
    if (target == hovered && (target < 0 || (target == sent_window && pointer_x - windows[target].content.x == sent_x &&
                                             pointer_y - windows[target].content.y == sent_y)))
        return;
    if (tip.shown && tip.window != target)
        hide_tip();
    if (hovered >= 0 && hovered != target)
        send_pointer(hovered, GUI_EVT_LEAVE, 0, 0);
    hovered = target;
    if (target >= 0)
        send_pointer(target, GUI_EVT_MOUSE, 0, 0);
}

static void send_key(uint8_t key, uint8_t mods)
{
    int target = top_popup();
    if (target < 0)
        target = focus;
    if (target < 0)
        return;
    gui_key_t event = {.type = GUI_EVT_KEY, .window = windows[target].id, .key = key, .mods = mods};
    send(windows[target].owner, &event, sizeof(event));
}

/* Whether a panel got it */
static bool notify_panels(uint32_t type)
{
    bool told = false;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_PANEL)
        {
            send_simple(&windows[i], type);
            told = true;
        }
    return told;
}

/* Win+1 to Win+9 go to the taskbar, which brings up its pinned programs. */
static void send_panels_key(uint8_t key, uint8_t mods)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_PANEL)
        {
            gui_key_t event = {.type = GUI_EVT_KEY, .window = windows[i].id, .key = key, .mods = mods};
            send(windows[i].owner, &event, sizeof(event));
        }
}

static bool number_key(uint8_t key)
{
    static const char shifted[] = "!@#$%^&*(";
    for (unsigned i = 0; shifted[i]; ++i)
        if (key == (uint8_t)shifted[i])
            return true;
    return key >= '1' && key <= '9';
}

/* Win+. opens the emoji panel for the window that gets the keys now */
/* The clipboard's text goes to the front of the history; the same text earlier moves up */
static void remember_clip(void)
{
    if (!gui_settings.clip_history) /* turned off in Setup: what was kept goes too */
    {
        for (int i = 0; i < clip_kept; ++i)
            clip_history[i] = (gui_clip_t){0};
        clip_kept = 0;
        return;
    }
    if (clipboard.kind != GUI_ITEMS_TEXT || clipboard.mode == GUI_CLIP_EMPTY || !clipboard.data[0])
        return;
    int last = clip_kept < GUI_CLIP_KEPT ? clip_kept : GUI_CLIP_KEPT - 1;
    for (int i = 0; i < clip_kept; ++i)
        if (text_same(clip_history[i].data, clipboard.data))
        {
            last = i;
            break;
        }
    if (last == clip_kept)
        ++clip_kept;
    for (int i = last; i > 0; --i)
        clip_history[i] = clip_history[i - 1];
    clip_history[0] = clipboard;
    clip_history[0].mode = GUI_CLIP_COPY;
}

/* A panel of /GUI/Core (emoji, clipboard history) for the window that has the keys */
static void open_panel(const char *program)
{
    int target = top_popup();
    if (target < 0)
        target = focus;
    if (target < 0)
        return;
    char line[GUI_PATH_CAPACITY + 12];
    text_append_number(text_append(text_append(line, program), " "), windows[target].id);
    (void)app_api->spawn(program, line, SPAWN_DETACHED);
}

static void open_emoji(void)
{
    open_panel(GUI_EMOJI);
}

/* Ctrl+Shift+Esc brings up Tasks, or starts it. */
static void open_tasks(void);

static void record_toggle(void);

/* What a shortcut of /GUI/KEYS.CFG does */
static void run_shortcut(const gui_shortcut_t *shortcut)
{
    switch (shortcut->action)
    {
    case SHORTCUT_DESKTOP: show_desktop(); break;
    case SHORTCUT_LOCK: lock_begin(); break;
    case SHORTCUT_FILES: (void)gui_launch(GUI_FILES, 0); break;
    case SHORTCUT_RUN: (void)gui_launch(GUI_RUN, 0); break;
    case SHORTCUT_EMOJI: open_emoji(); break;
    case SHORTCUT_CLIPBOARD: open_panel(GUI_CLIPS); break;
    case SHORTCUT_SEARCH: send_panels_key('s', KEY_MOD_WIN); break; /* the taskbar's search */
    case SHORTCUT_SCREEN: screenshot(false); break;
    case SHORTCUT_WINDOW_SHOT: screenshot(true); break;
    case SHORTCUT_START: (void)notify_panels(GUI_EVT_MENU); break;
    case SHORTCUT_TASKS: open_tasks(); break;
    case SHORTCUT_SETUP: (void)gui_launch(GUI_SETUP, 0); break;
    case SHORTCUT_TERMINAL: (void)gui_launch("/GUI/Apps/Terminal.bin", 0); break;
    case SHORTCUT_BROWSER: (void)gui_launch(GUI_BROWSER, 0); break;
    case SHORTCUT_RECORD: record_toggle(); break;
    case SHORTCUT_ZOOM_IN: zoom_step(1); break;
    case SHORTCUT_ZOOM_OUT: zoom_step(-1); break;
    case SHORTCUT_PROGRAM:
    {
        /* the path, then the arguments after a space */
        char path[sizeof(shortcut->program)];
        text_copy(path, shortcut->program, sizeof(path));
        char *argument = path;
        while (*argument && *argument != ' ')
            ++argument;
        if (*argument)
            *argument++ = '\0';
        while (*argument == ' ')
            ++argument;
        (void)gui_launch(path, *argument ? argument : 0);
        break;
    }
    default: break;
    }
}

static void open_tasks(void)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *window = &windows[i];
        process_stats_t stats;
        if (window->used && window->role == WINDOW_NORMAL &&
            (text_same_nocase(window->program, GUI_TASKS) ||
             (!window->program[0] && app_api->process_stats(window->owner, &stats) &&
              text_same_nocase(stats.path, GUI_TASKS))))
        {
            activate(i);
            return;
        }
    }
    (void)gui_launch(GUI_TASKS, 0);
}

/* The Start menu is a process of its own that the taskbar starts for the Start key. Keys typed
   before its window shows wait for it, so that they do not reach the window under it. */
typedef struct
{
    uint8_t key;
    uint8_t mods;
} held_key_t;

static held_key_t held_keys[HELD_LIMIT];
static unsigned held_count;
static bool holding_keys;
static uint32_t holding_since;

static bool start_menu_open(void)
{
    for (int i = 0; i < order_count; ++i)
        if (windows[order[i]].role == WINDOW_POPUP && windows[order[i]].panel_menu)
            return true;
    return false;
}

static uint32_t hold_wait(void)
{
    if (!holding_keys)
        return MSG_WAIT;
    uint32_t passed = app_api->milliseconds() - holding_since;
    return passed >= MENU_HOLD_MS ? 0 : MENU_HOLD_MS - passed;
}

static void key_input(uint8_t key, uint8_t mods);

/* The held keys go on in their order: to the menu, or where they would have gone when it did not
   come in time. One of them may start holding again. */
static void release_keys(void)
{
    if (!holding_keys)
        return;
    holding_keys = false;
    held_key_t keys[HELD_LIMIT];
    unsigned count = held_count;
    memcpy(keys, held_keys, count * sizeof(keys[0]));
    held_count = 0;
    for (unsigned i = 0; i < count; ++i)
        key_input(keys[i].key, keys[i].mods);
}

/* AltGr with a letter of the Polish (programmer's) layout: its UTF-8 text, else 0 */
static const char *polish_letter(uint8_t key)
{
    static const char plain[] = "acelnosxz";
    static const char *const small[] = {"ą", "ć", "ę", "ł", "ń", "ó", "ś", "ź", "ż"};
    static const char *const capital[] = {"Ą", "Ć", "Ę", "Ł", "Ń", "Ó", "Ś", "Ź", "Ż"};
    bool upper = key >= 'A' && key <= 'Z';
    char lower = upper ? (char)(key - 'A' + 'a') : (char)key;
    for (unsigned i = 0; plain[i]; ++i)
        if (plain[i] == lower)
            return upper ? capital[i] : small[i];
    return 0;
}

static bool type_polish(uint8_t key, uint8_t mods)
{
    if (!(mods & KEY_MOD_ALTGR) || (mods & KEY_MOD_CTRL) || region()->keyboard[0] != 'p')
        return false;
    const char *letter = polish_letter(key);
    int target = top_popup();
    if (target < 0)
        target = focus;
    if (!letter || target < 0)
        return false;
    gui_text_t event = {.type = GUI_EVT_TEXT, .window = windows[target].id};
    text_copy(event.text, letter, sizeof(event.text));
    send(windows[target].owner, &event, sizeof(event));
    return true;
}

static void key_input(uint8_t key, uint8_t mods)
{
    if (holding_keys)
    {
        if (held_count < HELD_LIMIT)
            held_keys[held_count++] = (held_key_t){key, mods};
        return;
    }
    if (type_polish(key, mods))
        return;
    hide_tip();
    if (key == KEY_ALT_UP)
    {
        if (switching)
            finish_switch();
        return;
    }
    if (key == '\t' && (mods & KEY_MOD_ALT))
    {
        if (keys_mode)
            end_keys(true);
        step_switch(mods & KEY_MOD_SHIFT ? -1 : 1);
        return;
    }
    if (window_menu.open)
    {
        menu_key(key);
        return;
    }
    if (keys_mode)
    {
        keys_key(key, mods);
        return;
    }
    if (switching)
    {
        if (key == 27)
            cancel_switch();
        else if (key == KEY_LEFT || key == KEY_RIGHT)
            step_switch(key == KEY_LEFT ? -1 : 1);
        return;
    }
    bool normal_focus = focus >= 0 && windows[focus].role == WINDOW_NORMAL && top_popup() < 0;
    if (key == KEY_F4 && (mods & KEY_MOD_ALT))
    {
        if (normal_focus)
            close_window(&windows[focus]);
        return;
    }
    if (key == ' ' && (mods & KEY_MOD_ALT))
    {
        if (normal_focus && mode == MODE_NONE)
        {
            rect_t title = title_area(&windows[focus]);
            open_window_menu(focus, title.x, title.y + TITLE_HEIGHT);
        }
        return;
    }
    if (key == 27 && (mods & KEY_MOD_CTRL) && (mods & KEY_MOD_SHIFT))
    {
        open_tasks();
        return;
    }
    if (key == KEY_MENU || (key == 27 && (mods & KEY_MOD_CTRL)))
    {
        bool opens = !start_menu_open();
        if (notify_panels(GUI_EVT_MENU) && opens)
        {
            holding_keys = true;
            holding_since = app_api->milliseconds();
        }
        return;
    }
    if (mods & KEY_MOD_WIN)
    {
        if (key >= 'A' && key <= 'Z') /* Caps Lock or Shift */
            key = (uint8_t)(key - 'A' + 'a');
        const gui_shortcut_t *shortcut = key < 0x80 ? shortcut_find((char)key, mods) : 0;
        if (key == 27 && view_zoom > 100)
            zoom_to(100); /* Win+Esc ends the magnifier */
        else if (key == '+' && !shortcut)
            zoom_step(1); /* Win+Shift+= (or the + of the number pad) */
        else if (number_key(key))
            send_panels_key(key, mods); /* pinned programs */
        else if (shortcut)
            run_shortcut(shortcut);
        else if (normal_focus && key == KEY_UP)
            window_up(focus, (mods & KEY_MOD_SHIFT) != 0);
        else if (normal_focus && key == KEY_DOWN)
            window_down(focus);
        else if ((mods & KEY_MOD_CTRL) && (key == KEY_LEFT || key == KEY_RIGHT))
            switch_desk(desk + (key == KEY_LEFT ? -1 : 1), (mods & KEY_MOD_SHIFT) != 0);
        else if (normal_focus && (mods & KEY_MOD_SHIFT) && screen_count() > 1 && (key == KEY_LEFT || key == KEY_RIGHT))
            move_to_screen(focus, key == KEY_LEFT ? -1 : 1);
        else if (normal_focus && (key == KEY_LEFT || key == KEY_RIGHT))
            window_across(focus, key == KEY_LEFT);
        else if (key == KEY_HOME)
            minimize_others();
        return;
    }
    if (key == 27 && !mods && normal_focus && windows[focus].expanded && windows[focus].menu_open < 0)
    {
        windows[focus].menu_wanted = -1;
        windows[focus].menu_send = false;
        collapse(focus);
        return;
    }
    if (gui_settings.hide_typing && !pointer_hidden && normal_focus &&
        !(mods & (KEY_MOD_CTRL | KEY_MOD_ALT)) && ((key >= ' ' && key < 127) || key == '\b' || key == '\n'))
    {
        pointer_hidden = true;
        damage(cursor_area());
    }
    send_key(key, mods);
}

/* The capsule button or menu title under the pointer; buttons light up and go dark slowly. */
static void set_hover_button(int index, int button, int menu)
{
    if (index == hover_window && button == hover_button && menu == hover_menu)
        return;
    if (hover_window >= 0 && windows[hover_window].used)
        damage(title_area(&windows[hover_window]));
    hover_window = index;
    hover_button = button;
    hover_menu = menu;
    if (index >= 0)
        damage(title_area(&windows[index]));
}

/* Animations of the capsules: the glow and push of the buttons and the title capsule opening */
static bool step_value(uint8_t *value, bool up, uint32_t elapsed, uint32_t whole)
{
    unsigned step = elapsed * 255u / whole;
    step = step ? step : 1;
    unsigned target = up ? 255u : 0u;
    if (*value == target)
        return false;
    *value = (uint8_t)(up ? min(*value + (int)step, 255) : max(*value - (int)step, 0));
    return true;
}

static void send_app_menu(int index, int menu)
{
    window_t *window = &windows[index];
    rect_t area = menu_area(window, menu);
    rect_t capsule = title_capsule(window);
    gui_app_menu_t event = {.type = GUI_EVT_APP_MENU,
                            .window = window->id,
                            .index = menu,
                            .x = area.x - window->content.x,
                            .y = capsule.y + capsule.h + 3 - window->content.y};
    window->menu_wanted = menu;
    window->menu_send = false;
    send(window->owner, &event, sizeof(event));
}

static bool animating(void)
{
    static const int list[] = {HIT_MINIMIZE, HIT_MAXIMIZE, HIT_CLOSE};
    if (lock.on && lock.shake_at)
        return true;
    if (desk_shown_until)
        return true;
    if (window_menu.open && window_menu.lit && spring_moving(&window_menu.light))
        return true;
    for (int i = 0; i < GHOST_LIMIT; ++i)
        if (ghosts[i].used)
            return true;
    for (int i = 0; i < SHRINK_LIMIT; ++i)
        if (shrinks[i].kind)
            return true;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        const window_t *window = &windows[i];
        if (window->used && window->fx.kind)
            return true;
        if (!window->used || window->role != WINDOW_NORMAL)
            continue;
        if (window->expand != (window->expanded ? 256 : 0))
            return true;
        for (int b = 0; b < 3; ++b)
        {
            bool lit = hover_window == i && hover_button == list[b];
            bool down = lit && pressed_window == i && pressed_button == list[b];
            if (window->glow[b] != (lit ? 255 : 0) || window->push[b] != (down ? 255 : 0))
                return true;
        }
    }
    return false;
}

static uint32_t anim_wait(void)
{
    if (animating() || boot.on)
        return FRAME_MS;
    return gui_settings.show_fps ? 500u : MSG_WAIT;
}

/* Damages what a transition covered last time and covers now; true while it runs */
static bool fx_step(transition_t *fx, uint32_t now)
{
    if (!fx->kind)
        return false;
    rect_t place = fx_frame(fx, now, 0);
    rect_t area = {place.x - ROUND_SHADOW, place.y - ROUND_SHADOW, place.w + 2 * ROUND_SHADOW,
                   place.h + 2 * ROUND_SHADOW + 3};
    damage(fx->drawn);
    damage(area);
    fx->drawn = area;
    if (now - fx->start < fx->length)
        return true;
    damage(fx->drawn);
    fx->kind = FX_NONE;
    return false;
}

static void animate(void)
{
    static const int list[] = {HIT_MINIMIZE, HIT_MAXIMIZE, HIT_CLOSE};
    uint32_t now = app_api->milliseconds();
    uint32_t elapsed = min((int)(now - anim_time), 50);
    anim_time = now;
    if (!elapsed)
        return;
    /* less motion (Setup, Wygląd szkła): capsules and buttons are at once where they go */
    if (ui_glass()->opaque)
        elapsed = 1000u;
    lock_tick(now);
    if (desk_shown_until && (int32_t)(now - desk_shown_until) >= 0)
    {
        rect_t area = desk_area();
        damage((rect_t){area.x - 12, area.y - 8, area.w + 24, area.h + 24});
        desk_shown_until = 0;
    }
    if (window_menu.open && window_menu.lit && spring_moving(&window_menu.light))
    {
        (void)spring_step(&window_menu.light, &motion_theme.press, elapsed);
        damage(window_menu.area);
    }
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        uint8_t kind = windows[i].fx.kind;
        /* a popup that grew or slid into place: all of it now, its shadow too */
        if (windows[i].used && kind && !fx_step(&windows[i].fx, now) &&
            (windows[i].minimized || kind == FX_MORPH || kind == FX_REVEAL))
            damage_window(&windows[i]);
    }
    for (int i = 0; i < SHRINK_LIMIT; ++i)
        if (shrinks[i].kind)
            (void)fx_step(&shrinks[i], now);
    for (int i = 0; i < GHOST_LIMIT; ++i)
        if (ghosts[i].used && !fx_step(&ghosts[i].fx, now))
        {
            gfx_gpu_forget(ghosts[i].pixels);
            (void)app_api->shm_unmap(ghosts[i].shm);
            ghosts[i].used = false;
        }
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *window = &windows[i];
        if (!window->used || window->role != WINDOW_NORMAL)
            continue;
        bool changed = false;
        for (int b = 0; b < 3; ++b)
        {
            bool lit = hover_window == i && hover_button == list[b];
            bool down = lit && pressed_window == i && pressed_button == list[b];
            changed |= step_value(&window->glow[b], lit, elapsed, GLOW_MS);
            changed |= step_value(&window->push[b], down, elapsed, PUSH_MS);
        }
        int target = window->expanded ? 256 : 0;
        if (window->expand != target)
        {
            int step = max((int)(elapsed * 256u / EXPAND_MS), 1);
            window->expand = target ? min(window->expand + step, 256) : max(window->expand - step, 0);
            changed = true;
        }
        if (changed && !window->minimized)
            damage(title_area(window));
        if (window->menu_send && window->expand == 256)
            send_app_menu(i, window->menu_wanted);
    }
}

/* The title capsule closes unless one of its menus is open or about to open. */
static void collapse(int index)
{
    window_t *window = &windows[index];
    if (window->expanded && window->menu_open < 0 && window->menu_wanted < 0)
    {
        window->expanded = false;
        damage(title_area(window));
    }
}
