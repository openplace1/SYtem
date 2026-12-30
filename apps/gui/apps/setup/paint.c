/* Settings (setup.c): painting the side list and the page. Part of setup.c's translation unit:
   setup.c includes this file where it stands, so its types, state and the helpers above that point
   are in scope. */

static bool page_flow_step(uint32_t now)
{
    rect_t c = card();
    gui_refresh_area(0, c.y, list_width(), c.h);
    if (now - page_flow_at < PAGE_FLOW_MS)
        return true;
    page_from = -1;
    return false;
}

/* The rows the sidebar shows now: wide, every category and the pages of the open one; narrow,
   the categories or (with a back row first) the pages of one */
static int side_rows(side_row_t *rows)
{
    int count = 0;
    bool pages_only = narrow() && stack_level == 1;
    for (int c = 0; c < CATEGORY_COUNT; ++c)
    {
        if (pages_only && c != open_category)
            continue;
        rows[count++] = (side_row_t){(int8_t)c, -1};
        if (pages_only || (!narrow() && c == open_category))
            for (int i = 0; i < 5 && category_pages[c][i] >= 0; ++i)
                rows[count++] = (side_row_t){(int8_t)c, category_pages[c][i]};
    }
    return count;
}

static int side_row_of_page(int value)
{
    side_row_t rows[SIDE_ROWS];
    int count = side_rows(rows);
    for (int i = 0; i < count; ++i)
        if (rows[i].page == value)
            return i;
    return -1;
}

/* A small triangle: pointing right (closed), down (open) or left (back) */
static void chevron(int x, int y, int way, uint32_t color)
{
    for (int i = 0; i < 4; ++i)
    {
        if (way == 1)
            gfx_fill(x + i, y + i, 7 - 2 * i, 1, color);
        else if (way == 0)
            gfx_fill(x + i, y + i - 3, 1, 7 - 2 * i, color);
        else
            gfx_fill(x + 3 - i, y + i - 3, 1, 7 - 2 * i, color);
    }
}

static void paint_pages(void)
{
    rect_t c = card();
    gfx_fill(0, 0, list_width(), gui_height(), theme->window);
    gfx_glass(c.x, c.y, c.w, c.h, 14);
    side_row_t rows[SIDE_ROWS];
    int count = side_rows(rows);
    int at = side_row_of_page(page);
    int top = CATEGORY_TOP + at * CATEGORY_ROW, bottom = top + CATEGORY_ROW - 4;
    uint32_t now = app_api->milliseconds();
    int from_row = page_from >= 0 ? side_row_of_page(page_from) : -1;
    if (at >= 0 && from_row >= 0 && now - page_flow_at < PAGE_FLOW_MS)
    {
        int from = CATEGORY_TOP + from_row * CATEGORY_ROW;
        motion_flow(from, from + CATEGORY_ROW - 4, top, bottom, now - page_flow_at, PAGE_FLOW_MS, &top, &bottom);
    }
    int squeeze = ((bottom - top) - (CATEGORY_ROW - 4)) / 12;
    squeeze = squeeze < 0 ? 0 : squeeze > 3 ? 3 : squeeze;
    for (int i = 0; i < count; ++i)
    {
        rect_t area = {c.x + 5, CATEGORY_TOP + i * CATEGORY_ROW, c.w - 10, CATEGORY_ROW - 4};
        if (i != at && i == hover_page)
            gfx_soft_round(area.x, area.y, area.w, area.h, 9, theme->text, 22);
    }
    if (at >= 0)
        gfx_soft_round(c.x + 5 + squeeze, top, c.w - 10 - 2 * squeeze, bottom - top, 9, theme->accent, 255);
    for (int i = 0; i < count; ++i)
    {
        rect_t area = {c.x + 5, CATEGORY_TOP + i * CATEGORY_ROW, c.w - 10, CATEGORY_ROW - 4};
        bool lit = at >= 0 && area.y >= top - 2 && area.y + area.h <= bottom + 2;
        uint32_t ink = lit ? theme->on_accent : theme->text;
        int middle = area.y + area.h / 2;
        if (rows[i].page >= 0)
        {
            gfx_text_fit(area.x + (narrow() ? 10 : 22), area.y + 5, tr(page_names[rows[i].page]),
                         area.w - (narrow() ? 16 : 28), ink);
            if (narrow())
                chevron(area.x + area.w - 14, middle, 0, theme->muted);
            continue;
        }
        bool back = narrow() && stack_level == 1;
        int font = gfx_font(GFX_FONT_BOLD);
        gfx_text_fit(area.x + 22, area.y + 5, tr(category_names[rows[i].category]), area.w - 28, ink);
        (void)gfx_font(font);
        if (back)
            chevron(area.x + 7, middle, 2, ink);
        else if (narrow())
        {
            chevron(area.x + area.w - 14, middle, 0, theme->muted);
            chevron(area.x + 7, middle, 0, theme->muted);
        }
        else
            chevron(area.x + 6, middle - (rows[i].category == open_category ? 2 : 0),
                    rows[i].category == open_category ? 1 : 0, theme->muted);
    }
}

static int focus_index(void)
{
    for (int i = 0; focus_type && i < control_count; ++i)
        if (controls[i].type == focus_type && controls[i].id == focus_id && controls[i].value == focus_value)
            return i;
    return -1;
}

static void paint_control(int index)
{
    const control_t *control = &controls[index];
    rect_t area = control->area;
    if (!gfx_visible(&area))
        return;
    int y = area.y;
    if (focus_shown && index == focus_index())
    {
        int width = control->type == CONTROL_RADIO || control->type == CONTROL_CHECK
                        ? 30 + gfx_text_width(control->label) < area.w ? 30 + gfx_text_width(control->label) : area.w
                        : area.w;
        gfx_soft_edge(area.x - 4, y + 1, width + 8, area.h - 2, 8, theme->accent, 255);
    }
    switch (control->type)
    {
    case CONTROL_HEADING:
    {
        int font = gfx_font(GFX_FONT_BOLD);
        gfx_text_fit(area.x - 4, y + 6, control->label, area.w, theme->text);
        (void)gfx_font(font);
        break;
    }
    case CONTROL_TEXT:
        gfx_text_wrap(area.x, y + 2, control->label, area.w, FONT_HEIGHT + 2, theme->muted);
        break;
    case CONTROL_KEYS:
    {
        int split = area.w >= 360 ? 170 : area.w / 2;
        gfx_text_fit(area.x, y + 2, control->label, split - 8, theme->text);
        gfx_text_fit(area.x + split, y + 2, control->detail, area.w - split, theme->muted);
        break;
    }
    case CONTROL_VALUE:
        gfx_text_fit(area.x, y + 2, control->label, LABEL_W - 8, theme->muted);
        gfx_text_fit(area.x + LABEL_W, y + 2, control->detail, area.w - LABEL_W, theme->text);
        break;
    case CONTROL_RADIO:
    case CONTROL_CHECK:
    {
        bool radio = control->type == CONTROL_RADIO;
        bool checked = radio                             ? group_value(control->id) == control->value
                       : control->id == FLAG_SOUND_OFF ? sound_now.muted != 0
                       : control->id == FLAG_AUTOLOGIN ? automatic_on()
                       : control->id == FLAG_SYSTEM_SOUNDS ? gui_sounds.on
                       : control->id >= FLAG_APP_OFF   ? control->id - FLAG_APP_OFF < (int)sound_apps() &&
                                                           sound_now.apps[control->id - FLAG_APP_OFF].muted
                       : control->id >= FLAG_STARTER   ? starter_on[control->id - FLAG_STARTER]
                                                       : *flag(control->id);
        bool enabled = control->type != CONTROL_CHECK || control->id != FLAG_SECONDS || gui_settings.clock;
        if (control->type == CONTROL_CHECK && control->id == FLAG_DATE)
            enabled = gui_settings.clock;
        int room = area.w - 30;
        int label_x = area.x + 24;
        if (radio)
            draw_check(area.x, y + 5, "", checked, radio);
        else
        {
            draw_switch(area.x, y + 3, checked, control->id, enabled);
            label_x = area.x + SWITCH_W + 10;
            room = area.w - SWITCH_W - 14;
        }
        if (radio && control->id == GROUP_THEME)
        {
            const gui_theme_t *shown = &gui_themes[control->value];
            int swatch = area.x + area.w - 34;
            gfx_soft_round(swatch, y + 6, 30, 14, 5, shown->desktop_top, 255);
            gfx_fill(swatch + 10, y + 6, 10, 14, shown->accent);
            gfx_soft_round(swatch + 20, y + 6, 10, 14, 5, shown->bar, 255);
            gfx_fill(swatch + 20, y + 6, 5, 14, shown->bar);
            gfx_soft_edge(swatch, y + 6, 30, 14, 5, theme->button_edge, 255);
            room -= 38;
        }
        gfx_text_fit(label_x, y + 5, control->label, room, enabled ? theme->text : theme->muted);
        break;
    }
    case CONTROL_BUTTON:
        draw_button_state(area.x, y + 1, area.w, area.h - 2, control->label, hover == index, false);
        break;
    case CONTROL_RESULT:
    {
        if (hover == index)
            gfx_soft_round(area.x - 8, y + 1, area.w + 16, area.h - 2, 10, theme->text, 22);
        int at = found_at(control->label, find);
        if (at >= 0)
        {
            /* the found letters are marked; bytes of the label, as folding keeps lengths */
            char before[80], part[FIND_CAPACITY + 8];
            unsigned length = text_length(find);
            text_copy(before, control->label, (unsigned)at + 1 < sizeof(before) ? (unsigned)at + 1 : sizeof(before));
            text_copy(part, control->label + at, length + 1 < sizeof(part) ? length + 1 : sizeof(part));
            int px = area.x + gfx_text_width(before), pw = gfx_text_width(part);
            gfx_soft_round(px - 2, y + 5, pw + 4, FONT_HEIGHT + 4, 5, theme->accent, 90);
        }
        gfx_text_fit(area.x, y + 7, control->label, area.w, theme->text);
        gfx_text_fit(area.x, y + 9 + FONT_HEIGHT, control->detail, area.w, theme->muted);
        break;
    }
    case CONTROL_PICTURE:
    {
        int value = control->value;
        bool chosen = text_same_nocase(gallery[value], gui_settings.image);
        int x = area.x + (area.w - THUMB_W) / 2;
        int top = y + 3;
        if (thumbs && thumb_state[value] == 1)
            gfx_blit(x, top, thumbs + value * THUMB_W * THUMB_H, THUMB_W, THUMB_H, THUMB_W);
        else
        {
            gfx_fill(x, top, THUMB_W, THUMB_H, theme->panel);
            if (thumb_state[value] == 2)
                gfx_text(x + THUMB_W / 2 - FONT_WIDTH / 2, top + THUMB_H / 2 - FONT_HEIGHT / 2, "?", theme->muted);
        }
        uint32_t edge = chosen ? theme->accent : (hover == index ? theme->accent_hover : theme->line);
        gfx_soft_edge(x - 1, top - 1, THUMB_W + 2, THUMB_H + 2, 6, edge, 255);
        if (chosen)
            gfx_soft_edge(x - 3, top - 3, THUMB_W + 6, THUMB_H + 6, 8, edge, 255);
        int width = gfx_text_width(control->label);
        width = width < area.w ? width : area.w;
        gfx_text_fit(area.x + (area.w - width) / 2, top + THUMB_H + 4, control->label, area.w,
                     chosen ? theme->text : theme->muted);
        break;
    }
    case CONTROL_SWATCH:
    {
        bool chosen = swatch_chosen(control->id, control->value);
        int inner = SWATCH_SIZE - 6;
        uint32_t theme_accent = gui_themes[gui_settings.theme < gui_theme_count ? gui_settings.theme : 0].accent;
        if (control->id == SWATCH_ACCENT && control->value == ACCENT_FROM_WALLPAPER)
        {
            /* the wallpaper's color (the theme's until one is found) with a small landscape */
            uint32_t color = gui_settings.wall_accent_known ? gui_settings.wall_accent : theme_accent;
            uint32_t mark = color_readable_on(color);
            gfx_fill(area.x + 3, y + 3, inner, inner, color);
            int base = y + 3 + inner - 5, mid = area.x + 3 + inner / 2;
            for (int row = 0; row < 7; ++row)
            {
                gfx_fill(mid - 4 - row, base - 6 + row, 2 * row + 1, 1, mark);     /* a hill */
                if (row < 5)
                    gfx_fill(mid + 4 - row, base - 4 + row, 2 * row + 1, 1, mark); /* a smaller one */
            }
            gfx_fill(mid + 3, y + 7, 3, 3, mark); /* the sun */
        }
        else if (control->id == SWATCH_ACCENT)
            gfx_fill(area.x + 3, y + 3, inner, inner, control->value ? accents[control->value].top : theme_accent);
        else if (control->value == 0)
            gfx_gradient(area.x + 3, y + 3, inner, inner, theme->desktop_top, theme->desktop_bottom);
        else if (control->id == SWATCH_GRADIENT)
            gfx_gradient(area.x + 3, y + 3, inner, inner, gradients[control->value].top,
                         gradients[control->value].bottom);
        else
            gfx_fill(area.x + 3, y + 3, inner, inner, solids[control->value].top);
        if (control->value == 0)
            gfx_text(area.x + 3 + (inner - FONT_WIDTH) / 2, y + 3 + (inner - FONT_HEIGHT) / 2, "T", theme->on_accent);
        gfx_soft_edge(area.x + 2, y + 2, inner + 2, inner + 2, 4, theme->button_edge, 255);
        if (chosen || hover == index)
            gfx_soft_edge(area.x, y, SWATCH_SIZE, SWATCH_SIZE, 8, chosen ? theme->accent : theme->accent_hover, 255);
        if (chosen)
            gfx_soft_edge(area.x + 1, y + 1, SWATCH_SIZE - 2, SWATCH_SIZE - 2, 7, theme->accent, 255);
        break;
    }
    case CONTROL_FIELD:
    {
        bool own = editing && edit_field == control->id;
        if (control->id == FIELD_PICTURE)
        {
            const char *text = own ? edit_text : (gui_settings.image[0] ? gui_settings.image : "(no picture)");
            draw_field(area.x, y + 1, area.w, area.h - 2, text, own);
            break;
        }
        gfx_text_fit(area.x, y + 7, control->label, LABEL_W - 8, theme->text);
        draw_field(area.x + LABEL_W, y + 1, area.w - LABEL_W, area.h - 2, own ? edit_text : field_text(control->id),
                   own);
        break;
    }
    case CONTROL_SLIDER:
    {
        uint32_t value = slider_value(control->id);
        bool playing = control->id >= SLIDER_GLASS_POWER ||
                       (control->id && control->id <= sound_apps() && sound_now.apps[control->id - 1].streams);
        gfx_text_fit(area.x, y + 8, control->label, LABEL_W - 8, control->id && !playing ? theme->muted : theme->text);
        int left = slider_left(control), width = slider_width(control), middle = y + area.h / 2;
        int filled = width * (int)value / (int)slider_max(control->id);
        gfx_soft_round(left, middle - 2, width, 4, 2, theme->line, 255);
        gfx_soft_round(left, middle - 2, filled + 2, 4, 2, theme->accent, 255);
        int knob = left + filled - 8;
        gfx_soft_shadow(knob, middle - 7, 16, 16, 8, 3, 50);
        bool lensed = gfx_lens(knob, middle - 8, 16, 16, 8, theme->button, 90u, 0);
        if (!lensed)
            gfx_soft_round(knob, middle - 8, 16, 16, 8, theme->button, 255);
        gfx_soft_edge(knob, middle - 8, 16, 16, 8, sliding == index || hover == index ? theme->accent_hover : theme->button_edge,
                      lensed && sliding != index && hover != index ? 170u : 255u);
        char text[12];
        (void)text_append(text_append_number(text, value), control->id == SLIDER_BLUR_RADIUS ? " px" : "%");
        gfx_text(left + width + 12, y + 8, text, theme->text);
        break;
    }
    case CONTROL_PREVIEW:
        draw_glass_preview(area);
        break;
    case CONTROL_STEPPER:
    {
        char value[16];
        text_append(text_append_number(value, gui_settings.double_click_ms), " ms");
        int x = area.x;
        gfx_text_fit(x, y + 6, control->label, area.w - 130, theme->text);
        int controls_x = area.x + area.w - 120 > x + gfx_text_width(control->label) + 12
                             ? area.x + area.w - 120
                             : x + gfx_text_width(control->label) + 12;
        draw_button_state(controls_x, y + 2, 26, 24, "-", false, false);
        gfx_text(controls_x + 34, y + 6, value, theme->text);
        draw_button_state(controls_x + 94, y + 2, 26, 24, "+", false, false);
        break;
    }
    default:
        break;
    }
}

static void paint(void)
{
    rect_t area = pane();
    rect_t glass[2] = {card(), {area.x + 8, gui_height() - PANE_BOTTOM + 4, area.w - 16, 24}};
    if (narrow() && stack_level < 2)
    {
        gui_set_glass(glass, 1);
        paint_pages();
        return;
    }
    if (list_width())
        gui_set_glass(glass, 2);
    else
        gui_set_glass(&glass[1], 1);
    build();
    clamp_scroll();
    build();
    if (list_width())
        paint_pages();
    gfx_fill(area.x, 0, area.w, gui_height(), theme->window);
    if (finding)
    {
        /* the search in a pill where the page name stands */
        rect_t pill = {area.x + 10, GUI_TOP_ROW + 2, area.w - 20, FONT_HEIGHT + 12};
        gfx_soft_round(pill.x, pill.y, pill.w, pill.h, pill.h / 2, theme->field, 255);
        gfx_soft_edge(pill.x, pill.y, pill.w, pill.h, pill.h / 2, theme->accent, 255);
        int tx = pill.x + 12, ty = pill.y + 6;
        gfx_text_fit(tx, ty, find, pill.w / 2 - 20, theme->text);
        int caret = tx + gfx_text_width(find) + 1;
        gfx_fill(caret < tx + pill.w / 2 - 20 ? caret : tx + pill.w / 2 - 20, ty - 1, 1, FONT_HEIGHT + 2, theme->accent);
        const char *hint = tr("Esc closes the search");
        int hint_w = gfx_text_width(hint);
        if (hint_w < pill.w / 2)
            gfx_text(pill.x + pill.w - 14 - hint_w, ty, hint, theme->muted);
    }
    else
    {
        int font = gfx_font(GFX_FONT_BOLD);
        int name_x = area.x + 16;
        if (narrow())
        {
            chevron(area.x + 16, GUI_TOP_ROW + 8 + FONT_HEIGHT / 2, 2, theme->accent);
            name_x += 16;
        }
        gfx_text_fit(name_x, GUI_TOP_ROW + 8, tr(page_names[page]), area.x + area.w - name_x - 16, theme->text);
        (void)gfx_font(font);
    }
    /* Controls cut by the edges of the pane show the part inside. */
    rect_t saved = gfx_get_clip();
    rect_t inside = rect_intersection(&saved, &area);
    gfx_set_clip(&inside);
    for (int i = 0; i < control_count; ++i)
        paint_control(i);
    gfx_set_clip(&saved);
    if (content_height > area.h)
    {
        int size = area.h * area.h / content_height;
        size = size < 16 ? 16 : size;
        int top = area.y + (area.h - size) * scroll_y / (content_height - area.h);
        gfx_fill(gui_width() - 5, top, 3, size, theme->line);
    }
    /* The notice floats on a glass pill at the bottom while there is one */
    int status = gui_height() - PANE_BOTTOM;
    gfx_fill(area.x, status, area.w, PANE_BOTTOM, theme->window);
    if (notice[0])
    {
        rect_t pill = {area.x + 8, status + 4, area.w - 16, 24};
        gfx_glass(pill.x, pill.y, pill.w, pill.h, pill.h / 2);
        gfx_text_fit(pill.x + 12, pill.y + 4, notice, pill.w - 24, notice_error ? theme->error : theme->muted);
    }
}
