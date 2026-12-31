/* The compositor: the frame counter, night light, the magnifier and putting frames on the screen.
   Part of composit.c's translation unit: composit.c includes this file where it stands, so its
   types, state and the helpers above that point are in scope. */

/* The frame counter (Setup: Show frame counter): frames drawn in the last second and how
   long the last frame took, in a capsule at the top right */
static rect_t fps_area(void)
{
    return (rect_t){primary().x + primary().w - 148, primary().y + 8, 140, 26};
}

static void draw_fps(void)
{
    rect_t a = fps.area;
    gfx_soft_round(a.x, a.y, a.w, a.h, a.h / 2, 0x101418u, 200);
    char text[48] = "";
    char *end = text_append_number(text, fps.fps);
    end = text_append(end, " fps  ");
    end = text_append_number(end, fps.frame_ms);
    (void)text_append(end, " ms");
    gfx_text(a.x + 12, a.y + (a.h - FONT_HEIGHT) / 2, text, 0xF0F4F8u);
}

static void fps_count(uint32_t started)
{
    uint32_t now = app_api->milliseconds();
    ++fps.frames;
    fps.frame_ms = now - started;
    if (now - fps.last_report >= 1000)
    {
        fps.fps = fps.frames * 1000u / (now - fps.last_report ? now - fps.last_report : 1);
        fps.frames = 0;
        fps.last_report = now;
        fps.area = fps_area();
        if (gui_settings.show_fps)
            damage(fps.area);
    }
}

static void glass_frame(uint32_t started);

/* The magnifier and the color filters (README: Ułatwienia dostępu). The frame is drawn in back
   as always and goes to the display through view. Magnified, the point under the pointer stays
   where it is and the picture grows around it, so the pointer and clicks keep their
   coordinates; screenshots keep the true picture. */
static int view_zoom = 100; /* percent; 100 is off */
static uint16_t zoom_setting = 100;
static uint8_t filter_setting;
static uint32_t *view;
static uint32_t view_shm;
static uint32_t view_pixels; /* what view was made for */

static bool view_on(void)
{
    return view_zoom > 100 || filter_setting != GUI_FILTER_NONE;
}

/* NIGHTLIGHT=ON: the warm filter from NIGHTFROM to NIGHTTO o'clock while no filter is chosen,
   the hour looked at every half minute */
#define NIGHT_CHECK_MS 30000u
static bool night_known, night_now;
static uint32_t night_checked;

static void check_night(void)
{
    if (!gui_settings.night_auto || gui_settings.color_filter != GUI_FILTER_NONE)
    {
        night_known = night_now = false;
        return;
    }
    uint32_t now = app_api->milliseconds();
    if (night_known && now - night_checked < NIGHT_CHECK_MS)
        return;
    night_known = true;
    night_checked = now;
    rtc_time_t time;
    unsigned from = gui_settings.night_from, to = gui_settings.night_to;
    night_now = region_now(&time) &&
                (from < to ? time.hour >= from && time.hour < to : from > to && (time.hour >= from || time.hour < to));
}

static uint8_t shown_filter(void)
{
    return night_now && gui_settings.color_filter == GUI_FILTER_NONE ? GUI_FILTER_WARM : gui_settings.color_filter;
}

static bool view_ready(void)
{
    uint32_t pixels = (uint32_t)(screen_w * screen_h);
    if (view && view_pixels == pixels)
        return true;
    if (view_shm)
    {
        gfx_gpu_forget(view);
        (void)app_api->shm_unmap(view_shm);
    }
    view = 0;
    view_shm = 0;
    view_pixels = 0;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(pixels * 4u, 0, &address);
    if (shm < 0)
        return false;
    view = (uint32_t *)address;
    view_shm = (uint32_t)shm;
    view_pixels = pixels;
    gfx_gpu_surface(view, pixels * 4u, view_shm); /* the GPU may draw it (README: Grafika na GPU) */
    return true;
}

static uint32_t view_color(uint32_t color)
{
    if (filter_setting == GUI_FILTER_INVERT)
        return ~color & 0xFFFFFFu;
    if (filter_setting == GUI_FILTER_GRAY)
    {
        uint32_t light = ((color >> 16 & 255u) * 77u + (color >> 8 & 255u) * 150u + (color & 255u) * 29u) >> 8;
        return light * 0x010101u;
    }
    if (filter_setting == GUI_FILTER_WARM)
        return (color & 0xFF0000u) | ((color >> 8 & 255u) * 232u & 0xFF00u) | (color & 255u) * 160u >> 8;
    return color;
}

/* part of 256 of b over a, two channels at a time */
static uint32_t view_mix(uint32_t a, uint32_t b, uint32_t part)
{
    uint32_t rb = ((a & 0xFF00FFu) * (256u - part) + (b & 0xFF00FFu) * part) >> 8 & 0xFF00FFu;
    uint32_t g = ((a & 0x00FF00u) * (256u - part) + (b & 0x00FF00u) * part) >> 8 & 0x00FF00u;
    return rb | g;
}

/* The filter as GPU rectangles: (sx, sy, sw, sh) of back stretched over (x, y, w, h) of view,
   inside clip; 0 when the GPU does not draw this filter (gray) */
#define FILTER_WARM_TINT 0xFFFFE79Fu /* green * 232 / 256 and blue * 160 / 256, as view_color */
static int view_gpu_ops(gpu_op_t ops[2], int sx, int sy, int sw, int sh, rect_t to, rect_t clip, bool linear)
{
    uint32_t caps = gfx_gpu_caps();
    gpu_op_t op = {.mode = GPU_COPY, .linear = linear, .x = to.x, .y = to.y, .w = to.w, .h = to.h, .sx = sx, .sy = sy,
                   .sw = sw, .sh = sh, .cx = clip.x, .cy = clip.y, .cw = clip.w, .ch = clip.h};
    if (!gfx_gpu_source(back, screen_w, screen_h, screen_w, &op.source))
        return 0;
    switch (filter_setting)
    {
    case GUI_FILTER_NONE:
        ops[0] = op;
        return 1;
    case GUI_FILTER_WARM:
        if (!(caps & GPU_HAS_TINT))
            return 0;
        op.mode = GPU_TINT;
        op.color = FILTER_WARM_TINT;
        ops[0] = op;
        return 1;
    case GUI_FILTER_INVERT:
        if (!(caps & GPU_HAS_INVERT))
            return 0;
        /* white, then times the inverse of the picture */
        ops[0] = (gpu_op_t){.mode = GPU_COPY, .solid = 1, .color = 0xFFFFFFFFu, .x = clip.x, .y = clip.y, .w = clip.w,
                            .h = clip.h, .cx = clip.x, .cy = clip.y, .cw = clip.w, .ch = clip.h};
        op.mode = GPU_INVERT;
        ops[1] = op;
        return 2;
    default:
        return 0;
    }
}

/* The whole screen magnified with the GPU: the source rectangle starts at the whole pixel
   before the processor's first sample and the target at the matching (negative) offset */
static bool view_magnify_gpu(uint32_t left, uint32_t top)
{
    int zoom = view_zoom;
    int lx = (int)(left >> 16), ly = (int)(top >> 16);
    int ox = (int)(((uint64_t)(left & 0xFFFFu) * (uint64_t)zoom / 100u + 32768u) >> 16);
    int oy = (int)(((uint64_t)(top & 0xFFFFu) * (uint64_t)zoom / 100u + 32768u) >> 16);
    int sw = min(screen_w - lx, (screen_w * 100 + zoom - 1) / zoom + 2);
    int sh = min(screen_h - ly, (screen_h * 100 + zoom - 1) / zoom + 2);
    if (sw <= 0 || sh <= 0)
        return false;
    rect_t to = {-ox, -oy, sw * zoom / 100, sh * zoom / 100};
    gpu_op_t ops[2];
    int n = view_gpu_ops(ops, lx, ly, sw, sh, to, screen(), gui_settings.zoom_smooth);
    return n && gfx_gpu_draw(view, screen_w, screen_h, screen_w, ops, n);
}

/* The whole screen, magnified around the pointer (16.16 fixed point) */
static void view_magnify(void)
{
    int w = screen_w, h = screen_h;
    uint32_t step = (100u << 16) / (uint32_t)view_zoom;
    int px = pointer_x < 0 ? 0 : pointer_x >= w ? w - 1 : pointer_x;
    int py = pointer_y < 0 ? 0 : pointer_y >= h ? h - 1 : pointer_y;
    uint32_t left = (uint32_t)px * (65536u - step), top = (uint32_t)py * (65536u - step);
    uint64_t begin = gfx_cycles();
    bool gpu = gfx_gpu_choose(&choose_magnify) && view_magnify_gpu(left, top);
    if (gpu)
    {
        gfx_gpu_measured(&choose_magnify, true, gfx_cycles() - begin, (uint64_t)w * (uint64_t)h);
        return;
    }
    bool smooth = gui_settings.zoom_smooth;
    for (int y = 0; y < h; ++y)
    {
        uint32_t sy = top + (uint32_t)y * step;
        int iy = (int)(sy >> 16) < h ? (int)(sy >> 16) : h - 1;
        uint32_t fy = sy >> 8 & 255u;
        const uint32_t *row = back + (uint32_t)iy * (uint32_t)w;
        const uint32_t *below = back + (uint32_t)(iy + 1 < h ? iy + 1 : iy) * (uint32_t)w;
        uint32_t *out = view + (uint32_t)y * (uint32_t)w;
        uint32_t sx = left;
        for (int x = 0; x < w; ++x, sx += step)
        {
            int ix = (int)(sx >> 16) < w ? (int)(sx >> 16) : w - 1;
            uint32_t color = row[ix];
            uint32_t fx = sx >> 8 & 255u;
            if (smooth && (fx | fy))
            {
                int next = ix + 1 < w ? ix + 1 : ix;
                color = view_mix(view_mix(row[ix], row[next], fx), view_mix(below[ix], below[next], fx), fy);
            }
            out[x] = view_color(color);
        }
    }
    gfx_gpu_measured(&choose_magnify, false, gfx_cycles() - begin, (uint64_t)w * (uint64_t)h);
}

/* A part of the screen through the color filter, not magnified */
static void view_copy(const rect_t *area)
{
    rect_t whole = screen();
    rect_t part = rect_intersection(area, &whole);
    if (part.w <= 0 || part.h <= 0)
        return;
    uint64_t begin = gfx_cycles();
    gpu_op_t ops[2];
    int n = gfx_gpu_choose(&choose_filter) ? view_gpu_ops(ops, part.x, part.y, part.w, part.h, part, part, false) : 0;
    bool gpu = n && gfx_gpu_draw(view, screen_w, screen_h, screen_w, ops, n);
    if (gpu)
    {
        gfx_gpu_measured(&choose_filter, true, gfx_cycles() - begin, (uint64_t)part.w * (uint64_t)part.h);
        return;
    }
    for (int y = part.y; y < part.y + part.h; ++y)
    {
        uint32_t at = (uint32_t)y * (uint32_t)screen_w + (uint32_t)part.x;
        for (int x = 0; x < part.w; ++x)
            view[at + (uint32_t)x] = view_color(back[at + (uint32_t)x]);
    }
    gfx_gpu_measured(&choose_filter, false, gfx_cycles() - begin, (uint64_t)part.w * (uint64_t)part.h);
}

static void zoom_to(int percent)
{
    if (percent == view_zoom)
        return;
    view_zoom = percent;
    damage(screen());
}

/* Win+= and Win+-: the next step of gui_zoom_steps */
static void zoom_step(int direction)
{
    int at = 0;
    for (int i = 0; i < GUI_ZOOM_STEPS; ++i)
        if (view_zoom >= gui_zoom_steps[i])
            at = i;
    at += direction;
    at = at < 0 ? 0 : at >= GUI_ZOOM_STEPS ? GUI_ZOOM_STEPS - 1 : at;
    zoom_to(gui_zoom_steps[at]);
}

/* Settings of the magnifier and the filter that changed: the shortcuts' zoom stays otherwise */
static void view_settings(void)
{
    if (gui_settings.zoom != zoom_setting)
    {
        zoom_setting = gui_settings.zoom;
        zoom_to(zoom_setting);
    }
    check_night();
    if (shown_filter() != filter_setting)
    {
        filter_setting = shown_filter();
        damage(screen());
    }
}

static void flush(void)
{
    if (panels_dirty)
        send_windows();
    /* after a move the glass is drawn whole again */
    bool cheap = glass_cheap();
    if (glass_stats.cheap && !cheap)
        for (int i = 0; i < WINDOW_LIMIT; ++i)
            if (windows[i].used && (windows[i].lens_count || (windows[i].flags & WINDOW_FULL)))
                damage_window(&windows[i]);
    glass_stats.cheap = cheap;
    if (!dirty_count)
        return;
    uint32_t started = app_api->milliseconds();
    glass_stats.drew = false;
    if (!++flush_serial)
        flush_serial = 1;
    gfx_bind(back, screen_w, screen_h);
    display_rect_t rects[DIRTY_LIMIT];
    for (unsigned i = 0; i < dirty_count; ++i)
    {
        draw_area(&dirty[i]);
        rects[i] = (display_rect_t){dirty[i].x, dirty[i].y, dirty[i].w, dirty[i].h};
    }
    if (view_on() && view_ready())
    {
        if (view_zoom > 100)
        {
            view_magnify(); /* anything new, even the pointer moving, moves the whole picture */
            rects[0] = (display_rect_t){0, 0, screen_w, screen_h};
            (void)app_api->display_present(view_shm, rects, 1);
        }
        else
        {
            for (unsigned i = 0; i < dirty_count; ++i)
                view_copy(&dirty[i]);
            (void)app_api->display_present(view_shm, rects, dirty_count);
        }
    }
    else
        (void)app_api->display_present(back_shm, rects, dirty_count);
    dirty_count = 0;
    slow_step("Debug: a picture was drawn and presented");
    glass_frame(started);
    fps_count(started);
}

/* The quality all programs draw glass at changed (GLASS=AUTO) */
static void glass_tell_level(void)
{
    uint32_t told[WINDOW_LIMIT];
    int count = 0;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        if (!windows[i].used)
            continue;
        bool known = false;
        for (int k = 0; k < count && !known; ++k)
            known = told[k] == windows[i].owner;
        if (known)
            continue;
        told[count++] = windows[i].owner;
        gui_command_t event = {.type = GUI_EVT_GLASS, .window = windows[i].id, .command = gui_glass_level};
        send(windows[i].owner, &event, sizeof(event));
    }
    damage(screen());
}

static void glass_write_stats(uint32_t now)
{
    static const char *const names[GLASS_FULL + 1] = {"simple", "medium", "full"};
    char text[512], *out = text;
    out = text_append(out, "frames=");
    out = text_append_number(out, glass_stats.frames);
    out = text_append(out, "\naverage_ms=");
    out = text_append_number(out, glass_stats.frames ? glass_stats.total_ms / glass_stats.frames : 0);
    out = text_append(out, ".");
    out = text_append_number(out, glass_stats.frames ? glass_stats.total_ms * 10 / glass_stats.frames % 10 : 0);
    out = text_append(out, "\nworst_ms=");
    out = text_append_number(out, glass_stats.worst_ms);
    out = text_append(out, "\nlevel=");
    out = text_append(out, names[glass_quality()]);
    out = text_append(out, "\nlowered=");
    out = text_append_number(out, glass_stats.lowered);
    out = text_append(out, "\nraised=");
    out = text_append_number(out, glass_stats.raised);
    for (int level = GLASS_SIMPLE; level <= GLASS_FULL; ++level)
    {
        out = text_append(out, "\nframes_");
        out = text_append(out, names[level]);
        out = text_append(out, "=");
        out = text_append_number(out, glass_stats.level_frames[level]);
        out = text_append(out, "\nms_");
        out = text_append(out, names[level]);
        out = text_append(out, "=");
        out = text_append_number(out, glass_stats.level_ms[level]);
    }
    out = text_append(out, "\nmaps=");
    out = text_append_number(out, glass_maps_made());
    out = text_append(out, "\n");
    (void)app_api->write_file(GLASS_STATS_FILE, (const uint8_t *)text, text_length(text));
    glass_stats.written_at = now;
}

static void glass_frame(uint32_t started)
{
    uint32_t now = app_api->milliseconds();
    if (!glass_stats.drew)
        return;
    uint32_t took = now - started;
    int level = glass_quality();
    ++glass_stats.frames;
    glass_stats.total_ms += took;
    glass_stats.worst_ms = took > glass_stats.worst_ms ? took : glass_stats.worst_ms;
    ++glass_stats.level_frames[level];
    glass_stats.level_ms[level] += took;
    glass_stats.smooth16 = (glass_stats.smooth16 * 7 + took * 16) / 8;
    if (gui_settings.glass_stats && now - glass_stats.written_at >= 2000)
        glass_write_stats(now);
    /* GLASS=AUTO: slow frames lower the quality soon, fast ones raise it again slowly */
    if (gui_settings.glass_quality != GUI_GLASS_AUTO || glass_cheap() || ui_glass()->opaque)
        return;
    int next = gui_glass_level;
    if (glass_stats.smooth16 > GLASS_SLOW_MS * 16 && next > GLASS_SIMPLE && now - glass_stats.changed_at > 1500)
        --next, ++glass_stats.lowered;
    else if (glass_stats.smooth16 * 5 / 2 < GLASS_SLOW_MS * 16 && next < GLASS_FULL && now - glass_stats.changed_at > 8000)
        ++next, ++glass_stats.raised;
    if (next == gui_glass_level)
        return;
    gui_glass_level = (uint8_t)next;
    glass_stats.changed_at = now;
    glass_stats.smooth16 = GLASS_SLOW_MS * 16 / 2;
    glass_tell_level();
}

/* Screenshots */

static unsigned shot_last;

/* The saver writing the last screenshot; pid is 0 when none is at work. */
static struct
{
    int32_t pid;
    int32_t shm;
    bool window;
    char path[64];
} saving;
