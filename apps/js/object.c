#include "js/engine.h"

/* Objects keep their indexed properties in a dense array of elements while they can, and the
   others in a table in the order they came, with a hash once there are more than a few. The
   internal methods follow the standard; classes with exotic behaviour hook into them through
   class_ops. */

class_ops_t class_ops[CLASS_COUNT];

#define LINEAR_LIMIT 8u   /* entries searched without a hash */
#define ELEMENT_GAP 1024u /* how far past the end an index may go and stay dense */

/* Keys */

static uint32_t key_hash(key_t k)
{
    if (is_string(k))
        return string_of(k)->hash; /* atoms have theirs */
    uint32_t x = (uint32_t)k ^ (uint32_t)(k >> 32);
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    return x;
}

/* The properties table */

#define ENTRIES(p) ((entry_t *)(void *)((p) + 1))
#define FIRST_CAPACITY 4u

static uint32_t props_bytes(uint32_t capacity)
{
    return (uint32_t)sizeof(props_t) + capacity * (uint32_t)sizeof(entry_t);
}

static props_t *props_make(js_t *js, object_t *o)
{
    if (o->props)
        return o->props;
    props_t *p = gc_block(js, props_bytes(FIRST_CAPACITY));
    if (!p)
        return 0;
    memset(p, 0, sizeof(*p));
    p->capacity = FIRST_CAPACITY;
    o->props = p;
    return p;
}

static void props_free(js_t *js, props_t *p)
{
    if (!p)
        return;
    gc_block_free(js, p->hash, p->slots * (uint32_t)sizeof(uint32_t));
    gc_block_free(js, p, props_bytes(p->capacity));
}

/* After a collection: a table that stopped growing gives back the room it does not use */
void props_trim(js_t *js, object_t *o)
{
    props_t *p = o->props;
    if (!p || p->capacity - p->count < 2u)
        return;
    uint32_t capacity = p->count > 1 ? p->count : 1;
    if (gc_block_shrink(js, p, props_bytes(p->capacity), props_bytes(capacity)))
        p->capacity = capacity;
}

static void hash_insert(props_t *p, uint32_t index)
{
    uint32_t mask = p->slots - 1, at = key_hash(ENTRIES(p)[index].key) & mask;
    while (p->hash[at])
        at = (at + 1) & mask;
    p->hash[at] = index + 1;
}

static bool hash_rebuild(js_t *js, props_t *p, uint32_t slots)
{
    uint32_t *fresh = gc_block(js, slots * (uint32_t)sizeof(uint32_t));
    if (!fresh)
        return false;
    gc_block_free(js, p->hash, p->slots * (uint32_t)sizeof(uint32_t));
    memset(fresh, 0, slots * sizeof(uint32_t));
    p->hash = fresh;
    p->slots = slots;
    for (uint32_t i = 0; i < p->count; ++i)
        if (ENTRIES(p)[i].key != V_HOLE)
            hash_insert(p, i);
    return true;
}

/* Squeezes out deleted entries, keeping the order */
static void props_compact(js_t *js, props_t *p)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < p->count; ++i)
        if (ENTRIES(p)[i].key != V_HOLE)
            ENTRIES(p)[n++] = ENTRIES(p)[i];
    p->count = n;
    if (p->slots)
        hash_rebuild(js, p, p->slots);
}

entry_t *prop_find(js_t *js, object_t *o, key_t key)
{
    /* A closure has no properties of its own until one of its first three is used or any
       other is added, so their order stays as in other engines */
    if ((o->flags & OBJECT_LAZY) && (key == js->names[A_length] || key == js->names[A_name] ||
                                     key == js->names[A_prototype]))
        function_materialize(js, o);
    props_t *p = o->props;
    if (!p)
        return 0;
    if (!p->slots)
    {
        for (uint32_t i = 0; i < p->count; ++i)
            if (ENTRIES(p)[i].key == key)
                return &ENTRIES(p)[i];
        return 0;
    }
    uint32_t mask = p->slots - 1, at = key_hash(key) & mask;
    for (;;)
    {
        uint32_t index = p->hash[at];
        if (!index)
            return 0;
        if (ENTRIES(p)[index - 1].key == key)
            return &ENTRIES(p)[index - 1];
        at = (at + 1) & mask;
    }
}

entry_t *prop_add(js_t *js, object_t *o, key_t key, value_t v, uint32_t flags)
{
    if (o->flags & OBJECT_LAZY)
        function_materialize(js, o);
    props_t *p = props_make(js, o);
    if (!p)
        return 0;
    if (p->count == p->capacity)
    {
        if (p->count > 2 * p->live + 8)
            props_compact(js, p);
        if (p->count == p->capacity)
        {
            uint32_t capacity = p->capacity < FIRST_CAPACITY ? FIRST_CAPACITY : p->capacity * 2;
            props_t *larger = gc_block_resize(js, p, props_bytes(p->capacity), props_bytes(capacity));
            if (!larger)
                return 0;
            o->props = p = larger;
            p->capacity = capacity;
        }
    }
    uint32_t index = p->count++;
    ENTRIES(p)[index] = (entry_t){key, v, flags};
    ++p->live;
    if (p->slots)
    {
        if (p->count * 2 > p->slots)
        {
            if (!hash_rebuild(js, p, p->slots * 2))
                return 0;
        }
        else
            hash_insert(p, index);
    }
    else if (p->count > LINEAR_LIMIT && !hash_rebuild(js, p, 32))
        return 0;
    if (key_is_index(key))
        o->flags |= OBJECT_SPARSE;
    return &ENTRIES(p)[index];
}

void prop_remove(js_t *js, object_t *o, entry_t *e)
{
    (void)js;
    e->key = V_HOLE;
    e->value = V_UNDEFINED;
    e->flags = 0;
    --o->props->live;
}

/* Elements */

static bool elements_reserve(js_t *js, object_t *o, uint32_t count)
{
    if (count <= o->element_capacity)
        return true;
    uint32_t capacity = o->element_capacity ? o->element_capacity : 4;
    while (capacity < count)
        capacity = capacity < 0x10000000u ? capacity * 2 : count;
    value_t *larger =
        gc_block_resize(js, o->elements, o->element_capacity * (uint32_t)sizeof(value_t),
                        capacity * (uint32_t)sizeof(value_t));
    if (!larger)
        return false;
    o->elements = larger;
    o->element_capacity = capacity;
    return true;
}

/* Whether an index can go into the dense elements */
static bool dense_fits(object_t *o, uint32_t index)
{
    return index < o->element_count + ELEMENT_GAP && index < 0x1000000u &&
           (index < 64 || index < o->element_count * 2 + 64);
}

static bool element_put(js_t *js, object_t *o, uint32_t index, value_t v)
{
    if (index >= o->element_count)
    {
        if (!elements_reserve(js, o, index + 1))
            return false;
        for (uint32_t i = o->element_count; i < index; ++i)
            o->elements[i] = V_HOLE;
        o->element_count = index + 1;
    }
    o->elements[index] = v;
    return true;
}

static uint32_t element_flags(const object_t *o)
{
    return o->spare[0] ? o->spare[0] : PROP_DEFAULT;
}

bool array_simple(object_t *o)
{
    return class_of(o) == CLASS_ARRAY && !(o->flags & OBJECT_SPARSE) &&
           o->element_count == o->length && element_flags(o) == PROP_DEFAULT;
}

bool array_dense(object_t *o)
{
    if (!array_simple(o))
        return false;
    for (uint32_t i = 0; i < o->element_count; ++i)
        if (o->elements[i] == V_HOLE)
            return false;
    return true;
}

/* Own properties: where they are */

enum
{
    SLOT_NONE,
    SLOT_ELEMENT,
    SLOT_ENTRY,
    SLOT_VIRTUAL /* computed: the length of arrays, characters of String objects */
};

typedef struct
{
    int kind;
    value_t *value; /* SLOT_ELEMENT and SLOT_ENTRY */
    entry_t *entry;
    value_t computed;
    uint32_t flags;
} slot_t;

static int own_slot(js_t *js, object_t *o, key_t key, slot_t *s)
{
    s->kind = SLOT_NONE;
    object_class_t c = class_of(o);
    if (key_is_index(key))
    {
        uint32_t index = key_index(key);
        if (c == CLASS_STRING)
        {
            value_t text = ((wrapper_t *)o)->value;
            if (index < str_length(text))
            {
                string_t *f = str_flat(js, text);
                if (!f)
                    return -1;
                uint16_t unit = str_at(f, index);
                s->kind = SLOT_VIRTUAL;
                s->computed = str_wide(js, &unit, 1);
                s->flags = PROP_ENUMERABLE;
                return s->computed == V_EXCEPTION ? -1 : 1;
            }
        }
        if (index < o->element_count && o->elements[index] != V_HOLE)
        {
            s->kind = SLOT_ELEMENT;
            s->value = &o->elements[index];
            s->flags = element_flags(o);
            return 1;
        }
        if (!(o->flags & OBJECT_SPARSE))
            return 0;
    }
    else if (key == js->names[A_length])
    {
        if (c == CLASS_ARRAY)
        {
            s->kind = SLOT_VIRTUAL;
            s->computed = v_number(num_from_uint(o->length));
            s->flags = (o->flags & OBJECT_FROZEN_LENGTH) ? 0 : PROP_WRITABLE;
            return 1;
        }
        if (c == CLASS_STRING)
        {
            s->kind = SLOT_VIRTUAL;
            s->computed = v_int((int32_t)str_length(((wrapper_t *)o)->value));
            s->flags = 0;
            return 1;
        }
    }
    entry_t *e = prop_find(js, o, key);
    if (!e)
        return 0;
    s->kind = SLOT_ENTRY;
    s->entry = e;
    s->value = &e->value;
    s->flags = e->flags;
    return 1;
}

static void slot_descriptor(const slot_t *s, descriptor_t *d)
{
    value_t v = s->kind == SLOT_VIRTUAL ? s->computed : *s->value;
    d->enumerable = (s->flags & PROP_ENUMERABLE) != 0;
    d->configurable = (s->flags & PROP_CONFIGURABLE) != 0;
    if (s->flags & PROP_ACCESSOR)
    {
        accessor_t *a = pointer_of(v);
        d->get = a->get;
        d->set = a->set;
        d->value = V_NONE;
        d->writable = -1;
    }
    else
    {
        d->value = v;
        d->writable = (s->flags & PROP_WRITABLE) != 0;
        d->get = d->set = V_NONE;
    }
}

void descriptor_clear(descriptor_t *d)
{
    d->value = d->get = d->set = V_NONE;
    d->writable = d->enumerable = d->configurable = -1;
}

static bool is_accessor_descriptor(const descriptor_t *d)
{
    return d->get != V_NONE || d->set != V_NONE;
}

static bool is_data_descriptor(const descriptor_t *d)
{
    return d->value != V_NONE || d->writable != -1;
}

/* Ordinary internal methods */

int ordinary_get_own(js_t *js, object_t *o, key_t key, descriptor_t *d)
{
    slot_t s;
    int found = own_slot(js, o, key, &s);
    if (found <= 0)
        return found;
    slot_descriptor(&s, d);
    return 1;
}

static accessor_t *accessor_new(js_t *js, value_t get, value_t set)
{
    accessor_t *a = gc_alloc(js, CELL_ACCESSOR, sizeof(accessor_t));
    if (!a)
        return 0;
    a->get = get;
    a->set = set;
    return a;
}

static int fail(js_t *js, bool throw_on_fail, key_t key, const char *what)
{
    if (!throw_on_fail)
        return 0;
    js_throw_error(js, ERR_TYPE, "Cannot %s property '%k'", what, key);
    return -1;
}

/* Puts a new or changed property where it belongs */
static int store(js_t *js, object_t *o, key_t key, value_t v, uint32_t flags)
{
    if (key_is_index(key) && class_of(o) != CLASS_STRING)
    {
        uint32_t index = key_index(key);
        if (flags == element_flags(o) && dense_fits(o, index) &&
            !(index < o->element_count ? 0 : 0))
        {
            entry_t *old = (o->flags & OBJECT_SPARSE) ? prop_find(js, o, key) : 0;
            if (old)
                prop_remove(js, o, old);
            return element_put(js, o, index, v) ? 1 : (js_throw_memory(js), -1);
        }
        if (index < o->element_count)
            o->elements[index] = V_HOLE;
    }
    entry_t *e = prop_find(js, o, key);
    if (e)
    {
        e->value = v;
        e->flags = flags;
        return 1;
    }
    return prop_add(js, o, key, v, flags) ? 1 : (js_throw_memory(js), -1);
}

static int array_set_length(js_t *js, object_t *o, const descriptor_t *d, bool throw_on_fail);

/* ValidateAndApplyPropertyDescriptor */
int ordinary_define_own(js_t *js, object_t *o, key_t key, const descriptor_t *d, bool throw_on_fail)
{
    if (class_of(o) == CLASS_ARRAY)
    {
        if (key == js->names[A_length])
            return array_set_length(js, o, d, throw_on_fail);
        if (key_is_index(key) && key_index(key) >= o->length && (o->flags & OBJECT_FROZEN_LENGTH))
            return fail(js, throw_on_fail, key, "define");
    }
    slot_t s;
    int found = own_slot(js, o, key, &s);
    if (found < 0)
        return -1;
    if (!found)
    {
        if (!(o->flags & OBJECT_EXTENSIBLE))
            return fail(js, throw_on_fail, key, "define");
        uint32_t flags = (d->enumerable == 1 ? PROP_ENUMERABLE : 0) |
                         (d->configurable == 1 ? PROP_CONFIGURABLE : 0);
        value_t v;
        if (is_accessor_descriptor(d))
        {
            accessor_t *a = accessor_new(js, d->get == V_NONE ? V_UNDEFINED : d->get,
                                         d->set == V_NONE ? V_UNDEFINED : d->set);
            if (!a)
                return js_throw_memory(js), -1;
            v = v_cell(a);
            flags |= PROP_ACCESSOR;
        }
        else
        {
            v = d->value == V_NONE ? V_UNDEFINED : d->value;
            if (d->writable == 1)
                flags |= PROP_WRITABLE;
        }
        if (store(js, o, key, v, flags) < 0)
            return -1;
        if (class_of(o) == CLASS_ARRAY && key_is_index(key) && key_index(key) >= o->length)
            o->length = key_index(key) + 1;
        return 1;
    }
    descriptor_t current;
    slot_descriptor(&s, &current);
    bool configurable = current.configurable == 1;
    if (!configurable)
    {
        if (d->configurable == 1)
            return fail(js, throw_on_fail, key, "redefine");
        if (d->enumerable != -1 && d->enumerable != current.enumerable)
            return fail(js, throw_on_fail, key, "redefine");
        bool current_accessor = (s.flags & PROP_ACCESSOR) != 0;
        if ((current_accessor && is_data_descriptor(d)) ||
            (!current_accessor && is_accessor_descriptor(d)))
            return fail(js, throw_on_fail, key, "redefine");
        if (current_accessor)
        {
            if ((d->get != V_NONE && !js_same_value(js, d->get, current.get)) ||
                (d->set != V_NONE && !js_same_value(js, d->set, current.set)))
                return fail(js, throw_on_fail, key, "redefine");
            return 1;
        }
        if (current.writable != 1)
        {
            if (d->writable == 1)
                return fail(js, throw_on_fail, key, "redefine");
            if (d->value != V_NONE && !js_same_value(js, d->value, current.value))
                return fail(js, throw_on_fail, key, "assign to read only");
            return 1;
        }
    }
    if (s.kind == SLOT_VIRTUAL)
        return fail(js, throw_on_fail, key, "redefine");
    /* The new state from the old one and the descriptor */
    uint32_t flags = s.flags & (PROP_ENUMERABLE | PROP_CONFIGURABLE);
    if (d->enumerable != -1)
        flags = d->enumerable ? flags | PROP_ENUMERABLE : flags & ~(uint32_t)PROP_ENUMERABLE;
    if (d->configurable != -1)
        flags = d->configurable ? flags | PROP_CONFIGURABLE : flags & ~(uint32_t)PROP_CONFIGURABLE;
    value_t v;
    if (is_accessor_descriptor(d) || (!is_data_descriptor(d) && (s.flags & PROP_ACCESSOR)))
    {
        value_t get = V_UNDEFINED, set = V_UNDEFINED;
        if (s.flags & PROP_ACCESSOR)
        {
            get = current.get;
            set = current.set;
        }
        if (d->get != V_NONE)
            get = d->get;
        if (d->set != V_NONE)
            set = d->set;
        accessor_t *a = accessor_new(js, get, set);
        if (!a)
            return js_throw_memory(js), -1;
        v = v_cell(a);
        flags |= PROP_ACCESSOR;
    }
    else
    {
        bool was_data = !(s.flags & PROP_ACCESSOR);
        v = d->value != V_NONE ? d->value : was_data ? *s.value : V_UNDEFINED;
        bool writable =
            d->writable != -1 ? d->writable == 1 : was_data && (s.flags & PROP_WRITABLE);
        if (writable)
            flags |= PROP_WRITABLE;
    }
    if (s.kind == SLOT_ELEMENT && flags == element_flags(o))
    {
        *s.value = v;
        return 1;
    }
    if (s.kind == SLOT_ENTRY && !(key_is_index(key) && flags == element_flags(o)))
    {
        s.entry->value = v;
        s.entry->flags = flags;
        return 1;
    }
    return store(js, o, key, v, flags) < 0 ? -1 : 1;
}

/* ArraySetLength */
static int array_set_length(js_t *js, object_t *o, const descriptor_t *d, bool throw_on_fail)
{
    if (is_accessor_descriptor(d) || d->configurable == 1 || d->enumerable == 1)
        return fail(js, throw_on_fail, js->names[A_length], "redefine");
    uint32_t length = o->length;
    if (d->value != V_NONE)
    {
        uint32_t wanted;
        num_t number;
        if (js_to_uint32(js, d->value, &wanted) < 0 || js_to_number(js, d->value, &number) < 0)
            return -1;
        if (!num_equal(num_from_uint(wanted), number))
        {
            js_throw_error(js, ERR_RANGE, "Invalid array length");
            return -1;
        }
        length = wanted;
    }
    bool frozen = (o->flags & OBJECT_FROZEN_LENGTH) != 0;
    if (frozen)
    {
        if (d->writable == 1 || length != o->length)
            return fail(js, throw_on_fail, js->names[A_length], "assign to read only");
        return 1;
    }
    if (length < o->length)
    {
        /* Delete from the end; a property that cannot go stops it */
        if (o->flags & OBJECT_SPARSE)
        {
            uint32_t keep = length;
            props_t *p = o->props;
            for (uint32_t i = 0; p && i < p->count; ++i)
            {
                entry_t *e = &ENTRIES(p)[i];
                if (key_is_index(e->key) && key_index(e->key) >= length &&
                    !(e->flags & PROP_CONFIGURABLE) && key_index(e->key) + 1 > keep)
                    keep = key_index(e->key) + 1;
            }
            if (element_flags(o) & PROP_CONFIGURABLE)
                ;
            else if (o->element_count > keep)
                for (uint32_t i = o->element_count; i-- > keep;)
                    if (o->elements[i] != V_HOLE)
                    {
                        keep = i + 1;
                        break;
                    }
            for (uint32_t i = 0; p && i < p->count; ++i)
            {
                entry_t *e = &ENTRIES(p)[i];
                if (key_is_index(e->key) && key_index(e->key) >= keep)
                    prop_remove(js, o, e);
            }
            if (o->element_count > keep)
                o->element_count = keep;
            o->length = keep;
            if (keep != length)
            {
                if (d->writable == 0)
                    o->flags |= OBJECT_FROZEN_LENGTH;
                return fail(js, throw_on_fail, js->names[A_length], "delete");
            }
        }
        else if (!(element_flags(o) & PROP_CONFIGURABLE))
        {
            uint32_t keep = length;
            for (uint32_t i = o->element_count; i-- > length;)
                if (o->elements[i] != V_HOLE)
                {
                    keep = i + 1;
                    break;
                }
            if (keep != length)
            {
                o->length = keep;
                if (d->writable == 0)
                    o->flags |= OBJECT_FROZEN_LENGTH;
                return fail(js, throw_on_fail, js->names[A_length], "delete");
            }
        }
        if (o->element_count > length)
            o->element_count = length;
    }
    o->length = length;
    if (d->writable == 0)
        o->flags |= OBJECT_FROZEN_LENGTH;
    return 1;
}

int ordinary_has(js_t *js, object_t *o, key_t key)
{
    for (;;)
    {
        const exotic_t *x = class_ops[class_of(o)].exotic;
        if (x && x->has)
            return x->has(js, o, key);
        slot_t s;
        int found = own_slot(js, o, key, &s);
        if (found)
            return found;
        if (!o->proto)
            return 0;
        o = o->proto;
    }
}

static value_t call_getter(js_t *js, value_t accessor, value_t receiver)
{
    accessor_t *a = pointer_of(accessor);
    if (is_undefined(a->get))
        return V_UNDEFINED;
    return js_call(js, a->get, receiver, 0, 0);
}

value_t ordinary_get(js_t *js, object_t *o, key_t key, value_t receiver)
{
    for (;;)
    {
        slot_t s;
        int found = own_slot(js, o, key, &s);
        if (found < 0)
            return V_EXCEPTION;
        if (found)
        {
            value_t v = s.kind == SLOT_VIRTUAL ? s.computed : *s.value;
            return (s.flags & PROP_ACCESSOR) ? call_getter(js, v, receiver) : v;
        }
        o = o->proto;
        if (!o)
            return V_UNDEFINED;
        const exotic_t *x = class_ops[class_of(o)].exotic;
        if (x && x->get)
            return x->get(js, o, key, receiver);
    }
}

/* OrdinarySet, with the common case of writing an own data property fast */
int ordinary_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict)
{
    object_t *holder = o;
    slot_t s;
    int found;
    for (;;)
    {
        found = own_slot(js, holder, key, &s);
        if (found < 0)
            return -1;
        if (found)
            break;
        holder = holder->proto;
        if (!holder)
            break;
        const exotic_t *x = class_ops[class_of(holder)].exotic;
        if (x && x->set)
            return x->set(js, holder, key, v, receiver, strict);
    }
    if (found && (s.flags & PROP_ACCESSOR))
    {
        accessor_t *a = pointer_of(s.kind == SLOT_VIRTUAL ? s.computed : *s.value);
        if (is_undefined(a->set))
            return fail(js, strict, key, "set getter-only");
        value_t args[1] = {v};
        return js_call(js, a->set, receiver, 1, args) == V_EXCEPTION ? -1 : 1;
    }
    if (found && !(s.flags & PROP_WRITABLE))
        return fail(js, strict, key, "assign to read only");
    if (!is_object(receiver))
        return fail(js, strict, key, "create");
    object_t *r = object_of(receiver);
    if (r == holder && found && s.kind != SLOT_VIRTUAL)
    {
        *s.value = v;
        return 1;
    }
    /* The receiver gets an own property, or its existing one changes */
    const exotic_t *rx = class_ops[class_of(r)].exotic;
    if (r != holder || (found && s.kind == SLOT_VIRTUAL))
    {
        descriptor_t existing;
        descriptor_clear(&existing);
        int has = rx && rx->get_own ? rx->get_own(js, r, key, &existing)
                                    : ordinary_get_own(js, r, key, &existing);
        if (has < 0)
            return -1;
        if (has)
        {
            if (is_accessor_descriptor(&existing) || existing.writable != 1)
                return fail(js, strict, key, "assign to read only");
            descriptor_t d;
            descriptor_clear(&d);
            d.value = v;
            return rx && rx->define_own ? rx->define_own(js, r, key, &d, strict)
                                        : ordinary_define_own(js, r, key, &d, strict);
        }
    }
    if (!rx && class_of(r) != CLASS_ARRAY && (r->flags & OBJECT_EXTENSIBLE) && !key_is_index(key))
        return prop_add(js, r, key, v, PROP_DEFAULT) ? 1 : (js_throw_memory(js), -1);
    descriptor_t d = {v, V_NONE, V_NONE, 1, 1, 1};
    return rx && rx->define_own ? rx->define_own(js, r, key, &d, strict)
                                : ordinary_define_own(js, r, key, &d, strict);
}

int ordinary_delete(js_t *js, object_t *o, key_t key, bool strict)
{
    slot_t s;
    int found = own_slot(js, o, key, &s);
    if (found <= 0)
        return found < 0 ? -1 : 1;
    if (!(s.flags & PROP_CONFIGURABLE) || s.kind == SLOT_VIRTUAL)
        return fail(js, strict, key, "delete");
    if (s.kind == SLOT_ELEMENT)
    {
        *s.value = V_HOLE;
        uint32_t index = key_index(key);
        if (index + 1 == o->element_count)
            while (o->element_count && o->elements[o->element_count - 1] == V_HOLE)
                --o->element_count;
    }
    else
        prop_remove(js, o, s.entry);
    return 1;
}

static int compare_keys(const void *a, const void *b)
{
    uint32_t x = key_index(*(const key_t *)a), y = key_index(*(const key_t *)b);
    return x < y ? -1 : x > y ? 1 : 0;
}

static void sort_indices(key_t *keys, uint32_t n)
{
    /* Shell sort: the sparse indices are few */
    for (uint32_t gap = n / 2; gap; gap /= 2)
        for (uint32_t i = gap; i < n; ++i)
            for (uint32_t j = i; j >= gap && compare_keys(&keys[j - gap], &keys[j]) > 0; j -= gap)
            {
                key_t t = keys[j];
                keys[j] = keys[j - gap];
                keys[j - gap] = t;
            }
}

value_t ordinary_own_keys(js_t *js, object_t *o)
{
    if (o->flags & OBJECT_LAZY)
        function_materialize(js, o);
    value_t result = array_new(js, 0);
    if (result == V_EXCEPTION)
        return result;
    object_t *a = object_of(result);
    uint32_t n = 0;
    /* Indices: string characters, elements, sparse ones sorted */
    if (class_of(o) == CLASS_STRING)
        for (uint32_t i = 0; i < str_length(((wrapper_t *)o)->value); ++i)
            if (!element_put(js, a, n++, key_from_index(i)))
                return js_throw_memory(js);
    for (uint32_t i = 0; i < o->element_count; ++i)
        if (o->elements[i] != V_HOLE && !element_put(js, a, n++, key_from_index(i)))
            return js_throw_memory(js);
    props_t *p = o->props;
    if (p && (o->flags & OBJECT_SPARSE))
    {
        uint32_t first = n;
        for (uint32_t i = 0; i < p->count; ++i)
            if (key_is_index(ENTRIES(p)[i].key) && !element_put(js, a, n++, ENTRIES(p)[i].key))
                return js_throw_memory(js);
        if (n > first && o->element_count)
            sort_indices(a->elements, n); /* mixed with the dense ones */
        else
            sort_indices(a->elements + first, n - first);
    }
    if (class_of(o) == CLASS_ARRAY || class_of(o) == CLASS_STRING)
        if (!element_put(js, a, n++, js->names[A_length]))
            return js_throw_memory(js);
    for (int pass = 0; pass < 2 && p; ++pass)
        for (uint32_t i = 0; i < p->count; ++i)
        {
            key_t k = ENTRIES(p)[i].key;
            if (k == V_HOLE || key_is_index(k) || is_symbol(k) != (pass == 1))
                continue;
            if (is_symbol(k) && (((symbol_t *)pointer_of(k))->cell.bits & 1))
                continue; /* private names */
            if (!element_put(js, a, n++, k))
                return js_throw_memory(js);
        }
    a->length = n;
    /* The keys as values: indices become strings */
    for (uint32_t i = 0; i < n; ++i)
        if (key_is_index(a->elements[i]))
        {
            value_t s = key_to_value(js, a->elements[i]);
            if (s == V_EXCEPTION)
                return s;
            a->elements[i] = s;
        }
    return result;
}

/* Dispatch of the internal methods */

value_t obj_get_prototype(js_t *js, object_t *o)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->get_proto)
        return x->get_proto(js, o);
    return o->proto ? v_object(o->proto) : V_NULL;
}

int obj_set_prototype(js_t *js, object_t *o, value_t proto)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->set_proto)
        return x->set_proto(js, o, proto);
    object_t *p = is_object(proto) ? object_of(proto) : 0;
    if (p == o->proto)
        return 1;
    if (!(o->flags & OBJECT_EXTENSIBLE) || (o->flags & OBJECT_IMMUTABLE_PROTO))
        return 0;
    for (object_t *q = p; q; q = q->proto)
    {
        if (q == o)
            return 0;
        if (class_ops[class_of(q)].exotic && class_ops[class_of(q)].exotic->get_proto)
            break; /* a proxy ends the search */
    }
    o->proto = p;
    return 1;
}

int obj_is_extensible(js_t *js, object_t *o)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->is_extensible)
        return x->is_extensible(js, o);
    return (o->flags & OBJECT_EXTENSIBLE) != 0;
}

int obj_prevent_extensions(js_t *js, object_t *o)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->prevent_extensions)
        return x->prevent_extensions(js, o);
    o->flags &= (uint16_t)~OBJECT_EXTENSIBLE;
    return 1;
}

int obj_get_own_property(js_t *js, object_t *o, key_t key, descriptor_t *d)
{
    descriptor_clear(d);
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->get_own)
        return x->get_own(js, o, key, d);
    return ordinary_get_own(js, o, key, d);
}

int obj_define_own_property(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                            bool throw_on_fail)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->define_own)
        return x->define_own(js, o, key, d, throw_on_fail);
    return ordinary_define_own(js, o, key, d, throw_on_fail);
}

int obj_has_property(js_t *js, object_t *o, key_t key)
{
    return ordinary_has(js, o, key);
}

value_t obj_get(js_t *js, object_t *o, key_t key, value_t receiver)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->get)
        return x->get(js, o, key, receiver);
    return ordinary_get(js, o, key, receiver);
}

int obj_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->set)
        return x->set(js, o, key, v, receiver, strict);
    return ordinary_set(js, o, key, v, receiver, strict);
}

int obj_delete(js_t *js, object_t *o, key_t key, bool strict)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->remove)
        return x->remove(js, o, key, strict);
    return ordinary_delete(js, o, key, strict);
}

value_t obj_own_keys(js_t *js, object_t *o)
{
    const exotic_t *x = class_ops[class_of(o)].exotic;
    if (x && x->own_keys)
        return x->own_keys(js, o);
    return ordinary_own_keys(js, o);
}

/* Creation */

object_t *object_new(js_t *js, object_t *proto, object_class_t class, uint32_t size)
{
    if (size < sizeof(object_t))
        size = sizeof(object_t);
    object_t *o = gc_alloc(js, CELL_OBJECT, size);
    if (!o)
        return 0;
    o->cell.bits = (uint16_t)class;
    o->flags = OBJECT_EXTENSIBLE;
    o->proto = proto;
    return o;
}

value_t object_plain(js_t *js)
{
    object_t *o = object_new(js, js->protos[PROTO_OBJECT], CLASS_OBJECT, sizeof(object_t));
    return o ? v_object(o) : js_throw_memory(js);
}

value_t array_new(js_t *js, uint32_t length)
{
    object_t *o = object_new(js, js->protos[PROTO_ARRAY], CLASS_ARRAY, sizeof(object_t));
    if (!o)
        return js_throw_memory(js);
    o->length = length;
    if (length && length <= 1024)
    {
        if (!elements_reserve(js, o, length))
            return js_throw_memory(js);
    }
    return v_object(o);
}

value_t array_from(js_t *js, const value_t *values, uint32_t count)
{
    value_t a = array_new(js, 0);
    if (a == V_EXCEPTION)
        return a;
    object_t *o = object_of(a);
    if (count && !elements_reserve(js, o, count))
        return js_throw_memory(js);
    for (uint32_t i = 0; i < count; ++i)
        o->elements[i] = values[i];
    o->element_count = o->length = count;
    return a;
}

bool array_push(js_t *js, value_t array, value_t v)
{
    object_t *o = object_of(array);
    if (o->element_count == o->length && !(o->flags & OBJECT_SPARSE) &&
        element_flags(o) == PROP_DEFAULT && o->length < 0xFFFFFFFEu)
    {
        if (!element_put(js, o, o->length, v))
            return false;
        o->length++;
        return true;
    }
    descriptor_t d = {v, V_NONE, V_NONE, 1, 1, 1};
    return ordinary_define_own(js, o, key_from_index(o->length), &d, true) > 0;
}

/* Helpers */

void js_define(js_t *js, object_t *o, key_t key, value_t v, uint32_t flags)
{
    store(js, o, key, v, flags);
}

void js_define_accessor(js_t *js, object_t *o, key_t key, value_t get, value_t set, uint32_t flags)
{
    accessor_t *a = accessor_new(js, get, set);
    if (a)
        store(js, o, key, v_cell(a), flags | PROP_ACCESSOR);
}

int js_create_data(js_t *js, object_t *o, key_t key, value_t v)
{
    if (!class_ops[class_of(o)].exotic && class_of(o) != CLASS_ARRAY &&
        (o->flags & OBJECT_EXTENSIBLE))
    {
        entry_t *e = key_is_index(key) ? 0 : prop_find(js, o, key);
        if (!key_is_index(key))
        {
            if (e)
            {
                if (!(e->flags & PROP_CONFIGURABLE) && (e->flags & PROP_DEFAULT) != PROP_DEFAULT)
                    return 0;
                e->value = v;
                e->flags = PROP_DEFAULT;
                return 1;
            }
            return prop_add(js, o, key, v, PROP_DEFAULT) ? 1 : (js_throw_memory(js), -1);
        }
    }
    descriptor_t d = {v, V_NONE, V_NONE, 1, 1, 1};
    return obj_define_own_property(js, o, key, &d, false);
}

static object_t *primitive_proto(js_t *js, value_t v)
{
    if (is_number(v))
        return js->protos[PROTO_NUMBER];
    if (is_string(v))
        return js->protos[PROTO_STRING];
    if (is_bool(v))
        return js->protos[PROTO_BOOLEAN];
    if (is_symbol(v))
        return js->protos[PROTO_SYMBOL];
    if (is_bigint(v))
        return js->protos[PROTO_BIGINT];
    return 0;
}

value_t js_get(js_t *js, value_t target, key_t key)
{
    if (is_object(target))
        return obj_get(js, object_of(target), key, target);
    if (is_string(target))
    {
        if (key_is_index(key))
        {
            uint32_t index = key_index(key);
            if (index < str_length(target))
            {
                string_t *f = str_flat(js, target);
                if (!f)
                    return js_throw_memory(js);
                uint16_t unit = str_at(f, index);
                return str_wide(js, &unit, 1);
            }
        }
        else if (key == js->names[A_length])
            return v_int((int32_t)str_length(target));
    }
    object_t *proto = primitive_proto(js, target);
    if (!proto)
        return js_throw_error(js, ERR_TYPE, "Cannot read properties of %v (reading '%k')", target,
                              key);
    return obj_get(js, proto, key, target);
}

value_t js_get_index(js_t *js, value_t target, uint32_t index)
{
    if (is_object(target))
    {
        object_t *o = object_of(target);
        if (index < o->element_count && o->elements[index] != V_HOLE &&
            !class_ops[class_of(o)].exotic && !(element_flags(o) & PROP_ACCESSOR))
            return o->elements[index];
    }
    return js_get(js, target, key_from_index(index));
}

int js_set(js_t *js, value_t target, key_t key, value_t v, bool strict)
{
    if (is_object(target))
        return obj_set(js, object_of(target), key, v, target, strict);
    object_t *proto = primitive_proto(js, target);
    if (!proto)
    {
        js_throw_error(js, ERR_TYPE, "Cannot set properties of %v (setting '%k')", target, key);
        return -1;
    }
    if (is_string(target) &&
        ((key_is_index(key) && key_index(key) < str_length(target)) || key == js->names[A_length]))
        return fail(js, strict, key, "assign to read only");
    return obj_set(js, proto, key, v, target, strict);
}

int js_set_index(js_t *js, value_t target, uint32_t index, value_t v)
{
    return js_set(js, target, key_from_index(index), v, true);
}

value_t js_get_method(js_t *js, value_t v, key_t key)
{
    value_t f = js_get(js, v, key);
    if (f == V_EXCEPTION || is_nullish(f))
        return f == V_EXCEPTION ? f : V_UNDEFINED;
    if (!js_is_callable(f))
        return js_throw_error(js, ERR_TYPE, "%k is not a function", key);
    return f;
}

int64_t js_length_of(js_t *js, value_t o)
{
    if (is_object(o) && class_of(object_of(o)) == CLASS_ARRAY)
        return object_of(o)->length;
    value_t v = js_get(js, o, js->names[A_length]);
    if (v == V_EXCEPTION)
        return -1;
    uint64_t length;
    if (js_to_length(js, v, &length) < 0)
        return -1;
    return (int64_t)length;
}

/* The collector */

uint32_t object_size(const object_t *o)
{
    return o->cell.size;
}

void object_mark(js_t *js, object_t *o)
{
    gc_mark_cell(js, (cell_t *)o->proto);
    props_t *p = o->props;
    if (p)
        for (uint32_t i = 0; i < p->count; ++i)
        {
            gc_mark_value(js, ENTRIES(p)[i].key);
            gc_mark_value(js, ENTRIES(p)[i].value);
        }
    for (uint32_t i = 0; i < o->element_count; ++i)
        gc_mark_value(js, o->elements[i]);
    switch (class_of(o))
    {
    case CLASS_FUNCTION:
    {
        function_t *f = (function_t *)o;
        gc_mark_cell(js, (cell_t *)f->code);
        if (f->upvalues && f->code)
            for (uint32_t i = 0; i < f->code->capture_count; ++i)
                gc_mark_cell(js, (cell_t *)f->upvalues[i]);
        gc_mark_cell(js, (cell_t *)f->home);
        gc_mark_value(js, f->fields);
        gc_mark_value(js, f->realm_global);
        break;
    }
    case CLASS_NATIVE:
        gc_mark_value(js, ((native_function_t *)o)->data);
        break;
    case CLASS_BOUND:
    {
        bound_function_t *b = (bound_function_t *)o;
        gc_mark_value(js, b->target);
        gc_mark_value(js, b->self);
        for (uint32_t i = 0; i < b->count; ++i)
            gc_mark_value(js, b->args[i]);
        break;
    }
    case CLASS_BOOLEAN:
    case CLASS_NUMBER:
    case CLASS_STRING:
    case CLASS_SYMBOL:
    case CLASS_BIGINT:
    case CLASS_DATE:
        gc_mark_value(js, ((wrapper_t *)o)->value);
        break;
    case CLASS_GENERATOR:
    case CLASS_ASYNC_GENERATOR:
        gc_mark_cell(js, (cell_t *)((generator_object_t *)o)->generator);
        break;
    default:
        if (class_ops[class_of(o)].mark)
            class_ops[class_of(o)].mark(js, o);
        break;
    }
}

void object_finalize(js_t *js, object_t *o)
{
    if (class_ops[class_of(o)].finalize)
        class_ops[class_of(o)].finalize(js, o);
    props_free(js, o->props);
    o->props = 0;
    gc_block_free(js, o->elements, o->element_capacity * (uint32_t)sizeof(value_t));
    o->elements = 0;
    switch (class_of(o))
    {
    case CLASS_FUNCTION:
    {
        function_t *f = (function_t *)o;
        if (f->upvalues && f->code)
            gc_block_free(js, f->upvalues, f->code->capture_count * (uint32_t)sizeof(upvalue_t *));
        break;
    }
    case CLASS_BOUND:
    {
        bound_function_t *b = (bound_function_t *)o;
        gc_block_free(js, b->args, b->count * (uint32_t)sizeof(value_t));
        break;
    }
    default:
        break;
    }
}

value_box_t *box_new(js_t *js, uint32_t count)
{
    value_box_t *b =
        gc_alloc(js, CELL_BOX, (uint32_t)sizeof(value_box_t) + count * (uint32_t)sizeof(value_t));
    if (!b)
        return 0;
    b->count = count;
    for (uint32_t i = 0; i < count; ++i)
        b->values[i] = V_UNDEFINED;
    return b;
}
