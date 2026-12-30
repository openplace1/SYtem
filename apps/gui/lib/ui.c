#include "lib/region.h"
#include "gui_internal.h"
#include "ui.h"

/* The SDK: forms of widgets, their places, drawing, mouse and keyboard. A form belongs to the
   main window (ui_main) or to a dialog, which runs its own small event loop. */

#define DIALOG_TITLE 26
#define SPIN_BUTTON 22
#define TAB_PAD 24
#define CLIP_FILE "/GUI/CLIP.TXT"
#define CLIP_FILE_LIMIT (1024u * 1024u)

ui_form_t ui_main;
static ui_form_t *form = &ui_main; /* the form being built, drawn or worked */
static const gui_handlers_t *program;
static gui_handlers_t glue;
static void (*paste_to)(const char *text, unsigned length);
static int right_canvas = -1; /* a canvas that has the right button held down */

/* Places */

static void place_one(ui_form_t *f, ui_widget_t *w)
{
    int x = w->x < 0 ? f->width + w->x : w->x;
    int y = w->y < 0 ? f->height + w->y : w->y;
    int width = w->w > 0 ? w->w : f->width + w->w - x;
    int height = w->h > 0 ? w->h : f->height + w->h - y;
    w->area = (rect_t){x, y, width > 0 ? width : 0, height > 0 ? height : 0};
    if (w->type == UI_LIST)
    {
        w->scroll.total = w->count;
        w->scroll.visible = (w->area.h - 2) / UI_LIST_ROW;
        scroll_clamp(&w->scroll);
    }
}

static void place_toolbar(ui_form_t *f);
static void glass_zones(ui_form_t *f);

static void place(ui_form_t *f)
{
    for (int i = 0; i < f->count; ++i)
        place_one(f, &f->widgets[i]);
    place_toolbar(f);
    glass_zones(f);
}

void ui_layout(void)
{
    place(form);
    ui_refresh(0);
}

static bool shown(const ui_form_t *f, const ui_widget_t *w)
{
    return !(w->flags & UI_HIDDEN) && (!w->page || w->page == f->page);
}

static bool usable(const ui_form_t *f, const ui_widget_t *w)
{
    return shown(f, w) && !(w->flags & UI_DISABLED);
}

static bool focusable(const ui_form_t *f, const ui_widget_t *w)
{
    if (!usable(f, w) || (w->flags & UI_NO_FOCUS))
        return false;
    switch (w->type)
    {
    case UI_BUTTON:
    case UI_CHECK:
    case UI_FIELD:
    case UI_LIST:
    case UI_DROPDOWN:
    case UI_SLIDER:
    case UI_SPIN:
    case UI_TABS:
    case UI_COLOR:
        return true;
    case UI_RADIO:
        return w->value != 0;
    case UI_CANVAS:
        return (w->flags & UI_FOCUSABLE) != 0;
    default:
        return false;
    }
}

static ui_form_t *owner(const ui_widget_t *w)
{
    if (w && w >= ui_main.widgets && w < ui_main.widgets + ui_main.count)
        return &ui_main;
    return form;
}

static void refresh_area(ui_form_t *f, const rect_t *area)
{
    if (f->surface)
        surface_refresh((gui_surface_t *)f->surface, area);
    else
        gui_refresh_rect(area);
}

void ui_refresh(const ui_widget_t *widget)
{
    ui_form_t *f = owner(widget);
    rect_t all = {0, 0, f->width, f->height};
    refresh_area(f, widget ? &widget->area : &all);
}

static void changed(ui_widget_t *w)
{
    ui_refresh(w);
    if (w->action)
        w->action(w);
}

/* Stretch animations: buttons and tools swell like gel when pressed and spring back past
   their size when let go, and stretch toward the pointer dragged off them like rubber; the
   chosen tab and the light under toolbar tools flow from one place to the next like a drop;
   the knob of a slider widens when it is held and stretches with its speed. */
#define GEL_IN_MS 150u
#define SPRING_MS 480u
#define RUBBER_LIMIT 12
#define FLOW_MS 360u
#define MOTION_MARGIN 16

static struct
{
    ui_form_t *form;
    int index; /* the button or tool held, or springing back; -1 for none */
    uint32_t press_at, release_at; /* release_at is 0 while it is held */
    int gel_from, pull_x, pull_y, pull_from_x, pull_from_y;
} gel = {.index = -1};

static struct
{
    ui_form_t *form;
    int index; /* the tabs, or the tool the light flows to; -1 for none */
    int from_start, from_end;
    uint32_t at;
} tab_flow = {.index = -1}, tool_flow = {.index = -1};

/* Liquid glass button groups (README: Wygląd szkła): when the toggled tool of a group changes,
   the pill of the old one shrinks while the new one grows, melted into one shape */
static struct
{
    ui_form_t *form;
    int from, to; /* -1 for none */
    uint32_t at;
} select_flow = {.from = -1, .to = -1}, last_on = {.from = -1, .to = -1};

static struct
{
    ui_form_t *form;
    int index; /* the slider held or settling; -1 for none */
    uint32_t grab_at, release_at;
    int amount_from, speed, last_x;
} held_knob = {.index = -1};

static int tab_width(ui_widget_t *w, int index);

/* Gliding lists (README: Animacje): the wheel moves a list smoothly by pixels, a step on top
   of one still moving goes further, and at an end the list bounces back like rubber. One
   list glides at a time; first is the row it set, so a change from elsewhere stops it. */
static struct
{
    ui_form_t *form;
    int index; /* -1 for none */
    int first;
    uint32_t at;
    glide_t glide;
} list_glide = {.index = -1};

/* The page of tabs coming in: it slides from the side of the tab and fades in */
#define PAGE_SHIFT 28
static struct
{
    ui_form_t *form; /* 0 for none */
    int direction;   /* 1: from the right, -1: from the left */
    uint32_t at, length;
} page_move;

static uint32_t motion_now(void)
{
    uint32_t now = app_api->milliseconds();
    return now ? now : 1;
}

static void motion_refresh(ui_form_t *f, rect_t area)
{
    area.x -= MOTION_MARGIN;
    area.y -= MOTION_MARGIN;
    area.w += 2 * MOTION_MARGIN;
    area.h += 2 * MOTION_MARGIN;
    refresh_area(f, &area);
}

static bool motion_step(uint32_t now);

static void motion_start(void)
{
    gui_animate(motion_step);
}

static bool list_gliding(const ui_form_t *f, int index)
{
    return list_glide.index >= 0 && list_glide.index == index && list_glide.form == f;
}

static int list_first(const ui_widget_t *w, int pixels)
{
    int last = w->scroll.total - w->scroll.visible;
    int first = pixels > 0 ? pixels / UI_LIST_ROW : 0;
    return first < 0 ? 0 : first > last ? (last > 0 ? last : 0) : first;
}

static bool glide_animate(uint32_t now)
{
    if (list_glide.index < 0)
        return false;
    ui_form_t *f = list_glide.form;
    if (list_glide.index >= f->count || f->widgets[list_glide.index].type != UI_LIST)
    {
        list_glide.index = -1;
        return false;
    }
    ui_widget_t *w = &f->widgets[list_glide.index];
    if (w->scroll.first != list_glide.first)
    {
        /* moved by a key, the scroll bar or the program: it stops where they put it */
        list_glide.index = -1;
        ui_refresh(w);
        return false;
    }
    uint32_t passed = now - list_glide.at;
    list_glide.at = now;
    bool more = glide_step(&list_glide.glide, passed);
    w->scroll.first = list_glide.first = list_first(w, glide_offset(&list_glide.glide));
    ui_refresh(w);
    if (!more)
        list_glide.index = -1;
    return more;
}

/* The wheel over a list: rows at once without animations, else a glide */
static void list_wheel(ui_form_t *f, ui_widget_t *w, int rows)
{
    int index = (int)(w - f->widgets);
    int limit = (w->scroll.total - w->scroll.visible) * UI_LIST_ROW;
    if (!motion_enabled() || limit <= 0)
    {
        if (scroll_by(&w->scroll, rows))
            ui_refresh(w);
        return;
    }
    if (!list_gliding(f, index) || w->scroll.first != list_glide.first)
    {
        if (list_glide.index >= 0 && list_glide.index < list_glide.form->count)
            ui_refresh(&list_glide.form->widgets[list_glide.index]); /* the other list stays where it is */
        list_glide.form = f;
        list_glide.index = index;
        list_glide.glide = (glide_t){0};
        glide_set_limit(&list_glide.glide, limit);
        glide_jump(&list_glide.glide, w->scroll.first * UI_LIST_ROW);
        list_glide.first = w->scroll.first;
    }
    glide_set_limit(&list_glide.glide, limit);
    glide_by(&list_glide.glide, rows * UI_LIST_ROW);
    list_glide.at = motion_now();
    gui_animate(glide_animate);
}

/* How far the page coming in is now, 0 to 256 */
static unsigned page_amount(const ui_form_t *f)
{
    if (page_move.form != f || !page_move.length)
        return 256;
    return motion_ease(motion_now() - page_move.at, page_move.length);
}

static rect_t page_area(const ui_form_t *f, int margin)
{
    rect_t all = {0, 0, 0, 0};
    for (int i = 0; i < f->count; ++i)
    {
        const ui_widget_t *w = &f->widgets[i];
        if (!w->page || w->page != f->page)
            continue;
        all = all.w ? rect_union(&all, &w->area) : w->area;
    }
    all.x -= margin;
    all.w += 2 * margin;
    return all;
}

static bool page_step(uint32_t now)
{
    if (!page_move.form)
        return false;
    rect_t area = page_area(page_move.form, PAGE_SHIFT);
    refresh_area(page_move.form, &area);
    if (now - page_move.at >= page_move.length)
    {
        page_move.form = 0;
        return false;
    }
    return true;
}

static void page_start(ui_form_t *f, int direction)
{
    uint32_t length = motion_ms(motion_theme.page_ms);
    if (!length)
        return;
    page_move.form = f;
    page_move.direction = direction;
    page_move.at = motion_now();
    page_move.length = length;
    gui_animate(page_step);
}

static bool gel_moving(uint32_t now)
{
    return gel.index >= 0 && (gel.release_at ? now - gel.release_at < SPRING_MS : now - gel.press_at < GEL_IN_MS);
}

static bool motion_step(uint32_t now)
{
    bool more = false;
    if (gel.index >= 0 && gel.index < gel.form->count)
    {
        motion_refresh(gel.form, gel.form->widgets[gel.index].area);
        if (gel_moving(now))
            more = true;
        else if (gel.release_at)
            gel.index = -1;
    }
    if (tab_flow.index >= 0 && tab_flow.index < tab_flow.form->count)
    {
        motion_refresh(tab_flow.form, tab_flow.form->widgets[tab_flow.index].area);
        if (now - tab_flow.at < FLOW_MS)
            more = true;
        else
            tab_flow.index = -1;
    }
    if (tool_flow.index >= 0 && tool_flow.index < tool_flow.form->count)
    {
        rect_t area = tool_flow.form->widgets[tool_flow.index].area;
        rect_t from = {tool_flow.from_start, area.y, tool_flow.from_end - tool_flow.from_start, area.h};
        motion_refresh(tool_flow.form, rect_union(&area, &from));
        if (now - tool_flow.at < FLOW_MS)
            more = true;
        else
            tool_flow.index = -1;
    }
    if (select_flow.to >= 0 && select_flow.to < select_flow.form->count && select_flow.from < select_flow.form->count)
    {
        rect_t a = select_flow.form->widgets[select_flow.from].area, b = select_flow.form->widgets[select_flow.to].area;
        motion_refresh(select_flow.form, rect_union(&a, &b));
        if (now - select_flow.at < ui_glass()->morph_ms)
            more = true;
        else
            select_flow.to = -1;
    }
    if (held_knob.index >= 0 && held_knob.index < held_knob.form->count)
    {
        motion_refresh(held_knob.form, held_knob.form->widgets[held_knob.index].area);
        held_knob.speed = held_knob.speed * 3 / 4;
        bool settling = held_knob.release_at ? now - held_knob.release_at < SPRING_MS : now - held_knob.grab_at < GEL_IN_MS;
        if (settling || held_knob.speed)
            more = true;
        else if (held_knob.release_at)
            held_knob.index = -1;
    }
    return more;
}

/* How much the gel of a widget is swollen now, 0 to 256 (a little below 0 when it swings back) */
static int gel_amount(uint32_t now)
{
    if (gel.release_at)
        return gel.gel_from * motion_spring(now - gel.release_at, SPRING_MS) / 256;
    return (int)motion_ease(now - gel.press_at, GEL_IN_MS);
}

/* The place a button or tool is drawn at, liquid glass under touch (README: Wygląd szkła):
   held, it shrinks to press_scale (0.95) around its middle; pulled off by the pointer it
   stretches toward it by 4 x elasticity of the rubber-banded pull (0.15: 60%, 7 pixels at
   most) and narrows a little across; let go, it springs back. */
static rect_t moved_rect(const ui_form_t *f, int index, rect_t a)
{
    if (gel.index != index || gel.form != f || ui_glass()->opaque)
        return a;
    const ui_glass_t *style = ui_glass();
    uint32_t now = motion_now();
    int g = gel_amount(now);
    int px = gel.pull_x, py = gel.pull_y;
    if (gel.release_at)
    {
        int left = motion_spring(now - gel.release_at, SPRING_MS);
        px = gel.pull_from_x * left / 256;
        py = gel.pull_from_y * left / 256;
    }
    int shrink = (int)(256u - (style->press_scale > 256u ? 256u : style->press_scale)) * g / 256;
    int dw = a.w * shrink / 256, dh = a.h * shrink / 256;
    a.x += dw / 2, a.w -= dw;
    a.y += dh / 2, a.h -= dh;
    int sx = px * (int)style->elasticity / 64, sy = py * (int)style->elasticity / 64;
    int ax = sx < 0 ? -sx : sx, ay = sy < 0 ? -sy : sy;
    if (sx < 0)
        a.x += sx;
    a.w += ax;
    if (sy < 0)
        a.y += sy;
    a.h += ay;
    /* across the stretch it gets a little thinner, as the same glass is spread longer */
    a.y += ax / 6, a.h -= ax / 3;
    a.x += ay / 6, a.w -= ay / 3;
    return a;
}

static void gel_press(ui_form_t *f, int index)
{
    gel.form = f;
    gel.index = index;
    gel.press_at = motion_now();
    gel.release_at = 0;
    gel.pull_x = gel.pull_y = 0;
    motion_start();
}

static void gel_pull(ui_form_t *f, int index, int x, int y)
{
    if (gel.index != index || gel.form != f || gel.release_at)
        return;
    rect_t a = f->widgets[index].area;
    int dx = x < a.x ? x - a.x : x >= a.x + a.w ? x - (a.x + a.w) : 0;
    int dy = y < a.y ? y - a.y : y >= a.y + a.h ? y - (a.y + a.h) : 0;
    int px = motion_rubber(dx, RUBBER_LIMIT), py = motion_rubber(dy, RUBBER_LIMIT);
    if (px == gel.pull_x && py == gel.pull_y)
        return;
    gel.pull_x = px;
    gel.pull_y = py;
    motion_refresh(f, a);
}

static void gel_release(ui_form_t *f, int index)
{
    if (gel.index != index || gel.form != f || gel.release_at)
        return;
    uint32_t now = motion_now();
    gel.gel_from = gel_amount(now);
    gel.pull_from_x = gel.pull_x;
    gel.pull_from_y = gel.pull_y;
    gel.release_at = now;
    motion_start();
}

/* Where the tabs put tab i */
static int tab_left(ui_widget_t *w, int index)
{
    int x = w->area.x;
    for (int i = 0; i < index && i < w->count; ++i)
        x += tab_width(w, i) + 2;
    return x;
}

static void tabs_flow(ui_form_t *f, ui_widget_t *w, int from)
{
    if (from < 0 || from >= w->count)
        return;
    tab_flow.form = f;
    tab_flow.index = (int)(w - f->widgets);
    tab_flow.from_start = tab_left(w, from) + 2;
    tab_flow.from_end = tab_left(w, from) + tab_width(w, from) - 2;
    tab_flow.at = motion_now();
    motion_start();
}

/* The light under the pointer flows between tools that stand side by side */
static void tools_flow(ui_form_t *f, int from, int to)
{
    if (from < 0 || to < 0 || from == to)
        return;
    const ui_widget_t *a = &f->widgets[from], *b = &f->widgets[to];
    if (a->type != UI_TOOL || b->type != UI_TOOL || (a->flags & UI_DISABLED) || a->area.y != b->area.y)
        return;
    int gap = a->area.x < b->area.x ? b->area.x - (a->area.x + a->area.w) : a->area.x - (b->area.x + b->area.w);
    if (gap > 40)
        return;
    uint32_t now = motion_now();
    int start = a->area.x, end = a->area.x + a->area.w;
    if (tool_flow.index == from && tool_flow.form == f && now - tool_flow.at < FLOW_MS)
        motion_flow(tool_flow.from_start, tool_flow.from_end, a->area.x, a->area.x + a->area.w, now - tool_flow.at,
                    FLOW_MS, &start, &end);
    tool_flow.form = f;
    tool_flow.index = to;
    tool_flow.from_start = start;
    tool_flow.from_end = end;
    tool_flow.at = now;
    motion_start();
}

/* Building */

void ui_begin(ui_widget_t *widgets, int capacity)
{
    ui_main = (ui_form_t){.widgets = widgets,
                          .capacity = capacity,
                          .focus = -1,
                          .hover = -1,
                          .pressed = -1,
                          .page = 1,
                          .width = gui_width(),
                          .height = gui_height()};
    form = &ui_main;
}

ui_widget_t *ui_add(uint8_t type, int x, int y, int w, int h, const char *text)
{
    static ui_widget_t spare;
    if (form->count >= form->capacity)
    {
        spare = (ui_widget_t){0};
        return &spare;
    }
    ui_widget_t *widget = &form->widgets[form->count++];
    *widget = (ui_widget_t){.type = type,
                            .x = (int16_t)x,
                            .y = (int16_t)y,
                            .w = (int16_t)w,
                            .h = (int16_t)h,
                            .text = text ? text : "",
                            .max = 100,
                            .step = 1};
    widget->scroll.grab = -1;
    place_one(form, widget);
    return widget;
}

ui_widget_t *ui_label(int x, int y, int w, const char *text)
{
    return ui_add(UI_LABEL, x, y, w, FONT_HEIGHT + 4, text);
}

ui_widget_t *ui_button(int x, int y, int w, const char *text, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_BUTTON, x, y, w, UI_ROW, text);
    widget->action = action;
    return widget;
}

ui_widget_t *ui_tool(int x, int y, const ui_icon_t *icon, const char *text, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_TOOL, x, y, icon ? 26 : gfx_text_width(text) + 16, 26, text);
    widget->icon = icon;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_check(int x, int y, int w, const char *text, bool checked, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_CHECK, x, y, w, UI_ROW, text);
    widget->value = checked;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_radio(int x, int y, int w, const char *text, int group, int id, bool chosen,
                      void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_RADIO, x, y, w, UI_ROW, text);
    widget->group = group;
    widget->id = id;
    widget->value = chosen;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_field(int x, int y, int w, char *buffer, unsigned capacity, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_FIELD, x, y, w, UI_ROW, 0);
    widget->buffer = buffer;
    widget->capacity = capacity;
    widget->caret = widget->anchor = (int)text_length(buffer);
    widget->action = action;
    return widget;
}

ui_widget_t *ui_list(int x, int y, int w, int h, const char *const *items, int count,
                     void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_LIST, x, y, w, h, 0);
    widget->items = items;
    widget->count = count;
    widget->value = count > 0 ? 0 : -1;
    widget->action = action;
    place_one(form, widget);
    return widget;
}

ui_widget_t *ui_dropdown(int x, int y, int w, const char *const *items, int count, int chosen,
                         void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_DROPDOWN, x, y, w, UI_ROW, 0);
    widget->items = items;
    widget->count = count;
    widget->value = chosen;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_slider(int x, int y, int w, int min, int max, int value, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_SLIDER, x, y, w, 22, 0);
    widget->min = min;
    widget->max = max;
    widget->value = value;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_spin(int x, int y, int w, int min, int max, int step, int value, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_SPIN, x, y, w, UI_ROW, 0);
    widget->min = min;
    widget->max = max;
    widget->step = step;
    widget->value = value;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_progress(int x, int y, int w, int value)
{
    ui_widget_t *widget = ui_add(UI_PROGRESS, x, y, w, 16, 0);
    widget->value = value;
    return widget;
}

ui_widget_t *ui_tabs(int x, int y, int w, const char *const *items, int count, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_TABS, x, y, w, 28, 0);
    widget->items = items;
    widget->count = count;
    widget->action = action;
    form->page = 1;
    return widget;
}

ui_widget_t *ui_group(int x, int y, int w, int h, const char *title)
{
    return ui_add(UI_GROUP, x, y, w, h, title);
}

ui_widget_t *ui_separator(int x, int y, int w)
{
    return ui_add(UI_SEPARATOR, x, y, w, 9, 0);
}

ui_widget_t *ui_color(int x, int y, int w, uint32_t color, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_COLOR, x, y, w, UI_ROW, 0);
    widget->value = (int)(color & 0xFFFFFFu);
    widget->action = action;
    return widget;
}

ui_widget_t *ui_canvas(int x, int y, int w, int h, void (*paint)(ui_widget_t *),
                       void (*mouse)(ui_widget_t *, int, int, int))
{
    ui_widget_t *widget = ui_add(UI_CANVAS, x, y, w, h, 0);
    widget->paint = paint;
    widget->mouse = mouse;
    return widget;
}

ui_widget_t *ui_scrollbar(int x, int y, int w, int h, scroll_t *target, bool horizontal,
                          void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_SCROLL, x, y, w, h, 0);
    widget->target = target;
    widget->flags = horizontal ? UI_HORIZONTAL : 0;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_menubar(const ui_menu_t *menus, int count, void (*action)(ui_widget_t *))
{
    ui_widget_t *widget = ui_add(UI_MENUBAR, 0, 0, 0, UI_MENUBAR_HEIGHT, 0);
    widget->menus = menus;
    widget->count = count;
    widget->value = -1;
    widget->action = action;
    return widget;
}

ui_widget_t *ui_status(const char *text)
{
    ui_widget_t *widget = ui_add(UI_STATUS, 8, -(UI_STATUS_PILL + 5), -8, UI_STATUS_PILL, text);
    widget->flags |= UI_FLOAT;
    glass_zones(form);
    return widget;
}

ui_widget_t *ui_bar(int x, int y, int w, int h)
{
    ui_widget_t *widget = ui_add(UI_BAR, x, y, w, h, 0);
    widget->flags |= UI_FLOAT;
    glass_zones(form);
    return widget;
}

/* The toolbar of the main window */
#define TOOLBAR_LIMIT 32
static ui_widget_t *toolbar;
static ui_widget_t *top_item; /* or one widget in its place */
static ui_widget_t *toolbar_tools[TOOLBAR_LIMIT];
static int toolbar_count;
static uint32_t toolbar_gaps;
static bool toolbar_in_row;

static int menubar_of(ui_form_t *f);

/* How wide the menu titles make the open title capsule */
static int menus_width(void)
{
    int bar = menubar_of(&ui_main);
    if (bar < 0)
        return 0;
    const ui_widget_t *w = &ui_main.widgets[bar];
    int width = 13;
    for (int i = 0; i < w->count; ++i)
        width += gfx_text_width(w->menus[i].title) + 16;
    return width;
}

static int tab_width(ui_widget_t *w, int index);

static void place_toolbar(ui_form_t *f)
{
    if (f != &ui_main || (!toolbar && !top_item))
        return;
    int width = 4, shown_tools = 0;
    if (toolbar)
    {
        for (int i = 0; i < toolbar_count; ++i)
        {
            if (toolbar_tools[i]->flags & UI_HIDDEN)
                continue;
            width += toolbar_tools[i]->w + ((toolbar_gaps >> i & 1u) && i + 1 < toolbar_count ? 9 : 0);
            ++shown_tools;
        }
        width += 4;
    }
    else
    {
        width = top_item->w > 0 ? top_item->w : 1;
        if (top_item->type == UI_TABS)
        {
            width = -2;
            for (int i = 0; i < top_item->count; ++i)
                width += tab_width(top_item, i) + 2;
        }
        shown_tools = !(top_item->flags & UI_HIDDEN);
    }
    bool full = (gui_flags() & WINDOW_FULL) != 0;
    int half = width / 2 + 8;
    int side = f->width / 2 - half;
    int needed = GUI_CAPSULE_ICON + menus_width() + 12;
    needed = needed > GUI_BUTTONS_WIDTH ? needed : GUI_BUTTONS_WIDTH;
    toolbar_in_row = full && shown_tools && side >= needed;
    int x = toolbar_in_row ? (f->width - width) / 2 : 8;
    int y = toolbar_in_row ? 2 : full ? GUI_TOP_ROW + 2 : 4;
    if (!toolbar)
    {
        top_item->flags |= UI_FLOAT;
        top_item->x = (int16_t)x;
        top_item->y = (int16_t)y;
        top_item->w = (int16_t)width;
        top_item->h = UI_BAR_HEIGHT;
        place_one(f, top_item);
        if (full && gui_window())
            gui_set_center(toolbar_in_row ? half : 0);
        return;
    }
    *toolbar = (ui_widget_t){.type = UI_BAR,
                             .flags = UI_FLOAT | (shown_tools ? 0 : UI_HIDDEN),
                             .x = (int16_t)x,
                             .y = (int16_t)y,
                             .w = (int16_t)width,
                             .h = UI_BAR_HEIGHT,
                             .text = ""};
    place_one(f, toolbar);
    int left = x + 4;
    for (int i = 0; i < toolbar_count; ++i)
    {
        ui_widget_t *tool = toolbar_tools[i];
        tool->flags |= UI_FLOAT;
        if (tool->flags & UI_HIDDEN)
            continue;
        tool->x = (int16_t)left;
        tool->y = (int16_t)(y + 2);
        tool->h = UI_BAR_HEIGHT - 4;
        place_one(f, tool);
        left += tool->w + ((toolbar_gaps >> i & 1u) ? 9 : 0);
    }
    if (full && gui_window())
        gui_set_center(toolbar_in_row ? half : 0);
}

ui_widget_t *ui_toolbar(ui_widget_t *const *tools, int count, uint32_t gaps)
{
    toolbar = ui_add(UI_BAR, 0, 0, 1, UI_BAR_HEIGHT, 0);
    toolbar_count = count < TOOLBAR_LIMIT ? count : TOOLBAR_LIMIT;
    for (int i = 0; i < toolbar_count; ++i)
        toolbar_tools[i] = tools[i];
    toolbar_gaps = gaps;
    place(&ui_main);
    return toolbar;
}

void ui_top_widget(ui_widget_t *widget)
{
    top_item = widget;
    place(&ui_main);
}

int ui_top(void)
{
    bool full = (gui_flags() & WINDOW_FULL) != 0;
    const ui_widget_t *top = toolbar ? toolbar : top_item;
    if (!top || (top->flags & UI_HIDDEN))
        return full ? GUI_TOP_ROW : 0;
    if (toolbar_in_row)
        return GUI_TOP_ROW;
    return top->area.y + top->area.h + 6;
}

int ui_bottom(void)
{
    for (int i = 0; i < ui_main.count; ++i)
    {
        const ui_widget_t *w = &ui_main.widgets[i];
        if (w->type == UI_STATUS && (w->flags & UI_FLOAT) && shown(&ui_main, w))
            return UI_STATUS_HEIGHT;
    }
    return 0;
}

/* The glass parts of the main window, which a change near them draws whole */
static void glass_zones(ui_form_t *f)
{
    if (f != &ui_main)
        return;
    rect_t zones[GUI_GLASS_LIMIT];
    int count = 0;
    for (int i = 0; i < f->count && count < (int)GUI_GLASS_LIMIT; ++i)
    {
        const ui_widget_t *w = &f->widgets[i];
        if ((w->flags & UI_FLOAT) && (w->type == UI_BAR || w->type == UI_STATUS) && shown(f, w) && w->area.w > 0)
            zones[count++] = w->area;
    }
    gui_set_glass(zones, count);
}

/* Changes */

void ui_set_text(ui_widget_t *widget, const char *text)
{
    widget->text = text ? text : "";
    ui_refresh(widget);
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

void ui_set_value(ui_widget_t *widget, int value)
{
    if (widget->type == UI_SLIDER || widget->type == UI_SPIN || widget->type == UI_PROGRESS)
        value = clamp(value, widget->min, widget->max);
    widget->value = value;
    if (widget->type == UI_LIST && value >= 0)
        scroll_reveal(&widget->scroll, value);
    if (widget->type == UI_TABS)
    {
        owner(widget)->page = value + 1;
        ui_refresh(0);
    }
    ui_refresh(widget);
}

void ui_enable(ui_widget_t *widget, bool enabled)
{
    uint32_t flags = enabled ? widget->flags & ~UI_DISABLED : widget->flags | UI_DISABLED;
    if (flags != widget->flags)
    {
        widget->flags = flags;
        ui_refresh(widget);
    }
}

void ui_show(ui_widget_t *widget, bool visible)
{
    uint32_t flags = visible ? widget->flags & ~UI_HIDDEN : widget->flags | UI_HIDDEN;
    if (flags != widget->flags)
    {
        widget->flags = flags;
        ui_form_t *f = owner(widget);
        if (widget->flags & UI_FLOAT)
            place(f);
        ui_refresh(0);
    }
}

/* A number typed into a spin box waits in anchor while caret is 1, and counts when the
   focus leaves, Enter is pressed or the value is stepped. */
static void spin_commit(ui_widget_t *w)
{
    if (w->type != UI_SPIN || !w->caret)
        return;
    w->caret = 0;
    int value = clamp(w->anchor, w->min, w->max);
    if (value != w->value)
    {
        w->value = value;
        changed(w);
    }
    else
        ui_refresh(w);
}

static void set_focus(ui_form_t *f, int index)
{
    if (index == f->focus)
        return;
    int old = f->focus;
    if (old >= 0)
        spin_commit(&f->widgets[old]);
    f->focus = index;
    if (old >= 0)
        refresh_area(f, &f->widgets[old].area);
    if (index >= 0)
        refresh_area(f, &f->widgets[index].area);
}

void ui_focus(ui_widget_t *widget)
{
    ui_form_t *f = owner(widget);
    set_focus(f, widget ? (int)(widget - f->widgets) : -1);
}

bool ui_focused(const ui_widget_t *widget)
{
    ui_form_t *f = owner(widget);
    return f->focus >= 0 && &f->widgets[f->focus] == widget;
}

void ui_radio_choose(int group, int id)
{
    for (int i = 0; i < form->count; ++i)
    {
        ui_widget_t *w = &form->widgets[i];
        if (w->type == UI_RADIO && w->group == group && w->value != (w->id == id))
        {
            w->value = w->id == id;
            ui_refresh(w);
        }
    }
}

int ui_radio_value(int group)
{
    for (int i = 0; i < form->count; ++i)
        if (form->widgets[i].type == UI_RADIO && form->widgets[i].group == group && form->widgets[i].value)
            return form->widgets[i].id;
    return -1;
}

void ui_set_items(ui_widget_t *widget, const char *const *items, int count)
{
    widget->items = items;
    widget->count = count;
    if (widget->value >= count)
        widget->value = count - 1;
    if (widget->type == UI_LIST)
        place_one(owner(widget), widget);
    ui_refresh(widget);
}

/* Drawing */

void ui_draw_icon(int x, int y, const ui_icon_t *icon, bool dimmed)
{
    ui_tool_icons_ready();
    for (int row = 0; row < 16; ++row)
        for (int column = 0; column < 16; ++column)
        {
            char key = icon->pixels[row][column];
            if (key == ' ')
                continue;
            for (unsigned i = 0; i < sizeof(icon->keys) && icon->keys[i]; ++i)
                if (icon->keys[i] == key)
                {
                    uint32_t color = icon->colors[i];
                    if (dimmed)
                    {
                        uint32_t gray = ((color >> 16 & 255u) + (color >> 8 & 255u) + (color & 255u)) / 3u;
                        gray = (gray + 2u * (theme->window & 255u)) / 3u;
                        color = gray << 16 | gray << 8 | gray;
                    }
                    gfx_fill(x + column, y + row, 1, 1, color);
                    break;
                }
        }
}

void ui_draw_sunken(int x, int y, int w, int h)
{
    gfx_fill(x, y, w, h, theme->field);
    gfx_frame(x, y, w, h, theme->button_edge);
}

static void arrow(int x, int y, int direction, uint32_t color)
{
    /* direction: 0 up, 1 down, 2 left, 3 right; a triangle of 4 rows around (x, y). */
    for (int i = 0; i < 4; ++i)
    {
        if (direction == 0)
            gfx_fill(x - i, y - 2 + i, 2 * i + 1, 1, color);
        else if (direction == 1)
            gfx_fill(x - i, y + 1 - i, 2 * i + 1, 1, color);
        else if (direction == 2)
            gfx_fill(x - 2 + i, y - i, 1, 2 * i + 1, color);
        else
            gfx_fill(x + 1 - i, y - i, 1, 2 * i + 1, color);
    }
}

void ui_draw_scroll(const scroll_t *scroll, const rect_t *area, bool horizontal)
{
    if (!horizontal)
    {
        scroll_draw(scroll, area->x, area->y, area->h);
        return;
    }
    int length = area->w;
    gfx_fill(area->x, area->y, length, area->h, theme->panel);
    gfx_fill(area->x, area->y, SCROLLBAR_WIDTH, area->h, theme->line);
    gfx_fill(area->x + length - SCROLLBAR_WIDTH, area->y, SCROLLBAR_WIDTH, area->h, theme->line);
    arrow(area->x + 7, area->y + area->h / 2, 2, theme->muted);
    arrow(area->x + length - 9, area->y + area->h / 2, 3, theme->muted);
    if (scroll->total <= scroll->visible)
        return;
    int track = length - 2 * SCROLLBAR_WIDTH;
    int size = track * scroll->visible / scroll->total;
    size = size < 16 ? 16 : size;
    int left = SCROLLBAR_WIDTH + (track - size) * scroll->first / (scroll->total - scroll->visible);
    gfx_fill(area->x + left + 1, area->y + 3, size - 2, area->h - 6, theme->button_edge);
}

static const char *item_text(ui_widget_t *w, int index)
{
    if (index < 0 || index >= w->count)
        return "";
    if (w->items)
        return w->items[index] ? tr(w->items[index]) : "";
    return w->item ? w->item(w, index) : "";
}

static int tab_width(ui_widget_t *w, int index)
{
    return gfx_text_width(item_text(w, index)) + TAB_PAD;
}

static int menu_title_width(const ui_widget_t *w, int index)
{
    return gfx_text_width(w->menus[index].title) + 16;
}

static int menu_title_at(const ui_widget_t *w, int x)
{
    int left = w->area.x + 4;
    for (int i = 0; i < w->count; ++i)
    {
        int width = menu_title_width(w, i);
        if (x >= left && x < left + width)
            return i;
        left += width;
    }
    return -1;
}

/* Offsets and the caret are in bytes of UTF-8; the room is in pixels. */
static void field_fit(ui_widget_t *w)
{
    int room = w->area.w - 12;
    room = room > 1 ? room : 1;
    int length = (int)text_length(w->buffer);
    if (w->offset > length)
        w->offset = length;
    if (w->offset < 0)
        w->offset = 0;
    if (w->caret < w->offset)
        w->offset = w->caret;
    while (w->offset < w->caret &&
           text_width_count(w->buffer + w->offset, (unsigned)(w->caret - w->offset)) > room)
        w->offset = (int)text_next(w->buffer, (unsigned)w->offset);
}

/* t: 0 all a, 256 all b */
static uint32_t tone(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t red_blue = (((a & 0xFF00FFu) * (256u - t) + (b & 0xFF00FFu) * t) >> 8) & 0xFF00FFu;
    uint32_t green = (((a & 0x00FF00u) * (256u - t) + (b & 0x00FF00u) * t) >> 8) & 0x00FF00u;
    return red_blue | green;
}

#define FIELD_RADIUS 7

/* A rounded box of a field, list or spin box; focused ones have a stronger accent edge */
static void field_box(const rect_t *a, int radius, bool focused)
{
    gfx_soft_round(a->x, a->y, a->w, a->h, radius, theme->field, 255);
    gfx_soft_edge(a->x, a->y, a->w, a->h, radius, focused ? theme->accent : theme->button_edge, 255);
    if (focused)
        gfx_soft_edge(a->x + 1, a->y + 1, a->w - 2, a->h - 2, radius - 1, theme->accent, 110);
}

static void paint_field(ui_widget_t *w, const rect_t *a, bool focused)
{
    uint32_t ink = w->flags & UI_DISABLED ? theme->muted : theme->text;
    if (!(w->flags & UI_BARE))
        field_box(a, FIELD_RADIUS, focused);
    field_fit(w);
    int room = a->w - 12;
    int length = (int)text_length(w->buffer);
    const char *shown = w->buffer + w->offset;
    int shown_count = (int)text_bytes_of_width(shown, (unsigned)(length - w->offset), room > 0 ? room : 0);
    int x = a->x + 6;
    int y = a->y + (a->h - FONT_HEIGHT) / 2;
    int low = w->caret < w->anchor ? w->caret : w->anchor;
    int high = w->caret < w->anchor ? w->anchor : w->caret;
    if (focused && low < high)
    {
        int from = low > w->offset ? low : w->offset;
        int to = high < w->offset + shown_count ? high : w->offset + shown_count;
        if (to > from)
            gfx_fill(x + text_width_count(shown, (unsigned)(from - w->offset)), y,
                     text_width_count(w->buffer + from, (unsigned)(to - from)), FONT_HEIGHT, theme->selection);
    }
    gfx_text_count(x, y, shown, (unsigned)(shown_count > 0 ? shown_count : 0), ink);
    if (focused)
        gfx_fill(x + text_width_count(shown, (unsigned)(w->caret - w->offset)) - 1,
                 a->y + 4, 2, a->h - 8, theme->text);
}

static void paint_widget_text(ui_form_t *f, int index);

/* Widgets show their texts translated (lib/region.h); fields show what was typed */
static void paint_widget(ui_form_t *f, int index)
{
    ui_widget_t *w = &f->widgets[index];
    const char *own = w->text;
    if (w->type != UI_FIELD && own)
        w->text = tr(own);
    paint_widget_text(f, index);
    w->text = own;
}

static void paint_widget_text(ui_form_t *f, int index)
{
    ui_widget_t *w = &f->widgets[index];
    rect_t a = w->area;
    if (!shown(f, w) || !gfx_visible(&a))
        return;
    bool focused = index == f->focus;
    bool ring = focused && f->focus_shown;
    bool hover = index == f->hover;
    bool disabled = (w->flags & UI_DISABLED) != 0;
    uint32_t ink = disabled ? theme->muted : theme->text;
    switch (w->type)
    {
    case UI_LABEL:
    {
        uint32_t color = disabled || (w->flags & UI_MUTED) ? theme->muted : theme->text;
        if (w->flags & UI_WRAP)
        {
            gfx_text_wrap(a.x, a.y, w->text, a.w, FONT_HEIGHT + 2, color);
            break;
        }
        int font = gfx_font(w->flags & UI_BOLD ? GFX_FONT_BOLD : GFX_FONT_SANS);
        int width = gfx_text_width(w->text);
        width = width < a.w ? width : a.w;
        int x = w->flags & UI_ALIGN_RIGHT ? a.x + a.w - width : (w->flags & UI_ALIGN_CENTER ? a.x + (a.w - width) / 2 : a.x);
        int y = a.y + (a.h - FONT_HEIGHT) / 2;
        gfx_text_fit(x, y, w->text, a.w, color);
        (void)gfx_font(font);
        break;
    }
    case UI_BUTTON:
    case UI_DROPDOWN:
    case UI_COLOR:
    {
        /* Buttons are pills; the default one is filled with the accent. Pressed, they swell
           like gel and stretch toward the pointer (moved_rect). */
        if (w->type == UI_BUTTON)
            a = moved_rect(f, index, a);
        bool down = f->pressed == index && hover;
        bool primary = w->type == UI_BUTTON && (w->flags & UI_DEFAULT) && !disabled;
        int radius = w->type == UI_BUTTON ? a.h / 2 : FIELD_RADIUS;
        uint32_t fill;
        if (primary)
            fill = down ? tone(theme->accent, 0, 48) : hover ? tone(theme->accent, 0xFFFFFFu, 28) : theme->accent;
        else
            fill = down ? theme->line : (hover && !disabled ? theme->panel : theme->button);
        /* buttons are liquid glass: a lens tinted with their color, lit along the edge */
        unsigned press = w->type == UI_BUTTON && gel.index == index && gel.form == f ? (unsigned)gel_amount(motion_now()) : 0u;
        bool lensed = w->type == UI_BUTTON && gfx_lens(a.x, a.y, a.w, a.h, radius, fill, primary ? 236u : 205u, GFX_LENS_PRESS(press));
        if (!lensed)
            gfx_soft_round(a.x, a.y, a.w, a.h, radius, fill, 255);
        if (!primary)
            gfx_soft_edge(a.x, a.y, a.w, a.h, radius, focused ? theme->accent : theme->button_edge, lensed && !focused ? 150u : 255u);
        if (ring)
            gfx_soft_edge(a.x + 2, a.y + 2, a.w - 4, a.h - 4, radius - 2, primary ? theme->on_accent : theme->accent, 200);
        if (w->type == UI_BUTTON && gel.index == index && gel.form == f)
        {
            /* the gel catches the light along its top */
            int g = gel_amount(motion_now());
            if (g > 0)
                gfx_soft_round(a.x + 3, a.y + 2, a.w - 6, a.h / 2, a.h / 4, 0xFFFFFFu, (unsigned)g * 70u / 256u);
        }
        if (primary)
            ink = theme->on_accent;
        if (w->type == UI_BUTTON)
        {
            int width = gfx_text_width(w->text);
            width = width < a.w - 12 ? width : a.w - 12;
            gfx_text_fit(a.x + (a.w - width) / 2, a.y + (a.h - FONT_HEIGHT) / 2 + down, w->text, a.w - 12, ink);
        }
        else if (w->type == UI_DROPDOWN)
        {
            gfx_text_fit(a.x + 10, a.y + (a.h - FONT_HEIGHT) / 2, item_text(w, w->value), a.w - 34, ink);
            arrow(a.x + a.w - 14, a.y + a.h / 2, 1, ink);
        }
        else
        {
            gfx_soft_round(a.x + 5, a.y + 5, a.w - 10, a.h - 10, 4, (uint32_t)w->value, 255);
            gfx_soft_edge(a.x + 5, a.y + 5, a.w - 10, a.h - 10, 4, theme->button_edge, 255);
        }
        break;
    }
    case UI_BAR:
        gfx_glass(a.x, a.y, a.w, a.h, a.h <= 40 ? a.h / 2 : 14);
        break;
    case UI_TOOL:
    {
        /* Round tools: lit under the pointer, pressed darker, a toggle that is on in the accent */
        bool on = (w->flags & UI_TOGGLE) && w->value;
        bool down = f->pressed == index && hover;
        rect_t icon_area = a;
        a = moved_rect(f, index, a);
        int radius = (a.w < a.h ? a.w : a.h) / 2;
        uint32_t now = motion_now();
        bool flowing = tool_flow.index == index && tool_flow.form == f && now - tool_flow.at < FLOW_MS && !down && !on;
        if (on && last_on.form == f && last_on.to != index && last_on.to >= 0 && last_on.to < f->count &&
            f->widgets[last_on.to].type == UI_TOOL && (f->widgets[last_on.to].flags & UI_TOGGLE) &&
            !f->widgets[last_on.to].value && f->widgets[last_on.to].area.h == icon_area.h && !ui_glass()->opaque)
        {
            select_flow.form = f, select_flow.from = last_on.to, select_flow.to = index, select_flow.at = now;
            motion_start();
        }
        if (on)
            last_on.form = f, last_on.to = index;
        bool melting = on && select_flow.form == f && select_flow.to == index && now - select_flow.at < ui_glass()->morph_ms;
        if (melting)
        {
            /* the old pill shrinks into the new one as it grows; drawn over both */
            unsigned t = motion_ease(now - select_flow.at, ui_glass()->morph_ms);
            rect_t old = f->widgets[select_flow.from].area;
            int ow = old.w * (int)(256u - t) / 256, oh = old.h * (int)(256u - t) / 256;
            int nw = a.w * (int)(64u + t * 3u / 4u) / 256, nh = a.h * (int)(64u + t * 3u / 4u) / 256;
            rect_t boxes[2] = {{old.x + (old.w - ow) / 2, old.y + (old.h - oh) / 2, ow, oh},
                               {a.x + (a.w - nw) / 2, a.y + (a.h - nh) / 2, nw, nh}};
            int radii[2] = {(ow < oh ? ow : oh) / 2, (nw < nh ? nw : nh) / 2};
            rect_t saved = gfx_get_clip();
            rect_t both = rect_union(&old, &icon_area);
            both = rect_intersection(&both, &saved);
            gfx_set_clip(&both);
            gfx_soft_blob(boxes, radii, ow > 1 && oh > 1 ? 2 : 1, ui_glass()->smoothing, theme->accent, down ? 110u : 76u);
            gfx_set_clip(&saved);
        }
        else if (on)
        {
            if (!gfx_lens(a.x, a.y, a.w, a.h, radius, theme->accent, down ? 110u : 76u, 0))
                gfx_soft_round(a.x, a.y, a.w, a.h, radius, theme->accent, down ? 110 : 76);
        }
        else if (down)
            gfx_soft_round(a.x, a.y, a.w, a.h, radius, theme->text, 48);
        else if (flowing && hover)
        {
            /* the light comes over from the tool beside like a drop */
            int start, end;
            motion_flow(tool_flow.from_start, tool_flow.from_end, a.x, a.x + a.w, now - tool_flow.at, FLOW_MS,
                        &start, &end);
            int squeeze = ((end - start) - a.w) / 8;
            squeeze = squeeze < 0 ? 0 : squeeze > 3 ? 3 : squeeze;
            gfx_soft_round(start, a.y + squeeze, end - start, a.h - 2 * squeeze, (a.h - 2 * squeeze) / 2, theme->text, 22);
        }
        else if (hover && !disabled && !gfx_lens(a.x, a.y, a.w, a.h, radius, theme->text, 22u, 0))
            gfx_soft_round(a.x, a.y, a.w, a.h, radius, theme->text, 22);
        a = icon_area;
        if (w->icon)
            ui_draw_icon(a.x + (a.w - 16) / 2, a.y + (a.h - 16) / 2, w->icon, disabled);
        else
            gfx_text_fit(a.x + 8, a.y + (a.h - FONT_HEIGHT) / 2, w->text, a.w - 8, ink);
        break;
    }
    case UI_CHECK:
    case UI_RADIO:
    {
        draw_check(a.x, a.y + (a.h - 16) / 2, "", w->value != 0, w->type == UI_RADIO);
        gfx_text_fit(a.x + 24, a.y + (a.h - FONT_HEIGHT) / 2, w->text, a.w - 24, ink);
        if (ring)
        {
            int width = 30 + gfx_text_width(w->text);
            gfx_frame(a.x - 4, a.y + 1, (width < a.w ? width : a.w) + 8, a.h - 2, theme->accent);
        }
        break;
    }
    case UI_FIELD:
        paint_field(w, &a, focused);
        break;
    case UI_LIST:
    {
        field_box(&a, 8, focused);
        bool bar = w->scroll.total > w->scroll.visible;
        int inner = a.w - 2 - (bar ? SCROLLBAR_WIDTH : 0);
        /* while it glides, rows move by pixels: shift is how far past the first row it is,
           below 0 while it bounces at the top */
        int shift = list_gliding(f, index) ? glide_offset(&list_glide.glide) - w->scroll.first * UI_LIST_ROW : 0;
        rect_t outer_clip = gfx_get_clip();
        if (shift)
        {
            rect_t inside = {a.x + 1, a.y + 1, inner, a.h - 2};
            rect_t clip = rect_intersection(&outer_clip, &inside);
            gfx_set_clip(&clip);
        }
        for (int row = 0; row < w->scroll.visible + (shift ? 1 : 0); ++row)
        {
            int item = w->scroll.first + row;
            if (item >= w->count)
                break;
            int y = a.y + 1 + row * UI_LIST_ROW - shift;
            uint32_t color = ink;
            if (item == w->value)
            {
                gfx_soft_round(a.x + 3, y, inner - 4, UI_LIST_ROW, 6, focused ? theme->accent : theme->selection, 255);
                color = focused ? theme->on_accent : theme->text;
            }
            rect_t line = {a.x + 1, y, inner, UI_LIST_ROW};
            if (w->draw)
                w->draw(w, item, &line, color);
            else
                gfx_text_fit(a.x + 7, y + (UI_LIST_ROW - FONT_HEIGHT) / 2, item_text(w, item), inner - 12, color);
        }
        if (shift)
            gfx_set_clip(&outer_clip);
        if (bar)
            scroll_draw(&w->scroll, a.x + a.w - 2 - SCROLLBAR_WIDTH, a.y + 4, a.h - 8);
        break;
    }
    case UI_SLIDER:
    {
        int left = a.x + 6;
        int right = a.x + a.w - 6;
        int range = w->max > w->min ? w->max - w->min : 1;
        int position = left + (clamp(w->value, w->min, w->max) - w->min) * (right - left) / range;
        int track = a.y + a.h / 2 - 2;
        gfx_soft_round(left, track, right - left, 4, 2, theme->line, 255);
        gfx_soft_round(left, track, position - left + 2, 4, 2, disabled ? theme->muted : theme->accent, 255);
        int knob = a.h - 8 < 16 ? a.h - 8 : 16;
        /* held, the knob stretches into a wide pill and flattens; moving fast it stretches
           more; let go, it springs back round */
        int kw = knob, kh = knob;
        if (held_knob.index == index && held_knob.form == f)
        {
            uint32_t now = motion_now();
            int held = held_knob.release_at ? held_knob.amount_from * motion_spring(now - held_knob.release_at, SPRING_MS) / 256
                                       : (int)motion_ease(now - held_knob.grab_at, GEL_IN_MS);
            int fast = held_knob.speed / 16 > 8 ? 8 : held_knob.speed / 16;
            kw += held * 10 / 256 + fast;
            kh -= held * 3 / 256 + fast / 3;
        }
        int ky = a.y + (a.h - kh) / 2;
        gfx_soft_shadow(position - kw / 2, ky + 1, kw, kh, kh / 2, 3, 50);
        /* the knob is a drop of glass: the track bends in it */
        bool lensed = gfx_lens(position - kw / 2, ky, kw, kh, kh / 2, theme->button, 90u, 0);
        if (!lensed)
            gfx_soft_round(position - kw / 2, ky, kw, kh, kh / 2, theme->button, 255);
        gfx_soft_edge(position - kw / 2, ky, kw, kh, kh / 2, focused ? theme->accent : theme->button_edge, lensed && !focused ? 170u : 255u);
        if (ring)
            gfx_soft_edge(position - kw / 2 + 1, ky + 1, kw - 2, kh - 2, kh / 2 - 1, theme->accent, 200);
        break;
    }
    case UI_SPIN:
    {
        rect_t box = {a.x, a.y, a.w - 2 * SPIN_BUTTON, a.h};
        field_box(&a, FIELD_RADIUS, focused);
        char number[16];
        char *end = number;
        int shown_value = w->caret ? w->anchor : w->value;
        if (shown_value < 0)
            *end++ = '-';
        text_append_number(end, (uint32_t)(shown_value < 0 ? -shown_value : shown_value));
        gfx_text_fit(box.x + 6, box.y + (box.h - FONT_HEIGHT) / 2, number, box.w - 12, ink);
        if (w->caret && focused)
            gfx_fill(box.x + 6 + gfx_text_width(number), box.y + 5, 1, box.h - 10, ink);
        for (int i = 0; i < 2; ++i)
        {
            int x = a.x + a.w - (2 - i) * SPIN_BUTTON;
            gfx_fill(x, a.y + 6, 1, a.h - 12, theme->line);
            int sign = gfx_text_width(i ? "+" : "-");
            gfx_text(x + (SPIN_BUTTON - sign) / 2, a.y + (a.h - FONT_HEIGHT) / 2, i ? "+" : "-", ink);
        }
        break;
    }
    case UI_PROGRESS:
    {
        int radius = a.h / 2;
        gfx_soft_round(a.x, a.y, a.w, a.h, radius, theme->panel, 255);
        gfx_soft_edge(a.x, a.y, a.w, a.h, radius, theme->line, 255);
        int range = w->max > w->min ? w->max - w->min : 1;
        int filled = (a.w - 4) * (clamp(w->value, w->min, w->max) - w->min) / range;
        if (filled > 0)
        {
            /* a pill cut at the value, so that small values keep a round start */
            rect_t saved = gfx_get_clip();
            rect_t part = {a.x, a.y, filled + 2, a.h};
            part = rect_intersection(&saved, &part);
            gfx_set_clip(&part);
            int length = filled > a.h - 4 ? filled : a.h - 4;
            gfx_soft_round(a.x + 2, a.y + 2, length, a.h - 4, radius - 2, theme->accent, 255);
            gfx_set_clip(&saved);
        }
        if (w->text[0])
        {
            int width = gfx_text_width(w->text);
            gfx_text(a.x + (a.w - width) / 2, a.y + (a.h - FONT_HEIGHT) / 2, w->text, theme->text);
        }
        break;
    }
    case UI_TABS:
    {
        /* A segmented pill: the chosen page is a raised pill inside it */
        int total = -2;
        for (int i = 0; i < w->count; ++i)
            total += tab_width(w, i) + 2;
        total = total < a.w ? total : a.w;
        gfx_soft_round(a.x, a.y, total, a.h, a.h / 2, theme->panel, 255);
        gfx_soft_edge(a.x, a.y, total, a.h, a.h / 2, theme->line, 255);
        int x = a.x;
        for (int i = 0; i < w->count; ++i)
        {
            int width = tab_width(w, i);
            bool chosen = i == w->value;
            if (chosen)
            {
                /* the raised pill flows over from the page before like a drop */
                int start = x + 2, end = x + width - 2, squeeze = 0;
                uint32_t now = motion_now();
                if (tab_flow.index == index && tab_flow.form == f && now - tab_flow.at < FLOW_MS)
                {
                    motion_flow(tab_flow.from_start, tab_flow.from_end, x + 2, x + width - 2, now - tab_flow.at,
                                FLOW_MS, &start, &end);
                    squeeze = ((end - start) - (width - 4)) / 10;
                    squeeze = squeeze < 0 ? 0 : squeeze > 3 ? 3 : squeeze;
                }
                int h = a.h - 4 - 2 * squeeze;
                gfx_soft_shadow(start, a.y + 3 + squeeze, end - start, h, h / 2, 3, 46);
                gfx_soft_round(start, a.y + 2 + squeeze, end - start, h, h / 2, theme->field, 255);
                if (ring)
                    gfx_soft_edge(start, a.y + 2 + squeeze, end - start, h, h / 2, theme->accent, 255);
            }
            int font = gfx_font(chosen ? GFX_FONT_BOLD : GFX_FONT_SANS);
            int text_width = gfx_text_width(item_text(w, i));
            gfx_text(x + (width - text_width) / 2, a.y + (a.h - FONT_HEIGHT) / 2, item_text(w, i),
                     chosen ? theme->text : theme->muted);
            (void)gfx_font(font);
            x += width + 2;
        }
        break;
    }
    case UI_GROUP:
    {
        gfx_soft_edge(a.x, a.y + 8, a.w, a.h - 8, 10, theme->line, 255);
        int width = gfx_text_width(w->text);
        gfx_fill(a.x + 8, a.y, width + 8, FONT_HEIGHT, theme->window);
        gfx_text(a.x + 12, a.y, w->text, theme->text);
        break;
    }
    case UI_SEPARATOR:
        gfx_fill(a.x, a.y + a.h / 2, a.w, 1, theme->line);
        break;
    case UI_CANVAS:
        if (w->paint)
        {
            rect_t saved = gfx_get_clip();
            rect_t inside = rect_intersection(&saved, &a);
            gfx_set_clip(&inside);
            w->paint(w);
            gfx_set_clip(&saved);
        }
        break;
    case UI_MENUBAR: /* the compositor shows the menus in the title capsule */
        break;
    case UI_STATUS:
    {
        /* A glass pill floating at the bottom; with nothing to say it is not there */
        if ((w->flags & UI_FLOAT) && !w->text[0] && !w->count)
            break;
        if (w->flags & UI_FLOAT)
            gfx_glass(a.x, a.y, a.w, a.h, a.h / 2);
        else
        {
            gfx_fill(a.x, a.y, a.w, a.h, theme->panel);
            gfx_fill(a.x, a.y, a.w, 1, theme->line);
        }
        int y = a.y + (a.h - FONT_HEIGHT) / 2;
        int right = a.x + a.w - 6;
        for (int i = w->count - 1; i >= 0; --i)
        {
            const char *text = item_text(w, i);
            int width = gfx_text_width(text) + 18;
            right -= width;
            gfx_fill(right, a.y + 6, 1, a.h - 12, theme->line);
            gfx_text(right + 9, y, text, theme->muted);
        }
        gfx_text_fit(a.x + 12, y, w->text, right - a.x - 20, theme->text);
        break;
    }
    case UI_SCROLL:
        if (w->target)
            ui_draw_scroll(w->target, &a, (w->flags & UI_HORIZONTAL) != 0);
        break;
    default:
        break;
    }
}

static void paint_form(ui_form_t *f)
{
    if (f->width != (f->surface ? ((gui_surface_t *)f->surface)->width : gui_width()) ||
        f->height != (f->surface ? ((gui_surface_t *)f->surface)->height : gui_height()))
    {
        f->width = f->surface ? ((gui_surface_t *)f->surface)->width : gui_width();
        f->height = f->surface ? ((gui_surface_t *)f->surface)->height : gui_height();
        place(f);
    }
    /* the page of tabs coming in is drawn moved to its side, then faded towards the window */
    unsigned amount = page_amount(f);
    int slide = amount < 256 ? page_move.direction * PAGE_SHIFT * (256 - (int)amount) / 256 : 0;
    /* What floats comes last: first the glass, then what stands on it */
    for (int layer = 0; layer < 3; ++layer)
        for (int i = 0; i < f->count; ++i)
        {
            ui_widget_t *w = &f->widgets[i];
            int at = !(w->flags & UI_FLOAT) ? 0 : (w->type == UI_BAR || w->type == UI_STATUS) ? 1 : 2;
            if (at != layer)
                continue;
            bool moved = slide && w->page && w->page == f->page;
            if (moved)
                w->area.x += slide;
            paint_widget(f, i);
            if (moved)
                w->area.x -= slide;
        }
    if (amount < 256)
    {
        rect_t area = page_area(f, 0);
        gfx_blend(area.x, area.y, area.w, area.h, theme->window, (256 - amount) * 200 / 256);
    }
}

/* Mouse */

/* Floating glass keeps the pointer from what is under it */
static bool takes_mouse(const ui_widget_t *w)
{
    return w->type != UI_LABEL && w->type != UI_GROUP && w->type != UI_SEPARATOR && w->type != UI_PROGRESS &&
           (w->type != UI_STATUS || (w->flags & UI_FLOAT));
}

static int widget_on(ui_form_t *f, int x, int y, bool floating)
{
    for (int i = f->count - 1; i >= 0; --i)
    {
        ui_widget_t *w = &f->widgets[i];
        if (((w->flags & UI_FLOAT) != 0) == floating && shown(f, w) && takes_mouse(w) &&
            rect_contains(&w->area, x, y))
            return i;
    }
    return -1;
}

static int widget_at(ui_form_t *f, int x, int y)
{
    int index = widget_on(f, x, y, true);
    return index >= 0 ? index : widget_on(f, x, y, false);
}

/* Glass that only floats, which lights nothing and lets the wheel through */
static bool glass_only(const ui_widget_t *w)
{
    return w->type == UI_BAR || w->type == UI_STATUS;
}

static void set_hover(ui_form_t *f, int index)
{
    if (index == f->hover)
    {
        if (index >= 0 && f->widgets[index].type == UI_MENUBAR)
            refresh_area(f, &f->widgets[index].area);
        return;
    }
    int old = f->hover;
    f->hover = index;
    if (f->pressed < 0)
        tools_flow(f, old, index);
    if (old >= 0 && !glass_only(&f->widgets[old]))
        refresh_area(f, &f->widgets[old].area);
    if (index >= 0 && !glass_only(&f->widgets[index]))
        refresh_area(f, &f->widgets[index].area);
}

static void list_choose(ui_widget_t *w, int item, bool activated)
{
    if (item < 0 || item >= w->count)
        return;
    bool moved = item != w->value;
    w->value = item;
    scroll_reveal(&w->scroll, item);
    ui_refresh(w);
    w->id = activated;
    if ((moved || activated) && w->action)
        w->action(w);
}

static void dropdown_open(ui_widget_t *w)
{
    gui_menu_item_t items[32];
    int count = w->count < 32 ? w->count : 32;
    for (int i = 0; i < count; ++i)
        items[i] = (gui_menu_item_t){item_text(w, i), i == w->value ? MENU_CHECKED : 0};
    int choice = gui_menu(w->area.x, w->area.y + w->area.h, items, (unsigned)count);
    if (choice >= 0 && choice != w->value)
    {
        w->value = choice;
        changed(w);
    }
}

/* Keys open a menu through the compositor, which opens the title capsule first and then
   says where the items go (menubar_run). */
static void menubar_open(ui_form_t *f, ui_widget_t *w, int title)
{
    (void)f;
    if (title >= 0 && title < w->count)
        gui_menu_ask(title);
}

/* The compositor shows the title open while its items are; Left and Right go on to the next
   menu. The action hears the menu in value, the item in id. */
static void menubar_run(ui_widget_t *w, int title, int x, int y)
{
    if (title < 0 || title >= w->count)
        return;
    w->value = title;
    gui_menu_opened(title);
    const ui_menu_t *menu = &w->menus[title];
    int choice = gui_menu(x, y, menu->items, menu->count);
    w->value = -1;
    if (choice < 0 && gui_menu_step)
        gui_menu_ask((title + gui_menu_step + w->count) % w->count);
    gui_menu_opened(-1);
    if (choice < 0)
        return;
    w->value = title;
    w->id = choice;
    if (w->action)
        w->action(w);
    w->value = -1;
}

static void slider_set(ui_widget_t *w, int x)
{
    int left = w->area.x + 6;
    int span = w->area.w - 12 > 1 ? w->area.w - 12 : 1;
    int range = w->max - w->min;
    int value = w->min + ((x - left) * range + span / 2) / span;
    value = clamp(value, w->min, w->max);
    if (value != w->value)
    {
        w->value = value;
        changed(w);
    }
}

static void step_value(ui_widget_t *w, int steps)
{
    spin_commit(w);
    int value = clamp(w->value + steps * w->step, w->min, w->max);
    if (value != w->value)
    {
        w->value = value;
        changed(w);
    }
}

static void choose_tab(ui_form_t *f, ui_widget_t *w, int index)
{
    if (index < 0 || index >= w->count || index == w->value)
        return;
    tabs_flow(f, w, w->value);
    page_start(f, index > w->value ? 1 : -1);
    w->value = index;
    f->page = index + 1;
    if (f->focus >= 0 && !shown(f, &f->widgets[f->focus]))
        f->focus = (int)(w - f->widgets);
    rect_t all = {0, 0, f->width, f->height};
    refresh_area(f, &all);
    if (w->action)
        w->action(w);
}

static void open_color(ui_widget_t *w)
{
    uint32_t color = (uint32_t)w->value;
    if (ui_pick_color("Color", &color) && color != (uint32_t)w->value)
    {
        w->value = (int)color;
        changed(w);
    }
}

static int field_index_at(ui_widget_t *w, int x)
{
    int length = (int)text_length(w->buffer);
    int index = w->offset + (int)text_bytes_near(w->buffer + w->offset, (unsigned)(length - w->offset),
                                                 x - w->area.x - 6);
    return clamp(index, 0, length);
}

static bool scroll_at(ui_widget_t *w, scroll_t *scroll, int x, int y, bool horizontal)
{
    bool moved = horizontal ? scroll_press(scroll, x - w->area.x, w->area.w)
                            : scroll_press(scroll, y - w->area.y, w->area.h);
    return moved;
}

/* The part of a spin (-1 for -, 1 for +, 0 the number) or the tab (-1 none) at x */
static int pressed_part;

static int spin_part(const ui_widget_t *w, int x)
{
    int lx = x - w->area.x;
    return lx >= w->area.w - SPIN_BUTTON ? 1 : lx >= w->area.w - 2 * SPIN_BUTTON ? -1 : 0;
}

static int tab_at(ui_widget_t *w, int x)
{
    int left = w->area.x;
    for (int i = 0; i < w->count; ++i)
    {
        int width = tab_width(w, i);
        if (x >= left && x < left + width)
            return i;
        left += width + 2;
    }
    return -1;
}

static void form_press(ui_form_t *f, int x, int y, bool twice)
{
    f->pointer_x = x;
    f->pointer_y = y;
    f->focus_shown = false;
    int index = widget_at(f, x, y);
    if (index < 0)
    {
        if (f == &ui_main && program && program->press)
            program->press(x, y, twice);
        return;
    }
    ui_widget_t *w = &f->widgets[index];
    if (w->flags & UI_DISABLED)
        return;
    if (focusable(f, w) || w->type == UI_RADIO)
        set_focus(f, index);
    int lx = x - w->area.x;
    int ly = y - w->area.y;
    switch (w->type)
    {
    case UI_BUTTON:
    case UI_TOOL:
    case UI_CHECK:
    case UI_RADIO:
    case UI_COLOR:
        f->pressed = index;
        f->hover = index;
        if (w->type == UI_BUTTON || w->type == UI_TOOL)
            gel_press(f, index);
        refresh_area(f, &w->area);
        break;
    case UI_FIELD:
        if (twice)
        {
            w->anchor = 0;
            w->caret = (int)text_length(w->buffer);
        }
        else
        {
            w->caret = field_index_at(w, x);
            if (!(gui_mods() & KEY_MOD_SHIFT))
                w->anchor = w->caret;
        }
        f->pressed = index;
        ui_refresh(w);
        break;
    case UI_LIST:
        if (w->scroll.total > w->scroll.visible && lx >= w->area.w - 1 - SCROLLBAR_WIDTH)
        {
            if (scroll_press(&w->scroll, ly - 1, w->area.h - 2))
                ui_refresh(w);
            f->pressed = index;
            break;
        }
        f->pressed = index;
        list_choose(w, w->scroll.first + (ly - 1) / UI_LIST_ROW, twice);
        break;
    case UI_DROPDOWN:
        dropdown_open(w);
        break;
    case UI_SLIDER:
        f->pressed = index;
        held_knob.form = f;
        held_knob.index = index;
        held_knob.grab_at = motion_now();
        held_knob.release_at = 0;
        held_knob.speed = 0;
        held_knob.last_x = x;
        motion_start();
        slider_set(w, x);
        break;
    /* the - and + of a spin and the tabs act when they are let go over the same part */
    case UI_SPIN:
        f->pressed = index;
        pressed_part = spin_part(w, x);
        break;
    case UI_TABS:
        f->pressed = index;
        pressed_part = tab_at(w, x);
        break;
    case UI_CANVAS:
        f->pressed = index;
        if (w->mouse)
            w->mouse(w, twice ? UI_MOUSE_DOUBLE : UI_MOUSE_PRESS, lx, ly);
        break;
    case UI_MENUBAR:
        menubar_open(f, w, menu_title_at(w, x));
        break;
    case UI_SCROLL:
        f->pressed = index;
        if (w->target && scroll_at(w, w->target, x, y, (w->flags & UI_HORIZONTAL) != 0))
            changed(w);
        break;
    default:
        break;
    }
}

static void form_drag(ui_form_t *f, int x, int y)
{
    f->pointer_x = x;
    f->pointer_y = y;
    if (f->pressed < 0)
    {
        if (f == &ui_main && program && program->drag)
            program->drag(x, y);
        return;
    }
    ui_widget_t *w = &f->widgets[f->pressed];
    switch (w->type)
    {
    case UI_BUTTON:
    case UI_TOOL:
    case UI_CHECK:
    case UI_RADIO:
    case UI_COLOR:
        set_hover(f, rect_contains(&w->area, x, y) ? f->pressed : -1);
        if (w->type == UI_BUTTON || w->type == UI_TOOL)
            gel_pull(f, f->pressed, x, y);
        break;
    case UI_FIELD:
    {
        int caret = field_index_at(w, x);
        if (caret != w->caret)
        {
            w->caret = caret;
            ui_refresh(w);
        }
        break;
    }
    case UI_LIST:
        if (w->scroll.grab >= 0)
        {
            if (scroll_drag(&w->scroll, y - w->area.y - 1, w->area.h - 2))
                ui_refresh(w);
        }
        else
            list_choose(w, clamp(w->scroll.first + (y - w->area.y - 1) / UI_LIST_ROW, 0, w->count - 1), false);
        break;
    case UI_SLIDER:
        if (held_knob.index == f->pressed && held_knob.form == f)
        {
            int moved = x - held_knob.last_x;
            held_knob.speed = (held_knob.speed + (moved < 0 ? -moved : moved) * 16) / 2;
            held_knob.last_x = x;
            motion_start();
        }
        slider_set(w, x);
        break;
    case UI_CANVAS:
        if (w->mouse)
            w->mouse(w, UI_MOUSE_DRAG, x - w->area.x, y - w->area.y);
        break;
    case UI_SCROLL:
        if (w->target && w->target->grab >= 0)
        {
            bool horizontal = (w->flags & UI_HORIZONTAL) != 0;
            if (horizontal ? scroll_drag(w->target, x - w->area.x, w->area.w)
                           : scroll_drag(w->target, y - w->area.y, w->area.h))
                changed(w);
        }
        break;
    default:
        break;
    }
}

static void hover_at(ui_form_t *f, int x, int y)
{
    f->pointer_x = x;
    f->pointer_y = y;
    int index = widget_at(f, x, y);
    set_hover(f, index >= 0 && !(f->widgets[index].flags & UI_DISABLED) ? index : -1);
}

static void form_release(ui_form_t *f, int x, int y)
{
    int index = f->pressed;
    f->pressed = -1;
    /* A release can be the first event after a menu, which took the pointer meanwhile. */
    hover_at(f, x, y);
    if (index < 0)
    {
        if (f == &ui_main && program && program->release)
            program->release(x, y);
        return;
    }
    ui_widget_t *w = &f->widgets[index];
    bool inside = rect_contains(&w->area, x, y);
    refresh_area(f, &w->area);
    gel_release(f, index);
    if (held_knob.index == index && held_knob.form == f && !held_knob.release_at)
    {
        uint32_t now = motion_now();
        held_knob.amount_from = (int)motion_ease(now - held_knob.grab_at, GEL_IN_MS);
        held_knob.release_at = now;
        motion_start();
    }
    switch (w->type)
    {
    case UI_BUTTON:
    case UI_TOOL:
        if (inside && w->action)
            w->action(w);
        break;
    case UI_CHECK:
        if (inside)
        {
            w->value = !w->value;
            changed(w);
        }
        break;
    case UI_RADIO:
        if (inside && !w->value)
        {
            ui_form_t *saved = form;
            form = f;
            ui_radio_choose(w->group, w->id);
            form = saved;
            set_focus(f, index);
            if (w->action)
                w->action(w);
        }
        break;
    case UI_COLOR:
        if (inside)
            open_color(w);
        break;
    case UI_SPIN:
        if (inside && pressed_part && spin_part(w, x) == pressed_part)
            step_value(w, pressed_part);
        break;
    case UI_TABS:
        if (inside && pressed_part >= 0 && tab_at(w, x) == pressed_part)
            choose_tab(f, w, pressed_part);
        break;
    case UI_LIST:
        w->scroll.grab = -1;
        break;
    case UI_SCROLL:
        if (w->target)
            w->target->grab = -1;
        break;
    case UI_CANVAS:
        if (w->mouse)
            w->mouse(w, UI_MOUSE_RELEASE, x - w->area.x, y - w->area.y);
        break;
    default:
        break;
    }
}

static void form_move(ui_form_t *f, int x, int y)
{
    f->pointer_x = x;
    f->pointer_y = y;
    if (right_canvas >= 0 && f == &ui_main)
    {
        ui_widget_t *w = &f->widgets[right_canvas];
        bool held = (gui_buttons() & MOUSE_RIGHT) != 0;
        if (!held)
            right_canvas = -1;
        if (w->mouse)
            w->mouse(w, held ? UI_MOUSE_RIGHT_DRAG : UI_MOUSE_RIGHT_UP, x - w->area.x, y - w->area.y);
        return;
    }
    int index = widget_at(f, x, y);
    if (index >= 0 && (f->widgets[index].flags & UI_DISABLED))
        index = -1;
    set_hover(f, index);
    if (index >= 0 && f->widgets[index].type == UI_CANVAS && f->widgets[index].mouse)
        f->widgets[index].mouse(&f->widgets[index], UI_MOUSE_MOVE, x - f->widgets[index].area.x,
                                y - f->widgets[index].area.y);
    else if (index < 0 && f == &ui_main && program && program->move)
        program->move(x, y);
}

static void form_leave(ui_form_t *f)
{
    if (f->hover >= 0 && f->widgets[f->hover].type == UI_CANVAS && f->widgets[f->hover].mouse)
        f->widgets[f->hover].mouse(&f->widgets[f->hover], UI_MOUSE_LEAVE, -1, -1);
    set_hover(f, -1);
    if (f == &ui_main && program && program->leave)
        program->leave();
}

static void form_wheel(ui_form_t *f, int steps)
{
    int index = widget_at(f, f->pointer_x, f->pointer_y);
    if (index >= 0 && glass_only(&f->widgets[index]))
        index = widget_on(f, f->pointer_x, f->pointer_y, false);
    ui_widget_t *w = index >= 0 ? &f->widgets[index] : 0;
    if (w && w->type == UI_LIST)
        list_wheel(f, w, steps * 3);
    else if (w && w->type == UI_CANVAS && w->mouse)
        w->mouse(w, UI_MOUSE_WHEEL, steps, 0);
    else if (w && (w->type == UI_SLIDER || w->type == UI_SPIN) && !(w->flags & UI_DISABLED))
        step_value(w, -steps);
    else if (w && w->type == UI_SCROLL && w->target)
    {
        if (scroll_by(w->target, steps * 3))
            changed(w);
    }
    else if (f == &ui_main && program && program->wheel)
        program->wheel(steps);
}

/* Fields */

static void field_paste(const char *text, unsigned length);

static int field_low(const ui_widget_t *w)
{
    return w->caret < w->anchor ? w->caret : w->anchor;
}

static int field_high(const ui_widget_t *w)
{
    return w->caret < w->anchor ? w->anchor : w->caret;
}

static void field_cut(ui_widget_t *w)
{
    int low = field_low(w);
    int high = field_high(w);
    if (low == high)
        return;
    int length = (int)text_length(w->buffer);
    for (int i = high; i <= length; ++i)
        w->buffer[low + i - high] = w->buffer[i];
    w->caret = w->anchor = low;
}

/* Puts text in place of the selection, as much as fits; field with UI_NUMBER take digits. */
static void field_insert(ui_widget_t *w, const char *text, unsigned count)
{
    field_cut(w);
    int length = (int)text_length(w->buffer);
    for (unsigned i = 0; i < count && text[i];)
    {
        text_char_t c;
        unsigned size = text_char(text + i, count - i, &c);
        uint8_t first = (uint8_t)text[i];
        bool wanted = first >= 32 && first != 127 &&
                      (!(w->flags & UI_NUMBER) || (first >= '0' && first <= '9'));
        if (wanted && (unsigned)length + size >= w->capacity)
            break;
        if (wanted)
        {
            for (int j = length; j >= w->caret; --j)
                w->buffer[j + (int)size] = w->buffer[j];
            for (unsigned k = 0; k < size; ++k)
                w->buffer[w->caret++] = text[i + k];
            length += (int)size;
        }
        i += size;
    }
    w->anchor = w->caret;
}

static void field_copy(ui_widget_t *w)
{
    int low = field_low(w);
    int high = field_high(w);
    if (low < high)
        ui_copy(w->buffer + low, (unsigned)(high - low));
}

static bool field_key(ui_widget_t *w, uint8_t key, uint8_t mods)
{
    int length = (int)text_length(w->buffer);
    bool shift = (mods & KEY_MOD_SHIFT) != 0;
    bool edited = false;
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'a')
        {
            w->anchor = 0;
            w->caret = length;
        }
        else if (key == 'c')
            field_copy(w);
        else if (key == 'x')
        {
            field_copy(w);
            field_cut(w);
            edited = true;
        }
        else if (key == 'v')
            ui_paste(field_paste);
        else
            return false;
    }
    else if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_HOME || key == KEY_END)
    {
        int low = field_low(w);
        int high = field_high(w);
        if (key == KEY_LEFT)
            w->caret = !shift && low < high ? low
                                            : (int)text_previous(w->buffer, (unsigned)w->caret);
        else if (key == KEY_RIGHT)
            w->caret = !shift && low < high ? high : (int)text_next(w->buffer, (unsigned)w->caret);
        else
            w->caret = key == KEY_HOME ? 0 : length;
        if (!shift)
            w->anchor = w->caret;
    }
    else if (key == '\b' || key == KEY_DELETE)
    {
        if (field_low(w) == field_high(w))
        {
            if (key == '\b' && w->caret > 0)
                w->anchor = (int)text_previous(w->buffer, (unsigned)w->caret);
            else if (key == KEY_DELETE && w->caret < length)
                w->anchor = (int)text_next(w->buffer, (unsigned)w->caret);
        }
        edited = field_low(w) != field_high(w);
        field_cut(w);
    }
    else if (key >= 32 && key <= 126 && !(mods & KEY_MOD_ALT))
    {
        char c = (char)key;
        field_insert(w, &c, 1);
        edited = true;
    }
    else
        return false;
    ui_refresh(w);
    if (edited && w->action)
        w->action(w);
    return true;
}

static ui_widget_t *paste_field;

static void field_paste(const char *text, unsigned length)
{
    ui_widget_t *w = paste_field;
    if (!w || w->type != UI_FIELD)
        return;
    field_insert(w, text, length);
    ui_refresh(w);
    if (w->action)
        w->action(w);
}

static void field_menu(ui_widget_t *w, int x, int y)
{
    bool chosen = field_low(w) < field_high(w);
    gui_menu_item_t items[] = {{"Cut", chosen ? 0 : MENU_DISABLED},
                               {"Copy", chosen ? 0 : MENU_DISABLED},
                               {"Paste", 0},
                               {"Select all", MENU_SEPARATOR}};
    switch (gui_menu(x, y, items, 4))
    {
    case 0:
        field_copy(w);
        field_cut(w);
        ui_refresh(w);
        if (w->action)
            w->action(w);
        break;
    case 1:
        field_copy(w);
        break;
    case 2:
        paste_field = w;
        ui_paste(field_paste);
        break;
    case 3:
        w->anchor = 0;
        w->caret = (int)text_length(w->buffer);
        ui_refresh(w);
        break;
    default:
        break;
    }
}

/* Keyboard */

static void move_focus(ui_form_t *f, int direction)
{
    if (!f->count)
        return;
    int start = f->focus >= 0 ? f->focus : (direction > 0 ? -1 : f->count);
    for (int step = 1; step <= f->count; ++step)
    {
        int index = ((start + direction * step) % f->count + f->count) % f->count;
        if (focusable(f, &f->widgets[index]))
        {
            f->focus_shown = true;
            set_focus(f, index);
            refresh_area(f, &f->widgets[index].area);
            return;
        }
    }
}

static int find_flag(ui_form_t *f, uint16_t flag)
{
    for (int i = 0; i < f->count; ++i)
        if (usable(f, &f->widgets[i]) && f->widgets[i].type == UI_BUTTON && (f->widgets[i].flags & flag))
            return i;
    return -1;
}

static void press_button(ui_form_t *f, int index)
{
    ui_widget_t *w = &f->widgets[index];
    refresh_area(f, &w->area);
    if (w->action)
        w->action(w);
}

static bool radio_step(ui_form_t *f, ui_widget_t *w, int direction)
{
    int index = (int)(w - f->widgets);
    for (int i = index + direction; i >= 0 && i < f->count; i += direction)
    {
        ui_widget_t *other = &f->widgets[i];
        if (other->type == UI_RADIO && other->group == w->group && usable(f, other))
        {
            ui_form_t *saved = form;
            form = f;
            ui_radio_choose(other->group, other->id);
            form = saved;
            set_focus(f, i);
            if (other->action)
                other->action(other);
            return true;
        }
    }
    return true;
}

static bool widget_key(ui_form_t *f, ui_widget_t *w, uint8_t key, uint8_t mods)
{
    bool plain = !(mods & (KEY_MOD_CTRL | KEY_MOD_ALT));
    int page = w->type == UI_LIST && w->scroll.visible > 1 ? w->scroll.visible - 1 : 10;
    switch (w->type)
    {
    case UI_BUTTON:
        if (plain && (key == ' ' || key == '\n'))
        {
            press_button(f, (int)(w - f->widgets));
            return true;
        }
        return false;
    case UI_CHECK:
        if (plain && key == ' ')
        {
            w->value = !w->value;
            changed(w);
            return true;
        }
        return false;
    case UI_RADIO:
        if (plain && (key == KEY_UP || key == KEY_LEFT))
            return radio_step(f, w, -1);
        if (plain && (key == KEY_DOWN || key == KEY_RIGHT))
            return radio_step(f, w, 1);
        return false;
    case UI_FIELD:
        paste_field = w;
        return field_key(w, key, mods);
    case UI_LIST:
        if (!plain || !w->count)
            return false;
        if (key == KEY_UP)
            list_choose(w, w->value > 0 ? w->value - 1 : 0, false);
        else if (key == KEY_DOWN)
            list_choose(w, w->value + 1 < w->count ? w->value + 1 : w->count - 1, false);
        else if (key == KEY_PAGE_UP)
            list_choose(w, clamp(w->value - page, 0, w->count - 1), false);
        else if (key == KEY_PAGE_DOWN)
            list_choose(w, clamp(w->value + page, 0, w->count - 1), false);
        else if (key == KEY_HOME)
            list_choose(w, 0, false);
        else if (key == KEY_END)
            list_choose(w, w->count - 1, false);
        else if (key == '\n' && w->value >= 0)
            list_choose(w, w->value, true);
        else
            return false;
        return true;
    case UI_DROPDOWN:
        if (plain && (key == KEY_UP || key == KEY_DOWN))
        {
            int value = clamp(w->value + (key == KEY_DOWN ? 1 : -1), 0, w->count - 1);
            if (value != w->value)
            {
                w->value = value;
                changed(w);
            }
            return true;
        }
        if (plain && (key == ' ' || key == '\n'))
        {
            dropdown_open(w);
            return true;
        }
        return false;
    case UI_SLIDER:
    case UI_SPIN:
        if (!plain)
            return false;
        if (w->type == UI_SPIN && key >= '0' && key <= '9')
        {
            if (!w->caret)
                w->anchor = 0;
            w->caret = 1;
            if (w->anchor < 100000000)
                w->anchor = w->anchor * 10 + (key - '0');
            ui_refresh(w);
            return true;
        }
        if (w->type == UI_SPIN && w->caret && (key == '\b' || key == 27))
        {
            if (key == 27)
                w->caret = 0;
            else
                w->anchor /= 10;
            ui_refresh(w);
            return true;
        }
        if (w->type == UI_SPIN && w->caret && key == '\n')
        {
            /* The number counts, and Enter goes on to the default button. */
            spin_commit(w);
            return false;
        }
        if (key == KEY_LEFT || key == KEY_DOWN || key == '-')
            step_value(w, -1);
        else if (key == KEY_RIGHT || key == KEY_UP || key == '+')
            step_value(w, 1);
        else if (key == KEY_PAGE_DOWN || key == KEY_PAGE_UP)
            step_value(w, key == KEY_PAGE_UP ? 10 : -10);
        else if (key == KEY_HOME || key == KEY_END)
        {
            int value = key == KEY_HOME ? w->min : w->max;
            if (value != w->value)
            {
                w->value = value;
                changed(w);
            }
        }
        else
            return false;
        return true;
    case UI_TABS:
        if (plain && (key == KEY_LEFT || key == KEY_RIGHT))
        {
            choose_tab(f, w, clamp(w->value + (key == KEY_RIGHT ? 1 : -1), 0, w->count - 1));
            return true;
        }
        return false;
    case UI_COLOR:
        if (plain && (key == ' ' || key == '\n'))
        {
            open_color(w);
            return true;
        }
        return false;
    case UI_CANVAS:
        return w->key && w->key(w, key, mods);
    default:
        return false;
    }
}

static int menubar_of(ui_form_t *f)
{
    for (int i = 0; i < f->count; ++i)
        if (f->widgets[i].type == UI_MENUBAR && usable(f, &f->widgets[i]))
            return i;
    return -1;
}

/* Typed text goes to the focused field, or to a canvas that takes text */
static bool form_text(ui_form_t *f, const char *text)
{
    if (f->focus < 0 || f->focus >= f->count)
        return false;
    ui_widget_t *w = &f->widgets[f->focus];
    if (w->flags & UI_DISABLED)
        return false;
    if (w->type == UI_FIELD && w->buffer)
    {
        field_insert(w, text, text_length(text));
        ui_refresh(w);
        if (w->action)
            w->action(w);
        return true;
    }
    return w->typed && w->typed(w, text);
}

static bool form_key(ui_form_t *f, uint8_t key, uint8_t mods)
{
    bool tab_keys = f->focus >= 0 && (f->widgets[f->focus].flags & UI_TAB_KEYS);
    if (key == '\t' && !(mods & KEY_MOD_ALT) && (tab_keys ? (mods & KEY_MOD_CTRL) : !(mods & KEY_MOD_CTRL)))
    {
        move_focus(f, mods & KEY_MOD_SHIFT ? -1 : 1);
        return true;
    }
    int bar = menubar_of(f);
    if (bar >= 0 && key == KEY_F10)
    {
        menubar_open(f, &f->widgets[bar], 0);
        return true;
    }
    if (bar >= 0 && (mods & KEY_MOD_ALT) && key >= 'a' && key <= 'z')
    {
        ui_widget_t *w = &f->widgets[bar];
        for (int i = 0; i < w->count; ++i)
            if (text_upper(w->menus[i].title[0]) == text_upper((char)key))
            {
                menubar_open(f, w, i);
                return true;
            }
    }
    if (f->focus >= 0 && usable(f, &f->widgets[f->focus]) && widget_key(f, &f->widgets[f->focus], key, mods))
        return true;
    if (key == '\n' && !(mods & (KEY_MOD_CTRL | KEY_MOD_ALT)))
    {
        int index = find_flag(f, UI_DEFAULT);
        if (index >= 0)
        {
            press_button(f, index);
            return true;
        }
    }
    if (key == 27)
    {
        int index = find_flag(f, UI_CANCEL);
        if (index >= 0)
        {
            press_button(f, index);
            return true;
        }
    }
    return false;
}

/* Clipboard */

void ui_copy(const char *text, unsigned length)
{
    static char data[GUI_PAYLOAD_CAPACITY];
    if (length < sizeof(data))
    {
        for (unsigned i = 0; i < length; ++i)
            data[i] = text[i];
        data[length] = '\0';
        gui_clip_set(GUI_CLIP_COPY, GUI_ITEMS_TEXT, 1, data);
        return;
    }
    if (app_api->write_file(CLIP_FILE, (const uint8_t *)text, length) == FAT32_OK)
        gui_clip_set(GUI_CLIP_COPY, GUI_ITEMS_TEXT_FILE, 1, CLIP_FILE);
}

void ui_paste(void (*paste)(const char *text, unsigned length))
{
    paste_to = paste;
    gui_clip_request();
}

/* The text of a clipboard event for the waiting paste; files paste as their paths. */
static bool take_clip(const gui_clip_t *clip)
{
    void (*paste)(const char *, unsigned) = paste_to;
    if (!paste)
        return false;
    paste_to = 0;
    if (clip->kind == GUI_ITEMS_TEXT)
        paste(clip->data, text_length(clip->data));
    else if (clip->kind == GUI_ITEMS_TEXT_FILE)
    {
        fat32_entry_t entry;
        uintptr_t address = 0;
        if (app_api->stat(clip->data, &entry) != FAT32_OK || entry.directory || !entry.size ||
            entry.size > CLIP_FILE_LIMIT)
            return true;
        int32_t shm = app_api->shm_create(entry.size, 0, &address);
        if (shm < 0)
            return true;
        uint32_t count = 0;
        if (app_api->read_at(clip->data, 0, (uint8_t *)(uintptr_t)address, entry.size, &count) == FAT32_OK)
            paste((const char *)(uintptr_t)address, count);
        (void)app_api->shm_unmap((uint32_t)shm);
    }
    else if (clip->kind == GUI_ITEMS_FILES)
    {
        /* The folder, then names: the first file as a full path. */
        char folder[PATH_CAPACITY];
        char name[PATH_CAPACITY];
        char path[PATH_CAPACITY];
        const char *rest = items_next(clip->data, folder, sizeof(folder));
        if (rest && items_next(rest, name, sizeof(name)) && path_child(path, folder, name))
            paste(path, text_length(path));
    }
    return true;
}

/* The main window */

/* The window's background in area, except under the opaque canvases from the widget first on:
   the compositor may show the window while it is painted, and a slow canvas would leave the
   background there for a moment */
static void fill_background(const ui_form_t *f, rect_t area, int first)
{
    if (area.w <= 0 || area.h <= 0)
        return;
    for (int i = first; i < f->count; ++i)
    {
        const ui_widget_t *w = &f->widgets[i];
        if (!(w->flags & UI_OPAQUE) || w->type != UI_CANVAS || !shown(f, w))
            continue;
        rect_t cut = rect_intersection(&area, &w->area);
        if (cut.w <= 0 || cut.h <= 0)
            continue;
        /* The parts of area around the canvas: above, below, left and right of it */
        fill_background(f, (rect_t){area.x, area.y, area.w, cut.y - area.y}, i + 1);
        fill_background(f, (rect_t){area.x, cut.y + cut.h, area.w, area.y + area.h - cut.y - cut.h}, i + 1);
        fill_background(f, (rect_t){area.x, cut.y, cut.x - area.x, cut.h}, i + 1);
        fill_background(f, (rect_t){cut.x + cut.w, cut.y, area.x + area.w - cut.x - cut.w, cut.h}, i + 1);
        return;
    }
    gfx_fill(area.x, area.y, area.w, area.h, theme->window);
}

/* The menus go to the compositor once for each window. */
static void send_menus(void)
{
    static uint32_t sent_for;
    if (gui_window() == sent_for)
        return;
    sent_for = gui_window();
    int bar = menubar_of(&ui_main);
    if (bar < 0)
        return;
    const ui_widget_t *w = &ui_main.widgets[bar];
    const char *titles[GUI_MENU_LIMIT];
    int count = w->count < (int)GUI_MENU_LIMIT ? w->count : (int)GUI_MENU_LIMIT;
    for (int i = 0; i < count; ++i)
        titles[i] = w->menus[i].title;
    gui_set_menus(titles, (unsigned)count);
}

static void run_app_menu(int index, int x, int y)
{
    int bar = menubar_of(&ui_main);
    if (bar >= 0)
        menubar_run(&ui_main.widgets[bar], index, x, y);
    else
        gui_menu_opened(-1);
}

static void run_paint(void)
{
    send_menus();
    rect_t clip = gfx_get_clip();
    rect_t all = {0, 0, gui_width(), gui_height()};
    fill_background(&ui_main, rect_intersection(&clip, &all), 0);
    paint_form(&ui_main);
    if (program && program->paint)
        program->paint();
}

static void run_key(uint8_t key, uint8_t mods)
{
    if (!form_key(&ui_main, key, mods) && program && program->key)
        program->key(key, mods);
}

static void run_text(const char *text)
{
    if (form_text(&ui_main, text))
        return;
    if (program && program->text)
        program->text(text);
    else
        for (const char *p = text; *p; ++p)
            if ((uint8_t)*p >= 0x20 && (uint8_t)*p < 0x7F)
                run_key((uint8_t)*p, 0);
}

static void run_press(int x, int y, bool twice)
{
    form_press(&ui_main, x, y, twice);
}

static void run_drag(int x, int y)
{
    form_drag(&ui_main, x, y);
}

static void run_release(int x, int y)
{
    form_release(&ui_main, x, y);
}

static void run_move(int x, int y)
{
    form_move(&ui_main, x, y);
}

static void run_leave(void)
{
    form_leave(&ui_main);
}

static void run_wheel(int steps)
{
    form_wheel(&ui_main, steps);
}

static void run_context(int x, int y)
{
    int index = widget_at(&ui_main, x, y);
    ui_widget_t *w = index >= 0 ? &ui_main.widgets[index] : 0;
    if (w && w->type == UI_CANVAS && !(w->flags & UI_DISABLED))
    {
        right_canvas = index;
        if (w->mouse)
            w->mouse(w, UI_MOUSE_RIGHT, x - w->area.x, y - w->area.y);
    }
    else if (w && w->type == UI_FIELD && !(w->flags & UI_DISABLED))
    {
        set_focus(&ui_main, index);
        field_menu(w, x, y);
    }
    else if (program && program->context)
        program->context(x, y);
}

static void run_resize(void)
{
    ui_main.width = gui_width();
    ui_main.height = gui_height();
    place(&ui_main);
    if (program && program->resize)
        program->resize();
}

static void run_focus(bool focused)
{
    if (ui_main.focus >= 0)
        ui_refresh(&ui_main.widgets[ui_main.focus]);
    if (program && program->focus)
        program->focus(focused);
}

static void run_clipboard(const gui_clip_t *clip)
{
    if (!take_clip(clip) && program && program->clipboard)
        program->clipboard(clip);
}

void ui_run(const gui_handlers_t *handlers)
{
    static const gui_handlers_t none;
    program = handlers ? handlers : &none;
    glue = *program;
    glue.paint = run_paint;
    glue.key = run_key;
    glue.text = run_text;
    glue.press = run_press;
    glue.drag = run_drag;
    glue.release = run_release;
    glue.move = run_move;
    glue.leave = run_leave;
    glue.wheel = run_wheel;
    glue.context = run_context;
    glue.resize = run_resize;
    glue.focus = run_focus;
    glue.clipboard = run_clipboard;
    glue.app_menu = run_app_menu;
    ui_main.width = gui_width();
    ui_main.height = gui_height();
    place(&ui_main);
    /* Nothing of the program's in the top row: the title capsule may use all of it */
    if ((gui_flags() & WINDOW_FULL) && !toolbar && !top_item)
        gui_set_center(0);
    if (ui_main.focus < 0)
        move_focus(&ui_main, 1);
    ui_main.focus_shown = false;
    gui_run(&glue);
}

/* Dialogs */

static ui_form_t *dialog_form;
static const char *dialog_title;

static void dialog_paint(void)
{
    ui_form_t *f = dialog_form;
    gui_surface_t *surface = (gui_surface_t *)f->surface;
    /* A rounded card: the title in bold at the top, no bar */
    gfx_fill(0, 0, surface->width, surface->height, theme->window);
    gfx_soft_edge(0, 0, surface->width, surface->height, POPUP_RADIUS, theme->button_edge, 255);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text_fit(16, 10, dialog_title, surface->width - 32, theme->text);
    (void)gfx_font(font);
    paint_form(f);
}

void ui_dialog_end(int result)
{
    if (dialog_form)
    {
        dialog_form->result = result;
        dialog_form->done = true;
    }
}

int ui_dialog(const char *title, int width, int height, ui_widget_t *widgets, int capacity,
              void (*build)(void))
{
    gui_surface_t surface = {0};
    ui_form_t dialog = {.widgets = widgets,
                        .capacity = capacity,
                        .focus = -1,
                        .hover = -1,
                        .pressed = -1,
                        .page = 1,
                        .width = width,
                        .height = height,
                        .result = -1,
                        .surface = &surface};
    ui_form_t *saved_form = form;
    ui_form_t *saved_dialog = dialog_form;
    const char *saved_title = dialog_title;
    int saved_right = right_canvas;
    right_canvas = -1;
    form = &dialog;
    build();
    gui_spec_t spec = {.title = title,
                       .width = width,
                       .height = height,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | WINDOW_ROUNDED,
                       .x = gui_main.id ? (gui_main.width - width) / 2 : GUI_PLACE,
                       .y = gui_main.id ? (gui_main.height - height) / 2 : GUI_PLACE,
                       .parent = gui_main.id};
    if (!surface_open(&surface, &spec))
    {
        form = saved_form;
        return -1;
    }
    dialog_form = &dialog;
    dialog_title = title;
    if (dialog.focus < 0)
        move_focus(&dialog, 1);
    dialog.focus_shown = false;
    uint8_t buttons = 0;
    uint32_t click_time = 0;
    int click_x = -100;
    int click_y = -100;
    uint32_t saved_parent = gui_popup_parent;
    while (!dialog.done)
    {
        form = &dialog;
        dialog_form = &dialog;
        dialog_title = title;
        gui_popup_parent = surface.id;
        gui_paint_main();
        surface_paint(&surface, dialog_paint);
        uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, MSG_WAIT);
        if (size < 0)
            break;
        if (size == 0)
            continue;
        const gui_header_t *header = (const gui_header_t *)message;
        if (sender == gui_compositor() && (uint32_t)size >= sizeof(gui_clip_t) && header->type == GUI_EVT_CLIP)
        {
            if (!take_clip((const gui_clip_t *)message))
                gui_background(message, (uint32_t)size, sender);
            continue;
        }
        if (sender != gui_compositor() || (uint32_t)size < sizeof(*header) || header->window != surface.id)
        {
            gui_background(message, (uint32_t)size, sender);
            continue;
        }
        if (header->type == GUI_EVT_KEY && (uint32_t)size >= sizeof(gui_key_t))
        {
            const gui_key_t *event = (const gui_key_t *)message;
            if (!form_key(&dialog, event->key, event->mods) && event->key == 27)
                ui_dialog_end(-1);
        }
        else if (header->type == GUI_EVT_TEXT && (uint32_t)size >= sizeof(gui_text_t))
        {
            char text[GUI_TEXT_CAPACITY];
            text_copy(text, ((const gui_text_t *)message)->text, sizeof(text));
            (void)form_text(&dialog, text);
        }
        else if (header->type == GUI_EVT_MOUSE && (uint32_t)size >= sizeof(gui_mouse_t))
        {
            const gui_mouse_t *event = (const gui_mouse_t *)message;
            if (event->flags & GUI_MOUSE_DRAG)
                continue;
            bool was_down = (buttons & MOUSE_LEFT) != 0;
            bool down = (event->buttons & MOUSE_LEFT) != 0;
            bool right = (event->buttons & MOUSE_RIGHT) && !(buttons & MOUSE_RIGHT);
            buttons = event->buttons;
            if (down && !was_down)
            {
                uint32_t now = app_api->milliseconds();
                int dx = event->x - click_x;
                int dy = event->y - click_y;
                bool twice = now - click_time < gui_settings.double_click_ms && dx * dx + dy * dy < 25;
                click_time = twice ? 0 : now;
                click_x = event->x;
                click_y = event->y;
                form_press(&dialog, event->x, event->y, twice);
            }
            else if (down)
                form_drag(&dialog, event->x, event->y);
            else if (was_down)
                form_release(&dialog, event->x, event->y);
            else if (right)
            {
                int index = widget_at(&dialog, event->x, event->y);
                if (index >= 0 && dialog.widgets[index].type == UI_FIELD)
                {
                    set_focus(&dialog, index);
                    field_menu(&dialog.widgets[index], event->x, event->y);
                }
            }
            else
                form_move(&dialog, event->x, event->y);
            if (event->wheel)
                form_wheel(&dialog, event->wheel);
        }
        else if (header->type == GUI_EVT_LEAVE)
            form_leave(&dialog);
        else if (header->type == GUI_EVT_CLOSE)
            ui_dialog_end(-1);
    }
    surface_close(&surface);
    gui_popup_parent = saved_parent;
    form = saved_form;
    dialog_form = saved_dialog;
    dialog_title = saved_title;
    right_canvas = saved_right;
    return dialog.result;
}

/* Liquid glass */

const ui_glass_t *ui_glass(void)
{
    static ui_glass_t glass;
    glass = (ui_glass_t){
        /* the band and the height in pixels; falloff 2 is the reference's default */
        .lens = {.bevel = 18, .height = 22, .falloff = 512, .no_fold = false, .outward = false},
        .control = {.bevel = 10, .height = 10, .falloff = 512, .no_fold = true, .outward = false},
        .quality = GLASS_FULL,
        .saturation = 358, /* 1.4 */
        .dispersion = 26,  /* 0.1: low; above 0.25 it looks like a rainbow */
        .specular = 220,
        .noise = 2,
        .light_x = -222, /* from the top left, 30 degrees above the horizon */
        .light_y = -128,
        .pointer_light = 110,
        .press_scale = 243, /* 0.95 */
        .elasticity = 38,   /* 0.15 */
        .bulge = 150,
        .press_ms = 180,
        .release_ms = 320,
        .morph_ms = 260,
        .smoothing = 14,
        .opaque = false,
        .tone = 0,
    };
    /* Setup (README: Wygląd szkła): the levels in percent of the defaults above */
    static const unsigned bend[GUI_GLASS_LEVELS] = {0, 50, 100, 150};
    static const unsigned rainbow[GUI_GLASS_LEVELS] = {0, 26, 64, 128}; /* 0, 0.1, 0.25, 0.5 */
    static const unsigned light[GUI_GLASS_LEVELS] = {0, 50, 100, 140};
    switch (gui_settings.glass_quality)
    {
    case GUI_GLASS_FULL:
        glass.quality = GLASS_FULL;
        break;
    case GUI_GLASS_MEDIUM:
        glass.quality = GLASS_MEDIUM;
        break;
    case GUI_GLASS_SIMPLE:
        glass.quality = GLASS_SIMPLE;
        break;
    default:
        glass.quality = gui_glass_level <= GLASS_FULL ? gui_glass_level : GLASS_FULL;
        break;
    }
    /* the fine values (Setup: Advanced) replace the levels; the power scales them all */
    unsigned power = gui_settings.glass_power > 100 ? 100u : gui_settings.glass_power;
    unsigned refract = gui_settings.glass_refract != GUI_GLASS_UNSET ? gui_settings.glass_refract
                                                                     : bend[gui_settings.glass_bend % GUI_GLASS_LEVELS];
    unsigned bevel = gui_settings.glass_bevel != GUI_GLASS_UNSET ? gui_settings.glass_bevel : 100u;
    unsigned rainbow_amount = gui_settings.glass_disperse != GUI_GLASS_UNSET
                                  ? gui_settings.glass_disperse * 128u / 100u
                                  : rainbow[gui_settings.glass_rainbow % GUI_GLASS_LEVELS];
    unsigned shine = gui_settings.glass_shine != GUI_GLASS_UNSET ? gui_settings.glass_shine
                                                                 : light[gui_settings.glass_light % GUI_GLASS_LEVELS];
    unsigned tinting = gui_settings.glass_tinting != GUI_GLASS_UNSET ? gui_settings.glass_tinting : 100u;
    glass.lens.height = glass.lens.height * (int)(refract * power) / 10000;
    glass.control.height = glass.control.height * (int)(refract * power) / 10000;
    glass.lens.bevel = glass.lens.bevel * (int)bevel / 100 > 4 ? glass.lens.bevel * (int)bevel / 100 : 4;
    glass.control.bevel = glass.control.bevel * (int)bevel / 100 > 3 ? glass.control.bevel * (int)bevel / 100 : 3;
    glass.dispersion = rainbow_amount * power / 100u;
    glass.specular = glass.specular * shine / 100u * power / 100u;
    glass.specular = glass.specular > 256u ? 256u : glass.specular;
    glass.saturation = 256u + (glass.saturation - 256u) * tinting / 100u * power / 100u;
    if (!gui_settings.glass_lens)
        glass.quality = GLASS_SIMPLE; /* frosted only */
    glass.blur = gui_settings.blur;
    glass.blur_radius = gui_settings.blur_radius < 1 ? 1 : gui_settings.blur_radius > GUI_BLUR_MAX ? GUI_BLUR_MAX
                                                                                                 : gui_settings.blur_radius;
    glass.tone = gui_settings.glass_tint == GLASS_TONE_LIGHT || gui_settings.glass_tint == GLASS_TONE_DARK
                     ? gui_settings.glass_tint : 0;
    glass.opaque = gui_settings.glass_reduce || !gui_settings.effects;
    return &glass;
}
