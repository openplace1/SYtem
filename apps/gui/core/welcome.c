#include "lib/region.h"
#include "accounts.h"
#include "gui.h"

/* /GUI/Core/Welcome.bin: the welcome after an installation, which /GUI/Desktop.bin starts while
   /System/FIRSTRUN.TXT is there. One frosted glass card over the wallpaper takes the steps,
   which cross-fade into each other while the card eases to its new height:
     Language   Polski, English, Deutsch, Français, Español or Italiano: the texts change at once
     Region     keyboard (Polish programmer's or US), time zone (with summer time), date format
     Account    the first account, an administrator: name, password twice, automatic login
     Look       wallpaper (the two made for the welcome and others), light or dark, the accent
                color; the background shows the choice at once
     Done       the settings are written, the account made, FIRSTRUN.TXT removed, TOUR.TXT
                written (the first desktop shows /GUI/Apps/Tour.bin), and the session leader
                logs in to the new account (GUI_MSG_LOGIN).
   The accounts ticket is given to this file only (src/levels.c). */

#define CARD_W 460
#define CARD_RADIUS 22
#define PAD 32
#define ROW 40
#define BUTTON_H 38
#define FIELD_H 36
#define FADE_MS 300u
#define HEIGHT_MS 360u
#define INTRO_MS 520u
#define OUTRO_MS 420u
#define WALLPAPER_COUNT 6
#define THUMB_W 112
#define THUMB_H 70

enum
{
    PAGE_LANGUAGE,
    PAGE_REGION,
    PAGE_ACCOUNT,
    PAGE_LOOK,
    PAGE_DONE,
    PAGE_COUNT
};

/* Hit areas of the page shown, in screen places */
enum
{
    ID_NEXT = 1,
    ID_BACK,
    ID_KEY_PL,
    ID_KEY_US,
    ID_ZONE_LEFT,
    ID_ZONE_RIGHT,
    ID_LANGUAGE = 10, /* + the place in region_language_code(); up to 16 */
    ID_DATE = 20,
    ID_FIELD = 30,
    ID_AUTO = 40,
    ID_WALL = 50,
    ID_LIGHT = 60,
    ID_DARK,
    ID_ACCENT = 70
};

typedef struct
{
    rect_t area;
    int id;
} spot_t;

static spot_t spots[48];
static unsigned spot_count;
static bool recording;
static int hover = -1, pressed = -1;

static int page = PAGE_LANGUAGE, previous_page = -1;
static uint32_t page_at;    /* when the cross-fade began */
static int height_from, height_to;
static uint32_t intro_at, outro_at;
static uint32_t leader;
static bool waiting;        /* the leader logs in */

/* Choices */
static region_t chosen_region = {.language = "pl", .keyboard = "pl", .zone = "Europe/Warsaw"};
static unsigned zone_index;
static uint8_t date_format = DATE_DMY;
static char name[ACCOUNT_NAME_CAPACITY];
static char password[ACCOUNT_PASSWORD_CAPACITY];
static char again[ACCOUNT_PASSWORD_CAPACITY];
static int field_focus;
static bool automatic;
static uint32_t automatic_at; /* when the switch was flipped, for its motion */
static const char *account_error;
static unsigned wallpaper;
static bool dark;
static bool theme_touched;
static unsigned accent;

static const char *const wallpapers[WALLPAPER_COUNT] = {"Silk", "Dusk", "Aurora", "Alpine", "Lagoon", "Nebula"};
static const bool wallpaper_dark[WALLPAPER_COUNT] = {false, true, true, false, false, true};
static const uint32_t accents[] = {0x2F81F7u, 0x8957E5u, 0xDB61A2u, 0xF85149u, 0xF0883Eu, 0x3FB950u, 0x6E7781u};
#define ACCENT_COUNT (sizeof(accents) / sizeof(accents[0]))

/* Pictures: the background at the screen size, its blurred copy for the glass, the card's two
   pages for the cross-fade, and the thumbnails of the wallpapers */
static uint32_t *sharp, *blurred, *card_now, *card_old, *thumbs, *frame;
static bool thumbs_made;

static uint32_t mix(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8)
    {
        uint32_t x = a >> shift & 255u, y = b >> shift & 255u;
        out |= ((x * (255u - t) + y * t + 127u) / 255u) << shift;
    }
    return out;
}

/* Smooth steps: ease out for things that arrive, a soft spring for the card's height */
static unsigned ease_out(uint32_t passed, uint32_t length)
{
    if (passed >= length)
        return 256;
    uint32_t t = passed * 256u / length, u = 256u - t;
    return 256u - u * u / 256u * u / 256u;
}

static int spring(int from, int to, uint32_t passed)
{
    if (passed >= HEIGHT_MS)
        return to;
    /* overshoots a little, then settles: 1 - (1 - t)^3 * (1 - 2.2 t) */
    int t = (int)(passed * 1024u / HEIGHT_MS), u = 1024 - t;
    int64_t bounce = (int64_t)u * u / 1024 * u / 1024 * (1024 - t * 22 / 10) / 1024;
    return from + (int)((int64_t)(to - from) * (1024 - bounce) / 1024);
}

static void *shared(uint32_t bytes)
{
    uintptr_t address = 0;
    return app_api->shm_create(bytes, 0, &address) < 0 ? 0 : (void *)address;
}

/* A box blur of a small copy, three times */
static void blur(uint32_t *pixels, int width, int height, int radius)
{
    static uint32_t line[512];
    for (int pass = 0; pass < 3; ++pass)
    {
        for (int y = 0; y < height; ++y)
        {
            uint32_t *row = pixels + y * width;
            for (int x = 0; x < width; ++x)
                line[x] = row[x];
            for (int x = 0; x < width; ++x)
            {
                unsigned r = 0, g = 0, b = 0, n = 0;
                for (int k = -radius; k <= radius; ++k)
                {
                    int at = x + k < 0 ? 0 : x + k >= width ? width - 1 : x + k;
                    r += line[at] >> 16 & 255u, g += line[at] >> 8 & 255u, b += line[at] & 255u, ++n;
                }
                row[x] = (r / n) << 16 | (g / n) << 8 | b / n;
            }
        }
        for (int x = 0; x < width; ++x)
        {
            for (int y = 0; y < height; ++y)
                line[y] = pixels[y * width + x];
            for (int y = 0; y < height; ++y)
            {
                unsigned r = 0, g = 0, b = 0, n = 0;
                for (int k = -radius; k <= radius; ++k)
                {
                    int at = y + k < 0 ? 0 : y + k >= height ? height - 1 : y + k;
                    r += line[at] >> 16 & 255u, g += line[at] >> 8 & 255u, b += line[at] & 255u, ++n;
                }
                pixels[y * width + x] = (r / n) << 16 | (g / n) << 8 | b / n;
            }
        }
    }
}

static void wallpaper_path(char *path, unsigned index)
{
    path[0] = '\0';
    text_append(text_append(text_append(path, "/Pictures/Wallpapers/"), wallpapers[index]), ".jpg");
}

/* The part of a picture that fills width x height, cut in the middle */
static rect_t filling(const gui_image_t *picture, int width, int height)
{
    rect_t part = {0, 0, picture->width, picture->height};
    if (picture->width * height > picture->height * width)
    {
        part.w = picture->height * width / height;
        part.x = (picture->width - part.w) / 2;
    }
    else
    {
        part.h = picture->width * height / width;
        part.y = (picture->height - part.h) / 2;
    }
    return part;
}

/* The chosen wallpaper fills the screen; the glass behind the card is a blurred copy */
static void make_background(void)
{
    int width = gui_width(), height = gui_height();
    if (!sharp || !blurred)
        return;
    char path[64];
    wallpaper_path(path, wallpaper);
    gui_image_t picture;
    if (!image_load(path, &picture))
    {
        rect_t part = filling(&picture, width, height);
        image_scale_part(&picture, &part, sharp, width, height, width);
        image_free(&picture);
    }
    else
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                sharp[y * width + x] = mix(dark ? 0x1B2A4Au : 0xCFDDF2u, dark ? 0x07090Du : 0xF4F6FBu,
                                           (unsigned)(y * 255 / height));
    int small_w = (width + 7) / 8, small_h = (height + 7) / 8;
    static uint32_t small[256 * 160];
    if (small_w > 256 || small_h > 160)
        small_w = 256, small_h = 160;
    for (int y = 0; y < small_h; ++y)
        for (int x = 0; x < small_w; ++x)
            small[y * small_w + x] = sharp[(y * height / small_h) * width + x * width / small_w];
    blur(small, small_w, small_h, 2);
    for (int y = 0; y < height; ++y)
    {
        int fy = y * (small_h - 1) * 256 / (height > 1 ? height - 1 : 1);
        int y0 = fy >> 8, y1 = y0 + 1 < small_h ? y0 + 1 : y0;
        unsigned ty = (unsigned)(fy & 255);
        for (int x = 0; x < width; ++x)
        {
            int fx = x * (small_w - 1) * 256 / (width > 1 ? width - 1 : 1);
            int x0 = fx >> 8, x1 = x0 + 1 < small_w ? x0 + 1 : x0;
            unsigned tx = (unsigned)(fx & 255);
            uint32_t top = mix(small[y0 * small_w + x0], small[y0 * small_w + x1], tx);
            uint32_t bottom = mix(small[y1 * small_w + x0], small[y1 * small_w + x1], tx);
            blurred[y * width + x] = mix(top, bottom, ty);
        }
    }
}

static void make_thumbs(void)
{
    thumbs_made = true;
    if (!thumbs)
        return;
    for (unsigned i = 0; i < WALLPAPER_COUNT; ++i)
    {
        char path[64];
        wallpaper_path(path, i);
        gui_image_t picture;
        uint32_t *thumb = thumbs + i * THUMB_W * THUMB_H;
        if (!image_load_small(path, THUMB_W, THUMB_H, &picture))
        {
            rect_t part = filling(&picture, THUMB_W, THUMB_H);
            image_scale_part(&picture, &part, thumb, THUMB_W, THUMB_H, THUMB_W);
            image_free(&picture);
        }
        else
            for (int p = 0; p < THUMB_W * THUMB_H; ++p)
                thumb[p] = wallpaper_dark[i] ? 0x1B2A4Au : 0xDCE6F5u;
    }
}

/* Colors of the card: frosted white in light, frosted dark in dark */
static uint32_t tint(void)
{
    return dark ? 0x1A1D24u : 0xFFFFFFu;
}

static unsigned tint_alpha(void)
{
    return dark ? 178 : 168;
}

static uint32_t ink(void)
{
    return dark ? 0xF2F4F8u : 0x16191Fu;
}

static uint32_t muted(void)
{
    return dark ? 0xA9B1BDu : 0x5B6472u;
}

static uint32_t chosen_accent(void)
{
    return accents[accent];
}

static uint32_t soft_fill(void)
{
    return dark ? 0x2A2F39u : 0xEEF1F6u;
}

static uint32_t soft_line(void)
{
    return dark ? 0x3A404Cu : 0xD5DBE4u;
}

/* Page content, drawn into a card picture at card places */

static int card_x, card_y; /* where the card is on the screen, for the hit areas */

static void spot(int x, int y, int w, int h, int id)
{
    if (recording && spot_count < sizeof(spots) / sizeof(spots[0]))
        spots[spot_count++] = (spot_t){{card_x + x, card_y + y, w, h}, id};
}

static void center(int y, const char *text, uint32_t color)
{
    gfx_text((CARD_W - gfx_text_width(text)) / 2, y, text, color);
}

static void title(int y, const char *text, const char *line)
{
    text = tr(text);
    int width = gfx_text_width(text) * 2;
    gfx_text_scaled((CARD_W - width) / 2, y, text, 2, ink());
    if (line)
    {
        line = tr(line);
        int lines = gfx_text_lines(line, CARD_W - 2 * PAD);
        if (lines <= 1)
            center(y + 2 * FONT_HEIGHT + 10, line, muted());
        else
            gfx_text_wrap(PAD, y + 2 * FONT_HEIGHT + 10, line, CARD_W - 2 * PAD, FONT_HEIGHT + 3, muted());
    }
}

static void button(int x, int y, int w, const char *text, int id, bool primary, bool enabled)
{
    text = tr(text);
    bool lit = hover == id && enabled, down = pressed == id && enabled;
    uint32_t color = primary ? (enabled ? chosen_accent() : soft_line()) : soft_fill();
    if (lit)
        color = mix(color, primary ? 0xFFFFFFu : (dark ? 0xFFFFFFu : 0x000000u), primary ? 36 : 14);
    int inset = down ? 1 : 0;
    /* liquid glass (README: Wygląd szkła); plain when the glass is Simple */
    if (!gfx_lens(x + inset, y + inset, w - 2 * inset, BUTTON_H - 2 * inset, BUTTON_H / 2, color, primary ? 236u : 205u, 0))
        gfx_soft_round(x + inset, y + inset, w - 2 * inset, BUTTON_H - 2 * inset, BUTTON_H / 2, color, 255);
    int was = gfx_font(GFX_FONT_BOLD);
    gfx_text(x + (w - gfx_text_width(text)) / 2, y + (BUTTON_H - FONT_HEIGHT) / 2,
             text, primary ? 0xFFFFFFu : ink());
    gfx_font(was);
    if (enabled)
        spot(x, y, w, BUTTON_H, id);
}

/* A row of choices in one pill; the chosen one is lifted in the accent color */
/* A row of up to four choices; names of languages stay in their own language (own) */
static void choices(int y, const char *const *names, unsigned count, unsigned chosen, int id, bool own)
{
    int widths[4], total = 8;
    const char *shown[4];
    for (unsigned i = 0; i < count; ++i)
    {
        shown[i] = own ? names[i] : tr(names[i]);
        total += widths[i] = gfx_text_width(shown[i]) + 30;
    }
    int x = (CARD_W - total) / 2;
    gfx_soft_round(x, y, total, 36, 18, soft_fill(), 255);
    int at = x + 4;
    for (unsigned i = 0; i < count; ++i)
    {
        if (i == chosen)
            gfx_soft_round(at, y + 4, widths[i], 28, 14, chosen_accent(), 255);
        else if (hover == id + (int)i)
            gfx_soft_round(at, y + 4, widths[i], 28, 14, soft_line(), 255);
        gfx_text(at + 15, y + 10, shown[i], i == chosen ? 0xFFFFFFu : ink());
        spot(at, y + 4, widths[i], 28, id + (int)i);
        at += widths[i];
    }
}

static void label(int y, const char *text)
{
    center(y, tr(text), muted());
}

/* The bottom row of every page: Back on the left, the main button on the right */
static int bottom(int height, const char *main, bool enabled, bool back)
{
    int y = height - PAD - BUTTON_H;
    button(CARD_W - PAD - 150, y, 150, main, ID_NEXT, true, enabled);
    if (back)
        button(PAD, y, 110, "Back", ID_BACK, false, true);
    return y;
}

static void dots(int height)
{
    int x = CARD_W / 2 - (PAGE_COUNT * 12 + 10) / 2, y = height - PAD - BUTTON_H - 22;
    for (int i = 0; i < PAGE_COUNT; ++i)
    {
        bool now = i == page;
        gfx_soft_round(x, y, now ? 18 : 6, 6, 3, now ? chosen_accent() : soft_line(), 255);
        x += (now ? 18 : 6) + 6;
    }
}

static int page_height(int which)
{
    switch (which)
    {
    case PAGE_LANGUAGE:
        return 360;
    case PAGE_REGION:
        return 420;
    case PAGE_ACCOUNT:
        return 430;
    case PAGE_LOOK:
        return 450;
    default:
        return 330;
    }
}

static const unsigned *language_order; /* the place of each choice in region_language_code() */

static void paint_language(int height)
{
    gfx_text_scaled((CARD_W - gfx_text_width("SYtem") * 3) / 2, PAD + 6, "SYtem", 3, ink());
    title(PAD + 3 * FONT_HEIGHT + 30, "Welcome", "Choose your language");
    int y = PAD + 3 * FONT_HEIGHT + 30 + 2 * FONT_HEIGHT + 46;
    /* Polish first, as SYtem is at home there; then English and the others, three a row */
    static const unsigned order[REGION_LANGUAGE_COUNT] = {1, 0, 2, 3, 4, 5};
    const char *names[REGION_LANGUAGE_COUNT];
    unsigned chosen = 0;
    for (unsigned i = 0; i < REGION_LANGUAGE_COUNT; ++i)
    {
        names[i] = region_language_name(order[i]);
        if (order[i] == region_language_index())
            chosen = i;
    }
    for (unsigned row = 0; row < REGION_LANGUAGE_COUNT; row += 3)
        choices(y + (int)(row / 3) * 44, names + row, 3, chosen - row < 3 ? chosen - row : 99, ID_LANGUAGE + (int)row, true);
    language_order = order;
    bottom(height, "Continue", true, false);
}

static void date_example(char *out, unsigned format)
{
    rtc_time_t now;
    if (!region_now(&now))
        now = (rtc_time_t){2026, 12, 31, 12, 0, 0};
    out[0] = '\0';
    char *end = out;
    if (format == DATE_ISO)
    {
        end = text_append_number(end, now.year);
        end = text_append_two_digits(text_append(end, "-"), now.month);
        (void)text_append_two_digits(text_append(end, "-"), now.day);
    }
    else if (format == DATE_DMY)
    {
        end = text_append_two_digits(end, now.day);
        end = text_append_two_digits(text_append(end, "."), now.month);
        (void)text_append_number(text_append(end, "."), now.year);
    }
    else
    {
        end = text_append_two_digits(end, now.month);
        end = text_append_two_digits(text_append(end, "/"), now.day);
        (void)text_append_number(text_append(end, "/"), now.year);
    }
}

static void paint_region(int height)
{
    title(PAD, "Language and region", 0);
    int y = PAD + 2 * FONT_HEIGHT + 26;
    label(y, "Keyboard");
    static const char *const keys[] = {"Polish (programmer's)", "US"};
    choices(y + 22, keys, 2, chosen_region.keyboard[0] == 'p' ? 0 : 1, ID_KEY_PL, false);
    y += 22 + 36 + 18;
    label(y, "Time zone");
    y += 22;
    int w = CARD_W - 2 * PAD;
    gfx_soft_round(PAD, y, w, 36, 18, soft_fill(), 255);
    const char *zone = region_zone_name(zone_index);
    int was = gfx_font(GFX_FONT_BOLD);
    center(y + 10, zone, ink());
    gfx_font(was);
    for (int side = 0; side < 2; ++side)
    {
        int id = side ? ID_ZONE_RIGHT : ID_ZONE_LEFT;
        int cx = side ? PAD + w - 18 : PAD + 18, cy = y + 18;
        if (hover == id)
            gfx_soft_round(cx - 14, cy - 14, 28, 28, 14, soft_line(), 255);
        int dir = side ? 1 : -1;
        gfx_soft_line((cx - 3 * dir) * 16, (cy - 6) * 16, (cx + 3 * dir) * 16, cy * 16, 34, ink(), 255);
        gfx_soft_line((cx + 3 * dir) * 16, cy * 16, (cx - 3 * dir) * 16, (cy + 6) * 16, 34, ink(), 255);
        spot(cx - 16, cy - 16, 32, 32, id);
    }
    /* the time there now */
    rtc_time_t now;
    if (app_api->rtc_read(&now))
    {
        int offset = region_zone_offset(zone, &now);
        int minutes = now.hour * 60 + now.minute + offset;
        minutes = ((minutes % 1440) + 1440) % 1440;
        char text[16] = "";
        (void)text_append_two_digits(text_append(text_append_two_digits(text, (unsigned)minutes / 60), ":"),
                                     (unsigned)minutes % 60);
        center(y + 44, text, muted());
    }
    y += 36 + 36;
    label(y, "Date format");
    char examples[3][16];
    static const unsigned formats[] = {DATE_DMY, DATE_ISO, DATE_MDY};
    const char *names[3];
    unsigned chosen = 0;
    for (unsigned i = 0; i < 3; ++i)
    {
        date_example(examples[i], formats[i]);
        names[i] = examples[i];
        if (formats[i] == date_format)
            chosen = i;
    }
    choices(y + 22, names, 3, chosen, ID_DATE, false);
    bottom(height, "Continue", true, true);
    dots(height);
}

static void field(int y, int index, const char *placeholder, const char *text, bool secret)
{
    int x = PAD, w = CARD_W - 2 * PAD;
    bool focused = field_focus == index;
    gfx_soft_round(x, y, w, FIELD_H, FIELD_H / 2, soft_fill(), 255);
    gfx_soft_edge(x, y, w, FIELD_H, FIELD_H / 2, focused ? chosen_accent() : soft_line(), 255);
    int tx = x + 16, ty = y + (FIELD_H - FONT_HEIGHT) / 2;
    if (!text[0])
        gfx_text(tx, ty, tr(placeholder), muted());
    else if (secret)
    {
        unsigned length = text_length(text);
        for (unsigned i = 0; i < length && i < 30; ++i)
            gfx_soft_round(tx + (int)i * 12, y + FIELD_H / 2 - 4, 8, 8, 4, ink(), 255);
        tx += (int)(length < 30 ? length : 30) * 12 - 4;
    }
    else
        tx = gfx_text(tx, ty, text, ink());
    if (focused)
        gfx_fill(text[0] ? tx + 2 : x + 15, y + 9, 2, FIELD_H - 18, chosen_accent());
    spot(x, y, w, FIELD_H, ID_FIELD + index);
}

static void paint_account(int height)
{
    title(PAD, "Create your account", "It is an administrator of this computer.");
    int y = PAD + 2 * FONT_HEIGHT + 10 + FONT_HEIGHT + 24;
    field(y, 0, "Your name (a-z, 0-9)", name, false);
    field(y + FIELD_H + 12, 1, "Password", password, true);
    field(y + 2 * (FIELD_H + 12), 2, "Password again", again, true);
    y += 3 * (FIELD_H + 12) + 4;
    /* the switch for the automatic login */
    int sx = PAD, sw = 40, sh = 22;
    /* the knob slides over, stretching on the way and squashing a little as it arrives */
    uint32_t passed = app_api->milliseconds() - automatic_at;
    unsigned t = automatic_at ? motion_ease(passed, 300) : 256;
    unsigned progress = automatic ? t : 256 - t;
    int stretch = (int)(t * (256 - t)) * 10 / 16384;
    int squash = automatic_at && passed > 200 ? motion_spring(passed - 200, 320) * 2 / 256 : 0;
    gfx_soft_round(sx, y, sw, sh, sh / 2, soft_line(), 255);
    if (progress)
        gfx_soft_round(sx, y, sw, sh, sh / 2, chosen_accent(), progress >= 256 ? 255 : progress);
    int knob_w = sh - 4 + stretch - squash, knob_h = sh - 4 + squash;
    int knob = sx + 2 + (sw - 4 - knob_w) * (int)progress / 256;
    if (!gfx_lens(knob, y + 2 - squash / 2, knob_w, knob_h, knob_h / 2, 0xFFFFFFu, 200u, 0))
        gfx_soft_round(knob, y + 2 - squash / 2, knob_w, knob_h, knob_h / 2, 0xFFFFFFu, 255);
    gfx_text(sx + sw + 12, y + (sh - FONT_HEIGHT) / 2, tr("Sign in automatically"), ink());
    spot(sx, y - 4, CARD_W - 2 * PAD, sh + 8, ID_AUTO);
    if (account_error)
        gfx_text_wrap(PAD, y + sh + 14, tr(account_error), CARD_W - 2 * PAD, FONT_HEIGHT + 2, 0xE5534Bu);
    bottom(height, "Continue", name[0] && password[0] && again[0], true);
    dots(height);
}

static void paint_look(int height)
{
    title(PAD, "Look and feel", 0);
    int gap = 10, cols = 3;
    int grid_w = cols * THUMB_W + (cols - 1) * gap;
    int x0 = (CARD_W - grid_w) / 2, y0 = PAD + 2 * FONT_HEIGHT + 22;
    if (!thumbs_made)
        make_thumbs();
    for (unsigned i = 0; i < WALLPAPER_COUNT; ++i)
    {
        int x = x0 + (int)(i % 3) * (THUMB_W + gap), y = y0 + (int)(i / 3) * (THUMB_H + gap);
        bool now = i == wallpaper;
        if (now)
            gfx_soft_round(x - 4, y - 4, THUMB_W + 8, THUMB_H + 8, 14, chosen_accent(), 255);
        else if (hover == ID_WALL + (int)i)
            gfx_soft_round(x - 3, y - 3, THUMB_W + 6, THUMB_H + 6, 13, soft_line(), 255);
        if (thumbs)
        {
            /* the thumbnail with round corners: row by row inside the curve */
            const uint32_t *thumb = thumbs + i * THUMB_W * THUMB_H;
            for (int row = 0; row < THUMB_H; ++row)
            {
                int inset = row < 10 ? gfx_round_inset(10, row) : row >= THUMB_H - 10 ? gfx_round_inset(10, THUMB_H - 1 - row) : 0;
                gfx_blit(x + inset, y + row, thumb + row * THUMB_W + inset, THUMB_W - 2 * inset, 1, THUMB_W);
            }
        }
        spot(x, y, THUMB_W, THUMB_H, ID_WALL + (int)i);
    }
    int y = y0 + 2 * (THUMB_H + gap) + 12;
    static const char *const modes[] = {"Light", "Dark"};
    choices(y, modes, 2, dark ? 1 : 0, ID_LIGHT, false);
    y += 36 + 18;
    int dot = 26, dot_gap = 12;
    int total = (int)ACCENT_COUNT * dot + ((int)ACCENT_COUNT - 1) * dot_gap;
    int x = (CARD_W - total) / 2;
    for (unsigned i = 0; i < ACCENT_COUNT; ++i)
    {
        if (i == accent)
            gfx_soft_round(x - 4, y - 4, dot + 8, dot + 8, (dot + 8) / 2, accents[i], 110);
        gfx_soft_round(x, y, dot, dot, dot / 2, accents[i], 255);
        if (hover == ID_ACCENT + (int)i && i != accent)
            gfx_soft_edge(x - 2, y - 2, dot + 4, dot + 4, (dot + 4) / 2, ink(), 120);
        spot(x - 3, y - 3, dot + 6, dot + 6, ID_ACCENT + (int)i);
        x += dot + dot_gap;
    }
    bottom(height, "Continue", true, true);
    dots(height);
}

static void paint_done(int height)
{
    int cx = CARD_W / 2, cy = PAD + 46;
    gfx_soft_round(cx - 34, cy - 34, 68, 68, 34, chosen_accent(), 255);
    gfx_soft_line((cx - 14) * 16, (cy + 1) * 16, (cx - 4) * 16, (cy + 11) * 16, 52, 0xFFFFFFu, 255);
    gfx_soft_line((cx - 4) * 16, (cy + 11) * 16, (cx + 16) * 16, (cy - 11) * 16, 52, 0xFFFFFFu, 255);
    title(cy + 52, "All set", waiting ? "Signing in..." : "SYtem is ready for you.");
    bottom(height, "Start using SYtem", !waiting, !waiting);
}

static void paint_page(int which, int height)
{
    switch (which)
    {
    case PAGE_LANGUAGE:
        paint_language(height);
        break;
    case PAGE_REGION:
        paint_region(height);
        break;
    case PAGE_ACCOUNT:
        paint_account(height);
        break;
    case PAGE_LOOK:
        paint_look(height);
        break;
    default:
        paint_done(height);
        break;
    }
}

/* The card: the blurred background under a tint, then the page, drawn into a picture */
static void render_card(uint32_t *into, int which, int height)
{
    int width = gui_width(), screen_h = gui_height();
    for (int y = 0; y < height; ++y)
    {
        int sy = card_y + y;
        for (int x = 0; x < CARD_W; ++x)
        {
            int sx = card_x + x;
            uint32_t below = sy >= 0 && sy < screen_h && sx >= 0 && sx < width ? blurred[sy * width + sx] : 0;
            into[y * CARD_W + x] = mix(below, tint(), tint_alpha());
        }
    }
    gfx_draw_into(into, CARD_W, height);
    gfx_set_clip(&(rect_t){0, 0, CARD_W, height});
    paint_page(which, height);
}

static void paint_frame(void)
{
    int width = gui_width(), height = gui_height();
    if (sharp)
        gfx_blit(0, 0, sharp, width, height, width);
    else
        gfx_gradient(0, 0, width, height, 0xCFDDF2u, 0xF4F6FBu);
    uint32_t now = app_api->milliseconds();
    unsigned intro = ease_out(now - intro_at, INTRO_MS);
    unsigned outro = outro_at ? ease_out(now - outro_at, OUTRO_MS) : 0;
    if (outro >= 256 || !card_now || !card_old || !blurred)
        return;
    int card_h = spring(height_from, height_to, now - page_at);
    if (card_h < 200)
        card_h = 200;
    card_x = (width - CARD_W) / 2;
    card_y = (height - card_h) / 2 + (int)(256 - intro) * 24 / 256 + (int)outro * 16 / 256;
    unsigned fade = previous_page >= 0 ? ease_out(now - page_at, FADE_MS) : 256;
    /* the new page: its hit areas are recorded */
    int target_px, target_py;
    uint32_t *window = gfx_target(&target_px, &target_py);
    rect_t clip = gfx_get_clip();
    spot_count = 0;
    recording = true;
    render_card(card_now, page, card_h);
    recording = false;
    if (fade < 256)
        render_card(card_old, previous_page, card_h);
    gfx_draw_into(window, target_px, target_py);
    gfx_set_clip(&clip);
    /* a soft shadow, then the card with round corners, cross-fading the pages */
    unsigned shown = intro * (256 - outro) / 256;
    gfx_soft_shadow(card_x, card_y + 6, CARD_W, card_h, CARD_RADIUS, 28, 70 * shown / 256);
    for (int y = 0; y < card_h; ++y)
    {
        int sy = card_y + y;
        if (sy < clip.y || sy >= clip.y + clip.h)
            continue;
        uint32_t *row = window + sy * target_px;
        for (int x = 0; x < CARD_W; ++x)
        {
            int sx = card_x + x;
            if (sx < clip.x || sx >= clip.x + clip.w)
                continue;
            uint32_t pixel = card_now[y * CARD_W + x];
            if (fade < 256)
                pixel = mix(card_old[y * CARD_W + x], pixel, fade * 255 / 256);
            /* round corners: how much of the pixel is inside the curve */
            int cx = x < CARD_RADIUS ? CARD_RADIUS - x : x >= CARD_W - CARD_RADIUS ? x - (CARD_W - CARD_RADIUS - 1) : 0;
            int cy = y < CARD_RADIUS ? CARD_RADIUS - y : y >= card_h - CARD_RADIUS ? y - (card_h - CARD_RADIUS - 1) : 0;
            unsigned cover = 255;
            if (cx && cy)
            {
                int d2 = cx * cx + cy * cy, r = CARD_RADIUS;
                if (d2 >= (r + 1) * (r + 1))
                    continue;
                if (d2 > (r - 1) * (r - 1))
                {
                    /* a linear ramp over the edge pixel */
                    int inside = (r + 1) * (r + 1) - d2, span = (r + 1) * (r + 1) - (r - 1) * (r - 1);
                    cover = (unsigned)(inside * 255 / span);
                }
            }
            cover = cover * shown / 256;
            row[sx] = cover >= 255 ? pixel : mix(row[sx], pixel, cover);
        }
    }
    gfx_soft_edge(card_x, card_y, CARD_W, card_h, CARD_RADIUS, 0xFFFFFFu, (dark ? 40 : 120) * shown / 256);
}

/* The frame is put together in a picture of its own and then copied to the window at once:
   the compositor may read the window at any time, and must never see the wallpaper painted
   over the card before the card is drawn again. */
static void paint(void)
{
    int target_w, target_h;
    uint32_t *window = gfx_target(&target_w, &target_h);
    rect_t clip = gfx_get_clip();
    if (!frame)
    {
        paint_frame();
        return;
    }
    gfx_draw_into(frame, target_w, target_h);
    gfx_set_clip(&clip);
    paint_frame();
    for (int y = clip.y; y < clip.y + clip.h; ++y)
    {
        const uint32_t *from = frame + y * target_w + clip.x;
        uint32_t *to = window + y * target_w + clip.x;
        for (int x = 0; x < clip.w; ++x)
            to[x] = from[x];
    }
    gfx_draw_into(window, target_w, target_h);
    gfx_set_clip(&clip);
}

/* Changes */

static void go(int to)
{
    if (to == page || to < 0 || to >= PAGE_COUNT)
        return;
    uint32_t now = app_api->milliseconds();
    height_from = spring(height_from, height_to, now - page_at);
    height_to = page_height(to);
    previous_page = page;
    page = to;
    page_at = now;
    hover = pressed = -1;
    gui_set_tick(16);
    gui_refresh();
}

static void save_region(void)
{
    (void)region_save(&chosen_region);
}

static bool good_name(void)
{
    if (!(name[0] >= 'a' && name[0] <= 'z'))
        return false;
    for (unsigned i = 0; name[i]; ++i)
        if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= '0' && name[i] <= '9')))
            return false;
    return !text_same(name, "system");
}

static void wipe(char *secret, unsigned size)
{
    for (unsigned i = 0; i < size; ++i)
        ((volatile char *)secret)[i] = 0;
}

static void check_account(void)
{
    account_error = !good_name()                 ? "A name has 1 to 8 letters a-z and digits, starting with a letter."
                    : !text_same(password, again) ? "The passwords are not the same."
                                                  : 0;
    if (!account_error)
        go(PAGE_LOOK);
    else
        gui_refresh();
}

static int theme_index(const char *wanted)
{
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, wanted))
            return (int)i;
    return 0;
}

/* Everything chosen goes to the disk; the leader then logs in to the new account */
static void finish(void)
{
    if (waiting)
        return;
    int32_t made = app_api->account(ACCOUNT_ADD, (uint32_t)(uintptr_t)name, (uint32_t)(uintptr_t)password, 1);
    if (made != ACCOUNT_OK && made != ACCOUNT_EXISTS)
    {
        account_error = made == ACCOUNT_BAD_NAME       ? "A name has 1 to 8 letters a-z and digits, starting with a letter."
                        : made == ACCOUNT_BAD_PASSWORD ? "A password has 1 to 63 characters."
                        : made == ACCOUNT_DENIED       ? "Only an administrator may do this."
                                                       : "The accounts file could not be written.";
        go(PAGE_ACCOUNT);
        return;
    }
    if (automatic)
        (void)app_api->account(ACCOUNT_SET_AUTO, (uint32_t)(uintptr_t)name, 0, 0);
    save_region();
    settings_load();
    gui_settings.theme = (uint8_t)theme_index(dark ? "Dark" : "Light");
    gui_settings.own_accent = true;
    gui_settings.accent = chosen_accent();
    gui_settings.wallpaper = WALLPAPER_IMAGE;
    gui_settings.fit = FIT_FILL;
    wallpaper_path(gui_settings.image, wallpaper);
    gui_settings.date_format = date_format;
    (void)settings_save();
    gui_notify_settings();
    (void)app_api->remove("/System/FIRSTRUN.TXT", false);
    /* the first desktop of the account shows the tour (Tour.bin removes the file) */
    static const char tour[] = "The tour starts on the first desktop.\r\n";
    (void)app_api->write_file("/System/TOUR.TXT", (const uint8_t *)tour, sizeof(tour) - 1);
    gui_login_t login = {.type = GUI_MSG_LOGIN};
    text_copy(login.name, name, sizeof(login.name));
    text_copy(login.password, password, sizeof(login.password));
    waiting = true;
    (void)app_api->msg_send(leader, &login, sizeof(login));
    wipe(login.password, sizeof(login.password));
    gui_refresh();
}

static void next(void)
{
    switch (page)
    {
    case PAGE_LANGUAGE:
        save_region();
        go(PAGE_REGION);
        break;
    case PAGE_REGION:
        save_region();
        go(PAGE_ACCOUNT);
        break;
    case PAGE_ACCOUNT:
        if (name[0] && password[0] && again[0])
            check_account();
        break;
    case PAGE_LOOK:
        go(PAGE_DONE);
        break;
    default:
        finish();
        break;
    }
}

static void choose_wallpaper(unsigned index)
{
    wallpaper = index;
    if (!theme_touched)
        dark = wallpaper_dark[index];
    make_background();
    gui_refresh();
}

static void act(int id)
{
    if (id == ID_NEXT)
        next();
    else if (id == ID_BACK)
        go(page - 1);
    else if (id >= ID_LANGUAGE && id < ID_LANGUAGE + (int)REGION_LANGUAGE_COUNT && language_order)
    {
        text_copy(chosen_region.language, region_language_code(language_order[id - ID_LANGUAGE]),
                  sizeof(chosen_region.language));
        save_region();
        gui_set_title("Welcome");
        gui_refresh();
    }
    else if (id == ID_KEY_PL || id == ID_KEY_US)
    {
        text_copy(chosen_region.keyboard, id == ID_KEY_PL ? "pl" : "us", sizeof(chosen_region.keyboard));
        save_region();
        gui_refresh();
    }
    else if (id == ID_ZONE_LEFT || id == ID_ZONE_RIGHT)
    {
        unsigned count = region_zone_count();
        zone_index = (zone_index + (id == ID_ZONE_RIGHT ? 1 : count - 1)) % count;
        text_copy(chosen_region.zone, region_zone_name(zone_index), sizeof(chosen_region.zone));
        save_region();
        gui_refresh();
    }
    else if (id >= ID_DATE && id < ID_DATE + 3)
    {
        static const uint8_t formats[] = {DATE_DMY, DATE_ISO, DATE_MDY};
        date_format = formats[id - ID_DATE];
        gui_refresh();
    }
    else if (id >= ID_FIELD && id < ID_FIELD + 3)
    {
        field_focus = id - ID_FIELD;
        gui_refresh();
    }
    else if (id == ID_AUTO)
    {
        automatic = !automatic;
        automatic_at = app_api->milliseconds();
        gui_set_tick(16);
        gui_refresh();
    }
    else if (id >= ID_WALL && id < ID_WALL + WALLPAPER_COUNT)
        choose_wallpaper((unsigned)(id - ID_WALL));
    else if (id == ID_LIGHT || id == ID_DARK)
    {
        dark = id == ID_DARK;
        theme_touched = true;
        gui_refresh();
    }
    else if (id >= ID_ACCENT && id < ID_ACCENT + (int)ACCENT_COUNT)
    {
        accent = (unsigned)(id - ID_ACCENT);
        gui_refresh();
    }
}

static int spot_at(int x, int y)
{
    for (unsigned i = spot_count; i-- > 0;)
        if (rect_contains(&spots[i].area, x, y))
            return spots[i].id;
    return -1;
}

static void press(int x, int y, bool twice)
{
    (void)twice;
    if (waiting || outro_at)
        return;
    pressed = spot_at(x, y);
    gui_refresh();
}

static void release(int x, int y)
{
    int id = spot_at(x, y);
    bool same = id == pressed && id >= 0;
    pressed = -1;
    if (same)
        act(id);
    else
        gui_refresh();
}

static void move(int x, int y)
{
    int id = spot_at(x, y);
    if (id != hover)
    {
        hover = id;
        gui_refresh();
    }
}

static void leave(void)
{
    move(-1, -1);
}

static char *focused_text(unsigned *capacity)
{
    if (field_focus == 0)
        return *capacity = 9, name;
    *capacity = ACCOUNT_PASSWORD_CAPACITY;
    return field_focus == 1 ? password : again;
}

static void key(uint8_t key, uint8_t mods)
{
    if (waiting || outro_at)
        return;
    if (key == '\n' || key == '\r')
    {
        if (page == PAGE_ACCOUNT && field_focus < 2 && !(name[0] && password[0] && again[0]))
            field_focus = field_focus + 1;
        else
            next();
        gui_refresh();
        return;
    }
    if (key == 27)
    {
        go(page - 1);
        return;
    }
    if (page == PAGE_ACCOUNT)
    {
        if (key == '\t')
            field_focus = (field_focus + ((mods & KEY_MOD_SHIFT) ? 2 : 1)) % 3;
        else if (key == KEY_UP || key == KEY_DOWN)
            field_focus = (field_focus + (key == KEY_UP ? 2 : 1)) % 3;
        else
        {
            unsigned capacity;
            char *text = focused_text(&capacity);
            unsigned length = text_length(text);
            if (key == '\b' && length)
                text[length - 1] = '\0';
            else if (key >= 32 && key < 127 && length + 1 < capacity)
            {
                char c = (char)key;
                if (field_focus == 0)
                {
                    if (c >= 'A' && c <= 'Z')
                        c = (char)(c - 'A' + 'a');
                    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
                        return;
                }
                text[length] = c;
                text[length + 1] = '\0';
            }
            account_error = 0;
        }
        gui_refresh();
        return;
    }
    if (page == PAGE_LANGUAGE && (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_UP || key == KEY_DOWN))
    {
        /* the arrows go along the choices, Up and Down a row of three */
        unsigned at = 0;
        for (unsigned i = 0; language_order && i < REGION_LANGUAGE_COUNT; ++i)
            if (language_order[i] == region_language_index())
                at = i;
        int step = key == KEY_LEFT ? -1 : key == KEY_RIGHT ? 1 : key == KEY_UP ? -3 : 3;
        at = (unsigned)((int)at + step + (int)REGION_LANGUAGE_COUNT) % REGION_LANGUAGE_COUNT;
        act(ID_LANGUAGE + (int)at);
    }
    else if (page == PAGE_REGION && (key == KEY_LEFT || key == KEY_RIGHT))
        act(key == KEY_LEFT ? ID_ZONE_LEFT : ID_ZONE_RIGHT);
    else if (page == PAGE_LOOK && (key == KEY_LEFT || key == KEY_RIGHT))
        choose_wallpaper((wallpaper + (key == KEY_RIGHT ? 1 : WALLPAPER_COUNT - 1)) % WALLPAPER_COUNT);
}

static void message(uint32_t sender, const void *data, uint32_t size)
{
    if (sender != leader || size < sizeof(gui_command_t) || *(const uint32_t *)data != GUI_MSG_LOGIN_RESULT)
        return;
    waiting = false;
    wipe(password, sizeof(password));
    wipe(again, sizeof(again));
    if (((const gui_command_t *)data)->command == ACCOUNT_OK)
    {
        outro_at = app_api->milliseconds();
        gui_set_tick(16);
    }
    gui_refresh();
}

static void tick(uint32_t now)
{
    bool moving = now - intro_at < INTRO_MS || now - page_at < HEIGHT_MS + 40 || outro_at ||
                  (automatic_at && now - automatic_at < 560);
    if (outro_at && now - outro_at >= OUTRO_MS + 40)
    {
        gui_quit();
        return;
    }
    if (moving)
        gui_refresh_area((gui_width() - CARD_W) / 2 - 48, 0, CARD_W + 96, gui_height());
    else if (previous_page >= 0)
    {
        previous_page = -1;
        gui_refresh();
    }
    gui_set_tick(moving ? 16 : 1000);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 14)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    gui_info_t info;
    api->gui_info(&info);
    leader = info.leader;
    /* the welcome starts in Polish, Europe/Warsaw, unless the region was chosen already */
    const region_t *now = region();
    fat32_entry_t entry;
    if (api->stat(REGION_FILE, &entry) == FAT32_OK)
        chosen_region = *now;
    for (unsigned i = 0; i < region_zone_count(); ++i)
        if (text_same_nocase(region_zone_name(i), chosen_region.zone))
            zone_index = i;
    save_region();
    gui_spec_t spec = {.title = "Welcome",
                       .width = (int)info.width,
                       .height = (int)info.height,
                       .role = WINDOW_DESKTOP,
                       .x = 0,
                       .y = 0};
    if (!gui_open(&spec))
        return 1;
    uint32_t screen = (uint32_t)(gui_width() * gui_height()) * 4u;
    sharp = shared(screen);
    blurred = shared(screen);
    frame = shared(screen);
    card_now = shared(CARD_W * 520 * 4);
    card_old = shared(CARD_W * 520 * 4);
    thumbs = shared(WALLPAPER_COUNT * THUMB_W * THUMB_H * 4);
    make_background();
    intro_at = page_at = api->milliseconds();
    height_from = height_to = page_height(page);
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .message = message,
                              .tick = tick,
                              .tick_ms = 16});
    wipe(password, sizeof(password));
    wipe(again, sizeof(again));
    return 0;
}
