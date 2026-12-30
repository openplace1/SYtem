#ifndef SYTEM_AML_H
#define SYTEM_AML_H
#include <stdbool.h>
#include <stdint.h>

/* A small AML interpreter: enough of ACPI's bytecode to load the DSDT and SSDTs into a
   namespace and run the methods of batteries, AC adapters and sleep states (_STA, _BIF, _BIX,
   _BST, _PSR, _S3_, _PTS, _WAK). It knows integers, strings, buffers, packages, references,
   operation regions with fields (SystemMemory, SystemIO, PCI_Config, EmbeddedControl) and
   the usual statements and operators. Mutexes are always free (one method runs at a time) and
   Wait gives up after its timeout unless Signal came first. What it does not know (Load,
   LoadTable, SMBus and other region spaces) stops the method with a message naming the opcode and
   the method, and nothing else happens: the caller says the feature does not work.

   Every loop, call and allocation has a limit, so broken or hostile AML ends in an error and
   not in a hang or a crash. The interpreter is not reentrant; the kernel calls it with its
   lock held. The same file builds on the host for tools/tests/test_aml.c. */

enum
{
    AML_UNINITIALIZED = 0, /* ObjectType numbers of the ACPI specification */
    AML_INTEGER = 1,
    AML_STRING = 2,
    AML_BUFFER = 3,
    AML_PACKAGE = 4,
    AML_FIELD_UNIT = 5,
    AML_DEVICE = 6,
    AML_EVENT = 7,
    AML_METHOD = 8,
    AML_MUTEX = 9,
    AML_REGION = 10,
    AML_POWER_RESOURCE = 11,
    AML_PROCESSOR = 12,
    AML_THERMAL_ZONE = 13,
    AML_BUFFER_FIELD = 14,
    AML_DEBUG_OBJECT = 16,
    AML_REFERENCE = 20, /* internal: RefOf, Index and names in packages */
    AML_SCOPE = 21      /* internal: \, \_SB and other Scope() nodes */
};

/* Region spaces */
enum
{
    AML_SPACE_MEMORY = 0,
    AML_SPACE_IO = 1,
    AML_SPACE_PCI = 2,
    AML_SPACE_EC = 3
};

typedef struct aml_object aml_object_t;
typedef struct aml_node aml_node_t;

struct aml_object
{
    uint32_t references;
    uint8_t type;
    uint8_t kind; /* AML_REFERENCE: what it points to */
    union
    {
        uint64_t integer;
        struct
        {
            uint32_t length; /* bytes, without the zero a string ends with */
            uint8_t *bytes;
        } buffer;
        struct
        {
            uint32_t count;
            aml_object_t **items;
        } package;
        struct
        {
            aml_node_t *node;     /* a named object */
            aml_object_t *target; /* or an element of a package, buffer or string */
            uint32_t index;
        } reference;
        struct
        {
            aml_object_t *buffer;
            uint32_t bit_offset;
            uint32_t bit_length;
        } field;
    };
};

/* The environment: the kernel (src/drivers/acpi.c) or the host test. pci is
   bus << 16 | device << 11 | function << 8 for PCI_Config. */
bool aml_host_read(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t *value);
bool aml_host_write(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t value);
void *aml_host_allocate(uint32_t size); /* zero-filled, at most AML_ALLOCATION_LIMIT bytes */
void aml_host_free(void *memory);
uint32_t aml_host_milliseconds(void);
void aml_host_sleep(uint32_t milliseconds);
void aml_host_stall(uint32_t microseconds);
void aml_host_debug(const char *text); /* Store (..., Debug) and Fatal */

#define AML_ALLOCATION_LIMIT 2048u
#define AML_TIME_LIMIT_MS 2000u /* one evaluation, Sleep included */

/* Adds a table's AML (the bytes after its 36-byte header) to the namespace. The bytes must
   stay where they are: methods run from them. revision < 2: integers have 32 bits. */
bool aml_load(const uint8_t *aml, uint32_t length, uint8_t revision);
/* After the last table: runs _REG for the embedded controller when there is one (ec) and
   _INI of \_SB and the present devices, as an operating system does. */
void aml_initialize(bool ec);

/* "\\_SB.PCI0.BAT0" or a name relative to scope (0: the root); 0 when it is not there. */
aml_node_t *aml_find(aml_node_t *scope, const char *path);
/* Runs a method (or reads a named object) with up to 7 integer arguments. *result gets a new
   reference (aml_release) or stays 0. False after an error; aml_error tells it. */
bool aml_evaluate(aml_node_t *node, const uint64_t *arguments, unsigned count, aml_object_t **result);
/* aml_evaluate of an integer: false when it fails or gives no integer */
bool aml_evaluate_integer(aml_node_t *scope, const char *path, uint64_t *value);
void aml_release(aml_object_t *object);
const char *aml_error(void);

/* Calls visit for every node of the namespace below the root, parents first, and stops when it
   returns false. */
void aml_walk(bool (*visit)(aml_node_t *node, void *context), void *context);
uint8_t aml_node_type(const aml_node_t *node);
/* The node's path, such as \_SB_.PCI0.BAT0, in text (at least 64 bytes) */
void aml_path(const aml_node_t *node, char *text, unsigned capacity);
/* True when the device's _HID or one of its _CID is id ("PNP0C0A", "ACPI0003") */
bool aml_device_is(aml_node_t *device, const char *id);
/* _STA of a device: bit 0 present, bit 3 working, bit 4 a battery is in; 0x1F without _STA,
   0 when _STA fails */
uint32_t aml_device_status(aml_node_t *device);
/* Counts notifications: Notify (device, value) from methods; the kernel reads battery and
   AC again after one. */
uint32_t aml_notifications(void);
/* Forgets the whole namespace (tests; the kernel loads once) */
void aml_reset(void);
/* Nodes and objects in use, for the tests */
uint32_t aml_nodes(void);
uint32_t aml_objects(void);

#endif
