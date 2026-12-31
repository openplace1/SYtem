#ifndef SYTEM_BROWSER_ENGINE_H
#define SYTEM_BROWSER_ENGINE_H
#include "lib/picture.h"
#include "lib/truetype.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The page engine of the browser: HTML into a tree of nodes, CSS into a style for each element,
   boxes laid out at a width and painted into pixels. It needs only memory and the fonts, so it
   also builds on the host for tests. */

void *memcpy(void *target, const void *source, size_t count);
void *memmove(void *target, const void *source, size_t count);
void *memset(void *target, int value, size_t count);

/* Memory of the page shown: zeroed, freed all at once by page_reset. page_alloc returns 0 when
   the memory runs out; page_full then tells that the page was cut short. The memory has three
   parts: the document, the view made from it (styles and boxes), which page_reset_view
   frees before the next layout, and the rules of the style sheets, which stay over layouts
   until page_reset_sheets. page_view chooses the document or the view for page_alloc,
   page_sheets the rules. */
void *page_alloc(uint32_t size);
char *page_text(const char *text, uint32_t length);
void page_reset(void);
void page_reset_view(void);
void page_view(bool view);
void page_sheets(void);
void page_reset_sheets(void);
/* The rules are kept: they were made since the last page_reset or page_reset_sheets */
bool page_sheets_kept(void);
uint32_t page_bytes(void);
bool page_full(void);

/* Words of the page kept once, so that equal words have the same pointer. */
const char *atom(const char *text, uint32_t length);
const char *atom_lower(const char *text, uint32_t length);
uint8_t atom_tag(const char *atom);

/* Text helpers */
static inline char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}
static inline bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}
uint32_t text_size(const char *text);
bool same_nocase(const char *a, uint32_t length, const char *word);
/* The next character of UTF-8 text; broken bytes give U+FFFD. */
uint32_t utf8_next(const char **text, const char *end);
unsigned utf8_put(char *target, uint32_t character);
/* A decimal number with up to three places, as thousandths. */
bool parse_thousandths(const char **text, const char *end, int32_t *value);

/* Nodes */

enum
{
    NODE_DOCUMENT,
    NODE_ELEMENT,
    NODE_TEXT,
    NODE_COMMENT, /* made by scripts; the parser drops comments */
    NODE_FRAGMENT /* a DocumentFragment of scripts, never inside the document */
};

/* Elements the parser or the layout treats in a special way; the rest are TAG_OTHER. The
   names are sorted, as atom_tag finds them by halving. */
enum
{
    TAG_OTHER,
    TAG_A,
    TAG_ADDRESS,
    TAG_APPLET,
    TAG_AREA,
    TAG_ARTICLE,
    TAG_ASIDE,
    TAG_AUDIO,
    TAG_B,
    TAG_BASE,
    TAG_BLOCKQUOTE,
    TAG_BODY,
    TAG_BR,
    TAG_BUTTON,
    TAG_CANVAS,
    TAG_CAPTION,
    TAG_CENTER,
    TAG_COL,
    TAG_COLGROUP,
    TAG_DD,
    TAG_DETAILS,
    TAG_DIALOG,
    TAG_DIR,
    TAG_DIV,
    TAG_DL,
    TAG_DT,
    TAG_EMBED,
    TAG_FIELDSET,
    TAG_FIGCAPTION,
    TAG_FIGURE,
    TAG_FOOTER,
    TAG_FORM,
    TAG_H1,
    TAG_H2,
    TAG_H3,
    TAG_H4,
    TAG_H5,
    TAG_H6,
    TAG_HEAD,
    TAG_HEADER,
    TAG_HGROUP,
    TAG_HR,
    TAG_HTML,
    TAG_IFRAME,
    TAG_IMG,
    TAG_INPUT,
    TAG_LI,
    TAG_LINK,
    TAG_LISTING,
    TAG_MAIN,
    TAG_MARQUEE,
    TAG_MATH,
    TAG_MENU,
    TAG_META,
    TAG_NAV,
    TAG_NOBR,
    TAG_NOEMBED,
    TAG_NOFRAMES,
    TAG_NOSCRIPT,
    TAG_OBJECT,
    TAG_OL,
    TAG_OPTGROUP,
    TAG_OPTION,
    TAG_P,
    TAG_PARAM,
    TAG_PICTURE,
    TAG_PLAINTEXT,
    TAG_PRE,
    TAG_RP,
    TAG_RT,
    TAG_SCRIPT,
    TAG_SEARCH,
    TAG_SECTION,
    TAG_SELECT,
    TAG_SLOT,
    TAG_SOURCE,
    TAG_STYLE,
    TAG_SUMMARY,
    TAG_SVG,
    TAG_TABLE,
    TAG_TBODY,
    TAG_TD,
    TAG_TEMPLATE,
    TAG_TEXTAREA,
    TAG_TFOOT,
    TAG_TH,
    TAG_THEAD,
    TAG_TITLE,
    TAG_TR,
    TAG_TRACK,
    TAG_UL,
    TAG_VIDEO,
    TAG_WBR,
    TAG_XMP,
    TAG_COUNT
};

typedef struct attribute
{
    const char *name; /* atom, lower case */
    const char *value;
    struct attribute *next;
} attribute_t;

typedef struct style style_t;
typedef struct box box_t;

typedef struct node
{
    uint8_t type;
    uint8_t tag;
    uint8_t foreign; /* inside svg or math */
    bool checked;    /* checkbox, radio and option */
    uint8_t
        dynamic; /* bits of states selectors asked about: hover 1, active 2, focus 4, target 8 */
    uint8_t flags; /* NODE_ bits below */
    uint16_t class_count;
    uint16_t picture;  /* img and input type=image: a number the browser gives, 0 for none */
    uint16_t backdrop; /* the same for the picture of background-image */
    uint16_t maskdrop; /* and for the picture of mask-image */
    uint16_t picture_told; /* the picture whose load or error the page was told of */
    uint16_t scope; /* a shadow root: the sheets its tree has (SCOPE_), given before styling */
    uint32_t length;   /* text */
    uint32_t order;    /* in the document */
    uint32_t index;    /* elements: place among the element children of the parent, from 1 */
    uint32_t siblings; /* elements: how many element children the parent has */
    const char *name;  /* element: atom */
    const char *text;  /* text node */
    const char *id;    /* atom or 0 */
    const char **classes;
    attribute_t *attributes;
    struct node *parent;
    struct node *first;
    struct node *last;
    struct node *next;
    struct node *previous;
    style_t *style;  /* elements; text uses the parent's */
    style_t *before; /* ::before and ::after with content */
    style_t *after;
    box_t *box;  /* the first box made for it */
    char *value; /* text fields: what is typed, value_capacity bytes */
    uint32_t value_capacity;
    uint32_t caret;
    uint32_t handle; /* the number scripts know it by, 0 before they saw it */
    int32_t scroll_x; /* elements that scroll their content: how far, in page pixels */
    int32_t scroll_y;
    /* Shadow DOM: a host has its shadow root here, a shadow root (a NODE_FRAGMENT without a
       parent) its host */
    struct node *shadow;
    /* A child of a host: the slot of the shadow tree that shows it, 0 when none does */
    struct node *slot;
} node_t;

enum
{
    NODE_MANUAL = 1,    /* a shadow root whose slots scripts fill (slotAssignment: "manual") */
    NODE_UNDEFINED = 2, /* an element with a custom element name not yet defined: :defined */
    NODE_SLOTS_DIRTY = 4, /* a host whose children may go to other slots now */
    /* shadow roots: what attachShadow or the template of the parser asked for */
    NODE_CLOSED = 8,
    NODE_DELEGATES_FOCUS = 16,
    NODE_CLONABLE = 32,
    NODE_SERIALIZABLE = 64,
};
/* The sheets of a shadow root's tree: SCOPE_DOCUMENT is the document's, SCOPE_NONE none */
#define SCOPE_DOCUMENT 0u
#define SCOPE_NONE 0xFFFFu

/* Shadow trees. The flat tree is what is shown: a host shows its shadow tree, a slot the
   children of the host assigned to it (or its own children when none are). */
static inline bool node_is_shadow_root(const node_t *n)
{
    return n && n->type == NODE_FRAGMENT && n->shadow;
}
/* The parent, or for a shadow root its host: the shadow-including parent */
static inline node_t *node_host_parent(const node_t *n)
{
    return n->parent ? n->parent : node_is_shadow_root(n) ? n->shadow : 0;
}
/* An element with a custom element name is undefined until scripts define it */
void node_mark_custom(node_t *element);
/* The root of a node's tree: a document, a shadow root, a fragment or a node alone */
node_t *node_tree_root(const node_t *n);
/* The root through hosts of shadow roots: a document when the node is in it */
node_t *node_top(const node_t *n);
/* The host whose shadow tree holds the node, 0 when none does */
node_t *node_tree_host(const node_t *n);
/* The parent in the flat tree; 0 for a child of a host that no slot shows */
node_t *node_flat_parent(const node_t *n);
/* The children in the flat tree: node_flat_first(n), then node_flat_next(child, n) */
node_t *node_flat_first(const node_t *n);
node_t *node_flat_next(const node_t *child, const node_t *flat_parent);
/* Assigns the children of a host to the slots of its shadow tree (named slots, or keeps what
   scripts assigned for a manual root) */
void node_assign_slots(node_t *host);
/* A new shadow root for an element, with NODE_ flags of shadow roots; 0 when memory ran out */
node_t *node_attach_shadow(node_t *host, uint8_t flags);
/* How many shadow roots were made: scripts skip their work when none were */
uint32_t node_shadow_count(void);
/* <template shadowrootmode> under top become the shadow roots of their parents */
void html_declarative_shadows(node_t *top);
/* For the html_serialize calls that follow: shadow roots marked serializable (with
   serializable) and those listed go into the HTML as <template shadowrootmode> */
void html_serialize_shadows(bool serializable, const node_t *const *roots, uint32_t count);
/* After a change that may move children of a host to other slots: in its light children, its
   shadow tree, or a slot or slot attribute. node is the node changed or its parent. */
void node_slots_changed(const node_t *node);
/* The next node after n in shadow-including tree order under top (shadow trees after the
   children of their hosts); 0 at the end */
node_t *node_walk_next(const node_t *n, const node_t *top);
/* The same, past what is inside n */
node_t *node_walk_after(const node_t *n, const node_t *top);
/* The next node after n in the flat tree under top, entering n's flat children when inside */
node_t *node_flat_walk(const node_t *n, const node_t *top, bool inside);

/* The document node; html_parse makes it. */
node_t *html_parse(const char *data, uint32_t size);
/* While scripts run, noscript holds raw text that is not shown, as the HTML standard says. */
void html_set_scripting(bool on);
/* The value of an attribute, given as an atom; 0 when missing. */
const char *node_attribute(const node_t *node, const char *name);
const char *node_attribute_text(const node_t *node, const char *name);
node_t *node_find_tag(node_t *from, uint8_t tag);
node_t *node_find_id(node_t *document, const char *id);
/* The text inside an element, spaces joined, cut to capacity. */
void node_text(const node_t *node, char *target, uint32_t capacity);
/* Named character references from a file of "name code [code]" lines. */
void html_set_entities(const char *text, uint32_t size);
/* For scripts: the nodes of HTML as parsed inside an element like context, as the children of a
   new NODE_FRAGMENT; 0 when memory ran out. */
node_t *html_parse_fragment(const node_t *context, const char *data, uint32_t size);
/* The HTML of a node (outer) or of its children, into out; the length it needs, which may be
   more than capacity. */
uint32_t html_serialize(const node_t *node, bool outer, char *out, uint32_t capacity);
/* After the id or class attribute changed */
void node_set_identity(node_t *node);
/* After the children of an element changed: their places among the elements */
void node_renumber(node_t *parent);

/* Styles */

typedef struct
{
    int32_t px;
    int32_t percent; /* hundredths of a percent */
    int32_t kind;    /* wide, so that styles have no padding and compare byte by byte */
} length_t;

enum
{
    LENGTH_AUTO,
    LENGTH_FIXED, /* px plus percent of the containing size */
    LENGTH_NONE   /* max-width and max-height: none */
};

static inline int32_t length_of(const length_t *length, int32_t base)
{
    int32_t whole = length->percent / 100, part = length->percent % 100;
    return length->px + base * whole / 100 + base * part / 10000;
}

enum
{
    DISPLAY_NONE,
    DISPLAY_INLINE,
    DISPLAY_BLOCK,
    DISPLAY_INLINE_BLOCK,
    DISPLAY_LIST_ITEM,
    DISPLAY_TABLE,
    DISPLAY_INLINE_TABLE,
    DISPLAY_TABLE_ROW_GROUP,
    DISPLAY_TABLE_HEADER_GROUP,
    DISPLAY_TABLE_FOOTER_GROUP,
    DISPLAY_TABLE_ROW,
    DISPLAY_TABLE_CELL,
    DISPLAY_TABLE_CAPTION,
    DISPLAY_TABLE_COLUMN,
    DISPLAY_FLEX,
    DISPLAY_INLINE_FLEX,
    DISPLAY_CONTENTS,
    DISPLAY_GRID,
    DISPLAY_INLINE_GRID
};

enum
{
    POSITION_STATIC,
    POSITION_RELATIVE,
    POSITION_ABSOLUTE,
    POSITION_FIXED
};

enum
{
    FLOAT_NONE,
    FLOAT_LEFT,
    FLOAT_RIGHT
};

enum
{
    CLEAR_NONE,
    CLEAR_LEFT,
    CLEAR_RIGHT,
    CLEAR_BOTH
};

enum
{
    ALIGN_LEFT,
    ALIGN_RIGHT,
    ALIGN_CENTER,
    ALIGN_JUSTIFY
};

enum
{
    SPACE_NORMAL,
    SPACE_NOWRAP,
    SPACE_PRE,
    SPACE_PRE_WRAP,
    SPACE_PRE_LINE
};

enum
{
    VALIGN_BASELINE,
    VALIGN_SUB,
    VALIGN_SUPER,
    VALIGN_TOP,
    VALIGN_MIDDLE,
    VALIGN_BOTTOM,
    VALIGN_TEXT_TOP,
    VALIGN_TEXT_BOTTOM,
    VALIGN_LENGTH
};

enum
{
    LIST_NONE,
    LIST_DISC,
    LIST_CIRCLE,
    LIST_SQUARE,
    LIST_DECIMAL,
    LIST_DECIMAL_ZERO,
    LIST_LOWER_ALPHA,
    LIST_UPPER_ALPHA,
    LIST_LOWER_ROMAN,
    LIST_UPPER_ROMAN,
    LIST_LOWER_GREEK,
    LIST_DISCLOSURE_CLOSED,
    LIST_DISCLOSURE_OPEN
};

enum
{
    BORDER_NONE,
    BORDER_SOLID,
    BORDER_DOTTED,
    BORDER_DASHED,
    BORDER_DOUBLE,
    BORDER_OTHER /* groove, ridge, inset, outset: drawn solid */
};

enum
{
    FAMILY_SERIF,
    FAMILY_SANS,
    FAMILY_MONO,
    FAMILY_UI /* system-ui: Inter, the font of the desktop */
};

enum
{
    FLEX_ROW,
    FLEX_ROW_REVERSE,
    FLEX_COLUMN,
    FLEX_COLUMN_REVERSE
};

/* justify-content and align-*: */
enum
{
    PLACE_NORMAL, /* stretch for align-items, start for justify-content */
    PLACE_START,
    PLACE_END,
    PLACE_CENTER,
    PLACE_STRETCH,
    PLACE_BETWEEN,
    PLACE_AROUND,
    PLACE_EVENLY,
    PLACE_BASELINE,
    PLACE_AUTO /* align-self: as the container says */
};

#define DECORATION_UNDERLINE 1u
#define DECORATION_OVERLINE 2u
#define DECORATION_THROUGH 4u

enum
{
    TRANSFORM_NONE,
    TRANSFORM_UPPER,
    TRANSFORM_LOWER,
    TRANSFORM_CAPITALIZE
};

enum
{
    TOP,
    RIGHT,
    BOTTOM,
    LEFT
};

typedef struct custom custom_t; /* custom properties, --name: value */

/* box-shadow and text-shadow, in px */
typedef struct
{
    int16_t x;
    int16_t y;
    int16_t blur;
    int16_t spread;
    uint32_t color;
    bool inset;
} shadow_t;

#define STOP_LIMIT 12

typedef struct
{
    uint32_t color;
    length_t at; /* LENGTH_AUTO when the stop names no place */
} stop_t;

enum
{
    LAYER_URL,
    LAYER_LINEAR,
    LAYER_RADIAL,
    LAYER_CONIC
};

/* How far a radial gradient reaches */
enum
{
    EXTENT_FARTHEST_CORNER,
    EXTENT_FARTHEST_SIDE,
    EXTENT_CLOSEST_CORNER,
    EXTENT_CLOSEST_SIDE,
    EXTENT_LENGTH
};

enum
{
    OBJECT_FILL,
    OBJECT_CONTAIN,
    OBJECT_COVER,
    OBJECT_NONE,
    OBJECT_SCALE_DOWN
};

/* One layer of background-image: a picture or a gradient. */
typedef struct
{
    uint8_t kind;
    bool repeating;
    bool circle;        /* radial: a circle rather than an ellipse */
    uint8_t extent;     /* radial */
    uint8_t corner;     /* linear to a corner: 1 top right, 2 bottom right, 3 bottom left, 4 top
                           left; the angle then comes from the box */
    int16_t angle;      /* linear and conic: tenths of a degree, 0 up and 900 right */
    length_t center[2]; /* radial and conic */
    length_t size[2];   /* radial with EXTENT_LENGTH */
    uint8_t stop_count;
    stop_t stops[STOP_LIMIT];
    const char *url; /* LAYER_URL */
} layer_t;

enum
{
    BACKGROUND_SIZE_AUTO,
    BACKGROUND_SIZE_COVER,
    BACKGROUND_SIZE_CONTAIN,
    BACKGROUND_SIZE_LENGTH /* background_size; LENGTH_AUTO for a side keeps the ratio */
};

#define REPEAT_X 1u
#define REPEAT_Y 2u

/* Grid tracks: each has a smallest and a largest size. */
enum
{
    TRACK_LENGTH, /* px and percents */
    TRACK_AUTO,
    TRACK_MIN_CONTENT,
    TRACK_MAX_CONTENT,
    TRACK_FR, /* largest size only */
    TRACK_FIT /* fit-content(length): largest size only, the length in max */
};

typedef struct
{
    uint16_t min_kind;
    uint16_t max_kind;
    length_t min;
    length_t max;
    int32_t fr; /* thousandths */
} track_t;

typedef struct
{
    const track_t *tracks;
    uint16_t count;
    uint16_t repeat_at;    /* repeat(auto-fill or auto-fit, ...): its first track */
    uint16_t repeat_count; /* and how many tracks it repeats; 0 without */
    uint16_t fit;          /* auto-fit: repeated tracks without items collapse */
} track_list_t;

/* A grid line of grid-row-start and the like: a number, a span, an area name, or auto. */
typedef struct
{
    int32_t line; /* from 1, negative from the end; 0 for none */
    int32_t span; /* span n; 0 for none */
    const char *name;
} grid_line_t;

/* grid-template-areas: names of the cells, row by row; 0 for a cell left empty. */
typedef struct
{
    uint16_t rows;
    uint16_t columns;
    const char *names[];
} grid_areas_t;

/* How SVG shapes are painted: fill, stroke and the rest, inherited. Elements share their
   parent's until a rule sets one of them. */
enum
{
    PAINT_NONE,
    PAINT_COLOR,
    PAINT_CURRENT, /* currentColor: the color property */
    PAINT_URL      /* a gradient by url(#id); the color is its fallback */
};

enum
{
    CAP_BUTT,
    CAP_ROUND,
    CAP_SQUARE
};

typedef struct
{
    uint32_t fill; /* 0xAARRGGBB */
    uint32_t stroke;
    const char *fill_url; /* the id after # for PAINT_URL */
    const char *stroke_url;
    int32_t stroke_width; /* 1/64 user unit */
    int16_t fill_opacity; /* thousandths */
    int16_t stroke_opacity;
    uint8_t fill_kind; /* PAINT_ */
    uint8_t stroke_kind;
    bool even_odd; /* fill-rule */
    uint8_t linecap;
    bool round_join;
    uint8_t reserved[3];
} svg_paint_t;

#define FLOW_COLUMN 1u
#define FLOW_DENSE 2u

/* transform: its functions, applied from the first; 3D ones are flattened */
enum
{
    XF_TRANSLATE, /* v[0], v[1]: px; percent[0], percent[1]: hundredths of a percent of the box */
    XF_SCALE,     /* v[0], v[1]: 1/10000 */
    XF_ROTATE,    /* v[0]: hundredths of a degree, clockwise */
    XF_SKEW,      /* v[0], v[1]: hundredths of a degree */
    XF_ROTATE_X,  /* v[0]: hundredths of a degree; seen from the front, a vertical scale */
    XF_ROTATE_Y,
    XF_MATRIX /* v[0] to v[3]: 1/65536; v[4], v[5]: px */
};

#define TRANSFORM_LIMIT 8

typedef struct
{
    int32_t kind;
    int32_t v[6];
    int32_t percent[2];
} transform_t;

/* Timing functions of animations and transitions */
enum
{
    EASE_BEZIER,
    EASE_STEPS
};

typedef struct
{
    uint8_t kind;
    uint8_t steps;          /* EASE_STEPS: how many */
    uint8_t jump;           /* EASE_STEPS: 0 jump-end, 1 jump-start, 2 jump-none, 3 jump-both */
    uint8_t reserved;
    int16_t x1, y1, x2, y2; /* EASE_BEZIER: the control points in thousandths */
} easing_t;

/* What animations and transitions change, as bits: the channels before CHANNEL_LAYOUT are only
   painted, the others move boxes. */
enum
{
    CHANNEL_OPACITY,
    CHANNEL_TRANSFORM,
    CHANNEL_ORIGIN,
    CHANNEL_COLOR,
    CHANNEL_BACKGROUND,
    CHANNEL_BORDER_COLOR,
    CHANNEL_OUTLINE_COLOR,
    CHANNEL_POSITION, /* background-position */
    CHANNEL_VISIBILITY,
    CHANNEL_LAYOUT,
    CHANNEL_INSET = CHANNEL_LAYOUT,
    CHANNEL_WIDTH,
    CHANNEL_HEIGHT,
    CHANNEL_MAX_HEIGHT,
    CHANNEL_MARGIN,
    CHANNEL_PADDING,
    CHANNEL_COUNT
};

#define CHANNELS_ALL ((1u << CHANNEL_COUNT) - 1u)
#define CHANNELS_LAYOUT (CHANNELS_ALL & ~((1u << CHANNEL_LAYOUT) - 1u))
#define ANIMATION_LIMIT 8

/* The longhands of animation; each list is as long as its longhand gave, and the list of
   names says how many animations there are, the other lists repeating. */
enum
{
    A_NAME,
    A_DURATION,
    A_EASING,
    A_DELAY,
    A_ITERATIONS,
    A_DIRECTION,
    A_FILL,
    A_STATE,
    A_FIELDS
};

#define DIRECTION_REVERSE 1u
#define DIRECTION_ALTERNATE 2u
#define FILL_BACKWARDS 1u
#define FILL_FORWARDS 2u

typedef struct
{
    const char *name;   /* 0 for none */
    int32_t duration;   /* ms */
    int32_t delay;      /* ms, negative to start inside */
    int32_t iterations; /* thousandths; -1 for infinite */
    easing_t easing;
    uint8_t direction; /* DIRECTION_ bits */
    uint8_t fill;      /* FILL_ bits */
    bool paused;
    uint8_t reserved;
} animation_t;

typedef struct
{
    uint8_t counts[A_FIELDS];
    animation_t items[ANIMATION_LIMIT];
} animations_t;

enum
{
    T_PROPERTY,
    T_DURATION,
    T_EASING,
    T_DELAY,
    T_FIELDS
};

typedef struct
{
    uint8_t counts[T_FIELDS];
    uint32_t channels[ANIMATION_LIMIT]; /* CHANNEL_ bits of the property; 0 for none */
    int32_t duration[ANIMATION_LIMIT];  /* ms */
    int32_t delay[ANIMATION_LIMIT];
    easing_t easing[ANIMATION_LIMIT];
} transitions_t;

struct style
{
    /* Inherited */
    uint32_t color;      /* 0xAARRGGBB */
    int32_t font_size;   /* 1/64 px */
    int32_t line_height; /* number: thousandths of the font size; px */
    int32_t text_indent_px;
    int32_t text_indent_percent;
    int32_t letter_spacing; /* 1/64 px */
    int16_t border_spacing[2];
    uint16_t font_weight;
    uint8_t font_family;
    uint8_t web_family; /* a family of @font-face rules, from 1; 0 for none */
    bool italic;
    uint8_t line_height_kind; /* 0 normal, 1 number, 2 px */
    uint8_t text_align;
    uint8_t white_space;
    uint8_t text_transform;
    uint8_t list_style;
    bool list_inside;
    bool hidden;   /* visibility: hidden or collapse */
    bool collapse; /* border-collapse */
    bool caption_bottom;
    bool break_words; /* overflow-wrap: anywhere or break-word */
    bool small_caps;
    bool flow_root; /* display: flow-root */
    bool no_pointer; /* pointer-events: none */
    uint8_t reserved_inherited[3];
    const custom_t *custom;
    const svg_paint_t *svg;
    /* Not inherited */
    uint8_t display;
    uint8_t position;
    uint8_t float_side;
    uint8_t clear;
    uint8_t vertical_align;
    uint8_t decoration;
    uint8_t flex_direction;
    bool flex_wrap;
    bool border_box;
    bool clip;        /* overflow hidden or clip */
    uint8_t scrolls;  /* overflow auto or scroll: SCROLLS_X and SCROLLS_Y */
    bool fixed_table; /* table-layout: fixed */
    uint8_t justify_content;
    uint8_t align_items;
    uint8_t align_self;
    uint8_t align_content;
    uint8_t border_style[4];
    int16_t border_width[4];
    int16_t order;
    int32_t vertical_shift; /* VALIGN_LENGTH: px up */
    uint32_t border_color[4];
    uint32_t background; /* 0xAARRGGBB; alpha 0 is none */
    uint32_t decoration_color;
    int32_t flex_grow; /* thousandths */
    int32_t flex_shrink;
    int32_t opacity; /* thousandths */
    /* backdrop-filter: blur in px, saturate() and brightness() in thousandths plus one (0: none) */
    uint16_t backdrop_blur;
    uint16_t backdrop_saturate;
    uint16_t backdrop_brightness;
    int32_t z_index; /* of positioned boxes; auto is 0 */
    length_t width, height, min_width, min_height, max_width, max_height;
    length_t margin[4];
    length_t padding[4];
    length_t inset[4];
    length_t flex_basis;
    length_t gap[2];              /* row, column */
    const char *content;          /* ::before and ::after: the text; 0 for none */
    const char *background_image; /* the url of the picture layer, if any */
    const char *background_base;  /* the address of the sheet it came from; 0 for the page */
    const layer_t *layers;        /* background-image, the top one first */
    const layer_t *masks;         /* mask-image, the top one first */
    const char *mask_image;       /* the url of its first picture layer, if any */
    const char *mask_base;        /* the address of the sheet it came from; 0 for the page */
    length_t mask_size[2];
    length_t mask_position[2];
    uint8_t mask_size_kind;       /* BACKGROUND_SIZE_ */
    uint8_t mask_repeat;          /* REPEAT_X and REPEAT_Y */
    uint8_t layer_count;
    uint8_t mask_count;
    uint8_t background_size_kind;
    uint8_t background_repeat; /* REPEAT_X and REPEAT_Y */
    bool ellipsis;             /* text-overflow: ellipsis */
    uint8_t object_fit;        /* OBJECT_ */
    bool ratio_auto;           /* aspect-ratio: auto with a ratio: pictures keep their own */
    length_t object_position[2];
    int32_t ratio[2]; /* aspect-ratio: width and height in thousandths; 0 for auto */
    length_t background_size[2];
    length_t background_position[2];
    length_t radius[4];      /* border radii from the top left corner clockwise: horizontal */
    length_t radius_y[4];    /* and vertical */
    const shadow_t *shadows; /* box-shadow, the top one first */
    uint8_t shadow_count;
    uint8_t outline_style;
    int16_t outline_width;
    int16_t outline_offset;
    uint32_t outline_color;
    const shadow_t *text_shadow; /* inherited; the first shadow only */
    track_list_t grid_columns;   /* grid-template-columns */
    track_list_t grid_rows;
    track_t auto_columns; /* grid-auto-columns */
    track_t auto_rows;
    const grid_areas_t *areas;
    grid_line_t grid_place[4]; /* row start, column start, row end, column end */
    uint8_t grid_flow;         /* FLOW_COLUMN and FLOW_DENSE */
    uint8_t justify_items;
    uint8_t justify_self;
    uint8_t transform_count;
    const transform_t *transform;
    length_t transform_origin[2];
    const animations_t *animations; /* 0 for none */
    const transitions_t *transitions;
};

/* Sheets: UA for the browser's own, AUTHOR for the page's. */
enum
{
    ORIGIN_UA,
    ORIGIN_AUTHOR
};

typedef struct
{
    int32_t width; /* of the viewport in CSS pixels */
    int32_t height;
    int32_t zoom;   /* percent */
    uint8_t family; /* when the page names none */
    bool author_styles;
    bool scripting; /* scripts run: @media (scripting: enabled), noscript hidden */
    bool reduced_motion; /* animations of the system are off: prefers-reduced-motion: reduce */
} css_media_t;

/* Named colors from a file of "name RRGGBB" lines, and font names from "family name" lines,
   where family is serif, sans or mono. */
void css_set_colors(const char *text, uint32_t size);
void css_set_font_names(const char *text, uint32_t size);
void css_begin(const css_media_t *media);
/* Adds a sheet; @import rules call fetch with their address, which may add the sheet later.
   base is the address of the sheet, which url() values are relative to; 0 for the page. */
void css_add_sheet(const char *text, uint32_t size, uint8_t origin, const char *base);
/* The same for the tree of shadow roots whose scope is scope */
void css_add_scoped_sheet(const char *text, uint32_t size, uint8_t origin, const char *base,
                          uint16_t scope);
/* For a layout with the rules made before (css_begin and css_add_sheet in memory that stayed):
   what styling found out about the last document is forgotten. */
void css_again(void);
/* Gives every element its style, with the style attributes. */
void css_style_document(node_t *document);
/* Styles the elements under top, which is not in the page, with the default sheet only (and their
   own style attributes): the trees of SVG files of img elements. */
void css_style_alone(node_t *top);
/* overflow: hidden of the root or the body went to the window: the user cannot scroll the page */
bool css_window_locked(void);
/* The style for a new anonymous box under a parent: inherited values only. */
style_t *css_anonymous(const style_t *parent, uint8_t display);
bool css_parse_color(const char *text, uint32_t length, uint32_t *color);
/* The element under the pointer, the one pressed, the one with the focus and the target of the
   address, for :hover, :active, :focus and :target; css_style_document uses them. */
void css_set_state(const node_t *hover, const node_t *active, const node_t *focus,
                   const node_t *target);
/* New styles for an element and what is inside it after a change of its attributes: RESTYLE_ */
int css_restyle_node(node_t *top);
enum
{
    RESTYLE_NONE,  /* no style changed */
    RESTYLE_PAINT, /* styles changed in place in ways the boxes keep: paint them again */
    RESTYLE_LAYOUT /* the page must be laid out again */
};
/* css_set_state with new styles for the elements whose state changed, and what they need. */
int css_restyle_state(const node_t *hover, const node_t *active, const node_t *focus,
                      const node_t *target);
/* Whether a media query list matches the media of the last layout */
bool css_media_matches(const char *text, uint32_t length);
/* A selector list for scripts, made in page memory; 0 when it is not valid */
const void *css_selector(const char *text, uint32_t length);
bool css_selector_match(const void *selector, const node_t *element);
/* @import addresses seen by css_add_sheet: index from 0, 0 at the end. */
const char *css_import(unsigned index);

/* @keyframes: the frames of a name, by offset, until the next css_begin */
typedef struct
{
    int32_t offset;    /* thousandths of the way */
    uint32_t channels; /* CHANNEL_ bits its declarations set */
    easing_t easing;
    bool eased; /* it has its own animation-timing-function */
    uint8_t reserved[3];
    const void *block; /* its declarations */
} keyframe_t;

typedef struct keyframes
{
    const char *name;
    struct keyframes *next;
    uint32_t count;
    keyframe_t frames[];
} keyframes_t;

const keyframes_t *css_keyframes(const char *name);

/* The @font-face rules of the page's sheets: a face of a family (a number from 1, as in
   style_t.web_family), with the address of a file the browser can read, as written in the
   sheet of base. */
typedef struct
{
    uint8_t family;
    bool italic;
    bool latin; /* its unicode-range has the Latin letters, or it has none */
    uint16_t weight_low, weight_high;
    const char *url;
    const char *base;
} css_font_face_t;

const css_font_face_t *css_font_faces(unsigned *count);
/* Changes when the sheets are read again, with new faces */
uint32_t css_font_generation(void);
/* The declarations of a frame over the style of an element, which is changed */
void css_keyframe_style(const keyframe_t *frame, const node_t *element, const style_t *parent,
                        style_t *style);
/* After an element got a new style by css_restyle_state; animations take it from there */
extern void (*css_restyled)(node_t *element);

/* Boxes */

enum
{
    BOX_BLOCK, /* a block container: block children or lines of inline content */
    BOX_INLINE,
    BOX_TEXT,
    BOX_BREAK,
    BOX_REPLACED, /* img, input and other things drawn whole */
    BOX_TABLE,
    BOX_ROW_GROUP,
    BOX_ROW,
    BOX_CELL,
    BOX_CAPTION,
    BOX_FLEX,
    BOX_GRID
};

#define BOX_INLINE_LEVEL 0x01u /* in a line: inline-block, inline-table, inline replaced */
#define BOX_FLOAT 0x02u
#define BOX_ABSOLUTE 0x04u
#define BOX_ANONYMOUS 0x08u
#define BOX_INLINE_CONTENT 0x10u /* block container whose children are inline-level */
#define BOX_ROOT 0x20u           /* starts a block formatting context */
#define BOX_LIST_ITEM 0x40u

typedef struct fragment
{
    struct fragment *next;
    box_t *box;
    int32_t x;
    int32_t y; /* top */
    int32_t w;
    int32_t h;
    int32_t baseline;
    uint32_t offset; /* text: the part of the box text */
    uint32_t length;
    uint8_t kind;
} fragment_t;

enum
{
    FRAGMENT_TEXT,
    FRAGMENT_BOX, /* an atomic inline box, laid out in place */
    FRAGMENT_SPAN /* background and borders of an inline box on this line */
};

typedef struct line
{
    struct line *next;
    fragment_t *first;
    int32_t y;
    int32_t h;
    int32_t baseline;
} line_t;

enum
{
    SCROLLS_X = 1,
    SCROLLS_Y = 2
};

struct box
{
    uint8_t type;
    uint8_t flags;
    uint8_t marker;     /* LIST_* of a list item */
    bool marker_inside; /* a disclosure triangle drawn in the room of spaces at the start */
    uint8_t table_columns_known;
    uint16_t colspan;
    uint16_t rowspan;
    const style_t *style;
    node_t *node;
    box_t *parent;
    box_t *first;
    box_t *last;
    box_t *next;
    int32_t x; /* border box in page pixels */
    int32_t y;
    int32_t w;
    int32_t h;
    int16_t margin[4];
    int16_t border[4];
    int16_t padding[4];
    line_t *lines;
    const char *text; /* text boxes, after white space is handled */
    uint32_t length;
    int32_t marker_value;
    int32_t marker_y;    /* baseline of the marker */
    int32_t min_content; /* cached, -1 when not known */
    int32_t max_content;
    int32_t static_x; /* absolute boxes: where they would be */
    int32_t static_y;
    int32_t baseline; /* atomic inline boxes: from the top of the margin box */
    void *data;       /* inline content: its items; tables: their grid */
    uint32_t data_count;
};

typedef struct
{
    int32_t width;  /* page pixels */
    int32_t height; /* of the viewport */
    int32_t zoom;   /* percent, for the natural sizes of pictures */
} layout_view_t;

/* The size of a picture shown by an element, such as a loaded img; set by the browser. */
typedef bool (*image_size_t)(const node_t *node, int32_t *width, int32_t *height);
extern image_size_t layout_image_size;

/* Builds the boxes of a styled document and lays them out; the page size comes back. */
/* Clears the boxes of the nodes, before the memory of the last layout is freed or reused */
void layout_forget(node_t *document);
box_t *layout_page(node_t *document, const layout_view_t *view, int32_t *page_width,
                   int32_t *page_height);
/* The node under a point of the page, text nodes included; 0 when none. */
node_t *layout_hit(box_t *root, int32_t x, int32_t y);
/* How far the page is scrolled: fixed boxes stay there for layout_hit */
void layout_view_scroll(int32_t x, int32_t y);
/* Boxes that hide their overflow scroll their content by the scroll_x and scroll_y of their
   node: how far they can, 0 and 0 for boxes that cannot. */
void layout_scroll_room(const box_t *b, int32_t *most_x, int32_t *most_y);
/* Scrolls the first box from the box of node up that can still go that way, as the wheel
   does (only boxes with overflow auto or scroll); the element scrolled, or 0 when none could. */
node_t *layout_wheel(node_t *node, int32_t dx, int32_t dy);
/* Where the boxes around b have moved it to by scrolling: the amount to add to its place, and
   whether it is fixed in the window. */
void layout_scrolled_by(const box_t *b, int32_t *dx, int32_t *dy, bool *fixed);
/* The top of the first box of a node, for #fragment links. */
bool layout_top(const node_t *node, int32_t *y);
/* The marker of a list item, such as a bullet or "3."; text holds 32 bytes. */
uint32_t layout_marker(const box_t *box, char *text);

/* Fonts */

/* Reads a font file; returns its bytes in memory that stays, or 0. */
typedef uint8_t *(*font_reader_t)(const char *name, uint32_t *size);
void fonts_begin(font_reader_t reader);
/* Makes the address of a web font file from the sheet's address and the reference in it */
typedef bool (*font_resolver_t)(const char *base, const char *reference, char *out, uint32_t capacity);
void fonts_set_resolver(font_resolver_t resolver);
/* The address of the next web font file text wants, or 0; it is then being loaded */
const char *fonts_wanted(void);
bool fonts_waiting(void);
/* Its file came (data and size) or failed (0); true when text may now look different */
bool fonts_take(const char *url, const uint8_t *data, uint32_t size);
tt_font_t *font_of(const style_t *style);
/* The glyph of a character from a font, or else from the sans face; used tells which. */
uint32_t font_glyph(tt_font_t *font, uint32_t character, tt_font_t **used);
/* Characters that take no room and are not drawn, such as U+200B and the soft hyphen. */
bool font_invisible(uint32_t character);
int32_t font_advance(tt_font_t *font, int32_t size, uint32_t character);
/* The character at *text, moving *text past it; when an emoji (one character or a sequence)
   starts there, *emoji is not 0 and *text moves past all of it. */
uint32_t font_next(const char **text, const char *end, uint32_t *emoji);
/* In 1/64 px for a font size in 1/64 px */
int32_t emoji_advance(uint32_t emoji, int32_t size);
typedef struct
{
    int32_t left, top; /* from the pen on the baseline, in px */
    int32_t width, height;
    uint32_t *pixels; /* 0xAARRGGBB */
} emoji_picture_t;
/* The picture of an emoji at a font size; kept until other emoji have taken its place. */
const emoji_picture_t *emoji_render(uint32_t emoji, int32_t size);
/* Width of text in 1/64 px, with the letter spacing of the style. */
int32_t text_advance(const style_t *style, const char *text, uint32_t length);
/* In 1/64 px, both positive. */
void font_metrics(const style_t *style, int32_t *ascent, int32_t *descent);
/* The height of a line of this style in px. */
int32_t line_height_of(const style_t *style);

/* Transforms: x' = a x + c y + e, y' = b x + d y + f on page pixels; a to d in 1/65536, e and f
   in 1/64 px */
typedef struct
{
    int32_t a, b, c, d, e, f;
} affine_t;

/* The transform of a box, about its transform-origin; false for none. */
bool transform_of(const box_t *box, affine_t *m);
bool transform_invert(const affine_t *m, affine_t *inverse);
/* A point of the page through a transform, rounded to whole pixels */
void transform_point(const affine_t *m, int32_t x, int32_t y, int32_t *out_x, int32_t *out_y);
/* The bounds of a rectangle through a transform */
void transform_area(const affine_t *m, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                    int32_t out[4]);

/* Animations and transitions (anim.c). Elements keep their style as the cascade made it; what
   their animations and transitions give at a time is written over it in place. */

extern uint32_t (*anim_clock)(void); /* ms; set by the browser */
void anim_reset(void);
/* After css_style_document: what runs gets its values for now */
void anim_styled(node_t *document);
/* The values for now: RESTYLE_NONE, RESTYLE_PAINT with the rows of the page from top to bottom
   to paint again, or RESTYLE_LAYOUT */
int anim_step(int32_t *top, int32_t *bottom);
/* Whether something runs or waits for its delay */
bool anim_active(void);
/* An event for the page: animationstart, animationiteration, animationend or transitionend;
   name is the animation or property. False when none waits. */
bool anim_event(node_t **target, const char **type, char *name, uint32_t capacity,
                uint32_t *elapsed_ms);

/* Painting */

typedef struct
{
    uint32_t *pixels;
    int32_t stride;
    int32_t width; /* the part drawn */
    int32_t height;
    int32_t scroll_x; /* page point at the top left pixel */
    int32_t scroll_y;
    const node_t *focus; /* a text field with the caret */
    bool caret;
    uint32_t page_color;
    int32_t view_x; /* how far the page is scrolled: where fixed boxes go */
    int32_t view_y;
} canvas_t;

/* The picture an element shows, such as a loaded img, for drawing it at a size: the picture
   itself, or a copy scaled to that size, which is drawn as it is; with width and height 0 the
   picture as it came. 0 while there is none. Set by the browser. */
typedef const picture_t *(*picture_of_t)(const node_t *node, int32_t width, int32_t height);
extern picture_of_t paint_picture;
/* The same for background-image. */
extern picture_of_t paint_background;
extern picture_of_t paint_mask;
/* The pixels of the page an iframe shows, drawn as they are; 0 while there are none. */
extern const picture_t *(*paint_frame)(const node_t *iframe);
/* The picture a video shows now, and the share of its time played in 1/1000 for its controls;
   0 while there is none. */
extern const picture_t *(*paint_video)(const node_t *video);
/* paint_video_draw, when set, draws a video's picture over x, y, w, h of the page (only within
   clip: x0, y0, x1, y1): with the GPU or with paint_video_picture, the processor's way, which
   only paint_video_draw may call (G7, README: Grafika na GPU) */
extern void (*paint_video_draw)(const canvas_t *canvas, const picture_t *picture, const int32_t clip[4], int32_t x,
                                int32_t y, int32_t w, int32_t h);
void paint_video_picture(const picture_t *picture, const int32_t clip[4], int32_t x, int32_t y, int32_t w,
                         int32_t h);
extern int32_t (*paint_video_progress)(const node_t *video, bool *playing);

void paint_page(box_t *root, const canvas_t *canvas);

/* SVG: inline svg elements drawn into pictures */

/* The size an svg element has without CSS: its width and height, else its viewBox. */
void svg_natural_size(const node_t *svg, int32_t *width, int32_t *height);
/* The picture of an svg element at a size in px, kept until svg_forget; 0 when empty. */
const picture_t *svg_picture(const node_t *svg, int32_t width, int32_t height);
/* Drops the pictures; styles changed. */
void svg_forget(void);
/* An SVG file, as img elements show it, drawn at its own size into a new picture (lib/picture.h);
   0 or a PICTURE_* error, PICTURE_UNKNOWN when it is no SVG. It takes page memory for its tree. */
int32_t svg_decode(const uint8_t *data, uint32_t size, uint32_t pixel_limit, picture_t *picture);
/* Draws text with the fonts of the style; returns the pen after it in 1/64 px. */
int32_t paint_text(const canvas_t *canvas, const style_t *style, int32_t x64, int32_t baseline,
                   const char *text, uint32_t length, uint32_t color);

#endif
