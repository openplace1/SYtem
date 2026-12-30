/* PNG, JPEG, GIF and WebP (apps/lib/picture.c, inflate.c, webp.c): the size a picture says it
   has, then the decoder with a limit of a million pixels, then a smaller copy. */
#include "lib/picture.h"
#include <stddef.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 0xFFFFFFFFu)
        return 0;
    uint32_t width = 0, height = 0;
    (void)picture_size(data, (uint32_t)size, &width, &height);
    picture_t picture = {0};
    if (picture_decode(data, (uint32_t)size, 1u << 20, &picture) == 0)
    {
        picture_t small = {0};
        if (picture_scale(&picture, picture.width / 2 + 1, picture.height / 3 + 1, &small) == 0)
            picture_free(&small);
        picture_free(&picture);
    }
    return 0;
}
