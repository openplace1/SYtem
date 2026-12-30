#include "gui.h"
#include "lib/region.h"

/* Screen savers. The compositor calls screensaver_begin once the mouse and keyboard have rested,
   screensaver_step for every frame and screensaver_draw for the parts it repaints; all drawing
   goes through gfx_* in the compositor's own Ring 3 process. */

#define STARS 160
#define SHAPES 2
#define CORNERS 4
#define TRAIL 6
#define BUBBLES 9
#define FRAME_MS 50u

static int kind;
static int width;
static int height;
static uint32_t seed;
static uint32_t frame;

static int star_x[STARS];
static int star_y[STARS];
static int star_z[STARS];

static int corner_x[SHAPES][CORNERS];
static int corner_y[SHAPES][CORNERS];
static int corner_dx[SHAPES][CORNERS];
static int corner_dy[SHAPES][CORNERS];
static int trail_x[SHAPES][TRAIL][CORNERS];
static int trail_y[SHAPES][TRAIL][CORNERS];
static int trail_count;

static int bubble_x[BUBBLES];
static int bubble_y[BUBBLES];
static int bubble_dx[BUBBLES];
static int bubble_dy[BUBBLES];
static int bubble_r[BUBBLES];
static uint32_t bubble_color[BUBBLES];

static int clock_dx = 2;
static int clock_dy = 1;
static rect_t clock_area;
static char clock_time[16];
static char clock_date[40];
static int clock_scale;

static uint32_t random_next(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static int random_range(int low, int high)
{
    return low + (int)(random_next() % (uint32_t)(high - low + 1));
}

static int random_speed(int low, int high)
{
    int speed = random_range(low, high);
    return random_next() & 1 ? speed : -speed;
}

/* Colors around the wheel: 0 to 1535 */
static uint32_t hue(int value)
{
    int part = value % 1536 / 256;
    int up = value % 256;
    int down = 255 - up;
    static const int shapes[6][3] = {{2, 1, 0}, {3, 2, 0}, {0, 2, 1}, {0, 3, 2}, {1, 0, 2}, {2, 0, 3}};
    int levels[4] = {0, up, 255, down};
    return (uint32_t)levels[shapes[part][0]] << 16 | (uint32_t)levels[shapes[part][1]] << 8 |
           (uint32_t)levels[shapes[part][2]];
}

static uint32_t dim(uint32_t color, int part, int whole)
{
    uint32_t r = (color >> 16 & 255u) * (uint32_t)part / (uint32_t)whole;
    uint32_t g = (color >> 8 & 255u) * (uint32_t)part / (uint32_t)whole;
    uint32_t b = (color & 255u) * (uint32_t)part / (uint32_t)whole;
    return r << 16 | g << 8 | b;
}

static int square_root(uint32_t value)
{
    uint32_t root = 0;
    uint32_t bit = 1u << 30;
    while (bit > value)
        bit >>= 2;
    while (bit)
    {
        if (value >= root + bit)
        {
            value -= root + bit;
            root = (root >> 1) + bit;
        }
        else
            root >>= 1;
        bit >>= 2;
    }
    return (int)root;
}

/* Stars fly out of the middle of the screen. */

static void star_reset(int i, bool far)
{
    star_x[i] = random_range(-width, width);
    star_y[i] = random_range(-height, height);
    star_z[i] = far ? 1024 : random_range(48, 1024);
}

static bool star_place(int i, int *x, int *y)
{
    *x = width / 2 + star_x[i] * 128 / star_z[i];
    *y = height / 2 + star_y[i] * 128 / star_z[i];
    return *x >= 0 && *y >= 0 && *x < width && *y < height;
}

static void stars_step(void)
{
    for (int i = 0; i < STARS; ++i)
    {
        star_z[i] -= 10;
        int x;
        int y;
        if (star_z[i] < 24 || !star_place(i, &x, &y))
            star_reset(i, true);
    }
}

static void stars_draw(void)
{
    for (int i = 0; i < STARS; ++i)
    {
        int x;
        int y;
        if (!star_place(i, &x, &y))
            continue;
        int z = star_z[i];
        int size = z > 640 ? 1 : z > 256 ? 2 : 3;
        uint32_t level = (uint32_t)(255 - z * 200 / 1024);
        gfx_fill(x, y, size, size, level << 16 | level << 8 | level);
    }
}

/* Two shapes bounce around and leave fading copies, like Mystify. */

static void line(int x0, int y0, int x1, int y1, uint32_t color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int step_x = x0 < x1 ? 1 : -1;
    int step_y = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;)
    {
        gfx_fill(x0, y0, 2, 2, color);
        if (x0 == x1 && y0 == y1)
            break;
        int twice = 2 * error;
        if (twice >= dy)
        {
            error += dy;
            x0 += step_x;
        }
        if (twice <= dx)
        {
            error += dx;
            y0 += step_y;
        }
    }
}

static void lines_step(void)
{
    for (int s = 0; s < SHAPES; ++s)
    {
        for (int t = TRAIL - 1; t > 0; --t)
            for (int c = 0; c < CORNERS; ++c)
            {
                trail_x[s][t][c] = trail_x[s][t - 1][c];
                trail_y[s][t][c] = trail_y[s][t - 1][c];
            }
        for (int c = 0; c < CORNERS; ++c)
        {
            int *x = &corner_x[s][c];
            int *y = &corner_y[s][c];
            *x += corner_dx[s][c];
            *y += corner_dy[s][c];
            if (*x < 0 || *x >= width - 2)
            {
                corner_dx[s][c] = -corner_dx[s][c];
                *x = *x < 0 ? 0 : width - 3;
            }
            if (*y < 0 || *y >= height - 2)
            {
                corner_dy[s][c] = -corner_dy[s][c];
                *y = *y < 0 ? 0 : height - 3;
            }
            trail_x[s][0][c] = *x;
            trail_y[s][0][c] = *y;
        }
    }
    if (trail_count < TRAIL)
        ++trail_count;
}

static void lines_draw(void)
{
    for (int s = 0; s < SHAPES; ++s)
    {
        uint32_t color = hue((int)(frame * 3u) + s * 768);
        for (int t = trail_count - 1; t >= 0; --t)
        {
            uint32_t shade = dim(color, TRAIL - t, TRAIL);
            for (int c = 0; c < CORNERS; ++c)
            {
                int n = (c + 1) % CORNERS;
                line(trail_x[s][t][c], trail_y[s][t][c], trail_x[s][t][n], trail_y[s][t][n], shade);
            }
        }
    }
}

/* Bubbles drift and bounce off the edges. */

static void disc(int x, int y, int r, uint32_t color)
{
    for (int dy = -r; dy <= r; ++dy)
    {
        int dx = square_root((uint32_t)(r * r - dy * dy));
        gfx_fill(x - dx, y + dy, 2 * dx + 1, 1, color);
    }
}

static void bubbles_step(void)
{
    for (int i = 0; i < BUBBLES; ++i)
    {
        bubble_x[i] += bubble_dx[i];
        bubble_y[i] += bubble_dy[i];
        int r = bubble_r[i];
        if (bubble_x[i] < r || bubble_x[i] > width - r)
        {
            bubble_dx[i] = -bubble_dx[i];
            bubble_x[i] = bubble_x[i] < r ? r : width - r;
        }
        if (bubble_y[i] < r || bubble_y[i] > height - r)
        {
            bubble_dy[i] = -bubble_dy[i];
            bubble_y[i] = bubble_y[i] < r ? r : height - r;
        }
    }
}

static void bubbles_draw(void)
{
    for (int i = 0; i < BUBBLES; ++i)
    {
        int r = bubble_r[i];
        disc(bubble_x[i], bubble_y[i], r, dim(bubble_color[i], 2, 5));
        disc(bubble_x[i], bubble_y[i], r - 3, dim(bubble_color[i], 3, 5));
        disc(bubble_x[i] - r / 3, bubble_y[i] - r / 3, r / 5, 0xF0F0F0u);
    }
}

/* The time drifts slowly across the screen. */

static void clock_text(void)
{
    rtc_time_t now;
    clock_time[0] = clock_date[0] = '\0';
    if (!region_now(&now) || now.month < 1 || now.month > 12)
        return;
    unsigned hour = now.hour;
    char *out = clock_time;
    if (gui_settings.clock_12h)
        out = text_append_number(out, hour % 12 ? hour % 12 : 12);
    else
        out = text_append_two_digits(out, hour);
    out = text_append_two_digits(text_append(out, ":"), now.minute);
    if (gui_settings.clock_12h)
        (void)text_append(out, hour < 12 ? " AM" : " PM");
    static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    int year = now.month < 3 ? now.year - 1 : now.year;
    int week_day = (year + year / 4 - year / 100 + year / 400 + offsets[now.month - 1] + now.day) % 7;
    out = text_append(text_append(clock_date, gui_day_name((unsigned)week_day, false)), ", ");
    out = text_append(text_append_number(out, now.day), " ");
    (void)text_append(out, gui_month_name(now.month, false));
}

static rect_t clock_box(int x, int y)
{
    int w = gfx_text_width(clock_time) * clock_scale;
    int date_w = gfx_text_width(clock_date) * 2;
    w = w > date_w ? w : date_w;
    return (rect_t){x, y, w, FONT_HEIGHT * clock_scale + 12 + FONT_HEIGHT * 2};
}

static void clock_step(rect_t *changed)
{
    rect_t old = clock_area;
    clock_text();
    rect_t next = clock_box(clock_area.x + clock_dx, clock_area.y + clock_dy);
    if (next.x < 0 || next.x + next.w > width)
    {
        clock_dx = -clock_dx;
        next.x = next.x < 0 ? 0 : width - next.w;
    }
    if (next.y < 0 || next.y + next.h > height)
    {
        clock_dy = -clock_dy;
        next.y = next.y < 0 ? 0 : height - next.h;
    }
    clock_area = next;
    *changed = rect_union(&old, &next);
}

static void clock_draw(void)
{
    rect_t a = clock_area;
    int time_w = gfx_text_width(clock_time) * clock_scale;
    int date_w = gfx_text_width(clock_date) * 2;
    gfx_text_scaled(a.x + (a.w - time_w) / 2, a.y, clock_time, clock_scale, 0xE6EDF3u);
    gfx_text_scaled(a.x + (a.w - date_w) / 2, a.y + FONT_HEIGHT * clock_scale + 12, clock_date, 2, 0x8B949Eu);
}

void screensaver_begin(int chosen, int screen_width, int screen_height, uint32_t random_seed)
{
    kind = chosen;
    width = screen_width;
    height = screen_height;
    seed = random_seed;
    frame = 0;
    for (int i = 0; i < STARS; ++i)
        star_reset(i, false);
    for (int s = 0; s < SHAPES; ++s)
        for (int c = 0; c < CORNERS; ++c)
        {
            corner_x[s][c] = random_range(0, width - 3);
            corner_y[s][c] = random_range(0, height - 3);
            corner_dx[s][c] = random_speed(2, 7);
            corner_dy[s][c] = random_speed(2, 7);
        }
    trail_count = 0;
    static const uint32_t palette[6] = {0x2F81F7u, 0xD6336Cu, 0x2DA44Eu, 0xF2B233u, 0x8250DFu, 0x0EA5E9u};
    for (int i = 0; i < BUBBLES; ++i)
    {
        bubble_r[i] = random_range(height / 20 + 8, height / 9 + 12);
        bubble_x[i] = random_range(bubble_r[i], width - bubble_r[i]);
        bubble_y[i] = random_range(bubble_r[i], height - bubble_r[i]);
        bubble_dx[i] = random_speed(1, 3);
        bubble_dy[i] = random_speed(1, 3);
        bubble_color[i] = palette[i % 6];
    }
    clock_scale = width >= 1024 ? 10 : width >= 800 ? 8 : 6;
    clock_text();
    clock_area = clock_box(0, 0);
    clock_area.x = random_range(0, width - clock_area.w > 0 ? width - clock_area.w : 0);
    clock_area.y = random_range(0, height - clock_area.h > 0 ? height - clock_area.h : 0);
}

uint32_t screensaver_step(rect_t *changed)
{
    ++frame;
    *changed = (rect_t){0, 0, width, height};
    switch (kind)
    {
    case SAVER_STARS:
        stars_step();
        break;
    case SAVER_LINES:
        lines_step();
        break;
    case SAVER_BUBBLES:
        bubbles_step();
        break;
    case SAVER_CLOCK:
        clock_step(changed);
        return 80u;
    default:
        *changed = (rect_t){0, 0, 0, 0};
        return 1000u;
    }
    return FRAME_MS;
}

void screensaver_draw(const rect_t *clip)
{
    gfx_fill(clip->x, clip->y, clip->w, clip->h, 0x000000u);
    switch (kind)
    {
    case SAVER_STARS:
        stars_draw();
        break;
    case SAVER_LINES:
        lines_draw();
        break;
    case SAVER_BUBBLES:
        bubbles_draw();
        break;
    case SAVER_CLOCK:
        clock_draw();
        break;
    default:
        break;
    }
}
