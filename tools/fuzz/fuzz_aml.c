/* The kernel's AML interpreter (src/drivers/aml.c). The input is an ACPI table (its 36-byte
   header gives the revision) or bare AML. It is loaded, initialized, and then every method
   and named object up to 300 is evaluated with two arguments. Regions read a fixed pattern
   and writes go nowhere; the clock moves 1 ms with every look, so loops end by the time
   limit as well as by the interpreter's own limits. */
#include "aml.h"
#include <stdlib.h>

static uint32_t clock_ms;
static unsigned evaluated;

bool aml_host_read(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t *value)
{
    (void)bytes;
    if (space == AML_SPACE_EC && address >= 0xF0)
        return false; /* an embedded controller that does not answer */
    *value = (address * 0x9E3779B97F4A7C15ull) ^ pci ^ space;
    return true;
}

bool aml_host_write(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t value)
{
    (void)address;
    (void)bytes;
    (void)pci;
    (void)value;
    return space != AML_SPACE_EC || address < 0xF0;
}

void *aml_host_allocate(uint32_t size)
{
    return size > AML_ALLOCATION_LIMIT ? 0 : calloc(1, size);
}

void aml_host_free(void *memory)
{
    free(memory);
}

uint32_t aml_host_milliseconds(void)
{
    return ++clock_ms;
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
    (void)text;
}

static bool visit(aml_node_t *node, void *context)
{
    (void)context;
    uint8_t type = aml_node_type(node);
    if (type == AML_METHOD || type == AML_INTEGER || type == AML_PACKAGE || type == AML_FIELD_UNIT ||
        type == AML_BUFFER_FIELD)
    {
        static const uint64_t arguments[2] = {1, 0xFFFFFFFFu};
        aml_object_t *result = 0;
        (void)aml_evaluate(node, arguments, 2, &result);
        aml_release(result);
    }
    else if (type == AML_DEVICE)
    {
        (void)aml_device_status(node);
        (void)aml_device_is(node, "PNP0C0A");
    }
    char path[80];
    aml_path(node, path, sizeof(path));
    return ++evaluated < 300;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > (1u << 20))
        return 0;
    /* The interpreter runs methods from the bytes it was given: they must stay */
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy)
        return 0;
    for (size_t i = 0; i < size; ++i)
        copy[i] = data[i];
    const uint8_t *aml = copy;
    uint32_t length = (uint32_t)size;
    uint8_t revision = 2;
    if (size >= 36 && (copy[0] == 'D' || copy[0] == 'S') && copy[1] == 'S' && copy[2] == 'D' && copy[3] == 'T')
    {
        aml += 36;
        length -= 36;
        revision = copy[8];
    }
    clock_ms = 0;
    evaluated = 0;
    if (aml_load(aml, length, revision))
    {
        aml_initialize(true);
        aml_walk(visit, 0);
        uint64_t value;
        (void)aml_evaluate_integer(0, "\\_SB.BAT1._STA", &value);
    }
    aml_reset();
    free(copy);
    return 0;
}
