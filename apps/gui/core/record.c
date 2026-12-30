#include "gui.h"

/* /GUI/Core/Record.bin: records the screen for the compositor into a .svr file (svr.c). The
   compositor starts it, sends one gui_save_t (GUI_MSG_RECORD) with shared memory holding a
   gui_record_t and the pixels of the screen, and puts a new frame there about ten times a
   second; the recorder keeps the changes in memory and writes the file when stop is set or
   when the file would pass SVR_LIMIT (full is set then). The exit code is 0 when the file is
   written. */

static uint32_t parent_pid(void)
{
    uint32_t self = app_api->get_pid();
    process_info_t info;
    for (uint32_t after = 0; app_api->process_next(after, &info); after = info.pid)
        if (info.pid == self)
            return info.parent;
    return 0;
}

static void *memory(uint32_t size)
{
    uintptr_t address = 0;
    return app_api->shm_create(size, 0, &address) < 0 ? 0 : (void *)address;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    uint32_t parent = parent_pid();
    gui_save_t request;
    uint32_t sender = 0;
    int32_t size = 0;
    for (int tries = 0; tries < 4; ++tries)
    {
        size = api->msg_receive(&request, sizeof(request), &sender, 5000);
        if (size < 0 || (size == (int32_t)sizeof(request) && sender == parent && request.type == GUI_MSG_RECORD))
            break;
    }
    if (size != (int32_t)sizeof(request) || !parent || sender != parent || request.type != GUI_MSG_RECORD)
        return 2;
    request.path[sizeof(request.path) - 1] = '\0';
    if (!path_inside(request.path, "/Pictures"))
        return 3;
    uintptr_t address = 0;
    uint32_t bytes = 0;
    if (api->shm_map(request.shm, &address, &bytes) < 0 || bytes < sizeof(gui_record_t))
        return 4;
    gui_record_t *shared = (gui_record_t *)address;
    uint32_t pixels = shared->width * shared->height;
    if (!pixels || sizeof(gui_record_t) + pixels * 4u > bytes)
        return 4;
    const uint32_t *screen = (const uint32_t *)(shared + 1);
    uint32_t *before = memory(pixels * 4u);
    uint8_t *out = memory(SVR_LIMIT);
    if (!before || !out)
        return 5;
    for (uint32_t i = 0; i < SVR_HEADER; ++i)
        out[i] = 0;
    out[0] = 'S', out[1] = 'V', out[2] = 'R', out[3] = '1';
    out[4] = (uint8_t)shared->width, out[5] = (uint8_t)(shared->width >> 8);
    out[6] = (uint8_t)shared->height, out[7] = (uint8_t)(shared->height >> 8);
    svr_put32(out + 8, 1000u / SVR_FRAME_MS);
    uint32_t used = SVR_HEADER, frames = 0, last_time = 0;
    while (!shared->stop)
    {
        if (shared->frame == shared->taken)
        {
            api->sleep(10);
            continue;
        }
        uint32_t made = SVR_LIMIT - used > 8 ? svr_encode(frames ? before : 0, screen, pixels, out + used + 8,
                                                          SVR_LIMIT - used - 8)
                                             : 0;
        if (!made)
        {
            shared->full = 1;
            break;
        }
        svr_put32(out + used, made);
        svr_put32(out + used + 4, shared->time_ms);
        used += 8 + made;
        last_time = shared->time_ms;
        ++frames;
        for (uint32_t i = 0; i < pixels; ++i)
            before[i] = screen[i];
        shared->taken = shared->frame;
    }
    svr_put32(out + 12, frames);
    svr_put32(out + 16, last_time + SVR_FRAME_MS);
    (void)api->create_file(request.path);
    fat32_result_t result = frames ? api->write_file(request.path, out, used) : FAT32_NOT_FOUND;
    return result == FAT32_OK ? 0 : 1;
}
