/* Settings (setup.c): the mouse, the wheel, typing and keys. Part of setup.c's translation unit:
   setup.c includes this file where it stands, so its types, state and the helpers above that point
   are in scope. */

/* Input */

static int control_at(int x, int y)
{
    rect_t area = pane();
    if (!rect_contains(&area, x, y))
        return -1;
    for (int i = 0; i < control_count; ++i)
        if (rect_contains(&controls[i].area, x, y) && controls[i].type >= CONTROL_RADIO)
            return i;
    return -1;
}

static void finish_editing(bool accept)
{
    if (!editing)
        return;
    editing = false;
    if (edit_field != FIELD_PICTURE)
    {
        if (accept)
            text_copy(field_text(edit_field), edit_text, NET_SETTING_CAPACITY);
    }
    else if (accept && edit_text[0])
        (void)use_picture(edit_text);
    gui_refresh();
}

/* Leaving a network field keeps its text, which counts only after Apply; leaving the picture
   field drops it. */
static void leave_field(void)
{
    finish_editing(edit_field != FIELD_PICTURE);
}

static void set_page(int value)
{
    if (value < 0 || value >= PAGE_COUNT)
        return;
    open_category = category_of(value);
    if (narrow())
        stack_level = 2;
    if (value == page)
    {
        gui_refresh();
        return;
    }
    leave_field();
    page_from = page;
    page_flow_at = app_api->milliseconds();
    gui_animate(page_flow_step);
    page = value;
    scroll_y = 0;
    glide_jump(&pane_glide, 0);
    finding = false;
    find[0] = '\0';
    hover = -1;
    focus_type = 0;
    notice[0] = '\0';
    gui_refresh();
}

static void activate(int index, int step);

/* Pages, buttons, switches, choices and the - and + of steppers act when the button is let go
   over the one it was pressed on; fields take the caret and sliders move at once */
static int held_page = -1;
static struct
{
    bool held;
    int type, id, value, step;
} held_control;

/* The row of the sidebar at x, y, or -1 */
static int page_at(int x, int y)
{
    if (x >= list_width() || y < CATEGORY_TOP)
        return -1;
    side_row_t rows[SIDE_ROWS];
    int row = (y - CATEGORY_TOP) / CATEGORY_ROW;
    return row < side_rows(rows) ? row : -1;
}

/* A row of the sidebar was chosen: a page shows; a category opens (wide, with its first page;
   narrow, as a list of its pages); the back row of a narrow list goes up to the categories */
static void side_choose(int row)
{
    side_row_t rows[SIDE_ROWS];
    if (row < 0 || row >= side_rows(rows))
        return;
    if (rows[row].page >= 0)
        set_page(rows[row].page);
    else if (narrow())
    {
        stack_level = stack_level == 1 ? 0 : 1;
        open_category = rows[row].category;
        hover_page = -1;
        gui_refresh();
    }
    else if (rows[row].category != open_category)
        set_page(category_pages[rows[row].category][0]);
}

/* Narrow: up one level (page, its category, the categories); false at the top */
static bool side_back(void)
{
    if (!narrow() || stack_level == 0)
        return false;
    --stack_level;
    hover_page = -1;
    gui_refresh();
    return true;
}

/* The control at x, y and the step of a stepper there (-50, 50 or 0) */
static int control_step_at(int x, int y, int *step)
{
    int index = control_at(x, y);
    *step = 0;
    if (index < 0 || controls[index].type != CONTROL_STEPPER)
        return index;
    control_t *control = &controls[index];
    int controls_x = control->area.x + control->area.w - 120;
    int minimum = control->area.x + gfx_text_width(control->label) + 12;
    controls_x = controls_x > minimum ? controls_x : minimum;
    if (x >= controls_x && x < controls_x + 26)
        *step = -50;
    else if (x >= controls_x + 94 && x < controls_x + 120)
        *step = 50;
    return index;
}

static void press(int x, int y, bool twice)
{
    (void)twice;
    focus_shown = false;
    held_page = -1;
    held_control.held = false;
    if (x < list_width())
    {
        held_page = page_at(x, y);
        return;
    }
    /* narrow, the arrow before the page's name goes back to the pages of its category */
    if (narrow() && y >= GUI_TOP_ROW && y < PANE_TOP && x < 44 + gfx_text_width(tr(page_names[page])) && !finding)
    {
        (void)side_back();
        return;
    }
    build();
    int index = control_at(x, y);
    if (index < 0)
    {
        leave_field();
        return;
    }
    control_t *control = &controls[index];
    int step = 0;
    (void)control_step_at(x, y, &step);
    if (control->type == CONTROL_SLIDER)
    {
        focus_type = control->type;
        focus_id = control->id;
        focus_value = control->value;
        sliding = index;
        slider_at(control, x);
        return;
    }
    focus_shown = false;
    focus_type = control->type;
    focus_id = control->id;
    focus_value = control->value;
    if (control->type == CONTROL_FIELD)
    {
        activate(index, step);
        return;
    }
    held_control.held = true;
    held_control.type = control->type;
    held_control.id = control->id;
    held_control.value = control->value;
    held_control.step = step;
}

/* Uses a control the way a click does; step is the change for the stepper. */
static void activate(int index, int step)
{
    control_t *control = &controls[index];
    if (control->type != CONTROL_FIELD)
        leave_field();
    switch (control->type)
    {
    case CONTROL_RESULT:
    {
        int at = control->id;
        if (at < 0 || at >= found_count)
            break;
        finding = false;
        find[0] = '\0';
        if (found[at].page != page)
            set_page(found[at].page);
        scroll_y = 0;
        glide_jump(&pane_glide, 0);
        focus_type = found[at].type;
        focus_id = found[at].id;
        focus_value = found[at].value;
        build();
        /* the option is brought near the top of the page (headings take no focus) */
        for (int i = 0; i < control_count; ++i)
            if (controls[i].type == found[at].type && controls[i].id == found[at].id &&
                controls[i].value == found[at].value && controls[i].label &&
                text_same(controls[i].label, found[at].label))
            {
                scroll_y = controls[i].area.y - pane().y - 8;
                build();
                clamp_scroll();
                glide_jump(&pane_glide, scroll_y);
                build();
                break;
            }
        int index = focus_index();
        if (index >= 0 && found[at].type != CONTROL_HEADING)
            focus_control(index);
        gui_refresh();
        break;
    }
    case CONTROL_RADIO:
        set_group(control->id, control->value);
        break;
    case CONTROL_CHECK:
        if (control->id == FLAG_SOUND_OFF)
        {
            switch_moved(control->id);
            sound_change(SOUND_SET_MUTE, !sound_now.muted, "");
            break;
        }
        if (control->id == FLAG_SYSTEM_SOUNDS)
        {
            switch_moved(control->id);
            gui_sounds.on = !gui_sounds.on;
            sounds_saved();
            gui_refresh();
            break;
        }
        if (control->id == FLAG_AUTOLOGIN)
        {
            switch_moved(control->id);
            account_info_t self;
            if (app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&self, 0, 0) != 1 ||
                app_api->account(ACCOUNT_SET_AUTO, self.automatic ? 0 : (uint32_t)(uintptr_t)self.name, 0, 0) !=
                    ACCOUNT_OK)
                show_notice("The automatic login cannot be changed.", true);
            gui_refresh();
            break;
        }
        if (control->id >= FLAG_APP_OFF)
        {
            uint32_t app = (uint32_t)(control->id - FLAG_APP_OFF);
            if (app < sound_apps())
            {
                char name[SOUND_NAME_CAPACITY];
                text_copy(name, sound_now.apps[app].name, sizeof(name));
                sound_change(SOUND_SET_APP_MUTE, !sound_now.apps[app].muted, name);
            }
            break;
        }
        if (control->id >= FLAG_STARTER)
        {
            switch_moved(control->id);
            starter_on[control->id - FLAG_STARTER] = !starter_on[control->id - FLAG_STARTER];
            (void)starters_save();
            gui_refresh();
            break;
        }
        if ((control->id == FLAG_SECONDS || control->id == FLAG_DATE) && !gui_settings.clock)
            break;
        if (control->id == FLAG_POWER_DIM || control->id == FLAG_POWER_RC6 || control->id == FLAG_POWER_RECOVER)
        {
            switch_moved(control->id);
            *flag(control->id) = !*flag(control->id);
            power_send();
            gui_refresh();
            break;
        }
        switch_moved(control->id);
        *flag(control->id) = !*flag(control->id);
        if (control->id == FLAG_REMOTE && gui_settings.remote)
            remote_pending = true; /* started once the setting is saved */
        if (control->id == FLAG_NO_EFFECTS)
            gui_settings.effects = !no_effects;
        if (control->id == FLAG_EVENING)
            gui_settings.evening_theme = evening_on && evening_choice() >= 0 ? (uint8_t)(evening_choice() + 1) : 0;
        if (control->id == FLAG_CONTRAST && contrast_theme() >= 0)
        {
            /* on: the Contrast theme; off: the one before it */
            if (contrast_on)
                theme_before_contrast = gui_settings.theme;
            gui_settings.theme = contrast_on ? (uint8_t)contrast_theme()
                                 : theme_before_contrast != contrast_theme() ? theme_before_contrast
                                                                             : 0;
        }
        apply();
        break;
    case CONTROL_BUTTON:
    {
        rect_t area = control->area;
        action(control->id, &area);
        break;
    }
    case CONTROL_FIELD:
        if (!editing || edit_field != control->id)
        {
            leave_field();
            editing = true;
            edit_field = control->id;
            text_copy(edit_text, control->id == FIELD_PICTURE ? gui_settings.image : field_text(control->id),
                      sizeof(edit_text));
            gui_refresh();
        }
        break;
    case CONTROL_PICTURE:
        if (!text_same_nocase(gallery[control->value], gui_settings.image) || gui_settings.wallpaper != WALLPAPER_IMAGE)
            (void)use_picture(gallery[control->value]);
        break;
    case CONTROL_SWATCH:
        if (control->id == SWATCH_ACCENT)
        {
            gui_settings.accent_wallpaper = control->value == ACCENT_FROM_WALLPAPER;
            gui_settings.own_accent = control->value != 0 && !gui_settings.accent_wallpaper;
            if (gui_settings.own_accent)
                gui_settings.accent = accents[control->value].top;
            apply();
            break;
        }
        gui_settings.wall_colors = control->value != 0;
        if (control->id == SWATCH_GRADIENT)
        {
            gui_settings.wall_top = gradients[control->value].top;
            gui_settings.wall_bottom = gradients[control->value].bottom;
        }
        else
            gui_settings.wall_top = gui_settings.wall_bottom = solids[control->value].top;
        apply();
        break;
    case CONTROL_SLIDER:
    {
        int value = (int)slider_value(control->id) + step;
        slider_set(control->id, (uint32_t)(value < 0 ? 0 : value));
        break;
    }
    case CONTROL_STEPPER:
    {
        int value = (int)gui_settings.double_click_ms + step;
        value = value < 200 ? 200 : (value > 1000 ? 1000 : value);
        if (step && value != gui_settings.double_click_ms)
        {
            gui_settings.double_click_ms = (uint16_t)value;
            apply();
        }
        break;
    }
    default:
        break;
    }
}

static void move(int x, int y)
{
    int page_index = page_at(x, y);
    build();
    int index = control_at(x, y);
    if (index >= 0 && controls[index].type != CONTROL_BUTTON && controls[index].type != CONTROL_PICTURE &&
        controls[index].type != CONTROL_SWATCH)
        index = -1;
    if (index != hover || page_index != hover_page)
    {
        hover = index;
        hover_page = page_index;
        gui_refresh();
    }
}

static void leave(void)
{
    move(-1, -1);
}

static void drag(int x, int y)
{
    (void)y;
    if (sliding >= 0 && sliding < control_count && controls[sliding].type == CONTROL_SLIDER)
        slider_at(&controls[sliding], x);
}

static void release(int x, int y)
{
    if (held_page >= 0)
    {
        int at = page_at(x, y);
        if (at == held_page)
            side_choose(at);
        held_page = -1;
        return;
    }
    if (held_control.held)
    {
        held_control.held = false;
        if (x < list_width())
            return;
        build();
        int step = 0, index = control_step_at(x, y, &step);
        if (index >= 0 && controls[index].type == held_control.type && controls[index].id == held_control.id &&
            controls[index].value == held_control.value && step == held_control.step)
            activate(index, step);
        return;
    }
    if (sliding < 0)
        return;
    sliding = -1;
    if (glass_pending)
        apply(); /* the glass slider was let go: save at once */
    gui_refresh();
}

static bool pane_glide_step(uint32_t now)
{
    uint32_t passed = now - pane_glide_at;
    pane_glide_at = now;
    bool moving = glide_step(&pane_glide, passed > 50u ? 16u : passed);
    scroll_y = glide_offset(&pane_glide);
    rect_t area = pane();
    gui_refresh_area(area.x, 0, area.w, gui_height());
    return moving;
}

static void wheel(int steps)
{
    build();
    rect_t area = pane();
    int limit = content_height - area.h;
    glide_set_limit(&pane_glide, limit > 0 ? limit : 0);
    if (!pane_glide.moving)
        glide_jump(&pane_glide, scroll_y);
    glide_by(&pane_glide, steps * ROW * 3 / 2);
    pane_glide_at = app_api->milliseconds();
    gui_animate(pane_glide_step);
    gui_refresh();
}

/* Search and Ctrl+Z */
static void search_changed(void)
{
    finding = find[0] != '\0';
    found_stale = true;
    scroll_y = 0;
    glide_jump(&pane_glide, 0);
    hover = -1;
    focus_type = 0;
    if (finding)
        search_pages();
    gui_refresh();
}

static void undo(void)
{
    if (!undo_ready)
    {
        show_notice("There is no change to take back.", false);
        return;
    }
    gui_settings_t now = gui_settings;
    gui_settings = undo_settings;
    undo_settings = now; /* Ctrl+Z again brings the change back */
    saved_settings = gui_settings;
    applied_at = app_api->milliseconds();
    if (settings_save())
        gui_notify_settings();
    swatches_load();
    show_notice("The last change is taken back. Ctrl+Z again brings it back.", false);
    gui_refresh();
}

static void key(uint8_t key, uint8_t mods);

/* Typed text: a field takes it while it is edited; otherwise it searches */
static void typed(const char *text)
{
    if (editing || (!finding && text_same(text, " ")))
    {
        for (const char *c = text; *c; ++c)
            if ((uint8_t)*c >= 0x20 && (uint8_t)*c < 0x7F)
                key((uint8_t)*c, 0);
        return;
    }
    unsigned length = text_length(find), more = text_length(text);
    if (!more || length + more + 1 > sizeof(find))
        return;
    if (narrow())
        stack_level = 2;
    text_copy(find + length, text, sizeof(find) - length);
    search_changed();
}

/* Shows the focused control, scrolling to it when it is out of sight. */
static void focus_control(int index)
{
    focus_shown = true;
    focus_type = index >= 0 ? controls[index].type : 0;
    if (index >= 0)
    {
        focus_id = controls[index].id;
        focus_value = controls[index].value;
        rect_t area = pane();
        rect_t part = controls[index].area;
        if (part.y < area.y)
            scroll_y -= area.y - part.y + 4;
        else if (part.y + part.h > area.y + area.h)
            scroll_y += part.y + part.h - area.y - area.h + 4;
        build();
        clamp_scroll();
    }
    gui_refresh();
}

/* Tab stops: every control except that a group of choices is one stop, at its chosen
   member. Past the last stop the page list has the focus again. */
static void tab(int direction)
{
    int stops[CONTROL_LIMIT];
    int count = 0;
    int current = -1;
    int index = focus_index();
    for (int i = 0; i < control_count; ++i)
    {
        const control_t *control = &controls[i];
        if (control->type < CONTROL_RADIO)
            continue;
        if (control->type == CONTROL_RADIO || control->type == CONTROL_PICTURE || control->type == CONTROL_SWATCH)
        {
            if (i > 0 && controls[i - 1].type == control->type && controls[i - 1].id == control->id)
            {
                bool chosen = control->type == CONTROL_RADIO     ? group_value(control->id) == control->value
                              : control->type == CONTROL_SWATCH ? swatch_chosen(control->id, control->value)
                                                                : text_same_nocase(gallery[control->value],
                                                                                   gui_settings.image);
                if (chosen)
                    stops[count - 1] = i;
                if (index == i)
                    current = count - 1;
                continue;
            }
        }
        if (index == i)
            current = count;
        stops[count++] = i;
    }
    if (!count)
        return;
    int next = current + direction;
    if (current < 0)
        next = direction > 0 ? 0 : count - 1;
    focus_control(next >= 0 && next < count ? stops[next] : -1);
}

static void key(uint8_t key, uint8_t mods)
{
    if (editing && key != '\t')
    {
        unsigned length = text_length(edit_text);
        bool network = edit_field != FIELD_PICTURE;
        /* Network fields take only what addresses, bits, ports and lists are made of. */
        bool allowed = network ? (key >= '0' && key <= '9') || key == '.' || key == '/' || key == ':' || key == ','
                               : key >= 32 && key < 127;
        if (key == '\n')
            finish_editing(true);
        else if (key == 27)
            finish_editing(false);
        else if (key == '\b' && length)
            edit_text[length - 1] = '\0';
        else if (allowed && !(mods & KEY_MOD_CTRL) &&
                 length + 1 < (network ? NET_SETTING_CAPACITY : sizeof(edit_text)))
        {
            edit_text[length] = (char)key;
            edit_text[length + 1] = '\0';
        }
        gui_refresh();
        return;
    }
    finish_editing(true);
    if (adding_shortcut)
    {
        /* the letter of a new shortcut, or of one there already, which is chosen then */
        adding_shortcut = false;
        char letter = key >= 'A' && key <= 'Z' ? (char)(key - 'A' + 'a') : (char)key;
        uint8_t with = mods & (KEY_MOD_SHIFT | KEY_MOD_ALT);
        if (key >= 'A' && key <= 'Z' && !(mods & KEY_MOD_SHIFT))
            with |= KEY_MOD_SHIFT; /* a capital letter is Shift and the letter */
        if (key == 27)
            show_notice("No shortcut was added.", false);
        else if (!shortcut_key_allowed(letter))
            show_notice("Win takes a letter or one of . ; , / - ' [ ] after it.", true);
        else
        {
            int found = -1;
            for (unsigned i = 0; i < gui_shortcut_count; ++i)
                if (gui_shortcuts[i].key == letter && gui_shortcuts[i].mods == with)
                    found = (int)i;
            if (found < 0 && gui_shortcut_count < SHORTCUT_LIMIT)
            {
                found = (int)gui_shortcut_count++;
                gui_shortcuts[found] = (gui_shortcut_t){.key = letter, .mods = with, .action = SHORTCUT_NOTHING};
                shortcuts_saved();
            }
            if (found >= 0)
            {
                chosen_shortcut = found;
                show_notice("Now choose what it does.", false);
            }
            else
                show_notice("There are too many shortcuts.", true);
        }
        build();
        gui_refresh();
        return;
    }
    if ((mods & KEY_MOD_CTRL) && (key == 'z' || key == 'Z' || key == 26))
    {
        undo();
        return;
    }
    /* letters typed outside a field search; a space only adds to a search going on */
    if (!(mods & (KEY_MOD_CTRL | KEY_MOD_ALT)) && ((key > ' ' && key < 0x7F) || (finding && key == ' ')))
    {
        char letter[2] = {(char)key, '\0'};
        typed(letter);
        return;
    }
    if (finding && (key == 27 || key == '\b'))
    {
        unsigned length = text_length(find);
        if (key == 27)
            length = 0;
        else
            /* a whole UTF-8 letter */
            do
                --length;
            while (length && ((unsigned char)find[length] & 0xC0u) == 0x80u);
        find[length] = '\0';
        search_changed();
        return;
    }
    if (finding && key == '\n')
    {
        build();
        for (int i = 0; i < control_count; ++i)
            if (controls[i].type == CONTROL_RESULT)
            {
                activate(i, 0);
                break;
            }
        return;
    }
    if (narrow() && stack_level < 2)
    {
        side_row_t rows[SIDE_ROWS];
        int count = side_rows(rows);
        if ((key == KEY_UP || key == KEY_DOWN) && count)
        {
            int from = hover_page >= 0 ? hover_page : (key == KEY_DOWN ? -1 : count);
            hover_page = (from + (key == KEY_DOWN ? 1 : -1) + count) % count;
            gui_refresh();
        }
        else if ((key == '\n' || key == ' ') && hover_page >= 0)
            side_choose(hover_page);
        else if (key == 27 || key == '\b' || key == KEY_LEFT)
        {
            if (!side_back())
                gui_quit();
        }
        else if (key == '\t')
        {
            stack_level = 2;
            gui_refresh();
        }
        return;
    }
    build();
    int index = focus_index();
    if (index < 0 && narrow() && (key == 27 || key == '\b'))
    {
        (void)side_back();
        return;
    }
    if (key == '\t' && (mods & KEY_MOD_CTRL))
        set_page(page_beside(page, mods & KEY_MOD_SHIFT ? -1 : 1));
    else if (key == '\t')
        tab(mods & KEY_MOD_SHIFT ? -1 : 1);
    else if (key == KEY_PAGE_DOWN || key == KEY_PAGE_UP)
        wheel(key == KEY_PAGE_DOWN ? 4 : -4);
    else if (index < 0)
    {
        if (key == KEY_UP)
            set_page(page_beside(page, -1));
        else if (key == KEY_DOWN)
            set_page(page_beside(page, 1));
        else if (key == 27)
            gui_quit();
    }
    else if (key == ' ' || key == '\n')
        activate(index, 0);
    else if (key == 27)
    {
        focus_type = 0;
        gui_refresh();
    }
    else if (key == KEY_UP || key == KEY_DOWN || key == KEY_LEFT || key == KEY_RIGHT)
    {
        int direction = key == KEY_UP || key == KEY_LEFT ? -1 : 1;
        if (controls[index].type == CONTROL_STEPPER)
            activate(index, direction * 50);
        else if (controls[index].type == CONTROL_SLIDER)
            activate(index, direction * 5);
        else if (controls[index].type == CONTROL_RADIO || controls[index].type == CONTROL_PICTURE ||
                 controls[index].type == CONTROL_SWATCH)
        {
            /* Arrows move along the group; Space or Enter picks. */
            int next = index + direction;
            if (next >= 0 && next < control_count && controls[next].type == controls[index].type &&
                controls[next].id == controls[index].id)
                focus_control(next);
        }
        else
            tab(direction);
    }
}
