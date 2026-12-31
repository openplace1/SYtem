#ifndef JS_ENGINE_H
#define JS_ENGINE_H

/* The inside of the script engine: values, the heap, strings, objects, code and the machine
   that runs it. js.h is what programs that embed the engine see. */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "js/js.h"
#include "js/num.h"

void *memcpy(void *target, const void *source, size_t count);
void *memmove(void *target, const void *source, size_t count);
void *memset(void *target, int value, size_t count);

/* Values

   A value is 64 bits. Doubles stand for themselves; NaN is kept as one pattern. The patterns
   of negative NaNs from 0xFFF9 up carry a tag in their top 16 bits and a payload below: an
   int32, a special value or the address of a cell on the heap. */

typedef uint64_t value_t;

enum
{
    TAG_INT = 0xFFF9,
    TAG_SPECIAL = 0xFFFA,
    TAG_STRING = 0xFFFB,
    TAG_OBJ = 0xFFFC,
    TAG_SYMBOL = 0xFFFD,
    TAG_BIGINT = 0xFFFE,
    TAG_CELL = 0xFFFF /* other cells, which scripts never see */
};

#define PAYLOAD_MASK 0x0000FFFFFFFFFFFFULL
#define MAKE(tag, payload) (((value_t)(tag) << 48) | ((value_t)(payload) & PAYLOAD_MASK))

#define V_UNDEFINED MAKE(TAG_SPECIAL, 0)
#define V_NULL MAKE(TAG_SPECIAL, 1)
#define V_FALSE MAKE(TAG_SPECIAL, 2)
#define V_TRUE MAKE(TAG_SPECIAL, 3)
#define V_HOLE MAKE(TAG_SPECIAL, 4)      /* a missing element; a deleted property */
#define V_UNINIT MAKE(TAG_SPECIAL, 5)    /* a let or const before its declaration */
#define V_EXCEPTION MAKE(TAG_SPECIAL, 6) /* what natives return when they throw */
#define V_NONE MAKE(TAG_SPECIAL, 7)      /* an absent optional value inside the engine */

static inline unsigned tag_of(value_t v)
{
    return (unsigned)(v >> 48);
}

static inline bool is_number(value_t v) /* a double or an int */
{
    return tag_of(v) <= TAG_INT;
}

static inline bool is_int(value_t v)
{
    return tag_of(v) == TAG_INT;
}

static inline bool is_double(value_t v)
{
    return tag_of(v) < TAG_INT;
}

static inline int32_t int_of(value_t v)
{
    return (int32_t)(uint32_t)v;
}

static inline value_t v_int(int32_t i)
{
    return MAKE(TAG_INT, (uint32_t)i);
}

static inline value_t v_bool(bool b)
{
    return b ? V_TRUE : V_FALSE;
}

static inline void *pointer_of(value_t v)
{
    return (void *)(uintptr_t)(v & PAYLOAD_MASK);
}

static inline bool is_string(value_t v)
{
    return tag_of(v) == TAG_STRING;
}

static inline bool is_object(value_t v)
{
    return tag_of(v) == TAG_OBJ;
}

static inline bool is_symbol(value_t v)
{
    return tag_of(v) == TAG_SYMBOL;
}

static inline bool is_bigint(value_t v)
{
    return tag_of(v) == TAG_BIGINT;
}

static inline bool is_undefined(value_t v)
{
    return v == V_UNDEFINED;
}

static inline bool is_nullish(value_t v)
{
    return v == V_UNDEFINED || v == V_NULL;
}

static inline bool is_bool(value_t v)
{
    return v == V_TRUE || v == V_FALSE;
}

static inline bool is_heap(value_t v)
{
    return tag_of(v) >= TAG_STRING;
}

/* A double as a value: NaNs become the one pattern, integers stay doubles */
static inline value_t v_num(num_t x)
{
    return num_is_nan(x) ? NUM_NAN : x;
}

/* A number as small as it can be: an int when it is one (but not -0) */
static inline value_t v_number(num_t x)
{
    int32_t i;
    if (num_as_int(x, &i) && !(x == NUM_SIGN))
        return v_int(i);
    return v_num(x);
}

static inline num_t num_of(value_t v) /* v is a number */
{
    return is_int(v) ? num_from_int(int_of(v)) : v;
}

/* The heap

   Every cell starts with a header: the next cell in the list of all cells, its type and the
   mark of the collector. Cells may own blocks of the C heap, which they free when they die. */

typedef enum
{
    CELL_STRING,
    CELL_ROPE,
    CELL_SYMBOL,
    CELL_BIGINT,
    CELL_OBJECT,
    CELL_CODE,
    CELL_UPVALUE,
    CELL_ACCESSOR,
    CELL_SCOPE,     /* variables by name, for eval and with */
    CELL_GENERATOR, /* the frame of a suspended generator or async function */
    CELL_TEMPLATE,  /* the strings object of a tagged template */
    CELL_BOX,       /* a value array that scripts do not see */
    CELL_BLOB       /* words without values: programs of regular expressions */
} cell_type_t;

typedef struct cell
{
    struct cell *next;
    uint32_t size; /* of the allocation */
    uint8_t type;
    uint8_t mark;
    uint16_t bits; /* for the type */
} cell_t;

/* Values in a cell that scripts do not see */
typedef struct
{
    cell_t cell;
    uint32_t count;
    value_t values[1];
} value_box_t;

typedef struct
{
    cell_t cell;
    uint32_t count;
    uint32_t words[1];
} blob_t;

typedef struct js js_t;
/* The open upvalues of the frame at one place of the frame stack, by slot; entries count only
   with the stamp of the call that uses the place now */
typedef struct open_map
{
    struct upvalue **upvalue;
    uint32_t *stamp;
    uint32_t size;
} open_map_t;
typedef struct object object_t;
typedef struct code code_t;

void *gc_alloc(js_t *js, cell_type_t type, uint32_t size); /* zeroed, header set; 0 when full */
/* Blocks of the C heap that cells own, counted against the limit */
void *gc_block(js_t *js, uint32_t size);
void *gc_block_resize(js_t *js, void *block, uint32_t old_size, uint32_t size);
void gc_block_free(js_t *js, void *block, uint32_t size);
bool gc_block_shrink(js_t *js, void *block, uint32_t old_size, uint32_t size);
void props_trim(js_t *js, object_t *o);
/* Collects when enough was allocated since the last time; at safe places of the machine */
void gc_maybe(js_t *js);
void gc_collect(js_t *js);
void gc_mark_value(js_t *js, value_t v);
void gc_mark_cell(js_t *js, cell_t *c);
void gc_free_all(js_t *js);
value_box_t *box_new(js_t *js, uint32_t count);
/* Parts of other files that the collector calls */
void object_mark(js_t *js, object_t *o);
void object_finalize(js_t *js, object_t *o);
void code_finalize(js_t *js, code_t *c);
bool weak_mark_values(js_t *js); /* true when it marked more */
void weak_sweep(js_t *js);

/* Strings: UTF-16 code units, one byte each while all are below 256 */

#define STRING_WIDE 1u    /* bits: 16-bit units */
#define STRING_ATOM 2u    /* in the table of atoms */
#define STRING_INDEX 4u   /* an atom that is an array index, kept in index */
#define STRING_NUMERIC 8u /* checked whether it is an array index */

typedef struct string
{
    cell_t cell;
    uint32_t length;
    uint32_t hash; /* 0 until it is computed */
    uint32_t index;
    union
    {
        uint8_t narrow[1];
        uint16_t wide[1];
    } u;
} string_t;

typedef struct rope /* a concatenation made flat when its units are needed */
{
    cell_t cell;
    uint32_t length;
    uint32_t depth;
    value_t left, right; /* strings */
} rope_t;

typedef struct symbol
{
    cell_t cell;
    value_t description; /* a string or undefined */
    bool registered;     /* Symbol.for */
} symbol_t;

typedef struct bigint
{
    cell_t cell;
    bool negative;
    uint32_t count; /* limbs, without leading zeros; 0 for 0 */
    uint32_t limbs[1];
} bigint_t;

/* Properties */

enum
{
    PROP_WRITABLE = 1,
    PROP_ENUMERABLE = 2,
    PROP_CONFIGURABLE = 4,
    PROP_ACCESSOR = 8,
    PROP_DEFAULT = PROP_WRITABLE | PROP_ENUMERABLE | PROP_CONFIGURABLE,
    PROP_HIDDEN = PROP_WRITABLE | PROP_CONFIGURABLE /* built-in methods */
};

typedef struct accessor
{
    cell_t cell;
    value_t get, set; /* functions or undefined */
} accessor_t;

/* Keys of properties: atoms, symbols, and ints for array indices (as uint32_t) */
typedef value_t key_t;

typedef struct
{
    key_t key; /* V_HOLE when deleted */
    value_t value;
    uint32_t flags;
} entry_t;

/* The entries follow the header in the same block, which moves when it grows */
typedef struct
{
    uint32_t count; /* entries in use, deleted ones too */
    uint32_t live;
    uint32_t capacity;
    uint32_t slots; /* of the hash, a power of 2, or 0 while there are few entries */
    uint32_t *hash; /* entry index + 1; 0 free */
} props_t;

/* Objects */

typedef enum
{
    CLASS_OBJECT,
    CLASS_ARRAY,
    CLASS_FUNCTION, /* a closure of script code */
    CLASS_NATIVE,
    CLASS_BOUND,
    CLASS_ERROR,
    CLASS_BOOLEAN,
    CLASS_NUMBER,
    CLASS_STRING,
    CLASS_SYMBOL,
    CLASS_BIGINT,
    CLASS_ARGUMENTS,
    CLASS_DATE,
    CLASS_REGEXP,
    CLASS_MAP,
    CLASS_SET,
    CLASS_WEAKMAP,
    CLASS_WEAKSET,
    CLASS_WEAKREF,
    CLASS_FINALIZATION,
    CLASS_PROMISE,
    CLASS_PROXY,
    CLASS_ARRAYBUFFER,
    CLASS_TYPEDARRAY,
    CLASS_DATAVIEW,
    CLASS_GENERATOR,
    CLASS_ASYNC_GENERATOR,
    CLASS_ITERATOR, /* built-in iterators: of arrays, strings, maps, sets, regexps */
    CLASS_ASYNC_FROM_SYNC,
    CLASS_FOR_IN,
    CLASS_NAMESPACE,       /* of a module */
    CLASS_MODULE,          /* a module record of module.c */
    CLASS_HOST,            /* objects of the embedding program, such as DOM nodes */
    CLASS_ITERATOR_HELPER, /* Iterator.prototype.map and friends, and Iterator.from */
    CLASS_COUNT
} object_class_t;

/* Object flags */
#define OBJECT_EXTENSIBLE 1u
#define OBJECT_SPARSE 2u /* indexed properties are in props too */
#define OBJECT_CALLABLE 4u
#define OBJECT_CONSTRUCTOR 8u
#define OBJECT_FROZEN_LENGTH 16u /* an array whose length is not writable */
#define OBJECT_HTMLDDA 32u       /* document.all: typeof undefined, falsy */
#define OBJECT_CLASS_CONSTRUCTOR 64u
#define OBJECT_DERIVED 128u         /* a class constructor with extends */
#define OBJECT_IMMUTABLE_PROTO 256u /* Object.prototype */
#define OBJECT_JOINING 512u         /* join is running on it: cycles give "" */
#define OBJECT_LAZY 1024u           /* a closure whose length, name and prototype come when used */

struct object
{
    cell_t cell; /* bits: the class */
    uint16_t flags;
    uint8_t spare[2]; /* spare[0]: the flags of all elements when not PROP_DEFAULT */
    struct object *proto;
    props_t *props;
    value_t *elements; /* dense indexed properties; V_HOLE where there is none */
    uint32_t element_count;
    uint32_t element_capacity;
    uint32_t length; /* arrays */
};

static inline object_class_t class_of(const object_t *o)
{
    return (object_class_t)o->cell.bits;
}

static inline object_t *object_of(value_t v)
{
    return (object_t *)pointer_of(v);
}

static inline value_t v_object(const object_t *o)
{
    return MAKE(TAG_OBJ, (uintptr_t)o);
}

static inline string_t *string_of(value_t v)
{
    return (string_t *)pointer_of(v);
}

static inline value_t v_string(const void *s)
{
    return MAKE(TAG_STRING, (uintptr_t)s);
}

static inline value_t v_cell(const void *c)
{
    return MAKE(TAG_CELL, (uintptr_t)c);
}

/* Code */

typedef struct
{
    uint32_t start, end; /* pc range */
    uint32_t handler;
    uint32_t depth; /* operand stack depth at the handler */
} handler_t;

typedef struct
{
    uint8_t from_parent_local; /* 1: a local slot of the enclosing function, 0: its upvalue */
    uint8_t constant;          /* const: assignment throws */
    uint16_t index;
} capture_t;

#define CODE_STRICT 1u
#define CODE_ARROW 2u
#define CODE_GENERATOR 4u
#define CODE_ASYNC 8u
#define CODE_METHOD 16u
#define CODE_CONSTRUCTOR 32u /* of a class */
#define CODE_DERIVED 64u
#define CODE_ARGUMENTS 128u /* uses arguments */
#define CODE_THIS 256u      /* this is in a local slot */
#define CODE_DYNAMIC 512u   /* eval or with: variables by name */
#define CODE_SIMPLE_PARAMS 1024u
#define CODE_FIELDS 2048u /* the initializer of class fields */
#define CODE_GETTER 4096u
#define CODE_SETTER 8192u
#define CODE_HAS_HOME 16384u /* uses super */
#define CODE_NEW_TARGET 32768u
#define CODE_SCRIPT 65536u /* a script or eval code */

struct code
{
    cell_t cell;
    uint32_t flags;
    uint8_t *bytes;
    uint32_t size;
    value_t *constants; /* strings, numbers, codes of inner functions */
    uint32_t constant_count;
    capture_t *captures;
    uint16_t capture_count;
    uint16_t param_count;  /* the length of the function */
    uint16_t formal_count; /* slots for parameters */
    uint16_t local_count;  /* after the parameters */
    uint16_t stack_size;
    uint16_t this_slot, arguments_slot, new_target_slot, home_slot;
    handler_t *handlers;
    uint32_t handler_count;
    value_t name; /* a string */
    value_t source_name;
    uint32_t *lines; /* pc, line and column for each change of place */
    uint32_t line_count;
    uint32_t line, column; /* of the start */
    value_t source;        /* the text of the whole script, for toString */
    uint32_t source_start, source_end;
};

typedef struct upvalue
{
    cell_t cell;
    value_t *location; /* in a frame while it is open, else &closed */
    value_t closed;
    struct upvalue *next_open; /* the open ones, by location from the top */
} upvalue_t;

typedef struct
{
    object_t object;
    code_t *code;
    upvalue_t **upvalues;
    object_t *home; /* for super */
    value_t fields; /* the initializer of class fields: a function, or undefined */
    value_t realm_global;
} function_t;

typedef value_t (*native_t)(js_t *js, value_t self, int argc, value_t *argv, int magic);

typedef struct
{
    object_t object;
    native_t call;
    int16_t magic;
    uint16_t length;
    value_t data; /* for the native */
} native_function_t;

typedef struct
{
    object_t object;
    value_t target, self;
    uint32_t count;
    value_t *args;
} bound_function_t;

/* Objects with one inner value: Boolean, Number, String, Symbol, BigInt, Date, WeakRef */
typedef struct
{
    object_t object;
    value_t value;
} wrapper_t;

/* The machine */

typedef struct frame
{
    struct frame *caller;
    function_t *function;
    code_t *code;
    const uint8_t *pc;       /* where it goes on */
    const uint8_t *op_start; /* the instruction running: for handlers and lines */
    value_t *slots;          /* parameters, then locals, then the operand stack */
    value_t *sp;
    value_t *args; /* as passed */
    uint32_t argc;
    uint32_t pop_on_return; /* operands of the call in the caller */
    value_t this_value;
    value_t new_target;
    upvalue_t *open; /* upvalues of its slots that are still open, highest first */
    struct open_map *map; /* of a frame with many slots: its open upvalues by slot */
    uint32_t stamp;       /* this call, for the entries of map */
    struct generator *generator;
    uint8_t flags; /* FRAME_ */
} frame_t;

#define FRAME_ENTRY 1u     /* returns to the C code that started it */
#define FRAME_CONSTRUCT 2u /* new: objects it returns replace this */

typedef struct generator
{
    cell_t cell;
    uint8_t state;                 /* GEN_ */
    uint8_t kind;                  /* GENERATOR_ */
    bool raw;                      /* yield* gave an inner result object as it is */
    uint8_t star_phase, star_mode; /* async yield*: waiting for the inner result */
    frame_t frame;
    value_t *buffer; /* the slots of the frame, then the arguments */
    uint32_t buffer_count;
    value_t object; /* the generator object, or the promise of an async function */
    value_t queue;  /* async generators: requests waiting, an array of boxes */
} generator_t;

enum
{
    GENERATOR_SYNC,
    GENERATOR_ASYNC_FUNCTION,
    GENERATOR_ASYNC
};

enum
{
    GEN_START,
    GEN_SUSPENDED_YIELD,
    GEN_EXECUTING,
    GEN_AWAITING,
    GEN_AWAITING_RETURN, /* async generators: a return of a finished one */
    GEN_DONE
};

/* Objects of generators and async generators */
typedef struct
{
    object_t object;
    generator_t *generator;
} generator_object_t;

/* Built-in iterators of arrays, strings, maps, sets and regexps */
typedef struct
{
    object_t object;
    value_t target; /* undefined once done */
    value_t extra;  /* matchAll: the string; helpers: the function */
    uint32_t index;
    uint8_t kind; /* ITER_KEYS, ITER_VALUES, ITER_ENTRIES */
    uint8_t flags;
} builtin_iterator_t;

enum
{
    ITER_KEYS,
    ITER_VALUES,
    ITER_ENTRIES
};

value_t builtin_iterator_new(js_t *js, int proto, value_t target, int kind);

/* The well-known symbols */
enum
{
    SYM_ASYNC_ITERATOR,
    SYM_HAS_INSTANCE,
    SYM_IS_CONCAT_SPREADABLE,
    SYM_ITERATOR,
    SYM_MATCH,
    SYM_MATCH_ALL,
    SYM_REPLACE,
    SYM_SEARCH,
    SYM_SPECIES,
    SYM_SPLIT,
    SYM_TO_PRIMITIVE,
    SYM_TO_STRING_TAG,
    SYM_UNSCOPABLES,
    SYM_COUNT
};

/* Prototypes and constructors kept by the engine */
enum
{
    PROTO_OBJECT,
    PROTO_FUNCTION,
    PROTO_ARRAY,
    PROTO_ERROR,
    PROTO_EVAL_ERROR,
    PROTO_RANGE_ERROR,
    PROTO_REFERENCE_ERROR,
    PROTO_SYNTAX_ERROR,
    PROTO_TYPE_ERROR,
    PROTO_URI_ERROR,
    PROTO_AGGREGATE_ERROR,
    PROTO_BOOLEAN,
    PROTO_NUMBER,
    PROTO_STRING,
    PROTO_SYMBOL,
    PROTO_BIGINT,
    PROTO_DATE,
    PROTO_REGEXP,
    PROTO_MAP,
    PROTO_SET,
    PROTO_WEAKMAP,
    PROTO_WEAKSET,
    PROTO_WEAKREF,
    PROTO_FINALIZATION,
    PROTO_PROMISE,
    PROTO_ARRAYBUFFER,
    PROTO_SHAREDARRAYBUFFER,
    PROTO_DATAVIEW,
    PROTO_TYPEDARRAY, /* %TypedArray%.prototype */
    PROTO_INT8,
    PROTO_UINT8,
    PROTO_UINT8C,
    PROTO_INT16,
    PROTO_UINT16,
    PROTO_INT32,
    PROTO_UINT32,
    PROTO_FLOAT32,
    PROTO_FLOAT64,
    PROTO_BIGINT64,
    PROTO_BIGUINT64,
    PROTO_ITERATOR,
    PROTO_ASYNC_ITERATOR,
    PROTO_ARRAY_ITERATOR,
    PROTO_STRING_ITERATOR,
    PROTO_MAP_ITERATOR,
    PROTO_SET_ITERATOR,
    PROTO_REGEXP_ITERATOR,
    PROTO_GENERATOR,       /* %GeneratorFunction.prototype.prototype% */
    PROTO_ASYNC_GENERATOR, /* %AsyncGeneratorFunction.prototype.prototype% */
    PROTO_GENERATOR_FUNCTION,
    PROTO_ASYNC_FUNCTION,
    PROTO_ASYNC_GENERATOR_FUNCTION,
    PROTO_ASYNC_FROM_SYNC_ITERATOR,
    PROTO_ITERATOR_HELPER,
    PROTO_WRAP_FOR_VALID_ITERATOR,
    PROTO_COUNT
};

enum
{
    CTOR_OBJECT,
    CTOR_FUNCTION,
    CTOR_ARRAY,
    CTOR_PROMISE,
    CTOR_REGEXP,
    CTOR_ARRAYBUFFER,
    CTOR_TYPEDARRAY,
    CTOR_COUNT
};

/* Atoms the engine uses by name: A_length and so on, from atoms.h */
#define ATOM(id, text) id,
enum
{
#include "js/atoms.h"
    ATOM_COUNT
};
#undef ATOM

#define ROOT_LIMIT 4096u

typedef struct job
{
    struct job *next;
    value_t function;
    value_t args[3];
    int argc;
} job_t;

struct js
{
    /* Heap */
    cell_t *cells;
    uint32_t bytes; /* cells and their blocks */
    uint32_t limit; /* of bytes */
    uint32_t next_collection;
    bool collecting;
    bool want_collection;
    /* The place of the function that obj.name() took last and its name, for the message when
       it is not a function */
    const value_t *call_slot;
    value_t call_key;
    cell_t **gray; /* cells marked but not scanned yet */
    uint32_t gray_count, gray_capacity;
    bool gray_overflow;
    object_t *weak_containers; /* WeakMaps and WeakSets found while marking */
    bool out_of_memory;
    value_t memory_error; /* made at the start, thrown when memory runs out */

    /* Atoms */
    string_t **atoms;
    uint32_t atom_count, atom_slots;
    value_t names[ATOM_COUNT];
    value_t symbols[SYM_COUNT];
    value_t units[256]; /* the strings of one unit below 256, made when first wanted */
    value_t registry; /* Symbol.for: an object from keys to symbols */

    /* The realm */
    object_t *global;
    object_t *protos[PROTO_COUNT];
    object_t *ctors[CTOR_COUNT];
    value_t throw_type_error; /* %ThrowTypeError% */
    value_t array_proto_values;
    value_t array_iterator_next;
    value_t promise_then;
    value_t eval_function;
    value_t function_has_instance;      /* Function.prototype[@@hasInstance] */
    value_t reaction_job, thenable_job; /* natives of the jobs of promises */
    value_t regexp_cache;               /* compiled patterns: a box, or undefined */
    object_t *typed_ctors[11];          /* Int8Array ... BigUint64Array */
    uint32_t regexp_cache_next;

    /* The machine */
    value_t *stack; /* slots of all frames that are not generators */
    value_t *stack_end;
    value_t *stack_top; /* the first free slot */
    frame_t *frames;    /* of the stack */
    open_map_t *open_maps; /* for each place of frames, made when first needed */
    uint32_t stamp_next;
    uint32_t frame_count;
    frame_t *frame;            /* running */
    uint32_t depth;            /* of native calls into scripts */
    value_t new_target;        /* for natives called with new */
    native_function_t *native; /* the native running, for its data */
    object_t *global_lexical;  /* let, const and class of scripts */
    value_t exception;         /* thrown and not caught yet */
    bool throwing;
    bool terminated;       /* stopped by the host or the time limit; catch cannot stop it */
    bool timed_out;        /* the time limit stopped it; its stack goes to the console once */
    bool dev_stacks;       /* stacks of all uncaught errors go to the console */
    uint32_t limit_after_stop; /* when set, the time limit once a run was stopped */
    bool stopped;              /* the last run was stopped by its time limit */
    uint32_t steps;        /* counted down to the next look at the clock */
    uintptr_t stack_floor; /* native recursion stops when the C stack gets below it */
    uint32_t started;      /* time of the run in ms */
    uint32_t time_limit;
    value_t *roots[ROOT_LIMIT]; /* values held by natives across calls */
    uint32_t root_count;        /* above ROOT_LIMIT no collection runs */

    /* Jobs of promises */
    job_t *jobs, *last_job;
    value_t unhandled; /* rejected promises without handlers: an array */
    value_t kept;      /* targets of WeakRefs kept alive until the end of the job: an array */

    /* The host */
    js_host_t host;
    value_t host_classes; /* prototypes of host objects by class number: an array */
    value_t host_roots;   /* values the host keeps: an array */
    value_t module_loader; /* import(): the loader of the host, or undefined */
    value_t module_meta;   /* fills import.meta, or undefined */
    value_t legacy_input;  /* RegExp.$1 and friends: the string of the last match */
    int32_t legacy[20];   /* and where its first groups were */
    uint32_t legacy_groups;
    uint32_t id_counter;
};

/* Deep recursion of the parser, the compiler and natives: true when the C stack runs low */
static inline bool js_stack_low(js_t *js)
{
    return (uintptr_t)__builtin_frame_address(0) < js->stack_floor;
}

/* The data of the native running */
static inline value_t native_data(js_t *js)
{
    return js->native ? js->native->data : V_UNDEFINED;
}

/* The C stack of natives that hold values: js_root(js, &v) ... js_unroot(js, n) */
static inline void js_root(js_t *js, value_t *v)
{
    if (js->root_count < ROOT_LIMIT)
        js->roots[js->root_count] = v;
    ++js->root_count;
}

static inline void js_unroot(js_t *js, uint32_t n)
{
    js->root_count -= n;
}

/* Strings */

value_t str_new(js_t *js, const char *utf8, uint32_t length); /* from UTF-8 */
value_t str_latin1(js_t *js, const uint8_t *units, uint32_t length);
value_t str_wide(js_t *js, const uint16_t *units, uint32_t length); /* narrow when it can */
value_t str_ascii(js_t *js, const char *text);                      /* NUL-terminated */
value_t str_concat(js_t *js, value_t a, value_t b);
value_t str_slice(js_t *js, value_t s, uint32_t start, uint32_t end);
string_t *str_flat(js_t *js, value_t s); /* the units of a string or rope */
value_t str_unit(js_t *js, uint16_t unit); /* the string of one unit */
uint32_t js_stack_places(js_t *js, char *text, uint32_t capacity);
uint32_t str_length(value_t s);
uint16_t str_at(string_t *s, uint32_t i);
bool str_equal(js_t *js, value_t a, value_t b);
int str_compare(js_t *js, value_t a, value_t b);
uint32_t str_hash(string_t *s);
/* UTF-8 of a string into a block of the C heap that the caller frees; 0 when full */
char *str_utf8(js_t *js, value_t s, uint32_t *length);
/* The units into out (ASCII only, others as '?'), at most capacity - 1 */
uint32_t str_to_ascii(js_t *js, value_t s, char *out, uint32_t capacity);
bool str_is_ascii_word(js_t *js, value_t s, const char *word);
value_t str_from_number(js_t *js, value_t number);
value_t str_from_int(js_t *js, int32_t i);
/* StringToNumber */
num_t str_to_number(js_t *js, value_t s);
/* Whether a string is an array index, and which */
bool str_index(js_t *js, value_t s, uint32_t *index);
bool js_white_space(uint16_t unit); /* WhiteSpace and LineTerminator */
/* Builders */
typedef struct
{
    js_t *js;
    uint16_t *units;
    uint32_t length, capacity;
    bool wide;
    bool failed;
} builder_t;
void builder_init(js_t *js, builder_t *b);
void builder_unit(builder_t *b, uint16_t unit);
void builder_code_point(builder_t *b, uint32_t code_point);
void builder_ascii(builder_t *b, const char *text);
void builder_string(builder_t *b, value_t s);
void builder_units(builder_t *b, string_t *s, uint32_t start, uint32_t end);
value_t builder_finish(builder_t *b); /* V_EXCEPTION when memory ran out */
void builder_free(builder_t *b);

/* Atoms: strings kept once, for keys of properties */
value_t atom_of(js_t *js, value_t s);          /* the atom of a string */
value_t atom_new(js_t *js, const char *ascii); /* by name */
value_t atom_utf8(js_t *js, const char *utf8, uint32_t length);
/* A key for a value that is already a string, symbol or number: ToPropertyKey of those */
key_t key_of(js_t *js, value_t v);       /* V_EXCEPTION when it fails */
value_t key_to_value(js_t *js, key_t k); /* a string or symbol */
static inline bool key_is_index(key_t k)
{
    return is_int(k);
}
static inline uint32_t key_index(key_t k)
{
    return (uint32_t)k;
}
static inline key_t key_from_index(uint32_t i)
{
    return MAKE(TAG_INT, i);
}

/* Errors: throw sets js->exception and returns V_EXCEPTION */
typedef enum
{
    ERR_ERROR,
    ERR_EVAL,
    ERR_RANGE,
    ERR_REFERENCE,
    ERR_SYNTAX,
    ERR_TYPE,
    ERR_URI,
    ERR_AGGREGATE
} error_kind_t;

value_t js_throw(js_t *js, value_t exception);
/* Messages: %s C strings, %d ints, %c characters, %v values, %k keys of properties */
value_t js_vformat(js_t *js, const char *format, va_list args);
value_t js_format(js_t *js, const char *format, ...);
value_t js_throw_error(js_t *js, error_kind_t kind, const char *format, ...);
value_t js_throw_memory(js_t *js);
value_t js_make_error(js_t *js, error_kind_t kind, value_t message);
value_t js_catch(js_t *js); /* the exception, cleared */

/* Objects */

object_t *object_new(js_t *js, object_t *proto, object_class_t class, uint32_t size);
value_t object_plain(js_t *js); /* {} */
value_t array_new(js_t *js, uint32_t length);
value_t array_from(js_t *js, const value_t *values, uint32_t count);
bool array_push(js_t *js, value_t array, value_t v);
/* Fast element access of an ordinary array without holes: false when it does not apply */
bool array_dense(object_t *o);
/* The same without looking for holes: a plain array of all its elements, some may be holes */
bool array_simple(object_t *o);

/* The internal methods. They throw with V_EXCEPTION / -1 results. */
value_t obj_get_prototype(js_t *js, object_t *o);            /* object, null or exception */
int obj_set_prototype(js_t *js, object_t *o, value_t proto); /* 1, 0 or -1 */
int obj_is_extensible(js_t *js, object_t *o);
int obj_prevent_extensions(js_t *js, object_t *o);
typedef struct
{
    value_t value, get, set;                /* V_NONE where the descriptor has no such field */
    int writable, enumerable, configurable; /* -1 where absent */
} descriptor_t;
void descriptor_clear(descriptor_t *d);
int obj_get_own_property(js_t *js, object_t *o, key_t key, descriptor_t *d); /* 1 found */
int obj_define_own_property(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                            bool throw_on_fail);
int obj_has_property(js_t *js, object_t *o, key_t key);
value_t obj_get(js_t *js, object_t *o, key_t key, value_t receiver);
int obj_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict);
int obj_delete(js_t *js, object_t *o, key_t key, bool strict);
/* Own keys in the order of the standard: indices, strings, symbols; an array */
value_t obj_own_keys(js_t *js, object_t *o);

/* Helpers on top of them */
value_t js_get(js_t *js, value_t target, key_t key); /* any value: GetV */
value_t js_get_index(js_t *js, value_t target, uint32_t index);
int js_set(js_t *js, value_t target, key_t key, value_t v, bool strict);
int js_set_index(js_t *js, value_t target, uint32_t index, value_t v);
/* CreateDataProperty, and the plain way built-ins add their properties */
int js_create_data(js_t *js, object_t *o, key_t key, value_t v);
void js_define(js_t *js, object_t *o, key_t key, value_t v, uint32_t flags);
void js_define_accessor(js_t *js, object_t *o, key_t key, value_t get, value_t set, uint32_t flags);
value_t js_get_method(js_t *js, value_t v, key_t key); /* undefined when absent */
int64_t js_length_of(js_t *js, value_t o);             /* LengthOfArrayLike; -1 thrown */

/* Classes with exotic internal methods (proxies, typed arrays, arguments, host objects) set
   the ones they change; the others are ordinary */
typedef struct
{
    value_t (*get_proto)(js_t *js, object_t *o);
    int (*set_proto)(js_t *js, object_t *o, value_t proto);
    int (*is_extensible)(js_t *js, object_t *o);
    int (*prevent_extensions)(js_t *js, object_t *o);
    int (*get_own)(js_t *js, object_t *o, key_t key, descriptor_t *d);
    int (*define_own)(js_t *js, object_t *o, key_t key, const descriptor_t *d, bool throw_on_fail);
    int (*has)(js_t *js, object_t *o, key_t key);
    value_t (*get)(js_t *js, object_t *o, key_t key, value_t receiver);
    int (*set)(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict);
    int (*remove)(js_t *js, object_t *o, key_t key, bool strict);
    value_t (*own_keys)(js_t *js, object_t *o);
} exotic_t;

typedef struct
{
    const exotic_t *exotic;
    void (*mark)(js_t *js, object_t *o);
    void (*finalize)(js_t *js, object_t *o);
    /* Callable host objects */
    value_t (*call)(js_t *js, object_t *o, value_t self, int argc, value_t *argv);
} class_ops_t;

extern class_ops_t class_ops[CLASS_COUNT];

/* The ordinary internal methods, for exotic classes to fall back on */
int ordinary_get_own(js_t *js, object_t *o, key_t key, descriptor_t *d);
int ordinary_define_own(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                        bool throw_on_fail);
int ordinary_has(js_t *js, object_t *o, key_t key);
value_t ordinary_get(js_t *js, object_t *o, key_t key, value_t receiver);
int ordinary_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict);
int ordinary_delete(js_t *js, object_t *o, key_t key, bool strict);
value_t ordinary_own_keys(js_t *js, object_t *o);
uint32_t object_size(const object_t *o);

/* A property stored in the object itself, without exotic behaviour; 0 when absent */
entry_t *prop_find(js_t *js, object_t *o, key_t key);
void function_materialize(js_t *js, object_t *o); /* makes the properties OBJECT_LAZY left */
entry_t *prop_add(js_t *js, object_t *o, key_t key, value_t v, uint32_t flags);
void prop_remove(js_t *js, object_t *o, entry_t *e);

/* Conversions */
bool js_truthy(value_t v);
value_t js_to_primitive(js_t *js, value_t v, int hint); /* 0 default, 1 number, 2 string */
value_t js_to_numeric(js_t *js, value_t v);             /* a number or a BigInt */
int js_to_number(js_t *js, value_t v, num_t *out);      /* 0 or -1 */
value_t js_to_string(js_t *js, value_t v);
value_t js_to_object(js_t *js, value_t v);
key_t js_to_key(js_t *js, value_t v);
int js_to_int32(js_t *js, value_t v, int32_t *out);
int js_to_uint32(js_t *js, value_t v, uint32_t *out);
int js_to_integer(js_t *js, value_t v, num_t *out);   /* ToIntegerOrInfinity */
int js_to_index(js_t *js, value_t v, uint64_t *out);  /* ToIndex */
int js_to_length(js_t *js, value_t v, uint64_t *out); /* ToLength */
/* Relative index of slice and friends, clamped into 0..length */
int js_relative(js_t *js, value_t v, int64_t length, int64_t fallback, int64_t *out);
bool js_strict_equal(js_t *js, value_t a, value_t b);
int js_loose_equal(js_t *js, value_t a, value_t b); /* 1, 0 or -1 */
bool js_same_value(js_t *js, value_t a, value_t b);
bool js_same_value_zero(js_t *js, value_t a, value_t b);
bool js_is_callable(value_t v);
bool js_is_constructor(value_t v);
bool js_is_array(js_t *js, value_t v, bool *out); /* false when it threw (revoked proxy) */
value_t js_typeof(js_t *js, value_t v);
const char *js_class_name(js_t *js, value_t v);

/* Operators: ARITH_ for js_arithmetic and bigint_binary */
enum
{
    ARITH_ADD,
    ARITH_SUB,
    ARITH_MUL,
    ARITH_DIV,
    ARITH_MOD,
    ARITH_POW,
    ARITH_AND,
    ARITH_OR,
    ARITH_XOR,
    ARITH_SHL,
    ARITH_SAR,
    ARITH_SHR
};
value_t js_add(js_t *js, value_t a, value_t b);
value_t js_arithmetic(js_t *js, int op, value_t a, value_t b);
int js_less(js_t *js, value_t a, value_t b, bool left_first); /* 1, 0, 2 for NaN, -1 thrown */
value_t js_wrap(js_t *js, value_t v, int proto, object_class_t class);
bool proxy_is_array(js_t *js, object_t *proxy, bool *out);
void error_capture_stack(js_t *js, object_t *error);

/* Calls */
value_t js_call(js_t *js, value_t f, value_t self, int argc, value_t *argv);
value_t js_construct(js_t *js, value_t f, int argc, value_t *argv, value_t new_target);
value_t js_invoke(js_t *js, value_t target, key_t key, int argc, value_t *argv);
/* OrdinaryCreateFromConstructor: the prototype of new_target or the fallback */
object_t *js_proto_from(js_t *js, value_t new_target, int fallback_proto);

/* Functions of natives */
value_t native_new(js_t *js, native_t call, const char *name, int length, int magic);
value_t native_with_name(js_t *js, native_t call, value_t name, int length, int magic);
/* Adds a method to an object; name may start with "@@" for well-known symbols, or "get " /
   "set " for accessors */
void js_method(js_t *js, object_t *o, const char *name, native_t call, int length, int magic);
void set_function_name(js_t *js, object_t *f, key_t key, const char *prefix);
void set_function_length(js_t *js, object_t *f, int64_t length);

/* Iterators */
typedef struct
{
    value_t iterator, next;
    bool done;
} iter_t;
int iter_open(js_t *js, value_t v, iter_t *it, bool async);
int iter_step(js_t *js, iter_t *it, value_t *value); /* 1 a value, 0 done, -1 thrown */
int iter_close(js_t *js, iter_t *it, bool throwing);
value_t iter_result(js_t *js, value_t value, bool done);
/* Arrays and lists from iterables and array-likes */
value_t iterable_to_array(js_t *js, value_t v);
value_t array_like_to_list(js_t *js, value_t v, uint32_t *count, value_t **values);

/* Promises */
enum
{
    PROMISE_PENDING,
    PROMISE_FULFILLED,
    PROMISE_REJECTED
};
typedef struct
{
    object_t object;
    uint8_t state;
    bool handled;  /* a reaction for rejection was added */
    bool reported; /* in js->unhandled */
    value_t result;
    value_t reactions; /* while pending: an array of boxes, or undefined */
} promise_t;
value_t promise_new(js_t *js);
value_t promise_resolve(js_t *js, value_t constructor, value_t v);
void promise_settle(js_t *js, value_t promise, value_t v, bool reject);
value_t promise_then(js_t *js, value_t promise, value_t on_fulfilled, value_t on_rejected);
/* A promise capability */
typedef struct
{
    value_t promise, resolve, reject;
} capability_t;
int new_capability(js_t *js, value_t constructor, capability_t *c);
void job_enqueue(js_t *js, value_t function, int argc, value_t *argv);
/* Resolves (with thenables followed) or rejects a promise made by promise_new */
void promise_settle_resolution(js_t *js, value_t promise, value_t v, bool reject);
/* Await: the generator goes on when the promise settles */
int promise_await(js_t *js, value_t promise, generator_t *g);
int promise_await_return(js_t *js, value_t promise, generator_t *g);
value_t async_from_sync(js_t *js, value_t iterator, value_t next);

/* Proxies */
value_t proxy_call(js_t *js, object_t *proxy, value_t self, int argc, value_t *argv);
value_t proxy_construct(js_t *js, object_t *proxy, int argc, value_t *argv, value_t new_target);

/* Symbols; private names are symbols that no reflection shows */
value_t symbol_new(js_t *js, value_t description, bool is_private);

/* Literals */
value_t regexp_create(js_t *js, value_t pattern, value_t flags);
/* Whether iterating an array is the plain way: no changed @@iterator or next */
bool array_iteration_plain(js_t *js, object_t *a);
/* CopyDataProperties with the keys to leave out */
int copy_data_properties(js_t *js, value_t target, value_t source, const value_t *excluded,
                         uint32_t excluded_count);
/* Whether set of an index on an array may append without looking at prototypes */
bool array_append_plain(js_t *js, object_t *a);

/* BigInt */
value_t bigint_from_int64(js_t *js, int64_t v);
value_t bigint_from_uint64(js_t *js, uint64_t v, bool negative);
value_t bigint_from_num(js_t *js, num_t x);              /* x is an integer */
value_t bigint_parse(js_t *js, value_t s, bool literal); /* undefined when it is not one */
value_t bigint_to_string(js_t *js, value_t b, uint32_t radix);
num_t bigint_to_num(value_t b);
int64_t bigint_to_int64(value_t b);
uint64_t bigint_to_uint64(value_t b);
value_t bigint_as_int_n(js_t *js, value_t b, uint64_t bits, bool is_signed);
int bigint_compare(value_t a, value_t b);
int bigint_compare_num(value_t a, num_t x); /* 2 for NaN */
bool bigint_equal(value_t a, value_t b);
bool bigint_is_zero(value_t b);
value_t bigint_binary(js_t *js, int op, value_t a, value_t b); /* op: an ARITH_ */
value_t bigint_negate(js_t *js, value_t a);
value_t bigint_not(js_t *js, value_t a);

/* The kinds of DEFINE_METHOD */
#define METHOD_GET 1
#define METHOD_SET 2
#define METHOD_ENUMERABLE 4

/* The machine */
value_t run_code(js_t *js, function_t *f, value_t self, int argc, value_t *argv,
                 value_t new_target);
value_t generator_resume(js_t *js, generator_t *g, value_t v, int mode); /* mode: RESUME_ */
enum
{
    RESUME_NEXT,
    RESUME_THROW,
    RESUME_RETURN
};
value_t closure_new(js_t *js, code_t *code, upvalue_t **upvalues, object_t *home);
bool machine_init(js_t *js);
void machine_free(js_t *js);
void init_arguments_class(void);
void init_module_classes(void);
/* Modules: import() through the loader of the host, a promise */
value_t module_import(js_t *js, value_t specifier, value_t options, value_t referrer);
/* The natives a loader needs: moduleParse, moduleLink, moduleEvaluate and friends */
void js_module_natives(js_t *js, object_t *target);
void init_for_in_class(void);
/* Generators and async functions, for the built-ins of promises and generators */
void generator_await_resume(js_t *js, generator_t *g, value_t v, bool rejected);
void async_gen_after_run(js_t *js, generator_t *g, value_t r);
void async_gen_return_settled(js_t *js, generator_t *g, value_t v, bool rejected);
value_t async_gen_enqueue(js_t *js, value_t self, value_t v, int mode);
/* Evaluation of script text: direct eval sees the frame of its caller */
value_t direct_eval(js_t *js, frame_t *caller, value_t x, value_t scope);
value_t js_eval_script(js_t *js, value_t source, const char *name, bool is_eval);
int js_instanceof(js_t *js, value_t v, value_t target);
int ordinary_has_instance(js_t *js, value_t c, value_t v);
uint32_t code_line(code_t *code, const uint8_t *pc, uint32_t *column);
bool js_where(js_t *js, value_t *name, uint32_t *line);
/* The time limit and the host's stop: -1 (thrown, not catchable) when scripts must stop */
int js_check_time(js_t *js);

/* Compiling */
typedef struct
{
    const char *source; /* UTF-8 */
    uint32_t length;
    const char *name;
    uint32_t line; /* of the first line */
    bool strict;
    bool eval;               /* direct or indirect eval */
    bool function;           /* the Function constructor: source is "(params\n) {\nbody\n}" */
    uint32_t function_flags; /* FUNCTION_ASYNC and FUNCTION_GENERATOR of parse.h */
    bool module;
    frame_t *eval_frame; /* direct eval: the caller */
    value_t eval_scope;  /* direct eval: the names it sees, from CALL_EVAL */
} compile_t;
/* The code of a script; V_EXCEPTION with a SyntaxError */
value_t compile(js_t *js, const compile_t *c);

/* The built-ins */
void init_object(js_t *js);
void init_function(js_t *js);
void init_error(js_t *js);
void init_array(js_t *js);
void init_string(js_t *js);
void init_number(js_t *js);
void init_math(js_t *js);
void init_bigint(js_t *js);
void init_symbol(js_t *js);
void init_iterator(js_t *js);
void init_json(js_t *js);
void init_date(js_t *js);
void init_regexp(js_t *js);
void init_collections(js_t *js);
void init_promise(js_t *js);
void init_proxy(js_t *js);
void init_typed(js_t *js);
void init_global(js_t *js);
void init_generator(js_t *js);
void init_intl(js_t *js);

/* Helpers of built-ins, in builtins.c and array.c */
int to_descriptor(js_t *js, value_t v, descriptor_t *d);
value_t from_descriptor(js_t *js, const descriptor_t *d);
int set_integrity(js_t *js, value_t o, bool frozen);
value_t object_to_string(js_t *js, value_t self);
value_t group_by(js_t *js, value_t items, value_t callback, bool property_keys);
void js_define_tag(js_t *js, object_t *o, const char *tag);
key_t key_from_int64(js_t *js, int64_t i); /* an index key, or a string key above 2^32-2 */
value_t species_constructor(js_t *js, value_t o, value_t fallback);
int64_t typed_array_length(js_t *js, object_t *o); /* -1 thrown when out of bounds */
/* ToNumber or ToBigInt for an element of the class of a typed array */
bool typed_array_is_bigint(object_t *o);
value_t js_to_bigint(js_t *js, value_t v);
void math_seed(uint64_t seed);
/* get [Symbol.species] and friends */
value_t return_this(js_t *js, value_t self, int argc, value_t *argv, int magic);
value_t json_stringify(js_t *js, value_t v, value_t replacer, value_t space);
/* console's text of a value; top: strings as they are */
value_t js_inspect(js_t *js, value_t v, bool top);
/* For programs that bind objects of their own, such as the browser's DOM. A script, or a call of
   a function, is a task: it has the time limit, and the jobs of promises run after it. result
   gets the completion value (undefined after an exception); it lives until the next call into
   the engine unless kept. Kept values live as long as the engine. */
bool js_host_run(js_t *js, const char *source, uint32_t length, const char *name, uint32_t line,
                 value_t *result, char *error, uint32_t error_capacity);
bool js_host_call(js_t *js, value_t f, value_t self, int argc, value_t *argv, value_t *result,
                  char *error, uint32_t error_capacity);
/* The text of an exception such as "TypeError: x is not a function (page.html:12:5)" */
void js_describe(js_t *js, value_t e, char *error, uint32_t capacity);
uint32_t js_host_keep(js_t *js, value_t v); /* an index for js_host_kept, UINT32_MAX when full */
value_t js_host_kept(js_t *js, uint32_t index);
uint32_t collection_size(object_t *o); /* of a Map or Set */
bool collection_next(object_t *o, uint32_t *position, value_t *key, value_t *value);
const uint8_t *array_buffer_data(object_t *o, uint32_t *length);           /* 0 when detached */
value_t array_buffer_from(js_t *js, const uint8_t *data, uint32_t length); /* a new one */
void promise_report_unhandled(js_t *js);
value_t get_substitution(js_t *js, value_t matched, value_t str, uint32_t position,
                         value_t captures, value_t groups, value_t replacement);

/* Builders of built-ins */
object_t *make_constructor(js_t *js, const char *name, native_t call, int length, object_t *proto,
                           object_t *ctor_proto);
value_t arg(int argc, value_t *argv, int i);

/* Unicode tables, read by the host from a file; 0 while there are none */
uint32_t unicode_upper(uint32_t c, uint32_t *out);
uint32_t unicode_lower(uint32_t c, uint32_t *out);
bool unicode_id_start(uint32_t c);
bool unicode_id_continue(uint32_t c);
bool unicode_space(uint32_t c);
bool unicode_property(uint32_t c, int property);
uint32_t unicode_fold(uint32_t c);
int unicode_property_find(const char *name, uint32_t length);
uint32_t unicode_property_ranges(int property, const uint32_t **ranges);

static inline uint32_t cstring_length(const char *s)
{
    uint32_t n = 0;
    while (s[n])
        ++n;
    return n;
}

/* UTF-8 */
uint32_t utf8_decode(const uint8_t *text, uint32_t length, uint32_t *at);
uint32_t utf8_encode(uint32_t c, char *out);

#endif
