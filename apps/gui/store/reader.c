#include "lib/heap.h"
#include "lib/region.h"
#include "ui.h"

/* READER.BIN, a program of SYStore (/Store/READER): reads Markdown files (.md), such as the
   chapters of SYtem's documentation. Headings, paragraphs, lists (nested, numbered), quotes,
   code blocks, tables with wrapped cells, rules, **bold**, `code` and links. A link to another
   .md file opens it here (Backspace goes back), #anchors scroll to their heading, web links
   open in the Browser and other files as the desktop opens them. Once installed, .md files
   open in Reader (gui_open_path).

   The text is laid out again whenever the width changes: the file is parsed line by line into
   blocks, the words of each block are placed on lines (runs: a piece of text in one font and
   color at a place), and painting draws the runs and boxes that meet the visible part. */

#define TEXT_LIMIT (512u * 1024u) /* the largest file */
#define RUN_LIMIT 65536u
#define BOX_LIMIT 8192u
#define HEADING_LIMIT 1024u
#define HISTORY_LIMIT 16
#define PAD 22
#define LINE_H 20
#define CODE_H 17
#define CELL_LIMIT 16
#define ROW_LIMIT 512

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Reader",
    .keys = "abcd",
    .colors = {0x0E7C66u, 0xFFFFFFu, 0x9AD9C8u, 0x2B3138u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "      aaaaaaaaaaaaaaaaaaaa      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abddddddddddbbbbbbba      ",
        "      abddddddddddbbbbbbba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abccccccccccccccccba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abccccccccccccccbbba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abccccccccccccccccba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abcccccccccccbbbbbba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abccccccccccccccccba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abccccccccccccbbbbba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      abbbbbbbbbbbbbbbbbba      ",
        "      aaaaaaaaaaaaaaaaaaaa      ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    INK_TEXT,
    INK_MUTED,
    INK_ACCENT,
    INK_LINK
};

enum
{
    RUN_UNDERLINE = 1,
    RUN_CODE = 2 /* a soft box behind it */
};

typedef struct
{
    int32_t x, y;
    uint32_t at; /* in shown[] */
    uint32_t link; /* in shown[], 0 when the run is no link */
    uint16_t length, link_length;
    uint8_t font, color, flags;
} run_t;

enum
{
    BOX_CODE,   /* a code block */
    BOX_QUOTE,  /* the bar of a quote */
    BOX_RULE,   /* a thin line */
    BOX_HEAD,   /* the header row of a table */
    BOX_BULLET, /* a dot of a list */
    BOX_CIRCLE  /* the dot of a nested list */
};

typedef struct
{
    int32_t x, y, w, h;
    uint8_t kind;
} box_t;

typedef struct
{
    int32_t y;
    uint32_t at; /* the heading's text in shown[] */
    uint16_t length;
    uint8_t level;
} heading_t;

static ui_widget_t widgets[16];
static ui_widget_t *view, *bar, *status;
static scroll_t scroll;
static char status_text[PATH_CAPACITY + 64];
static char path[PATH_CAPACITY];
static char *source, *paragraph, *shown;
static uint32_t source_size, shown_size, shown_capacity;
static run_t *runs;
static box_t *boxes;
static heading_t *headings;
static uint32_t run_count, box_count, heading_count;
static bool cut; /* the document did not fit the lists */
static bool opened;
static int laid_width = -1, content_height;
static int hover = -1; /* the run of a link under the pointer */

typedef struct
{
    char path[PATH_CAPACITY];
    int top;
} visit_t;
static visit_t history[HISTORY_LIMIT];
static int history_count;

/* ------------------------------------------------------------------ the pieces of a page */

static uint32_t keep_text(const char *text, uint32_t length)
{
    if (shown_size + length + 1 > shown_capacity)
    {
        cut = true;
        return 0;
    }
    uint32_t at = shown_size;
    for (uint32_t i = 0; i < length; ++i)
        shown[at + i] = text[i];
    shown[at + length] = '\0';
    shown_size += length + 1;
    return at;
}

static run_t *add_run(int x, int y, uint32_t at, uint32_t length, int font, int color)
{
    if (run_count >= RUN_LIMIT)
    {
        cut = true;
        return 0;
    }
    run_t *run = &runs[run_count++];
    *run = (run_t){.x = x, .y = y, .at = at, .length = (uint16_t)length, .font = (uint8_t)font,
                   .color = (uint8_t)color};
    return run;
}

static void add_box(int x, int y, int w, int h, int kind)
{
    if (box_count >= BOX_LIMIT)
    {
        cut = true;
        return;
    }
    boxes[box_count++] = (box_t){x, y, w, h, (uint8_t)kind};
}

static int width_in(int font, const char *text, uint32_t length)
{
    int old = gfx_font(font);
    int width = text_width_count(text, length);
    gfx_font(old);
    return width;
}

/* ------------------------------------------------------------------ words on lines */

typedef struct
{
    int left, width; /* the column of the lines */
    int x, y;        /* where the next word goes; y is the top of the line */
    int widest;      /* measuring: the right end of the longest line */
    int font, color; /* of plain words */
    bool measure;    /* only find the width, place nothing */
    bool used;       /* something is on the line */
    const char *link_source; /* the target of the last link, kept at link_at */
    uint32_t link_length, link_at;
} flow_t;

/* A word (no spaces) in one font and color; space says whether a space comes before it */
static void flow_word(flow_t *f, const char *text, uint32_t length, int font, int color, uint8_t flags,
                      const char *link, uint32_t link_length, bool space)
{
    if (!length)
        return;
    int gap = space && f->used ? width_in(GFX_FONT_SANS, " ", 1) : 0;
    int width = width_in(font, text, length) + (flags & RUN_CODE ? 6 : 0);
    if (!f->measure && f->used && f->x + gap + width > f->left + f->width)
    {
        f->x = f->left;
        f->y += LINE_H;
        f->used = false;
        gap = 0;
    }
    f->x += gap;
    /* a word wider than the column goes in pieces */
    while (!f->measure && width > f->left + f->width - f->x && length > 1)
    {
        int old = gfx_font(font);
        unsigned part = text_bytes_of_width(text, length, f->left + f->width - f->x);
        gfx_font(old);
        if (!part)
            part = text_next(text, 0);
        if (part >= length)
            break;
        flow_word(f, text, part, font, color, flags, link, link_length, false);
        text += part;
        length -= part;
        f->x = f->left;
        f->y += LINE_H;
        f->used = false;
        width = width_in(font, text, length) + (flags & RUN_CODE ? 6 : 0);
    }
    if (!f->measure)
    {
        run_t *run = add_run(f->x + (flags & RUN_CODE ? 3 : 0), f->y, keep_text(text, length), length, font, color);
        if (run)
        {
            run->flags = flags;
            if (link && link_length)
            {
                /* the words of one link share its target, so that they light and join as one */
                if (link != f->link_source || link_length != f->link_length)
                {
                    f->link_source = link;
                    f->link_length = link_length;
                    f->link_at = keep_text(link, link_length);
                }
                run->link = f->link_at;
                run->link_length = (uint16_t)link_length;
            }
        }
    }
    f->x += width;
    f->used = true;
    if (f->x > f->widest)
        f->widest = f->x;
}

static bool space_at(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool punctuation(char c)
{
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

/* Inline Markdown of length bytes: `code`, **bold**, __bold__, *emphasis* (the marks go),
   [text](target), ![alt](picture) as its alt text, <http://...> and \ before punctuation */
static void flow_inline(flow_t *f, const char *text, uint32_t length)
{
    bool bold = false, space = false;
    char word[256];
    uint32_t word_length = 0;
    bool word_space = false;
#define FLUSH()                                                                                    \
    do                                                                                             \
    {                                                                                              \
        flow_word(f, word, word_length, bold ? GFX_FONT_BOLD : f->font, f->color, 0, 0, 0, word_space); \
        word_length = 0;                                                                           \
    } while (0)
    for (uint32_t i = 0; i < length;)
    {
        char c = text[i];
        if (space_at(c))
        {
            if (word_length)
                FLUSH();
            space = true;
            ++i;
            continue;
        }
        if (!word_length)
            word_space = space;
        if (c == '\\' && i + 1 < length && punctuation(text[i + 1]))
        {
            if (word_length < sizeof(word))
                word[word_length++] = text[i + 1];
            i += 2;
            space = false;
            continue;
        }
        if (c == '`')
        {
            uint32_t ticks = 0;
            while (i + ticks < length && text[i + ticks] == '`')
                ++ticks;
            uint32_t end = i + ticks;
            while (end < length)
            {
                uint32_t run = 0;
                while (end + run < length && text[end + run] == '`')
                    ++run;
                if (run == ticks)
                    break;
                end += run ? run : 1;
            }
            if (end < length)
            {
                bool before = word_length ? false : space;
                if (word_length)
                    FLUSH();
                uint32_t from = i + ticks;
                while (from < end && text[from] == ' ')
                    ++from;
                uint32_t to = end;
                while (to > from && text[to - 1] == ' ')
                    --to;
                /* code keeps its spaces; it breaks between its words like text */
                bool first = true;
                for (uint32_t a = from; a < to;)
                {
                    uint32_t b = a;
                    while (b < to && text[b] != ' ')
                        ++b;
                    flow_word(f, text + a, b - a, GFX_FONT_MONO, f->color, RUN_CODE, 0, 0, first ? before : true);
                    first = false;
                    a = b;
                    while (a < to && text[a] == ' ')
                        ++a;
                }
                i = end + ticks;
                space = false;
                continue;
            }
        }
        if ((c == '*' || c == '_') && i + 1 < length && text[i + 1] == c &&
            (c == '*' || !word_length || i + 2 >= length || space_at(text[i + 2]) || punctuation(text[i + 2])))
        {
            if (word_length)
            {
                FLUSH();
                space = false; /* the mark closes a word: what follows touches it */
            }
            bold = !bold;
            i += 2;
            continue;
        }
        if (c == '*' && ((i + 1 < length && !space_at(text[i + 1])) || (i && !space_at(text[i - 1]))))
        {
            ++i; /* emphasis: no slanted font, the mark goes */
            continue;
        }
        if (c == '[' || (c == '!' && i + 1 < length && text[i + 1] == '['))
        {
            uint32_t open = c == '!' ? i + 1 : i, close = open + 1;
            int depth = 1;
            while (close < length && depth)
            {
                if (text[close] == '[')
                    ++depth;
                else if (text[close] == ']')
                    --depth;
                if (depth)
                    ++close;
            }
            if (close + 1 < length && text[close + 1] == '(')
            {
                uint32_t end = close + 2;
                while (end < length && text[end] != ')' && !space_at(text[end]))
                    ++end;
                uint32_t target_end = end;
                while (end < length && text[end] != ')')
                    ++end;
                if (end < length)
                {
                    bool before = word_length ? false : space;
                    if (word_length)
                        FLUSH();
                    const char *target = text + close + 2;
                    uint32_t target_length = target_end - (close + 2);
                    bool picture = c == '!';
                    bool first = true;
                    for (uint32_t a = open + 1; a < close;)
                    {
                        while (a < close && space_at(text[a]))
                            ++a;
                        uint32_t b = a;
                        while (b < close && !space_at(text[b]))
                            ++b;
                        /* the marks of code and bold inside a link go */
                        char piece[256];
                        uint32_t n = 0;
                        for (uint32_t k = a; k < b && n < sizeof(piece); ++k)
                            if (text[k] != '`' && text[k] != '*')
                                piece[n++] = text[k];
                        if (n)
                            flow_word(f, piece, n, f->font, picture ? INK_MUTED : INK_LINK,
                                      picture ? 0 : RUN_UNDERLINE, picture ? 0 : target, target_length,
                                      first ? before : true);
                        first = false;
                        a = b;
                    }
                    i = end + 1;
                    space = false;
                    continue;
                }
            }
        }
        if (c == '<' && i + 8 < length && (text_starts_with(text + i + 1, "http://") || text_starts_with(text + i + 1, "https://")))
        {
            uint32_t end = i + 1;
            while (end < length && text[end] != '>' && !space_at(text[end]))
                ++end;
            if (end < length && text[end] == '>')
            {
                bool before = word_length ? false : space;
                if (word_length)
                    FLUSH();
                flow_word(f, text + i + 1, end - i - 1, f->font, INK_LINK, RUN_UNDERLINE, text + i + 1, end - i - 1, before);
                i = end + 1;
                space = false;
                continue;
            }
        }
        if (word_length >= sizeof(word))
            FLUSH();
        word[word_length++] = c;
        space = false;
        ++i;
    }
    if (word_length)
        FLUSH();
#undef FLUSH
}

/* Lays inline text out from y in a column; returns the y under its last line */
static int flow_block(const char *text, uint32_t length, int left, int width, int y, int font, int color)
{
    flow_t f = {.left = left, .width = width, .x = left, .y = y, .font = font, .color = color};
    flow_inline(&f, text, length);
    return f.used || f.y > y ? f.y + LINE_H : y;
}

static int measure_inline(const char *text, uint32_t length, int font)
{
    flow_t f = {.left = 0, .width = 1 << 24, .x = 0, .font = font, .color = INK_TEXT, .measure = true};
    flow_inline(&f, text, length);
    return f.widest;
}

/* ------------------------------------------------------------------ lines of the file */

typedef struct
{
    const char *text;
    uint32_t length;
    int indent; /* columns of leading white space */
} line_t;

static uint32_t line_start;

static bool next_line(line_t *line)
{
    if (line_start >= source_size)
        return false;
    uint32_t end = line_start;
    while (end < source_size && source[end] != '\n')
        ++end;
    uint32_t stop = end;
    if (stop > line_start && source[stop - 1] == '\r')
        --stop;
    const char *text = source + line_start;
    uint32_t length = stop - line_start;
    int indent = 0;
    while (length && (*text == ' ' || *text == '\t'))
    {
        indent += *text == '\t' ? 4 - indent % 4 : 1;
        ++text;
        --length;
    }
    *line = (line_t){text, length, indent};
    line_start = end < source_size ? end + 1 : end;
    return true;
}

static bool peek_line(line_t *line)
{
    uint32_t saved = line_start;
    bool got = next_line(line);
    line_start = saved;
    return got;
}

static bool fence(const line_t *l)
{
    return l->indent < 4 && l->length >= 3 && ((l->text[0] == '`' && l->text[1] == '`' && l->text[2] == '`') ||
                                               (l->text[0] == '~' && l->text[1] == '~' && l->text[2] == '~'));
}

static int heading_level(const line_t *l)
{
    int level = 0;
    while ((uint32_t)level < l->length && l->text[level] == '#')
        ++level;
    return l->indent < 4 && level >= 1 && level <= 6 && ((uint32_t)level == l->length || l->text[level] == ' ') ? level : 0;
}

static bool rule(const line_t *l)
{
    if (l->indent >= 4 || !l->length)
        return false;
    char c = l->text[0];
    if (c != '-' && c != '*' && c != '_')
        return false;
    int marks = 0;
    for (uint32_t i = 0; i < l->length; ++i)
        if (l->text[i] == c)
            ++marks;
        else if (l->text[i] != ' ')
            return false;
    return marks >= 3;
}

/* A list item: how many bytes its mark takes with the space after it, 0 when it is none;
   number gets the number of an ordered one, else -1 */
static uint32_t item_mark(const line_t *l, int *number)
{
    *number = -1;
    if (l->length >= 2 && (l->text[0] == '-' || l->text[0] == '*' || l->text[0] == '+') && l->text[1] == ' ')
        return 2;
    if (l->length == 1 && (l->text[0] == '-' || l->text[0] == '*' || l->text[0] == '+'))
        return 1;
    uint32_t i = 0;
    int value = 0;
    while (i < l->length && i < 9 && l->text[i] >= '0' && l->text[i] <= '9')
        value = value * 10 + (l->text[i++] - '0');
    if (i && i + 1 < l->length && (l->text[i] == '.' || l->text[i] == ')') && l->text[i + 1] == ' ')
    {
        *number = value;
        return i + 2;
    }
    return 0;
}

static bool table_row(const line_t *l)
{
    return l->indent < 4 && l->length >= 2 && l->text[0] == '|';
}

static bool separator_row(const line_t *l)
{
    if (!table_row(l))
        return false;
    for (uint32_t i = 0; i < l->length; ++i)
        if (l->text[i] != '|' && l->text[i] != '-' && l->text[i] != ':' && l->text[i] != ' ')
            return false;
    return true;
}

static bool block_start(const line_t *l)
{
    int number;
    return fence(l) || heading_level(l) || rule(l) || (l->indent < 4 && l->length && l->text[0] == '>') ||
           table_row(l) || item_mark(l, &number);
}

/* Lines joined by spaces into paragraph[], from paragraph + at */
static uint32_t join(uint32_t at, const char *text, uint32_t length)
{
    if (at && at < TEXT_LIMIT)
        paragraph[at++] = ' ';
    for (uint32_t i = 0; i < length && at < TEXT_LIMIT; ++i)
        paragraph[at++] = text[i];
    return at;
}

/* ------------------------------------------------------------------ blocks */

static int left_edge, column; /* the page: its left side and width */

static void lay_heading(const line_t *l, int level, int *y)
{
    uint32_t start = (uint32_t)level;
    while (start < l->length && l->text[start] == ' ')
        ++start;
    uint32_t end = l->length;
    while (end > start && (l->text[end - 1] == '#' || l->text[end - 1] == ' '))
        --end;
    *y += level == 1 ? 14 : level == 2 ? 12 : 6;
    uint32_t first = run_count;
    *y = flow_block(l->text + start, end - start, left_edge, column, *y, GFX_FONT_BOLD,
                    level == 1 ? INK_ACCENT : INK_TEXT);
    if (heading_count < HEADING_LIMIT && first < run_count)
    {
        /* the text as shown, for #anchors: the words with single spaces */
        char text[256];
        uint32_t n = 0;
        for (uint32_t r = first; r < run_count; ++r)
        {
            if (r > first && n < sizeof(text))
                text[n++] = ' ';
            for (uint32_t k = 0; k < runs[r].length && n < sizeof(text); ++k)
                text[n++] = shown[runs[r].at + k];
        }
        headings[heading_count++] = (heading_t){runs[first].y, keep_text(text, n), (uint16_t)n, (uint8_t)level};
    }
    if (level <= 2)
    {
        add_box(left_edge, *y + 3, column, 1, BOX_RULE);
        *y += 8;
    }
    *y += 4;
}

static void lay_code(const line_t *opening, int *y)
{
    char mark = opening->text[0];
    *y += 4;
    int top = *y;
    *y += 8;
    line_t l;
    int old = gfx_font(GFX_FONT_MONO);
    while (next_line(&l))
    {
        if (l.indent < 4 && l.length >= 3 && l.text[0] == mark && l.text[1] == mark && l.text[2] == mark)
            break;
        /* the indent of the line is kept; tabs are four columns */
        char text[512];
        uint32_t n = 0;
        for (int i = 0; i < l.indent && n < sizeof(text); ++i)
            text[n++] = ' ';
        for (uint32_t i = 0; i < l.length && n + 4 < sizeof(text); ++i)
        {
            if (l.text[i] == '\t')
                for (int k = 0; k < 4; ++k)
                    text[n++] = ' ';
            else
                text[n++] = l.text[i];
        }
        unsigned fit = text_bytes_of_width(text, n, column - 24);
        if (fit)
            add_run(left_edge + 12, *y, keep_text(text, fit), fit, GFX_FONT_MONO, INK_TEXT);
        *y += CODE_H;
    }
    gfx_font(old);
    *y += 8;
    add_box(left_edge, top, column, *y - top, BOX_CODE);
    *y += 10;
}

static void lay_paragraph(const line_t *first, int *y)
{
    uint32_t length = join(0, first->text, first->length);
    line_t l;
    while (peek_line(&l) && l.length && !block_start(&l))
    {
        next_line(&l);
        length = join(length, l.text, l.length);
    }
    *y = flow_block(paragraph, length, left_edge, column, *y, GFX_FONT_SANS, INK_TEXT) + 10;
}

static void lay_quote(const line_t *first, int *y)
{
    int top = *y;
    line_t l = *first;
    uint32_t length = 0;
    for (;;)
    {
        const char *text = l.text + 1;
        uint32_t size = l.length - 1;
        if (size && *text == ' ')
            ++text, --size;
        if (!size && length)
        {
            *y = flow_block(paragraph, length, left_edge + 16, column - 16, *y, GFX_FONT_SANS, INK_MUTED) + 6;
            length = 0;
        }
        else if (size)
            length = join(length, text, size);
        if (!peek_line(&l) || l.indent >= 4 || !l.length || l.text[0] != '>')
            break;
        next_line(&l);
    }
    if (length)
        *y = flow_block(paragraph, length, left_edge + 16, column - 16, *y, GFX_FONT_SANS, INK_MUTED);
    add_box(left_edge + 2, top, 3, *y - top, BOX_QUOTE);
    *y += 10;
}

static void lay_list(const line_t *first, int *y)
{
    line_t l = *first;
    int base = first->indent;
    for (;;)
    {
        int number;
        uint32_t mark = item_mark(&l, &number);
        int level = (l.indent - base) / 2;
        level = level < 0 ? 0 : level > 4 ? 4 : level;
        int x = left_edge + level * 22;
        uint32_t length = join(0, l.text + mark, l.length - mark);
        int text_indent = l.indent + (int)mark;
        line_t next;
        bool blank = false;
        while (peek_line(&next))
        {
            if (!next.length)
            {
                /* a blank line: the list goes on if an item or an indented line follows */
                uint32_t saved = line_start;
                next_line(&next);
                line_t after;
                int n;
                if (peek_line(&after) && after.length && (item_mark(&after, &n) ? after.indent >= base : after.indent >= text_indent) &&
                    !fence(&after))
                {
                    blank = true;
                    if (item_mark(&after, &n))
                        break;
                    continue;
                }
                line_start = saved;
                break;
            }
            int n;
            if (item_mark(&next, &n) || (next.indent < text_indent && block_start(&next)) || fence(&next) || table_row(&next))
                break;
            next_line(&next);
            if (blank)
                length = join(length, "", 0); /* a new paragraph of the item reads as one */
            length = join(length, next.text, next.length);
        }
        if (number >= 0)
        {
            char digits[16];
            text_append(text_append_number(digits, (uint32_t)number), ".");
            add_run(x, *y, keep_text(digits, text_length(digits)), text_length(digits), GFX_FONT_SANS, INK_MUTED);
        }
        else
            add_box(x + 4, *y + 8, 5, 5, level ? BOX_CIRCLE : BOX_BULLET);
        int text_x = x + (number >= 0 ? 22 : 16);
        *y = flow_block(paragraph, length, text_x, left_edge + column - text_x, *y, GFX_FONT_SANS, INK_TEXT) + 3;
        if (!peek_line(&l) || !l.length)
            break;
        int n;
        if (!item_mark(&l, &n) || l.indent < base || l.indent >= base + 12)
            break;
        next_line(&l);
    }
    *y += 8;
}

/* A cell's text: between the bars, which a \ or code quotes */
static uint32_t cells_of(const line_t *l, const char **text, uint32_t *length, uint32_t limit)
{
    uint32_t count = 0, i = 1, start = 1;
    bool code = false;
    for (; i <= l->length && count < limit; ++i)
    {
        char c = i < l->length ? l->text[i] : '|';
        if (c == '`')
            code = !code;
        if (c == '\\' && i + 1 < l->length)
        {
            ++i;
            continue;
        }
        if (c == '|' && !code)
        {
            uint32_t a = start, b = i;
            while (a < b && l->text[a] == ' ')
                ++a;
            while (b > a && l->text[b - 1] == ' ')
                --b;
            if (i < l->length || b > a)
            {
                text[count] = l->text + a;
                length[count++] = b - a;
            }
            start = i + 1;
        }
    }
    return count;
}

/* A \| in a cell is a bar */
static uint32_t cell_text(char *out, const char *text, uint32_t length)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < length && n < TEXT_LIMIT; ++i)
    {
        if (text[i] == '\\' && i + 1 < length && text[i + 1] == '|')
            ++i;
        out[n++] = text[i];
    }
    return n;
}

static void lay_table(const line_t *first, int *y)
{
    static line_t rows[ROW_LIMIT];
    int row_count = 0;
    rows[row_count++] = *first;
    line_t l;
    next_line(&l); /* the separator */
    while (row_count < ROW_LIMIT && peek_line(&l) && table_row(&l))
    {
        next_line(&l);
        rows[row_count++] = l;
    }
    int columns = 0;
    int natural[CELL_LIMIT] = {0};
    const char *text[CELL_LIMIT];
    uint32_t length[CELL_LIMIT];
    for (int r = 0; r < row_count; ++r)
    {
        uint32_t count = cells_of(&rows[r], text, length, CELL_LIMIT);
        if ((int)count > columns)
            columns = (int)count;
        for (uint32_t c = 0; c < count; ++c)
        {
            uint32_t n = cell_text(paragraph, text[c], length[c]);
            int w = measure_inline(paragraph, n, r ? GFX_FONT_SANS : GFX_FONT_BOLD);
            if (w > natural[c])
                natural[c] = w;
        }
    }
    if (!columns)
        return;
    /* the columns: as wide as their text when it fits, else each gets up to 90 pixels and the
       rest is shared out by how much more they want */
    int widths[CELL_LIMIT], sum = 0, base_sum = 0, want = 0;
    for (int c = 0; c < columns; ++c)
        sum += natural[c] + 16;
    for (int c = 0; c < columns; ++c)
    {
        if (sum <= column)
            widths[c] = natural[c] + 16;
        else
        {
            widths[c] = (natural[c] < 90 ? natural[c] : 90) + 16;
            base_sum += widths[c];
            want += natural[c] + 16 - widths[c];
        }
    }
    if (sum > column && want && column > base_sum)
        for (int c = 0; c < columns; ++c)
            widths[c] += (int)((int64_t)(natural[c] + 16 - widths[c]) * (column - base_sum) / want);
    *y += 2;
    for (int r = 0; r < row_count; ++r)
    {
        uint32_t count = cells_of(&rows[r], text, length, CELL_LIMIT);
        int top = *y, bottom = *y + LINE_H, x = left_edge;
        uint32_t first_box = box_count;
        if (!r)
            add_box(left_edge, top, 0, 0, BOX_HEAD); /* sized below */
        for (int c = 0; c < columns; ++c)
        {
            if ((uint32_t)c < count)
            {
                uint32_t n = cell_text(paragraph, text[c], length[c]);
                int end = flow_block(paragraph, n, x + 8, widths[c] - 16, top + 5, r ? GFX_FONT_SANS : GFX_FONT_BOLD,
                                     INK_TEXT);
                if (end > bottom)
                    bottom = end;
            }
            x += widths[c];
        }
        bottom += 5;
        if (!r && first_box < box_count)
        {
            boxes[first_box].w = x - left_edge;
            boxes[first_box].h = bottom - top;
        }
        add_box(left_edge, bottom, x - left_edge, 1, BOX_RULE);
        *y = bottom + 1;
    }
    *y += 12;
}

static void lay_out(int width)
{
    run_count = box_count = heading_count = 0;
    shown_size = 1; /* 0 means no link, and is the empty text of a run that did not fit */
    shown[0] = '\0';
    cut = false;
    left_edge = PAD;
    column = width - 2 * PAD;
    if (column > 760)
    {
        left_edge += (column - 760) / 2;
        column = 760;
    }
    if (column < 120)
        column = 120;
    int y = 14;
    line_start = 0;
    line_t l, next;
    while (next_line(&l))
    {
        int level, number;
        if (!l.length)
            continue;
        if (fence(&l))
            lay_code(&l, &y);
        else if ((level = heading_level(&l)))
            lay_heading(&l, level, &y);
        else if (rule(&l))
        {
            add_box(left_edge, y + 8, column, 1, BOX_RULE);
            y += 18;
        }
        else if (table_row(&l) && peek_line(&next) && separator_row(&next))
            lay_table(&l, &y);
        else if (l.indent < 4 && l.text[0] == '>')
            lay_quote(&l, &y);
        else if (item_mark(&l, &number))
            lay_list(&l, &y);
        else
            lay_paragraph(&l, &y);
    }
    content_height = y + 20;
    laid_width = width;
}

/* ------------------------------------------------------------------ drawing */

static uint32_t color_of(int color)
{
    switch (color)
    {
    case INK_MUTED: return theme->muted;
    case INK_ACCENT:
    case INK_LINK: return theme->accent;
    default: return theme->text;
    }
}

static void paint_view(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->field);
    if (!opened)
    {
        const char *hint = tr("Open a Markdown file (Ctrl+O), or drop one here.");
        gfx_text(a.x + (a.w - gfx_text_width(hint)) / 2, a.y + a.h / 2 - 8, hint, theme->muted);
        return;
    }
    rect_t old_clip = gfx_get_clip();
    rect_t clip = a;
    if (clip.x < old_clip.x)
        clip.w -= old_clip.x - clip.x, clip.x = old_clip.x;
    if (clip.y < old_clip.y)
        clip.h -= old_clip.y - clip.y, clip.y = old_clip.y;
    if (clip.x + clip.w > old_clip.x + old_clip.w)
        clip.w = old_clip.x + old_clip.w - clip.x;
    if (clip.y + clip.h > old_clip.y + old_clip.h)
        clip.h = old_clip.y + old_clip.h - clip.y;
    if (clip.w <= 0 || clip.h <= 0)
        return;
    gfx_set_clip(&clip);
    int top = scroll.first, ox = a.x, oy = a.y - top;
    for (uint32_t i = 0; i < box_count; ++i)
    {
        const box_t *b = &boxes[i];
        if (b->y + b->h < top || b->y > top + a.h)
            continue;
        switch (b->kind)
        {
        case BOX_CODE: gfx_soft_round(ox + b->x, oy + b->y, b->w, b->h, 8, theme->text, 14); break;
        case BOX_HEAD: gfx_blend(ox + b->x, oy + b->y, b->w, b->h, theme->text, 12); break;
        case BOX_QUOTE: gfx_soft_round(ox + b->x, oy + b->y, b->w, b->h, 1, theme->accent, 150); break;
        case BOX_RULE: gfx_fill(ox + b->x, oy + b->y, b->w, b->h, theme->line); break;
        case BOX_BULLET: gfx_soft_round(ox + b->x, oy + b->y, b->w, b->h, 2, theme->text, 200); break;
        case BOX_CIRCLE: gfx_soft_edge(ox + b->x, oy + b->y, b->w, b->h, 2, theme->text, 200); break;
        }
    }
    int font = gfx_font(GFX_FONT_SANS);
    int line_end = 0, line_y = -1; /* the underline of the link before, to join the words */
    uint32_t line_link = 0;
    for (uint32_t i = 0; i < run_count; ++i)
    {
        const run_t *r = &runs[i];
        if (r->y + LINE_H < top || r->y > top + a.h)
            continue;
        gfx_font(r->font);
        int x = ox + r->x, y = oy + r->y + 2;
        const char *text = shown + r->at;
        if (r->flags & RUN_CODE)
        {
            int w = text_width_count(text, r->length);
            gfx_soft_round(x - 3, y - 1, w + 6, FONT_HEIGHT + 2, 4, theme->text, 18);
        }
        uint32_t color = color_of(r->color);
        gfx_text_count(x, y, text, r->length, color);
        if (r->flags & RUN_UNDERLINE)
        {
            int w = text_width_count(text, r->length);
            bool lit = hover >= 0 && runs[hover].link == r->link;
            int from = line_link == r->link && line_y == r->y && line_end < x ? line_end : x;
            gfx_blend(from, y + FONT_HEIGHT - 1, x + w - from, 1, color, lit ? 255 : 110);
            line_end = x + w;
            line_y = r->y;
            line_link = r->link;
        }
    }
    gfx_font(font);
    gfx_set_clip(&old_clip);
}

/* ------------------------------------------------------------------ menus */

#define CONTENTS_LIMIT 28
static gui_menu_item_t file_items[] = {{"Open...\tCtrl+O", 0}, {"Back\tBackspace", 0}, {"Reload\tF5", 0},
                                       {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t contents_items[CONTENTS_LIMIT];
static char contents_labels[CONTENTS_LIMIT][72];
static int contents_heading[CONTENTS_LIMIT];
static ui_menu_t menus[] = {{"File", file_items, 4}, {"Contents", contents_items, 0}};

/* The headings of the page in the Contents menu: levels 1 to 3 when they fit, else 1 and 2 */
static void list_contents(void)
{
    int deepest = 3;
    for (; deepest > 1; --deepest)
    {
        unsigned count = 0;
        for (uint32_t h = 0; h < heading_count; ++h)
            count += headings[h].level <= deepest;
        if (count <= CONTENTS_LIMIT)
            break;
    }
    unsigned count = 0;
    for (uint32_t h = 0; h < heading_count && count < CONTENTS_LIMIT; ++h)
    {
        if (headings[h].level > deepest)
            continue;
        char *label = contents_labels[count];
        unsigned n = 0;
        for (int i = 1; i < headings[h].level && n + 4 < sizeof(contents_labels[0]); ++i)
        {
            label[n++] = ' ';
            label[n++] = ' ';
            label[n++] = ' ';
        }
        unsigned room = (unsigned)sizeof(contents_labels[0]) - n - 1;
        unsigned length = headings[h].length < room ? headings[h].length : text_bytes_of_cells(shown + headings[h].at, headings[h].length, room - 3);
        for (unsigned i = 0; i < length; ++i)
            label[n++] = shown[headings[h].at + i];
        if (length < headings[h].length)
            for (int i = 0; i < 3; ++i)
                label[n++] = '.';
        label[n] = '\0';
        contents_items[count] = (gui_menu_item_t){label, 0};
        contents_heading[count++] = (int)h;
    }
    if (!count)
    {
        contents_items[0] = (gui_menu_item_t){"No headings", MENU_DISABLED};
        count = 1;
        contents_heading[0] = -1;
    }
    menus[1].count = count;
}

/* ------------------------------------------------------------------ files */

static void say(const char *problem)
{
    char *end = status_text;
    *end = '\0';
    if (problem)
        text_append(end, tr(problem));
    else if (opened)
    {
        end = text_append(end, path);
        if (cut)
            text_append(text_append(end, "   "), tr("(too long: the end is left out)"));
    }
    ui_set_text(status, status_text);
}

static void fit(void)
{
    if (opened && view->area.w != laid_width)
    {
        int top = scroll.first;
        lay_out(view->area.w);
        scroll.first = top;
    }
    scroll.total = opened ? content_height : 0;
    scroll.visible = view->area.h;
    scroll_clamp(&scroll);
    ui_refresh(bar);
    ui_refresh(view);
}

static bool load(const char *wanted, bool remember)
{
    fat32_entry_t entry;
    if (app_api->stat(wanted, &entry) != FAT32_OK || entry.directory)
    {
        say("The file could not be read.");
        return false;
    }
    if (entry.size > TEXT_LIMIT)
    {
        say("The file is larger than 512 KiB.");
        return false;
    }
    /* in parts: one read of the system gives at most 128 KiB */
    uint32_t size = 0;
    while (size < entry.size)
    {
        uint32_t got = 0, want = entry.size - size > 65536u ? 65536u : entry.size - size;
        if (app_api->read_at(wanted, size, (uint8_t *)source + size, want, &got) != FAT32_OK || !got)
            break;
        size += got;
    }
    if (size != entry.size)
    {
        say("The file could not be read.");
        return false;
    }
    if (remember && opened && history_count < HISTORY_LIMIT)
    {
        text_copy(history[history_count].path, path, sizeof(history[0].path));
        history[history_count++].top = scroll.first;
    }
    source_size = size;
    source[size] = '\0';
    text_copy(path, wanted, sizeof(path));
    opened = true;
    hover = -1;
    gui_recent_note(path);
    char title[96];
    text_copy(title, "Reader - ", sizeof(title));
    text_append(title + text_length(title), path_name(path));
    gui_set_title(title);
    lay_out(view->area.w);
    list_contents();
    scroll.first = 0;
    say(0);
    fit();
    return true;
}

static void go_back(void)
{
    if (!history_count)
        return;
    visit_t *last = &history[--history_count];
    if (load(last->path, false))
    {
        scroll.first = last->top;
        fit();
    }
}

/* GitHub's names of headings: small letters, spaces as -, other punctuation left out */
static uint32_t slug(char *out, uint32_t capacity, const char *text, uint32_t length)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < length && n + 1 < capacity; ++i)
    {
        char c = text[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        /* small letters of Latin-1 and Latin Extended-A too (Ł, Ś, Ż, É...) */
        if (((unsigned char)c == 0xC3 || (unsigned char)c == 0xC4 || (unsigned char)c == 0xC5) && i + 1 < length &&
            n + 2 < capacity)
        {
            uint32_t code = ((uint32_t)((unsigned char)c & 0x1Fu) << 6) | ((unsigned char)text[i + 1] & 0x3Fu);
            if (code >= 0xC0 && code <= 0xDE && code != 0xD7)
                code += 0x20;
            else if (code >= 0x100 && code <= 0x137 && !(code & 1))
                code += 1;
            else if ((code >= 0x139 && code <= 0x148 && (code & 1)) || (code >= 0x179 && code <= 0x17E && (code & 1)))
                code += 1;
            else if (code >= 0x14A && code <= 0x177 && !(code & 1))
                code += 1;
            out[n++] = (char)(0xC0u | code >> 6);
            out[n++] = (char)(0x80u | (code & 0x3Fu));
            ++i;
            continue;
        }
        if (c == ' ')
            c = '-';
        else if ((unsigned char)c < 0x80 && punctuation(c) && c != '-' && c != '_')
            continue;
        out[n++] = c;
    }
    out[n] = '\0';
    return n;
}

static bool scroll_to_anchor(const char *anchor, uint32_t length)
{
    char wanted[128], have[128];
    uint32_t n = 0;
    for (uint32_t i = 0; i < length && n + 1 < sizeof(wanted); ++i)
        wanted[n++] = anchor[i];
    wanted[n] = '\0';
    char small[128];
    slug(small, sizeof(small), wanted, n); /* the same small letters; - stays */
    text_copy(wanted, small, sizeof(wanted));
    for (uint32_t h = 0; h < heading_count; ++h)
    {
        slug(have, sizeof(have), shown + headings[h].at, headings[h].length);
        if (text_same(have, wanted))
        {
            scroll.first = headings[h].y - 8;
            hover = -1; /* the page moved under the pointer */
            say(0);
            fit();
            return true;
        }
    }
    return false;
}

static void follow(const run_t *r)
{
    char target[PATH_CAPACITY];
    uint32_t length = r->link_length < sizeof(target) - 1 ? r->link_length : (uint32_t)sizeof(target) - 1;
    for (uint32_t i = 0; i < length; ++i)
        target[i] = shown[r->link + i];
    target[length] = '\0';
    if (target[0] == '#')
    {
        if (!scroll_to_anchor(target + 1, length - 1))
            say("No heading of that name here.");
        return;
    }
    if (text_starts_with(target, "http://") || text_starts_with(target, "https://"))
    {
        int32_t result = gui_launch(GUI_BROWSER, target);
        if (result < 0)
            say(gui_error_text(result));
        return;
    }
    /* a file next to this one: ../ goes up, #anchor after it */
    char *anchor = 0;
    for (char *c = target; *c; ++c)
        if (*c == '#')
        {
            *c = '\0';
            anchor = c + 1;
            break;
        }
    char resolved[PATH_CAPACITY];
    if (target[0] == '/')
        text_copy(resolved, "/", sizeof(resolved));
    else
    {
        text_copy(resolved, path, sizeof(resolved));
        path_parent(resolved);
    }
    for (char *part = target; *part;)
    {
        char *end = part;
        while (*end && *end != '/')
            ++end;
        char saved = *end;
        *end = '\0';
        if (text_same(part, ".."))
            path_parent(resolved);
        else if (part[0] && !text_same(part, "."))
        {
            char next[PATH_CAPACITY];
            if (!path_child(next, resolved, part))
            {
                say("The path is too long.");
                return;
            }
            text_copy(resolved, next, sizeof(resolved));
        }
        part = saved ? end + 1 : end;
    }
    const char *name = path_name(resolved);
    unsigned n = text_length(name);
    if (n > 3 && text_same_nocase(name + n - 3, ".MD"))
    {
        if (load(resolved, true) && anchor && anchor[0])
            scroll_to_anchor(anchor, text_length(anchor));
        return;
    }
    int32_t result = gui_open_path(resolved);
    if (result < 0)
        say(gui_error_text(result));
}

static int link_at(int x, int y)
{
    y += scroll.first;
    for (uint32_t i = 0; i < run_count; ++i)
    {
        const run_t *r = &runs[i];
        if (!r->link || y < r->y || y >= r->y + LINE_H || x < r->x)
            continue;
        int old = gfx_font(r->font);
        int w = text_width_count(shown + r->at, r->length);
        gfx_font(old);
        if (x < r->x + w)
            return (int)i;
    }
    return -1;
}

static void view_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event == UI_MOUSE_WHEEL)
    {
        if (scroll_by(&scroll, x * 48))
            ui_refresh(0);
        return;
    }
    if (!opened)
        return;
    if (event == UI_MOUSE_MOVE || event == UI_MOUSE_LEAVE)
    {
        int now = event == UI_MOUSE_MOVE ? link_at(x, y) : -1;
        if (now != hover)
        {
            hover = now;
            if (hover >= 0)
            {
                char text[PATH_CAPACITY];
                uint32_t n = runs[hover].link_length < sizeof(text) - 1 ? runs[hover].link_length : (uint32_t)sizeof(text) - 1;
                for (uint32_t i = 0; i < n; ++i)
                    text[i] = shown[runs[hover].link + i];
                text[n] = '\0';
                text_copy(status_text, text, sizeof(status_text));
                ui_set_text(status, status_text);
            }
            else
                say(0);
            ui_refresh(view);
        }
        return;
    }
    if (event == UI_MOUSE_PRESS)
    {
        int at = link_at(x, y);
        if (at >= 0)
            follow(&runs[at]);
    }
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(view);
}

static void open_clicked(void)
{
    char wanted[PATH_CAPACITY];
    text_copy(wanted, opened ? path : "/", sizeof(wanted));
    if (opened)
        path_parent(wanted);
    if (ui_open_file("Open", "MD", wanted, sizeof(wanted)))
        load(wanted, true);
}

static void reload(void)
{
    if (!opened)
        return;
    int top = scroll.first;
    char again[PATH_CAPACITY];
    text_copy(again, path, sizeof(again));
    if (load(again, false))
    {
        scroll.first = top;
        fit();
    }
}

static void menu_chosen(ui_widget_t *widget)
{
    if (widget->value == 1)
    {
        int h = widget->id >= 0 && widget->id < CONTENTS_LIMIT ? contents_heading[widget->id] : -1;
        if (h >= 0)
        {
            scroll.first = headings[h].y - 8;
            fit();
        }
        return;
    }
    switch (widget->id)
    {
    case 0: open_clicked(); break;
    case 1: go_back(); break;
    case 2: reload(); break;
    case 3: gui_quit(); break;
    }
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'o' || key == 'O' || key == 15))
    {
        open_clicked();
        return;
    }
    if ((mods & KEY_MOD_ALT) && key == KEY_LEFT)
    {
        go_back();
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    int page = scroll.visible > 60 ? scroll.visible - 40 : 20;
    switch (key)
    {
    case KEY_UP: scroll_by(&scroll, -40); break;
    case KEY_DOWN: scroll_by(&scroll, 40); break;
    case KEY_PAGE_UP: scroll_by(&scroll, -page); break;
    case KEY_PAGE_DOWN:
    case ' ': scroll_by(&scroll, mods & KEY_MOD_SHIFT ? -page : page); break;
    case KEY_HOME: scroll.first = 0; break;
    case KEY_END: scroll.first = scroll.total; break;
    case '\b': go_back(); return;
    case KEY_F5: reload(); return;
    default: return;
    }
    scroll_clamp(&scroll);
    ui_refresh(bar);
    ui_refresh(view);
}

static void dropped(const gui_drop_t *drop)
{
    char line[PATH_CAPACITY];
    if (items_next(drop->data, line, sizeof(line)))
        load(line, true);
}

static void resized(void)
{
    fit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    source = heap_alloc(TEXT_LIMIT + 1);
    paragraph = heap_alloc(TEXT_LIMIT + 1);
    shown_capacity = 2u * TEXT_LIMIT + 65536u;
    shown = heap_alloc(shown_capacity);
    runs = heap_alloc(RUN_LIMIT * (uint32_t)sizeof(run_t));
    boxes = heap_alloc(BOX_LIMIT * (uint32_t)sizeof(box_t));
    headings = heap_alloc(HEADING_LIMIT * (uint32_t)sizeof(heading_t));
    if (!source || !paragraph || !shown || !runs || !boxes || !headings)
    {
        return 1;
    }
    gui_spec_t spec = {.title = "Reader", .width = 680, .height = 500, .min_width = 360, .min_height = 240,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    list_contents();
    ui_menubar(menus, 2, menu_chosen);
    view = ui_canvas(0, 0, -SCROLLBAR_WIDTH, -UI_STATUS_HEIGHT, paint_view, view_mouse);
    view->flags |= UI_OPAQUE;
    bar = ui_scrollbar(-SCROLLBAR_WIDTH, 0, SCROLLBAR_WIDTH, -UI_STATUS_HEIGHT, &scroll, false, scrolled);
    status = ui_status(status_text);
    ui_layout();
    const char *argument = text_arguments();
    if (argument && argument[0])
        load(argument, false);
    else
        say(0);
    fit();
    ui_run(&(gui_handlers_t){.key = key, .resize = resized, .drop = dropped});
    return 0;
}

/* Reader is an ELF program: its text and lists are on the heap of brk */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return app_entry(app_api);
}
