#include "gui.h"

/* Sizes of the taskbar, shared by the compositor, the taskbar, Start and the desktop so that
   they agree on how much of the screen edge is taken. The floating taskbar has rounded parts
   PANEL_GAP from the edge; the flat one (TASKSTYLE=FLAT) is one bar as high as its parts. */

static unsigned size(void)
{
    return gui_settings.panel_size < PANEL_SIZES ? gui_settings.panel_size : PANEL_NORMAL;
}

bool gui_panel_flat(void)
{
    return gui_settings.panel_flat;
}

int gui_panel_gap(void)
{
    return gui_panel_flat() ? 0 : PANEL_GAP;
}

int gui_panel_icon(void)
{
    static const uint8_t icons[PANEL_SIZES] = {16, 24, 32, 40};
    return icons[size()];
}

int gui_panel_pill(void)
{
    static const uint8_t pills[PANEL_SIZES] = {36, 44, 52, 64};
    static const uint8_t bars[PANEL_SIZES] = {32, 40, 48, 56}; /* 40 like Windows 10 */
    return gui_panel_flat() ? bars[size()] : pills[size()];
}

int gui_panel_height(void)
{
    return gui_panel_pill() + 2 * gui_panel_gap();
}

int gui_panel_band(void)
{
    return gui_panel_height();
}

/* The search is a fifth of the screen or so; the clock part is always as wide. */
int gui_panel_side(int screen_width)
{
    int side = screen_width * 9 / 40;
    return side < 150 ? 150 : side > 260 ? 260 : side;
}

void gui_panel_parts(int screen_width, rect_t *start, rect_t *search, rect_t *clock)
{
    int pill = gui_panel_pill();
    int side = gui_panel_side(screen_width);
    if (gui_panel_flat())
    {
        /* Start a little wider than high, the search right after it, the clock at the end */
        *start = (rect_t){0, 0, pill * 6 / 5, pill};
        *search = (rect_t){start->w, 0, side, pill};
        *clock = (rect_t){screen_width - PANEL_FLAT_CLOCK, 0, PANEL_FLAT_CLOCK, pill};
        return;
    }
    *start = (rect_t){PANEL_MARGIN, PANEL_GAP, pill, pill};
    *search = (rect_t){start->x + pill + PANEL_SPACE, PANEL_GAP, side, pill};
    *clock = (rect_t){screen_width - PANEL_MARGIN - PANEL_CLOCK_WIDTH, PANEL_GAP, PANEL_CLOCK_WIDTH, pill};
}

int gui_panel_top(int screen_height)
{
    return gui_settings.taskbar_top ? 0 : screen_height - gui_panel_height();
}

rect_t gui_panel_on_screen(int screen_height, rect_t part)
{
    return (rect_t){part.x, gui_panel_top(screen_height) + part.y, part.w, part.h};
}

/* Popups of the taskbar: 4 pixels from the floating one and from the screen sides, touching
   the flat one and the screen side they reach */
int gui_panel_popup_x(int screen_width, int anchor, int width)
{
    int margin = gui_panel_flat() ? 0 : 4;
    int x = anchor - width / 2;
    x = x > screen_width - width - margin ? screen_width - width - margin : x;
    return x < margin ? margin : x;
}

int gui_panel_popup_y(int screen_height, int height)
{
    int space = gui_panel_flat() ? 0 : 4;
    return gui_settings.taskbar_top ? gui_panel_band() + space : screen_height - gui_panel_band() - space - height;
}

uint32_t gui_panel_popup_flags(void)
{
    return gui_panel_flat() ? 0u : WINDOW_ROUNDED;
}
