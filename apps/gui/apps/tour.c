#include "lib/region.h"
#include "gui.h"

/* /GUI/Apps/Tour.bin: a short tour of the desktop in six cards, each with a drawn picture of
   what it tells about (Start and search, windows, desktops and the clipboard, quick settings,
   SYStore and Setup). The welcome after an installation leaves /System/TOUR.TXT, so the first
   desktop of the new account starts it ("Tour.bin first"); closing it removes the file. Start
   lists it, so it can be taken again. Keys: Right or Enter next, Left back, Esc closes. */

#define WIDTH 600
#define HEIGHT 470
#define PAD 24
#define PICTURE_Y (GUI_TOP_ROW + 8)
#define PICTURE_H 200
#define BUTTON_H 36
#define SLIDE_MS 260u
#define MARKER "/System/TOUR.TXT"
#define STORE "/GUI/Apps/Store.bin"

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Tour",
    .keys = "bdwy",
    .colors = {0x2F6FEBu, 0x1F4FB8u, 0xFFFFFFu, 0xFFC93Cu},
    .pixels = {
        "                                ",
        "                                ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbwwbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbwwwwbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbwwwwwwbbbbbbbbbbb  ",
        "  bbbbbbbbbbwwwwwwwwbbbbbbbbbb  ",
        "  bbbbbbbbbwwwwyywwwwbbbbbbbbb  ",
        "  bbbbbbbbbwwwyyyywwwbbbbbbbbb  ",
        "  bbbbbbbbbwwwyyyywwwbbbbbbbbb  ",
        "  bbbbbbbbbwwwwyywwwwbbbbbbbbb  ",
        "  bbbbbbbbbbwwwwwwwwbbbbbbbbbb  ",
        "  bbbbbbbbbbbwwwwwwbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbwwwwbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbwwbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbdddddddddddddbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbdddddddddbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

typedef struct
{
    const char *title;
    const char *text;
    uint32_t top, bottom; /* the picture's gradient */
} page_t;

static const page_t pages[] = {
    {"Welcome to SYtem", "A short tour of five things worth knowing. It takes a minute, and Esc closes it at any time.",
     0x3B82F6u, 0x1E3A8Au},
    {"Start and search",
     "The Start button (or the Win key) opens your programs: just type to find one. Win+S searches programs, files "
     "and settings.",
     0x6366F1u, 0x312E81u},
    {"Windows",
     "Drag a window by its top. The capsule at its top right minimizes, maximizes and closes it. Win+Up maximizes, "
     "Alt+Tab switches between windows.",
     0x0EA5E9u, 0x0C4A6Eu},
    {"Desktops and the clipboard",
     "Four desktops keep work apart: Ctrl+Win+Left and Right move between them. Win+V shows what you copied lately.",
     0x14B8A6u, 0x134E4Au},
    {"Quick settings", "Click the clock for quick settings and recent notifications. Win+L locks the screen.",
     0xF59E0Bu, 0x7C2D12u},
    {"Apps and the look",
     "SYStore has more apps. Settings change the theme, the wallpaper and Liquid Glass. This tour stays in Start.",
     0xD946EFu, 0x581C87u},
};
#define PAGE_COUNT ((int)(sizeof(pages) / sizeof(pages[0])))

enum
{
    HIT_NONE,
    HIT_BACK,
    HIT_NEXT,
    HIT_STORE,
    HIT_DOT
};

static int page;
static int from_page = -1; /* the page sliding out, -1 when none */
static int direction = 1;
static uint32_t slide_start;
static unsigned slide = 256; /* 0 to 256 */
static int hover = HIT_NONE, hover_value;
static int pressed = HIT_NONE;
static bool first; /* started by the welcome's marker */

static uint32_t mix(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t r = ((a >> 16 & 255u) * (255u - t) + (b >> 16 & 255u) * t) / 255u;
    uint32_t g = ((a >> 8 & 255u) * (255u - t) + (b >> 8 & 255u) * t) / 255u;
    uint32_t bl = ((a & 255u) * (255u - t) + (b & 255u) * t) / 255u;
    return r << 16 | g << 8 | bl;
}

static void round_gradient(int x, int y, int w, int h, int radius, uint32_t top, uint32_t bottom)
{
    gfx_soft_round(x, y, w, h, radius, mix(top, bottom, 128), 255);
    for (int row = 0; row < h; ++row)
    {
        int edge = row < radius ? row : (h - 1 - row < radius ? h - 1 - row : radius);
        int inset = edge < radius ? gfx_round_inset(radius, edge) + 1 : 0;
        if (w - 2 * inset > 0)
            gfx_fill(x + inset, y + row, w - 2 * inset, 1, mix(top, bottom, (unsigned)(row * 255 / (h - 1))));
    }
}

/* A key cap with its name */
static int key_cap(int x, int y, const char *name)
{
    int w = gfx_text_width(name) + 18;
    gfx_soft_shadow(x, y + 2, w, 26, 6, 4, 60);
    gfx_soft_round(x, y, w, 26, 6, 0xFFFFFFu, 255);
    gfx_soft_round(x, y + 22, w, 4, 2, 0xD5DAE3u, 255);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(x + 9, y + 4, name, 0x1F2937u);
    (void)gfx_font(font);
    return x + w;
}

static int plus(int x, int y)
{
    gfx_text(x + 5, y + 5, "+", 0xFFFFFFu);
    return x + 20;
}

/* A small floating taskbar of four pills; lit is the one the page tells about (-1 none) */
static void mini_taskbar(int x, int y, int w, int lit)
{
    const int widths[4] = {30, 90, w - 30 - 90 - 80 - 24, 80};
    int px = x;
    for (int i = 0; i < 4; ++i)
    {
        uint32_t fill = i == lit ? 0xFFFFFFu : 0xFFFFFFu;
        gfx_soft_round(px, y, widths[i], 30, 15, fill, i == lit ? 250u : 70u);
        if (i == lit)
            gfx_soft_edge(px - 3, y - 3, widths[i] + 6, 36, 18, 0xFFFFFFu, 200);
        uint32_t ink = i == lit ? 0x1F2937u : 0xFFFFFFu;
        if (i == 0)
            for (int k = 0; k < 4; ++k)
                gfx_soft_round(px + 8 + k % 2 * 8, y + 8 + k / 2 * 8, 6, 6, 2, ink, 255);
        else if (i == 1)
        {
            gfx_soft_round(px + 10, y + 9, 10, 10, 5, ink, 255);
            gfx_soft_round(px + 12, y + 11, 6, 6, 3, i == lit ? 0xFFFFFFu : mix(0xFFFFFFu, 0, 120), 255);
            gfx_fill(px + 26, y + 14, widths[i] - 40, 2, ink);
        }
        else if (i == 2)
            for (int k = 0; k < 3; ++k)
                gfx_soft_round(px + 10 + k * 26, y + 6, 18, 18, 5, ink, i == lit ? 255u : 200u);
        else
        {
            gfx_fill(px + 18, y + 10, 44, 3, ink);
            gfx_fill(px + 24, y + 17, 32, 2, ink);
        }
        px += widths[i] + 8;
    }
}

/* A window: a light card with a top row and a capsule of three dots */
static void mini_window(int x, int y, int w, int h, bool front)
{
    gfx_soft_shadow(x, y + 4, w, h, 10, front ? 14 : 8, front ? 90u : 50u);
    gfx_soft_round(x, y, w, h, 10, front ? 0xFFFFFFu : 0xE8EDF5u, 255);
    gfx_fill(x + 12, y + 32, w - 24, 1, 0xE2E8F0u);
    gfx_soft_round(x + w - 70, y + 8, 60, 18, 9, 0xEEF2F7u, 255);
    const uint32_t dots[3] = {0xF5B83Du, 0x3FC25Bu, 0xEF5350u};
    for (int i = 0; i < 3; ++i)
        gfx_soft_round(x + w - 64 + i * 18, y + 12, 10, 10, 5, front ? dots[i] : 0xC4CCD8u, 255);
    for (int i = 0; i < 3; ++i)
        gfx_fill(x + 16, y + 46 + i * 16, (w - 40) * (3 - i) / 3, 6, 0xE2E8F0u);
}

static void picture(int index, int x, int y, int w, int h)
{
    const page_t *p = &pages[index];
    gfx_soft_shadow(x, y + 6, w, h, 20, 16, 60);
    round_gradient(x, y, w, h, 20, p->top, p->bottom);
    gfx_soft_round(x + w - 190, y - 40, 220, 220, 110, 0xFFFFFFu, 18);
    gfx_soft_round(x + 30, y + h - 70, 120, 120, 60, 0xFFFFFFu, 12);
    int cx = x + w / 2;
    switch (index)
    {
    case 0:
    {
        gfx_soft_shadow(cx - 48, y + 34, 96, 96, 26, 16, 90);
        gfx_soft_round(cx - 48, y + 30, 96, 96, 26, 0xFFFFFFu, 255);
        gfx_icon_sized(cx - 32, y + 46, &app_info, 64, false);
        const char *name = "SYtem";
        int scale = 3;
        int tw = gfx_text_width(name) * scale;
        gfx_text_scaled(cx - tw / 2, y + 140, name, scale, 0xFFFFFFu);
        gfx_text_scaled(cx - tw / 2 + 1, y + 140, name, scale, 0xFFFFFFu);
        break;
    }
    case 1:
    {
        /* the Start card over the taskbar, its search field and the grid of programs */
        int card_x = x + 40, card_y = y + 22;
        gfx_soft_shadow(card_x, card_y + 4, 220, 118, 16, 12, 80);
        gfx_soft_round(card_x, card_y, 220, 118, 16, 0xFFFFFFu, 235);
        gfx_soft_round(card_x + 12, card_y + 12, 196, 22, 11, 0xEEF2F7u, 255);
        gfx_text(card_x + 22, card_y + 15, "calc", 0x334155u);
        gfx_fill(card_x + 22 + gfx_text_width("calc") + 1, card_y + 15, 2, 16, p->top);
        const uint32_t colors[8] = {0x3B82F6u, 0xF59E0Bu, 0x10B981u, 0xEF4444u,
                                    0x8B5CF6u, 0x0EA5E9u, 0xEC4899u, 0x64748Bu};
        for (int i = 0; i < 8; ++i)
            gfx_soft_round(card_x + 18 + i % 4 * 50, card_y + 46 + i / 4 * 34, 28, 28, 8, colors[i], 255);
        mini_taskbar(x + 30, y + h - 46, w - 60, 0);
        int kx = x + w - 170;
        kx = key_cap(kx, y + 50, "Win");
        kx = plus(kx, y + 50);
        (void)key_cap(kx, y + 50, "S");
        break;
    }
    case 2:
        mini_window(x + 50, y + 26, 220, 130, false);
        mini_window(x + 150, y + 50, 250, 130, true);
        /* a ring around the capsule */
        gfx_soft_edge(x + 150 + 250 - 74, y + 54, 68, 26, 13, 0xFFFFFFu, 255);
        {
            int kx = x + w - 150;
            kx = key_cap(kx, y + 28, "Alt");
            kx = plus(kx, y + 28);
            (void)key_cap(kx, y + 28, "Tab");
        }
        break;
    case 3:
    {
        /* four desktops, the second one shown */
        int tw = 100, th = 64, gap = 14, sx = cx - (4 * tw + 3 * gap) / 2;
        for (int i = 0; i < 4; ++i)
        {
            int tx = sx + i * (tw + gap);
            gfx_soft_shadow(tx, y + 32, tw, th, 10, 8, 60);
            round_gradient(tx, y + 28, tw, th, 10, mix(p->top, 0xFFFFFFu, i == 1 ? 60 : 20),
                           mix(p->bottom, 0x000000u, 40));
            if (i == 1)
                gfx_soft_edge(tx - 4, y + 24, tw + 8, th + 8, 13, 0xFFFFFFu, 255);
            gfx_soft_round(tx + 10 + i * 6, y + 38 + i * 3, 44, 30, 5, 0xFFFFFFu, 200);
        }
        int kx = cx - 150;
        kx = key_cap(kx, y + 118, "Ctrl");
        kx = plus(kx, y + 118);
        kx = key_cap(kx, y + 118, "Win");
        kx = plus(kx, y + 118);
        kx = key_cap(kx, y + 118, "<-") + 6;
        kx = key_cap(kx, y + 118, "->") + 30;
        kx = key_cap(kx, y + 118, "Win");
        kx = plus(kx, y + 118);
        (void)key_cap(kx, y + 118, "V");
        break;
    }
    case 4:
    {
        /* the quick settings panel above the clock */
        int px = x + w - 260, py = y + 18;
        gfx_soft_shadow(px, py + 4, 220, 124, 16, 12, 80);
        gfx_soft_round(px, py, 220, 124, 16, 0xFFFFFFu, 235);
        const uint32_t on[4] = {0x3B82F6u, 0x3B82F6u, 0xE2E8F0u, 0x3B82F6u};
        for (int i = 0; i < 4; ++i)
            gfx_soft_round(px + 14 + i % 2 * 100, py + 14 + i / 2 * 36, 92, 28, 14, on[i], 255);
        gfx_soft_round(px + 14, py + 94, 192, 8, 4, 0xE2E8F0u, 255);
        gfx_soft_round(px + 14, py + 94, 130, 8, 4, 0x3B82F6u, 255);
        gfx_soft_round(px + 136, py + 89, 18, 18, 9, 0xFFFFFFu, 255);
        gfx_soft_edge(px + 136, py + 89, 18, 18, 9, 0xCBD5E1u, 255);
        mini_taskbar(x + 30, y + h - 46, w - 60, 3);
        int kx = x + 40;
        kx = key_cap(kx, y + 40, "Win");
        kx = plus(kx, y + 40);
        (void)key_cap(kx, y + 40, "L");
        break;
    }
    default:
    {
        /* a card of SYStore and the colors of themes */
        int card_x = x + 40, card_y = y + 40;
        gfx_soft_shadow(card_x, card_y + 4, 250, 84, 16, 12, 80);
        gfx_soft_round(card_x, card_y, 250, 84, 16, 0xFFFFFFu, 255);
        round_gradient(card_x + 14, card_y + 14, 56, 56, 14, 0xA855F7u, 0x6D28D9u);
        gfx_soft_round(card_x + 30, card_y + 30, 24, 24, 6, 0xFFFFFFu, 230);
        gfx_fill(card_x + 82, card_y + 22, 90, 8, 0x334155u);
        gfx_fill(card_x + 82, card_y + 38, 70, 6, 0x94A3B8u);
        gfx_soft_round(card_x + 82, card_y + 52, 60, 16, 8, 0xEDE9FEu, 255);
        gfx_soft_round(card_x + 180, card_y + 28, 56, 26, 13, 0xDBEAFEu, 255);
        int font = gfx_font(GFX_FONT_BOLD);
        const char *get = tr("Get");
        gfx_text(card_x + 208 - gfx_text_width(get) / 2, card_y + 33, get, 0x1D4ED8u);
        (void)gfx_font(font);
        const uint32_t themes[5] = {0x2F6FEBu, 0x1F8F6Au, 0xE5484Du, 0xF59E0Bu, 0x111827u};
        for (int i = 0; i < 5; ++i)
        {
            int tx = x + w - 250 + i * 42;
            gfx_soft_shadow(tx, y + 62, 32, 32, 16, 6, 60);
            gfx_soft_round(tx, y + 60, 32, 32, 16, themes[i], 255);
            gfx_soft_edge(tx - 1, y + 59, 34, 34, 17, 0xFFFFFFu, i == 0 ? 255u : 120u);
        }
        break;
    }
    }
}

/* The page's picture, title and text, shifted by dx */
static void draw_page(int index, int dx)
{
    picture(index, PAD + dx, PICTURE_Y, WIDTH - 2 * PAD, PICTURE_H);
    const char *title = tr(pages[index].title);
    int ty = PICTURE_Y + PICTURE_H + 22;
    gfx_text_scaled(PAD + dx, ty, title, 2, COLOR_TEXT);
    gfx_text_scaled(PAD + dx + 1, ty, title, 2, COLOR_TEXT);
    gfx_text_wrap(PAD + dx, ty + 44, tr(pages[index].text), WIDTH - 2 * PAD, 20, COLOR_MUTED);
}

typedef struct
{
    int x, y, w, h;
} box_t;

static box_t back_box(void)
{
    return (box_t){PAD, HEIGHT - PAD - BUTTON_H, 110, BUTTON_H};
}

static box_t next_box(void)
{
    const char *label = tr(page + 1 < PAGE_COUNT ? "Next" : "Start using SYtem");
    int w = gfx_text_width(label) + 48;
    return (box_t){WIDTH - PAD - w, HEIGHT - PAD - BUTTON_H, w, BUTTON_H};
}

static box_t store_box(void)
{
    box_t next = next_box();
    int w = gfx_text_width(tr("Open SYStore")) + 40;
    return (box_t){next.x - 12 - w, next.y, w, BUTTON_H};
}

static box_t dot_box(int i)
{
    int total = PAGE_COUNT * 18;
    return (box_t){(WIDTH - total) / 2 + i * 18, HEIGHT - PAD - BUTTON_H / 2 - 9, 18, 18};
}

static bool inside(box_t b, int x, int y)
{
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

static void pill_button(box_t b, const char *label, bool primary, int kind)
{
    bool over = hover == kind, down = pressed == kind && over;
    uint32_t fill = primary ? (over ? theme->accent_hover : theme->accent) : (over ? theme->panel : theme->button);
    if (down)
        fill = primary ? theme->accent_open : mix(fill, theme->line, 80);
    gfx_soft_round(b.x, b.y, b.w, b.h, b.h / 2, fill, 255);
    if (!primary)
        gfx_soft_edge(b.x, b.y, b.w, b.h, b.h / 2, theme->button_edge, 255);
    label = tr(label);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(b.x + (b.w - gfx_text_width(label)) / 2, b.y + (b.h - FONT_HEIGHT) / 2, label,
             primary ? theme->on_accent : theme->text);
    (void)gfx_font(font);
}

static void paint(void)
{
    gfx_fill(0, 0, WIDTH, HEIGHT, COLOR_WINDOW);
    rect_t clip = {0, 0, WIDTH, HEIGHT - PAD - BUTTON_H - 8};
    gfx_set_clip(&clip);
    if (from_page >= 0 && slide < 256)
    {
        /* eased: the old page leaves, the new one comes from the side it was asked from */
        unsigned t = 256 - (256 - slide) * (256 - slide) / 256;
        int shift = (int)((WIDTH * (int)t) / 256) * direction;
        draw_page(from_page, -shift);
        draw_page(page, direction * WIDTH - shift);
    }
    else
        draw_page(page, 0);
    rect_t whole = {0, 0, WIDTH, HEIGHT};
    gfx_set_clip(&whole);
    if (page > 0)
        pill_button(back_box(), "Back", false, HIT_BACK);
    else
        pill_button(back_box(), "Skip", false, HIT_BACK);
    pill_button(next_box(), page + 1 < PAGE_COUNT ? "Next" : "Start using SYtem", true, HIT_NEXT);
    if (page + 1 == PAGE_COUNT)
        pill_button(store_box(), "Open SYStore", false, HIT_STORE);
    else
        for (int i = 0; i < PAGE_COUNT; ++i)
        {
            box_t d = dot_box(i);
            bool now = i == page;
            int w = now ? 16 : 8;
            gfx_soft_round(d.x + (18 - w) / 2, d.y + 5, w, 8, 4,
                           now ? theme->accent : mix(theme->window, theme->muted, hover == HIT_DOT && hover_value == i ? 200 : 110),
                           255);
        }
}

static bool slide_step(uint32_t now)
{
    uint32_t passed = now - slide_start;
    slide = passed >= SLIDE_MS ? 256u : passed * 256u / SLIDE_MS;
    gui_refresh();
    if (slide >= 256)
        from_page = -1;
    return slide < 256;
}

static void finish(void)
{
    /* the welcome's marker: the tour was seen */
    (void)app_api->remove(MARKER, false);
    gui_quit();
}

static void go(int to)
{
    if (to < 0 || to >= PAGE_COUNT || to == page)
        return;
    bool motion = !gui_settings.glass_reduce;
    from_page = motion ? page : -1;
    direction = to > page ? 1 : -1;
    page = to;
    slide = motion ? 0 : 256;
    slide_start = app_api->milliseconds();
    if (motion)
        gui_animate(slide_step);
    gui_refresh();
}

static int hit(int x, int y)
{
    if (inside(back_box(), x, y))
        return HIT_BACK;
    if (inside(next_box(), x, y))
        return HIT_NEXT;
    if (page + 1 == PAGE_COUNT && inside(store_box(), x, y))
        return HIT_STORE;
    for (int i = 0; page + 1 < PAGE_COUNT && i < PAGE_COUNT; ++i)
        if (inside(dot_box(i), x, y))
        {
            hover_value = i;
            return HIT_DOT;
        }
    return HIT_NONE;
}

static void act(int kind)
{
    switch (kind)
    {
    case HIT_BACK:
        if (page > 0)
            go(page - 1);
        else
            finish();
        break;
    case HIT_NEXT:
        if (page + 1 < PAGE_COUNT)
            go(page + 1);
        else
            finish();
        break;
    case HIT_STORE:
        (void)gui_launch(STORE, 0);
        finish();
        break;
    case HIT_DOT:
        go(hover_value);
        break;
    default:
        break;
    }
}

static void move(int x, int y)
{
    int before = hover, before_value = hover_value;
    hover = hit(x, y);
    if (hover != before || hover_value != before_value)
        gui_refresh();
}

static void press(int x, int y, bool twice)
{
    (void)twice;
    pressed = hit(x, y);
    hover = pressed;
    gui_refresh();
}

static void release(int x, int y)
{
    int kind = hit(x, y);
    int was = pressed;
    pressed = HIT_NONE;
    gui_refresh();
    if (kind == was)
        act(kind);
}

static void leave(void)
{
    hover = HIT_NONE;
    gui_refresh();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    switch (key)
    {
    case 27:
        finish();
        break;
    case KEY_RIGHT:
    case '\n':
    case '\r':
    case ' ':
        act(HIT_NEXT);
        break;
    case KEY_LEFT:
    case '\b':
        if (page > 0)
            go(page - 1);
        break;
    case KEY_HOME:
        go(0);
        break;
    case KEY_END:
        go(PAGE_COUNT - 1);
        break;
    default:
        break;
    }
}

static void closed(void)
{
    finish();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    const char *argument = text_arguments();
    first = argument && text_same_nocase(argument, "first");
    if (first)
    {
        /* from the desktop's start: only once, after the welcome */
        fat32_entry_t entry;
        if (app_api->stat(MARKER, &entry) != FAT32_OK)
            return 0;
    }
    gui_spec_t spec = {.title = tr("Tour"),
                       .width = WIDTH,
                       .height = HEIGHT,
                       .flags = WINDOW_FIXED,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .close = closed});
    return 0;
}
