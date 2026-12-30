#include "ipc.h"
#include "driver.h"
#include "driver_api.h"
#include "gui_api.h"
#include "heap.h"
#include "scheduler.h"
#include "timer.h"

#define INBOX_LIMIT 256u
/* One sender cannot fill an inbox on its own, so others still get through. */
#define SENDER_LIMIT 64u

typedef struct ipc_message
{
    struct ipc_message *next;
    uint32_t sender;
    uint32_t size;
    uint32_t sent_ms;
    bool move; /* a move of the mouse from the kernel, which the next move may replace */
    uint8_t data[];
} ipc_message_t;

static void copy_bytes(void *target, const void *source, uint32_t size)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    for (uint32_t i = 0; i < size; ++i)
        to[i] = from[i];
}

static bool alive(const process_t *process)
{
    return process && process->state != PROCESS_STATE_EXITED && !process->killed;
}

static uint32_t waiting_from(const process_t *target, uint32_t sender)
{
    uint32_t count = 0;
    for (const ipc_message_t *message = target->inbox; message; message = message->next)
        count += message->sender == sender;
    return count;
}

static bool append(process_t *target, uint32_t sender, const void *data, uint32_t size)
{
    ipc_message_t *message = kmalloc(sizeof(ipc_message_t) + size);
    if (!message)
        return false;
    message->next = 0;
    message->sender = sender;
    message->size = size;
    message->sent_ms = timer_milliseconds();
    message->move = false;
    copy_bytes(message->data, data, size);
    if (target->inbox_last)
        target->inbox_last->next = message;
    else
        target->inbox = message;
    target->inbox_last = message;
    ++target->inbox_count;
    scheduler_wake(&target->inbox);
    return true;
}

int32_t ipc_send(uint32_t pid, const void *data, uint32_t size)
{
    process_t *target = process_find(pid);
    if (!size || size > MSG_SIZE_LIMIT)
        return PROCESS_INVALID;
    if (!alive(target))
        return PROCESS_NO_SUCH;
    /* SYStore permissions: an app without network cannot ask the network driver */
    if ((process_current->flags & PROCESS_NO_NETWORK) && target == driver_role_process(DRIVER_ROLE_NETWORK))
        return PROCESS_DENIED;
    if (target->inbox_count >= INBOX_LIMIT ||
        waiting_from(target, process_current->pid) >= SENDER_LIMIT)
        return PROCESS_BUSY;
    return append(target, process_current->pid, data, size) ? 0 : PROCESS_NO_MEMORY;
}

bool ipc_post(process_t *target, const void *data, uint32_t size)
{
    if (!alive(target) || !size || size > MSG_SIZE_LIMIT)
        return false;
    const kernel_input_t *input = data;
    bool mouse = size == sizeof(kernel_input_t) && input->type == KERNEL_MSG_INPUT &&
                 input->event.type == INPUT_MOUSE;
    /* A move that keeps the buttons replaces the move waiting before it. A press or a release
       keeps the place where it happened, even when the pointer goes on before it is read. */
    bool move = mouse && !input->event.wheel && input->event.buttons == target->inbox_buttons;
    if (mouse)
        target->inbox_buttons = input->event.buttons;
    ipc_message_t *last = target->inbox_last;
    if (move && last && last->move &&
        ((kernel_input_t *)last->data)->event.buttons == input->event.buttons)
    {
        *(kernel_input_t *)last->data = *input;
        return true;
    }
    /* Kernel notices get room beyond the limit for programs. */
    if (target->inbox_count >= 2 * INBOX_LIMIT || !append(target, 0, data, size))
        return false;
    target->inbox_last->move = move;
    return true;
}

int32_t ipc_receive(void *buffer, uint32_t capacity, uint32_t *sender, uint32_t timeout_ms)
{
    process_t *self = process_current;
    uint32_t ticks =
        (timeout_ms + TIMER_MILLISECONDS_PER_TICK - 1) / TIMER_MILLISECONDS_PER_TICK;
    uint32_t until = timer_ticks() + ticks;
    while (!self->inbox)
    {
        if (self->killed)
            process_exit(-1);
        if (!timeout_ms)
            return 0;
        if (timeout_ms == MSG_WAIT)
        {
            scheduler_block(&self->inbox, 0);
            continue;
        }
        int32_t left = (int32_t)(until - timer_ticks());
        if (left <= 0)
            return 0;
        scheduler_block(&self->inbox, (uint32_t)left);
    }
    ipc_message_t *message = self->inbox;
    self->inbox = message->next;
    if (!self->inbox)
        self->inbox_last = 0;
    --self->inbox_count;
    uint32_t size = message->size < capacity ? message->size : capacity;
    copy_bytes(buffer, message->data, size);
    if (sender)
        *sender = message->sender;
    kfree(message);
    return (int32_t)size;
}

uint32_t ipc_sent_ms(const ipc_message_t *message)
{
    return message->sent_ms;
}

void ipc_release(process_t *process)
{
    while (process->inbox)
    {
        ipc_message_t *message = process->inbox;
        process->inbox = message->next;
        kfree(message);
    }
    process->inbox_last = 0;
    process->inbox_count = 0;
}
