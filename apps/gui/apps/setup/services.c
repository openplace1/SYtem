/* Settings (setup.c): Start's programs, the network, switches, sounds, screens, power, the glass
   preview and sliders. Part of setup.c's translation unit: setup.c includes this file where it
   stands, so its types, state and the helpers above that point are in scope. */

/* The first word of a line is the program. */
static void starter_program(const char *line, char *program)
{
    unsigned i = 0;
    for (; line[i] && line[i] != ' ' && i + 1 < PATH_CAPACITY; ++i)
        program[i] = line[i];
    program[i] = '\0';
}

/* "Clock (/GUI/Apps/Clock.bin)" */
static void starter_label(unsigned index)
{
    char program[PATH_CAPACITY];
    char text[sizeof(starters[0]) + 32];
    app_info_t info;
    starter_program(starters[index], program);
    (void)gui_program_info(program, &info);
    text_append(text_append(text_append(text_append(text, info.name), " ("), starters[index]), ")");
    text_copy(starter_labels[index], text, sizeof(starter_labels[0]));
}

static void starters_load(void)
{
    static char data[STARTER_LIMIT * PATH_CAPACITY + 256];
    uint32_t size = 0;
    if (starters_loaded)
        return;
    starters_loaded = true;
    if (app_api->read_file(GUI_AUTOSTART_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    for (char *line = data; *line && starter_count < STARTER_LIMIT;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        while (*line == ' ' || *line == '\t')
            ++line;
        if (*line && *line != '#')
        {
            text_copy(starters[starter_count], line, PATH_CAPACITY);
            starter_on[starter_count] = true;
            starter_label(starter_count++);
        }
        line = next;
    }
}

/* Network */

static char *append_address(char *target, uint32_t address)
{
    char text[16];
    net_format_address(address, text);
    return text_append(target, text);
}

/* The DNS servers in use, as NETWORK.CFG names them. */
static char *append_servers(char *target, const char *between)
{
    for (unsigned i = 0; i < NET_DNS_SERVERS && net_now.dns[i]; ++i)
    {
        if (i)
            target = text_append(target, between);
        target = append_address(target, net_now.dns[i]);
        if (net_now.dns_port[i] != 53)
            target = text_append_number(text_append(target, ":"), net_now.dns_port[i]);
    }
    return target;
}

/* The lines of the Connection part, made when an answer comes. */
static void describe_network(void)
{
    (void)text_append(text_append(net_card, net_file), net_now.link ? ", cable in" : ", cable out");
    if (net_now.state == NET_STATE_NO_LINK)
        text_copy(net_address, "None: the cable is out", sizeof(net_address));
    else if (net_now.state == NET_STATE_NO_ADDRESS)
        text_copy(net_address, "None yet: asking a DHCP server", sizeof(net_address));
    else
        (void)text_append(text_append_number(text_append(append_address(net_address, net_now.address), "/"),
                                             net_mask_bits(net_now.netmask)),
                          net_now.dhcp ? " from DHCP" : ", fixed");
    net_server[0] = '\0';
    if (net_now.dhcp && net_now.state == NET_STATE_READY && net_now.dhcp_server)
    {
        uint32_t left = net_now.lease_seconds;
        char *end = text_append(append_address(net_server, net_now.dhcp_server), ", ");
        if (left >= 3600)
            end = text_append(text_append_number(text_append(text_append_number(end, left / 3600), " h "),
                                                 left % 3600 / 60),
                              " min");
        else if (left >= 60)
            end = text_append(text_append_number(end, left / 60), " min");
        else
            end = text_append(text_append_number(end, left), " s");
        (void)text_append(end, " left");
    }
    if (net_now.gateway)
        (void)append_address(net_gateway, net_now.gateway);
    else
        text_copy(net_gateway, "None", sizeof(net_gateway));
    if (net_now.dns[0])
        (void)append_servers(net_dns, ", ");
    else
        text_copy(net_dns, "None", sizeof(net_dns));
    net_format_mac(net_now.mac, net_mac);
    char *end = text_append(text_append_size(net_traffic, net_now.received_bytes), " in, ");
    end = text_append(text_append_size(end, net_now.sent_bytes), " out");
    if (net_now.dropped)
        (void)text_append(text_append_number(text_append(end, ", "), net_now.dropped), " frames dropped");
}

/* The network driver's PID, 0 when none runs; its file goes to the Card line. */
static uint32_t find_network_driver(void)
{
    driver_info_t info;
    for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
        if (info.role == DRIVER_ROLE_NETWORK && info.pid)
        {
            const char *name = info.path;
            for (const char *c = info.path; *c; ++c)
                if (*c == '/')
                    name = c + 1;
            text_copy(net_file, name, sizeof(net_file));
            return info.pid;
        }
    return 0;
}

/* Sends a request without waiting; the reply comes to message. */
static bool net_send(uint32_t type)
{
    if (type != NET_RENEW)
        net_asked = app_api->milliseconds();
    net_pid = find_network_driver();
    if (!net_pid)
    {
        if (net_state != NET_NO_DRIVER && page == PAGE_INTERNET)
            gui_refresh();
        net_state = NET_NO_DRIVER;
        net_waiting = false;
        return false;
    }
    net_header_t request = {.type = type, .id = ++net_last_id};
    if (app_api->msg_send(net_pid, &request, sizeof(request)) < 0)
        return false;
    if (type != NET_RENEW)
    {
        net_status_id = request.id;
        net_waiting = true;
    }
    return true;
}

/* The draft starts as the saved settings when the page first shows. */
static void net_prepare(void)
{
    if (net_draft_read)
        return;
    net_draft_read = true;
    net_settings_read(&net_saved);
    net_draft = net_saved;
    net_own_dns = net_saved.dns[0] != 0;
}

static void prefill_dns(void)
{
    if (!net_draft.dns[0] && net_state == 0)
        (void)append_servers(net_draft.dns, ",");
}

/* The choices of the Internet page change only the draft. A fixed address starts as the one
   in use, with its gateway and DNS servers, as without DHCP they must be named. */
static void net_choose(uint8_t group, int value)
{
    if (group == GROUP_NET_DNS)
    {
        net_own_dns = value == 1;
        if (net_own_dns)
            prefill_dns();
        gui_refresh();
        return;
    }
    net_draft.dhcp = value == 0;
    bool ready = net_state == 0 && net_now.state == NET_STATE_READY;
    if (!net_draft.dhcp && ready && !net_draft.address[0])
        (void)text_append_number(text_append(append_address(net_draft.address, net_now.address), "/"),
                                 net_mask_bits(net_now.netmask));
    if (!net_draft.dhcp && ready && !net_draft.gateway[0] && net_now.gateway)
        (void)append_address(net_draft.gateway, net_now.gateway);
    if (!net_draft.dhcp)
    {
        net_own_dns = true;
        prefill_dns();
    }
    gui_refresh();
}

static char *field_text(uint8_t id)
{
    return id == FIELD_ADDRESS ? net_draft.address : id == FIELD_GATEWAY ? net_draft.gateway : net_draft.dns;
}

/* Switches: the knob slides over in the accent, stretching on the way and squashing a little
   when it arrives */
#define SWITCH_W 36
#define SWITCH_H 20
#define SWITCH_MS 300u
#define SWITCH_SETTLE_MS 520u

static struct
{
    int id; /* the flag of the switch that moves, -1 for none */
    uint32_t at;
} switch_motion = {-1, 0};


static bool switch_step(uint32_t now)
{
    for (int i = 0; i < control_count; ++i)
        if (controls[i].type == CONTROL_CHECK && controls[i].id == switch_motion.id)
            gui_refresh_rect(&controls[i].area);
    if (now - switch_motion.at < SWITCH_SETTLE_MS)
        return true;
    switch_motion.id = -1;
    return false;
}

static void switch_moved(int id)
{
    uint32_t now = app_api->milliseconds();
    switch_motion.id = id;
    switch_motion.at = now ? now : 1;
    gui_animate(switch_step);
}

static void draw_switch(int x, int y, bool on, int id, bool enabled)
{
    int knob = SWITCH_H - 4, stretch = 0, squash = 0;
    unsigned progress = on ? 256 : 0;
    uint32_t now = app_api->milliseconds();
    if (switch_motion.id == id && now - switch_motion.at < SWITCH_SETTLE_MS)
    {
        uint32_t passed = now - switch_motion.at;
        unsigned t = motion_ease(passed, SWITCH_MS);
        progress = on ? t : 256 - t;
        stretch = (int)(t * (256 - t)) * 10 / 16384;
        if (passed > SWITCH_MS * 2 / 3)
            squash = motion_spring(passed - SWITCH_MS * 2 / 3, SWITCH_SETTLE_MS - SWITCH_MS * 2 / 3) * 2 / 256;
    }
    uint32_t track = enabled ? theme->accent : theme->muted;
    gfx_soft_round(x, y, SWITCH_W, SWITCH_H, SWITCH_H / 2, theme->line, 255);
    if (progress)
        gfx_soft_round(x, y, SWITCH_W, SWITCH_H, SWITCH_H / 2, track, progress >= 256 ? 255 : progress);
    int width = knob + stretch - squash, height = knob + squash;
    int travel = SWITCH_W - 4 - width;
    int kx = x + 2 + travel * (int)progress / 256, ky = y + 2 - squash / 2;
    gfx_soft_shadow(kx, ky + 1, width, height, height / 2, 2, 50);
    /* the knob is a drop of glass over the track (README: Wygląd szkła) */
    if (!gfx_lens(kx, ky, width, height, height / 2, 0xFFFFFFu, 200u, 0))
        gfx_soft_round(kx, ky, width, height, height / 2, 0xFFFFFFu, 255);
}

static void show_notice(const char *text, bool error);

/* The Win shortcuts of /GUI/KEYS.CFG (Shortcuts page) */
static bool shortcuts_read;
static int chosen_shortcut;
static bool adding_shortcut; /* the next letter typed makes a shortcut */
static char shortcut_labels[SHORTCUT_LIMIT][128];
static const char *shortcut_list[SHORTCUT_LIMIT];

/* The system sounds of /GUI/SOUNDS.CFG (Sound page): None, then the WAV files of /GUI/Sounds */
#define SOUND_FILE_LIMIT 12
static bool sounds_read;
static int chosen_event;
static char sound_files[SOUND_FILE_LIMIT][32];
static const char *sound_file_list[SOUND_FILE_LIMIT + 1];
static int sound_file_count;

static void sound_file_visit(const file_entry_t *entry)
{
    unsigned length = text_length(entry->name);
    if (entry->directory || sound_file_count >= SOUND_FILE_LIMIT || length < 5 || length >= 32 ||
        !text_same_nocase(entry->name + length - 4, ".wav"))
        return;
    text_copy(sound_files[sound_file_count], entry->name, sizeof(sound_files[0]));
    sound_file_list[1 + sound_file_count] = sound_files[sound_file_count];
    ++sound_file_count;
}

static void sounds_read_once(void)
{
    if (sounds_read)
        return;
    sounds_read = true;
    sounds_load();
    sound_file_list[0] = "None";
    sound_file_count = 0;
    (void)file_list(GUI_SOUNDS_FOLDER, sound_file_visit);
}

static int group_value(uint8_t group);

/* Icon sets: the folders of /GUI/Icons (Desktop page) */
#define ICON_SET_LIMIT 8
static char icon_sets[ICON_SET_LIMIT][16];
static const char *icon_set_list[ICON_SET_LIMIT + 1];
static int icon_set_count = -1;

static void icon_set_visit(const file_entry_t *entry)
{
    if (entry->directory && icon_set_count < ICON_SET_LIMIT && entry->name[0] != '.' &&
        text_length(entry->name) < sizeof(icon_sets[0]))
    {
        text_copy(icon_sets[icon_set_count], entry->name, sizeof(icon_sets[0]));
        icon_set_list[1 + icon_set_count] = icon_sets[icon_set_count];
        ++icon_set_count;
    }
}

static void icon_sets_list(void)
{
    if (icon_set_count >= 0)
        return;
    icon_set_count = 0;
    icon_set_list[0] = "Built-in";
    (void)file_list("/GUI/Icons", icon_set_visit);
}

static void sounds_saved(void)
{
    if (sounds_save())
        gui_notify_settings();
    else
        show_notice("The system sounds cannot be saved.", true);
}

static void shortcuts_saved(void)
{
    if (shortcuts_save())
        gui_notify_settings();
    else
        show_notice("The shortcuts cannot be saved.", true);
}

/* Sound */

static void sound_ask(bool force)
{
    uint32_t now = app_api->milliseconds();
    if (!force && sound_ever_asked && now - sound_asked < SOUND_ASK_MS)
        return;
    sound_asked = now;
    sound_ever_asked = true;
    static sound_status_t status;
    int32_t result = sound_status(&status, gui_defer);
    bool changed = result != sound_state;
    if (result == 0)
    {
        for (uint32_t i = 0; i < sizeof(status) && !changed; ++i)
            changed = ((const uint8_t *)&status)[i] != ((const uint8_t *)&sound_now)[i] && i >= sizeof(sound_header_t);
        for (uint32_t i = 0; i < sizeof(status); ++i)
            ((uint8_t *)&sound_now)[i] = ((const uint8_t *)&status)[i];
    }
    sound_state = result;
    if (changed && page == PAGE_SOUND && sliding < 0)
        gui_refresh();
}

static void sound_change(uint32_t what, uint32_t value, const char *name)
{
    static sound_status_t status;
    int32_t result = sound_set(what, value, name, &status, gui_defer);
    if (result == 0)
        for (uint32_t i = 0; i < sizeof(status); ++i)
            ((uint8_t *)&sound_now)[i] = ((const uint8_t *)&status)[i];
    sound_state = result == SOUND_INVALID ? 0 : result;
    gui_refresh();
}

/* The second screen (Display page) through the display driver (GPU.DRV, gpu_api.h): asked
   while the page shows, answered by a message. "Second screen only" goes back to both screens
   unless it is confirmed, like a new resolution. */
#define SCREENS_ASK_MS 2000u
static uint32_t display_pid;
static bool screens_known, screens_ever;
static gpu_screens_msg_t screens;
static uint32_t screens_asked;
static int screens_keep = -1; /* the mode to go back to unless the new one is confirmed */
static uint32_t screens_keep_at;

static void screens_send(uint32_t type, uint32_t mode)
{
    if (!display_pid)
    {
        driver_info_t info;
        for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
            if (info.role == DRIVER_ROLE_DISPLAY && info.pid)
                display_pid = info.pid;
    }
    uint32_t ask[2] = {type, mode};
    if (display_pid && app_api->msg_send(display_pid, ask, sizeof(ask)) < 0)
        display_pid = 0;
}

static void screens_ask(bool force)
{
    uint32_t now = app_api->milliseconds();
    if (!force && screens_ever && now - screens_asked < SCREENS_ASK_MS)
        return;
    screens_asked = now;
    screens_ever = true;
    screens_send(GPU_MSG_SCREENS_GET, 0);
    screens_send(GPU_MSG_POWER_GET, 0);
}

/* Power saving (Display page) through GPU.DRV as well: asked with the second screen */
static const uint8_t screen_off_minutes[7] = {0, 1, 2, 5, 10, 15, 30};
static bool power_known;
static gpu_power_msg_t power;
static bool power_dim, power_rc6, power_recover; /* the switches' state */

static void power_send(void)
{
    power.type = GPU_MSG_POWER_SET;
    power.dim = power_dim;
    power.rc6 = power_rc6;
    power.recover = power_recover;
    if (!display_pid)
        screens_send(GPU_MSG_POWER_GET, 0);
    if (display_pid && app_api->msg_send(display_pid, &power, sizeof(power)) < 0)
        display_pid = 0;
}

/* The size the desktop really has. A screen that cannot change modes (the firmware's
   framebuffer on real computers, or GPU.DRV's native mode) keeps its own size whatever
   SETUP.CFG asks for. */
static gui_info_t screen_size;

static bool fixed_screen(void)
{
    app_api->gui_info(&screen_size);
    return screen_size.width && screen_size.height &&
           (screen_size.width != gui_settings.width || screen_size.height != gui_settings.height);
}

/* What the power saving does now */
static void power_lines(void)
{
    static char line[200];
    char *at = text_append(line, tr(power.state & GPU_POWER_BATTERY ? "Now on battery" : "Now on the adapter"));
    if (power.state & GPU_POWER_DIMMED)
        at = text_append(at, tr(", the screen is dimmed"));
    if (power.state & GPU_POWER_LID)
        at = text_append(at, tr(power.state & GPU_POWER_LID_CLOSED ? ", the lid is closed" : ", the lid is open"));
    if (power.state & GPU_POWER_RC6_ON)
        at = text_append(at, tr(", the GPU may sleep (RC6)"));
    if (power.state & GPU_POWER_RC6_FAILED)
        at = text_append(at, tr(", RC6 failed (see the log)"));
    if (power.hangs)
    {
        at = text_append_number(text_append(at, tr(", GPU hangs: ")), power.hangs);
        if (power.state & GPU_POWER_RECOVERING)
            at = text_append_number(text_append(at, tr(", brought back: ")), power.recovered);
        if (power.state & GPU_POWER_GAVE_UP)
            at = text_append(at, tr(", the processor draws until the next start"));
    }
    (void)text_append(at, ".");
    text_line(line);
}

/* The monitor and what it does, for the Display page */
static void screens_lines(void)
{
    static char line[160];
    if (screens.state == GPU_SCREEN_NONE)
    {
        text_line("No monitor is connected to VGA or HDMI.");
        return;
    }
    char *at = text_append(line, screens.name[0] ? screens.name : tr("Monitor"));
    if (screens.port == 5) /* the laptop's panel, when the firmware gave the desktop to a monitor */
        at = text_append(text_append(text_append(at, " ("), tr("laptop screen")), ")");
    else
        at = text_append(at, screens.port == 1 ? " (VGA)" : " (HDMI)");
    if (screens.width)
    {
        at = text_append_number(text_append(at, ", "), screens.width);
        at = text_append_number(text_append(at, " x "), screens.height);
        at = text_append_number(text_append(at, ", "), (screens.millihertz + 500u) / 1000u);
        at = text_append(at, " Hz");
    }
    (void)at;
    text_line(line);
    bool own = screens.state == GPU_SCREEN_SHOWN && screens.own_size;
    bool extending = screens.mode == GPU_SCREENS_EXTEND || screens.mode == GPU_SCREENS_EXTEND_LEFT;
    text_line(own && extending                   ? "It extends the desktop."
              : own                              ? "It shows the desktop at its own resolution."
              : screens.state == GPU_SCREEN_SHOWN  ? "It shows the desktop."
              : screens.state == GPU_SCREEN_IDLE ? "It is not used."
                                                 : "It did not start; the system log says why.");
    if (screens.panel_off)
        text_line("The laptop's screen is off while the monitor shows the desktop.");
    if (screens.port == 5)
        text_line("The monitor was connected at start-up, so the laptop's screen mirrors it.");
}

/* Glass (Setup: Appearance): a slider changes the look at once in this window, and the
   whole desktop gets it at most every GLASS_SAVE_MS while the slider moves */
#define GLASS_SAVE_MS 150u
#define PREVIEW_H 128
static bool glass_advanced; /* the fine sliders are shown */
static bool no_effects;     /* EFFECTS=OFF, kept the other way round for the switch */
static bool glass_pending;
static uint32_t glass_saved;
static bool remote_pending; /* REMOTE was switched on: start the remote access after saving */
static void apply(void);

static void glass_changed(void)
{
    glass_pending = true;
    if (app_api->milliseconds() - glass_saved >= GLASS_SAVE_MS)
        apply();
    else
        gui_refresh();
}

/* What glass looks like now: a colorful scene with a panel lens and a button lens over it,
   drawn by the same code (glass.c, gfx_lens) as the desktop's glass */
static void draw_glass_preview(rect_t area)
{
    int radius = 14;
    rect_t clip = gfx_get_clip();
    rect_t inside = rect_intersection(&clip, &area);
    gfx_set_clip(&inside);
    uint32_t accent = theme->accent;
    for (int y = 0; y < area.h; ++y)
    {
        /* a gradient from the accent color to a warm one, with diagonal stripes */
        unsigned t = (unsigned)(y * 256 / (area.h > 1 ? area.h : 1));
        uint32_t row = motion_color(accent, 0xF08A5Du, t);
        gfx_fill(area.x, area.y + y, area.w, 1, row);
    }
    for (int x = -area.h; x < area.w; x += 22)
        gfx_soft_line((area.x + x) * 16, (area.y + area.h) * 16, (area.x + x + area.h) * 16, area.y * 16, 80,
                      0xFFFFFFu, 60);
    gfx_text(area.x + 14, area.y + 12, "Aa SYtem", 0xFFFFFFu);
    int w = area.w * 3 / 5, h = 46;
    int x = area.x + (area.w - w) / 2, y = area.y + (area.h - h) / 2 - 4;
    if (!gfx_lens(x, y, w, h, h / 2, theme->window, 60u, GFX_LENS_LARGE | GFX_LENS_CLEAR))
        gfx_glass(x, y, w, h, h / 2);
    gfx_text(x + (w - gfx_text_width(tr("Liquid Glass"))) / 2, y + (h - FONT_HEIGHT) / 2, tr("Liquid Glass"),
             theme->text);
    int b = 34;
    if (!gfx_lens(area.x + area.w - b - 16, area.y + area.h - b - 12, b, b, b / 2, theme->button, 80u, 0))
        gfx_soft_round(area.x + area.w - b - 16, area.y + area.h - b - 12, b, b, b / 2, theme->button, 230);
    gfx_set_clip(&clip);
    gfx_soft_edge(area.x, area.y, area.w, area.h, radius, theme->line, 255);
}

static uint32_t sound_apps(void)
{
    return sound_now.count < SOUND_APP_LIMIT ? sound_now.count : SOUND_APP_LIMIT;
}

/* The sliders of the glass (Setup: Appearance), after the volumes */
enum
{
    SLIDER_GLASS_POWER = 100,
    SLIDER_GLASS_REFRACT,
    SLIDER_GLASS_BEVEL,
    SLIDER_GLASS_DISPERSE,
    SLIDER_GLASS_SHINE,
    SLIDER_GLASS_TINTING,
    SLIDER_BLUR_RADIUS
};

/* Where a glass slider keeps its value, its range and what it starts from when it follows
   the levels of older settings */
static uint8_t *glass_value(uint8_t id, uint32_t *low, uint32_t *high, uint32_t *unset)
{
    static const unsigned bends[GUI_GLASS_LEVELS] = {0, 50, 100, 150}, rainbows[GUI_GLASS_LEVELS] = {0, 20, 50, 100},
                          lights[GUI_GLASS_LEVELS] = {0, 50, 100, 140};
    *low = 0;
    *high = 200;
    *unset = 100;
    switch (id)
    {
    case SLIDER_GLASS_POWER:
        *high = 100;
        return &gui_settings.glass_power;
    case SLIDER_GLASS_REFRACT:
        *unset = bends[gui_settings.glass_bend % GUI_GLASS_LEVELS];
        return &gui_settings.glass_refract;
    case SLIDER_GLASS_BEVEL:
        *low = 20;
        return &gui_settings.glass_bevel;
    case SLIDER_GLASS_DISPERSE:
        *high = 100;
        *unset = rainbows[gui_settings.glass_rainbow % GUI_GLASS_LEVELS];
        return &gui_settings.glass_disperse;
    case SLIDER_GLASS_SHINE:
        *unset = lights[gui_settings.glass_light % GUI_GLASS_LEVELS];
        return &gui_settings.glass_shine;
    case SLIDER_GLASS_TINTING:
        return &gui_settings.glass_tinting;
    default:
        *low = 1;
        *high = GUI_BLUR_MAX;
        return &gui_settings.blur_radius;
    }
}

static uint32_t slider_max(uint8_t id)
{
    uint32_t low, high, unset;
    if (id < SLIDER_GLASS_POWER)
        return SOUND_VOLUME_FULL;
    (void)glass_value(id, &low, &high, &unset);
    return high;
}

static uint32_t slider_value(uint8_t id)
{
    if (id >= SLIDER_GLASS_POWER)
    {
        uint32_t low, high, unset;
        uint8_t *value = glass_value(id, &low, &high, &unset);
        return *value == GUI_GLASS_UNSET ? unset : *value;
    }
    return id == 0 ? sound_now.master : id <= sound_apps() ? sound_now.apps[id - 1].volume : 0;
}

static int slider_left(const control_t *control)
{
    return control->area.x + LABEL_W;
}

static int slider_width(const control_t *control)
{
    int width = control->area.w - LABEL_W - SLIDER_VALUE_W;
    return width > 20 ? width : 20;
}

static void slider_set(uint8_t id, uint32_t value)
{
    if (id >= SLIDER_GLASS_POWER)
    {
        uint32_t low, high, unset;
        uint8_t *place = glass_value(id, &low, &high, &unset);
        value = value < low ? low : value > high ? high : value;
        if (value == slider_value(id) && *place != GUI_GLASS_UNSET)
            return;
        *place = (uint8_t)value;
        glass_changed();
        return;
    }
    value = value > SOUND_VOLUME_FULL ? SOUND_VOLUME_FULL : value;
    if (value == slider_value(id))
        return;
    if (id == 0)
        sound_change(SOUND_SET_MASTER, value, "");
    else if (id <= sound_apps())
    {
        char name[SOUND_NAME_CAPACITY];
        text_copy(name, sound_now.apps[id - 1].name, sizeof(name));
        sound_change(SOUND_SET_APP_VOLUME, value, name);
    }
}

static void slider_at(const control_t *control, int x)
{
    int offset = x - slider_left(control);
    int width = slider_width(control);
    offset = offset < 0 ? 0 : offset > width ? width : offset;
    slider_set(control->id, (uint32_t)((offset * (int)slider_max(control->id) + width / 2) / width));
}

/* Two short tones, heard through the sound driver like any program */
static void test_tone(void)
{
    if (test_sound.ring)
        return;
    if (sound_open(&test_sound, TEST_RATE, 1, TEST_RATE, "Settings", gui_defer) != 0)
    {
        show_notice("The sound driver cannot play now.", true);
        return;
    }
    static int16_t samples[TEST_RATE * 7u / 10u];
    uint32_t count = sizeof(samples) / sizeof(samples[0]);
    uint32_t phase = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t hz = i < count / 2 ? 660u : 880u;
        uint32_t into = i < count / 2 ? i : i - count / 2;
        uint32_t half = count / 2;
        /* A parabola for each half turn, fading out towards the end of each tone */
        uint32_t turn = phase & 0x7FFFu;
        int32_t height = (int32_t)(turn * (0x8000u - turn) >> 14);
        int32_t level = 12000 * (int32_t)(half - into) / (int32_t)half;
        int32_t value = height * level / 16384;
        samples[i] = (int16_t)(phase & 0x8000u ? -value : value);
        phase += hz * 65536u / TEST_RATE;
    }
    (void)sound_write(&test_sound, samples, count);
    test_started = app_api->milliseconds();
}

static void test_tick(uint32_t now)
{
    if (test_sound.ring && (!sound_queued(&test_sound) || now - test_started > 3000u))
        sound_close(&test_sound, gui_defer);
}
