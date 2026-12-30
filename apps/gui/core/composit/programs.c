/* The compositor: failed and hung programs, input and remote access. Part of composit.c's
   translation unit: composit.c includes this file where it stands, so its types, state and the
   helpers above that point are in scope. */

/* A program that stopped with an error: a line in the system log and the crash window
   (Crash.bin: Restart, Show log), or a note when that cannot open. */
static void tell_failure(const kernel_process_t *notice)
{
    if (notice->reason != PROCESS_END_FAULT && notice->reason != PROCESS_END_MEMORY &&
        notice->reason != PROCESS_END_STACK)
        return;
    int index = -1;
    for (int i = 0; i < WINDOW_LIMIT && index < 0; ++i)
        if (windows[i].used && windows[i].owner == notice->pid && windows[i].role == WINDOW_NORMAL)
            index = i;
    if (index < 0)
        return;
    char title[GUI_TITLE_CAPACITY + 40];
    text_append(text_append(text_append(title, windows[index].title), ": "), tr("stopped working"));
    char text[96];
    if (notice->reason == PROCESS_END_STACK)
        text_copy(text, tr("It ran out of stack space."), sizeof(text));
    else if (notice->reason == PROCESS_END_MEMORY)
        text_copy(text, tr("There was not enough memory for it."), sizeof(text));
    else
    {
        const char *what = notice->vector == 14  ? tr("It used memory it does not own")
                           : notice->vector == 0 ? tr("It divided by zero")
                           : notice->vector == 6 ? tr("It ran an invalid instruction")
                           : notice->vector == 13 ? tr("It did something it may not do")
                                                  : tr("A processor error stopped it");
        text_append(text_append_hex(text_append(text_append(text, what), " (0x"), notice->address, 8), ")");
    }
    system_sound(GUI_SOUND_ERROR);
    gui_log(windows[index].title, " stopped: ", text);
    /* the command line: Crash.bin, then program, title and reason apart by tabs */
    static char argument[PATH_CAPACITY + GUI_TITLE_CAPACITY + 140];
    char *out = text_append(text_append(text_append(argument, GUI_CRASH), " "), windows[index].program);
    *out++ = '\t';
    out = text_append(out, windows[index].title);
    *out++ = '\t';
    text_append(out, text);
    if (app_api->spawn(GUI_CRASH, argument, SPAWN_DETACHED) < 0)
        show_toast(title, text, 0);
}

static uint32_t hung_checked;

static void check_hung(void)
{
    hung_checked = app_api->milliseconds();
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *window = &windows[i];
        if (!window->used || window->role != WINDOW_NORMAL)
            continue;
        process_stats_t stats;
        bool hung = app_api->process_stats(window->owner, &stats) && stats.inbox_wait_ms >= HUNG_MS;
        if (hung != window->hung)
        {
            window->hung = hung;
            damage(window->frame);
        }
    }
}

static uint32_t hung_wait(void)
{
    uint32_t passed = app_api->milliseconds() - hung_checked;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
        if (windows[i].used && windows[i].role == WINDOW_NORMAL)
            return passed >= HUNG_CHECK_MS ? 0 : HUNG_CHECK_MS - passed;
    return MSG_WAIT;
}

/* A key or the pointer, from the keyboard and the mouse or from the remote access */
static void take_input(const input_event_t *event)
{
    idle_since = app_api->milliseconds();
    if (saver.on)
        saver_input(event);
    else if (lock.on)
        lock_input(event);
    else if (event->type == INPUT_KEY)
        key_input(event->key, event->buttons);
    else if (event->type == INPUT_MOUSE)
        mouse_input(event);
}

/* Remote access (README: Zdalny dostęp): /GUI/Core/Remote.bin, which the session starts while
   REMOTE=ON, gets the screen through shared memory and sends keys and the pointer, which go
   where those of the keyboard and the mouse go. Only that program, one at a time. */
static struct
{
    int32_t pid;
    int32_t shm;
    gui_remote_t *shared;
} remote;

static bool remote_program(uint32_t pid)
{
    process_info_t info;
    if (!app_api->process_next(pid - 1, &info) || info.pid != pid || !(info.flags & PROCESS_INFO_CORE))
        return false;
    unsigned length = text_length(info.name);
    return length >= 11 && text_same_nocase(info.name + length - 11, "/Remote.bin");
}

static void remote_ended(void)
{
    if (!remote.pid)
        return;
    (void)app_api->shm_unmap((uint32_t)remote.shm);
    remote.pid = 0;
}

static void remote_open(uint32_t sender)
{
    if (!remote_program(sender))
        return;
    gui_command_t reply = {.type = GUI_EVT_REMOTE};
    process_stats_t stats;
    if (remote.pid && (uint32_t)remote.pid != sender && !app_api->process_stats((uint32_t)remote.pid, &stats))
        remote_ended(); /* the one before is gone */
    if (remote.pid && (uint32_t)remote.pid != sender)
    {
        reply.command = (uint32_t)PROCESS_BUSY;
        send(sender, &reply, sizeof(reply));
        return;
    }
    uint32_t capacity = (uint32_t)screen_w * (uint32_t)screen_h;
    if (remote.pid && remote.shared->capacity < capacity)
        remote_ended(); /* the screen grew (an extended desktop): a bigger one; Remote.bin maps it anew */
    if (!remote.pid)
    {
        uintptr_t address = 0;
        int32_t shm = app_api->shm_create((uint32_t)sizeof(gui_remote_t) + capacity * 4u, sender, &address);
        if (shm < 0)
        {
            reply.command = (uint32_t)shm;
            send(sender, &reply, sizeof(reply));
            return;
        }
        remote.pid = (int32_t)sender;
        remote.shm = shm;
        remote.shared = (gui_remote_t *)address;
        *remote.shared = (gui_remote_t){.capacity = capacity};
    }
    reply.command = (uint32_t)remote.shm;
    send(sender, &reply, sizeof(reply));
}

static void remote_shot(void)
{
    gui_remote_t *shared = remote.shared;
    uint32_t count = (uint32_t)screen_w * (uint32_t)screen_h;
    if (count <= shared->capacity)
    {
        uint32_t *pixels = (uint32_t *)(shared + 1);
        for (uint32_t i = 0; i < count; ++i)
            pixels[i] = back[i] & 0xFFFFFFu;
        shared->width = (uint32_t)screen_w;
        shared->height = (uint32_t)screen_h;
    }
    else
        shared->width = shared->height = 0; /* the screen grew: Remote.bin asks for a bigger one */
    shared->done = shared->seq;
}
