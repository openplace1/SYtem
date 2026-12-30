/* The main program of a fuzz target built without libFuzzer (tools/fuzz/README.TXT). Every
   target defines LLVMFuzzerTestOneInput; with clang -fsanitize=fuzzer libFuzzer calls it, and
   with this file the same target runs anywhere:

     fuzz_png FILE...            each file once (the regression inputs of make check)
     fuzz_png -runs=N DIR...     the files of the directories, then N inputs made from them
                                 by small random changes (a fixed seed, so a run repeats)

   AddressSanitizer and UBSan stop the program at the first fault with a report; the input that
   caused it is then written to fuzz-crash.bin. */
#ifndef _DEFAULT_SOURCE /* the Makefile gives it too: the -include of fuzz_fs comes first */
#define _DEFAULT_SOURCE
#endif
#include <dirent.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerInitialize(int *argc, char ***argv) __attribute__((weak));
void __sanitizer_set_death_callback(void (*callback)(void));

#define INPUT_LIMIT (1u << 20)
#define SEED_LIMIT 512

static uint8_t *seeds[SEED_LIMIT];
static size_t seed_sizes[SEED_LIMIT];
static unsigned seed_count;
static uint64_t random_state = 0x9E3779B97F4A7C15ull;

static uint32_t next_random(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return (uint32_t)(random_state >> 16);
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    uint8_t *data = malloc(INPUT_LIMIT);
    *size = data ? fread(data, 1, INPUT_LIMIT, file) : 0;
    fclose(file);
    return data;
}

static const uint8_t *current;
static size_t current_size;
static const char *current_name; /* the file it came from, or 0 for a changed one */

static void save_crash(void)
{
    if (current_name)
        fprintf(stderr, "the input was %s\n", current_name);
    FILE *file = current ? fopen("fuzz-crash.bin", "wb") : 0;
    if (file)
    {
        fwrite(current, 1, current_size, file);
        fclose(file);
        fprintf(stderr, "the input is in fuzz-crash.bin (%zu bytes)\n", current_size);
    }
    current = 0;
}

/* UBSan ends the program without the death callback of AddressSanitizer; with abort_on_error
   it raises SIGABRT, and the input is saved then. */
const char *__ubsan_default_options(void)
{
    return "print_stacktrace=1:abort_on_error=1";
}

static void on_abort(int signal_number)
{
    save_crash();
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}

/* One input in its own block of exactly its size, so that reading past it is caught */
static void run_one(const uint8_t *data, size_t size)
{
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy)
        return;
    memcpy(copy, data, size);
    current = copy;
    current_size = size;
    LLVMFuzzerTestOneInput(copy, size);
    current = 0;
    free(copy);
}

static void add_seed(const char *path)
{
    size_t size = 0;
    uint8_t *data = read_file(path, &size);
    if (!data)
    {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    current_name = path;
    run_one(data, size);
    current_name = 0;
    if (seed_count < SEED_LIMIT)
    {
        seeds[seed_count] = data;
        seed_sizes[seed_count++] = size;
    }
    else
        free(data);
}

static void add_path(const char *path)
{
    struct stat info;
    if (stat(path, &info) != 0)
    {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    if (!S_ISDIR(info.st_mode))
    {
        add_seed(path);
        return;
    }
    struct dirent **names;
    int count = scandir(path, &names, 0, alphasort);
    for (int i = 0; i < count; ++i)
    {
        if (names[i]->d_name[0] != '.')
        {
            char full[4096];
            snprintf(full, sizeof(full), "%s/%s", path, names[i]->d_name);
            add_path(full);
        }
        free(names[i]);
    }
    free(names);
}

/* Bit flips, interesting bytes, copied and removed runs, and pieces of another seed */
static size_t mutate(uint8_t *data, size_t size, size_t limit)
{
    static const uint8_t interesting[] = {0, 1, 0x7F, 0x80, 0xFF, 0xFE, 0x10, 0x40};
    unsigned changes = 1 + next_random() % 8;
    for (unsigned change = 0; change < changes; ++change)
    {
        size_t at = size ? next_random() % size : 0;
        switch (next_random() % 7)
        {
        case 0:
            if (size)
                data[at] ^= (uint8_t)(1u << (next_random() % 8));
            break;
        case 1:
            if (size)
                data[at] = interesting[next_random() % sizeof(interesting)];
            break;
        case 2:
            if (size)
                data[at] = (uint8_t)next_random();
            break;
        case 3: /* remove a run */
            if (size > 1)
            {
                size_t length = 1 + next_random() % (size - at < 64 ? size - at : 64);
                memmove(data + at, data + at + length, size - at - length);
                size -= length;
            }
            break;
        case 4: /* repeat a run */
            if (size && size < limit)
            {
                size_t length = 1 + next_random() % (size - at < 64 ? size - at : 64);
                if (length > limit - size)
                    length = limit - size;
                memmove(data + at + length, data + at, size - at);
                size += length;
            }
            break;
        case 5: /* a 16- or 32-bit number at a random place */
            if (size >= 4)
            {
                uint32_t value = next_random() % 3 == 0 ? 0xFFFFFFFFu : next_random() >> (next_random() % 32);
                memcpy(data + (at > size - 4 ? size - 4 : at), &value, next_random() % 2 ? 2 : 4);
            }
            break;
        default: /* a piece of another seed */
            if (seed_count && size)
            {
                unsigned other = next_random() % seed_count;
                if (seed_sizes[other])
                {
                    size_t from = next_random() % seed_sizes[other];
                    size_t length = 1 + next_random() % 32;
                    if (length > seed_sizes[other] - from)
                        length = seed_sizes[other] - from;
                    if (length > size - at)
                        length = size - at;
                    memcpy(data + at, seeds[other] + from, length);
                }
            }
            break;
        }
    }
    return size;
}

int main(int argc, char **argv)
{
    unsigned long runs = 0;
    int first = 1;
    for (; first < argc && argv[first][0] == '-'; ++first)
        if (strncmp(argv[first], "-runs=", 6) == 0)
            runs = strtoul(argv[first] + 6, 0, 10);
        else if (strncmp(argv[first], "-seed=", 6) == 0)
            random_state = strtoull(argv[first] + 6, 0, 10) | 1u;
        else
        {
            fprintf(stderr, "unknown option %s\n", argv[first]);
            return 2;
        }
    if (first == argc)
    {
        fprintf(stderr, "usage: %s [-runs=N] [-seed=N] FILE-OR-DIR...\n", argv[0]);
        return 2;
    }
    __sanitizer_set_death_callback(save_crash);
    signal(SIGABRT, on_abort);
    if (LLVMFuzzerInitialize)
        LLVMFuzzerInitialize(&argc, &argv);
    for (int i = first; i < argc; ++i)
        add_path(argv[i]);
    unsigned inputs = seed_count;
    uint8_t *work = malloc(INPUT_LIMIT);
    for (unsigned long run = 0; run < runs && seed_count && work; ++run)
    {
        unsigned seed = next_random() % seed_count;
        size_t size = seed_sizes[seed];
        memcpy(work, seeds[seed], size);
        size = mutate(work, size, INPUT_LIMIT);
        run_one(work, size);
    }
    free(work);
    printf("%s: %u inputs, %lu changed ones, no faults\n", argv[0], inputs, runs);
    for (unsigned i = 0; i < seed_count; ++i)
        free(seeds[i]);
    return 0;
}
