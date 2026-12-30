#include "lib/region.h"
#include "console.h"
#include "glass.h"
#include "gui_internal.h"

#define DEFER_LIMIT 16u
#define CREATE_TIMEOUT_MS 4000u
#define ENTRY_LIMIT 64u

gui_surface_t gui_main;
static const gui_handlers_t no_handlers;
static const gui_handlers_t *handlers = &no_handlers;
static bool running;
static uint32_t tick_every; /* ms between ticks while gui_run runs */
/* Animations of the library (ui.c) and of programs: a step about every 16 ms while it says so */
#define ANIMATOR_LIMIT 4
static bool (*animators[ANIMATOR_LIMIT])(uint32_t now);
static bool animating;
static uint32_t frame_at;
static bool connected;
static uint32_t compositor;
static uint32_t next_tag;
static uint8_t modifiers;

/* Buttons and the last click of each window, for double clicks. */
typedef struct
{
    uint8_t buttons;
    bool click_armed;
    uint32_t click_time;
    int click_x;
    int click_y;
} pointer_state_t;

static pointer_state_t main_pointer;
static pointer_state_t child_pointer;
static gui_surface_t child;
static const gui_handlers_t *child_handlers = &no_handlers;
/* Events that came while the program waited for something else. */
static uint8_t deferred[DEFER_LIMIT][MSG_SIZE_LIMIT];
static uint32_t deferred_size[DEFER_LIMIT];
static uint32_t deferred_sender[DEFER_LIMIT];
static unsigned defer_head;
static unsigned defer_count;
static gui_entry_t entries[ENTRY_LIMIT];

const char *gui_error_text(int32_t error)
{
    switch (error)
    {
    case PROCESS_NOT_FOUND:
        return "Program not found.";
    case PROCESS_TOO_LARGE:
        return "SYB program exceeds 768 KiB.";
    case PROCESS_READ_ERROR:
        return "Cannot read the program.";
    case PROCESS_INVALID:
        return "Not a valid SYB or ELF program.";
    case PROCESS_ELF_32BIT:
        return "32-bit ELF program; SYtem runs only x86-64 programs.";
    case PROCESS_ELF_DYNAMIC:
        return "Dynamically linked ELF program; link it with -static.";
    case PROCESS_ELF_TLS:
        return "The ELF program uses thread-local storage.";
    case PROCESS_ELF_UNSUPPORTED:
        return "Not a static x86-64 ELF executable; elfinfo says why.";
    case PROCESS_ELF_KL:
        return "ELF programs run only at app level.";
    case PROCESS_SYB_32BIT:
        return "A 32-bit program; SYtem runs only 64-bit programs.";
    case PROCESS_NEEDS_TEXT:
        return "kl programs run only in text mode.";
    case PROCESS_NO_MEMORY:
        return "Not enough RAM.";
    case PROCESS_DENIED:
        return "Permission denied.";
    case PROCESS_NO_DESKTOP:
        return "Start this program from the desktop.";
    case PROCESS_DRIVER_FILE:
        return "Drivers start with the system; type driver in the text shell.";
    case PROCESS_NO_SLEEP:
        return "Sleep is off: S3=1 in BOOT.CFG turns it on, if the computer has S3.";
    default:
        return "The program cannot start.";
    }
}

static void defer(const uint8_t *message, uint32_t size, uint32_t sender)
{
    if (defer_count == DEFER_LIMIT || size > MSG_SIZE_LIMIT)
        return;
    unsigned slot = (defer_head + defer_count++) % DEFER_LIMIT;
    for (uint32_t i = 0; i < size; ++i)
        deferred[slot][i] = message[i];
    deferred_size[slot] = size;
    deferred_sender[slot] = sender;
}

/* Input that came while the program was busy (gui_busy), for its main loop in order */
#define LATER_LIMIT 64u

typedef struct
{
    uint32_t sender;
    uint32_t size;
    bool move; /* a move of the pointer with the buttons of the mouse event before it */
    uint8_t data[sizeof(gui_mouse_t)];
} later_t;

static later_t later[LATER_LIMIT];
static unsigned later_head, later_count;

static int32_t receive(uint8_t *buffer, uint32_t *sender, uint32_t timeout)
{
    if (!defer_count && later_count)
    {
        const later_t *first = &later[later_head];
        for (uint32_t i = 0; i < first->size; ++i)
            buffer[i] = first->data[i];
        *sender = first->sender;
        later_head = (later_head + 1) % LATER_LIMIT;
        --later_count;
        return (int32_t)first->size;
    }
    if (!defer_count)
        return app_api->msg_receive(buffer, MSG_SIZE_LIMIT, sender, timeout);
    uint32_t size = deferred_size[defer_head];
    for (uint32_t i = 0; i < size; ++i)
        buffer[i] = deferred[defer_head][i];
    *sender = deferred_sender[defer_head];
    defer_head = (defer_head + 1) % DEFER_LIMIT;
    --defer_count;
    return (int32_t)size;
}

static uint32_t embedder; /* gui_embed: the program that shows this one's window */

void gui_embed(uint32_t host)
{
    embedder = host;
}

bool gui_connect(void)
{
    if (connected)
        return true;
    gui_info_t info = {0};
    if (app_api->version >= 8)
        app_api->gui_info(&info);
    if (embedder)
        info.compositor = embedder;
    if (info.state != GUI_RUNNING || !info.compositor)
    {
        console_print("This program needs the SYtem desktop.\n");
        return false;
    }
    if (!gfx_load_font())
    {
        console_print("The VGA text font is not available.\n");
        return false;
    }
    compositor = info.compositor;
    settings_load();
    connected = true;
    return true;
}

uint32_t gui_compositor(void)
{
    return compositor;
}

/* A full inbox at the compositor only means it is busy for a moment. */
bool gui_send(const void *message, uint32_t size)
{
    for (unsigned tries = 0; tries < 100; ++tries)
    {
        int32_t result = app_api->msg_send(compositor, message, size);
        if (result != PROCESS_BUSY)
            return result == 0;
        app_api->sleep(10);
    }
    return false;
}

static void clear_pixels(uint32_t *pixels, uint32_t count, uint32_t color)
{
    size_t n = count; /* rep counts with the whole of rcx */
    __asm__ volatile("rep stosl" : "+D"(pixels), "+c"(n) : "a"(color) : "memory");
}

/* The desktop window shows from the start, while its program is still reading its icons and
   its picture: the wallpaper's colours, not the light of a window, are under them, or the screen
   flashes light for a moment when the session starts. */
static void clear_desktop(uint32_t *pixels, int width, int height)
{
    uint32_t top = wallpaper_top(), bottom = wallpaper_bottom();
    if (gui_settings.wallpaper != WALLPAPER_GRADIENT)
        top = bottom;
    for (int y = 0; y < height; ++y)
    {
        int span = height > 1 ? height - 1 : 1;
        uint32_t color = 0;
        for (int shift = 0; shift < 24; shift += 8)
        {
            int from = (int)(top >> shift & 255u), to = (int)(bottom >> shift & 255u);
            color |= (uint32_t)(from + (to - from) * y / span) << shift;
        }
        clear_pixels(pixels + (size_t)y * (size_t)width, (uint32_t)width, color);
    }
}

/* The program draws into a copy of its own, and only a finished area is copied to the pixels the
   compositor reads: otherwise the compositor, drawing a frame for any reason (the pointer, another
   window, an animation), may show a picture half drawn, which a slow computer makes visible as
   flicker. Without memory for the copy the program draws into the shared pixels as before. */
static uint32_t *back_open(uint32_t *shared, int width, int height, uint32_t *back_shm)
{
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)(width * height) * 4u, compositor, &address);
    if (shm < 0)
    {
        *back_shm = 0;
        return shared;
    }
    *back_shm = (uint32_t)shm;
    uint32_t *back = (uint32_t *)(uintptr_t)address;
    /* the GPU may draw into it (G5, README: Grafika na GPU) */
    gfx_gpu_surface(back, (uint32_t)(width * height) * 4u, (uint32_t)shm);
    size_t n = (size_t)width * (size_t)height;
    const uint32_t *from = shared;
    uint32_t *to = back;
    __asm__ volatile("rep movsl" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
    return back;
}

static void back_close(gui_surface_t *surface)
{
    if (surface->back_shm)
    {
        gfx_gpu_forget(surface->pixels);
        (void)app_api->shm_unmap(surface->back_shm);
    }
    surface->back_shm = 0;
}

/* The finished area goes where the compositor reads it */
static void back_copy(gui_surface_t *surface, rect_t area)
{
    if (!surface->back_shm)
        return;
    rect_t all = {0, 0, surface->width, surface->height};
    area = rect_intersection(&area, &all);
    for (int y = area.y; y < area.y + area.h && area.w > 0; ++y)
    {
        size_t at = (size_t)y * (size_t)surface->width + (size_t)area.x, n = (size_t)area.w;
        const uint32_t *from = surface->pixels + at;
        uint32_t *to = surface->shared + at;
        __asm__ volatile("rep movsl" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
    }
}

bool surface_open(gui_surface_t *surface, const gui_spec_t *spec)
{
    uintptr_t address = 0;
    int width = spec->width > 0 ? spec->width : 1;
    int height = spec->height > 0 ? spec->height : 1;
    int32_t shm = app_api->shm_create((uint32_t)(width * height) * 4u, compositor, &address);
    if (shm < 0)
        return false;
    if (spec->role == WINDOW_DESKTOP)
        clear_desktop((uint32_t *)(uintptr_t)address, width, height);
    else
        clear_pixels((uint32_t *)(uintptr_t)address, (uint32_t)(width * height), theme->window);
    gui_create_t request = {.type = GUI_REQ_CREATE,
                            .tag = ++next_tag,
                            .shm = (uint32_t)shm,
                            .x = spec->x,
                            .y = spec->y,
                            .width = (uint32_t)width,
                            .height = (uint32_t)height,
                            .min_width = (uint32_t)(spec->min_width ? spec->min_width : width / 3),
                            .min_height = (uint32_t)(spec->min_height ? spec->min_height : height / 3),
                            .role = spec->role,
                            .flags = spec->flags,
                            .parent = spec->parent};
    text_copy_whole(request.title, spec->title ? tr(spec->title) : "", sizeof(request.title));
    if (spec->program)
        text_copy(request.program, spec->program, sizeof(request.program));
    *surface = (gui_surface_t){.shm = (uint32_t)shm,
                               .shared = (uint32_t *)(uintptr_t)address,
                               .pixels = (uint32_t *)(uintptr_t)address,
                               .width = width,
                               .height = height};
    gui_created_t created = {0};
    if (gui_send(&request, sizeof(request)))
    {
        uint8_t message[MSG_SIZE_LIMIT];
        uint32_t until = app_api->milliseconds() + CREATE_TIMEOUT_MS;
        for (;;)
        {
            int32_t left = (int32_t)(until - app_api->milliseconds());
            uint32_t sender = 0;
            int32_t size = left > 0 ? app_api->msg_receive(message, sizeof(message), &sender,
                                                           (uint32_t)left)
                                    : 0;
            if (size <= 0)
                break;
            const gui_created_t *reply = (const gui_created_t *)message;
            if (sender == compositor && (uint32_t)size >= sizeof(*reply) &&
                reply->type == GUI_EVT_CREATED && reply->tag == request.tag)
            {
                created = *reply;
                break;
            }
            defer(message, (uint32_t)size, sender);
        }
    }
    if (!created.window)
    {
        (void)app_api->shm_unmap((uint32_t)shm);
        surface->shm = 0;
        return false;
    }
    surface->pixels = back_open(surface->shared, width, height, &surface->back_shm);
    surface->id = created.window;
    surface->flags = spec->flags;
    surface->glass_count = 0;
    surface->center_half = -1;
    surface->lens_count = surface->lens_sent_count = 0;
    gfx_glyphs(created.glyphs);
    if ((int)created.width != width || (int)created.height != height)
        (void)surface_resize(surface, (int)created.width, (int)created.height, 0, 0);
    surface_refresh(surface, &(rect_t){0, 0, surface->width, surface->height});
    return true;
}

void surface_close(gui_surface_t *surface)
{
    if (!surface->id)
        return;
    gui_header_t request = {.type = GUI_REQ_DESTROY, .window = surface->id};
    (void)gui_send(&request, sizeof(request));
    (void)app_api->shm_unmap(surface->shm);
    back_close(surface);
    surface->id = 0;
    surface->shm = 0;
}

void surface_refresh(gui_surface_t *surface, const rect_t *area)
{
    rect_t all = {0, 0, surface->width, surface->height};
    rect_t part = rect_intersection(area, &all);
    if (part.w <= 0 || part.h <= 0)
        return;
    /* Glass shows what is around it blurred: a change under it or near it draws all of it */
    uint32_t taken = 0;
    for (bool grew = true; grew;)
    {
        grew = false;
        for (int i = 0; i < surface->glass_count; ++i)
        {
            const rect_t *g = &surface->glass[i];
            rect_t reach = {g->x - GUI_GLASS_MARGIN, g->y - GUI_GLASS_MARGIN, g->w + 2 * GUI_GLASS_MARGIN,
                            g->h + 2 * GUI_GLASS_MARGIN};
            reach = rect_intersection(&reach, &all);
            rect_t meet = rect_intersection(&reach, &part);
            if ((taken & (1u << i)) || meet.w <= 0 || meet.h <= 0)
                continue;
            taken |= 1u << i;
            part = rect_union(&part, &reach);
            grew = true;
        }
    }
    surface->dirty = surface->has_dirty ? rect_union(&surface->dirty, &part) : part;
    surface->has_dirty = true;
}

static gui_surface_t *painting; /* the surface whose paint names its lenses now */

void gui_lens_add(int x, int y, int w, int h, int radius, uint32_t color, unsigned glass, unsigned flags, unsigned press)
{
    if (!painting || painting->lens_count >= (int)GUI_LENS_LIMIT || w <= 0 || h <= 0)
        return;
    int short_side = w < h ? w : h;
    radius = radius < 0 ? 0 : radius > short_side / 2 ? short_side / 2 : radius;
    painting->lens[painting->lens_count++] = (gui_lens_shape_t){
        (int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, (uint16_t)radius, (uint8_t)flags,
        (uint8_t)(press > 255u ? 255u : press), (uint8_t)(glass > 255u ? 255u : glass), 0, color & 0xFFFFFFu};
}

/* The lenses go to the compositor only when they differ from what it has */
static void send_lenses(gui_surface_t *surface)
{
    bool same = surface->lens_count == surface->lens_sent_count;
    for (int i = 0; same && i < surface->lens_count; ++i)
    {
        const gui_lens_shape_t *a = &surface->lens[i], *b = &surface->lens_sent[i];
        same = a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h && a->radius == b->radius &&
               a->flags == b->flags && a->press == b->press && a->glass == b->glass && a->color == b->color;
    }
    if (same)
        return;
    gui_lens_t request = {.type = GUI_REQ_LENS, .window = surface->id, .count = (uint32_t)surface->lens_count};
    for (int i = 0; i < surface->lens_count; ++i)
        request.shapes[i] = surface->lens_sent[i] = surface->lens[i];
    surface->lens_sent_count = surface->lens_count;
    (void)gui_send(&request, sizeof(request));
}

static void draw(gui_surface_t *surface, void (*paint)(void))
{
    surface->has_dirty = false;
    gfx_bind(surface->pixels, surface->width, surface->height);
    gfx_set_clip(&surface->dirty);
    surface->lens_count = 0;
    painting = surface;
    if (paint)
        paint();
    painting = 0;
    send_lenses(surface);
}

void surface_paint(gui_surface_t *surface, void (*paint)(void))
{
    if (!surface->has_dirty || !surface->id)
        return;
    draw(surface, paint);
    back_copy(surface, surface->dirty);
    gui_area_t request = {.type = GUI_REQ_PRESENT,
                          .window = surface->id,
                          .x = surface->dirty.x,
                          .y = surface->dirty.y,
                          .width = surface->dirty.w,
                          .height = surface->dirty.h};
    (void)gui_send(&request, sizeof(request));
}

/* New pixels are drawn before the compositor gets them, so the window never shows a blank
   frame. When memory runs out the old pixels stay. */
bool surface_resize(gui_surface_t *surface, int width, int height, void (*resized)(void),
                    void (*paint)(void))
{
    width = width > 0 ? width : 1;
    height = height > 0 ? height : 1;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)(width * height) * 4u, compositor, &address);
    gui_attach_t request = {.type = GUI_REQ_ATTACH,
                            .window = surface->id,
                            .shm = surface->shm,
                            .width = (uint32_t)surface->width,
                            .height = (uint32_t)surface->height};
    if (shm >= 0)
    {
        uint32_t old = surface->shm;
        surface->shm = (uint32_t)shm;
        surface->shared = (uint32_t *)(uintptr_t)address;
        surface->width = width;
        surface->height = height;
        clear_pixels(surface->shared, (uint32_t)(width * height), theme->window);
        back_close(surface);
        surface->pixels = back_open(surface->shared, width, height, &surface->back_shm);
        if (resized)
            resized();
        surface->dirty = (rect_t){0, 0, width, height};
        draw(surface, paint);
        back_copy(surface, surface->dirty);
        request.shm = (uint32_t)shm;
        request.width = (uint32_t)width;
        request.height = (uint32_t)height;
        (void)gui_send(&request, sizeof(request));
        (void)app_api->shm_unmap(old);
        return true;
    }
    (void)gui_send(&request, sizeof(request));
    return false;
}

bool gui_open(const gui_spec_t *spec)
{
    if (!gui_connect())
        return false;
    if (!surface_open(&gui_main, spec))
    {
        console_print("The desktop cannot open a window: not enough RAM.\n");
        return false;
    }
    return true;
}

uint32_t gui_window(void)
{
    return gui_main.id;
}

void gui_set_menus(const char *const *titles, unsigned count)
{
    gui_menus_t request = {.type = GUI_REQ_MENUS, .window = gui_main.id};
    request.count = count < GUI_MENU_LIMIT ? count : GUI_MENU_LIMIT;
    for (unsigned i = 0; i < request.count; ++i)
        text_copy(request.titles[i], tr(titles[i]), GUI_MENU_TITLE);
    (void)gui_send(&request, sizeof(request));
}

void gui_menu_opened(int index)
{
    gui_command_t request = {.type = GUI_REQ_MENU_OPENED, .window = gui_main.id, .command = (uint32_t)(index + 1)};
    (void)gui_send(&request, sizeof(request));
}

void gui_menu_ask(int index)
{
    gui_command_t request = {.type = GUI_REQ_MENU_ASK, .window = gui_main.id, .command = (uint32_t)index};
    (void)gui_send(&request, sizeof(request));
}

void gui_set_glass(const rect_t *areas, int count)
{
    count = count < 0 ? 0 : count > GUI_GLASS_LIMIT ? GUI_GLASS_LIMIT : count;
    for (int i = 0; i < count; ++i)
        gui_main.glass[i] = areas[i];
    gui_main.glass_count = count;
}

void gui_set_anchor(rect_t button)
{
    if (!gui_main.id || button.w <= 0 || button.h <= 0)
        return;
    gui_area_t request = {.type = GUI_REQ_ANCHOR, .window = gui_main.id, .x = button.x, .y = button.y,
                          .width = button.w, .height = button.h};
    (void)gui_send(&request, sizeof(request));
}

void gui_set_center(int half)
{
    half = half < 0 ? 0 : half;
    if (half == gui_main.center_half || !gui_main.id)
        return;
    gui_main.center_half = half;
    gui_command_t request = {.type = GUI_REQ_CENTER, .window = gui_main.id, .command = (uint32_t)half};
    (void)gui_send(&request, sizeof(request));
}

uint32_t gui_flags(void)
{
    return gui_main.flags;
}

void gui_set_title(const char *title)
{
    gui_title_t request = {.type = GUI_REQ_TITLE, .window = gui_main.id};
    text_copy_whole(request.title, tr(title), sizeof(request.title));
    (void)gui_send(&request, sizeof(request));
}

int gui_width(void)
{
    return gui_main.width;
}

int gui_height(void)
{
    return gui_main.height;
}

uint8_t gui_mods(void)
{
    return modifiers;
}

uint8_t gui_buttons(void)
{
    return main_pointer.buttons;
}

void gui_refresh_area(int x, int y, int w, int h)
{
    surface_refresh(&gui_main, &(rect_t){x, y, w, h});
}

void gui_refresh_rect(const rect_t *area)
{
    surface_refresh(&gui_main, area);
}

void gui_refresh(void)
{
    gui_refresh_area(0, 0, gui_main.width, gui_main.height);
}

void gui_animate(bool (*step)(uint32_t now))
{
    if (!step)
        return;
    int free_slot = -1;
    for (int i = 0; i < ANIMATOR_LIMIT; ++i)
        if (animators[i] == step)
        {
            animating = true;
            return;
        }
        else if (!animators[i] && free_slot < 0)
            free_slot = i;
    if (free_slot >= 0)
    {
        animators[free_slot] = step;
        animating = true;
    }
}

/* Runs the steps that still move; each one that says it is done leaves the list */
static void animate(uint32_t now)
{
    animating = false;
    for (int i = 0; i < ANIMATOR_LIMIT; ++i)
        if (animators[i])
        {
            if (animators[i](now))
                animating = true;
            else
                animators[i] = 0;
        }
}

void gui_set_tick(uint32_t ms)
{
    if (ms && tick_every)
        tick_every = ms;
}

void gui_quit(void)
{
    running = false;
}

void gui_paint_main(void)
{
    surface_paint(&gui_main, handlers->paint);
    surface_paint(&child, child_handlers->paint);
}

void gui_command(uint32_t window, uint32_t command)
{
    gui_command_t request = {.type = GUI_REQ_COMMAND, .window = window, .command = command};
    (void)gui_send(&request, sizeof(request));
}

void gui_fullscreen(bool on)
{
    gui_command(gui_main.id, on ? WINDOW_FULLSCREEN : WINDOW_RESTORE);
}

void gui_geometry(int32_t x, int32_t y, int width, int height)
{
    gui_area_t request = {.type = GUI_REQ_GEOMETRY,
                          .window = gui_main.id,
                          .x = x,
                          .y = y,
                          .width = width,
                          .height = height};
    (void)gui_send(&request, sizeof(request));
}

void gui_drag(uint32_t kind, uint32_t count, const char *label, const char *data)
{
    static gui_drag_t request;
    request = (gui_drag_t){.type = GUI_REQ_DRAG, .window = gui_main.id, .kind = kind, .count = count};
    text_copy(request.label, label, sizeof(request.label));
    text_copy(request.data, data, sizeof(request.data));
    (void)gui_send(&request, sizeof(request));
}

void gui_defer(uint32_t sender, const void *message, uint32_t size)
{
    defer((const uint8_t *)message, size, sender);
}

void gui_notify_files(const char *folder)
{
    gui_files_t request = {.type = GUI_REQ_FILES, .window = gui_main.id};
    text_copy(request.path, folder, sizeof(request.path));
    (void)gui_send(&request, sizeof(request));
}

void gui_tooltip(const rect_t *area, const char *text)
{
    gui_tooltip_t request = {.type = GUI_REQ_TOOLTIP, .window = gui_main.id};
    if (area)
    {
        request.x = area->x;
        request.y = area->y;
        request.width = area->w;
        request.height = area->h;
    }
    text_copy(request.text, text ? text : "", sizeof(request.text));
    (void)gui_send(&request, sizeof(request));
}

void gui_notify(const char *title, const char *text, const char *path)
{
    gui_notify_t request = {.type = GUI_REQ_NOTIFY};
    text_copy(request.title, title ? title : "", sizeof(request.title));
    text_copy(request.text, text ? text : "", sizeof(request.text));
    text_copy(request.path, path ? path : "", sizeof(request.path));
    (void)gui_send(&request, sizeof(request));
}

void gui_lock(void)
{
    gui_header_t request = {.type = GUI_REQ_LOCK, .window = gui_main.id};
    (void)gui_send(&request, sizeof(request));
}

void gui_record(void)
{
    gui_header_t request = {.type = GUI_REQ_RECORD, .window = gui_main.id};
    (void)gui_send(&request, sizeof(request));
}

bool gui_recording(void)
{
    process_info_t info;
    for (uint32_t after = 0; app_api->process_next(after, &info); after = info.pid)
        if (text_same_nocase(path_name(info.name), "Record.bin") || text_same_nocase(path_name(info.name), "RECORD.BIN"))
            return true;
    return false;
}

void gui_screensaver(void)
{
    gui_header_t request = {.type = GUI_REQ_SCREENSAVER, .window = gui_main.id};
    (void)gui_send(&request, sizeof(request));
}

void gui_keep_awake(void)
{
    static uint32_t told_at;
    static bool told;
    uint32_t now = app_api->milliseconds();
    if (app_api->version < 17 || (told && now - told_at < 20000u))
        return;
    told = true;
    told_at = now;
    (void)app_api->power(POWER_AWAKE, 0);
}

void gui_notify_settings(void)
{
    gui_header_t request = {.type = GUI_REQ_SETTINGS, .window = gui_main.id};
    (void)gui_send(&request, sizeof(request));
}

void gui_clip_set(uint32_t mode, uint32_t kind, uint32_t count, const char *data)
{
    static gui_clip_t request;
    request = (gui_clip_t){.type = GUI_REQ_CLIP_SET, .window = gui_main.id, .mode = mode,
                           .kind = kind, .count = count};
    text_copy(request.data, data ? data : "", sizeof(request.data));
    (void)gui_send(&request, sizeof(request));
}

void gui_clip_request(void)
{
    gui_header_t request = {.type = GUI_REQ_CLIP_GET, .window = gui_main.id};
    (void)gui_send(&request, sizeof(request));
}

/* The time is the press's own, from the compositor: a program busy drawing after the first
   click still sees the second as part of a double click */
static bool double_click(pointer_state_t *state, int x, int y, uint32_t time)
{
    uint32_t now = time ? time : app_api->milliseconds();
    int dx = x - state->click_x;
    int dy = y - state->click_y;
    bool twice = state->click_armed && now - state->click_time < gui_settings.double_click_ms &&
                 dx * dx + dy * dy < 25;
    state->click_armed = !twice;
    state->click_time = now;
    state->click_x = x;
    state->click_y = y;
    return twice;
}

static void mouse(pointer_state_t *state, const gui_handlers_t *to, const gui_mouse_t *event)
{
    modifiers = event->mods;
    if (event->flags & GUI_MOUSE_DRAG)
    {
        state->buttons = event->buttons;
        if (to->drag_over)
            to->drag_over(event->x, event->y);
        return;
    }
    bool was_down = (state->buttons & MOUSE_LEFT) != 0;
    bool down = (event->buttons & MOUSE_LEFT) != 0;
    bool right = (event->buttons & MOUSE_RIGHT) && !(state->buttons & MOUSE_RIGHT);
    bool middle = (event->buttons & MOUSE_MIDDLE) && !(state->buttons & MOUSE_MIDDLE);
    state->buttons = event->buttons;
    if (down && !was_down)
    {
        if (to->press)
            to->press(event->x, event->y, double_click(state, event->x, event->y, event->time));
    }
    else if (down)
    {
        if (to->drag)
            to->drag(event->x, event->y);
    }
    else if (was_down)
    {
        if (to->release)
            to->release(event->x, event->y);
    }
    else if (right)
    {
        state->click_armed = false;
        if (to->context)
            to->context(event->x, event->y);
    }
    else if (middle && to->middle)
    {
        state->click_armed = false;
        to->middle(event->x, event->y);
    }
    else if (to->move)
        to->move(event->x, event->y);
    if (event->wheel && to->wheel)
        to->wheel(event->wheel);
}

static void leave_event(const gui_handlers_t *to, const gui_mouse_t *event)
{
    if (event->flags & GUI_MOUSE_DRAG)
    {
        if (to->drag_over)
            to->drag_over(-1, -1);
    }
    else if (to->leave)
        to->leave();
}

static void typed(const gui_handlers_t *to, const gui_text_t *event)
{
    char text[GUI_TEXT_CAPACITY];
    text_copy(text, event->text, sizeof(text));
    if (to->text)
        to->text(text);
    else if (to->key)
        for (const char *p = text; *p; ++p)
            if ((uint8_t)*p >= 0x20 && (uint8_t)*p < 0x7F)
                to->key((uint8_t)*p, 0);
}

/* Events of the second window; the others go on as for the main window. */
static bool child_event(uint32_t type, const uint8_t *message, uint32_t size)
{
    const gui_handlers_t *to = child_handlers;
    switch (type)
    {
    case GUI_EVT_KEY:
        if (size >= sizeof(gui_key_t))
        {
            modifiers = ((const gui_key_t *)message)->mods;
            if (to->key)
                to->key(((const gui_key_t *)message)->key, modifiers);
        }
        return true;
    case GUI_EVT_TEXT:
        if (size >= sizeof(gui_text_t))
            typed(to, (const gui_text_t *)message);
        return true;
    case GUI_EVT_MOUSE:
        if (size >= sizeof(gui_mouse_t))
            mouse(&child_pointer, to, (const gui_mouse_t *)message);
        return true;
    case GUI_EVT_LEAVE:
        if (size >= sizeof(gui_mouse_t))
            leave_event(to, (const gui_mouse_t *)message);
        return true;
    case GUI_EVT_CLOSE:
        if (to->close)
            to->close();
        else
            gui_child_close();
        return true;
    case GUI_EVT_RESIZE:
        if (size >= sizeof(gui_size_t))
            (void)surface_resize(&child, (int)((const gui_size_t *)message)->width,
                                 (int)((const gui_size_t *)message)->height, to->resize, to->paint);
        return true;
    case GUI_EVT_DROP:
        if (to->drop && size >= sizeof(gui_drop_t))
            to->drop((const gui_drop_t *)message);
        return true;
    case GUI_EVT_FOCUS:
        return true;
    default:
        return false;
    }
}

bool gui_child_open(const gui_spec_t *spec, const gui_handlers_t *to)
{
    gui_child_close();
    child_handlers = to ? to : &no_handlers;
    child_pointer = (pointer_state_t){0};
    return surface_open(&child, spec);
}

void gui_child_close(void)
{
    surface_close(&child);
}

void gui_child_geometry(int32_t x, int32_t y, int width, int height)
{
    if (!child.id)
        return;
    gui_area_t request = {.type = GUI_REQ_GEOMETRY, .window = child.id, .x = x, .y = y, .width = width, .height = height};
    (void)gui_send(&request, sizeof(request));
}

bool gui_child_shown(void)
{
    return child.id != 0;
}

void gui_child_refresh_rect(const rect_t *area)
{
    if (child.id)
        surface_refresh(&child, area);
}

void gui_child_refresh(void)
{
    gui_child_refresh_rect(&(rect_t){0, 0, child.width, child.height});
}

static void window_list(const gui_windows_t *list)
{
    for (uint32_t i = 0; i < list->count && i < GUI_ENTRY_PART; ++i)
        if (list->first + i < ENTRY_LIMIT)
            entries[list->first + i] = list->entries[i];
    if (list->first + list->count >= list->total && handlers->windows)
        handlers->windows(entries, list->total < ENTRY_LIMIT ? list->total : ENTRY_LIMIT,
                          list->popups);
}

static void settings_changed(void)
{
    settings_load();
    if (handlers->settings)
        handlers->settings();
    gui_refresh();
}

static void dispatch(const uint8_t *message, uint32_t size, uint32_t sender);

void gui_dispatch(const void *message, uint32_t size, uint32_t sender)
{
    if (message && size)
        dispatch(message, size, sender);
}

static void dispatch(const uint8_t *message, uint32_t size, uint32_t sender)
{
    uint32_t type = size >= 4 ? *(const uint32_t *)message : 0;
    if (sender == 0)
    {
        const kernel_process_t *process = (const kernel_process_t *)message;
        if (type == KERNEL_MSG_CHILD && size >= sizeof(*process) && handlers->child)
            handlers->child(process->pid, process->code);
        else if (type == KERNEL_MSG_CHILD && size >= sizeof(*process))
        {
            int32_t code = 0;
            (void)app_api->wait((int32_t)process->pid, &code);
        }
        else if (handlers->message)
            handlers->message(0, message, size);
        return;
    }
    if (sender != compositor || size < sizeof(gui_header_t))
    {
        if (handlers->message)
            handlers->message(sender, message, size);
        return;
    }
    const gui_header_t *header = (const gui_header_t *)message;
    if (child.id && header->window == child.id && child_event(type, message, size))
        return;
    bool own = header->window == gui_main.id;
    switch (type)
    {
    case GUI_EVT_KEY:
        if (own && size >= sizeof(gui_key_t))
        {
            const gui_key_t *key = (const gui_key_t *)message;
            modifiers = key->mods;
            if (handlers->key)
                handlers->key(key->key, key->mods);
        }
        break;
    case GUI_EVT_TEXT:
        if (own && size >= sizeof(gui_text_t))
            typed(handlers, (const gui_text_t *)message);
        break;
    case GUI_EVT_MOUSE:
        if (own && size >= sizeof(gui_mouse_t))
        {
            gfx_lens_pointer(((const gui_mouse_t *)message)->x, ((const gui_mouse_t *)message)->y, true);
            mouse(&main_pointer, handlers, (const gui_mouse_t *)message);
        }
        break;
    case GUI_EVT_LEAVE:
        if (own)
            gfx_lens_pointer(0, 0, false);
        if (own && size >= sizeof(gui_mouse_t))
            leave_event(handlers, (const gui_mouse_t *)message);
        break;
    case GUI_EVT_CLOSE:
        if (!own)
            break;
        if (handlers->close)
            handlers->close();
        else
            running = false;
        break;
    case GUI_EVT_MENU:
        if (handlers->menu)
            handlers->menu();
        break;
    case GUI_EVT_APP_MENU:
        if (own && handlers->app_menu && size >= sizeof(gui_app_menu_t))
        {
            const gui_app_menu_t *event = (const gui_app_menu_t *)message;
            handlers->app_menu(event->index, event->x, event->y);
        }
        break;
    case GUI_EVT_WINDOWS:
        if (size >= sizeof(gui_windows_t))
            window_list((const gui_windows_t *)message);
        break;
    case GUI_EVT_RESIZE:
        if (own && size >= sizeof(gui_size_t))
            (void)surface_resize(&gui_main, (int)((const gui_size_t *)message)->width,
                                 (int)((const gui_size_t *)message)->height, handlers->resize,
                                 handlers->paint);
        break;
    case GUI_EVT_FOCUS:
        if (own && handlers->focus && size >= sizeof(gui_command_t))
            handlers->focus(((const gui_command_t *)message)->command != 0);
        break;
    case GUI_EVT_DROP:
        if (own && handlers->drop && size >= sizeof(gui_drop_t))
            handlers->drop((const gui_drop_t *)message);
        break;
    case GUI_EVT_DRAG_END:
        if (handlers->drag_end && size >= sizeof(gui_drag_end_t))
            handlers->drag_end((const gui_drag_end_t *)message);
        break;
    case GUI_EVT_SETTINGS:
        settings_changed();
        break;
    case GUI_EVT_GLASS:
        if (size >= sizeof(gui_command_t) && ((const gui_command_t *)message)->command <= GLASS_FULL &&
            ((const gui_command_t *)message)->command != gui_glass_level)
        {
            gui_glass_level = (uint8_t)((const gui_command_t *)message)->command;
            gui_refresh();
        }
        break;
    case GUI_EVT_TONE:
        if (size >= sizeof(gui_command_t) && ((const gui_command_t *)message)->command != gui_glass_tone)
        {
            /* only colors change; they are read from theme while painting */
            settings_tone((uint8_t)((const gui_command_t *)message)->command);
            gui_refresh();
        }
        break;
    case GUI_EVT_FILES:
        if (handlers->files && size >= sizeof(gui_files_t))
        {
            gui_files_t files = *(const gui_files_t *)message;
            files.path[sizeof(files.path) - 1] = '\0';
            handlers->files(files.path);
        }
        break;
    case GUI_EVT_CLIP:
        if (handlers->clipboard && size >= sizeof(gui_clip_t))
            handlers->clipboard((const gui_clip_t *)message);
        break;
    default:
        /* Messages of an embedding program beyond the protocol go to the program. */
        if (embedder && type >= GUI_EMBED_FIRST && handlers->message)
            handlers->message(sender, message, size);
        break;
    }
}

void gui_background(const uint8_t *message, uint32_t size, uint32_t sender)
{
    uint32_t type = size >= 4 ? *(const uint32_t *)message : 0;
    if (sender == compositor)
    {
        if (type == GUI_EVT_KEY || type == GUI_EVT_MOUSE || type == GUI_EVT_LEAVE ||
            type == GUI_EVT_TEXT)
            return;
        if (type == GUI_EVT_RESIZE || type == GUI_EVT_SETTINGS || type == GUI_EVT_WINDOWS || type == GUI_EVT_TONE ||
            type == GUI_EVT_GLASS)
        {
            dispatch(message, size, sender);
            return;
        }
    }
    defer(message, size, sender);
}

void gui_busy(const uint8_t *message, uint32_t size, uint32_t sender)
{
    uint32_t type = size >= 4 ? *(const uint32_t *)message : 0;
    if (sender != compositor || size > sizeof(later[0].data) ||
        (type != GUI_EVT_KEY && type != GUI_EVT_MOUSE && type != GUI_EVT_LEAVE &&
         type != GUI_EVT_TEXT))
    {
        gui_background(message, size, sender);
        return;
    }
    bool move = false;
    if (type == GUI_EVT_MOUSE && size >= sizeof(gui_mouse_t))
    {
        const gui_mouse_t *event = (const gui_mouse_t *)message;
        for (unsigned i = later_count; i-- > 0;)
        {
            later_t *waiting = &later[(later_head + i) % LATER_LIMIT];
            const gui_mouse_t *before = (const gui_mouse_t *)waiting->data;
            if (before->type != GUI_EVT_MOUSE || before->window != event->window)
                continue;
            move = before->buttons == event->buttons && before->flags == event->flags && !event->wheel;
            /* Moves that follow each other: only the last place counts */
            if (move && waiting->move && i == later_count - 1)
            {
                for (uint32_t j = 0; j < size; ++j)
                    waiting->data[j] = message[j];
                return;
            }
            break;
        }
    }
    if (later_count == LATER_LIMIT)
        return;
    later_t *slot = &later[(later_head + later_count++) % LATER_LIMIT];
    slot->sender = sender;
    slot->size = size;
    slot->move = move;
    for (uint32_t j = 0; j < size; ++j)
        slot->data[j] = message[j];
}

/* Waiting events are handled together, then the changed area is painted once. */
void gui_run(const gui_handlers_t *program)
{
    handlers = program ? program : &no_handlers;
    tick_every = handlers->tick_ms;
    uint32_t next_tick = app_api->milliseconds() + tick_every;
    running = true;
    if (handlers->tick && tick_every)
        handlers->tick(app_api->milliseconds());
    while (running)
    {
        gui_paint_main();
        uint32_t timeout = MSG_WAIT;
        if (handlers->tick && tick_every)
        {
            if ((int32_t)(next_tick - app_api->milliseconds()) > (int32_t)tick_every)
                next_tick = app_api->milliseconds() + tick_every;
            int32_t left = (int32_t)(next_tick - app_api->milliseconds());
            timeout = left > 0 ? (uint32_t)left : 0;
        }
        if (animating)
        {
            int32_t left = 16 - (int32_t)(app_api->milliseconds() - frame_at);
            uint32_t wait = left > 0 ? (uint32_t)left : 0;
            timeout = wait < timeout ? wait : timeout;
        }
        uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        int32_t size = receive(message, &sender, timeout);
        if (size < 0)
            break;
        /* A batch ends after 64 events or 100 ms, so slow handlers still let the window paint
           and tick */
        uint32_t batch_start = app_api->milliseconds();
        for (unsigned handled = 0; size > 0 && running; ++handled)
        {
            dispatch(message, (uint32_t)size, sender);
            if (handled >= 64 || app_api->milliseconds() - batch_start >= 100u)
                break;
            size = receive(message, &sender, 0);
        }
        if (animating && app_api->milliseconds() - frame_at >= 15)
        {
            frame_at = app_api->milliseconds();
            animate(frame_at);
        }
        if (handlers->tick && tick_every &&
            (int32_t)(app_api->milliseconds() - next_tick) >= 0)
        {
            uint32_t now = app_api->milliseconds();
            next_tick = now + tick_every;
            handlers->tick(now);
        }
    }
    gui_child_close();
    surface_close(&gui_main);
}

const char *text_arguments(void)
{
    const char *line = app_api->command_line ? app_api->command_line : "";
    while (*line == ' ')
        ++line;
    while (*line && *line != ' ')
        ++line;
    while (*line == ' ')
        ++line;
    return line;
}
