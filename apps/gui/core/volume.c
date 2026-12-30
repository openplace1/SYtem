#include "ui.h"
#include "sound/client.h"

/* /GUI/Core/Volume.bin: the volume window that the speaker of the taskbar opens, over the
   speaker; the argument is the speaker's place across the screen. It sets the master volume,
   turns all sound off, and sets the volume of each program that plays now or played before;
   Setup's Sound page has the rest. A click outside closes it. */

#define WIDTH 280
#define MARGIN 12
#define ROW 30
#define NAME_W 92
#define PERCENT_W 40
#define SHOWN_APPS 8

static ui_widget_t widgets[8 + 3 * SHOWN_APPS];
static sound_status_t status;
static ui_widget_t *master;
static ui_widget_t *master_text;
static ui_widget_t *muted;
static ui_widget_t *app_sliders[SHOWN_APPS];
static ui_widget_t *app_texts[SHOWN_APPS];
static char app_names[SHOWN_APPS][SOUND_NAME_CAPACITY];
static char percents[SHOWN_APPS + 1][8];
static unsigned app_count;

static void percent(unsigned index, ui_widget_t *label, uint32_t value)
{
    (void)text_append(text_append_number(percents[index], value), "%");
    ui_set_text(label, percents[index]);
}

static void apply(void)
{
    ui_set_value(master, (int)status.master);
    percent(0, master_text, status.master);
    ui_set_value(muted, status.muted != 0);
}

static void master_changed(ui_widget_t *widget)
{
    if (sound_set(SOUND_SET_MASTER, (uint32_t)widget->value, "", &status, gui_defer) == 0)
        percent(0, master_text, status.master);
}

static void mute_changed(ui_widget_t *widget)
{
    (void)sound_set(SOUND_SET_MUTE, (uint32_t)widget->value, "", &status, gui_defer);
}

static void app_changed(ui_widget_t *widget)
{
    unsigned index = (unsigned)widget->id;
    if (index < app_count &&
        sound_set(SOUND_SET_APP_VOLUME, (uint32_t)widget->value, app_names[index], &status, gui_defer) == 0)
        percent(index + 1, app_texts[index], (uint32_t)widget->value);
}

static void settings_clicked(ui_widget_t *widget)
{
    (void)widget;
    (void)gui_launch(GUI_SETUP, "sound");
    gui_quit();
}

static void close_window(void)
{
    gui_quit();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == 27)
        gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    bool here = sound_status(&status, gui_defer) == 0;
    /* Programs that play now come first, then the ones remembered */
    for (int playing = 1; here && playing >= 0; --playing)
        for (uint32_t i = 0; i < status.count && i < SOUND_APP_LIMIT && app_count < SHOWN_APPS; ++i)
            if ((status.apps[i].streams != 0) == (playing != 0))
                text_copy(app_names[app_count++], status.apps[i].name, SOUND_NAME_CAPACITY);
    int height = MARGIN + ROW * 2 + (app_count ? 8 + ROW * (int)app_count : 0) + 8 + UI_ROW + MARGIN;
    if (!here)
        height = MARGIN + ROW + 8 + UI_ROW + MARGIN;
    gui_info_t info;
    app_api->gui_info(&info);
    uint32_t anchor = info.width / 2;
    const char *argument = text_arguments();
    if (argument)
        (void)text_parse_number(argument, &anchor);
    int x = gui_panel_popup_x((int)info.width, (int)anchor, WIDTH);
    int y = gui_panel_popup_y((int)info.height, height);
    gui_spec_t spec = {.title = "Volume",
                       .width = WIDTH,
                       .height = height,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | gui_panel_popup_flags(),
                       .x = x,
                       .y = y};
    if (!gui_open(&spec))
        return 1;
    /* it grows out of the round speaker of the taskbar, centered at the anchor */
    int pill = gui_panel_pill(), speaker = gui_panel_flat() ? pill * 4 / 5 : pill;
    gui_set_anchor(gui_panel_on_screen((int)info.height,
                                       (rect_t){(int)anchor - speaker / 2, gui_panel_gap(), speaker, pill}));
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    int top = MARGIN;
    if (!here)
    {
        ui_label(MARGIN, top + 4, -MARGIN, "No sound driver runs.");
        top += ROW + 8;
    }
    else
    {
        ui_label(MARGIN, top + 4, NAME_W - 8, "Volume")->flags |= UI_BOLD;
        master = ui_slider(MARGIN + NAME_W, top, WIDTH - 2 * MARGIN - NAME_W - PERCENT_W, 0, SOUND_VOLUME_FULL, 0,
                           master_changed);
        master_text = ui_label(-MARGIN - PERCENT_W + 6, top + 4, PERCENT_W - 6, "");
        top += ROW;
        muted = ui_check(MARGIN, top, -MARGIN, "Sound off", false, mute_changed);
        top += ROW;
        if (app_count)
        {
            ui_separator(MARGIN, top + 2, -MARGIN);
            top += 8;
        }
        for (unsigned i = 0; i < app_count; ++i)
        {
            uint32_t volume = SOUND_VOLUME_FULL;
            for (uint32_t k = 0; k < status.count && k < SOUND_APP_LIMIT; ++k)
                if (text_same(status.apps[k].name, app_names[i]))
                    volume = status.apps[k].volume;
            ui_label(MARGIN, top + 4, NAME_W - 8, app_names[i]);
            app_sliders[i] = ui_slider(MARGIN + NAME_W, top, WIDTH - 2 * MARGIN - NAME_W - PERCENT_W, 0,
                                       SOUND_VOLUME_FULL, (int)volume, app_changed);
            app_sliders[i]->id = (int)i;
            app_texts[i] = ui_label(-MARGIN - PERCENT_W + 6, top + 4, PERCENT_W - 6, "");
            percent(i + 1, app_texts[i], volume);
            top += ROW;
        }
        apply();
    }
    ui_button(MARGIN, top + 8, -MARGIN, "Sound settings...", settings_clicked);
    if (master)
        ui_focus(master);
    ui_run(&(gui_handlers_t){.key = key, .close = close_window});
    return 0;
}
