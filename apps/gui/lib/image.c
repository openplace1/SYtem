#include "gui.h"
#include "lib/picture.h"

/* Pictures: 24- and 32-bit uncompressed BMP files, and PNG, JPEG, GIF and WebP ones in the
   programs linked with the decoders (GUI_PICTURE_OBJECTS in the Makefile: Viewer, Files, Paint,
   Setup, the wallpaper, the compositor and the login screens); kept in shared memory of the program because they do
   not fit its 1 MiB window. The decoders are weak here, so other programs keep BMP only. */
#pragma weak picture_decode
#pragma weak picture_free
#pragma weak picture_decode_small

#define IMAGE_FILE_LIMIT (16u * 1024u * 1024u)
#define IMAGE_SIDE_LIMIT 4096

static uint32_t u32_at(const uint8_t *bytes, uint32_t offset)
{
    return (uint32_t)bytes[offset] | (uint32_t)bytes[offset + 1] << 8 |
           (uint32_t)bytes[offset + 2] << 16 | (uint32_t)bytes[offset + 3] << 24;
}

void image_free(gui_image_t *image)
{
    if (image->shm)
        (void)app_api->shm_unmap(image->shm);
    *image = (gui_image_t){0};
}

bool image_formats(void)
{
    return picture_decode != 0;
}

/* A picture of the decoders into shared memory; what is see-through lies over a checkerboard */
static const char *decoded(const uint8_t *bytes, uint32_t size, int width, int height, gui_image_t *image)
{
    picture_t picture = {0};
    int32_t result = width > 0 && height > 0 && picture_decode_small
                         ? picture_decode_small(bytes, size, 4u * 1024u * 1024u, (uint32_t)width,
                                                (uint32_t)height, &picture)
                         : picture_decode(bytes, size, 4u * 1024u * 1024u, &picture);
    if (result == PICTURE_TOO_BIG)
        return "The picture has more than 4 million pixels.";
    if (result == PICTURE_NO_MEMORY)
        return "Not enough RAM for the picture.";
    if (result == PICTURE_UNSUPPORTED)
        return "This kind of picture cannot be shown.";
    if (result < 0)
        return "The picture is damaged.";
    const char *error = 0;
    uintptr_t address = 0;
    int32_t shm = -1;
    if (picture.width > IMAGE_SIDE_LIMIT || picture.height > IMAGE_SIDE_LIMIT)
        error = "The picture is larger than 4096 x 4096.";
    else if ((shm = app_api->shm_create(picture.width * picture.height * 4u, 0, &address)) < 0)
        error = "Not enough RAM for the picture.";
    if (!error)
    {
        uint32_t *pixels = (uint32_t *)address;
        for (uint32_t y = 0; y < picture.height; ++y)
            for (uint32_t x = 0; x < picture.width; ++x)
            {
                uint32_t c = picture.pixels[y * picture.width + x], a = c >> 24;
                if (a != 255u)
                {
                    uint32_t back = ((x >> 3) ^ (y >> 3)) & 1u ? 0xE4E4E4u : 0xFFFFFFu;
                    uint32_t out = 0;
                    for (int shift = 0; shift < 24; shift += 8)
                        out |= (((c >> shift & 255u) * a + (back >> shift & 255u) * (255u - a) + 127u) / 255u) << shift;
                    c = out;
                }
                pixels[y * picture.width + x] = c & 0xFFFFFFu;
            }
        *image = (gui_image_t){.shm = (uint32_t)shm, .pixels = pixels, .width = (int)picture.width,
                               .height = (int)picture.height};
    }
    picture_free(&picture);
    return error;
}

static const char *load(const char *path, int width, int height, gui_image_t *image);

const char *image_load(const char *path, gui_image_t *image)
{
    return load(path, 0, 0, image);
}

const char *image_load_small(const char *path, int width, int height, gui_image_t *image)
{
    return load(path, width, height, image);
}

static const char *load(const char *path, int width_wanted, int height_wanted, gui_image_t *image)
{
    *image = (gui_image_t){0};
    fat32_entry_t entry;
    if (app_api->stat(path, &entry) != FAT32_OK || entry.directory)
        return "The picture cannot be found.";
    if (entry.size < 54 && !picture_decode)
        return "The file is not a BMP picture.";
    if (entry.size > IMAGE_FILE_LIMIT)
        return "The picture is larger than 16 MiB.";
    uintptr_t raw_address = 0;
    int32_t raw = app_api->shm_create(entry.size, 0, &raw_address);
    if (raw < 0)
        return "Not enough RAM for the picture.";
    const uint8_t *bytes = (const uint8_t *)(uintptr_t)raw_address;
    uint32_t count = 0;
    const char *error = 0;
    if (app_api->read_at(path, 0, (uint8_t *)(uintptr_t)raw_address, entry.size, &count) != FAT32_OK ||
        count != entry.size)
        error = "The picture cannot be read.";
    else if ((entry.size < 54 || bytes[0] != 'B' || bytes[1] != 'M') && picture_decode)
    {
        error = decoded(bytes, entry.size, width_wanted, height_wanted, image);
        (void)app_api->shm_unmap((uint32_t)raw);
        return error;
    }
    else if (bytes[0] != 'B' || bytes[1] != 'M')
        error = "The file is not a BMP picture.";
    uint32_t offset = error ? 0 : u32_at(bytes, 10);
    int32_t width = error ? 0 : (int32_t)u32_at(bytes, 18);
    int32_t height = error ? 0 : (int32_t)u32_at(bytes, 22);
    uint32_t bpp = error ? 0 : (uint32_t)(bytes[28] | bytes[29] << 8);
    uint32_t compression = error ? 0 : u32_at(bytes, 30);
    bool bottom_up = height > 0;
    if (height < 0)
        height = -height;
    uint32_t stride = ((uint32_t)width * bpp + 31u) / 32u * 4u;
    if (!error && (bpp != 24 && bpp != 32))
        error = "Only 24- and 32-bit BMP pictures can be shown.";
    else if (!error && compression != 0 && compression != 3)
        error = "Compressed BMP pictures cannot be shown.";
    else if (!error && (width <= 0 || height <= 0 || width > IMAGE_SIDE_LIMIT || height > IMAGE_SIDE_LIMIT))
        error = "The picture is larger than 4096 x 4096.";
    else if (!error && (uint32_t)(width * height) > 4u * 1024u * 1024u)
        error = "The picture has more than 4 million pixels.";
    else if (!error && offset + stride * (uint32_t)height > entry.size)
        error = "The picture file is cut short.";
    uintptr_t address = 0;
    int32_t shm = -1;
    if (!error)
    {
        shm = app_api->shm_create((uint32_t)(width * height) * 4u, 0, &address);
        if (shm < 0)
            error = "Not enough RAM for the picture.";
    }
    if (!error)
    {
        uint32_t *pixels = (uint32_t *)(uintptr_t)address;
        uint32_t step = bpp / 8;
        for (int y = 0; y < height; ++y)
        {
            const uint8_t *line = bytes + offset + (uint32_t)(bottom_up ? height - 1 - y : y) * stride;
            uint32_t *row = pixels + y * width;
            for (int x = 0; x < width; ++x, line += step)
                row[x] = (uint32_t)line[2] << 16 | (uint32_t)line[1] << 8 | line[0];
        }
        *image = (gui_image_t){.shm = (uint32_t)shm, .pixels = pixels, .width = width, .height = height};
    }
    (void)app_api->shm_unmap((uint32_t)raw);
    return error;
}

/* Mixes two colors; t runs from 0 (all a) to 256 (all b). */
static uint32_t mix(uint32_t a, uint32_t b, uint32_t t)
{
    uint32_t red_blue = (((a & 0xFF00FFu) * (256u - t) + (b & 0xFF00FFu) * t) >> 8) & 0xFF00FFu;
    uint32_t green = (((a & 0x00FF00u) * (256u - t) + (b & 0x00FF00u) * t) >> 8) & 0x00FF00u;
    return red_blue | green;
}

/* Source position of a target pixel center in 1/256 steps, kept inside the picture. */
static int sample(int index, int target, int source)
{
    int position = ((2 * index + 1) * source * 128) / target - 128;
    return position < 0 ? 0 : (position > (source - 1) * 256 ? (source - 1) * 256 : position);
}

/* Pictures made larger, or a little smaller, are blended between the four nearest pixels;
   pictures made much smaller average every pixel that falls into a target pixel. */
void image_scale_part(const gui_image_t *image, const rect_t *part, uint32_t *target, int width, int height,
                      int stride)
{
    static int left[IMAGE_SIDE_LIMIT];
    static int right[IMAGE_SIDE_LIMIT];
    if (width > IMAGE_SIDE_LIMIT)
        width = IMAGE_SIDE_LIMIT;
    int source_w = part->w;
    int source_h = part->h;
    int pitch = image->width;
    const uint32_t *pixels = image->pixels + part->y * pitch + part->x;
    if (width * 2 >= source_w && height * 2 >= source_h)
    {
        for (int x = 0; x < width; ++x)
            left[x] = sample(x, width, source_w);
        for (int y = 0; y < height; ++y)
        {
            int position = sample(y, height, source_h);
            const uint32_t *top = pixels + (position >> 8) * pitch;
            const uint32_t *bottom = (position >> 8) + 1 < source_h ? top + pitch : top;
            uint32_t fy = (uint32_t)position & 255u;
            uint32_t *out = target + y * stride;
            for (int x = 0; x < width; ++x)
            {
                int column = left[x] >> 8;
                int next = column + 1 < source_w ? column + 1 : column;
                uint32_t fx = (uint32_t)left[x] & 255u;
                out[x] = mix(mix(top[column], top[next], fx), mix(bottom[column], bottom[next], fx), fy);
            }
        }
        return;
    }
    for (int x = 0; x < width; ++x)
    {
        left[x] = x * source_w / width;
        right[x] = (x + 1) * source_w / width;
        if (right[x] <= left[x])
            right[x] = left[x] + 1;
    }
    for (int y = 0; y < height; ++y)
    {
        int y0 = y * source_h / height;
        int y1 = (y + 1) * source_h / height;
        y1 = y1 > y0 ? y1 : y0 + 1;
        uint32_t *out = target + y * stride;
        for (int x = 0; x < width; ++x)
        {
            uint32_t red = 0, green = 0, blue = 0, count = 0;
            for (int sy = y0; sy < y1; ++sy)
            {
                const uint32_t *row = pixels + sy * pitch;
                for (int sx = left[x]; sx < right[x]; ++sx)
                {
                    red += row[sx] >> 16 & 255u;
                    green += row[sx] >> 8 & 255u;
                    blue += row[sx] & 255u;
                    ++count;
                }
            }
            out[x] = (red / count) << 16 | (green / count) << 8 | blue / count;
        }
    }
}

void image_scale(const gui_image_t *image, uint32_t *target, int width, int height, int stride)
{
    rect_t whole = {0, 0, image->width, image->height};
    image_scale_part(image, &whole, target, width, height, stride);
}

/* One row of the file for each row of the preview, averaged across. */
bool image_thumbnail(const char *path, uint32_t *target, int width, int height, int stride)
{
    static uint8_t line[IMAGE_SIDE_LIMIT * 4];
    uint8_t header[54];
    uint32_t count = 0;
    if (app_api->read_at(path, 0, header, sizeof(header), &count) != FAT32_OK)
        return false;
    if ((count != sizeof(header) || header[0] != 'B' || header[1] != 'M') && picture_decode)
    {
        /* another kind: decoded (big JPEG files at 1/8 of their sides), then made small */
        gui_image_t picture;
        if (image_load_small(path, width, height, &picture))
            return false;
        image_scale(&picture, target, width, height, stride);
        image_free(&picture);
        return true;
    }
    if (count != sizeof(header) || header[0] != 'B' || header[1] != 'M')
        return false;
    uint32_t offset = u32_at(header, 10);
    int32_t source_w = (int32_t)u32_at(header, 18);
    int32_t source_h = (int32_t)u32_at(header, 22);
    uint32_t bpp = (uint32_t)(header[28] | header[29] << 8);
    uint32_t compression = u32_at(header, 30);
    bool bottom_up = source_h > 0;
    if (source_h < 0)
        source_h = -source_h;
    if ((bpp != 24 && bpp != 32) || (compression != 0 && compression != 3) || source_w <= 0 || source_h <= 0 ||
        source_w > IMAGE_SIDE_LIMIT || source_h > IMAGE_SIDE_LIMIT)
        return false;
    uint32_t pitch = ((uint32_t)source_w * bpp + 31u) / 32u * 4u;
    uint32_t step = bpp / 8;
    for (int y = 0; y < height; ++y)
    {
        int sy = (2 * y + 1) * source_h / (2 * height);
        uint32_t row = (uint32_t)(bottom_up ? source_h - 1 - sy : sy);
        if (app_api->read_at(path, offset + row * pitch, line, pitch, &count) != FAT32_OK || count != pitch)
            return false;
        uint32_t *out = target + y * stride;
        for (int x = 0; x < width; ++x)
        {
            int x0 = x * source_w / width;
            int x1 = (x + 1) * source_w / width;
            x1 = x1 > x0 ? x1 : x0 + 1;
            uint32_t red = 0, green = 0, blue = 0;
            for (int sx = x0; sx < x1; ++sx)
            {
                const uint8_t *pixel = line + (uint32_t)sx * step;
                blue += pixel[0];
                green += pixel[1];
                red += pixel[2];
            }
            uint32_t n = (uint32_t)(x1 - x0);
            out[x] = (red / n) << 16 | (green / n) << 8 | blue / n;
        }
    }
    return true;
}
