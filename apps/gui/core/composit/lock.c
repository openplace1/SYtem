/* The compositor: the lock screen and screen savers. Part of composit.c's translation unit:
   composit.c includes this file where it stands, so its types, state and the helpers above that
   point are in scope. */

/* Lock screen */

static uint32_t lock_mix(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8)
    {
        uint32_t x = a >> shift & 255u, y = b >> shift & 255u;
        out |= ((x * (255u - t) + y * t + 127u) / 255u) << shift;
    }
    return out;
}

/* A box blur of the small picture, three times, so that it looks soft drawn large */
static void lock_blur(void)
{
    static uint32_t line[LOCK_SMALL_W > LOCK_SMALL_H ? LOCK_SMALL_W : LOCK_SMALL_H];
    int width = lock.small_w, height = lock.small_h;
    uint32_t *pixels = lock.small;
    for (int pass = 0; pass < 3; ++pass)
        for (int across = 0; across < 2; ++across)
        {
            int lines = across ? width : height, length = across ? height : width;
            for (int l = 0; l < lines; ++l)
            {
                for (int i = 0; i < length; ++i)
                    line[i] = across ? pixels[i * width + l] : pixels[l * width + i];
                for (int i = 0; i < length; ++i)
                {
                    unsigned r = 0, g = 0, b = 0;
                    for (int k = -2; k <= 2; ++k)
                    {
                        uint32_t c = line[i + k < 0 ? 0 : i + k >= length ? length - 1 : i + k];
                        r += c >> 16 & 255u, g += c >> 8 & 255u, b += c & 255u;
                    }
                    uint32_t c = (r / 5) << 16 | (g / 5) << 8 | b / 5;
                    if (across)
                        pixels[i * width + l] = c;
                    else
                        pixels[l * width + i] = c;
                }
            }
        }
}

/* The wallpaper small, blurred and dimmed: the picture, or its gradient or color */
static void lock_background(void)
{
    lock.small_w = min(max(screen_w / 8, 2), LOCK_SMALL_W);
    lock.small_h = min(max(screen_h / 8, 2), LOCK_SMALL_H);
    int sw = lock.small_w, sh = lock.small_h;
    gui_image_t picture;
    if (gui_settings.wallpaper == WALLPAPER_IMAGE && !image_load(gui_settings.image, &picture))
    {
        /* the middle of the picture with the screen's shape */
        rect_t part = {0, 0, picture.width, picture.height};
        if (picture.width * sh > picture.height * sw)
        {
            part.w = picture.height * sw / sh;
            part.x = (picture.width - part.w) / 2;
        }
        else
        {
            part.h = picture.width * sh / sw;
            part.y = (picture.height - part.h) / 2;
        }
        image_scale_part(&picture, &part, lock.small, sw, sh, sw);
        image_free(&picture);
    }
    else
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x)
                lock.small[y * sw + x] = lock_mix(wallpaper_top(), wallpaper_bottom(), (unsigned)(y * 255 / sh));
    lock_blur();
    for (int i = 0; i < sw * sh; ++i)
        lock.small[i] = lock_mix(lock.small[i] & 0xFFFFFFu, 0x05070Au, 92);
}

static rect_t lock_avatar_area(void)
{
    rect_t first = primary(); /* the lock's card is on the first screen */
    return (rect_t){first.x + (first.w - LOCK_AVATAR) / 2, first.y + first.h * 40 / 100 - LOCK_AVATAR / 2,
                    LOCK_AVATAR, LOCK_AVATAR};
}

static rect_t lock_field_area(void)
{
    rect_t avatar = lock_avatar_area();
    return (rect_t){primary().x + (primary().w - LOCK_FIELD_W) / 2, avatar.y + LOCK_AVATAR + 52, LOCK_FIELD_W, LOCK_FIELD_H};
}

static int lock_shake(void)
{
    if (!lock.shake_at)
        return 0;
    uint32_t spent = app_api->milliseconds() - lock.shake_at;
    static const int swing[] = {0, 10, 14, 8, -8, -13, -9, 6, 10, 5, -5, -7, -3, 3, 4, 1, -1, 0};
    return spent >= LOCK_SHAKE_MS ? 0 : swing[spent * 17 / LOCK_SHAKE_MS];
}

static void lock_center(int y, const char *text, int scale, uint32_t color)
{
    int width = gfx_text_width(text) * scale;
    int x = primary().x + (primary().w - width) / 2;
    if (scale > 1)
        gfx_text_scaled(x, y, text, scale, color);
    else
        gfx_text(x, y, text, color);
}

static void lock_draw(const rect_t *clip)
{
    /* the small picture drawn large with bilinear steps */
    int sw = lock.small_w, sh = lock.small_h;
    for (int y = clip->y; y < clip->y + clip->h; ++y)
    {
        int fy = y * (sh - 1) * 256 / max(screen_h - 1, 1);
        int y0 = fy >> 8, y1 = min(y0 + 1, sh - 1);
        unsigned ty = (unsigned)(fy & 255);
        uint32_t *out = back + y * screen_w;
        for (int x = clip->x; x < clip->x + clip->w; ++x)
        {
            int fx = x * (sw - 1) * 256 / max(screen_w - 1, 1);
            int x0 = fx >> 8, x1 = min(x0 + 1, sw - 1);
            unsigned tx = (unsigned)(fx & 255);
            uint32_t top = lock_mix(lock.small[y0 * sw + x0], lock.small[y0 * sw + x1], tx);
            uint32_t bottom = lock_mix(lock.small[y1 * sw + x0], lock.small[y1 * sw + x1], tx);
            out[x] = lock_mix(top, bottom, ty);
        }
    }
    char time_text[16], suffix[4], date_text[32];
    if (gui_clock_texts(time_text, suffix, date_text))
    {
        int clock_y = primary().y + primary().h * 12 / 100;
        lock_center(clock_y, time_text, 5, 0xFFFFFFu);
        lock_center(clock_y + FONT_HEIGHT * 5 + 6, date_text, 1, 0xDCE3EAu);
    }
    rect_t avatar = lock_avatar_area();
    rect_t field = lock_field_area();
    if (!lock.asks)
    {
        lock_center(field.y + 9, tr("Click or press a key to unlock"), 1, 0xDCE3EAu);
        return;
    }
    /* the round picture with the first letter, as on the login screen */
    static const uint32_t colors[] = {0x2F81F7u, 0x8957E5u, 0x3FB950u, 0xD29922u, 0xDB61A2u, 0x1F9ED1u};
    uint32_t color = colors[(uint8_t)lock.account.name[0] % 6];
    gfx_soft_shadow(avatar.x, avatar.y + 3, LOCK_AVATAR, LOCK_AVATAR, LOCK_AVATAR / 2, 10, 70);
    gfx_soft_round(avatar.x, avatar.y, LOCK_AVATAR, LOCK_AVATAR, LOCK_AVATAR / 2, lock_mix(color, 0xFFFFFFu, 24), 255);
    gfx_soft_round(avatar.x + 2, avatar.y + 2, LOCK_AVATAR - 4, LOCK_AVATAR - 4, LOCK_AVATAR / 2 - 2, color, 255);
    char letter[2] = {lock.account.name[0] >= 'a' && lock.account.name[0] <= 'z' ? (char)(lock.account.name[0] - 32)
                                                                                 : lock.account.name[0],
                      '\0'};
    gfx_text_scaled(avatar.x + (LOCK_AVATAR - gfx_text_width(letter) * 3) / 2,
                    avatar.y + (LOCK_AVATAR - FONT_HEIGHT * 3) / 2, letter, 3, 0xFFFFFFu);
    lock_center(avatar.y + LOCK_AVATAR + 14, lock.account.name, 1, 0xFFFFFFu);
    field.x += lock_shake();
    gfx_soft_round(field.x, field.y, field.w, field.h, field.h / 2, 0xFFFFFFu, 34);
    gfx_soft_edge(field.x, field.y, field.w, field.h, field.h / 2, lock.wrong ? 0xF85149u : 0xFFFFFFu,
                  lock.wrong ? 200 : 60);
    if (lock.checking)
        gfx_text(field.x + 16, field.y + 9, tr("Checking..."), 0xDCE3EAu);
    else if (!lock.length)
        gfx_text(field.x + 16, field.y + 9, tr("Password"), 0xA8B3BEu);
    else
        for (unsigned i = 0; i < lock.length && 16 + (int)i * 12 < field.w - 24; ++i)
            gfx_soft_round(field.x + 16 + (int)i * 12, field.y + field.h / 2 - 4, 8, 8, 4, 0xFFFFFFu, 255);
    if (lock.wrong)
        lock_center(field.y + field.h + 12, tr("Wrong password. Try again."), 1, 0xFFB4ABu);
    else
        lock_center(field.y + field.h + 12, tr("Type the password and press Enter"), 1, 0xA8B3BEu);
}

static void lock_forget(void)
{
    for (unsigned i = 0; i < sizeof(lock.password); ++i)
        ((volatile char *)lock.password)[i] = 0;
    lock.length = 0;
}

static void lock_begin(void)
{
    if (lock.on || boot.on)
        return;
    hide_tip();
    if (window_menu.open)
        close_window_menu();
    if (switching)
        cancel_switch();
    if (keys_mode)
        end_keys(false);
    lock.asks = app_api->account(ACCOUNT_SESSION, leader_pid(), (uint32_t)(uintptr_t)&lock.account, 0) == 1;
    system_sound(GUI_SOUND_LOCK);
    lock_forget();
    lock.wrong = lock.checking = false;
    lock.shake_at = 0;
    lock_background();
    (void)gui_clock_texts(lock.clock, (char[4]){0}, (char[32]){0});
    lock.on = true;
    cursor = CURSOR_ARROW;
    pointer_hidden = false;
    damage(screen());
}

static void lock_end(void)
{
    lock_forget();
    lock.on = false;
    system_sound(GUI_SOUND_UNLOCK);
    idle_since = app_api->milliseconds();
    damage(screen());
}

static void lock_refresh_field(void)
{
    rect_t field = lock_field_area();
    damage((rect_t){0, field.y - 4, screen_w, field.h + FONT_HEIGHT + 24});
}

/* The kernel checks the password; that takes a moment, so "Checking..." shows first */
static void lock_check(void)
{
    if (!lock.length || lock.checking)
        return;
    lock.checking = true;
    lock.wrong = false;
    lock_refresh_field();
    flush();
    int32_t result = app_api->account(ACCOUNT_UNLOCK, leader_pid(), (uint32_t)(uintptr_t)lock.password, 0);
    lock_forget();
    lock.checking = false;
    if (result == ACCOUNT_OK)
    {
        lock_end();
        return;
    }
    lock.wrong = true;
    lock.shake_at = app_api->milliseconds();
    lock_refresh_field();
}

static void lock_input(const input_event_t *event)
{
    if (event->type == INPUT_MOUSE)
    {
        uint8_t previous = buttons;
        buttons = event_buttons(event);
        int x = min((int)event->x, screen_w - 1), y = min((int)event->y, screen_h - 1);
        if (x != pointer_x || y != pointer_y)
        {
            damage(cursor_area());
            pointer_x = x;
            pointer_y = y;
            damage(cursor_area());
        }
        if ((buttons & ~previous & MOUSE_LEFT) && !lock.asks)
            lock_end();
        return;
    }
    if (event->type != INPUT_KEY || event->key == KEY_ALT_UP)
        return;
    uint8_t key = event->key, mods = event->buttons;
    if (!lock.asks)
    {
        lock_end();
        return;
    }
    if (key == '\n' || key == '\r')
        lock_check();
    else if (key == '\b')
    {
        if (lock.length)
            lock.password[--lock.length] = '\0';
    }
    else if (key == 27)
    {
        lock_forget();
        lock.wrong = false;
    }
    else if (key >= 32 && key < 127 && !(mods & (KEY_MOD_CTRL | KEY_MOD_WIN)) &&
             lock.length + 1 < sizeof(lock.password))
    {
        lock.password[lock.length++] = (char)key;
        lock.password[lock.length] = '\0';
        lock.wrong = false;
    }
    else
        return;
    lock_refresh_field();
}

/* The shake of a wrong password and the clock of the lock screen */
static void lock_tick(uint32_t now)
{
    if (!lock.on)
        return;
    if (lock.shake_at)
    {
        if (now - lock.shake_at >= LOCK_SHAKE_MS)
            lock.shake_at = 0;
        lock_refresh_field();
    }
    char time_text[16], suffix[4], date_text[32];
    if (gui_clock_texts(time_text, suffix, date_text) && !text_same(time_text, lock.clock))
    {
        text_copy(lock.clock, time_text, sizeof(lock.clock));
        damage((rect_t){0, primary().y + primary().h * 12 / 100 - 4, screen_w, FONT_HEIGHT * 6 + 16});
    }
}

/* Screen saver */

static void start_saver(int kind)
{
    if (saver.on || kind == SAVER_NONE)
        return;
    hide_tip();
    if (window_menu.open)
        close_window_menu();
    if (switching)
        cancel_switch();
    uint32_t now = app_api->milliseconds();
    saver.on = true;
    saver.started = now;
    saver.next_frame = now;
    screensaver_begin(kind, screen_w, screen_h, now ^ (uint32_t)pointer_x << 12 ^ (uint32_t)pointer_y);
    damage(screen());
}

static void stop_saver(void)
{
    saver.on = false;
    idle_since = app_api->milliseconds();
    damage(screen());
}

/* The event that wakes the screen goes no further; the pointer and buttons still follow it. */
static void saver_input(const input_event_t *event)
{
    if (event->type == INPUT_MOUSE)
    {
        buttons = event_buttons(event);
        pointer_x = min((int)event->x, screen_w - 1);
        pointer_y = min((int)event->y, screen_h - 1);
    }
    if (app_api->milliseconds() - saver.started >= SAVER_GRACE_MS)
        stop_saver();
}

static uint32_t saver_wait(void)
{
    uint32_t now = app_api->milliseconds();
    if (saver.on)
        return (int32_t)(saver.next_frame - now) <= 0 ? 0 : saver.next_frame - now;
    if (gui_settings.screensaver == SAVER_NONE)
        return MSG_WAIT;
    uint32_t rest = gui_settings.saver_minutes * 60000u;
    uint32_t passed = now - idle_since;
    return passed >= rest ? 1000u : rest - passed;
}

static void check_saver(void)
{
    uint32_t now = app_api->milliseconds();
    if (saver.on)
    {
        if ((int32_t)(now - saver.next_frame) < 0)
            return;
        rect_t changed;
        saver.next_frame = now + screensaver_step(&changed);
        if (changed.w > 0 && changed.h > 0)
        {
            rect_t whole = screen();
            changed = rect_intersection(&changed, &whole);
            damage(changed);
        }
        return;
    }
    if (gui_settings.screensaver != SAVER_NONE && mode == MODE_NONE && !buttons && !keys_mode &&
        now - idle_since >= gui_settings.saver_minutes * 60000u)
    {
        /* a playing video keeps the kernel's rest short (POWER_AWAKE): the saver waits for it */
        int32_t rest = app_api->version >= 17 ? app_api->power(POWER_IDLE, 0) : -1;
        if (rest >= 0 && (uint32_t)rest < now - idle_since)
        {
            idle_since = now - (uint32_t)rest;
            return;
        }
        if (gui_settings.saver_lock)
            lock_begin();
        start_saver(gui_settings.screensaver);
    }
}
