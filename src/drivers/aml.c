#include "aml.h"

/* The AML interpreter described in aml.h. It walks the bytecode directly: term() reads one
   term at run.pc and returns its value, exec_list() runs a list of them. Objects are counted
   references; named objects are nodes of the namespace. */

#define PATH_LIMIT 16u        /* NameSegs in one name */
#define CALL_LIMIT 12u        /* methods calling methods */
#define NEST_LIMIT 40u        /* terms inside terms, over all calls */
#define CREATED_LIMIT 48u     /* names one call of a method makes */
#define ITEM_LIMIT 255u       /* elements of a package */
#define COPY_DEPTH_LIMIT 8u   /* packages inside packages */
#define OPERATION_LIMIT 4000000u
#define NODE_LIMIT 30000u
#define FIELD_BYTES_LIMIT 256u /* a field read as a buffer */
#define LOAD_ERROR_LIMIT 64u

enum
{
    FLOW_NEXT,
    FLOW_RETURN,
    FLOW_BREAK,
    FLOW_CONTINUE
};

enum
{
    NODE_ALIAS = 22
};

/* AML_REFERENCE kinds */
enum
{
    REF_NODE = 1,
    REF_PACKAGE,
    REF_BUFFER /* also strings */
};

/* fields */
enum
{
    FIELD_PLAIN,
    FIELD_INDEX,
    FIELD_BANK
};

enum
{
    TARGET_NONE,
    TARGET_LOCAL,
    TARGET_ARGUMENT,
    TARGET_NODE,
    TARGET_DEBUG,
    TARGET_REFERENCE
};

typedef struct
{
    bool root;
    uint8_t parents;
    uint8_t count;
    uint32_t segments[PATH_LIMIT];
} path_t;

typedef aml_object_t *(*native_t)(aml_object_t **arguments, unsigned count);

struct aml_node
{
    uint32_t name;
    uint8_t type;
    uint8_t flags; /* method: argument count and serialized; field: access, lock and update rule */
    uint8_t kind;  /* field: FIELD_*; region: PCI address known */
    bool temporary;
    aml_node_t *parent, *child, *next;
    aml_object_t *value; /* named data, a buffer field, the signal count of an event */
    union
    {
        struct
        {
            const uint8_t *code;
            uint32_t length;
            native_t native;
        } method;
        struct
        {
            uint8_t space;
            uint32_t pci;
            uint64_t offset, length;
        } region;
        struct
        {
            aml_node_t *region; /* or the index field */
            aml_node_t *data;   /* the data field, or the bank field */
            uint64_t bank_value;
            uint32_t bit_offset, bit_length;
        } field;
        aml_node_t *alias;
    };
};

typedef struct
{
    aml_object_t *arguments[7];
    aml_object_t *locals[8];
    aml_node_t *method;
    aml_node_t *created[CREATED_LIMIT];
    unsigned created_count;
    aml_object_t *returned;
} frame_t;

typedef struct
{
    uint8_t kind;
    uint8_t index;
    aml_node_t *node;
    aml_object_t *reference;
} target_t;

static struct
{
    const uint8_t *pc;
    aml_node_t *scope;
    frame_t *frame;
    unsigned flow, calls, nest;
    uint32_t operations, started;
    bool failed;
    bool active; /* inside aml_load or aml_evaluate: nested work keeps this state */
} run;

static aml_node_t root = {.name = 0x5F5F5F5Cu /* \___ */, .type = AML_SCOPE};
static bool started;
static uint64_t ones = ~0ull;
static uint32_t node_count, object_count, notifications;
static char error_text[200];
static aml_object_t *term(const uint8_t *end);

/* Text */

static unsigned text_length(const char *text)
{
    unsigned length = 0;
    while (text[length])
        ++length;
    return length;
}

static char *put(char *at, const char *end, const char *text)
{
    while (*text && at + 1 < end)
        *at++ = *text++;
    *at = '\0';
    return at;
}

static char *put_hex(char *at, const char *end, uint64_t value, unsigned digits)
{
    char text[17];
    for (unsigned i = 0; i < digits && i < 16; ++i)
        text[i] = "0123456789ABCDEF"[(value >> (4 * (digits - 1 - i))) & 15u];
    text[digits < 16 ? digits : 16] = '\0';
    return put(at, end, text);
}

static void segment_text(uint32_t segment, char *text)
{
    for (unsigned i = 0; i < 4; ++i)
        text[i] = (char)(segment >> (8 * i));
    text[4] = '\0';
}

void aml_path(const aml_node_t *node, char *text, unsigned capacity)
{
    const aml_node_t *chain[32];
    unsigned depth = 0;
    for (; node && node != &root && depth < 32; node = node->parent)
        chain[depth++] = node;
    char *at = text, *end = text + capacity;
    at = put(at, end, "\\");
    for (unsigned i = depth; i-- > 0;)
    {
        char segment[5];
        segment_text(chain[i]->name, segment);
        at = put(at, end, segment);
        if (i)
            at = put(at, end, ".");
    }
}

/* The first error of an evaluation stays, with the method it happened in. */
static bool fail(const char *text)
{
    if (run.failed)
        return false;
    run.failed = true;
    char *end = error_text + sizeof(error_text);
    char *at = put(error_text, end, text);
    if (run.frame)
    {
        at = put(at, end, " (in ");
        aml_path(run.frame->method, at, (unsigned)(end - at));
        at += text_length(at);
        at = put(at, end, ")");
    }
    return false;
}

static bool fail_code(const char *text, unsigned code)
{
    char message[96];
    char *end = message + sizeof(message);
    char *at = put(message, end, text);
    at = put(at, end, " 0x");
    put_hex(at, end, code, code > 0xFF ? 4 : 2);
    return fail(message);
}

static bool fail_path(const char *text, const path_t *path)
{
    char message[160];
    char *end = message + sizeof(message);
    char *at = put(message, end, text);
    at = put(at, end, ": ");
    if (path->root)
        at = put(at, end, "\\");
    for (unsigned i = 0; i < path->parents; ++i)
        at = put(at, end, "^");
    for (unsigned i = 0; i < path->count; ++i)
    {
        char segment[5];
        segment_text(path->segments[i], segment);
        at = put(at, end, segment);
        if (i + 1 < path->count)
            at = put(at, end, ".");
    }
    return fail(message);
}

const char *aml_error(void)
{
    return error_text[0] ? error_text : "no error";
}

/* Memory */

static void clear(void *memory, uint32_t size)
{
    uint8_t *bytes = memory;
    for (uint32_t i = 0; i < size; ++i)
        bytes[i] = 0;
}

static void copy_bytes(uint8_t *to, const uint8_t *from, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        to[i] = from[i];
}

static void *allocate(uint32_t size)
{
    void *memory = size <= AML_ALLOCATION_LIMIT ? aml_host_allocate(size) : 0;
    if (!memory)
        fail("out of memory for AML objects");
    return memory;
}

static aml_object_t *object(uint8_t type)
{
    aml_object_t *made = allocate(sizeof(*made));
    if (!made)
        return 0;
    made->references = 1;
    made->type = type;
    ++object_count;
    return made;
}

static aml_object_t *keep(aml_object_t *value)
{
    if (value)
        ++value->references;
    return value;
}

void aml_release(aml_object_t *value)
{
    if (!value || --value->references)
        return;
    switch (value->type)
    {
    case AML_STRING:
    case AML_BUFFER:
        aml_host_free(value->buffer.bytes);
        break;
    case AML_PACKAGE:
        for (uint32_t i = 0; i < value->package.count; ++i)
            aml_release(value->package.items[i]);
        aml_host_free(value->package.items);
        break;
    case AML_REFERENCE:
        aml_release(value->reference.target);
        break;
    case AML_BUFFER_FIELD:
        aml_release(value->field.buffer);
        break;
    }
    aml_host_free(value);
    --object_count;
}

static aml_object_t *integer(uint64_t value)
{
    aml_object_t *made = object(AML_INTEGER);
    if (made)
        made->integer = value & ones;
    return made;
}

static aml_object_t *bytes_object(uint8_t type, const uint8_t *data, uint32_t length)
{
    if (length >= AML_ALLOCATION_LIMIT)
    {
        fail("a string or buffer is longer than SYtem keeps");
        return 0;
    }
    aml_object_t *made = object(type);
    if (!made)
        return 0;
    made->buffer.bytes = allocate(length + 1u);
    if (!made->buffer.bytes)
    {
        aml_host_free(made);
        --object_count;
        return 0;
    }
    made->buffer.length = length;
    if (data)
        copy_bytes(made->buffer.bytes, data, length);
    return made;
}

static aml_object_t *string(const char *text)
{
    return bytes_object(AML_STRING, (const uint8_t *)text, text_length(text));
}

static aml_object_t *package_object(uint32_t count)
{
    if (count > ITEM_LIMIT)
    {
        fail("a package has more elements than SYtem keeps");
        return 0;
    }
    aml_object_t *made = object(AML_PACKAGE);
    if (!made)
        return 0;
    made->package.items = allocate(count ? count * (uint32_t)sizeof(aml_object_t *) : 1u);
    if (!made->package.items)
    {
        aml_host_free(made);
        --object_count;
        return 0;
    }
    made->package.count = count;
    return made;
}

/* Store and CopyObject copy data; references and buffer fields stay shared. */
static aml_object_t *copy(aml_object_t *value, unsigned depth)
{
    if (!value)
        return 0;
    switch (value->type)
    {
    case AML_INTEGER:
        return integer(value->integer);
    case AML_STRING:
    case AML_BUFFER:
        return bytes_object(value->type, value->buffer.bytes, value->buffer.length);
    case AML_PACKAGE:
    {
        if (depth >= COPY_DEPTH_LIMIT)
        {
            fail("packages are nested too deeply");
            return 0;
        }
        aml_object_t *made = package_object(value->package.count);
        for (uint32_t i = 0; made && i < value->package.count; ++i)
        {
            made->package.items[i] = copy(value->package.items[i], depth + 1);
            if (run.failed)
            {
                aml_release(made);
                return 0;
            }
        }
        return made;
    }
    default:
        return keep(value);
    }
}

/* Reading AML */

static uint8_t byte(const uint8_t *end)
{
    if (run.failed)
        return 0;
    if (run.pc >= end)
    {
        fail("a term goes past the end of its package");
        return 0;
    }
    return *run.pc++;
}

static uint64_t little(const uint8_t *end, unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= (uint64_t)byte(end) << (8 * i);
    return value;
}

/* PkgLength as a number (fields use it for bit counts) */
static uint32_t length_value(const uint8_t *end)
{
    uint8_t lead = byte(end);
    unsigned extra = lead >> 6;
    uint32_t value = extra ? lead & 0x0Fu : lead & 0x3Fu;
    for (unsigned i = 0; i < extra; ++i)
        value |= (uint32_t)byte(end) << (4 + 8 * i);
    return value;
}

/* PkgLength: the end of the package that starts here */
static const uint8_t *package_end(const uint8_t *end)
{
    const uint8_t *start = run.pc;
    uint32_t length = length_value(end);
    if (run.failed)
        return end;
    if (length > (uint32_t)(end - start) || start + length < run.pc)
    {
        fail("a package is longer than the AML around it");
        return end;
    }
    return start + length;
}

static bool lead_char(uint8_t c)
{
    return c == '_' || (c >= 'A' && c <= 'Z');
}

static bool name_char(uint8_t c)
{
    return lead_char(c) || (c >= '0' && c <= '9');
}

static bool name_start(uint8_t c)
{
    return lead_char(c) || c == '\\' || c == '^' || c == 0x2E || c == 0x2F;
}

static bool parse_path(path_t *path, const uint8_t *end)
{
    *path = (path_t){0};
    if (run.pc < end && *run.pc == '\\')
    {
        path->root = true;
        ++run.pc;
    }
    else
        while (run.pc < end && *run.pc == '^')
        {
            if (++path->parents > 32)
                return fail("a name has too many ^");
            ++run.pc;
        }
    uint8_t first = byte(end);
    unsigned count;
    if (first == 0x00)
        count = 0;
    else if (first == 0x2E)
        count = 2;
    else if (first == 0x2F)
        count = byte(end);
    else
    {
        if (!run.failed)
            --run.pc;
        count = 1;
    }
    if (count > PATH_LIMIT)
        return fail("a name has more parts than SYtem follows");
    for (unsigned i = 0; i < count && !run.failed; ++i)
    {
        if (end - run.pc < 4)
            return fail("a name goes past the end of its package");
        uint32_t segment = 0;
        for (unsigned k = 0; k < 4; ++k)
        {
            if (!(k ? name_char(run.pc[k]) : lead_char(run.pc[k])))
                return fail_code("a name has a character AML does not allow:", run.pc[k]);
            segment |= (uint32_t)run.pc[k] << (8 * k);
        }
        path->segments[i] = segment;
        run.pc += 4;
    }
    path->count = (uint8_t)count;
    return !run.failed;
}

/* The namespace */

static aml_node_t *child(aml_node_t *parent, uint32_t name)
{
    for (aml_node_t *node = parent ? parent->child : 0; node; node = node->next)
        if (node->name == name)
            return node;
    return 0;
}

static aml_node_t *follow(aml_node_t *node)
{
    for (unsigned i = 0; node && node->type == NODE_ALIAS && i < 8; ++i)
        node = node->alias;
    return node && node->type == NODE_ALIAS ? 0 : node;
}

/* search: a single NameSeg is looked for in the scope and then in each parent (ACPI 5.3) */
static aml_node_t *lookup(const path_t *path, aml_node_t *scope, bool search)
{
    aml_node_t *node = path->root || !scope ? &root : scope;
    for (unsigned i = 0; i < path->parents; ++i)
    {
        if (!node->parent)
            return 0;
        node = node->parent;
    }
    if (!path->count)
        return node;
    if (search && path->count == 1 && !path->root && !path->parents)
    {
        for (; node; node = node->parent)
        {
            aml_node_t *found = child(node, path->segments[0]);
            if (found)
                return follow(found);
        }
        return 0;
    }
    for (unsigned i = 0; i < path->count && node; ++i)
        node = follow(child(node, path->segments[i]));
    return node;
}

static void unlink_node(aml_node_t *node)
{
    if (!node->parent)
        return;
    for (aml_node_t **link = &node->parent->child; *link; link = &(*link)->next)
        if (*link == node)
        {
            *link = node->next;
            break;
        }
    node->parent = 0;
}

static void free_node(aml_node_t *node)
{
    unlink_node(node);
    aml_release(node->value);
    aml_host_free(node);
    --node_count;
}

/* Makes a node; 0 when it cannot. A name made twice while a table loads is skipped quietly,
   as other systems do; inside a method it is an error. */
static aml_node_t *create_in(aml_node_t *parent, uint32_t name, uint8_t type)
{
    if (child(parent, name))
    {
        if (run.frame)
        {
            char text[48];
            char *end = text + sizeof(text);
            char segment[5];
            segment_text(name, segment);
            put(put(text, end, "a name is made twice: "), end, segment);
            fail(text);
        }
        return 0;
    }
    if (node_count >= NODE_LIMIT)
    {
        fail("the namespace has more names than SYtem keeps");
        return 0;
    }
    if (run.frame && run.frame->created_count >= CREATED_LIMIT)
    {
        fail("a method makes more names than SYtem keeps");
        return 0;
    }
    aml_node_t *node = allocate(sizeof(*node));
    if (!node)
        return 0;
    node->name = name;
    node->type = type;
    node->parent = parent;
    aml_node_t **link = &parent->child;
    while (*link)
        link = &(*link)->next;
    *link = node;
    ++node_count;
    if (run.frame)
    {
        node->temporary = true;
        run.frame->created[run.frame->created_count++] = node;
    }
    return node;
}

static aml_node_t *create(const path_t *path, uint8_t type)
{
    if (!path->count)
    {
        fail("an object has no name");
        return 0;
    }
    path_t parent_path = *path;
    --parent_path.count;
    aml_node_t *parent = lookup(&parent_path, run.scope, false);
    if (!parent)
    {
        fail_path("the scope of a name does not exist", path);
        return 0;
    }
    return create_in(parent, path->segments[path->count - 1], type);
}

/* Values of names */

static aml_object_t *reference_to(aml_node_t *node)
{
    if (node->temporary)
    {
        fail("a reference to a name a method made is not supported");
        return 0;
    }
    aml_object_t *made = object(AML_REFERENCE);
    if (made)
    {
        made->kind = REF_NODE;
        made->reference.node = node;
    }
    return made;
}

static aml_object_t *field_read(aml_node_t *field);
static bool field_write(aml_node_t *field, aml_object_t *value);
static aml_object_t *bits_read(const uint8_t *bytes, uint32_t bit_offset, uint32_t bits);

static aml_object_t *buffer_field_read(aml_object_t *field)
{
    aml_object_t *buffer = field->field.buffer;
    if ((uint64_t)field->field.bit_offset + field->field.bit_length > (uint64_t)buffer->buffer.length * 8u)
    {
        fail("a buffer field reaches past its buffer");
        return 0;
    }
    return bits_read(buffer->buffer.bytes, field->field.bit_offset, field->field.bit_length);
}

/* The value of a name used as an operand (methods are called by the caller instead). */
static aml_object_t *read_node(aml_node_t *node)
{
    switch (node->type)
    {
    case AML_INTEGER:
    case AML_STRING:
    case AML_BUFFER:
    case AML_PACKAGE:
        if (node->value)
            return keep(node->value);
        fail("a name has no value");
        return 0;
    case AML_UNINITIALIZED:
        fail("a name has no value yet");
        return 0;
    case AML_FIELD_UNIT:
        return field_read(node);
    case AML_BUFFER_FIELD:
        return buffer_field_read(node->value);
    case AML_REFERENCE: /* Name (X, RefOf (Y)) */
        return keep(node->value);
    default:
        return reference_to(node);
    }
}

static aml_object_t *dereference(aml_object_t *reference)
{
    switch (reference->kind)
    {
    case REF_NODE:
    {
        static unsigned depth; /* Name (X, RefOf (X)) */
        aml_node_t *node = reference->reference.node;
        uint8_t type = node->type;
        if (type != AML_INTEGER && type != AML_STRING && type != AML_BUFFER && type != AML_PACKAGE &&
            type != AML_FIELD_UNIT && type != AML_BUFFER_FIELD && type != AML_REFERENCE)
        {
            fail_code("a reference to an object that is not data is used as a value; object type", type);
            return 0;
        }
        if (depth >= 8)
        {
            fail("references point at references too often");
            return 0;
        }
        ++depth;
        aml_object_t *value = read_node(node);
        --depth;
        return value;
    }
    case REF_PACKAGE:
    {
        aml_object_t *item = reference->reference.target->package.items[reference->reference.index];
        if (!item)
            fail("an element of a package has no value");
        return keep(item);
    }
    default:
        return integer(reference->reference.target->buffer.bytes[reference->reference.index]);
    }
}

/* Conversions */

static uint32_t integer_bytes(void)
{
    return ones == ~0ull ? 8u : 4u;
}

static int hex_digit(uint8_t c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool as_integer(aml_object_t *value, uint64_t *result)
{
    if (!value)
        return fail("a value is missing");
    switch (value->type)
    {
    case AML_INTEGER:
        *result = value->integer;
        return true;
    case AML_BUFFER:
    {
        uint64_t number = 0;
        uint32_t count = value->buffer.length < integer_bytes() ? value->buffer.length : integer_bytes();
        for (uint32_t i = 0; i < count; ++i)
            number |= (uint64_t)value->buffer.bytes[i] << (8 * i);
        *result = number;
        return true;
    }
    case AML_STRING:
    {
        /* implicit conversion: hexadecimal digits up to the first other character */
        const uint8_t *text = value->buffer.bytes;
        uint32_t i = 0, length = value->buffer.length;
        if (length >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
            i = 2;
        uint64_t number = 0;
        for (; i < length && hex_digit(text[i]) >= 0; ++i)
            number = number << 4 | (uint64_t)hex_digit(text[i]);
        *result = number & ones;
        return true;
    }
    case AML_REFERENCE:
    {
        aml_object_t *target = dereference(value);
        bool done = target && as_integer(target, result);
        aml_release(target);
        return done;
    }
    default:
        return fail_code("an integer was expected, not object type", value->type);
    }
}

static aml_object_t *integer_text(uint64_t value, bool decimal)
{
    char text[24];
    unsigned length = 0;
    if (decimal)
    {
        char reverse[24];
        unsigned count = 0;
        do
            reverse[count++] = (char)('0' + value % 10u);
        while ((value /= 10u) && count < 20);
        while (count)
            text[length++] = reverse[--count];
        text[length] = '\0';
    }
    else
        put_hex(text, text + sizeof(text), value, integer_bytes() * 2u);
    return string(text);
}

static aml_object_t *as_string(aml_object_t *value)
{
    if (!value)
        return 0;
    switch (value->type)
    {
    case AML_STRING:
        return keep(value);
    case AML_INTEGER:
        return integer_text(value->integer, false);
    case AML_BUFFER:
    {
        uint32_t length = value->buffer.length ? value->buffer.length * 3u - 1u : 0u;
        aml_object_t *made = bytes_object(AML_STRING, 0, length);
        for (uint32_t i = 0; made && i < value->buffer.length; ++i)
        {
            made->buffer.bytes[3 * i] = (uint8_t)"0123456789ABCDEF"[value->buffer.bytes[i] >> 4];
            made->buffer.bytes[3 * i + 1] = (uint8_t)"0123456789ABCDEF"[value->buffer.bytes[i] & 15u];
            if (i + 1 < value->buffer.length)
                made->buffer.bytes[3 * i + 2] = ' ';
        }
        return made;
    }
    case AML_REFERENCE:
    {
        aml_object_t *target = dereference(value);
        aml_object_t *made = target ? as_string(target) : 0;
        aml_release(target);
        return made;
    }
    default:
        fail_code("a string was expected, not object type", value->type);
        return 0;
    }
}

static aml_object_t *as_buffer(aml_object_t *value)
{
    if (!value)
        return 0;
    switch (value->type)
    {
    case AML_BUFFER:
        return keep(value);
    case AML_INTEGER:
    {
        aml_object_t *made = bytes_object(AML_BUFFER, 0, integer_bytes());
        for (uint32_t i = 0; made && i < integer_bytes(); ++i)
            made->buffer.bytes[i] = (uint8_t)(value->integer >> (8 * i));
        return made;
    }
    case AML_STRING: /* with the zero at its end */
        return bytes_object(AML_BUFFER, value->buffer.bytes, value->buffer.length + (value->buffer.length ? 1u : 0u));
    case AML_REFERENCE:
    {
        aml_object_t *target = dereference(value);
        aml_object_t *made = target ? as_buffer(target) : 0;
        aml_release(target);
        return made;
    }
    default:
        fail_code("a buffer was expected, not object type", value->type);
        return 0;
    }
}

/* Operation regions and fields */

static aml_object_t *call(aml_node_t *method, aml_object_t **arguments, unsigned count);

static bool node_integer(aml_node_t *scope, const char *name, uint64_t *value)
{
    aml_node_t *node = aml_find(scope, name);
    if (!node)
        return false;
    aml_object_t *result = node->type == AML_METHOD ? call(node, 0, 0) : read_node(node);
    bool done = result && as_integer(result, value);
    aml_release(result);
    return done;
}

/* PCI_Config: the device is the region's parent (_ADR), the bus that of its host bridge (_BBN). */
static bool pci_address(aml_node_t *region, uint32_t *address)
{
    if (region->kind)
    {
        *address = region->region.pci;
        return true;
    }
    uint64_t device = 0, bus = 0;
    aml_node_t *parent = region->parent;
    if (parent && aml_find(parent, "_ADR") && !node_integer(parent, "_ADR", &device))
        return false;
    for (aml_node_t *node = parent; node; node = node->parent)
        if (child(node, 0x4E42425Fu /* _BBN */) || child(node, 0x4449485Fu /* _HID */))
        {
            bool bridge = aml_device_is(node, "PNP0A03") || aml_device_is(node, "PNP0A08");
            if (run.failed)
                return false;
            if (bridge)
            {
                if (aml_find(node, "_BBN") && !node_integer(node, "_BBN", &bus))
                    return false;
                break;
            }
        }
    region->region.pci = (uint32_t)(bus & 0xFFu) << 16 | (uint32_t)((device >> 16) & 31u) << 11 |
                         (uint32_t)(device & 7u) << 8;
    region->kind = 1;
    *address = region->region.pci;
    return true;
}

static bool field_write_integer(aml_node_t *field, uint64_t value)
{
    aml_object_t *number = integer(value);
    bool done = number && field_write(field, number);
    aml_release(number);
    return done;
}

static bool field_read_integer(aml_node_t *field, uint64_t *value)
{
    aml_object_t *read = field_read(field);
    bool done = read && as_integer(read, value);
    aml_release(read);
    return done;
}

static bool region_access(aml_node_t *field, uint64_t offset, unsigned bytes, uint64_t *value, bool write);

/* One access of the field's width at byte offset within its region. Index and bank fields
   go through other fields, which may be index fields again: a table could chain them without
   end (or in a circle), so the depth is limited. */
static bool unit_access(aml_node_t *field, uint64_t offset, unsigned bytes, uint64_t *value, bool write)
{
    static unsigned depth;
    if (field->kind != FIELD_INDEX && field->kind != FIELD_BANK)
        return region_access(field, offset, bytes, value, write);
    if (depth >= 8)
        return fail("index and bank fields go through each other too often");
    ++depth;
    bool done;
    if (field->kind == FIELD_INDEX)
        done = field_write_integer(field->field.region, offset) &&
               (write ? field_write_integer(field->field.data, *value) : field_read_integer(field->field.data, value));
    else
        done = field_write_integer(field->field.data, field->field.bank_value) &&
               region_access(field, offset, bytes, value, write);
    --depth;
    return done;
}

static bool region_access(aml_node_t *field, uint64_t offset, unsigned bytes, uint64_t *value, bool write)
{
    aml_node_t *region = follow(field->field.region);
    if (!region || region->type != AML_REGION)
        return fail("a field's region is not an operation region");
    if (offset + bytes > region->region.length)
        return fail("a field reaches past its operation region");
    uint8_t space = region->region.space;
    if (space > AML_SPACE_EC)
        return fail_code("SYtem does not reach the region space", space);
    uint32_t pci = 0;
    if (space == AML_SPACE_PCI && !pci_address(region, &pci))
        return false;
    uint64_t address = region->region.offset + offset;
    bool done = write ? aml_host_write(space, address, bytes, pci, *value)
                      : aml_host_read(space, address, bytes, pci, value);
    if (!done)
    {
        char text[80];
        char *end = text + sizeof(text);
        char *at = put(text, end, space == AML_SPACE_EC ? "the embedded controller does not answer at 0x"
                                                        : "a region access failed at 0x");
        put_hex(at, end, address, address > 0xFFFFu ? 8 : 4);
        return fail(text);
    }
    if (bytes < 8)
        *value &= (1ull << (8 * bytes)) - 1u;
    return true;
}

static unsigned access_bytes(const aml_node_t *field)
{
    uint32_t offset = field->field.bit_offset, bits = field->field.bit_length;
    switch (field->flags & 15u)
    {
    case 2:
        return 2;
    case 3:
        return 4;
    case 4:
        return 8;
    case 0: /* AnyAcc: the width of an aligned field, else bytes */
        for (unsigned width = 8; width >= 2; width /= 2)
            if (bits == width * 8u && offset % (width * 8u) == 0)
                return width;
        return 1;
    default:
        return 1;
    }
}

static aml_object_t *bits_read(const uint8_t *bytes, uint32_t bit_offset, uint32_t bits)
{
    if (bits <= integer_bytes() * 8u)
    {
        uint64_t value = 0;
        for (uint32_t i = 0; i < bits; ++i)
            if (bytes[(bit_offset + i) / 8u] >> ((bit_offset + i) % 8u) & 1u)
                value |= 1ull << i;
        return integer(value);
    }
    if (bits > FIELD_BYTES_LIMIT * 8u)
    {
        fail("a field is longer than SYtem reads");
        return 0;
    }
    aml_object_t *made = bytes_object(AML_BUFFER, 0, (bits + 7u) / 8u);
    for (uint32_t i = 0; made && i < bits; ++i)
        if (bytes[(bit_offset + i) / 8u] >> ((bit_offset + i) % 8u) & 1u)
            made->buffer.bytes[i / 8u] |= (uint8_t)(1u << (i % 8u));
    return made;
}

static aml_object_t *field_read(aml_node_t *field)
{
    uint32_t offset = field->field.bit_offset, bits = field->field.bit_length;
    if (bits > FIELD_BYTES_LIMIT * 8u)
    {
        fail("a field is longer than SYtem reads");
        return 0;
    }
    unsigned unit = access_bytes(field), unit_bits = unit * 8u;
    uint8_t data[FIELD_BYTES_LIMIT + 24];
    clear(data, sizeof(data));
    uint32_t first = offset / unit_bits, last = bits ? (offset + bits - 1u) / unit_bits : first;
    /* the units' bits go to data from the first unit's first bit on */
    for (uint32_t number = first; bits && number <= last; ++number)
    {
        uint64_t value = 0;
        if (!unit_access(field, (uint64_t)number * unit, unit, &value, false))
            return 0;
        uint32_t base = (number - first) * unit_bits;
        for (unsigned i = 0; i < unit_bits; ++i)
            if (value >> i & 1u)
                data[(base + i) / 8u] |= (uint8_t)(1u << ((base + i) % 8u));
    }
    return bits_read(data, offset - first * unit_bits, bits);
}

/* The bytes a value gives a field: integers little-endian, strings and buffers as they are */
static aml_object_t *field_source(aml_object_t *value)
{
    if (value && value->type == AML_REFERENCE)
    {
        aml_object_t *target = dereference(value);
        aml_object_t *made = target ? field_source(target) : 0;
        aml_release(target);
        return made;
    }
    if (value && value->type == AML_STRING)
        return bytes_object(AML_BUFFER, value->buffer.bytes, value->buffer.length);
    return as_buffer(value);
}

static bool field_write(aml_node_t *field, aml_object_t *value)
{
    aml_object_t *source = field_source(value);
    if (!source)
        return false;
    uint32_t offset = field->field.bit_offset, bits = field->field.bit_length;
    unsigned unit = access_bytes(field), unit_bits = unit * 8u;
    uint64_t all = unit_bits == 64 ? ~0ull : (1ull << unit_bits) - 1u;
    uint32_t first = offset / unit_bits, last = bits ? (offset + bits - 1u) / unit_bits : first;
    bool done = true;
    for (uint32_t number = first; done && bits && number <= last; ++number)
    {
        uint64_t mask = 0, wanted = 0;
        for (unsigned i = 0; i < unit_bits; ++i)
        {
            uint64_t at = (uint64_t)number * unit_bits + i;
            if (at < offset || at >= (uint64_t)offset + bits)
                continue;
            uint32_t bit = (uint32_t)(at - offset);
            mask |= 1ull << i;
            if (bit / 8u < source->buffer.length && (source->buffer.bytes[bit / 8u] >> (bit % 8u) & 1u))
                wanted |= 1ull << i;
        }
        uint64_t current = 0;
        if (mask != all)
        {
            unsigned rule = field->flags >> 5 & 3u; /* Preserve, WriteAsOnes, WriteAsZeros */
            if (rule == 1)
                current = all;
            else if (rule == 0)
                done = unit_access(field, (uint64_t)number * unit, unit, &current, false);
        }
        uint64_t written = (current & ~mask) | wanted;
        done = done && unit_access(field, (uint64_t)number * unit, unit, &written, true);
    }
    aml_release(source);
    return done;
}

static bool buffer_field_write(aml_object_t *field, aml_object_t *value)
{
    aml_object_t *buffer = field->field.buffer;
    uint32_t offset = field->field.bit_offset, bits = field->field.bit_length;
    if ((uint64_t)offset + bits > (uint64_t)buffer->buffer.length * 8u)
        return fail("a buffer field reaches past its buffer");
    aml_object_t *source = field_source(value);
    if (!source)
        return false;
    for (uint32_t i = 0; i < bits; ++i)
    {
        bool set = i / 8u < source->buffer.length && (source->buffer.bytes[i / 8u] >> (i % 8u) & 1u);
        uint8_t *at = &buffer->buffer.bytes[(offset + i) / 8u];
        uint8_t bit = (uint8_t)(1u << ((offset + i) % 8u));
        *at = set ? (uint8_t)(*at | bit) : (uint8_t)(*at & ~bit);
    }
    aml_release(source);
    return true;
}

/* Targets */

static bool store_node(aml_node_t *node, aml_object_t *value);

static void parse_target(target_t *target, const uint8_t *end)
{
    *target = (target_t){0};
    if (run.failed || run.pc >= end)
    {
        fail("a target is missing");
        return;
    }
    uint8_t op = *run.pc;
    if (op == 0x00)
    {
        ++run.pc;
        return;
    }
    if (op >= 0x60 && op <= 0x67)
    {
        ++run.pc;
        target->kind = TARGET_LOCAL;
        target->index = (uint8_t)(op - 0x60);
        return;
    }
    if (op >= 0x68 && op <= 0x6E)
    {
        ++run.pc;
        target->kind = TARGET_ARGUMENT;
        target->index = (uint8_t)(op - 0x68);
        return;
    }
    if (op == 0x5B && run.pc + 1 < end && run.pc[1] == 0x31)
    {
        run.pc += 2;
        target->kind = TARGET_DEBUG;
        return;
    }
    if (name_start(op))
    {
        path_t path;
        if (!parse_path(&path, end))
            return;
        target->node = lookup(&path, run.scope, true);
        if (!target->node)
        {
            fail_path("a target name is not in the namespace", &path);
            return;
        }
        target->kind = TARGET_NODE;
        return;
    }
    if (op == 0x83) /* DerefOf: the object the reference points to */
    {
        ++run.pc;
        aml_object_t *reference = term(end);
        if (reference && reference->type == AML_REFERENCE)
        {
            target->kind = TARGET_REFERENCE;
            target->reference = reference;
            return;
        }
        aml_release(reference);
        fail("DerefOf of something that is not a reference");
        return;
    }
    aml_object_t *reference = term(end); /* Index, RefOf or a method that returns a reference */
    if (reference && reference->type == AML_REFERENCE)
    {
        target->kind = TARGET_REFERENCE;
        target->reference = reference;
        return;
    }
    aml_release(reference);
    fail("a target is not something a value can be stored in");
}

static void release_target(target_t *target)
{
    if (target->kind == TARGET_REFERENCE)
        aml_release(target->reference);
    target->kind = TARGET_NONE;
}

static void debug_value(aml_object_t *value)
{
    char text[96];
    char *end = text + sizeof(text), *at = put(text, end, "AML debug: ");
    if (value && value->type == AML_INTEGER)
        put_hex(put(at, end, "0x"), end, value->integer, 8);
    else if (value && value->type == AML_STRING)
        put(at, end, (const char *)value->buffer.bytes);
    else
        put(at, end, "(object)");
    aml_host_debug(text);
}

static bool store_reference(aml_object_t *reference, aml_object_t *value)
{
    if (reference->kind == REF_NODE)
        return store_node(reference->reference.node, value);
    aml_object_t *container = reference->reference.target;
    uint32_t index = reference->reference.index;
    if (reference->kind == REF_PACKAGE)
    {
        /* A reference into a package or buffer goes in as its value: kept as a reference, it
           could point back at this package, and the two would never be freed */
        aml_object_t *made;
        if (value && value->type == AML_REFERENCE && value->kind != REF_NODE)
        {
            aml_object_t *target = dereference(value);
            made = target ? copy(target, 0) : 0;
            aml_release(target);
        }
        else
            made = copy(value, 0);
        if (!made)
            return false;
        aml_release(container->package.items[index]);
        container->package.items[index] = made;
        return true;
    }
    uint64_t number;
    if (!as_integer(value, &number))
        return false;
    container->buffer.bytes[index] = (uint8_t)number;
    return true;
}

static bool store_node(aml_node_t *node, aml_object_t *value)
{
    if (value && value->type == AML_REFERENCE && node->type != AML_FIELD_UNIT && node->type != AML_BUFFER_FIELD)
    {
        aml_object_t *target = dereference(value);
        bool done = target && store_node(node, target);
        aml_release(target);
        return done;
    }
    aml_object_t *made = 0;
    switch (node->type)
    {
    case AML_FIELD_UNIT:
        return field_write(node, value);
    case AML_BUFFER_FIELD:
        return buffer_field_write(node->value, value);
    case AML_INTEGER:
    {
        uint64_t number;
        if (!as_integer(value, &number))
            return false;
        made = integer(number);
        break;
    }
    case AML_STRING:
        made = as_string(value);
        if (made && made == value)
        {
            aml_release(made);
            made = copy(value, 0);
        }
        break;
    case AML_BUFFER:
    {
        /* a buffer keeps its size and its place, so buffer fields over it see the new bytes */
        aml_object_t *source = field_source(value);
        if (!source)
            return false;
        aml_object_t *buffer = node->value;
        for (uint32_t i = 0; i < buffer->buffer.length; ++i)
            buffer->buffer.bytes[i] = i < source->buffer.length ? source->buffer.bytes[i] : 0;
        aml_release(source);
        return true;
    }
    case AML_PACKAGE:
    case AML_UNINITIALIZED:
        made = copy(value, 0);
        if (made)
            node->type = made->type;
        break;
    default:
        return fail_code("a value cannot be stored in object type", node->type);
    }
    if (!made)
        return false;
    aml_release(node->value);
    node->value = made;
    return true;
}

static bool store(target_t *target, aml_object_t *value)
{
    if (run.failed)
        return false;
    frame_t *frame = run.frame;
    switch (target->kind)
    {
    case TARGET_NONE:
        return true;
    case TARGET_DEBUG:
        debug_value(value);
        return true;
    case TARGET_LOCAL:
    case TARGET_ARGUMENT:
    {
        if (!frame)
            return fail("Local or Arg outside a method");
        aml_object_t **slot = target->kind == TARGET_LOCAL ? &frame->locals[target->index] : &frame->arguments[target->index];
        /* an Arg that holds a reference stores through it */
        if (target->kind == TARGET_ARGUMENT && *slot && (*slot)->type == AML_REFERENCE)
            return store_reference(*slot, value);
        aml_object_t *made = copy(value, 0);
        if (!made)
            return false;
        aml_release(*slot);
        *slot = made;
        return true;
    }
    case TARGET_NODE:
        return store_node(target->node, value);
    default:
        return store_reference(target->reference, value);
    }
}

/* The value a SuperName names, without calling a method */
static aml_object_t *read_target(target_t *target)
{
    aml_object_t *value = 0;
    switch (target->kind)
    {
    case TARGET_LOCAL:
    case TARGET_ARGUMENT:
    {
        if (!run.frame)
        {
            fail("Local or Arg outside a method");
            return 0;
        }
        value = target->kind == TARGET_LOCAL ? run.frame->locals[target->index] : run.frame->arguments[target->index];
        if (!value)
        {
            fail(target->kind == TARGET_LOCAL ? "a Local is used before it has a value" : "a method uses an Arg it was not given");
            return 0;
        }
        return value->type == AML_REFERENCE ? dereference(value) : keep(value);
    }
    case TARGET_NODE:
        return read_node(target->node);
    case TARGET_REFERENCE:
        return dereference(target->reference);
    default:
        fail("a name was expected");
        return 0;
    }
}

/* Terms */

static aml_object_t *operand(const uint8_t *end)
{
    aml_object_t *value = term(end);
    if (!value && !run.failed)
        fail("a value was expected");
    return value;
}

static bool evaluate_integer(const uint8_t *end, uint64_t *value)
{
    aml_object_t *made = operand(end);
    bool done = made && as_integer(made, value);
    aml_release(made);
    return done && !run.failed;
}

/* The value goes to the target too; returns it. */
static aml_object_t *result_to(aml_object_t *value, const uint8_t *end)
{
    target_t target;
    parse_target(&target, end);
    if (value && !run.failed)
        store(&target, value);
    release_target(&target);
    if (run.failed)
    {
        aml_release(value);
        return 0;
    }
    return value;
}

static void exec_list(const uint8_t *end);

static aml_object_t *call(aml_node_t *method, aml_object_t **arguments, unsigned count)
{
    if (method->method.native)
        return method->method.native(arguments, count);
    if (run.calls >= CALL_LIMIT)
    {
        fail("methods call each other too deeply");
        return 0;
    }
    frame_t *frame = allocate(sizeof(frame_t));
    if (!frame)
        return 0;
    for (unsigned i = 0; i < count && i < 7; ++i)
        frame->arguments[i] = keep(arguments[i]);
    frame->method = method;
    const uint8_t *pc = run.pc;
    aml_node_t *scope = run.scope;
    frame_t *caller = run.frame;
    run.frame = frame;
    run.scope = method;
    run.pc = method->method.code;
    run.flow = FLOW_NEXT;
    ++run.calls;
    exec_list(method->method.code + method->method.length);
    aml_object_t *result = 0;
    if (!run.failed)
        result = frame->returned ? keep(frame->returned) : integer(0);
    --run.calls;
    run.flow = FLOW_NEXT;
    run.pc = pc;
    run.scope = scope;
    run.frame = caller;
    for (unsigned i = 0; i < 7; ++i)
        aml_release(frame->arguments[i]);
    for (unsigned i = 0; i < 8; ++i)
        aml_release(frame->locals[i]);
    aml_release(frame->returned);
    while (frame->created_count) /* children were made after their parents */
        free_node(frame->created[--frame->created_count]);
    aml_host_free(frame);
    return result;
}

static aml_object_t *name_term(const uint8_t *end)
{
    path_t path;
    if (!parse_path(&path, end))
        return 0;
    aml_node_t *node = lookup(&path, run.scope, true);
    if (!node)
    {
        fail_path("a name is not in the namespace", &path);
        return 0;
    }
    if (node->type != AML_METHOD)
        return read_node(node);
    unsigned count = node->flags & 7u;
    aml_object_t *arguments[7] = {0};
    for (unsigned i = 0; i < count && !run.failed; ++i)
        arguments[i] = operand(end);
    aml_object_t *result = run.failed ? 0 : call(node, arguments, count);
    for (unsigned i = 0; i < count; ++i)
        aml_release(arguments[i]);
    return result;
}

/* Named objects */

static void load_list(const uint8_t *end);

static void body(aml_node_t *node, const uint8_t *end)
{
    aml_node_t *scope = run.scope;
    run.scope = node;
    if (run.frame)
        exec_list(end);
    else
        load_list(end); /* a table: an error skips one definition, not the rest of the device */
    run.scope = scope;
    if (run.flow != FLOW_RETURN)
        run.pc = end;
}

static void scoped(uint8_t type, const uint8_t *end, unsigned skip)
{
    const uint8_t *finish = package_end(end);
    path_t path;
    if (!parse_path(&path, finish))
        return;
    for (unsigned i = 0; i < skip; ++i)
        (void)byte(finish);
    if (run.failed)
        return;
    aml_node_t *node;
    if (type == AML_SCOPE)
    {
        node = lookup(&path, run.scope, false);
        if (!node && path.count == 1 && !path.root && !path.parents)
            node = lookup(&path, run.scope, true);
        if (!node)
        {
            fail_path("Scope of a name that does not exist", &path);
            return;
        }
    }
    else
        node = create(&path, type);
    if (!node)
    {
        run.pc = finish; /* made twice while loading: skipped */
        return;
    }
    body(node, finish);
}

static void name_op(const uint8_t *end)
{
    path_t path;
    if (!parse_path(&path, end))
        return;
    aml_object_t *value = operand(end);
    if (!value)
        return;
    aml_node_t *node = create(&path, value->type);
    if (node)
        node->value = value;
    else
        aml_release(value);
}

static void method_op(const uint8_t *end)
{
    const uint8_t *finish = package_end(end);
    path_t path;
    if (!parse_path(&path, finish))
        return;
    uint8_t flags = byte(finish);
    if (run.failed)
        return;
    aml_node_t *node = create(&path, AML_METHOD);
    if (node)
    {
        node->flags = flags;
        node->method.code = run.pc;
        node->method.length = (uint32_t)(finish - run.pc);
    }
    run.pc = finish;
}

static void region_op(const uint8_t *end)
{
    path_t path;
    if (!parse_path(&path, end))
        return;
    uint8_t space = byte(end);
    uint64_t offset = 0, length = 0;
    if (!evaluate_integer(end, &offset) || !evaluate_integer(end, &length))
        return;
    aml_node_t *node = create(&path, AML_REGION);
    if (node)
    {
        node->region.space = space;
        node->region.offset = offset;
        node->region.length = length;
    }
}

/* FieldList of Field, IndexField and BankField */
static void field_list(uint8_t kind, aml_node_t *region, aml_node_t *data, uint64_t bank_value, uint8_t flags,
                       const uint8_t *finish)
{
    uint32_t offset = 0;
    while (run.pc < finish && !run.failed)
    {
        uint8_t lead = *run.pc;
        if (lead == 0x00) /* ReservedField */
        {
            ++run.pc;
            offset += length_value(finish);
        }
        else if (lead == 0x01) /* AccessField */
        {
            ++run.pc;
            flags = (uint8_t)((flags & 0xF0u) | (byte(finish) & 0x0Fu));
            (void)byte(finish);
        }
        else if (lead == 0x02) /* ConnectField: GPIO and serial buses, which SYtem does not reach */
        {
            ++run.pc;
            if (run.pc < finish && *run.pc == 0x11)
            {
                ++run.pc;
                run.pc = package_end(finish);
            }
            else
            {
                path_t ignored;
                parse_path(&ignored, finish);
            }
        }
        else if (lead == 0x03) /* ExtendedAccessField */
        {
            ++run.pc;
            flags = (uint8_t)((flags & 0xF0u) | (byte(finish) & 0x0Fu));
            (void)byte(finish);
            (void)byte(finish);
        }
        else
        {
            if (finish - run.pc < 5)
            {
                fail("a field name goes past the end of its list");
                return;
            }
            uint32_t name = 0;
            for (unsigned i = 0; i < 4; ++i)
            {
                if (!(i ? name_char(run.pc[i]) : lead_char(run.pc[i])))
                {
                    fail_code("a field list has a byte AML does not allow:", run.pc[i]);
                    return;
                }
                name |= (uint32_t)run.pc[i] << (8 * i);
            }
            run.pc += 4;
            uint32_t bits = length_value(finish);
            aml_node_t *node = run.failed ? 0 : create_in(run.scope, name, AML_FIELD_UNIT);
            if (node)
            {
                node->kind = kind;
                node->flags = flags;
                node->field.region = region;
                node->field.data = data;
                node->field.bank_value = bank_value;
                node->field.bit_offset = offset;
                node->field.bit_length = bits;
            }
            offset += bits;
        }
    }
}

static aml_node_t *existing(const uint8_t *end, uint8_t wanted)
{
    path_t path;
    if (!parse_path(&path, end))
        return 0;
    aml_node_t *node = lookup(&path, run.scope, true);
    if (!node)
        fail_path("a field names something that does not exist", &path);
    else if (wanted != AML_UNINITIALIZED && node->type != wanted)
    {
        fail_path("a field names an object of the wrong type", &path);
        node = 0;
    }
    return node;
}

static void field_op(uint8_t kind, const uint8_t *end)
{
    const uint8_t *finish = package_end(end);
    aml_node_t *region = 0, *data = 0;
    uint64_t bank_value = 0;
    if (kind == FIELD_PLAIN)
        region = existing(finish, AML_REGION);
    else if (kind == FIELD_INDEX)
    {
        region = existing(finish, AML_FIELD_UNIT); /* the index register */
        data = region ? existing(finish, AML_FIELD_UNIT) : 0;
    }
    else
    {
        region = existing(finish, AML_REGION);
        data = region ? existing(finish, AML_FIELD_UNIT) : 0; /* the bank register */
        if (data)
            (void)evaluate_integer(finish, &bank_value);
    }
    uint8_t flags = byte(finish);
    if (!run.failed)
        field_list(kind, region, data, bank_value, flags, finish);
    if (!run.failed)
        run.pc = finish;
}

static void create_field(uint32_t bits, const uint8_t *end)
{
    aml_object_t *source = operand(end);
    uint64_t index = 0, count = bits;
    bool fine = source && evaluate_integer(end, &index);
    if (fine && !bits)
        fine = evaluate_integer(end, &count);
    path_t path;
    fine = fine && parse_path(&path, end);
    if (fine && source->type != AML_BUFFER)
        fine = fail("a field is made over something that is not a buffer");
    if (fine)
    {
        uint64_t offset = bits == 1 || !bits ? index : index * 8u;
        if (offset + count > (uint64_t)source->buffer.length * 8u || !count)
            fine = fail("a buffer field reaches past its buffer");
        aml_object_t *field = fine ? object(AML_BUFFER_FIELD) : 0;
        aml_node_t *node = field ? create(&path, AML_BUFFER_FIELD) : 0;
        if (node)
        {
            field->field.buffer = keep(source);
            field->field.bit_offset = (uint32_t)offset;
            field->field.bit_length = (uint32_t)count;
            node->value = field;
        }
        else
            aml_release(field);
    }
    aml_release(source);
}

/* Data */

static aml_object_t *buffer_term(const uint8_t *end)
{
    const uint8_t *finish = package_end(end);
    uint64_t size = 0;
    if (!evaluate_integer(finish, &size))
        return 0;
    uint32_t given = (uint32_t)(finish - run.pc);
    if (size >= AML_ALLOCATION_LIMIT || given >= AML_ALLOCATION_LIMIT)
    {
        fail("a buffer is longer than SYtem keeps");
        return 0;
    }
    aml_object_t *made = bytes_object(AML_BUFFER, 0, (uint32_t)size > given ? (uint32_t)size : given);
    if (made)
        copy_bytes(made->buffer.bytes, run.pc, given);
    run.pc = finish;
    return made;
}

static aml_object_t *package_term(const uint8_t *end, bool variable)
{
    const uint8_t *finish = package_end(end);
    uint64_t count = 0;
    if (variable)
    {
        if (!evaluate_integer(finish, &count))
            return 0;
    }
    else
        count = byte(finish);
    if (run.failed)
        return 0;
    if (count > ITEM_LIMIT)
    {
        fail("a package has more elements than SYtem keeps");
        return 0;
    }
    aml_object_t *made = package_object((uint32_t)count);
    for (uint32_t i = 0; made && run.pc < finish && !run.failed; ++i)
    {
        aml_object_t *item;
        if (name_start(*run.pc))
        {
            /* a name in a package is a reference to it, resolved when it is used */
            path_t path;
            const uint8_t *start = run.pc;
            if (!parse_path(&path, finish))
                break;
            aml_node_t *node = lookup(&path, run.scope, true);
            item = node && !node->temporary ? reference_to(node)
                                            : bytes_object(AML_STRING, start, (uint32_t)(run.pc - start));
        }
        else
            item = operand(finish);
        if (i < made->package.count)
            made->package.items[i] = item;
        else
            aml_release(item); /* more initial values than elements */
    }
    if (run.failed)
    {
        aml_release(made);
        return 0;
    }
    run.pc = finish;
    return made;
}

/* Operators */

static aml_object_t *arithmetic(uint8_t op, const uint8_t *end)
{
    uint64_t a = 0, b = 0, value = 0;
    if (!evaluate_integer(end, &a) || !evaluate_integer(end, &b))
        return 0;
    switch (op)
    {
    case 0x72:
        value = a + b;
        break;
    case 0x74:
        value = a - b;
        break;
    case 0x77:
        value = a * b;
        break;
    case 0x79:
        value = b >= 64 ? 0 : a << b;
        break;
    case 0x7A:
        value = b >= 64 ? 0 : a >> b;
        break;
    case 0x7B:
        value = a & b;
        break;
    case 0x7C:
        value = ~(a & b);
        break;
    case 0x7D:
        value = a | b;
        break;
    case 0x7E:
        value = ~(a | b);
        break;
    case 0x7F:
        value = a ^ b;
        break;
    case 0x85:
        if (!b)
        {
            fail("Mod by zero");
            return 0;
        }
        value = a % b;
        break;
    }
    return result_to(integer(value), end);
}

static int compare_bytes(aml_object_t *a, aml_object_t *b)
{
    uint32_t length = a->buffer.length < b->buffer.length ? a->buffer.length : b->buffer.length;
    for (uint32_t i = 0; i < length; ++i)
        if (a->buffer.bytes[i] != b->buffer.bytes[i])
            return a->buffer.bytes[i] < b->buffer.bytes[i] ? -1 : 1;
    return a->buffer.length == b->buffer.length ? 0 : a->buffer.length < b->buffer.length ? -1 : 1;
}

static aml_object_t *logical(uint8_t op, const uint8_t *end)
{
    aml_object_t *a = operand(end);
    aml_object_t *b = a ? operand(end) : 0;
    if (!b)
    {
        aml_release(a);
        return 0;
    }
    if (a->type == AML_REFERENCE)
    {
        aml_object_t *target = dereference(a);
        aml_release(a);
        a = target;
    }
    bool truth = false;
    if (a && (op == 0x90 || op == 0x91 || a->type == AML_INTEGER))
    {
        uint64_t x = 0, y = 0;
        if (as_integer(a, &x) && as_integer(b, &y))
            truth = op == 0x90 ? x && y : op == 0x91 ? x || y : op == 0x93 ? x == y : op == 0x94 ? x > y : x < y;
    }
    else if (a && (a->type == AML_STRING || a->type == AML_BUFFER))
    {
        aml_object_t *other = a->type == AML_STRING ? as_string(b) : as_buffer(b);
        if (other)
        {
            int order = compare_bytes(a, other);
            truth = op == 0x93 ? order == 0 : op == 0x94 ? order > 0 : order < 0;
        }
        aml_release(other);
    }
    else if (a)
        fail_code("a comparison of object type", a->type);
    aml_release(a);
    aml_release(b);
    return run.failed ? 0 : integer(truth ? ones : 0);
}

static aml_object_t *concatenate(const uint8_t *end)
{
    aml_object_t *a = operand(end);
    aml_object_t *b = a ? operand(end) : 0;
    aml_object_t *made = 0;
    if (b && a->type == AML_INTEGER)
    {
        uint64_t second = 0;
        if (as_integer(b, &second))
        {
            uint32_t width = integer_bytes();
            made = bytes_object(AML_BUFFER, 0, 2u * width);
            for (uint32_t i = 0; made && i < width; ++i)
            {
                made->buffer.bytes[i] = (uint8_t)(a->integer >> (8 * i));
                made->buffer.bytes[width + i] = (uint8_t)(second >> (8 * i));
            }
        }
    }
    else if (b && (a->type == AML_STRING || a->type == AML_BUFFER))
    {
        aml_object_t *other = a->type == AML_STRING ? as_string(b) : as_buffer(b);
        if (other)
        {
            uint32_t second = other->buffer.length;
            if (a->type == AML_BUFFER && b->type == AML_STRING && second)
                --second; /* the string's zero does not go in the middle of a buffer */
            made = bytes_object(a->type, 0, a->buffer.length + second);
            if (made)
            {
                copy_bytes(made->buffer.bytes, a->buffer.bytes, a->buffer.length);
                copy_bytes(made->buffer.bytes + a->buffer.length, other->buffer.bytes, second);
            }
        }
        aml_release(other);
    }
    else if (b)
        fail_code("Concatenate of object type", a->type);
    aml_release(a);
    aml_release(b);
    return run.failed ? 0 : result_to(made, end);
}

/* ConcatenateResTemplate: two resource templates without the first one's end tag */
static aml_object_t *concatenate_resources(const uint8_t *end)
{
    aml_object_t *a = operand(end);
    aml_object_t *b = a ? operand(end) : 0;
    aml_object_t *made = 0;
    if (b && a->type == AML_BUFFER && b->type == AML_BUFFER)
    {
        uint32_t first = a->buffer.length >= 2 ? a->buffer.length - 2u : a->buffer.length;
        made = bytes_object(AML_BUFFER, 0, first + b->buffer.length);
        if (made)
        {
            copy_bytes(made->buffer.bytes, a->buffer.bytes, first);
            copy_bytes(made->buffer.bytes + first, b->buffer.bytes, b->buffer.length);
        }
    }
    else if (b)
        fail("ConcatenateResTemplate of something that is not a buffer");
    aml_release(a);
    aml_release(b);
    return run.failed ? 0 : result_to(made, end);
}

static aml_object_t *divide(const uint8_t *end)
{
    uint64_t a = 0, b = 0;
    if (!evaluate_integer(end, &a) || !evaluate_integer(end, &b))
        return 0;
    if (!b)
    {
        fail("Divide by zero");
        return 0;
    }
    aml_object_t *remainder = integer(a % b);
    remainder = result_to(remainder, end);
    aml_release(remainder);
    return run.failed ? 0 : result_to(integer(a / b), end);
}

static aml_object_t *increment(int step, const uint8_t *end)
{
    target_t target;
    parse_target(&target, end);
    aml_object_t *value = run.failed ? 0 : read_target(&target);
    uint64_t number = 0;
    aml_object_t *made = 0;
    if (value && as_integer(value, &number))
    {
        made = integer(number + (uint64_t)(int64_t)step);
        if (made && !store(&target, made))
        {
            aml_release(made);
            made = 0;
        }
    }
    aml_release(value);
    release_target(&target);
    return made;
}

static aml_object_t *size_of(const uint8_t *end)
{
    target_t target;
    parse_target(&target, end);
    aml_object_t *value = run.failed ? 0 : read_target(&target);
    release_target(&target);
    if (!value)
        return 0;
    uint64_t size = 0;
    if (value->type == AML_STRING || value->type == AML_BUFFER)
        size = value->buffer.length;
    else if (value->type == AML_PACKAGE)
        size = value->package.count;
    else
        fail("SizeOf of something without a size");
    aml_release(value);
    return run.failed ? 0 : integer(size);
}

static aml_object_t *object_type(const uint8_t *end)
{
    target_t target;
    parse_target(&target, end);
    uint8_t type = 0;
    if (target.kind == TARGET_NODE)
        type = target.node->type == AML_SCOPE ? AML_DEVICE : target.node->type;
    else if (target.kind == TARGET_DEBUG)
        type = AML_DEBUG_OBJECT;
    else if (!run.failed)
    {
        aml_object_t *value = read_target(&target);
        type = value ? value->type : 0;
        aml_release(value);
    }
    release_target(&target);
    return run.failed ? 0 : integer(type == AML_SCOPE ? AML_DEVICE : type);
}

static aml_object_t *reference_of(const uint8_t *end)
{
    target_t target;
    parse_target(&target, end);
    aml_object_t *made = 0;
    if (target.kind == TARGET_NODE)
        made = reference_to(target.node);
    else if (target.kind == TARGET_REFERENCE)
        made = keep(target.reference);
    else if (target.kind == TARGET_ARGUMENT && run.frame && run.frame->arguments[target.index] &&
             run.frame->arguments[target.index]->type == AML_REFERENCE)
        made = keep(run.frame->arguments[target.index]);
    else if (!run.failed)
        fail("RefOf of a Local or Arg is not supported");
    release_target(&target);
    return made;
}

static aml_object_t *condition_reference(const uint8_t *end)
{
    aml_node_t *node = 0;
    if (run.pc < end && name_start(*run.pc))
    {
        path_t path;
        if (!parse_path(&path, end))
            return 0;
        node = lookup(&path, run.scope, true);
    }
    else
    {
        target_t target;
        parse_target(&target, end);
        if (target.kind == TARGET_NODE)
            node = target.node;
        else if (target.kind != TARGET_NONE)
            fail("CondRefOf of something that is not a name");
        release_target(&target);
    }
    aml_object_t *reference = node && !run.failed ? reference_to(node) : 0;
    target_t target;
    parse_target(&target, end);
    if (reference)
        store(&target, reference);
    release_target(&target);
    aml_release(reference);
    return run.failed ? 0 : integer(node ? ones : 0);
}

static aml_object_t *dereference_term(const uint8_t *end)
{
    aml_object_t *value = operand(end);
    if (!value)
        return 0;
    aml_object_t *made = 0;
    if (value->type == AML_REFERENCE)
        made = dereference(value);
    else if (value->type == AML_STRING)
    {
        /* a path in a string */
        char text[96];
        uint32_t length = value->buffer.length < sizeof(text) - 1 ? value->buffer.length : sizeof(text) - 1;
        copy_bytes((uint8_t *)text, value->buffer.bytes, length);
        text[length] = '\0';
        aml_node_t *node = aml_find(run.scope, text);
        if (node)
            made = read_node(node);
        else
            fail("DerefOf of a path that is not in the namespace");
    }
    else
        fail("DerefOf of something that is not a reference");
    aml_release(value);
    return made;
}

static aml_object_t *index_term(const uint8_t *end)
{
    aml_object_t *source = operand(end);
    if (source && source->type == AML_REFERENCE)
    {
        aml_object_t *target = dereference(source);
        aml_release(source);
        source = target;
    }
    uint64_t index = 0;
    if (!source || !evaluate_integer(end, &index))
    {
        aml_release(source);
        return 0;
    }
    uint64_t size = source->type == AML_PACKAGE ? source->package.count
                    : source->type == AML_BUFFER || source->type == AML_STRING ? source->buffer.length
                                                                               : 0;
    if (source->type != AML_PACKAGE && source->type != AML_BUFFER && source->type != AML_STRING)
        fail("Index of something that is not a package, buffer or string");
    else if (index >= size)
        fail("Index past the end");
    aml_object_t *made = run.failed ? 0 : object(AML_REFERENCE);
    if (made)
    {
        made->kind = source->type == AML_PACKAGE ? REF_PACKAGE : REF_BUFFER;
        made->reference.target = keep(source);
        made->reference.index = (uint32_t)index;
    }
    aml_release(source);
    return run.failed ? 0 : result_to(made, end);
}

static bool matches(unsigned op, uint64_t item, uint64_t value)
{
    switch (op)
    {
    case 0:
        return true;
    case 1:
        return item == value;
    case 2:
        return item <= value;
    case 3:
        return item < value;
    case 4:
        return item >= value;
    case 5:
        return item > value;
    default:
        return false;
    }
}

static aml_object_t *match(const uint8_t *end)
{
    aml_object_t *package = operand(end);
    uint8_t op1 = byte(end);
    uint64_t value1 = 0, value2 = 0, start = 0;
    bool fine = package && evaluate_integer(end, &value1);
    uint8_t op2 = byte(end);
    fine = fine && evaluate_integer(end, &value2) && evaluate_integer(end, &start);
    if (fine && package->type != AML_PACKAGE)
        fine = fail("Match in something that is not a package");
    uint64_t found = ones;
    for (uint64_t i = start; fine && i < package->package.count; ++i)
    {
        aml_object_t *item = package->package.items[i];
        if (item && item->type == AML_INTEGER && matches(op1, item->integer, value1) && matches(op2, item->integer, value2))
        {
            found = i;
            break;
        }
    }
    aml_release(package);
    return fine ? integer(found) : 0;
}

static aml_object_t *conversion(uint8_t op, const uint8_t *end)
{
    aml_object_t *value = operand(end);
    if (!value)
        return 0;
    aml_object_t *made = 0;
    switch (op)
    {
    case 0x96: /* ToBuffer */
        made = as_buffer(value);
        if (made == value)
        {
            aml_release(made);
            made = copy(value, 0);
        }
        break;
    case 0x99: /* ToInteger: a string may be decimal or 0x hexadecimal */
        if (value->type == AML_STRING)
        {
            const uint8_t *text = value->buffer.bytes;
            uint32_t length = value->buffer.length, i = 0;
            uint64_t number = 0;
            if (length >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
                for (i = 2; i < length && hex_digit(text[i]) >= 0; ++i)
                    number = number << 4 | (uint64_t)hex_digit(text[i]);
            else
                for (; i < length && text[i] >= '0' && text[i] <= '9'; ++i)
                    number = number * 10u + (uint64_t)(text[i] - '0');
            made = integer(number);
        }
        else
        {
            uint64_t number = 0;
            if (as_integer(value, &number))
                made = integer(number);
        }
        break;
    case 0x97: /* ToDecimalString */
    case 0x98: /* ToHexString */
        if (value->type == AML_INTEGER)
            made = op == 0x97 ? integer_text(value->integer, true) : integer_text(value->integer, false);
        else if (value->type == AML_STRING)
            made = copy(value, 0);
        else if (value->type == AML_BUFFER)
        {
            /* "1,2,3" or "0x01,0x02,0x03" */
            made = bytes_object(AML_STRING, 0, value->buffer.length * 5u);
            char *at = made ? (char *)made->buffer.bytes : 0;
            char *limit = at ? at + made->buffer.length + 1u : 0;
            for (uint32_t i = 0; made && i < value->buffer.length; ++i)
            {
                uint8_t number = value->buffer.bytes[i];
                if (i)
                    at = put(at, limit, ",");
                if (op == 0x98)
                    at = put_hex(put(at, limit, "0x"), limit, number, 2);
                else
                {
                    char digits[4] = {(char)('0' + number / 100u), (char)('0' + number / 10u % 10u), (char)('0' + number % 10u), 0};
                    at = put(at, limit, digits + (number >= 100 ? 0 : number >= 10 ? 1 : 2));
                }
            }
            if (made)
                made->buffer.length = (uint32_t)(at - (char *)made->buffer.bytes);
        }
        else
            fail("a conversion of an object that is not data");
        break;
    case 0x80: /* Not */
    case 0x81: /* FindSetLeftBit */
    case 0x82: /* FindSetRightBit */
    case 0x28: /* FromBCD */
    case 0x29: /* ToBCD */
    {
        uint64_t number = 0, result = 0;
        if (!as_integer(value, &number))
            break;
        if (op == 0x80)
            result = ~number;
        else if (op == 0x81)
            for (unsigned i = 64; i > 0 && !result; --i)
                result = number >> (i - 1) & 1u ? i : 0;
        else if (op == 0x82)
            for (unsigned i = 1; i <= 64 && !result; ++i)
                result = number >> (i - 1) & 1u ? i : 0;
        else if (op == 0x28)
            for (uint64_t scale = 1; number; number >>= 4, scale *= 10u)
                result += (number & 15u) * scale;
        else
            for (unsigned shift = 0; number && shift < 64; number /= 10u, shift += 4)
                result |= (number % 10u) << shift;
        made = integer(result);
        break;
    }
    }
    aml_release(value);
    return run.failed ? 0 : result_to(made, end);
}

static aml_object_t *to_string(const uint8_t *end)
{
    aml_object_t *value = operand(end);
    uint64_t limit = 0;
    if (!value || !evaluate_integer(end, &limit))
    {
        aml_release(value);
        return 0;
    }
    aml_object_t *made = 0;
    if (value->type == AML_BUFFER)
    {
        uint32_t length = 0;
        while (length < value->buffer.length && value->buffer.bytes[length] && length < limit)
            ++length;
        made = bytes_object(AML_STRING, value->buffer.bytes, length);
    }
    else
        fail("ToString of something that is not a buffer");
    aml_release(value);
    return run.failed ? 0 : result_to(made, end);
}

static aml_object_t *mid(const uint8_t *end)
{
    aml_object_t *value = operand(end);
    uint64_t index = 0, length = 0;
    if (!value || !evaluate_integer(end, &index) || !evaluate_integer(end, &length))
    {
        aml_release(value);
        return 0;
    }
    aml_object_t *made = 0;
    if (value->type == AML_STRING || value->type == AML_BUFFER)
    {
        uint32_t size = value->buffer.length;
        uint32_t from = index < size ? (uint32_t)index : size;
        uint32_t count = length < size - from ? (uint32_t)length : size - from;
        made = bytes_object(value->type, value->buffer.bytes + from, count);
    }
    else
        fail("Mid of something that is not a string or buffer");
    aml_release(value);
    return run.failed ? 0 : result_to(made, end);
}

static aml_object_t *copy_object(const uint8_t *end)
{
    aml_object_t *value = operand(end);
    if (!value)
        return 0;
    target_t target;
    parse_target(&target, end);
    if (target.kind == TARGET_NODE && !run.failed)
    {
        aml_node_t *node = target.node;
        if (node->type == AML_METHOD || node->type == AML_DEVICE || node->type == AML_SCOPE ||
            node->type == AML_REGION || node->type == AML_FIELD_UNIT)
            fail("CopyObject over a method, device, region or field");
        else
        {
            aml_object_t *made = copy(value, 0);
            if (made)
            {
                aml_release(node->value);
                node->value = made;
                node->type = made->type;
            }
        }
    }
    else if (!run.failed)
        store(&target, value);
    release_target(&target);
    if (run.failed)
    {
        aml_release(value);
        return 0;
    }
    return value;
}

static bool out_of_time(void)
{
    return aml_host_milliseconds() - run.started > AML_TIME_LIMIT_MS;
}

static void wait_for(uint64_t milliseconds)
{
    uint32_t used = aml_host_milliseconds() - run.started;
    uint32_t left = used < AML_TIME_LIMIT_MS ? AML_TIME_LIMIT_MS - used : 0;
    aml_host_sleep(milliseconds < left ? (uint32_t)milliseconds : left);
}

static aml_node_t *event_target(const uint8_t *end, uint8_t type)
{
    target_t target;
    parse_target(&target, end);
    aml_node_t *node = target.kind == TARGET_NODE ? target.node : 0;
    if (!run.failed && (!node || node->type != type))
        fail(type == AML_EVENT ? "Signal, Wait or Reset of something that is not an event"
                               : "Acquire or Release of something that is not a mutex");
    release_target(&target);
    return run.failed ? 0 : node;
}

static aml_object_t *extended(const uint8_t *end)
{
    uint8_t op = byte(end);
    if (run.failed)
        return 0;
    switch (op)
    {
    case 0x01: /* Mutex */
    case 0x02: /* Event */
    {
        path_t path;
        if (!parse_path(&path, end))
            return 0;
        if (op == 0x01)
            (void)byte(end);
        aml_node_t *node = run.failed ? 0 : create(&path, op == 0x01 ? AML_MUTEX : AML_EVENT);
        if (node)
            node->value = integer(0);
        return 0;
    }
    case 0x12:
        return condition_reference(end);
    case 0x13:
        create_field(0, end);
        return 0;
    case 0x1F:
    case 0x20:
    case 0x2A:
        fail_code("SYtem does not load tables from AML; opcode 0x5B", op);
        return 0;
    case 0x21: /* Stall */
    {
        uint64_t microseconds = 0;
        if (evaluate_integer(end, &microseconds))
            aml_host_stall(microseconds < 1000u ? (uint32_t)microseconds : 1000u);
        return 0;
    }
    case 0x22: /* Sleep */
    {
        uint64_t milliseconds = 0;
        if (evaluate_integer(end, &milliseconds))
            wait_for(milliseconds);
        return 0;
    }
    case 0x23: /* Acquire: one method runs at a time, so the mutex is free */
        if (event_target(end, AML_MUTEX))
            (void)little(end, 2);
        return run.failed ? 0 : integer(0);
    case 0x27: /* Release */
        (void)event_target(end, AML_MUTEX);
        return 0;
    case 0x24: /* Signal */
    case 0x26: /* Reset */
    {
        aml_node_t *node = event_target(end, AML_EVENT);
        if (node && node->value)
            node->value->integer = op == 0x24 ? node->value->integer + 1u : 0;
        return 0;
    }
    case 0x25: /* Wait */
    {
        aml_node_t *node = event_target(end, AML_EVENT);
        uint64_t timeout = 0;
        if (!node || !evaluate_integer(end, &timeout))
            return 0;
        if (node->value && node->value->integer)
        {
            --node->value->integer;
            return integer(0);
        }
        wait_for(timeout > 0xFFFFu ? 0xFFFFu : timeout);
        return integer(ones);
    }
    case 0x28:
    case 0x29:
        return conversion(op, end);
    case 0x30: /* Revision */
        return integer(0x20240101u);
    case 0x31:
        fail("Debug used as a value");
        return 0;
    case 0x32: /* Fatal */
    {
        (void)byte(end);
        uint64_t code = little(end, 4), argument = 0;
        (void)evaluate_integer(end, &argument);
        char text[64];
        char *limit = text + sizeof(text);
        put_hex(put(text, limit, "Fatal from AML, code 0x"), limit, code, 8);
        aml_host_debug(text);
        fail(text);
        return 0;
    }
    case 0x33: /* Timer: 100 ns units */
        return integer((uint64_t)aml_host_milliseconds() * 10000u);
    case 0x80:
        region_op(end);
        return 0;
    case 0x81:
        field_op(FIELD_PLAIN, end);
        return 0;
    case 0x86:
        field_op(FIELD_INDEX, end);
        return 0;
    case 0x87:
        field_op(FIELD_BANK, end);
        return 0;
    case 0x82:
        scoped(AML_DEVICE, end, 0);
        return 0;
    case 0x83: /* Processor: ProcID, PblkAddr, PblkLen */
        scoped(AML_PROCESSOR, end, 6);
        return 0;
    case 0x84: /* PowerResource: SystemLevel, ResourceOrder */
        scoped(AML_POWER_RESOURCE, end, 3);
        return 0;
    case 0x85:
        scoped(AML_THERMAL_ZONE, end, 0);
        return 0;
    case 0x88: /* DataTableRegion: a region SYtem does not reach */
    {
        path_t path;
        if (!parse_path(&path, end))
            return 0;
        for (unsigned i = 0; i < 3 && !run.failed; ++i)
            aml_release(operand(end));
        aml_node_t *node = run.failed ? 0 : create(&path, AML_REGION);
        if (node)
            node->region.space = 0x80;
        return 0;
    }
    default:
        fail_code("SYtem does not know the AML opcode 0x5B", op);
        return 0;
    }
}

static void if_op(const uint8_t *end)
{
    const uint8_t *finish = package_end(end);
    uint64_t condition = 0;
    if (!evaluate_integer(finish, &condition))
        return;
    if (condition)
    {
        exec_list(finish);
        if (run.flow != FLOW_NEXT || run.failed)
            return;
        run.pc = finish;
        if (run.pc < end && *run.pc == 0xA1)
        {
            ++run.pc;
            run.pc = package_end(end);
        }
        return;
    }
    run.pc = finish;
    if (run.pc < end && *run.pc == 0xA1)
    {
        ++run.pc;
        const uint8_t *other = package_end(end);
        exec_list(other);
        if (run.flow == FLOW_NEXT && !run.failed)
            run.pc = other;
    }
}

static void while_op(const uint8_t *end)
{
    const uint8_t *finish = package_end(end);
    const uint8_t *predicate = run.pc;
    for (;;)
    {
        run.pc = predicate;
        uint64_t condition = 0;
        if (!evaluate_integer(finish, &condition) || !condition)
            break;
        exec_list(finish);
        if (run.failed)
            return;
        if (run.flow == FLOW_BREAK)
        {
            run.flow = FLOW_NEXT;
            break;
        }
        if (run.flow == FLOW_CONTINUE)
            run.flow = FLOW_NEXT;
        if (run.flow == FLOW_RETURN)
            return;
        if (out_of_time())
        {
            fail("a While loop runs longer than SYtem waits");
            return;
        }
    }
    if (!run.failed)
        run.pc = finish;
}

static aml_object_t *term_body(const uint8_t *end)
{
    uint8_t op = byte(end);
    if (run.failed)
        return 0;
    switch (op)
    {
    case 0x00:
        return integer(0);
    case 0x01:
        return integer(1);
    case 0xFF:
        return integer(ones);
    case 0x0A:
        return integer(little(end, 1));
    case 0x0B:
        return integer(little(end, 2));
    case 0x0C:
        return integer(little(end, 4));
    case 0x0E:
        return integer(little(end, 8));
    case 0x0D:
    {
        const uint8_t *start = run.pc;
        while (run.pc < end && *run.pc)
            ++run.pc;
        if (run.pc >= end)
        {
            fail("a string has no end");
            return 0;
        }
        aml_object_t *made = bytes_object(AML_STRING, start, (uint32_t)(run.pc - start));
        ++run.pc;
        return made;
    }
    case 0x11:
        return buffer_term(end);
    case 0x12:
        return package_term(end, false);
    case 0x13:
        return package_term(end, true);
    case 0x06: /* Alias */
    {
        path_t source, alias;
        if (!parse_path(&source, end) || !parse_path(&alias, end))
            return 0;
        aml_node_t *target = lookup(&source, run.scope, true);
        if (!target)
        {
            fail_path("an Alias of a name that does not exist", &source);
            return 0;
        }
        aml_node_t *node = create(&alias, NODE_ALIAS);
        if (node)
            node->alias = target;
        return 0;
    }
    case 0x08:
        name_op(end);
        return 0;
    case 0x10:
        scoped(AML_SCOPE, end, 0);
        return 0;
    case 0x14:
        method_op(end);
        return 0;
    case 0x15: /* External: only a declaration */
    {
        path_t path;
        if (parse_path(&path, end))
        {
            (void)byte(end);
            (void)byte(end);
        }
        return 0;
    }
    case 0x5B:
        return extended(end);
    case 0x70: /* Store */
    {
        aml_object_t *value = operand(end);
        return value ? result_to(value, end) : 0;
    }
    case 0x71:
        return reference_of(end);
    case 0x72:
    case 0x74:
    case 0x77:
    case 0x79:
    case 0x7A:
    case 0x7B:
    case 0x7C:
    case 0x7D:
    case 0x7E:
    case 0x7F:
    case 0x85:
        return arithmetic(op, end);
    case 0x73:
        return concatenate(end);
    case 0x75:
        return increment(1, end);
    case 0x76:
        return increment(-1, end);
    case 0x78:
        return divide(end);
    case 0x80:
    case 0x81:
    case 0x82:
    case 0x96:
    case 0x97:
    case 0x98:
    case 0x99:
        return conversion(op, end);
    case 0x83:
        return dereference_term(end);
    case 0x84:
        return concatenate_resources(end);
    case 0x86: /* Notify */
    {
        target_t target;
        parse_target(&target, end);
        uint64_t value = 0;
        if (!run.failed && evaluate_integer(end, &value))
            ++notifications;
        release_target(&target);
        return 0;
    }
    case 0x87:
        return size_of(end);
    case 0x88:
        return index_term(end);
    case 0x89:
        return match(end);
    case 0x8A:
        create_field(32, end);
        return 0;
    case 0x8B:
        create_field(16, end);
        return 0;
    case 0x8C:
        create_field(8, end);
        return 0;
    case 0x8D:
        create_field(1, end);
        return 0;
    case 0x8F:
        create_field(64, end);
        return 0;
    case 0x8E:
        return object_type(end);
    case 0x90:
    case 0x91:
    case 0x93:
    case 0x94:
    case 0x95:
        return logical(op, end);
    case 0x92: /* LNot, also LNotEqual and friends (0x92 0x93 ...) */
    {
        uint64_t value = 0;
        return evaluate_integer(end, &value) ? integer(value ? 0 : ones) : 0;
    }
    case 0x9C:
        return to_string(end);
    case 0x9D:
        return copy_object(end);
    case 0x9E:
        return mid(end);
    case 0x9F:
        run.flow = FLOW_CONTINUE;
        return 0;
    case 0xA0:
        if_op(end);
        return 0;
    case 0xA1: /* an Else without If */
        run.pc = package_end(end);
        return 0;
    case 0xA2:
        while_op(end);
        return 0;
    case 0xA3:
    case 0xCC:
        return 0;
    case 0xA4: /* Return */
    {
        aml_object_t *value = operand(end);
        if (!value)
            return 0;
        if (run.frame)
        {
            aml_release(run.frame->returned);
            run.frame->returned = value;
            run.flow = FLOW_RETURN;
        }
        else
            aml_release(value);
        return 0;
    }
    case 0xA5:
        run.flow = FLOW_BREAK;
        return 0;
    default:
        if (op >= 0x60 && op <= 0x6E)
        {
            if (!run.frame)
            {
                fail("Local or Arg outside a method");
                return 0;
            }
            aml_object_t *value = op <= 0x67 ? run.frame->locals[op - 0x60] : run.frame->arguments[op - 0x68];
            if (!value)
                fail(op <= 0x67 ? "a Local is used before it has a value" : "a method uses an Arg it was not given");
            return keep(value);
        }
        if (name_start(op))
        {
            --run.pc;
            return name_term(end);
        }
        fail_code("SYtem does not know the AML opcode", op);
        return 0;
    }
}

static aml_object_t *term(const uint8_t *end)
{
    if (run.failed)
        return 0;
    if (++run.operations > OPERATION_LIMIT || ((run.operations & 255u) == 0 && out_of_time()))
    {
        fail("AML runs longer than SYtem waits");
        return 0;
    }
    if (run.nest >= NEST_LIMIT)
    {
        fail("AML terms are nested more deeply than SYtem follows");
        return 0;
    }
    ++run.nest;
    aml_object_t *result = term_body(end);
    --run.nest;
    if (run.failed)
    {
        aml_release(result);
        return 0;
    }
    return result;
}

static void exec_list(const uint8_t *end)
{
    while (run.pc < end && !run.failed && run.flow == FLOW_NEXT)
        aml_release(term(end));
}

/* Loading tables */

static uint32_t load_errors;

/* Terms with a package can be skipped after an error; the others end the list. */
static const uint8_t *term_end(const uint8_t *end)
{
    const uint8_t *at = run.pc, *saved = run.pc;
    uint8_t op = *at;
    bool packaged = op == 0x10 || op == 0x14 || op == 0xA0 || op == 0xA2;
    if (op == 0x5B && at + 1 < end)
    {
        uint8_t second = at[1];
        packaged = second == 0x81 || (second >= 0x82 && second <= 0x87);
        ++at;
    }
    if (!packaged)
        return 0;
    run.pc = at + 1;
    const uint8_t *finish = package_end(end);
    bool broken = run.failed;
    run.failed = false;
    run.pc = saved;
    return broken ? 0 : finish;
}

static void load_list(const uint8_t *end)
{
    while (run.pc < end)
    {
        const uint8_t *finish = term_end(end);
        aml_release(term(end));
        run.flow = FLOW_NEXT;
        if (!run.failed)
            continue;
        if (++load_errors <= 1)
        {
            char text[sizeof(error_text)];
            copy_bytes((uint8_t *)text, (const uint8_t *)error_text, sizeof(text));
            aml_host_debug(text);
        }
        run.failed = false;
        if (!finish || load_errors > LOAD_ERROR_LIMIT)
            return;
        run.pc = finish;
    }
}

static const char *const osi_names[] = {
    "Windows 2000", "Windows 2001", "Windows 2001 SP1", "Windows 2001.1", "Windows 2001 SP2", "Windows 2001.1 SP1",
    "Windows 2006", "Windows 2006.1", "Windows 2006 SP1", "Windows 2006 SP2", "Windows 2009", "Windows 2012",
    "Windows 2013", "Windows 2015", "Windows 2016", "Windows 2017", "Windows 2017.2", "Windows 2018",
    "Windows 2018.2", "Windows 2019", "Windows 2020", "Windows 2021", "Windows 2022",
    "Module Device", "Processor Device", "3.0 Thermal Model", "3.0 _SCP Extensions", "Processor Aggregator Device",
    "Extended Address Space Descriptor"};

static aml_object_t *osi(aml_object_t **arguments, unsigned count)
{
    if (count < 1 || !arguments[0] || arguments[0]->type != AML_STRING)
    {
        fail("_OSI without a string");
        return 0;
    }
    const uint8_t *name = arguments[0]->buffer.bytes;
    for (unsigned i = 0; i < sizeof(osi_names) / sizeof(osi_names[0]); ++i)
    {
        const char *known = osi_names[i];
        unsigned k = 0;
        while (known[k] && name[k] == (uint8_t)known[k])
            ++k;
        if (!known[k] && !name[k])
            return integer(ones);
    }
    return integer(0);
}

static uint32_t segment(const char *text)
{
    return (uint32_t)(uint8_t)text[0] | (uint32_t)(uint8_t)text[1] << 8 | (uint32_t)(uint8_t)text[2] << 16 |
           (uint32_t)(uint8_t)text[3] << 24;
}

static void predefine(void)
{
    static const char *const scopes[] = {"_GPE", "_PR_", "_SB_", "_SI_", "_TZ_"};
    for (unsigned i = 0; i < 5; ++i)
        (void)create_in(&root, segment(scopes[i]), AML_SCOPE);
    aml_node_t *node = create_in(&root, segment("_OS_"), AML_STRING);
    if (node)
        node->value = string("Microsoft Windows NT");
    node = create_in(&root, segment("_REV"), AML_INTEGER);
    if (node)
        node->value = integer(2);
    node = create_in(&root, segment("_GL_"), AML_MUTEX);
    if (node)
        node->value = integer(0);
    node = create_in(&root, segment("_OSI"), AML_METHOD);
    if (node)
    {
        node->flags = 1;
        node->method.native = osi;
    }
}

static void begin(void)
{
    run.pc = 0;
    run.scope = &root;
    run.frame = 0;
    run.flow = FLOW_NEXT;
    run.calls = run.nest = 0;
    run.operations = 0;
    run.started = aml_host_milliseconds();
    run.failed = false;
    run.active = true;
    error_text[0] = '\0';
}

bool aml_load(const uint8_t *aml, uint32_t length, uint8_t revision)
{
    begin();
    if (!started)
    {
        started = true;
        ones = revision < 2 ? 0xFFFFFFFFull : ~0ull;
        predefine();
    }
    load_errors = 0;
    run.pc = aml;
    load_list(aml + length);
    run.active = false;
    if (load_errors && !error_text[0])
        put(error_text, error_text + sizeof(error_text), "the table has errors");
    return load_errors == 0;
}

/* Evaluation */

aml_node_t *aml_find(aml_node_t *scope, const char *text)
{
    if (!started || !text)
        return 0;
    path_t path = {0};
    unsigned at = 0;
    if (text[0] == '\\')
    {
        path.root = true;
        at = 1;
    }
    while (text[at] == '^')
    {
        ++path.parents;
        ++at;
    }
    while (text[at])
    {
        if (path.count >= PATH_LIMIT)
            return 0;
        uint8_t part[4] = {'_', '_', '_', '_'};
        unsigned length = 0;
        while (text[at] && text[at] != '.')
        {
            if (length >= 4)
                return 0;
            part[length++] = (uint8_t)text[at++];
        }
        if (!length)
            return 0;
        path.segments[path.count++] = (uint32_t)part[0] | (uint32_t)part[1] << 8 | (uint32_t)part[2] << 16 | (uint32_t)part[3] << 24;
        if (text[at] == '.')
            ++at;
    }
    return lookup(&path, scope ? scope : &root, false);
}

bool aml_evaluate(aml_node_t *node, const uint64_t *arguments, unsigned count, aml_object_t **result)
{
    if (result)
        *result = 0;
    if (!node)
        return false;
    begin();
    aml_object_t *given[7] = {0};
    for (unsigned i = 0; i < count && i < 7; ++i)
        given[i] = integer(arguments[i]);
    aml_object_t *value = node->type == AML_METHOD ? call(node, given, count < 7 ? count : 7) : read_node(node);
    for (unsigned i = 0; i < 7; ++i)
        aml_release(given[i]);
    run.active = false;
    if (run.failed)
    {
        aml_release(value);
        return false;
    }
    if (result)
        *result = value;
    else
        aml_release(value);
    return true;
}

bool aml_evaluate_integer(aml_node_t *scope, const char *path, uint64_t *value)
{
    aml_node_t *node = aml_find(scope, path);
    aml_object_t *result = 0;
    if (!node || !aml_evaluate(node, 0, 0, &result))
        return false;
    bool done = result && result->type == AML_INTEGER;
    if (done)
        *value = result->integer;
    aml_release(result);
    return done;
}

uint8_t aml_node_type(const aml_node_t *node)
{
    return node->type;
}

void aml_walk(bool (*visit)(aml_node_t *node, void *context), void *context)
{
    aml_node_t *node = root.child;
    while (node)
    {
        if (!visit(node, context))
            return;
        if (node->child)
        {
            node = node->child;
            continue;
        }
        while (node && !node->next)
        {
            node = node->parent;
            if (node == &root)
                return;
        }
        if (node)
            node = node->next;
    }
}

static void eisa_text(uint64_t value, char *text)
{
    uint32_t id = (uint32_t)value;
    id = (id & 0xFFu) << 24 | (id & 0xFF00u) << 8 | (id >> 8 & 0xFF00u) | id >> 24;
    text[0] = (char)('@' + (id >> 26 & 31u));
    text[1] = (char)('@' + (id >> 21 & 31u));
    text[2] = (char)('@' + (id >> 16 & 31u));
    put_hex(text + 3, text + 8, id & 0xFFFFu, 4);
}

static bool same_id(aml_object_t *value, const char *id)
{
    char text[16];
    if (!value)
        return false;
    if (value->type == AML_INTEGER)
        eisa_text(value->integer, text);
    else if (value->type == AML_STRING)
    {
        uint32_t length = value->buffer.length < 15 ? value->buffer.length : 15;
        copy_bytes((uint8_t *)text, value->buffer.bytes, length);
        text[length] = '\0';
    }
    else
        return false;
    unsigned i = 0;
    while (id[i] && text[i] == id[i])
        ++i;
    return !id[i] && !text[i];
}

bool aml_device_is(aml_node_t *device, const char *id)
{
    static const char *const names[] = {"_HID", "_CID"};
    /* may run inside an evaluation (PCI regions), so the caller's state is kept */
    bool inside = run.active;
    for (unsigned n = 0; n < 2; ++n)
    {
        aml_node_t *node = follow(child(device, segment(names[n])));
        if (!node)
            continue;
        aml_object_t *value = 0;
        if (inside)
            value = node->type == AML_METHOD ? call(node, 0, 0) : read_node(node);
        else if (!aml_evaluate(node, 0, 0, &value))
            continue;
        bool found = same_id(value, id);
        if (!found && value && value->type == AML_PACKAGE)
            for (uint32_t i = 0; i < value->package.count && !found; ++i)
                found = same_id(value->package.items[i], id);
        aml_release(value);
        if (found)
            return true;
    }
    return false;
}

uint32_t aml_device_status(aml_node_t *device)
{
    aml_node_t *node = follow(child(device, segment("_STA")));
    if (!node)
        return 0x1Fu;
    aml_object_t *value = 0;
    uint64_t status = 0;
    if (!aml_evaluate(node, 0, 0, &value) || !value || !as_integer(value, &status))
        status = 0;
    aml_release(value);
    return (uint32_t)status;
}

/* _INI of the present devices, parents first; a device neither present nor working hides its
   children (ACPI 6.3.7). */
static void initialize_below(aml_node_t *parent, unsigned depth)
{
    if (depth > 24)
        return;
    for (aml_node_t *node = parent->child; node; node = node->next)
    {
        if (node->type != AML_DEVICE && node->type != AML_PROCESSOR && node->type != AML_SCOPE &&
            node->type != AML_THERMAL_ZONE && node->type != AML_POWER_RESOURCE)
            continue;
        uint32_t status = node->type == AML_SCOPE ? 0x1Fu : aml_device_status(node);
        if ((status & 1u) && node->type != AML_SCOPE)
        {
            aml_node_t *ini = follow(child(node, segment("_INI")));
            if (ini && ini->type == AML_METHOD && !aml_evaluate(ini, 0, 0, 0))
                aml_host_debug(aml_error());
        }
        if (status & 9u)
            initialize_below(node, depth + 1);
    }
}

static bool run_reg(aml_node_t *node, void *context)
{
    (void)context;
    if (node->name == segment("_REG") && node->type == AML_METHOD)
    {
        const uint64_t arguments[2] = {AML_SPACE_EC, 1};
        if (!aml_evaluate(node, arguments, 2, 0))
            aml_host_debug(aml_error());
    }
    return true;
}

void aml_initialize(bool ec)
{
    if (!started)
        return;
    if (ec)
        aml_walk(run_reg, 0);
    aml_node_t *bus = aml_find(0, "\\_SB_._INI");
    if (bus && bus->type == AML_METHOD && !aml_evaluate(bus, 0, 0, 0))
        aml_host_debug(aml_error());
    initialize_below(&root, 0);
}

uint32_t aml_notifications(void)
{
    return notifications;
}

uint32_t aml_nodes(void)
{
    return node_count;
}

uint32_t aml_objects(void)
{
    return object_count;
}

static void free_below(aml_node_t *parent)
{
    while (parent->child)
    {
        aml_node_t *node = parent->child;
        free_below(node);
        free_node(node);
    }
}

void aml_reset(void)
{
    free_below(&root);
    started = false;
    notifications = 0;
    error_text[0] = '\0';
}
