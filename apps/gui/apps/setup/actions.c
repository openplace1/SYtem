/* Settings (setup.c): the buttons' actions and a page's defaults. Part of setup.c's translation
   unit: setup.c includes this file where it stands, so its types, state and the helpers above that
   point are in scope. */

/* The defaults of the page shown (README: Setup): its switches, choices and sliders and the
   values of its swatches, fields and buttons. The language, keyboard, time zone, screen size
   and network keep theirs; Ctrl+Z takes it all back as one change. */
static void reset_page(void)
{
    if (page == PAGE_SHORTCUTS)
    {
        shortcuts_defaults();
        chosen_shortcut = 0;
        shortcuts_saved();
        build();
        gui_refresh();
        show_notice("The usual shortcuts are back.", false);
        return;
    }
    if (page == PAGE_SOUND)
    {
        sounds_defaults();
        sounds_saved();
    }
    gui_settings_t usual;
    settings_defaults(&usual);
    build();
    uint8_t *own = (uint8_t *)&gui_settings;
    const uint8_t *from = (const uint8_t *)&usual;
    gui_settings_t before = gui_settings;
    applying_later = true;
    for (int i = 0; i < control_count; ++i)
    {
        const control_t *control = &controls[i];
        if (control->type == CONTROL_CHECK && control->id < FLAG_STARTER && control->id != FLAG_AUTOLOGIN &&
            control->id != FLAG_GLASS_ADVANCED && control->id != FLAG_NO_EFFECTS)
        {
            uint8_t *place = (uint8_t *)flag(control->id);
            if (place >= own && place < own + sizeof(gui_settings))
                *place = from[place - own];
        }
        else if (control->type == CONTROL_RADIO && (i == 0 || controls[i - 1].type != CONTROL_RADIO ||
                                                    controls[i - 1].id != control->id))
        {
            uint8_t group = control->id;
            if (group == GROUP_RESOLUTION || group == GROUP_LANGUAGE || group == GROUP_KEYBOARD ||
                group == GROUP_ZONE || group == GROUP_NET_MODE || group == GROUP_NET_DNS || group == GROUP_SCREENS ||
                group == GROUP_SCREEN_OFF || group == GROUP_LID)
                continue;
            gui_settings_t now = gui_settings;
            gui_settings = usual;
            int value = group_value(group);
            gui_settings = now;
            set_group(group, value);
        }
    }
    switch (page)
    {
    case PAGE_APPEARANCE:
        gui_settings.own_accent = usual.own_accent;
        gui_settings.accent = usual.accent;
        gui_settings.accent_wallpaper = usual.accent_wallpaper;
        gui_settings.evening_theme = usual.evening_theme;
        gui_settings.effects = usual.effects;
        gui_settings.double_click_ms = usual.double_click_ms;
        gui_settings.glass_power = usual.glass_power;
        gui_settings.glass_refract = usual.glass_refract;
        gui_settings.glass_bevel = usual.glass_bevel;
        gui_settings.glass_disperse = usual.glass_disperse;
        gui_settings.glass_shine = usual.glass_shine;
        gui_settings.glass_tinting = usual.glass_tinting;
        gui_settings.glass_bend = usual.glass_bend;
        gui_settings.glass_rainbow = usual.glass_rainbow;
        gui_settings.glass_light = usual.glass_light;
        gui_settings.blur_radius = usual.blur_radius;
        break;
    case PAGE_DESKTOP:
        gui_settings.wall_colors = usual.wall_colors;
        gui_settings.wall_top = usual.wall_top;
        gui_settings.wall_bottom = usual.wall_bottom;
        text_copy(gui_settings.image, usual.image, sizeof(gui_settings.image));
        text_copy(gui_settings.icon_set, usual.icon_set, sizeof(gui_settings.icon_set));
        for (int i = 0; i < 4; ++i)
            gui_settings.corners[i] = usual.corners[i];
        break;
    case PAGE_START:
        text_copy(gui_settings.start_title, usual.start_title, sizeof(gui_settings.start_title));
        break;
    default:
        break;
    }
    applying_later = false;
    /* one change for Ctrl+Z, from what was there before */
    applied_at = app_api->milliseconds() - 2000u;
    saved_settings = before;
    apply();
    show_notice("The defaults of this page are back. Ctrl+Z takes them back.", false);
}

static void action(uint8_t id, const rect_t *area)
{
    switch (id)
    {
    case ACTION_NET_APPLY:
        net_apply();
        break;
    case ACTION_NET_UNDO:
        net_draft = net_saved;
        net_own_dns = net_saved.dns[0] != 0;
        show_notice("The page shows the saved settings again.", false);
        gui_refresh();
        break;
    case ACTION_NET_RENEW:
        if (!net_send(NET_RENEW))
            show_notice("No network driver runs.", true);
        break;
    case ACTION_RECENT_CLEAR:
        gui_recent_clear();
        show_notice("The list of recent files is empty.", false);
        break;
    case ACTION_PAGE_DEFAULTS:
        reset_page();
        break;
    case ACTION_SOUND_PLAY:
    {
        char argument[24];
        text_append(text_append(argument, gui_sound_events[chosen_event]), " test");
        if (!gui_sounds.file[chosen_event][0])
            show_notice("This event has no sound.", false);
        else
            (void)gui_launch(GUI_CHIME, argument);
        break;
    }
    case ACTION_SHORTCUT_ADD:
        adding_shortcut = true;
        build();
        gui_refresh();
        show_notice("Press a letter for Win and the letter (with Shift or Alt if you like); Esc stops.", false);
        break;
    case ACTION_GLASS_RESET:
        gui_settings.glass_power = 100;
        gui_settings.glass_refract = gui_settings.glass_bevel = gui_settings.glass_disperse = GUI_GLASS_UNSET;
        gui_settings.glass_shine = gui_settings.glass_tinting = GUI_GLASS_UNSET;
        gui_settings.glass_bend = gui_settings.glass_light = 2;
        gui_settings.glass_rainbow = 1;
        gui_settings.blur_radius = 3;
        apply();
        break;
    case ACTION_SOUND_TEST:
        test_tone();
        break;
    case ACTION_SOUND_FORGET:
        for (uint32_t i = sound_apps(); i-- > 0;)
            if (!sound_now.apps[i].streams)
            {
                char name[SOUND_NAME_CAPACITY];
                text_copy(name, sound_now.apps[i].name, sizeof(name));
                sound_change(SOUND_SET_FORGET, 0, name);
            }
        break;
    case ACTION_BROWSE:
        browse(area);
        break;
    case ACTION_RESET_START:
        if (gui_confirm("Start menu", "Put back the default Start menu? Your folders and entries go away."))
        {
            (void)app_api->remove(GUI_START_FILE, false);
            gui_notify_files(GUI_START_FILE);
            show_notice("The Start menu is back to the default.", false);
        }
        break;
    case ACTION_UNPIN:
        if (gui_confirm("Taskbar", "Unpin all programs from the taskbar?"))
        {
            (void)app_api->write_file(GUI_PINS_FILE, (const uint8_t *)"", 0);
            gui_notify_files(GUI_PINS_FILE);
            show_notice("No programs are pinned now.", false);
        }
        break;
    case ACTION_FORGET:
        (void)app_api->remove("/GUI/WINDOWS.CFG", false);
        gui_notify_settings();
        show_notice("Windows open in new places again.", false);
        break;
    case ACTION_PREVIEW:
        gui_screensaver();
        break;
    case ACTION_STARTER_ADD:
        add_starter(area);
        break;
    case ACTION_CORNER:
    case ACTION_CORNER + 1:
    case ACTION_CORNER + 2:
    case ACTION_CORNER + 3:
    {
        int corner = id - ACTION_CORNER;
        gui_menu_item_t items[CORNER_ACTIONS];
        for (int i = 0; i < CORNER_ACTIONS; ++i)
            items[i] = (gui_menu_item_t){gui_corner_names[i], gui_settings.corners[corner] == i ? MENU_CHECKED : 0};
        int choice = gui_menu(area->x, area->y + area->h, items, CORNER_ACTIONS);
        if (choice >= 0 && choice != gui_settings.corners[corner])
        {
            gui_settings.corners[corner] = (uint8_t)choice;
            apply();
        }
        break;
    }
    case ACTION_ACCENT:
    {
        uint32_t color = gui_settings.own_accent ? gui_settings.accent : theme->accent;
        if (ui_pick_color("Accent color", &color))
        {
            gui_settings.accent_wallpaper = false;
            gui_settings.own_accent = true;
            gui_settings.accent = color & 0xFFFFFFu;
            apply();
        }
        break;
    }
    case ACTION_START_TITLE:
    {
        char text[24];
        /* An empty field stands for the usual text, so typing does not add to it. */
        text_copy(text, gui_settings.start_title, sizeof(text));
        if (!gui_prompt("Start menu", "Top line (empty: the version):", text, sizeof(gui_settings.start_title)))
            break;
        /* The usual text, or nothing, means the default. */
        bool usual = !text[0] || text_same(text, VERSION_TEXT);
        text_copy(gui_settings.start_title, usual ? "" : text, sizeof(gui_settings.start_title));
        apply();
        break;
    }
    default:
        if (gui_confirm("Settings", "Restore all desktop settings to their defaults?"))
        {
            uint16_t width = gui_settings.width;
            uint16_t height = gui_settings.height;
            (void)app_api->remove(GUI_SETUP_FILE, false);
            settings_load();
            if (gui_settings.width != width || gui_settings.height != height)
            {
                keep_width = width;
                keep_height = height;
                keep_pending = true;
                keep_time = app_api->milliseconds();
            }
            apply();
        }
        break;
    }
}

/* Drawing */

/* The chosen page's pill flows to the next one like a drop: its front edge leads */
#define PAGE_FLOW_MS 380u
static int page_from = -1;
static uint32_t page_flow_at;
