/* Settings (setup.c): searching the pages and building the page shown. Part of setup.c's
   translation unit: setup.c includes this file where it stands, so its types, state and the helpers
   above that point are in scope. */

/* Letters folded for the search: ASCII and the Polish capitals become small */
static void fold(char *out, const char *text, unsigned capacity)
{
    unsigned at = 0;
    for (const unsigned char *c = (const unsigned char *)text; *c && at + 2 < capacity; ++c)
    {
        unsigned char a = c[0], b = c[1];
        if (a >= 'A' && a <= 'Z')
            out[at++] = (char)(a - 'A' + 'a');
        else if ((a == 0xC4 && (b == 0x84 || b == 0x86 || b == 0x98)) ||
                 (a == 0xC5 && (b == 0x81 || b == 0x83 || b == 0x9A || b == 0xB9 || b == 0xBB)))
        {
            out[at++] = (char)a;
            out[at++] = (char)(b + 1);
            ++c;
        }
        else if (a == 0xC3 && b == 0x93) /* Ó */
        {
            out[at++] = (char)a;
            out[at++] = (char)0xB3;
            ++c;
        }
        else
            out[at++] = (char)a;
    }
    out[at] = '\0';
}

/* Where the search is in text (bytes), or -1 */
static int found_at(const char *text, const char *wanted)
{
    char a[160], b[FIND_CAPACITY + 8];
    fold(a, text, sizeof(a));
    fold(b, wanted, sizeof(b));
    if (!b[0])
        return -1;
    for (int at = 0; a[at]; ++at)
    {
        int i = 0;
        while (b[i] && a[at + i] == b[i])
            ++i;
        if (!b[i])
            return at;
    }
    return -1;
}

static void build(void);

/* Every page is built once, and what it holds that matches is kept */
static void search_pages(void)
{
    int saved_page = page, saved_scroll = scroll_y;
    finding = false;
    found_count = 0;
    for (int p = 0; p < PAGE_COUNT && found_count < FOUND_LIMIT; ++p)
    {
        page = p;
        scroll_y = 0;
        build();
        const char *section = "";
        for (int i = 0; i < control_count && found_count < FOUND_LIMIT; ++i)
        {
            const control_t *control = &controls[i];
            if (control->type == CONTROL_HEADING && control->label)
                section = control->label;
            bool kind = control->type == CONTROL_HEADING || control->type == CONTROL_CHECK ||
                        control->type == CONTROL_RADIO || control->type == CONTROL_BUTTON ||
                        control->type == CONTROL_SLIDER || control->type == CONTROL_STEPPER;
            if (!kind || !control->label || found_at(control->label, find) < 0)
                continue;
            /* a choice that is there twice (Automatic) is one result for each place */
            text_copy(found[found_count].label, control->label, sizeof(found[0].label));
            char *out = text_append(text_append(found[found_count].where, tr(category_names[category_of(p)])),
                                    " \xE2\x80\xBA ");
            out = text_append(out, tr(page_names[p]));
            if (section[0] && control->type != CONTROL_HEADING)
                text_append(text_append(out, " \xE2\x80\xBA "), section); /* › */
            found[found_count].page = (int8_t)p;
            found[found_count].type = control->type;
            found[found_count].id = control->id;
            found[found_count].value = control->value;
            ++found_count;
        }
    }
    page = saved_page;
    scroll_y = saved_scroll;
    finding = true;
    found_stale = false;
}

static void build_found(void)
{
    if (found_stale)
        return; /* search_pages runs before the next paint */
    if (!found_count)
    {
        text_line("Nothing found.");
        return;
    }
    for (int i = 0; i < found_count; ++i)
    {
        control_t *control = add(CONTROL_RESULT, (uint8_t)i, 0, 0, build_width, 2 * FONT_HEIGHT + 14);
        control->label = found[i].label;
        control->detail = found[i].where;
    }
}

/* Restore the defaults of this page, at its end (reset_page) */
static int evening_choice(void);

static void page_defaults_button(void)
{
    heading("This page");
    button(ACTION_PAGE_DEFAULTS, "Restore the defaults of this page");
}

static void build(void)
{
    static const char *themes[16];
    static const char *resolutions[8];
    static const char *const wallpapers[] = {"Gradient", "One color", "Picture"};
    static const char *const fits[] = {"Stretch", "Center", "Tile", "Fill", "Fit"};
    static const char *const slideshows[] = {"Never", "1 minute", "5 minutes", "15 minutes", "30 minutes",
                                             "1 hour"};
    static const char *const spacings[] = {"Compact", "Normal", "Wide"};
    static const char *const sides[] = {"Bottom", "Top"};
    static const char *const panel_sizes[PANEL_SIZES] = {"Small", "Normal", "Large", "Extra large"};
    static const char *const panel_styles[] = {"Floating", "Flat"};
    static const char *const icon_sides[] = {"Left side", "Right side"};
    static const char *const flows[] = {"Down columns", "Along rows"};
    static const char *const orders[] = {"By name", "By type"};
    static const char *const middles[] = {"Closes its windows", "Opens another window"};
    static const char *const wheels[] = {"Normal", "Fast", "Faster"};
    static const char *const dates[] = {"2026-10-19", "19.10.2026", "10/19/2026", "Mon 19 Oct"};
    static const char *const savers[] = {"None", "Stars", "Lines", "Bubbles", "Clock"};
    static const char *const saver_waits[] = {"1 minute", "3 minutes", "5 minutes", "10 minutes", "15 minutes",
                                              "30 minutes"};
    static const char *const corner_places[4] = {"Top left", "Top right", "Bottom left", "Bottom right"};
    static char corner_labels[4][48];
    static const char *const text_programs[] = {"Notepad", "Viewer"};
    static const char *const picture_programs[] = {"Viewer", "Paint"};
    static const char *const other_programs[] = {"Viewer", "Notepad"};
    static const char *const net_modes[] = {"Automatic (DHCP)", "Fixed address"};
    static const char *const dns_modes[] = {"From the DHCP server", "These servers"};
    static const char *const glass_qualities[] = {"Automatic", "Full", "Medium", "Simple"};
    static const char *const glass_tints[] = {"Automatic", "Light", "Dark"};
    static const char *const bar_colors[] = {"Like the theme", "Like the wallpaper", "Always dark"};
    static const char *const anim_speeds[] = {"Off", "Slow", "Normal", "Fast"};
    static const char *const zooms[GUI_ZOOM_STEPS] = {"Off", "150%", "200%", "300%", "400%"};
    static const char *const filters[GUI_FILTERS] = {"True colors", "Inverted", "Grayscale", "Night light"};
    static const char *const screen_modes[GPU_SCREENS_MODES] = {"Both screens", "Second screen only",
                                                                "Laptop screen only", "Extend the desktop",
                                                                "Extend to the left"};
    for (unsigned i = 0; i < gui_theme_count && i < 16; ++i)
        themes[i] = gui_themes[i].name;
    for (unsigned i = 0; i < gui_resolution_count && i < 8; ++i)
        resolutions[i] = resolution_labels[i];
    rect_t area = pane();
    control_count = 0;
    build_x = area.x + 20;
    build_y = area.y + 4 - scroll_y;
    build_width = area.w - 40;
    if (finding)
    {
        build_found();
        content_height = build_y + scroll_y - area.y + 8;
        return;
    }
    switch (page)
    {
    case PAGE_DISPLAY:
        heading("Screen resolution");
        if (fixed_screen())
        {
            /* The firmware's framebuffer, or GPU.DRV's native mode: the desktop keeps its size */
            static char line[160];
            char *at = text_append(line, tr("This screen keeps the size its firmware or graphics driver gives it: "));
            at = text_append_number(at, screen_size.width);
            at = text_append_number(text_append(at, " x "), screen_size.height);
            (void)text_append(at, ".");
            text_line(line);
        }
        else
        {
            radios(GROUP_RESOLUTION, resolutions, (int)gui_resolution_count, 130);
            text_line("A new resolution goes back by itself after 15 seconds unless you keep it.");
        }
        if (screens_known)
        {
            heading("Second screen");
            screens_lines();
            radios(GROUP_SCREENS, screen_modes, GPU_SCREENS_MODES, 190);
            text_line(screens.mode == GPU_SCREENS_EXTEND
                          ? "One desktop over both screens: the monitor is right of the laptop's screen, the taskbar stays on the laptop's. Win+Shift+Left and Right move a window to the other screen."
                      : screens.mode == GPU_SCREENS_EXTEND_LEFT
                          ? "One desktop over both screens: the monitor is left of the laptop's screen, the taskbar stays on the laptop's. Win+Shift+Left and Right move a window to the other screen."
                      : screens.mode == GPU_SCREENS_EXTERNAL
                          ? "Only the monitor shows the desktop, at its own resolution; the laptop's screen is off."
                          : "The monitor shows the desktop at its own resolution, with bars where the shapes differ.");
        }
        if (power_known)
        {
            static const char *const screen_off_names[7] = {"Never",      "1 minute",   "2 minutes", "5 minutes",
                                                            "10 minutes", "15 minutes", "30 minutes"};
            static const char *const lid_names[GPU_LID_ACTIONS] = {"Turn the laptop's screen off", "Do nothing"};
            heading("Power saving");
            power_lines();
            text_line("Turn the screens off after this long without the keyboard or mouse:");
            radios(GROUP_SCREEN_OFF, screen_off_names, 7, 120);
            check(FLAG_POWER_DIM, "Dim the screen on battery");
            text_line("When the lid is closed:");
            radios(GROUP_LID, lid_names, GPU_LID_ACTIONS, 220);
            check(FLAG_POWER_RC6, "Let the GPU sleep while it is idle (RC6)");
            text_line("RC6 is experimental on this GPU: if the GPU stops answering, the system draws with the processor until the next start.");
            check(FLAG_POWER_RECOVER, "Start the GPU again after it hangs");
            text_line("After a hang the GPU is reset and tried again up to three times; meanwhile the processor draws.");
        }
        heading("All settings");
        button(ACTION_DEFAULTS, "Restore the defaults");
        break;
    case PAGE_APPEARANCE:
        heading("Colors");
        radios(GROUP_THEME, themes, (int)gui_theme_count, 150);
        if (evening_choice() >= 0)
        {
            check(FLAG_EVENING, "Dark theme in the evening");
            text_line("In the hours of the night light, 20:00 to 7:00 unless NIGHTFROM and NIGHTTO say "
                      "otherwise, windows take the Dark theme by themselves.");
        }
        heading("Accent color");
        swatches(SWATCH_ACCENT);
        button(ACTION_ACCENT, "Other color...");
        text_line("The accent colors buttons, selections, the Start button and title bars.");
        heading("Terminal colors");
        radios(GROUP_TERMINAL, gui_terminal_names, (int)gui_terminal_count, 120);
        heading("Liquid Glass");
        (void)add(CONTROL_PREVIEW, 0, 0, 0, build_width, PREVIEW_H);
        build_y += 6;
        check(FLAG_LIQUID_GLASS, "Liquid Glass");
        text_line("Panels, Start, menus and buttons bend what is below them like a lens, split colors a "
                  "little at the edge and catch the light. Off, they are frosted glass.");
        if (gui_settings.glass_lens && gui_settings.effects)
        {
            slider(SLIDER_GLASS_POWER, "Power", build_width);
            check(FLAG_GLASS_ADVANCED, "Advanced");
            if (glass_advanced)
            {
                slider(SLIDER_GLASS_REFRACT, "Refraction", build_width);
                slider(SLIDER_GLASS_BEVEL, "Edge width", build_width);
                slider(SLIDER_GLASS_DISPERSE, "Dispersion", build_width);
                slider(SLIDER_GLASS_SHINE, "Edge light", build_width);
                slider(SLIDER_GLASS_TINTING, "Tint", build_width);
                button(ACTION_GLASS_RESET, "Restore the glass defaults");
            }
            heading("Glass quality");
            radios(GROUP_GLASS_QUALITY, glass_qualities, 4, 120);
            text_line("Full glass splits colors at its edge; Medium leaves them out, Simple only blurs. "
                      "Automatic lowers the quality when frames take too long.");
        }
        heading("Blur");
        check(FLAG_BLUR, "Blur what is behind glass");
        if (gui_settings.blur && gui_settings.effects)
            slider(SLIDER_BLUR_RADIUS, "Radius", build_width);
        text_line("Blur works with Liquid Glass off too. Without it, glass shows what is below sharp.");
        heading("Glass tint");
        radios(GROUP_GLASS_TINT, glass_tints, 3, 120);
        text_line("Automatic makes the taskbar and Start dark over dark pictures and light over light ones.");
        text_line("This works when the taskbar colors are Like the wallpaper (Settings, Taskbar).");
        heading("Effects");
        check(FLAG_NO_EFFECTS, "No effects");
        text_line("Solid panels and menus without glass or blur, the fastest drawing. Animations stay.");
        check(FLAG_GLASS_REDUCE, "Reduce transparency and motion");
        heading("Animation speed");
        radios(GROUP_ANIM_SPEED, anim_speeds, 4, 120);
        text_line("Windows open from where they were started and shrink into the taskbar, lists glide "
                  "and tab pages slide in. Off, or with less motion, everything is at once where it goes.");
        check(FLAG_SHOW_FPS, "Show frame counter");
        heading("Mouse");
        (void)add(CONTROL_STEPPER, 0, 0, "Double click speed", build_width, ROW + 4);
        text_line("Shorter times need faster clicks.");
        check(FLAG_SWAP_BUTTONS, "Swap the left and right buttons");
        check(FLAG_LARGE_CURSOR, "Large pointer");
        check(FLAG_HIDE_TYPING, "Hide the pointer while typing");
        heading("Mouse wheel");
        radios(GROUP_WHEEL, wheels, 3, 120);
        page_defaults_button();
        break;
    case PAGE_DESKTOP:
        heading("Wallpaper");
        radios(GROUP_WALLPAPER, wallpapers, 3, 120);
        if (gui_settings.wallpaper != WALLPAPER_IMAGE)
            swatches(gui_settings.wallpaper == WALLPAPER_GRADIENT ? SWATCH_GRADIENT : SWATCH_SOLID);
        if (gui_settings.wallpaper == WALLPAPER_IMAGE)
        {
            gallery_cells();
            build_y += 2;
            (void)add(CONTROL_FIELD, 0, 0, "Picture", build_width - 100 > 120 ? build_width - 100 : 120, ROW + 2);
            build_y -= ROW + 2;
            build_x += build_width - 92 > 128 ? build_width - 92 : 128;
            (void)add(CONTROL_BUTTON, ACTION_BROWSE, 0, "Browse", 84, ROW + 2);
            build_x = area.x + 20;
            build_y += 6;
            text_line("Pictures are 24- or 32-bit BMP files.");
            heading("Fit");
            radios(GROUP_FIT, fits, 5, 120);
            if (gui_settings.fit != FIT_STRETCH && gui_settings.fit != FIT_FILL)
            {
                text_line("Color beside the picture:");
                swatches(SWATCH_SOLID);
            }
            heading("Slideshow");
            radios(GROUP_SLIDESHOW, slideshows, 6, 120);
            check(FLAG_SHUFFLE, "In random order");
            text_line("The slideshow goes through the pictures in the folder of the chosen one. "
                      "Next picture in the menu of the desktop moves on at once.");
        }
        check(FLAG_WATERMARK, "SYtem name in the corner");
        check(FLAG_DESK_CLOCK, "Large clock on the desktop");
        heading("Icons");
        check(FLAG_SHOW_ICONS, "Show icons on the desktop");
        icon_sets_list();
        if (icon_set_count > 0)
        {
            text_line("Icon set (a folder of /GUI/Icons; what it lacks is drawn as usual):");
            radios(GROUP_ICON_SET, icon_set_list, 1 + icon_set_count, 120);
        }
        radios(GROUP_SPACING, spacings, 3, 120);
        check(FLAG_GRID, "Icons snap to a grid");
        text_line("Without the grid, icons stay where they are dropped.");
        check(FLAG_SINGLE_CLICK, "Open icons with one click");
        text_line("With one click, Shift+click and Ctrl+click only select.");
        heading("Icon layout");
        radios(GROUP_ICON_SIDE, icon_sides, 2, 150);
        radios(GROUP_ICON_FLOW, flows, 2, 150);
        check(FLAG_ICON_KEEP, "Keep icons arranged");
        radios(GROUP_ICON_ORDER, orders, 2, 150);
        check(FLAG_ICON_LOCK, "Lock icon positions");
        text_line("Ctrl+arrows move the selected icons; Ctrl+Z takes a move back.");
        heading("Screen saver");
        radios(GROUP_SAVER, savers, 5, 120);
        if (gui_settings.screensaver != SAVER_NONE)
        {
            text_line("Starts when the mouse and keyboard rest for:");
            radios(GROUP_SAVER_WAIT, saver_waits, SAVER_WAITS, 120);
            check(FLAG_SAVER_LOCK, "Lock the screen when the screen saver starts");
            button(ACTION_PREVIEW, "Preview");
        }
        heading("Hot corners");
        text_line("Moving the pointer into a corner of the screen can do something at once:");
        for (int i = 0; i < 4; ++i)
        {
            char *end = text_append(text_append(corner_labels[i], corner_places[i]), ": ");
            (void)text_append(end, gui_corner_names[gui_settings.corners[i] % CORNER_ACTIONS]);
            button((uint8_t)(ACTION_CORNER + i), corner_labels[i]);
        }
        page_defaults_button();
        break;
    case PAGE_PROGRAMS:
        heading("Text files open in");
        radios(GROUP_OPEN_TEXT, text_programs, 2, 150);
        heading("Pictures open in");
        radios(GROUP_OPEN_PICTURES, picture_programs, 2, 150);
        heading("Other files open in");
        radios(GROUP_OPEN_OTHER, other_programs, 2, 150);
        text_line("This counts for the desktop, Files, Start, Run and shortcuts. The right button in "
                  "Files still offers the other programs.");
        heading("Start with the desktop");
        starters_load();
        if (!starter_count)
            text_line("No programs start with the desktop.");
        for (unsigned i = 0; i < starter_count; ++i)
            (void)add(CONTROL_CHECK, (uint8_t)(FLAG_STARTER + i), 0, starter_labels[i], build_width, ROW);
        button(ACTION_STARTER_ADD, "Add a program...");
        page_defaults_button();
        break;
    case PAGE_TASKBAR:
        heading("Style");
        radios(GROUP_PANEL_STYLE, panel_styles, 2, 130);
        if (gui_settings.panel_flat)
            text_line("One flat bar of liquid glass along the screen edge: a square Start, the search field, the "
                      "programs and the clock with Show the desktop at the very end. A line under a program's icon "
                      "shows that it runs; the window in front has a lit cell. Start, the search and quick settings "
                      "open against the bar.");
        else
            text_line("The taskbar floats over the screen edge in four rounded parts of frosted glass: Start, "
                      "the search, the programs in the middle and the clock with the sound and Show the desktop. "
                      "A line under a program's icon shows that it runs; a longer one marks the window in front.");
        heading("Size");
        radios(GROUP_PANEL_SIZE, panel_sizes, PANEL_SIZES, 130);
        heading("Position");
        radios(GROUP_TASKBAR, sides, 2, 130);
        heading("Colors");
        radios(GROUP_BAR_COLORS, bar_colors, 3, 170);
        text_line("The taskbar, Start and menus: light with a light theme and dark with a dark one, "
                  "light or dark like the picture below them, or always dark.");
        check(FLAG_AUTOHIDE, "Hide automatically");
        heading("Clock");
        check(FLAG_CLOCK, "Show the clock");
        check(FLAG_SECONDS, "Seconds");
        check(FLAG_DATE, "Date under the time");
        check(FLAG_CLOCK_12H, "12-hour clock with AM and PM");
        radios(GROUP_DATE_FORMAT, dates, 4, 130);
        heading("Middle click on a program");
        radios(GROUP_TASK_MIDDLE, middles, 2, 170);
        heading("Pinned programs");
        text_line("Drop programs on the taskbar to pin them. Win+1 to Win+9 bring up the first nine; with "
                  "Shift they open a new window.");
        button(ACTION_UNPIN, "Unpin all");
        heading("Battery");
        check(FLAG_BATTERY_ICON, "Battery beside the clock");
        check(FLAG_BATTERY_OFF, "Shut down at 3% so that no work is cut off");
        text_line(battery_line());
        page_defaults_button();
        break;
    case PAGE_SOUND:
        sound_ask(false);
        heading("Volume");
        if (sound_state == SOUND_NO_DRIVER)
            text_line("No sound driver runs. Type driver start sound at the system shell prompt, or start it "
                      "in Drivers.");
        else if (sound_state)
            text_line("The sound driver does not answer.");
        else
        {
            slider(0, "All sound", build_width);
            check(FLAG_SOUND_OFF, "Sound off");
            button(ACTION_SOUND_TEST, "Play a test sound");
            heading("Programs");
            if (!sound_apps())
                text_line("Programs show up here once they play sound.");
            for (uint32_t i = 0; i < sound_apps(); ++i)
            {
                slider((uint8_t)(1 + i), sound_now.apps[i].name, build_width - 70);
                check_beside((uint8_t)(FLAG_APP_OFF + i), "Off", 62);
            }
            if (sound_apps())
                button(ACTION_SOUND_FORGET, "Forget programs that do not play");
            text_line("The volume of a program counts with the volume of all sound; the sound driver keeps "
                      "them for the next start.");
        }
        sounds_read_once();
        heading("System sounds");
        check(FLAG_SYSTEM_SOUNDS, "Play system sounds");
        text_line("Choose an event, then its sound. /GUI/SOUNDS.CFG keeps the choices, /GUI/Sounds the WAV files.");
        radios(GROUP_SOUND_EVENT, gui_sound_event_names, GUI_SOUND_EVENTS, 260);
        build_y += 4;
        radios(GROUP_SOUND_FILE, sound_file_list, 1 + sound_file_count, 130);
        if (gui_sounds.file[chosen_event][0] && group_value(GROUP_SOUND_FILE) < 0)
            value_line("Plays", gui_sounds.file[chosen_event]);
        button(ACTION_SOUND_PLAY, "Play");
        heading("Taskbar");
        check(FLAG_VOLUME_ICON, "Speaker beside the clock");
        text_line("A click on it opens the volume; the wheel over it turns the volume, the middle button "
                  "turns the sound off.");
        page_defaults_button();
        break;
    case PAGE_START:
        heading("Menu");
        check(FLAG_SMALL_START, "Small icons");
        check(FLAG_START_WIDE, "Wide menu");
        text_line("Wide menus have six columns of pinned programs; small icons fit more rows.");
        text_line("Drop programs and files on Start or into its folders. Typing in Start searches.");
        text_line("The right button makes, renames and deletes folders.");
        button(ACTION_RESET_START, "Restore the default menu");
        heading("Recent");
        check(FLAG_RECENT, "Show recently opened files and programs");
        button(ACTION_RECENT_CLEAR, "Clear the list");
        text_line("Files, folders and programs opened from the desktop, Files, Start and Run are kept in "
                  "/GUI/RECENT.CFG; Start shows the newest under Pinned.");
        page_defaults_button();
        break;
    case PAGE_WINDOWS:
        heading("Placement");
        check(FLAG_SNAP, "Snap to screen edges, halves and corners");
        check(FLAG_REMEMBER, "Open where they were closed");
        button(ACTION_FORGET, "Forget window places");
        heading("Look");
        check(FLAG_SHADOWS, "Shadows under windows");
        check(FLAG_GLASS_TERMINAL, "Terminal windows of frosted glass");
        text_line("Windows have rounded corners and no title bar: the icon, the name and the menus "
                  "float in the capsule at the top left, the buttons in the capsule at the right. A "
                  "double click on the top row maximizes the window.");
        text_line("The right button on the top row or Alt+Space opens the window menu: move and size "
                  "with the keyboard, roll up or keep the window on top.");
        heading("Clipboard");
        check(FLAG_CLIP_HISTORY, "Keep the last copied texts for Win+V");
        text_line("The history stays in memory only and is gone after logging out.");
        page_defaults_button();
        break;
    case PAGE_ACCESS:
        heading("Magnifier");
        radios(GROUP_ZOOM, zooms, GUI_ZOOM_STEPS, 90);
        check(FLAG_SMOOTH_ZOOM, "Smooth magnified edges");
        text_line("The picture grows around the pointer and follows it. Win+Plus magnifies more, Win+Minus "
                  "less and Win+Esc ends it until the next login; this choice is the magnifier at login.");
        heading("Colors");
        radios(GROUP_COLOR_FILTER, filters, GUI_FILTERS, 120);
        text_line("The filter changes the whole screen; screenshots keep the true colors. Night light takes "
                  "away some blue for the evening.");
        check(FLAG_NIGHT_AUTO, "Night light in the evening");
        text_line("With True colors chosen, the night light comes on by itself from 20:00 to 7:00 "
                  "(the NIGHTFROM and NIGHTTO keys of /GUI/SETUP.CFG change the hours).");
        check(FLAG_CONTRAST, "High contrast theme");
        text_line("Black windows, white text and yellow selections. Off, the theme from before comes back.");
        heading("Pointer and motion");
        check(FLAG_LARGE_CURSOR, "Large pointer");
        check(FLAG_HIDE_TYPING, "Hide the pointer while typing");
        check(FLAG_GLASS_REDUCE, "Reduce transparency and motion");
        heading("Animation speed");
        radios(GROUP_ANIM_SPEED, anim_speeds, 4, 120);
        page_defaults_button();
        break;
    case PAGE_LOG:
    {
        /* the newest lines first, read anew each time the page is built */
        static char log_text[LOG_CAPACITY + 1];
        int32_t size = app_api->version >= 18 ? app_api->log(LOG_READ, (uintptr_t)log_text, LOG_CAPACITY) : -1;
        heading("System log");
        text_line("Programs write here when a data file is missing or broken (they go on with the defaults), "
                  "and other notes. The log command shows it too; /SYSTEM/LOG.TXT keeps it.");
        heading("Newest lines");
        if (size <= 0)
        {
            text_line("The log is empty.");
            break;
        }
        log_text[size] = '\0';
        int shown = 0;
        for (int end = size; end > 0 && shown < 40;)
        {
            int start = end - 1;
            if (log_text[start] == '\n')
                log_text[start--] = '\0';
            while (start > 0 && log_text[start - 1] != '\n')
                --start;
            if (log_text[start])
            {
                text_line(log_text + start);
                ++shown;
            }
            end = start;
        }
        break;
    }
    case PAGE_REGION:
    {
        static const char *const keyboards[] = {"US", "Polish (programmer's)"};
        static const char *zones[32];
        unsigned zone_count = region_zone_count() < 32 ? region_zone_count() : 32;
        for (unsigned i = 0; i < zone_count; ++i)
            zones[i] = region_zone_name(i);
        account_info_t self;
        bool accounts = app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&self, 0, 0) == 1;
        heading("Language");
        static const char *languages[REGION_LANGUAGE_COUNT];
        for (unsigned i = 0; i < REGION_LANGUAGE_COUNT; ++i)
            languages[i] = region_language_name(i);
        radios(GROUP_LANGUAGE, languages, (int)REGION_LANGUAGE_COUNT, 110);
        /* each language is named in itself, whatever the language of the rest */
        for (unsigned i = 0; i < REGION_LANGUAGE_COUNT && control_count >= (int)REGION_LANGUAGE_COUNT; ++i)
            controls[control_count - REGION_LANGUAGE_COUNT + i].label = languages[i];
        heading("Keyboard");
        radios(GROUP_KEYBOARD, keyboards, 2, 190);
        text_line("With the Polish layout, right Alt and a letter give \xC4\x85 \xC4\x87 \xC4\x99 \xC5\x82 "
                  "\xC5\x84 \xC3\xB3 \xC5\x9B \xC5\xBA \xC5\xBC.");
        heading("Time zone");
        radios(GROUP_ZONE, zones, (int)zone_count, 170);
        text_line("Summer time changes by itself. The computer's clock keeps UTC.");
        heading("Date format");
        radios(GROUP_DATE_FORMAT, dates, 4, 130);
        if (accounts && self.admin)
        {
            heading("Sign in");
            check(FLAG_AUTOLOGIN, "Sign in automatically to this account");
            text_line("The desktop then opens without the login screen once after the start; after Log out "
                      "the login screen asks again.");
        }
        else if (accounts)
            text_line("Only an administrator may change the language, keyboard and time zone.");
        break;
    }
    case PAGE_INTERNET:
        net_prepare();
        heading("Connection");
        if (net_state == NET_NO_DRIVER)
            text_line("No network driver runs. Type driver start net at the system shell prompt.");
        else if (net_state == NET_TIMEOUT)
            text_line("The network driver does not answer.");
        else if (net_state)
            text_line("Asking the network driver...");
        else
        {
            value_line("Card", net_card);
            value_line("Address", net_address);
            if (net_ipv6[0])
                value_line("IPv6 address", net_ipv6);
            if (net_server[0])
                value_line("DHCP server", net_server);
            value_line("Gateway", net_gateway);
            value_line("DNS servers", net_dns);
            value_line("MAC address", net_mac);
            value_line("Traffic", net_traffic);
            if (net_now.dhcp)
                button(ACTION_NET_RENEW, "Renew the address");
        }
        heading("Address");
        radios(GROUP_NET_MODE, net_modes, 2, 200);
        if (!net_draft.dhcp)
        {
            field(FIELD_ADDRESS, "Address");
            field(FIELD_GATEWAY, "Gateway");
            text_line("The address ends with the bits of its network, such as 10.0.2.20/24.");
        }
        heading("DNS servers");
        radios(GROUP_NET_DNS, dns_modes, 2, 200);
        if (net_own_dns)
        {
            field(FIELD_DNS, "Servers");
            text_line("One or two, joined by a comma; a port may follow a colon: 10.0.2.3,1.1.1.1:53.");
        }
        build_y += 8;
        button(ACTION_NET_APPLY, "Apply");
        button_beside(ACTION_NET_UNDO, "Undo changes");
        text_line("Changes count only after Apply. Open connections end when the address changes.");
        heading("Remote access");
        check(FLAG_REMOTE, "Let another computer of this network control this one");
        text_line("A window shows the address and a code of six digits. Only a computer of the local network "
                  "that knows the code can connect; it sees the screen, uses the keyboard and the mouse, runs "
                  "commands and copies files. Close the window to end it.");
        break;
    default:
    {
        if (!shortcuts_read)
        {
            shortcuts_read = true;
            shortcuts_load();
        }
        if (chosen_shortcut >= (int)gui_shortcut_count)
            chosen_shortcut = 0;
        heading("Shortcuts with Win");
        text_line("Choose a shortcut, then what it does below. /GUI/KEYS.CFG keeps them.");
        for (unsigned i = 0; i < gui_shortcut_count; ++i)
        {
            const gui_shortcut_t *s = &gui_shortcuts[i];
            char *end = shortcut_labels[i];
            shortcut_name(s, end);
            end = text_append(text_append(end + text_length(end), "  "),
                              s->action == SHORTCUT_PROGRAM ? s->program : tr(gui_shortcut_names[s->action]));
            shortcut_list[i] = shortcut_labels[i];
        }
        radios(GROUP_SHORTCUT, shortcut_list, (int)gui_shortcut_count, 300);
        build_y += 4;
        button(ACTION_SHORTCUT_ADD, adding_shortcut ? "Press a letter..." : "Add a shortcut");
        if (gui_shortcut_count)
        {
            heading("What the chosen shortcut does");
            radios(GROUP_SHORTCUT_ACTION, gui_shortcut_names, SHORTCUT_PROGRAM, 260);
            if (gui_shortcuts[chosen_shortcut].action == SHORTCUT_PROGRAM)
                value_line("Starts", gui_shortcuts[chosen_shortcut].program);
            text_line("A program of your own goes into /GUI/KEYS.CFG with its whole path.");
        }
        page_defaults_button();
        heading("Other keys");
        keys_line("Alt+Tab", "Switch windows (Shift: back)");
        keys_line("Alt+F4", "Close the window");
        keys_line("Win, Ctrl+Esc", "Start menu");
        keys_line("Ctrl+Shift+Esc", "Tasks");
        keys_line("Win+1 ... Win+9", "Pinned programs");
        keys_line("Win+Up, Win+Down", "Maximize, restore");
        keys_line("Win+Left, Right", "Left or right half");
        keys_line("Win+Up/Down on half", "Top or bottom quarter");
        keys_line("Win+Shift+Up", "Full height");
        keys_line("Win+Home", "Minimize the others");
        keys_line("Alt+Space", "Window menu");
        keys_line("Alt+drag", "Move a window");
        keys_line("Alt+right drag", "Resize a window");
        keys_line("Double click title", "Maximize (Windows page)");
        keys_line("Middle click title", "Send the window back");
        keys_line("F2, Delete, F5", "Rename, delete, refresh");
        keys_line("Ctrl+C, X, V, A", "Copy, cut, paste, all");
        keys_line("Ctrl+drag", "Copy instead of move");
        keys_line("Ctrl+arrows", "Move desktop icons");
        keys_line("Ctrl+Z", "Take an icon move back");
        break;
    }
    }
    content_height = build_y + scroll_y - area.y + 8;
}
