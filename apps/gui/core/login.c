#include "lib/region.h"
#include "accounts.h"
#include "gui.h"

/* /GUI/Core/Login.bin: the login screen, which /GUI/Desktop.bin starts when there are accounts.
   The whole screen shows the wallpaper blurred and dimmed, the time and the day at the top,
   and in the middle the chosen account: a round picture with its first letter, the name and a
   glass field for the password. More accounts stand in a row at the bottom. The name and the
   password go to the session leader (GUI_MSG_LOGIN), which logs in; a wrong password shakes
   the field. Restart and Shut down at the bottom right ask the leader too. */

#define AVATAR 92
#define SMALL_AVATAR 44
#define FIELD_W 240
#define FIELD_H 34
#define BUTTON 40
#define SHAKE_MS 420u
#define FADE_MS 260u
#define PASSWORD_LIMIT 63

static account_info_t accounts[ACCOUNT_LIMIT];
static unsigned account_count;
static unsigned chosen;
static char password[PASSWORD_LIMIT + 1];
static unsigned password_length;
/* What is typed while a password is being checked (that takes seconds): it becomes the next
   password when the answer is no, and Enter typed then sends it */
static char ahead[PASSWORD_LIMIT + 1];
static unsigned ahead_length;
static bool ahead_enter;
static bool waiting;      /* the leader checks the password */
static bool wrong;        /* the last one was wrong */
static uint32_t shake_at; /* when the field began to shake; 0: still */
static uint32_t fade_at;  /* logged in: the screen fades out */
static uint32_t leader;
static char clock_shown[16];
static int hover = -1; /* HOVER_* or an account index + HOVER_ACCOUNT */

enum
{
    HOVER_RESTART,
    HOVER_OFF,
    HOVER_GO,
    HOVER_ACCOUNT
};

/* The background: the wallpaper blurred, at the screen size */
static uint32_t *background;
static int32_t background_shm = -1;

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

/* A box blur of a small copy, three times, so that it looks soft when drawn large */
static void blur(uint32_t *pixels, int width, int height, int radius)
{
    static uint32_t line[2048];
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
                    r += line[at] >> 16 & 255u;
                    g += line[at] >> 8 & 255u;
                    b += line[at] & 255u;
                    ++n;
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
                    r += line[at] >> 16 & 255u;
                    g += line[at] >> 8 & 255u;
                    b += line[at] & 255u;
                    ++n;
                }
                pixels[y * width + x] = (r / n) << 16 | (g / n) << 8 | b / n;
            }
        }
    }
}

static void make_background(void)
{
    int width = gui_width(), height = gui_height();
    uintptr_t address = 0;
    background_shm = app_api->shm_create((uint32_t)(width * height) * 4u, 0, &address);
    if (background_shm < 0)
        return;
    background = (uint32_t *)address;
    int small_w = (width + 7) / 8, small_h = (height + 7) / 8;
    static uint32_t small[256 * 160];
    if (small_w > 256 || small_h > 160)
        small_w = 256, small_h = 160;
    gui_image_t picture;
    bool shown = gui_settings.wallpaper == WALLPAPER_IMAGE && !image_load(gui_settings.image, &picture);
    if (shown)
    {
        rect_t part = {0, 0, picture.width, picture.height};
        if (picture.width * small_h > picture.height * small_w)
        {
            part.w = picture.height * small_w / small_h;
            part.x = (picture.width - part.w) / 2;
        }
        else
        {
            part.h = picture.width * small_h / small_w;
            part.y = (picture.height - part.h) / 2;
        }
        image_scale_part(&picture, &part, small, small_w, small_h, small_w);
        image_free(&picture);
    }
    else
        for (int y = 0; y < small_h; ++y)
            for (int x = 0; x < small_w; ++x)
                small[y * small_w + x] = mix(wallpaper_top(), wallpaper_bottom(), (unsigned)(y * 255 / small_h));
    blur(small, small_w, small_h, 2);
    /* drawn large with bilinear steps, dimmed so that white text stands out */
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
            background[y * width + x] = mix(mix(top, bottom, ty), 0x05070Au, 92);
        }
    }
}

/* Places */

static rect_t avatar_area(void)
{
    return (rect_t){(gui_width() - AVATAR) / 2, gui_height() * 40 / 100 - AVATAR / 2, AVATAR, AVATAR};
}

static rect_t field_area(void)
{
    rect_t avatar = avatar_area();
    return (rect_t){(gui_width() - FIELD_W) / 2, avatar.y + AVATAR + 52, FIELD_W, FIELD_H};
}

static rect_t go_area(void)
{
    rect_t field = field_area();
    return (rect_t){field.x + field.w - FIELD_H + 4, field.y + 4, FIELD_H - 8, FIELD_H - 8};
}

static rect_t button_area(int which)
{
    return (rect_t){gui_width() - 24 - (2 - which) * (BUTTON + 12) + 12, gui_height() - 24 - BUTTON, BUTTON, BUTTON};
}

/* The other accounts in a row at the bottom left */
static rect_t small_area(unsigned index)
{
    return (rect_t){28 + (int)index * (SMALL_AVATAR + 40), gui_height() - 28 - SMALL_AVATAR - 18, SMALL_AVATAR + 24,
                    SMALL_AVATAR + 18};
}

/* Drawing */

static uint32_t avatar_color(unsigned index)
{
    static const uint32_t colors[] = {0x2F81F7u, 0x8957E5u, 0x3FB950u, 0xD29922u, 0xDB61A2u, 0x1F9ED1u};
    return colors[(accounts[index].name[0] + index) % 6];
}

static void draw_avatar(int x, int y, int size, unsigned index, bool lit)
{
    uint32_t color = avatar_color(index);
    gfx_soft_shadow(x, y + 3, size, size, size / 2, 10, 70);
    gfx_soft_round(x, y, size, size, size / 2, mix(color, 0xFFFFFFu, lit ? 60 : 24), 255);
    gfx_soft_round(x + 2, y + 2, size - 4, size - 4, size / 2 - 2, color, 255);
    char letter[2] = {(char)(accounts[index].name[0] >= 'a' && accounts[index].name[0] <= 'z'
                                 ? accounts[index].name[0] - 32
                                 : accounts[index].name[0]),
                      '\0'};
    int scale = size >= 80 ? 3 : 2;
    int width = gfx_text_width(letter) * scale;
    gfx_text_scaled(x + (size - width) / 2, y + (size - FONT_HEIGHT * scale) / 2, letter, scale, 0xFFFFFFu);
}

static void center_text(int y, const char *text, int scale, uint32_t color)
{
    int width = gfx_text_width(text) * scale;
    if (scale > 1)
        gfx_text_scaled((gui_width() - width) / 2, y, text, scale, color);
    else
        gfx_text((gui_width() - width) / 2, y, text, color);
}

/* A round glass button with a symbol of soft lines */
static void draw_power_button(int which)
{
    rect_t area = button_area(which);
    bool lit = hover == which;
    /* a lens over the wallpaper (README: Wygląd szkła) */
    if (!gfx_lens(area.x, area.y, area.w, area.h, area.w / 2, 0xFFFFFFu, lit ? 64u : 34u, 0))
        gfx_soft_round(area.x, area.y, area.w, area.h, area.w / 2, 0xFFFFFFu, lit ? 64 : 34);
    gfx_soft_edge(area.x, area.y, area.w, area.h, area.w / 2, 0xFFFFFFu, 50);
    int cx = area.x + area.w / 2, cy = area.y + area.h / 2;
    uint32_t color = 0xF0F3F6u;
    if (which == HOVER_OFF)
    {
        /* a circle open at the top with a line into it */
        for (int a = 0; a < 20; ++a)
        {
            static const int ring[21][2] = {{-5, -7}, {-7, -5}, {-8, -2}, {-8, 1}, {-7, 4}, {-5, 6}, {-2, 8},
                                            {1, 8},   {4, 7},   {6, 5},   {8, 2},  {8, -1}, {7, -4}, {5, -7},
                                            {5, -7},  {5, -7},  {5, -7},  {5, -7}, {5, -7}, {5, -7}, {5, -7}};
            if (a >= 13)
                break;
            gfx_soft_line((cx + ring[a][0]) * 16, (cy + ring[a][1]) * 16, (cx + ring[a + 1][0]) * 16,
                          (cy + ring[a + 1][1]) * 16, 26, color, 255);
        }
        gfx_soft_line(cx * 16, (cy - 10) * 16, cx * 16, (cy - 2) * 16, 26, color, 255);
    }
    else
    {
        /* an arrow going round */
        static const int ring[12][2] = {{6, -5}, {8, -1}, {7, 3}, {4, 7}, {0, 8}, {-4, 7},
                                        {-7, 4}, {-8, 0}, {-7, -4}, {-4, -7}, {0, -8}, {4, -7}};
        for (int a = 0; a + 1 < 12; ++a)
            gfx_soft_line((cx + ring[a][0]) * 16, (cy + ring[a][1]) * 16, (cx + ring[a + 1][0]) * 16,
                          (cy + ring[a + 1][1]) * 16, 26, color, 255);
        gfx_soft_line((cx + 4) * 16, (cy - 7) * 16, (cx + 1) * 16, (cy - 11) * 16, 26, color, 255);
        gfx_soft_line((cx + 4) * 16, (cy - 7) * 16, (cx + 0) * 16, (cy - 4) * 16, 26, color, 255);
    }
}

static int shake_offset(void)
{
    if (!shake_at)
        return 0;
    uint32_t spent = app_api->milliseconds() - shake_at;
    if (spent >= SHAKE_MS)
        return 0;
    /* a damped swing: four times left and right */
    static const int swing[] = {0, 10, 14, 8, -8, -13, -9, 6, 10, 5, -5, -7, -3, 3, 4, 1, -1, 0};
    return swing[spent * 17 / SHAKE_MS];
}

static void paint(void)
{
    int width = gui_width(), height = gui_height();
    if (background)
        gfx_blit(0, 0, background, width, height, width);
    else
        gfx_gradient(0, 0, width, height, wallpaper_top(), wallpaper_bottom());
    if (fade_at)
        return; /* logged in: only the wallpaper stays while the desktop comes */
    char time_text[16], suffix[4], date_text[32];
    if (gui_clock_texts(time_text, suffix, date_text))
    {
        center_text(height * 12 / 100, time_text, 5, 0xFFFFFFu);
        center_text(height * 12 / 100 + FONT_HEIGHT * 5 + 6, date_text, 1, 0xDCE3EAu);
        text_copy(clock_shown, time_text, sizeof(clock_shown));
    }
    if (!account_count)
        return;
    rect_t avatar = avatar_area();
    draw_avatar(avatar.x, avatar.y, AVATAR, chosen, false);
    int previous = gfx_font(GFX_FONT_BOLD);
    center_text(avatar.y + AVATAR + 14, accounts[chosen].name, 1, 0xFFFFFFu);
    gfx_font(previous);
    rect_t field = field_area();
    field.x += shake_offset();
    gfx_soft_round(field.x, field.y, field.w, field.h, field.h / 2, 0xFFFFFFu, 34);
    gfx_soft_edge(field.x, field.y, field.w, field.h, field.h / 2, 0xFFFFFFu, wrong ? 0 : 60);
    if (wrong)
        gfx_soft_edge(field.x, field.y, field.w, field.h, field.h / 2, 0xF85149u, 200);
    if (waiting)
        gfx_text(field.x + 16, field.y + 9, tr("Signing in..."), 0xDCE3EAu);
    else if (!password_length)
        gfx_text(field.x + 16, field.y + 9, tr("Password"), 0xA8B3BEu);
    else
        for (unsigned i = 0; i < password_length && 16 + (int)i * 12 < field.w - FIELD_H; ++i)
            gfx_soft_round(field.x + 16 + (int)i * 12, field.y + field.h / 2 - 4, 8, 8, 4, 0xFFFFFFu, 255);
    if (!waiting)
    {
        rect_t go = go_area();
        go.x += shake_offset();
        if (!gfx_lens(go.x, go.y, go.w, go.h, go.w / 2, hover == HOVER_GO ? 0xFFFFFFu : 0xDCE3EAu,
                      password_length ? 230u : 90u, 0))
            gfx_soft_round(go.x, go.y, go.w, go.h, go.w / 2, hover == HOVER_GO ? 0xFFFFFFu : 0xDCE3EAu,
                           password_length ? 230 : 90);
        int cx = go.x + go.w / 2, cy = go.y + go.h / 2;
        gfx_soft_line((cx - 5) * 16, cy * 16, (cx + 5) * 16, cy * 16, 24, 0x1B1F24u, 255);
        gfx_soft_line((cx + 1) * 16, (cy - 4) * 16, (cx + 5) * 16, cy * 16, 24, 0x1B1F24u, 255);
        gfx_soft_line((cx + 1) * 16, (cy + 4) * 16, (cx + 5) * 16, cy * 16, 24, 0x1B1F24u, 255);
    }
    if (wrong)
        center_text(field.y + field.h + 12, tr("Wrong password. Try again."), 1, 0xFFB4ABu);
    if (account_count > 1)
        for (unsigned i = 0; i < account_count; ++i)
        {
            rect_t area = small_area(i);
            bool lit = hover == HOVER_ACCOUNT + (int)i || i == chosen;
            draw_avatar(area.x + 12, area.y, SMALL_AVATAR, i, lit);
            int name_w = gfx_text_width(accounts[i].name);
            gfx_text(area.x + 12 + (SMALL_AVATAR - name_w) / 2, area.y + SMALL_AVATAR + 2, accounts[i].name,
                     i == chosen ? 0xFFFFFFu : 0xC9D1D9u);
        }
    draw_power_button(HOVER_RESTART);
    draw_power_button(HOVER_OFF);
}

/* Actions */

static void forget_password(void)
{
    for (unsigned i = 0; i < sizeof(password); ++i)
        ((volatile char *)password)[i] = 0;
    password_length = 0;
}

static void forget_ahead(void)
{
    for (unsigned i = 0; i < sizeof(ahead); ++i)
        ((volatile char *)ahead)[i] = 0;
    ahead_length = 0;
    ahead_enter = false;
}

static void submit(void)
{
    if (waiting || !account_count || !password_length)
        return;
    gui_login_t login = {.type = GUI_MSG_LOGIN};
    text_copy(login.name, accounts[chosen].name, sizeof(login.name));
    text_copy(login.password, password, sizeof(login.password));
    waiting = true;
    wrong = false;
    (void)app_api->msg_send(leader, &login, sizeof(login));
    for (unsigned i = 0; i < sizeof(login.password); ++i)
        ((volatile char *)login.password)[i] = 0;
    gui_refresh();
}

static void power(int what)
{
    gui_command_t request = {.type = GUI_MSG_POWER, .command = (uint32_t)what};
    (void)app_api->msg_send(leader, &request, sizeof(request));
}

static void choose(unsigned index)
{
    if (index >= account_count || index == chosen)
        return;
    chosen = index;
    forget_password();
    wrong = false;
    gui_refresh();
}

static void message(uint32_t sender, const void *data, uint32_t size)
{
    if (sender != leader || size < sizeof(gui_command_t) || *(const uint32_t *)data != GUI_MSG_LOGIN_RESULT)
        return;
    waiting = false;
    forget_password();
    if (((const gui_command_t *)data)->command == ACCOUNT_OK)
    {
        forget_ahead();
        fade_at = app_api->milliseconds();
        gui_set_tick(16);
    }
    else
    {
        wrong = true;
        shake_at = app_api->milliseconds();
        gui_set_tick(16);
        bool enter = ahead_enter;
        for (unsigned i = 0; i < ahead_length; ++i)
            password[i] = ahead[i];
        password_length = ahead_length;
        password[password_length] = '\0';
        forget_ahead();
        if (password_length)
            wrong = false;
        if (enter)
            submit();
    }
    gui_refresh();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (fade_at)
        return;
    if (waiting)
    {
        /* typed ahead while the last password is checked */
        if ((key == '\n' || key == '\r') && ahead_length)
            ahead_enter = true;
        else if (key == '\b' && ahead_length && !ahead_enter)
            ahead[--ahead_length] = '\0';
        else if (key == 27)
            forget_ahead();
        else if (key >= 32 && key < 127 && ahead_length < PASSWORD_LIMIT && !ahead_enter)
            ahead[ahead_length++] = (char)key;
        return;
    }
    if (key == '\n' || key == '\r')
        submit();
    else if (key == '\b')
    {
        if (password_length)
            password[--password_length] = '\0';
        gui_refresh();
    }
    else if (key == 27)
    {
        forget_password();
        wrong = false;
        gui_refresh();
    }
    else if (key == KEY_LEFT && chosen > 0)
        choose(chosen - 1);
    else if (key == KEY_RIGHT && chosen + 1 < account_count)
        choose(chosen + 1);
    else if (key >= 32 && key < 127 && password_length < PASSWORD_LIMIT)
    {
        password[password_length++] = (char)key;
        password[password_length] = '\0';
        wrong = false;
        gui_refresh();
    }
}

static int hit(int x, int y)
{
    for (int which = HOVER_RESTART; which <= HOVER_OFF; ++which)
    {
        rect_t area = button_area(which);
        if (rect_contains(&area, x, y))
            return which;
    }
    rect_t go = go_area();
    if (rect_contains(&go, x, y))
        return HOVER_GO;
    for (unsigned i = 0; account_count > 1 && i < account_count; ++i)
    {
        rect_t area = small_area(i);
        if (rect_contains(&area, x, y))
            return HOVER_ACCOUNT + (int)i;
    }
    return -1;
}

static void move(int x, int y)
{
    int now = hit(x, y);
    if (now != hover)
    {
        hover = now;
        gui_refresh();
    }
}

static void leave(void)
{
    move(-1, -1);
}

/* The buttons act when they are let go over the one they were pressed on */
static int pressed_hit = -1;

static void press(int x, int y, bool twice)
{
    (void)twice;
    pressed_hit = waiting || fade_at ? -1 : hit(x, y);
}

static void release(int x, int y)
{
    int which = hit(x, y);
    bool same = which == pressed_hit;
    pressed_hit = -1;
    if (!same || which < 0 || waiting || fade_at)
        return;
    if (which == HOVER_RESTART)
        power(GUI_POWER_RESTART);
    else if (which == HOVER_OFF)
        power(GUI_POWER_OFF);
    else if (which == HOVER_GO)
        submit();
    else if (which >= HOVER_ACCOUNT)
        choose((unsigned)(which - HOVER_ACCOUNT));
}

static void tick(uint32_t now)
{
    bool moving = false;
    if (shake_at)
    {
        if (now - shake_at >= SHAKE_MS)
            shake_at = 0;
        else
            moving = true;
        rect_t field = field_area();
        gui_refresh_area(0, field.y - 2, gui_width(), field.h + 4);
    }
    if (fade_at)
    {
        if (now - fade_at >= FADE_MS + 40)
        {
            gui_quit();
            return;
        }
        moving = true;
        gui_refresh();
    }
    char time_text[16], suffix[4], date_text[32];
    if (gui_clock_texts(time_text, suffix, date_text) && !text_same(time_text, clock_shown))
        gui_refresh();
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
    for (uint32_t i = 0; i < ACCOUNT_LIMIT && account_count < ACCOUNT_LIMIT; ++i)
        if (api->account(ACCOUNT_LIST, i, (uint32_t)(uintptr_t)&accounts[account_count], 0) == 1)
            ++account_count;
        else
            break;
    gui_spec_t spec = {.title = "Login",
                       .width = (int)info.width,
                       .height = (int)info.height,
                       .role = WINDOW_DESKTOP,
                       .x = 0,
                       .y = 0};
    if (!gui_open(&spec))
        return 1;
    make_background();
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .message = message,
                              .tick = tick,
                              .tick_ms = 1000});
    forget_password();
    return 0;
}
