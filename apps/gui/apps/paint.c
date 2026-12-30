#include "ui.h"

/* /GUI/Apps/Paint.bin: drawing on pictures of up to 1024 x 768. Pencil, brush, eraser, fill,
   color picker, spray, text, line, rectangle, ellipse and rounded rectangle; selections that
   move, copy, paste and crop; flips, turns, inverted and gray colors, new sizes; zoom up to
   8x with a grid; undo and redo. Pictures are 24-bit BMP files and can become the wallpaper.
   The left button draws with the first color, the right button with the second. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Paint",
    .keys = "abcdefgh",
    .colors = {0x8A5A2Au, 0xFDD835u, 0xE8C9A0u, 0x43A047u, 0xE53935u, 0x1E88E5u, 0x303848u, 0x8E24AAu},
    .pixels = {
        "                             a  ",
        "                            aaa ",
        "                            aa  ",
        "                           aaa  ",
        "                          aaa   ",
        "                         aaa    ",
        "            aaaaaaaa     aa     ",
        "         aabbbcccdddaaa aaa     ",
        "       aacbbbbbcdddddccaaa      ",
        "      eeecbbbbbcdddddccaaa      ",
        "     eeeeebbbbbcdddddcaaaca     ",
        "    aeeeeecbbbcccdddcaaaffca    ",
        "   aceeeeeccccccccccaaafffcca   ",
        "   acceeecccccccccccaaffffcca   ",
        "   acccccccccccccccgaafffccca   ",
        "  acccccccccccccccgggcccccccca  ",
        "  accchhhcccccccccggggccccccca  ",
        "  acchhhhhcccccccggggcccccccca  ",
        "  acchhhhhccccccggggacccccccca  ",
        "  acchhhhhcccccccgg  accccccca  ",
        "   acchhhcccccccag    accccca   ",
        "   acccccccccccca     accccca   ",
        "   acccccccccccca     accccca   ",
        "    acccccccccccca   accccca    ",
        "     accccccccccccaaaccccca     ",
        "      acccccccccccccccccca      ",
        "       aaccccccccccccccaa       ",
        "         aaaccccccccaaa         ",
        "            aaaaaaaa            ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#define MAX_W 1024
#define MAX_H 768
#define MAX_PIXELS (MAX_W * MAX_H)
#define HISTORY_WORDS (2u * 1024u * 1024u) /* 8 MiB of pixels */
#define STEP_LIMIT 256
#define STACK_LIMIT 65536
#define MARGIN 6
#define TOOLBOX_W 64
#define PALETTE_H 48

enum
{
    TOOL_SELECT,
    TOOL_PENCIL,
    TOOL_BRUSH,
    TOOL_ERASER,
    TOOL_FILL,
    TOOL_PICKER,
    TOOL_SPRAY,
    TOOL_TEXT,
    TOOL_LINE,
    TOOL_RECT,
    TOOL_ELLIPSE,
    TOOL_ROUNDED,
    TOOL_COUNT
};

enum
{
    STYLE_OUTLINE,
    STYLE_BOTH,
    STYLE_FILLED
};

/* The tools' icons, from /GUI/Icons/PAINT.ICN */
static ui_icon_t tool_icons[TOOL_COUNT];
static const char *const tool_icon_names[TOOL_COUNT] = {"select", "pencil",    "brush", "eraser",
                                                        "fill",   "picker",    "spray", "text",
                                                        "line",   "rectangle", "ellipse", "rounded"};

static const char *const tool_names[TOOL_COUNT] = {"Select", "Pencil", "Brush", "Eraser", "Fill",
                                                   "Pick a color", "Spray", "Text", "Line",
                                                   "Rectangle", "Ellipse", "Rounded rectangle"};
static const char tool_keys[TOOL_COUNT] = {'s', 'p', 'b', 'e', 'f', 'k', 'a', 't', 'l', 'r', 'o', 'u'};

typedef struct
{
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
    int16_t old_w; /* the picture size before and after; they differ for new sizes */
    int16_t old_h;
    int16_t new_w;
    int16_t new_h;
    uint32_t data; /* before pixels, then after pixels, in history */
} step_t;

static uint32_t *image;
static uint32_t *before;
static uint32_t *floating;
static uint32_t *clip_pixels;
static uint32_t *history;
static uint32_t *stack;
static int img_w = 640;
static int img_h = 480;
static int begin_w;
static int begin_h;
static bool begun;
static char path[PATH_CAPACITY];

static step_t steps[STEP_LIMIT];
static int step_count;
static int step_done;
static int saved_done;
static uint32_t history_used;

static int tool = TOOL_PENCIL;
static int last_tool = TOOL_PENCIL;
static int size_choice = 1;
static const int sizes[5] = {1, 2, 4, 7, 11};
static int style = STYLE_OUTLINE;
static uint32_t colors[2] = {0x000000, 0xFFFFFF};
static uint32_t palette[28] = {
    0x000000, 0x7F7F7F, 0x880015, 0xED1C24, 0xFF7F27, 0xFFF200, 0x22B14C, 0x00A2E8, 0x3F48CC, 0xA349A4,
    0xB97A57, 0x2F81F7, 0x1E2A3A, 0x6E4A2E, 0xFFFFFF, 0xC3C3C3, 0xE5AA7A, 0xFFAEC9, 0xFFC90E, 0xEFE4B0,
    0xB5E61D, 0x99D9EA, 0x7092BE, 0xC8BFE7, 0xF4A0B8, 0x9ECBFF, 0x3FB950, 0xF2CC60};
static int zoom = 1;
static bool grid = true;

/* The pointer while drawing */
static int drawing = -1; /* 0 the left button, 1 the right button */
static int start_x;
static int start_y;
static int last_x;
static int last_y;
static int point_x = -1;
static int point_y = -1;
static uint32_t spray_seed = 12345;

/* The selection; while floating, its pixels sit in floating above the picture. */
static bool selected;
static bool selecting;
static bool floated;
static bool moving;
static int sel_x;
static int sel_y;
static int sel_w;
static int sel_h;
static int grab_x;
static int grab_y;
static int clip_w;
static int clip_h;

static ui_widget_t widgets[48];
static ui_widget_t *canvas;
static ui_widget_t *options;
static ui_widget_t *colors_widget;
static ui_widget_t *status;
static ui_widget_t *vbar;
static ui_widget_t *hbar;
static ui_widget_t *tool_widgets[TOOL_COUNT];
static scroll_t vscroll = {.grab = -1};
static scroll_t hscroll = {.grab = -1};
static char status_text[48] = "";
static char size_text[24];
static char zoom_text[8];
static char select_text[24];
static const char *status_items[3] = {select_text, size_text, zoom_text};

static bool is_modified(void)
{
    return step_done != saved_done;
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

static void *new_memory(uint32_t bytes)
{
    uintptr_t address = 0;
    return app_api->shm_create(bytes, 0, &address) < 0 ? 0 : (void *)(uintptr_t)address;
}

/* The view */

/* The picture fills the window; the tools and the colors float over it on glass, so it
   starts beside and above them and scrolls under them. */
#define PAD_LEFT (8 + TOOLBOX_W + 8)
#define PAD_TOP (GUI_TOP_ROW + 8)
#define PAD_RIGHT MARGIN
#define PAD_BOTTOM (PALETTE_H + 12)

static int view_w(void)
{
    return canvas->area.w - PAD_LEFT - PAD_RIGHT;
}

static int view_h(void)
{
    return canvas->area.h - PAD_TOP - PAD_BOTTOM;
}

static void update_scroll(void)
{
    hscroll.total = img_w;
    hscroll.visible = view_w() / zoom;
    vscroll.total = img_h;
    vscroll.visible = view_h() / zoom;
    scroll_clamp(&hscroll);
    scroll_clamp(&vscroll);
}

/* Picture place of a canvas point; may lie outside the picture. */
static void to_picture(int x, int y, int *px, int *py)
{
    int dx = x - PAD_LEFT;
    int dy = y - PAD_TOP;
    *px = (dx >= 0 ? dx / zoom : (dx - zoom + 1) / zoom) + hscroll.first;
    *py = (dy >= 0 ? dy / zoom : (dy - zoom + 1) / zoom) + vscroll.first;
}

static int screen_x(int px)
{
    return canvas->area.x + PAD_LEFT + (px - hscroll.first) * zoom;
}

static int screen_y(int py)
{
    return canvas->area.y + PAD_TOP + (py - vscroll.first) * zoom;
}

static void show_status(void)
{
    char *end = status_text;
    if (point_x >= 0 && point_x < img_w && point_y >= 0 && point_y < img_h)
        text_append_number(text_append(text_append_number(end, (uint32_t)point_x), ", "), (uint32_t)point_y);
    else
        *end = '\0';
    end = text_append_number(size_text, (uint32_t)img_w);
    text_append_number(text_append(end, " x "), (uint32_t)img_h);
    text_append(text_append_number(zoom_text, (uint32_t)zoom * 100u), "%");
    if (selected)
        text_append_number(text_append(text_append_number(select_text, (uint32_t)sel_w), " x "), (uint32_t)sel_h);
    else
        text_copy(select_text, tool_names[tool], sizeof(select_text));
    ui_refresh(status);
}

static void set_title(void)
{
    char title[PATH_CAPACITY + 24];
    char *end = title;
    if (is_modified())
        end = text_append(end, "*");
    end = text_append(end, path[0] ? path_name(path) : "Untitled");
    text_append(end, " - Paint");
    gui_set_title(title);
}

static void redraw(void)
{
    ui_refresh(canvas);
    ui_refresh(vbar);
    ui_refresh(hbar);
    show_status();
}

/* History */

static void forget_history(void)
{
    step_count = step_done = 0;
    history_used = 0;
    saved_done = -1;
}

/* Remembers the picture before a change; commit records what the change did. */
static void begin(void)
{
    memcpy(before, image, (uint32_t)(img_w * img_h) * 4u);
    begin_w = img_w;
    begin_h = img_h;
    begun = true;
}

static void commit(void)
{
    if (!begun)
        return;
    begun = false;
    step_t step = {.old_w = (int16_t)begin_w, .old_h = (int16_t)begin_h, .new_w = (int16_t)img_w,
                   .new_h = (int16_t)img_h};
    uint32_t words;
    if (begin_w == img_w && begin_h == img_h)
    {
        int left = img_w;
        int right = -1;
        int top = img_h;
        int bottom = -1;
        for (int y = 0; y < img_h; ++y)
        {
            const uint32_t *a = image + y * img_w;
            const uint32_t *b = before + y * img_w;
            int first = -1;
            int last = -1;
            for (int x = 0; x < img_w; ++x)
                if (a[x] != b[x])
                {
                    if (first < 0)
                        first = x;
                    last = x;
                }
            if (first < 0)
                continue;
            left = first < left ? first : left;
            right = last > right ? last : right;
            top = y < top ? y : top;
            bottom = y;
        }
        if (right < 0)
            return;
        step.x = (int16_t)left;
        step.y = (int16_t)top;
        step.w = (int16_t)(right - left + 1);
        step.h = (int16_t)(bottom - top + 1);
        words = 2u * (uint32_t)(step.w * step.h);
    }
    else
    {
        step.w = (int16_t)img_w;
        step.h = (int16_t)img_h;
        words = (uint32_t)(begin_w * begin_h + img_w * img_h);
    }
    step_count = step_done;
    history_used = step_count ? steps[step_count - 1].data +
                                    (steps[step_count - 1].old_w == steps[step_count - 1].new_w &&
                                             steps[step_count - 1].old_h == steps[step_count - 1].new_h
                                         ? 2u * (uint32_t)(steps[step_count - 1].w * steps[step_count - 1].h)
                                         : (uint32_t)(steps[step_count - 1].old_w * steps[step_count - 1].old_h +
                                                      steps[step_count - 1].new_w * steps[step_count - 1].new_h))
                              : 0;
    if (saved_done > step_count)
        saved_done = -1;
    if (words > HISTORY_WORDS)
    {
        forget_history();
        set_title();
        return;
    }
    if (step_count == STEP_LIMIT || history_used + words > HISTORY_WORDS)
        forget_history();
    step.data = history_used;
    uint32_t *out = history + history_used;
    if (begin_w == img_w && begin_h == img_h)
    {
        for (int y = 0; y < step.h; ++y)
            memcpy(out + y * step.w, before + (step.y + y) * img_w + step.x, (uint32_t)step.w * 4u);
        out += step.w * step.h;
        for (int y = 0; y < step.h; ++y)
            memcpy(out + y * step.w, image + (step.y + y) * img_w + step.x, (uint32_t)step.w * 4u);
    }
    else
    {
        memcpy(out, before, (uint32_t)(begin_w * begin_h) * 4u);
        memcpy(out + begin_w * begin_h, image, (uint32_t)(img_w * img_h) * 4u);
    }
    history_used += words;
    steps[step_count++] = step;
    step_done = step_count;
    set_title();
}

static void apply_step(const step_t *step, bool forward)
{
    const uint32_t *data = history + step->data;
    if (step->old_w == step->new_w && step->old_h == step->new_h)
    {
        const uint32_t *rows = forward ? data + step->w * step->h : data;
        for (int y = 0; y < step->h; ++y)
            memcpy(image + (step->y + y) * img_w + step->x, rows + y * step->w, (uint32_t)step->w * 4u);
        return;
    }
    if (forward)
    {
        img_w = step->new_w;
        img_h = step->new_h;
        memcpy(image, data + step->old_w * step->old_h, (uint32_t)(img_w * img_h) * 4u);
    }
    else
    {
        img_w = step->old_w;
        img_h = step->old_h;
        memcpy(image, data, (uint32_t)(img_w * img_h) * 4u);
    }
}

static void drop_floating(bool keep);

static void undo(void)
{
    if (floated)
    {
        /* A lifted selection goes back where it came from. */
        drop_floating(false);
        return;
    }
    selected = false;
    if (!step_done)
        return;
    apply_step(&steps[--step_done], false);
    update_scroll();
    set_title();
    redraw();
}

static void redo(void)
{
    if (floated)
        drop_floating(true);
    selected = false;
    if (step_done == step_count)
        return;
    apply_step(&steps[step_done++], true);
    update_scroll();
    set_title();
    redraw();
}

/* Drawing on the picture */

static void plot(int x, int y, uint32_t color)
{
    if (x >= 0 && y >= 0 && x < img_w && y < img_h)
        image[y * img_w + x] = color;
}

static void span(int x0, int x1, int y, uint32_t color)
{
    if (y < 0 || y >= img_h)
        return;
    x0 = x0 < 0 ? 0 : x0;
    x1 = x1 >= img_w ? img_w - 1 : x1;
    for (int x = x0; x <= x1; ++x)
        image[y * img_w + x] = color;
}

/* A round stamp of the given size, or a square one for the eraser. */
static void stamp(int x, int y, int size, uint32_t color, bool square)
{
    if (size <= 1)
    {
        plot(x, y, color);
        return;
    }
    int r = size / 2;
    for (int dy = -r; dy <= size - 1 - r; ++dy)
    {
        if (square)
        {
            span(x - r, x + size - 1 - r, y + dy, color);
            continue;
        }
        /* Columns inside the circle for this row. */
        int reach = 0;
        int limit = (size * size) / 4;
        while ((reach + 1) * (reach + 1) + dy * dy <= limit + size / 2)
            ++reach;
        span(x - reach, x + reach - ((size & 1) ? 0 : 1), y + dy, color);
    }
}

static void line_to(int x0, int y0, int x1, int y1, int size, uint32_t color, bool square)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;)
    {
        stamp(x0, y0, size, color, square);
        if (x0 == x1 && y0 == y1)
            break;
        int twice = 2 * error;
        if (twice >= dy)
        {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx)
        {
            error += dx;
            y0 += sy;
        }
    }
}

static void order(int *a, int *b)
{
    if (*a > *b)
    {
        int swap = *a;
        *a = *b;
        *b = swap;
    }
}

static void rectangle(int x0, int y0, int x1, int y1, int size, uint32_t outline, uint32_t inside, int how)
{
    order(&x0, &x1);
    order(&y0, &y1);
    if (how != STYLE_OUTLINE)
        for (int y = y0; y <= y1; ++y)
            span(x0, x1, y, how == STYLE_FILLED ? outline : inside);
    if (how == STYLE_FILLED)
        return;
    for (int i = 0; i < size; ++i)
    {
        if (x0 + i > x1 - i || y0 + i > y1 - i)
            break;
        span(x0 + i, x1 - i, y0 + i, outline);
        span(x0 + i, x1 - i, y1 - i, outline);
        for (int y = y0 + i; y <= y1 - i; ++y)
        {
            plot(x0 + i, y, outline);
            plot(x1 - i, y, outline);
        }
    }
}

/* Spans of an ellipse in the box, or of a rounded rectangle when radius is not negative. */
static void shape_spans(int x0, int y0, int x1, int y1, int radius, int *left, int *right)
{
    int h = y1 - y0 + 1;
    int w = x1 - x0 + 1;
    for (int row = 0; row < h; ++row)
    {
        int64_t cy2 = (int64_t)(2 * row + 1 - h);
        if (radius < 0)
        {
            /* The row is span_w wide where span_w^2 / w^2 + (2y+1-h)^2 / h^2 <= 1. */
            int64_t room = (int64_t)h * h - cy2 * cy2;
            int span_w = 0;
            if (room > 0)
            {
                int64_t goal = room * w * w;
                while (span_w < w && (int64_t)(span_w + 1) * (span_w + 1) * h * h <= goal)
                    ++span_w;
            }
            left[row] = x0 + (w - span_w) / 2;
            right[row] = x0 + (w + span_w) / 2 - 1;
        }
        else
        {
            int r = radius * 2 > h ? h / 2 : radius;
            r = r * 2 > w ? w / 2 : r;
            int inset = 0;
            int from_edge = row < r ? r - row : (row >= h - r ? row - (h - r - 1) : 0);
            if (from_edge > 0)
            {
                int y = from_edge;
                int x = 0;
                while ((x + 1) * (x + 1) + y * y <= r * r)
                    ++x;
                inset = r - x;
            }
            left[row] = x0 + inset;
            right[row] = x1 - inset;
        }
    }
}

static int span_left[MAX_H];
static int span_right[MAX_H];
static int inner_left[MAX_H];
static int inner_right[MAX_H];

static void round_shape(int x0, int y0, int x1, int y1, int radius, int size, uint32_t outline, uint32_t inside,
                        int how)
{
    order(&x0, &x1);
    order(&y0, &y1);
    if (y1 - y0 + 1 > MAX_H)
        return;
    shape_spans(x0, y0, x1, y1, radius, span_left, span_right);
    int h = y1 - y0 + 1;
    bool hollow = x1 - x0 + 1 > 2 * size && h > 2 * size;
    if (hollow)
        shape_spans(x0 + size, y0 + size, x1 - size, y1 - size, radius < 0 ? -1 : (radius > size ? radius - size : 0),
                    inner_left + size, inner_right + size);
    for (int row = 0; row < h; ++row)
    {
        int y = y0 + row;
        bool inner_row = hollow && row >= size && row < h - size;
        if (how == STYLE_FILLED)
        {
            span(span_left[row], span_right[row], y, outline);
            continue;
        }
        if (!inner_row)
        {
            span(span_left[row], span_right[row], y, outline);
            continue;
        }
        span(span_left[row], inner_left[row] - 1, y, outline);
        span(inner_right[row] + 1, span_right[row], y, outline);
        if (how == STYLE_BOTH)
            span(inner_left[row], inner_right[row], y, inside);
    }
}

static void flood(int x, int y, uint32_t color)
{
    if (x < 0 || y < 0 || x >= img_w || y >= img_h)
        return;
    uint32_t target = image[y * img_w + x];
    if (target == color)
        return;
    int top = 0;
    stack[top++] = (uint32_t)(y << 16 | x);
    while (top > 0)
    {
        uint32_t seed = stack[--top];
        int sx = (int)(seed & 0xFFFFu);
        int sy = (int)(seed >> 16);
        uint32_t *row = image + sy * img_w;
        if (row[sx] != target)
            continue;
        int left = sx;
        while (left > 0 && row[left - 1] == target)
            --left;
        int right = sx;
        while (right + 1 < img_w && row[right + 1] == target)
            ++right;
        for (int i = left; i <= right; ++i)
            row[i] = color;
        for (int dir = -1; dir <= 1; dir += 2)
        {
            int ny = sy + dir;
            if (ny < 0 || ny >= img_h)
                continue;
            uint32_t *next = image + ny * img_w;
            bool open = false;
            for (int i = left; i <= right; ++i)
            {
                bool same = next[i] == target;
                if (same && !open && top < STACK_LIMIT)
                    stack[top++] = (uint32_t)(ny << 16 | i);
                open = same;
            }
        }
    }
}

static uint32_t random_next(void)
{
    spray_seed = spray_seed * 1103515245u + 12345u;
    return spray_seed >> 8;
}

static void spray_at(int x, int y, uint32_t color)
{
    int radius = sizes[size_choice] * 2 + 4;
    for (int i = 0; i < radius * 2; ++i)
    {
        int dx = (int)(random_next() % (uint32_t)(2 * radius + 1)) - radius;
        int dy = (int)(random_next() % (uint32_t)(2 * radius + 1)) - radius;
        if (dx * dx + dy * dy <= radius * radius)
            plot(x + dx, y + dy, color);
    }
}

/* Selections */

static void clip_selection(void)
{
    if (sel_w <= 0 || sel_h <= 0)
        selected = false;
}

static void lift(void)
{
    if (floated || !selected)
        return;
    begin();
    for (int y = 0; y < sel_h; ++y)
        for (int x = 0; x < sel_w; ++x)
        {
            int ix = sel_x + x;
            int iy = sel_y + y;
            bool inside = ix >= 0 && iy >= 0 && ix < img_w && iy < img_h;
            floating[y * sel_w + x] = inside ? image[iy * img_w + ix] : colors[1];
            if (inside)
                image[iy * img_w + ix] = colors[1];
        }
    floated = true;
}

/* Puts the floating pixels down (keep) or takes the whole lift back. */
static void drop_floating(bool keep)
{
    if (!floated)
        return;
    floated = false;
    if (keep)
    {
        for (int y = 0; y < sel_h; ++y)
            for (int x = 0; x < sel_w; ++x)
                plot(sel_x + x, sel_y + y, floating[y * sel_w + x]);
        commit();
    }
    else
    {
        memcpy(image, before, (uint32_t)(begin_w * begin_h) * 4u);
        img_w = begin_w;
        img_h = begin_h;
        begun = false;
        selected = false;
    }
    redraw();
}

static void finish_selection(void)
{
    drop_floating(true);
    selected = false;
    redraw();
}

static bool make_room(uint32_t **buffer)
{
    if (!*buffer)
        *buffer = new_memory(MAX_PIXELS * 4u);
    if (!*buffer)
        gui_alert("Paint", "There is not enough memory.");
    return *buffer != 0;
}

static void copy_selection(void)
{
    if (!selected || !make_room(&clip_pixels))
        return;
    clip_w = sel_w;
    clip_h = sel_h;
    for (int y = 0; y < sel_h; ++y)
        for (int x = 0; x < sel_w; ++x)
        {
            int ix = sel_x + x;
            int iy = sel_y + y;
            clip_pixels[y * sel_w + x] = floated ? floating[y * sel_w + x]
                                         : (ix >= 0 && iy >= 0 && ix < img_w && iy < img_h ? image[iy * img_w + ix]
                                                                                            : colors[1]);
        }
}

static void delete_selection(void)
{
    if (!selected)
        return;
    if (floated)
    {
        floated = false;
        commit();
    }
    else
    {
        begin();
        rectangle(sel_x, sel_y, sel_x + sel_w - 1, sel_y + sel_h - 1, 1, colors[1], colors[1], STYLE_FILLED);
        commit();
    }
    selected = false;
    redraw();
}

static void select_tool(int which);

static void paste(void)
{
    if (!clip_pixels || !clip_w || !make_room(&floating))
        return;
    drop_floating(true);
    select_tool(TOOL_SELECT);
    begin();
    sel_x = hscroll.first;
    sel_y = vscroll.first;
    sel_w = clip_w;
    sel_h = clip_h;
    memcpy(floating, clip_pixels, (uint32_t)(clip_w * clip_h) * 4u);
    selected = true;
    floated = true;
    redraw();
}

/* Pictures with a new size */

static void resized_picture(void)
{
    selected = false;
    update_scroll();
    commit();
    redraw();
}

static void crop(void)
{
    if (!selected)
        return;
    drop_floating(true);
    int x0 = clamp(sel_x, 0, img_w);
    int y0 = clamp(sel_y, 0, img_h);
    int x1 = clamp(sel_x + sel_w, 0, img_w);
    int y1 = clamp(sel_y + sel_h, 0, img_h);
    if (x1 <= x0 || y1 <= y0)
        return;
    begin();
    int w = x1 - x0;
    int h = y1 - y0;
    for (int y = 0; y < h; ++y)
        memmove(image + y * w, before + (y0 + y) * begin_w + x0, (uint32_t)w * 4u);
    img_w = w;
    img_h = h;
    resized_picture();
}

static void flip(bool across)
{
    drop_floating(true);
    begin();
    for (int y = 0; y < img_h; ++y)
        for (int x = 0; x < img_w; ++x)
            image[y * img_w + x] = across ? before[y * img_w + (img_w - 1 - x)] : before[(img_h - 1 - y) * img_w + x];
    selected = false;
    commit();
    redraw();
}

static void rotate(bool right)
{
    drop_floating(true);
    if (img_h > MAX_W || img_w > MAX_H)
    {
        gui_alert("Paint", "Turned, the picture would be larger than 1024 x 768.");
        return;
    }
    begin();
    int w = img_h;
    int h = img_w;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            image[y * w + x] = right ? before[(begin_h - 1 - x) * begin_w + y] : before[x * begin_w + (begin_w - 1 - y)];
    img_w = w;
    img_h = h;
    resized_picture();
}

static void recolor(bool gray)
{
    drop_floating(true);
    begin();
    for (int i = 0; i < img_w * img_h; ++i)
    {
        uint32_t c = image[i];
        if (gray)
        {
            uint32_t v = ((c >> 16 & 255u) * 77u + (c >> 8 & 255u) * 151u + (c & 255u) * 28u) >> 8;
            image[i] = v << 16 | v << 8 | v;
        }
        else
            image[i] = ~c & 0xFFFFFFu;
    }
    commit();
    redraw();
}

/* Size dialog */

static ui_widget_t size_widgets[16];
static ui_widget_t *width_spin;
static ui_widget_t *height_spin;
static ui_widget_t *ratio_check;
static bool scale_picture = true;
static bool keep_ratio = true;

static void width_changed(ui_widget_t *widget)
{
    if (keep_ratio && img_w)
        ui_set_value(height_spin, clamp((widget->value * img_h + img_w / 2) / img_w, 1, MAX_H));
}

static void height_changed(ui_widget_t *widget)
{
    if (keep_ratio && img_h)
        ui_set_value(width_spin, clamp((widget->value * img_w + img_h / 2) / img_h, 1, MAX_W));
}

static void ratio_changed(ui_widget_t *widget)
{
    keep_ratio = widget->value != 0;
}

static void how_changed(ui_widget_t *widget)
{
    scale_picture = widget->id == 0;
}

static void size_ok(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(1);
}

static void size_cancel(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(-1);
}

static void build_size(void)
{
    ui_label(16, 42, 80, "Width:");
    width_spin = ui_spin(100, 38, 130, 1, MAX_W, 1, img_w, width_changed);
    ui_label(240, 42, 60, "pixels")->flags |= UI_MUTED;
    ui_label(16, 76, 80, "Height:");
    height_spin = ui_spin(100, 72, 130, 1, MAX_H, 1, img_h, height_changed);
    ui_label(240, 76, 60, "pixels")->flags |= UI_MUTED;
    ratio_check = ui_check(16, 106, 260, "Keep the proportions", keep_ratio, ratio_changed);
    ui_radio(16, 136, 280, "Stretch the picture", 1, 0, scale_picture, how_changed);
    ui_radio(16, 162, 280, "Change the canvas only", 1, 1, !scale_picture, how_changed);
    ui_button(-232, -40, 100, "OK", size_ok)->flags |= UI_DEFAULT;
    ui_button(-116, -40, 100, "Cancel", size_cancel)->flags |= UI_CANCEL;
}

static void resize_dialog(void)
{
    drop_floating(true);
    if (ui_dialog("Picture size", 340, 240, size_widgets, 16, build_size) != 1)
        return;
    int w = width_spin->value;
    int h = height_spin->value;
    if (w == img_w && h == img_h)
        return;
    begin();
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            if (scale_picture)
                image[y * w + x] = before[(y * begin_h / h) * begin_w + x * begin_w / w];
            else
                image[y * w + x] = x < begin_w && y < begin_h ? before[y * begin_w + x] : colors[1];
        }
    img_w = w;
    img_h = h;
    resized_picture();
}

/* Files */

static void new_picture(int w, int h)
{
    img_w = w;
    img_h = h;
    for (int i = 0; i < w * h; ++i)
        image[i] = 0xFFFFFF;
    path[0] = '\0';
    selected = floated = false;
    begun = false;
    forget_history();
    saved_done = 0;
    hscroll.first = vscroll.first = 0;
    update_scroll();
    set_title();
    redraw();
}

static bool load(const char *file)
{
    gui_image_t picture;
    const char *error = image_load(file, &picture);
    if (error)
    {
        gui_alert("Paint", error);
        return false;
    }
    int w = picture.width;
    int h = picture.height;
    if (w > MAX_W || h > MAX_H)
    {
        /* Too big pictures shrink to fit, keeping their shape. */
        if (w * MAX_H > h * MAX_W)
        {
            h = clamp(h * MAX_W / w, 1, MAX_H);
            w = MAX_W;
        }
        else
        {
            w = clamp(w * MAX_H / h, 1, MAX_W);
            h = MAX_H;
        }
        image_scale(&picture, image, w, h, w);
    }
    else
        memcpy(image, picture.pixels, (uint32_t)(w * h) * 4u);
    bool shrunk = w != picture.width || h != picture.height;
    image_free(&picture);
    img_w = w;
    img_h = h;
    text_copy(path, file, sizeof(path));
    selected = floated = false;
    begun = false;
    forget_history();
    saved_done = shrunk ? -1 : 0;
    hscroll.first = vscroll.first = 0;
    update_scroll();
    set_title();
    redraw();
    if (shrunk)
        gui_alert("Paint", "The picture was larger than 1024 x 768, so it was made smaller to fit.");
    return true;
}

static void put16(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *at, uint32_t value)
{
    put16(at, value);
    put16(at + 2, value >> 16);
}

static bool save_to(const char *file)
{
    drop_floating(true);
    uint32_t stride = ((uint32_t)img_w * 3u + 3u) & ~3u;
    uint32_t size = 54u + stride * (uint32_t)img_h;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(size, 0, &address);
    if (shm < 0)
    {
        gui_alert("Paint", "There is not enough memory to save.");
        return false;
    }
    uint8_t *data = (uint8_t *)(uintptr_t)address;
    memset(data, 0, 54);
    data[0] = 'B';
    data[1] = 'M';
    put32(data + 2, size);
    put32(data + 10, 54);
    put32(data + 14, 40);
    put32(data + 18, (uint32_t)img_w);
    put32(data + 22, (uint32_t)img_h);
    put16(data + 26, 1);
    put16(data + 28, 24);
    put32(data + 34, stride * (uint32_t)img_h);
    put32(data + 38, 2835);
    put32(data + 42, 2835);
    for (int y = 0; y < img_h; ++y)
    {
        uint8_t *row = data + 54 + (uint32_t)(img_h - 1 - y) * stride;
        memset(row, 0, stride);
        for (int x = 0; x < img_w; ++x)
        {
            uint32_t c = image[y * img_w + x];
            row[x * 3] = (uint8_t)c;
            row[x * 3 + 1] = (uint8_t)(c >> 8);
            row[x * 3 + 2] = (uint8_t)(c >> 16);
        }
    }
    fat32_result_t result = app_api->write_file(file, data, size);
    (void)app_api->shm_unmap((uint32_t)shm);
    if (result != FAT32_OK)
    {
        char message[PATH_CAPACITY + 64];
        text_append(text_append(text_append(message, "Cannot save "), file), ": ");
        text_append(message + text_length(message), text_fs_error(result));
        gui_alert("Paint", message);
        return false;
    }
    text_copy(path, file, sizeof(path));
    saved_done = step_done;
    char folder[PATH_CAPACITY];
    text_copy(folder, file, sizeof(folder));
    path_parent(folder);
    gui_notify_files(folder);
    set_title();
    return true;
}

/* Paint writes BMP only: a picture opened from PNG, JPEG, GIF or WebP is saved under its name
   with .bmp, never over the file it came from */
static bool bmp_name(const char *file)
{
    unsigned length = text_length(file);
    return length > 4 && text_same_nocase(file + length - 4, ".BMP");
}

static bool save_as(void)
{
    char file[PATH_CAPACITY];
    text_copy(file, path[0] ? path : "/Pictures/DRAWING.BMP", sizeof(file));
    if (!bmp_name(file))
    {
        unsigned length = text_length(file), dot = length;
        while (dot > 0 && file[dot - 1] != '.' && file[dot - 1] != '/')
            --dot;
        if (dot > 1 && file[dot - 1] == '.')
            file[dot - 1] = '\0';
        if (text_length(file) + 5 < sizeof(file))
            text_append(file + text_length(file), ".bmp");
    }
    return ui_save_file("Save as", "BMP", file, sizeof(file)) && save_to(file);
}

static bool save(void)
{
    return path[0] && bmp_name(path) ? save_to(path) : save_as();
}

static ui_widget_t ask_widgets[8];

static void answer(ui_widget_t *widget)
{
    ui_dialog_end(widget->id);
}

static void build_ask(void)
{
    static char question[PATH_CAPACITY + 40];
    text_append(text_append(text_append(question, "Save the changes to "), path[0] ? path_name(path) : "Untitled"),
                "?");
    ui_label(16, 44, -16, question);
    ui_widget_t *w = ui_button(-348, -40, 100, "Save", answer);
    w->id = 1;
    w->flags |= UI_DEFAULT;
    ui_button(-232, -40, 100, "Don't save", answer)->id = 2;
    w = ui_button(-116, -40, 100, "Cancel", answer);
    w->id = -1;
    w->flags |= UI_CANCEL;
}

static bool may_leave(void)
{
    drop_floating(true);
    if (!is_modified())
        return true;
    int choice = ui_dialog("Paint", 380, 130, ask_widgets, 8, build_ask);
    if (choice == 1)
        return save();
    return choice == 2;
}

static void open_picture(void)
{
    if (!may_leave())
        return;
    char file[PATH_CAPACITY];
    text_copy(file, path[0] ? path : "/Pictures", sizeof(file));
    if (ui_open_file("Open", image_formats() ? "BMP,PNG,JPG,JPEG,GIF,WEBP" : "BMP", file, sizeof(file)))
        if (load(file))
            gui_recent_note(file); /* Start's Recent, as when Files opens it */
}

static void use_as_wallpaper(void)
{
    drop_floating(true);
    if ((is_modified() || !path[0]) && !save())
        return;
    text_copy(gui_settings.image, path, sizeof(gui_settings.image));
    gui_settings.wallpaper = WALLPAPER_IMAGE;
    if (settings_save())
        gui_notify_settings();
}

/* Tools and options */

static void select_tool(int which)
{
    if (which == tool)
        return;
    if (tool == TOOL_SELECT)
        finish_selection();
    if (which == TOOL_PICKER)
        last_tool = tool;
    tool = which;
    for (int i = 0; i < TOOL_COUNT; ++i)
        if (tool_widgets[i]->value != (i == tool))
            ui_set_value(tool_widgets[i], i == tool);
    ui_refresh(options);
    show_status();
}

static void tool_clicked(ui_widget_t *widget)
{
    select_tool(widget->id);
}

static bool uses_size(void)
{
    return tool == TOOL_BRUSH || tool == TOOL_ERASER || tool == TOOL_SPRAY || tool == TOOL_LINE ||
           tool == TOOL_TEXT || tool >= TOOL_RECT;
}

static bool uses_style(void)
{
    return tool >= TOOL_RECT;
}

#define OPTION_ROW 22

static void paint_options(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_soft_round(a.x, a.y, a.w, a.h, 8, theme->text, 14);
    if (uses_size())
        for (int i = 0; i < 5; ++i)
        {
            int y = a.y + 4 + i * OPTION_ROW;
            bool chosen = i == size_choice;
            if (chosen)
                gfx_soft_round(a.x + 3, y, a.w - 6, OPTION_ROW - 2, 6, theme->accent, 255);
            uint32_t ink = chosen ? theme->on_accent : theme->text;
            if (tool == TOOL_TEXT)
            {
                char label[4] = {(char)('1' + i), 'x', '\0', '\0'};
                gfx_text(a.x + (a.w - 16) / 2, y + 2, label, ink);
            }
            else
            {
                int t = sizes[i] > 9 ? 9 : sizes[i];
                gfx_fill(a.x + 8, y + (OPTION_ROW - 2 - t) / 2, a.w - 16, t, ink);
            }
        }
    if (uses_style())
        for (int i = 0; i < 3; ++i)
        {
            int y = a.y + 4 + 5 * OPTION_ROW + 6 + i * OPTION_ROW;
            bool chosen = i == style;
            if (chosen)
                gfx_soft_round(a.x + 3, y, a.w - 6, OPTION_ROW - 2, 6, theme->accent, 255);
            int bx = a.x + 12;
            int bw = a.w - 24;
            if (i != STYLE_OUTLINE)
                gfx_fill(bx, y + 4, bw, OPTION_ROW - 10, i == STYLE_BOTH ? 0x9098A8 : (chosen ? theme->on_accent : theme->text));
            if (i != STYLE_FILLED)
                gfx_frame(bx, y + 4, bw, OPTION_ROW - 10, chosen ? theme->on_accent : theme->text);
        }
}

static void mouse_options(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    (void)x;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE)
        return;
    int row = (y - 4) / OPTION_ROW;
    if (uses_size() && row >= 0 && row < 5)
        size_choice = row;
    int style_row = (y - 4 - 5 * OPTION_ROW - 6) / OPTION_ROW;
    if (uses_style() && y >= 4 + 5 * OPTION_ROW + 6 && style_row >= 0 && style_row < 3)
        style = style_row;
    ui_refresh(options);
}

#define SWATCH 16
#define SWATCH_GAP 3

static void paint_colors(ui_widget_t *widget)
{
    rect_t a = widget->area;
    /* The second color behind the first. */
    gfx_fill(a.x + 22, a.y + 16, 22, 22, colors[1]);
    gfx_frame(a.x + 22, a.y + 16, 22, 22, theme->text);
    gfx_fill(a.x + 10, a.y + 6, 22, 22, colors[0]);
    gfx_frame(a.x + 10, a.y + 6, 22, 22, theme->text);
    for (int i = 0; i < 28; ++i)
    {
        int x = a.x + 60 + (i % 14) * (SWATCH + SWATCH_GAP);
        int y = a.y + 6 + (i / 14) * (SWATCH + SWATCH_GAP);
        gfx_fill(x, y, SWATCH, SWATCH, palette[i]);
        gfx_frame(x, y, SWATCH, SWATCH, theme->button_edge);
    }
    gfx_text(a.x + 60 + 14 * (SWATCH + SWATCH_GAP) + 10, a.y + 6, "Left: first color", theme->muted);
    gfx_text(a.x + 60 + 14 * (SWATCH + SWATCH_GAP) + 10, a.y + 24, "Right: second", theme->muted);
}

static void mouse_colors(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    /* The color wells open the color dialog when the button is let go over the well it was
       pressed on. */
    static int held_well = -1;
    int well = x >= 0 && x < 50 ? (x >= 22 && y >= 28 ? 1 : 0) : -1;
    if (event == UI_MOUSE_RELEASE)
    {
        bool same = well >= 0 && well == held_well;
        held_well = -1;
        if (same)
        {
            uint32_t color = colors[well];
            if (ui_pick_color(well ? "Second color" : "First color", &color))
                colors[well] = color;
            ui_refresh(colors_widget);
        }
        return;
    }
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE && event != UI_MOUSE_RIGHT)
        return;
    int which = event == UI_MOUSE_RIGHT ? 1 : 0;
    if (x < 50)
    {
        held_well = event == UI_MOUSE_PRESS ? well : -1;
        return;
    }
    int column = (x - 60) / (SWATCH + SWATCH_GAP);
    int row = (y - 6) / (SWATCH + SWATCH_GAP);
    if (x < 60 || column < 0 || column >= 14 || row < 0 || row > 1)
        return;
    int index = row * 14 + column;
    if (event == UI_MOUSE_DOUBLE)
    {
        uint32_t color = palette[index];
        if (ui_pick_color("Edit the color", &color))
            palette[index] = color;
    }
    colors[which] = palette[index];
    ui_refresh(colors_widget);
}

/* The canvas */

static uint32_t line_buffer[MAX_W * 8 + 16];

static void blit_scaled(const uint32_t *source, int source_w, int sx, int sy, int count_w, int count_h, int x, int y)
{
    for (int row = 0; row < count_h; ++row)
    {
        rect_t band = {x, y + row * zoom, count_w * zoom, zoom};
        if (!gfx_visible(&band))
            continue;
        const uint32_t *line = source + (sy + row) * source_w + sx;
        if (zoom == 1)
        {
            gfx_blit(x, y + row, line, count_w, 1, count_w);
            continue;
        }
        for (int i = 0; i < count_w; ++i)
            for (int k = 0; k < zoom; ++k)
                line_buffer[i * zoom + k] = line[i];
        for (int k = 0; k < zoom; ++k)
            gfx_blit(x, y + row * zoom + k, line_buffer, count_w * zoom, 1, count_w * zoom);
    }
}

static void dashed_frame(int x, int y, int w, int h)
{
    for (int i = 0; i < w; ++i)
    {
        uint32_t c = (i / 4) % 2 ? 0xFFFFFF : 0x000000;
        gfx_fill(x + i, y, 1, 1, c);
        gfx_fill(x + i, y + h - 1, 1, 1, c);
    }
    for (int i = 0; i < h; ++i)
    {
        uint32_t c = (i / 4) % 2 ? 0xFFFFFF : 0x000000;
        gfx_fill(x, y + i, 1, 1, c);
        gfx_fill(x + w - 1, y + i, 1, 1, c);
    }
}

static void paint_canvas(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->panel);
    int sx = hscroll.first;
    int sy = vscroll.first;
    int count_w = img_w - sx;
    int count_h = img_h - sy;
    int room_w = (view_w() + PAD_RIGHT + zoom - 1) / zoom;
    int room_h = (view_h() + PAD_BOTTOM + zoom - 1) / zoom;
    count_w = count_w < room_w ? count_w : room_w;
    count_h = count_h < room_h ? count_h : room_h;
    int x0 = a.x + PAD_LEFT;
    int y0 = a.y + PAD_TOP;
    gfx_fill(x0 + 3, y0 + 3, count_w * zoom, count_h * zoom, theme->line);
    blit_scaled(image, img_w, sx, sy, count_w, count_h, x0, y0);
    if (floated)
    {
        /* The visible part of the floating pixels. */
        int fx0 = sel_x > sx ? sel_x : sx;
        int fy0 = sel_y > sy ? sel_y : sy;
        int fx1 = sel_x + sel_w < sx + count_w ? sel_x + sel_w : sx + count_w;
        int fy1 = sel_y + sel_h < sy + count_h ? sel_y + sel_h : sy + count_h;
        if (fx1 > fx0 && fy1 > fy0)
            blit_scaled(floating, sel_w, fx0 - sel_x, fy0 - sel_y, fx1 - fx0, fy1 - fy0, screen_x(fx0), screen_y(fy0));
    }
    if (grid && zoom >= 4)
    {
        for (int i = 0; i <= count_w; ++i)
            gfx_blend(x0 + i * zoom, y0, 1, count_h * zoom, 0x808080, 90);
        for (int i = 0; i <= count_h; ++i)
            gfx_blend(x0, y0 + i * zoom, count_w * zoom, 1, 0x808080, 90);
    }
    if (selected)
        dashed_frame(screen_x(sel_x) - 1, screen_y(sel_y) - 1, sel_w * zoom + 2, sel_h * zoom + 2);
    /* The size of round tools under the pointer. */
    if (point_x >= 0 && drawing < 0 && (tool == TOOL_BRUSH || tool == TOOL_ERASER) && sizes[size_choice] > 1)
    {
        int s = sizes[size_choice];
        gfx_frame(screen_x(point_x - s / 2), screen_y(point_y - s / 2), s * zoom, s * zoom, 0x808080);
    }
}

static uint32_t pick(int x, int y)
{
    return x >= 0 && y >= 0 && x < img_w && y < img_h ? image[y * img_w + x] : colors[0];
}

static void shape_preview(int x, int y)
{
    memcpy(image, before, (uint32_t)(img_w * img_h) * 4u);
    uint32_t ink = colors[drawing];
    uint32_t inside = colors[1 - drawing];
    int size = sizes[size_choice];
    bool shift = (gui_mods() & KEY_MOD_SHIFT) != 0;
    if (shift && tool != TOOL_LINE)
    {
        /* Squares and circles. */
        int dx = x - start_x;
        int dy = y - start_y;
        int side = (dx < 0 ? -dx : dx) < (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
        x = start_x + (dx < 0 ? -side : side);
        y = start_y + (dy < 0 ? -side : side);
    }
    switch (tool)
    {
    case TOOL_LINE:
        line_to(start_x, start_y, x, y, size, ink, false);
        break;
    case TOOL_RECT:
        rectangle(start_x, start_y, x, y, size, ink, inside, style);
        break;
    case TOOL_ELLIPSE:
        round_shape(start_x, start_y, x, y, -1, size, ink, inside, style);
        break;
    case TOOL_ROUNDED:
        round_shape(start_x, start_y, x, y, 8 + size, size, ink, inside, style);
        break;
    default:
        break;
    }
}

static void put_text(int x, int y, uint32_t color)
{
    char words[80] = "";
    if (!gui_prompt("Text", "Text to put on the picture:", words, sizeof(words)) || !words[0])
        return;
    begin();
    gfx_draw_into(image, img_w, img_h);
    int scale = size_choice + 1;
    if (scale == 1)
        gfx_text(x, y, words, color);
    else
        gfx_text_scaled(x, y, words, scale, color);
    commit();
    redraw();
}

static void press_at(int x, int y, int button)
{
    drawing = button;
    start_x = last_x = x;
    start_y = last_y = y;
    uint32_t ink = colors[button];
    switch (tool)
    {
    case TOOL_SELECT:
        drawing = -1;
        if (selected && x >= sel_x && y >= sel_y && x < sel_x + sel_w && y < sel_y + sel_h && make_room(&floating))
        {
            lift();
            if (gui_mods() & KEY_MOD_CTRL)
            {
                /* Ctrl leaves a copy behind. */
                for (int iy = 0; iy < sel_h; ++iy)
                    for (int ix = 0; ix < sel_w; ++ix)
                        plot(sel_x + ix, sel_y + iy, floating[iy * sel_w + ix]);
            }
            moving = true;
            grab_x = x - sel_x;
            grab_y = y - sel_y;
        }
        else
        {
            drop_floating(true);
            selected = false;
            selecting = true;
            sel_x = clamp(x, 0, img_w - 1);
            sel_y = clamp(y, 0, img_h - 1);
            sel_w = sel_h = 1;
            selected = true;
        }
        break;
    case TOOL_PENCIL:
        begin();
        plot(x, y, ink);
        break;
    case TOOL_BRUSH:
        begin();
        stamp(x, y, sizes[size_choice], ink, false);
        break;
    case TOOL_ERASER:
        begin();
        stamp(x, y, sizes[size_choice] + 2, colors[1 - button], true);
        break;
    case TOOL_FILL:
        begin();
        flood(x, y, ink);
        commit();
        drawing = -1;
        break;
    case TOOL_PICKER:
        colors[button] = pick(x, y);
        ui_refresh(colors_widget);
        drawing = -1;
        select_tool(last_tool);
        break;
    case TOOL_SPRAY:
        begin();
        spray_at(x, y, ink);
        break;
    case TOOL_TEXT:
        drawing = -1;
        put_text(x, y, ink);
        break;
    default:
        begin();
        shape_preview(x, y);
        break;
    }
    redraw();
}

static void drag_to(int x, int y)
{
    if (tool == TOOL_SELECT)
    {
        if (moving)
        {
            sel_x = x - grab_x;
            sel_y = y - grab_y;
        }
        else if (selecting)
        {
            int x0 = clamp(start_x, 0, img_w - 1);
            int y0 = clamp(start_y, 0, img_h - 1);
            int x1 = clamp(x, 0, img_w - 1);
            int y1 = clamp(y, 0, img_h - 1);
            order(&x0, &x1);
            order(&y0, &y1);
            sel_x = x0;
            sel_y = y0;
            sel_w = x1 - x0 + 1;
            sel_h = y1 - y0 + 1;
        }
        redraw();
        return;
    }
    if (drawing < 0)
        return;
    uint32_t ink = colors[drawing];
    switch (tool)
    {
    case TOOL_PENCIL:
        line_to(last_x, last_y, x, y, 1, ink, false);
        break;
    case TOOL_BRUSH:
        line_to(last_x, last_y, x, y, sizes[size_choice], ink, false);
        break;
    case TOOL_ERASER:
        line_to(last_x, last_y, x, y, sizes[size_choice] + 2, colors[1 - drawing], true);
        break;
    case TOOL_SPRAY:
        spray_at(x, y, ink);
        break;
    case TOOL_LINE:
    case TOOL_RECT:
    case TOOL_ELLIPSE:
    case TOOL_ROUNDED:
        shape_preview(x, y);
        break;
    default:
        break;
    }
    last_x = x;
    last_y = y;
    redraw();
}

static void release_at(void)
{
    if (tool == TOOL_SELECT)
    {
        selecting = false;
        moving = false;
        clip_selection();
        redraw();
        return;
    }
    if (drawing < 0)
        return;
    drawing = -1;
    commit();
    redraw();
}

static void set_zoom(int level, int px, int py);
static void zoom_step(int direction, int px, int py);

static void canvas_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    int px;
    int py;
    to_picture(x, y, &px, &py);
    switch (event)
    {
    case UI_MOUSE_PRESS:
    case UI_MOUSE_DOUBLE:
        press_at(px, py, 0);
        break;
    case UI_MOUSE_RIGHT:
        if (tool == TOOL_SELECT)
        {
            static gui_menu_item_t items[] = {{"Cut", 0}, {"Copy", 0}, {"Paste", 0}, {"Delete", 0},
                                              {"Crop to selection", MENU_SEPARATOR}, {"Select all", 0}};
            for (int i = 0; i < 6; ++i)
                items[i].flags = (i == 4 ? MENU_SEPARATOR : 0) |
                                 ((i == 0 || i == 1 || i == 3 || i == 4) && !selected ? MENU_DISABLED : 0) |
                                 (i == 2 && !clip_w ? MENU_DISABLED : 0);
            int choice = gui_menu(widget->area.x + x, widget->area.y + y, items, 6);
            if (choice == 0)
            {
                copy_selection();
                delete_selection();
            }
            else if (choice == 1)
                copy_selection();
            else if (choice == 2)
                paste();
            else if (choice == 3)
                delete_selection();
            else if (choice == 4)
                crop();
            else if (choice == 5)
            {
                drop_floating(true);
                selected = true;
                sel_x = sel_y = 0;
                sel_w = img_w;
                sel_h = img_h;
                redraw();
            }
            break;
        }
        press_at(px, py, 1);
        break;
    case UI_MOUSE_DRAG:
    case UI_MOUSE_RIGHT_DRAG:
        point_x = px;
        point_y = py;
        drag_to(px, py);
        break;
    case UI_MOUSE_RELEASE:
    case UI_MOUSE_RIGHT_UP:
        release_at();
        break;
    case UI_MOUSE_MOVE:
        point_x = px;
        point_y = py;
        if (tool == TOOL_BRUSH || tool == TOOL_ERASER)
            ui_refresh(canvas);
        show_status();
        break;
    case UI_MOUSE_LEAVE:
        point_x = point_y = -1;
        ui_refresh(canvas);
        show_status();
        break;
    case UI_MOUSE_WHEEL:
        if (gui_mods() & KEY_MOD_CTRL)
            zoom_step(-x, point_x, point_y);
        else if (scroll_by(gui_mods() & KEY_MOD_SHIFT ? &hscroll : &vscroll, x * 16 / zoom + (x > 0 ? 1 : -1)))
            redraw();
        break;
    default:
        break;
    }
}

static void zoom_step(int direction, int px, int py)
{
    static const int levels[] = {1, 2, 3, 4, 6, 8};
    int index = 0;
    while (index < 5 && levels[index] < zoom)
        ++index;
    set_zoom(levels[clamp(index + direction, 0, 5)], px, py);
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(canvas);
}

/* Commands */

/* Keeps the picture point px, py where it was on the screen; -1 keeps the middle of the view. */
static void set_zoom(int level, int px, int py)
{
    if (px < 0 || py < 0 || px >= img_w || py >= img_h)
    {
        px = hscroll.first + hscroll.visible / 2;
        py = vscroll.first + vscroll.visible / 2;
    }
    int from_x = px - hscroll.first;
    int from_y = py - vscroll.first;
    int old = zoom;
    zoom = clamp(level, 1, 8);
    hscroll.first = px - from_x * old / zoom;
    vscroll.first = py - from_y * old / zoom;
    update_scroll();
    redraw();
}

static void quit(void)
{
    if (may_leave())
        gui_quit();
}

static gui_menu_item_t file_items[] = {{"New\tCtrl+N", 0},    {"Open...\tCtrl+O", 0},
                                       {"Save\tCtrl+S", 0},   {"Save as...", 0},
                                       {"Set as wallpaper", MENU_SEPARATOR}, {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t edit_items[] = {{"Undo\tCtrl+Z", 0},       {"Redo\tCtrl+Y", 0},
                                       {"Cut\tCtrl+X", MENU_SEPARATOR}, {"Copy\tCtrl+C", 0},
                                       {"Paste\tCtrl+V", 0},      {"Delete\tDel", 0},
                                       {"Select all\tCtrl+A", MENU_SEPARATOR}, {"Crop to selection", 0}};
static gui_menu_item_t image_items[] = {{"Flip across", 0},          {"Flip upside down", 0},
                                        {"Turn left", MENU_SEPARATOR}, {"Turn right", 0},
                                        {"Invert colors\tCtrl+I", MENU_SEPARATOR}, {"Gray colors", 0},
                                        {"Size...\tCtrl+E", MENU_SEPARATOR}, {"Clear\tCtrl+Del", 0}};
static gui_menu_item_t view_items[] = {{"Zoom in\tCtrl++", 0},      {"Zoom out\tCtrl+-", 0},
                                       {"Actual size\tCtrl+0", 0}, {"Grid at 400% and more\tCtrl+G", MENU_SEPARATOR}};
static gui_menu_item_t help_items[] = {{"About Paint", 0}};
static const ui_menu_t menus[] = {{"File", file_items, 6},
                                  {"Edit", edit_items, 8},
                                  {"Image", image_items, 8},
                                  {"View", view_items, 4},
                                  {"Help", help_items, 1}};

static void set_flag(gui_menu_item_t *item, uint32_t flag, bool on)
{
    item->flags = on ? item->flags | flag : item->flags & ~flag;
}

static void command(int menu, int item)
{
    switch (menu * 100 + item)
    {
    case 0:
        if (may_leave())
            new_picture(640, 480);
        break;
    case 1: open_picture(); break;
    case 2: (void)save(); break;
    case 3: (void)save_as(); break;
    case 4: use_as_wallpaper(); break;
    case 5: quit(); break;
    case 100: undo(); break;
    case 101: redo(); break;
    case 102: copy_selection(); delete_selection(); break;
    case 103: copy_selection(); break;
    case 104: paste(); break;
    case 105: delete_selection(); break;
    case 106:
        select_tool(TOOL_SELECT);
        drop_floating(true);
        selected = true;
        sel_x = sel_y = 0;
        sel_w = img_w;
        sel_h = img_h;
        redraw();
        break;
    case 107: crop(); break;
    case 200: flip(true); break;
    case 201: flip(false); break;
    case 202: rotate(false); break;
    case 203: rotate(true); break;
    case 204: recolor(false); break;
    case 205: recolor(true); break;
    case 206: resize_dialog(); break;
    case 207:
        drop_floating(true);
        begin();
        for (int i = 0; i < img_w * img_h; ++i)
            image[i] = colors[1];
        selected = false;
        commit();
        redraw();
        break;
    case 300: zoom_step(1, -1, -1); break;
    case 301: zoom_step(-1, -1, -1); break;
    case 302: set_zoom(1, -1, -1); break;
    case 303:
        grid = !grid;
        redraw();
        break;
    case 400:
        gui_alert("About Paint", "Paint draws on pictures of up to 1024 x 768: it opens BMP, PNG, JPEG, GIF and WebP and saves 24-bit BMP. Keys: S select, "
                                 "P pencil, B brush, E eraser, F fill, K pick, A spray, T text, L line, "
                                 "R rectangle, O ellipse, U rounded. Shift draws squares and circles.");
        break;
    default:
        break;
    }
}

static void menu_chosen(ui_widget_t *widget)
{
    bool chosen = selected;
    set_flag(&edit_items[0], MENU_DISABLED, !step_done && !floated);
    set_flag(&edit_items[1], MENU_DISABLED, step_done == step_count);
    for (int i = 2; i <= 5; ++i)
        set_flag(&edit_items[i], MENU_DISABLED, i != 4 ? !chosen : !clip_w);
    set_flag(&edit_items[7], MENU_DISABLED, !chosen);
    set_flag(&view_items[3], MENU_CHECKED, grid);
    command(widget->value, widget->id);
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & KEY_MOD_ALT)
        return;
    if (mods & KEY_MOD_CTRL)
    {
        switch (key)
        {
        case 'n': command(0, 0); break;
        case 'o': command(0, 1); break;
        case 's': command(0, 2); break;
        case 'z': command(1, 0); break;
        case 'y': command(1, 1); break;
        case 'x': command(1, 2); break;
        case 'c': command(1, 3); break;
        case 'v': command(1, 4); break;
        case 'a': command(1, 6); break;
        case 'i': command(2, 4); break;
        case 'e': command(2, 6); break;
        case KEY_DELETE: command(2, 7); break;
        case '+':
        case '=': command(3, 0); break;
        case '-': command(3, 1); break;
        case '0': command(3, 2); break;
        case 'g': command(3, 3); break;
        default: break;
        }
        return;
    }
    if (key == KEY_DELETE)
    {
        delete_selection();
        return;
    }
    if (key == 27)
    {
        finish_selection();
        return;
    }
    if (floated || selected)
    {
        int dx = key == KEY_LEFT ? -1 : key == KEY_RIGHT ? 1 : 0;
        int dy = key == KEY_UP ? -1 : key == KEY_DOWN ? 1 : 0;
        if ((dx || dy) && make_room(&floating))
        {
            lift();
            sel_x += dx;
            sel_y += dy;
            redraw();
            return;
        }
    }
    for (int i = 0; i < TOOL_COUNT; ++i)
        if (key == tool_keys[i])
            select_tool(i);
}

static void resized(void)
{
    update_scroll();
    redraw();
}

static void closing(void)
{
    quit();
}

static void dropped(const gui_drop_t *drop)
{
    char folder[PATH_CAPACITY];
    char name[PATH_CAPACITY];
    char file[PATH_CAPACITY];
    const char *rest = drop->kind == GUI_ITEMS_FILES ? items_next(drop->data, folder, sizeof(folder)) : 0;
    if (!rest || !items_next(rest, name, sizeof(name)) || !path_child(file, folder, name))
        return;
    if (may_leave())
        (void)load(file);
}

static void tick(uint32_t now)
{
    (void)now;
    /* The spray keeps spraying while the button is held still. */
    if (tool == TOOL_SPRAY && drawing >= 0)
    {
        spray_at(last_x, last_y, colors[drawing]);
        ui_refresh(canvas);
    }
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    image = new_memory(MAX_PIXELS * 4u);
    before = new_memory(MAX_PIXELS * 4u);
    history = new_memory(HISTORY_WORDS * 4u);
    stack = new_memory(STACK_LIMIT * 4u);
    if (!image || !before || !history || !stack)
        return 1;
    gui_spec_t spec = {.title = "Paint",
                       .width = 760,
                       .height = 520,
                       .min_width = 480,
                       .min_height = 360,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 5, menu_chosen);
    int top = GUI_TOP_ROW + 8;
    int options_h = 5 * OPTION_ROW + 6 + 3 * OPTION_ROW + 8;
    canvas = ui_canvas(0, 0, -SCROLLBAR_WIDTH, -(UI_STATUS_HEIGHT + SCROLLBAR_WIDTH), paint_canvas, canvas_mouse);
    vbar = ui_scrollbar(-SCROLLBAR_WIDTH, GUI_TOP_ROW, SCROLLBAR_WIDTH, -(UI_STATUS_HEIGHT + SCROLLBAR_WIDTH), &vscroll,
                        false, scrolled);
    hbar = ui_scrollbar(0, -(UI_STATUS_HEIGHT + SCROLLBAR_WIDTH), -SCROLLBAR_WIDTH, SCROLLBAR_WIDTH, &hscroll, true,
                        scrolled);
    /* The tools on a glass card at the left, the colors on one at the bottom */
    (void)ui_bar(8, top - 4, TOOLBOX_W, 6 * 28 + 6 + options_h + 12);
    int palette_y = -(UI_STATUS_HEIGHT + SCROLLBAR_WIDTH + PALETTE_H + 4);
    (void)ui_bar(8 + TOOLBOX_W + 8, palette_y, 60 + 14 * (SWATCH + SWATCH_GAP) + 8, PALETTE_H - 4);
    ui_icon_t *icons[TOOL_COUNT];
    for (int i = 0; i < TOOL_COUNT; ++i)
        icons[i] = &tool_icons[i];
    char icon_path[PATH_CAPACITY];
    gui_icon_path(icon_path, "PAINT.ICN");
    ui_icons_read(icon_path, tool_icon_names, icons, TOOL_COUNT);
    for (int i = 0; i < TOOL_COUNT; ++i)
    {
        ui_widget_t *w = ui_tool(10 + (i % 2) * 28, top + (i / 2) * 28, &tool_icons[i], tool_names[i], tool_clicked);
        w->flags |= UI_FLOAT;
        w->id = i;
        w->flags |= UI_TOGGLE;
        w->value = i == tool;
        tool_widgets[i] = w;
    }
    options = ui_canvas(14, top + 6 * 28 + 6, 52, options_h, paint_options, mouse_options);
    options->flags |= UI_FLOAT;
    colors_widget = ui_canvas(8 + TOOLBOX_W + 8, palette_y - 2, 60 + 14 * (SWATCH + SWATCH_GAP) + 8, PALETTE_H - 4,
                              paint_colors, mouse_colors);
    colors_widget->flags |= UI_FLOAT;
    status = ui_status(status_text);
    status->items = status_items;
    status->count = 3;
    new_picture(640, 480);
    const char *argument = text_arguments();
    char file[PATH_CAPACITY];
    if (argument[0] && path_normalize("/", argument, file))
        (void)load(file);
    ui_run(&(gui_handlers_t){.key = key,
                             .resize = resized,
                             .close = closing,
                             .drop = dropped,
                             .tick = tick,
                             .tick_ms = 50});
    return 0;
}
