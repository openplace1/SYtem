/* The compositor: the pointer, frost, glass lenses and drawing windows with their frames. Part of
   composit.c's translation unit: composit.c includes this file where it stands, so its types, state
   and the helpers above that point are in scope. */

/* Drawing */

static void build_cursors(void)
{
    for (int kind = CURSOR_EW; kind <= CURSOR_NESW; ++kind)
    {
        bool fill[CURSOR_SIZE][CURSOR_SIZE] = {{false}};
        for (int y = 0; y < CURSOR_SIZE; ++y)
            for (int x = 0; x < CURSOR_SIZE; ++x)
            {
                int dx = x - CURSOR_SIZE / 2;
                int dy = y - CURSOR_SIZE / 2;
                int along = kind == CURSOR_EW ? dx : kind == CURSOR_NS ? dy : kind == CURSOR_NWSE ? dx + dy : dx - dy;
                int across = kind == CURSOR_EW ? dy : kind == CURSOR_NS ? dx : kind == CURSOR_NWSE ? dx - dy : dx + dy;
                int reach = kind <= CURSOR_NS ? 7 : 12;
                int head = kind <= CURSOR_NS ? 4 : 6;
                fill[y][x] = (absolute(across) <= (kind <= CURSOR_NS ? 1 : 1) && absolute(along) <= reach) ||
                             (absolute(along) >= head && absolute(along) <= reach &&
                              absolute(across) <= reach - absolute(along));
            }
        for (int y = 0; y < CURSOR_SIZE; ++y)
            for (int x = 0; x < CURSOR_SIZE; ++x)
            {
                bool edge = false;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        int ny = y + dy;
                        int nx = x + dx;
                        if (ny >= 0 && nx >= 0 && ny < CURSOR_SIZE && nx < CURSOR_SIZE && fill[ny][nx])
                            edge = true;
                    }
                cursor_shapes[kind][y][x] = fill[y][x] ? 2 : edge ? 1 : 0;
            }
    }
}

/* Typing hid the pointer (Setup: Hide the pointer while typing); the mouse brings it back. */
static bool pointer_hidden;

static int cursor_scale(void)
{
    return gui_settings.large_cursor ? 2 : 1;
}

static rect_t cursor_area(void)
{
    int scale = cursor_scale();
    if (cursor == CURSOR_ARROW)
        return (rect_t){pointer_x, pointer_y, 12 * scale, 20 * scale};
    int size = CURSOR_SIZE * scale;
    return (rect_t){pointer_x - size / 2, pointer_y - size / 2, size, size};
}

static void set_cursor(int shape)
{
    if (shape == cursor)
        return;
    damage(cursor_area());
    cursor = shape;
    damage(cursor_area());
}

static void draw_cursor(void)
{
    if (pointer_hidden)
        return;
    int scale = cursor_scale();
    if (cursor == CURSOR_ARROW)
    {
        for (int row = 0; row < 20; ++row)
            for (int column = 0; arrow_shape[row][column]; ++column)
                if (arrow_shape[row][column] != ' ')
                    gfx_fill(pointer_x + column * scale, pointer_y + row * scale, scale, scale,
                             arrow_shape[row][column] == 'X' ? 0x000000u : 0xFFFFFFu);
        return;
    }
    rect_t area = cursor_area();
    for (int y = 0; y < CURSOR_SIZE; ++y)
        for (int x = 0; x < CURSOR_SIZE; ++x)
            if (cursor_shapes[cursor][y][x])
                gfx_fill(area.x + x * scale, area.y + y * scale, scale, scale,
                         cursor_shapes[cursor][y][x] == 1 ? 0x000000u : 0xFFFFFFu);
}

static uint32_t blend_rgb(uint32_t a, uint32_t b, unsigned t) /* t: 0 all a, 255 all b */
{
    uint32_t result = 0;
    for (int shift = 0; shift < 24; shift += 8)
    {
        unsigned x = a >> shift & 255u, y = b >> shift & 255u;
        result |= ((x * (255u - t) + y * t) / 255u) << shift;
    }
    return result;
}

/* The top row and the border take the color of the program's own top: the most common of a
   few pixels of its first row. */
static uint32_t sample_row(const window_t *window)
{
    if (!window->pixels || window->surface_width <= 0 || window->surface_height <= 0)
        return theme->window;
    uint32_t samples[7];
    int count = 0;
    for (int i = 0; i < 7; ++i)
        samples[count++] = window->pixels[(window->surface_width - 1) * (2 * i + 1) / 14] & 0xFFFFFFu;
    uint32_t best = samples[0];
    int best_votes = 0;
    for (int i = 0; i < count; ++i)
    {
        int votes = 0;
        for (int k = 0; k < count; ++k)
            votes += samples[k] == samples[i];
        if (votes > best_votes)
        {
            best = samples[i];
            best_votes = votes;
        }
    }
    return best;
}

static uint32_t row_color(const window_t *window)
{
    return window->row;
}

static bool dark_color(uint32_t color)
{
    unsigned red = color >> 16 & 255u, green = color >> 8 & 255u, blue = color & 255u;
    return red * 299 + green * 587 + blue * 114 < 140000;
}

/* The outline of a window: the accent color while it has the focus */
static uint32_t outline_color(const window_t *window)
{
    return focus == (int)(window - windows) ? theme->accent : 0x1F2328u;
}

static const uint32_t button_colors[3] = {0xFEBC2Eu, 0x28C840u, 0xFF5F57u}; /* minimize, maximize, close */

static void draw_button_icon(int button, bool maximized, int cx, int cy, uint32_t color)
{
    if (button == HIT_MINIMIZE)
        gfx_soft_round(cx - 5, cy - 1, 10, 2, 1, color, 255);
    else if (button == HIT_MAXIMIZE && !maximized)
    {
        gfx_soft_edge(cx - 5, cy - 5, 10, 10, 3, color, 255);
        gfx_soft_edge(cx - 4, cy - 4, 8, 8, 2, color, 70);
    }
    else if (button == HIT_MAXIMIZE)
    {
        /* Two squares, the back one showing only above and beside the front one */
        rect_t saved = gfx_get_clip();
        rect_t parts[2] = {{cx - 3, cy - 6, 9, 3}, {cx + 3, cy - 6, 3, 9}};
        for (int i = 0; i < 2; ++i)
        {
            rect_t part = rect_intersection(&saved, &parts[i]);
            gfx_set_clip(&part);
            gfx_soft_edge(cx - 3, cy - 6, 9, 9, 2, color, 255);
        }
        gfx_set_clip(&saved);
        gfx_soft_edge(cx - 6, cy - 3, 9, 9, 2, color, 255);
        gfx_soft_edge(cx - 5, cy - 2, 7, 7, 1, color, 60);
    }
    else
    {
        int x = cx * 16, y = cy * 16;
        gfx_soft_line(x - 64, y - 64, x + 64, y + 64, 22, color, 255);
        gfx_soft_line(x - 64, y + 64, x + 64, y - 64, 22, color, 255);
    }
}

static void draw_buttons(const window_t *window, uint32_t row, uint32_t ink)
{
    static const int list[] = {HIT_MINIMIZE, HIT_MAXIMIZE, HIT_CLOSE};
    rect_t capsule = buttons_capsule(window);
    if (!(window->flags & WINDOW_FULL)) /* else it is glass already */
        gfx_soft_round(capsule.x, capsule.y, capsule.w, capsule.h, capsule.h / 2, ink, dark_color(row) ? 28 : 20);
    for (int i = 0; i < 3; ++i)
    {
        int button = list[i];
        if (button == HIT_MAXIMIZE && (window->flags & WINDOW_FIXED))
            continue;
        rect_t area = button_area(window, button);
        int cx = area.x + area.w / 2, cy = area.y + area.h / 2;
        unsigned glow = window->glow[i], push = window->push[i];
        uint32_t lit = blend_rgb(button_colors[i], 0x000000u, push * 50 / 255);
        int inset = 2 + (int)push / 128;
        if (glow)
            gfx_soft_round(area.x + inset, area.y + inset, area.w - 2 * inset, area.h - 2 * inset,
                           (area.h - 2 * inset) / 2, lit, glow);
        uint32_t on_color = button == HIT_CLOSE ? 0xFFFFFFu : blend_rgb(button_colors[i], 0x000000u, 160);
        draw_button_icon(button, window->maximized, cx, cy, blend_rgb(ink, on_color, glow));
    }
}

/* Frosted glass: the window's own pixels under area, blurred, in a rounded shape. Returns
   their average color, which says whether ink on the glass is light or dark. */
#define FROST_LIMIT (640 * 40)
#define FROST_RADIUS 5
static uint32_t frost_pixels[FROST_LIMIT], frost_spare[FROST_LIMIT];

static void frost_line(const uint32_t *from, uint32_t *to, int count, int step)
{
    int r = FROST_RADIUS, span = 2 * r + 1;
    unsigned sum[3] = {0, 0, 0};
    for (int i = -r - 1; i < r; ++i)
    {
        uint32_t c = from[min(max(i, 0), count - 1) * step];
        if (i >= -r)
            for (int k = 0; k < 3; ++k)
                sum[k] += c >> (8 * k) & 255u;
    }
    for (int i = 0; i < count; ++i)
    {
        uint32_t in = from[min(i + r, count - 1) * step], out = from[max(i - r - 1, 0) * step];
        for (int k = 0; k < 3; ++k)
            sum[k] += (in >> (8 * k) & 255u) - (out >> (8 * k) & 255u);
        to[i * step] = (sum[0] / span) | (sum[1] / span) << 8 | (sum[2] / span) << 16;
    }
}

/* Liquid glass frame times (README: Wygląd szkła): how long frames that drew glass took, for
   GLASS=AUTO and, with GLASSSTATS=ON, for /GUI/GLASS.TXT */
#define GLASS_SLOW_MS 28u     /* slower than this on average lowers the automatic quality */
#define GLASS_STATS_FILE "/GUI/GLASS.TXT"
static struct
{
    uint32_t frames, total_ms, worst_ms; /* since the start */
    uint32_t level_frames[GLASS_FULL + 1], level_ms[GLASS_FULL + 1];
    uint32_t smooth16;                   /* moving average, 1/16 ms */
    uint32_t changed_at, written_at, lowered, raised;
    bool drew;                           /* this frame drew glass */
    bool cheap;                          /* the last frame drew the cheap glass */
} glass_stats = {.smooth16 = 8 * 16};

/* While windows move or things are dragged the glass is plain frost, which costs less */
static bool glass_cheap(void)
{
    return mode == MODE_MOVE || mode == MODE_RESIZE || mode == MODE_DRAG;
}

static int glass_quality(void)
{
    return glass_cheap() || ui_glass()->opaque ? GLASS_SIMPLE : ui_glass()->quality;
}

static bool lens_ready(void);
static void lens_look(glass_look_t *look);

/* The light along the edge of a capsule that is not a lens itself (over solid top rows) */
static void capsule_shine(rect_t area, bool dark)
{
    const ui_glass_t *style = ui_glass();
    if (glass_quality() == GLASS_SIMPLE || !lens_ready())
        return;
    const glass_map_t *map = glass_map(area.w, area.h, area.h / 2, &style->control);
    if (!map)
        return;
    rect_t clip = gfx_get_clip();
    glass_look_t look;
    lens_look(&look);
    look.specular = look.specular * (dark ? 2u : 3u) / 5u;
    glass_target_t target = {back, screen_w, screen_h, screen_w, clip.x, clip.y, clip.w, clip.h};
    glass_shine(map, area.x, area.y, &target, &look);
}

static uint32_t frost(const window_t *window, rect_t area)
{
    int w = area.w, h = area.h;
    if (!window->pixels || w <= 0 || h <= 0 || w * h > FROST_LIMIT || window->surface_width <= 0 ||
        window->surface_height <= 0)
        return row_color(window);
    for (int y = 0; y < h; ++y)
    {
        int sy = min(max(area.y + y - window->content.y, 0), window->surface_height - 1);
        for (int x = 0; x < w; ++x)
        {
            int sx = min(max(area.x + x - window->content.x, 0), window->surface_width - 1);
            frost_pixels[y * w + x] = window->pixels[sy * window->surface_width + sx] & 0xFFFFFFu;
        }
    }
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int y = 0; y < h; ++y)
            frost_line(frost_pixels + y * w, frost_spare + y * w, w, 1);
        for (int x = 0; x < w; ++x)
            frost_line(frost_spare + x, frost_pixels + x, h, w);
    }
    unsigned sum[3] = {0, 0, 0};
    for (int i = 0; i < w * h; ++i)
        for (int k = 0; k < 3; ++k)
            sum[k] += frost_pixels[i] >> (8 * k) & 255u;
    unsigned count = (unsigned)(w * h);
    uint32_t average = (sum[0] / count) | (sum[1] / count) << 8 | (sum[2] / count) << 16;
    /* lightened, or darkened over dark pages, like the program's own glass */
    uint32_t tint = dark_color(average) ? 0x22272Eu : 0xFFFFFFu;
    gfx_soft_shadow(area.x, area.y + 2, w, h, h / 2, 7, dark_color(average) ? 70 : 36);
    rect_t clip = gfx_get_clip();
    const ui_glass_t *style = ui_glass();
    glass_stats.drew = true;
    if (glass_quality() != GLASS_SIMPLE && lens_ready())
    {
        /* liquid glass: the capsule is a lens over the blurred content */
        const glass_map_t *map = glass_map(w, h, h / 2, &style->control);
        if (map)
        {
            glass_look_t look;
            lens_look(&look);
            look.quality = glass_quality();
            look.tint = tint;
            look.tint_amount = 160;
            look.specular = look.specular * (dark_color(average) ? 2u : 3u) / 5u;
            glass_source_t source = {frost_pixels, w, h, w, area.x, area.y, 0};
            glass_target_t target = {back, screen_w, screen_h, screen_w, clip.x, clip.y, clip.w, clip.h};
            gfx_glass_draw(map, area.x, area.y, &source, &target, &look);
            glass_shine(map, area.x, area.y, &target, &look);
            return blend_rgb(average, tint, 160);
        }
    }
    for (int i = 0; i < w * h; ++i)
        frost_pixels[i] = blend_rgb(frost_pixels[i], tint, style->opaque ? 255 : 160);
    int radius = h / 2;
    for (int y = max(area.y, clip.y); y < min(area.y + h, clip.y + clip.h); ++y)
        for (int x = max(area.x, clip.x); x < min(area.x + w, clip.x + clip.w); ++x)
        {
            unsigned cover = gfx_soft_cover(x, y, area.x, area.y, w, h, radius);
            if (cover)
                back[y * screen_w + x] = blend_rgb(back[y * screen_w + x], frost_pixels[(y - area.y) * w + x - area.x],
                                                   min((int)cover * 255 / 256, 255));
        }
    return blend_rgb(average, tint, 160);
}

/* The border and the top row look like the program's own top. */
static void draw_chrome(const window_t *window)
{
    rect_t frame = window->frame;
    uint32_t row = row_color(window);
    int border = border_of(window);
    int top = border + title_of(window);
    gfx_fill(frame.x, frame.y, frame.w, top, row);
    gfx_fill(frame.x, frame.y + top, border, frame.h - border - top, row);
    gfx_fill(frame.x + frame.w - border, frame.y + top, border, frame.h - border - top, row);
    gfx_fill(frame.x, frame.y + frame.h - border, frame.w, border, row);
    if (border && !window_radius(window))
        gfx_frame(frame.x, frame.y, frame.w, frame.h, outline_color(window));
}

static uint32_t ink_on(uint32_t under, bool focused)
{
    uint32_t ink = dark_color(under) ? 0xE6EDF3u : 0x1F2328u;
    return focused ? ink : blend_rgb(ink, under, 110);
}

/* The two capsules; over the content of WINDOW_FULL windows they are frosted glass. */
static void draw_decorations(const window_t *window)
{
    bool focused = focus == (int)(window - windows);
    bool full = (window->flags & WINDOW_FULL) != 0;
    uint32_t row = row_color(window);
    /* The title capsule: the icon, the name and, while it is open, the menu titles */
    rect_t capsule = title_capsule(window);
    /* Frosting is costly: capsules outside the part being drawn are left alone, such as
       while a video plays lower in the window */
    rect_t drawn = gfx_get_clip();
    rect_t reach = {capsule.x - 12, capsule.y - 12, capsule.w + 24, capsule.h + 24};
    if (full && !overlaps(&reach, &drawn))
        goto buttons;
    if (full)
        row = frost(window, capsule);
    uint32_t ink = ink_on(row, focused);
    if (!full)
        gfx_soft_round(capsule.x, capsule.y, capsule.w, capsule.h, capsule.h / 2, ink, dark_color(row) ? 28 : 20);
    bool lit = glass_quality() != GLASS_SIMPLE;
    if (full && !lit)
        gfx_soft_edge(capsule.x, capsule.y, capsule.w, capsule.h, capsule.h / 2, 0xFFFFFFu, dark_color(row) ? 40 : 110);
    if (!full)
        capsule_shine(capsule, dark_color(row));
    rect_t saved = gfx_get_clip();
    rect_t inside = {capsule.x + 4, capsule.y, capsule.w - 8, capsule.h};
    inside = rect_intersection(&saved, &inside);
    gfx_set_clip(&inside);
    int icon_size = APP_ICON_SIZE / 2;
    gfx_icon_small(capsule.x + 8, capsule.y + (capsule.h - icon_size) / 2, icon_of(window), !focused);
    char text[GUI_TITLE_CAPACITY + 20];
    title_text(window, text);
    int closed = capsule_closed(window);
    int text_x = capsule.x + 8 + icon_size + 7;
    gfx_text_fit(text_x, capsule.y + (capsule.h - FONT_HEIGHT) / 2, text, capsule.x + closed - 10 - text_x, ink);
    if (window->expand && window->menu_count)
    {
        gfx_fill(capsule.x + closed + MENU_SPACE / 2 - 4, capsule.y + 5, 1, capsule.h - 10, blend_rgb(row, ink, 90));
        for (int i = 0; i < window->menu_count; ++i)
        {
            rect_t menu = menu_area(window, i);
            bool open = i == window->menu_open;
            bool lit = window->expand == 256 && hover_window == (int)(window - windows) && hover_menu == i;
            if (open)
                gfx_soft_round(menu.x, menu.y, menu.w, menu.h, menu.h / 2, theme->accent, 255);
            else if (lit)
                gfx_soft_round(menu.x, menu.y, menu.w, menu.h, menu.h / 2, ink, 36);
            gfx_text(menu.x + 8, capsule.y + (capsule.h - FONT_HEIGHT) / 2, window->menus[i],
                     open ? theme->on_accent : ink);
        }
    }
    gfx_set_clip(&saved);
buttons:
    if (full)
    {
        rect_t buttons = buttons_capsule(window);
        rect_t near = {buttons.x - 12, buttons.y - 12, buttons.w + 24, buttons.h + 24};
        if (!overlaps(&near, &drawn))
            return;
        row = frost(window, buttons);
        ink = ink_on(row, focused);
        if (glass_quality() == GLASS_SIMPLE)
            gfx_soft_edge(buttons.x, buttons.y, buttons.w, buttons.h, buttons.h / 2, 0xFFFFFFu, dark_color(row) ? 40 : 110);
    }
    draw_buttons(window, row, ink);
}

/* Rounded windows cast a soft shadow, and their corners are smooth: pixels on the edge are
   mixed with what is below by how much of them the window covers. */
static void draw_rounded(const window_t *window, int radius)
{
    rect_t frame = window->frame;
    gfx_soft_shadow_behind(frame.x, frame.y + 3, frame.w, frame.h, radius, ROUND_SHADOW, 70);
    if (!window->pixels)
        return;
    int width = min(window->surface_width, frame.w);
    int height = min(window->surface_height, frame.h);
    for (int row = 0; row < height; ++row)
    {
        const uint32_t *line = window->pixels + row * window->surface_width;
        int edge = min(row, frame.h - 1 - row) < radius ? radius : 0;
        if (width > 2 * edge)
            gfx_blit(frame.x + edge, frame.y + row, line + edge, width - 2 * edge, 1, window->surface_width);
        for (int column = 0; column < edge && column < width; ++column)
            for (int side = 0; side < 2; ++side)
            {
                int x = side ? width - 1 - column : column;
                unsigned cover = gfx_soft_cover(x, row, 0, 0, frame.w, frame.h, radius);
                if (cover)
                    gfx_blend(frame.x + x, frame.y + row, 1, 1, line[x] & 0xFFFFFFu, cover);
            }
    }
}

/* The glass of the taskbar: what is below is shrunk to half, blurred twice with a box and
   mixed back under the pixels of the panel by their clear byte. */
static uint32_t *blur_small;
/* flush() counts frames; the popup morph's blur in blur_small belongs to frame (0: none) */
static uint32_t flush_serial;
static struct
{
    uint32_t frame;
    rect_t area;
    int radius, small_h;
} morph_blurred;
static uint32_t *blur_spare;
static int blur_width;

static int blur_height;
static int32_t blur_shm = -1;

/* Room for half the screen in each direction, which the tallest glass needs */
static bool blur_ready(void)
{
    int width = (screen_w + 1) / 2, height = (screen_h + 1) / 2 + 1;
    if (blur_small && blur_width >= width && blur_height >= height)
        return true;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)(width * height) * 8u, 0, &address);
    if (shm < 0)
        return false;
    if (blur_shm >= 0)
    {
        gfx_gpu_forget(blur_small);
        (void)app_api->shm_unmap((uint32_t)blur_shm);
    }
    blur_shm = shm;
    blur_small = (uint32_t *)address;
    morph_blurred.frame = 0;
    gfx_gpu_surface(blur_small, (uint32_t)(width * height) * 8u, (uint32_t)shm); /* README: Grafika na GPU */
    blur_spare = blur_small + width * height;
    blur_width = width;
    blur_height = height;
    return true;
}

/* Glass on the GPU (README: Grafika na GPU, stage G4): each kind of work goes to the GPU or the
   processor, whichever was faster on this computer (gfx_gpu_choice_t) */
static gfx_gpu_choice_t choose_halve = {.name = "halving what is below glass"};
static gfx_gpu_choice_t choose_frost = {.name = "frosting glass"};
static gfx_gpu_choice_t choose_filter = {.name = "the color filter"};
static gfx_gpu_choice_t choose_magnify = {.name = "the magnifier"};
static gfx_gpu_choice_t choose_blur = {.name = "blurring glass"};
static gfx_gpu_choice_t choose_morph = {.name = "the popups' glass shape"};

/* blur_small (small_w x small_h) blurred: two box blurs of radius along the rows, two down the
   columns, by the GPU in one pass each way when it is faster (G4b) */
static void blur_below(int small_w, int small_h, int radius)
{
    if (!radius || small_w <= 0 || small_h <= 0)
        return;
    bool gpu = (gfx_gpu_caps() & GPU_HAS_BLUR) && radius <= (int)GPU_BLUR_MAX && gfx_gpu_choose(&choose_blur);
    uint64_t begin = gfx_cycles();
    if (gpu)
    {
        gpu_op_t rows = {.mode = GPU_BLUR_ROWS, .alpha = (uint8_t)radius, .w = small_w, .h = small_h, .sw = small_w,
                         .sh = small_h, .cw = small_w, .ch = small_h};
        gpu_op_t columns = rows;
        columns.mode = GPU_BLUR_COLUMNS;
        /* rows into blur_spare: blur_small is still whole if the second half fails */
        gpu = gfx_gpu_source(blur_small, small_w, small_h, small_w, &rows.source) &&
              gfx_gpu_source(blur_spare, small_w, small_h, small_w, &columns.source) &&
              gfx_gpu_draw(blur_spare, small_w, small_h, small_w, &rows, 1) &&
              gfx_gpu_draw(blur_small, small_w, small_h, small_w, &columns, 1);
    }
    if (!gpu)
        for (int pass = 0; pass < 2; ++pass)
        {
            gfx_blur_pass(blur_small, blur_spare, small_w, small_h, 1, small_w, radius);
            gfx_blur_columns(blur_spare, blur_small, small_w, small_h, radius);
        }
    gfx_gpu_measured(&choose_blur, gpu, gfx_cycles() - begin, (uint64_t)small_w * (uint64_t)small_h);
}

/* What is below area (in back) at half size into blur_small, small_w x small_h: each pixel the
   average of four (the GPU samples between them, bilinear) */
static void halve_below(rect_t area, int small_w, int small_h)
{
    bool gpu = gfx_gpu_choose(&choose_halve);
    uint64_t begin = gfx_cycles();
    if (gpu)
    {
        gpu_op_t op = {.mode = GPU_COPY, .linear = 1, .w = small_w, .h = small_h, .sx = area.x, .sy = area.y,
                       .sw = min(2 * small_w, screen_w - area.x), .sh = min(2 * small_h, screen_h - area.y),
                       .cw = small_w, .ch = small_h};
        gpu = gfx_gpu_source(back, screen_w, screen_h, screen_w, &op.source) &&
              gfx_gpu_draw(blur_small, small_w, small_h, small_w, &op, 1);
    }
    if (!gpu)
        gfx_halve(back + area.y * screen_w + area.x, screen_w, area.w, area.h, blur_small, small_w, small_h);
    gfx_gpu_measured(&choose_halve, gpu, gfx_cycles() - begin, (uint64_t)small_w * (uint64_t)small_h);
}

/* Frost on the GPU: runs of at least FROST_RUN pixels of one translucency in a row of a glass
   window, joined down the rows into rectangles (gfx_alpha_runs), are the blur stretched back
   over them and faded in by that translucency (one GPU_FADE each); the processor frosts the
   rest, leaving out the runs each row remembers. */
#define FROST_RUN 32
#define FROST_ROWS 2160
static gfx_row_runs_t frost_rows[FROST_ROWS];

static unsigned frost_of(unsigned alpha) /* 0 to 256, as the processor's frost */
{
    return alpha >= PANEL_GLASS ? 256u : alpha * 256u / PANEL_GLASS;
}

static struct
{
    gpu_op_t ops[GPU_DRAW_OPS];
    int count;
    gpu_op_t stretch; /* the blur over the whole area */
} frosting;

static bool frost_flush(void)
{
    bool ok = !frosting.count || gfx_gpu_draw(back, screen_w, screen_h, screen_w, frosting.ops, frosting.count);
    frosting.count = 0;
    return ok;
}

static bool frost_box(void *context, rect_t box, uint32_t alpha_byte)
{
    (void)context;
    if (frosting.count == (int)GPU_DRAW_OPS && !frost_flush())
        return false;
    unsigned f = frost_of(255u - alpha_byte);
    gpu_op_t *op = &frosting.ops[frosting.count++];
    *op = frosting.stretch;
    op->alpha = (uint8_t)(f >= 256u ? 255u : f * 255u / 256u);
    op->cx = box.x, op->cy = box.y, op->cw = box.w, op->ch = box.h;
    return true;
}

static bool frost_on_gpu(const window_t *window, rect_t place, rect_t area, rect_t part, int small_w, int small_h,
                         const rect_t *covered, int covered_count)
{
    if (part.h > FROST_ROWS)
        return false;
    frosting.count = 0;
    frosting.stretch = (gpu_op_t){.mode = GPU_FADE, .linear = 1, .x = area.x, .y = area.y, .w = 2 * small_w,
                                  .h = 2 * small_h, .sw = small_w, .sh = small_h};
    if (!gfx_gpu_source(blur_small, small_w, small_h, small_w, &frosting.stretch.source))
        return false;
    return gfx_alpha_runs(window->pixels, window->surface_width, part, place.x, place.y, FROST_RUN, covered,
                          covered_count, frost_rows, frost_box, 0) &&
           frost_flush();
}

/* Room in a window for the kept blur of words pixels */
static bool kept_room(window_t *window, uint32_t words)
{
    if (window->kept_out && window->kept_room >= words)
        return true;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(words * 8u, 0, &address);
    if (shm < 0)
        return false;
    if (window->kept_out)
        (void)app_api->shm_unmap((uint32_t)window->kept_shm);
    window->kept_shm = shm;
    window->kept_in = (uint32_t *)address;
    window->kept_out = window->kept_in + words;
    window->kept_room = words;
    window->kept_words = 0;
    return true;
}

static uint32_t mix_color(uint32_t a, uint32_t b, unsigned t) /* t: 0 all a, 256 all b */
{
    uint32_t red_blue = (((a & 0xFF00FFu) * (256u - t) + (b & 0xFF00FFu) * t) >> 8) & 0xFF00FFu;
    uint32_t green = (((a & 0x00FF00u) * (256u - t) + (b & 0x00FF00u) * t) >> 8) & 0x00FF00u;
    return red_blue | green;
}

/* Liquid glass (glass.c): the cache of lens maps lives in shared memory of its own */
#define LENS_CACHE (8u << 20)
static bool lens_cache;

static bool lens_ready(void)
{
    if (lens_cache)
        return true;
    uintptr_t address = 0;
    if (app_api->shm_create(LENS_CACHE, 0, &address) < 0)
        return false;
    glass_cache_init((void *)address, LENS_CACHE);
    lens_cache = true;
    return true;
}

/* Inside a lens the bare glass of a window is tinted more lightly, so that what the lens bends
   shows: its solidity g becomes g * LENS_TINT / 256. A pixel of something drawn on the glass
   with solidity a over it keeps its own part: as if laid over the lighter glass,
   a' = 1 - (1 - a)(1 - g') / (1 - g); the soft edge of the glass (a below g) scales with it. */
#define LENS_TINT 230u /* 256: as solid as outside a lens; lighter glass needs ink that follows what is below */

/* With the contrast layer at its strongest the glass is this solid (256: as outside a lens) */
#define LENS_SOLID 340u

static unsigned lens_tint(unsigned alpha, unsigned glass, unsigned factor)
{
    unsigned lighter = glass * factor / 256u;
    lighter = lighter > 245u ? 245u : lighter;
    if (!glass || glass >= 255u)
        return alpha;
    if (alpha <= glass)
        return alpha * lighter / glass;
    return 255u - (255u - alpha) * (255u - lighter) / (255u - glass);
}

static void lens_look(glass_look_t *look)
{
    const ui_glass_t *style = ui_glass();
    *look = (glass_look_t){.quality = style->quality,
                           .tint = 0,
                           .tint_amount = 0,
                           .saturation = style->saturation,
                           .dispersion = style->dispersion,
                           .specular = style->specular,
                           .light_x = style->light_x,
                           .light_y = style->light_y,
                           .noise = style->noise};
}

/* Where the pixels of a window with lenses are on the screen */
static rect_t lens_place(const window_t *window)
{
    return window->role == WINDOW_NORMAL ? window->content : window->frame;
}

/* The light of a lens turns toward the pointer as it comes near (within LIGHT_NEAR pixels all
   the way, gone at LIGHT_FAR); returns its index in glass_directions */
#define LIGHT_NEAR 24
#define LIGHT_FAR 220

static int lens_light(rect_t box, int *light_x, int *light_y)
{
    const ui_glass_t *style = ui_glass();
    int dx = pointer_x < box.x ? box.x - pointer_x : pointer_x >= box.x + box.w ? pointer_x - box.x - box.w + 1 : 0;
    int dy = pointer_y < box.y ? box.y - pointer_y : pointer_y >= box.y + box.h ? pointer_y - box.y - box.h + 1 : 0;
    int distance = max(dx, dy);
    unsigned weight = 0;
    if (distance < LIGHT_FAR)
        weight = style->pointer_light *
                 (unsigned)(distance <= LIGHT_NEAR ? 256 : 256 - (distance - LIGHT_NEAR) * 256 / (LIGHT_FAR - LIGHT_NEAR)) / 256u;
    *light_x = style->light_x, *light_y = style->light_y;
    glass_pointer_light(light_x, light_y, box.x + box.w / 2, box.y + box.h / 2, pointer_x, pointer_y, weight);
    for (int i = 0; i < 64; ++i)
        if (glass_directions[i][0] == *light_x && glass_directions[i][1] == *light_y)
            return i;
    return 0;
}

/* The pointer moved: lenses whose light turns get drawn again */
static void lens_pointer(void)
{
    const ui_glass_t *style = ui_glass();
    if (glass_quality() == GLASS_SIMPLE || !style->pointer_light)
        return;
    for (int index = 0; index < WINDOW_LIMIT; ++index)
    {
        window_t *window = &windows[index];
        if (!window->used || !window->lens_count)
            continue;
        rect_t place = lens_place(window);
        for (int i = 0; i < window->lens_count; ++i)
        {
            const gui_lens_shape_t *shape = &window->lens[i];
            if (shape->flags & GUI_LENS_FROST)
                continue;
            rect_t box = {place.x + shape->x, place.y + shape->y, shape->w, shape->h};
            int lx, ly;
            int light = lens_light(box, &lx, &ly);
            if (shape->flags & GUI_LENS_PRESSED)
            {
                window->light[i] = (int8_t)light;
                damage(box);
            }
            else if (light != window->light[i])
            {
                /* only the light along the edge changes: the four sides are drawn again, over
                   the blur the window keeps, without the inside */
                window->light[i] = (int8_t)light;
                int band = min((int)shape->radius, min(box.w, box.h) / 2) + 8;
                damage_source = index;
                if (box.w <= 4 * band || box.h <= 4 * band)
                    damage(box);
                else
                {
                    damage((rect_t){box.x, box.y, box.w, band});
                    damage((rect_t){box.x, box.y + box.h - band, box.w, band});
                    damage((rect_t){box.x, box.y + band, 8, box.h - 2 * band});
                    damage((rect_t){box.x + box.w - 8, box.y + band, 8, box.h - 2 * band});
                }
                damage_source = -1;
            }
        }
    }
}

/* Adaptive tint: the tone of the glass follows what is below it, with hysteresis
   (glass_tone), unless Setup fixes it; the panel then paints in the colors of that tone */
static void lens_tone(window_t *window, unsigned backdrop)
{
    const ui_glass_t *style = ui_glass();
    int previous = window->tone ? window->tone : (dark_color(theme->bar) ? GLASS_TONE_DARK : GLASS_TONE_LIGHT);
    int tone = style->tone == GLASS_TONE_LIGHT || style->tone == GLASS_TONE_DARK ? style->tone
                                                                                 : glass_tone(backdrop, previous);
    if (tone == window->tone)
        return;
    window->tone = (uint8_t)tone;
    gui_command_t event = {.type = GUI_EVT_TONE, .window = window->id, .command = (uint32_t)tone};
    send(window->owner, &event, sizeof(event));
}

/* place: where the pixels of the window are on the screen (the frame of a panel, the content
   of a glass window) */
static void draw_glass(const window_t *window, rect_t place, const rect_t *clip)
{
    if (!window->pixels)
        return;
    morph_blurred.frame = 0; /* blur_small is about to hold this window's */
    rect_t whole = screen();
    rect_t area = rect_intersection(&place, &whole);
    rect_t surface = {place.x, place.y, window->surface_width, window->surface_height};
    area = rect_intersection(&area, &surface);
    rect_t part = rect_intersection(&area, clip);
    if (part.w <= 0 || part.h <= 0)
        return;
    /* reduced transparency (Setup): the glass is solid, nothing below shows */
    bool opaque = ui_glass()->opaque;
    bool blur = !opaque && blur_ready();
    int small_w = (area.w + 1) / 2, small_h = min((area.h + 1) / 2, blur_height - 1);
    bool blur_reused = false;
    window_t *self = &windows[window - windows];
    bool whole_area = part.x == area.x && part.y == area.y && part.w == area.w && part.h == area.h;
    const ui_glass_t *glass_look = ui_glass();
    int radius = glass_look->blur ? glass_look->blur_radius : 0;
    uint32_t words = (uint32_t)(small_w * small_h);
    bool kept = blur && words && self->kept_out && self->kept_words == words && self->kept_radius == radius &&
                self->kept_area.x == area.x && self->kept_area.y == area.y && self->kept_area.w == area.w &&
                self->kept_area.h == area.h;
    if (kept && self->backdrop_ok)
    {
        /* nothing below changed since the blur was made */
        for (uint32_t i = 0; i < words; ++i)
            blur_small[i] = self->kept_out[i];
        blur = false;
        blur_reused = true;
    }
    else if (!whole_area)
        self->backdrop_ok = false; /* part of what is below is old: the next damage draws it all */
    if (blur)
    {
        if (small_w > 0 && small_h > 0)
            halve_below(area, small_w, small_h);
        /* the same halved picture as last time: its blur is kept */
        uint32_t same = 0;
        if (kept)
            while (same < words && self->kept_in[same] == blur_small[same])
                ++same;
        if (kept && same == words)
            for (uint32_t i = 0; i < words; ++i)
                blur_small[i] = self->kept_out[i];
        else
        {
            bool keep = whole_area && words && kept_room(self, words);
            if (keep)
                for (uint32_t i = 0; i < words; ++i)
                    self->kept_in[i] = blur_small[i];
            /* BLUR=OFF (Setup): what is below shows sharp, only halved */
            blur_below(small_w, small_h, radius);
            if (keep)
            {
                for (uint32_t i = 0; i < words; ++i)
                    self->kept_out[i] = blur_small[i];
                self->kept_words = words;
                self->kept_area = area;
                self->kept_radius = radius;
            }
            kept = keep;
        }
        self->backdrop_ok = whole_area && kept;
    }
    if (blur_reused)
        blur = true;
    const ui_glass_t *style = ui_glass();
    int quality = glass_quality();
    int lenses = blur && quality != GLASS_SIMPLE && small_w > 0 && small_h > 0 && lens_ready() ? window->lens_count : 0;
    glass_stats.drew = glass_stats.drew || blur;
    /* Inside a lens the lens draws every pixel over the frost, so the frost leaves out the two
       bands of each lens that miss its rounded corners and its outermost pixels */
    rect_t covered[2 * GUI_LENS_LIMIT];
    int covered_count = 0;
    for (int i = 0; i < lenses; ++i)
    {
        const gui_lens_shape_t *shape = &window->lens[i];
        if ((shape->flags & GUI_LENS_FROST) || !glass_map(shape->w, shape->h, shape->radius, &style->lens))
            continue;
        rect_t box = {place.x + shape->x, place.y + shape->y, shape->w, shape->h};
        int r = min((int)shape->radius, min(box.w, box.h) / 2) + 1;
        covered[covered_count++] = (rect_t){box.x + 1, box.y + r, box.w - 2, box.h - 2 * r};
        covered[covered_count++] = (rect_t){box.x + r, box.y + 1, box.w - 2 * r, box.h - 2};
    }
    /* first what is below the glass, frosted: large runs by the GPU when it is faster */
    uint64_t frost_began = gfx_cycles();
    bool frost_gpu = blur && small_w > 0 && small_h > 0 && gfx_gpu_choose(&choose_frost) &&
                     frost_on_gpu(window, place, area, part, small_w, small_h, covered, covered_count);
    for (int y = part.y; y < part.y + part.h; ++y)
    {
        const uint32_t *line = window->pixels + (y - place.y) * window->surface_width;
        uint32_t *target = back + y * screen_w;
        int v = max(0, min(((y - area.y) * 128 - 64), (small_h - 1) * 256));
        int v0 = v >> 8, v1 = min(v0 + 1, small_h - 1);
        unsigned fv = (unsigned)v & 255u;
        /* the spans of this row a lens covers, or the GPU frosted */
        int span_from[2 * GUI_LENS_LIMIT + GFX_ROW_RUNS], span_to[2 * GUI_LENS_LIMIT + GFX_ROW_RUNS], spans = 0;
        for (int k = 0; k < covered_count; ++k)
            if (covered[k].w > 0 && covered[k].h > 0 && y >= covered[k].y && y < covered[k].y + covered[k].h)
            {
                span_from[spans] = covered[k].x;
                span_to[spans++] = covered[k].x + covered[k].w;
            }
        for (int k = 0; frost_gpu && k < frost_rows[y - part.y].count; ++k)
        {
            span_from[spans] = frost_rows[y - part.y].from[k];
            span_to[spans++] = frost_rows[y - part.y].to[k];
        }
        for (int x = part.x; x < part.x + part.w; ++x)
        {
            bool skip = false;
            for (int k = 0; k < spans && !skip; ++k)
                if (x >= span_from[k] && x < span_to[k])
                {
                    x = span_to[k] - 1;
                    skip = true;
                }
            if (skip)
                continue;
            uint32_t pixel = line[x - place.x];
            unsigned alpha = 255u - (pixel >> 24);
            if (!alpha || alpha == 255u || !blur)
                continue;
            unsigned frost = alpha >= PANEL_GLASS ? 256u : alpha * 256u / PANEL_GLASS;
            int u = max(0, min(((x - area.x) * 128 - 64), (small_w - 1) * 256));
            int u0 = u >> 8, u1 = min(u0 + 1, small_w - 1);
            unsigned fu = (unsigned)u & 255u;
            uint32_t top = mix_color(blur_small[v0 * small_w + u0], blur_small[v0 * small_w + u1], fu);
            uint32_t bottom = mix_color(blur_small[v1 * small_w + u0], blur_small[v1 * small_w + u1], fu);
            target[x] = mix_color(target[x], mix_color(top, bottom, fv), frost);
        }
    }
    if (blur)
        gfx_gpu_measured(&choose_frost, frost_gpu, gfx_cycles() - frost_began, (uint64_t)part.w * (uint64_t)part.h);
    /* the lenses bend what is below them instead */
    glass_look_t look;
    lens_look(&look);
    look.quality = quality;
    glass_source_t source = {blur_small, small_w, small_h, small_w, area.x, area.y, 1};
    glass_target_t target = {back, screen_w, screen_h, screen_w, part.x, part.y, part.w, part.h};
    rect_t boxes[GUI_LENS_LIMIT];
    unsigned factor[GUI_LENS_LIMIT];
    /* how bright it is below all the lenses together, weighed by their size */
    if (blur && window->lens_count && (window->lens[0].flags & GUI_LENS_TONE) && small_w > 0 && small_h > 0)
    {
        uint64_t sum = 0, weight = 0;
        for (int i = 0; i < window->lens_count; ++i)
        {
            const gui_lens_shape_t *shape = &window->lens[i];
            uint32_t size = (uint32_t)shape->w * (uint32_t)shape->h;
            sum += (uint64_t)glass_backdrop(&source, place.x + shape->x, place.y + shape->y, shape->w, shape->h) * size;
            weight += size;
        }
        if (weight)
            lens_tone(&windows[window - windows], (unsigned)(sum / weight));
    }
    for (int i = 0; i < lenses; ++i)
    {
        const gui_lens_shape_t *shape = &window->lens[i];
        boxes[i] = (rect_t){place.x + shape->x, place.y + shape->y, shape->w, shape->h};
        /* text stays readable: where the backdrop is far from the glass's own brightness, the
           glass is not made lighter inside the lens (the contrast layer) */
        unsigned boost = glass_contrast_amount(0, shape->color, glass_backdrop(&source, boxes[i].x, boxes[i].y, shape->w, shape->h));
        factor[i] = LENS_TINT + boost * (LENS_SOLID - LENS_TINT) / 256u;
        if (shape->flags & GUI_LENS_FROST)
        {
            boxes[i] = (rect_t){0, 0, 0, 0}; /* no lens there now */
            continue;
        }
        const glass_map_t *map = glass_map(shape->w, shape->h, shape->radius, &style->lens);
        /* touch: a held lens bulges under the pointer */
        look.bulge = (shape->flags & GUI_LENS_PRESSED) ? shape->press * style->bulge / 255u : 0u;
        look.bulge_x = pointer_x, look.bulge_y = pointer_y;
        look.bulge_radius = min(shape->w, shape->h) * 3 / 4 + 4;
        if (map && overlaps(&boxes[i], &part))
            gfx_glass_draw(map, boxes[i].x, boxes[i].y, &source, &target, &look);
    }
    /* then the pixels of the window over it, lighter inside the lenses */
    for (int y = part.y; y < part.y + part.h; ++y)
    {
        const uint32_t *line = window->pixels + (y - place.y) * window->surface_width;
        uint32_t *row = back + y * screen_w;
        for (int x = part.x; x < part.x + part.w; ++x)
        {
            uint32_t pixel = line[x - place.x];
            unsigned alpha = 255u - (pixel >> 24);
            if (!alpha)
                continue;
            if (alpha == 255u)
            {
                row[x] = pixel & 0xFFFFFFu;
                continue;
            }
            if (opaque && alpha >= 96u)
            {
                row[x] = pixel & 0xFFFFFFu;
                continue;
            }
            for (int i = 0; i < lenses; ++i)
                if (rect_contains(&boxes[i], x, y))
                {
                    alpha = lens_tint(alpha, window->lens[i].glass, factor[i]);
                    break;
                }
            row[x] = mix_color(row[x], pixel & 0xFFFFFFu, alpha + (alpha >> 7));
        }
    }
    /* and the light of their edges on top */
    for (int i = 0; i < lenses; ++i)
    {
        const gui_lens_shape_t *shape = &window->lens[i];
        const glass_map_t *map = glass_map(shape->w, shape->h, shape->radius, &style->lens);
        if (map && !(shape->flags & GUI_LENS_FROST) && overlaps(&boxes[i], &part))
        {
            /* toward the pointer when it is near */
            windows[window - windows].light[i] = (int8_t)lens_light(boxes[i], &look.light_x, &look.light_y);
            glass_shine(map, boxes[i].x, boxes[i].y, &target, &look);
        }
    }
}

static void save_corners(rect_t frame, int radius, const rect_t *clip);
static void restore_corners(rect_t frame, int radius, const rect_t *clip);
static void draw_frame_and_content(const window_t *window);

static void draw_window(const window_t *window, const rect_t *clip)
{
    rect_t outer = outer_frame(window);
    if (!overlaps(&outer, clip))
        return;
    /* panels and glass popups (the Start panel) draw their own shape and shadow with the
       clear byte of their pixels */
    if (window->role == WINDOW_PANEL || (window->role == WINDOW_POPUP && (window->flags & WINDOW_GLASS)))
    {
        draw_glass(window, window->frame, clip);
        return;
    }
    int radius = corner_radius(window);
    if (radius)
    {
        draw_rounded(window, radius);
        return;
    }
    rect_t frame = window->frame;
    int round = window_radius(window);
    if (round)
    {
        if (has_shadow(window))
            gfx_soft_shadow_behind(frame.x, frame.y + 3, frame.w, frame.h, round, ROUND_SHADOW, 80);
        save_corners(frame, round, clip);
    }
    else if (has_shadow(window))
    {
        gfx_shade(frame.x + SHADOW, frame.y + frame.h, frame.w, SHADOW);
        gfx_shade(frame.x + frame.w, frame.y + SHADOW, SHADOW, frame.h - SHADOW);
    }
    draw_frame_and_content(window);
    if (round)
    {
        restore_corners(frame, round, clip);
        gfx_soft_edge(frame.x, frame.y, frame.w, frame.h, round, outline_color(window), 255);
    }
}

/* What was below the corners of a rounded window, mixed back over them by how much of each
   pixel the window leaves uncovered */
static uint32_t corner_below[4][WINDOW_RADIUS * WINDOW_RADIUS];

static bool corner_pixel(rect_t frame, int radius, int corner, int i, const rect_t *clip, int *x, int *y)
{
    int column = i % radius, row = i / radius;
    *x = corner & 1 ? frame.x + frame.w - radius + column : frame.x + column;
    *y = corner & 2 ? frame.y + frame.h - radius + row : frame.y + row;
    return *x >= 0 && *y >= 0 && *x < screen_w && *y < screen_h && rect_contains(clip, *x, *y);
}

static void save_corners(rect_t frame, int radius, const rect_t *clip)
{
    for (int corner = 0; corner < 4; ++corner)
        for (int i = 0; i < radius * radius; ++i)
        {
            int x, y;
            if (corner_pixel(frame, radius, corner, i, clip, &x, &y))
                corner_below[corner][i] = back[y * screen_w + x];
        }
}

static void restore_corners(rect_t frame, int radius, const rect_t *clip)
{
    for (int corner = 0; corner < 4; ++corner)
        for (int i = 0; i < radius * radius; ++i)
        {
            int x, y;
            if (!corner_pixel(frame, radius, corner, i, clip, &x, &y))
                continue;
            unsigned cover = gfx_soft_cover(x, y, frame.x, frame.y, frame.w, frame.h, radius);
            if (cover < 256)
                back[y * screen_w + x] = mix_color(corner_below[corner][i], back[y * screen_w + x], cover);
        }
}

static void draw_frame_and_content(const window_t *window)
{
    bool full = window->role == WINDOW_NORMAL && (window->flags & WINDOW_FULL);
    if (window->role == WINDOW_NORMAL && !window->fullscreen)
        draw_chrome(window);
    if (window->role == WINDOW_NORMAL && !full && !window->fullscreen)
        draw_decorations(window);
    rect_t content = window->content;
    if (window->shaded)
    {
        if (full)
            draw_decorations(window);
        return;
    }
    int width = min(window->surface_width, content.w);
    int height = min(window->surface_height, content.h);
    if (window->pixels && window->role == WINDOW_NORMAL && (window->flags & WINDOW_GLASS))
    {
        rect_t clip = gfx_get_clip();
        rect_t inside = rect_intersection(&clip, &content);
        draw_glass(window, content, &inside);
    }
    else if (window->pixels)
        gfx_blit(content.x, content.y, window->pixels, width, height, window->surface_width);
    if (width < content.w)
        gfx_fill(content.x + width, content.y, content.w - width, content.h, theme->window);
    if (height < content.h)
        gfx_fill(content.x, content.y + height, width, content.h - height, theme->window);
    if (full)
        draw_decorations(window);
}

static void draw_scaled(const uint32_t *pixels, int width, int height, int stride, rect_t place, unsigned alpha,
                        int radius, const rect_t *clip);
