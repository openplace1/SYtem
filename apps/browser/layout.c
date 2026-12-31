#include "browser/engine.h"
#include "lib/heap.h"

/* Layout: boxes for the styled elements, then their places. Block boxes stack with collapsing
   margins, floats narrow the lines beside them, lines break at spaces, tables size their columns
   from the widths of the cells, and flex containers share out their room. All places are page
   pixels. A box laid out before its place is known is moved there afterwards with everything in
   it. */

#define PENDING_LIMIT 1024u
#define COLUMN_LIMIT 1000u
#define OPEN_LIMIT 64u
#define FLOAT_WAIT 32u
#define BOX_SEEN 0x80u /* absolute boxes on the list; inline boxes with a place */
#define FAR 0x3FFFFFFF

image_size_t layout_image_size;

typedef struct float_area
{
    struct float_area *next;
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
    uint8_t side;
} float_area_t;

/* A block formatting context: its floats, and the top of the last one, as later floats go no
   higher. */
typedef struct
{
    float_area_t *floats;
    int32_t top;
} bfc_t;

/* Margins that touch, collapsed into one: the largest positive and the most negative. */
typedef struct
{
    int32_t positive;
    int32_t negative;
} margin_t;

typedef struct
{
    bfc_t *bfc;
    int32_t left; /* content box of the containing block */
    int32_t width;
    int32_t height; /* a definite height, for percentages; -1 when not known */
} flow_t;

enum
{
    ITEM_TEXT,
    ITEM_OPEN,
    ITEM_CLOSE,
    ITEM_ATOMIC,
    ITEM_BREAK,
    ITEM_FLOAT,
    ITEM_ABSOLUTE,
    ITEM_TAB
};

/* Inline content as a list: words with the spaces after them, inline box edges and whole boxes. */
typedef struct
{
    box_t *box;
    uint32_t offset;
    uint32_t length;
    int32_t width; /* 1/64 px, without the spaces after it */
    int32_t space; /* 1/64 px of the spaces after it */
    uint8_t kind;
    bool breakable;   /* a line may end after it */
    bool collapsible; /* spaces that go at the start and the end of a line */
} item_t;

typedef struct positioned
{
    struct positioned *next;
    box_t *box;
} positioned_t;

typedef struct
{
    box_t **rows;
    uint32_t row_count;
    box_t **cells;
    uint32_t *cell_row;
    uint32_t *cell_column;
    uint32_t cell_count;
    uint32_t columns;
    int32_t *min;
    int32_t *max;
    int32_t *width;
    int32_t *x;
    int32_t *percent;
    bool *fixed;
    int32_t overlap; /* collapsed borders: how much neighbouring cells overlap */
} grid_t;

static layout_view_t view;
static box_t *pending[PENDING_LIMIT];
static unsigned pending_count;
/* Where the boxes of the formatting context being laid out begin; those below wait outside it,
   as an inline block's do while it is laid out in its line */
static unsigned pending_base;
static positioned_t *absolute_first;
static positioned_t **absolute_last;
static box_t *marker_wanted;
static bool after_space;
static item_t *scratch;
static uint32_t scratch_count;
static uint32_t scratch_capacity;
static uint32_t busy[COLUMN_LIMIT];

/* Numbers */

static int32_t larger(int32_t a, int32_t b)
{
    return a > b ? a : b;
}

static int32_t smaller(int32_t a, int32_t b)
{
    return a < b ? a : b;
}

static int16_t clamp16(int32_t value)
{
    return (int16_t)(value < -30000 ? -30000 : value > 30000 ? 30000 : value);
}

/* a * b / c without overflow; the program has no 64-bit division. */
static int32_t muldiv(int32_t a, int32_t b, int32_t c)
{
    if (!c)
        return 0;
    int64_t product = (int64_t)a * b;
    bool negative = (product < 0) != (c < 0);
    uint64_t n = product < 0 ? (uint64_t)-product : (uint64_t)product;
    uint32_t d = c < 0 ? (uint32_t)-c : (uint32_t)c;
    uint64_t q;
    if (n <= 0xFFFFFFFFu)
        q = (uint32_t)n / d;
    else
    {
        uint64_t r = 0;
        q = 0;
        for (int bit = 63; bit >= 0; --bit)
        {
            r = r << 1 | (n >> bit & 1u);
            if (r >= d)
            {
                r -= d;
                q |= (uint64_t)1 << bit;
            }
        }
    }
    if (q > 0x7FFFFFFFu)
        q = 0x7FFFFFFFu;
    return negative ? -(int32_t)q : (int32_t)q;
}

static int32_t parse_int(const char *text, int32_t fallback)
{
    if (!text)
        return fallback;
    while (is_space(*text))
        ++text;
    bool negative = *text == '-';
    text += *text == '-' || *text == '+';
    if (*text < '0' || *text > '9')
        return fallback;
    int32_t value = 0;
    while (*text >= '0' && *text <= '9')
    {
        if (value < 10000000)
            value = value * 10 + (*text - '0');
        ++text;
    }
    return negative ? -value : value;
}

static void margin_add(margin_t *m, int32_t value)
{
    if (value > m->positive)
        m->positive = value;
    if (value < m->negative)
        m->negative = value;
}

static int32_t margin_sum(const margin_t *m)
{
    return m->positive + m->negative;
}

/* Box tree */

static box_t *new_box(uint8_t type, const style_t *style, node_t *node, box_t *parent)
{
    box_t *b = page_alloc(sizeof(box_t));
    if (!b)
        return 0;
    b->type = type;
    b->style = style;
    b->node = node;
    b->colspan = b->rowspan = 1;
    b->min_content = b->max_content = -1;
    if (parent)
    {
        b->parent = parent;
        if (parent->last)
            parent->last->next = b;
        else
            parent->first = b;
        parent->last = b;
    }
    if (node && !node->box)
        node->box = b;
    return b;
}

/* Upper and lower case for Latin, Greek and Cyrillic; other letters stay. */
static uint32_t case_map(uint32_t c, bool upper)
{
    if (c < 0x80)
        return upper ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (upper)
    {
        if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
            return c - 32;
        if (c == 0xFF)
            return 0x178;
        if (c >= 0x100 && c <= 0x17F)
        {
            if (c == 0x131)
                return 'I';
            if (c == 0x17F)
                return 'S';
            if (c == 0x130 || c == 0x138 || c == 0x149 || c == 0x178)
                return c;
            if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
                return c & 1u ? c : c - 1;
            return c & 1u ? c - 1 : c;
        }
        if (c == 0x3C2)
            return 0x3A3;
        if (c >= 0x3B1 && c <= 0x3C9)
            return c - 32;
        if (c >= 0x430 && c <= 0x44F)
            return c - 32;
        if (c >= 0x450 && c <= 0x45F)
            return c - 80;
        return c;
    }
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return c + 32;
    if (c == 0x178)
        return 0xFF;
    if (c >= 0x100 && c <= 0x17F)
    {
        if (c == 0x130)
            return 'i';
        if (c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17F)
            return c;
        if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
            return c & 1u ? c + 1 : c;
        return c & 1u ? c : c + 1;
    }
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2)
        return c + 32;
    if (c >= 0x410 && c <= 0x42F)
        return c + 32;
    if (c >= 0x400 && c <= 0x40F)
        return c + 80;
    return c;
}

/* Text after white space handling and text-transform. Spaces collapse across the text of one
   inline formatting context, which after_space follows. */
static void build_text(const char *text, uint32_t length, const style_t *s, node_t *node,
                       box_t *parent)
{
    uint8_t space = s->white_space;
    bool collapse = space == SPACE_NORMAL || space == SPACE_NOWRAP || space == SPACE_PRE_LINE;
    bool newlines = !(space == SPACE_NORMAL || space == SPACE_NOWRAP);
    char *out = page_alloc(length + 1);
    if (!out)
        return;
    uint32_t n = 0;
    bool word_start = after_space;
    const char *p = text, *end = text + length;
    while (p < end)
    {
        char c = *p;
        if (is_space(c))
        {
            ++p;
            if (c == '\r')
            {
                if (p < end && *p == '\n')
                    continue;
                c = '\n';
            }
            word_start = true;
            if (c == '\n' && newlines)
            {
                while (collapse && n && out[n - 1] == ' ')
                    --n;
                out[n++] = '\n';
                after_space = true;
            }
            else if (collapse)
            {
                if (!after_space)
                    out[n++] = ' ';
                after_space = true;
            }
            else
            {
                out[n++] = c == '\t' ? '\t' : ' ';
                after_space = false;
            }
            continue;
        }
        const char *start = p;
        uint32_t character = utf8_next(&p, end);
        uint32_t mapped = character;
        if (s->text_transform == TRANSFORM_UPPER ||
            (s->text_transform == TRANSFORM_CAPITALIZE && word_start))
            mapped = case_map(character, true);
        else if (s->text_transform == TRANSFORM_LOWER)
            mapped = case_map(character, false);
        /* The mapped letters are never longer in UTF-8 than the letters they replace. */
        if (mapped != character)
            n += utf8_put(out + n, mapped);
        else
            while (start < p)
                out[n++] = *start++;
        word_start = false;
        after_space = false;
    }
    if (!n)
        return;
    box_t *b = new_box(BOX_TEXT, s, node, parent);
    if (b)
    {
        b->text = out;
        b->length = n;
    }
}

static void roman(char *text, uint32_t *length, int32_t value, bool upper)
{
    static const int32_t values[] = {1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1};
    static const char *const letters[] = {"m",  "cm", "d",  "cd", "c",  "xc", "l",
                                          "xl", "x",  "ix", "v",  "iv", "i"};
    for (unsigned i = 0; i < 13; ++i)
        while (value >= values[i] && *length < 24)
        {
            for (const char *p = letters[i]; *p; ++p)
                text[(*length)++] = upper ? (char)(*p - 32) : *p;
            value -= values[i];
        }
}

uint32_t layout_marker(const box_t *b, char *text)
{
    uint32_t length = 0;
    int32_t value = b->marker_value;
    switch (b->marker)
    {
    case LIST_DISC:
        return utf8_put(text, 0x2022);
    case LIST_CIRCLE:
        return utf8_put(text, 0x25E6);
    case LIST_SQUARE:
        return utf8_put(text, 0x25AA);
    case LIST_DISCLOSURE_CLOSED:
        return utf8_put(text, 0x25B8);
    case LIST_DISCLOSURE_OPEN:
        return utf8_put(text, 0x25BE);
    case LIST_NONE:
        return 0;
    default:
        break;
    }
    if (value <= 0 ||
        ((b->marker == LIST_LOWER_ROMAN || b->marker == LIST_UPPER_ROMAN) && value >= 4000) ||
        b->marker == LIST_DECIMAL || b->marker == LIST_DECIMAL_ZERO)
    {
        char digits[12];
        uint32_t count = 0;
        bool negative = value < 0;
        uint32_t magnitude = negative ? (uint32_t)-value : (uint32_t)value;
        do
            digits[count++] = (char)('0' + magnitude % 10);
        while ((magnitude /= 10) && count < 11);
        if (negative)
            text[length++] = '-';
        if (b->marker == LIST_DECIMAL_ZERO && count == 1 && !negative)
            text[length++] = '0';
        while (count)
            text[length++] = digits[--count];
    }
    else if (b->marker == LIST_LOWER_ROMAN || b->marker == LIST_UPPER_ROMAN)
        roman(text, &length, value, b->marker == LIST_UPPER_ROMAN);
    else if (b->marker == LIST_LOWER_GREEK)
    {
        char letters[8];
        uint32_t count = 0;
        for (int32_t v = value; v > 0 && count < 4; v = (v - 1) / 24)
        {
            uint32_t letter = 0x3B1 + (uint32_t)((v - 1) % 24);
            letters[count++] = (char)(letter >= 0x3C2 ? letter + 1 : letter) - (char)0x3B1;
        }
        while (count)
            length += utf8_put(text + length, 0x3B1u + (uint8_t)letters[--count]);
    }
    else
    {
        char letters[8];
        uint32_t count = 0;
        for (int32_t v = value; v > 0 && count < 6; v = (v - 1) / 26)
            letters[count++] = (char)((b->marker == LIST_UPPER_ALPHA ? 'A' : 'a') + (v - 1) % 26);
        while (count)
            text[length++] = letters[--count];
    }
    text[length++] = '.';
    return length;
}

static bool replaced(const node_t *n)
{
    switch (n->tag)
    {
    case TAG_IMG:
    case TAG_INPUT:
    case TAG_SELECT:
    case TAG_TEXTAREA:
    case TAG_SVG:
    case TAG_VIDEO:
    case TAG_AUDIO:
    case TAG_IFRAME:
    case TAG_CANVAS:
    case TAG_EMBED:
    case TAG_OBJECT:
    case TAG_APPLET:
        return true;
    default:
        return false;
    }
}

static void build_children(node_t *n, box_t *parent);

static void build_generated(node_t *n, const style_t *s, box_t *parent)
{
    uint8_t type = BOX_INLINE, flags = 0;
    switch (s->display)
    {
    case DISPLAY_INLINE:
        break;
    case DISPLAY_INLINE_BLOCK:
    case DISPLAY_INLINE_TABLE:
    case DISPLAY_INLINE_FLEX:
    case DISPLAY_INLINE_GRID:
        type = BOX_BLOCK;
        flags = BOX_INLINE_LEVEL;
        break;
    default:
        type = BOX_BLOCK;
        break;
    }
    if (s->position == POSITION_ABSOLUTE || s->position == POSITION_FIXED)
        type = BOX_BLOCK, flags = BOX_ABSOLUTE;
    else if (s->float_side != FLOAT_NONE)
        type = BOX_BLOCK, flags = BOX_FLOAT;
    bool saved = after_space;
    box_t *b = new_box(type, s, n, parent);
    if (!b)
        return;
    b->flags = flags;
    if (type == BOX_BLOCK)
        after_space = true;
    build_text(s->content, text_size(s->content), s, n, b);
    if (flags & (BOX_FLOAT | BOX_ABSOLUTE))
        after_space = saved;
    else if (type == BOX_BLOCK)
        after_space = !(flags & BOX_INLINE_LEVEL);
}

static void build_node(node_t *n, box_t *parent, int32_t ordinal)
{
    if (n->type == NODE_TEXT)
    {
        const node_t *up = node_flat_parent(n);
        if (n->length && up && up->style)
            build_text(n->text, n->length, up->style, n, parent);
        return;
    }
    const style_t *s = n->style;
    if (n->type != NODE_ELEMENT || !s || s->display == DISPLAY_NONE ||
        s->display == DISPLAY_TABLE_COLUMN)
        return;
    if (s->display == DISPLAY_CONTENTS && !replaced(n))
    {
        if (n->before)
            build_generated(n, n->before, parent);
        build_children(n, parent);
        if (n->after)
            build_generated(n, n->after, parent);
        return;
    }
    if (n->tag == TAG_BR && !(s->float_side || s->position >= POSITION_ABSOLUTE))
    {
        new_box(BOX_BREAK, s, n, parent);
        after_space = true;
        return;
    }
    if (n->tag == TAG_WBR)
    {
        build_text("\xE2\x80\x8B", 3, s, n, parent);
        return;
    }
    uint8_t type = BOX_BLOCK, flags = 0;
    switch (s->display)
    {
    case DISPLAY_INLINE:
        type = BOX_INLINE;
        break;
    case DISPLAY_INLINE_BLOCK:
        flags = BOX_INLINE_LEVEL;
        break;
    case DISPLAY_TABLE:
        type = BOX_TABLE;
        break;
    case DISPLAY_INLINE_TABLE:
        type = BOX_TABLE;
        flags = BOX_INLINE_LEVEL;
        break;
    case DISPLAY_TABLE_ROW_GROUP:
    case DISPLAY_TABLE_HEADER_GROUP:
    case DISPLAY_TABLE_FOOTER_GROUP:
        type = BOX_ROW_GROUP;
        break;
    case DISPLAY_TABLE_ROW:
        type = BOX_ROW;
        break;
    case DISPLAY_TABLE_CELL:
        type = BOX_CELL;
        break;
    case DISPLAY_TABLE_CAPTION:
        type = BOX_CAPTION;
        break;
    case DISPLAY_FLEX:
        type = BOX_FLEX;
        break;
    case DISPLAY_INLINE_FLEX:
        type = BOX_FLEX;
        flags = BOX_INLINE_LEVEL;
        break;
    case DISPLAY_GRID:
        type = BOX_GRID;
        break;
    case DISPLAY_INLINE_GRID:
        type = BOX_GRID;
        flags = BOX_INLINE_LEVEL;
        break;
    case DISPLAY_LIST_ITEM:
        flags = BOX_LIST_ITEM;
        break;
    default:
        break;
    }
    bool is_replaced = replaced(n);
    if (is_replaced)
    {
        type = BOX_REPLACED;
        flags = s->display == DISPLAY_INLINE || s->display == DISPLAY_INLINE_BLOCK ||
                        s->display == DISPLAY_INLINE_TABLE || s->display == DISPLAY_INLINE_FLEX ||
                        s->display == DISPLAY_INLINE_GRID
                    ? BOX_INLINE_LEVEL
                    : 0;
    }
    if (s->position == POSITION_ABSOLUTE || s->position == POSITION_FIXED)
        flags = (uint8_t)((flags & BOX_LIST_ITEM) | BOX_ABSOLUTE);
    else if (s->float_side != FLOAT_NONE)
        flags = (uint8_t)((flags & BOX_LIST_ITEM) | BOX_FLOAT);
    if (type == BOX_INLINE && (flags & (BOX_ABSOLUTE | BOX_FLOAT)))
        type = BOX_BLOCK;
    bool saved = after_space;
    box_t *b = new_box(type, s, n, parent);
    if (!b)
        return;
    b->flags = flags;
    if (type == BOX_CELL)
    {
        int32_t span = parse_int(node_attribute_text(n, "colspan"), 1);
        b->colspan =
            (uint16_t)(span<1 ? 1 : span>(int32_t) COLUMN_LIMIT ? (int32_t)COLUMN_LIMIT : span);
        span = parse_int(node_attribute_text(n, "rowspan"), 1);
        b->rowspan = (uint16_t)(span < 1 ? 1 : span > 65534 ? 65534 : span);
    }
    if (is_replaced)
    {
        after_space = flags & (BOX_FLOAT | BOX_ABSOLUTE) ? saved : !(flags & BOX_INLINE_LEVEL);
        return;
    }
    if (type != BOX_INLINE)
        after_space = true;
    if (flags & BOX_LIST_ITEM)
    {
        b->marker = s->list_style;
        b->marker_value = ordinal;
        if (s->list_inside &&
            (b->marker == LIST_DISCLOSURE_CLOSED || b->marker == LIST_DISCLOSURE_OPEN))
        {
            /* Fonts seldom have the triangles: room for one drawn */
            build_text("\xC2\xA0\xC2\xA0\xC2\xA0 ", 7, s, n, b);
            b->marker_inside = true;
        }
        else if (s->list_inside && b->marker != LIST_NONE)
        {
            char text[40];
            uint32_t length = layout_marker(b, text);
            text[length++] = ' ';
            build_text(text, length, s, n, b);
            b->marker = LIST_NONE;
        }
    }
    if (n->before)
        build_generated(n, n->before, b);
    build_children(n, b);
    if (n->after)
        build_generated(n, n->after, b);
    if (flags & (BOX_FLOAT | BOX_ABSOLUTE))
        after_space = saved;
    else if (type != BOX_INLINE)
        after_space = !(flags & BOX_INLINE_LEVEL);
}

static void build_children(node_t *n, box_t *parent)
{
    int32_t counter = 0;
    if (n->type == NODE_ELEMENT && n->tag == TAG_OL)
        counter = parse_int(node_attribute_text(n, "start"), 1) - 1;
    /* A closed details shows its summary only; the styles hide elements, this the text */
    bool closed =
        n->type == NODE_ELEMENT && n->tag == TAG_DETAILS && !node_attribute_text(n, "open");
    for (node_t *c = node_flat_first(n); c; c = node_flat_next(c, n))
    {
        if (closed && c->type == NODE_TEXT)
            continue;
        int32_t ordinal = 0;
        if (c->type == NODE_ELEMENT && c->style && c->style->display == DISPLAY_LIST_ITEM)
        {
            counter = parse_int(node_attribute_text(c, "value"), counter + 1);
            ordinal = counter;
        }
        build_node(c, parent, ordinal);
    }
}

/* Anonymous boxes, so that every box holds children it can lay out */

static bool inline_level(const box_t *b)
{
    return b->type == BOX_TEXT || b->type == BOX_INLINE || b->type == BOX_BREAK ||
           (b->flags & BOX_INLINE_LEVEL);
}

static bool out_of_flow(const box_t *b)
{
    return (b->flags & (BOX_FLOAT | BOX_ABSOLUTE)) != 0;
}

static bool block_level(const box_t *b)
{
    return !inline_level(b) && !out_of_flow(b);
}

static bool space_text(const box_t *b)
{
    if (b->type != BOX_TEXT)
        return false;
    for (uint32_t i = 0; i < b->length; ++i)
        if (b->text[i] != ' ' && b->text[i] != '\n' && b->text[i] != '\t')
            return false;
    return true;
}

/* Moves the children from first to last, which come after before, into a new box in their place. */
static box_t *wrap(box_t *parent, box_t *before, box_t *first, box_t *last, uint8_t type,
                   uint8_t display)
{
    box_t *w = page_alloc(sizeof(box_t));
    style_t *style = w ? css_anonymous(parent->style, display) : 0;
    if (!style)
        return 0;
    w->type = type;
    w->flags = BOX_ANONYMOUS;
    w->style = style;
    w->colspan = w->rowspan = 1;
    w->min_content = w->max_content = -1;
    w->parent = parent;
    w->next = last->next;
    last->next = 0;
    w->first = first;
    w->last = last;
    for (box_t *c = first; c; c = c->next)
        c->parent = w;
    if (before)
        before->next = w;
    else
        parent->first = w;
    if (!w->next)
        parent->last = w;
    return w;
}

static void unlink_box(box_t *parent, box_t *before, box_t *b)
{
    if (before)
        before->next = b->next;
    else
        parent->first = b->next;
    if (parent->last == b)
        parent->last = before;
}

/* Inline content mixed with blocks goes into anonymous blocks. */
static void fix_block(box_t *b)
{
    bool inlines = false, blocks = false;
    for (box_t *c = b->first; c; c = c->next)
        if (!out_of_flow(c))
        {
            if (inline_level(c))
                inlines = true;
            else
                blocks = true;
        }
    if (!blocks)
    {
        if (inlines)
            b->flags |= BOX_INLINE_CONTENT;
        return;
    }
    if (!inlines)
        return;
    box_t *before = 0;
    for (box_t *c = b->first; c;)
    {
        if (block_level(c))
        {
            before = c;
            c = c->next;
            continue;
        }
        box_t *last = c;
        bool content = !out_of_flow(c) && !space_text(c);
        while (last->next && !block_level(last->next))
        {
            last = last->next;
            content = content || (!out_of_flow(last) && !space_text(last));
        }
        box_t *stop = last->next;
        if (!content)
        {
            /* Spaces between blocks go; floats and absolute boxes stay. */
            for (box_t *x = c; x != stop;)
            {
                box_t *next = x->next;
                if (space_text(x))
                    unlink_box(b, before, x);
                else
                    before = x;
                x = next;
            }
            c = stop;
            continue;
        }
        box_t *w = wrap(b, before, c, last, BOX_BLOCK, DISPLAY_BLOCK);
        if (!w)
            return;
        w->flags |= BOX_INLINE_CONTENT;
        before = w;
        c = w->next;
    }
}

/* Every child of a flex container is a block: text runs get anonymous blocks. */
static void fix_flex(box_t *f)
{
    box_t *before = 0;
    for (box_t *c = f->first; c;)
    {
        if (c->flags & BOX_ABSOLUTE)
        {
            before = c;
            c = c->next;
            continue;
        }
        if (c->type == BOX_TEXT || c->type == BOX_BREAK)
        {
            box_t *last = c;
            bool content = !space_text(c) && c->type == BOX_TEXT;
            while (last->next && (last->next->type == BOX_TEXT || last->next->type == BOX_BREAK))
            {
                last = last->next;
                content = content || (last->type == BOX_TEXT && !space_text(last));
            }
            box_t *stop = last->next;
            if (!content)
            {
                for (box_t *x = c; x != stop;)
                {
                    box_t *next = x->next;
                    unlink_box(f, before, x);
                    x = next;
                }
                c = stop;
                continue;
            }
            box_t *w = wrap(f, before, c, last, BOX_BLOCK, DISPLAY_BLOCK);
            if (!w)
                return;
            w->flags |= BOX_INLINE_CONTENT;
            before = w;
            c = w->next;
            continue;
        }
        c->flags &= (uint8_t)~(BOX_INLINE_LEVEL | BOX_FLOAT);
        if (c->type == BOX_INLINE)
        {
            c->type = BOX_BLOCK;
            fix_block(c);
        }
        before = c;
        c = c->next;
    }
}

static void fix_row(box_t *row)
{
    box_t *before = 0;
    for (box_t *c = row->first; c;)
    {
        box_t *next = c->next;
        if (c->type == BOX_CELL)
        {
            before = c;
            c = next;
            continue;
        }
        if (space_text(c))
        {
            unlink_box(row, before, c);
            c = next;
            continue;
        }
        box_t *last = c;
        while (last->next && last->next->type != BOX_CELL)
            last = last->next;
        box_t *cell = wrap(row, before, c, last, BOX_CELL, DISPLAY_TABLE_CELL);
        if (!cell)
            return;
        fix_block(cell);
        before = cell;
        c = cell->next;
    }
}

static void fix_group(box_t *group)
{
    box_t *before = 0;
    for (box_t *c = group->first; c;)
    {
        box_t *next = c->next;
        if (c->type == BOX_ROW)
        {
            before = c;
            c = next;
            continue;
        }
        if (space_text(c))
        {
            unlink_box(group, before, c);
            c = next;
            continue;
        }
        box_t *last = c;
        while (last->next && last->next->type != BOX_ROW)
            last = last->next;
        box_t *row = wrap(group, before, c, last, BOX_ROW, DISPLAY_TABLE_ROW);
        if (!row)
            return;
        fix_row(row);
        before = row;
        c = row->next;
    }
}

static void fix_table(box_t *table)
{
    box_t *before = 0;
    for (box_t *c = table->first; c;)
    {
        box_t *next = c->next;
        if (c->type == BOX_ROW_GROUP || c->type == BOX_CAPTION)
        {
            before = c;
            c = next;
            continue;
        }
        if (space_text(c))
        {
            unlink_box(table, before, c);
            c = next;
            continue;
        }
        box_t *last = c;
        while (last->next && last->next->type != BOX_ROW_GROUP && last->next->type != BOX_CAPTION)
            last = last->next;
        box_t *group = wrap(table, before, c, last, BOX_ROW_GROUP, DISPLAY_TABLE_ROW_GROUP);
        if (!group)
            return;
        fix_group(group);
        before = group;
        c = group->next;
    }
}

static bool table_part(const box_t *b)
{
    return b->type == BOX_ROW_GROUP || b->type == BOX_ROW || b->type == BOX_CELL;
}

/* Rows and cells outside a table get one. */
static void fix_orphans(box_t *parent)
{
    box_t *before = 0;
    for (box_t *c = parent->first; c;)
    {
        if (c->type == BOX_CAPTION)
            c->type = BOX_BLOCK;
        if (!table_part(c))
        {
            before = c;
            c = c->next;
            continue;
        }
        box_t *last = c;
        while (last->next && (table_part(last->next) || space_text(last->next)))
            last = last->next;
        box_t *table = wrap(parent, before, c, last, BOX_TABLE, DISPLAY_TABLE);
        if (!table)
            return;
        fix_table(table);
        before = table;
        c = table->next;
    }
}

static void fix(box_t *b, unsigned depth)
{
    if (depth < 600)
        for (box_t *c = b->first; c; c = c->next)
            fix(c, depth + 1);
    if (b->type != BOX_TABLE && b->type != BOX_ROW_GROUP && b->type != BOX_ROW)
        fix_orphans(b);
    if (b->type == BOX_INLINE)
        for (box_t *c = b->first; c; c = c->next)
            if (block_level(c))
            {
                b->type = BOX_BLOCK;
                break;
            }
    switch (b->type)
    {
    case BOX_BLOCK:
    case BOX_CELL:
    case BOX_CAPTION:
        fix_block(b);
        break;
    case BOX_FLEX:
    case BOX_GRID:
        fix_flex(b);
        break;
    case BOX_TABLE:
        fix_table(b);
        break;
    case BOX_ROW_GROUP:
        fix_group(b);
        break;
    case BOX_ROW:
        fix_row(b);
        break;
    default:
        break;
    }
}

/* Moving boxes */

static void shift_lines(box_t *b, int32_t dx, int32_t dy)
{
    for (line_t *l = b->lines; l; l = l->next)
    {
        l->y += dy;
        l->baseline += dy;
        for (fragment_t *f = l->first; f; f = f->next)
        {
            f->x += dx;
            f->y += dy;
            f->baseline += dy;
        }
    }
}

static void translate(box_t *b, int32_t dx, int32_t dy)
{
    if (!dx && !dy)
        return;
    b->x += dx;
    b->y += dy;
    b->static_x += dx;
    b->static_y += dy;
    if (b->marker_y)
        b->marker_y += dy;
    shift_lines(b, dx, dy);
    for (box_t *c = b->first; c; c = c->next)
        translate(c, dx, dy);
}

/* Moves the content of a box but not the box, as for vertical-align in cells. */
static void translate_inside(box_t *b, int32_t dy)
{
    if (!dy)
        return;
    shift_lines(b, 0, dy);
    if (b->marker_y)
        b->marker_y += dy;
    for (box_t *c = b->first; c; c = c->next)
        translate(c, 0, dy);
}

/* Sizes */

static int32_t edges_x(const box_t *b)
{
    return b->border[LEFT] + b->border[RIGHT] + b->padding[LEFT] + b->padding[RIGHT];
}

static int32_t edges_y(const box_t *b)
{
    return b->border[TOP] + b->border[BOTTOM] + b->padding[TOP] + b->padding[BOTTOM];
}

static int32_t inner_x(const box_t *b)
{
    return b->x + b->border[LEFT] + b->padding[LEFT];
}

static int32_t inner_y(const box_t *b)
{
    return b->y + b->border[TOP] + b->padding[TOP];
}

static int32_t inner_w(const box_t *b)
{
    return larger(b->w - edges_x(b), 0);
}

/* Margins, borders and padding; percentages are of the containing block's width. */
static void resolve_edges(box_t *b, int32_t base)
{
    const style_t *s = b->style;
    if (base < 0)
        base = 0;
    for (int i = 0; i < 4; ++i)
    {
        int32_t padding = length_of(&s->padding[i], base);
        b->padding[i] = clamp16(padding < 0 ? 0 : padding);
        b->border[i] = s->border_style[i] == BORDER_NONE ? 0 : s->border_width[i];
        b->margin[i] =
            s->margin[i].kind == LENGTH_AUTO ? 0 : clamp16(length_of(&s->margin[i], base));
    }
    if (b->type == BOX_ROW || b->type == BOX_ROW_GROUP)
        for (int i = 0; i < 4; ++i)
            b->margin[i] = b->padding[i] = b->border[i] = 0;
    else if (b->type == BOX_CELL)
        for (int i = 0; i < 4; ++i)
            b->margin[i] = 0;
    else if (b->type == BOX_TABLE && s->collapse)
        for (int i = 0; i < 4; ++i)
            b->padding[i] = b->border[i] = 0;
}

/* A width or height from the style as a content size; -1 for auto, or a percentage of a size
   not known. */
static int32_t size_of(const box_t *b, const length_t *l, int32_t base, bool horizontal)
{
    if (l->kind != LENGTH_FIXED || (l->percent && base < 0))
        return -1;
    int32_t value = length_of(l, base < 0 ? 0 : base);
    if (b->style->border_box)
        value -= horizontal ? edges_x(b) : edges_y(b);
    return value < 0 ? 0 : value;
}

static int32_t clamp_size(const box_t *b, int32_t value, int32_t base, bool horizontal)
{
    const style_t *s = b->style;
    int32_t most = size_of(b, horizontal ? &s->max_width : &s->max_height, base, horizontal);
    if (most >= 0 && value > most)
        value = most;
    int32_t least = size_of(b, horizontal ? &s->min_width : &s->min_height, base, horizontal);
    if (least > value)
        value = least;
    return value;
}

/* The content height from aspect-ratio for a box whose height is auto; -1 without. */
static int32_t ratio_height(const box_t *b, int32_t content_width)
{
    const style_t *s = b->style;
    if (!s->ratio[0] || s->height.kind != LENGTH_AUTO)
        return -1;
    int32_t h;
    if (s->border_box)
        h = muldiv(content_width + edges_x(b), s->ratio[1], s->ratio[0]) - edges_y(b);
    else
        h = muldiv(content_width, s->ratio[1], s->ratio[0]);
    return clamp_size(b, larger(h, 0), -1, false);
}

static int32_t zoomed(int32_t px)
{
    return muldiv(px, view.zoom ? view.zoom : 100, 100);
}

static void vertical_extent(const style_t *s, int32_t *above, int32_t *below)
{
    int32_t ascent, descent;
    font_metrics(s, &ascent, &descent);
    int32_t a = (ascent + 32) >> 6, d = (descent + 32) >> 6;
    int32_t line = line_height_of(s);
    *above = a + (line - a - d) / 2;
    *below = line - *above;
}

/* The size a replaced element has by itself, in page pixels. */
static void natural_size(const box_t *b, int32_t *w, int32_t *h)
{
    const node_t *n = b->node;
    const style_t *s = b->style;
    int32_t em = s->font_size >> 6, line = line_height_of(s);
    *w = *h = 0;
    switch (n->tag)
    {
    case TAG_IMG:
    image:
        if (layout_image_size && layout_image_size(n, w, h))
        {
            *w = zoomed(*w);
            *h = zoomed(*h);
        }
        else if (parse_int(node_attribute_text(n, "width"), 0) > 0 &&
                 parse_int(node_attribute_text(n, "height"), 0) > 0)
        {
            /* Until the picture comes, its size from the attributes keeps its place. */
            *w = zoomed(parse_int(node_attribute_text(n, "width"), 0));
            *h = zoomed(parse_int(node_attribute_text(n, "height"), 0));
        }
        else
        {
            const char *alt = node_attribute_text(n, "alt");
            if (alt && *alt)
            {
                *w = (text_advance(s, alt, text_size(alt)) + 63) / 64 + 2;
                *h = line;
            }
        }
        return;
    case TAG_INPUT:
    {
        const char *type = node_attribute_text(n, "type");
        uint32_t length = type ? text_size(type) : 0;
        if (type && (same_nocase(type, length, "checkbox") || same_nocase(type, length, "radio")))
            *w = *h = zoomed(13);
        else if (type &&
                 (same_nocase(type, length, "submit") || same_nocase(type, length, "button") ||
                  same_nocase(type, length, "reset")))
        {
            const char *value = node_attribute_text(n, "value");
            if (!value)
                value = same_nocase(type, length, "reset")    ? "Reset"
                        : same_nocase(type, length, "submit") ? "Submit"
                                                              : "";
            *w = (text_advance(s, value, text_size(value)) + 63) / 64;
            *h = line;
        }
        else if (type && same_nocase(type, length, "image"))
            goto image;
        else if (type && same_nocase(type, length, "range"))
            *w = zoomed(129), *h = zoomed(16);
        else if (type && same_nocase(type, length, "color"))
            *w = zoomed(44), *h = zoomed(23);
        else
        {
            int32_t size = parse_int(node_attribute_text(n, "size"), 20);
            size = size < 1 ? 20 : size > 300 ? 300 : size;
            *w = size * em * 9 / 16 + em / 2;
            *h = line;
        }
        return;
    }
    case TAG_SELECT:
    {
        int32_t widest = 0;
        for (const node_t *o = n->first; o; o = o->next)
        {
            const node_t *list = o->tag == TAG_OPTGROUP ? o->first : o;
            for (const node_t *option = list; option;
                 option = o->tag == TAG_OPTGROUP ? option->next : 0)
                if (option->type == NODE_ELEMENT && option->tag == TAG_OPTION)
                {
                    char text[200];
                    node_text(option, text, sizeof(text));
                    widest = larger(widest, (text_advance(s, text, text_size(text)) + 63) / 64);
                }
        }
        *w = widest + em + em / 2;
        *h = line;
        int32_t rows = parse_int(node_attribute_text(n, "size"), 0);
        if (rows > 1)
            *h = line * (rows > 50 ? 50 : rows);
        return;
    }
    case TAG_TEXTAREA:
    {
        int32_t cols = parse_int(node_attribute_text(n, "cols"), 20);
        int32_t rows = parse_int(node_attribute_text(n, "rows"), 2);
        cols = cols < 1 ? 20 : cols > 300 ? 300 : cols;
        rows = rows < 1 ? 2 : rows > 200 ? 200 : rows;
        *w = cols * em * 9 / 16 + em;
        *h = rows * line;
        return;
    }
    case TAG_SVG:
        svg_natural_size(n, w, h);
        *w = zoomed(*w);
        *h = zoomed(*h);
        return;
    case TAG_AUDIO:
        *w = zoomed(300);
        *h = zoomed(54);
        return;
    case TAG_VIDEO:
        if (layout_image_size && layout_image_size(n, w, h))
        {
            *w = zoomed(*w);
            *h = zoomed(*h);
            return;
        }
        *w = zoomed(300);
        *h = zoomed(150);
        return;
    default:
        *w = zoomed(300);
        *h = zoomed(150);
        return;
    }
}

/* The content size of a replaced box from its natural size and the style. */
/* Pictures keep their shape when one side is set; fields and frames do not. */
static bool keeps_ratio(const box_t *b)
{
    const node_t *n = b->node;
    switch (n->tag)
    {
    case TAG_INPUT:
    {
        const char *type = node_attribute_text(n, "type");
        return type && same_nocase(type, text_size(type), "image");
    }
    case TAG_SELECT:
    case TAG_TEXTAREA:
    case TAG_IFRAME:
    case TAG_AUDIO:
        return false;
    default:
        return true;
    }
}

static void replaced_size(box_t *b, int32_t cb_width, int32_t cb_height, int32_t *out_w,
                          int32_t *out_h)
{
    const style_t *s = b->style;
    int32_t nw, nh;
    natural_size(b, &nw, &nh);
    bool ratio = keeps_ratio(b);
    /* aspect-ratio, unless auto and the picture has its own */
    if (s->ratio[0] && !(s->ratio_auto && ratio && nw > 0 && nh > 0))
    {
        ratio = true;
        nh = nw > 0 ? muldiv(nw, s->ratio[1], s->ratio[0]) : nh;
        if (nw <= 0 && nh > 0)
            nw = muldiv(nh, s->ratio[0], s->ratio[1]);
    }
    int32_t w = size_of(b, &s->width, cb_width, true);
    int32_t h = size_of(b, &s->height, cb_height, false);
    /* An svg without width is as wide as its containing block (width: auto is 100%). */
    if (w < 0 && b->node->tag == TAG_SVG && !node_attribute_text(b->node, "width") &&
        (h < 0 || !node_attribute_text(b->node, "height")))
    {
        length_t whole = {0, 10000, LENGTH_FIXED};
        if (h < 0)
            w = size_of(b, &whole, cb_width, true);
        else
            w = nh > 0 ? muldiv(h, nw, nh) : nw;
    }
    if (w < 0 && h < 0)
        w = nw, h = nh;
    else if (w < 0)
        w = ratio && nh > 0 ? muldiv(h, nw, nh) : nw;
    else if (h < 0)
        h = ratio && nw > 0 ? muldiv(w, nh, nw) : nh;
    int32_t limited = clamp_size(b, w, cb_width, true);
    if (ratio && limited != w && s->height.kind == LENGTH_AUTO && w > 0)
        h = muldiv(h, limited, w);
    w = limited;
    limited = clamp_size(b, h, cb_height, false);
    if (ratio && limited != h && s->width.kind == LENGTH_AUTO && h > 0)
        w = muldiv(w, limited, h);
    h = limited;
    *out_w = larger(w, 0);
    *out_h = larger(h, 0);
}

static void size_replaced(box_t *b, int32_t cb_width, int32_t cb_height)
{
    int32_t w, h;
    replaced_size(b, cb_width, cb_height, &w, &h);
    b->w = w + edges_x(b);
    b->h = h + edges_y(b);
}

/* Items of inline content */

static void add_item(uint8_t kind, box_t *box, uint32_t offset, uint32_t length, int32_t width,
                     int32_t space, bool breakable, bool collapsible)
{
    if (scratch_count == scratch_capacity)
    {
        uint32_t capacity = scratch_capacity ? scratch_capacity * 2 : 256;
        item_t *larger_list = heap_resize(scratch, capacity * sizeof(item_t));
        if (!larger_list)
            return;
        scratch = larger_list;
        scratch_capacity = capacity;
    }
    scratch[scratch_count++] =
        (item_t){box, offset, length, width, space, kind, breakable, collapsible};
}

/* Whether a line may break before and after an inline block: not in nowrap or pre */
static bool wraps_around(const box_t *atomic)
{
    uint8_t ws = atomic->parent ? atomic->parent->style->white_space : SPACE_NORMAL;
    return ws == SPACE_NORMAL || ws == SPACE_PRE_WRAP || ws == SPACE_PRE_LINE;
}

static bool letter_byte(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (uint8_t)c >= 0x80;
}

static void text_items(box_t *t)
{
    const style_t *s = t->style;
    uint8_t ws = s->white_space;
    bool wrap_lines = ws == SPACE_NORMAL || ws == SPACE_PRE_WRAP || ws == SPACE_PRE_LINE;
    bool collapsible = ws == SPACE_NORMAL || ws == SPACE_NOWRAP || ws == SPACE_PRE_LINE;
    bool preserve = ws == SPACE_PRE || ws == SPACE_PRE_WRAP;
    const char *text = t->text;
    uint32_t n = t->length, i = 0;
    int32_t space = text_advance(s, " ", 1);
    while (i < n)
    {
        char c = text[i];
        if (c == '\n')
        {
            add_item(ITEM_BREAK, t, i, 1, 0, 0, false, false);
            ++i;
            continue;
        }
        if (c == '\t')
        {
            add_item(ITEM_TAB, t, i, 1, 0, 0, wrap_lines, false);
            ++i;
            continue;
        }
        uint32_t start = i;
        if (preserve && !wrap_lines)
        {
            while (i < n && text[i] != '\n' && text[i] != '\t')
                ++i;
            add_item(ITEM_TEXT, t, start, i - start, text_advance(s, text + start, i - start), 0,
                     false, false);
            continue;
        }
        bool opportunity = false;
        while (i < n && text[i] != ' ' && text[i] != '\n' && text[i] != '\t')
        {
            uint8_t byte = (uint8_t)text[i];
            if (byte == '-' && i > start && i + 1 < n && letter_byte(text[i - 1]) &&
                letter_byte(text[i + 1]))
            {
                ++i;
                opportunity = true;
                break;
            }
            if (byte == 0xE2 && i + 2 < n && (uint8_t)text[i + 1] == 0x80 &&
                (uint8_t)text[i + 2] == 0x8B)
            {
                i += 3;
                opportunity = true;
                break;
            }
            ++i;
        }
        uint32_t word_end = i;
        while (i < n && text[i] == ' ')
            ++i;
        add_item(ITEM_TEXT, t, start, i - start, text_advance(s, text + start, word_end - start),
                 (int32_t)(i - word_end) * space, wrap_lines && (i > word_end || opportunity),
                 collapsible);
    }
}

static void collect(box_t *b, unsigned depth)
{
    for (box_t *c = b->first; c; c = c->next)
    {
        if (c->flags & BOX_ABSOLUTE)
            add_item(ITEM_ABSOLUTE, c, 0, 0, 0, 0, false, false);
        else if (c->flags & BOX_FLOAT)
            add_item(ITEM_FLOAT, c, 0, 0, 0, 0, false, false);
        else if (c->type == BOX_TEXT)
            text_items(c);
        else if (c->type == BOX_BREAK)
            add_item(ITEM_BREAK, c, 0, 0, 0, 0, false, false);
        else if (c->type == BOX_INLINE && depth < 200)
        {
            add_item(ITEM_OPEN, c, 0, 0, 0, 0, false, false);
            collect(c, depth + 1);
            add_item(ITEM_CLOSE, c, 0, 0, 0, 0, false, false);
        }
        else if (c->type != BOX_INLINE)
            add_item(ITEM_ATOMIC, c, 0, 0, 0, 0, false, false);
    }
}

static item_t *get_items(box_t *b)
{
    if (b->data)
        return b->data;
    scratch_count = 0;
    collect(b, 0);
    item_t *items = page_alloc((scratch_count + 1) * sizeof(item_t));
    if (!items)
    {
        b->data_count = 0;
        return 0;
    }
    memcpy(items, scratch, scratch_count * sizeof(item_t));
    b->data = items;
    b->data_count = scratch_count;
    return items;
}

static bool edges_shown(const style_t *s)
{
    for (int i = 0; i < 4; ++i)
        if ((s->border_style[i] != BORDER_NONE && s->border_width[i]) || s->padding[i].px > 0 ||
            s->padding[i].percent > 0 || (i % 2 && s->margin[i].px))
            return true;
    return false;
}

/* Whether inline content makes any line: words, boxes, breaks or edges that show. */
static bool inline_content(box_t *b)
{
    item_t *items = get_items(b);
    for (uint32_t i = 0; items && i < b->data_count; ++i)
        switch (items[i].kind)
        {
        case ITEM_TEXT:
            if (items[i].width || (items[i].space && !items[i].collapsible))
                return true;
            break;
        case ITEM_OPEN:
            if (edges_shown(items[i].box->style))
                return true;
            break;
        case ITEM_ATOMIC:
        case ITEM_BREAK:
        case ITEM_TAB:
            return true;
        default:
            break;
        }
    return false;
}

/* Intrinsic widths */

static void intrinsic(box_t *b, int32_t *min_out, int32_t *max_out);

static void inline_intrinsic(box_t *b, int32_t *min_out, int32_t *max_out)
{
    item_t *items = get_items(b);
    int32_t line = 0, widest = 0, word = 0, least = 0;
    int32_t tab = 8 * text_advance(b->style, " ", 1);
    for (uint32_t i = 0; items && i < b->data_count; ++i)
    {
        item_t *it = &items[i];
        switch (it->kind)
        {
        case ITEM_TEXT:
            line += it->width + it->space;
            word += it->width;
            if (it->breakable)
            {
                least = larger(least, word);
                word = 0;
            }
            else
                word += it->space;
            break;
        case ITEM_OPEN:
        case ITEM_CLOSE:
        {
            box_t *box = it->box;
            resolve_edges(box, 0);
            int32_t edge = it->kind == ITEM_OPEN
                               ? box->margin[LEFT] + box->border[LEFT] + box->padding[LEFT]
                               : box->margin[RIGHT] + box->border[RIGHT] + box->padding[RIGHT];
            line += edge * 64;
            word += edge * 64;
            break;
        }
        case ITEM_ATOMIC:
        case ITEM_FLOAT:
        {
            int32_t mn, mx;
            intrinsic(it->box, &mn, &mx);
            int32_t margins = it->box->margin[LEFT] + it->box->margin[RIGHT];
            line += (mx + margins) * 64;
            if (it->kind == ITEM_ATOMIC && !wraps_around(it->box))
            {
                /* Kept on the line with what is around it */
                word += (mx + margins) * 64;
                break;
            }
            least = larger(least, word);
            word = 0;
            least = larger(least, (mn + margins) * 64);
            break;
        }
        case ITEM_TAB:
            line += tab;
            word += tab;
            break;
        case ITEM_BREAK:
            widest = larger(widest, line);
            least = larger(least, word);
            line = word = 0;
            break;
        default:
            break;
        }
    }
    widest = larger(widest, line);
    least = larger(least, word);
    *min_out = (least + 63) >> 6;
    *max_out = (widest + 63) >> 6;
}

static void table_intrinsic(box_t *t, int32_t *min_out, int32_t *max_out);
static void flex_intrinsic(box_t *f, int32_t *min_out, int32_t *max_out);
static void grid_intrinsic(box_t *b, int32_t *min_out, int32_t *max_out);

/* The narrowest and the widest border box of b without breaking lines; cached. */
static void intrinsic(box_t *b, int32_t *min_out, int32_t *max_out)
{
    if (b->min_content >= 0)
    {
        resolve_edges(b, 0);
        *min_out = b->min_content;
        *max_out = b->max_content;
        return;
    }
    const style_t *s = b->style;
    resolve_edges(b, 0);
    int32_t edges = edges_x(b);
    int32_t least = 0, most = 0;
    int32_t fixed =
        s->width.kind == LENGTH_FIXED && !s->width.percent ? size_of(b, &s->width, 0, true) : -1;
    if (b->type == BOX_REPLACED)
    {
        int32_t w, h;
        replaced_size(b, -1, -1, &w, &h);
        least = s->width.kind == LENGTH_FIXED && s->width.percent ? 0 : w;
        most = w;
    }
    else if (fixed >= 0 && b->type != BOX_CELL && b->type != BOX_TABLE)
        least = most = fixed;
    else
    {
        if (b->type == BOX_TABLE)
            table_intrinsic(b, &least, &most);
        else if (b->type == BOX_FLEX)
            flex_intrinsic(b, &least, &most);
        else if (b->type == BOX_GRID)
            grid_intrinsic(b, &least, &most);
        else if (b->flags & BOX_INLINE_CONTENT)
            inline_intrinsic(b, &least, &most);
        else
        {
            int32_t floats = 0;
            for (box_t *c = b->first; c; c = c->next)
            {
                if (c->flags & BOX_ABSOLUTE)
                    continue;
                int32_t mn, mx;
                intrinsic(c, &mn, &mx);
                int32_t margins = c->margin[LEFT] + c->margin[RIGHT];
                least = larger(least, mn + margins);
                if (c->flags & BOX_FLOAT)
                    floats += mx + margins;
                else
                    most = larger(most, floats + mx + margins);
            }
            most = larger(most, floats);
        }
        if (fixed >= 0)
        {
            least = larger(least, fixed);
            most = larger(least, fixed);
        }
        else if (b->type != BOX_TABLE)
        {
            int32_t cap = s->max_width.kind == LENGTH_FIXED && !s->max_width.percent
                              ? size_of(b, &s->max_width, 0, true)
                              : -1;
            if (cap >= 0)
            {
                least = smaller(least, cap);
                most = smaller(most, cap);
            }
        }
        int32_t floor = s->min_width.kind == LENGTH_FIXED && !s->min_width.percent
                            ? size_of(b, &s->min_width, 0, true)
                            : -1;
        if (floor >= 0)
        {
            least = larger(least, floor);
            most = larger(most, floor);
        }
    }
    if (most < least)
        most = least;
    if (b->type == BOX_TABLE && s->collapse)
        edges = 0;
    b->min_content = least + edges;
    b->max_content = most + edges;
    *min_out = b->min_content;
    *max_out = b->max_content;
}

/* Shrink to fit: the content width of a box with width auto that does not stretch. */
static int32_t fit_width(box_t *b, int32_t available)
{
    int32_t least, most;
    intrinsic(b, &least, &most);
    resolve_edges(b, available);
    int32_t room = available - b->margin[LEFT] - b->margin[RIGHT];
    int32_t w = most < room ? most : room;
    if (w < least)
        w = least;
    return larger(w - edges_x(b), 0);
}

/* Floats */

static void float_band(const bfc_t *bfc, int32_t top, int32_t bottom, int32_t *left, int32_t *right)
{
    for (const float_area_t *f = bfc->floats; f; f = f->next)
    {
        if (f->bottom <= top || f->top >= bottom || f->bottom <= f->top)
            continue;
        if (f->side == FLOAT_LEFT)
        {
            if (f->right > *left)
                *left = f->right;
        }
        else if (f->left < *right)
            *right = f->left;
    }
}

/* The first float bottom below top beside the band: where it may get wider. */
static int32_t float_next(const bfc_t *bfc, int32_t top, int32_t bottom)
{
    int32_t next = FAR;
    for (const float_area_t *f = bfc->floats; f; f = f->next)
        if (f->top < bottom && f->bottom > top && f->bottom < next)
            next = f->bottom;
    return next;
}

static int32_t float_clear(const bfc_t *bfc, uint8_t clear)
{
    int32_t y = -FAR;
    for (const float_area_t *f = bfc->floats; f; f = f->next)
        if ((clear == CLEAR_BOTH || (clear == CLEAR_LEFT) == (f->side == FLOAT_LEFT)) &&
            f->bottom > y)
            y = f->bottom;
    return y;
}

static int32_t float_bottom(const bfc_t *bfc)
{
    return float_clear(bfc, CLEAR_BOTH);
}

/* Layout of boxes */

static void layout_box(box_t *b, int32_t x, int32_t y, int32_t width, int32_t cb_height,
                       int32_t forced_height);
static int32_t layout_table(box_t *t, int32_t left, int32_t y, int32_t available);
static void flow_block(box_t *b, flow_t *f, int32_t *cursor, margin_t *m);

static void resolve_pending(int32_t y)
{
    for (unsigned i = pending_base; i < pending_count; ++i)
        pending[i]->y = y;
    pending_count = pending_base;
}

static void add_absolute(box_t *b, int32_t x, int32_t y)
{
    b->static_x = x;
    b->static_y = y;
    if (b->flags & BOX_SEEN)
        return;
    positioned_t *p = page_alloc(sizeof(positioned_t));
    if (!p)
        return;
    b->flags |= BOX_SEEN;
    p->box = b;
    *absolute_last = p;
    absolute_last = &p->next;
}

/* Sizes a float and lays it out; position_float then puts it in place. */
static void prepare_float(box_t *b, const flow_t *f)
{
    resolve_edges(b, f->width);
    if (b->type == BOX_REPLACED)
    {
        size_replaced(b, f->width, f->height);
        b->x = b->y = 0;
        return;
    }
    if (b->type == BOX_TABLE)
    {
        layout_table(b, 0, 0, f->width);
        return;
    }
    int32_t w = size_of(b, &b->style->width, f->width, true);
    if (w < 0)
        w = fit_width(b, f->width);
    w = clamp_size(b, w, f->width, true);
    layout_box(b, 0, 0, w, f->height, -1);
}

/* The top and bottom of a box with the captions of a table, which lie outside its box. */
static void outer_extent(const box_t *b, int32_t *top, int32_t *bottom)
{
    *top = b->y;
    *bottom = b->y + b->h;
    if (b->type == BOX_TABLE)
        for (const box_t *c = b->first; c; c = c->next)
            if (c->type == BOX_CAPTION)
            {
                *top = smaller(*top, c->y - c->margin[TOP]);
                *bottom = larger(*bottom, c->y + c->h + c->margin[BOTTOM]);
            }
}

static void position_float(box_t *b, flow_t *f, int32_t y)
{
    int32_t box_top, box_bottom;
    outer_extent(b, &box_top, &box_bottom);
    int32_t outer_w = b->w + b->margin[LEFT] + b->margin[RIGHT];
    int32_t outer_h = larger(box_bottom - box_top + b->margin[TOP] + b->margin[BOTTOM], 0);
    int32_t top = larger(y, f->bfc->top);
    if (b->style->clear)
        top = larger(top, float_clear(f->bfc, b->style->clear));
    int32_t left = f->left, right = f->left + f->width;
    for (int tries = 0; tries < 2000; ++tries)
    {
        left = f->left;
        right = f->left + f->width;
        float_band(f->bfc, top, top + larger(outer_h, 1), &left, &right);
        if (right - left >= outer_w || (left == f->left && right == f->left + f->width))
            break;
        int32_t next = float_next(f->bfc, top, top + larger(outer_h, 1));
        if (next >= FAR || next <= top)
            break;
        top = next;
    }
    bool on_left = b->style->float_side != FLOAT_RIGHT;
    int32_t x = on_left ? left : right - outer_w;
    translate(b, x + b->margin[LEFT] - b->x, top + b->margin[TOP] - box_top);
    float_area_t *area = page_alloc(sizeof(float_area_t));
    if (area)
    {
        area->left = x;
        area->right = x + outer_w;
        area->top = top;
        area->bottom = top + outer_h;
        area->side = on_left ? FLOAT_LEFT : FLOAT_RIGHT;
        area->next = f->bfc->floats;
        f->bfc->floats = area;
    }
    f->bfc->top = top;
}

/* An inline-level box that is laid out whole: inline-block, inline-table, images. It is laid
   out at the top left of the page and moved to its line later. */
static int32_t find_baseline(const box_t *b, bool last)
{
    if (b->lines)
    {
        const line_t *pick = 0;
        for (const line_t *l = b->lines; l; l = l->next)
            if (l->h > 0)
            {
                pick = l;
                if (!last)
                    break;
            }
        if (pick)
            return pick->baseline;
    }
    int32_t found = -FAR;
    for (const box_t *c = b->first; c; c = c->next)
    {
        if ((c->flags & (BOX_FLOAT | BOX_ABSOLUTE)) || c->type == BOX_TEXT ||
            c->type == BOX_INLINE || c->type == BOX_BREAK)
            continue;
        int32_t y = find_baseline(c, last);
        if (y != -FAR)
        {
            found = y;
            if (!last)
                break;
        }
    }
    return found;
}

static void layout_atomic(box_t *a, int32_t available, int32_t cb_height)
{
    resolve_edges(a, available);
    if (a->type == BOX_REPLACED)
    {
        size_replaced(a, available, cb_height);
        a->x = a->y = 0;
        a->baseline = a->margin[TOP] + a->h + a->margin[BOTTOM];
        uint8_t tag = a->node->tag;
        if (tag == TAG_SELECT || tag == TAG_TEXTAREA ||
            (tag == TAG_INPUT && a->w > zoomed(16) && !node_attribute_text(a->node, "src")))
        {
            /* Form fields sit on the baseline of their text. */
            int32_t above, below;
            vertical_extent(a->style, &above, &below);
            int32_t inner = a->h - edges_y(a);
            int32_t lines = tag == TAG_TEXTAREA ? above + below : inner;
            a->baseline = a->margin[TOP] + a->border[TOP] + a->padding[TOP] +
                          (lines - above - below) / 2 + above;
        }
        return;
    }
    if (a->type == BOX_TABLE)
    {
        int32_t bottom = layout_table(a, 0, 0, available);
        translate(a, -a->x, 0);
        int32_t line = find_baseline(a, false);
        a->baseline = line == -FAR ? bottom - a->y + a->margin[TOP] + a->margin[BOTTOM]
                                   : line - a->y + a->margin[TOP];
        return;
    }
    int32_t w = size_of(a, &a->style->width, available, true);
    if (w < 0)
        w = fit_width(a, available);
    w = clamp_size(a, w, available, true);
    layout_box(a, 0, 0, w, cb_height, -1);
    int32_t line = a->style->clip || a->style->scrolls
                       ? -FAR
                       : find_baseline(a, a->type != BOX_FLEX && a->type != BOX_GRID);
    a->baseline =
        line == -FAR ? a->margin[TOP] + a->h + a->margin[BOTTOM] : line - a->y + a->margin[TOP];
}

/* Lines */

typedef struct
{
    box_t *box;
    int32_t shift; /* its baseline below the line's, px */
    fragment_t *span;
} open_t;

static open_t open_boxes[OPEN_LIMIT];
static unsigned open_count;

static int32_t valign_shift(const style_t *s, const style_t *parent, int32_t above, int32_t below)
{
    int32_t size = parent->font_size >> 6;
    switch (s->vertical_align)
    {
    case VALIGN_SUB:
        return size / 5 + 1;
    case VALIGN_SUPER:
        return -(size / 3 + 1);
    case VALIGN_LENGTH:
        return -s->vertical_shift;
    case VALIGN_MIDDLE:
        return (above - below) / 2 - size / 4;
    case VALIGN_TEXT_TOP:
    case VALIGN_TEXT_BOTTOM:
    {
        int32_t ascent, descent;
        font_metrics(parent, &ascent, &descent);
        return s->vertical_align == VALIGN_TEXT_TOP ? above - ((ascent + 32) >> 6)
                                                    : ((descent + 32) >> 6) - below;
    }
    default:
        return 0;
    }
}

static int32_t item_width(const item_t *it, int32_t x, int32_t tab)
{
    switch (it->kind)
    {
    case ITEM_OPEN:
        return (it->box->margin[LEFT] + it->box->border[LEFT] + it->box->padding[LEFT]) * 64;
    case ITEM_CLOSE:
        return (it->box->margin[RIGHT] + it->box->border[RIGHT] + it->box->padding[RIGHT]) * 64;
    case ITEM_ATOMIC:
        return (it->box->w + it->box->margin[LEFT] + it->box->margin[RIGHT]) * 64;
    case ITEM_TAB:
        return tab > 0 ? tab - x % tab : 0;
    case ITEM_TEXT:
        return it->width;
    default:
        return 0;
    }
}

static fragment_t *new_fragment(fragment_t ***tail, uint8_t kind, box_t *box, int32_t x)
{
    fragment_t *f = page_alloc(sizeof(fragment_t));
    if (!f)
        return 0;
    f->kind = kind;
    f->box = box;
    f->x = x;
    **tail = f;
    *tail = &f->next;
    return f;
}

typedef struct
{
    box_t *block;
    flow_t *flow;
    item_t *items;
    int32_t left;  /* where the line starts, px */
    int32_t avail; /* its width, 1/64 px */
    int32_t y;
    int32_t tab;
    bool last; /* the last line, or one that ends with a break: not justified */
} line_input_t;

/* Places items [first, end) as one line: fragments, then the line's height and baseline.
   Returns 0 for a line with nothing on it. */
static line_t *make_line(line_input_t *in, uint32_t first, uint32_t end)
{
    const style_t *s = in->block->style;
    item_t *items = in->items;
    /* Width used and the spaces between words, for alignment. */
    int32_t x = 0, space = 0, gaps = 0;
    bool content = false;
    for (uint32_t n = first; n < end; ++n)
    {
        item_t *it = &items[n];
        if (it->kind == ITEM_FLOAT || it->kind == ITEM_ABSOLUTE || it->kind == ITEM_BREAK)
            continue;
        if (it->kind == ITEM_TEXT && !content && !it->width && it->collapsible)
            continue;
        if (space && content && (it->kind == ITEM_TEXT || it->kind == ITEM_ATOMIC))
            ++gaps;
        x += space + item_width(it, x + space, in->tab);
        space = it->kind == ITEM_TEXT ? it->space : 0;
        if (it->kind == ITEM_TEXT || it->kind == ITEM_ATOMIC || it->kind == ITEM_TAB)
            content = true;
    }
    int32_t offset = 0, extra = 0, rest = in->avail - x;
    uint8_t align = s->text_align;
    if (align == ALIGN_JUSTIFY && (in->last || !gaps || rest <= 0 || s->white_space == SPACE_PRE ||
                                   s->white_space == SPACE_NOWRAP))
        align = ALIGN_LEFT;
    if (align == ALIGN_RIGHT && rest > 0)
        offset = rest;
    else if (align == ALIGN_CENTER && rest > 0)
        offset = rest / 2;
    else if (align == ALIGN_JUSTIFY)
        extra = rest / gaps;

    line_t *line = page_alloc(sizeof(line_t));
    if (!line)
        return 0;
    fragment_t **tail = &line->first;
    int32_t above, below;
    vertical_extent(s, &above, &below);
    int32_t top = 0, bottom = 0;
    bool shown = false;
    for (unsigned k = 0; k < open_count; ++k)
    {
        /* Inline boxes that go on from the line before */
        int32_t a, d;
        vertical_extent(open_boxes[k].box->style, &a, &d);
        top = smaller(top, open_boxes[k].shift - a);
        bottom = larger(bottom, open_boxes[k].shift + d);
        open_boxes[k].span = new_fragment(&tail, FRAGMENT_SPAN, open_boxes[k].box, offset);
        if (open_boxes[k].span)
        {
            open_boxes[k].span->baseline = open_boxes[k].shift;
            open_boxes[k].span->offset = 1; /* goes on from the line before: no left edge */
        }
    }
    x = offset;
    space = 0;
    content = false;
    fragment_t *previous = 0;
    for (uint32_t n = first; n < end; ++n)
    {
        item_t *it = &items[n];
        int32_t shift = open_count ? open_boxes[open_count - 1].shift : 0;
        const style_t *parent = open_count ? open_boxes[open_count - 1].box->style : s;
        switch (it->kind)
        {
        case ITEM_OPEN:
        {
            box_t *box = it->box;
            x += space;
            space = 0;
            int32_t a, d;
            vertical_extent(box->style, &a, &d);
            int32_t own = shift + valign_shift(box->style, parent, a, d);
            top = smaller(top, own - a);
            bottom = larger(bottom, own + d);
            fragment_t *span = new_fragment(&tail, FRAGMENT_SPAN, box, x + box->margin[LEFT] * 64);
            if (span)
                span->baseline = own;
            x += item_width(it, x, in->tab);
            if (open_count < OPEN_LIMIT)
                open_boxes[open_count++] = (open_t){box, own, span};
            if (edges_shown(box->style))
                shown = true;
            previous = 0;
            break;
        }
        case ITEM_CLOSE:
        {
            box_t *box = it->box;
            x += space;
            space = 0;
            x += (box->border[RIGHT] + box->padding[RIGHT]) * 64;
            if (open_count && open_boxes[open_count - 1].box == box)
            {
                fragment_t *span = open_boxes[open_count - 1].span;
                if (span)
                    span->w = x - span->x;
                --open_count;
            }
            x += box->margin[RIGHT] * 64;
            previous = 0;
            break;
        }
        case ITEM_TEXT:
        {
            if (!content && !it->width && it->collapsible)
                break;
            if (space && content)
                x += extra;
            x += space;
            fragment_t *f = previous && previous->box == it->box &&
                                    previous->offset + previous->length == it->offset && !extra
                                ? previous
                                : 0;
            if (f)
            {
                f->length += it->length;
                f->w = x + it->width - f->x;
            }
            else if ((f = new_fragment(&tail, FRAGMENT_TEXT, it->box, x)))
            {
                f->offset = it->offset;
                f->length = it->length;
                f->w = it->width;
                f->baseline = shift;
                previous = f;
            }
            x += it->width;
            space = it->space;
            content = shown = true;
            break;
        }
        case ITEM_ATOMIC:
        {
            box_t *a = it->box;
            if (space && content)
                x += extra;
            x += space;
            space = 0;
            int32_t outer = a->h + a->margin[TOP] + a->margin[BOTTOM];
            int32_t up = a->baseline, down = outer - a->baseline;
            uint8_t va = a->style->vertical_align;
            int32_t own = shift + valign_shift(a->style, parent, up, down);
            fragment_t *f = new_fragment(&tail, FRAGMENT_BOX, a, x);
            if (f)
            {
                f->w = item_width(it, x, in->tab);
                f->h = outer;
                f->baseline = own;
                f->length = va == VALIGN_TOP || va == VALIGN_BOTTOM ? va : 0;
            }
            if (va != VALIGN_TOP && va != VALIGN_BOTTOM)
            {
                top = smaller(top, own - up);
                bottom = larger(bottom, own + down);
            }
            x += item_width(it, x, in->tab);
            content = shown = true;
            previous = 0;
            break;
        }
        case ITEM_TAB:
            x += space;
            space = 0;
            x += item_width(it, x - offset, in->tab);
            content = shown = true;
            previous = 0;
            break;
        case ITEM_BREAK:
            shown = true;
            break;
        case ITEM_FLOAT:
        case ITEM_ABSOLUTE:
        {
            fragment_t *f = new_fragment(&tail, FRAGMENT_BOX, it->box, x + space);
            if (f)
                f->length = 0xFFFF;
            if (it->kind == ITEM_ABSOLUTE)
                add_absolute(it->box, in->left + ((x + space) >> 6), in->y);
            break;
        }
        default:
            break;
        }
    }
    for (unsigned k = 0; k < open_count; ++k)
        if (open_boxes[k].span)
        {
            open_boxes[k].span->w = x - open_boxes[k].span->x;
            open_boxes[k].span->length = 1; /* goes on to the next line: no right edge */
        }
    if (shown)
    {
        top = smaller(top, -above);
        bottom = larger(bottom, below);
    }
    else
        top = bottom = 0;
    /* Boxes aligned to the top or bottom of the line may make it taller. */
    for (fragment_t *f = line->first; f; f = f->next)
        if (f->kind == FRAGMENT_BOX && (f->length == VALIGN_TOP || f->length == VALIGN_BOTTOM) &&
            f->h > bottom - top)
        {
            if (f->length == VALIGN_TOP)
                bottom = top + f->h;
            else
                top = bottom - f->h;
        }
    line->y = in->y;
    line->h = bottom - top;
    line->baseline = in->y - top;
    for (fragment_t *f = line->first; f; f = f->next)
    {
        int32_t own = f->baseline;
        f->x = in->left + (f->x >> 6);
        if (f->kind == FRAGMENT_TEXT || f->kind == FRAGMENT_SPAN)
        {
            const style_t *fs = f->box->style;
            int32_t ascent, descent;
            font_metrics(fs, &ascent, &descent);
            f->w = (f->w + 63) >> 6;
            f->baseline = line->baseline + own;
            f->y = f->baseline - ((ascent + 32) >> 6);
            f->h = ((ascent + 32) >> 6) + ((descent + 32) >> 6);
            if (f->kind == FRAGMENT_SPAN)
            {
                box_t *box = f->box;
                f->y -= box->border[TOP] + box->padding[TOP];
                f->h += edges_y(box);
                if (!(box->flags & BOX_SEEN))
                {
                    box->flags |= BOX_SEEN;
                    box->x = f->x;
                    box->y = f->y;
                    box->w = f->w;
                    box->h = f->h;
                }
            }
        }
        else if (f->kind == FRAGMENT_BOX && f->length != 0xFFFF)
        {
            box_t *a = f->box;
            int32_t margin_top;
            if (f->length == VALIGN_TOP)
                margin_top = line->y;
            else if (f->length == VALIGN_BOTTOM)
                margin_top = line->y + line->h - f->h;
            else
                margin_top = line->baseline + own - a->baseline;
            f->w = (f->w + 63) >> 6;
            f->y = margin_top;
            f->baseline = margin_top + a->baseline;
            f->length = 0;
            translate(a, f->x + a->margin[LEFT] - a->x, margin_top + a->margin[TOP] - a->y);
        }
        else
        {
            f->w = f->h = 0;
            f->y = line->y;
            f->baseline = line->baseline;
        }
    }
    if (!shown && !line->first)
        return 0;
    return line;
}

/* The lines of a block container with inline content, from y down; returns the bottom. */
static int32_t layout_lines(box_t *b, flow_t *f, int32_t y)
{
    item_t *items = get_items(b);
    uint32_t count = items ? b->data_count : 0;
    const style_t *s = b->style;
    int32_t width = f->width;
    for (uint32_t i = 0; i < count; ++i)
        if (items[i].kind == ITEM_OPEN)
            resolve_edges(items[i].box, width);
        else if (items[i].kind == ITEM_ATOMIC)
            layout_atomic(items[i].box, width, f->height);
        else if (items[i].kind == ITEM_FLOAT)
            prepare_float(items[i].box, f);
    int32_t above, below;
    vertical_extent(s, &above, &below);
    int32_t strut = larger(above + below, 1);
    int32_t indent = s->text_indent_px + muldiv(width, s->text_indent_percent, 10000);
    int32_t tab = 8 * text_advance(s, " ", 1);
    line_t **last_line = &b->lines;
    box_t *waiting[FLOAT_WAIT];
    unsigned waiting_count = 0;
    bool first_line = true;
    open_count = 0;
    uint32_t i = 0;
    while (i < count)
    {
        for (unsigned k = 0; k < waiting_count; ++k)
            position_float(waiting[k], f, y);
        waiting_count = 0;
        int32_t left, right, start = first_line ? indent : 0, avail;
        uint32_t j;
        bool forced;
    again:
        left = f->left;
        right = f->left + width;
        float_band(f->bfc, y, y + strut, &left, &right);
        avail = (right - left - start) * 64;
        {
            int32_t x = 0, space = 0, break_at = -1;
            bool content = false;
            forced = false;
            for (j = i; j < count; ++j)
            {
                item_t *it = &items[j];
                if (it->kind == ITEM_BREAK)
                {
                    forced = true;
                    ++j;
                    break;
                }
                if (it->kind == ITEM_ABSOLUTE)
                    continue;
                if (it->kind == ITEM_FLOAT)
                {
                    int32_t outer =
                        (it->box->w + it->box->margin[LEFT] + it->box->margin[RIGHT]) * 64;
                    if (!content || x + space + outer <= avail)
                    {
                        position_float(it->box, f, y);
                        left = f->left;
                        right = f->left + width;
                        float_band(f->bfc, y, y + strut, &left, &right);
                        avail = (right - left - start) * 64;
                    }
                    else if (waiting_count < FLOAT_WAIT)
                        waiting[waiting_count++] = it->box;
                    else
                        position_float(it->box, f, y);
                    continue;
                }
                if (it->kind == ITEM_TEXT && !content && !it->width && it->collapsible)
                    continue;
                if (it->kind == ITEM_ATOMIC && content && j > i && wraps_around(it->box))
                    break_at = (int32_t)j - 1;
                int32_t w = item_width(it, x + space, tab);
                bool fits = x + space + w <= avail;
                if (!fits && content && break_at >= (int32_t)i)
                {
                    j = (uint32_t)break_at + 1;
                    break;
                }
                if (!fits && !content && (it->kind == ITEM_TEXT || it->kind == ITEM_ATOMIC) &&
                    (left > f->left || right < f->left + width))
                {
                    /* Too narrow beside floats: below them it is wider. */
                    int32_t next = float_next(f->bfc, y, y + strut);
                    if (next < FAR && next > y)
                    {
                        y = next;
                        goto again;
                    }
                }
                if (!fits && !content && it->kind == ITEM_TEXT && it->box->style->break_words &&
                    avail > 0 && it->width > avail)
                {
                    /* A word longer than the line breaks anywhere. */
                    const char *text = it->box->text + it->offset;
                    const char *p = text, *stop = text + it->length;
                    int32_t used = 0;
                    while (p < stop && *p != ' ')
                    {
                        const char *q = p;
                        uint32_t found;
                        font_next(&q, stop, &found);
                        int32_t advance = text_advance(it->box->style, p, (uint32_t)(q - p));
                        if (used + advance > avail && p > text)
                            break;
                        used += advance;
                        p = q;
                    }
                    if (p < stop && *p != ' ')
                    {
                        item_t *larger_items = page_alloc((count + 2) * sizeof(item_t));
                        if (larger_items)
                        {
                            memcpy(larger_items, items, (j + 1) * sizeof(item_t));
                            memcpy(larger_items + j + 2, items + j + 1,
                                   (count - j - 1) * sizeof(item_t));
                            item_t rest = items[j];
                            uint32_t head = (uint32_t)(p - text);
                            larger_items[j].length = head;
                            larger_items[j].width = used;
                            larger_items[j].space = 0;
                            larger_items[j].breakable = true;
                            rest.offset += head;
                            rest.length -= head;
                            rest.width -= used;
                            larger_items[j + 1] = rest;
                            items = larger_items;
                            b->data = items;
                            b->data_count = ++count;
                            it = &items[j];
                            w = it->width;
                        }
                    }
                }
                x += space + w;
                space = it->kind == ITEM_TEXT ? it->space : 0;
                if (it->kind == ITEM_TEXT || it->kind == ITEM_ATOMIC || it->kind == ITEM_TAB)
                    content = true;
                if ((it->kind == ITEM_TEXT || it->kind == ITEM_TAB) && it->breakable)
                    break_at = (int32_t)j;
                else if (it->kind == ITEM_ATOMIC && wraps_around(it->box))
                    break_at = (int32_t)j;
            }
        }
        while (j < count && items[j].kind == ITEM_CLOSE)
            ++j;
        if (j == i)
            j = i + 1;
        line_input_t in = {b, f, items, left + start, avail, y, tab, forced || j >= count};
        bool has_content = false;
        for (uint32_t n = i; n < j && !has_content; ++n)
            has_content = items[n].kind != ITEM_FLOAT && items[n].kind != ITEM_ABSOLUTE &&
                          !(items[n].kind == ITEM_TEXT && !items[n].width && items[n].collapsible);
        if (has_content)
            resolve_pending(y);
        line_t *line = make_line(&in, i, j);
        if (line)
        {
            *last_line = line;
            last_line = &line->next;
            if (line->h > 0)
            {
                y += line->h;
                first_line = false;
                if (marker_wanted)
                {
                    marker_wanted->marker_y = line->baseline;
                    marker_wanted = 0;
                }
            }
        }
        i = j;
    }
    for (unsigned k = 0; k < waiting_count; ++k)
        position_float(waiting[k], f, y);
    open_count = 0;
    return y;
}

/* Block flow */

static void flow_children(box_t *b, flow_t *f, int32_t *cursor, margin_t *m)
{
    for (box_t *c = b->first; c; c = c->next)
    {
        if (c->flags & BOX_ABSOLUTE)
            add_absolute(c, f->left, *cursor + margin_sum(m));
        else if (c->flags & BOX_FLOAT)
        {
            prepare_float(c, f);
            position_float(c, f, *cursor + margin_sum(m));
        }
        else
            flow_block(c, f, cursor, m);
    }
}

/* Horizontal sizes of a block in the normal flow: auto widths fill the line, auto margins
   centre. */
static void block_width(box_t *b, int32_t left, int32_t available)
{
    const style_t *s = b->style;
    resolve_edges(b, available);
    int32_t edges = edges_x(b);
    int32_t width = size_of(b, &s->width, available, true);
    if (width < 0)
        width = available - b->margin[LEFT] - b->margin[RIGHT] - edges;
    width = larger(clamp_size(b, width, available, true), 0);
    int32_t rest = available - width - edges - b->margin[LEFT] - b->margin[RIGHT];
    bool auto_left = s->margin[LEFT].kind == LENGTH_AUTO,
         auto_right = s->margin[RIGHT].kind == LENGTH_AUTO;
    if (rest > 0)
    {
        if (auto_left && auto_right)
        {
            b->margin[LEFT] = clamp16(rest / 2);
            b->margin[RIGHT] = clamp16(rest - rest / 2);
        }
        else if (auto_left)
            b->margin[LEFT] = clamp16(rest);
        else if (auto_right)
            b->margin[RIGHT] = clamp16(rest);
    }
    b->x = left + b->margin[LEFT];
    b->w = width + edges;
}

static bool starts_context(const box_t *b)
{
    const style_t *s = b->style;
    return (b->flags & BOX_ROOT) || b->type != BOX_BLOCK || s->clip || s->scrolls || s->flow_root;
}

/* A block-level box in the normal flow. cursor is where its top margin starts and m holds the
   margins above it not yet used; both come back for the box after it. A box whose top touches
   its first child's waits on the pending list for the first content to fix its place. */
static void flow_block(box_t *b, flow_t *f, int32_t *cursor, margin_t *m)
{
    const style_t *s = b->style;
    bool root = starts_context(b);
    if (root)
        b->flags |= BOX_ROOT;
    if (b->type == BOX_TABLE || b->type == BOX_REPLACED)
        resolve_edges(b, f->width);
    else
        block_width(b, f->left, f->width);
    margin_add(m, b->margin[TOP]);
    int32_t y = *cursor + margin_sum(m);
    bool cleared = false;
    if (s->clear)
    {
        int32_t below = float_clear(f->bfc, s->clear);
        if (below > y)
        {
            resolve_pending(y);
            y = below;
            cleared = true;
        }
    }
    if (root)
    {
        resolve_pending(y);
        int32_t left = f->left, right = f->left + f->width;
        if (b->type == BOX_REPLACED)
        {
            size_replaced(b, f->width, f->height);
            int32_t rest = f->width - b->w - b->margin[LEFT] - b->margin[RIGHT];
            if (rest > 0 && s->margin[LEFT].kind == LENGTH_AUTO)
                b->margin[LEFT] = clamp16(s->margin[RIGHT].kind == LENGTH_AUTO ? rest / 2 : rest);
        }
        /* Beside the floats, or below them when it does not fit. */
        for (int tries = 0; f->bfc->floats && tries < 200; ++tries)
        {
            left = f->left;
            right = f->left + f->width;
            float_band(f->bfc, y, y + 1, &left, &right);
            if (left == f->left && right == f->left + f->width)
                break;
            int32_t need = 0;
            if (b->type == BOX_TABLE)
            {
                int32_t least, most;
                intrinsic(b, &least, &most);
                resolve_edges(b, f->width);
                need = least + b->margin[LEFT] + b->margin[RIGHT];
            }
            else if (b->type == BOX_REPLACED || s->width.kind == LENGTH_FIXED)
                need =
                    b->w + (b->type == BOX_REPLACED ? 0 : 0) + b->margin[LEFT] + b->margin[RIGHT];
            else
            {
                int32_t least, most;
                intrinsic(b, &least, &most);
                resolve_edges(b, f->width);
                need = smaller(least, f->width) + b->margin[LEFT] + b->margin[RIGHT];
            }
            if (right - left >= need)
                break;
            int32_t next = float_next(f->bfc, y, y + 1);
            if (next >= FAR || next <= y)
                break;
            y = next;
        }
        int32_t bottom;
        if (b->type == BOX_TABLE)
            bottom = layout_table(b, left, y, right - left);
        else if (b->type == BOX_REPLACED)
        {
            b->x = left + b->margin[LEFT];
            b->y = y;
            bottom = y + b->h;
        }
        else
        {
            if (left != f->left || right != f->left + f->width)
                block_width(b, left, right - left);
            layout_box(b, b->x, y, inner_w(b), f->height, -1);
            bottom = b->y + b->h;
        }
        *cursor = bottom;
        *m = (margin_t){0, 0};
        margin_add(m, b->margin[BOTTOM]);
        return;
    }
    bool adjoin = !cleared && !b->border[TOP] && !b->padding[TOP] && pending_count < PENDING_LIMIT;
    int32_t specified = size_of(b, &s->height, f->height, false);
    if (specified < 0)
        specified = ratio_height(b, inner_w(b));
    flow_t inner = {f->bfc, inner_x(b), inner_w(b), specified};
    int32_t inner_cursor;
    margin_t inner_m;
    if (adjoin)
    {
        pending[pending_count++] = b;
        inner_cursor = *cursor;
        inner_m = cleared ? (margin_t){0, 0} : *m;
    }
    else
    {
        resolve_pending(y);
        b->y = y;
        inner_cursor = inner_y(b);
        inner_m = (margin_t){0, 0};
    }
    if (b->flags & BOX_LIST_ITEM)
        marker_wanted = b;
    if (b->flags & BOX_INLINE_CONTENT)
    {
        int32_t start = inner_cursor + margin_sum(&inner_m);
        bool lines = inline_content(b);
        int32_t end = layout_lines(b, &inner, start);
        if (lines || !adjoin)
        {
            inner_cursor = end;
            inner_m = (margin_t){0, 0};
        }
    }
    else
        flow_children(b, &inner, &inner_cursor, &inner_m);
    if (marker_wanted == b)
        marker_wanted = 0;
    bool still = adjoin && pending_count > pending_base && pending[pending_count - 1] == b;
    bool min_height = size_of(b, &s->min_height, f->height, false) > 0;
    bool adjoin_bottom = !b->border[BOTTOM] && !b->padding[BOTTOM] && specified < 0 && !min_height;
    if (still)
    {
        if (adjoin_bottom)
        {
            /* Empty: its margins collapse through it. */
            --pending_count;
            b->y = *cursor + margin_sum(&inner_m);
            b->h = 0;
            margin_add(&inner_m, b->margin[BOTTOM]);
            *m = inner_m;
            return;
        }
        resolve_pending(*cursor + margin_sum(&inner_m));
        inner_cursor = b->y;
        inner_m = (margin_t){0, 0};
    }
    int32_t content_top = inner_y(b);
    int32_t content;
    if (adjoin_bottom)
        content = inner_cursor - content_top;
    else
    {
        content = inner_cursor + margin_sum(&inner_m) - content_top;
        inner_m = (margin_t){0, 0};
    }
    if (specified >= 0)
        content = specified;
    content = larger(clamp_size(b, content, f->height, false), 0);
    b->h = content + edges_y(b);
    *cursor = b->y + b->h;
    *m = inner_m;
    margin_add(m, b->margin[BOTTOM]);
}

static int32_t layout_flex(box_t *b, flow_t *f, int32_t specified_height);
static int32_t layout_grid(box_t *b, flow_t *f, int32_t specified_height);

/* A box with its own formatting context at a place, with a content width: floats, inline
   blocks, cells, flex items and absolute boxes. forced_height, when not -1, is a content height
   that the insets of an absolute box give. */
static void layout_box_inside(box_t *b, int32_t x, int32_t y, int32_t width, int32_t cb_height,
                              int32_t forced_height);

static void layout_box(box_t *b, int32_t x, int32_t y, int32_t width, int32_t cb_height,
                       int32_t forced_height)
{
    /* Lines inside a float or an inline block do not place the marker of a list item around it. */
    box_t *outer_marker = marker_wanted;
    marker_wanted = 0;
    layout_box_inside(b, x, y, width, cb_height, forced_height);
    marker_wanted = outer_marker;
}

static void layout_box_inside(box_t *b, int32_t x, int32_t y, int32_t width, int32_t cb_height,
                              int32_t forced_height)
{
    b->x = x;
    b->y = y;
    b->flags |= BOX_ROOT;
    if (b->type == BOX_REPLACED)
    {
        size_replaced(b, width, cb_height);
        return;
    }
    if (b->type == BOX_TABLE)
    {
        layout_table(b, x - b->margin[LEFT], y - b->margin[TOP],
                     width + edges_x(b) + b->margin[LEFT] + b->margin[RIGHT]);
        return;
    }
    b->w = width + edges_x(b);
    bfc_t bfc = {0, -FAR};
    int32_t specified =
        forced_height >= 0 ? forced_height : size_of(b, &b->style->height, cb_height, false);
    /* The children's percentages take the height within min- and max-height. */
    if (specified >= 0 && forced_height < 0)
        specified = larger(clamp_size(b, specified, cb_height, false), 0);
    if (specified < 0)
        specified = ratio_height(b, inner_w(b));
    flow_t inner = {&bfc, inner_x(b), inner_w(b), specified};
    int32_t top = inner_y(b), content;
    unsigned saved = pending_count, saved_base = pending_base;
    pending_base = pending_count;
    if (b->type == BOX_FLEX)
    {
        content = layout_flex(b, &inner, specified);
        bool column = b->style->flex_direction == FLEX_COLUMN ||
                      b->style->flex_direction == FLEX_COLUMN_REVERSE;
        int32_t clamped = larger(clamp_size(b, content, cb_height, false), 0);
        if (column && specified < 0 && clamped != content)
        {
            /* The main size of a column without a height is its content within min- and
               max-height; the items grow or shrink to it. */
            inner.height = clamped;
            content = layout_flex(b, &inner, clamped);
        }
    }
    else if (b->type == BOX_GRID)
        content = layout_grid(b, &inner, specified);
    else if (b->flags & BOX_INLINE_CONTENT)
    {
        if (b->flags & BOX_LIST_ITEM)
            marker_wanted = b;
        content = layout_lines(b, &inner, top) - top;
        if (marker_wanted == b)
            marker_wanted = 0;
    }
    else
    {
        int32_t cursor = top;
        margin_t m = {0, 0};
        if (b->flags & BOX_LIST_ITEM)
            marker_wanted = b;
        flow_children(b, &inner, &cursor, &m);
        if (marker_wanted == b)
            marker_wanted = 0;
        resolve_pending(cursor + margin_sum(&m));
        content = cursor + margin_sum(&m) - top;
    }
    pending_count = saved;
    pending_base = saved_base;
    if (bfc.floats)
        content = larger(content, float_bottom(&bfc) - top);
    int32_t natural = content;
    if (specified >= 0)
        content = specified;
    content = larger(clamp_size(b, content, cb_height, false), 0);
    b->h = content + edges_y(b);
    /* The content of a button that is not a flex or grid container sits in its middle. */
    if (b->node && b->node->tag == TAG_BUTTON && b->type != BOX_FLEX && b->type != BOX_GRID &&
        content > natural)
        translate_inside(b, (content - natural) / 2);
}

/* Tables */

static grid_t *table_grid(box_t *t)
{
    if (t->data)
        return t->data;
    grid_t *g = page_alloc(sizeof(grid_t));
    if (!g)
        return 0;
    uint32_t rows = 0, cells = 0;
    for (box_t *group = t->first; group; group = group->next)
        if (group->type == BOX_ROW_GROUP)
            for (box_t *row = group->first; row; row = row->next)
            {
                ++rows;
                for (box_t *cell = row->first; cell; cell = cell->next)
                    ++cells;
            }
    g->rows = page_alloc((rows + 1) * sizeof(box_t *));
    g->cells = page_alloc((cells + 1) * sizeof(box_t *));
    g->cell_row = page_alloc((cells + 1) * sizeof(uint32_t));
    g->cell_column = page_alloc((cells + 1) * sizeof(uint32_t));
    if (!g->rows || !g->cells || !g->cell_row || !g->cell_column)
        return 0;
    /* Header groups first, footers last. */
    for (int pass = 0; pass < 3; ++pass)
        for (box_t *group = t->first; group; group = group->next)
        {
            if (group->type != BOX_ROW_GROUP)
                continue;
            uint8_t display = group->style->display;
            int which = display == DISPLAY_TABLE_HEADER_GROUP   ? 0
                        : display == DISPLAY_TABLE_FOOTER_GROUP ? 2
                                                                : 1;
            if (which != pass)
                continue;
            for (box_t *row = group->first; row; row = row->next)
                g->rows[g->row_count++] = row;
        }
    memset(busy, 0, sizeof(busy));
    for (uint32_t r = 0; r < g->row_count; ++r)
    {
        uint32_t column = 0;
        for (box_t *cell = g->rows[r]->first; cell; cell = cell->next)
        {
            while (column < COLUMN_LIMIT && busy[column] > r)
                ++column;
            if (column >= COLUMN_LIMIT)
                break;
            uint32_t span = cell->colspan;
            if (span > COLUMN_LIMIT - column)
                span = COLUMN_LIMIT - column;
            cell->colspan = (uint16_t)span;
            if (cell->rowspan > g->row_count - r)
                cell->rowspan = (uint16_t)(g->row_count - r);
            for (uint32_t k = 0; k < span; ++k)
                busy[column + k] = r + cell->rowspan;
            g->cells[g->cell_count] = cell;
            g->cell_row[g->cell_count] = r;
            g->cell_column[g->cell_count++] = column;
            column += span;
            if (column > g->columns)
                g->columns = column;
        }
    }
    uint32_t n = g->columns + 1;
    g->min = page_alloc(n * sizeof(int32_t));
    g->max = page_alloc(n * sizeof(int32_t));
    g->width = page_alloc(n * sizeof(int32_t));
    g->x = page_alloc(n * sizeof(int32_t));
    g->percent = page_alloc(n * sizeof(int32_t));
    g->fixed = page_alloc(n * sizeof(bool));
    if (!g->min || !g->max || !g->width || !g->x || !g->percent || !g->fixed)
        return 0;
    t->data = g;
    return g;
}

static int32_t spacing_x(const box_t *t, const grid_t *g)
{
    return t->style->collapse ? -g->overlap : t->style->border_spacing[0];
}

static int32_t spacing_y(const box_t *t, const grid_t *g)
{
    return t->style->collapse ? -g->overlap : t->style->border_spacing[1];
}

/* Space the columns take besides their widths. */
static int32_t spacing_total(const box_t *t, const grid_t *g)
{
    if (!g->columns)
        return 0;
    return t->style->collapse ? -g->overlap * (int32_t)(g->columns - 1)
                              : t->style->border_spacing[0] * (int32_t)(g->columns + 1);
}

static void table_columns(box_t *t, grid_t *g)
{
    uint32_t n = g->columns;
    for (uint32_t c = 0; c < n; ++c)
    {
        g->min[c] = g->max[c] = g->percent[c] = 0;
        g->fixed[c] = false;
    }
    g->overlap = 0;
    for (uint32_t k = 0; k < g->cell_count; ++k)
    {
        box_t *cell = g->cells[k];
        int32_t least, most;
        intrinsic(cell, &least, &most);
        if (t->style->collapse)
            g->overlap = larger(g->overlap, smaller(cell->border[LEFT], 8));
        const length_t *width = &cell->style->width;
        uint32_t column = g->cell_column[k];
        if (cell->colspan != 1)
            continue;
        g->min[column] = larger(g->min[column], least);
        g->max[column] = larger(g->max[column], most);
        if (width->kind == LENGTH_FIXED && width->percent)
            g->percent[column] = larger(g->percent[column], width->percent);
        else if (width->kind == LENGTH_FIXED)
            g->fixed[column] = true;
    }
    int32_t gap = spacing_x(t, g);
    for (uint32_t k = 0; k < g->cell_count; ++k)
    {
        box_t *cell = g->cells[k];
        uint32_t span = cell->colspan, column = g->cell_column[k];
        if (span < 2)
            continue;
        int32_t least, most;
        intrinsic(cell, &least, &most);
        int32_t sum_min = gap * (int32_t)(span - 1), sum_max = sum_min;
        for (uint32_t c = column; c < column + span; ++c)
        {
            sum_min += g->min[c];
            sum_max += g->max[c];
        }
        if (least > sum_min)
        {
            int32_t extra = least - sum_min, weight = 0, given = 0;
            for (uint32_t c = column; c < column + span; ++c)
                weight += g->max[c];
            for (uint32_t c = column; c < column + span; ++c)
            {
                int32_t share = weight ? muldiv(extra, g->max[c], weight) : extra / (int32_t)span;
                if (c == column + span - 1)
                    share = extra - given;
                g->min[c] += share;
                given += share;
            }
        }
        if (most > sum_max)
        {
            int32_t extra = most - sum_max, weight = 0, given = 0;
            for (uint32_t c = column; c < column + span; ++c)
                weight += g->max[c];
            for (uint32_t c = column; c < column + span; ++c)
            {
                int32_t share = weight ? muldiv(extra, g->max[c], weight) : extra / (int32_t)span;
                if (c == column + span - 1)
                    share = extra - given;
                g->max[c] += share;
                given += share;
            }
        }
    }
    for (uint32_t c = 0; c < n; ++c)
        if (g->max[c] < g->min[c])
            g->max[c] = g->min[c];
}

static void table_intrinsic(box_t *t, int32_t *min_out, int32_t *max_out)
{
    grid_t *g = table_grid(t);
    int32_t least = 0, most = 0;
    if (g)
    {
        table_columns(t, g);
        for (uint32_t c = 0; c < g->columns; ++c)
        {
            least += g->min[c];
            most += g->max[c];
        }
        least += spacing_total(t, g);
        most += spacing_total(t, g);
    }
    for (box_t *c = t->first; c; c = c->next)
        if (c->type == BOX_CAPTION)
        {
            int32_t mn, mx;
            intrinsic(c, &mn, &mx);
            least = larger(least, mn);
        }
    *min_out = larger(least, 0);
    *max_out = larger(most, *min_out);
}

/* Lays out a table in the room from left to left + available, with its top margin edge at y.
   Returns the bottom of its margin box, captions included. */
static int32_t layout_table(box_t *t, int32_t left, int32_t y, int32_t available)
{
    const style_t *s = t->style;
    resolve_edges(t, available);
    t->flags |= BOX_ROOT;
    grid_t *g = table_grid(t);
    if (!g)
    {
        t->x = left + t->margin[LEFT];
        t->y = y + t->margin[TOP];
        t->w = edges_x(t);
        t->h = edges_y(t);
        return t->y + t->h + t->margin[BOTTOM];
    }
    table_columns(t, g);
    resolve_edges(t, available);
    uint32_t n = g->columns;
    int32_t edges = edges_x(t), spacing = spacing_total(t, g);
    int32_t sum_min = 0, sum_max = 0;
    for (uint32_t c = 0; c < n; ++c)
    {
        sum_min += g->min[c];
        sum_max += g->max[c];
    }
    int32_t caption_min = 0;
    for (box_t *c = t->first; c; c = c->next)
        if (c->type == BOX_CAPTION)
        {
            int32_t mn, mx;
            intrinsic(c, &mn, &mx);
            caption_min = larger(caption_min, mn);
        }
    int32_t table_min = larger(sum_min + spacing + edges, caption_min);
    int32_t table_max = larger(sum_max + spacing + edges, table_min);
    int32_t specified = size_of(t, &s->width, available, true);
    int32_t room_outer = available - t->margin[LEFT] - t->margin[RIGHT];
    int32_t w;
    if (specified >= 0)
        w = larger(specified + edges, table_min);
    else
        w = larger(smaller(room_outer, table_max), table_min);
    int32_t most = size_of(t, &s->max_width, available, true);
    if (most >= 0 && w > most + edges)
        w = larger(most + edges, table_min);
    int32_t room = w - edges - spacing;
    /* Columns with percentages first, cut down so that they add up to at most 100% and leave
       the other columns their narrowest widths; then the others share what is left. */
    int32_t free_min = 0, free_max = 0, taken = 0, percent_sum = 0, percent_min = 0;
    for (uint32_t c = 0; c < n; ++c)
    {
        if (g->percent[c])
        {
            int32_t share = smaller(g->percent[c], 10000 - percent_sum);
            percent_sum += share;
            g->width[c] = larger(g->min[c], muldiv(room, share, 10000));
            taken += g->width[c];
            percent_min += g->min[c];
        }
        else
        {
            free_min += g->min[c];
            free_max += g->max[c];
        }
    }
    if (taken > room - free_min && taken > percent_min)
    {
        int32_t extra = larger(room - free_min - percent_min, 0), wanted = taken - percent_min;
        taken = 0;
        for (uint32_t c = 0; c < n; ++c)
            if (g->percent[c])
            {
                g->width[c] = g->min[c] + muldiv(g->width[c] - g->min[c], extra, wanted);
                taken += g->width[c];
            }
    }
    int32_t rest = room - taken;
    int32_t growing = 0;
    for (uint32_t c = 0; c < n; ++c)
        if (!g->percent[c] && !g->fixed[c])
            growing += g->max[c] ? g->max[c] : 1;
    int32_t given = 0;
    uint32_t last = n;
    for (uint32_t c = 0; c < n; ++c)
    {
        if (g->percent[c])
            continue;
        last = c;
        int32_t width;
        if (rest >= free_max)
        {
            width = g->max[c];
            if (specified >= 0 || s->width.kind == LENGTH_FIXED)
            {
                int32_t extra = rest - free_max;
                if (growing && !g->fixed[c])
                    width += muldiv(extra, g->max[c] ? g->max[c] : 1, growing);
                else if (!growing)
                    width += muldiv(extra, g->max[c], free_max ? free_max : 1);
            }
        }
        else if (rest >= free_min && free_max > free_min)
            width = g->min[c] + muldiv(g->max[c] - g->min[c], rest - free_min, free_max - free_min);
        else
            width = g->min[c];
        g->width[c] = width;
        given += width;
    }
    if (last < n && rest > given &&
        (rest >= free_max ? specified >= 0 || s->width.kind == LENGTH_FIXED : rest >= free_min))
        g->width[last] += rest - given;
    else if (last == n && rest > 0 && taken > 0 && specified >= 0)
    {
        /* Only columns with percentages: they grow to the width of the table. */
        int32_t added = 0;
        for (uint32_t c = 0; c < n; ++c)
        {
            int32_t share = muldiv(rest, g->width[c], taken);
            g->width[c] += share;
            added += share;
        }
        g->width[n - 1] += rest - added;
    }
    int32_t sum = spacing + edges;
    for (uint32_t c = 0; c < n; ++c)
        sum += g->width[c];
    w = larger(w, sum);
    int32_t outer_rest = available - w - t->margin[LEFT] - t->margin[RIGHT];
    if (outer_rest > 0)
    {
        bool auto_left = s->margin[LEFT].kind == LENGTH_AUTO,
             auto_right = s->margin[RIGHT].kind == LENGTH_AUTO;
        if (auto_left && auto_right)
            t->margin[LEFT] = clamp16(t->margin[LEFT] + outer_rest / 2);
        else if (auto_left)
            t->margin[LEFT] = clamp16(t->margin[LEFT] + outer_rest);
    }
    t->x = left + t->margin[LEFT];
    t->w = w;
    int32_t top = y + t->margin[TOP];
    for (box_t *c = t->first; c; c = c->next)
        if (c->type == BOX_CAPTION && !c->style->caption_bottom)
        {
            resolve_edges(c, w);
            layout_box(c, t->x + c->margin[LEFT], top + c->margin[TOP],
                       larger(w - c->margin[LEFT] - c->margin[RIGHT] - edges_x(c), 0), -1, -1);
            top = c->y + c->h + c->margin[BOTTOM];
        }
    t->y = top;
    int32_t gap_x = spacing_x(t, g), gap_y = spacing_y(t, g);
    bool separate = !s->collapse;
    int32_t cx = inner_x(t) + (separate ? gap_x : 0);
    for (uint32_t c = 0; c < n; ++c)
    {
        g->x[c] = cx;
        cx += g->width[c] + gap_x;
    }
    int32_t *heights = page_alloc((g->row_count + 1) * sizeof(int32_t));
    if (!heights)
        return t->y;
    for (uint32_t r = 0; r < g->row_count; ++r)
    {
        resolve_edges(g->rows[r], w);
        heights[r] = larger(size_of(g->rows[r], &g->rows[r]->style->height, -1, false), 0);
    }
    for (uint32_t k = 0; k < g->cell_count; ++k)
    {
        box_t *cell = g->cells[k];
        uint32_t column = g->cell_column[k];
        int32_t width = gap_x * (int32_t)(cell->colspan - 1);
        for (uint32_t c = column; c < column + cell->colspan && c < n; ++c)
            width += g->width[c];
        resolve_edges(cell, w);
        layout_box(cell, g->x[column], 0, larger(width - edges_x(cell), 0), -1, -1);
        cell->w = width;
        if (cell->rowspan == 1)
            heights[g->cell_row[k]] = larger(heights[g->cell_row[k]], cell->h);
    }
    for (uint32_t k = 0; k < g->cell_count; ++k)
    {
        box_t *cell = g->cells[k];
        if (cell->rowspan < 2)
            continue;
        uint32_t r = g->cell_row[k];
        int32_t total = gap_y * (int32_t)(cell->rowspan - 1);
        for (uint32_t i = r; i < r + cell->rowspan; ++i)
            total += heights[i];
        if (cell->h > total)
            heights[r + cell->rowspan - 1] += cell->h - total;
    }
    int32_t ry = inner_y(t) + (separate ? gap_y : 0);
    for (uint32_t r = 0; r < g->row_count; ++r)
    {
        box_t *row = g->rows[r];
        row->x = inner_x(t);
        row->w = inner_w(t);
        row->y = ry;
        row->h = heights[r];
        ry += heights[r] + gap_y;
    }
    int32_t grid_bottom = g->row_count ? ry - gap_y + (separate ? gap_y : 0) : inner_y(t);
    for (uint32_t k = 0; k < g->cell_count; ++k)
    {
        box_t *cell = g->cells[k];
        uint32_t r = g->cell_row[k], end = r + cell->rowspan - 1;
        int32_t cy = g->rows[r]->y;
        int32_t height = g->rows[end]->y + g->rows[end]->h - cy;
        translate(cell, 0, cy - cell->y);
        int32_t natural = cell->h;
        cell->h = height;
        uint8_t va = cell->style->vertical_align;
        if (va == VALIGN_MIDDLE)
            translate_inside(cell, (height - natural) / 2);
        else if (va == VALIGN_BOTTOM)
            translate_inside(cell, height - natural);
    }
    for (box_t *group = t->first; group; group = group->next)
        if (group->type == BOX_ROW_GROUP && group->first)
        {
            group->x = inner_x(t);
            group->w = inner_w(t);
            group->y = group->first->y;
            group->h = group->last->y + group->last->h - group->y;
        }
    int32_t content = grid_bottom - inner_y(t);
    int32_t height = size_of(t, &s->height, -1, false);
    if (height > content)
        content = height;
    t->h = content + edges_y(t);
    int32_t bottom = t->y + t->h;
    for (box_t *c = t->first; c; c = c->next)
        if (c->type == BOX_CAPTION && c->style->caption_bottom)
        {
            resolve_edges(c, w);
            layout_box(c, t->x + c->margin[LEFT], bottom + c->margin[TOP],
                       larger(w - c->margin[LEFT] - c->margin[RIGHT] - edges_x(c), 0), -1, -1);
            bottom = c->y + c->h + c->margin[BOTTOM];
        }
    return bottom + t->margin[BOTTOM];
}

/* Flex */

typedef struct
{
    box_t *box;
    int32_t base; /* content sizes along the main axis */
    int32_t hypothetical;
    int32_t least;
    int32_t most;
    int32_t size;
    int32_t edges;   /* padding and border along the main axis */
    int32_t margins; /* along the main axis */
    bool frozen;
} flex_item_t;

static void flex_intrinsic(box_t *f, int32_t *min_out, int32_t *max_out)
{
    const style_t *s = f->style;
    bool row = s->flex_direction == FLEX_ROW || s->flex_direction == FLEX_ROW_REVERSE;
    int32_t least = 0, most = 0, gap = row ? length_of(&s->gap[1], 0) : 0;
    unsigned count = 0;
    for (box_t *c = f->first; c; c = c->next)
    {
        if (c->flags & BOX_ABSOLUTE)
            continue;
        int32_t mn, mx;
        intrinsic(c, &mn, &mx);
        int32_t margins = c->margin[LEFT] + c->margin[RIGHT];
        if (row)
        {
            most += mx + margins + (count ? gap : 0);
            least = s->flex_wrap ? larger(least, mn + margins)
                                 : least + mn + margins + (count ? gap : 0);
        }
        else
        {
            most = larger(most, mx + margins);
            least = larger(least, mn + margins);
        }
        ++count;
    }
    *min_out = least;
    *max_out = larger(most, least);
}

static uint8_t item_align(const box_t *container, const box_t *item)
{
    uint8_t align = item->style->align_self;
    if (align == PLACE_AUTO)
        align = container->style->align_items;
    return align == PLACE_NORMAL ? PLACE_STRETCH : align;
}

/* Lays out the items of a flex container in its content box; returns the content height. */
static int32_t layout_flex(box_t *b, flow_t *f, int32_t specified_height)
{
    const style_t *s = b->style;
    bool row = s->flex_direction == FLEX_ROW || s->flex_direction == FLEX_ROW_REVERSE;
    bool reverse =
        s->flex_direction == FLEX_ROW_REVERSE || s->flex_direction == FLEX_COLUMN_REVERSE;
    int32_t width = f->width, left = f->left, top = inner_y(b);
    unsigned count = 0;
    for (box_t *c = b->first; c; c = c->next)
        if (!(c->flags & BOX_ABSOLUTE))
            ++count;
        else
            add_absolute(c, left, top);
    if (!count)
        return 0;
    flex_item_t *items = page_alloc(count * sizeof(flex_item_t));
    if (!items)
        return 0;
    unsigned n = 0;
    for (box_t *c = b->first; c; c = c->next)
        if (!(c->flags & BOX_ABSOLUTE))
        {
            unsigned k = n++;
            while (k && items[k - 1].box->style->order > c->style->order)
            {
                items[k] = items[k - 1];
                --k;
            }
            items[k] = (flex_item_t){0};
            items[k].box = c;
        }
    if (reverse)
        for (unsigned i = 0; i < n / 2; ++i)
        {
            flex_item_t t = items[i];
            items[i] = items[n - 1 - i];
            items[n - 1 - i] = t;
        }
    int32_t main_size = row ? width : specified_height;
    int32_t gap_main = length_of(row ? &s->gap[1] : &s->gap[0], larger(main_size, 0));
    int32_t gap_cross = length_of(row ? &s->gap[0] : &s->gap[1], width);
    for (unsigned i = 0; i < n; ++i)
    {
        flex_item_t *it = &items[i];
        box_t *c = it->box;
        c->flags |= BOX_ROOT;
        resolve_edges(c, width);
        it->edges = row ? edges_x(c) : edges_y(c);
        it->margins = row ? c->margin[LEFT] + c->margin[RIGHT] : c->margin[TOP] + c->margin[BOTTOM];
        int32_t base = -1;
        bool content_base = false;
        const length_t *basis = &c->style->flex_basis;
        if (basis->kind == LENGTH_FIXED)
            base = size_of(c, basis, main_size, row);
        if (base < 0)
            base = size_of(c, row ? &c->style->width : &c->style->height, main_size, row);
        if (base < 0)
        {
            if (c->type == BOX_REPLACED)
            {
                int32_t w, h;
                replaced_size(c, width, -1, &w, &h);
                base = row ? w : h;
            }
            else if (row)
            {
                int32_t mn, mx;
                intrinsic(c, &mn, &mx);
                resolve_edges(c, width);
                base = larger(mx - edges_x(c), 0);
            }
            else
            {
                int32_t w = size_of(c, &c->style->width, width, true);
                if (w < 0)
                    w = item_align(b, c) == PLACE_STRETCH
                            ? larger(width - c->margin[LEFT] - c->margin[RIGHT] - edges_x(c), 0)
                            : fit_width(c, width);
                layout_box(c, 0, 0, w, -1, -1);
                base = larger(c->h - edges_y(c), 0);
                content_base = true;
            }
        }
        it->base = base;
        int32_t least = 0;
        const length_t *min_length = row ? &c->style->min_width : &c->style->min_height;
        if (min_length->kind == LENGTH_FIXED)
            least = larger(size_of(c, min_length, main_size, row), 0);
        else if (row && !c->style->clip && !c->style->scrolls)
        {
            /* The automatic minimum: the content does not shrink below its widest word. */
            int32_t mn, mx;
            intrinsic(c, &mn, &mx);
            resolve_edges(c, width);
            least = larger(mn - edges_x(c), 0);
            int32_t own = size_of(c, &c->style->width, width, true);
            if (own >= 0)
                least = smaller(least, own);
        }
        else if (!row && !c->style->clip && !c->style->scrolls)
        {
            /* In a column it is the height of the content. */
            int32_t own = size_of(c, &c->style->height, main_size, false);
            if (content_base)
                least = base;
            else if (own >= 0)
                least = own;
            else if (c->type != BOX_REPLACED)
            {
                int32_t w = size_of(c, &c->style->width, width, true);
                if (w < 0)
                    w = item_align(b, c) == PLACE_STRETCH
                            ? larger(width - c->margin[LEFT] - c->margin[RIGHT] - edges_x(c), 0)
                            : fit_width(c, width);
                layout_box(c, 0, 0, w, -1, -1);
                least = larger(c->h - edges_y(c), 0);
            }
        }
        int32_t most =
            size_of(c, row ? &c->style->max_width : &c->style->max_height, main_size, row);
        it->least = least;
        it->most = most < 0 ? FAR : larger(most, least);
        it->hypothetical = base < least ? least : base > it->most ? it->most : base;
    }
    int32_t cross_top = top, content_main = 0;
    unsigned start = 0;
    while (start < n)
    {
        /* One line */
        unsigned end = start + 1;
        int32_t used = items[start].hypothetical + items[start].edges + items[start].margins;
        if (s->flex_wrap && main_size >= 0)
            while (end < n)
            {
                int32_t next = items[end].hypothetical + items[end].edges + items[end].margins;
                if (used + gap_main + next > main_size)
                    break;
                used += gap_main + next;
                ++end;
            }
        else
            for (; end < n; ++end)
                used += gap_main + items[end].hypothetical + items[end].edges + items[end].margins;
        int32_t room = main_size >= 0 ? main_size : used;
        for (unsigned i = start; i < end; ++i)
        {
            items[i].size = items[i].hypothetical;
            items[i].frozen = false;
        }
        bool growing = room > used;
        for (int round = 0; round < 5; ++round)
        {
            int32_t taken = gap_main * (int32_t)(end - start - 1), weight = 0;
            for (unsigned i = start; i < end; ++i)
            {
                flex_item_t *it = &items[i];
                taken += it->edges + it->margins + (it->frozen ? it->size : it->base);
                if (!it->frozen)
                    weight += growing ? it->box->style->flex_grow
                                      : muldiv(it->box->style->flex_shrink, it->base, 1000);
            }
            int32_t free = room - taken;
            if (!weight || (growing ? free <= 0 : free >= 0))
            {
                for (unsigned i = start; i < end; ++i)
                    if (!items[i].frozen)
                        items[i].size = items[i].hypothetical;
                break;
            }
            if (growing && weight < 1000)
                free = muldiv(free, weight, 1000);
            bool clamped = false;
            for (unsigned i = start; i < end; ++i)
            {
                flex_item_t *it = &items[i];
                if (it->frozen)
                    continue;
                int32_t share =
                    growing
                        ? muldiv(free, it->box->style->flex_grow, weight)
                        : muldiv(free, muldiv(it->box->style->flex_shrink, it->base, 1000), weight);
                int32_t size = it->base + share;
                if (size < it->least)
                    size = it->least, it->frozen = clamped = true;
                else if (size > it->most)
                    size = it->most, it->frozen = clamped = true;
                it->size = size;
            }
            if (!clamped)
                break;
        }
        /* Main axis places */
        int32_t total = gap_main * (int32_t)(end - start - 1);
        unsigned auto_margins = 0;
        for (unsigned i = start; i < end; ++i)
        {
            const style_t *is = items[i].box->style;
            total += items[i].size + items[i].edges + items[i].margins;
            auto_margins += row ? (is->margin[LEFT].kind == LENGTH_AUTO) +
                                      (is->margin[RIGHT].kind == LENGTH_AUTO)
                                : (is->margin[TOP].kind == LENGTH_AUTO) +
                                      (is->margin[BOTTOM].kind == LENGTH_AUTO);
        }
        int32_t free = main_size >= 0 ? main_size - total : 0;
        int32_t offset = 0, between = 0, auto_share = 0;
        if (free > 0 && auto_margins)
            auto_share = free / (int32_t)auto_margins;
        else if (free > 0)
        {
            uint8_t justify = s->justify_content;
            unsigned k = end - start;
            if (reverse && (justify == PLACE_START || justify == PLACE_NORMAL))
                justify = PLACE_END;
            else if (reverse && justify == PLACE_END)
                justify = PLACE_START;
            switch (justify)
            {
            case PLACE_END:
                offset = free;
                break;
            case PLACE_CENTER:
                offset = free / 2;
                break;
            case PLACE_BETWEEN:
                between = k > 1 ? free / (int32_t)(k - 1) : 0;
                break;
            case PLACE_AROUND:
                between = free / (int32_t)k;
                offset = between / 2;
                break;
            case PLACE_EVENLY:
                between = free / (int32_t)(k + 1);
                offset = between;
                break;
            default:
                break;
            }
        }
        int32_t position = (row ? left : top) + offset, line_cross = 0;
        for (unsigned i = start; i < end; ++i)
        {
            flex_item_t *it = &items[i];
            box_t *c = it->box;
            const style_t *is = c->style;
            int32_t before_margin = row ? c->margin[LEFT] : c->margin[TOP];
            int32_t after_margin = row ? c->margin[RIGHT] : c->margin[BOTTOM];
            if (row ? is->margin[LEFT].kind == LENGTH_AUTO : is->margin[TOP].kind == LENGTH_AUTO)
                before_margin += auto_share;
            if (row ? is->margin[RIGHT].kind == LENGTH_AUTO
                    : is->margin[BOTTOM].kind == LENGTH_AUTO)
                after_margin += auto_share;
            position += before_margin;
            if (row)
            {
                int32_t definite = s->flex_wrap || specified_height < 0 ? -1 : specified_height;
                if (c->type == BOX_REPLACED)
                {
                    resolve_edges(c, width);
                    int32_t w, h;
                    replaced_size(c, width, definite, &w, &h);
                    c->x = position;
                    c->y = cross_top + c->margin[TOP];
                    c->w = it->size + edges_x(c);
                    c->h = (keeps_ratio(c) && c->style->height.kind == LENGTH_AUTO && w > 0
                                ? muldiv(h, it->size, w)
                                : h) +
                           edges_y(c);
                }
                else
                    layout_box(c, position, cross_top + c->margin[TOP], it->size, definite, -1);
                line_cross = larger(line_cross, c->h + c->margin[TOP] + c->margin[BOTTOM]);
            }
            else
            {
                int32_t w = size_of(c, &is->width, width, true);
                if (w < 0)
                    w = item_align(b, c) == PLACE_STRETCH && is->margin[LEFT].kind != LENGTH_AUTO &&
                                is->margin[RIGHT].kind != LENGTH_AUTO
                            ? larger(width - c->margin[LEFT] - c->margin[RIGHT] - edges_x(c), 0)
                            : fit_width(c, width);
                w = clamp_size(c, w, width, true);
                if (c->type == BOX_REPLACED)
                {
                    resolve_edges(c, width);
                    size_replaced(c, width, -1);
                    c->x = left + c->margin[LEFT];
                    c->y = position;
                }
                else
                    layout_box(c, left + c->margin[LEFT], position, w, -1, it->size);
                line_cross = larger(line_cross, c->w + c->margin[LEFT] + c->margin[RIGHT]);
            }
            position += (row ? c->w : c->h) + after_margin + gap_main + between;
        }
        content_main = larger(content_main, position - gap_main - between - (row ? left : top));
        if (!row)
            line_cross = width;
        else if (!s->flex_wrap && specified_height >= 0)
            line_cross = specified_height;
        /* Cross axis */
        for (unsigned i = start; i < end; ++i)
        {
            box_t *c = items[i].box;
            const style_t *is = c->style;
            uint8_t align = item_align(b, c);
            if (row)
            {
                int32_t outer = c->h + c->margin[TOP] + c->margin[BOTTOM],
                        free_cross = line_cross - outer;
                bool auto_top = is->margin[TOP].kind == LENGTH_AUTO,
                     auto_bottom = is->margin[BOTTOM].kind == LENGTH_AUTO;
                if (auto_top && auto_bottom)
                    translate(c, 0, free_cross / 2);
                else if (auto_top)
                    translate(c, 0, free_cross);
                else if (auto_bottom)
                    ;
                else if (align == PLACE_STRETCH && is->height.kind == LENGTH_AUTO && free_cross > 0)
                    c->h = clamp_size(c, c->h + free_cross - edges_y(c), -1, false) + edges_y(c);
                else if (align == PLACE_CENTER)
                    translate(c, 0, free_cross / 2);
                else if (align == PLACE_END)
                    translate(c, 0, free_cross);
            }
            else
            {
                int32_t free_cross = line_cross - c->w - c->margin[LEFT] - c->margin[RIGHT];
                if (is->margin[LEFT].kind == LENGTH_AUTO && is->margin[RIGHT].kind == LENGTH_AUTO)
                    translate(c, free_cross / 2, 0);
                else if (is->margin[LEFT].kind == LENGTH_AUTO)
                    translate(c, free_cross, 0);
                else if (align == PLACE_CENTER)
                    translate(c, free_cross / 2, 0);
                else if (align == PLACE_END)
                    translate(c, free_cross, 0);
            }
        }
        if (row)
            cross_top += line_cross + gap_cross;
        start = end;
    }
    if (row)
        return cross_top - gap_cross - top;
    return main_size >= 0 ? main_size : content_main;
}

/* Grids: items are placed in cells of rows and columns, then the tracks get their sizes from
   their own sizes and the items in them, and the items are laid out in their areas. */

#define GRID_TRACK_LIMIT 1000

typedef struct
{
    box_t *box;
    int32_t start[2]; /* row, column; from 0 */
    int32_t span[2];
    int32_t outer[2]; /* the margin box: height, width */
} grid_item_t;

typedef struct
{
    track_t track;
    int32_t base;
    int32_t limit; /* growth limit; FAR for none */
    int32_t place;
    bool used;      /* holds an item */
    bool collapsed; /* an empty auto-fit track */
} grid_track_t;

typedef struct
{
    grid_item_t *items;
    unsigned count;
    grid_track_t *tracks[2]; /* rows, columns */
    int32_t size[2];
    int32_t gap[2];
} grid_layout_t;

/* How many times repeat(auto-fill, ...) goes into the room. */
static int32_t auto_repeats(const track_list_t *list, int32_t room, int32_t gap)
{
    if (!list->repeat_count || room < 0)
        return 1;
    int32_t fixed = 0, pattern = 0;
    for (unsigned i = 0; i < list->count; ++i)
    {
        const track_t *t = &list->tracks[i];
        int32_t size = t->max_kind == TRACK_LENGTH   ? length_of(&t->max, room)
                       : t->min_kind == TRACK_LENGTH ? length_of(&t->min, room)
                                                     : 0;
        if (t->max_kind == TRACK_LENGTH && t->min_kind == TRACK_LENGTH)
            size = larger(size, length_of(&t->min, room));
        bool repeated = i >= list->repeat_at && i < (unsigned)list->repeat_at + list->repeat_count;
        if (repeated)
            pattern += size + gap;
        else
            fixed += size + gap;
    }
    if (pattern <= 0)
        return 1;
    int32_t times = (room + gap - fixed) / pattern;
    return times < 1 ? 1 : times > GRID_TRACK_LIMIT / 2 ? GRID_TRACK_LIMIT / 2 : times;
}

static unsigned explicit_count(const track_list_t *list, int32_t repeats)
{
    return list->count + (unsigned)(repeats - 1) * list->repeat_count;
}

static track_t explicit_track(const track_list_t *list, int32_t repeats, unsigned index)
{
    unsigned extra = (unsigned)(repeats - 1) * list->repeat_count;
    if (list->repeat_count && index >= list->repeat_at)
    {
        if (index < list->repeat_at + list->repeat_count + extra)
            return list->tracks[list->repeat_at + (index - list->repeat_at) % list->repeat_count];
        index -= extra;
    }
    return list->tracks[index];
}

/* The lines of an area name in one axis; false when there is no such area. */
static bool area_lines(const grid_areas_t *areas, const char *name, int axis, int32_t *first,
                       int32_t *last)
{
    if (!areas || !name)
        return false;
    bool found = false;
    for (unsigned r = 0; r < areas->rows; ++r)
        for (unsigned c = 0; c < areas->columns; ++c)
            if (areas->names[r * areas->columns + c] == name)
            {
                int32_t at = axis ? (int32_t)c : (int32_t)r;
                if (!found)
                    *first = *last = at;
                *first = smaller(*first, at);
                *last = larger(*last, at);
                found = true;
            }
    return found;
}

/* The start and span of an item in one axis; the start is -1 for automatic placement. */
static void item_lines(const style_t *s, const grid_areas_t *areas, int axis, int32_t count,
                       int32_t *start, int32_t *span)
{
    const grid_line_t *from = &s->grid_place[axis], *to = &s->grid_place[axis + 2];
    int32_t a = -1, b = -1, first, last;
    /* Lines numbered from 0 here */
    if (from->name && area_lines(areas, from->name, axis, &first, &last))
        a = first;
    else if (from->line > 0)
        a = from->line - 1;
    else if (from->line < 0)
        a = larger(count + 1 + from->line, 0);
    if (to->name && area_lines(areas, to->name, axis, &first, &last))
        b = last + 1;
    else if (to->line > 0)
        b = to->line - 1;
    else if (to->line < 0)
        b = larger(count + 1 + to->line, 0);
    int32_t want = from->span ? from->span : to->span ? to->span : 1;
    if (a >= 0 && b >= 0)
    {
        if (b < a)
        {
            int32_t t = a;
            a = b;
            b = t;
        }
        *start = a;
        *span = larger(b - a, 1);
    }
    else if (a >= 0)
        *start = a, *span = to->span ? to->span : 1;
    else if (b >= 0)
        *start = larger(b - want, 0), *span = smaller(want, larger(b, 1));
    else
        *start = -1, *span = want;
    *span = smaller(*span, GRID_TRACK_LIMIT);
    if (*start >= GRID_TRACK_LIMIT)
        *start = GRID_TRACK_LIMIT - 1;
}

typedef struct
{
    uint8_t *cells;
    int32_t rows;    /* along the axis that grows */
    int32_t columns; /* along the other */
} occupancy_t;

static bool cells_free(const occupancy_t *o, int32_t row, int32_t column, int32_t rows,
                       int32_t columns)
{
    if (column + columns > o->columns || row + rows > o->rows)
        return false;
    for (int32_t r = row; r < row + rows; ++r)
        for (int32_t c = column; c < column + columns; ++c)
            if (o->cells[r * o->columns + c])
                return false;
    return true;
}

static void cells_take(occupancy_t *o, int32_t row, int32_t column, int32_t rows, int32_t columns)
{
    for (int32_t r = row; r < row + rows && r < o->rows; ++r)
        for (int32_t c = column; c < column + columns && c < o->columns; ++c)
            o->cells[r * o->columns + c] = 1;
}

/* Places the items of a grid; the tracks of both axes come back without sizes. */
static bool grid_place(box_t *b, int32_t width, int32_t height, grid_layout_t *g)
{
    const style_t *s = b->style;
    g->gap[0] = length_of(&s->gap[0], larger(height, 0));
    g->gap[1] = length_of(&s->gap[1], larger(width, 0));
    int32_t repeats[2] = {auto_repeats(&s->grid_rows, height, g->gap[0]),
                          auto_repeats(&s->grid_columns, width, g->gap[1])};
    const track_list_t *lists[2] = {&s->grid_rows, &s->grid_columns};
    int32_t explicit[2];
    for (int axis = 0; axis < 2; ++axis)
    {
        explicit[axis] = (int32_t)explicit_count(lists[axis], repeats[axis]);
        if (s->areas)
            explicit[axis] = larger(explicit[axis], axis ? s->areas->columns : s->areas->rows);
        explicit[axis] = smaller(explicit[axis], GRID_TRACK_LIMIT);
    }
    unsigned count = 0;
    for (box_t *c = b->first; c; c = c->next)
        count += !(c->flags & BOX_ABSOLUTE);
    g->count = count;
    g->items = count ? page_alloc(count * (uint32_t)sizeof(grid_item_t)) : 0;
    if (count && !g->items)
        return false;
    unsigned n = 0;
    for (box_t *c = b->first; c; c = c->next)
        if (!(c->flags & BOX_ABSOLUTE))
        {
            unsigned k = n++;
            while (k && g->items[k - 1].box->style->order > c->style->order)
            {
                g->items[k] = g->items[k - 1];
                --k;
            }
            grid_item_t *it = &g->items[k];
            *it = (grid_item_t){.box = c};
            for (int axis = 0; axis < 2; ++axis)
                item_lines(c->style, s->areas, axis, explicit[axis], &it->start[axis],
                           &it->span[axis]);
        }
    /* The axis automatic placement walks along (columns for rows of items), and the one
       that grows */
    int along = s->grid_flow & FLOW_COLUMN ? 0 : 1, grows = 1 - along;
    bool dense = (s->grid_flow & FLOW_DENSE) != 0;
    int32_t across = explicit[along];
    int32_t total_grows = explicit[grows];
    for (unsigned i = 0; i < count; ++i)
    {
        const grid_item_t *it = &g->items[i];
        across = larger(across, (it->start[along] >= 0 ? it->start[along] : 0) + it->span[along]);
        total_grows += it->span[grows] + (it->start[grows] >= 0 ? it->start[grows] : 0);
    }
    across = smaller(larger(across, 1), GRID_TRACK_LIMIT);
    total_grows = smaller(larger(total_grows, 1), 20000);
    occupancy_t o = {0, total_grows, across};
    if ((uint32_t)o.rows * (uint32_t)o.columns > 4000000u)
        o.rows = (int32_t)(4000000u / (uint32_t)o.columns);
    o.cells = page_alloc((uint32_t)o.rows * (uint32_t)o.columns);
    if (!o.cells)
        return false;
    /* Items placed in both axes, then those locked to a line of the growing axis, then the rest */
    for (int pass = 0; pass < 3; ++pass)
    {
        int32_t cursor_row = 0, cursor_column = 0;
        for (unsigned i = 0; i < count; ++i)
        {
            grid_item_t *it = &g->items[i];
            bool fixed_grows = it->start[grows] >= 0, fixed_along = it->start[along] >= 0;
            if ((pass == 0) != (fixed_grows && fixed_along) ||
                (pass == 1) != (fixed_grows && !fixed_along) || (pass == 2) != !fixed_grows)
                continue;
            int32_t rows = smaller(it->span[grows], o.rows),
                    columns = smaller(it->span[along], o.columns);
            if (pass == 0)
            {
                cells_take(&o, it->start[grows], it->start[along], rows, columns);
                continue;
            }
            if (pass == 1)
            {
                int32_t row = it->start[grows], column = 0;
                while (column + columns <= o.columns && !cells_free(&o, row, column, rows, columns))
                    ++column;
                it->start[along] = column + columns <= o.columns ? column : 0;
                cells_take(&o, row, it->start[along], rows, columns);
                continue;
            }
            if (dense)
                cursor_row = cursor_column = 0;
            if (fixed_along)
            {
                if (it->start[along] < cursor_column)
                    ++cursor_row;
                cursor_column = it->start[along];
                while (cursor_row + rows < o.rows &&
                       !cells_free(&o, cursor_row, cursor_column, rows, columns))
                    ++cursor_row;
            }
            else
                while (cursor_row + rows <= o.rows)
                {
                    if (cursor_column + columns > o.columns)
                    {
                        cursor_column = 0;
                        ++cursor_row;
                        continue;
                    }
                    if (cells_free(&o, cursor_row, cursor_column, rows, columns))
                        break;
                    ++cursor_column;
                }
            it->start[grows] = smaller(cursor_row, o.rows - 1);
            it->start[along] = cursor_column;
            cells_take(&o, it->start[grows], cursor_column, rows, columns);
            cursor_column += columns;
        }
    }
    /* The tracks: explicit ones from the template, the rest from grid-auto-rows and -columns */
    for (int axis = 0; axis < 2; ++axis)
    {
        int32_t size = explicit[axis];
        for (unsigned i = 0; i < count; ++i)
            size = larger(size, g->items[i].start[axis] + g->items[i].span[axis]);
        size = smaller(larger(size, 0), GRID_TRACK_LIMIT * 2);
        g->size[axis] = size;
        g->tracks[axis] = size ? page_alloc((uint32_t)size * (uint32_t)sizeof(grid_track_t)) : 0;
        if (size && !g->tracks[axis])
            return false;
        int32_t from_template = (int32_t)explicit_count(lists[axis], repeats[axis]);
        for (int32_t i = 0; i < size; ++i)
        {
            grid_track_t *t = &g->tracks[axis][i];
            *t = (grid_track_t){0};
            t->track = i < from_template && lists[axis]->count
                           ? explicit_track(lists[axis], repeats[axis], (unsigned)i)
                       : axis ? s->auto_columns
                              : s->auto_rows;
        }
        for (unsigned i = 0; i < count; ++i)
            for (int32_t k = 0; k < g->items[i].span[axis]; ++k)
                if (g->items[i].start[axis] + k < size)
                    g->tracks[axis][g->items[i].start[axis] + k].used = true;
        if (lists[axis]->fit && lists[axis]->repeat_count)
        {
            int32_t first = lists[axis]->repeat_at,
                    last = first + repeats[axis] * lists[axis]->repeat_count;
            for (int32_t i = first; i < last && i < size; ++i)
                g->tracks[axis][i].collapsed = !g->tracks[axis][i].used;
        }
    }
    return true;
}

static bool content_sized(uint8_t kind)
{
    return kind == TRACK_AUTO || kind == TRACK_MIN_CONTENT || kind == TRACK_MAX_CONTENT ||
           kind == TRACK_FIT;
}

/* Gives the tracks of an axis their sizes in the room, or with room -1 their content sizes.
   Items bring their outer sizes: low is what they need at least, high what they would take. */
static void size_tracks(grid_layout_t *g, int axis, int32_t room, const int32_t *low,
                        const int32_t *high, uint8_t justify)
{
    grid_track_t *tracks = g->tracks[axis];
    int32_t n = g->size[axis], gap = g->gap[axis];
    int32_t used_count = 0;
    for (int32_t i = 0; i < n; ++i)
    {
        grid_track_t *t = &tracks[i];
        int32_t base_room = room >= 0 ? room : 0;
        t->base = t->track.min_kind == TRACK_LENGTH && (room >= 0 || !t->track.min.percent)
                      ? length_of(&t->track.min, base_room)
                      : 0;
        t->limit = t->track.max_kind == TRACK_LENGTH && (room >= 0 || !t->track.max.percent)
                       ? length_of(&t->track.max, base_room)
                   : t->track.max_kind == TRACK_FR ? FAR
                                                   : -1; /* from the content */
        if (t->collapsed)
            t->base = t->limit = 0;
        else
            ++used_count;
    }
    /* Items in one track, then those spanning more, which do not span flexible tracks */
    for (int pass = 0; pass < 2; ++pass)
        for (unsigned i = 0; i < g->count; ++i)
        {
            const grid_item_t *it = &g->items[i];
            int32_t first = it->start[axis], span = it->span[axis];
            if (first >= n || (pass == 0) != (span == 1))
                continue;
            span = smaller(span, n - first);
            if (span == 1)
            {
                grid_track_t *t = &tracks[first];
                if (t->collapsed)
                    continue;
                if (t->track.min_kind == TRACK_AUTO || t->track.min_kind == TRACK_MIN_CONTENT)
                    t->base = larger(t->base, low[i]);
                else if (t->track.min_kind == TRACK_MAX_CONTENT)
                    t->base = larger(t->base, high[i]);
                if (t->track.max_kind == TRACK_AUTO || t->track.max_kind == TRACK_MAX_CONTENT)
                    t->limit = larger(t->limit, high[i]);
                else if (t->track.max_kind == TRACK_MIN_CONTENT)
                    t->limit = larger(t->limit, low[i]);
                else if (t->track.max_kind == TRACK_FIT)
                    t->limit = larger(t->limit,
                                      smaller(high[i], length_of(&t->track.max, larger(room, 0))));
                continue;
            }
            bool flexible = false;
            int32_t bases = gap * (span - 1), limits = gap * (span - 1), growable = 0;
            for (int32_t k = first; k < first + span; ++k)
            {
                flexible = flexible || tracks[k].track.max_kind == TRACK_FR;
                bases += tracks[k].base;
                limits += tracks[k].limit >= 0 && tracks[k].limit < FAR ? tracks[k].limit
                                                                        : tracks[k].base;
                growable += content_sized(tracks[k].track.min_kind) && !tracks[k].collapsed;
            }
            if (flexible)
                continue;
            if (low[i] > bases && growable)
                for (int32_t k = first; k < first + span; ++k)
                    if (content_sized(tracks[k].track.min_kind) && !tracks[k].collapsed)
                        tracks[k].base += (low[i] - bases) / growable;
            if (high[i] > limits && growable)
                for (int32_t k = first; k < first + span; ++k)
                    if (content_sized(tracks[k].track.max_kind) && !tracks[k].collapsed)
                        tracks[k].limit =
                            larger(tracks[k].limit, tracks[k].base) + (high[i] - limits) / growable;
        }
    int32_t sum = 0, fr_total = 0;
    for (int32_t i = 0; i < n; ++i)
    {
        grid_track_t *t = &tracks[i];
        if (t->limit < 0)
            t->limit = t->base;
        if (t->limit < t->base)
            t->limit = t->base;
        sum += t->base;
        if (t->track.max_kind == TRACK_FR && !t->collapsed)
            fr_total += t->track.fr;
    }
    int32_t gaps = gap * larger(used_count - 1, 0);
    /* Growing to the limits */
    int32_t free = room >= 0 ? room - gaps - sum : FAR;
    for (int round = 0; round < 8 && free > 0; ++round)
    {
        int32_t growing = 0;
        for (int32_t i = 0; i < n; ++i)
            growing += tracks[i].track.max_kind != TRACK_FR && tracks[i].limit > tracks[i].base;
        if (!growing)
            break;
        int32_t share = room >= 0 ? larger(free / growing, 1) : FAR;
        for (int32_t i = 0; i < n && free > 0; ++i)
        {
            grid_track_t *t = &tracks[i];
            if (t->track.max_kind == TRACK_FR || t->limit <= t->base)
                continue;
            int32_t add = smaller(smaller(share, t->limit - t->base), free);
            t->base += add;
            if (room >= 0)
                free -= add;
        }
    }
    /* Flexible tracks: a size for 1fr, which tracks whose base is larger do not take */
    if (fr_total)
    {
        int32_t unit = 0;
        if (room >= 0)
        {
            int32_t rest = room - gaps;
            for (int32_t i = 0; i < n; ++i)
                if (tracks[i].track.max_kind != TRACK_FR)
                    rest -= tracks[i].base;
            int32_t factors = fr_total;
            for (int round = 0; round < 8; ++round)
            {
                unit = rest > 0 ? muldiv(rest, 1000, larger(factors, 1000)) : 0;
                bool changed = false;
                for (int32_t i = 0; i < n; ++i)
                {
                    grid_track_t *t = &tracks[i];
                    if (t->track.max_kind != TRACK_FR || t->collapsed || t->limit != FAR)
                        continue;
                    if (muldiv(unit, t->track.fr, 1000) < t->base)
                    {
                        t->limit = t->base; /* keeps its base from now on */
                        rest -= t->base;
                        factors -= t->track.fr;
                        changed = true;
                    }
                }
                if (!changed)
                    break;
            }
        }
        else
            for (int32_t i = 0; i < n; ++i)
                if (tracks[i].track.max_kind == TRACK_FR && tracks[i].track.fr > 0)
                    unit = larger(unit, muldiv(tracks[i].base, 1000, tracks[i].track.fr));
        for (int32_t i = 0; i < n; ++i)
        {
            grid_track_t *t = &tracks[i];
            if (t->track.max_kind == TRACK_FR && !t->collapsed && t->limit == FAR)
                t->base = larger(t->base, muldiv(unit, t->track.fr, 1000));
            if (t->limit == FAR)
                t->limit = t->base;
        }
    }
    /* Automatic tracks stretch into the room left */
    sum = 0;
    for (int32_t i = 0; i < n; ++i)
        sum += tracks[i].base;
    free = room >= 0 ? room - gaps - sum : 0;
    if (free > 0 && !fr_total && (justify == PLACE_NORMAL || justify == PLACE_STRETCH))
    {
        int32_t autos = 0;
        for (int32_t i = 0; i < n; ++i)
            autos += tracks[i].track.max_kind == TRACK_AUTO && !tracks[i].collapsed;
        for (int32_t i = 0; i < n && autos; ++i)
            if (tracks[i].track.max_kind == TRACK_AUTO && !tracks[i].collapsed)
            {
                int32_t add = free / autos;
                tracks[i].base += add;
                free -= add;
                --autos;
            }
    }
    /* Places, with the room left spread as justify-content or align-content says */
    sum = 0;
    for (int32_t i = 0; i < n; ++i)
        sum += tracks[i].base;
    free = room >= 0 ? room - gaps - sum : 0;
    int32_t offset = 0, between = 0, k = larger(used_count, 1);
    if (free > 0)
        switch (justify)
        {
        case PLACE_END:
            offset = free;
            break;
        case PLACE_CENTER:
            offset = free / 2;
            break;
        case PLACE_BETWEEN:
            between = k > 1 ? free / (k - 1) : 0;
            break;
        case PLACE_AROUND:
            between = free / k;
            offset = between / 2;
            break;
        case PLACE_EVENLY:
            between = free / (k + 1);
            offset = between;
            break;
        default:
            break;
        }
    int32_t at = offset;
    bool first_used = true;
    for (int32_t i = 0; i < n; ++i)
    {
        grid_track_t *t = &tracks[i];
        if (!t->collapsed)
        {
            if (!first_used)
                at += gap + between;
            first_used = false;
        }
        t->place = at;
        at += t->base;
    }
}

/* The span of an item's area in an axis: its start and its size. */
static void item_area(const grid_layout_t *g, const grid_item_t *it, int axis, int32_t *start,
                      int32_t *size)
{
    int32_t n = g->size[axis], first = smaller(it->start[axis], n - 1);
    int32_t last = smaller(it->start[axis] + it->span[axis], n) - 1;
    if (n <= 0 || first < 0)
    {
        *start = *size = 0;
        return;
    }
    *start = g->tracks[axis][first].place;
    *size = g->tracks[axis][last].place + g->tracks[axis][last].base - *start;
}

static uint8_t item_justify(const box_t *container, const box_t *item)
{
    uint8_t justify = item->style->justify_self;
    if (justify == PLACE_AUTO)
        justify = container->style->justify_items;
    return justify == PLACE_NORMAL || justify == PLACE_AUTO ? PLACE_STRETCH : justify;
}

/* The width of an item in an area of a width: stretched, its own, or what its content takes. */
static int32_t grid_item_width(box_t *container, box_t *c, int32_t area)
{
    resolve_edges(c, area);
    int32_t room = larger(area - c->margin[LEFT] - c->margin[RIGHT], 0);
    int32_t w = size_of(c, &c->style->width, area, true);
    if (w < 0)
    {
        bool stretch = item_justify(container, c) == PLACE_STRETCH &&
                       c->style->margin[LEFT].kind != LENGTH_AUTO &&
                       c->style->margin[RIGHT].kind != LENGTH_AUTO && c->type != BOX_REPLACED;
        w = stretch ? larger(room - edges_x(c), 0) : fit_width(c, room);
    }
    return clamp_size(c, w, area, true);
}

static void grid_intrinsic(box_t *b, int32_t *min_out, int32_t *max_out)
{
    grid_layout_t g = {0};
    *min_out = *max_out = 0;
    if (!grid_place(b, -1, -1, &g) || !g.size[1])
        return;
    int32_t *low = page_alloc((g.count + 1) * 2 * (uint32_t)sizeof(int32_t));
    if (!low)
        return;
    int32_t *high = low + g.count + 1;
    for (int mode = 0; mode < 2; ++mode)
    {
        for (unsigned i = 0; i < g.count; ++i)
        {
            box_t *c = g.items[i].box;
            int32_t mn, mx;
            intrinsic(c, &mn, &mx);
            int32_t margins = c->margin[LEFT] + c->margin[RIGHT];
            low[i] = mn + margins;
            high[i] = (mode ? mx : mn) + margins;
        }
        size_tracks(&g, 1, -1, low, high, PLACE_START);
        int32_t total = 0;
        for (int32_t i = 0; i < g.size[1]; ++i)
            total = larger(total, g.tracks[1][i].place + g.tracks[1][i].base);
        *(mode ? max_out : min_out) = total;
    }
}

/* Lays out a grid in its content box; returns the content height. */
static int32_t layout_grid(box_t *b, flow_t *f, int32_t specified_height)
{
    const style_t *s = b->style;
    int32_t width = f->width, left = f->left, top = inner_y(b);
    for (box_t *c = b->first; c; c = c->next)
        if (c->flags & BOX_ABSOLUTE)
            add_absolute(c, left, top);
    grid_layout_t g = {0};
    if (!grid_place(b, width, specified_height, &g) || !g.count)
        return specified_height >= 0 ? specified_height : 0;
    int32_t *low = page_alloc((g.count + 1) * 2 * (uint32_t)sizeof(int32_t));
    if (!low)
        return 0;
    int32_t *high = low + g.count + 1;
    /* Columns from the items' widths */
    for (unsigned i = 0; i < g.count; ++i)
    {
        box_t *c = g.items[i].box;
        c->flags |= BOX_ROOT;
        int32_t mn, mx;
        intrinsic(c, &mn, &mx);
        resolve_edges(c, width);
        int32_t margins = c->margin[LEFT] + c->margin[RIGHT];
        int32_t own = size_of(c, &c->style->width, width, true);
        if (own >= 0)
            mn = mx = own + edges_x(c);
        else if (c->style->clip || c->style->scrolls)
            mn = edges_x(c); /* the automatic minimum is 0 for boxes that hide their overflow */
        low[i] = mn + margins;
        high[i] = mx + margins;
    }
    size_tracks(&g, 1, width, low, high, s->justify_content);
    /* Rows from the items' heights at their widths */
    for (unsigned i = 0; i < g.count; ++i)
    {
        grid_item_t *it = &g.items[i];
        box_t *c = it->box;
        int32_t x, w;
        item_area(&g, it, 1, &x, &w);
        int32_t content_w = grid_item_width(b, c, w);
        int32_t outer_w = content_w + edges_x(c) + c->margin[LEFT] + c->margin[RIGHT];
        int32_t free = w - outer_w;
        uint8_t justify = item_justify(b, c);
        int32_t dx = c->style->margin[LEFT].kind == LENGTH_AUTO &&
                             c->style->margin[RIGHT].kind == LENGTH_AUTO
                         ? free / 2
                     : c->style->margin[LEFT].kind == LENGTH_AUTO ? free
                     : justify == PLACE_CENTER                    ? free / 2
                     : justify == PLACE_END                       ? free
                                                                  : 0;
        int32_t cx = left + x + larger(dx, 0) + c->margin[LEFT];
        if (c->type == BOX_REPLACED)
        {
            size_replaced(c, w, -1);
            c->x = cx;
            c->y = top + c->margin[TOP];
        }
        else
            layout_box(c, cx, top + c->margin[TOP], content_w, -1, -1);
        it->outer[0] = c->h + c->margin[TOP] + c->margin[BOTTOM];
        low[i] = high[i] = it->outer[0];
    }
    size_tracks(&g, 0, specified_height, low, high, s->align_content);
    /* Into the rows, aligned in their areas */
    for (unsigned i = 0; i < g.count; ++i)
    {
        grid_item_t *it = &g.items[i];
        box_t *c = it->box;
        const style_t *is = c->style;
        int32_t y, h;
        item_area(&g, it, 0, &y, &h);
        translate(c, 0, y);
        int32_t free = h - it->outer[0];
        uint8_t align = item_align(b, c);
        if (is->margin[TOP].kind == LENGTH_AUTO && is->margin[BOTTOM].kind == LENGTH_AUTO)
            translate(c, 0, free / 2);
        else if (is->margin[TOP].kind == LENGTH_AUTO)
            translate(c, 0, free);
        else if (align == PLACE_STRETCH && is->height.kind == LENGTH_AUTO && free > 0 &&
                 c->type != BOX_REPLACED)
            c->h = clamp_size(c, c->h + free - edges_y(c), -1, false) + edges_y(c);
        else if (align == PLACE_CENTER)
            translate(c, 0, free / 2);
        else if (align == PLACE_END)
            translate(c, 0, free);
    }
    int32_t bottom = 0;
    for (int32_t i = 0; i < g.size[0]; ++i)
        bottom = larger(bottom, g.tracks[0][i].place + g.tracks[0][i].base);
    return specified_height >= 0 ? specified_height : bottom;
}

/* Positioning */

static void shift_inline(box_t *b, int32_t dx, int32_t dy)
{
    box_t *container = b->parent;
    while (container && container->type == BOX_INLINE)
        container = container->parent;
    if (!container)
        return;
    for (line_t *l = container->lines; l; l = l->next)
        for (fragment_t *f = l->first; f; f = f->next)
        {
            const box_t *owner = f->box;
            while (owner && owner != b && owner != container)
                owner = owner->parent;
            if (owner == b)
            {
                f->x += dx;
                f->y += dy;
                f->baseline += dy;
            }
        }
    b->x += dx;
    b->y += dy;
    for (box_t *c = b->first; c; c = c->next)
        if (c->type != BOX_TEXT && c->type != BOX_INLINE)
            translate(c, dx, dy);
}

static void apply_relative(box_t *b, unsigned depth)
{
    if (depth < 600)
        for (box_t *c = b->first; c; c = c->next)
            if (!(c->flags & BOX_ABSOLUTE))
                apply_relative(c, depth + 1);
    const style_t *s = b->style;
    if (b->type == BOX_TEXT || s->position != POSITION_RELATIVE)
        return;
    int32_t base_w = b->parent ? inner_w(b->parent) : view.width;
    /* Percentages of top and bottom are of the containing block's height when it has one of its
       own, as the tiles of a picture cut by a box of a fixed size; otherwise they count as 0 */
    const box_t *block = b->parent;
    while (block && (block->flags & BOX_ANONYMOUS))
        block = block->parent;
    int32_t base_h = !block                                        ? view.height
                     : block->style->height.kind == LENGTH_FIXED ? larger(block->h - edges_y(block), 0)
                                                                 : 0;
    int32_t dx = s->inset[LEFT].kind != LENGTH_AUTO    ? length_of(&s->inset[LEFT], base_w)
                 : s->inset[RIGHT].kind != LENGTH_AUTO ? -length_of(&s->inset[RIGHT], base_w)
                                                       : 0;
    int32_t dy = s->inset[TOP].kind != LENGTH_AUTO      ? length_of(&s->inset[TOP], base_h)
                 : s->inset[BOTTOM].kind != LENGTH_AUTO ? -length_of(&s->inset[BOTTOM], base_h)
                                                        : 0;
    if (b->type == BOX_INLINE)
        shift_inline(b, dx, dy);
    else
        translate(b, dx, dy);
}

static void layout_absolute(box_t *b)
{
    const style_t *s = b->style;
    int32_t cx = 0, cy = 0, cw = view.width, ch = view.height;
    if (s->position == POSITION_ABSOLUTE)
        for (box_t *p = b->parent; p; p = p->parent)
            if (p->style->position != POSITION_STATIC)
            {
                cx = p->x + p->border[LEFT];
                cy = p->y + p->border[TOP];
                cw = p->w - p->border[LEFT] - p->border[RIGHT];
                ch = p->h - p->border[TOP] - p->border[BOTTOM];
                break;
            }
    cw = larger(cw, 0);
    ch = larger(ch, 0);
    resolve_edges(b, cw);
    bool has_left = s->inset[LEFT].kind != LENGTH_AUTO,
         has_right = s->inset[RIGHT].kind != LENGTH_AUTO;
    bool has_top = s->inset[TOP].kind != LENGTH_AUTO,
         has_bottom = s->inset[BOTTOM].kind != LENGTH_AUTO;
    int32_t left = has_left ? length_of(&s->inset[LEFT], cw) : 0;
    int32_t right = has_right ? length_of(&s->inset[RIGHT], cw) : 0;
    int32_t top = has_top ? length_of(&s->inset[TOP], ch) : 0;
    int32_t bottom = has_bottom ? length_of(&s->inset[BOTTOM], ch) : 0;
    int32_t margins_x = b->margin[LEFT] + b->margin[RIGHT];
    int32_t w;
    if (b->type == BOX_REPLACED)
    {
        int32_t h;
        replaced_size(b, cw, ch, &w, &h);
    }
    else
    {
        w = size_of(b, &s->width, cw, true);
        if (w < 0)
        {
            if (has_left && has_right)
                w = cw - left - right - margins_x - edges_x(b);
            else
                w = fit_width(b, cw - left - right);
        }
        w = larger(clamp_size(b, w, cw, true), 0);
    }
    int32_t x;
    if (has_left)
    {
        x = cx + left + b->margin[LEFT];
        if (has_right && s->margin[LEFT].kind == LENGTH_AUTO &&
            s->margin[RIGHT].kind == LENGTH_AUTO)
            x += larger((cw - left - right - w - edges_x(b)) / 2, 0);
    }
    else if (has_right)
        x = cx + cw - right - b->margin[RIGHT] - w - edges_x(b);
    else
        x = b->static_x + b->margin[LEFT];
    int32_t height = size_of(b, &s->height, ch, false);
    if (height < 0 && has_top && has_bottom)
        height = larger(ch - top - bottom - b->margin[TOP] - b->margin[BOTTOM] - edges_y(b), 0);
    layout_box(b, x, 0, w, ch, height);
    int32_t y;
    if (has_top)
        y = cy + top + b->margin[TOP];
    else if (has_bottom)
        y = cy + ch - bottom - b->margin[BOTTOM] - b->h;
    else
        y = b->static_y + b->margin[TOP];
    translate(b, 0, y - b->y);
    for (box_t *c = b->first; c; c = c->next)
        if (!(c->flags & BOX_ABSOLUTE))
            apply_relative(c, 0);
}

/* Page */

/* Whether absolute boxes inside b have their containing block in b or below */
static bool contains_absolute(const box_t *b)
{
    return b->style->position != POSITION_STATIC || b->style->transform_count;
}

static void extent(const box_t *b, int32_t *right, int32_t *bottom, unsigned depth);

/* Inside a box that clips, only absolute boxes whose containing block is outside it count */
static void extent_escaping(const box_t *b, int32_t *right, int32_t *bottom, unsigned depth)
{
    for (const box_t *c = b->first; c && depth < 600; c = c->next)
        if (c->flags & BOX_ABSOLUTE)
            extent(c, right, bottom, depth + 1);
        else if (!contains_absolute(c))
            extent_escaping(c, right, bottom, depth + 1);
}

/* While measuring what a scroller holds: absolute boxes whose containing block is outside it
   are not in it */
static bool skip_escaping;

static void extent(const box_t *b, int32_t *right, int32_t *bottom, unsigned depth)
{
    /* Fixed boxes stay in the window and do not make the page longer. */
    if (b->style->position == POSITION_FIXED && depth)
        return;
    if (skip_escaping && (b->flags & BOX_ABSOLUTE))
        return;
    if (skip_escaping && contains_absolute(b))
    {
        skip_escaping = false;
        extent(b, right, bottom, depth);
        skip_escaping = true;
        return;
    }
    if (b->type != BOX_TEXT && b->type != BOX_INLINE && b->w > 0 && b->h > 0)
    {
        *right = larger(*right, b->x + b->w);
        *bottom = larger(*bottom, b->y + b->h);
    }
    if (depth > 600)
        return;
    if (b->style->clip || b->style->scrolls)
    {
        if (!contains_absolute(b))
            extent_escaping(b, right, bottom, depth);
        return;
    }
    for (const line_t *l = b->lines; l; l = l->next)
    {
        *bottom = larger(*bottom, l->y + l->h);
        for (const fragment_t *f = l->first; f; f = f->next)
            if (f->kind != FRAGMENT_BOX)
                *right = larger(*right, f->x + f->w);
    }
    for (const box_t *c = b->first; c; c = c->next)
        extent(c, right, bottom, depth + 1);
}

static void keep_scrolls(box_t *b, unsigned depth);

void layout_forget(node_t *document)
{
    for (node_t *n = document; n; n = node_walk_next(n, document))
        n->box = 0;
}

box_t *layout_page(node_t *document, const layout_view_t *v, int32_t *page_width,
                   int32_t *page_height)
{
    view = *v;
    if (!view.zoom)
        view.zoom = 100;
    pending_count = pending_base = 0;
    open_count = 0;
    absolute_first = 0;
    absolute_last = &absolute_first;
    marker_wanted = 0;
    *page_width = view.width;
    *page_height = view.height;
    if (!document)
        return 0;
    layout_forget(document);
    node_t *html = document->first;
    while (html && html->type != NODE_ELEMENT)
        html = html->next;
    if (!html || !html->style || html->style->display == DISPLAY_NONE)
        return 0;
    box_t holder = {0};
    holder.style = html->style;
    after_space = true;
    build_node(html, &holder, 0);
    box_t *root = holder.first;
    if (!root)
        return 0;
    root->parent = 0;
    root->next = 0;
    if (root->type == BOX_INLINE || root->type == BOX_REPLACED)
        root->type = BOX_BLOCK;
    root->flags = BOX_ROOT;
    fix(root, 0);
    bfc_t bfc = {0, -FAR};
    flow_t f = {&bfc, 0, view.width, view.height};
    int32_t cursor = 0;
    margin_t m = {0, 0};
    flow_block(root, &f, &cursor, &m);
    resolve_pending(cursor);
    apply_relative(root, 0);
    for (positioned_t *p = absolute_first; p; p = p->next)
        layout_absolute(p->box);
    int32_t right = view.width, bottom = larger(view.height, cursor + margin_sum(&m));
    if (bfc.floats)
        bottom = larger(bottom, float_bottom(&bfc));
    extent(root, &right, &bottom, 0);
    *page_width = right;
    *page_height = bottom;
    keep_scrolls(root, 0);
    return root;
}

/* Questions about the page */

static int32_t view_scroll_x, view_scroll_y;
static bool hit_fixed;      /* inside a fixed box, which takes the point into the window */
static uint64_t found_layer; /* of the node hit found last: where it is painted */

/* Positioned boxes are painted over the flow, higher z-index over lower */
/* Where a box is painted, as a path of stacking contexts: four places of 15 bits, the outer one
   highest, and the depth in the lowest bits. Positioned boxes go above the flow of their context
   by z-index; one with a z-index other than 0 starts a context of its own, so what is inside
   cannot rise above what is above it. Past the deepest place, the higher layer counts. */
#define LAYER_DEPTHS 4u

/* z-index in the 15 bits of a layer, in the same order: as it is up to 8000, beyond that by its
   power of two (pages put overlays at 1000001 and at 2147483647 over each other) */
static int32_t layer_z(int32_t z)
{
    int64_t size = z < 0 ? -(int64_t)z : z;
    if (size <= 8000)
        return z;
    uint32_t bits = 0;
    for (uint64_t rest = (uint64_t)(size - 8000); rest > 1u; rest >>= 1)
        ++bits;
    int32_t squeezed = 8001 + (int32_t)bits * 250;
    return z < 0 ? -squeezed : squeezed;
}

static uint64_t layer_of(const box_t *b, uint64_t outer)
{
    if (b->style->position == POSITION_STATIC || b->type == BOX_INLINE || b->type == BOX_TEXT)
        return outer;
    int32_t z = layer_z(b->style->z_index);
    uint32_t depth = (uint32_t)(outer & 3u);
    uint32_t shift = 4u + 15u * (LAYER_DEPTHS - 1u - depth);
    uint64_t place = (uint64_t)(uint32_t)(0x4000 + z);
    uint64_t old = outer >> shift & 0x7FFFu;
    if (depth + 1u == LAYER_DEPTHS && old > place)
        place = old;
    uint64_t layer = (outer & ~((uint64_t)0x7FFFu << shift)) | place << shift;
    if (z != 0 && depth + 1u < LAYER_DEPTHS)
        layer = (layer & ~(uint64_t)3u) | (depth + 1u);
    return layer;
}

static node_t *hit_inside(box_t *b, int32_t x, int32_t y, unsigned depth, uint64_t layer);
static node_t *hit(box_t *b, int32_t x, int32_t y, unsigned depth, uint64_t layer);

/* Outside a box that clips, absolute boxes inside it whose containing block is outside it can
   still be hit */
static node_t *hit_escaping(box_t *b, int32_t x, int32_t y, unsigned depth, uint64_t layer)
{
    node_t *found = 0;
    uint64_t top = 0;
    for (box_t *c = b->first; c && depth < 600; c = c->next)
    {
        node_t *n = 0;
        if (c->flags & BOX_ABSOLUTE)
            n = hit(c, x, y, depth + 1, layer);
        else if (!contains_absolute(c))
            n = hit_escaping(c, x, y, depth + 1, layer_of(c, layer));
        if (n && found_layer >= top)
            found = n, top = found_layer;
    }
    found_layer = top;
    return found;
}

static node_t *hit(box_t *b, int32_t x, int32_t y, unsigned depth, uint64_t layer)
{
    layer = layer_of(b, layer);
    if (b->style->position != POSITION_FIXED || !(b->flags & BOX_ABSOLUTE) || hit_fixed)
        return hit_inside(b, x, y, depth, layer);
    hit_fixed = true;
    node_t *found = hit_inside(b, x - view_scroll_x, y - view_scroll_y, depth, layer);
    hit_fixed = false;
    return found;
}

static node_t *hit_inside(box_t *b, int32_t x, int32_t y, unsigned depth, uint64_t layer)
{
    /* A transformed box takes the point back to where it was laid out */
    affine_t m, inverse;
    if (b->style->transform_count && transform_of(b, &m) && transform_invert(&m, &inverse))
    {
        int32_t tx, ty;
        transform_point(&inverse, x, y, &tx, &ty);
        x = tx, y = ty;
    }
    bool inside = x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
    if ((b->style->clip || b->style->scrolls) && !inside)
        return contains_absolute(b) ? 0 : hit_escaping(b, x, y, depth, layer);
    if ((b->style->clip || b->style->scrolls) && b->node && b->node->box == b)
    {
        /* What it holds has moved by its scrolling */
        x += b->node->scroll_x;
        y += b->node->scroll_y;
    }
    /* What is painted later wins: a higher layer, or the same one later in the page */
    node_t *found = 0;
    uint64_t top = 0;
    for (line_t *l = b->lines; l; l = l->next)
    {
        bool in_line = y >= l->y && y < l->y + l->h;
        for (fragment_t *f = l->first; f; f = f->next)
        {
            if (f->kind == FRAGMENT_BOX)
            {
                node_t *n = depth < 600 ? hit(f->box, x, y, depth + 1, layer) : 0;
                if (n && found_layer >= top)
                    found = n, top = found_layer;
            }
            else if (x >= f->x && x < f->x + f->w && !f->box->style->no_pointer &&
                     !f->box->style->hidden &&
                     ((y >= f->y && y < f->y + f->h) || (in_line && f->kind == FRAGMENT_TEXT)) &&
                     layer >= top)
                found = f->box->node, top = layer;
        }
    }
    if (!(b->flags & BOX_INLINE_CONTENT) && depth < 600)
        for (box_t *c = b->first; c; c = c->next)
        {
            node_t *n = hit(c, x, y, depth + 1, layer);
            if (n && found_layer >= top)
                found = n, top = found_layer;
        }
    /* Boxes with visibility: hidden are not hit, though visible ones inside them are */
    if (!found && inside && b->node && b->type != BOX_TEXT && b->type != BOX_INLINE &&
        !b->style->no_pointer && !b->style->hidden)
        found = b->node, top = layer;
    found_layer = top;
    return found;
}

node_t *layout_hit(box_t *root, int32_t x, int32_t y)
{
    hit_fixed = false;
    return root ? hit(root, x, y, 0, 0) : 0;
}

/* Scrolling */

void layout_view_scroll(int32_t x, int32_t y)
{
    view_scroll_x = x;
    view_scroll_y = y;
}

static bool scroller(const box_t *b)
{
    return b->node && b->node->box == b && (b->style->clip || b->style->scrolls) &&
           b->type != BOX_INLINE && b->type != BOX_TEXT && b->type != BOX_REPLACED;
}

void layout_scroll_room(const box_t *b, int32_t *most_x, int32_t *most_y)
{
    *most_x = *most_y = 0;
    if (!scroller(b))
        return;
    int32_t right = INT32_MIN, bottom = INT32_MIN;
    for (const line_t *l = b->lines; l; l = l->next)
    {
        bottom = larger(bottom, l->y + l->h);
        for (const fragment_t *f = l->first; f; f = f->next)
            right = larger(right, f->x + f->w);
    }
    skip_escaping = !contains_absolute(b);
    for (const box_t *c = b->first; c; c = c->next)
        extent(c, &right, &bottom, 1);
    skip_escaping = false;
    /* The content and the padding after it, past the padding box */
    int32_t inner_right = b->x + b->w - b->border[RIGHT];
    int32_t inner_bottom = b->y + b->h - b->border[BOTTOM];
    if (right > INT32_MIN)
        *most_x = larger(right + b->padding[RIGHT] - inner_right, 0);
    if (bottom > INT32_MIN)
        *most_y = larger(bottom + b->padding[BOTTOM] - inner_bottom, 0);
}

/* After a layout the content may be shorter: scrolling stays within it */
static void keep_scrolls(box_t *b, unsigned depth)
{
    for (; b; b = b->next)
    {
        node_t *n = b->node;
        if (n && n->box == b && (n->scroll_x || n->scroll_y))
        {
            int32_t most_x, most_y;
            layout_scroll_room(b, &most_x, &most_y);
            n->scroll_x = n->scroll_x < 0 ? 0 : smaller(n->scroll_x, most_x);
            n->scroll_y = n->scroll_y < 0 ? 0 : smaller(n->scroll_y, most_y);
        }
        if (b->first && depth < 600)
            keep_scrolls(b->first, depth + 1);
    }
}

node_t *layout_wheel(node_t *node, int32_t dx, int32_t dy)
{
    /* Scrollers between an absolute box and its containing block do not move it */
    bool escaping = false;
    for (node_t *n = node; n; n = node_flat_parent(n))
    {
        const box_t *b = n->box;
        if (!b)
            continue;
        if (escaping && contains_absolute(b))
            escaping = false;
        bool skip = escaping || !scroller(b) || !b->style->scrolls;
        if ((b->flags & BOX_ABSOLUTE) && b->style->position == POSITION_ABSOLUTE)
            escaping = true;
        if (skip)
            continue;
        int32_t most_x, most_y;
        layout_scroll_room(b, &most_x, &most_y);
        int32_t x = n->scroll_x, y = n->scroll_y;
        if (b->style->scrolls & SCROLLS_X)
            x = larger(smaller(x + dx, most_x), 0);
        if (b->style->scrolls & SCROLLS_Y)
            y = larger(smaller(y + dy, most_y), 0);
        if (x != n->scroll_x || y != n->scroll_y)
        {
            n->scroll_x = x;
            n->scroll_y = y;
            return n;
        }
        if (b->style->position == POSITION_FIXED)
            break;
    }
    return 0;
}

void layout_scrolled_by(const box_t *b, int32_t *dx, int32_t *dy, bool *fixed)
{
    *dx = *dy = 0;
    *fixed = false;
    for (const box_t *p = b; p; p = p->parent)
    {
        if (p->style->position == POSITION_FIXED && (p->flags & BOX_ABSOLUTE))
        {
            *fixed = true;
            return;
        }
        const box_t *q = p->parent;
        if (q && scroller(q))
        {
            *dx -= q->node->scroll_x;
            *dy -= q->node->scroll_y;
        }
    }
}

bool layout_top(const node_t *node, int32_t *y)
{
    for (const node_t *n = node; n;)
    {
        const box_t *b = n->box;
        if (b && b->type != BOX_TEXT && (b->type != BOX_INLINE || (b->flags & BOX_SEEN)))
        {
            *y = b->y;
            return true;
        }
        if (n->first)
            n = n->first;
        else
        {
            while (n && !n->next)
                n = n->parent;
            if (n)
                n = n->next;
        }
    }
    return false;
}
