/* Settings (setup.c): the settings' values, applying them, pictures, Start's programs and the
   answers of drivers. Part of setup.c's translation unit: setup.c includes this file where it
   stands, so its types, state and the helpers above that point are in scope. */

static void clamp_scroll(void)
{
    if (pane_glide.moving)
        return; /* it bounces past the ends on its own */
    rect_t area = pane();
    int limit = content_height - area.h;
    scroll_y = scroll_y > limit ? limit : scroll_y;
    scroll_y = scroll_y < 0 ? 0 : scroll_y;
}

/* Values */

/* The place of the theme named Contrast in THEMES.CFG, or -1 */
static int contrast_theme(void)
{
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, "Contrast"))
            return (int)i;
    return -1;
}

static bool contrast_on;
static uint8_t theme_before_contrast;

/* The theme the evening switch gives: the one EVENINGTHEME names, else Dark; -1 if none */
static int evening_choice(void)
{
    if (gui_settings.evening_theme && gui_settings.evening_theme <= gui_theme_count)
        return gui_settings.evening_theme - 1;
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, "Dark"))
            return (int)i;
    return -1;
}

static bool evening_on;

static bool *flag(uint8_t id)
{
    switch (id)
    {
    case FLAG_WATERMARK:
        return &gui_settings.watermark;
    case FLAG_GRID:
        return &gui_settings.icon_grid;
    case FLAG_CLOCK:
        return &gui_settings.clock;
    case FLAG_SECONDS:
        return &gui_settings.clock_seconds;
    case FLAG_DATE:
        return &gui_settings.clock_date;
    case FLAG_SMALL_START:
        return &gui_settings.small_start_icons;
    case FLAG_ALL_PROGRAMS:
        return &gui_settings.all_programs;
    case FLAG_SNAP:
        return &gui_settings.window_snap;
    case FLAG_SHOW_ICONS:
        return &gui_settings.icons_shown;
    case FLAG_ICON_KEEP:
        return &gui_settings.icon_keep;
    case FLAG_ICON_LOCK:
        return &gui_settings.icon_lock;
    case FLAG_SWAP_BUTTONS:
        return &gui_settings.swap_buttons;
    case FLAG_AUTOHIDE:
        return &gui_settings.taskbar_autohide;
    case FLAG_SHUFFLE:
        return &gui_settings.shuffle;
    case FLAG_SHADOWS:
        return &gui_settings.shadows;
    case FLAG_GLASS_TERMINAL:
        return &gui_settings.glass_terminal;
    case FLAG_LARGE_CURSOR:
        return &gui_settings.large_cursor;
    case FLAG_CLOCK_12H:
        return &gui_settings.clock_12h;
    case FLAG_START_WIDE:
        return &gui_settings.start_wide;
    case FLAG_SINGLE_CLICK:
        return &gui_settings.single_click;
    case FLAG_DESK_CLOCK:
        return &gui_settings.desk_clock;
    case FLAG_HIDE_TYPING:
        return &gui_settings.hide_typing;
    case FLAG_VOLUME_ICON:
        return &gui_settings.volume_icon;
    case FLAG_BATTERY_ICON:
        return &gui_settings.battery_icon;
    case FLAG_BATTERY_OFF:
        return &gui_settings.battery_off;
    case FLAG_REMOTE:
        return &gui_settings.remote;
    case FLAG_GLASS_REDUCE:
        return &gui_settings.glass_reduce;
    case FLAG_SHOW_FPS:
        return &gui_settings.show_fps;
    case FLAG_RECENT:
        return &gui_settings.recent;
    case FLAG_CLIP_HISTORY:
        return &gui_settings.clip_history;
    case FLAG_SAVER_LOCK:
        return &gui_settings.saver_lock;
    case FLAG_LIQUID_GLASS:
        return &gui_settings.glass_lens;
    case FLAG_GLASS_ADVANCED:
        return &glass_advanced;
    case FLAG_BLUR:
        return &gui_settings.blur;
    case FLAG_NO_EFFECTS:
        no_effects = !gui_settings.effects;
        return &no_effects;
    case FLAG_SMOOTH_ZOOM:
        return &gui_settings.zoom_smooth;
    case FLAG_NIGHT_AUTO:
        return &gui_settings.night_auto;
    case FLAG_CONTRAST:
        contrast_on = contrast_theme() >= 0 && gui_settings.theme == contrast_theme();
        return &contrast_on;
    case FLAG_EVENING:
        evening_on = gui_settings.evening_theme != 0;
        return &evening_on;
    case FLAG_POWER_DIM:
        return &power_dim;
    case FLAG_POWER_RC6:
        return &power_rc6;
    case FLAG_POWER_RECOVER:
        return &power_recover;
    default:
        return &gui_settings.remember;
    }
}

/* ANIMATIONS= of the four speed choices: off, slow, normal, fast */
static const uint16_t anim_speed_values[4] = {0, 60, 100, 160};

static bool automatic_on(void)
{
    account_info_t self;
    return app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&self, 0, 0) == 1 && self.automatic;
}

static int group_value(uint8_t group)
{
    switch (group)
    {
    case GROUP_SCREENS:
        return (int)screens.mode;
    case GROUP_SCREEN_OFF:
        for (int i = 0; i < 7; ++i)
            if (screen_off_minutes[i] == power.screen_off)
                return i;
        return -1;
    case GROUP_LID:
        return (int)power.lid;
    case GROUP_RESOLUTION:
        for (unsigned i = 0; i < gui_resolution_count; ++i)
            if (gui_resolutions[i][0] == gui_settings.width && gui_resolutions[i][1] == gui_settings.height)
                return (int)i;
        return -1;
    case GROUP_THEME:
        return gui_settings.theme;
    case GROUP_WALLPAPER:
        return gui_settings.wallpaper;
    case GROUP_FIT:
        return gui_settings.fit;
    case GROUP_SPACING:
        return gui_settings.icon_spacing;
    case GROUP_ICON_SIDE:
        return gui_settings.icon_right ? 1 : 0;
    case GROUP_ICON_FLOW:
        return gui_settings.icon_rows ? 1 : 0;
    case GROUP_ICON_ORDER:
        return gui_settings.icon_order;
    case GROUP_TASK_MIDDLE:
        return gui_settings.task_middle;
    case GROUP_WHEEL:
        return gui_settings.wheel_speed;
    case GROUP_SLIDESHOW:
        for (int i = 0; i < SLIDESHOW_CHOICES; ++i)
            if (gui_slideshow_minutes[i] == gui_settings.slideshow)
                return i;
        return 0;
    case GROUP_DATE_FORMAT:
        return gui_settings.date_format;
    case GROUP_TERMINAL:
        return gui_settings.terminal;
    case GROUP_SAVER:
        return gui_settings.screensaver;
    case GROUP_SAVER_WAIT:
        for (int i = 0; i < SAVER_WAITS; ++i)
            if (gui_saver_minutes[i] == gui_settings.saver_minutes)
                return i;
        return 2;
    case GROUP_OPEN_TEXT:
        return gui_settings.text_in_viewer ? 1 : 0;
    case GROUP_OPEN_PICTURES:
        return gui_settings.pictures_in_paint ? 1 : 0;
    case GROUP_OPEN_OTHER:
        return gui_settings.others_in_notepad ? 1 : 0;
    case GROUP_PANEL_SIZE:
        return gui_settings.panel_size;
    case GROUP_PANEL_STYLE:
        return gui_settings.panel_flat ? 1 : 0;
    case GROUP_GLASS_QUALITY:
        return gui_settings.glass_quality;
    case GROUP_GLASS_BEND:
        return gui_settings.glass_bend;
    case GROUP_GLASS_RAINBOW:
        return gui_settings.glass_rainbow;
    case GROUP_GLASS_LIGHT:
        return gui_settings.glass_light;
    case GROUP_GLASS_TINT:
        return gui_settings.glass_tint;
    case GROUP_BAR_COLORS:
        return gui_settings.bar_colors;
    case GROUP_ICON_SET:
        if (!gui_settings.icon_set[0])
            return 0;
        for (int i = 0; i < icon_set_count; ++i)
            if (text_same_nocase(icon_sets[i], gui_settings.icon_set))
                return 1 + i;
        return -1;
    case GROUP_SOUND_EVENT:
        return chosen_event;
    case GROUP_SOUND_FILE:
        if (!gui_sounds.file[chosen_event][0])
            return 0;
        for (int i = 0; i < sound_file_count; ++i)
            if (text_same_nocase(sound_files[i], gui_sounds.file[chosen_event]))
                return 1 + i;
        return -1;
    case GROUP_SHORTCUT:
        return chosen_shortcut;
    case GROUP_SHORTCUT_ACTION:
        return chosen_shortcut < (int)gui_shortcut_count && gui_shortcuts[chosen_shortcut].action != SHORTCUT_PROGRAM
                   ? gui_shortcuts[chosen_shortcut].action
                   : -1;
    case GROUP_ZOOM:
        for (int i = GUI_ZOOM_STEPS - 1; i >= 0; --i)
            if (gui_settings.zoom >= gui_zoom_steps[i])
                return i;
        return 0;
    case GROUP_COLOR_FILTER:
        return gui_settings.color_filter;
    case GROUP_ANIM_SPEED:
        for (int i = 3; i > 0; --i)
            if (gui_settings.anim_speed >= anim_speed_values[i])
                return i;
        return gui_settings.anim_speed ? 1 : 0;
    case GROUP_NET_MODE:
        return net_draft.dhcp ? 0 : 1;
    case GROUP_NET_DNS:
        return net_own_dns ? 1 : 0;
    case GROUP_LANGUAGE:
        return (int)region_language_index();
    case GROUP_KEYBOARD:
        return text_same(region()->keyboard, "pl") ? 1 : 0;
    case GROUP_ZONE:
        for (unsigned i = 0; i < region_zone_count(); ++i)
            if (text_same_nocase(region_zone_name(i), region()->zone))
                return (int)i;
        return 0;
    default:
        return gui_settings.taskbar_top ? 1 : 0;
    }
}

static void show_notice(const char *text, bool is_error)
{
    text_copy(notice, tr(text), sizeof(notice));
    notice_error = is_error;
    gui_refresh_area(0, gui_height() - PANE_BOTTOM, gui_width(), PANE_BOTTOM);
}

static bool applying_later; /* a page's defaults go back: apply() once, at the end */

static void apply(void)
{
    if (applying_later)
        return;
    /* changes close together (a slider dragged) are one change for Ctrl+Z */
    uint32_t now = app_api->milliseconds();
    if (now - applied_at > 1000u)
    {
        undo_settings = saved_settings;
        undo_ready = true;
    }
    applied_at = now;
    saved_settings = gui_settings;
    glass_pending = false;
    glass_saved = app_api->milliseconds();
    if (settings_save())
    {
        gui_notify_settings();
        if (remote_pending && gui_settings.remote)
        {
            int32_t pid = gui_launch(GUI_REMOTE, 0);
            if (pid < 0)
                show_notice(gui_error_text(pid), true);
        }
    }
    else
        show_notice("The settings cannot be saved.", true);
    remote_pending = false;
    gui_refresh();
}

static void set_group(uint8_t group, int value)
{
    if (group_value(group) == value)
        return;
    if (group == GROUP_NET_MODE || group == GROUP_NET_DNS)
    {
        net_choose(group, value);
        return;
    }
    if (group == GROUP_SOUND_EVENT || group == GROUP_SOUND_FILE)
    {
        if (group == GROUP_SOUND_EVENT)
            chosen_event = value;
        else
        {
            text_copy(gui_sounds.file[chosen_event], value > 0 ? sound_files[value - 1] : "",
                      sizeof(gui_sounds.file[0]));
            sounds_saved();
            if (value > 0)
            {
                char argument[24];
                text_append(text_append(argument, gui_sound_events[chosen_event]), " test");
                (void)gui_launch(GUI_CHIME, argument);
            }
        }
        build();
        gui_refresh();
        return;
    }
    if (group == GROUP_SHORTCUT || group == GROUP_SHORTCUT_ACTION)
    {
        if (group == GROUP_SHORTCUT)
            chosen_shortcut = value;
        else if (chosen_shortcut < (int)gui_shortcut_count)
        {
            gui_shortcuts[chosen_shortcut].action = (uint8_t)value;
            gui_shortcuts[chosen_shortcut].program[0] = '\0';
            shortcuts_saved();
        }
        build();
        gui_refresh();
        return;
    }
    if (group == GROUP_LANGUAGE || group == GROUP_KEYBOARD || group == GROUP_ZONE)
    {
        region_t changed = *region();
        if (group == GROUP_LANGUAGE)
            text_copy(changed.language, region_language_code((unsigned)value), sizeof(changed.language));
        else if (group == GROUP_KEYBOARD)
            text_copy(changed.keyboard, value ? "pl" : "us", sizeof(changed.keyboard));
        else
            text_copy(changed.zone, region_zone_name((unsigned)value), sizeof(changed.zone));
        if (!region_save(&changed))
        {
            show_notice("Only an administrator may change the language, keyboard and time zone.", true);
            return;
        }
        /* every program reads the region again with the settings */
        region_reload();
        build();
        apply();
        return;
    }
    if (group == GROUP_SCREEN_OFF || group == GROUP_LID)
    {
        if (group == GROUP_SCREEN_OFF && value >= 0 && value < 7)
            power.screen_off = screen_off_minutes[value];
        else if (group == GROUP_LID && value >= 0 && value < GPU_LID_ACTIONS)
            power.lid = (uint32_t)value;
        power_send();
        build();
        gui_refresh();
        return;
    }
    if (group == GROUP_SCREENS)
    {
        if (value == GPU_SCREENS_EXTERNAL && screens.state == GPU_SCREEN_SHOWN && screens.mode != GPU_SCREENS_EXTERNAL)
        {
            screens_keep = (int)screens.mode;
            screens_keep_at = app_api->milliseconds();
        }
        screens.mode = (uint32_t)value;
        screens_send(GPU_MSG_SCREENS_SET, (uint32_t)value);
        build();
        gui_refresh();
        return;
    }
    switch (group)
    {
    case GROUP_RESOLUTION:
        keep_width = gui_settings.width;
        keep_height = gui_settings.height;
        gui_settings.width = gui_resolutions[value][0];
        gui_settings.height = gui_resolutions[value][1];
        keep_pending = true;
        keep_time = app_api->milliseconds();
        break;
    case GROUP_THEME:
        gui_settings.theme = (uint8_t)value;
        break;
    case GROUP_WALLPAPER:
        if (value == WALLPAPER_IMAGE && !gui_settings.image[0])
        {
            gui_settings.wallpaper = WALLPAPER_IMAGE;
            gui_refresh();
            show_notice("Click a picture or choose one with Browse.", false);
            return;
        }
        gui_settings.wallpaper = (uint8_t)value;
        break;
    case GROUP_FIT:
        gui_settings.fit = (uint8_t)value;
        break;
    case GROUP_SPACING:
        gui_settings.icon_spacing = (uint8_t)value;
        break;
    case GROUP_ICON_SIDE:
        gui_settings.icon_right = value == 1;
        break;
    case GROUP_ICON_FLOW:
        gui_settings.icon_rows = value == 1;
        break;
    case GROUP_ICON_ORDER:
        gui_settings.icon_order = (uint8_t)value;
        break;
    case GROUP_TASK_MIDDLE:
        gui_settings.task_middle = (uint8_t)value;
        break;
    case GROUP_WHEEL:
        gui_settings.wheel_speed = (uint8_t)value;
        break;
    case GROUP_SLIDESHOW:
        gui_settings.slideshow = gui_slideshow_minutes[value];
        break;
    case GROUP_DATE_FORMAT:
        gui_settings.date_format = (uint8_t)value;
        break;
    case GROUP_TERMINAL:
        gui_settings.terminal = (uint8_t)value;
        break;
    case GROUP_SAVER:
        gui_settings.screensaver = (uint8_t)value;
        break;
    case GROUP_SAVER_WAIT:
        gui_settings.saver_minutes = gui_saver_minutes[value];
        break;
    case GROUP_OPEN_TEXT:
        gui_settings.text_in_viewer = value == 1;
        break;
    case GROUP_OPEN_PICTURES:
        gui_settings.pictures_in_paint = value == 1;
        break;
    case GROUP_OPEN_OTHER:
        gui_settings.others_in_notepad = value == 1;
        break;
    case GROUP_PANEL_SIZE:
        gui_settings.panel_size = (uint8_t)value;
        break;
    case GROUP_PANEL_STYLE:
        gui_settings.panel_flat = value == 1;
        break;
    case GROUP_GLASS_QUALITY:
        gui_settings.glass_quality = (uint8_t)value;
        break;
    case GROUP_GLASS_BEND:
        gui_settings.glass_bend = (uint8_t)value;
        break;
    case GROUP_GLASS_RAINBOW:
        gui_settings.glass_rainbow = (uint8_t)value;
        break;
    case GROUP_GLASS_LIGHT:
        gui_settings.glass_light = (uint8_t)value;
        break;
    case GROUP_GLASS_TINT:
        gui_settings.glass_tint = (uint8_t)value;
        break;
    case GROUP_BAR_COLORS:
        gui_settings.bar_colors = (uint8_t)value;
        break;
    case GROUP_ANIM_SPEED:
        gui_settings.anim_speed = anim_speed_values[value & 3];
        break;
    case GROUP_ZOOM:
        gui_settings.zoom = gui_zoom_steps[value >= 0 && value < GUI_ZOOM_STEPS ? value : 0];
        break;
    case GROUP_COLOR_FILTER:
        gui_settings.color_filter = (uint8_t)(value >= 0 && value < GUI_FILTERS ? value : 0);
        break;
    case GROUP_ICON_SET:
        text_copy(gui_settings.icon_set, value > 0 && value <= icon_set_count ? icon_sets[value - 1] : "",
                  sizeof(gui_settings.icon_set));
        break;
    default:
        gui_settings.taskbar_top = value == 1;
        break;
    }
    apply();
}

static bool use_picture(const char *path)
{
    char full[PATH_CAPACITY];
    bool directory = false;
    if (!path_normalize("/", path, full) || !file_exists(full, &directory) || directory)
    {
        show_notice("The picture cannot be found.", true);
        return false;
    }
    if (file_kind(full, false) != KIND_IMAGE)
    {
        show_notice("The picture must be a BMP, PNG, JPEG, GIF or WebP file.", true);
        return false;
    }
    text_copy(gui_settings.image, full, sizeof(gui_settings.image));
    gui_settings.wallpaper = WALLPAPER_IMAGE;
    show_notice("", false);
    apply();
    return true;
}

static char pictures[PICTURE_LIMIT][PATH_CAPACITY];
static unsigned picture_count;
static const char *picture_folder;

static void picture_visit(const file_entry_t *entry)
{
    if (entry->directory || picture_count >= PICTURE_LIMIT || file_kind(entry->name, false) != KIND_IMAGE)
        return;
    char path[PATH_CAPACITY];
    if (!path_child(path, picture_folder, entry->name))
        return;
    for (unsigned i = 0; i < picture_count; ++i)
        if (text_same_nocase(pictures[i], path))
            return;
    text_copy(pictures[picture_count++], path, PATH_CAPACITY);
}

static char top_folders[PICTURE_LIMIT][NAME_CAPACITY];
static unsigned top_count;

static void folder_visit(const file_entry_t *entry)
{
    if (entry->directory && entry->name[0] != '.' && top_count < PICTURE_LIMIT)
        text_copy(top_folders[top_count++], entry->name, sizeof(top_folders[0]));
}

/* Pictures next to the current one, on the desktop, in / and in the folders right below it. */
static void browse(const rect_t *anchor)
{
    char current[PATH_CAPACITY];
    text_copy(current, gui_settings.image[0] ? gui_settings.image : "/", sizeof(current));
    path_parent(current);
    const char *folders[] = {current, GUI_DESKTOP_FOLDER, "/", "/GUI"};
    picture_count = 0;
    for (unsigned i = 0; i < 4; ++i)
    {
        picture_folder = folders[i];
        (void)file_list(folders[i], picture_visit);
    }
    top_count = 0;
    (void)file_list("/", folder_visit);
    for (unsigned i = 0; i < top_count; ++i)
    {
        char folder[PATH_CAPACITY];
        if (!path_child(folder, "/", top_folders[i]))
            continue;
        picture_folder = folder;
        (void)file_list(folder, picture_visit);
    }
    if (!picture_count)
    {
        show_notice("No BMP pictures near /. Type the path of one instead.", true);
        return;
    }
    gui_menu_item_t items[PICTURE_LIMIT];
    for (unsigned i = 0; i < picture_count; ++i)
        items[i] = (gui_menu_item_t){pictures[i], text_same_nocase(pictures[i], gui_settings.image) ? MENU_CHECKED : 0};
    int choice = gui_menu(anchor->x, anchor->y + anchor->h, items, picture_count);
    if (choice >= 0)
        (void)use_picture(pictures[choice]);
}

static bool starters_save(void)
{
    static char data[STARTER_LIMIT * PATH_CAPACITY + 256];
    char *out = text_append(data, "# Programs that start with the desktop: path [arguments]\n");
    for (unsigned i = 0; i < starter_count; ++i)
        if (starter_on[i])
            out = text_append(text_append(out, starters[i]), "\n");
    if (app_api->write_file(GUI_AUTOSTART_FILE, (const uint8_t *)data, (uint32_t)(out - data)) == FAT32_OK)
        return true;
    show_notice("The list could not be saved.", true);
    return false;
}

/* A program of /GUI/Apps from a menu, or any other with its arguments. */
static void add_starter(const rect_t *anchor)
{
    static gui_program_t programs[GUI_PROGRAM_LIMIT];
    gui_menu_item_t items[GUI_PROGRAM_LIMIT + 1];
    const char *paths[GUI_PROGRAM_LIMIT];
    unsigned count = gui_programs(programs, GUI_PROGRAM_LIMIT);
    unsigned shown = 0;
    for (unsigned i = 0; i < count; ++i)
        if (programs[i].runs)
        {
            paths[shown] = programs[i].path;
            items[shown++] = (gui_menu_item_t){programs[i].info.name, 0};
        }
    items[shown] = (gui_menu_item_t){"Other program...", shown ? MENU_SEPARATOR : 0};
    int choice = gui_menu(anchor->x, anchor->y + anchor->h, items, shown + 1);
    char line[PATH_CAPACITY] = "";
    if (choice < 0 || (choice == (int)shown &&
                       (!gui_prompt("Start with the desktop", "Program and its arguments:", line, sizeof(line)) ||
                        !line[0])))
        return;
    if (choice < (int)shown)
        text_copy(line, paths[choice], sizeof(line));
    char program[PATH_CAPACITY];
    app_info_t info;
    starter_program(line, program);
    if (!gui_program_info(program, &info))
    {
        show_notice("That file does not start on the desktop.", true);
        return;
    }
    unsigned index = 0;
    while (index < starter_count && !text_same_nocase(starters[index], line))
        ++index;
    if (index == STARTER_LIMIT)
    {
        show_notice("No room for more programs; clear one first.", true);
        return;
    }
    if (index == starter_count)
    {
        text_copy(starters[starter_count], line, PATH_CAPACITY);
        starter_label(starter_count++);
    }
    starter_on[index] = true;
    if (starters_save())
    {
        char text[64];
        text_append(text_append(text, info.name), " starts with the desktop now.");
        show_notice(text, false);
    }
    gui_refresh();
}

/* Saves the draft and has the driver read it. */
static void net_apply(void)
{
    const char *problem = 0;
    if (!net_draft.dhcp && !net_valid_address_bits(net_draft.address))
        problem = "Type the address as 10.0.2.20/24.";
    else if (!net_draft.dhcp && !net_valid_gateway(net_draft.gateway))
        problem = "Type the gateway as 10.0.2.2.";
    else if (!net_draft.dhcp && !net_own_dns)
        problem = "A fixed address needs DNS servers.";
    else if (net_own_dns && !net_valid_dns(net_draft.dns))
        problem = "Type DNS servers as 10.0.2.3,1.1.1.1.";
    if (problem)
    {
        show_notice(problem, true);
        return;
    }
    static const char *const keys[] = {"MODE", "ADDRESS", "GATEWAY", "DNS", 0};
    char lines[256];
    char *end = text_append(lines, net_draft.dhcp ? "MODE=DHCP\n" : "MODE=STATIC\nADDRESS=");
    if (!net_draft.dhcp)
        end = text_append(text_append(text_append(text_append(end, net_draft.address), "\nGATEWAY="),
                                      net_draft.gateway),
                          "\n");
    if (net_own_dns)
        (void)text_append(text_append(text_append(end, "DNS="), net_draft.dns), "\n");
    fat32_result_t result = net_settings_rewrite(keys, lines);
    if (result != FAT32_OK)
    {
        show_notice(result == FAT32_PERMISSION ? "Only " GUI_APPS "/SETUP.BIN may save them."
                                               : "The network settings cannot be saved.",
                    true);
        return;
    }
    net_settings_read(&net_saved);
    net_draft = net_saved;
    net_own_dns = net_saved.dns[0] != 0;
    show_notice(net_send(NET_RELOAD) ? "Saved. The network uses the new settings now."
                                     : "Saved. The driver reads them when it starts.",
                false);
    gui_refresh();
}

/* Replies of the network driver; messages of other programs are not for Setup. */
static void message(uint32_t sender, const void *data, uint32_t size)
{
    if (sender && sender == display_pid && size >= sizeof(gpu_screens_msg_t) &&
        ((const gpu_screens_msg_t *)data)->type == GPU_MSG_SCREENS)
    {
        const gpu_screens_msg_t *got = data;
        bool changed = !screens_known;
        for (uint32_t i = 0; i < sizeof(screens) && !changed; ++i)
            changed = ((const uint8_t *)got)[i] != ((const uint8_t *)&screens)[i];
        screens = *got;
        screens_known = true;
        if (changed && page == PAGE_DISPLAY && sliding < 0)
        {
            build();
            gui_refresh();
        }
        return;
    }
    if (sender && sender == display_pid && size >= sizeof(gpu_power_msg_t) &&
        ((const gpu_power_msg_t *)data)->type == GPU_MSG_POWER)
    {
        const gpu_power_msg_t *got = data;
        bool changed = !power_known || got->screen_off != power.screen_off || got->dim != power.dim ||
                       got->lid != power.lid || got->rc6 != power.rc6 || got->state != power.state ||
                       got->recover != power.recover || got->hangs != power.hangs || got->recovered != power.recovered;
        power = *got;
        power_dim = power.dim != 0;
        power_rc6 = power.rc6 != 0;
        power_recover = power.recover != 0;
        power_known = true;
        if (changed && page == PAGE_DISPLAY && sliding < 0)
        {
            build();
            gui_refresh();
        }
        return;
    }
    const net_header_t *reply = data;
    if (!sender || sender != net_pid || size < sizeof(*reply) || !reply->id || reply->id > net_last_id)
        return;
    if (reply->type == NET_RENEW)
    {
        show_notice(reply->result == NET_INVALID ? "Only an automatic address can be renewed."
                    : reply->result < 0          ? "The DHCP server cannot be asked now."
                                                 : "Asked the DHCP server again.",
                    reply->result < 0);
        return;
    }
    if (reply->type == NET_STATUS6)
    {
        /* a driver from before IPv6 answers NET_INVALID: no line */
        const net_status6_t *six = data;
        uint32_t before = net_shown();
        net_ipv6[0] = '\0';
        for (uint32_t pass = 0; pass < 2 && reply->result >= 0 && size >= sizeof(*six) && !net_ipv6[0]; ++pass)
            for (uint32_t i = 0; i < six->count && i < NET_ADDRESS6_LIMIT && !net_ipv6[0]; ++i)
                if (six->addresses[i].state == NET_ADDRESS6_PREFERRED && six->addresses[i].automatic == (pass == 0))
                    net_format_ip(&six->addresses[i].address, net_ipv6);
        if (page == PAGE_INTERNET && net_shown() != before)
            gui_refresh();
        return;
    }
    if (reply->type != NET_STATUS && reply->type != NET_RELOAD)
        return;
    if (reply->id == net_status_id)
        net_waiting = false;
    if (reply->result < 0 || size < sizeof(net_status_t))
        return;
    uint32_t before = net_shown();
    net_now = *(const net_status_t *)data;
    net_header_t six = {.type = NET_STATUS6, .id = ++net_last_id};
    (void)app_api->msg_send(net_pid, &six, sizeof(six));
    net_state = 0;
    describe_network();
    if (page == PAGE_INTERNET && net_shown() != before)
        gui_refresh();
}
