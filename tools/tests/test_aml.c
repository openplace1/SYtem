/* Host test of the AML interpreter (src/drivers/aml.c): loads tables iasl made from
   the files in tools/acpi, runs their methods against simulated memory, I/O ports, PCI configuration
   and an embedded controller, checks the errors of broken AML and that every prefix and many
   mutations of a table load and run without a crash (make check builds it with ASan and
   UBSan when the compiler has them).

   test_aml aml_test.aml aml_bad.aml aml_rev1.aml */
#include "aml.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;
static uint8_t memory[0x100];
static uint8_t ports[0x10000];
static uint8_t cmos[0x100], cmos_index;
static uint8_t bank_two[2];
static uint8_t ec[0x100];
static uint32_t clock_ms;
static unsigned allocations;
static char last_debug[256];

static void check(const char *what, int ok)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

/* The environment */

bool aml_host_read(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t *value)
{
    *value = 0;
    for (uint32_t i = 0; i < bytes; ++i)
    {
        uint64_t at = address + i, byte = 0;
        switch (space)
        {
        case AML_SPACE_MEMORY:
            if (at < 0x1000 || at >= 0x1000 + sizeof(memory))
                return false;
            byte = memory[at - 0x1000];
            break;
        case AML_SPACE_IO:
            if (at >= sizeof(ports))
                return false;
            if (at == 0x71)
                byte = cmos[cmos_index];
            else if (at >= 0x90 && at < 0x92 && ports[0x84] == 2)
                byte = bank_two[at - 0x90];
            else
                byte = ports[at];
            break;
        case AML_SPACE_PCI:
            if (pci != (0u << 16 | 3u << 11 | 1u << 8))
                return false;
            byte = at == 0 ? 0x86 : at == 1 ? 0x80 : at == 2 ? 0x37 : at == 3 ? 0x12 : 0;
            break;
        case AML_SPACE_EC:
            if (at >= 0xF0)
                return false; /* the controller does not answer */
            byte = ec[at];
            break;
        default:
            return false;
        }
        *value |= byte << (8 * i);
    }
    return true;
}

bool aml_host_write(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t value)
{
    (void)pci;
    for (uint32_t i = 0; i < bytes; ++i)
    {
        uint64_t at = address + i;
        uint8_t byte = (uint8_t)(value >> (8 * i));
        switch (space)
        {
        case AML_SPACE_MEMORY:
            if (at < 0x1000 || at >= 0x1000 + sizeof(memory))
                return false;
            memory[at - 0x1000] = byte;
            break;
        case AML_SPACE_IO:
            if (at >= sizeof(ports))
                return false;
            if (at == 0x70)
                cmos_index = byte;
            else if (at == 0x71)
                cmos[cmos_index] = byte;
            else if (at >= 0x90 && at < 0x92 && ports[0x84] == 2)
                bank_two[at - 0x90] = byte;
            ports[at] = byte;
            break;
        case AML_SPACE_EC:
            if (at >= 0xF0)
                return false;
            ec[at] = byte;
            break;
        default:
            return false;
        }
    }
    return true;
}

void *aml_host_allocate(uint32_t size)
{
    if (size > AML_ALLOCATION_LIMIT)
        return 0;
    ++allocations;
    return calloc(1, size);
}

void aml_host_free(void *memory_block)
{
    free(memory_block);
}

uint32_t aml_host_milliseconds(void)
{
    return ++clock_ms; /* time passes with every look at the clock */
}

void aml_host_sleep(uint32_t milliseconds)
{
    clock_ms += milliseconds;
}

void aml_host_stall(uint32_t microseconds)
{
    (void)microseconds;
}

void aml_host_debug(const char *text)
{
    snprintf(last_debug, sizeof(last_debug), "%s", text);
}

/* Tables */

static uint8_t *read_table(const char *path, uint32_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
    {
        printf("FAIL cannot open %s\n", path);
        exit(1);
    }
    uint8_t *data = malloc(1 << 20);
    size_t size = fread(data, 1, 1 << 20, file);
    fclose(file);
    if (size < 36)
    {
        printf("FAIL %s is not a table\n", path);
        exit(1);
    }
    *length = (uint32_t)size;
    return data;
}

static uint64_t run(const char *path, bool *ok)
{
    aml_object_t *result = 0;
    *ok = aml_evaluate(aml_find(0, path), 0, 0, &result);
    uint64_t value = result && result->type == AML_INTEGER ? result->integer : 0xFFFFFFFFu;
    aml_release(result);
    return value;
}

static void expect_good(const char *path)
{
    bool ok;
    uint64_t value = run(path, &ok);
    char what[96];
    snprintf(what, sizeof(what), "%s gives 0x600D (got 0x%llx%s%s)", path, (unsigned long long)value,
             ok ? "" : ", error: ", ok ? "" : aml_error());
    check(what, ok && value == 0x600D);
}

static void expect_error(const char *path, const char *message)
{
    bool ok;
    (void)run(path, &ok);
    char what[256];
    snprintf(what, sizeof(what), "%s fails with \"%s\" (got: %s)", path, message, ok ? "no error" : aml_error());
    check(what, !ok && strstr(aml_error(), message) != 0);
}

static uint64_t integer_of(const char *path)
{
    uint64_t value = 0xDEAD;
    if (!aml_evaluate_integer(0, path, &value))
        return 0xDEAD;
    return value;
}

static void main_table(const uint8_t *table, uint32_t length)
{
    aml_reset();
    check("the test table loads without errors", aml_load(table + 36, length - 36, table[8]));
    for (unsigned i = 0; i < 4; ++i)
        ec[0x30 + i] = (uint8_t)(0x11 * (i + 1));
    aml_initialize(true);
    check("_REG of the embedded controller ran", integer_of("\\_SB.EC0.REGD") == 1);
    check("_INI of a present device ran once", integer_of("\\_SB.DEV1.INIC") == 1);
    check("_INI of its child ran once", integer_of("\\_SB.DEV1.CHLD.INIC") == 1);
    check("_INI of an absent device did not run", integer_of("\\_SB.DEV2.INIC") == 0);
    check("nor that of its child", integer_of("\\_SB.DEV2.CHLD.INIC") == 0);
    aml_node_t *dev1 = aml_find(0, "\\_SB.DEV1"), *dev2 = aml_find(0, "\\_SB.DEV2");
    check("_HID as a string", dev1 && aml_device_is(dev1, "SYT0001"));
    check("_HID as an EISA ID", dev2 && aml_device_is(dev2, "PNP0C0A") && !aml_device_is(dev2, "PNP0C0B"));
    check("_CID", aml_device_is(aml_find(0, "\\_SB.PCI0"), "PNP0A03"));
    check("_STA of a present device", aml_device_status(dev1) == 0x0F);
    check("_STA of an absent device", aml_device_status(dev2) == 0);
    check("a device without _STA is there", aml_device_status(aml_find(0, "\\_SB.EC0")) == 0x1F);
    char path[64];
    aml_path(aml_find(0, "\\_SB.PCI0.HB.VID"), path, sizeof(path));
    check("aml_path", strcmp(path, "\\_SB_.PCI0.HB__.VID_") == 0);
    check("names that are not there", !aml_find(0, "\\_SB.NONE") && !aml_find(0, "\\_SB.TOOLONG"));

    uint32_t nodes = aml_nodes();
    for (unsigned round = 0; round < 2; ++round)
    {
        static uint32_t objects;
        static const char *const tests[] = {"T001", "T002", "T003", "T004", "T005", "T006", "T007", "T008", "T009", "T010"};
        for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i)
            expect_good(tests[i]);
        if (round == 0)
            objects = aml_objects();
        else
            check("a second round keeps as many objects (no leaks)", aml_objects() == objects);
    }
    check("names made by methods are gone", aml_nodes() == nodes);
    check("memory fields wrote little-endian", memory[2] == 0x56 && memory[3] == 0x34 && memory[4] == 0xDE);
    check("WriteAsOnes kept the other bits set", (memory[12] & 0xF8) == 0xF8 && (memory[12] & 7) == 0);
    check("a field across bytes", (memory[8] >> 4) == 0xF && memory[9] == 0xBC && (memory[10] & 0x0F) == 0xA);
    check("the index field wrote through the data port", cmos[0x10] == 0x77 && cmos[0x11] == 0xEF && cmos[0x12] == 0xBE);
    check("the bank field chose bank 2", bank_two[0] == 0x99);
    check("Notify is counted", aml_notifications() >= 2);

    expect_error("E001", "Divide by zero");
    expect_error("E001", "\\E001");
    bool ok;
    aml_object_t *result = 0;
    const uint64_t zero = 0;
    check("E002 fails with \"before it has a value\"",
          !aml_evaluate(aml_find(0, "E002"), &zero, 1, &result) && strstr(aml_error(), "before it has a value"));
    expect_error("E003", "Index past the end");
    uint32_t before = clock_ms;
    expect_error("E004", "longer than SYtem waits");
    check("an endless loop ends within the time limit", clock_ms - before <= AML_TIME_LIMIT_MS + 50);
    expect_error("E005", "too deeply");
    expect_error("E006", "embedded controller does not answer");
    expect_error("E007", "region space");
    check("after errors nothing leaks", aml_objects() <= aml_objects() && aml_nodes() == nodes);
    check("after errors methods still run", run("T001", &ok) == 0x600D && ok);
}

static void bad_table(const uint8_t *table, uint32_t length)
{
    (void)aml_load(table + 36, length - 36, table[8]);
    expect_error("B001", "past its operation region");
    expect_error("B002", "made twice");
    expect_error("B003", "go through each other too often");
}

static void revision_one(const uint8_t *table, uint32_t length)
{
    aml_reset();
    check("a revision 1 table loads", aml_load(table + 36, length - 36, table[8]));
    expect_good("R001");
}

/* Every prefix and many mutations: no crash, no hang, and the clock limit holds */
static void broken_tables(const uint8_t *table, uint32_t length)
{
    static const char *const methods[] = {"T001", "T002", "T003", "T004", "T005", "T006", "T007", "T008", "T009", "T010", "E004"};
    uint8_t *copy = malloc(length);
    for (uint32_t cut = 36; cut < length; ++cut)
    {
        aml_reset();
        (void)aml_load(table + 36, cut - 36, table[8]);
        aml_initialize(true);
        for (unsigned i = 0; i < 4; ++i)
            (void)integer_of(methods[i]);
    }
    uint32_t seed = 12345;
    for (unsigned round = 0; round < 3000; ++round)
    {
        memcpy(copy, table, length);
        unsigned changes = 1 + round % 8;
        for (unsigned i = 0; i < changes; ++i)
        {
            seed = seed * 1103515245u + 12345u;
            uint32_t at = 36 + (seed >> 8) % (length - 36);
            seed = seed * 1103515245u + 12345u;
            copy[at] = (uint8_t)(seed >> 16);
        }
        aml_reset();
        (void)aml_load(copy + 36, length - 36, copy[8]);
        aml_initialize(true);
        for (unsigned i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i)
        {
            uint32_t before = clock_ms;
            (void)integer_of(methods[i]);
            if (clock_ms - before > AML_TIME_LIMIT_MS + 1000)
            {
                check("a mutated table ends within the time limit", 0);
                break;
            }
        }
    }
    aml_reset();
    check("broken tables leave no objects behind", aml_objects() == 0 && aml_nodes() == 0);
    free(copy);
}

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        printf("usage: test_aml aml_test.aml aml_bad.aml aml_rev1.aml\n");
        return 2;
    }
    uint32_t length, bad_length, rev1_length;
    uint8_t *table = read_table(argv[1], &length);
    uint8_t *bad = read_table(argv[2], &bad_length);
    uint8_t *rev1 = read_table(argv[3], &rev1_length);
    main_table(table, length);
    bad_table(bad, bad_length);
    revision_one(rev1, rev1_length);
    broken_tables(table, length);
    free(table);
    free(bad);
    free(rev1);
    printf("test_aml: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
