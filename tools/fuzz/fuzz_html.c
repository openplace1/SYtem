/* HTML and CSS of the browser (apps/browser/html.c, css.c, page.c): the input is parsed as a
   document, and as a style sheet whose rules then style that document; its first line is also
   a selector for scripts and a media query. */
#include "browser/engine.h"
#include <string.h>

/* What the parsers use from the layout and SVG parts, which need fonts */
int32_t line_height_of(const style_t *style)
{
    (void)style;
    return 16;
}

void svg_forget(void)
{
}

static void match_all(const void *selector, node_t *node, unsigned depth)
{
    for (; node && depth < 200; node = node->next)
    {
        if (node->type == NODE_ELEMENT)
            (void)css_selector_match(selector, node);
        match_all(selector, node->first, depth + 1);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 256 * 1024)
        return 0;
    const char *text = (const char *)data;
    uint32_t line = 0;
    while (line < size && text[line] != '\n')
        ++line;
    page_reset();
    node_t *document = html_parse(text, (uint32_t)size);
    css_media_t media = {.width = 800, .height = 600, .zoom = 100, .author_styles = true, .scripting = true};
    page_sheets();
    css_begin(&media);
    css_add_sheet(text, (uint32_t)size, ORIGIN_AUTHOR, 0);
    for (unsigned i = 0; css_import(i); ++i)
        ;
    page_view(false);
    if (document)
    {
        css_style_document(document);
        const void *selector = css_selector(text, line);
        if (selector)
            match_all(selector, document, 0);
        (void)css_restyle_node(document);
    }
    (void)css_media_matches(text, line);
    uint32_t color;
    (void)css_parse_color(text, line, &color);
    page_reset_sheets();
    page_reset();
    return 0;
}
