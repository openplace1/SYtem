#include "lib/region.h"
#include "gui_internal.h"
#include "ui.h"

/* Menus and dialogs are popup windows with their own small event loop. Events for the main
   window that arrive meanwhile wait until the popup closes. */

#define MENU_ROW 24
#define MENU_GAP 9
#define MENU_PAD 4
#define DIALOG_WIDTH 380
#define DIALOG_TITLE 26
#define DIALOG_BUTTON_WIDTH 84
#define DIALOG_BUTTON_HEIGHT 26
#define DIALOG_LINES 8

typedef struct
{
    gui_surface_t surface;
    void (*paint)(void);
    void (*key)(uint8_t key, uint8_t mods);
    void (*press)(int x, int y);
    void (*release)(int x, int y); /* buttons act here, when they are let go */
    void (*move)(int x, int y);
    void (*tick)(void); /* every tick_ms while the popup is open, when set */
    uint32_t tick_ms;
    bool done;
} popup_t;

static popup_t popup;
uint32_t gui_popup_parent;

static bool popup_open(const gui_spec_t *spec)
{
    if (!surface_open(&popup.surface, spec))
        return false;
    popup.done = false;
    return true;
}

static void popup_loop(void)
{
    uint8_t buttons = 0;
    uint32_t next_tick = app_api->milliseconds() + popup.tick_ms;
    while (!popup.done)
    {
        gui_paint_main();
        surface_paint(&popup.surface, popup.paint);
        uint32_t timeout = MSG_WAIT;
        if (popup.tick)
        {
            uint32_t now = app_api->milliseconds();
            if ((int32_t)(now - next_tick) >= 0)
            {
                next_tick = now + popup.tick_ms;
                popup.tick();
                continue;
            }
            timeout = next_tick - now;
        }
        uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, timeout);
        if (size == 0 && popup.tick)
            continue;
        if (size <= 0)
            break;
        const gui_header_t *header = (const gui_header_t *)message;
        if (sender != gui_compositor() || (uint32_t)size < sizeof(*header) ||
            header->window != popup.surface.id)
        {
            gui_background(message, (uint32_t)size, sender);
            continue;
        }
        if (header->type == GUI_EVT_KEY && (uint32_t)size >= sizeof(gui_key_t))
            popup.key(((const gui_key_t *)message)->key, ((const gui_key_t *)message)->mods);
        else if (header->type == GUI_EVT_MOUSE && (uint32_t)size >= sizeof(gui_mouse_t))
        {
            const gui_mouse_t *event = (const gui_mouse_t *)message;
            bool pressed = (event->buttons & ~buttons) & (MOUSE_LEFT | MOUSE_RIGHT);
            bool released = (buttons & ~event->buttons) & (MOUSE_LEFT | MOUSE_RIGHT);
            buttons = event->buttons;
            if (pressed)
                popup.press(event->x, event->y);
            else if (released && popup.release)
                popup.release(event->x, event->y);
            else if (!(event->flags & GUI_MOUSE_DRAG))
                popup.move(event->x, event->y);
        }
        else if (header->type == GUI_EVT_LEAVE)
            popup.move(-1, -1);
        else if (header->type == GUI_EVT_CLOSE)
            popup.done = true;
        else if (header->type == GUI_EVT_RESIZE && (uint32_t)size >= sizeof(gui_size_t))
            (void)surface_resize(&popup.surface, (int)((const gui_size_t *)message)->width,
                                 (int)((const gui_size_t *)message)->height, 0, popup.paint);
    }
    surface_close(&popup.surface);
    popup.tick = 0;
}

static void popup_refresh(void)
{
    surface_refresh(&popup.surface, &(rect_t){0, 0, popup.surface.width, popup.surface.height});
}

/* Menus */

static const gui_menu_item_t *menu_items;
static unsigned menu_count;
static int menu_hover;
static int menu_choice;
/* Liquid glass menus (README: Wygląd szkła): the card stands menu_shade pixels inside the popup,
   which leaves room for its shadow. The compositor grows it out of the point it was opened at
   (GUI_REQ_ANCHOR_POINT), as Start grows out of its button. */
#define MENU_SHADE 12
#define MENU_GLASS 205u
static int menu_shade, menu_w, menu_h;
/* The highlight glides from one item to the next on a spring (README: Menu) */
static spring_t menu_light;
static bool menu_lit;
static uint32_t menu_light_at;

static int menu_top(unsigned index)
{
    int y = MENU_PAD;
    for (unsigned i = 0; i < index; ++i)
        y += MENU_ROW + (menu_items[i + 1].flags & MENU_SEPARATOR ? MENU_GAP : 0);
    return y;
}

static bool menu_enabled(int index)
{
    return index >= 0 && index < (int)menu_count && !(menu_items[index].flags & MENU_DISABLED);
}

static int menu_at(int x, int y)
{
    x -= menu_shade, y -= menu_shade;
    if (x < 0 || x >= menu_w)
        return -1;
    for (unsigned i = 0; i < menu_count; ++i)
    {
        int top = menu_top(i);
        if (y >= top && y < top + MENU_ROW)
            return (int)i;
    }
    return -1;
}

/* One item's check mark, label and keys ("Label\tKeys": the keys stand at the right edge) */
static void menu_item_text(unsigned i, int width, int height, bool lit)
{
    int top = menu_top(i);
    bool disabled = menu_items[i].flags & MENU_DISABLED;
    uint32_t color = disabled ? theme->muted : lit ? theme->on_accent : theme->text;
    if (menu_items[i].flags & MENU_CHECKED)
        gfx_text(8, top + 4, "√", color);
    const char *label = menu_items[i].label;
    unsigned split = 0;
    while (label[split] && label[split] != '\t')
        ++split;
    if (!label[split])
    {
        gfx_text_fit(26, top + 4, label, width - 34, color);
        return;
    }
    const char *keys = label + split + 1;
    int keys_width = gfx_text_width(keys);
    gfx_text(width - 12 - keys_width, top + 4, keys, lit || disabled ? color : theme->muted);
    rect_t saved = gfx_get_clip();
    rect_t room = {0, 0, width - 24 - keys_width, height};
    rect_t limit = rect_intersection(&saved, &room);
    gfx_set_clip(&limit);
    gfx_text_count(26, top + 4, label, split, color);
    gfx_set_clip(&saved);
}

static void menu_items_paint(int width, int height)
{
    for (unsigned i = 0; i < menu_count; ++i)
        if (menu_items[i].flags & MENU_SEPARATOR)
            gfx_fill(8, menu_top(i) - MENU_GAP / 2 - 1, width - 16, 1, theme->line);
    int light = spring_value(&menu_light);
    if (menu_lit)
        gfx_soft_round(4, light, width - 8, MENU_ROW, 7, theme->accent, 255);
    for (unsigned i = 0; i < menu_count; ++i)
        menu_item_text(i, width, height, false);
    if (!menu_lit)
        return;
    /* under the highlight the text is light, cut exactly at its edges while it glides */
    rect_t saved = gfx_get_clip();
    rect_t band = {4, light, width - 8, MENU_ROW};
    rect_t limit = rect_intersection(&saved, &band);
    gfx_set_clip(&limit);
    for (unsigned i = 0; i < menu_count; ++i)
    {
        int apart = light - menu_top(i);
        if (apart > -MENU_ROW && apart < MENU_ROW)
            menu_item_text(i, width, height, true);
    }
    gfx_set_clip(&saved);
}

static void menu_paint(void)
{
    if (!menu_shade)
    {
        gfx_fill(0, 0, menu_w, menu_h, theme->field);
        gfx_soft_edge(0, 0, menu_w, menu_h, POPUP_RADIUS, theme->button_edge, 255);
        menu_items_paint(menu_w, menu_h);
        return;
    }
    int target_w, target_h;
    uint32_t *target = gfx_target(&target_w, &target_h);
    rect_t clip = gfx_get_clip();
    int w = menu_w, h = menu_h, radius = POPUP_RADIUS;
    gfx_fill(0, 0, target_w, target_h, PANEL_CLEAR);
    gfx_soft_shadow(MENU_SHADE, MENU_SHADE + 3, w, h, radius, 9, 70u);
    gfx_soft_round(MENU_SHADE, MENU_SHADE, w, h, radius, theme->field, MENU_GLASS);
    gfx_soft_edge(MENU_SHADE, MENU_SHADE, w, h, radius, theme->button_edge, 120);
    gui_lens_add(MENU_SHADE, MENU_SHADE, w, h, radius, theme->field, MENU_GLASS, 0u, 0);
    /* the items, bound at the card's corner and clipped to it */
    gfx_draw_into(target + MENU_SHADE * target_w + MENU_SHADE, target_w, target_h - MENU_SHADE);
    rect_t card = {0, 0, w, h};
    rect_t moved = {clip.x - MENU_SHADE, clip.y - MENU_SHADE, clip.w, clip.h};
    card = rect_intersection(&card, &moved);
    gfx_set_clip(&card);
    menu_items_paint(menu_w, menu_h);
    gfx_draw_into(target, target_w, target_h);
    gfx_set_clip(&clip);
}

static void menu_tick(void)
{
    uint32_t now = app_api->milliseconds();
    bool gliding = menu_lit && spring_step(&menu_light, &motion_theme.press, now - menu_light_at);
    menu_light_at = now;
    if (gliding)
        popup_refresh();
    else
        popup.tick = 0;
}

static void menu_set_hover(int index)
{
    if (index == menu_hover)
        return;
    menu_hover = index;
    if (index < 0)
        menu_lit = false;
    else if (!menu_lit || !motion_enabled())
    {
        /* the first item lit gets the highlight where it is */
        spring_set(&menu_light, menu_top((unsigned)index));
        menu_lit = true;
    }
    else
    {
        spring_to(&menu_light, menu_top((unsigned)index));
        menu_light_at = app_api->milliseconds();
        popup.tick = menu_tick;
    }
    popup_refresh();
}

/* The first letter of a label, folded to small for ASCII */
static char menu_letter(const char *label)
{
    char c = label[0];
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static void menu_move(int x, int y)
{
    int index = menu_at(x, y);
    menu_set_hover(menu_enabled(index) ? index : -1);
}

/* An item is chosen when the button is let go over it, after a press in the menu */
static bool menu_held;

static void menu_press(int x, int y)
{
    int index = menu_at(x, y);
    menu_held = menu_enabled(index);
    /* a click in the clear room around the glass card is a click outside the menu */
    if (!menu_held && (x < menu_shade || y < menu_shade || x >= menu_shade + menu_w || y >= menu_shade + menu_h))
        popup.done = true;
}

static void menu_release(int x, int y)
{
    int index = menu_at(x, y);
    if (menu_held && menu_enabled(index))
    {
        menu_choice = index;
        popup.done = true;
    }
    menu_held = false;
}

int gui_menu_step;

static void menu_key(uint8_t key, uint8_t mods)
{
    if (key == 27)
        popup.done = true;
    else if (key == KEY_LEFT || key == KEY_RIGHT)
    {
        gui_menu_step = key == KEY_LEFT ? -1 : 1;
        popup.done = true;
    }
    else if (key == '\n' && menu_enabled(menu_hover))
    {
        menu_choice = menu_hover;
        popup.done = true;
    }
    else if (key > ' ' && key < 0x7F && !(mods & KEY_MOD_CTRL))
    {
        /* a letter goes to the next item that starts with it; the only one is chosen */
        char wanted = key >= 'A' && key <= 'Z' ? (char)(key - 'A' + 'a') : (char)key;
        int first = -1, matches = 0;
        for (unsigned step = 1; step <= menu_count; ++step)
        {
            int index = (menu_hover + (int)step + (int)menu_count) % (int)menu_count;
            if (menu_enabled(index) && menu_letter(menu_items[index].label) == wanted)
            {
                if (first < 0)
                    first = index;
                ++matches;
            }
        }
        if (first >= 0 && matches == 1)
        {
            menu_choice = first;
            popup.done = true;
        }
        else if (first >= 0)
            menu_set_hover(first);
    }
    else if (key == KEY_UP || key == KEY_DOWN)
    {
        int index = menu_hover;
        for (unsigned tries = 0; tries < menu_count; ++tries)
        {
            index = key == KEY_DOWN ? (index + 1) % (int)menu_count
                                    : (index <= 0 ? (int)menu_count - 1 : index - 1);
            if (menu_enabled(index))
            {
                menu_set_hover(index);
                break;
            }
        }
    }
}

int gui_menu(int x, int y, const gui_menu_item_t *items, unsigned count)
{
    gui_menu_step = 0;
    if (!count || popup.surface.id)
        return -1;
    /* translated labels; "Label\tKeys" keeps its keys */
    static gui_menu_item_t translated[48];
    static char labels[48][96];
    if (count > 48)
        count = 48;
    for (unsigned i = 0; i < count; ++i)
    {
        const char *label = items[i].label ? items[i].label : "";
        unsigned split = 0;
        while (label[split] && label[split] != '\t' && split < 63)
            ++split;
        char part[64];
        for (unsigned j = 0; j < split; ++j)
            part[j] = label[j];
        part[split] = '\0';
        char *end = text_append(labels[i], tr(part));
        if (label[split] == '\t')
            text_copy(end, label + split, (unsigned)(sizeof(labels[i]) - (unsigned)(end - labels[i])));
        translated[i] = items[i];
        translated[i].label = labels[i];
    }
    items = translated;
    menu_items = items;
    menu_count = count;
    menu_hover = -1;
    menu_lit = false;
    menu_choice = -1;
    int width = 140;
    for (unsigned i = 0; i < count; ++i)
    {
        int needed = gfx_text_width(items[i].label) + 44;
        for (const char *c = items[i].label; *c; ++c)
            if (*c == '\t')
                needed += 24 - FONT_WIDTH; /* a gap between the label and its keys */
        if (needed > width)
            width = needed;
    }
    if (width > 360)
        width = 360;
    int height = menu_top(count - 1) + MENU_ROW + MENU_PAD;
    menu_w = width, menu_h = height;
    /* glass unless transparency is reduced: then the solid rounded popup as before */
    menu_shade = ui_glass()->opaque ? 0 : MENU_SHADE;
    popup.paint = menu_paint;
    popup.key = menu_key;
    popup.press = menu_press;
    popup.release = menu_release;
    menu_held = false;
    popup.move = menu_move;
    popup.tick = menu_shade ? menu_tick : 0;
    popup.tick_ms = 16;
    gui_spec_t spec = {.title = "Menu",
                       .width = width + 2 * menu_shade,
                       .height = height + 2 * menu_shade,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | (menu_shade ? WINDOW_GLASS : WINDOW_ROUNDED),
                       .x = x - menu_shade,
                       .y = y - menu_shade,
                       .parent = gui_popup_parent ? gui_popup_parent : gui_main.id};
    if (!popup_open(&spec))
        return -1;
    if (menu_shade)
    {
        /* the point it was opened at: the card's corner as asked for */
        gui_area_t anchor = {.type = GUI_REQ_ANCHOR_POINT, .window = popup.surface.id, .x = menu_shade,
                             .y = menu_shade, .width = 1, .height = 1};
        (void)gui_send(&anchor, sizeof(anchor));
    }
    popup_loop();
    return menu_choice;
}

/* Dialogs */

static const char *dialog_title;
static const char *dialog_text;
static char *dialog_field;
static bool dialog_secret; /* the field shows stars */
static unsigned dialog_capacity;
static const char *dialog_ok;
static const char *dialog_cancel;
static int dialog_hover;
static bool dialog_result;
static int dialog_text_lines;
static uint32_t dialog_deadline;
static char dialog_cancel_label[24];

static int count_lines(const char *text, unsigned fit)
{
    int lines = 0;
    while (*text && lines < DIALOG_LINES)
    {
        unsigned length;
        text = text_wrap(text, fit, &length);
        ++lines;
    }
    return lines;
}

static rect_t dialog_button(int index)
{
    int width = popup.surface.width;
    int y = popup.surface.height - DIALOG_BUTTON_HEIGHT - 12;
    int x = width - 12 - (DIALOG_BUTTON_WIDTH + 8) * (dialog_cancel ? 2 - index : 1) + 8;
    return (rect_t){x, y, DIALOG_BUTTON_WIDTH, DIALOG_BUTTON_HEIGHT};
}

static rect_t dialog_field_area(void)
{
    return (rect_t){16, DIALOG_TITLE + 14 + dialog_text_lines * FONT_HEIGHT + 6,
                    popup.surface.width - 32, 28};
}

static void dialog_paint(void)
{
    int width = popup.surface.width;
    int height = popup.surface.height;
    /* A rounded card: the title in bold at the top, no bar */
    gfx_fill(0, 0, width, height, theme->window);
    gfx_soft_edge(0, 0, width, height, POPUP_RADIUS, theme->button_edge, 255);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text_fit(16, 10, dialog_title, width - 32, theme->text);
    (void)gfx_font(font);
    const char *text = dialog_text;
    unsigned fit = (unsigned)(width - 32);
    for (int line = 0; *text && line < DIALOG_LINES; ++line)
    {
        unsigned length;
        const char *next = text_wrap(text, fit, &length);
        gfx_text_count(16, DIALOG_TITLE + 12 + line * FONT_HEIGHT, text, length, theme->text);
        text = next;
    }
    if (dialog_field)
    {
        rect_t field = dialog_field_area();
        if (dialog_secret)
        {
            char stars[64];
            unsigned count = text_length(dialog_field);
            if (count > sizeof(stars) - 1)
                count = sizeof(stars) - 1;
            for (unsigned i = 0; i < count; ++i)
                stars[i] = '*';
            stars[count] = '\0';
            draw_field(field.x, field.y, field.w, field.h, stars, true);
        }
        else
            draw_field(field.x, field.y, field.w, field.h, dialog_field, true);
    }
    for (int i = 0; i < (dialog_cancel ? 2 : 1); ++i)
    {
        rect_t button = dialog_button(i);
        draw_button_state(button.x, button.y, button.w, button.h, i ? dialog_cancel : dialog_ok,
                          dialog_hover == i, i == 0);
    }
}

static void dialog_finish(bool result)
{
    dialog_result = result;
    popup.done = true;
}

static void dialog_key(uint8_t key, uint8_t mods)
{
    if (key == '\n')
        dialog_finish(true);
    else if (key == 27)
        dialog_finish(false);
    else if (!dialog_field || (mods & (KEY_MOD_CTRL | KEY_MOD_ALT)))
        return;
    else if (key == '\b')
    {
        unsigned length = text_length(dialog_field);
        if (length)
            dialog_field[length - 1] = '\0';
        popup_refresh();
    }
    else if (key >= 32 && key <= 126)
    {
        unsigned length = text_length(dialog_field);
        if (length + 1 < dialog_capacity)
        {
            dialog_field[length] = (char)key;
            dialog_field[length + 1] = '\0';
        }
        popup_refresh();
    }
}

static int dialog_button_at(int x, int y)
{
    for (int i = 0; i < (dialog_cancel ? 2 : 1); ++i)
    {
        rect_t button = dialog_button(i);
        if (rect_contains(&button, x, y))
            return i;
    }
    return -1;
}

static int dialog_pressed = -1;

static void dialog_press(int x, int y)
{
    dialog_pressed = dialog_button_at(x, y);
}

/* A button acts when it is let go over it */
static void dialog_release(int x, int y)
{
    int button = dialog_button_at(x, y);
    if (button >= 0 && button == dialog_pressed)
        dialog_finish(button == 0);
    dialog_pressed = -1;
}

static void dialog_move(int x, int y)
{
    int button = dialog_button_at(x, y);
    if (button != dialog_hover)
    {
        dialog_hover = button;
        popup_refresh();
    }
}

static bool dialog(const char *title, const char *text, char *field, unsigned capacity,
                   const char *ok, const char *cancel)
{
    if (popup.surface.id)
        return false;
    dialog_title = tr(title);
    dialog_text = text ? tr(text) : "";
    dialog_field = field;
    dialog_capacity = capacity;
    dialog_ok = tr(ok);
    dialog_cancel = cancel == dialog_cancel_label ? cancel : tr(cancel);
    dialog_hover = -1;
    dialog_result = false;
    dialog_text_lines = count_lines(dialog_text, DIALOG_WIDTH - 32);
    int height = DIALOG_TITLE + 12 + dialog_text_lines * FONT_HEIGHT + (field ? 40 : 0) + 18 +
                 DIALOG_BUTTON_HEIGHT + 12;
    popup.paint = dialog_paint;
    popup.key = dialog_key;
    popup.press = dialog_press;
    popup.release = dialog_release;
    dialog_pressed = -1;
    popup.move = dialog_move;
    bool centered = gui_main.id != 0;
    gui_spec_t spec = {.title = title,
                       .width = DIALOG_WIDTH,
                       .height = height,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | WINDOW_ROUNDED,
                       .x = centered ? (gui_main.width - DIALOG_WIDTH) / 2 : GUI_PLACE,
                       .y = centered ? (gui_main.height - height) / 2 : GUI_PLACE,
                       .parent = gui_main.id};
    if (!popup_open(&spec))
        return false;
    popup_loop();
    return dialog_result;
}

bool gui_prompt(const char *title, const char *label, char *text, unsigned capacity)
{
    return dialog(title, label, text, capacity, "OK", "Cancel");
}

bool gui_prompt_secret(const char *title, const char *label, char *text, unsigned capacity)
{
    dialog_secret = true;
    bool result = dialog(title, label, text, capacity, "OK", "Cancel");
    dialog_secret = false;
    return result;
}

bool gui_confirm(const char *title, const char *text)
{
    return dialog(title, text, 0, 0, "Yes", "No");
}

/* The No button counts the seconds down. */
static void dialog_countdown(void)
{
    uint32_t now = app_api->milliseconds();
    if ((int32_t)(dialog_deadline - now) <= 0)
    {
        dialog_finish(false);
        return;
    }
    uint32_t left = (dialog_deadline - now + 999u) / 1000u;
    text_append(text_append_number(text_append(text_append(dialog_cancel_label, tr("No")), " ("), left), ")");
    popup_refresh();
}

bool gui_confirm_timed(const char *title, const char *text, unsigned seconds)
{
    if (popup.surface.id)
        return false;
    dialog_deadline = app_api->milliseconds() + seconds * 1000u;
    text_append(text_append_number(text_append(text_append(dialog_cancel_label, tr("No")), " ("), seconds), ")");
    popup.tick = dialog_countdown;
    popup.tick_ms = 250;
    bool result = dialog(title, text, 0, 0, "Yes", dialog_cancel_label);
    popup.tick = 0;
    return result;
}

void gui_alert(const char *title, const char *text)
{
    (void)dialog(title, text, 0, 0, "OK", 0);
}
