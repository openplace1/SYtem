#include "gui.h"

/* SYtem screen recordings (.svr, README: Nagrywanie ekranu). The file starts with a header of
   32 bytes: "SVR1", the width and the height (16 bits each), frames per second, the number of
   frames and the length in milliseconds (32 bits each), 12 bytes of zeros. Each frame follows
   as its size in bytes, its time in milliseconds from the start (32 bits each) and runs over
   the pixels row by row: the number of pixels that stay as they were, the number that change
   (both LEB128 numbers) and the changed ones as red, green, blue bytes. The first frame
   changes every pixel. All numbers are little-endian. */

static uint8_t *put_number(uint8_t *out, uint8_t *end, uint32_t value)
{
    do
    {
        if (out >= end)
            return 0;
        uint8_t byte = value & 0x7Fu;
        value >>= 7;
        *out++ = value ? (uint8_t)(byte | 0x80u) : byte;
    } while (value);
    return out;
}

uint32_t svr_encode(const uint32_t *before, const uint32_t *now, uint32_t pixels, uint8_t *out,
                    uint32_t capacity)
{
    uint8_t *at = out, *end = out + capacity;
    uint32_t i = 0;
    while (i < pixels)
    {
        uint32_t same = i;
        while (before && same < pixels && (before[same] & 0xFFFFFFu) == (now[same] & 0xFFFFFFu))
            ++same;
        uint32_t changed = same;
        /* a short run of equal pixels inside changes costs less as changes */
        while (changed < pixels)
        {
            if (before && (before[changed] & 0xFFFFFFu) == (now[changed] & 0xFFFFFFu))
            {
                uint32_t run = changed;
                while (run < pixels && run - changed < 4 && (before[run] & 0xFFFFFFu) == (now[run] & 0xFFFFFFu))
                    ++run;
                if (run - changed >= 4 || run == pixels)
                    break;
                changed = run;
            }
            else
                ++changed;
        }
        if (!(at = put_number(at, end, same - i)) || !(at = put_number(at, end, changed - same)))
            return 0;
        if ((uint32_t)(end - at) < (changed - same) * 3u)
            return 0;
        for (uint32_t p = same; p < changed; ++p)
        {
            *at++ = (uint8_t)(now[p] >> 16);
            *at++ = (uint8_t)(now[p] >> 8);
            *at++ = (uint8_t)now[p];
        }
        i = changed;
    }
    return (uint32_t)(at - out);
}

static bool take_number(const uint8_t **at, const uint8_t *end, uint32_t *value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 35; shift += 7)
    {
        if (*at >= end)
            return false;
        uint8_t byte = *(*at)++;
        *value |= (uint32_t)(byte & 0x7Fu) << shift;
        if (!(byte & 0x80u))
            return true;
    }
    return false;
}

bool svr_decode(const uint8_t *data, uint32_t size, uint32_t *frame, uint32_t pixels)
{
    const uint8_t *at = data, *end = data + size;
    uint32_t i = 0;
    while (at < end)
    {
        uint32_t same, changed;
        if (!take_number(&at, end, &same) || !take_number(&at, end, &changed) || same > pixels - i ||
            changed > pixels - i - same || (uint32_t)(end - at) < changed * 3u)
            return false;
        i += same;
        for (uint32_t p = 0; p < changed; ++p, at += 3)
            frame[i++] = (uint32_t)at[0] << 16 | (uint32_t)at[1] << 8 | at[2];
    }
    return i <= pixels;
}

bool svr_header(const uint8_t *data, uint32_t size, svr_info_t *info)
{
    if (size < SVR_HEADER || data[0] != 'S' || data[1] != 'V' || data[2] != 'R' || data[3] != '1')
        return false;
    info->width = (uint32_t)data[4] | (uint32_t)data[5] << 8;
    info->height = (uint32_t)data[6] | (uint32_t)data[7] << 8;
    info->fps = svr_get32(data + 8);
    info->frames = svr_get32(data + 12);
    info->length_ms = svr_get32(data + 16);
    return info->width && info->height && info->width <= 4096 && info->height <= 4096;
}

uint32_t svr_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

void svr_put32(uint8_t *p, uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}
