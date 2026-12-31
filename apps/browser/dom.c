#include "gui.h"
#include "browser/dom.h"
#include "browser/frames.h"
#include "crypto.h"
#include "browser/store.h"
#include "browser/video.h"
#include "js/engine.h"
#include "lib/heap.h"
#include "lib/region.h"

/* Natives of DOM.JS. Scripts know nodes by handles, numbers from 1 that each node gets when a
   script first sees it; DOM.JS keeps one wrapper object for each handle. Nodes are page memory
   and stay until the page goes, so a handle never points to freed memory. */

#define TEXT_LIMIT (32u << 20)

static js_t *engine;
static node_t *page_document;
static node_t **handles;
static uint32_t handle_count, handle_capacity;
static uint32_t hooks = UINT32_MAX;
static uint32_t generation;
static uint32_t current_script;
static unsigned depth; /* tasks running: events of dialogs wait */

/* Handles */

static value_t handle_of(node_t *node)
{
    if (!node)
        return v_int(0);
    if (!node->handle)
    {
        if (handle_count + 1 >= handle_capacity)
        {
            uint32_t capacity = handle_capacity ? handle_capacity * 2 : 1024;
            node_t **bigger = heap_resize(handles, capacity * sizeof(node_t *));
            if (!bigger)
                return v_int(0);
            handles = bigger;
            handle_capacity = capacity;
        }
        handles[++handle_count] = node;
        node->handle = handle_count;
    }
    return v_int((int32_t)node->handle);
}

node_t *dom_node(uint32_t handle)
{
    return handle && handle <= handle_count ? handles[handle] : 0;
}

static node_t *node_arg(int argc, value_t *argv, int i)
{
    value_t v = arg(argc, argv, i);
    return is_int(v) && int_of(v) > 0 ? dom_node((uint32_t)int_of(v)) : 0;
}

static int32_t int_arg(int argc, value_t *argv, int i)
{
    value_t v = arg(argc, argv, i);
    if (is_int(v))
        return int_of(v);
    int32_t out = 0;
    if (is_number(v))
        js_to_int32(engine, v, &out);
    return out;
}

/* A string argument as UTF-8 on the heap; 0 when it threw */
static char *text_arg(js_t *js, int argc, value_t *argv, int i, uint32_t *length)
{
    value_t s = js_to_string(js, arg(argc, argv, i));
    if (s == V_EXCEPTION)
        return 0;
    uint32_t n = 0;
    char *text = str_utf8(js, s, &n);
    if (!text)
    {
        js_throw_memory(js);
        return 0;
    }
    if (n > TEXT_LIMIT)
    {
        heap_free(text);
        js_throw_error(js, ERR_RANGE, "Text too long");
        return 0;
    }
    if (length)
        *length = n;
    return text;
}

static value_t page_string(js_t *js, const char *text)
{
    return text ? str_new(js, text, text_size(text)) : V_NULL;
}

static void changed(void)
{
    ++generation;
    browser_dom_changed();
}

static bool connected(const node_t *node);

/* A change of a node: only one in the document needs a new layout */
static void node_changed(const node_t *node)
{
    if (connected(node))
        changed();
    else
        ++generation;
}

/* A changed attribute of an element: one that only selectors and styles read needs new styles,
   not a new layout; layout and painting read the others themselves */
static void attribute_changed(node_t *node, const char *name)
{
    static const char *const read_by_layout[] = {
        "value", "size", "colspan", "rowspan", "width", "height", "cols", "rows", "src", "srcset",
        "sizes", "href", "type", "content", "open", "label", "media", "rel", "disabled", "checked",
        "selected", "multiple", "start", "reversed", "span", "poster", "data", "placeholder", "alt",
        "http-equiv", "nomodule", "async", "dir", "lang", "xmlns", "for", "name", "frameborder",
        "slot", "exportparts"};
    if (name == atom_lower("slot", 4) || (name == atom_lower("name", 4) && node->tag == TAG_SLOT))
        node_slots_changed(node);
    if (!connected(node))
    {
        ++generation;
        return;
    }
    bool layout = node->foreign || node->tag == TAG_STYLE || node->tag == TAG_LINK ||
                  node->tag == TAG_IFRAME || node->tag == TAG_SVG;
    for (uint32_t i = 0; !layout && i < sizeof(read_by_layout) / sizeof(read_by_layout[0]); ++i)
        layout = name == atom_lower(read_by_layout[i], text_size(read_by_layout[i]));
    if (layout)
        changed();
    else
    {
        ++generation;
        browser_restyle(node);
    }
}

static bool same_text(const char *a, uint32_t a_length, const char *b, uint32_t b_length)
{
    if (!a || a_length != b_length)
        return false;
    for (uint32_t i = 0; i < a_length; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static const char *name_atom(const node_t *element, const char *text, uint32_t length)
{
    return element && element->foreign ? atom(text, length) : atom_lower(text, length);
}

/* Tree */

static value_t n_document(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)argc, (void)argv, (void)magic;
    return handle_of(page_document);
}

static value_t n_type(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    return node ? v_int(node->type | (node->foreign ? 16 : 0)) : V_UNDEFINED;
}

static value_t n_name(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    /* Names are atoms: asking again makes no new string */
    return node && node->type == NODE_ELEMENT && node->name
               ? atom_utf8(js, node->name, text_size(node->name))
               : node && node->type == NODE_ELEMENT ? page_string(js, node->name) : V_NULL;
}

/* magic: 0 parent, 1 first, 2 last, 3 next, 4 previous */
static value_t n_link(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self;
    node_t *node = node_arg(argc, argv, 0);
    if (!node)
        return v_int(0);
    node_t *links[] = {node->parent, node->first, node->last, node->next, node->previous};
    return handle_of(links[magic]);
}

/* Shadow trees. shadow(0, host, flags): a new shadow root; (1, host): the root of a host;
   (2, root): the host and flags of a root as [host, flags]; (3, slot): the nodes assigned to a
   slot, in order; (4, node): the slot a node is assigned to; (5, slot, node): a manual root
   assigns node to slot (node 0 takes all of the slot's away); (6, element): a custom element
   got defined; (7): how many shadow roots were made */
static value_t n_shadow(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    int32_t op = int_arg(argc, argv, 0);
    if (op == 7)
        return v_int((int32_t)(node_shadow_count() & 0x3FFFFFFF));
    node_t *node = node_arg(argc, argv, 1);
    if (!node)
        return op == 3 || op == 2 ? array_new(js, 0) : v_int(0);
    switch (op)
    {
    case 0:
    {
        if (node->type != NODE_ELEMENT || node->shadow)
            return v_int(0);
        node_t *root = node_attach_shadow(node, (uint8_t)int_arg(argc, argv, 2));
        if (!root)
            return js_throw_memory(js);
        node_changed(node);
        return handle_of(root);
    }
    case 1:
        return handle_of(node->type == NODE_ELEMENT ? node->shadow : 0);
    case 2:
    {
        value_t list = array_new(js, 0);
        if (list == V_EXCEPTION)
            return list;
        if (!node_is_shadow_root(node))
            return list;
        if (!array_push(js, list, handle_of(node->shadow)) ||
            !array_push(js, list, v_int(node->flags)))
            return V_EXCEPTION;
        return list;
    }
    case 3:
    {
        value_t list = array_new(js, 0);
        node_t *host = list != V_EXCEPTION && node->type == NODE_ELEMENT && node->tag == TAG_SLOT
                           ? node_tree_host(node)
                           : 0;
        if (host && (host->flags & NODE_SLOTS_DIRTY))
            node_assign_slots(host);
        for (node_t *c = host ? host->first : 0; c; c = c->next)
            if (c->slot == node && !array_push(js, list, handle_of(c)))
                return V_EXCEPTION;
        return list;
    }
    case 4:
    {
        node_t *host = node->parent;
        if (!host || host->type != NODE_ELEMENT || !host->shadow)
            return v_int(0);
        if (host->flags & NODE_SLOTS_DIRTY)
            node_assign_slots(host);
        return handle_of(node->slot);
    }
    case 5:
    {
        node_t *host = node->tag == TAG_SLOT ? node_tree_host(node) : 0;
        if (!host || !(host->shadow->flags & NODE_MANUAL))
            return v_int(0);
        node_t *child = node_arg(argc, argv, 2);
        if (!child)
            for (node_t *c = host->first; c; c = c->next)
                if (c->slot == node)
                    c->slot = 0;
        if (child && child->parent == host)
            child->slot = node;
        node_changed(host);
        return v_int(1);
    }
    case 6:
        if (node->flags & NODE_UNDEFINED)
        {
            node->flags &= (uint8_t)~NODE_UNDEFINED;
            if (connected(node))
            {
                ++generation;
                browser_restyle(node);
            }
        }
        return v_int(0);
    default:
        return v_int(0);
    }
}

static value_t n_data(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || (node->type != NODE_TEXT && node->type != NODE_COMMENT))
        return V_NULL;
    return str_new(js, node->text ? node->text : "", node->length);
}

static value_t n_set_data(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    uint32_t length;
    char *text = text_arg(js, argc, argv, 1, &length);
    if (!text)
        return V_EXCEPTION;
    if (node && (node->type == NODE_TEXT || node->type == NODE_COMMENT) &&
        !same_text(node->text, node->length, text, length))
    {
        char *copy = page_text(text, length);
        if (copy)
        {
            node->text = copy;
            node->length = length;
            node_changed(node);
        }
    }
    heap_free(text);
    return V_UNDEFINED;
}

static attribute_t *find_attribute(node_t *node, const char *name)
{
    for (attribute_t *a = node->attributes; a; a = a->next)
        if (a->name == name)
            return a;
    return 0;
}

static value_t n_attr(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || node->type != NODE_ELEMENT)
        return V_NULL;
    uint32_t length;
    char *name = text_arg(js, argc, argv, 1, &length);
    if (!name)
        return V_EXCEPTION;
    attribute_t *a = find_attribute(node, name_atom(node, name, length));
    heap_free(name);
    return a ? page_string(js, a->value) : V_NULL;
}

static void identity_changed(node_t *node, const char *name)
{
    if (name == atom_lower("id", 2) || name == atom_lower("class", 5))
        node_set_identity(node);
    if (name == atom_lower("checked", 7) && node->tag == TAG_INPUT && !node->foreign)
        node->checked = find_attribute(node, name) != 0;
}

static value_t n_set_attr(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || node->type != NODE_ELEMENT)
        return V_UNDEFINED;
    uint32_t name_length, value_length;
    char *name = text_arg(js, argc, argv, 1, &name_length);
    if (!name)
        return V_EXCEPTION;
    char *value = text_arg(js, argc, argv, 2, &value_length);
    if (!value)
    {
        heap_free(name);
        return V_EXCEPTION;
    }
    const char *key = name_atom(node, name, name_length);
    attribute_t *a = find_attribute(node, key);
    if (a && same_text(a->value, text_size(a->value), value, value_length))
    {
        /* The same value again changes nothing */
        heap_free(name);
        heap_free(value);
        return V_UNDEFINED;
    }
    char *copy = page_text(value, value_length);
    if (copy && !a && (a = page_alloc(sizeof(attribute_t))))
    {
        a->name = key;
        attribute_t **last = &node->attributes;
        while (*last)
            last = &(*last)->next;
        *last = a;
    }
    if (copy && a)
    {
        a->value = copy;
        identity_changed(node, key);
        attribute_changed(node, key);
    }
    heap_free(name);
    heap_free(value);
    return V_UNDEFINED;
}

static value_t n_remove_attr(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || node->type != NODE_ELEMENT)
        return V_FALSE;
    uint32_t length;
    char *name = text_arg(js, argc, argv, 1, &length);
    if (!name)
        return V_EXCEPTION;
    const char *key = name_atom(node, name, length);
    heap_free(name);
    for (attribute_t **link = &node->attributes; *link; link = &(*link)->next)
        if ((*link)->name == key)
        {
            *link = (*link)->next;
            identity_changed(node, key);
            attribute_changed(node, key);
            return V_TRUE;
        }
    return V_FALSE;
}

/* [name, value, name, value...] */
static value_t n_attrs(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION || !node || node->type != NODE_ELEMENT)
        return list;
    for (attribute_t *a = node->attributes; a; a = a->next)
    {
        value_t name = page_string(js, a->name), value = page_string(js, a->value);
        if (name == V_EXCEPTION || value == V_EXCEPTION || !array_push(js, list, name) ||
            !array_push(js, list, value))
            return V_EXCEPTION;
    }
    return list;
}

/* create(type, name, foreign) */
static value_t n_create(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    int32_t type = int_arg(argc, argv, 0);
    node_t *node = page_alloc(sizeof(node_t));
    if (!node)
        return js_throw_memory(js);
    node->type = (uint8_t)type;
    if (type == NODE_ELEMENT)
    {
        uint32_t length;
        char *name = text_arg(js, argc, argv, 1, &length);
        if (!name)
            return V_EXCEPTION;
        node->foreign = js_truthy(arg(argc, argv, 2));
        node->name = node->foreign ? atom(name, length) : atom_lower(name, length);
        /* <svg> and <math> made by scripts are what the parser makes of them: foreign roots */
        node->tag = !node->foreign ? atom_tag(node->name)
                    : text_same(node->name, "svg")  ? TAG_SVG
                    : text_same(node->name, "math") ? TAG_MATH
                                                    : TAG_OTHER;
        node_mark_custom(node);
        heap_free(name);
    }
    else if (type == NODE_TEXT || type == NODE_COMMENT)
    {
        uint32_t length;
        char *text = text_arg(js, argc, argv, 1, &length);
        if (!text)
            return V_EXCEPTION;
        node->text = page_text(text, length);
        node->length = node->text ? length : 0;
        heap_free(text);
    }
    return handle_of(node);
}

static void unlink_node(node_t *node)
{
    node_t *parent = node->parent;
    if (!parent)
        return;
    node_slots_changed(node);
    node->slot = 0;
    if (node->previous)
        node->previous->next = node->next;
    else
        parent->first = node->next;
    if (node->next)
        node->next->previous = node->previous;
    else
        parent->last = node->previous;
    node->parent = node->next = node->previous = 0;
    node_renumber(parent);
    /* out of the document its boxes are not laid out again and their memory goes */
    layout_forget(node);
}

static void link_node(node_t *parent, node_t *child, node_t *before)
{
    child->parent = parent;
    child->next = before;
    child->previous = before ? before->previous : parent->last;
    if (child->previous)
        child->previous->next = child;
    else
        parent->first = child;
    if (before)
        before->previous = child;
    else
        parent->last = child;
    node_slots_changed(child);
}

static bool connected(const node_t *node)
{
    return node_top(node) == page_document;
}

/* insert(parent, child, before): DOM.JS checks the rules first. A fragment gives its
   children. */
static value_t n_insert(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    node_t *parent = node_arg(argc, argv, 0), *child = node_arg(argc, argv, 1);
    node_t *before = node_arg(argc, argv, 2);
    if (!parent || !child || child == before || (before && before->parent != parent))
        return V_UNDEFINED;
    bool visible = connected(parent) || (child->parent && connected(child));
    if (child->type == NODE_FRAGMENT)
        while (child->first)
        {
            node_t *moved = child->first;
            unlink_node(moved);
            link_node(parent, moved, before);
        }
    else
    {
        unlink_node(child);
        link_node(parent, child, before);
    }
    node_renumber(parent);
    if (visible)
        changed();
    else
        ++generation;
    return V_UNDEFINED;
}

static value_t n_remove(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || !node->parent)
        return V_UNDEFINED;
    bool visible = connected(node);
    unlink_node(node);
    if (visible)
        changed();
    else
        ++generation;
    return V_UNDEFINED;
}

static node_t *clone(const node_t *from, bool deep)
{
    node_t *copy = page_alloc(sizeof(node_t));
    if (!copy)
        return 0;
    copy->type = from->type;
    copy->tag = from->tag;
    copy->foreign = from->foreign;
    copy->checked = from->checked;
    node_mark_custom(copy);
    copy->name = from->name;
    copy->text = from->text;
    copy->length = from->length;
    attribute_t **last = &copy->attributes;
    for (const attribute_t *a = from->attributes; a; a = a->next)
    {
        attribute_t *b = page_alloc(sizeof(attribute_t));
        if (!b)
            return 0;
        b->name = a->name;
        b->value = a->value;
        *last = b;
        last = &b->next;
    }
    if (copy->type == NODE_ELEMENT)
        node_set_identity(copy);
    if (deep)
    {
        for (const node_t *child = from->first; child; child = child->next)
        {
            node_t *c = clone(child, true);
            if (!c)
                return 0;
            link_node(copy, c, 0);
        }
        node_renumber(copy);
    }
    /* A clonable shadow root comes with its host */
    if (from->type == NODE_ELEMENT && from->shadow && (from->shadow->flags & NODE_CLONABLE))
    {
        node_t *root = node_attach_shadow(copy, from->shadow->flags);
        if (!root)
            return 0;
        for (const node_t *child = from->shadow->first; child; child = child->next)
        {
            node_t *c = clone(child, true);
            if (!c)
                return 0;
            link_node(root, c, 0);
        }
        node_renumber(root);
    }
    return copy;
}

static value_t n_clone(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node)
        return v_int(0);
    node_t *copy = clone(node, js_truthy(arg(argc, argv, 1)));
    return copy ? handle_of(copy) : js_throw_memory(js);
}

/* parse(context, html): a fragment */
static value_t n_parse(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *context = node_arg(argc, argv, 0);
    uint32_t length;
    char *html = text_arg(js, argc, argv, 1, &length);
    if (!html)
        return V_EXCEPTION;
    node_t *fragment = html_parse_fragment(context, html, length);
    heap_free(html);
    /* setHTMLUnsafe and parseHTMLUnsafe: templates with shadowrootmode make shadow roots */
    if (fragment && js_truthy(arg(argc, argv, 2)))
        html_declarative_shadows(fragment);
    return fragment ? handle_of(fragment) : js_throw_memory(js);
}

static value_t n_html(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node)
        return str_ascii(js, "");
    bool outer = js_truthy(arg(argc, argv, 1));
    /* html(node, outer, serializable, roots): getHTML with shadow roots */
    const node_t *roots[32];
    uint32_t root_count = 0;
    value_t list = arg(argc, argv, 3);
    int64_t listed = is_object(list) ? js_length_of(js, list) : 0;
    if (listed < 0)
        return V_EXCEPTION;
    for (int64_t i = 0; i < listed && root_count < 32; ++i)
    {
        value_t v = js_get_index(js, list, (uint32_t)i);
        if (v == V_EXCEPTION)
            return v;
        node_t *root = is_int(v) && int_of(v) > 0 ? dom_node((uint32_t)int_of(v)) : 0;
        if (root)
            roots[root_count++] = root;
    }
    html_serialize_shadows(js_truthy(arg(argc, argv, 2)), roots, root_count);
    uint32_t length = html_serialize(node, outer, 0, 0);
    if (length > TEXT_LIMIT)
    {
        html_serialize_shadows(false, 0, 0);
        return js_throw_error(js, ERR_RANGE, "Text too long");
    }
    char *text = heap_alloc(length + 1);
    if (!text)
    {
        html_serialize_shadows(false, 0, 0);
        return js_throw_memory(js);
    }
    html_serialize(node, outer, text, length);
    html_serialize_shadows(false, 0, 0);
    value_t s = str_new(js, text, length);
    heap_free(text);
    return s;
}

static uint32_t gather(const node_t *node, char *out, uint32_t used)
{
    for (const node_t *child = node->first; child; child = child->next)
        if (child->type == NODE_TEXT)
        {
            if (out)
                memcpy(out + used, child->text, child->length);
            used += child->length;
        }
        else if (child->type == NODE_ELEMENT || child->type == NODE_FRAGMENT)
            used = gather(child, out, used);
    return used;
}

/* textContent of elements and fragments */
static value_t n_text(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node)
        return str_ascii(js, "");
    uint32_t length = gather(node, 0, 0);
    if (length > TEXT_LIMIT)
        return js_throw_error(js, ERR_RANGE, "Text too long");
    char *text = heap_alloc(length + 1);
    if (!text)
        return js_throw_memory(js);
    gather(node, text, 0);
    value_t s = str_new(js, text, length);
    heap_free(text);
    return s;
}

static node_t *after(node_t *node, const node_t *top)
{
    if (node->first)
        return node->first;
    while (node != top && !node->next)
        node = node->parent;
    return node == top ? 0 : node->next;
}

/* A compiled selector, or 0 after a SyntaxError for DOM.JS to throw as a DOMException */
static const void *selector_arg(js_t *js, int argc, value_t *argv, int i)
{
    uint32_t length;
    char *text = text_arg(js, argc, argv, i, &length);
    if (!text)
        return 0;
    page_view(false);
    const void *selector = css_selector(text, length);
    heap_free(text);
    return selector;
}

/* matches(element, selector): true, false, or -1 for a selector that is not valid */
static value_t n_matches(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    const void *selector = selector_arg(js, argc, argv, 1);
    if (!selector)
        return js->exception != V_UNDEFINED ? V_EXCEPTION : v_int(-1);
    return v_bool(css_selector_match(selector, node));
}

/* query(root, selector, all): the first match (0 when none), or an array of all; -1 for a
   selector that is not valid. magic 1: the selector is a tag name; 2: class names. */
static value_t n_query(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self;
    node_t *top = node_arg(argc, argv, 0);
    bool all = js_truthy(arg(argc, argv, 2));
    const void *selector = 0;
    const char *tag = 0;
    const char *classes[16];
    uint32_t class_count = 0;
    if (magic == 0)
    {
        selector = selector_arg(js, argc, argv, 1);
        if (!selector)
            return js->exception != V_UNDEFINED ? V_EXCEPTION : v_int(-1);
    }
    else
    {
        uint32_t length;
        char *text = text_arg(js, argc, argv, 1, &length);
        if (!text)
            return V_EXCEPTION;
        if (magic == 1)
            tag = length == 1 && text[0] == '*' ? "*" : atom_lower(text, length);
        else
            for (char *p = text; *p && class_count < 16;)
            {
                while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\f' || *p == '\r')
                    ++p;
                char *start = p;
                while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\f' && *p != '\r')
                    ++p;
                if (p > start)
                    classes[class_count++] = atom(start, (uint32_t)(p - start));
            }
        heap_free(text);
        if (magic == 2 && !class_count)
            return all ? array_new(js, 0) : v_int(0);
    }
    value_t list = all ? array_new(js, 0) : V_UNDEFINED;
    if (list == V_EXCEPTION || !top)
        return all ? list : v_int(0);
    for (node_t *node = top->first ? top->first : 0; node; node = after(node, top))
    {
        if (node->type != NODE_ELEMENT)
            continue;
        bool match;
        if (magic == 0)
            match = css_selector_match(selector, node);
        else if (magic == 1)
            match = tag[0] == '*' || node->name == tag ||
                    (node->foreign && same_nocase(node->name, text_size(node->name), tag));
        else
        {
            match = true;
            for (uint32_t i = 0; i < class_count && match; ++i)
            {
                bool has = false;
                for (uint32_t k = 0; k < node->class_count && !has; ++k)
                    has = node->classes[k] == classes[i];
                match = has;
            }
        }
        if (!match)
            continue;
        if (!all)
            return handle_of(node);
        if (!array_push(js, list, handle_of(node)))
            return V_EXCEPTION;
    }
    return all ? list : v_int(0);
}

/* dashed(root): root and the HTML elements under it whose names have a -, which custom
   elements may be, outside templates */
static value_t n_dashed(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *top = node_arg(argc, argv, 0);
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION || !top)
        return list;
    for (node_t *node = top; node;)
    {
        bool dash = false;
        if (node->type == NODE_ELEMENT && !node->foreign)
            for (const char *c = node->name; *c && !dash; ++c)
                dash = *c == '-';
        if (dash && !array_push(js, list, handle_of(node)))
            return V_EXCEPTION;
        /* What a template holds is not part of the document; shadow trees are */
        if (node != top && node->type == NODE_ELEMENT && node->tag == TAG_TEMPLATE && !node->foreign)
            node = node_walk_after(node, top);
        else
            node = node_walk_next(node, top);
    }
    return list;
}

static value_t n_by_id(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *top = node_arg(argc, argv, 0);
    uint32_t length;
    char *text = text_arg(js, argc, argv, 1, &length);
    if (!text)
        return V_EXCEPTION;
    const char *wanted = length ? atom(text, length) : 0;
    heap_free(text);
    if (!top || !wanted)
        return v_int(0);
    for (node_t *node = top->first; node; node = after(node, top))
        if (node->type == NODE_ELEMENT && node->id == wanted)
            return handle_of(node);
    return v_int(0);
}

static value_t n_generation(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)argc, (void)argv, (void)magic;
    return v_int((int32_t)(generation & 0x3FFFFFFF));
}

/* Fields */

static value_t n_value(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || node->type != NODE_ELEMENT)
        return V_NULL;
    return node->value ? page_string(js, node->value) : V_NULL;
}

/* setValue(element, text): what a field shows from now on */
static value_t n_set_value(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    uint32_t length;
    char *text = text_arg(js, argc, argv, 1, &length);
    if (!text)
        return V_EXCEPTION;
    if (node && node->type == NODE_ELEMENT)
    {
        uint32_t capacity = node->value_capacity;
        if (!node->value || length + 1 > capacity)
        {
            capacity = length + 1 > 512 ? length + 1 : 512;
            char *buffer = page_alloc(capacity);
            if (buffer)
            {
                node->value = buffer;
                node->value_capacity = capacity;
            }
        }
        if (node->value && length + 1 <= node->value_capacity)
        {
            memcpy(node->value, text, length);
            node->value[length] = '\0';
            node->caret = length;
            changed();
        }
    }
    heap_free(text);
    return V_UNDEFINED;
}

static value_t n_checked(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self;
    node_t *node = node_arg(argc, argv, 0);
    if (!node)
        return V_FALSE;
    if (magic)
    {
        bool on = js_truthy(arg(argc, argv, 1));
        if (node->checked != on)
        {
            node->checked = on;
            changed();
        }
    }
    return v_bool(node->checked);
}

/* Layout */

static int32_t css_px(int32_t px)
{
    int32_t info[7];
    browser_view_info(info);
    return info[6] && info[6] != 100 ? px * 100 / info[6] : px;
}

static const box_t *box_of(const node_t *node)
{
    if (node->box)
        return node->box;
    for (const node_t *child = node->first; child; child = child->next)
    {
        const box_t *box = box_of(child);
        if (box)
            return box;
    }
    return 0;
}

static void box_bounds(const box_t *box, const node_t *node, int32_t *left, int32_t *top,
                       int32_t *right, int32_t *bottom)
{
    for (; box; box = box->next)
    {
        if (box->node == node || !node)
        {
            if (box->w || box->h)
            {
                if (box->x < *left)
                    *left = box->x;
                if (box->y < *top)
                    *top = box->y;
                if (box->x + box->w > *right)
                    *right = box->x + box->w;
                if (box->y + box->h > *bottom)
                    *bottom = box->y + box->h;
            }
            if (box->first && !node)
                box_bounds(box->first, 0, left, top, right, bottom);
        }
        if (!node)
            continue;
        if (box->node == node && box->first)
            box_bounds(box->first, 0, left, top, right, bottom);
    }
}

/* An inline box is where its pieces are in the lines of the block around it */
static void inline_bounds(const box_t *box, int32_t *left, int32_t *top, int32_t *right,
                          int32_t *bottom)
{
    const box_t *block = box->parent;
    while (block && (block->type == BOX_INLINE || block->type == BOX_TEXT))
        block = block->parent;
    if (!block)
        return;
    for (const line_t *l = block->lines; l; l = l->next)
        for (const fragment_t *f = l->first; f; f = f->next)
        {
            bool inside = false;
            for (const box_t *q = f->box; q && q != block && !inside; q = q->parent)
                inside = q == box;
            if (!inside)
                continue;
            int32_t x = f->x, y = f->y, w = f->w, h = f->h;
            if (f->kind == FRAGMENT_BOX)
                x = f->box->x, y = f->box->y, w = f->box->w, h = f->box->h;
            if (!w && !h)
                continue;
            *left = x < *left ? x : *left;
            *top = y < *top ? y : *top;
            *right = x + w > *right ? x + w : *right;
            *bottom = y + h > *bottom ? y + h : *bottom;
        }
}

/* rect(element): [x, y, width, height, client width, client height, scroll width, scroll
   height, border left, border top] in the viewport, or 0 without a box */
static value_t n_rect(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || !browser_layout() || !connected(node))
        return v_int(0);
    int32_t info[7];
    browser_view_info(info);
    const box_t *box = box_of(node);
    if (!box)
        return v_int(0);
    int32_t left, top, right, bottom;
    if (box->node == node && box->type == BOX_INLINE)
    {
        left = top = INT32_MAX;
        right = bottom = INT32_MIN;
        inline_bounds(box, &left, &top, &right, &bottom);
        if (left > right)
            left = right = box->x, top = bottom = box->y;
    }
    else if (box->node == node)
    {
        left = box->x, top = box->y, right = box->x + box->w, bottom = box->y + box->h;
    }
    else
    {
        left = top = INT32_MAX;
        right = bottom = INT32_MIN;
        box_bounds(box, 0, &left, &top, &right, &bottom);
        if (left > right)
            left = right = box->x, top = bottom = box->y;
    }
    int32_t bl = box->node == node ? box->border[3] : 0,
            bt = box->node == node ? box->border[0] : 0;
    int32_t br = box->node == node ? box->border[1] : 0,
            bb = box->node == node ? box->border[2] : 0;
    int32_t scroll_w = right - left, scroll_h = bottom - top;
    if (box->node == node && box->first)
    {
        int32_t l = INT32_MAX, t = INT32_MAX, r = INT32_MIN, b = INT32_MIN;
        box_bounds(box->first, 0, &l, &t, &r, &b);
        if (r > l && r - left - br > scroll_w - bl - br)
            scroll_w = r - left + br;
        if (b > t && b - top > scroll_h)
            scroll_h = b - top + bb;
    }
    /* Boxes that scroll move what they hold; fixed boxes stay in the window */
    int32_t moved_x, moved_y;
    bool fixed;
    layout_scrolled_by(box, &moved_x, &moved_y, &fixed);
    left += moved_x, right += moved_x, top += moved_y, bottom += moved_y;
    int32_t values[10] = {css_px(left) - (fixed ? 0 : info[2]),
                          css_px(top) - (fixed ? 0 : info[3]),
                          css_px(right - left),
                          css_px(bottom - top),
                          css_px(right - left - bl - br),
                          css_px(bottom - top - bt - bb),
                          css_px(scroll_w - bl - br),
                          css_px(scroll_h - bt - bb),
                          css_px(bl),
                          css_px(bt)};
    value_t list = array_new(js, 0);
    for (int i = 0; i < 10 && list != V_EXCEPTION; ++i)
        if (!array_push(js, list, v_int(values[i])))
            return V_EXCEPTION;
    return list;
}

/* sheetLoaded(link): true when the sheet of a link element came */
static value_t n_sheet_loaded(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    return node && browser_sheet_loaded(node) ? V_TRUE : V_FALSE;
}

/* sheetText(node): the text of its sheet that its children do not hold (see
   browser_sheet_source), or null; sheetText(node, text) sets that of a style element */
static value_t n_sheet_text(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || node->type != NODE_ELEMENT)
        return V_NULL;
    if (argc > 1)
    {
        uint32_t length;
        char *text = text_arg(js, argc, argv, 1, &length);
        if (!text)
            return V_EXCEPTION;
        if (node->tag == TAG_STYLE)
            browser_sheet_override(node, text, length);
        heap_free(text);
        return V_UNDEFINED;
    }
    uint32_t size = 0;
    const char *text = browser_sheet_source(node, &size);
    return text ? str_new(js, text, size) : V_NULL;
}

/* adoptedText(text): the sheets of document.adoptedStyleSheets as one text */
/* constructedText(id, text): the text of a sheet of scripts */
static value_t n_constructed_text(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    uint32_t length;
    int32_t id = int_arg(argc, argv, 0);
    char *text = text_arg(js, argc, argv, 1, &length);
    if (!text)
        return V_EXCEPTION;
    if (id > 0)
        browser_constructed_sheet((uint32_t)id, text, length);
    heap_free(text);
    return V_UNDEFINED;
}

/* adopt(root, ids): the sheets of scripts the document (root 0) or a shadow root adopted */
static value_t n_adopt(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *root = node_arg(argc, argv, 0);
    value_t list = arg(argc, argv, 1);
    uint32_t ids[32], count = 0;
    int64_t length = is_object(list) ? js_length_of(js, list) : 0;
    if (length < 0)
        return V_EXCEPTION;
    if (length > 0)
        for (int64_t i = 0; i < length && count < 32; ++i)
        {
            value_t v = js_get_index(js, list, (uint32_t)i);
            if (v == V_EXCEPTION)
                return v;
            int32_t id = 0;
            if (is_int(v))
                id = int_of(v);
            if (id > 0)
                ids[count++] = (uint32_t)id;
        }
    browser_adopt(root && root != page_document ? root : 0, ids, count);
    return V_UNDEFINED;
}

/* scrollOf(element, x, y): [scrollLeft, scrollTop, most left, most top] of an element; x and y
   (numbers, or undefined to keep) scroll it first. */
static value_t n_scroll_of(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    if (!node || !browser_layout() || !connected(node) || !node->box || node->box->node != node)
        return v_int(0);
    int32_t info[7];
    browser_view_info(info);
    int32_t zoom = info[6] ? info[6] : 100;
    int32_t most_x, most_y;
    layout_scroll_room(node->box, &most_x, &most_y);
    int32_t x = node->scroll_x, y = node->scroll_y;
    if (argc > 1 && argv[1] != V_UNDEFINED)
        x = int_arg(argc, argv, 1) * zoom / 100;
    if (argc > 2 && argv[2] != V_UNDEFINED)
        y = int_arg(argc, argv, 2) * zoom / 100;
    x = x < 0 ? 0 : x > most_x ? most_x : x;
    y = y < 0 ? 0 : y > most_y ? most_y : y;
    if (x != node->scroll_x || y != node->scroll_y)
    {
        node->scroll_x = x;
        node->scroll_y = y;
        browser_scrolled();
    }
    int32_t values[4] = {css_px(x), css_px(y), css_px(most_x), css_px(most_y)};
    value_t list = array_new(js, 0);
    for (int i = 0; i < 4 && list != V_EXCEPTION; ++i)
        if (!array_push(js, list, v_int(values[i])))
            return V_EXCEPTION;
    return list;
}

static void put_text(char **out, char *end, const char *text)
{
    while (*text && *out < end)
        *(*out)++ = *text++;
}

static void put_number(char **out, char *end, int32_t value)
{
    char digits[12];
    unsigned n = 0;
    uint32_t v = value < 0 ? (uint32_t)-value : (uint32_t)value;
    if (value < 0)
        put_text(out, end, "-");
    do
        digits[n++] = (char)('0' + v % 10);
    while ((v /= 10));
    while (n && *out < end)
        *(*out)++ = digits[--n];
}

static void put_px(char **out, char *end, int32_t px)
{
    put_number(out, end, css_px(px));
    put_text(out, end, "px");
}

static void put_color(char **out, char *end, uint32_t color)
{
    uint32_t alpha = color >> 24;
    put_text(out, end, alpha == 255 ? "rgb(" : "rgba(");
    put_number(out, end, (int32_t)(color >> 16 & 255));
    put_text(out, end, ", ");
    put_number(out, end, (int32_t)(color >> 8 & 255));
    put_text(out, end, ", ");
    put_number(out, end, (int32_t)(color & 255));
    if (alpha != 255)
    {
        put_text(out, end, ", 0.");
        uint32_t hundredths = (alpha * 100 + 127) / 255;
        if (hundredths < 10)
            put_text(out, end, "0");
        put_number(out, end, (int32_t)hundredths);
    }
    put_text(out, end, ")");
}

/* A number given in 1/unit, with up to four decimals */
static void put_fraction(char **out, char *end, int32_t value, int32_t unit)
{
    if (value < 0)
    {
        put_text(out, end, "-");
        value = -value;
    }
    put_number(out, end, value / unit);
    int32_t rest = value % unit * 10000 / unit; /* unit is at most 65536 */
    if (!rest)
        return;
    char digits[6] = "0000";
    for (int i = 3; i >= 0; --i, rest /= 10)
        digits[i] = (char)('0' + rest % 10);
    int last = 3;
    while (last > 0 && digits[last] == '0')
        digits[last--] = 0;
    put_text(out, end, ".");
    put_text(out, end, digits);
}

/* The transform of a box as matrix(a, b, c, d, e, f), its origin taken out */
static void put_transform(char **out, char *end, const box_t *box)
{
    affine_t m;
    if (!box || !transform_of(box, &m))
    {
        put_text(out, end, "none");
        return;
    }
    const style_t *s = box->style;
    int64_t x = box->x + length_of(&s->transform_origin[0], box->w);
    int64_t y = box->y + length_of(&s->transform_origin[1], box->h);
    /* M = T(o) P T(-o), so P moves by M's move less o plus P o */
    int64_t e = ((int64_t)m.e << 10) - (x << 16) + m.a * x + m.c * y;
    int64_t f = ((int64_t)m.f << 10) - (y << 16) + m.b * x + m.d * y;
    int32_t values[6] = {m.a, m.b, m.c, m.d, (int32_t)(e >> 8), (int32_t)(f >> 8)};
    put_text(out, end, "matrix(");
    for (int i = 0; i < 6; ++i)
    {
        if (i)
            put_text(out, end, ", ");
        if (i < 4)
            put_fraction(out, end, values[i], 65536);
        else
        {
            /* moves to hundredths of a pixel */
            int32_t v = css_px(values[i]);
            put_fraction(out, end, (v < 0 ? v * 100 - 128 : v * 100 + 128) / 256, 100);
        }
    }
    put_text(out, end, ")");
}

static void put_length(char **out, char *end, const length_t *length, int32_t used)
{
    if (used >= 0)
        put_px(out, end, used);
    else if (length->kind == LENGTH_AUTO)
        put_text(out, end, "auto");
    else if (length->kind == LENGTH_NONE)
        put_text(out, end, "none");
    else if (length->percent && !length->px)
    {
        put_number(out, end, length->percent / 100);
        put_text(out, end, "%");
    }
    else
        put_px(out, end, length->px);
}

static bool word(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

/* computed(element, property): the computed value of the common properties, "" for others */
static value_t n_computed(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    uint32_t length;
    char *name = text_arg(js, argc, argv, 1, &length);
    if (!name)
        return V_EXCEPTION;
    char buffer[96], *out = buffer, *end = buffer + sizeof(buffer) - 1;
    const style_t *s =
        node && node->type == NODE_ELEMENT && connected(node) && browser_layout() ? node->style : 0;
    const box_t *box = s && node->box && node->box->node == node ? node->box : 0;
    static const char *const displays[] = {"none",
                                           "inline",
                                           "block",
                                           "inline-block",
                                           "list-item",
                                           "table",
                                           "inline-table",
                                           "table-row-group",
                                           "table-header-group",
                                           "table-footer-group",
                                           "table-row",
                                           "table-cell",
                                           "table-caption",
                                           "table-column",
                                           "flex",
                                           "inline-flex",
                                           "contents",
                                           "grid",
                                           "inline-grid"};
    static const char *const positions[] = {"static", "relative", "absolute", "fixed"};
    static const char *const floats[] = {"none", "left", "right"};
    static const char *const sides[] = {"top", "right", "bottom", "left"};
    if (!s)
    {
        if (node && node->type == NODE_ELEMENT && word(name, "display"))
            put_text(&out, end, connected(node) ? "none" : "");
    }
    else if (word(name, "display"))
        put_text(&out, end,
                 s->display < sizeof(displays) / sizeof(displays[0]) ? displays[s->display]
                                                                     : "block");
    else if (word(name, "position"))
        put_text(&out, end, positions[s->position & 3]);
    else if (word(name, "float"))
        put_text(&out, end, floats[s->float_side % 3]);
    else if (word(name, "visibility"))
        put_text(&out, end, s->hidden ? "hidden" : "visible");
    else if (word(name, "z-index"))
    {
        /* auto and 0 are kept alike */
        if (s->z_index)
            put_number(&out, end, s->z_index);
        else
            put_text(&out, end, "auto");
    }
    else if (word(name, "color"))
        put_color(&out, end, s->color);
    else if (word(name, "background-color"))
        put_color(&out, end, s->background);
    else if (word(name, "opacity"))
    {
        if (s->opacity >= 1000)
            put_text(&out, end, "1");
        else
        {
            put_text(&out, end, "0.");
            int32_t digits = s->opacity;
            if (digits < 100)
                put_text(&out, end, "0");
            if (digits < 10)
                put_text(&out, end, "0");
            while (digits && digits % 10 == 0)
                digits /= 10;
            put_number(&out, end, digits);
        }
    }
    else if (word(name, "font-size"))
        put_px(&out, end, (s->font_size + 32) >> 6);
    else if (word(name, "font-weight"))
        put_number(&out, end, s->font_weight);
    else if (word(name, "font-style"))
        put_text(&out, end, s->italic ? "italic" : "normal");
    else if (word(name, "width"))
        put_length(&out, end, &s->width,
                   box ? box->w - (s->border_box ? 0
                                                 : box->border[1] + box->border[3] +
                                                       box->padding[1] + box->padding[3])
                       : -1);
    else if (word(name, "height"))
        put_length(&out, end, &s->height,
                   box ? box->h - (s->border_box ? 0
                                                 : box->border[0] + box->border[2] +
                                                       box->padding[0] + box->padding[2])
                       : -1);
    else if (word(name, "min-width"))
        put_length(&out, end, &s->min_width, -1);
    else if (word(name, "min-height"))
        put_length(&out, end, &s->min_height, -1);
    else if (word(name, "max-width"))
        put_length(&out, end, &s->max_width, -1);
    else if (word(name, "max-height"))
        put_length(&out, end, &s->max_height, -1);
    else if (word(name, "box-sizing"))
        put_text(&out, end, s->border_box ? "border-box" : "content-box");
    else if (word(name, "overflow") || word(name, "overflow-x") || word(name, "overflow-y"))
        put_text(&out, end, s->scrolls ? "auto" : s->clip ? "hidden" : "visible");
    else if (word(name, "transform"))
        put_transform(&out, end, box);
    else if (word(name, "animation-name"))
    {
        unsigned count = s->animations ? s->animations->counts[A_NAME] : 0;
        for (unsigned i = 0; i < count; ++i)
        {
            const char *named = s->animations->items[i].name;
            put_text(&out, end, i ? ", " : "");
            put_text(&out, end, named ? named : "none");
        }
        if (!count)
            put_text(&out, end, "none");
    }
    else if (word(name, "animation-duration") || word(name, "transition-duration"))
    {
        bool animation = word(name, "animation-duration");
        unsigned count = animation ? (s->animations ? s->animations->counts[A_DURATION] : 0)
                                   : (s->transitions ? s->transitions->counts[T_DURATION] : 0);
        for (unsigned i = 0; i < count; ++i)
        {
            put_text(&out, end, i ? ", " : "");
            put_fraction(&out, end,
                         animation ? s->animations->items[i].duration
                                   : s->transitions->duration[i],
                         1000);
            put_text(&out, end, "s");
        }
        if (!count)
            put_text(&out, end, "0s");
    }
    else if (word(name, "z-index") || word(name, "transition-property"))
        put_text(&out, end, word(name, "z-index") ? "auto" : "all");
    else if (word(name, "pointer-events"))
        put_text(&out, end, "auto");
    else
        for (int i = 0; i < 4; ++i)
        {
            const char *side = sides[i];
            char wanted[32], *w = wanted, *w_end = wanted + sizeof(wanted) - 1;
            put_text(&w, w_end, "margin-");
            put_text(&w, w_end, side);
            *w = '\0';
            if (word(name, wanted))
            {
                put_length(&out, end, &s->margin[i], box ? box->margin[i] : -1);
                break;
            }
            w = wanted;
            put_text(&w, w_end, "padding-");
            put_text(&w, w_end, side);
            *w = '\0';
            if (word(name, wanted))
            {
                put_length(&out, end, &s->padding[i], box ? box->padding[i] : -1);
                break;
            }
            w = wanted;
            put_text(&w, w_end, "border-");
            put_text(&w, w_end, side);
            put_text(&w, w_end, "-width");
            *w = '\0';
            if (word(name, wanted))
            {
                put_px(&out, end, s->border_style[i] ? s->border_width[i] : 0);
                break;
            }
            w = wanted;
            put_text(&w, w_end, "border-");
            put_text(&w, w_end, side);
            put_text(&w, w_end, "-color");
            *w = '\0';
            if (word(name, wanted))
            {
                put_color(&out, end, s->border_color[i]);
                break;
            }
            if (word(name, side))
            {
                put_length(&out, end, &s->inset[i], -1);
                break;
            }
        }
    heap_free(name);
    return str_new(js, buffer, (uint32_t)(out - buffer));
}

static value_t n_view(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)argc, (void)argv, (void)magic;
    int32_t info[7];
    browser_view_info(info);
    value_t list = array_new(js, 0);
    for (int i = 0; i < 7 && list != V_EXCEPTION; ++i)
        if (!array_push(js, list, v_int(info[i])))
            return V_EXCEPTION;
    return list;
}

static value_t n_scroll(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    browser_scroll(int_arg(argc, argv, 0), int_arg(argc, argv, 1));
    return V_UNDEFINED;
}

static value_t n_media(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    uint32_t length;
    char *text = text_arg(js, argc, argv, 0, &length);
    if (!text)
        return V_EXCEPTION;
    /* Media queries need the size of the window, which any layout gave: changes of the page
       need no new one */
    if (!browser_laid_out())
        browser_layout();
    bool match = css_media_matches(text, length);
    heap_free(text);
    return v_bool(match);
}

static value_t n_hit(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    box_t *root = browser_layout();
    if (!root)
        return v_int(0);
    int32_t info[7];
    browser_view_info(info);
    int32_t zoom = info[6] ? info[6] : 100;
    int32_t x = (int_arg(argc, argv, 0) + info[2]) * zoom / 100;
    int32_t y = (int_arg(argc, argv, 1) + info[3]) * zoom / 100;
    layout_view_scroll(info[2] * zoom / 100, info[3] * zoom / 100);
    node_t *node = layout_hit(root, x, y);
    while (node && node->type != NODE_ELEMENT)
        node = node->parent;
    return handle_of(node);
}

static value_t n_focus(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self;
    if (magic == 1)
        return handle_of(browser_focus());
    browser_set_focus(node_arg(argc, argv, 0));
    return V_UNDEFINED;
}

/* picture(img): [natural width, natural height] once it came, else 0 */
static value_t n_picture(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    int32_t w, h;
    if (!node || !layout_image_size || !layout_image_size(node, &w, &h))
        return v_int(0);
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION || !array_push(js, list, v_int(w)) || !array_push(js, list, v_int(h)))
        return V_EXCEPTION;
    return list;
}

/* Scripts */

/* run(source, name, line): [true, value], or [false, exception] when it threw */
static value_t n_run(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    uint32_t length;
    char *source = text_arg(js, argc, argv, 0, &length);
    if (!source)
        return V_EXCEPTION;
    char *name = text_arg(js, argc, argv, 1, 0);
    if (!name)
    {
        heap_free(source);
        return V_EXCEPTION;
    }
    compile_t c = {0};
    c.source = source;
    c.length = length;
    c.name = name;
    c.line = (uint32_t)(int_arg(argc, argv, 2) > 0 ? int_arg(argc, argv, 2) : 1);
    c.eval_scope = V_UNDEFINED;
    value_t code = compile(js, &c);
    heap_free(source);
    value_t r = code;
    if (code != V_EXCEPTION)
    {
        js_root(js, &code);
        value_t fn = closure_new(js, pointer_of(code), 0, 0);
        js_unroot(js, 1);
        r = fn == V_EXCEPTION ? fn : js_call(js, fn, v_object(js->global), 0, 0);
    }
    heap_free(name);
    bool ok = r != V_EXCEPTION;
    if (!ok)
    {
        if (js->terminated)
            return V_EXCEPTION; /* out of time: nothing may catch it */
        r = js_catch(js);
    }
    value_t pair[2] = {v_bool(ok), r};
    return array_from(js, pair, 2);
}

static value_t n_load(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    char *url = text_arg(js, argc, argv, 1, 0);
    if (!url)
        return V_EXCEPTION;
    if (node)
        browser_load_script(node->handle, url);
    heap_free(url);
    return V_UNDEFINED;
}

static value_t n_current(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    if (argc)
    {
        node_t *node = node_arg(argc, argv, 0);
        current_script = node ? node->handle : 0;
    }
    return v_int((int32_t)current_script);
}

static value_t n_now(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)argc, (void)argv, (void)magic;
    return v_number(num_from_uint(browser_now()));
}

/* zone(): the name of the time zone of the system; zone(name, time): the minutes the zone
   adds to UTC at that time (milliseconds since 1970), or null for a zone the system does not
   know */
static value_t n_zone(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    if (argc < 2)
    {
        const char *name = region()->zone[0] ? region()->zone : "UTC";
        return str_new(js, name, text_length(name));
    }
    value_t name = arg(argc, argv, 0), time = arg(argc, argv, 1);
    if (!is_string(name) || !is_number(time))
        return V_NULL;
    uint32_t length = 0;
    char *text = str_utf8(js, name, &length);
    if (!text)
        return V_NULL;
    value_t result = region_zone_known(text)
                         ? v_number(num_from_int(region_zone_offset_at(text, num_to_int64(num_of(time)))))
                         : V_NULL;
    heap_free(text);
    return result;
}

static value_t n_describe(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    char text[512];
    js_describe(js, arg(argc, argv, 0), text, sizeof(text));
    return str_new(js, text, text_size(text));
}

static value_t n_parse_document(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    uint32_t length;
    char *html = text_arg(js, argc, argv, 0, &length);
    if (!html)
        return V_EXCEPTION;
    page_view(false);
    node_t *document = html_parse(html, length);
    heap_free(html);
    return document ? handle_of(document) : js_throw_memory(js);
}

/* Navigation */

static value_t n_address(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)argc, (void)argv;
    const char *text = magic == 2   ? browser_user_agent()
                       : magic == 1 ? browser_referrer()
                                    : browser_address();
    return str_new(js, text ? text : "", text ? text_size(text) : 0);
}

/* magic 0 navigate(url, replace), 1 state(url, replace), 2 open(url) */
static value_t n_navigate(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self;
    char *url = text_arg(js, argc, argv, 0, 0);
    if (!url)
        return V_EXCEPTION;
    bool replace = js_truthy(arg(argc, argv, 1));
    if (magic == 0)
        browser_navigate(url, replace);
    else if (magic == 1)
        browser_history_state(url, replace);
    else
        browser_open(url);
    heap_free(url);
    return V_UNDEFINED;
}

/* magic 0 reload(), 1 go(delta), 2 historyLength() */
static value_t n_history(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self;
    if (magic == 0)
        browser_reload();
    else if (magic == 1)
        browser_history_go(int_arg(argc, argv, 0));
    else
        return v_int((int32_t)browser_history_length());
    return V_UNDEFINED;
}

/* Others */

/* dialog(kind, text, initial): undefined, a boolean, or the answer of prompt (null for
   Cancel) */
static value_t n_dialog(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    int32_t kind = int_arg(argc, argv, 0);
    char *text = text_arg(js, argc, argv, 1, 0);
    if (!text)
        return V_EXCEPTION;
    char *initial = text_arg(js, argc, argv, 2, 0);
    if (!initial)
    {
        heap_free(text);
        return V_EXCEPTION;
    }
    char answer[512];
    answer[0] = '\0';
    /* The time the dialog is open is not the script's */
    uint32_t spent = browser_now() - js->started;
    ++depth;
    bool ok = browser_dialog(kind, text, initial, answer, sizeof(answer));
    --depth;
    js->started = browser_now() - spent;
    heap_free(text);
    heap_free(initial);
    if (kind == 0)
        return V_UNDEFINED;
    if (kind == 1)
        return v_bool(ok);
    return ok ? str_new(js, answer, text_size(answer)) : V_NULL;
}

static value_t n_wake(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    int32_t delay = int_arg(argc, argv, 0);
    browser_wake(delay < 0 ? UINT32_MAX : (uint32_t)delay);
    return V_UNDEFINED;
}

static value_t n_random(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    int32_t count = int_arg(argc, argv, 0);
    if (count < 0 || count > 65536)
        return js_throw_error(js, ERR_RANGE, "Too many random bytes");
    uint8_t *bytes = heap_alloc((uint32_t)count + 1);
    if (!bytes)
        return js_throw_memory(js);
    app_api->random(bytes, (uint32_t)count);
    value_t list = array_new(js, 0);
    for (int32_t i = 0; i < count && list != V_EXCEPTION; ++i)
        if (!array_push(js, list, v_int(bytes[i])))
            list = V_EXCEPTION;
    heap_free(bytes);
    return list;
}

/* SHA-1 for crypto.subtle.digest; the hashes of TLS have no SHA-1 */
static uint32_t rotate_left(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32u - n));
}

static void sha1_block(uint32_t h[5], const uint8_t *block)
{
    uint32_t w[80];
    for (unsigned i = 0; i < 16; ++i)
        w[i] = (uint32_t)block[4 * i] << 24 | (uint32_t)block[4 * i + 1] << 16 |
               (uint32_t)block[4 * i + 2] << 8 | block[4 * i + 3];
    for (unsigned i = 16; i < 80; ++i)
        w[i] = rotate_left(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (unsigned i = 0; i < 80; ++i)
    {
        uint32_t f = i < 20   ? ((b & c) | (~b & d)) + 0x5A827999u
                     : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1u
                     : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDCu
                              : (b ^ c ^ d) + 0xCA62C1D6u;
        uint32_t t = rotate_left(a, 5) + f + e + w[i];
        e = d;
        d = c;
        c = rotate_left(b, 30);
        b = a;
        a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

static void sha1(const uint8_t *data, uint32_t size, uint8_t digest[20])
{
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint32_t done = 0;
    for (; size - done >= 64; done += 64)
        sha1_block(h, data + done);
    uint8_t last[128] = {0};
    uint32_t rest = size - done;
    memcpy(last, data + done, rest);
    last[rest] = 0x80;
    uint32_t blocks = rest + 9 > 64 ? 2 : 1;
    uint32_t bits_high = size >> 29, bits_low = size << 3;
    uint8_t *end = last + 64 * blocks;
    for (unsigned i = 0; i < 4; ++i)
    {
        end[-1 - (int)i] = (uint8_t)(bits_low >> (8 * i));
        end[-5 - (int)i] = (uint8_t)(bits_high >> (8 * i));
    }
    for (uint32_t i = 0; i < blocks; ++i)
        sha1_block(h, last + 64 * i);
    for (unsigned i = 0; i < 20; ++i)
        digest[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

/* digest(name, buffer): crypto.subtle.digest done at once, an ArrayBuffer; undefined for an
   algorithm it does not know */
static value_t n_digest(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    value_t buffer = arg(argc, argv, 1);
    char *name = text_arg(js, argc, argv, 0, 0);
    if (!name)
        return V_EXCEPTION;
    uint32_t size = 0;
    const uint8_t *data = is_object(buffer) && class_of(object_of(buffer)) == CLASS_ARRAYBUFFER
                              ? array_buffer_data(object_of(buffer), &size)
                              : 0;
    uint8_t digest[64];
    uint32_t length = 0;
    if (!data)
        size = 0, data = digest;
    if (text_same(name, "SHA-1"))
    {
        sha1(data, size, digest);
        length = 20;
    }
    else if (text_same(name, "SHA-256"))
    {
        sha256(data, size, digest);
        length = 32;
    }
    else if (text_same(name, "SHA-384") || text_same(name, "SHA-512"))
    {
        sha512_t context;
        bool wide = text_same(name, "SHA-512");
        if (wide)
            sha512_start(&context);
        else
            sha384_start(&context);
        sha512_add(&context, data, size);
        sha512_finish(&context, digest);
        length = wide ? 64 : 48;
    }
    heap_free(name);
    return length ? array_buffer_from(js, digest, length) : V_UNDEFINED;
}

/* magic 0 activate(node), 1 submit(form, submitter) */
static value_t n_act(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self;
    node_t *node = node_arg(argc, argv, 0);
    if (!node)
        return V_UNDEFINED;
    if (magic == 0)
        browser_activate(node);
    else
        browser_submit(node, node_arg(argc, argv, 1));
    return V_UNDEFINED;
}

static value_t n_report(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    uint32_t length;
    char *text = text_arg(js, argc, argv, 1, &length);
    if (!text)
        return V_EXCEPTION;
    browser_report(int_arg(argc, argv, 0), text, length);
    heap_free(text);
    return V_UNDEFINED;
}

/* fetch(id, method, url, headers, body, flags): 0, or why the request cannot go */
static value_t n_fetch(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    int32_t id = int_arg(argc, argv, 0);
    char *method = text_arg(js, argc, argv, 1, 0);
    char *url = method ? text_arg(js, argc, argv, 2, 0) : 0;
    char *headers = url ? text_arg(js, argc, argv, 3, 0) : 0;
    value_t body = arg(argc, argv, 4);
    char *text = 0;
    const uint8_t *data = 0;
    uint32_t size = 0;
    value_t result = V_EXCEPTION;
    if (!headers)
        goto done;
    if (is_object(body) && class_of(object_of(body)) == CLASS_ARRAYBUFFER)
    {
        data = array_buffer_data(object_of(body), &size);
        if (!data)
            size = 0;
    }
    else if (body != V_NULL && body != V_UNDEFINED)
    {
        if (!(text = text_arg(js, argc, argv, 4, &size)))
            goto done;
        data = (const uint8_t *)text;
    }
    char error[160];
    error[0] = '\0';
    if (browser_fetch(id < 0 ? 0 : (uint32_t)id, method, url, headers, data, size,
                      int_arg(argc, argv, 5), error, sizeof(error)))
        result = v_int(0);
    else
        result = str_new(js, error, text_size(error));
done:
    heap_free(method);
    heap_free(url);
    heap_free(headers);
    heap_free(text);
    return result;
}

static value_t n_fetch_cancel(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    int32_t id = int_arg(argc, argv, 0);
    if (id > 0)
        browser_fetch_cancel((uint32_t)id);
    return V_UNDEFINED;
}

/* decode(buffer, charset): the text of bytes; UTF-8 unless the charset is another one the
   browser knows */
/* encode(text): the UTF-8 bytes of a string in a new ArrayBuffer, lone surrogates as U+FFFD */
static value_t n_encode(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    value_t text = arg(argc, argv, 0);
    if (!is_string(text))
        return array_buffer_from(js, 0, 0);
    uint32_t length = 0;
    char *bytes = str_utf8(js, text, &length);
    if (!bytes)
        return js_throw_memory(js);
    value_t buffer = array_buffer_from(js, (const uint8_t *)bytes, length);
    heap_free(bytes);
    return buffer;
}

/* undetectable(object): makes it like document.all in browsers: falsy, typeof "undefined" and
   == null, though not === undefined */
static value_t n_undetectable(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    value_t o = arg(argc, argv, 0);
    if (is_object(o))
        object_of(o)->flags |= OBJECT_HTMLDDA;
    return o;
}

/* webFile(name): the text of a file of /GUI/Web (INTL.JS), or null */
static value_t n_web_file(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    value_t name = arg(argc, argv, 0);
    if (!is_string(name))
        return V_NULL;
    uint32_t length = 0;
    char *text = str_utf8(js, name, &length);
    if (!text)
        return V_NULL;
    uint32_t size = 0;
    char *data = browser_web_file(text, &size);
    heap_free(text);
    if (!data)
        return V_NULL;
    value_t result = str_new(js, data, size);
    heap_free(data);
    return result;
}

static value_t n_decode(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    value_t buffer = arg(argc, argv, 0);
    if (!is_object(buffer) || class_of(object_of(buffer)) != CLASS_ARRAYBUFFER)
        return str_new(js, "", 0);
    uint32_t size;
    const uint8_t *data = array_buffer_data(object_of(buffer), &size);
    if (!data)
        return str_new(js, "", 0);
    char charset[48] = "";
    value_t label = arg(argc, argv, 1);
    if (is_string(label))
    {
        uint32_t n = 0;
        char *text = str_utf8(js, label, &n);
        if (text)
            text_copy(charset, text, sizeof(charset));
        heap_free(text);
    }
    uint32_t start = size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF ? 3 : 0;
    char *converted = charset[0] ? browser_decode(data, size, charset) : 0;
    value_t result = converted ? str_new(js, converted, text_size(converted))
                               : str_new(js, (const char *)data + start, size - start);
    heap_free(converted);
    return result;
}

/* video(element, operation, a, b, c): an operation of video.h on the element's media; c is an
   ArrayBuffer for VIDEO_DATA. The number it gives, 0 when it was not done. */
static value_t n_video(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    int32_t operation = int_arg(argc, argv, 1);
    if (!node || (node->tag != TAG_VIDEO && node->tag != TAG_AUDIO) || operation < VIDEO_OPEN ||
        operation > VIDEO_VOLUME)
        return v_int(0);
    const uint8_t *data = 0;
    uint32_t size = 0;
    int32_t c = 0;
    if (operation == VIDEO_DATA)
    {
        value_t buffer = arg(argc, argv, 4);
        if (!is_object(buffer) || class_of(object_of(buffer)) != CLASS_ARRAYBUFFER)
            return v_int(0);
        data = array_buffer_data(object_of(buffer), &size);
        if (!data)
            size = 0;
    }
    else
        c = int_arg(argc, argv, 4);
    return v_int(video_do(node, operation, int_arg(argc, argv, 2), int_arg(argc, argv, 3), c, data, size));
}

/* videoGet(element, field, a): a number of video.h about the element's media */
static value_t n_video_get(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    node_t *node = node_arg(argc, argv, 0);
    return v_int(node ? video_get(node, int_arg(argc, argv, 1), int_arg(argc, argv, 2)) : 0);
}

/* videoRanges(element, stream): "start,end;..." in milliseconds */
static value_t n_video_ranges(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    static char out[MEDIA_RANGE_TEXT];
    node_t *node = node_arg(argc, argv, 0);
    out[0] = '\0';
    if (node)
        video_ranges(node, (uint32_t)int_arg(argc, argv, 1), out, sizeof(out));
    return str_new(js, out, text_size(out));
}

/* cookie(): document.cookie; cookie(text) sets one */
static value_t n_cookie(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    static char out[8192];
    out[0] = '\0';
    if (argc > 0 && arg(argc, argv, 0) != V_UNDEFINED)
    {
        char *text = text_arg(js, argc, argv, 0, 0);
        if (!text)
            return V_EXCEPTION;
        browser_cookie(text, out, sizeof(out));
        heap_free(text);
        return V_UNDEFINED;
    }
    browser_cookie(0, out, sizeof(out));
    return str_new(js, out, text_size(out));
}

/* post(kind, frame, data, targetOrigin): postMessage with data cloned to a string; kind 0 to
   the frame of an iframe element, 1 to the parent window, 2 to the top window, 3 to the Worker
   whose id frame is */
static value_t n_post(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    int32_t kind = int_arg(argc, argv, 0);
    node_t *frame = kind == 3 || kind == 4 ? 0 : node_arg(argc, argv, 1);
    char *data = text_arg(js, argc, argv, 2, 0);
    if (!data)
        return V_EXCEPTION;
    char *target = text_arg(js, argc, argv, 3, 0);
    if (!target)
    {
        heap_free(data);
        return V_EXCEPTION;
    }
    if (kind == 3)
        browser_worker_post((uint32_t)int_arg(argc, argv, 1), data, text_size(data));
    else if (kind == 4)
    {
        char *name = text_arg(js, argc, argv, 1, 0);
        if (name)
            browser_post_named(name, data, text_size(data), target);
        heap_free(name);
    }
    else if (kind == 0 ? frame != 0 : kind == 1 || kind == 2)
        browser_post_message(kind, frame, data, text_size(data), target);
    heap_free(data);
    heap_free(target);
    return V_UNDEFINED;
}

/* embedded(): how many windows are above this one; 0 for a page of its own. embedded(true):
   the name of the window */
static value_t string_value(const char *text);
static value_t n_embedded(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)argv, (void)magic;
    if (argc > 0)
        return string_value(browser_frame_name());
    return v_int((int32_t)browser_frame_depth());
}

/* worker(url, type, source): starts a Worker, its id or 0; type is "classic" or "module",
   source the text of a blob: script or null. worker(id, true) stops one; worker() is true in
   the copy that runs one. */
static value_t n_worker(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    if (argc == 0)
        return browser_is_worker() ? V_TRUE : V_FALSE;
    if (!is_string(argv[0]))
    {
        frames_worker_stop((uint32_t)int_arg(argc, argv, 0));
        return V_UNDEFINED;
    }
    char *url = text_arg(js, argc, argv, 0, 0);
    char *type = url ? text_arg(js, argc, argv, 1, 0) : 0;
    char *source = 0;
    uint32_t size = 0;
    bool ok = type != 0;
    if (ok && is_string(arg(argc, argv, 2)))
        ok = (source = text_arg(js, argc, argv, 2, &size)) != 0;
    uint32_t id = ok ? browser_worker_start(url, text_same(type, "module"), source, size) : 0;
    heap_free(url);
    heap_free(type);
    heap_free(source);
    return ok ? v_int((int32_t)id) : V_EXCEPTION;
}

/* workerScript(): [module, the text of a blob: script or null] in a Worker */
static value_t n_worker_script(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)argc, (void)argv, (void)magic;
    bool module = false;
    uint32_t size = 0;
    const char *source = browser_worker_script(&module, &size);
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION)
        return list;
    js_root(js, &list);
    value_t text = source ? str_new(js, source, size) : V_NULL;
    if (text == V_EXCEPTION || !array_push(js, list, v_bool(module)) || !array_push(js, list, text))
        list = js->throwing ? V_EXCEPTION : js_throw_memory(js);
    js_unroot(js, 1);
    return list;
}

/* modulesDone(all): the module scripts without async ran, or all of them */
static value_t n_modules_done(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)magic;
    browser_modules_done(argc > 0 && argv[0] == V_TRUE);
    return V_UNDEFINED;
}

/* loadSync(url): the text of a script for importScripts, null when it could not be had */
static value_t n_load_sync(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    char *url = text_arg(js, argc, argv, 0, 0);
    if (!url)
        return V_EXCEPTION;
    uint32_t size = 0;
    char *text = browser_load_sync(url, &size);
    heap_free(url);
    if (!text)
        return V_NULL;
    value_t result = str_new(js, text, size);
    heap_free(text);
    return result;
}

/* storage(kind, op, a, b) for sessionStorage (0) and localStorage (1): op 0 length, 1 key(a),
   2 getItem(a), 3 setItem(a, b) (false over the quota), 4 removeItem(a), 5 clear. undefined
   when the document has no origin. */
static value_t n_storage(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    char origin[300];
    if (!browser_origin(origin, sizeof(origin)))
        return V_UNDEFINED;
    storage_area_t *area = storage_area(origin, int_arg(argc, argv, 0) ? 1 : 0);
    if (!area)
        return js_throw_memory(js);
    int32_t op = int_arg(argc, argv, 1);
    if (op == 0)
        return v_int((int32_t)storage_count(area));
    if (op == 1)
    {
        int32_t i = int_arg(argc, argv, 2);
        const char *key = i < 0 ? 0 : storage_key(area, (uint32_t)i);
        return key ? str_new(js, key, text_size(key)) : V_NULL;
    }
    if (op == 5)
    {
        storage_clear(area);
        return V_UNDEFINED;
    }
    char *key = text_arg(js, argc, argv, 2, 0);
    if (!key)
        return V_EXCEPTION;
    value_t result = V_UNDEFINED;
    if (op == 2)
    {
        const char *value = storage_get(area, key);
        result = value ? str_new(js, value, text_size(value)) : V_NULL;
    }
    else if (op == 3)
    {
        char *value = text_arg(js, argc, argv, 3, 0);
        if (!value)
            result = V_EXCEPTION;
        else
            result = v_bool(storage_set(area, key, value));
        heap_free(value);
    }
    else if (op == 4)
        storage_remove(area, key);
    heap_free(key);
    return result;
}

static value_t n_hooks(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)magic;
    hooks = js_host_keep(js, arg(argc, argv, 0));
    return V_UNDEFINED;
}

/* The DOM */

static const struct
{
    const char *name;
    native_t call;
    int length;
    int magic;
} natives[] = {
    {"document", n_document, 0, 0},
    {"type", n_type, 1, 0},
    {"name", n_name, 1, 0},
    {"parent", n_link, 1, 0},
    {"first", n_link, 1, 1},
    {"last", n_link, 1, 2},
    {"next", n_link, 1, 3},
    {"previous", n_link, 1, 4},
    {"data", n_data, 1, 0},
    {"setData", n_set_data, 2, 0},
    {"attr", n_attr, 2, 0},
    {"setAttr", n_set_attr, 3, 0},
    {"removeAttr", n_remove_attr, 2, 0},
    {"attrs", n_attrs, 1, 0},
    {"create", n_create, 3, 0},
    {"insert", n_insert, 3, 0},
    {"remove", n_remove, 1, 0},
    {"clone", n_clone, 2, 0},
    {"parse", n_parse, 2, 0},
    {"shadow", n_shadow, 3, 0},
    {"html", n_html, 2, 0},
    {"text", n_text, 1, 0},
    {"matches", n_matches, 2, 0},
    {"query", n_query, 3, 0},
    {"byTag", n_query, 3, 1},
    {"dashed", n_dashed, 1, 0},
    {"byClass", n_query, 3, 2},
    {"byId", n_by_id, 2, 0},
    {"generation", n_generation, 0, 0},
    {"value", n_value, 1, 0},
    {"setValue", n_set_value, 2, 0},
    {"checked", n_checked, 1, 0},
    {"setChecked", n_checked, 2, 1},
    {"rect", n_rect, 1, 0},
    {"computed", n_computed, 2, 0},
    {"view", n_view, 0, 0},
    {"scroll", n_scroll, 2, 0},
    {"scrollOf", n_scroll_of, 3, 0},
    {"sheetLoaded", n_sheet_loaded, 1, 0},
    {"sheetText", n_sheet_text, 2, 0},
    {"constructedText", n_constructed_text, 2, 0},
    {"adopt", n_adopt, 2, 0},
    {"media", n_media, 1, 0},
    {"hit", n_hit, 2, 0},
    {"focus", n_focus, 1, 0},
    {"focused", n_focus, 0, 1},
    {"picture", n_picture, 1, 0},
    {"run", n_run, 3, 0},
    {"load", n_load, 2, 0},
    {"current", n_current, 1, 0},
    {"address", n_address, 0, 0},
    {"referrer", n_address, 0, 1},
    {"agent", n_address, 0, 2},
    {"now", n_now, 0, 0},
    {"zone", n_zone, 2, 0},
    {"describe", n_describe, 1, 0},
    {"parseDocument", n_parse_document, 1, 0},
    {"navigate", n_navigate, 2, 0},
    {"state", n_navigate, 2, 1},
    {"open", n_navigate, 1, 2},
    {"reload", n_history, 0, 0},
    {"go", n_history, 1, 1},
    {"historyLength", n_history, 0, 2},
    {"dialog", n_dialog, 3, 0},
    {"wake", n_wake, 1, 0},
    {"random", n_random, 1, 0},
    {"activate", n_act, 1, 0},
    {"submit", n_act, 2, 1},
    {"report", n_report, 2, 0},
    {"hooks", n_hooks, 1, 0},
    {"fetch", n_fetch, 6, 0},
    {"fetchCancel", n_fetch_cancel, 1, 0},
    {"decode", n_decode, 2, 0},
    {"undetectable", n_undetectable, 1, 0},
    {"webFile", n_web_file, 1, 0},
    {"encode", n_encode, 1, 0},
    {"cookie", n_cookie, 1, 0},
    {"video", n_video, 5, 0},
    {"videoGet", n_video_get, 3, 0},
    {"videoRanges", n_video_ranges, 2, 0},
    {"storage", n_storage, 4, 0},
    {"post", n_post, 4, 0},
    {"worker", n_worker, 3, 0},
    {"workerScript", n_worker_script, 0, 0},
    {"modulesDone", n_modules_done, 1, 0},
    {"digest", n_digest, 2, 0},
    {"loadSync", n_load_sync, 1, 0},
    {"embedded", n_embedded, 0, 0},
};

bool dom_busy(void)
{
    return depth != 0;
}

static void report_error(const char *error)
{
    if (error[0])
        browser_report(3, error, text_size(error));
}

bool dom_start(js_t *js, node_t *document, const char *source, uint32_t size)
{
    dom_stop();
    engine = js;
    page_document = document;
    value_t natives_object = object_plain(js);
    if (natives_object == V_EXCEPTION)
        return false;
    js_root(js, &natives_object);
    for (unsigned i = 0; i < sizeof(natives) / sizeof(natives[0]); ++i)
        js_method(js, object_of(natives_object), natives[i].name, natives[i].call,
                  natives[i].length, natives[i].magic);
    js_module_natives(js, object_of(natives_object));
    char error[512];
    value_t setup = V_UNDEFINED;
    ++depth;
    bool ok = js_host_run(js, source, size, "DOM.JS", 1, &setup, error, sizeof(error));
    if (ok && js_is_callable(setup))
    {
        js_root(js, &setup);
        ok = js_host_call(js, setup, V_UNDEFINED, 1, &natives_object, 0, error, sizeof(error));
        js_unroot(js, 1);
    }
    else if (ok)
    {
        ok = false;
        text_copy(error, "DOM.JS does not give a function", sizeof(error));
    }
    --depth;
    js_unroot(js, 1);
    if (!ok)
        report_error(error);
    return ok && hooks != UINT32_MAX;
}

void dom_stop(void)
{
    for (uint32_t i = 1; i <= handle_count; ++i)
        handles[i]->handle = 0;
    heap_free(handles);
    handles = 0;
    handle_count = handle_capacity = 0;
    hooks = UINT32_MAX;
    engine = 0;
    page_document = 0;
    current_script = 0;
    depth = 0;
}

/* Calls a function of the hooks of DOM.JS as a task; its result, or undefined */
static value_t call_hook(const char *name, int argc, value_t *argv)
{
    if (!engine || hooks == UINT32_MAX || depth)
        return V_UNDEFINED;
    js_t *js = engine;
    value_t object = js_host_kept(js, hooks);
    value_t key = atom_new(js, name);
    if (!is_object(object) || key == V_EXCEPTION)
        return V_UNDEFINED;
    value_t f = js_get(js, object, key);
    if (f == V_EXCEPTION)
    {
        js_catch(js);
        return V_UNDEFINED;
    }
    char error[512];
    value_t result = V_UNDEFINED;
    ++depth;
    bool ok = js_host_call(js, f, object, argc, argv, &result, error, sizeof(error));
    --depth;
    if (!ok)
        report_error(error);
    /* A stopped run skipped the finally blocks of DOM.JS: its timers and queues start again */
    if (js_stopped(js) && !text_same(name, "recover"))
        call_hook("recover", 0, 0);
    return result;
}

static value_t string_value(const char *text)
{
    if (!text)
        return V_UNDEFINED;
    value_t s = str_new(engine, text, text_size(text));
    if (s == V_EXCEPTION)
    {
        js_catch(engine);
        return V_UNDEFINED;
    }
    return s;
}

bool dom_dispatch(node_t *target, const char *type, const dom_event_t *event)
{
    if (!engine || !target || depth)
        return true;
    js_t *js = engine;
    value_t args[11] = {handle_of(target), string_value(type)};
    for (int i = 0; i < 2; ++i)
        js_root(js, &args[i]);
    dom_event_t none = {0};
    if (!event)
        event = &none;
    args[2] = v_int(event->x);
    args[3] = v_int(event->y);
    args[4] = v_int(event->button);
    args[5] = v_int(event->buttons);
    args[6] = v_int(event->mods);
    args[7] = string_value(event->key);
    js_root(js, &args[7]);
    args[8] = string_value(event->code);
    js_root(js, &args[8]);
    args[9] = v_int((int32_t)event->key_code);
    args[10] = handle_of(event->related);
    value_t r = call_hook("dispatch", 11, args);
    js_unroot(js, 4);
    return r != V_FALSE;
}

void dom_tick(void)
{
    call_hook("tick", 0, 0);
}

void dom_script_loaded(uint32_t handle, const char *text, uint32_t length, bool ok)
{
    if (!engine || !dom_node(handle))
        return;
    value_t args[2] = {v_int((int32_t)handle), V_NULL};
    if (ok)
    {
        args[1] = str_new(engine, text, length);
        if (args[1] == V_EXCEPTION)
        {
            js_catch(engine);
            args[1] = V_NULL;
        }
    }
    js_root(engine, &args[1]);
    call_hook("loaded", 2, args);
    js_unroot(engine, 1);
}

void dom_run_script(node_t *script, const char *text, uint32_t length, const char *name)
{
    if (!engine)
        return;
    value_t args[3] = {handle_of(script), str_new(engine, text, length), string_value(name)};
    if (args[1] == V_EXCEPTION)
    {
        js_catch(engine);
        return;
    }
    js_root(engine, &args[1]);
    js_root(engine, &args[2]);
    call_hook("parsed", 3, args);
    js_unroot(engine, 2);
}

void dom_run_modules(const dom_module_t *list, uint32_t count)
{
    if (!engine)
        return;
    js_t *js = engine;
    value_t all = array_new(js, 0);
    if (all == V_EXCEPTION)
    {
        js_catch(js);
        return;
    }
    js_root(js, &all);
    for (uint32_t i = 0; i < count && all != V_EXCEPTION; ++i)
    {
        const dom_module_t *m = &list[i];
        value_t one = array_new(js, 0);
        js_root(js, &one);
        value_t src = one == V_EXCEPTION ? V_EXCEPTION : m->src ? string_value(m->src) : V_NULL;
        js_root(js, &src);
        value_t text = src == V_EXCEPTION ? V_EXCEPTION
                       : m->src           ? V_NULL
                                          : str_new(js, m->text ? m->text : "", m->size);
        if (text == V_EXCEPTION || !array_push(js, one, handle_of(m->node)) ||
            !array_push(js, one, src) || !array_push(js, one, text) ||
            !array_push(js, one, v_bool(m->async)) || !array_push(js, all, one))
            all = V_EXCEPTION;
        js_unroot(js, 2);
    }
    if (all == V_EXCEPTION)
    {
        js_catch(js);
        js_unroot(js, 1);
        browser_modules_done(true);
        return;
    }
    /* The hook gives true once it took them */
    if (call_hook("modules", 1, &all) != V_TRUE)
        browser_modules_done(true);
    js_unroot(js, 1);
}

void dom_import_map(const char *text, uint32_t size)
{
    if (!engine)
        return;
    value_t source = str_new(engine, text, size);
    if (source == V_EXCEPTION)
    {
        js_catch(engine);
        return;
    }
    js_root(engine, &source);
    call_hook("importMap", 1, &source);
    js_unroot(engine, 1);
}

void dom_fetched(uint32_t id, uint32_t status, const char *url, const char *headers,
                 const uint8_t *body, uint32_t size, int type, const char *error)
{
    if (!engine || !id)
        return;
    js_t *js = engine;
    value_t args[7] = {v_int((int32_t)id),
                       v_int((int32_t)status),
                       string_value(url),
                       V_UNDEFINED,
                       V_NULL,
                       v_int(type),
                       V_UNDEFINED};
    js_root(js, &args[2]);
    args[3] = string_value(headers);
    js_root(js, &args[3]);
    if (!error)
    {
        args[4] = array_buffer_from(js, body, size);
        if (args[4] == V_EXCEPTION)
        {
            js_catch(js);
            args[4] = V_NULL;
            error = "Out of memory";
        }
    }
    js_root(js, &args[4]);
    args[6] = string_value(error);
    js_root(js, &args[6]);
    call_hook("fetched", 7, args);
    js_unroot(js, 4);
}

void dom_message(const char *data, uint32_t size, const char *origin, int kind, node_t *frame,
                 const char *from)
{
    if (!engine || depth)
        return;
    js_t *js = engine;
    value_t args[4] = {str_new(js, data, size), V_UNDEFINED, v_int(kind),
                       kind == 5 ? V_UNDEFINED : handle_of(frame)};
    if (args[0] == V_EXCEPTION)
    {
        js_catch(js);
        return;
    }
    js_root(js, &args[0]);
    args[1] = string_value(origin);
    js_root(js, &args[1]);
    if (kind == 5)
        args[3] = string_value(from);
    js_root(js, &args[3]);
    call_hook("message", 4, args);
    js_unroot(js, 3);
}

void dom_worker_message(uint32_t id, const char *data, uint32_t size)
{
    if (!engine || depth)
        return;
    js_t *js = engine;
    value_t args[4] = {str_new(js, data, size), V_UNDEFINED, v_int(3), v_int((int32_t)id)};
    if (args[0] == V_EXCEPTION)
    {
        js_catch(js);
        return;
    }
    js_root(js, &args[0]);
    args[1] = string_value("");
    js_root(js, &args[1]);
    call_hook("message", 4, args);
    js_unroot(js, 2);
}

void dom_document_state(int state)
{
    value_t args[1] = {v_int(state)};
    call_hook("state", 1, args);
}

void dom_run_address(const char *source, uint32_t length)
{
    if (!engine)
        return;
    value_t args[1] = {str_new(engine, source, length)};
    if (args[0] == V_EXCEPTION)
    {
        js_catch(engine);
        return;
    }
    js_root(engine, &args[0]);
    call_hook("address", 1, args);
    js_unroot(engine, 1);
}
