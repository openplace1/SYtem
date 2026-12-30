#include "pty.h"
#include "input.h"
#include "console.h"
#include "gui_api.h"
#include "heap.h"
#include "ipc.h"
#include "scheduler.h"

#define PTY_OUTPUT 1792u
#define PTY_KEYS 64u
#define HISTORY_LINES 16u  /* lines typed before, which Up and Down bring back */
#define HISTORY_WIDTH 256u /* longer lines are not kept */

typedef struct pty
{
    struct pty *next;
    uint32_t id;
    uint32_t owner;    /* pid; 0 once the owner is gone */
    uint32_t attached; /* processes using it, the owner included */
    uint32_t readers;  /* processes waiting for a line */
    bool notified;     /* a KERNEL_MSG_PTY waits in the owner's inbox */
    uint32_t out_head;
    uint32_t out_count;
    uint32_t key_head;
    uint32_t key_count;
    char output[PTY_OUTPUT];
    uint8_t keys[PTY_KEYS];
    uint32_t history_count; /* the newest last */
    char history[HISTORY_LINES][HISTORY_WIDTH];
} pty_t;

_Static_assert(sizeof(pty_t) <= HEAP_MAX_OBJECT, "a pseudo-terminal must fit one heap object");

static pty_t *terminals;
static uint32_t next_id;

static pty_t *owned(uint32_t id)
{
    for (pty_t *pty = terminals; pty; pty = pty->next)
        if (pty->id == id)
            return pty->owner == process_current->pid ? pty : 0;
    return 0;
}

static void notify(pty_t *pty)
{
    if (pty->notified || !pty->owner)
        return;
    kernel_pty_t message = {.type = KERNEL_MSG_PTY, .pty = pty->id};
    pty->notified = ipc_post(process_find(pty->owner), &message, sizeof(message));
}

void pty_attach(process_t *process, pty_t *pty)
{
    process->pty = pty;
    if (pty)
        ++pty->attached;
}

int32_t pty_open(void)
{
    process_t *self = process_current;
    pty_t *pty = kmalloc(sizeof(pty_t));
    if (!pty)
        return PROCESS_NO_MEMORY;
    do
        ++next_id;
    while (!next_id);
    pty->id = next_id;
    pty->owner = self->pid;
    pty->next = terminals;
    terminals = pty;
    pty_detach(self);
    pty_attach(self, pty);
    return (int32_t)pty->id;
}

int32_t pty_read(uint32_t id, char *buffer, uint32_t capacity, uint32_t *state)
{
    pty_t *pty = owned(id);
    if (!pty)
        return PROCESS_NO_SUCH;
    uint32_t count = 0;
    while (count < capacity && pty->out_count)
    {
        buffer[count++] = pty->output[pty->out_head];
        pty->out_head = (pty->out_head + 1) % PTY_OUTPUT;
        --pty->out_count;
    }
    pty->notified = false;
    if (state)
        *state = pty->readers ? PTY_READING : 0;
    scheduler_wake(pty->output);
    return (int32_t)count;
}

int32_t pty_input(uint32_t id, const uint8_t *keys, uint32_t count)
{
    pty_t *pty = owned(id);
    if (!pty)
        return PROCESS_NO_SUCH;
    uint32_t taken = 0;
    for (; taken < count && pty->key_count < PTY_KEYS; ++taken)
        pty->keys[(pty->key_head + pty->key_count++) % PTY_KEYS] = keys[taken];
    scheduler_wake(pty->keys);
    return (int32_t)taken; /* the rest did not fit: the program has not read the keys before */
}

bool pty_putc(char c, bool may_wait)
{
    process_t *self = process_current;
    pty_t *pty = self ? self->pty : 0;
    if (!pty)
        return false;
    while (pty->out_count == PTY_OUTPUT)
    {
        if (!may_wait || !pty->owner || self->killed || pty->owner == self->pid)
            return true;
        scheduler_block(pty->output, 0);
    }
    if (!pty->owner)
        return true;
    pty->output[(pty->out_head + pty->out_count++) % PTY_OUTPUT] = c;
    notify(pty);
    return true;
}

static bool take_key(pty_t *pty, uint8_t *key)
{
    if (!pty->key_count)
        return false;
    *key = pty->keys[pty->key_head];
    pty->key_head = (pty->key_head + 1) % PTY_KEYS;
    --pty->key_count;
    return true;
}

/* The code point that ends at end of the UTF-8 line, and where it starts */
static uint32_t code_before(const char *line, uint32_t end, uint32_t *start)
{
    uint32_t i = end - 1;
    while (i > 0 && end - i < 4 && ((uint8_t)line[i] & 0xC0) == 0x80)
        --i;
    uint8_t lead = (uint8_t)line[i];
    uint32_t size = lead < 0xC0 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    if (lead < 0xC0 || i + size != end)
    {
        *start = end - 1;
        return (uint8_t)line[end - 1];
    }
    uint32_t code = lead & (0x7Fu >> size);
    for (uint32_t k = i + 1; k < end; ++k)
        code = code << 6 | ((uint8_t)line[k] & 0x3F);
    *start = i;
    return code;
}

static bool regional(uint32_t code)
{
    return code >= 0x1F1E6 && code <= 0x1F1FF;
}

/* Where the last character of the line starts: a UTF-8 code point with the marks, joiners
   and skin tones that belong to it, and flags as pairs, as the desktop draws them */
static uint32_t last_character(const char *line, uint32_t length)
{
    uint32_t start;
    uint32_t code = code_before(line, length, &start);
    bool flag = regional(code);
    while (start > 0)
    {
        uint32_t before;
        uint32_t previous = code_before(line, start, &before);
        bool modifier = code == 0xFE0F || code == 0x20E3 || code == 0x200D ||
                        (code >= 0x1F3FB && code <= 0x1F3FF) || (code >= 0xE0020 && code <= 0xE007F);
        if (modifier || previous == 0x200D || (flag && regional(previous)))
        {
            flag = false;
            start = before;
            code = previous;
        }
        else
            break;
    }
    return start;
}

/* The typed line erased from the screen and given text in its place; its new length */
static uint32_t replace_line(char *line, uint32_t length, uint32_t capacity, const char *text)
{
    while (length)
    {
        length = last_character(line, length);
        console_backspace();
    }
    while (text[length] && length + 1 < capacity)
    {
        line[length] = text[length];
        console_putc(text[length]);
        ++length;
    }
    return length;
}

static void remember(pty_t *pty, const char *line, uint32_t length)
{
    if (input_hidden || !length || length >= HISTORY_WIDTH)
        return;
    if (pty->history_count)
    {
        const char *last = pty->history[pty->history_count - 1];
        uint32_t i = 0;
        while (i < length && last[i] == line[i])
            ++i;
        if (i == length && !last[i])
            return; /* the same line again */
    }
    if (pty->history_count == HISTORY_LINES)
    {
        for (uint32_t k = 1; k < HISTORY_LINES; ++k)
            for (uint32_t i = 0; i < HISTORY_WIDTH; ++i)
                pty->history[k - 1][i] = pty->history[k][i];
        --pty->history_count;
    }
    char *slot = pty->history[pty->history_count++];
    for (uint32_t i = 0; i < length; ++i)
        slot[i] = line[i];
    slot[length] = '\0';
}

bool pty_read_line(const char *prompt, char *line, uint32_t capacity)
{
    process_t *self = process_current;
    pty_t *pty = self ? self->pty : 0;
    if (!pty)
        return false;
    console_print(prompt);
    uint32_t length = 0;
    /* Up and Down go through the history; at its end is what was typed before going in */
    uint32_t browsing = pty->history_count;
    char draft[HISTORY_WIDTH];
    draft[0] = '\0';
    /* bytes 0x80 to 0xBF that go on a UTF-8 character; others in KEY_UP..KEY_ALT_UP are keys */
    uint32_t utf8_left = 0;
    ++pty->readers;
    pty->notified = false;
    notify(pty);
    for (;;)
    {
        uint8_t key;
        while (!take_key(pty, &key))
        {
            if (self->killed || !pty->owner)
            {
                --pty->readers;
                line[length] = '\0';
                if (self->killed)
                    process_exit(-1);
                return true;
            }
            scheduler_block(pty->keys, 0);
        }
        if (key == '\n')
            break;
        if (!utf8_left && key >= KEY_UP && key <= KEY_ALT_UP)
        {
            /* a key without a character: never a byte of the line */
            if (key == KEY_UP && !input_hidden && browsing > 0)
            {
                if (browsing == pty->history_count)
                {
                    uint32_t i = 0;
                    for (; i < length && i + 1 < HISTORY_WIDTH; ++i)
                        draft[i] = line[i];
                    draft[i] = '\0';
                }
                length = replace_line(line, length, capacity, pty->history[--browsing]);
            }
            else if (key == KEY_DOWN && !input_hidden && browsing < pty->history_count)
            {
                ++browsing;
                length = replace_line(line, length, capacity,
                                      browsing == pty->history_count ? draft : pty->history[browsing]);
            }
            continue;
        }
        if (key == '\t' && !utf8_left)
        {
            if (!input_hidden)
                length = input_tab(prompt, line, length, capacity, last_character);
            continue;
        }
        if (key >= 0xC0)
            utf8_left = key >= 0xF0 ? 3u : key >= 0xE0 ? 2u : 1u;
        else if (key >= 0x80 && utf8_left)
            --utf8_left;
        else
            utf8_left = 0;
        if (key == '\b')
        {
            if (length)
            {
                length = last_character(line, length);
                console_backspace();
            }
        }
        else if (key >= 32 && key != 127 && length + 1 < capacity)
        {
            line[length++] = (char)key;
            console_putc(input_hidden ? '*' : (char)key);
        }
    }
    console_putc('\n');
    line[length] = '\0';
    remember(pty, line, length);
    --pty->readers;
    pty->notified = false;
    notify(pty);
    return true;
}

int pty_poll(input_event_t *event)
{
    process_t *self = process_current;
    pty_t *pty = self ? self->pty : 0;
    if (!pty)
        return -1;
    uint8_t key;
    if (!take_key(pty, &key))
        return 0;
    *event = (input_event_t){.type = INPUT_KEY, .key = key};
    return 1;
}

void pty_detach(process_t *process)
{
    pty_t *pty = process->pty;
    if (!pty)
        return;
    process->pty = 0;
    if (pty->owner == process->pid)
    {
        pty->owner = 0;
        for (process_t *user = process_first(); user; user = user->next)
            if (user->pty == pty && user->state != PROCESS_STATE_EXITED)
                process_stop(user);
        scheduler_wake(pty->output);
        scheduler_wake(pty->keys);
    }
    if (--pty->attached)
        return;
    for (pty_t **link = &terminals; *link; link = &(*link)->next)
        if (*link == pty)
        {
            *link = pty->next;
            break;
        }
    kfree(pty);
}
