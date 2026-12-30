#include "gui.h"

/* /GUI/Core/Saver.bin: writes a screenshot for the compositor, so windows and the pointer go on
   moving while the disk works. It takes one gui_save_t from the compositor that started it and
   writes only into /Pictures. */

static uint32_t parent_pid(void)
{
    uint32_t self = app_api->get_pid();
    process_info_t info;
    for (uint32_t after = 0; app_api->process_next(after, &info); after = info.pid)
        if (info.pid == self)
            return info.parent;
    return 0;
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
        if (size < 0 || (size == (int32_t)sizeof(request) && sender == parent && request.type == GUI_MSG_SAVE))
            break;
    }
    if (size != (int32_t)sizeof(request) || !parent || sender != parent || request.type != GUI_MSG_SAVE)
        return 2;
    request.path[sizeof(request.path) - 1] = '\0';
    if (!path_inside(request.path, "/Pictures"))
        return 3;
    uintptr_t address = 0;
    uint32_t bytes = 0;
    if (api->shm_map(request.shm, &address, &bytes) < 0)
        return 4;
    fat32_result_t result = request.size <= bytes ? api->write_file(request.path, (const uint8_t *)address, request.size)
                                                  : FAT32_BAD_VOLUME;
    (void)api->shm_unmap(request.shm);
    return result == FAT32_OK ? 0 : 1;
}
