#include "js/engine.h"

/* Map, Set, WeakMap, WeakSet, WeakRef and FinalizationRegistry

   Maps and sets keep their entries in the order they were added, with deleted ones left as
   holes until the table is made compact; the iterators that are walking it then move to the
   same entries in the new order. Weak tables do not mark their keys: the collector marks a
   value once its key lives, and drops the entries of dead keys before the sweep. */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

typedef struct
{
    value_t key, value; /* key V_HOLE when deleted */
    uint32_t hash;
    uint32_t next; /* the next entry of the bucket + 1; 0 at the end */
} slot_t;

typedef struct map_iterator map_iterator_t;

typedef struct
{
    object_t object;
    object_t *next_weak; /* weak ones in js->weak_containers while marking */
    slot_t *slots;
    uint32_t count, live, capacity;
    uint32_t first;     /* entries before it are all holes: a Map used as a queue keeps them
                           while iterators live, and new iterators start here */
    uint32_t *buckets; /* first entry + 1 */
    uint32_t bucket_count;
    map_iterator_t *iterators;
} map_t;

/* Iterators of maps and sets: builtin iterators that their map knows */
struct map_iterator
{
    builtin_iterator_t base; /* target: the map, undefined once done */
    map_iterator_t *next;
};

#define ITERATOR_OF_MAP 1u /* flags of builtin_iterator_t */

typedef struct
{
    object_t object;
    object_t *next_weak;
    value_t target;
} weak_ref_t;

typedef struct
{
    value_t target, held, token; /* token V_UNDEFINED without one */
} cell_entry_t;

typedef struct
{
    object_t object;
    object_t *next_weak;
    value_t cleanup;
    cell_entry_t *cells;
    uint32_t count, capacity;
} registry_t;

/* Keys */

static uint32_t mix(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xFF51AFD7ED558CCDULL;
    x ^= x >> 33;
    return (uint32_t)x;
}

/* The key as kept: -0 is 0, doubles that are ints are ints, strings are flat; 0 when full */
static bool normalize(js_t *js, value_t *key, uint32_t *hash)
{
    value_t k = *key;
    if (is_double(k))
    {
        int32_t i;
        if (num_as_int(k, &i))
            k = v_int(i); /* -0 too */
    }
    if (is_string(k))
    {
        string_t *s = str_flat(js, k);
        if (!s)
            return false;
        k = v_string(s);
        *hash = str_hash(s);
    }
    else if (is_bigint(k))
    {
        bigint_t *b = pointer_of(k);
        uint64_t h = b->negative;
        for (uint32_t i = 0; i < b->count; ++i)
            h = h * 1000003u + b->limbs[i];
        *hash = mix(h);
    }
    else
        *hash = mix(k);
    *key = k;
    return true;
}

static bool same_key(js_t *js, value_t a, value_t b)
{
    if (a == b)
        return true;
    if (is_string(a) && is_string(b))
        return str_equal(js, a, b);
    if (is_bigint(a) && is_bigint(b))
        return bigint_equal(a, b);
    return false;
}

/* The table */

static map_t *map_of(js_t *js, value_t self, object_class_t class, const char *method)
{
    if (is_object(self) && class_of(object_of(self)) == class)
        return (map_t *)object_of(self);
    static const char *const names[] = {"Map", "Set", "WeakMap", "WeakSet"};
    js_throw_error(js, ERR_TYPE, "Method %s.prototype.%s called on incompatible receiver %v",
                   names[class - CLASS_MAP], method, self);
    return 0;
}

static int64_t find(js_t *js, map_t *m, value_t key, uint32_t hash)
{
    if (!m->bucket_count)
        return -1;
    for (uint32_t at = m->buckets[hash & (m->bucket_count - 1)]; at; at = m->slots[at - 1].next)
    {
        slot_t *s = &m->slots[at - 1];
        if (s->hash == hash && s->key != V_HOLE && same_key(js, s->key, key))
            return at - 1;
    }
    return -1;
}

static void link_buckets(map_t *m)
{
    memset(m->buckets, 0, m->bucket_count * sizeof(uint32_t));
    for (uint32_t i = 0; i < m->count; ++i)
    {
        slot_t *s = &m->slots[i];
        if (s->key == V_HOLE)
            continue;
        uint32_t b = s->hash & (m->bucket_count - 1);
        s->next = m->buckets[b];
        m->buckets[b] = i + 1;
    }
}

/* Drops the holes; iterators move to the same entries */
static void compact(map_t *m)
{
    for (map_iterator_t *it = m->iterators; it; it = it->next)
    {
        uint32_t before = 0;
        for (uint32_t i = 0; i < it->base.index && i < m->count; ++i)
            if (m->slots[i].key != V_HOLE)
                ++before;
        it->base.index = before;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < m->count; ++i)
        if (m->slots[i].key != V_HOLE)
            m->slots[n++] = m->slots[i];
    m->count = n;
    m->first = 0;
    if (m->bucket_count)
        link_buckets(m);
}

static bool grow(js_t *js, map_t *m)
{
    if (m->count < m->capacity)
        return true;
    if (m->live * 2 < m->count)
    {
        compact(m);
        return true;
    }
    uint32_t capacity = m->capacity ? m->capacity * 2 : 8;
    if (capacity > (1u << 24))
        return false;
    slot_t *slots = gc_block_resize(js, m->slots, m->capacity * (uint32_t)sizeof(slot_t),
                                    capacity * (uint32_t)sizeof(slot_t));
    if (!slots)
        return false;
    m->slots = slots;
    m->capacity = capacity;
    uint32_t buckets = capacity; /* one per entry */
    uint32_t *b = gc_block_resize(js, m->buckets, m->bucket_count * (uint32_t)sizeof(uint32_t),
                                  buckets * (uint32_t)sizeof(uint32_t));
    if (!b)
        return false;
    m->buckets = b;
    m->bucket_count = buckets;
    link_buckets(m);
    return true;
}

/* Adds or replaces: false when memory ran out (thrown) */
static bool map_put(js_t *js, map_t *m, value_t key, value_t value)
{
    uint32_t hash;
    if (!normalize(js, &key, &hash))
        return js_throw_memory(js), false;
    int64_t at = find(js, m, key, hash);
    if (at >= 0)
    {
        m->slots[at].value = value;
        return true;
    }
    if (!grow(js, m))
        return js_throw_memory(js), false;
    slot_t *s = &m->slots[m->count];
    s->key = key;
    s->value = value;
    s->hash = hash;
    uint32_t b = hash & (m->bucket_count - 1);
    s->next = m->buckets[b];
    m->buckets[b] = ++m->count;
    ++m->live;
    return true;
}

static void slot_unlink(map_t *m, uint32_t index)
{
    slot_t *s = &m->slots[index];
    uint32_t *link = &m->buckets[s->hash & (m->bucket_count - 1)];
    while (*link && *link != index + 1)
        link = &m->slots[*link - 1].next;
    if (*link)
        *link = s->next;
    s->key = V_HOLE;
    s->value = V_UNDEFINED;
    --m->live;
    if (index == m->first)
        while (m->first < m->count && m->slots[m->first].key == V_HOLE)
            ++m->first;
}

static bool map_remove(js_t *js, map_t *m, value_t key)
{
    uint32_t hash;
    if (!normalize(js, &key, &hash))
        return false;
    int64_t at = find(js, m, key, hash);
    if (at < 0)
        return false;
    slot_unlink(m, (uint32_t)at);
    if (!m->iterators && m->live * 4 < m->count && m->count > 16)
        compact(m);
    return true;
}

static void map_mark(js_t *js, object_t *o)
{
    map_t *m = (map_t *)o;
    for (uint32_t i = 0; i < m->count; ++i)
        if (m->slots[i].key != V_HOLE)
        {
            gc_mark_value(js, m->slots[i].key);
            gc_mark_value(js, m->slots[i].value);
        }
}

static void map_finalize(js_t *js, object_t *o)
{
    map_t *m = (map_t *)o;
    /* Iterators are newer cells, so the sweep reaches them first: none are left here */
    gc_block_free(js, m->slots, m->capacity * (uint32_t)sizeof(slot_t));
    gc_block_free(js, m->buckets, m->bucket_count * (uint32_t)sizeof(uint32_t));
    m->slots = 0;
    m->buckets = 0;
}

static void weak_container_mark(js_t *js, object_t *o)
{
    map_t *m = (map_t *)o;
    m->next_weak = js->weak_containers;
    js->weak_containers = o;
}

static bool cell_alive(value_t v)
{
    return !is_heap(v) || ((cell_t *)pointer_of(v))->mark;
}

static object_t *next_weak(object_t *o)
{
    switch (class_of(o))
    {
    case CLASS_WEAKREF:
        return ((weak_ref_t *)o)->next_weak;
    case CLASS_FINALIZATION:
        return ((registry_t *)o)->next_weak;
    default:
        return ((map_t *)o)->next_weak;
    }
}

bool weak_mark_values(js_t *js)
{
    bool changed = false;
    for (object_t *o = js->weak_containers; o; o = next_weak(o))
    {
        if (class_of(o) != CLASS_WEAKMAP)
            continue;
        map_t *m = (map_t *)o;
        for (uint32_t i = 0; i < m->count; ++i)
        {
            slot_t *s = &m->slots[i];
            if (s->key != V_HOLE && cell_alive(s->key) && !cell_alive(s->value))
            {
                gc_mark_value(js, s->value);
                changed = true;
            }
        }
    }
    return changed;
}

void weak_sweep(js_t *js)
{
    for (object_t *o = js->weak_containers; o; o = next_weak(o))
    {
        switch (class_of(o))
        {
        case CLASS_WEAKREF:
        {
            weak_ref_t *r = (weak_ref_t *)o;
            if (!cell_alive(r->target))
                r->target = V_UNDEFINED;
            break;
        }
        case CLASS_FINALIZATION:
        {
            registry_t *r = (registry_t *)o;
            uint32_t n = 0;
            for (uint32_t i = 0; i < r->count; ++i)
            {
                cell_entry_t e = r->cells[i];
                if (!cell_alive(e.target))
                {
                    /* The held value is marked, the callback too: a job for it */
                    job_enqueue(js, r->cleanup, 1, &e.held);
                    js->exception = V_UNDEFINED;
                    js->throwing = false;
                    continue;
                }
                if (!cell_alive(e.token))
                    e.token = V_UNDEFINED;
                r->cells[n++] = e;
            }
            r->count = n;
            break;
        }
        default:
        {
            map_t *m = (map_t *)o;
            for (uint32_t i = 0; i < m->count; ++i)
                if (m->slots[i].key != V_HOLE && !cell_alive(m->slots[i].key))
                    slot_unlink(m, i);
            if (m->live * 4 < m->count && m->count > 16)
                compact(m);
            break;
        }
        }
    }
    js->weak_containers = 0;
}

/* Constructors */

static value_t make_map(js_t *js, object_class_t class, int proto)
{
    if (is_undefined(js->new_target))
    {
        static const char *const names[] = {"Map", "Set", "WeakMap", "WeakSet"};
        return js_throw_error(js, ERR_TYPE, "Constructor %s requires 'new'",
                              names[class - CLASS_MAP]);
    }
    object_t *p = js_proto_from(js, js->new_target, proto);
    if (!p)
        return V_EXCEPTION;
    object_t *o = object_new(js, p, class, sizeof(map_t));
    if (!o)
        return js_throw_memory(js);
    return v_object(o);
}

static bool can_be_held_weakly(value_t v)
{
    if (is_object(v))
        return true;
    return is_symbol(v) && !((symbol_t *)pointer_of(v))->registered;
}

/* Adds the entries of an iterable with the adder of the new object */
static value_t fill(js_t *js, value_t target, value_t iterable, bool pairs)
{
    if (is_nullish(iterable))
        return target;
    js_root(js, &target);
    value_t adder = js_get(js, target, pairs ? js->names[A_set] : js->names[A_add]);
    if (adder == V_EXCEPTION)
        goto failed;
    js_root(js, &adder);
    if (!js_is_callable(adder))
    {
        js_unroot(js, 1);
        js_throw_error(js, ERR_TYPE,
                       "'%v' returned for property '%s' of object '%v' is not a function", adder,
                       pairs ? "set" : "add", target);
        goto failed;
    }
    iter_t it;
    if (iter_open(js, iterable, &it, false) < 0)
    {
        js_unroot(js, 1);
        goto failed;
    }
    js_root(js, &it.iterator);
    js_root(js, &it.next);
    for (;;)
    {
        value_t v;
        int s = iter_step(js, &it, &v);
        if (s < 0)
            break;
        if (!s)
        {
            js_unroot(js, 4);
            return target;
        }
        js_root(js, &v);
        value_t r;
        if (pairs)
        {
            if (!is_object(v))
            {
                js_throw_error(js, ERR_TYPE, "Iterator value %v is not an entry object", v);
                r = V_EXCEPTION;
            }
            else
            {
                value_t kv[2];
                kv[0] = js_get_index(js, v, 0);
                js_root(js, &kv[0]);
                kv[1] = kv[0] == V_EXCEPTION ? V_EXCEPTION : js_get_index(js, v, 1);
                js_root(js, &kv[1]);
                r = kv[1] == V_EXCEPTION ? V_EXCEPTION : js_call(js, adder, target, 2, kv);
                js_unroot(js, 2);
            }
        }
        else
            r = js_call(js, adder, target, 1, &v);
        js_unroot(js, 1);
        if (r == V_EXCEPTION)
        {
            iter_close(js, &it, true);
            break;
        }
    }
    js_unroot(js, 3);
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* Map 0, Set 1, WeakMap 2, WeakSet 3 */
NATIVE(collection_constructor)
{
    UNUSED;
    static const int protos[] = {PROTO_MAP, PROTO_SET, PROTO_WEAKMAP, PROTO_WEAKSET};
    value_t o = make_map(js, (object_class_t)(CLASS_MAP + magic), protos[magic]);
    if (o == V_EXCEPTION)
        return o;
    return fill(js, o, arg(argc, argv, 0), magic == 0 || magic == 2);
}

/* Methods */

NATIVE(map_get)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "get");
    if (!m)
        return V_EXCEPTION;
    value_t key = arg(argc, argv, 0);
    uint32_t hash;
    if (!normalize(js, &key, &hash))
        return js_throw_memory(js);
    int64_t at = find(js, m, key, hash);
    return at < 0 ? V_UNDEFINED : m->slots[at].value;
}

/* has: magic is the class */
NATIVE(map_has)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "has");
    if (!m)
        return V_EXCEPTION;
    value_t key = arg(argc, argv, 0);
    uint32_t hash;
    if (!normalize(js, &key, &hash))
        return js_throw_memory(js);
    return v_bool(find(js, m, key, hash) >= 0);
}

NATIVE(map_set)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "set");
    if (!m)
        return V_EXCEPTION;
    value_t key = arg(argc, argv, 0);
    if (magic == 2 && !can_be_held_weakly(key))
        return js_throw_error(js, ERR_TYPE, "Invalid value used as weak map key");
    if (!map_put(js, m, key, arg(argc, argv, 1)))
        return V_EXCEPTION;
    return self;
}

NATIVE(set_add)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "add");
    if (!m)
        return V_EXCEPTION;
    value_t key = arg(argc, argv, 0);
    if (magic == 3 && !can_be_held_weakly(key))
        return js_throw_error(js, ERR_TYPE, "Invalid value used in weak set");
    if (!map_put(js, m, key, key))
        return V_EXCEPTION;
    return self;
}

NATIVE(map_delete)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "delete");
    if (!m)
        return V_EXCEPTION;
    return v_bool(map_remove(js, m, arg(argc, argv, 0)));
}

NATIVE(map_clear)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "clear");
    if (!m)
        return V_EXCEPTION;
    for (uint32_t i = 0; i < m->count; ++i)
        if (m->slots[i].key != V_HOLE)
            slot_unlink(m, i);
    compact(m);
    return V_UNDEFINED;
}

NATIVE(map_size)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "size");
    if (!m)
        return V_EXCEPTION;
    return v_number(num_from_uint(m->live));
}

NATIVE(map_for_each)
{
    UNUSED;
    map_t *m = map_of(js, self, (object_class_t)(CLASS_MAP + magic), "forEach");
    if (!m)
        return V_EXCEPTION;
    value_t callback = arg(argc, argv, 0), that = arg(argc, argv, 1);
    if (!js_is_callable(callback))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", callback);
    /* A guard on the list of iterators keeps the place while the callback changes the table */
    js_root(js, &self);
    value_t result = V_UNDEFINED;
    for (uint32_t i = 0;; ++i)
    {
        /* Holes stay until no iterator walks the table, and forEach does not compact it */
        m = (map_t *)object_of(self);
        if (i >= m->count)
            break;
        slot_t s = m->slots[i];
        if (s.key == V_HOLE)
            continue;
        map_iterator_t guard;
        guard.base.index = i;
        guard.next = m->iterators;
        m->iterators = &guard;
        value_t args[3] = {s.value, s.key, self};
        value_t r = js_call(js, callback, that, 3, args);
        m = (map_t *)object_of(self);
        map_iterator_t **link = &m->iterators;
        while (*link && *link != &guard)
            link = &(*link)->next;
        if (*link)
            *link = guard.next;
        i = guard.base.index;
        if (r == V_EXCEPTION)
        {
            result = r;
            break;
        }
    }
    js_unroot(js, 1);
    return result;
}

/* Iterators */

static value_t map_iterator_new(js_t *js, value_t self, object_class_t class, int kind)
{
    map_t *m = map_of(js, self, class,
                      kind == ITER_ENTRIES ? "entries"
                      : kind == ITER_KEYS  ? "keys"
                                           : "values");
    if (!m)
        return V_EXCEPTION;
    map_iterator_t *it = (map_iterator_t *)object_new(
        js, js->protos[class == CLASS_MAP ? PROTO_MAP_ITERATOR : PROTO_SET_ITERATOR],
        CLASS_ITERATOR, sizeof(map_iterator_t));
    if (!it)
        return js_throw_memory(js);
    it->base.target = self;
    it->base.extra = V_UNDEFINED;
    it->base.kind = (uint8_t)kind;
    it->base.flags = ITERATOR_OF_MAP;
    it->next = m->iterators;
    m->iterators = it;
    return v_object(&it->base.object);
}

static void iterator_unlink(map_iterator_t *it)
{
    if (!is_object(it->base.target))
        return;
    map_t *m = (map_t *)object_of(it->base.target);
    map_iterator_t **link = &m->iterators;
    while (*link && *link != it)
        link = &(*link)->next;
    if (*link)
        *link = it->next;
    it->base.target = V_UNDEFINED;
}

static void iterator_finalize(js_t *js, object_t *o)
{
    (void)js;
    builtin_iterator_t *it = (builtin_iterator_t *)o;
    if (it->flags & ITERATOR_OF_MAP)
        iterator_unlink((map_iterator_t *)it);
}

/* entries 0, keys 1, values 2 of Map; magic + 3 of Set */
NATIVE(collection_iterate)
{
    UNUSED;
    static const int kinds[] = {ITER_ENTRIES, ITER_KEYS, ITER_VALUES};
    if (magic >= 3)
        return map_iterator_new(js, self, CLASS_SET,
                                kinds[magic - 3] == ITER_KEYS ? ITER_VALUES : kinds[magic - 3]);
    return map_iterator_new(js, self, CLASS_MAP, kinds[magic]);
}

NATIVE(map_iterator_next)
{
    UNUSED;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_ITERATOR ||
        !(((builtin_iterator_t *)object_of(self))->flags & ITERATOR_OF_MAP))
        return js_throw_error(js, ERR_TYPE, "next method called on incompatible receiver %v", self);
    map_iterator_t *it = (map_iterator_t *)object_of(self);
    if (!is_object(it->base.target))
        return iter_result(js, V_UNDEFINED, true);
    map_t *m = (map_t *)object_of(it->base.target);
    if (it->base.index < m->first)
        it->base.index = m->first;
    while (it->base.index < m->count && m->slots[it->base.index].key == V_HOLE)
        ++it->base.index;
    if (it->base.index >= m->count)
    {
        iterator_unlink(it);
        return iter_result(js, V_UNDEFINED, true);
    }
    slot_t *s = &m->slots[it->base.index++];
    value_t v;
    if (it->base.kind == ITER_KEYS)
        v = s->key;
    else if (it->base.kind == ITER_VALUES)
        v = s->value;
    else
    {
        value_t pair[2] = {s->key, s->value};
        v = array_from(js, pair, 2);
        if (v == V_EXCEPTION)
            return v;
    }
    return iter_result(js, v, false);
}

/* Map.groupBy */
NATIVE(map_group_by)
{
    UNUSED;
    value_t groups = group_by(js, arg(argc, argv, 0), arg(argc, argv, 1), false);
    if (groups == V_EXCEPTION)
        return groups;
    js_root(js, &groups);
    object_t *o = object_new(js, js->protos[PROTO_MAP], CLASS_MAP, sizeof(map_t));
    value_t result = o ? v_object(o) : js_throw_memory(js);
    if (o)
    {
        object_t *list = object_of(groups);
        for (uint32_t i = 0; i < list->length; ++i)
        {
            object_t *pair = object_of(list->elements[i]);
            if (!map_put(js, (map_t *)o, pair->elements[0], pair->elements[1]))
            {
                result = V_EXCEPTION;
                break;
            }
        }
    }
    js_unroot(js, 1);
    return result;
}

/* The methods of sets with other set-likes: union 0, intersection 1, difference 2,
   symmetricDifference 3, isSubsetOf 4, isSupersetOf 5, isDisjointFrom 6 */

typedef struct
{
    value_t object, has, keys;
    num_t size;
} set_record_t;

static int get_set_record(js_t *js, value_t v, set_record_t *r)
{
    if (!is_object(v))
        return js_throw_error(js, ERR_TYPE, "%v is not an object", v), -1;
    value_t size = js_get(js, v, js->names[A_size]);
    if (size == V_EXCEPTION)
        return -1;
    num_t n;
    if (js_to_number(js, size, &n) < 0)
        return -1;
    if (num_is_nan(n))
        return js_throw_error(js, ERR_TYPE, "The 'size' property must be a number"), -1;
    n = num_trunc(n);
    if (num_less(n, 0))
        return js_throw_error(js, ERR_RANGE, "'size' must be positive"), -1;
    r->object = v;
    r->size = n;
    r->has = js_get(js, v, js->names[A_has]);
    if (r->has == V_EXCEPTION)
        return -1;
    if (!js_is_callable(r->has))
        return js_throw_error(js, ERR_TYPE, "The 'has' property must be a function"), -1;
    js_root(js, &r->has);
    r->keys = js_get(js, v, js->names[A_keys]);
    js_unroot(js, 1);
    if (r->keys == V_EXCEPTION)
        return -1;
    if (!js_is_callable(r->keys))
        return js_throw_error(js, ERR_TYPE, "The 'keys' property must be a function"), -1;
    return 0;
}

static value_t new_set(js_t *js)
{
    object_t *o = object_new(js, js->protos[PROTO_SET], CLASS_SET, sizeof(map_t));
    return o ? v_object(o) : js_throw_memory(js);
}

static bool copy_set(js_t *js, map_t *to, map_t *from)
{
    for (uint32_t i = 0; i < from->count; ++i)
        if (from->slots[i].key != V_HOLE &&
            !map_put(js, to, from->slots[i].key, from->slots[i].key))
            return false;
    return true;
}

/* 1 the other set has it, 0 not, -1 thrown */
static int other_has(js_t *js, set_record_t *r, value_t key)
{
    value_t v = js_call(js, r->has, r->object, 1, &key);
    if (v == V_EXCEPTION)
        return -1;
    return js_truthy(v);
}

NATIVE(set_algebra)
{
    UNUSED;
    static const char *const names[] = {
        "union",      "intersection", "difference",    "symmetricDifference",
        "isSubsetOf", "isSupersetOf", "isDisjointFrom"};
    map_t *m = map_of(js, self, CLASS_SET, names[magic]);
    if (!m)
        return V_EXCEPTION;
    set_record_t r = {V_UNDEFINED, V_UNDEFINED, V_UNDEFINED, 0};
    js_root(js, &self);
    js_root(js, &r.object);
    js_root(js, &r.has);
    js_root(js, &r.keys);
    value_t result = V_EXCEPTION, out = V_UNDEFINED;
    js_root(js, &out);
    iter_t it = {V_UNDEFINED, V_UNDEFINED, false};
    js_root(js, &it.iterator);
    js_root(js, &it.next);
    if (get_set_record(js, arg(argc, argv, 0), &r) < 0)
        goto done;
    m = (map_t *)object_of(self);
    bool this_smaller = !num_less(r.size, num_from_uint(m->live));
    /* Walking the other set: by its keys iterator */
    bool by_keys = magic == 0 || magic == 3 || magic == 5 ||
                   ((magic == 1 || magic == 2 || magic == 6) && !this_smaller);
    if (magic <= 3)
    {
        out = new_set(js);
        if (out == V_EXCEPTION)
            goto done;
        if ((magic == 0 || magic == 2 || magic == 3) && !copy_set(js, (map_t *)object_of(out), m))
            goto done;
    }
    if (magic == 4)
    {
        /* isSubsetOf: every element of this is in other */
        if (num_less(r.size, num_from_uint(m->live)))
        {
            result = V_FALSE;
            goto done;
        }
        by_keys = false;
    }
    if (by_keys)
    {
        value_t iterator = js_call(js, r.keys, r.object, 0, 0);
        if (iterator == V_EXCEPTION)
            goto done;
        if (!is_object(iterator))
        {
            js_throw_error(js, ERR_TYPE, "keys() did not return an object");
            goto done;
        }
        it.iterator = iterator;
        it.next = js_get(js, iterator, js->names[A_next]);
        if (it.next == V_EXCEPTION)
            goto done;
        for (;;)
        {
            value_t v;
            int s = iter_step(js, &it, &v);
            if (s < 0)
                goto done;
            if (!s)
                break;
            if (is_number(v) && num_is_zero(num_of(v)))
                v = v_int(0);
            m = (map_t *)object_of(self);
            uint32_t hash;
            value_t key = v;
            if (!normalize(js, &key, &hash))
            {
                js_throw_memory(js);
                goto done;
            }
            bool in_this = find(js, m, key, hash) >= 0;
            map_t *o = is_object(out) ? (map_t *)object_of(out) : 0;
            switch (magic)
            {
            case 0:
                if (!map_put(js, o, v, v))
                    goto done;
                break;
            case 1:
                if (in_this && !map_put(js, o, v, v))
                    goto done;
                break;
            case 2:
                map_remove(js, o, v);
                break;
            case 3:
            {
                uint32_t h2;
                value_t k2 = v;
                normalize(js, &k2, &h2);
                if (in_this)
                    map_remove(js, o, v);
                else if (find(js, o, k2, h2) < 0 && !map_put(js, o, v, v))
                    goto done;
                break;
            }
            case 5:
                if (!in_this)
                {
                    iter_close(js, &it, false);
                    result = V_FALSE;
                    goto done;
                }
                break;
            case 6:
                if (in_this)
                {
                    iter_close(js, &it, false);
                    result = V_FALSE;
                    goto done;
                }
                break;
            }
        }
        if (magic == 5 || magic == 6)
            result = V_TRUE;
    }
    else
    {
        /* Walking this set, asking the other one */
        if (magic == 5 && num_less(num_from_uint(m->live), r.size))
        {
            result = V_FALSE;
            goto done;
        }
        for (uint32_t i = 0;; ++i)
        {
            m = (map_t *)object_of(self);
            if (i >= m->count)
                break;
            value_t key = m->slots[i].key;
            if (key == V_HOLE)
                continue;
            int has = other_has(js, &r, key);
            if (has < 0)
                goto done;
            if (magic == 1 && has && !map_put(js, (map_t *)object_of(out), key, key))
                goto done;
            if (magic == 2 && has)
                map_remove(js, (map_t *)object_of(out), key);
            if ((magic == 4 || magic == 5) && !has)
            {
                result = V_FALSE;
                goto done;
            }
            if (magic == 6 && has)
            {
                result = V_FALSE;
                goto done;
            }
        }
        if (magic >= 4)
            result = V_TRUE;
    }
    if (magic <= 3)
        result = out;
done:
    js_unroot(js, 7);
    return result;
}

/* WeakRef */

static void weak_ref_mark(js_t *js, object_t *o)
{
    weak_ref_t *r = (weak_ref_t *)o;
    r->next_weak = js->weak_containers;
    js->weak_containers = o;
}

static void keep(js_t *js, value_t v)
{
    if (is_undefined(js->kept))
    {
        js->kept = array_new(js, 0);
        if (js->kept == V_EXCEPTION)
        {
            js_catch(js);
            js->kept = V_UNDEFINED;
            return;
        }
    }
    array_push(js, js->kept, v);
}

NATIVE(weak_ref_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Constructor WeakRef requires 'new'");
    value_t target = arg(argc, argv, 0);
    if (!can_be_held_weakly(target))
        return js_throw_error(js, ERR_TYPE, "WeakRef: invalid target");
    object_t *p = js_proto_from(js, js->new_target, PROTO_WEAKREF);
    if (!p)
        return V_EXCEPTION;
    weak_ref_t *r = (weak_ref_t *)object_new(js, p, CLASS_WEAKREF, sizeof(weak_ref_t));
    if (!r)
        return js_throw_memory(js);
    r->target = target;
    value_t v = v_object(&r->object);
    js_root(js, &v);
    keep(js, target);
    js_unroot(js, 1);
    return v;
}

NATIVE(weak_ref_deref)
{
    UNUSED;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_WEAKREF)
        return js_throw_error(js, ERR_TYPE,
                              "WeakRef.prototype.deref called on incompatible receiver %v", self);
    value_t t = ((weak_ref_t *)object_of(self))->target;
    if (!is_undefined(t))
        keep(js, t);
    return t;
}

/* FinalizationRegistry */

static void registry_mark(js_t *js, object_t *o)
{
    registry_t *r = (registry_t *)o;
    gc_mark_value(js, r->cleanup);
    for (uint32_t i = 0; i < r->count; ++i)
        gc_mark_value(js, r->cells[i].held);
    r->next_weak = js->weak_containers;
    js->weak_containers = o;
}

static void registry_finalize(js_t *js, object_t *o)
{
    registry_t *r = (registry_t *)o;
    gc_block_free(js, r->cells, r->capacity * (uint32_t)sizeof(cell_entry_t));
    r->cells = 0;
}

static registry_t *registry_of(js_t *js, value_t self, const char *method)
{
    if (is_object(self) && class_of(object_of(self)) == CLASS_FINALIZATION)
        return (registry_t *)object_of(self);
    js_throw_error(js, ERR_TYPE,
                   "FinalizationRegistry.prototype.%s called on incompatible receiver %v", method,
                   self);
    return 0;
}

NATIVE(registry_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Constructor FinalizationRegistry requires 'new'");
    value_t cleanup = arg(argc, argv, 0);
    if (!js_is_callable(cleanup))
        return js_throw_error(js, ERR_TYPE, "FinalizationRegistry: cleanup must be callable");
    object_t *p = js_proto_from(js, js->new_target, PROTO_FINALIZATION);
    if (!p)
        return V_EXCEPTION;
    registry_t *r = (registry_t *)object_new(js, p, CLASS_FINALIZATION, sizeof(registry_t));
    if (!r)
        return js_throw_memory(js);
    r->cleanup = cleanup;
    return v_object(&r->object);
}

NATIVE(registry_register)
{
    UNUSED;
    registry_t *r = registry_of(js, self, "register");
    if (!r)
        return V_EXCEPTION;
    value_t target = arg(argc, argv, 0), held = arg(argc, argv, 1), token = arg(argc, argv, 2);
    if (!can_be_held_weakly(target))
        return js_throw_error(js, ERR_TYPE,
                              "FinalizationRegistry.prototype.register: invalid target");
    if (js_same_value(js, target, held))
        return js_throw_error(
            js, ERR_TYPE,
            "FinalizationRegistry.prototype.register: target and holdings must not be same");
    if (!is_undefined(token) && !can_be_held_weakly(token))
        return js_throw_error(js, ERR_TYPE,
                              "FinalizationRegistry.prototype.register: invalid unregister token");
    if (r->count == r->capacity)
    {
        uint32_t capacity = r->capacity ? r->capacity * 2 : 4;
        cell_entry_t *cells =
            gc_block_resize(js, r->cells, r->capacity * (uint32_t)sizeof(cell_entry_t),
                            capacity * (uint32_t)sizeof(cell_entry_t));
        if (!cells)
            return js_throw_memory(js);
        r->cells = cells;
        r->capacity = capacity;
    }
    r->cells[r->count].target = target;
    r->cells[r->count].held = held;
    r->cells[r->count].token = token;
    ++r->count;
    return V_UNDEFINED;
}

NATIVE(registry_unregister)
{
    UNUSED;
    registry_t *r = registry_of(js, self, "unregister");
    if (!r)
        return V_EXCEPTION;
    value_t token = arg(argc, argv, 0);
    if (!can_be_held_weakly(token))
        return js_throw_error(js, ERR_TYPE, "Invalid unregisterToken ('%v')", token);
    bool removed = false;
    uint32_t n = 0;
    for (uint32_t i = 0; i < r->count; ++i)
    {
        if (r->cells[i].token == token)
        {
            removed = true;
            continue;
        }
        r->cells[n++] = r->cells[i];
    }
    r->count = n;
    return v_bool(removed);
}

/* The entries of maps and sets for console: position starts at 0 */
uint32_t collection_size(object_t *o)
{
    return ((map_t *)o)->live;
}

bool collection_next(object_t *o, uint32_t *position, value_t *key, value_t *value)
{
    map_t *m = (map_t *)o;
    if (*position < m->first)
        *position = m->first;
    while (*position < m->count)
    {
        slot_t s = m->slots[(*position)++];
        if (s.key == V_HOLE)
            continue;
        *key = s.key;
        *value = s.value;
        return true;
    }
    return false;
}

void init_collections(js_t *js)
{
    for (int c = CLASS_MAP; c <= CLASS_WEAKSET; ++c)
        class_ops[c].finalize = map_finalize;
    class_ops[CLASS_MAP].mark = map_mark;
    class_ops[CLASS_SET].mark = map_mark;
    class_ops[CLASS_WEAKMAP].mark = weak_container_mark;
    class_ops[CLASS_WEAKSET].mark = weak_container_mark;
    class_ops[CLASS_WEAKREF].mark = weak_ref_mark;
    class_ops[CLASS_FINALIZATION].mark = registry_mark;
    class_ops[CLASS_FINALIZATION].finalize = registry_finalize;
    class_ops[CLASS_ITERATOR].finalize = iterator_finalize;

    static const char *const names[] = {"Map", "Set", "WeakMap", "WeakSet"};
    static const int protos[] = {PROTO_MAP, PROTO_SET, PROTO_WEAKMAP, PROTO_WEAKSET};
    for (int i = 0; i < 4; ++i)
    {
        object_t *proto = js->protos[protos[i]];
        object_t *ctor = make_constructor(js, names[i], collection_constructor, 0, proto, 0);
        if (!ctor)
            return;
        ((native_function_t *)ctor)->magic = (int16_t)i;
        js_define_tag(js, proto, names[i]);
        bool set = i & 1;
        js_method(js, proto, "has", map_has, 1, i);
        js_method(js, proto, "delete", map_delete, 1, i);
        if (set)
            js_method(js, proto, "add", set_add, 1, i);
        else
        {
            js_method(js, proto, "get", map_get, 1, i);
            js_method(js, proto, "set", map_set, 2, i);
        }
        if (i < 2)
        {
            js_method(js, proto, "clear", map_clear, 0, i);
            js_method(js, proto, "forEach", map_for_each, 1, i);
            js_method(js, proto, "get size", map_size, 0, i);
            js_method(js, ctor, "get @@species", return_this, 0, 0);
        }
    }
    object_t *map = js->protos[PROTO_MAP], *set = js->protos[PROTO_SET];
    js_method(js, map, "entries", collection_iterate, 0, 0);
    js_method(js, map, "keys", collection_iterate, 0, 1);
    js_method(js, map, "values", collection_iterate, 0, 2);
    js_define(js, map, js->symbols[SYM_ITERATOR], js_get(js, v_object(map), js->names[A_entries]),
              PROP_HIDDEN);
    js_method(js, set, "entries", collection_iterate, 0, 3);
    js_method(js, set, "values", collection_iterate, 0, 5);
    value_t values = js_get(js, v_object(set), js->names[A_values]);
    js_define(js, set, js->names[A_keys], values, PROP_HIDDEN);
    js_define(js, set, js->symbols[SYM_ITERATOR], values, PROP_HIDDEN);
    static const char *const algebra[] = {
        "union",      "intersection", "difference",    "symmetricDifference",
        "isSubsetOf", "isSupersetOf", "isDisjointFrom"};
    for (int i = 0; i < 7; ++i)
        js_method(js, set, algebra[i], set_algebra, 1, i);
    value_t map_ctor = js_get(js, v_object(map), js->names[A_constructor]);
    if (is_object(map_ctor))
        js_method(js, object_of(map_ctor), "groupBy", map_group_by, 2, 0);
    js_method(js, js->protos[PROTO_MAP_ITERATOR], "next", map_iterator_next, 0, 0);
    js_define_tag(js, js->protos[PROTO_MAP_ITERATOR], "Map Iterator");
    js_method(js, js->protos[PROTO_SET_ITERATOR], "next", map_iterator_next, 0, 0);
    js_define_tag(js, js->protos[PROTO_SET_ITERATOR], "Set Iterator");

    object_t *weak_ref = js->protos[PROTO_WEAKREF];
    make_constructor(js, "WeakRef", weak_ref_constructor, 1, weak_ref, 0);
    js_method(js, weak_ref, "deref", weak_ref_deref, 0, 0);
    js_define_tag(js, weak_ref, "WeakRef");
    object_t *registry = js->protos[PROTO_FINALIZATION];
    make_constructor(js, "FinalizationRegistry", registry_constructor, 1, registry, 0);
    js_method(js, registry, "register", registry_register, 2, 0);
    js_method(js, registry, "unregister", registry_unregister, 1, 0);
    js_define_tag(js, registry, "FinalizationRegistry");
}
