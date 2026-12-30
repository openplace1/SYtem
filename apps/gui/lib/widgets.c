#include "gui.h"

#define ARROW_SIZE 16

void draw_button_state(int x, int y, int w, int h, const char *label, bool hover, bool focused)
{
    /* liquid glass, as the buttons of ui.c (README: Wygląd szkła) */
    uint32_t fill = hover ? theme->panel : theme->button;
    bool lensed = gfx_lens(x, y, w, h, h / 2, fill, 205u, 0);
    if (!lensed)
        gfx_soft_round(x, y, w, h, h / 2, fill, 255);
    gfx_soft_edge(x, y, w, h, h / 2, focused ? theme->accent : theme->button_edge, lensed && !focused ? 150u : 255u);
    int width = gfx_text_width(label);
    if (width > w - 8)
        width = w - 8;
    gfx_text_fit(x + (w - width) / 2, y + (h - FONT_HEIGHT) / 2, label, w - 8, theme->text);
}

void draw_button(int x, int y, int w, int h, const char *label)
{
    draw_button_state(x, y, w, h, label, false, false);
}

void draw_check(int x, int y, const char *label, bool checked, bool radio)
{
    int radius = radio ? 8 : 4;
    gfx_soft_round(x, y, 16, 16, radius, checked ? theme->accent : theme->field, 255);
    if (!checked)
        gfx_soft_edge(x, y, 16, 16, radius, theme->button_edge, 255);
    if (checked && radio)
        gfx_soft_round(x + 5, y + 5, 6, 6, 3, theme->on_accent, 255);
    else if (checked)
    {
        int ax = x * 16, ay = y * 16;
        gfx_soft_line(ax + 60, ay + 132, ax + 104, ay + 176, 30, theme->on_accent, 255);
        gfx_soft_line(ax + 100, ay + 180, ax + 196, ay + 80, 30, theme->on_accent, 255);
    }
    gfx_text(x + 24, y, label, theme->text);
}

/* Shows the end of the text when it is wider than the field. */
void draw_field(int x, int y, int w, int h, const char *text, bool caret)
{
    gfx_soft_round(x, y, w, h, 7, COLOR_FIELD, 255);
    gfx_soft_edge(x, y, w, h, 7, COLOR_ACCENT, 255);
    /* the end that fits */
    while (*text && gfx_text_width(text) > w - 14)
        text += text_next(text, 0);
    int end = gfx_text(x + 6, y + (h - FONT_HEIGHT) / 2, text, COLOR_TEXT);
    if (caret)
        gfx_fill(end + 1, y + 4, 2, h - 8, COLOR_TEXT);
}

void scroll_clamp(scroll_t *scroll)
{
    int last = scroll->total > scroll->visible ? scroll->total - scroll->visible : 0;
    if (scroll->first > last)
        scroll->first = last;
    if (scroll->first < 0)
        scroll->first = 0;
}

bool scroll_by(scroll_t *scroll, int rows)
{
    int before = scroll->first;
    scroll->first += rows;
    scroll_clamp(scroll);
    return scroll->first != before;
}

void scroll_reveal(scroll_t *scroll, int row)
{
    if (row < scroll->first)
        scroll->first = row;
    else if (row >= scroll->first + scroll->visible)
        scroll->first = row - scroll->visible + 1;
    scroll_clamp(scroll);
}

static void thumb(const scroll_t *scroll, int height, int *top, int *size)
{
    int track = height - 2 * ARROW_SIZE;
    *top = ARROW_SIZE;
    *size = track;
    if (scroll->total <= scroll->visible)
        return;
    *size = track * scroll->visible / scroll->total;
    if (*size < 16)
        *size = 16;
    *top += (track - *size) * scroll->first / (scroll->total - scroll->visible);
}

/* A small chevron; the arrows of scroll bars have no box */
static void draw_arrow(int x, int y, bool up)
{
    int cx = x * 16 + ARROW_SIZE * 8, cy = y * 16 + ARROW_SIZE * 8;
    int d = up ? -1 : 1;
    gfx_soft_line(cx - 48, cy - d * 20, cx, cy + d * 20, 22, COLOR_MUTED, 200);
    gfx_soft_line(cx + 48, cy - d * 20, cx, cy + d * 20, 22, COLOR_MUTED, 200);
}

void scroll_draw(const scroll_t *scroll, int x, int y, int height)
{
    gfx_fill(x, y, SCROLLBAR_WIDTH, height, theme->field);
    if (scroll->total <= scroll->visible)
        return;
    draw_arrow(x, y, true);
    draw_arrow(x, y + height - ARROW_SIZE, false);
    int top;
    int size;
    thumb(scroll, height, &top, &size);
    gfx_soft_round(x + 5, y + top + 2, SCROLLBAR_WIDTH - 10, size - 4, (SCROLLBAR_WIDTH - 10) / 2, COLOR_MUTED, 150);
}

/* y is relative to the top of the scroll bar. Returns true when the first row changed. */
bool scroll_press(scroll_t *scroll, int y, int height)
{
    int top;
    int size;
    int page = scroll->visible > 1 ? scroll->visible - 1 : 1;
    scroll->grab = -1;
    if (y < ARROW_SIZE)
        return scroll_by(scroll, -1);
    if (y >= height - ARROW_SIZE)
        return scroll_by(scroll, 1);
    if (scroll->total <= scroll->visible)
        return false;
    thumb(scroll, height, &top, &size);
    if (y < top)
        return scroll_by(scroll, -page);
    if (y >= top + size)
        return scroll_by(scroll, page);
    scroll->grab = y - top;
    return false;
}

bool scroll_drag(scroll_t *scroll, int y, int height)
{
    int top;
    int size;
    if (scroll->grab < 0 || scroll->total <= scroll->visible)
        return false;
    thumb(scroll, height, &top, &size);
    int range = height - 2 * ARROW_SIZE - size;
    int before = scroll->first;
    if (range > 0)
        scroll->first =
            ((y - scroll->grab - ARROW_SIZE) * (scroll->total - scroll->visible) + range / 2) /
            range;
    scroll_clamp(scroll);
    return scroll->first != before;
}
