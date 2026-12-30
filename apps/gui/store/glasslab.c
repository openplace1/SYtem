#include "lib/region.h"
#include "ui.h"

/* GLASSLAB.BIN, a program of SYStore (/Store/GLASSLAB): a test bench for liquid glass
   (README: Wygląd szkła). Lenses of several sizes and shapes stand over a background to
   choose, which can move; the big lens can be dragged, the others are pressed (they act when
   let go over them, like every button). On the right the settings of Setup can be tried in
   this window only, next to the widgets of the SDK; the status tells how long a picture of the
   bench takes and which quality is drawn. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Glass Lab",
    .keys = "pcwkl",
    .colors = {0x8250DFu, 0x2DA8D8u, 0xEEF6FBu, 0x24323Fu, 0xFFFFFFu},
    .pixels = {
        "                                ",
        "                                ",
        "      ccpppppcccccpppppccc      ",
        "    cccpppppcccccpppppcccccp    ",
        "   cccpppppcccccpppppcccccppp   ",
        "   ccpppppcccccpppppcccccpppp   ",
        "  ccpppppcccccpppppcccccpppppc  ",
        "  cpppppcccccpppppcccccpppppcc  ",
        "  pppppcccccpppppcccccpppppccc  ",
        "  ppppcccccpppppcccccpppppcccc  ",
        "  pppcccckkkkkkkkkkkkkkppccccc  ",
        "  ppccckkwwwwwwwwwwwwwwkkccccp  ",
        "  pccckwwllllllllllllllwwkccpp  ",
        "  cccckwwwwwwwwwwwwwwwwwwkcppp  ",
        "  ccckwwwwwwwwwwwwwwwwwwwwkppp  ",
        "  ccckwwwwwwwwwwwwwwwwwwwwkppp  ",
        "  ccpkwwwwwwwwwwwwwwwwwwwwkppc  ",
        "  cppkwwwwwwwwwwwwwwwwwwwwkpcc  ",
        "  ppppkwwwwwwwwwwwwwwwwwwkpccc  ",
        "  ppppkwwwwwwwwwwwwwwwwwwkcccc  ",
        "  pppcckkwwwwwwwwwwwwwwkkccccc  ",
        "  ppccccckkkkkkkkkkkkkkpcccccp  ",
        "  pcccccpppppcccccpppppcccccpp  ",
        "  cccccpppppcccccpppppcccccppp  ",
        "  ccccpppppcccccpppppcccccpppp  ",
        "  cccpppppcccccpppppcccccppppp  ",
        "   cpppppcccccpppppcccccppppp   ",
        "   pppppcccccpppppcccccpppppc   ",
        "    pppcccccpppppcccccpppppc    ",
        "      cccccpppppcccccppppp      ",
        "                                ",
        "                                ",
    },
};

#define MARGIN 12
#define PANEL_W 236
#define ROW_GAP 32
#define LABEL_W 100
#define TICK_MS 20

enum
{
    BACK_STRIPES,
    BACK_TEXT,
    BACK_CHECKER,
    BACK_COLORS,
    BACK_DOTS,
    BACK_COUNT
};
static const char *const backgrounds[BACK_COUNT] = {"Stripes", "Text", "Checkerboard", "Colors", "Dots"};
static const char *const qualities[GUI_GLASS_LEVELS] = {"Automatic", "Full", "Medium", "Simple"};
static const char *const bends[GUI_GLASS_LEVELS] = {"Off", "Low", "Normal", "Strong"};
static const char *const rainbows[GUI_GLASS_LEVELS] = {"Off", "Low", "Medium", "High"};
static const char *const lights[GUI_GLASS_LEVELS] = {"Off", "Soft", "Normal", "Bright"};
static const char *const pages[] = {"One", "Two", "Three"};

static ui_widget_t widgets[48];
static ui_widget_t *stage, *status, *quality_choice, *bend_choice, *rainbow_choice, *light_choice, *reduce_check;
static int background = BACK_STRIPES;
static bool moving_background;
static uint32_t phase; /* how far the background moved, in pixels */

/* The settings of Setup as SETUP.CFG has them, and those tried here (in this window only) */
typedef struct
{
    uint8_t quality, bend, rainbow, light;
    bool reduce;
} look_t;
static look_t setup_look, tried_look;
static bool trying;

/* The parts of glass on the bench */
enum
{
    PART_LENS, /* the big lens, which is dragged */
    PART_PILL,
    PART_ROUND,
    PART_ACCENT,
    PART_CARD,
    PART_SWITCH,
    PART_COUNT
};
static const char *const part_names[PART_COUNT] = {"Drag me", "Press me", "+", "OK", "Card", ""};
static int lens_x = 28, lens_y = 26; /* the big lens, in the bench */
static int held = -1;                /* the part held down */
static bool held_over;               /* the pointer is over the held part */
static int grab_x, grab_y;           /* where the big lens was taken, in it */
static int fading = -1;              /* the part that springs back after it was let go */
static uint32_t press_at, release_at, switch_at;
static unsigned fade_from;
static bool switch_on;
static unsigned clicks;
static bool dirty;

/* How long pictures of the bench take */
static uint32_t paint_total, paint_count, paint_ms;

static rect_t part_rect(int part)
{
    rect_t a = stage->area;
    int bottom = a.y + a.h - 18;
    switch (part)
    {
    case PART_LENS:
        return (rect_t){a.x + lens_x, a.y + lens_y, 250, 136};
    case PART_PILL:
        return (rect_t){a.x + 20, bottom - 40, 136, 40};
    case PART_ROUND:
        return (rect_t){a.x + 170, bottom - 52, 52, 52};
    case PART_ACCENT:
        return (rect_t){a.x + 236, bottom - 30, 86, 30};
    case PART_CARD:
        return (rect_t){a.x + 336, bottom - 74, 128, 74};
    default:
        return (rect_t){a.x + 478, bottom - 32, 60, 32};
    }
}

static int part_radius(int part, const rect_t *r)
{
    if (part == PART_LENS)
        return 46;
    if (part == PART_CARD)
        return 18;
    return r->h / 2;
}

static int part_at(int x, int y)
{
    /* the big lens floats over the rest */
    for (int part = 0; part < PART_COUNT; ++part)
    {
        rect_t r = part_rect(part);
        if (rect_contains(&r, x, y))
            return part;
    }
    return -1;
}

/* How far a part is pressed now, 0 to 256 */
static unsigned press_amount(int part, uint32_t now)
{
    const ui_glass_t *style = ui_glass();
    if (part == held && held_over)
    {
        uint32_t t = now - press_at;
        return t >= style->press_ms ? 256u : t * 256u / style->press_ms;
    }
    if (part == fading)
    {
        uint32_t t = now - release_at;
        return t >= style->release_ms ? 0u : fade_from * (style->release_ms - t) / style->release_ms;
    }
    return 0;
}

static bool animating(uint32_t now)
{
    const ui_glass_t *style = ui_glass();
    return moving_background || (held >= 0 && held_over && now - press_at < style->press_ms) ||
           (fading >= 0 && now - release_at < style->release_ms) || now - switch_at < style->release_ms;
}

/* The background */

static uint32_t hue(unsigned degrees)
{
    degrees %= 360u;
    unsigned sector = degrees / 60u, f = (degrees % 60u) * 255u / 60u;
    unsigned up = f, down = 255u - f;
    unsigned r, g, b;
    switch (sector)
    {
    case 0: r = 255, g = up, b = 0; break;
    case 1: r = down, g = 255, b = 0; break;
    case 2: r = 0, g = 255, b = up; break;
    case 3: r = 0, g = down, b = 255; break;
    case 4: r = up, g = 0, b = 255; break;
    default: r = 255, g = 0, b = down; break;
    }
    return r << 16 | g << 8 | b;
}

static void paint_background(const rect_t *a)
{
    static const uint32_t stripes[] = {0xE5534Bu, 0xF2CC60u, 0x3FB950u, 0x2DA8D8u, 0x8250DFu, 0xF0F0F0u};
    switch (background)
    {
    case BACK_STRIPES:
        for (int i = -1, x = a->x - (int)(phase % 72u); x < a->x + a->w; ++i, x += 12)
            gfx_fill(x, a->y, 12, a->h, stripes[(i + 6) % 6]);
        break;
    case BACK_TEXT:
    {
        static const char line[] = "Liquid glass bends what is below it like a lens. 0123456789 ABCDEFGHIJ "
                                   "abcdefghij The quick brown fox jumps over the lazy dog. Liquid glass bends what is below it like a lens. ";
        gfx_fill(a->x, a->y, a->w, a->h, theme->field);
        int length = (int)sizeof(line) - 1, half = length / 2;
        for (int row = 0, y = a->y + 4; y < a->y + a->h; ++row, y += 18)
        {
            int start = (int)((phase / 6u + (unsigned)row * 7u) % (unsigned)half);
            gfx_text_fit(a->x + 6, y, line + start, a->w - 12, row % 4 == 0 ? theme->accent : theme->text);
        }
        break;
    }
    case BACK_CHECKER:
    {
        int shift = (int)(phase % 32u);
        for (int y = a->y - shift, j = 0; y < a->y + a->h; y += 16, ++j)
            for (int x = a->x - shift, i = 0; x < a->x + a->w; x += 16, ++i)
                gfx_fill(x, y, 16, 16, (i + j) % 2 ? 0x101418u : 0xF4F6F8u);
        break;
    }
    case BACK_COLORS:
        for (int x = a->x; x < a->x + a->w; x += 4)
            gfx_fill(x, a->y, 4, a->h, hue((unsigned)(x - a->x) * 360u / (unsigned)(a->w > 0 ? a->w : 1) + phase));
        for (int y = 0; y < a->h; y += 4)
        {
            /* white at the top, black at the bottom, the colors in the middle */
            int middle = a->h / 2;
            unsigned alpha = (unsigned)(y < middle ? (middle - y) * 230 / (middle ? middle : 1)
                                                   : (y - middle) * 230 / (middle ? middle : 1));
            gfx_blend(a->x, a->y + y, a->w, 4, y < middle ? 0xFFFFFFu : 0x000000u, alpha);
        }
        break;
    default:
    {
        gfx_fill(a->x, a->y, a->w, a->h, 0x14161Cu);
        int shift = (int)(phase % 40u);
        for (int y = a->y + 6 - shift, j = 0; y < a->y + a->h; y += 40, ++j)
            for (int x = a->x + 6 - shift, i = 0; x < a->x + a->w; x += 40, ++i)
                gfx_soft_round(x, y, 28, 28, 14, hue((unsigned)(i * 47 + j * 29) + phase), 255);
        break;
    }
    }
}

/* The parts */

static void paint_part(int part, uint32_t now)
{
    rect_t r = part_rect(part);
    int radius = part_radius(part, &r);
    unsigned press = press_amount(part, now);
    const ui_glass_t *style = ui_glass();
    /* held, it shrinks a little around its middle (README: Wygląd szkła) */
    if (part != PART_LENS && press)
    {
        int shrink = (int)((256u - style->press_scale) * press / 256u);
        int dx = r.w * shrink / 512, dy = r.h * shrink / 512;
        r = (rect_t){r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy};
        radius = part == PART_CARD ? radius : r.h / 2;
    }
    bool accent = part == PART_ACCENT || (part == PART_SWITCH && switch_on);
    uint32_t tint = accent ? theme->accent : theme->button;
    unsigned amount = accent ? 220u : part == PART_LENS ? 40u : 120u;
    gfx_soft_shadow(r.x, r.y + 3, r.w, r.h, radius, 8, 70);
    bool lensed = gfx_lens(r.x, r.y, r.w, r.h, radius, tint, amount,
                           (part == PART_LENS || part == PART_CARD ? GFX_LENS_LARGE : 0u) |
                               (part == PART_LENS ? GFX_LENS_CLEAR : 0u) | GFX_LENS_PRESS(press));
    if (!lensed)
    {
        gfx_soft_round(r.x, r.y, r.w, r.h, radius, tint, accent ? 255u : 200u);
        gfx_soft_edge(r.x, r.y, r.w, r.h, radius, theme->button_edge, 200);
    }
    if (part == PART_SWITCH)
    {
        /* the knob slides to the other end */
        uint32_t t = now - switch_at;
        int travel = r.w - r.h, at = t >= style->release_ms ? travel : (int)((uint32_t)travel * t / style->release_ms);
        int knob_x = r.x + (switch_on ? at : travel - at);
        gfx_soft_round(knob_x + 3, r.y + 3, r.h - 6, r.h - 6, (r.h - 6) / 2, 0xFFFFFFu, 255);
        return;
    }
    const char *label = tr(part_names[part]);
    uint32_t ink = accent ? theme->on_accent : theme->text;
    if (part == PART_LENS)
    {
        /* over a busy background the text of the big lens stands on a small light pill */
        int width = gfx_text_width(label);
        gfx_soft_round(r.x + (r.w - width) / 2 - 10, r.y + r.h / 2 - 12, width + 20, 24, 12, theme->window, 210);
    }
    if (part == PART_ROUND)
    {
        int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
        gfx_soft_round(cx - 9, cy - 1, 18, 3, 1, ink, 255);
        gfx_soft_round(cx - 1, cy - 9, 3, 18, 1, ink, 255);
        return;
    }
    gfx_text_fit(r.x + (r.w - gfx_text_width(label)) / 2, r.y + (r.h - FONT_HEIGHT) / 2, label, r.w - 8, ink);
}

static void paint_stage(ui_widget_t *widget)
{
    uint32_t started = app_api->milliseconds();
    rect_t a = widget->area;
    rect_t saved = gfx_get_clip();
    rect_t clip = rect_intersection(&saved, &a);
    if (clip.w <= 0 || clip.h <= 0)
        return;
    gfx_set_clip(&clip);
    paint_background(&a);
    uint32_t now = app_api->milliseconds();
    for (int part = PART_COUNT - 1; part >= 0; --part)
        paint_part(part, now);
    gfx_set_clip(&saved);
    paint_total += app_api->milliseconds() - started;
    if (++paint_count >= 8)
    {
        paint_ms = (paint_total + paint_count / 2) / paint_count;
        paint_total = paint_count = 0;
    }
}

/* The status: how long a picture takes, the glass drawn now and the clicks */
static void show_status(void)
{
    static char shown[160];
    char text[160];
    const ui_glass_t *style = ui_glass();
    const char *quality = style->opaque                      ? "Reduce transparency and motion"
                          : style->quality == GLASS_FULL   ? "Full"
                          : style->quality == GLASS_MEDIUM ? "Medium"
                                                           : "Simple";
    char *end = text_append(text_append(text, tr("Picture of the bench:")), " ");
    end = text_append(text_append_number(end, paint_ms), " ms   ");
    end = text_append(text_append(text_append(end, tr("Glass:")), " "), tr(quality));
    end = text_append(text_append(text_append(end, "   "), tr("Clicks:")), " ");
    (void)text_append_number(end, clicks);
    if (!text_same(text, shown))
    {
        text_copy(shown, text, sizeof(shown));
        ui_set_text(status, shown);
    }
}

static void stage_refresh(void)
{
    ui_refresh(stage);
    dirty = false;
}

/* How far a part is from a point, the larger of the two sides (as the light of gfx_lens) */
static int part_distance(int part, int x, int y)
{
    rect_t r = part_rect(part);
    int dx = x < r.x ? r.x - x : x >= r.x + r.w ? x - r.x - r.w + 1 : 0;
    int dy = y < r.y ? r.y - y : y >= r.y + r.h ? y - r.y - r.h + 1 : 0;
    return dx > dy ? dx : dy;
}

/* The pointer moved: only the parts whose light turned toward it, or away from where it was,
   are drawn again (with their shadow), not the whole bench */
#define LIGHT_REACH 120
#define PART_SHADE 14
static int pointer_x = -10000, pointer_y = -10000;
static void light_moved(int x, int y)
{
    for (int part = 0; part < PART_COUNT; ++part)
        if (part_distance(part, x, y) < LIGHT_REACH || part_distance(part, pointer_x, pointer_y) < LIGHT_REACH)
        {
            rect_t r = part_rect(part);
            rect_t shade = {r.x - PART_SHADE, r.y - PART_SHADE, r.w + 2 * PART_SHADE, r.h + 2 * PART_SHADE};
            rect_t on = rect_intersection(&shade, &stage->area);
            gui_refresh_rect(&on);
        }
    pointer_x = x, pointer_y = y;
}

static void stage_mouse(ui_widget_t *widget, int event, int x, int y)
{
    x += widget->area.x, y += widget->area.y;
    uint32_t now = app_api->milliseconds();
    switch (event)
    {
    case UI_MOUSE_PRESS:
    case UI_MOUSE_DOUBLE:
        held = part_at(x, y);
        held_over = held >= 0;
        press_at = now;
        if (held == PART_LENS)
        {
            grab_x = x - widget->area.x - lens_x;
            grab_y = y - widget->area.y - lens_y;
        }
        stage_refresh();
        break;
    case UI_MOUSE_DRAG:
        if (held == PART_LENS)
        {
            lens_x = x - widget->area.x - grab_x;
            lens_y = y - widget->area.y - grab_y;
            /* at least a quarter of it stays on the bench */
            lens_x = lens_x < -187 ? -187 : lens_x > widget->area.w - 62 ? widget->area.w - 62 : lens_x;
            lens_y = lens_y < -102 ? -102 : lens_y > widget->area.h - 34 ? widget->area.h - 34 : lens_y;
            dirty = true;
        }
        else if (held >= 0)
        {
            rect_t r = part_rect(held);
            bool over = rect_contains(&r, x, y);
            if (over != held_over)
            {
                if (!over)
                    fade_from = press_amount(held, now), fading = held, release_at = now;
                else
                    press_at = now;
                held_over = over;
                dirty = true;
            }
        }
        dirty = true; /* the light of the glass follows the pointer */
        break;
    case UI_MOUSE_RELEASE:
        if (held >= 0)
        {
            int part = held;
            rect_t r = part_rect(part);
            bool over = rect_contains(&r, x, y);
            fade_from = press_amount(part, now);
            fading = part;
            release_at = now;
            held = -1;
            /* a part acts only when it is let go over it */
            if (over && part != PART_LENS)
            {
                ++clicks;
                if (part == PART_SWITCH)
                {
                    switch_on = !switch_on;
                    switch_at = now;
                }
                show_status();
            }
        }
        stage_refresh();
        break;
    case UI_MOUSE_MOVE:
        light_moved(x, y);
        break;
    case UI_MOUSE_LEAVE:
        light_moved(-10000, -10000);
        break;
    default:
        break;
    }
}

/* Trying the settings of Setup in this window */

static look_t current_look(void)
{
    return (look_t){gui_settings.glass_quality, gui_settings.glass_bend, gui_settings.glass_rainbow,
                    gui_settings.glass_light, gui_settings.glass_reduce};
}

static void put_look(const look_t *look)
{
    gui_settings.glass_quality = look->quality;
    gui_settings.glass_bend = look->bend;
    gui_settings.glass_rainbow = look->rainbow;
    gui_settings.glass_light = look->light;
    gui_settings.glass_reduce = look->reduce;
}

static void show_look(const look_t *look)
{
    quality_choice->value = look->quality % GUI_GLASS_LEVELS;
    bend_choice->value = look->bend % GUI_GLASS_LEVELS;
    rainbow_choice->value = look->rainbow % GUI_GLASS_LEVELS;
    light_choice->value = look->light % GUI_GLASS_LEVELS;
    reduce_check->value = look->reduce;
}

static void look_changed(ui_widget_t *widget)
{
    (void)widget;
    tried_look = (look_t){(uint8_t)quality_choice->value, (uint8_t)bend_choice->value,
                          (uint8_t)rainbow_choice->value, (uint8_t)light_choice->value, reduce_check->value != 0};
    trying = true;
    put_look(&tried_look);
    show_status();
    gui_refresh();
}

static void as_in_setup(ui_widget_t *widget)
{
    (void)widget;
    trying = false;
    put_look(&setup_look);
    show_look(&setup_look);
    show_status();
    gui_refresh();
}

static void open_setup(ui_widget_t *widget)
{
    (void)widget;
    if (gui_launch(GUI_SETUP, "appearance") < 0)
        gui_alert("Glass Lab", "Settings cannot be started.");
}

/* SETUP.CFG changed: what is tried here stays tried */
static void settings(void)
{
    setup_look = current_look();
    if (trying)
        put_look(&tried_look);
    else
        show_look(&setup_look);
    show_status();
}

static void background_chosen(ui_widget_t *widget)
{
    background = widget->value;
    stage_refresh();
}

static void moving_changed(ui_widget_t *widget)
{
    moving_background = widget->value != 0;
}

static void nothing(ui_widget_t *widget)
{
    (void)widget;
}

static void tick(uint32_t now)
{
    if (moving_background)
        phase += 2;
    if (dirty || animating(now))
        stage_refresh();
    show_status();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == 27)
        gui_quit();
}

static void row(int *y, const char *label, ui_widget_t **choice, const char *const *items, int value)
{
    int x = -(PANEL_W + MARGIN);
    ui_label(x, *y + 5, LABEL_W, label);
    *choice = ui_dropdown(x + LABEL_W, *y, PANEL_W - LABEL_W, items, GUI_GLASS_LEVELS, value, look_changed);
    *y += ROW_GAP;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = "Glass Lab", .width = 840, .height = 560, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    setup_look = current_look();
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    stage = ui_canvas(MARGIN, MARGIN, -(PANEL_W + 2 * MARGIN), -UI_STATUS_HEIGHT, paint_stage, stage_mouse);
    stage->flags |= UI_OPAQUE;
    int x = -(PANEL_W + MARGIN), y = MARGIN;
    ui_label(x, y, PANEL_W, "Try in this window")->flags |= UI_BOLD;
    y += 24;
    row(&y, "Quality", &quality_choice, qualities, setup_look.quality);
    row(&y, "Refraction", &bend_choice, bends, setup_look.bend);
    row(&y, "Dispersion", &rainbow_choice, rainbows, setup_look.rainbow);
    row(&y, "Edge light", &light_choice, lights, setup_look.light);
    reduce_check = ui_check(x, y, PANEL_W, "Reduce transparency and motion", setup_look.reduce, look_changed);
    y += ROW_GAP;
    ui_button(x, y, 112, "As in Settings", as_in_setup);
    ui_button(x + 120, y, PANEL_W - 120, "Open Settings...", open_setup)->flags |= UI_DEFAULT;
    y += ROW_GAP + 8;
    ui_label(x, y, PANEL_W, "Widgets")->flags |= UI_BOLD;
    y += 24;
    ui_tabs(x, y, PANEL_W, pages, 3, nothing);
    y += ROW_GAP;
    ui_button(x, y, 112, "Button", nothing);
    ui_button(x + 120, y, PANEL_W - 120, "Default", nothing)->flags |= UI_DEFAULT;
    y += ROW_GAP;
    ui_check(x, y, 112, "Check box", true, nothing);
    ui_radio(x + 120, y, 56, "A", 1, 0, true, nothing);
    ui_radio(x + 178, y, 56, "B", 1, 1, false, nothing);
    y += ROW_GAP;
    ui_slider(x, y, 112, 0, 100, 40, nothing);
    ui_spin(x + 120, y, PANEL_W - 120, 0, 99, 1, 7, nothing);
    y += ROW_GAP + 4;
    ui_label(x, y, PANEL_W, "Background")->flags |= UI_BOLD;
    y += 24;
    ui_dropdown(x, y, PANEL_W, backgrounds, BACK_COUNT, background, background_chosen);
    y += ROW_GAP;
    ui_check(x, y, PANEL_W, "Move the background", false, moving_changed);
    status = ui_status("");
    show_status();
    ui_run(&(gui_handlers_t){.key = key, .settings = settings, .tick = tick, .tick_ms = TICK_MS});
    return 0;
}
