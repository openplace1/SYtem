#include "lib/region.h"
#include "gui.h"

/* /GUI/Core/Clips.bin: the clipboard history (Win+V). The compositor keeps the last texts
   copied, in memory only (GUI_REQ_CLIP_ITEM answers with one of them), and starts this panel
   with the id of the window that had the keys. The newest is at the top; the arrows or the
   mouse choose and Enter or a click puts that text on the clipboard (GUI_REQ_CLIP_PASTE) and
   types it into the window as the emoji panel does (GUI_REQ_TEXT, in pieces).
   Delete forgets all of them (GUI_REQ_CLIP_FORGET). Esc or a click outside closes. */

#define WIDTH 360
#define PAD 10
#define ROW_H (2 * FONT_HEIGHT + 14)
#define HEAD_H 34

static gui_clip_t items[GUI_CLIP_KEPT];
static int count;
static int asked;     /* the item asked for now; count once all came */
static bool complete; /* all answers are here */
static int chosen;
static int hover = -1;
static uint32_t target;
static bool closing; /* sent; it ends when the compositor answers, after it took them */
static int left, top; /* where the panel is; it fits its texts once they are here */

static void ask(int index)
{
    gui_command_t request = {.type = GUI_REQ_CLIP_ITEM, .window = gui_window(), .command = (uint32_t)index};
    (void)gui_send(&request, sizeof(request));
}

static rect_t row_rect(int index)
{
    return (rect_t){PAD, HEAD_H + index * ROW_H, WIDTH - 2 * PAD, ROW_H - 4};
}

/* The first line of a text and how many lines follow */
static void first_line(const char *text, char *line, unsigned capacity, int *more)
{
    unsigned at = 0;
    while (*text == '\n' || *text == '\r' || *text == ' ')
        ++text;
    for (; text[at] && text[at] != '\n' && text[at] != '\r' && at + 1 < capacity; ++at)
        line[at] = text[at] == '\t' ? ' ' : text[at];
    line[at] = '\0';
    *more = 0;
    for (const char *c = text + at; *c; ++c)
        if (*c == '\n')
            ++*more;
}

static void paint(void)
{
    int width = gui_width(), height = gui_height();
    gfx_fill(0, 0, width, height, theme->field);
    gfx_soft_edge(0, 0, width, height, 12, theme->button_edge, 255);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(PAD + 4, 10, tr("Clipboard history"), theme->text);
    (void)gfx_font(font);
    const char *hint = tr("Delete clears");
    gfx_text(width - PAD - 4 - gfx_text_width(hint), 10, hint, theme->muted);
    if (complete && !count)
    {
        gfx_text_fit(PAD + 4, HEAD_H + 8, tr("Copied texts appear here."), width - 2 * PAD - 8, theme->muted);
        return;
    }
    for (int i = 0; i < count; ++i)
    {
        rect_t row = row_rect(i);
        bool lit = i == chosen;
        if (lit || i == hover)
            gfx_soft_round(row.x, row.y, row.w, row.h, 9, lit ? theme->accent : theme->text, lit ? 255 : 18);
        uint32_t ink = lit ? theme->on_accent : theme->text;
        char line[96];
        int more = 0;
        first_line(items[i].data, line, sizeof(line), &more);
        gfx_text_fit(row.x + 10, row.y + 6, line, row.w - 20, ink);
        char detail[48];
        if (more)
            (void)text_append_number(text_append(text_append(detail, tr("Line count")), ": "), (uint32_t)more + 1);
        else
            (void)text_append(detail, tr("one line"));
        gfx_text_fit(row.x + 10, row.y + 8 + FONT_HEIGHT, detail, row.w - 20, lit ? ink : theme->muted);
    }
}

static void choose(int index)
{
    if (index < 0 || index >= count)
        return;
    gui_command_t request = {.type = GUI_REQ_CLIP_PASTE, .window = target, .command = (uint32_t)index};
    (void)gui_send(&request, sizeof(request));
    for (const char *text = items[index].data; *text && target;)
    {
        gui_text_t piece = {.type = GUI_REQ_TEXT, .window = target};
        unsigned length = 0;
        while (text[length] && length + 1 < GUI_TEXT_CAPACITY)
            ++length;
        while (length && text[length] && ((unsigned char)text[length] & 0xC0u) == 0x80u)
            --length; /* a piece ends between letters */
        if (!length)
            break;
        for (unsigned i = 0; i < length; ++i)
            piece.text[i] = text[i];
        (void)gui_send(&piece, sizeof(piece));
        text += length;
    }
    /* the compositor checks the sender of each request: it has to be running still */
    closing = true;
    ask(0);
}

static void forget(void)
{
    gui_header_t request = {.type = GUI_REQ_CLIP_FORGET, .window = gui_window()};
    (void)gui_send(&request, sizeof(request));
    count = 0;
    chosen = 0;
    gui_refresh();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == 27)
        gui_quit();
    else if (key == '\n' || key == '\r')
        choose(chosen);
    else if (key == KEY_DELETE)
        forget();
    else if ((key == KEY_DOWN || key == KEY_UP) && count)
    {
        chosen = (chosen + (key == KEY_DOWN ? 1 : count - 1)) % count;
        gui_refresh();
    }
}

static int row_at(int x, int y)
{
    for (int i = 0; i < count; ++i)
    {
        rect_t row = row_rect(i);
        if (rect_contains(&row, x, y))
            return i;
    }
    return -1;
}

static void move(int x, int y)
{
    int now = row_at(x, y);
    if (now != hover)
    {
        hover = now;
        gui_refresh();
    }
}

static void release(int x, int y)
{
    int index = row_at(x, y);
    if (index >= 0)
        choose(index);
}

/* The answers come one by one: GUI_EVT_CLIP with the item, empty past the last */
static void clipboard(const gui_clip_t *clip)
{
    if (closing)
        gui_quit();
    if (complete || closing)
        return;
    if (clip->mode != GUI_CLIP_EMPTY && clip->data[0] && count < GUI_CLIP_KEPT)
    {
        items[count++] = *clip;
        if (++asked < GUI_CLIP_KEPT)
        {
            ask(asked);
            return;
        }
    }
    complete = true;
    gui_geometry(left, top, WIDTH, HEAD_H + (count ? count : 1) * ROW_H + PAD);
    gui_refresh();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    const char *argument = text_arguments();
    uint32_t window = 0;
    if (argument)
        (void)text_parse_number(argument, &window);
    target = window;
    gui_info_t info;
    app_api->gui_info(&info);
    int height = HEAD_H + GUI_CLIP_KEPT * ROW_H + PAD;
    gui_spec_t spec = {.title = "Clipboard history",
                       .width = WIDTH,
                       .height = height,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | WINDOW_ROUNDED,
                       .x = left = ((int)info.width - WIDTH) / 2,
                       .y = top = ((int)info.height - height) / 3};
    if (!gui_open(&spec))
        return 1;
    ask(0);
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .move = move,
                              .release = release,
                              .clipboard = clipboard});
    return 0;
}
