#include "bootscreen.h"
#include "complete.h"
#include "heap.h"
#include "kernel_app.h"
#include "console.h"
#include "driver.h"
#include "input.h"
#include "power.h"
#include "keyboard.h"
#include "mouse.h"
#include "process.h"
#include "pty.h"
#include "scheduler.h"
#include "serial.h"
#include "session.h"
#include "timer.h"
#include <stdint.h>

#define QUEUE_SIZE 256u

/* Keys and mouse events wait here until a program takes them; a full queue leaves the
   remaining bytes in the devices instead of dropping them, but what the input driver has
   read is dropped. While the desktop runs, every event goes to the compositor instead. */
static input_event_t queue[QUEUE_SIZE];
static unsigned queue_head;
static unsigned queue_count;
static uint8_t input_channel;
static uint32_t last_input_ms;

static void deliver(const input_event_t *event)
{
    last_input_ms = timer_milliseconds();
    if (!session_route_input(event) && queue_count < QUEUE_SIZE)
        queue[(queue_head + queue_count++) % QUEUE_SIZE] = *event;
}

static void push_key(char c, uint8_t modifiers)
{
    input_event_t event = {.type = INPUT_KEY, .key = (uint8_t)c, .buttons = modifiers};
    deliver(&event);
}

void input_pump(void)
{
    unsigned before = queue_count;
    for (unsigned i = 0; i < 64 && queue_count < QUEUE_SIZE; ++i)
    {
        char c = serial_poll();
        if (!c)
            break;
        push_key(c, 0);
    }
    bool driver = driver_role_running(DRIVER_ROLE_INPUT);
    for (unsigned i = 0; i < 64 && !driver && queue_count < QUEUE_SIZE && keyboard_pending(); ++i)
    {
        char c = keyboard_poll();
        if (c)
            push_key(c, keyboard_modifiers());
    }
    input_event_t event;
    while (queue_count < QUEUE_SIZE && mouse_poll(&event))
    {
        event.key = keyboard_modifiers();
        deliver(&event);
    }
    if (queue_count != before)
        scheduler_wake(&input_channel);
}

void input_handover(bool to_driver)
{
    if (!to_driver)
        keyboard_enable();
    mouse_handover(to_driver);
}

void input_driver_keys(const uint8_t *codes, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        char c = keyboard_translate(codes[i]);
        if (c)
            push_key(c, keyboard_modifiers());
    }
    scheduler_wake(&input_channel);
}

void input_driver_mouse(const driver_mouse_t *mouse)
{
    mouse_driver_report(mouse);
    input_event_t event;
    while (mouse_poll(&event))
    {
        event.key = keyboard_modifiers();
        deliver(&event);
    }
    scheduler_wake(&input_channel);
}

bool input_take(input_event_t *event)
{
    if (!queue_count)
        return false;
    *event = queue[queue_head];
    queue_head = (queue_head + 1) % QUEUE_SIZE;
    --queue_count;
    return true;
}

void input_awake(void)
{
    last_input_ms = timer_milliseconds();
}

uint32_t input_idle_ms(void)
{
    return timer_milliseconds() - last_input_ms;
}

void input_wake(void)
{
    scheduler_wake(&input_channel);
}

/* Programs in a terminal window get the keys typed there; while the desktop runs, other
   programs get no input. */
bool input_poll(input_event_t *event)
{
    int terminal = pty_poll(event);
    if (terminal >= 0)
        return terminal > 0;
    if (session_active())
        return false;
    bootscreen_end();
    input_pump();
    return input_take(event);
}

/* True while a password is typed: the line shows stars */
bool input_hidden;

void kernel_read_secret(const char *prompt, char *line, uint32_t capacity)
{
    input_hidden = true;
    kernel_read_line(prompt, line, capacity);
    input_hidden = false;
}

/* Tab (complete.h): the last word gets the rest of a name; the part of the line that changes
   is taken back with back() (a character before length) and typed again */
uint32_t input_tab(const char *prompt, char *line, uint32_t length, uint32_t capacity,
                   uint32_t (*back)(const char *line, uint32_t length))
{
    completion_t *c = kmalloc(sizeof(*c));
    if (!c)
        return length;
    c->cwd = app_current_cwd();
    c->list = vfs_list;
    if (line_complete(c, line, length))
    {
        uint32_t word = 0;
        while (c->word[word])
            ++word;
        uint32_t new_length = c->start + word;
        if (new_length < capacity)
        {
            uint32_t keep = c->start;
            while (keep < length && keep < new_length && line[keep] == c->word[keep - c->start])
                ++keep;
            while (length > keep)
            {
                length = back(line, length);
                console_backspace();
            }
            for (uint32_t i = length; i < new_length; ++i)
            {
                if (i >= c->start)
                    line[i] = c->word[i - c->start];
                console_putc(line[i]);
            }
            length = new_length;
        }
        if (c->shown[0])
        {
            console_putc('\n');
            console_print(c->shown);
            console_putc('\n');
            console_print(prompt);
            for (uint32_t i = 0; i < length; ++i)
                console_putc(line[i]);
        }
    }
    kfree(c);
    return length;
}

static uint32_t byte_before(const char *line, uint32_t length)
{
    (void)line;
    return length ? length - 1 : 0;
}

void kernel_read_line(const char *prompt, char *line, uint32_t capacity)
{
    uint32_t length = 0;
    if (!line || !capacity || pty_read_line(prompt, line, capacity))
        return;
    if (!session_active())
        bootscreen_end(); /* a question on the console: its text comes back */
    console_print(prompt);
    for (;;)
    {
        input_event_t event;
        if (process_current && process_current->killed)
            process_exit(-1);
        if (process_current)
            power_deferred(); /* the power button without a desktop */
        if (process_current && session_active())
        {
            scheduler_block(&input_channel, 0);
            continue;
        }
        input_pump();
        if (!input_take(&event))
        {
            if (process_current)
                scheduler_block(&input_channel, 0);
            continue;
        }
        if (event.type != INPUT_KEY)
            continue;
        char c = (char)event.key;
        if (c == '\t')
        {
            if (!input_hidden)
                length = input_tab(prompt, line, length, capacity, byte_before);
            continue;
        }
        if (c == '\n')
        {
            console_putc('\n');
            line[length] = '\0';
            return;
        }
        if (c == '\b')
        {
            if (length)
            {
                --length;
                console_backspace();
            }
        }
        else if (c >= 32 && c <= 126 && length + 1 < capacity)
        {
            line[length++] = c;
            console_putc(input_hidden ? '*' : c);
        }
    }
}
