/* The compositor: screenshots and screen recording. Part of composit.c's translation unit:
   composit.c includes this file where it stands, so its types, state and the helpers above that
   point are in scope. */

static void shot_visit(const fat32_entry_t *entry)
{
    const char *name = entry->name;
    if (entry->directory || text_upper(name[0]) != 'S' || text_upper(name[1]) != 'H' ||
        text_upper(name[2]) != 'O' || text_upper(name[3]) != 'T')
        return;
    unsigned number = 0;
    for (int i = 4; i < 8 && name[i] >= '0' && name[i] <= '9'; ++i)
        number = number * 10 + (unsigned)(name[i] - '0');
    shot_last = number > shot_last ? number : shot_last;
}

static void put_le(uint8_t *out, uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out[i] = (uint8_t)(value >> (8 * i));
}

/* Saves the screen, or the focused window with its frame, as SHOTnnnn.BMP. */
static void screenshot(bool window_only)
{
    rect_t area = screen();
    if (saving.pid)
    {
        show_toast("Please wait", "The last screenshot is still being saved.", 0);
        return;
    }
    if (window_only)
    {
        if (focus < 0 || windows[focus].role != WINDOW_NORMAL || windows[focus].minimized)
        {
            show_toast("No screenshot", "No window is focused.", 0);
            return;
        }
        area = rect_intersection(&windows[focus].frame, &area);
        if (area.w <= 0 || area.h <= 0)
            return;
    }
    (void)app_api->make_directory("/Pictures");
    (void)app_api->make_directory(SHOTS_FOLDER);
    shot_last = 0;
    (void)app_api->list(SHOTS_FOLDER, shot_visit);
    if (shot_last >= 9999)
    {
        show_toast("No screenshot", "The folder has 9999 of them already.", 0);
        return;
    }
    char path[64];
    text_copy(path, SHOTS_FOLDER "/SHOT", sizeof(path));
    char *out = path + text_length(path);
    unsigned number = shot_last + 1;
    for (unsigned scale = 1000; scale; scale /= 10)
        *out++ = (char)('0' + number / scale % 10);
    text_copy(out, ".BMP", 5);
    uint32_t stride = ((uint32_t)area.w * 3u + 3u) & ~3u;
    uint32_t size = 54u + stride * (uint32_t)area.h;
    int32_t pid = app_api->spawn(GUI_SAVER, "", SPAWN_NOTIFY);
    if (pid < 0)
    {
        show_toast("No screenshot", gui_error_text(pid), 0);
        return;
    }
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(size, (uint32_t)pid, &address);
    if (shm < 0)
    {
        (void)app_api->kill(pid);
        (void)app_api->wait(pid, 0);
        show_toast("No screenshot", "There is not enough memory for it.", 0);
        return;
    }
    /* The image of the screen without the pointer and the note */
    flush();
    rect_t left_out[2] = {cursor_area(), toast.shown ? toast.area : (rect_t){0, 0, 0, 0}};
    capturing = true;
    gfx_bind(back, screen_w, screen_h);
    rect_t whole = screen();
    for (int i = 0; i < 2; ++i)
    {
        rect_t part = rect_intersection(&left_out[i], &whole);
        if (part.w > 0 && part.h > 0)
            draw_area(&part);
    }
    capturing = false;
    uint8_t *data = (uint8_t *)address;
    for (uint32_t i = 0; i < 54; ++i)
        data[i] = 0;
    data[0] = 'B';
    data[1] = 'M';
    put_le(data + 2, size, 4);
    put_le(data + 10, 54, 4);
    put_le(data + 14, 40, 4);
    put_le(data + 18, (uint32_t)area.w, 4);
    put_le(data + 22, (uint32_t)area.h, 4);
    put_le(data + 26, 1, 2);
    put_le(data + 28, 24, 2);
    put_le(data + 34, stride * (uint32_t)area.h, 4);
    put_le(data + 38, 2835, 4);
    put_le(data + 42, 2835, 4);
    for (int y = 0; y < area.h; ++y)
    {
        const uint32_t *row = back + (area.y + area.h - 1 - y) * screen_w + area.x;
        uint8_t *line = data + 54 + (uint32_t)y * stride;
        for (int x = 0; x < area.w; ++x)
        {
            line[3 * x] = (uint8_t)row[x];
            line[3 * x + 1] = (uint8_t)(row[x] >> 8);
            line[3 * x + 2] = (uint8_t)(row[x] >> 16);
        }
        for (uint32_t pad = (uint32_t)area.w * 3u; pad < stride; ++pad)
            line[pad] = 0;
    }
    for (int i = 0; i < 2; ++i)
        if (left_out[i].w > 0)
            damage(left_out[i]);
    gui_save_t request = {.type = GUI_MSG_SAVE, .shm = (uint32_t)shm, .size = size};
    text_copy(request.path, path, sizeof(request.path));
    saving.pid = pid;
    saving.shm = shm;
    saving.window = window_only;
    text_copy(saving.path, path, sizeof(saving.path));
    if (app_api->msg_send((uint32_t)pid, &request, sizeof(request)) < 0)
        (void)app_api->kill(pid);
    show_toast("Saving the screenshot...", path, 0);
}

static bool notify_panels(uint32_t type);

/* Screen recording (README: Nagrywanie ekranu): Record.bin gets the screen ten times a second
   through shared memory and writes /Pictures/Recordings/RECnnnn.SVR when it stops. */
static struct
{
    int32_t pid;
    int32_t shm;
    gui_record_t *shared;
    uint32_t started;
    uint32_t last;
    char path[64];
} recording;
static unsigned record_last;

static void record_visit(const fat32_entry_t *entry)
{
    const char *name = entry->name;
    if (entry->directory || text_upper(name[0]) != 'R' || text_upper(name[1]) != 'E' || text_upper(name[2]) != 'C')
        return;
    unsigned number = 0;
    for (int i = 3; i < 7 && name[i] >= '0' && name[i] <= '9'; ++i)
        number = number * 10 + (unsigned)(name[i] - '0');
    record_last = number > record_last ? number : record_last;
}

static void record_frame(void)
{
    uint32_t now = app_api->milliseconds();
    if (!recording.pid || recording.shared->stop || now - recording.last < SVR_FRAME_MS ||
        recording.shared->taken != recording.shared->frame)
        return;
    if ((uint32_t)screen_w != recording.shared->width || (uint32_t)screen_h != recording.shared->height)
    {
        recording.shared->stop = 1; /* the screen changed its size */
        return;
    }
    uint32_t *pixels = (uint32_t *)(recording.shared + 1);
    uint32_t count = (uint32_t)screen_w * (uint32_t)screen_h;
    for (uint32_t i = 0; i < count; ++i)
        pixels[i] = back[i];
    recording.shared->time_ms = now - recording.started;
    recording.last = now;
    ++recording.shared->frame;
}

static uint32_t record_wait(void)
{
    if (!recording.pid || recording.shared->stop)
        return MSG_WAIT;
    uint32_t spent = app_api->milliseconds() - recording.last;
    return spent >= SVR_FRAME_MS ? 1 : SVR_FRAME_MS - spent;
}

static void record_toggle(void)
{
    if (recording.pid)
    {
        if (!recording.shared->stop)
        {
            recording.shared->stop = 1;
            show_toast("Saving the recording...", recording.path, 0);
        }
        return;
    }
    (void)app_api->make_directory("/Pictures");
    (void)app_api->make_directory(GUI_RECORDINGS);
    record_last = 0;
    (void)app_api->list(GUI_RECORDINGS, record_visit);
    if (record_last >= 9999)
    {
        show_toast("No recording", "The folder has 9999 of them already.", 0);
        return;
    }
    char path[64];
    char *out = text_append(path, GUI_RECORDINGS "/REC");
    unsigned number = record_last + 1;
    for (unsigned scale = 1000; scale; scale /= 10)
        *out++ = (char)('0' + number / scale % 10);
    text_copy(out, ".SVR", 5);
    int32_t pid = app_api->spawn(GUI_RECORDER, "", SPAWN_NOTIFY);
    if (pid < 0)
    {
        show_toast("No recording", gui_error_text(pid), 0);
        return;
    }
    uintptr_t address = 0;
    uint32_t size = (uint32_t)sizeof(gui_record_t) + (uint32_t)screen_w * (uint32_t)screen_h * 4u;
    int32_t shm = app_api->shm_create(size, (uint32_t)pid, &address);
    if (shm < 0)
    {
        (void)app_api->kill(pid);
        (void)app_api->wait(pid, 0);
        show_toast("No recording", "There is not enough memory for it.", 0);
        return;
    }
    recording.shared = (gui_record_t *)address;
    *recording.shared = (gui_record_t){.width = (uint32_t)screen_w, .height = (uint32_t)screen_h};
    gui_save_t request = {.type = GUI_MSG_RECORD, .shm = (uint32_t)shm, .size = size};
    text_copy(request.path, path, sizeof(request.path));
    if (app_api->msg_send((uint32_t)pid, &request, sizeof(request)) < 0)
    {
        (void)app_api->kill(pid);
        (void)app_api->wait(pid, 0);
        (void)app_api->shm_unmap((uint32_t)shm);
        return;
    }
    recording.pid = pid;
    recording.shm = shm;
    recording.started = app_api->milliseconds();
    recording.last = recording.started - SVR_FRAME_MS;
    text_copy(recording.path, path, sizeof(recording.path));
    /* the taskbar shows its red dot */
    (void)notify_panels(GUI_EVT_SETTINGS);
}

/* The recorder ended: the file is on the disk when its code is 0. */
static void record_ended(void)
{
    int32_t code = -1;
    (void)app_api->wait(recording.pid, &code);
    bool full = recording.shared->full != 0;
    (void)app_api->shm_unmap((uint32_t)recording.shm);
    recording.pid = 0;
    (void)notify_panels(GUI_EVT_SETTINGS);
    if (code != 0)
    {
        show_toast("No recording", "The recording could not be saved.", 0);
        return;
    }
    gui_files_t event = {.type = GUI_EVT_FILES};
    text_copy(event.path, GUI_RECORDINGS, sizeof(event.path));
    broadcast(&event, sizeof(event));
    show_toast(full ? "The recording reached 6 MB and was saved" : "Recording saved - click to open", recording.path,
               recording.path);
}

/* The saver ended: its exit code tells whether the picture is on the disk. */
static void shot_saved(void)
{
    int32_t code = -1;
    (void)app_api->wait(saving.pid, &code);
    (void)app_api->shm_unmap((uint32_t)saving.shm);
    saving.pid = 0;
    if (code != 0)
    {
        show_toast("No screenshot", "The picture could not be saved.", 0);
        return;
    }
    gui_files_t event = {.type = GUI_EVT_FILES};
    text_copy(event.path, SHOTS_FOLDER, sizeof(event.path));
    broadcast(&event, sizeof(event));
    system_sound(GUI_SOUND_SCREENSHOT);
    show_toast(saving.window ? "Window saved - click to open" : "Screenshot saved - click to open", saving.path,
               saving.path);
}

/* Alt+Tab: windows in the order they last had the focus. */

static void cancel_switch(void)
{
    if (!switching)
        return;
    damage(switch_outer());
    switching = false;
}
