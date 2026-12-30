#include "accounts.h"
#include "console.h"
#include "gui.h"

/* /GUI/Desktop.bin leads the desktop session: it starts the compositor, which opens the
   display, then
     - after an installation (/System/FIRSTRUN.TXT), the welcome of /GUI/Core/Welcome.bin, which
       makes the first account and chooses the language and the wallpaper;
     - with accounts, the login screen of /GUI/Core/Login.bin: it sends the name and password
       here and this program logs in (ACCOUNT_LOGIN), so that what it starts afterwards is
       the user's (the automatic account of the welcome or Setup logs in by itself, once
       after the start);
     - the wallpaper, the taskbar and the programs chosen in Setup; the live system (its volume
       a RAM disk: started from the USB stick) opens the installer once.
   It restarts the wallpaper and the taskbar when they fail. /GUI/Core programs ask it to log
   out, restart or turn the computer off (GUI_MSG_POWER). Exit codes for the system shell:
   0 the session ended (log out: at boot the next one starts), 1 the desktop could not start. */

#define TOUR_MARKER "/System/TOUR.TXT"
#define STORE_PROGRAM "/GUI/Apps/Store.bin"
#define TOUR_PROGRAM "/GUI/Apps/Tour.bin"
#define PART_COUNT 2
#define RESTART_LIMIT 3
#define RESTART_WINDOW_MS 60000u
#define READY_TIMEOUT_MS 10000u
#define COMPOSITOR "/GUI/Core/Compositor.bin"
#define LOGIN_PROGRAM "/GUI/Core/Login.bin"
#define WELCOME_PROGRAM "/GUI/Core/Welcome.bin"
#define FIRST_RUN "/System/FIRSTRUN.TXT"
#define INSTALLER "/GUI/Apps/Install.bin"

typedef struct
{
    const char *path;
    int32_t pid;
    unsigned restarts;
    uint32_t first_restart;
} part_t;

static part_t parts[PART_COUNT] = {
    {.path = "/GUI/Core/Wallpaper.bin"},
    {.path = "/GUI/Core/Taskbar.bin"},
};

static int32_t compositor;
static int power_wanted = -1;

static void report(const char *path, int32_t error)
{
    console_print("Desktop: ");
    console_print(path);
    console_print(": ");
    console_print(gui_error_text(error));
    console_putc('\n');
}

static bool start(part_t *part)
{
    part->pid = app_api->spawn(part->path, part->path, SPAWN_NOTIFY);
    if (part->pid > 0)
        return true;
    report(part->path, part->pid);
    return false;
}

/* A part that keeps failing ends the session, since nothing could reach Start without it. */
static bool restart(part_t *part)
{
    uint32_t now = app_api->milliseconds();
    if (!part->restarts || now - part->first_restart > RESTART_WINDOW_MS)
    {
        part->restarts = 0;
        part->first_restart = now;
    }
    if (++part->restarts > RESTART_LIMIT)
    {
        console_print("Desktop: ");
        console_print(part->path);
        console_print(" keeps stopping; returning to the shell.\n");
        return false;
    }
    return start(part);
}

/* The programs in /GUI/STARTUP.CFG, once a session; a restarted taskbar starts none. */
static void autostart(void)
{
    static char data[4096];
    uint32_t size = 0;
    if (app_api->read_file(GUI_AUTOSTART_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    for (char *line = data; *line;)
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
            char *args = line;
            while (*args && *args != ' ')
                ++args;
            if (*args)
                *args++ = '\0';
            while (*args == ' ')
                ++args;
            int32_t result = gui_launch(line, *args ? args : 0);
            if (result < 0)
                report(line, result);
        }
        line = next;
    }
}

static bool child_ended(const uint8_t *message, uint32_t sender, int32_t pid)
{
    return sender == 0 && *(const uint32_t *)message == KERNEL_MSG_CHILD &&
           ((const kernel_process_t *)message)->pid == (uint32_t)pid;
}

/* Power requests come only from /GUI/Core programs (Start, the login screen). */
static bool core_sender(uint32_t sender)
{
    process_stats_t stats;
    if (!sender || !app_api->process_stats(sender, &stats))
        return false;
    static const char core[] = "/GUI/CORE/"; /* upper case: compared with the path in upper case */
    for (unsigned i = 0; core[i]; ++i)
    {
        char c = stats.path[i];
        if ((c >= 'a' && c <= 'z' ? c - 32 : c) != core[i])
            return false;
    }
    return true;
}

static bool may_suspend(void)
{
    power_status_t status;
    return app_api->version >= 17 && app_api->power(POWER_STATUS, (uintptr_t)&status) == 0 &&
           (status.flags & POWER_S3_ENABLED);
}

/* Start's Shut down, Restart, Log out and Sleep, and the power button (from the kernel, with
   what POWERBUTTON= in BOOT.CFG asks: sleep needs S3=1, else it shuts down too). True when the
   session ends. */
static bool power_message(const uint8_t *message, int32_t size, uint32_t sender)
{
    uint32_t type = size >= 4 ? *(const uint32_t *)message : 0;
    uint32_t command;
    if (sender == 0 && type == KERNEL_MSG_POWER && size >= (int32_t)sizeof(kernel_power_t))
        command = ((const kernel_power_t *)message)->action == KERNEL_POWER_SUSPEND && may_suspend() ? GUI_POWER_SUSPEND
                                                                                                    : GUI_POWER_OFF;
    else if (size >= (int32_t)sizeof(gui_command_t) && type == GUI_MSG_POWER && core_sender(sender))
        command = ((const gui_command_t *)message)->command;
    else
        return false;
    if (command == GUI_POWER_SUSPEND)
    {
        if (app_api->version >= 17)
            (void)app_api->power(POWER_SUSPEND, 0);
        return false;
    }
    power_wanted = (int)command;
    return true;
}

/* The compositor says when the display is open; it may also fail first. */
static bool wait_ready(void)
{
    uint8_t message[MSG_SIZE_LIMIT];
    uint32_t until = app_api->milliseconds() + READY_TIMEOUT_MS;
    for (;;)
    {
        int32_t left = (int32_t)(until - app_api->milliseconds());
        uint32_t sender = 0;
        int32_t size = left > 0 ? app_api->msg_receive(message, sizeof(message), &sender, (uint32_t)left) : 0;
        if (size <= 0)
            break;
        uint32_t type = *(const uint32_t *)message;
        if (sender == (uint32_t)compositor && type == GUI_MSG_READY)
            return true;
        if (child_ended(message, sender, compositor))
            break;
    }
    console_print("Desktop: the compositor could not open the display.\n");
    return false;
}

static void session_ready(void)
{
    gui_header_t ready = {.type = GUI_MSG_SESSION_READY};
    (void)app_api->msg_send((uint32_t)compositor, &ready, sizeof(ready));
}

/* Runs a /GUI/Core program of the start (welcome or login) until it ends; the login screen
   sends names and passwords meanwhile. False when the session should end. */
static bool run_stage(const char *path)
{
    int32_t pid = app_api->spawn(path, path, SPAWN_NOTIFY);
    if (pid < 0)
    {
        report(path, pid);
        return false;
    }
    session_ready();
    uint8_t message[MSG_SIZE_LIMIT];
    for (;;)
    {
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, 1000);
        gui_info_t info;
        app_api->gui_info(&info);
        if (info.state != GUI_RUNNING)
            return false;
        if (size <= 0)
            continue;
        if (child_ended(message, sender, pid))
            return power_wanted < 0;
        if (child_ended(message, sender, compositor))
            return false;
        if (power_message(message, size, sender))
            return false;
        if (sender == (uint32_t)pid && size >= (int32_t)sizeof(gui_login_t) &&
            *(const uint32_t *)message == GUI_MSG_LOGIN)
        {
            gui_login_t *login = (gui_login_t *)message;
            login->name[sizeof(login->name) - 1] = '\0';
            login->password[sizeof(login->password) - 1] = '\0';
            int32_t result = app_api->account(ACCOUNT_LOGIN, (uint32_t)(uintptr_t)login->name,
                                              (uint32_t)(uintptr_t)login->password, 0);
            for (unsigned i = 0; i < sizeof(login->password); ++i)
                ((volatile char *)login->password)[i] = 0;
            gui_command_t answer = {.type = GUI_MSG_LOGIN_RESULT, .command = (uint32_t)result};
            (void)app_api->msg_send((uint32_t)pid, &answer, sizeof(answer));
        }
    }
}

static bool logged_in(void)
{
    account_info_t info;
    return app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&info, 0, 0) == 1 && info.id != 0;
}

static bool any_accounts(void)
{
    account_info_t info;
    return app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&info, 0, 0) == 1;
}

/* Started from the USB stick: the system volume is the RAM disk GRUB loaded */
static bool live_system(void)
{
    disk_info_t info;
    for (unsigned disk = 0; disk < 16; ++disk)
        if (sys_disk_info(disk, &info) && info.present && info.boot)
            return info.kind == DISK_KIND_RAM;
    return false;
}

static void finish_power(void)
{
    if (power_wanted == GUI_POWER_RESTART)
        app_api->reboot();
    else if (power_wanted == GUI_POWER_OFF)
        app_api->halt();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    int32_t result = api->gui_start();
    if (result == PROCESS_BUSY)
        console_print("The desktop is already running.\n");
    else if (result == PROCESS_NO_DISPLAY)
        console_print("Desktop: no graphics display: it needs a Bochs/QEMU VBE (BGA) adapter or a\n"
                      "linear framebuffer the firmware (UEFI GOP) left.\n");
    else if (result == PROCESS_DENIED)
        console_print("Start the desktop with the desktop command (/GUI/Desktop.bin).\n");
    else if (result < 0)
        console_print("The desktop cannot start.\n");
    if (result < 0)
        return 1;
    compositor = api->spawn(COMPOSITOR, COMPOSITOR, SPAWN_NOTIFY);
    bool running = compositor > 0;
    if (!running)
        report(COMPOSITOR, compositor);
    else
        running = wait_ready();
    if (!running)
    {
        (void)api->gui_end();
        api->gui_stop();
        return 1;
    }
    fat32_entry_t entry;
    /* only a system without accounts welcomes: FIRSTRUN.TXT alone must not let anyone make an
       administrator */
    if (running && api->stat(FIRST_RUN, &entry) == FAT32_OK && api->stat(WELCOME_PROGRAM, &entry) == FAT32_OK &&
        !any_accounts())
        running = run_stage(WELCOME_PROGRAM);
    if (running && any_accounts() && !logged_in() && api->account(ACCOUNT_AUTOLOGIN, 0, 0, 0) != ACCOUNT_OK)
        running = run_stage(LOGIN_PROGRAM) && logged_in();
    for (unsigned i = 0; i < PART_COUNT && running; ++i)
        running = start(&parts[i]);
    if (running)
    {
        session_ready();
        autostart();
        /* SYStore counts the updates of what it installed and tells of them (it may be off in
           its Updates tab, README: SYStore); nothing is said when it is not there */
        if (api->stat(STORE_PROGRAM, &entry) == FAT32_OK)
            (void)gui_launch(STORE_PROGRAM, "check");
        /* the remote access of Setup (README: Zdalny dostęp), only in a session */
        settings_load();
        if (gui_settings.remote)
        {
            int32_t pid = gui_launch(GUI_REMOTE, 0);
            if (pid < 0)
                report(GUI_REMOTE, pid);
        }
        /* the tour, once after the welcome (it removes TOUR.TXT when it closes) */
        if (api->stat(TOUR_MARKER, &entry) == FAT32_OK)
        {
            int32_t pid = gui_launch(TOUR_PROGRAM, "first");
            if (pid < 0)
                report(TOUR_PROGRAM, pid);
        }
        static bool installer_shown;
        if (!installer_shown && live_system())
        {
            installer_shown = true;
            int32_t pid = gui_launch(INSTALLER, 0);
            if (pid < 0)
                report(INSTALLER, pid);
        }
    }
    else
        (void)api->gui_end();
    uint8_t message[MSG_SIZE_LIMIT];
    while (running)
    {
        uint32_t sender = 0;
        int32_t size = api->msg_receive(message, sizeof(message), &sender, 1000);
        gui_info_t info;
        api->gui_info(&info);
        if (info.state != GUI_RUNNING)
            break;
        if (size <= 0)
            continue;
        if (power_message(message, size, sender) || child_ended(message, sender, compositor))
        {
            (void)api->gui_end();
            break;
        }
        for (unsigned i = 0; i < PART_COUNT; ++i)
            if (child_ended(message, sender, parts[i].pid))
            {
                parts[i].pid = 0;
                if (!restart(&parts[i]))
                {
                    (void)api->gui_end();
                    running = false;
                }
            }
    }
    api->gui_stop();
    finish_power();
    return 0;
}
