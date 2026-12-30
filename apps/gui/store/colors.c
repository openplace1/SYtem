#include "lib/region.h"
#include "ui.h"

/* COLORS.BIN, a sample program of SYStore (/Store/COLORS): picks a color and gives it as HEX,
   RGB and HSL for web pages, themes and pictures. Drag in the square for saturation and
   brightness and in the bar beside it for the hue, or type a HEX value such as #3E63DD. Copy
   puts one of the three on the clipboard; Keep adds the color to the palette under it (up to
   twelve, kept in COLORS.CFG of the home folder) and a click there picks it again; a right
   click forgets it. Lighter and darker shades of the color stand in a row of their own. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Colors",
    .keys = "rygbp",
    .colors = {0xE5484Du, 0xFFC53Du, 0x30A46Cu, 0x0090FFu, 0x8E4EC6u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "             yyyyyy             ",
        "          yyyyyyyyyyyy          ",
        "        rryyyyyyyyyyyygg        ",
        "       rrrryyyyyyyyyygggg       ",
        "      rrrrrryyyyyyyygggggg      ",
        "     rrrrrrrryyyyyyggggggg      ",
        "     rrrrrrrrryyyygggggggg      ",
        "    rrrrrrrrrrryygggggggggg     ",
        "    rrrrrrrrrrr  ggggggggggg    ",
        "    rrrrrrrrrr    gggggggggg    ",
        "    rrrrrrrrrr    gggggggggg    ",
        "    pppppppppp    bbbbbbbbbb    ",
        "    pppppppppp    bbbbbbbbbb    ",
        "    ppppppppppp  bbbbbbbbbbb    ",
        "    pppppppppppppbbbbbbbbbbb    ",
        "     ppppppppppppbbbbbbbbbb     ",
        "     ppppppppppppbbbbbbbbbb     ",
        "      pppppppppppbbbbbbbbb      ",
        "       ppppppppppbbbbbbbb       ",
        "        pppppppppbbbbbbb        ",
        "          pppppppbbbbb          ",
        "             ppppbb             ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#define KEEP_LIMIT 12
#define SQUARE 220
#define HUE_W 24

static ui_widget_t widgets[20];
static ui_widget_t *picker, *hex_field, *values, *palette;
static int hue = 225, saturation = 72, brightness = 87; /* 0..359, 0..100, 0..100: the picker */
static uint32_t color;    /* the color exactly as typed or picked (HSV in whole steps would round it) */
static char hex_text[16];
static uint32_t kept[KEEP_LIMIT];
static int kept_count;
static char config_path[PATH_CAPACITY];
static int dragging; /* 1 the square, 2 the hue bar */

static uint32_t hsv_rgb(int h, int s, int v)
{
    h %= 360;
    int c = v * s;               /* chroma, times 10000 */
    int x = c * (60 - (h % 120 - 60 < 0 ? 60 - h % 120 : h % 120 - 60)) / 60;
    int m = v * 100 - c;
    int r = 0, g = 0, b = 0;
    switch (h / 60)
    {
    case 0: r = c, g = x; break;
    case 1: r = x, g = c; break;
    case 2: g = c, b = x; break;
    case 3: g = x, b = c; break;
    case 4: r = x, b = c; break;
    default: r = c, b = x; break;
    }
    r = ((r + m) * 255 + 5000) / 10000;
    g = ((g + m) * 255 + 5000) / 10000;
    b = ((b + m) * 255 + 5000) / 10000;
    return (uint32_t)(r << 16 | g << 8 | b);
}

static void rgb_hsv(uint32_t rgb, int *h, int *s, int *v)
{
    int r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    int max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int d = max - min;
    *v = (max * 100 + 127) / 255;
    *s = max ? (d * 100 + max / 2) / max : 0;
    if (!d)
        return; /* gray: the hue stays */
    int hh = max == r ? 60 * (g - b) / d : max == g ? 120 + 60 * (b - r) / d : 240 + 60 * (r - g) / d;
    *h = (hh + 360) % 360;
}

static uint32_t current(void)
{
    return color;
}

/* A color typed, kept or given: the picker moves to it, the color stays exact */
static void set_rgb(uint32_t rgb)
{
    color = rgb;
    rgb_hsv(rgb, &hue, &saturation, &brightness);
}

static char *hex_of(char *out, uint32_t rgb)
{
    static const char digits[] = "0123456789ABCDEF";
    *out++ = '#';
    for (int shift = 20; shift >= 0; shift -= 4)
        *out++ = digits[rgb >> shift & 15];
    *out = '\0';
    return out;
}

static char *rgb_text(char *out, uint32_t rgb)
{
    out = text_append_number(text_append(out, "rgb("), rgb >> 16 & 255);
    out = text_append_number(text_append(out, ", "), rgb >> 8 & 255);
    return text_append(text_append_number(text_append(out, ", "), rgb & 255), ")");
}

static char *hsl_text(char *out, uint32_t rgb)
{
    int r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    int max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int l2 = max + min; /* lightness times 510 */
    int d = max - min, s = 0, h = 0;
    if (d)
    {
        s = l2 <= 255 ? d * 100 / l2 : d * 100 / (510 - l2);
        int ignored_s, ignored_v;
        h = hue;
        rgb_hsv(rgb, &h, &ignored_s, &ignored_v);
    }
    out = text_append_number(text_append(out, "hsl("), (uint32_t)h);
    out = text_append(text_append_number(text_append(out, ", "), (uint32_t)s), "%");
    return text_append(text_append_number(text_append(out, ", "), (uint32_t)((l2 * 100 + 255) / 510)), "%)");
}

static void save_kept(void)
{
    char data[KEEP_LIMIT * 9 + 4], *end = data;
    for (int i = 0; i < kept_count; ++i)
        end = text_append(hex_of(end, kept[i]), "\n");
    (void)app_api->write_file(config_path, (const uint8_t *)data, (uint32_t)(end - data));
}

static bool parse_hex(const char *text, uint32_t *rgb)
{
    while (*text == ' ' || *text == '#')
        ++text;
    uint32_t value = 0;
    int digits = 0;
    for (; *text && *text != ' '; ++text, ++digits)
    {
        char c = *text;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return false;
        value = value << 4 | (uint32_t)d;
    }
    if (digits == 3) /* #RGB */
        value = (value >> 8 & 15) * 0x110000u | (value >> 4 & 15) * 0x1100u | (value & 15) * 0x11u;
    else if (digits != 6)
        return false;
    *rgb = value;
    return true;
}

static void kept_line(char *line)
{
    uint32_t rgb;
    if (kept_count < KEEP_LIMIT && parse_hex(line, &rgb))
        kept[kept_count++] = rgb;
}

static void show_color(bool field_too)
{
    if (field_too)
    {
        hex_of(hex_text, current());
        ui_set_text(hex_field, hex_text);
    }
    ui_refresh(picker);
    ui_refresh(values);
    ui_refresh(palette);
}

static void hex_typed(ui_widget_t *widget)
{
    (void)widget;
    uint32_t rgb;
    if (parse_hex(hex_text, &rgb))
    {
        set_rgb(rgb);
        show_color(false);
    }
}

static void copy_value(int which)
{
    char text[40];
    uint32_t rgb = current();
    char *end = which == 0 ? hex_of(text, rgb) : which == 1 ? rgb_text(text, rgb) : hsl_text(text, rgb);
    ui_copy(text, (unsigned)(end - text));
}

static void copy_hex(ui_widget_t *widget) { (void)widget; copy_value(0); }
static void copy_rgb(ui_widget_t *widget) { (void)widget; copy_value(1); }
static void copy_hsl(ui_widget_t *widget) { (void)widget; copy_value(2); }

static void keep(ui_widget_t *widget)
{
    (void)widget;
    uint32_t rgb = current();
    for (int i = 0; i < kept_count; ++i)
        if (kept[i] == rgb)
            return;
    if (kept_count == KEEP_LIMIT)
    {
        for (int i = 1; i < KEEP_LIMIT; ++i)
            kept[i - 1] = kept[i];
        --kept_count;
    }
    kept[kept_count++] = rgb;
    save_kept();
    ui_refresh(palette);
    ui_focus(hex_field);
}

static void paint_picker(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    /* the square: saturation to the right, brightness up */
    for (int y = 0; y < SQUARE; y += 2)
        for (int x = 0; x < SQUARE; x += 2)
            gfx_fill(a.x + x, a.y + y, 2, 2, hsv_rgb(hue, x * 100 / (SQUARE - 1), 100 - y * 100 / (SQUARE - 1)));
    gfx_soft_edge(a.x, a.y, SQUARE, SQUARE, 4, theme->line, 255);
    int px = a.x + saturation * (SQUARE - 1) / 100, py = a.y + (100 - brightness) * (SQUARE - 1) / 100;
    gfx_soft_edge(px - 8, py - 8, 16, 16, 8, 0xFFFFFFu, 255);
    gfx_soft_edge(px - 9, py - 9, 18, 18, 9, 0x000000u, 120);
    /* the hue bar */
    int hx = a.x + SQUARE + 14;
    for (int y = 0; y < SQUARE; ++y)
        gfx_fill(hx, a.y + y, HUE_W, 1, hsv_rgb(y * 359 / (SQUARE - 1), 100, 100));
    int hy = a.y + hue * (SQUARE - 1) / 359;
    gfx_soft_edge(hx - 3, hy - 4, HUE_W + 6, 8, 4, theme->text, 255);
    /* the color itself, and shades of it */
    int sx = hx + HUE_W + 18, sw = a.x + a.w - sx;
    if (sw > 40)
    {
        gfx_soft_shadow(sx, a.y + 4, sw, 120, 16, 8, 50);
        gfx_soft_round(sx, a.y, sw, 120, 16, current(), 255);
        int shade_w = (sw - 4 * 6) / 5;
        /* two lighter (less saturated, brighter), the color, two darker */
        for (int i = 0; i < 5; ++i)
        {
            uint32_t shade = i < 2   ? hsv_rgb(hue, saturation * (i + 1) / 3, brightness + (100 - brightness) * (2 - i) / 3)
                             : i == 2 ? current()
                                      : hsv_rgb(hue, saturation, brightness * (5 - i) / 3);
            gfx_soft_round(sx + i * (shade_w + 6), a.y + 132, shade_w, 36, 8, shade, 255);
        }
        const char *hint = tr("Lighter and darker");
        gfx_text_fit(sx, a.y + 176, hint, sw, theme->muted);
    }
}

/* x and y in the picker (canvas events are local) */
static void pick_at(int x, int y)
{
    if (dragging == 1)
    {
        int sx = x, sy = y;
        sx = sx < 0 ? 0 : sx >= SQUARE ? SQUARE - 1 : sx;
        sy = sy < 0 ? 0 : sy >= SQUARE ? SQUARE - 1 : sy;
        saturation = sx * 100 / (SQUARE - 1);
        brightness = 100 - sy * 100 / (SQUARE - 1);
    }
    else if (dragging == 2)
    {
        int hy = y;
        hy = hy < 0 ? 0 : hy >= SQUARE ? SQUARE - 1 : hy;
        hue = hy * 359 / (SQUARE - 1);
    }
    color = hsv_rgb(hue, saturation, brightness);
    show_color(true);
}

static void picker_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event == UI_MOUSE_PRESS)
    {
        int hx = SQUARE + 14;
        dragging = x < SQUARE + 6 && y < SQUARE ? 1 : (x >= hx - 4 && x < hx + HUE_W + 4 && y < SQUARE) ? 2 : 0;
        if (dragging)
            pick_at(x, y);
    }
    else if (event == UI_MOUSE_DRAG && dragging)
        pick_at(x, y);
    else if (event == UI_MOUSE_RELEASE)
        dragging = 0;
}

static void paint_values(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    char text[40];
    uint32_t rgb = current();
    rgb_text(text, rgb);
    gfx_text_fit(a.x, a.y + 6, text, a.w, theme->text);
    hsl_text(text, rgb);
    gfx_text_fit(a.x, a.y + 6 + 36, text, a.w, theme->text);
}

static void paint_palette(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    if (!kept_count)
    {
        gfx_text_fit(a.x, a.y + 10, tr("Keep adds the color here."), a.w, theme->muted);
        return;
    }
    for (int i = 0; i < kept_count; ++i)
    {
        int x = a.x + i * 36;
        if (x + 30 > a.x + a.w)
            break;
        gfx_soft_round(x, a.y + 2, 30, 30, 8, kept[i], 255);
        gfx_soft_edge(x, a.y + 2, 30, 30, 8, kept[i] == current() ? theme->text : theme->line, 255);
    }
}

static void palette_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)y;
    (void)widget;
    int i = x / 36;
    if (i < 0 || i >= kept_count)
        return;
    if (event == UI_MOUSE_PRESS)
    {
        set_rgb(kept[i]);
        show_color(true);
    }
    else if (event == UI_MOUSE_RIGHT)
    {
        for (int k = i + 1; k < kept_count; ++k)
            kept[k - 1] = kept[k];
        --kept_count;
        save_kept();
        ui_refresh(palette);
    }
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    const char *home = app_api->env_get("HOME");
    text_append(text_append(config_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/COLORS.CFG");
    (void)text_file_lines(config_path, kept_line);
    const char *argument = text_arguments();
    uint32_t start;
    color = hsv_rgb(hue, saturation, brightness);
    if (argument && parse_hex(argument, &start))
        set_rgb(start);
    gui_spec_t spec = {.title = "Colors", .width = 520, .height = 470, .min_width = 500, .min_height = 450,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    picker = ui_canvas(16, 16, -16, SQUARE, paint_picker, picker_mouse);
    picker->flags |= UI_OPAQUE;
    int y = 16 + SQUARE + 18;
    ui_label(16, y + 4, 50, "HEX")->flags |= UI_MUTED;
    hex_field = ui_field(66, y, 120, hex_text, sizeof(hex_text), hex_typed);
    ui_button(194, y, 70, "Copy", copy_hex);
    ui_button(-110, y, 94, "Keep", keep)->flags |= UI_DEFAULT;
    values = ui_canvas(66, y + 36, 200, 66, paint_values, 0);
    ui_label(16, y + 42, 50, "RGB")->flags |= UI_MUTED;
    ui_label(16, y + 78, 50, "HSL")->flags |= UI_MUTED;
    ui_button(274, y + 36, 70, "Copy", copy_rgb);
    ui_button(274, y + 72, 70, "Copy", copy_hsl);
    ui_label(16, y + 118, -16, "Palette (a right click forgets a color)")->flags |= UI_MUTED;
    palette = ui_canvas(16, y + 140, -16, 36, paint_palette, palette_mouse);
    ui_layout();
    show_color(true);
    ui_focus(hex_field);
    ui_run(0);
    return 0;
}
