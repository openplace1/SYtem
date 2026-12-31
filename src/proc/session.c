#include "session.h"
#include "bootscreen.h"
#include "igd.h"
#include "ipc.h"
#include "klog.h"
#include "timer.h"
#include "levels.h"
#include "shm.h"
#include "video.h"
#include "vmm.h"

static struct
{
    uint32_t state;
    uint32_t leader;
    uint32_t compositor;
    video_info_t video;
    gui_screens_t screens; /* while the display is open */
    uint32_t asked_width, asked_height; /* the first screen's size the compositor asked for */
} session;

/* BOOT.CFG SCREENSIM=WIDTHxHEIGHT[,LEFT]: a second screen of that size right (or left) of the
   first, shown in a mode wide enough for both (QEMU tests the extended desktop without an
   external display) */
static uint32_t simulated_width, simulated_height;
static bool simulated_left;

void session_simulate_screen(uint32_t width, uint32_t height, bool left)
{
    simulated_width = width;
    simulated_height = height;
    simulated_left = left;
}

/* The mode of the desktop and its screens: an extended desktop of GPU.DRV (igd_extended), a
   simulated second screen, or the one screen of the mode */
static bool open_screens(uint32_t width, uint32_t height, video_info_t *video)
{
    gui_screens_t screens = {0};
    if (igd_extended(video, &screens))
    {
        session.screens = screens;
        return true;
    }
    uint32_t tall = height > simulated_height ? height : simulated_height;
    bool two = simulated_width && video_mode_kernel(width + simulated_width, tall, video) &&
               video->width == width + simulated_width && video->height == tall;
    if (!two && !video_mode_kernel(width, height, video))
        return false;
    screens = (gui_screens_t){.width = video->width, .height = video->height, .count = two ? 2u : 1u};
    int32_t first_x = two && simulated_left ? (int32_t)simulated_width : 0;
    screens.screens[0] = (gui_screen_t){first_x, 0, (int32_t)(two ? width : video->width),
                                        (int32_t)(two ? height : video->height)};
    if (two)
        screens.screens[1] = (gui_screen_t){simulated_left ? 0 : (int32_t)width, 0, (int32_t)simulated_width,
                                            (int32_t)simulated_height};
    session.screens = screens;
    return true;
}

static bool gui_program(const process_t *process, int kind)
{
    return process && (process->flags & PROCESS_GUI_CORE) && level_gui_program(process->path) == kind;
}

static void stop_desktop_processes(void)
{
    for (process_t *process = process_first(); process; process = process->next)
        if ((process->flags & PROCESS_GUI) && process->pid != session.leader &&
            process->state != PROCESS_STATE_EXITED)
            process_stop(process);
}

/* A desktop started at boot shows the boot screen again between two sessions (after a
   logout), until the next compositor or a question of the console takes the display. */
static void close_display(void)
{
    if (!session.compositor)
        return;
    session.compositor = 0;
    /* the text console and the boot screen are on the firmware's framebuffer */
    if (igd_extended(0, 0))
    {
        (void)igd_extend(0, 0, 0, false);
        video_info_t video;
        if (video_mode_kernel(session.asked_width, session.asked_height, &video))
            session.video = video;
    }
    if (boot_text_mode() || !bootscreen_resume(&session.video))
        video_close();
    input_wake();
}

int32_t session_start(void)
{
    process_t *self = process_current;
    if (!gui_program(self, LEVEL_GUI_DESKTOP))
        return PROCESS_DENIED;
    if (session.state != GUI_OFF)
        return PROCESS_BUSY;
    if (!video_available())
        return PROCESS_NO_DISPLAY;
    bootscreen_step(55);
    session.state = GUI_STARTING;
    session.leader = self->pid;
    session.compositor = 0;
    return 0;
}

int32_t session_end(void)
{
    if (!process_current || !(process_current->flags & PROCESS_GUI_CORE))
        return PROCESS_DENIED;
    if (session.state == GUI_OFF)
        return PROCESS_NO_DESKTOP;
    session.state = GUI_ENDING;
    stop_desktop_processes();
    return 0;
}

static void finish(void)
{
    stop_desktop_processes();
    close_display();
    session.state = GUI_OFF;
    session.leader = 0;
    input_wake();
}

int32_t session_stop(void)
{
    if (!process_current || session.state == GUI_OFF || process_current->pid != session.leader)
        return PROCESS_DENIED;
    finish();
    return 0;
}

void session_info(gui_info_t *info)
{
    *info = (gui_info_t){.state = session.state,
                         .leader = session.leader,
                         .compositor = session.compositor,
                         .width = session.compositor ? (uint32_t)session.screens.screens[0].width : 0,
                         .height = session.compositor ? (uint32_t)session.screens.screens[0].height : 0};
}

void session_screens(gui_screens_t *screens)
{
    *screens = session.compositor ? session.screens : (gui_screens_t){0};
}

bool session_active(void)
{
    return session.state != GUI_OFF;
}

/* Only the compositor of a starting or running session sets modes; it may change them later. */
int32_t session_display_open(uint32_t width, uint32_t height)
{
    process_t *self = process_current;
    if (session.state != GUI_STARTING && session.state != GUI_RUNNING)
        return PROCESS_NO_DESKTOP;
    if (!gui_program(self, LEVEL_GUI_COMPOSITOR))
        return PROCESS_DENIED;
    if (session.compositor && session.compositor != self->pid)
        return PROCESS_BUSY;
    video_info_t video;
    if (!open_screens(width, height, &video))
    {
        session_trace("display_open refused: asked w h, 0", width, height, 0);
        return PROCESS_NO_DISPLAY;
    }
    session_trace("display_open: w h pitch", video.width, video.height, video.pitch);
    session.asked_width = width;
    session.asked_height = height;
    session.video = video;
    session.compositor = self->pid;
    session.state = GUI_RUNNING;
    bootscreen_handover();
    video_log_speed();
    (void)igd_flip_begin();
    return 0;
}

static void copy_row(uint32_t *target, const uint32_t *source, uint32_t count)
{
    uintptr_t n = count; /* rep counts with the whole of rcx */
    __asm__ volatile("rep movsl" : "+D"(target), "+S"(source), "+c"(n) : : "memory");
}

/* Copies rectangles of the compositor's image, a shared memory object of the screen size, to
   the display. */
/* The whole picture again: the display lost it in S3. The compositor's image lies in its own
   address space, so it is asked to present everything. */
void session_redraw(void)
{
    process_t *compositor = session.state == GUI_RUNNING ? session_compositor() : 0;
    if (!compositor)
        return;
    kernel_power_t message = {.type = KERNEL_MSG_POWER, .action = KERNEL_POWER_AWAKE};
    (void)ipc_post(compositor, &message, sizeof(message));
}

/* GPUDEBUG.CFG's slow steps: for 20 s after the compositor is told of a new display, the
   kernel logs what it does for it (at most TRACE_LINES lines), so remote access sees the last
   step before a freeze */
#define TRACE_MS 20000u
#define TRACE_LINES 120u
static uint32_t trace_until, trace_lines;

void session_trace_begin(void)
{
    trace_until = timer_milliseconds() + TRACE_MS;
    trace_lines = 0;
    if (!trace_until)
        trace_until = 1;
}

bool session_tracing(void)
{
    return trace_until && (int32_t)(trace_until - timer_milliseconds()) > 0 && trace_lines < TRACE_LINES;
}

static char *trace_number(char *out, char *end, uint32_t value)
{
    char digits[12];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u) && n < 11);
    while (n && out < end)
        *out++ = digits[--n];
    return out;
}

void session_trace(const char *what, uint32_t a, uint32_t b, uint32_t c)
{
    if (!session_tracing())
        return;
    ++trace_lines;
    char text[160], *out = text, *end = text + sizeof(text) - 1;
    while (*what && out < end)
        *out++ = *what++;
    const uint32_t values[3] = {a, b, c};
    for (unsigned i = 0; i < 3; ++i)
    {
        if (out < end)
            *out++ = ' ';
        out = trace_number(out, end, values[i]);
    }
    *out = '\0';
    klog_add("Trace", text);
}

void session_display_changed(bool tell)
{
    process_t *compositor = session.state == GUI_RUNNING ? session_compositor() : 0;
    if (!compositor)
        return;
    video_info_t video;
    if (open_screens(session.asked_width, session.asked_height, &video))
        session.video = video;
    (void)igd_flip_begin();
    /* untold (GPUDEBUG.CFG's slow steps), the compositor's image keeps the old size: its
       presents are refused until it opens the display again, none goes past the new buffer */
    if (!tell)
        return;
    kernel_display_t message = {.type = KERNEL_MSG_DISPLAY, .width = session.video.width,
                                .height = session.video.height};
    (void)ipc_post(compositor, &message, sizeof(message));
}

void session_flip_allowed(void)
{
    if (session.state == GUI_RUNNING && session_compositor())
        (void)igd_flip_begin();
}

int32_t session_display_present(uint32_t shm_id, const display_rect_t *rects, uint32_t count)
{
    process_t *self = process_current;
    if (!session.compositor || self->pid != session.compositor)
        return PROCESS_DENIED;
    uint32_t width = session.video.width;
    uint32_t height = session.video.height;
    uint32_t size = 0;
    uint32_t image = shm_address(shm_id, &size);
    bool traced = session_tracing();
    if (traced)
        session_trace("present: shm size rects", shm_id, size, count);
    if (!image || size < width * height * 4u)
        return PROCESS_INVALID;
    /* Page flipping draws into a buffer the screen does not show; when it just stopped, the
       framebuffer shown again takes the whole picture */
    int flipped = session.video.bpp == 32 ? igd_flip_present((const uint8_t *)(uintptr_t)image, width, height, rects, count, shm_id, shm_gpu_frames, self) : 0;
    if (flipped > 0)
        return 0;
    static display_rect_t everything;
    if (flipped < 0)
    {
        everything = (display_rect_t){0, 0, (int32_t)width, (int32_t)height};
        rects = &everything;
        count = 1;
    }
    for (uint32_t i = 0; i < count; ++i)
    {
        /* Read once: the rectangles may lie in memory another process can change meanwhile.
           Sums in 64 bits, so large values cannot wrap around. */
        display_rect_t rect = rects[i];
        int32_t left = rect.x < 0 ? 0 : rect.x;
        int32_t top = rect.y < 0 ? 0 : rect.y;
        int64_t right_end = (int64_t)rect.x + rect.width;
        int64_t bottom_end = (int64_t)rect.y + rect.height;
        int32_t right = right_end > (int64_t)width ? (int32_t)width : (int32_t)right_end;
        int32_t bottom = bottom_end > (int64_t)height ? (int32_t)height : (int32_t)bottom_end;
        if (right > (int32_t)width)
            right = (int32_t)width;
        if (bottom > (int32_t)height)
            bottom = (int32_t)height;
        if (session.video.bpp == 24)
        {
            /* a firmware framebuffer of 3 bytes a pixel */
            for (int32_t y = top; y < bottom && left < right; ++y)
            {
                uint8_t *to = (uint8_t *)(uintptr_t)(session.video.framebuffer + (uint32_t)y * session.video.pitch +
                                                     (uint32_t)left * 3u);
                const uint32_t *from =
                    (const uint32_t *)(uintptr_t)(image + ((uint32_t)y * width + (uint32_t)left) * 4u);
                for (int32_t x = left; x < right; ++x, to += 3)
                {
                    uint32_t pixel = *from++;
                    to[0] = (uint8_t)pixel;
                    to[1] = (uint8_t)(pixel >> 8);
                    to[2] = (uint8_t)(pixel >> 16);
                }
            }
            continue;
        }
        for (int32_t y = top; y < bottom && left < right; ++y)
            copy_row((uint32_t *)(uintptr_t)(session.video.framebuffer + (uint32_t)y * session.video.pitch +
                                             (uint32_t)left * 4u),
                     (const uint32_t *)(uintptr_t)(image + ((uint32_t)y * width + (uint32_t)left) * 4u),
                     (uint32_t)(right - left));
    }
    if (traced)
        session_trace("present copied: w h pitch", width, height, session.video.pitch);
    return 0;
}

bool session_route_input(const input_event_t *event)
{
    if (session.state != GUI_RUNNING || !session.compositor)
        return false;
    kernel_input_t message = {.type = KERNEL_MSG_INPUT, .event = *event, .time = timer_milliseconds()};
    (void)ipc_post(process_find(session.compositor), &message, sizeof(message));
    return true;
}

process_t *session_compositor(void)
{
    return session.compositor ? process_find(session.compositor) : 0;
}

process_t *session_leader(void)
{
    return session.state != GUI_OFF && session.leader ? process_find(session.leader) : 0;
}

void session_process_exit(process_t *process)
{
    if (session.state == GUI_OFF)
        return;
    if (process->pid == session.leader)
        finish();
    else if (process->pid == session.compositor)
    {
        close_display();
        session.state = GUI_ENDING;
        stop_desktop_processes();
    }
    else if ((process->flags & PROCESS_GUI) && session.compositor)
    {
        kernel_process_t message = {.type = KERNEL_MSG_EXIT, .pid = process->pid,
                                    .code = process->exit_code, .reason = process->end_reason,
                                    .vector = process->end_vector, .address = process->end_address};
        (void)ipc_post(process_find(session.compositor), &message, sizeof(message));
    }
}
