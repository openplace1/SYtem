#include "lib/region.h"
#include "ui.h"

/* PASSWORD.BIN, a program of SYStore (its ID PASSWORD): makes strong random passwords from
   the kernel's generator (app_api->random, ChaCha20 over interrupt noise). Length 8 to 64,
   the kinds of characters to use (at least one of each kind chosen is in every password),
   and no look-alikes (0 O 1 l I |) if asked. Digits and symbols are tinted so the password is
   easy to read out; the bar under it says how strong it is in bits. Copy puts it on the
   clipboard. Only the choices are kept (PASSWORDS.CFG in the home folder), never a password. */

#define WIDTH 480
#define MARGIN 16
#define SHOW_H 104
#define LENGTH_MIN 8
#define LENGTH_MAX 64

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Passwords",
    .keys = "bdwy",
    .colors = {0x3E63DDu, 0x1F3FA8u, 0xFFFFFFu, 0xFFC53Du},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "            bbbbbbbb            ",
        "          bbbbbbbbbbbb          ",
        "         bbbb      bbbb         ",
        "        bbb          bbb        ",
        "        bbb          bbb        ",
        "        bbb          bbb        ",
        "        bbb          bbb        ",
        "        bbb          bbb        ",
        "     bbbbbbbbbbbbbbbbbbbbbb     ",
        "     bdddddddddddddddddddddb    ",
        "     bdddddddddddddddddddddb    ",
        "     bddddddddddddddddddddd     ",
        "     bdddddddddddddddddddddb    ",
        "     bddwwddwwddwwddwwddddd     ",
        "     bddwwddwwddwwddwwdddddb    ",
        "     bddddddddddddddddddddd     ",
        "     bddddddddddddddddddddd     ",
        "     bddddddddddddddddyyyddb    ",
        "     bdddddddddddddddddddddb    ",
        "     bddddddddddddddddddddd     ",
        "     bbbbbbbbbbbbbbbbbbbbbb     ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    KIND_LOWER,
    KIND_UPPER,
    KIND_DIGIT,
    KIND_SYMBOL,
    KINDS
};

static const char *const kind_chars[KINDS] = {"abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "0123456789",
                                              "!@#$%^&*()-_=+[]{};:,.<>/?~|"};
static const char look_alikes[] = "0O1lI|";

static int length = 20;
static bool use[KINDS] = {true, true, true, true};
static bool plain; /* no look-alikes */
static char password[LENGTH_MAX + 1];
static bool copied;
static char config_path[PATH_CAPACITY];

static ui_widget_t widgets[20];
static ui_widget_t *show, *length_slider, *length_label, *checks[KINDS], *plain_check;
static char length_text[32];

/* ------------------------------------------------------------------ settings */

static void load_settings(void)
{
    const char *home = app_api->env_get("HOME");
    text_append(text_append(config_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/PASSWORDS.CFG");
    char data[64];
    uint32_t size = 0;
    if (app_api->read_file(config_path, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *at = data;
    uint32_t values[2 + KINDS] = {0};
    unsigned got = 0;
    for (char *word; got < 2 + KINDS && (word = text_word(&at)); ++got)
        (void)text_parse_number(word, &values[got]);
    if (got < 2 + KINDS)
        return;
    length = values[0] >= LENGTH_MIN && values[0] <= LENGTH_MAX ? (int)values[0] : 20;
    plain = values[1] != 0;
    bool any = false;
    for (int k = 0; k < KINDS; ++k)
        any = any || (use[k] = values[2 + k] != 0);
    if (!any)
        use[KIND_LOWER] = true;
}

static void save_settings(void)
{
    char text[64], *end = text_append_number(text, (uint32_t)length);
    end = text_append(end, plain ? " 1" : " 0");
    for (int k = 0; k < KINDS; ++k)
        end = text_append(end, use[k] ? " 1" : " 0");
    end = text_append(end, "\n");
    (void)app_api->write_file(config_path, (const uint8_t *)text, (uint32_t)(end - text));
}

/* ------------------------------------------------------------------ passwords */

static bool look_alike(char c)
{
    for (const char *l = look_alikes; *l; ++l)
        if (*l == c)
            return true;
    return false;
}

/* The characters of the chosen kinds, and where each kind's part starts */
static int alphabet(char *out, int *kind_of)
{
    int n = 0;
    for (int k = 0; k < KINDS; ++k)
        if (use[k])
            for (const char *c = kind_chars[k]; *c; ++c)
                if (!plain || !look_alike(*c))
                {
                    kind_of[n] = k;
                    out[n++] = *c;
                }
    return n;
}

/* A uniform number below limit (limit at most 256): bytes that would favour some numbers are
   thrown away */
static int uniform(int limit)
{
    static uint8_t pool[64];
    static unsigned left;
    int top = 256 - 256 % limit;
    for (;;)
    {
        if (!left)
        {
            if (!app_api->random(pool, sizeof(pool)))
                return (int)(app_api->milliseconds() % (uint32_t)limit);
            left = sizeof(pool);
        }
        int value = pool[--left];
        pool[left] = 0;
        if (value < top)
            return value % limit;
    }
}

static void generate(void)
{
    char chars[128];
    int kind_of[128];
    int n = alphabet(chars, kind_of);
    if (!n)
        return;
    /* every chosen kind at least once; a password that misses one is made again */
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        bool seen[KINDS] = {false};
        for (int i = 0; i < length; ++i)
        {
            int at = uniform(n);
            password[i] = chars[at];
            seen[kind_of[at]] = true;
        }
        password[length] = '\0';
        bool all = true;
        for (int k = 0; k < KINDS; ++k)
            all = all && (!use[k] || seen[k]);
        if (all)
            break;
    }
    copied = false;
    ui_refresh(show);
}

/* About log2(n) in thousandths, from the highest bit and a straight line between powers */
static uint32_t log2_milli(uint32_t n)
{
    uint32_t power = 0;
    while ((2u << power) <= n)
        ++power;
    uint32_t base = 1u << power;
    return power * 1000u + (n - base) * 1000u / base;
}

static uint32_t strength_bits(void)
{
    char chars[128];
    int kind_of[128];
    int n = alphabet(chars, kind_of);
    return n > 1 ? (uint32_t)length * log2_milli((uint32_t)n) / 1000u : 0u;
}

/* ------------------------------------------------------------------ drawing */

static uint32_t char_color(char c)
{
    if (c >= '0' && c <= '9')
        return 0x1F6FEBu;
    if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z'))
        return 0xC4540Du;
    return theme->text;
}

static void paint_show(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_soft_round(a.x, a.y, a.w, a.h, 12, theme->field, 255);
    gfx_soft_edge(a.x, a.y, a.w, a.h, 12, theme->line, 255);
    /* the password in the fixed-width font, in up to two lines */
    int old = gfx_font(GFX_FONT_MONO);
    int cell = gfx_text_width("M");
    int per_line = (a.w - 32) / (cell ? cell : 8);
    if (per_line > 32)
        per_line = 32;
    int lines = (length + per_line - 1) / per_line;
    int scale = lines == 1 && length <= 24 ? 2 : 1;
    if (scale == 2)
        per_line = length;
    int line_h = FONT_HEIGHT * scale + 4;
    int y = a.y + 14 + (54 - lines * line_h) / 2;
    for (int line = 0; line < lines; ++line)
    {
        int first = line * per_line, count = length - first < per_line ? length - first : per_line;
        int x = a.x + (a.w - count * cell * scale) / 2;
        for (int i = 0; i < count; ++i)
        {
            char one[2] = {password[first + i], '\0'};
            if (scale == 2)
                gfx_text_scaled(x, y, one, 2, char_color(one[0]));
            else
                gfx_text(x, y, one, char_color(one[0]));
            x += cell * scale;
        }
        y += line_h;
    }
    gfx_font(old);
    /* how strong: a bar and words */
    uint32_t bits = strength_bits();
    const char *word = bits < 40 ? "Weak" : bits < 60 ? "Fair" : bits < 80 ? "Strong" : "Very strong";
    uint32_t color = bits < 40 ? 0xD1242Fu : bits < 60 ? 0xBF8700u : bits < 80 ? 0x2DA44Eu : 0x1A7F37u;
    int bar_w = a.w - 32, fill = (int)(bits >= 128 ? (uint32_t)bar_w : bits * (uint32_t)bar_w / 128u);
    int bar_y = a.y + a.h - 30;
    gfx_soft_round(a.x + 16, bar_y, bar_w, 6, 3, theme->line, 255);
    if (fill > 6)
        gfx_soft_round(a.x + 16, bar_y, fill, 6, 3, color, 255);
    char text[96], *end = text_append(text_append(text, tr(word)), " - ");
    end = text_append(text_append_number(text_append(end, tr("about ")), bits), tr(" bits"));
    if (copied)
        text_append(text_append(end, " - "), tr("copied"));
    gfx_text(a.x + 16, bar_y + 10, text, theme->muted);
}

/* ------------------------------------------------------------------ controls */

static void say_length(void)
{
    text_append_number(text_append(length_text, tr("Length: ")), (uint32_t)length);
    ui_set_text(length_label, length_text);
}

static void generate_clicked(ui_widget_t *widget)
{
    (void)widget;
    generate();
}

static void copy_clicked(ui_widget_t *widget)
{
    (void)widget;
    ui_copy(password, text_length(password));
    copied = true;
    ui_refresh(show);
}

static void length_moved(ui_widget_t *widget)
{
    length = widget->value < LENGTH_MIN ? LENGTH_MIN : widget->value > LENGTH_MAX ? LENGTH_MAX : widget->value;
    say_length();
    save_settings();
    generate();
}

static void kind_clicked(ui_widget_t *widget)
{
    int count = 0;
    for (int k = 0; k < KINDS; ++k)
    {
        if (widget == checks[k])
            use[k] = widget->value != 0;
        count += use[k];
    }
    if (!count) /* one kind stays */
    {
        for (int k = 0; k < KINDS; ++k)
            if (widget == checks[k])
                use[k] = true;
        widget->value = 1;
        ui_refresh(widget);
    }
    save_settings();
    generate();
}

static void plain_clicked(ui_widget_t *widget)
{
    plain = widget->value != 0;
    save_settings();
    generate();
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'c' || key == 'C'))
    {
        copy_clicked(0);
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    if (key == ' ' || key == '\n' || key == KEY_F5)
        generate();
    else if (key == 27)
        gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load_settings();
    int y = MARGIN + SHOW_H + 14;
    gui_spec_t spec = {.title = "Passwords", .width = WIDTH, .height = y + 44 + 40 + 2 * 30 + 30 + 20,
                       .flags = WINDOW_FIXED, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    show = ui_canvas(MARGIN, MARGIN, WIDTH - 2 * MARGIN, SHOW_H, paint_show, 0);
    ui_widget_t *make = ui_button(MARGIN, y, 150, "Generate", generate_clicked);
    make->flags |= UI_DEFAULT;
    ui_button(MARGIN + 160, y, 110, "Copy", copy_clicked);
    y += 44;
    length_label = ui_label(MARGIN, y + 4, 110, "");
    length_slider = ui_slider(MARGIN + 116, y, WIDTH - 2 * MARGIN - 116, LENGTH_MIN, LENGTH_MAX, length, length_moved);
    say_length();
    y += 40;
    static const char *const names[KINDS] = {"Small letters (a-z)", "Capital letters (A-Z)", "Digits (0-9)", "Symbols (!@#...)"};
    for (int k = 0; k < KINDS; ++k)
        checks[k] = ui_check(MARGIN + (k % 2) * 224, y + (k / 2) * 30, 216, names[k], use[k], kind_clicked);
    y += 2 * 30;
    plain_check = ui_check(MARGIN, y, WIDTH - 2 * MARGIN, "No look-alikes (0 O 1 l I |)", plain, plain_clicked);
    generate();
    ui_focus(make);
    ui_run(&(gui_handlers_t){.key = key});
    return 0;
}
