#include "stack.h"

uint16_t net_get16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] << 8 | bytes[1]);
}

uint32_t net_get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

void net_put16(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 8);
    bytes[1] = (uint8_t)value;
}

void net_put32(uint8_t *bytes, uint32_t value)
{
    net_put16(bytes, value >> 16);
    net_put16(bytes + 2, value);
}

uint32_t net_get_address(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

void net_put_address(uint8_t *bytes, uint32_t address)
{
    for (unsigned i = 0; i < 4; ++i)
        bytes[i] = (uint8_t)(address >> (8 * i));
}

uint32_t net_sum(const uint8_t *bytes, uint32_t length, uint32_t sum)
{
    for (uint32_t i = 0; i + 1 < length; i += 2)
        sum += (uint32_t)(bytes[i] << 8 | bytes[i + 1]);
    if (length & 1u)
        sum += (uint32_t)bytes[length - 1] << 8;
    return sum;
}

uint16_t net_fold(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}

uint32_t net_pseudo_sum(uint32_t source, uint32_t destination, uint8_t protocol, uint32_t length)
{
    uint8_t pseudo[12];
    net_put_address(pseudo, source);
    net_put_address(pseudo + 4, destination);
    pseudo[8] = 0;
    pseudo[9] = protocol;
    net_put16(pseudo + 10, length);
    return net_sum(pseudo, sizeof(pseudo), 0);
}

bool net_equal(const void *a, const void *b, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i)
        if (((const uint8_t *)a)[i] != ((const uint8_t *)b)[i])
            return false;
    return true;
}

void waiting_add(waiting_t *waiting, const uint8_t *frame, uint32_t length)
{
    if (waiting->count == WAITING_LIMIT)
    {
        /* the oldest gives way */
        for (unsigned i = 1; i < WAITING_LIMIT; ++i)
        {
            memcpy(waiting->frames[i - 1], waiting->frames[i], waiting->length[i]);
            waiting->length[i - 1] = waiting->length[i];
        }
        --waiting->count;
    }
    memcpy(waiting->frames[waiting->count], frame, length);
    waiting->length[waiting->count++] = length;
}

void waiting_send(waiting_t *waiting, const uint8_t mac[6])
{
    for (unsigned i = 0; i < waiting->count; ++i)
        (void)stack_send_frame(waiting->frames[i], mac, waiting->length[i]);
    waiting->count = 0;
}

/* Port numbers, DNS IDs and TCP sequence numbers come from the kernel's generator. */
uint32_t stack_random(void)
{
    uint32_t value = 0;
    (void)app_api->random(&value, sizeof(value));
    return value;
}

uint32_t stack_now(void)
{
    return app_api->milliseconds();
}

uint32_t stack_sooner(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}
