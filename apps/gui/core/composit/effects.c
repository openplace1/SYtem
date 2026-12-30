/* The compositor: notices, system sounds, the boot screen and the transitions of opening and
   closing. Part of composit.c's translation unit: composit.c includes this file where it stands, so
   its types, state and the helpers above that point are in scope. */

static void hide_toast(void)
{
    if (toast.shown)
        damage(toast.area);
    toast.shown = false;
}

/* Each note goes first into GUI_NOTICES_FILE, which keeps the last GUI_NOTICES_KEPT */
static void keep_notice(const char *title, const char *text)
{
    static char old[GUI_NOTICES_BYTES], data[GUI_NOTICES_BYTES];
    uint32_t size = 0;
    if (app_api->read_file(GUI_NOTICES_FILE, (uint8_t *)old, sizeof(old) - 1, &size) != FAT32_OK)
        size = 0;
    old[size] = '\0';
    char time_text[16] = "", suffix[4], date_text[32];
    (void)gui_clock_texts(time_text, suffix, date_text);
    char line[GUI_TITLE_CAPACITY + 160];
    char *out = text_append(text_append(text_append(text_append(line, time_text), "\t"), title), "\t");
    (void)text_append(out, text);
    for (char *c = line; *c; ++c)
        if (*c == '\n' || *c == '\r')
            *c = ' ';
    out = text_append(text_append(data, line), "\n");
    unsigned kept = 1;
    for (char *at = old; *at && kept < GUI_NOTICES_KEPT;)
    {
        char *end = at;
        while (*end && *end != '\n')
            ++end;
        unsigned length = (unsigned)(end - at);
        if (length && out + length + 2 < data + sizeof(data))
        {
            for (unsigned i = 0; i < length; ++i)
                *out++ = at[i];
            *out++ = '\n';
            *out = '\0';
            ++kept;
        }
        at = *end ? end + 1 : end;
    }
    (void)app_api->write_file(GUI_NOTICES_FILE, (const uint8_t *)data, text_length(data));
}

static uint32_t sound_given_at; /* one sound for an event, not one more for its note */

/* Starts Chime.bin with the event when the system sounds are on (Setup > Sound) */
static void system_sound(unsigned event)
{
    if (!gui_sounds.on || event >= GUI_SOUND_EVENTS || !gui_sounds.file[event][0])
        return;
    sound_given_at = app_api->milliseconds();
    (void)gui_launch(GUI_CHIME, gui_sound_events[event]);
}

static void show_toast(const char *title, const char *text, const char *path)
{
    /* a note of work going on is not kept; its result is */
    if (!text_same(title, "Saving the screenshot..."))
        keep_notice(tr(title), tr(text));
    /* Do not disturb (quick settings): the note waits in the list */
    if (gui_settings.quiet)
        return;
    if (!text_same(title, "Saving the screenshot...") && app_api->milliseconds() - sound_given_at > 500u)
        system_sound(GUI_SOUND_NOTIFICATION);
    hide_toast();
    text_copy(toast.title, tr(title), sizeof(toast.title));
    text_copy(toast.text, tr(text), sizeof(toast.text));
    text_copy(toast.path, path ? path : "", sizeof(toast.path));
    rect_t work = work_area();
    int width = min(max(gfx_text_width(toast.title), gfx_text_width(toast.text)) + 36, work.w - 24);
    int height = 2 * FONT_HEIGHT + 22;
    toast.area = (rect_t){work.x + work.w - width - 12, work.y + work.h - height - 12, width, height};
    toast.time = app_api->milliseconds();
    toast.shown = true;
    damage(toast.area);
}

static uint32_t toast_wait(void)
{
    uint32_t passed = app_api->milliseconds() - toast.time;
    return !toast.shown ? MSG_WAIT : passed >= TOAST_MS ? 0 : TOAST_MS - passed;
}

static void draw_toast(void)
{
    rect_t area = toast.area;
    if (glass_card(area, TOAST_RADIUS, theme->menu, 215u))
    {
        /* a card of glass with the accent as a drop along its left side */
        gfx_soft_edge(area.x, area.y, area.w, area.h, TOAST_RADIUS, theme->menu_edge, 110);
        gfx_soft_round(area.x + 7, area.y + 10, 4, area.h - 20, 2, theme->accent, 255);
        gfx_text_fit(area.x + 18, area.y + 10, toast.title, area.w - 26, theme->bar_text);
        gfx_text_fit(area.x + 18, area.y + 12 + FONT_HEIGHT, toast.text, area.w - 26, theme->bar_dim);
        card_shine(area, TOAST_RADIUS);
        return;
    }
    gfx_fill(area.x, area.y, area.w, area.h, theme->menu);
    gfx_frame(area.x, area.y, area.w, area.h, theme->menu_edge);
    gfx_fill(area.x + 1, area.y + 1, 4, area.h - 2, theme->accent);
    gfx_text_fit(area.x + 18, area.y + 10, toast.title, area.w - 26, theme->bar_text);
    gfx_text_fit(area.x + 18, area.y + 12 + FONT_HEIGHT, toast.text, area.w - 26, theme->bar_dim);
}

/* The boot screen: a desktop started at boot (BOOT=desktop) begins with the same picture the
   kernel showed, the word SYtem of /System/BootLogo.dat and the bar, which fills up when the
   session leader says the first windows are there (GUI_MSG_SESSION_READY); then it fades. */
#define BOOT_BACK_TOP 0x12161Eu
#define BOOT_BACK_BOTTOM 0x07090Du
#define BOOT_FILL_MS 350u
#define BOOT_FADE_MS 450u
#define BOOT_WAIT_MS 20000u

static uint32_t session_leader;

static uint32_t leader_pid(void)
{
    return session_leader;
}

static struct
{
    bool on;
    int phase; /* 0 waiting, 1 the bar fills, 2 fading */
    uint32_t since;
    int progress; /* in 1/10 percent */
    int alpha;    /* 255: only the boot screen shows */
    uint8_t *logo;
    int logo_w, logo_h;
    int32_t logo_shm;
} boot = {.logo_shm = -1};

static void boot_load(void)
{
    const char *mode = app_api->env_get("BOOT");
    if (!mode || mode[0] != 'd')
        return;
    boot.on = true;
    boot.alpha = 255;
    boot.progress = 600;
    boot.since = app_api->milliseconds();
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(64u * 1024u, 0, &address);
    if (shm < 0)
        return;
    uint8_t *data = (uint8_t *)address;
    uint32_t size = 0;
    if (app_api->read_file("/System/BootLogo.dat", data, 64u * 1024u, &size) != FAT32_OK || size < 8 ||
        data[0] != 'B' || data[3] != '1')
    {
        (void)app_api->shm_unmap((uint32_t)shm);
        return;
    }
    int w = data[4] | data[5] << 8, h = data[6] | data[7] << 8;
    int at = 8;
    if (screen_h >= 1400 && (uint32_t)(at + w * h + 4) < size)
    {
        at += w * h;
        w = data[at] | data[at + 1] << 8;
        h = data[at + 2] | data[at + 3] << 8;
        at += 4;
    }
    if ((uint32_t)(at + w * h) > size)
    {
        (void)app_api->shm_unmap((uint32_t)shm);
        return;
    }
    boot.logo = data + at;
    boot.logo_w = w;
    boot.logo_h = h;
    boot.logo_shm = shm;
}

static uint32_t boot_mix(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8)
    {
        uint32_t x = a >> shift & 255u, y = b >> shift & 255u;
        out |= ((x * (255u - t) + y * t + 127u) / 255u) << shift;
    }
    return out;
}

/* The boot screen's pixel at x, y (as src/drivers/bootscreen.c draws it) */
static uint32_t boot_pixel(int x, int y)
{
    int scale = screen_h >= 1400 ? 2 : 1;
    uint32_t back = boot_mix(BOOT_BACK_TOP, BOOT_BACK_BOTTOM, (unsigned)(y * 255 / max(screen_h, 1)));
    int logo_x = (screen_w - boot.logo_w) / 2, logo_y = screen_h / 2 - boot.logo_h / 2;
    if (boot.logo && x >= logo_x && x < logo_x + boot.logo_w && y >= logo_y && y < logo_y + boot.logo_h)
    {
        uint8_t cover = boot.logo[(y - logo_y) * boot.logo_w + (x - logo_x)];
        return cover ? boot_mix(back, 0xFFFFFFu, cover) : back;
    }
    int bar_w = 180 * scale, bar_h = 4 * scale;
    int bar_x = (screen_w - bar_w) / 2, bar_y = logo_y + boot.logo_h + 40 * scale;
    if (x < bar_x || x >= bar_x + bar_w || y < bar_y || y >= bar_y + bar_h)
        return back;
    int r2 = bar_h, cy = 2 * (y - bar_y) + 1 - bar_h, ex = 2 * (x - bar_x) + 1;
    int cx = ex < r2 ? ex - r2 : ex > 2 * bar_w - r2 ? ex - (2 * bar_w - r2) : 0;
    int d2 = cx * cx + cy * cy, rr = r2 * r2;
    unsigned cover = d2 <= rr - 2 * r2 ? 255u : d2 >= rr + 2 * r2 ? 0u : (unsigned)(255 * (rr + 2 * r2 - d2) / (4 * r2));
    uint32_t color = (x - bar_x) * 1000 < bar_w * boot.progress ? 0xF0F3F6u : boot_mix(back, 0xFFFFFFu, 46);
    return boot_mix(back, color, cover);
}

static void draw_boot(const rect_t *clip)
{
    for (int y = clip->y; y < clip->y + clip->h; ++y)
    {
        uint32_t *row = back + y * screen_w;
        for (int x = clip->x; x < clip->x + clip->w; ++x)
            row[x] = boot.alpha >= 255 ? boot_pixel(x, y) : boot_mix(row[x] & 0xFFFFFFu, boot_pixel(x, y), (unsigned)boot.alpha);
    }
}

static void boot_ready(void)
{
    if (boot.on && boot.phase == 0)
    {
        boot.phase = 1;
        boot.since = app_api->milliseconds();
    }
}

static void boot_step(void)
{
    if (!boot.on)
        return;
    uint32_t now = app_api->milliseconds(), spent = now - boot.since;
    if (boot.phase == 0)
    {
        /* creeps on while the session starts, never quite full */
        int goal = 600 + (int)min((int)spent / 40, 250);
        if (goal != boot.progress)
        {
            boot.progress = goal;
            damage(screen());
        }
        if (spent > BOOT_WAIT_MS)
            boot_ready();
        return;
    }
    if (boot.phase == 1)
    {
        int from = boot.progress;
        boot.progress = from + (int)((1000 - from) * min((int)spent, (int)BOOT_FILL_MS) / BOOT_FILL_MS);
        if (spent >= BOOT_FILL_MS)
        {
            boot.progress = 1000;
            boot.phase = 2;
            boot.since = now;
        }
        damage(screen());
        return;
    }
    /* ease out: quick at first, gentle at the end */
    unsigned t = min((int)spent, (int)BOOT_FADE_MS) * 256u / BOOT_FADE_MS;
    unsigned eased = 256u - (256u - t) * (256u - t) / 256u;
    boot.alpha = 255 - (int)(eased * 255u / 256u);
    if (spent >= BOOT_FADE_MS)
    {
        boot.on = false;
        if (boot.logo_shm >= 0)
            (void)app_api->shm_unmap((uint32_t)boot.logo_shm);
        boot.logo_shm = -1;
        boot.logo = 0;
    }
    damage(screen());
}

/* Normal windows and popups show from their first picture on: before it they would be blank */
static bool shown_yet(const window_t *window)
{
    return window->presented || (window->role != WINDOW_NORMAL && window->role != WINDOW_POPUP);
}

/* A transition's frame and opacity now */
static rect_t fx_frame(const transition_t *fx, uint32_t now, unsigned *alpha)
{
    uint32_t passed = now - fx->start;
    unsigned amount = fx->curve == TWEEN_EASE_IN ? motion_ease_in(passed, fx->length) : motion_ease(passed, fx->length);
    if (alpha)
        *alpha = fx->alpha_from + (unsigned)(((int)fx->alpha_to - (int)fx->alpha_from) * (int)amount / 256);
    return motion_rect(fx->from, fx->to, amount);
}

/* A picture of width x height (rows of stride pixels) drawn into place at an opacity, with
   rounded corners: every place pixel takes its nearest picture pixel */
static void draw_scaled(const uint32_t *pixels, int width, int height, int stride, rect_t place, unsigned alpha,
                        int radius, const rect_t *clip)
{
    if (!pixels || place.w <= 0 || place.h <= 0 || !alpha)
        return;
    rect_t whole = screen();
    rect_t area = rect_intersection(&place, &whole);
    area = rect_intersection(&area, clip);
    if (area.w <= 0 || area.h <= 0)
        return;
    if (has_shadow_alpha(alpha))
        gfx_soft_shadow_behind(place.x, place.y + 3, place.w, place.h, radius, ROUND_SHADOW, alpha * 70 / 256);
    /* The GPU stretches all but the rounded corners (README: Grafika na GPU): the band of rows
       between them and the parts of the top and bottom rows between them; the processor
       draws the rest */
    rect_t done[3];
    int done_count = 0;
    if (gfx_gpu())
    {
        int r = max(0, min(radius, min(place.w, place.h) / 2));
        rect_t bands[3] = {{place.x, place.y + r, place.w, place.h - 2 * r},
                           {place.x + r, place.y, place.w - 2 * r, r},
                           {place.x + r, place.y + place.h - r, place.w - 2 * r, r}};
        rect_t saved = gfx_get_clip();
        unsigned level = alpha >= 255 ? 255u : alpha * 255u / 256u;
        for (int i = 0; i < 3; ++i)
        {
            rect_t part = rect_intersection(&bands[i], &area);
            if (part.w <= 0 || part.h <= 0)
                continue;
            gfx_set_clip(&part);
            if (gfx_stretch(place.x, place.y, place.w, place.h, pixels, width, height, stride, level, false))
                done[done_count++] = part;
        }
        gfx_set_clip(&saved);
    }
    uint32_t step_x = (uint32_t)width * 65536u / (uint32_t)place.w;
    uint32_t step_y = (uint32_t)height * 65536u / (uint32_t)place.h;
    for (int y = area.y; y < area.y + area.h; ++y)
    {
        int sy = (int)((uint32_t)(y - place.y) * step_y >> 16);
        if (sy >= height)
            sy = height - 1;
        const uint32_t *row = pixels + sy * stride;
        uint32_t *out = back + y * screen_w;
        bool corner_row = y < place.y + radius || y >= place.y + place.h - radius;
        int skip_left = 0, skip_right = 0; /* the columns of this row the GPU drew */
        for (int i = 0; i < done_count; ++i)
            if (y >= done[i].y && y < done[i].y + done[i].h)
            {
                skip_left = done[i].x;
                skip_right = done[i].x + done[i].w;
            }
        for (int x = area.x; x < area.x + area.w; ++x)
        {
            if (x >= skip_left && x < skip_right)
            {
                x = skip_right - 1;
                continue;
            }
            int sx = (int)((uint32_t)(x - place.x) * step_x >> 16);
            unsigned cover = alpha;
            if (corner_row && (x < place.x + radius || x >= place.x + place.w - radius))
                cover = cover * gfx_soft_cover(x, y, place.x, place.y, place.w, place.h, radius) / 256;
            if (cover)
                out[x] = cover >= 255 ? row[sx < width ? sx : width - 1]
                                      : mix_color(out[x], row[sx < width ? sx : width - 1], cover);
        }
    }
}

/* FX_MORPH: a rounded glass shape between from and to, frosted like the glass of the taskbar,
   tinted like its buttons; the window's content (none for a popup that closed) shows through
   it from a third of the way on, and the tint gives way to the content's own. */
#define MORPH_TINT 150u
/* the blur of the morph, kept for the other dirty rectangles of the same frame; draw_glass
   overwrites blur_small and forgets it */
#define MORPH_ROW 2048
static uint32_t morph_row[MORPH_ROW];

/* The shape on the GPU (README: Grafika na GPU, G4b): its colours for part are made in
   morph_scratch, the size of area (the blur stretched or what is below, the tint, the
   content mixed in by a second picture), then laid into back; the rounded corners by the
   processor from the same colours. False when the GPU did not draw back. */
static uint32_t *morph_scratch;
static int32_t morph_scratch_shm = -1;
static uint32_t morph_scratch_pixels; /* of each of its two pictures */

static bool morph_scratch_ready(void)
{
    uint32_t pixels = (uint32_t)(screen_w * screen_h);
    if (morph_scratch && morph_scratch_pixels >= pixels)
        return true;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(pixels * 8u, 0, &address);
    if (shm < 0)
        return false;
    if (morph_scratch)
    {
        gfx_gpu_forget(morph_scratch);
        (void)app_api->shm_unmap((uint32_t)morph_scratch_shm);
    }
    morph_scratch = (uint32_t *)address;
    morph_scratch_shm = shm;
    morph_scratch_pixels = pixels;
    gfx_gpu_surface(morph_scratch, pixels * 8u, (uint32_t)shm);
    return true;
}

typedef struct
{
    rect_t shape, area, part;
    int radius, small_w, small_h;
    unsigned presence, content, tint_amount;
    uint32_t tint;
    bool blur, opaque;
} morph_frame_t;

static uint8_t fade_byte(unsigned amount) /* 0..256 */
{
    return (uint8_t)(amount >= 256u ? 255u : amount * 255u / 256u);
}

static bool morph_on_gpu(const morph_frame_t *m, const window_t *window)
{
    if (!morph_scratch_ready())
        return false;
    int w = m->area.w, h = m->area.h;
    rect_t local = {m->part.x - m->area.x, m->part.y - m->area.y, m->part.w, m->part.h};
    uint32_t *one = morph_scratch, *two = morph_scratch + morph_scratch_pixels;
    gpu_op_t ops[3];
    int n = 0;
    if (m->opaque)
        ops[n++] = (gpu_op_t){.mode = GPU_COPY, .solid = 1, .color = m->tint, .w = w, .h = h};
    else if (m->blur)
    {
        ops[n] = (gpu_op_t){.mode = GPU_COPY, .linear = 1, .w = 2 * m->small_w, .h = 2 * m->small_h, .sw = m->small_w,
                            .sh = m->small_h};
        if (!gfx_gpu_source(blur_small, m->small_w, m->small_h, m->small_w, &ops[n++].source))
            return false;
    }
    else
    {
        ops[n] = (gpu_op_t){.mode = GPU_COPY, .w = w, .h = h, .sx = m->area.x, .sy = m->area.y, .sw = w, .sh = h};
        if (!gfx_gpu_source(back, screen_w, screen_h, screen_w, &ops[n++].source))
            return false;
    }
    if (!m->opaque && m->tint_amount)
        ops[n++] = (gpu_op_t){.mode = GPU_FADE, .solid = 1, .color = m->tint, .alpha = fade_byte(m->tint_amount), .w = w, .h = h};
    for (int i = 0; i < n; ++i)
        ops[i].cx = local.x, ops[i].cy = local.y, ops[i].cw = local.w, ops[i].ch = local.h;
    if (!gfx_gpu_draw(one, w, h, w, ops, n))
        return false;
    if (m->content && window && window->pixels)
    {
        /* the content over a copy, then that copy faded in */
        int cx = window->content.x - m->area.x, cy = window->content.y - m->area.y;
        ops[0] = (gpu_op_t){.mode = GPU_COPY, .w = w, .h = h, .sw = w, .sh = h};
        ops[1] = (gpu_op_t){.mode = GPU_OVER_CLEAR, .x = cx, .y = cy, .w = window->surface_width,
                            .h = window->surface_height, .sw = window->surface_width, .sh = window->surface_height};
        ops[2] = (gpu_op_t){.mode = GPU_FADE, .alpha = fade_byte(m->content), .w = w, .h = h, .sw = w, .sh = h};
        for (int i = 0; i < 3; ++i)
            ops[i].cx = local.x, ops[i].cy = local.y, ops[i].cw = local.w, ops[i].ch = local.h;
        if (!gfx_gpu_source(one, w, h, w, &ops[0].source) ||
            !gfx_gpu_source(window->pixels, window->surface_width, window->surface_height, window->surface_width,
                            &ops[1].source) ||
            !gfx_gpu_source(two, w, h, w, &ops[2].source) || !gfx_gpu_draw(two, w, h, w, ops, 2) ||
            !gfx_gpu_draw(one, w, h, w, &ops[2], 1))
            return false;
    }
    /* into back: the inside without the four corners, as up to three bands */
    const rect_t *s = &m->shape;
    int r = m->radius;
    rect_t bands[3] = {{s->x + r, s->y, s->w - 2 * r, r}, {s->x, s->y + r, s->w, s->h - 2 * r},
                       {s->x + r, s->y + s->h - r, s->w - 2 * r, r}};
    n = 0;
    for (int i = 0; i < 3; ++i)
    {
        rect_t band = rect_intersection(&bands[i], &m->part);
        if (band.w <= 0 || band.h <= 0)
            continue;
        ops[n] = (gpu_op_t){.mode = m->presence >= 256u ? GPU_COPY : GPU_FADE, .alpha = fade_byte(m->presence),
                            .x = band.x, .y = band.y, .w = band.w, .h = band.h, .sx = band.x - m->area.x,
                            .sy = band.y - m->area.y, .sw = band.w, .sh = band.h, .cx = band.x, .cy = band.y,
                            .cw = band.w, .ch = band.h};
        if (!gfx_gpu_source(one, w, h, w, &ops[n].source))
            return false;
        ++n;
    }
    if (n && !gfx_gpu_draw(back, screen_w, screen_h, screen_w, ops, n))
        return false;
    /* the corners: soft edges over what is below */
    for (int y = m->part.y; r && y < m->part.y + m->part.h; ++y)
    {
        if (y >= s->y + r && y < s->y + s->h - r)
            continue;
        uint32_t *out = back + y * screen_w;
        const uint32_t *color = one + (y - m->area.y) * w - m->area.x;
        for (int x = m->part.x; x < m->part.x + m->part.w; ++x)
        {
            if (x >= s->x + r && x < s->x + s->w - r)
            {
                x = s->x + s->w - r - 1;
                continue;
            }
            unsigned cover = gfx_soft_cover(x, y, s->x, s->y, s->w, s->h, r);
            cover = min(cover, 256u) * m->presence / 256u;
            if (cover)
                out[x] = cover >= 256u ? color[x] : mix_color(out[x], color[x], cover);
        }
    }
    return true;
}

static void morph_on_processor(rect_t shape, rect_t area, rect_t part, int radius, unsigned presence, unsigned content,
                               const window_t *window, bool blur, int small_w, int small_h, uint32_t tint,
                               unsigned tint_amount);

static void draw_morph(const transition_t *fx, const window_t *window, const rect_t *clip, uint32_t now)
{
    uint32_t passed = now - fx->start;
    unsigned amount = fx->curve == TWEEN_EASE_IN ? motion_ease_in(passed, fx->length) : motion_ease(passed, fx->length);
    rect_t shape = motion_rect(fx->from, fx->to, amount);
    if (shape.w <= 0 || shape.h <= 0)
        return;
    int radius = fx->radius_from + (fx->radius_to - fx->radius_from) * (int)amount / 256;
    radius = max(0, min(radius, min(shape.w, shape.h) / 2));
    unsigned presence = fx->alpha_from + (unsigned)(((int)fx->alpha_to - (int)fx->alpha_from) * (int)amount / 256);
    unsigned content = !window || !window->pixels ? 0u : amount <= 80u ? 0u : (amount - 80u) * 256u / 176u;
    /* the shadow grows with the shape (and goes with it when it closes) */
    unsigned shadow = window ? 70u * amount / 256u : 70u * (256u - amount) / 256u;
    if (shadow)
        gfx_soft_shadow_behind(shape.x, shape.y + 3, shape.w, shape.h, radius, ROUND_SHADOW, shadow);
    rect_t whole = screen();
    rect_t area = rect_intersection(&shape, &whole);
    rect_t part = rect_intersection(&area, clip);
    if (part.w <= 0 || part.h <= 0)
        return;
    const ui_glass_t *look = ui_glass();
    bool blur = !look->opaque && blur_ready();
    int small_w = (area.w + 1) / 2, small_h = blur ? min((area.h + 1) / 2, blur_height - 1) : 0;
    blur = blur && small_w > 0 && small_h > 0 && small_w <= MORPH_ROW;
    int blur_radius = look->blur ? look->blur_radius : 0;
    /* each dirty rectangle of a frame over the morph (the pointer, the clock) blurs it once */
    if (blur && !(morph_blurred.frame == flush_serial && morph_blurred.area.x == area.x &&
                  morph_blurred.area.y == area.y && morph_blurred.area.w == area.w && morph_blurred.area.h == area.h &&
                  morph_blurred.radius == blur_radius && morph_blurred.small_h == small_h))
    {
        halve_below(area, small_w, small_h);
        blur_below(small_w, small_h, blur_radius);
        morph_blurred.frame = flush_serial;
        morph_blurred.area = area;
        morph_blurred.radius = blur_radius;
        morph_blurred.small_h = small_h;
    }
    uint32_t tint = theme->bar;
    unsigned tint_amount = MORPH_TINT * (256u - content) / 256u;
    bool gpu = (!content || (gfx_gpu_caps() & GPU_HAS_CLEAR)) && gfx_gpu_choose(&choose_morph);
    uint64_t begin = gfx_cycles();
    if (gpu)
    {
        morph_frame_t m = {.shape = shape, .area = area, .part = part, .radius = radius, .small_w = small_w,
                           .small_h = small_h, .presence = presence, .content = content, .tint_amount = tint_amount,
                           .tint = tint, .blur = blur, .opaque = look->opaque};
        gpu = morph_on_gpu(&m, window);
    }
    if (!gpu)
        morph_on_processor(shape, area, part, radius, presence, content, window, blur, small_w, small_h, tint,
                           tint_amount);
    gfx_gpu_measured(&choose_morph, gpu, gfx_cycles() - begin, (uint64_t)part.w * (uint64_t)part.h);
}

/* The same on the processor, pixel by pixel */
static void morph_on_processor(rect_t shape, rect_t area, rect_t part, int radius, unsigned presence, unsigned content,
                               const window_t *window, bool blur, int small_w, int small_h, uint32_t tint,
                               unsigned tint_amount)
{
    const ui_glass_t *look = ui_glass();
    /* the columns of the blur this part needs */
    int first = 0, last = -1;
    if (blur)
    {
        first = max(0, min(((part.x - area.x) * 128 - 64), (small_w - 1) * 256)) >> 8;
        last = min(small_w - 1, (max(0, min(((part.x + part.w - 1 - area.x) * 128 - 64), (small_w - 1) * 256)) >> 8) + 1);
    }
    for (int y = part.y; y < part.y + part.h; ++y)
    {
        uint32_t *out = back + y * screen_w;
        bool corner_row = y < shape.y + radius || y >= shape.y + shape.h - radius;
        if (blur && !look->opaque)
        {
            /* the blur mixed down to this row and toward the tint once, then stretched along it */
            int v = max(0, min(((y - area.y) * 128 - 64), (small_h - 1) * 256));
            int v0 = v >> 8, v1 = min(v0 + 1, small_h - 1);
            const uint32_t *top = blur_small + v0 * small_w, *bottom = blur_small + v1 * small_w;
            for (int i = first; i <= last; ++i)
                morph_row[i] = mix_color(mix_color(top[i], bottom[i], (unsigned)v & 255u), tint, tint_amount);
        }
        int sy = window ? y - window->content.y : -1;
        const uint32_t *row = window && content && sy >= 0 && sy < window->surface_height
                                  ? window->pixels + sy * window->surface_width
                                  : 0;
        for (int x = part.x; x < part.x + part.w; ++x)
        {
            unsigned cover = 256;
            if (corner_row && (x < shape.x + radius || x >= shape.x + shape.w - radius))
                cover = gfx_soft_cover(x, y, shape.x, shape.y, shape.w, shape.h, radius);
            cover = min(cover, 256u) * presence / 256u;
            if (!cover)
                continue;
            uint32_t color;
            if (look->opaque)
                color = tint;
            else if (blur)
            {
                int u = max(0, min(((x - area.x) * 128 - 64), (small_w - 1) * 256));
                int u0 = u >> 8, u1 = min(u0 + 1, small_w - 1);
                color = mix_color(morph_row[u0], morph_row[u1], (unsigned)u & 255u);
            }
            else
                color = mix_color(out[x], tint, tint_amount);
            int sx = row ? x - window->content.x : -1;
            if (row && sx >= 0 && sx < window->surface_width)
            {
                uint32_t pixel = row[sx];
                unsigned solid = 255u - (pixel >> 24);
                if (solid)
                    color = mix_color(color, pixel & 0xFFFFFFu, (solid + (solid >> 7)) * content / 256u);
            }
            out[x] = cover >= 256u ? color : mix_color(out[x], color, cover);
        }
    }
}

static void draw_fx(const window_t *window, const rect_t *clip, uint32_t now)
{
    if (window->fx.kind == FX_MORPH)
    {
        draw_morph(&window->fx, window, clip, now);
        return;
    }
    unsigned alpha;
    rect_t place = fx_frame(&window->fx, now, &alpha);
    if (window->fx.kind == FX_REVEAL)
    {
        /* out of the bar: only what is inside its own frame shows */
        rect_t visible = rect_intersection(clip, &window->frame);
        if (visible.w <= 0 || visible.h <= 0)
            return;
        gfx_set_clip(&visible);
        if (window->flags & WINDOW_GLASS)
            draw_glass(window, place, &visible);
        else
        {
            int width = min(window->surface_width, window->frame.w), height = min(window->surface_height, window->frame.h);
            draw_scaled(window->pixels, width, height, window->surface_width, place, 256,
                        max(window_radius(window), corner_radius(window)), &visible);
        }
        gfx_set_clip(clip);
        return;
    }
    if (window->fx.kind == FX_SLIDE)
    {
        draw_glass(window, place, clip);
        return;
    }
    /* the content stands for the whole window while it moves; a popup's surface may be larger
       than the popup, so only what shows of it is scaled */
    int width = window->surface_width, height = window->surface_height;
    if (window->role == WINDOW_POPUP)
    {
        width = min(width, window->frame.w);
        height = min(height, window->frame.h);
    }
    draw_scaled(window->pixels, width, height, window->surface_width, place, alpha,
                max(window_radius(window), corner_radius(window)), clip);
}

static void draw_area(const rect_t *clip)
{
    if (boot.on && boot.alpha >= 255)
    {
        draw_boot(clip);
        return;
    }
    gfx_set_clip(clip);
    if (saver.on && !capturing)
    {
        screensaver_draw(clip);
        return;
    }
    if (lock.on)
    {
        lock_draw(clip);
        if (!capturing)
            draw_cursor();
        return;
    }
    /* What lies under a window whose solid content covers all of the area is not drawn: a
       program that refreshes often, like a playing video, costs only its own pixels */
    int first = 0;
    for (int i = order_count - 1; i >= 0 && !first; --i)
    {
        const window_t *window = &windows[order[i]];
        if (window->minimized || window->shaded || window->role != WINDOW_NORMAL || (window->flags & WINDOW_GLASS) ||
            window->fx.kind || !shown_yet(window))
            continue;
        int round = max(window_radius(window), corner_radius(window));
        rect_t solid = {window->content.x, window->content.y + round, window->content.w,
                        window->content.h - 2 * round};
        if (clip->x >= solid.x && clip->y >= solid.y && clip->x + clip->w <= solid.x + solid.w &&
            clip->y + clip->h <= solid.y + solid.h)
            first = i;
    }
    if (!first)
        gfx_fill(clip->x, clip->y, clip->w, clip->h, theme->desktop_bottom);
    uint32_t now = app_api->milliseconds();
    bool hidden = panels_hidden();
    for (int i = first; i < order_count; ++i)
    {
        const window_t *window = &windows[order[i]];
        if (!shown_yet(window) || (hidden && window->role == WINDOW_PANEL))
            continue;
        if (window->fx.kind)
            draw_fx(window, clip, now);
        else if (!window->minimized)
            draw_window(window, clip);
    }
    for (int i = 0; i < SHRINK_LIMIT; ++i)
        if (shrinks[i].kind)
            draw_morph(&shrinks[i], 0, clip, now);
    for (int i = 0; i < GHOST_LIMIT; ++i)
        if (ghosts[i].used)
        {
            unsigned alpha;
            rect_t place = fx_frame(&ghosts[i].fx, now, &alpha);
            draw_scaled(ghosts[i].pixels, ghosts[i].width, ghosts[i].height, ghosts[i].width, place, alpha,
                        WINDOW_RADIUS, clip);
        }
    if (snap_shown && overlaps(&snap_rect, clip))
    {
        gfx_blend(snap_rect.x, snap_rect.y, snap_rect.w, snap_rect.h, theme->accent, 70);
        gfx_frame(snap_rect.x, snap_rect.y, snap_rect.w, snap_rect.h, theme->accent);
        gfx_frame(snap_rect.x + 1, snap_rect.y + 1, snap_rect.w - 2, snap_rect.h - 2, theme->accent);
    }
    if (window_menu.open)
    {
        rect_t area = menu_outer();
        if (overlaps(&area, clip))
            draw_window_menu();
    }
    if (switching)
    {
        rect_t area = switch_outer();
        if (overlaps(&area, clip))
            draw_switcher();
    }
    if (desk_shown_until)
    {
        rect_t area = desk_area();
        area = (rect_t){area.x - 12, area.y - 8, area.w + 24, area.h + 24};
        if (overlaps(&area, clip))
            draw_desk();
    }
    if (mode == MODE_DRAG)
    {
        rect_t area = drag_area();
        if (overlaps(&area, clip))
            draw_drag();
    }
    if (tip.shown && overlaps(&tip.area, clip))
        draw_tip();
    if (capturing)
        return;
    if (toast.shown && overlaps(&toast.area, clip))
        draw_toast();
    if (gui_settings.show_fps && overlaps(&fps.area, clip))
        draw_fps();
    if (boot.on)
        draw_boot(clip);
    draw_cursor();
}
