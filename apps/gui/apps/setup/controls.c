/* Settings (setup.c): the layout and what pages are made of: lines, radios, check boxes, buttons,
   sliders, fields, galleries and swatches. Part of setup.c's translation unit: setup.c includes
   this file where it stands, so its types, state and the helpers above that point are in scope. */

/* Layout */

static bool narrow(void)
{
    return gui_width() < NARROW_WIDTH;
}

/* The sidebar; narrow, it covers the window or is gone */
static int list_width(void)
{
    if (narrow())
        return stack_level == 2 ? 0 : gui_width();
    return 200;
}

/* The page names float on a glass card at the left, under the top row */
static rect_t card(void)
{
    return (rect_t){8, GUI_TOP_ROW + 4, list_width() - (narrow() ? 16 : 14), gui_height() - GUI_TOP_ROW - 12};
}

/* Narrow, the page has the whole window when it shows */
static rect_t pane(void)
{
    int left = narrow() ? 0 : list_width();
    return (rect_t){left, PANE_TOP, gui_width() - left, gui_height() - PANE_TOP - PANE_BOTTOM};
}

static int build_x;
static int build_y;
static int build_width;

static control_t *add(uint8_t type, uint8_t id, int value, const char *label, int width, int height)
{
    if (control_count >= CONTROL_LIMIT)
        return &controls[CONTROL_LIMIT - 1];
    control_t *control = &controls[control_count++];
    *control = (control_t){.type = type, .id = id, .value = (int16_t)value, .label = label ? tr(label) : label};
    control->area = (rect_t){build_x, build_y, width, height};
    build_y += height;
    return control;
}

static void heading(const char *label)
{
    if (control_count)
        build_y += 8;
    (void)add(CONTROL_HEADING, 0, 0, label, build_width, ROW);
}

/* What the kernel knows about the battery, for the taskbar page */
static const char *battery_line(void)
{
    static char text[200];
    power_status_t status;
    if (app_api->version < 17 || app_api->power(POWER_STATUS, (uintptr_t)&status) != 0)
        return "This system cannot tell the battery.";
    if (status.flags & POWER_BATTERY)
    {
        char *at = text_append_number(text_append(text, tr("Now ")), status.percent > 100 ? 100 : status.percent);
        at = text_append(at, "%");
        at = text_append(at, tr(status.flags & POWER_CHARGING      ? ", charging."
                                      : status.flags & POWER_AC_ONLINE ? ", plugged in."
                                                                         : ", on battery."));
        (void)at;
        return text;
    }
    char *at = text_append(text, tr("No battery shows: the taskbar shows it when ACPI reports one."));
    if (status.message[0])
        (void)text_append(text_append(at, " "), status.message);
    return text;
}

/* Notes wrap onto more lines when the page is narrow. */
static void text_line(const char *label)
{
    (void)add(CONTROL_TEXT, 0, 0, label, build_width, 4 + gfx_text_lines(tr(label), build_width) * (FONT_HEIGHT + 2));
}

static void keys_line(const char *keys, const char *detail)
{
    control_t *control = add(CONTROL_KEYS, 0, 0, keys, build_width, 20);
    control->detail = tr(detail);
}

/* Choices go into columns when the page is wide enough. */
static void radios(uint8_t group, const char *const *labels, int count, int column_width)
{
    int columns = build_width / column_width;
    columns = columns < 1 ? 1 : (columns > 3 ? 3 : columns);
    int rows = (count + columns - 1) / columns;
    int top = build_y;
    for (int i = 0; i < count; ++i)
    {
        build_x = pane().x + 20 + (i / rows) * column_width;
        build_y = top + (i % rows) * ROW;
        (void)add(CONTROL_RADIO, group, i, labels[i], column_width - 8, ROW);
    }
    build_x = pane().x + 20;
    build_y = top + rows * ROW;
}

static void check(uint8_t flag, const char *label)
{
    (void)add(CONTROL_CHECK, flag, 0, label, build_width, ROW);
}

static void button(uint8_t action, const char *label)
{
    build_y += 4;
    (void)add(CONTROL_BUTTON, action, 0, label, gfx_text_width(tr(label)) + 28, ROW + 2);
    build_y += 2;
}

/* A button to the right of the one before it. */
static void button_beside(uint8_t action, const char *label)
{
    const rect_t before = controls[control_count - 1].area;
    int bottom = build_y;
    build_x = before.x + before.w + 8;
    build_y = before.y;
    (void)add(CONTROL_BUTTON, action, 0, label, gfx_text_width(tr(label)) + 28, ROW + 2);
    build_x = pane().x + 20;
    build_y = bottom;
}

static void slider(uint8_t id, const char *label, int width)
{
    (void)add(CONTROL_SLIDER, id, 0, label, width, ROW + 4);
}

/* A check box to the right of the control before it. */
static void check_beside(uint8_t flag_id, const char *label, int width)
{
    const rect_t before = controls[control_count - 1].area;
    int bottom = build_y;
    build_x = before.x + before.w + 8;
    build_y = before.y + (before.h - ROW) / 2;
    (void)add(CONTROL_CHECK, flag_id, 0, label, width, ROW);
    build_x = pane().x + 20;
    build_y = bottom;
}

static void value_line(const char *label, const char *value)
{
    control_t *control = add(CONTROL_VALUE, 0, 0, label, build_width, 20);
    control->detail = value;
}

/* A field with its name in front. */
static void field(uint8_t id, const char *label)
{
    build_y += 2;
    (void)add(CONTROL_FIELD, id, 0, label, build_width < 340 ? build_width : 340, ROW + 2);
    build_y += 2;
}

static void gallery_visit(const file_entry_t *entry)
{
    if (entry->directory || gallery_count >= GALLERY_LIMIT || file_kind(entry->name, false) != KIND_IMAGE)
        return;
    if (path_child(gallery[gallery_count], GUI_WALLPAPERS, entry->name))
        ++gallery_count;
}

/* The wallpapers by name, and the chosen picture first when it lies elsewhere. */
static void gallery_list(void)
{
    if (gallery_listed)
        return;
    gallery_listed = true;
    gallery_count = 0;
    (void)file_list(GUI_WALLPAPERS, gallery_visit);
    for (unsigned i = 1; i < gallery_count; ++i)
        for (unsigned j = i; j > 0 && text_compare_nocase(gallery[j - 1], gallery[j]) > 0; --j)
        {
            char swap[PATH_CAPACITY];
            text_copy(swap, gallery[j], sizeof(swap));
            text_copy(gallery[j], gallery[j - 1], sizeof(swap));
            text_copy(gallery[j - 1], swap, sizeof(swap));
        }
    bool listed = !gui_settings.image[0];
    for (unsigned i = 0; i < gallery_count; ++i)
        listed = listed || text_same_nocase(gallery[i], gui_settings.image);
    if (!listed)
    {
        unsigned count = gallery_count < GALLERY_LIMIT ? gallery_count + 1 : GALLERY_LIMIT;
        for (unsigned i = count - 1; i > 0; --i)
            text_copy(gallery[i], gallery[i - 1], PATH_CAPACITY);
        text_copy(gallery[0], gui_settings.image, PATH_CAPACITY);
        gallery_count = count;
    }
    for (unsigned i = 0; i < gallery_count; ++i)
    {
        /* The name without .BMP under each picture. */
        text_copy(gallery_names[i], path_name(gallery[i]), sizeof(gallery_names[0]));
        for (char *dot = gallery_names[i]; *dot; ++dot)
            if (*dot == '.')
                *dot = '\0';
        thumb_state[i] = 0;
    }
    if (!thumbs && gallery_count)
    {
        uintptr_t address = 0;
        if (app_api->shm_create(GALLERY_LIMIT * THUMB_W * THUMB_H * 4u, 0, &address) >= 0)
            thumbs = (uint32_t *)(uintptr_t)address;
    }
}

static void gallery_cells(void)
{
    gallery_list();
    int columns = build_width / CELL_W > 1 ? build_width / CELL_W : 1;
    int top = build_y + 4;
    for (unsigned i = 0; i < gallery_count; ++i)
    {
        build_x = pane().x + 20 + (int)(i % (unsigned)columns) * CELL_W;
        build_y = top + (int)(i / (unsigned)columns) * CELL_H;
        (void)add(CONTROL_PICTURE, 0, (int)i, gallery_names[i], CELL_W - 4, CELL_H - 4);
    }
    build_x = pane().x + 20;
    build_y = top + (int)((gallery_count + (unsigned)columns - 1) / (unsigned)columns) * CELL_H;
}

/* The accent swatches end with one more: the color of the wallpaper (ACCENT=WALLPAPER) */
#define ACCENT_FROM_WALLPAPER ((int)accent_count)

/* White on dark colors, near black on light ones */
static uint32_t color_readable_on(uint32_t color)
{
    uint32_t r = color >> 16 & 0xFFu, g = color >> 8 & 0xFFu, b = color & 0xFFu;
    return r * 299u + g * 587u + b * 114u > 160000u ? 0x1F2328u : 0xFFFFFFu;
}

static const char *swatch_name(uint8_t kind, int value)
{
    if (kind == SWATCH_ACCENT && value == ACCENT_FROM_WALLPAPER)
        return "From the wallpaper";
    return kind == SWATCH_GRADIENT ? gradients[value].name : kind == SWATCH_SOLID ? solids[value].name
                                                                                   : accents[value].name;
}

static void swatches(uint8_t kind)
{
    int count = (int)(kind == SWATCH_GRADIENT ? gradient_count
                      : kind == SWATCH_SOLID    ? solid_count
                                                : accent_count + 1u);
    int step = SWATCH_SIZE + 6;
    int columns = build_width / step > 1 ? build_width / step : 1;
    int top = build_y + 4;
    for (int i = 0; i < count; ++i)
    {
        build_x = pane().x + 20 + (i % columns) * step;
        build_y = top + (i / columns) * step;
        (void)add(CONTROL_SWATCH, kind, i, swatch_name(kind, i), SWATCH_SIZE, SWATCH_SIZE);
    }
    build_x = pane().x + 20;
    build_y = top + (count + columns - 1) / columns * step + 2;
}

static bool swatch_chosen(uint8_t kind, int value)
{
    if (kind == SWATCH_ACCENT)
    {
        if (value == ACCENT_FROM_WALLPAPER)
            return gui_settings.accent_wallpaper;
        if (gui_settings.accent_wallpaper)
            return false;
        return value == 0 ? !gui_settings.own_accent
                          : gui_settings.own_accent && gui_settings.accent == accents[value].top;
    }
    if (value == 0)
        return !gui_settings.wall_colors;
    if (!gui_settings.wall_colors)
        return false;
    if (kind == SWATCH_GRADIENT)
        return gui_settings.wall_top == gradients[value].top && gui_settings.wall_bottom == gradients[value].bottom;
    return gui_settings.wall_bottom == solids[value].top;
}
