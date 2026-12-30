#include "gui.h"
#include "gpu_api.h"

/* /Tests/RECOVER.BIN: tries the recovery after a GPU hang (README: Grafika na GPU, G8). With
   RECOVER=ON in /SYSTEM/GPU.CFG and the desktop on the GPU, it asks GPU.DRV to hang the render
   engine on purpose, then prints what the kernel does until the GPU is back (or it gave up),
   at most 80 s. Run it from the Terminal of the desktop: no window opens. 0: the GPU came back. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .name = "GPU hang test",
};

static uint32_t display_pid;
static gpu_recovery_msg_t last;

static void print_number(uint32_t value)
{
    char text[12];
    text_append_number(text, value);
    app_api->print(text);
}

static bool ask(uint32_t type, uint32_t ms)
{
    uint32_t message[2] = {type, 0};
    if (app_api->msg_send(display_pid, message, sizeof(message)) < 0)
        return false;
    uint32_t start = app_api->milliseconds();
    while (app_api->milliseconds() - start < ms)
    {
        static uint8_t buffer[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(buffer, sizeof(buffer), &sender, ms);
        if (size >= (int32_t)sizeof(gpu_recovery_msg_t) && sender == display_pid &&
            ((const uint32_t *)buffer)[0] == GPU_MSG_RECOVERY)
        {
            last = *(const gpu_recovery_msg_t *)buffer;
            return true;
        }
    }
    return false;
}

static void say_state(void)
{
    app_api->print("  hangs ");
    print_number(last.hangs);
    app_api->print(", attempts ");
    print_number(last.attempts);
    app_api->print(", back ");
    print_number(last.back);
    app_api->print(last.accel_state == 1   ? ", the GPU draws"
                   : last.accel_state == 4 ? ", the processor draws until the next attempt"
                                           : ", the GPU is off");
    app_api->print(last.state & 4u ? " (recovery gave up)\n" : "\n");
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    driver_info_t info;
    for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
        if (info.role == DRIVER_ROLE_DISPLAY && info.pid)
            display_pid = info.pid;
    if (!display_pid || !ask(GPU_MSG_RECOVERY_GET, 2000))
    {
        app_api->print("GPU hang test: no GPU.DRV answers (Intel HD Graphics of the Ironlake generation only).\n");
        return 2;
    }
    if (!(last.state & 1u))
    {
        app_api->print("GPU hang test: recovery is off. Turn on Settings, Display, Start the GPU again after it hangs.\n");
        return 2;
    }
    if (last.accel_state != 1)
    {
        app_api->print("GPU hang test: the GPU does not draw now (open the desktop first).\n");
        return 2;
    }
    app_api->print("GPU hang test: hanging the render engine on purpose...\n");
    if (!ask(GPU_MSG_HANG_TEST, 3000) || last.result != 0)
    {
        app_api->print("GPU hang test: refused.\n");
        return 2;
    }
    say_state();
    uint32_t back = last.back, start = app_api->milliseconds(), shown = last.attempts;
    while (app_api->milliseconds() - start < 80000u)
    {
        app_api->sleep(500);
        if (!ask(GPU_MSG_RECOVERY_GET, 2000))
            continue;
        if (last.attempts != shown || last.back != back || (last.state & 4u))
        {
            shown = last.attempts;
            say_state();
        }
        if (last.back > back && last.accel_state == 1)
        {
            app_api->print("GPU hang test: the GPU is back.\n");
            return 0;
        }
        if (last.state & 4u)
            break;
    }
    app_api->print("GPU hang test: the GPU did not come back; the processor draws everything.\n");
    return 1;
}
