#include "browser/engine.h"
#include "lib/heap.h"

/* HTML into nodes, after the HTML standard but simpler: implied html, head, body and tbody,
   the usual implied end tags (p, li, dd, dt, option, table parts), tables that take only table
   parts (other content goes before the table), and end tags that close the nearest open element
   of their name within its scope. Doctypes are dropped; comments, bogus ones too, stay. */

#define STACK_LIMIT 512u
#define ENTITY_NAME_LIMIT 32u

typedef struct
{
    const char *name;
    uint32_t code[2];
} entity_t;

static entity_t *entities;
static uint32_t entity_count;
static bool scripting;

void html_set_scripting(bool on)
{
    scripting = on;
}

typedef struct
{
    node_t *document;
    node_t *html;
    node_t *head;
    node_t *body;
    node_t *form;
    node_t *stack[STACK_LIMIT];
    unsigned depth;
    uint32_t order;
} builder_t;

static builder_t b;

/* Scratch space for decoded text and attributes */
static char *scratch;
static uint32_t scratch_size;
static uint32_t scratch_used;

static bool scratch_room(uint32_t more)
{
    if (scratch_used + more <= scratch_size)
        return true;
    uint32_t size = scratch_size ? scratch_size : 0x10000u;
    while (size < scratch_used + more)
        size *= 2;
    char *larger = heap_resize(scratch, size);
    if (!larger)
        return false;
    scratch = larger;
    scratch_size = size;
    return true;
}

static void scratch_put(const char *text, uint32_t length)
{
    if (scratch_room(length))
    {
        memcpy(scratch + scratch_used, text, length);
        scratch_used += length;
    }
}

/* Entities */

static uint32_t parse_code(const char **text, const char *end)
{
    uint32_t value = 0;
    while (*text < end && **text >= '0' && **text <= '9')
        value = value * 10 + (uint32_t)(*(*text)++ - '0');
    return value;
}

void html_set_entities(const char *text, uint32_t size)
{
    const char *end = text + size;
    uint32_t lines = 0;
    for (const char *p = text; p < end; ++p)
        lines += *p == '\n';
    heap_free(entities);
    entities = heap_alloc((lines + 1) * sizeof(entity_t) + size + 1);
    entity_count = 0;
    if (!entities)
        return;
    char *names = (char *)(entities + lines + 1);
    memcpy(names, text, size);
    names[size] = '\0';
    for (char *p = names, *stop = names + size; p < stop && entity_count <= lines;)
    {
        char *name = p;
        while (p < stop && *p != ' ' && *p != '\n')
            ++p;
        if (p >= stop || *p != ' ' || name[0] == '#')
        {
            while (p < stop && *p != '\n')
                ++p;
            ++p;
            continue;
        }
        *p++ = '\0';
        const char *cursor = p;
        entity_t *entity = &entities[entity_count];
        entity->name = name;
        entity->code[0] = parse_code(&cursor, stop);
        entity->code[1] = 0;
        if (cursor < stop && *cursor == ' ')
        {
            ++cursor;
            entity->code[1] = parse_code(&cursor, stop);
        }
        p = (char *)cursor;
        while (p < stop && *p != '\n')
            ++p;
        ++p;
        if (entity->code[0])
            ++entity_count;
    }
}

static const entity_t *find_entity(const char *name, uint32_t length)
{
    uint32_t low = 0, high = entity_count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        const char *candidate = entities[middle].name;
        uint32_t i = 0;
        while (i < length && candidate[i] && candidate[i] == name[i])
            ++i;
        int order = i == length     ? (candidate[i] ? -1 : 0)
                    : !candidate[i] ? 1
                                    : (uint8_t)name[i] - (uint8_t)candidate[i];
        if (!order)
            return &entities[middle];
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return 0;
}

/* A character reference at &; puts its UTF-8 into the scratch space and returns the bytes it
   took, or 0 when it is not one. */
static uint32_t reference(const char *p, const char *end, bool in_attribute)
{
    const char *start = p++;
    char out[8];
    if (p < end && *p == '#')
    {
        ++p;
        bool hex = p < end && (*p == 'x' || *p == 'X');
        p += hex;
        uint32_t value = 0;
        const char *digits = p;
        for (; p < end; ++p)
        {
            uint32_t digit;
            if (*p >= '0' && *p <= '9')
                digit = (uint32_t)(*p - '0');
            else if (hex && ascii_lower(*p) >= 'a' && ascii_lower(*p) <= 'f')
                digit = (uint32_t)(ascii_lower(*p) - 'a' + 10);
            else
                break;
            value = value < 0x110000 ? value * (hex ? 16 : 10) + digit : value;
        }
        if (p == digits)
            return 0;
        if (p < end && *p == ';')
            ++p;
        if (!value || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
            value = 0xFFFD;
        if (value >= 0x80 && value < 0xA0)
        {
            /* Windows-1252 bytes written as numbers */
            static const uint16_t cp1252[32] = {
                0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,   0x017D, 0x8F,
                0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
            value = cp1252[value - 0x80];
        }
        scratch_put(out, utf8_put(out, value));
        return (uint32_t)(p - start);
    }
    uint32_t length = 0;
    while (p + length < end && length < ENTITY_NAME_LIMIT &&
           ((p[length] >= 'a' && p[length] <= 'z') || (p[length] >= 'A' && p[length] <= 'Z') ||
            (p[length] >= '0' && p[length] <= '9')))
        ++length;
    if (!length)
        return 0;
    const entity_t *entity = 0;
    uint32_t used = length;
    if (p + length < end && p[length] == ';')
        entity = find_entity(p, length + 1), used = length + 1;
    /* Old names may come without the semicolon, but not before = or letters in attributes. */
    for (uint32_t try = length; !entity && try >= 2; --try)
    {
        entity = find_entity(p, try);
        used = try;
        if (entity && in_attribute && p + try < end &&
            (p[try] == '=' || (p[try] >= 'a' && p[try] <= 'z') ||
             (p[try] >= 'A' && p[try] <= 'Z') || (p[try] >= '0' && p[try] <= '9')))
            return 0;
    }
    if (!entity)
        return 0;
    scratch_put(out, utf8_put(out, entity->code[0]));
    if (entity->code[1])
        scratch_put(out, utf8_put(out, entity->code[1]));
    return 1 + used;
}

/* Appends text to the scratch space with references decoded. */
static void decode(const char *p, const char *end, bool in_attribute)
{
    while (p < end)
    {
        const char *run = p;
        while (p < end && *p != '&' && *p != '\0' && *p != '\r')
            ++p;
        scratch_put(run, (uint32_t)(p - run));
        if (p >= end)
            break;
        if (*p == '\0')
        {
            ++p;
            continue;
        }
        if (*p == '\r')
        {
            /* CR LF and lone CR become LF */
            scratch_put("\n", 1);
            p += p + 1 < end && p[1] == '\n' ? 2 : 1;
            continue;
        }
        uint32_t used = reference(p, end, in_attribute);
        if (used)
            p += used;
        else
            scratch_put(p++, 1);
    }
}

/* Tree */

static node_t *current(void)
{
    return b.depth ? b.stack[b.depth - 1] : b.body ? b.body : b.html;
}

static void append(node_t *parent, node_t *child)
{
    child->parent = parent;
    child->previous = parent->last;
    if (parent->last)
        parent->last->next = child;
    else
        parent->first = child;
    parent->last = child;
}

static void insert_before(node_t *parent, node_t *child, node_t *before)
{
    child->parent = parent;
    child->next = before;
    child->previous = before->previous;
    if (before->previous)
        before->previous->next = child;
    else
        parent->first = child;
    before->previous = child;
}

static node_t *element(const char *name, uint8_t tag)
{
    node_t *node = page_alloc(sizeof(node_t));
    if (!node)
        return 0;
    node->type = NODE_ELEMENT;
    node->tag = tag;
    node->name = name;
    node->order = ++b.order;
    return node;
}

static void push(node_t *node)
{
    if (b.depth < STACK_LIMIT)
        b.stack[b.depth++] = node;
}

static void pop_to(unsigned index)
{
    b.depth = index;
}

static bool is_tag(const node_t *node, uint8_t tag)
{
    return node && node->tag == tag && !node->foreign;
}

static bool table_context(const node_t *node)
{
    return node && !node->foreign &&
           (node->tag == TAG_TABLE || node->tag == TAG_TBODY || node->tag == TAG_THEAD ||
            node->tag == TAG_TFOOT || node->tag == TAG_TR);
}

static bool scope_edge(const node_t *node, bool button, bool list)
{
    if (node->foreign)
        return node->tag == TAG_SVG || node->tag == TAG_MATH;
    switch (node->tag)
    {
    case TAG_APPLET:
    case TAG_CAPTION:
    case TAG_HTML:
    case TAG_TABLE:
    case TAG_TD:
    case TAG_TH:
    case TAG_MARQUEE:
    case TAG_OBJECT:
    case TAG_TEMPLATE:
        return true;
    case TAG_BUTTON:
        return button;
    case TAG_OL:
    case TAG_UL:
        return list;
    default:
        return false;
    }
}

/* Index in the stack of an open element of the tag within scope, or -1. */
static int in_scope(uint8_t tag, bool button, bool list)
{
    for (int i = (int)b.depth - 1; i >= 0; --i)
    {
        if (is_tag(b.stack[i], tag))
            return i;
        if (scope_edge(b.stack[i], button, list))
            return -1;
    }
    return -1;
}

static int in_table_scope(uint8_t tag)
{
    for (int i = (int)b.depth - 1; i >= 0; --i)
    {
        if (is_tag(b.stack[i], tag))
            return i;
        if (b.stack[i]->tag == TAG_TABLE || b.stack[i]->tag == TAG_HTML ||
            b.stack[i]->tag == TAG_TEMPLATE)
            return -1;
    }
    return -1;
}

static void close_p(void)
{
    int at = in_scope(TAG_P, true, false);
    if (at >= 0)
        pop_to((unsigned)at);
}

static bool closes_p(uint8_t tag)
{
    switch (tag)
    {
    case TAG_ADDRESS:
    case TAG_ARTICLE:
    case TAG_ASIDE:
    case TAG_BLOCKQUOTE:
    case TAG_CENTER:
    case TAG_DETAILS:
    case TAG_DIALOG:
    case TAG_DIR:
    case TAG_DIV:
    case TAG_DL:
    case TAG_FIELDSET:
    case TAG_FIGCAPTION:
    case TAG_FIGURE:
    case TAG_FOOTER:
    case TAG_HEADER:
    case TAG_HGROUP:
    case TAG_MAIN:
    case TAG_MENU:
    case TAG_NAV:
    case TAG_OL:
    case TAG_P:
    case TAG_SEARCH:
    case TAG_SECTION:
    case TAG_SUMMARY:
    case TAG_UL:
    case TAG_H1:
    case TAG_H2:
    case TAG_H3:
    case TAG_H4:
    case TAG_H5:
    case TAG_H6:
    case TAG_PRE:
    case TAG_LISTING:
    case TAG_FORM:
    case TAG_TABLE:
    case TAG_HR:
    case TAG_XMP:
    case TAG_PLAINTEXT:
    case TAG_LI:
    case TAG_DD:
    case TAG_DT:
        return true;
    default:
        return false;
    }
}

static bool is_void(uint8_t tag)
{
    switch (tag)
    {
    case TAG_AREA:
    case TAG_BASE:
    case TAG_BR:
    case TAG_COL:
    case TAG_EMBED:
    case TAG_HR:
    case TAG_IMG:
    case TAG_INPUT:
    case TAG_LINK:
    case TAG_META:
    case TAG_PARAM:
    case TAG_SOURCE:
    case TAG_TRACK:
    case TAG_WBR:
        return true;
    default:
        return false;
    }
}

static bool table_part(uint8_t tag)
{
    switch (tag)
    {
    case TAG_CAPTION:
    case TAG_COLGROUP:
    case TAG_COL:
    case TAG_TBODY:
    case TAG_THEAD:
    case TAG_TFOOT:
    case TAG_TR:
    case TAG_TD:
    case TAG_TH:
    case TAG_SCRIPT:
    case TAG_STYLE:
    case TAG_TEMPLATE:
    case TAG_FORM:
        return true;
    default:
        return false;
    }
}

static bool head_part(uint8_t tag)
{
    return tag == TAG_BASE || tag == TAG_LINK || tag == TAG_META || tag == TAG_STYLE ||
           tag == TAG_SCRIPT || tag == TAG_TITLE || tag == TAG_TEMPLATE;
}

static void ensure_html(void)
{
    if (b.html)
        return;
    b.html = element(atom_lower("html", 4), TAG_HTML);
    if (b.html)
        append(b.document, b.html);
}

static void ensure_head(void)
{
    ensure_html();
    if (b.head || !b.html)
        return;
    b.head = element(atom_lower("head", 4), TAG_HEAD);
    if (b.head)
        append(b.html, b.head);
}

static void ensure_body(void)
{
    ensure_head();
    if (b.body || !b.html)
        return;
    b.body = element(atom_lower("body", 4), TAG_BODY);
    if (!b.body)
        return;
    append(b.html, b.body);
    b.depth = 0;
    push(b.body);
}

static void merge_attributes(node_t *target, attribute_t *list)
{
    for (attribute_t *a = list, *next; a; a = next)
    {
        next = a->next;
        if (!node_attribute(target, a->name))
        {
            a->next = target->attributes;
            target->attributes = a;
        }
    }
}

static void add_text(const char *text, uint32_t length)
{
    bool blank = true;
    for (uint32_t i = 0; i < length && blank; ++i)
        blank = is_space(text[i]);
    /* Before the body only elements of the head, such as title and style, take text. */
    if (!b.body && !b.depth)
    {
        if (blank)
            return;
        ensure_body();
        if (!b.body)
            return;
    }
    node_t *parent = current();
    node_t *before = 0;
    if (table_context(parent))
    {
        if (blank)
            return;
        /* Text in a table goes before it. */
        int at = in_table_scope(TAG_TABLE);
        if (at >= 0 && b.stack[at]->parent)
        {
            before = b.stack[at];
            parent = before->parent;
        }
    }
    node_t *last = before ? before->previous : parent->last;
    if (last && last->type == NODE_TEXT)
    {
        char *joined = page_alloc(last->length + length + 1);
        if (!joined)
            return;
        memcpy(joined, last->text, last->length);
        memcpy(joined + last->length, text, length);
        last->text = joined;
        last->length += length;
        return;
    }
    node_t *node = page_alloc(sizeof(node_t));
    if (!node)
        return;
    node->type = NODE_TEXT;
    node->text = page_text(text, length);
    node->length = node->text ? length : 0;
    node->order = ++b.order;
    if (before)
        insert_before(parent, node, before);
    else
        append(parent, node);
}

/* Comments stay in the tree, as in other browsers: scripts see them, and React marks the
   places between texts and of its suspended parts with them. Only those inside the head or
   the body are kept. */
static void add_comment(const char *text, uint32_t length)
{
    if (!b.depth)
        return;
    node_t *node = page_alloc(sizeof(node_t));
    if (!node)
        return;
    node->type = NODE_COMMENT;
    node->text = page_text(text, length);
    node->length = node->text ? length : 0;
    node->order = ++b.order;
    append(current(), node);
}

static const char *find(const char *p, const char *end, const char *stop);

static const char *read_comment(const char *p, const char *end)
{
    /* p is at "<!--"; "<!-->" and "<!--->" are empty comments */
    const char *start = p + 4;
    if (start < end && *start == '>')
    {
        add_comment("", 0);
        return start + 1;
    }
    if (start + 1 < end && start[0] == '-' && start[1] == '>')
    {
        add_comment("", 0);
        return start + 2;
    }
    const char *stop = find(start, end, "-->");
    add_comment(start, (uint32_t)(stop - start));
    return stop < end ? stop + 3 : end;
}

/* "<?...>", "<!...>" that is not a comment, a doctype or CDATA, and "</" with no letter after
   it are bogus comments: their text up to the next ">" is a comment, as in other browsers
   (lit marks the places of its parts with "<?lit$...$>") */
static const char *read_bogus(const char *p, const char *end, uint32_t skip)
{
    const char *start = p + skip, *stop = start;
    while (stop < end && *stop != '>')
        ++stop;
    add_comment(start, (uint32_t)(stop - start));
    return stop < end ? stop + 1 : end;
}

static void set_identity(node_t *node)
{
    node->id = 0;
    node->classes = 0;
    node->class_count = 0;
    const char *id = node_attribute(node, atom_lower("id", 2));
    if (id && *id)
        node->id = atom(id, text_size(id));
    if (node->tag == TAG_INPUT || node->tag == TAG_OPTION)
        node->checked =
            node_attribute(node, atom_lower(node->tag == TAG_INPUT ? "checked" : "selected",
                                            node->tag == TAG_INPUT ? 7 : 8)) != 0;
    const char *classes = node_attribute(node, atom_lower("class", 5));
    if (!classes)
        return;
    uint32_t count = 0;
    for (const char *p = classes; *p;)
    {
        while (is_space(*p))
            ++p;
        if (!*p)
            break;
        ++count;
        while (*p && !is_space(*p))
            ++p;
    }
    if (!count || !(node->classes = page_alloc(count * sizeof(const char *))))
        return;
    for (const char *p = classes; *p && node->class_count < count;)
    {
        while (is_space(*p))
            ++p;
        const char *start = p;
        while (*p && !is_space(*p))
            ++p;
        if (p > start)
            node->classes[node->class_count++] = atom(start, (uint32_t)(p - start));
    }
}

/* The names of SVG attributes with capitals, which the tokenizer made small (HTML's table of
   adjusted SVG attributes): getAttribute("viewBox") finds them as in other browsers */
static void svg_attribute_case(node_t *node)
{
    static const char *const names[] = {
        "attributeName", "attributeType", "baseFrequency", "baseProfile", "calcMode", "clipPathUnits",
        "diffuseConstant", "edgeMode", "filterUnits", "glyphRef", "gradientTransform", "gradientUnits",
        "kernelMatrix", "kernelUnitLength", "keyPoints", "keySplines", "keyTimes", "lengthAdjust",
        "limitingConeAngle", "markerHeight", "markerUnits", "markerWidth", "maskContentUnits",
        "maskUnits", "numOctaves", "pathLength", "patternContentUnits", "patternTransform",
        "patternUnits", "pointsAtX", "pointsAtY", "pointsAtZ", "preserveAlpha", "preserveAspectRatio",
        "primitiveUnits", "refX", "refY", "repeatCount", "repeatDur", "requiredExtensions",
        "requiredFeatures", "specularConstant", "specularExponent", "spreadMethod", "startOffset",
        "stdDeviation", "stitchTiles", "surfaceScale", "systemLanguage", "tableValues", "targetX",
        "targetY", "textLength", "viewBox", "viewTarget", "xChannelSelector", "yChannelSelector",
        "zoomAndPan"};
    for (attribute_t *a = node->attributes; a; a = a->next)
    {
        uint32_t length = text_size(a->name);
        for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
            if (text_size(names[i]) == length && same_nocase(names[i], length, a->name))
            {
                a->name = atom(names[i], length);
                break;
            }
    }
}

static void start_tag(const char *name, attribute_t *attributes, bool self_closing)
{
    uint8_t tag = atom_tag(name);
    ensure_html();
    if (!b.html)
        return;
    node_t *parent = current();
    bool foreign = b.body && parent->foreign && parent != b.body;
    if (foreign)
        tag = TAG_OTHER;
    if (tag == TAG_HTML)
    {
        merge_attributes(b.html, attributes);
        return;
    }
    if (!b.body)
    {
        if (tag == TAG_HEAD)
        {
            ensure_head();
            return;
        }
        if (head_part(tag) || tag == TAG_NOSCRIPT)
        {
            ensure_head();
            node_t *node = element(name, tag);
            if (!node || !b.head)
                return;
            node->attributes = attributes;
            set_identity(node);
            append(b.head, node);
            if (!is_void(tag))
            {
                b.depth = 0;
                push(node);
            }
            return;
        }
        if (tag == TAG_BODY)
        {
            ensure_body();
            if (b.body)
            {
                b.body->attributes = attributes;
                set_identity(b.body);
            }
            return;
        }
        /* Text in the head ends it: nothing is open there but the element itself. */
        b.depth = 0;
        ensure_body();
        if (!b.body)
            return;
        parent = current();
    }
    else if (b.depth && b.stack[0] != b.body)
    {
        /* An element of the head is still open, such as an unclosed title. */
        b.depth = 0;
        push(b.body);
        parent = current();
    }
    if (tag == TAG_BODY)
    {
        merge_attributes(b.body, attributes);
        return;
    }
    if (tag == TAG_HEAD)
        return;
    if (!foreign)
    {
        if (closes_p(tag))
            close_p();
        if (tag >= TAG_H1 && tag <= TAG_H6 && current()->tag >= TAG_H1 && current()->tag <= TAG_H6)
            pop_to(b.depth - 1);
        if (tag == TAG_LI || tag == TAG_DD || tag == TAG_DT)
            for (int i = (int)b.depth - 1; i >= 0; --i)
            {
                node_t *open = b.stack[i];
                bool match = tag == TAG_LI ? open->tag == TAG_LI
                                           : open->tag == TAG_DD || open->tag == TAG_DT;
                if (match)
                {
                    pop_to((unsigned)i);
                    break;
                }
                if (scope_edge(open, true, true) ||
                    (open->tag != TAG_ADDRESS && open->tag != TAG_DIV && open->tag != TAG_P &&
                     closes_p(open->tag)))
                    break;
            }
        if (tag == TAG_A || tag == TAG_NOBR || tag == TAG_BUTTON)
        {
            int at = in_scope(tag, false, false);
            if (at >= 0)
                pop_to((unsigned)at);
        }
        if (tag == TAG_OPTION && is_tag(current(), TAG_OPTION))
            pop_to(b.depth - 1);
        if (tag == TAG_OPTGROUP)
        {
            if (is_tag(current(), TAG_OPTION))
                pop_to(b.depth - 1);
            if (is_tag(current(), TAG_OPTGROUP))
                pop_to(b.depth - 1);
        }
        if (tag == TAG_FORM && b.form)
            return;
        if (tag == TAG_CAPTION || tag == TAG_COLGROUP || tag == TAG_TBODY || tag == TAG_THEAD ||
            tag == TAG_TFOOT || tag == TAG_TR || tag == TAG_TD || tag == TAG_TH || tag == TAG_COL)
        {
            int table = in_table_scope(TAG_TABLE);
            if (table < 0)
            {
                if (tag != TAG_COL)
                    return; /* table parts outside tables are dropped */
            }
            else if (tag == TAG_TR || tag == TAG_TD || tag == TAG_TH)
            {
                while (b.depth > (unsigned)table + 1 && !is_tag(current(), TAG_TBODY) &&
                       !is_tag(current(), TAG_THEAD) && !is_tag(current(), TAG_TFOOT) &&
                       !(tag != TAG_TR && is_tag(current(), TAG_TR)))
                    pop_to(b.depth - 1);
                if (is_tag(current(), TAG_TABLE))
                {
                    node_t *group = element(atom_lower("tbody", 5), TAG_TBODY);
                    if (!group)
                        return;
                    append(current(), group);
                    push(group);
                }
                if (tag != TAG_TR && !is_tag(current(), TAG_TR))
                {
                    node_t *row = element(atom_lower("tr", 2), TAG_TR);
                    if (!row)
                        return;
                    append(current(), row);
                    push(row);
                }
            }
            else if (tag != TAG_COL)
                pop_to((unsigned)table + 1);
        }
    }
    node_t *node = element(name, tag);
    if (!node)
        return;
    node->attributes = attributes;
    node->foreign = foreign || tag == TAG_SVG || tag == TAG_MATH;
    node_mark_custom(node);
    if (node->foreign)
        svg_attribute_case(node);
    set_identity(node);
    parent = current();
    if (!foreign && table_context(parent) && !table_part(tag))
    {
        int at = in_table_scope(TAG_TABLE);
        if (at >= 0 && b.stack[at]->parent)
            insert_before(b.stack[at]->parent, node, b.stack[at]);
        else
            append(parent, node);
    }
    else
        append(parent, node);
    if (tag == TAG_FORM)
        b.form = node;
    if (is_void(tag) || (self_closing && node->foreign))
        return;
    push(node);
}

static void end_tag(const char *name)
{
    uint8_t tag = atom_tag(name);
    if (!b.body)
    {
        if (b.depth && b.stack[b.depth - 1]->name == name)
            pop_to(b.depth - 1);
        return;
    }
    if (b.depth && b.stack[0] != b.body)
    {
        b.depth = 0;
        push(b.body);
    }
    switch (tag)
    {
    case TAG_BODY:
    case TAG_HTML:
    case TAG_HEAD:
        return;
    case TAG_BR:
        start_tag(name, 0, false);
        return;
    case TAG_FORM:
        b.form = 0;
        break;
    default:
        break;
    }
    bool table = tag == TAG_TABLE || tag == TAG_TBODY || tag == TAG_THEAD || tag == TAG_TFOOT ||
                 tag == TAG_TR || tag == TAG_TD || tag == TAG_TH || tag == TAG_CAPTION;
    for (int i = (int)b.depth - 1; i > 0; --i)
    {
        node_t *open = b.stack[i];
        if (open->name == name)
        {
            pop_to((unsigned)i);
            return;
        }
        if (open->foreign)
            continue;
        if (table ? (open->tag == TAG_TABLE && tag != TAG_TABLE)
            : (tag == TAG_P || tag == TAG_LI || tag == TAG_DD || tag == TAG_DT)
                ? scope_edge(open, tag == TAG_P, tag == TAG_LI)
                : scope_edge(open, false, false))
            return;
    }
}

/* Tokenizer */

static bool name_char(char c)
{
    return c && !is_space(c) && c != '/' && c != '>';
}

/* Finds </name (any case) followed by a space, / or >; returns end when missing. */
static const char *find_end_tag(const char *p, const char *end, const char *name)
{
    uint32_t length = text_size(name);
    for (; p + 2 + length <= end; ++p)
    {
        if (p[0] != '<' || p[1] != '/' || !same_nocase(p + 2, length, name))
            continue;
        const char *after = p + 2 + length;
        if (after >= end || is_space(*after) || *after == '/' || *after == '>')
            return p;
    }
    return end;
}

/* Where stop begins, or end. */
static const char *find(const char *p, const char *end, const char *stop)
{
    uint32_t length = text_size(stop);
    for (; p + length <= end; ++p)
    {
        uint32_t i = 0;
        while (i < length && p[i] == stop[i])
            ++i;
        if (i == length)
            return p;
    }
    return end;
}

static const char *skip_past(const char *p, const char *end, const char *stop)
{
    const char *at = find(p, end, stop);
    return at == end ? end : at + text_size(stop);
}

static const char *read_tag(const char *p, const char *end)
{
    bool closing = *++p == '/';
    p += closing;
    const char *name_start = p;
    while (p < end && name_char(*p))
        ++p;
    const char *name = atom_lower(name_start, (uint32_t)(p - name_start));
    attribute_t *first = 0, **last = &first;
    bool self_closing = false;
    while (p < end && *p != '>')
    {
        if (is_space(*p))
        {
            ++p;
            continue;
        }
        if (*p == '/')
        {
            self_closing = p + 1 < end && p[1] == '>';
            ++p;
            continue;
        }
        const char *attribute_start = p++;
        while (p < end && !is_space(*p) && *p != '/' && *p != '>' && *p != '=')
            ++p;
        const char *attribute_end = p;
        while (p < end && is_space(*p))
            ++p;
        const char *value = "";
        uint32_t value_length = 0;
        bool decoded = false;
        if (p < end && *p == '=')
        {
            ++p;
            while (p < end && is_space(*p))
                ++p;
            const char *value_start;
            if (p < end && (*p == '"' || *p == '\''))
            {
                char quote = *p++;
                value_start = p;
                while (p < end && *p != quote)
                    ++p;
                value = value_start;
                value_length = (uint32_t)(p - value_start);
                p += p < end;
            }
            else
            {
                value_start = p;
                while (p < end && !is_space(*p) && *p != '>')
                    ++p;
                value = value_start;
                value_length = (uint32_t)(p - value_start);
            }
            decoded = true;
        }
        if (closing)
            continue;
        const char *attribute_name =
            atom_lower(attribute_start, (uint32_t)(attribute_end - attribute_start));
        bool seen = false;
        for (attribute_t *a = first; a && !seen; a = a->next)
            seen = a->name == attribute_name;
        if (seen)
            continue;
        attribute_t *attribute = page_alloc(sizeof(attribute_t));
        if (!attribute)
            continue;
        attribute->name = attribute_name;
        if (decoded)
        {
            scratch_used = 0;
            decode(value, value + value_length, true);
            attribute->value = page_text(scratch, scratch_used);
        }
        else
            attribute->value = page_text("", 0);
        if (!attribute->value)
            continue;
        *last = attribute;
        last = &attribute->next;
    }
    p += p < end;
    if (!*name)
        return p;
    if (closing)
    {
        end_tag(name);
        return p;
    }
    start_tag(name, first, self_closing);
    uint8_t tag = atom_tag(name);
    node_t *open = current();
    if (open->name != name || open->foreign)
        return p;
    /* Raw text: scripts and styles keep their text as it is; titles and text areas decode
       references. A newline right after <pre> or <textarea> is dropped. */
    if (tag == TAG_SCRIPT || tag == TAG_STYLE || tag == TAG_XMP || tag == TAG_IFRAME ||
        tag == TAG_NOEMBED || tag == TAG_NOFRAMES || tag == TAG_TITLE || tag == TAG_TEXTAREA ||
        (tag == TAG_NOSCRIPT && scripting))
    {
        const char *stop = find_end_tag(p, end, name);
        if (tag == TAG_TEXTAREA && p < stop && *p == '\n')
            ++p;
        if (tag == TAG_TITLE || tag == TAG_TEXTAREA)
        {
            scratch_used = 0;
            decode(p, stop, false);
            if (scratch_used)
                add_text(scratch, scratch_used);
        }
        else if (stop > p && (tag == TAG_STYLE || tag == TAG_XMP || tag == TAG_SCRIPT))
            add_text(p, (uint32_t)(stop - p));
        p = stop;
        if (p < end)
        {
            p = skip_past(p, end, ">");
            end_tag(name);
        }
        return p;
    }
    if (tag == TAG_PLAINTEXT)
    {
        add_text(p, (uint32_t)(end - p));
        return end;
    }
    if ((tag == TAG_PRE || tag == TAG_LISTING) && p < end && *p == '\n')
        ++p;
    return p;
}

node_t *html_parse(const char *data, uint32_t size)
{
    b = (builder_t){0};
    b.document = page_alloc(sizeof(node_t));
    if (!b.document)
        return 0;
    b.document->type = NODE_DOCUMENT;
    const char *p = data, *end = data + size;
    if (size >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF)
        p += 3;
    while (p < end && !page_full())
    {
        if (*p == '<' && p + 1 < end)
        {
            char next = p[1];
            if (next == '!')
            {
                if (p + 3 < end && p[2] == '-' && p[3] == '-')
                    p = read_comment(p, end);
                else if (p + 8 < end && p[2] == '[' && same_nocase(p + 3, 6, "cdata["))
                {
                    const char *start = p + 9, *stop = find(start, end, "]]>");
                    if (b.body && current()->foreign && stop > start)
                        add_text(start, (uint32_t)(stop - start));
                    p = stop < end ? stop + 3 : end;
                }
                else if (p + 8 < end && same_nocase(p + 2, 7, "doctype"))
                    p = skip_past(p, end, ">");
                else
                    p = read_bogus(p, end, 2);
                continue;
            }
            if (next == '?' || (next == '/' && p + 2 < end && p[2] != '>' &&
                                !((p[2] >= 'a' && p[2] <= 'z') || (p[2] >= 'A' && p[2] <= 'Z'))))
            {
                p = read_bogus(p, end, next == '?' ? 1 : 2);
                continue;
            }
            if ((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z') ||
                (next == '/' && p + 2 < end &&
                 ((p[2] >= 'a' && p[2] <= 'z') || (p[2] >= 'A' && p[2] <= 'Z'))))
            {
                p = read_tag(p, end);
                continue;
            }
        }
        const char *start = p++;
        while (p < end && *p != '<')
            ++p;
        scratch_used = 0;
        decode(start, p, false);
        if (scratch_used)
            add_text(scratch, scratch_used);
    }
    ensure_body();
    heap_free(scratch);
    scratch = 0;
    scratch_size = scratch_used = 0;
    html_declarative_shadows(b.document);
    return b.document;
}

const char *node_attribute(const node_t *node, const char *name)
{
    if (!node || node->type != NODE_ELEMENT)
        return 0;
    for (const attribute_t *a = node->attributes; a; a = a->next)
        if (a->name == name)
            return a->value;
    /* SVG keeps the case of names (viewBox from the page or from setAttribute), the parts that
       draw ask in small letters */
    if (node->foreign && name)
        for (const attribute_t *a = node->attributes; a; a = a->next)
            if (same_nocase(a->name, text_size(a->name), name))
                return a->value;
    return 0;
}

const char *node_attribute_text(const node_t *node, const char *name)
{
    return node_attribute(node, atom_lower(name, text_size(name)));
}

void node_mark_custom(node_t *element)
{
    element->flags &= (uint8_t)~NODE_UNDEFINED;
    if (element->type != NODE_ELEMENT || element->foreign || !element->name)
        return;
    for (const char *c = element->name; *c; ++c)
        if (*c == '-')
        {
            element->flags |= NODE_UNDEFINED;
            return;
        }
}

/* Shadow trees */

static bool same_string(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static bool is_slot(const node_t *n)
{
    return n->type == NODE_ELEMENT && n->tag == TAG_SLOT && !n->foreign;
}

node_t *node_tree_root(const node_t *n)
{
    while (n->parent)
        n = n->parent;
    return (node_t *)n;
}

node_t *node_top(const node_t *n)
{
    for (unsigned hops = 0; n && hops < 256; ++hops)
    {
        n = node_tree_root(n);
        if (!node_is_shadow_root(n))
            return (node_t *)n;
        n = n->shadow;
    }
    return 0;
}

node_t *node_tree_host(const node_t *n)
{
    const node_t *root = node_tree_root(n);
    return node_is_shadow_root(root) ? root->shadow : 0;
}

static void slots_current(const node_t *host)
{
    if (host->flags & NODE_SLOTS_DIRTY)
        node_assign_slots((node_t *)host);
}

node_t *node_flat_parent(const node_t *n)
{
    node_t *p = n->parent;
    if (!p)
        return 0;
    if (p->type == NODE_ELEMENT && p->shadow)
    {
        slots_current(p);
        return n->slot;
    }
    if (node_is_shadow_root(p))
        return p->shadow;
    return p;
}

node_t *node_flat_first(const node_t *n)
{
    if (n->type == NODE_ELEMENT && n->shadow)
        return n->shadow->first;
    if (is_slot(n))
    {
        node_t *host = node_tree_host(n);
        if (host)
        {
            slots_current(host);
            for (node_t *c = host->first; c; c = c->next)
                if (c->slot == n)
                    return c;
        }
    }
    return n->first;
}

node_t *node_flat_next(const node_t *child, const node_t *flat_parent)
{
    if (flat_parent && child->parent != flat_parent && child->slot == flat_parent)
    {
        for (node_t *c = child->next; c; c = c->next)
            if (c->slot == flat_parent)
                return c;
        return 0;
    }
    return child->next;
}

/* The next node after n under top, not entering shadow trees */
static node_t *tree_next(const node_t *n, const node_t *top)
{
    if (n->first)
        return n->first;
    while (n != top && !n->next)
        n = n->parent;
    return n == top ? 0 : n->next;
}

void node_assign_slots(node_t *host)
{
    host->flags &= (uint8_t)~NODE_SLOTS_DIRTY;
    node_t *root = host->shadow;
    if (!root)
    {
        for (node_t *c = host->first; c; c = c->next)
            c->slot = 0;
        return;
    }
    if (root->flags & NODE_MANUAL)
    {
        /* scripts chose: only slots still in the tree keep what they were given */
        for (node_t *c = host->first; c; c = c->next)
            if (c->slot && node_tree_root(c->slot) != root)
                c->slot = 0;
        return;
    }
    const char *a_slot = atom_lower("slot", 4), *a_name = atom_lower("name", 4);
    node_t *slots[128];
    unsigned count = 0;
    bool more = false;
    for (node_t *n = root->first; n; n = tree_next(n, root))
        if (is_slot(n))
        {
            if (count < sizeof(slots) / sizeof(slots[0]))
                slots[count++] = n;
            else
                more = true;
        }
    for (node_t *c = host->first; c; c = c->next)
    {
        c->slot = 0;
        if (c->type != NODE_ELEMENT && c->type != NODE_TEXT)
            continue;
        const char *want = c->type == NODE_ELEMENT ? node_attribute(c, a_slot) : 0;
        if (!want)
            want = "";
        for (unsigned i = 0; i < count && !c->slot; ++i)
        {
            const char *name = node_attribute(slots[i], a_name);
            if (same_string(name ? name : "", want))
                c->slot = slots[i];
        }
        for (node_t *n = more && !c->slot ? slots[count - 1] : 0; n && !c->slot;
             n = tree_next(n, root))
            if (is_slot(n))
            {
                const char *name = node_attribute(n, a_name);
                if (n != slots[count - 1] && same_string(name ? name : "", want))
                    c->slot = n;
            }
    }
}

void node_slots_changed(const node_t *node)
{
    /* the host itself, the host of a child, the host of a shadow tree */
    if (node->type == NODE_ELEMENT && node->shadow)
        ((node_t *)node)->flags |= NODE_SLOTS_DIRTY;
    if (node->parent && node->parent->type == NODE_ELEMENT && node->parent->shadow)
        node->parent->flags |= NODE_SLOTS_DIRTY;
    node_t *host = node_tree_host(node);
    if (host)
        host->flags |= NODE_SLOTS_DIRTY;
}

node_t *node_flat_walk(const node_t *n, const node_t *top, bool inside)
{
    node_t *first = inside ? node_flat_first(n) : 0;
    if (first)
        return first;
    for (;;)
    {
        if (n == top)
            return 0;
        node_t *up = node_flat_parent(n);
        if (!up)
            return 0;
        node_t *next = node_flat_next(n, up);
        if (next)
            return next;
        n = up;
    }
}

static uint32_t shadow_count;

uint32_t node_shadow_count(void)
{
    return shadow_count;
}

node_t *node_attach_shadow(node_t *host, uint8_t flags)
{
    ++shadow_count;
    node_t *root = page_alloc(sizeof(node_t));
    if (!root)
        return 0;
    root->type = NODE_FRAGMENT;
    root->flags = flags;
    root->shadow = host;
    root->scope = SCOPE_NONE;
    host->shadow = root;
    host->flags |= NODE_SLOTS_DIRTY;
    return root;
}

static void declarative_shadows(node_t *top, unsigned depth)
{
    const char *mode_name = atom_lower("shadowrootmode", 14);
    for (node_t *n = top; n;)
    {
        const char *mode = n->type == NODE_ELEMENT && n->tag == TAG_TEMPLATE && !n->foreign
                               ? node_attribute(n, mode_name)
                               : 0;
        node_t *host = n->parent;
        bool open = mode && same_nocase(mode, text_size(mode), "open");
        if (n == top || (!open && !(mode && same_nocase(mode, text_size(mode), "closed"))) ||
            !host || host->type != NODE_ELEMENT || host->shadow || depth > 32)
        {
            n = node_walk_next(n, top);
            continue;
        }
        node_t *next = node_walk_after(n, top);
        uint8_t flags = (uint8_t)((open ? 0 : NODE_CLOSED) |
                                  (node_attribute_text(n, "shadowrootdelegatesfocus") ? NODE_DELEGATES_FOCUS : 0) |
                                  (node_attribute_text(n, "shadowrootclonable") ? NODE_CLONABLE : 0) |
                                  (node_attribute_text(n, "shadowrootserializable") ? NODE_SERIALIZABLE : 0));
        node_t *root = node_attach_shadow(host, flags);
        if (!root)
            return;
        /* the template goes, what it held goes into the shadow root */
        root->first = n->first;
        root->last = n->last;
        for (node_t *c = root->first; c; c = c->next)
            c->parent = root;
        n->first = n->last = 0;
        if (n->previous)
            n->previous->next = n->next;
        else
            host->first = n->next;
        if (n->next)
            n->next->previous = n->previous;
        else
            host->last = n->previous;
        n->parent = n->next = n->previous = 0;
        declarative_shadows(root, depth + 1);
        n = next;
    }
}

void html_declarative_shadows(node_t *top)
{
    declarative_shadows(top, 0);
}

node_t *node_walk_next(const node_t *n, const node_t *top)
{
    if (n->type == NODE_ELEMENT && n->shadow)
        return n->shadow;
    if (n->first)
        return n->first;
    return node_walk_after(n, top);
}

node_t *node_walk_after(const node_t *n, const node_t *top)
{
    for (;;)
    {
        if (n == top)
            return 0;
        if (n->next)
            return n->next;
        if (n->parent)
        {
            n = n->parent;
            continue;
        }
        if (node_is_shadow_root(n))
        {
            node_t *host = n->shadow;
            if (host->first)
                return host->first;
            n = host;
            continue;
        }
        return 0;
    }
}

node_t *node_find_tag(node_t *from, uint8_t tag)
{
    for (node_t *node = from; node;)
    {
        if (node->type == NODE_ELEMENT && node->tag == tag && !node->foreign)
            return node;
        if (node->first)
            node = node->first;
        else
        {
            while (node && !node->next && node != from)
                node = node->parent;
            if (!node || node == from)
                return 0;
            node = node->next;
        }
    }
    return 0;
}

static bool same_text(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

node_t *node_find_id(node_t *document, const char *id)
{
    const char *wanted = atom(id, text_size(id));
    const char *name = atom_lower("name", 4);
    for (node_t *node = document; node;)
    {
        const char *anchor = node->tag == TAG_A ? node_attribute(node, name) : 0;
        if (node->type == NODE_ELEMENT && (node->id == wanted || (anchor && same_text(anchor, id))))
            return node;
        if (node->first)
            node = node->first;
        else
        {
            while (node && !node->next)
                node = node->parent;
            if (!node)
                return 0;
            node = node->next;
        }
    }
    return 0;
}

static void gather_text(const node_t *node, char *target, uint32_t capacity, uint32_t *length,
                        bool *space)
{
    for (const node_t *child = node->first; child; child = child->next)
    {
        if (child->type == NODE_TEXT)
            for (uint32_t i = 0; i < child->length; ++i)
            {
                char c = child->text[i];
                if (is_space(c))
                {
                    *space = *length > 0;
                    continue;
                }
                if (*space && *length + 1 < capacity)
                    target[(*length)++] = ' ';
                *space = false;
                if (*length + 1 < capacity)
                    target[(*length)++] = c;
            }
        else if (child->type == NODE_ELEMENT && child->tag != TAG_SCRIPT && child->tag != TAG_STYLE)
            gather_text(child, target, capacity, length, space);
    }
}

void node_text(const node_t *node, char *target, uint32_t capacity)
{
    uint32_t length = 0;
    bool space = false;
    if (!capacity)
        return;
    gather_text(node, target, capacity, &length, &space);
    /* Do not end inside a UTF-8 sequence. */
    if (length + 1 >= capacity)
        while (length && ((uint8_t)target[length - 1] & 0xC0) == 0x80)
            --length;
    if (length && (uint8_t)target[length - 1] >= 0xC0)
        --length;
    target[length] = '\0';
}

/* For scripts */

void node_set_identity(node_t *node)
{
    bool checked = node->checked;
    set_identity(node);
    node->checked = checked;
}

void node_renumber(node_t *parent)
{
    uint32_t count = 0;
    for (node_t *child = parent->first; child; child = child->next)
        if (child->type == NODE_ELEMENT)
            child->index = ++count;
    for (node_t *child = parent->first; child; child = child->next)
        if (child->type == NODE_ELEMENT)
            child->siblings = count;
}

node_t *html_parse_fragment(const node_t *context, const char *data, uint32_t size)
{
    builder_t saved = b;
    b = (builder_t){0};
    node_t *fragment = page_alloc(sizeof(node_t));
    node_t *inside = page_alloc(sizeof(node_t));
    if (!fragment || !inside)
    {
        b = saved;
        return 0;
    }
    fragment->type = NODE_FRAGMENT;
    /* The context stands in for html, head and body, so that every element goes inside it. */
    inside->type = NODE_ELEMENT;
    inside->tag = context && context->type == NODE_ELEMENT ? context->tag : TAG_BODY;
    inside->name = context && context->type == NODE_ELEMENT ? context->name : atom_lower("body", 4);
    inside->foreign = context ? context->foreign : 0;
    b.document = fragment;
    b.html = b.head = b.body = inside;
    push(inside);
    const char *p = data, *end = data + size;
    while (p < end && !page_full())
    {
        if (*p == '<' && p + 1 < end)
        {
            char next = p[1];
            if (next == '!')
            {
                if (p + 3 < end && p[2] == '-' && p[3] == '-')
                    p = read_comment(p, end);
                else if (p + 8 < end && same_nocase(p + 2, 7, "doctype"))
                    p = skip_past(p, end, ">");
                else
                    p = read_bogus(p, end, 2);
                continue;
            }
            if (next == '?' || (next == '/' && p + 2 < end && p[2] != '>' &&
                                !((p[2] >= 'a' && p[2] <= 'z') || (p[2] >= 'A' && p[2] <= 'Z'))))
            {
                p = read_bogus(p, end, next == '?' ? 1 : 2);
                continue;
            }
            if ((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z') ||
                (next == '/' && p + 2 < end &&
                 ((p[2] >= 'a' && p[2] <= 'z') || (p[2] >= 'A' && p[2] <= 'Z'))))
            {
                p = read_tag(p, end);
                continue;
            }
        }
        const char *start = p++;
        while (p < end && *p != '<')
            ++p;
        scratch_used = 0;
        decode(start, p, false);
        if (scratch_used)
            add_text(scratch, scratch_used);
    }
    heap_free(scratch);
    scratch = 0;
    scratch_size = scratch_used = 0;
    /* The children move from the stand-in to the fragment. */
    fragment->first = inside->first;
    fragment->last = inside->last;
    for (node_t *child = fragment->first; child; child = child->next)
        child->parent = fragment;
    b = saved;
    return fragment;
}

typedef struct
{
    char *out;
    uint32_t capacity;
    uint32_t length;
} writer_t;

static void put(writer_t *w, const char *text, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i, ++w->length)
        if (w->length < w->capacity)
            w->out[w->length] = text[i];
}

static void put_text(writer_t *w, const char *text)
{
    put(w, text, text_size(text));
}

static void put_escaped(writer_t *w, const char *text, uint32_t length, bool in_attribute)
{
    for (uint32_t i = 0; i < length; ++i)
    {
        char c = text[i];
        if (c == '&')
            put_text(w, "&amp;");
        else if (c == '<' && !in_attribute)
            put_text(w, "&lt;");
        else if (c == '>' && !in_attribute)
            put_text(w, "&gt;");
        else if (c == '"' && in_attribute)
            put_text(w, "&quot;");
        else if ((uint8_t)c == 0xC2 && i + 1 < length && (uint8_t)text[i + 1] == 0xA0)
        {
            put_text(w, "&nbsp;");
            ++i;
        }
        else
            put(w, &c, 1);
    }
}

static bool raw_text(const node_t *node)
{
    return node && node->type == NODE_ELEMENT && !node->foreign &&
           (node->tag == TAG_SCRIPT || node->tag == TAG_STYLE || node->tag == TAG_XMP ||
            node->tag == TAG_IFRAME || node->tag == TAG_NOEMBED || node->tag == TAG_NOFRAMES ||
            node->tag == TAG_PLAINTEXT || (node->tag == TAG_NOSCRIPT && scripting));
}

/* getHTML: shadow roots that go into the HTML as templates */
static bool serial_serializable;
static const node_t *const *serial_roots;
static uint32_t serial_root_count;

void html_serialize_shadows(bool serializable, const node_t *const *roots, uint32_t count)
{
    serial_serializable = serializable;
    serial_roots = roots;
    serial_root_count = count;
}

static void serialize(writer_t *w, const node_t *node);

static void serialize_shadow(writer_t *w, const node_t *root)
{
    bool listed = serial_serializable && (root->flags & NODE_SERIALIZABLE);
    for (uint32_t i = 0; i < serial_root_count && !listed; ++i)
        listed = serial_roots[i] == root;
    if (!listed)
        return;
    put_text(w, root->flags & NODE_CLOSED ? "<template shadowrootmode=\"closed\""
                                           : "<template shadowrootmode=\"open\"");
    if (root->flags & NODE_DELEGATES_FOCUS)
        put_text(w, " shadowrootdelegatesfocus=\"\"");
    if (root->flags & NODE_CLONABLE)
        put_text(w, " shadowrootclonable=\"\"");
    if (root->flags & NODE_SERIALIZABLE)
        put_text(w, " shadowrootserializable=\"\"");
    put_text(w, ">");
    for (const node_t *child = root->first; child; child = child->next)
        serialize(w, child);
    put_text(w, "</template>");
}

static void serialize(writer_t *w, const node_t *node)
{
    switch (node->type)
    {
    case NODE_TEXT:
        if (raw_text(node->parent))
            put(w, node->text, node->length);
        else
            put_escaped(w, node->text, node->length, false);
        return;
    case NODE_COMMENT:
        put_text(w, "<!--");
        put(w, node->text, node->length);
        put_text(w, "-->");
        return;
    case NODE_ELEMENT:
        put_text(w, "<");
        put_text(w, node->name);
        for (const attribute_t *a = node->attributes; a; a = a->next)
        {
            put_text(w, " ");
            put_text(w, a->name);
            put_text(w, "=\"");
            put_escaped(w, a->value, text_size(a->value), true);
            put_text(w, "\"");
        }
        put_text(w, ">");
        if (is_void(node->tag) && !node->foreign)
            return;
        if (node->shadow)
            serialize_shadow(w, node->shadow);
        for (const node_t *child = node->first; child; child = child->next)
            serialize(w, child);
        put_text(w, "</");
        put_text(w, node->name);
        put_text(w, ">");
        return;
    default:
        for (const node_t *child = node->first; child; child = child->next)
            serialize(w, child);
    }
}

uint32_t html_serialize(const node_t *node, bool outer, char *out, uint32_t capacity)
{
    writer_t w = {out, capacity, 0};
    if (outer)
        serialize(&w, node);
    else
    {
        if (node->type == NODE_ELEMENT && node->shadow)
            serialize_shadow(&w, node->shadow);
        for (const node_t *child = node->first; child; child = child->next)
            serialize(&w, child);
    }
    return w.length;
}
