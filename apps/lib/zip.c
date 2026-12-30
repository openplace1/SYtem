#include "zip.h"
#include "inflate.h"

#define END_SIGNATURE 0x06054B50u
#define CENTRAL_SIGNATURE 0x02014B50u
#define LOCAL_SIGNATURE 0x04034B50u
#define END_SIZE 22u
#define CENTRAL_SIZE 46u
#define LOCAL_SIZE 30u
#define COMMENT_LIMIT 65535u

static uint16_t little16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t little32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool read_all(const zip_t *zip, uint32_t offset, uint8_t *buffer, uint32_t size)
{
    return offset <= zip->size && size <= zip->size - offset && zip->read(zip->context, offset, buffer, size) == size;
}

int zip_open(zip_t *zip, zip_read_t read, void *context, uint32_t size)
{
    *zip = (zip_t){.read = read, .context = context, .size = size};
    if (size < END_SIZE)
        return ZIP_NOT_ZIP;
    /* the end record is in the last 22 + 65535 bytes (it may have a comment) */
    static uint8_t tail[END_SIZE + COMMENT_LIMIT];
    uint32_t length = size < sizeof(tail) ? size : (uint32_t)sizeof(tail), start = size - length;
    if (!read_all(zip, start, tail, length))
        return ZIP_READ;
    for (uint32_t i = length - END_SIZE + 1; i-- > 0;)
    {
        const uint8_t *r = tail + i;
        if (little32(r) != END_SIGNATURE || start + i + END_SIZE + little16(r + 20) != size)
            continue;
        uint16_t disk = little16(r + 4), first_disk = little16(r + 6);
        uint16_t here = little16(r + 8), entries = little16(r + 10);
        uint32_t directory_size = little32(r + 12), directory = little32(r + 16);
        if (entries == 0xFFFFu || directory == 0xFFFFFFFFu || directory_size == 0xFFFFFFFFu)
            return ZIP_ZIP64;
        if (disk || first_disk || here != entries || directory > start + i || directory_size > start + i - directory)
            return ZIP_BROKEN;
        zip->entries = entries;
        zip->directory = directory;
        zip->directory_size = directory_size;
        return ZIP_OK;
    }
    return ZIP_NOT_ZIP;
}

bool zip_next(const zip_t *zip, uint32_t *cursor, zip_entry_t *entry)
{
    *entry = (zip_entry_t){0};
    uint8_t header[CENTRAL_SIZE];
    if (*cursor + CENTRAL_SIZE > zip->directory_size || !read_all(zip, zip->directory + *cursor, header, CENTRAL_SIZE) ||
        little32(header) != CENTRAL_SIGNATURE)
        return false;
    uint16_t flags = little16(header + 8);
    uint32_t name_size = little16(header + 28), extra = little16(header + 30), comment = little16(header + 32);
    uint32_t total = CENTRAL_SIZE + name_size + extra + comment;
    if (total > zip->directory_size - *cursor)
        return false;
    entry->method = little16(header + 10);
    entry->dos_time = little16(header + 12);
    entry->dos_date = little16(header + 14);
    entry->crc = little32(header + 16);
    entry->compressed = little32(header + 20);
    entry->size = little32(header + 24);
    entry->local = little32(header + 42);
    entry->encrypted = (flags & 1u) != 0;
    uint32_t kept = name_size < ZIP_NAME - 1 ? name_size : ZIP_NAME - 1;
    entry->too_long = kept < name_size;
    if (!read_all(zip, zip->directory + *cursor + CENTRAL_SIZE, (uint8_t *)entry->name, kept))
        return false;
    entry->name[kept] = '\0';
    for (uint32_t i = 0; i < kept; ++i)
        if (!entry->name[i])
            entry->name[i] = '_'; /* a NUL inside would cut the name: never a shorter, other path */
    entry->directory = kept && entry->name[kept - 1] == '/';
    *cursor += total;
    return true;
}

int32_t zip_extract(const zip_t *zip, const zip_entry_t *entry, uint8_t *scratch, uint32_t scratch_size,
                    uint8_t *out, uint32_t capacity)
{
    if (entry->encrypted)
        return ZIP_ENCRYPTED;
    if (entry->size == 0xFFFFFFFFu || entry->compressed == 0xFFFFFFFFu || entry->local == 0xFFFFFFFFu)
        return ZIP_ZIP64;
    if (entry->method != 0 && entry->method != 8)
        return ZIP_METHOD;
    if (entry->size > capacity)
        return ZIP_TOO_BIG;
    uint8_t local[LOCAL_SIZE];
    if (!read_all(zip, entry->local, local, LOCAL_SIZE) || little32(local) != LOCAL_SIGNATURE)
        return ZIP_BROKEN;
    uint32_t data = entry->local + LOCAL_SIZE + little16(local + 26) + little16(local + 28);
    if (data < entry->local || data > zip->size || entry->compressed > zip->size - data)
        return ZIP_BROKEN;
    int32_t written;
    if (entry->method == 0)
    {
        if (entry->compressed != entry->size)
            return ZIP_BROKEN;
        if (!read_all(zip, data, out, entry->size))
            return ZIP_READ;
        written = (int32_t)entry->size;
    }
    else
    {
        if (entry->compressed > scratch_size)
            return ZIP_TOO_BIG;
        if (!read_all(zip, data, scratch, entry->compressed))
            return ZIP_READ;
        uint32_t used = 0;
        written = inflate_raw(scratch, entry->compressed, out, capacity, &used);
        if (written == INFLATE_TOO_BIG)
            return ZIP_TOO_BIG;
        if (written < 0 || (uint32_t)written != entry->size)
            return ZIP_BROKEN;
    }
    if (crc32_update(0, out, (uint32_t)written) != entry->crc)
        return ZIP_CRC;
    return written;
}

bool zip_safe_name(const char *name)
{
    unsigned length = 0;
    while (name[length])
        ++length;
    if (length && name[length - 1] == '/')
        --length; /* a folder */
    if (!length)
        return false;
    for (unsigned start = 0; start <= length;)
    {
        unsigned end = start;
        while (end < length && name[end] != '/')
        {
            unsigned char c = (unsigned char)name[end];
            if (c < 32 || c == 127 || c == '\\' || c == ':')
                return false;
            ++end;
        }
        unsigned part = end - start;
        if (!part || (part == 1 && name[start] == '.') || (part == 2 && name[start] == '.' && name[start + 1] == '.'))
            return false;
        start = end + 1;
    }
    return true;
}

const char *zip_error_text(int error)
{
    switch (error)
    {
    case ZIP_NOT_ZIP: return "This is not a ZIP archive.";
    case ZIP_ZIP64: return "The archive needs ZIP64, which is not supported.";
    case ZIP_BROKEN: return "The archive is damaged.";
    case ZIP_METHOD: return "The file is packed with a method that is not supported.";
    case ZIP_ENCRYPTED: return "The file is encrypted.";
    case ZIP_CRC: return "The file is damaged (its CRC-32 differs).";
    case ZIP_TOO_BIG: return "The file is too big.";
    case ZIP_READ: return "The archive could not be read.";
    default: return "The archive could not be read.";
    }
}
