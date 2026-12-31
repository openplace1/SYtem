#include "browser/engine.h"
#include "lib/heap.h"

/* CSS: sheets into rules indexed by the id, class or tag their selectors end with, then for every
   element the matching rules in cascade order (origin, importance, specificity, order) applied
   to a copy of the parent's inherited values. Values are kept as text and parsed for each element,
   so var() and em work; declarations that cannot parse are dropped when the sheet is read, as
   browsers do, unless they use var(). */

#define TOKEN_LIMIT 64u
#define HIT_LIMIT 2048u
#define INDEX_SLOTS 16384u
#define CUSTOM_LIMIT 4096u
#define VALUE_LIMIT 4096u
#define VAR_DEPTH 8
#define LONGHAND_LIMIT 12u

/* Properties: longhands first, then shorthands. Logical names map to the physical ones, as
   for text written left to right. */
enum
{
    P_DISPLAY,
    P_POSITION,
    P_FLOAT,
    P_CLEAR,
    P_TOP,
    P_RIGHT,
    P_BOTTOM,
    P_LEFT,
    P_WIDTH,
    P_HEIGHT,
    P_MIN_WIDTH,
    P_MIN_HEIGHT,
    P_MAX_WIDTH,
    P_MAX_HEIGHT,
    P_MARGIN_TOP,
    P_MARGIN_RIGHT,
    P_MARGIN_BOTTOM,
    P_MARGIN_LEFT,
    P_PADDING_TOP,
    P_PADDING_RIGHT,
    P_PADDING_BOTTOM,
    P_PADDING_LEFT,
    P_BORDER_TOP_WIDTH,
    P_BORDER_RIGHT_WIDTH,
    P_BORDER_BOTTOM_WIDTH,
    P_BORDER_LEFT_WIDTH,
    P_BORDER_TOP_STYLE,
    P_BORDER_RIGHT_STYLE,
    P_BORDER_BOTTOM_STYLE,
    P_BORDER_LEFT_STYLE,
    P_BORDER_TOP_COLOR,
    P_BORDER_RIGHT_COLOR,
    P_BORDER_BOTTOM_COLOR,
    P_BORDER_LEFT_COLOR,
    P_BOX_SIZING,
    P_COLOR,
    P_BACKGROUND_COLOR,
    P_BACKGROUND_IMAGE,
    P_FONT_FAMILY,
    P_FONT_SIZE,
    P_FONT_WEIGHT,
    P_FONT_STYLE,
    P_FONT_VARIANT,
    P_LINE_HEIGHT,
    P_TEXT_ALIGN,
    P_TEXT_DECORATION_LINE,
    P_TEXT_DECORATION_COLOR,
    P_TEXT_TRANSFORM,
    P_TEXT_INDENT,
    P_WHITE_SPACE,
    P_VERTICAL_ALIGN,
    P_VISIBILITY,
    P_POINTER_EVENTS,
    P_OVERFLOW_X,
    P_OVERFLOW_Y,
    P_LIST_STYLE_TYPE,
    P_LIST_STYLE_POSITION,
    P_BORDER_COLLAPSE,
    P_BORDER_SPACING,
    P_CAPTION_SIDE,
    P_TABLE_LAYOUT,
    P_CONTENT,
    P_FLEX_DIRECTION,
    P_FLEX_WRAP,
    P_JUSTIFY_CONTENT,
    P_ALIGN_ITEMS,
    P_ALIGN_SELF,
    P_ALIGN_CONTENT,
    P_FLEX_GROW,
    P_FLEX_SHRINK,
    P_FLEX_BASIS,
    P_ORDER,
    P_ROW_GAP,
    P_COLUMN_GAP,
    P_LETTER_SPACING,
    P_OVERFLOW_WRAP,
    P_WORD_BREAK,
    P_OPACITY,
    P_BACKDROP_FILTER,
    P_Z_INDEX,
    P_MASK_IMAGE,
    P_MASK_SIZE,
    P_MASK_POSITION,
    P_MASK_REPEAT,
    P_BACKGROUND_SIZE,
    P_BACKGROUND_POSITION_X,
    P_BACKGROUND_POSITION_Y,
    P_BACKGROUND_REPEAT,
    P_BORDER_TOP_LEFT_RADIUS,
    P_BORDER_TOP_RIGHT_RADIUS,
    P_BORDER_BOTTOM_RIGHT_RADIUS,
    P_BORDER_BOTTOM_LEFT_RADIUS,
    P_BOX_SHADOW,
    P_TEXT_SHADOW,
    P_OUTLINE_WIDTH,
    P_OUTLINE_STYLE,
    P_OUTLINE_COLOR,
    P_OUTLINE_OFFSET,
    P_TEXT_OVERFLOW,
    P_GRID_TEMPLATE_COLUMNS,
    P_GRID_TEMPLATE_ROWS,
    P_GRID_TEMPLATE_AREAS,
    P_GRID_AUTO_COLUMNS,
    P_GRID_AUTO_ROWS,
    P_GRID_AUTO_FLOW,
    P_GRID_ROW_START,
    P_GRID_COLUMN_START,
    P_GRID_ROW_END,
    P_GRID_COLUMN_END,
    P_JUSTIFY_ITEMS,
    P_JUSTIFY_SELF,
    P_OBJECT_FIT,
    P_OBJECT_POSITION,
    P_ASPECT_RATIO,
    P_FILL,
    P_STROKE,
    P_STROKE_WIDTH,
    P_FILL_RULE,
    P_FILL_OPACITY,
    P_STROKE_OPACITY,
    P_STROKE_LINECAP,
    P_STROKE_LINEJOIN,
    P_TRANSFORM,
    P_TRANSFORM_ORIGIN,
    P_ANIMATION_NAME,
    P_ANIMATION_DURATION,
    P_ANIMATION_TIMING_FUNCTION,
    P_ANIMATION_DELAY,
    P_ANIMATION_ITERATION_COUNT,
    P_ANIMATION_DIRECTION,
    P_ANIMATION_FILL_MODE,
    P_ANIMATION_PLAY_STATE,
    P_TRANSITION_PROPERTY,
    P_TRANSITION_DURATION,
    P_TRANSITION_TIMING_FUNCTION,
    P_TRANSITION_DELAY,
    P_LONGHANDS,
    P_MARGIN = P_LONGHANDS,
    P_PADDING,
    P_INSET,
    P_BORDER,
    P_BORDER_TOP,
    P_BORDER_RIGHT,
    P_BORDER_BOTTOM,
    P_BORDER_LEFT,
    P_BORDER_WIDTH,
    P_BORDER_STYLE,
    P_BORDER_COLOR,
    P_BORDER_INLINE,
    P_BORDER_BLOCK,
    P_MARGIN_INLINE,
    P_MARGIN_BLOCK,
    P_PADDING_INLINE,
    P_PADDING_BLOCK,
    P_INSET_INLINE,
    P_INSET_BLOCK,
    P_BACKGROUND,
    P_MASK,
    P_FONT,
    P_LIST_STYLE,
    P_FLEX,
    P_FLEX_FLOW,
    P_GAP,
    P_OVERFLOW,
    P_TEXT_DECORATION,
    P_BACKGROUND_POSITION,
    P_BORDER_RADIUS,
    P_OUTLINE,
    P_GRID_TEMPLATE,
    P_GRID,
    P_GRID_ROW,
    P_GRID_COLUMN,
    P_GRID_AREA,
    P_PLACE_ITEMS,
    P_PLACE_SELF,
    P_PLACE_CONTENT,
    P_ANIMATION,
    P_TRANSITION,
    P_ALL, /* only the keywords inherit, initial, unset and revert: every longhand */
    P_CUSTOM
};

typedef struct
{
    const char *name;
    uint8_t id;
} property_name_t;

static property_name_t property_names[] = {
    {"all", P_ALL},
    {"background-size", P_BACKGROUND_SIZE},
    {"-webkit-background-size", P_BACKGROUND_SIZE},
    {"background-position", P_BACKGROUND_POSITION},
    {"background-position-x", P_BACKGROUND_POSITION_X},
    {"background-position-y", P_BACKGROUND_POSITION_Y},
    {"background-repeat", P_BACKGROUND_REPEAT},
    {"border-radius", P_BORDER_RADIUS},
    {"-webkit-border-radius", P_BORDER_RADIUS},
    {"-moz-border-radius", P_BORDER_RADIUS},
    {"border-top-left-radius", P_BORDER_TOP_LEFT_RADIUS},
    {"border-top-right-radius", P_BORDER_TOP_RIGHT_RADIUS},
    {"border-bottom-right-radius", P_BORDER_BOTTOM_RIGHT_RADIUS},
    {"border-bottom-left-radius", P_BORDER_BOTTOM_LEFT_RADIUS},
    {"border-start-start-radius", P_BORDER_TOP_LEFT_RADIUS},
    {"border-start-end-radius", P_BORDER_TOP_RIGHT_RADIUS},
    {"border-end-end-radius", P_BORDER_BOTTOM_RIGHT_RADIUS},
    {"border-end-start-radius", P_BORDER_BOTTOM_LEFT_RADIUS},
    {"box-shadow", P_BOX_SHADOW},
    {"-webkit-box-shadow", P_BOX_SHADOW},
    {"text-shadow", P_TEXT_SHADOW},
    {"outline", P_OUTLINE},
    {"outline-width", P_OUTLINE_WIDTH},
    {"outline-style", P_OUTLINE_STYLE},
    {"outline-color", P_OUTLINE_COLOR},
    {"outline-offset", P_OUTLINE_OFFSET},
    {"text-overflow", P_TEXT_OVERFLOW},
    {"grid-template-columns", P_GRID_TEMPLATE_COLUMNS},
    {"grid-template-rows", P_GRID_TEMPLATE_ROWS},
    {"grid-template-areas", P_GRID_TEMPLATE_AREAS},
    {"grid-auto-columns", P_GRID_AUTO_COLUMNS},
    {"grid-auto-rows", P_GRID_AUTO_ROWS},
    {"grid-auto-flow", P_GRID_AUTO_FLOW},
    {"grid-row-start", P_GRID_ROW_START},
    {"grid-column-start", P_GRID_COLUMN_START},
    {"grid-row-end", P_GRID_ROW_END},
    {"grid-column-end", P_GRID_COLUMN_END},
    {"justify-items", P_JUSTIFY_ITEMS},
    {"justify-self", P_JUSTIFY_SELF},
    {"object-fit", P_OBJECT_FIT},
    {"object-position", P_OBJECT_POSITION},
    {"aspect-ratio", P_ASPECT_RATIO},
    {"grid-template", P_GRID_TEMPLATE},
    {"grid", P_GRID},
    {"grid-row", P_GRID_ROW},
    {"grid-column", P_GRID_COLUMN},
    {"grid-area", P_GRID_AREA},
    {"place-items", P_PLACE_ITEMS},
    {"place-self", P_PLACE_SELF},
    {"place-content", P_PLACE_CONTENT},
    {"align-content", P_ALIGN_CONTENT},
    {"align-items", P_ALIGN_ITEMS},
    {"align-self", P_ALIGN_SELF},
    {"background", P_BACKGROUND},
    {"background-color", P_BACKGROUND_COLOR},
    {"background-image", P_BACKGROUND_IMAGE},
    {"block-size", P_HEIGHT},
    {"border", P_BORDER},
    {"border-block", P_BORDER_BLOCK},
    {"border-block-end", P_BORDER_BOTTOM},
    {"border-block-end-color", P_BORDER_BOTTOM_COLOR},
    {"border-block-end-style", P_BORDER_BOTTOM_STYLE},
    {"border-block-end-width", P_BORDER_BOTTOM_WIDTH},
    {"border-block-start", P_BORDER_TOP},
    {"border-block-start-color", P_BORDER_TOP_COLOR},
    {"border-block-start-style", P_BORDER_TOP_STYLE},
    {"border-block-start-width", P_BORDER_TOP_WIDTH},
    {"border-bottom", P_BORDER_BOTTOM},
    {"border-bottom-color", P_BORDER_BOTTOM_COLOR},
    {"border-bottom-style", P_BORDER_BOTTOM_STYLE},
    {"border-bottom-width", P_BORDER_BOTTOM_WIDTH},
    {"border-collapse", P_BORDER_COLLAPSE},
    {"border-color", P_BORDER_COLOR},
    {"border-inline", P_BORDER_INLINE},
    {"border-inline-end", P_BORDER_RIGHT},
    {"border-inline-end-color", P_BORDER_RIGHT_COLOR},
    {"border-inline-end-style", P_BORDER_RIGHT_STYLE},
    {"border-inline-end-width", P_BORDER_RIGHT_WIDTH},
    {"border-inline-start", P_BORDER_LEFT},
    {"border-inline-start-color", P_BORDER_LEFT_COLOR},
    {"border-inline-start-style", P_BORDER_LEFT_STYLE},
    {"border-inline-start-width", P_BORDER_LEFT_WIDTH},
    {"border-left", P_BORDER_LEFT},
    {"border-left-color", P_BORDER_LEFT_COLOR},
    {"border-left-style", P_BORDER_LEFT_STYLE},
    {"border-left-width", P_BORDER_LEFT_WIDTH},
    {"border-right", P_BORDER_RIGHT},
    {"border-right-color", P_BORDER_RIGHT_COLOR},
    {"border-right-style", P_BORDER_RIGHT_STYLE},
    {"border-right-width", P_BORDER_RIGHT_WIDTH},
    {"border-spacing", P_BORDER_SPACING},
    {"border-style", P_BORDER_STYLE},
    {"border-top", P_BORDER_TOP},
    {"border-top-color", P_BORDER_TOP_COLOR},
    {"border-top-style", P_BORDER_TOP_STYLE},
    {"border-top-width", P_BORDER_TOP_WIDTH},
    {"border-width", P_BORDER_WIDTH},
    {"bottom", P_BOTTOM},
    {"box-sizing", P_BOX_SIZING},
    {"caption-side", P_CAPTION_SIDE},
    {"clear", P_CLEAR},
    {"color", P_COLOR},
    {"column-gap", P_COLUMN_GAP},
    {"content", P_CONTENT},
    {"display", P_DISPLAY},
    {"flex", P_FLEX},
    {"flex-basis", P_FLEX_BASIS},
    {"flex-direction", P_FLEX_DIRECTION},
    {"flex-flow", P_FLEX_FLOW},
    {"flex-grow", P_FLEX_GROW},
    {"flex-shrink", P_FLEX_SHRINK},
    {"flex-wrap", P_FLEX_WRAP},
    {"float", P_FLOAT},
    {"font", P_FONT},
    {"font-family", P_FONT_FAMILY},
    {"font-size", P_FONT_SIZE},
    {"font-style", P_FONT_STYLE},
    {"font-variant", P_FONT_VARIANT},
    {"font-variant-caps", P_FONT_VARIANT},
    {"font-weight", P_FONT_WEIGHT},
    {"gap", P_GAP},
    {"grid-column-gap", P_COLUMN_GAP},
    {"grid-gap", P_GAP},
    {"grid-row-gap", P_ROW_GAP},
    {"height", P_HEIGHT},
    {"inline-size", P_WIDTH},
    {"inset", P_INSET},
    {"inset-block", P_INSET_BLOCK},
    {"inset-block-end", P_BOTTOM},
    {"inset-block-start", P_TOP},
    {"inset-inline", P_INSET_INLINE},
    {"inset-inline-end", P_RIGHT},
    {"inset-inline-start", P_LEFT},
    {"justify-content", P_JUSTIFY_CONTENT},
    {"left", P_LEFT},
    {"letter-spacing", P_LETTER_SPACING},
    {"line-height", P_LINE_HEIGHT},
    {"list-style", P_LIST_STYLE},
    {"list-style-position", P_LIST_STYLE_POSITION},
    {"list-style-type", P_LIST_STYLE_TYPE},
    {"margin", P_MARGIN},
    {"margin-block", P_MARGIN_BLOCK},
    {"margin-block-end", P_MARGIN_BOTTOM},
    {"margin-block-start", P_MARGIN_TOP},
    {"margin-bottom", P_MARGIN_BOTTOM},
    {"margin-inline", P_MARGIN_INLINE},
    {"margin-inline-end", P_MARGIN_RIGHT},
    {"margin-inline-start", P_MARGIN_LEFT},
    {"margin-left", P_MARGIN_LEFT},
    {"margin-right", P_MARGIN_RIGHT},
    {"margin-top", P_MARGIN_TOP},
    {"max-block-size", P_MAX_HEIGHT},
    {"max-height", P_MAX_HEIGHT},
    {"max-inline-size", P_MAX_WIDTH},
    {"max-width", P_MAX_WIDTH},
    {"min-block-size", P_MIN_HEIGHT},
    {"min-height", P_MIN_HEIGHT},
    {"min-inline-size", P_MIN_WIDTH},
    {"min-width", P_MIN_WIDTH},
    {"opacity", P_OPACITY},
    {"backdrop-filter", P_BACKDROP_FILTER},
    {"-webkit-backdrop-filter", P_BACKDROP_FILTER},
    {"z-index", P_Z_INDEX},
    {"fill", P_FILL},
    {"fill-opacity", P_FILL_OPACITY},
    {"fill-rule", P_FILL_RULE},
    {"stroke", P_STROKE},
    {"stroke-linecap", P_STROKE_LINECAP},
    {"stroke-linejoin", P_STROKE_LINEJOIN},
    {"stroke-opacity", P_STROKE_OPACITY},
    {"stroke-width", P_STROKE_WIDTH},
    {"mask", P_MASK},
    {"mask-image", P_MASK_IMAGE},
    {"mask-size", P_MASK_SIZE},
    {"mask-position", P_MASK_POSITION},
    {"mask-repeat", P_MASK_REPEAT},
    {"-webkit-mask", P_MASK},
    {"-webkit-mask-image", P_MASK_IMAGE},
    {"-webkit-mask-size", P_MASK_SIZE},
    {"-webkit-mask-position", P_MASK_POSITION},
    {"-webkit-mask-repeat", P_MASK_REPEAT},
    {"order", P_ORDER},
    {"overflow", P_OVERFLOW},
    {"overflow-wrap", P_OVERFLOW_WRAP},
    {"overflow-x", P_OVERFLOW_X},
    {"overflow-y", P_OVERFLOW_Y},
    {"padding", P_PADDING},
    {"padding-block", P_PADDING_BLOCK},
    {"padding-block-end", P_PADDING_BOTTOM},
    {"padding-block-start", P_PADDING_TOP},
    {"padding-bottom", P_PADDING_BOTTOM},
    {"padding-inline", P_PADDING_INLINE},
    {"padding-inline-end", P_PADDING_RIGHT},
    {"padding-inline-start", P_PADDING_LEFT},
    {"padding-left", P_PADDING_LEFT},
    {"padding-right", P_PADDING_RIGHT},
    {"padding-top", P_PADDING_TOP},
    {"position", P_POSITION},
    {"right", P_RIGHT},
    {"row-gap", P_ROW_GAP},
    {"table-layout", P_TABLE_LAYOUT},
    {"text-align", P_TEXT_ALIGN},
    {"text-decoration", P_TEXT_DECORATION},
    {"text-decoration-color", P_TEXT_DECORATION_COLOR},
    {"text-decoration-line", P_TEXT_DECORATION_LINE},
    {"text-indent", P_TEXT_INDENT},
    {"text-transform", P_TEXT_TRANSFORM},
    {"top", P_TOP},
    {"vertical-align", P_VERTICAL_ALIGN},
    {"visibility", P_VISIBILITY},
    {"pointer-events", P_POINTER_EVENTS},
    {"white-space", P_WHITE_SPACE},
    {"width", P_WIDTH},
    {"word-break", P_WORD_BREAK},
    {"word-wrap", P_OVERFLOW_WRAP},
    {"transform", P_TRANSFORM},
    {"transform-origin", P_TRANSFORM_ORIGIN},
    {"animation", P_ANIMATION},
    {"animation-name", P_ANIMATION_NAME},
    {"animation-duration", P_ANIMATION_DURATION},
    {"animation-timing-function", P_ANIMATION_TIMING_FUNCTION},
    {"animation-delay", P_ANIMATION_DELAY},
    {"animation-iteration-count", P_ANIMATION_ITERATION_COUNT},
    {"animation-direction", P_ANIMATION_DIRECTION},
    {"animation-fill-mode", P_ANIMATION_FILL_MODE},
    {"animation-play-state", P_ANIMATION_PLAY_STATE},
    {"transition", P_TRANSITION},
    {"transition-property", P_TRANSITION_PROPERTY},
    {"transition-duration", P_TRANSITION_DURATION},
    {"transition-timing-function", P_TRANSITION_TIMING_FUNCTION},
    {"transition-delay", P_TRANSITION_DELAY},
    {"-webkit-transform", P_TRANSFORM},
    {"-webkit-transform-origin", P_TRANSFORM_ORIGIN},
    {"-webkit-animation", P_ANIMATION},
    {"-webkit-animation-name", P_ANIMATION_NAME},
    {"-webkit-animation-duration", P_ANIMATION_DURATION},
    {"-webkit-animation-timing-function", P_ANIMATION_TIMING_FUNCTION},
    {"-webkit-animation-delay", P_ANIMATION_DELAY},
    {"-webkit-animation-iteration-count", P_ANIMATION_ITERATION_COUNT},
    {"-webkit-animation-direction", P_ANIMATION_DIRECTION},
    {"-webkit-animation-fill-mode", P_ANIMATION_FILL_MODE},
    {"-webkit-animation-play-state", P_ANIMATION_PLAY_STATE},
    {"-webkit-transition", P_TRANSITION},
    {"-webkit-transition-property", P_TRANSITION_PROPERTY},
    {"-webkit-transition-duration", P_TRANSITION_DURATION},
    {"-webkit-transition-timing-function", P_TRANSITION_TIMING_FUNCTION},
    {"-webkit-transition-delay", P_TRANSITION_DELAY},
    {"-ms-transform", P_TRANSFORM},
    {"-ms-transform-origin", P_TRANSFORM_ORIGIN},
    {"-moz-transform", P_TRANSFORM},
    {"-moz-transition", P_TRANSITION},
    {"-moz-animation", P_ANIMATION},
    {"-o-transition", P_TRANSITION},
};

#define PROPERTY_COUNT (sizeof(property_names) / sizeof(property_names[0]))

/* The longhands of each shorthand. */
static const uint8_t shorthands[][LONGHAND_LIMIT + 1] = {
    [P_MARGIN - P_LONGHANDS] = {4, P_MARGIN_TOP, P_MARGIN_RIGHT, P_MARGIN_BOTTOM, P_MARGIN_LEFT},
    [P_PADDING - P_LONGHANDS] = {4, P_PADDING_TOP, P_PADDING_RIGHT, P_PADDING_BOTTOM,
                                 P_PADDING_LEFT},
    [P_INSET - P_LONGHANDS] = {4, P_TOP, P_RIGHT, P_BOTTOM, P_LEFT},
    [P_BORDER - P_LONGHANDS] = {12, P_BORDER_TOP_WIDTH, P_BORDER_RIGHT_WIDTH, P_BORDER_BOTTOM_WIDTH,
                                P_BORDER_LEFT_WIDTH, P_BORDER_TOP_STYLE, P_BORDER_RIGHT_STYLE,
                                P_BORDER_BOTTOM_STYLE, P_BORDER_LEFT_STYLE, P_BORDER_TOP_COLOR,
                                P_BORDER_RIGHT_COLOR, P_BORDER_BOTTOM_COLOR, P_BORDER_LEFT_COLOR},
    [P_BORDER_TOP - P_LONGHANDS] = {3, P_BORDER_TOP_WIDTH, P_BORDER_TOP_STYLE, P_BORDER_TOP_COLOR},
    [P_BORDER_RIGHT - P_LONGHANDS] = {3, P_BORDER_RIGHT_WIDTH, P_BORDER_RIGHT_STYLE,
                                      P_BORDER_RIGHT_COLOR},
    [P_BORDER_BOTTOM - P_LONGHANDS] = {3, P_BORDER_BOTTOM_WIDTH, P_BORDER_BOTTOM_STYLE,
                                       P_BORDER_BOTTOM_COLOR},
    [P_BORDER_LEFT - P_LONGHANDS] = {3, P_BORDER_LEFT_WIDTH, P_BORDER_LEFT_STYLE,
                                     P_BORDER_LEFT_COLOR},
    [P_BORDER_WIDTH - P_LONGHANDS] = {4, P_BORDER_TOP_WIDTH, P_BORDER_RIGHT_WIDTH,
                                      P_BORDER_BOTTOM_WIDTH, P_BORDER_LEFT_WIDTH},
    [P_BORDER_STYLE - P_LONGHANDS] = {4, P_BORDER_TOP_STYLE, P_BORDER_RIGHT_STYLE,
                                      P_BORDER_BOTTOM_STYLE, P_BORDER_LEFT_STYLE},
    [P_BORDER_COLOR - P_LONGHANDS] = {4, P_BORDER_TOP_COLOR, P_BORDER_RIGHT_COLOR,
                                      P_BORDER_BOTTOM_COLOR, P_BORDER_LEFT_COLOR},
    [P_BORDER_INLINE - P_LONGHANDS] = {6, P_BORDER_LEFT_WIDTH, P_BORDER_RIGHT_WIDTH,
                                       P_BORDER_LEFT_STYLE, P_BORDER_RIGHT_STYLE,
                                       P_BORDER_LEFT_COLOR, P_BORDER_RIGHT_COLOR},
    [P_BORDER_BLOCK - P_LONGHANDS] = {6, P_BORDER_TOP_WIDTH, P_BORDER_BOTTOM_WIDTH,
                                      P_BORDER_TOP_STYLE, P_BORDER_BOTTOM_STYLE, P_BORDER_TOP_COLOR,
                                      P_BORDER_BOTTOM_COLOR},
    [P_MARGIN_INLINE - P_LONGHANDS] = {2, P_MARGIN_LEFT, P_MARGIN_RIGHT},
    [P_MARGIN_BLOCK - P_LONGHANDS] = {2, P_MARGIN_TOP, P_MARGIN_BOTTOM},
    [P_PADDING_INLINE - P_LONGHANDS] = {2, P_PADDING_LEFT, P_PADDING_RIGHT},
    [P_PADDING_BLOCK - P_LONGHANDS] = {2, P_PADDING_TOP, P_PADDING_BOTTOM},
    [P_INSET_INLINE - P_LONGHANDS] = {2, P_LEFT, P_RIGHT},
    [P_INSET_BLOCK - P_LONGHANDS] = {2, P_TOP, P_BOTTOM},
    [P_BACKGROUND - P_LONGHANDS] = {6, P_BACKGROUND_COLOR, P_BACKGROUND_IMAGE, P_BACKGROUND_SIZE,
                                    P_BACKGROUND_POSITION_X, P_BACKGROUND_POSITION_Y,
                                    P_BACKGROUND_REPEAT},
    [P_MASK - P_LONGHANDS] = {4, P_MASK_IMAGE, P_MASK_SIZE, P_MASK_POSITION, P_MASK_REPEAT},
    [P_BACKGROUND_POSITION - P_LONGHANDS] = {2, P_BACKGROUND_POSITION_X, P_BACKGROUND_POSITION_Y},
    [P_BORDER_RADIUS - P_LONGHANDS] = {4, P_BORDER_TOP_LEFT_RADIUS, P_BORDER_TOP_RIGHT_RADIUS,
                                       P_BORDER_BOTTOM_RIGHT_RADIUS, P_BORDER_BOTTOM_LEFT_RADIUS},
    [P_OUTLINE - P_LONGHANDS] = {3, P_OUTLINE_WIDTH, P_OUTLINE_STYLE, P_OUTLINE_COLOR},
    [P_GRID_TEMPLATE - P_LONGHANDS] = {3, P_GRID_TEMPLATE_ROWS, P_GRID_TEMPLATE_COLUMNS,
                                       P_GRID_TEMPLATE_AREAS},
    [P_GRID - P_LONGHANDS] = {6, P_GRID_TEMPLATE_ROWS, P_GRID_TEMPLATE_COLUMNS,
                              P_GRID_TEMPLATE_AREAS, P_GRID_AUTO_ROWS, P_GRID_AUTO_COLUMNS,
                              P_GRID_AUTO_FLOW},
    [P_GRID_ROW - P_LONGHANDS] = {2, P_GRID_ROW_START, P_GRID_ROW_END},
    [P_GRID_COLUMN - P_LONGHANDS] = {2, P_GRID_COLUMN_START, P_GRID_COLUMN_END},
    [P_GRID_AREA - P_LONGHANDS] = {4, P_GRID_ROW_START, P_GRID_COLUMN_START, P_GRID_ROW_END,
                                   P_GRID_COLUMN_END},
    [P_PLACE_ITEMS - P_LONGHANDS] = {2, P_ALIGN_ITEMS, P_JUSTIFY_ITEMS},
    [P_PLACE_SELF - P_LONGHANDS] = {2, P_ALIGN_SELF, P_JUSTIFY_SELF},
    [P_PLACE_CONTENT - P_LONGHANDS] = {2, P_ALIGN_CONTENT, P_JUSTIFY_CONTENT},
    [P_FONT - P_LONGHANDS] = {6, P_FONT_STYLE, P_FONT_VARIANT, P_FONT_WEIGHT, P_FONT_SIZE,
                              P_LINE_HEIGHT, P_FONT_FAMILY},
    [P_LIST_STYLE - P_LONGHANDS] = {2, P_LIST_STYLE_TYPE, P_LIST_STYLE_POSITION},
    [P_FLEX - P_LONGHANDS] = {3, P_FLEX_GROW, P_FLEX_SHRINK, P_FLEX_BASIS},
    [P_FLEX_FLOW - P_LONGHANDS] = {2, P_FLEX_DIRECTION, P_FLEX_WRAP},
    [P_GAP - P_LONGHANDS] = {2, P_ROW_GAP, P_COLUMN_GAP},
    [P_OVERFLOW - P_LONGHANDS] = {2, P_OVERFLOW_X, P_OVERFLOW_Y},
    [P_TEXT_DECORATION - P_LONGHANDS] = {2, P_TEXT_DECORATION_LINE, P_TEXT_DECORATION_COLOR},
    [P_ANIMATION - P_LONGHANDS] = {8, P_ANIMATION_NAME, P_ANIMATION_DURATION,
                                   P_ANIMATION_TIMING_FUNCTION, P_ANIMATION_DELAY,
                                   P_ANIMATION_ITERATION_COUNT, P_ANIMATION_DIRECTION,
                                   P_ANIMATION_FILL_MODE, P_ANIMATION_PLAY_STATE},
    [P_TRANSITION - P_LONGHANDS] = {4, P_TRANSITION_PROPERTY, P_TRANSITION_DURATION,
                                    P_TRANSITION_TIMING_FUNCTION, P_TRANSITION_DELAY},
};

static bool inherited(unsigned id)
{
    switch (id)
    {
    case P_COLOR:
    case P_FONT_FAMILY:
    case P_FONT_SIZE:
    case P_FONT_WEIGHT:
    case P_FONT_STYLE:
    case P_FONT_VARIANT:
    case P_LINE_HEIGHT:
    case P_TEXT_ALIGN:
    case P_TEXT_TRANSFORM:
    case P_TEXT_INDENT:
    case P_WHITE_SPACE:
    case P_VISIBILITY:
    case P_POINTER_EVENTS:
    case P_LIST_STYLE_TYPE:
    case P_LIST_STYLE_POSITION:
    case P_BORDER_COLLAPSE:
    case P_BORDER_SPACING:
    case P_CAPTION_SIDE:
    case P_LETTER_SPACING:
    case P_OVERFLOW_WRAP:
    case P_WORD_BREAK:
    case P_TEXT_SHADOW:
    case P_FILL:
    case P_STROKE:
    case P_STROKE_WIDTH:
    case P_FILL_RULE:
    case P_FILL_OPACITY:
    case P_STROKE_OPACITY:
    case P_STROKE_LINECAP:
    case P_STROKE_LINEJOIN:
        return true;
    default:
        return false;
    }
}

static bool font_property(unsigned id)
{
    return id == P_FONT || id == P_FONT_SIZE || id == P_FONT_FAMILY || id == P_FONT_WEIGHT ||
           id == P_FONT_STYLE || id == P_FONT_VARIANT || id == P_LINE_HEIGHT;
}

/* Sheets */

typedef struct
{
    const char *value;
    const char *name; /* custom properties: the atom of --name */
    uint32_t length;
    uint8_t property;
    bool important;
    bool uses_var;
} declaration_t;

typedef struct
{
    declaration_t *items;
    uint32_t count;
    uint8_t origin;
    const char *base; /* the address of the sheet, for url(); 0 for the page */
} block_t;

enum
{
    S_ID,
    S_CLASS,
    S_TAG,
    S_ATTRIBUTE,
    S_FIRST_CHILD,
    S_LAST_CHILD,
    S_ONLY_CHILD,
    S_NTH_CHILD,
    S_NTH_LAST_CHILD,
    S_FIRST_OF_TYPE,
    S_LAST_OF_TYPE,
    S_ONLY_OF_TYPE,
    S_NTH_OF_TYPE,
    S_NTH_LAST_OF_TYPE,
    S_NOT,
    S_IS,
    S_ROOT,
    S_EMPTY,
    S_LINK,
    S_CHECKED,
    S_DISABLED,
    S_ENABLED,
    S_LANG,
    S_PLACEHOLDER_SHOWN,
    S_HOVER,
    S_ACTIVE,
    S_FOCUS,
    S_FOCUS_WITHIN,
    S_TARGET,
    S_TARGET_WITHIN,
    S_REQUIRED,
    S_OPTIONAL,
    S_READ_ONLY,
    S_READ_WRITE,
    S_OPEN,
    S_POPOVER_OPEN, /* a popover shown by showPopover (DOM.JS marks it data-popover-open) */
    S_FORM_CONTROL, /* :valid and :in-range: true of every form control */
    S_DEFINED,
    S_HOST,         /* :host, matching the host of the shadow tree whose rules are matched */
    S_HOST_FN,      /* :host(list) */
    S_HOST_CONTEXT, /* :host-context(list) */
    S_NEVER
};

enum
{
    MATCH_EXISTS,
    MATCH_EQUAL,
    MATCH_WORD,   /* ~= */
    MATCH_DASH,   /* |= */
    MATCH_PREFIX, /* ^= */
    MATCH_SUFFIX, /* $= */
    MATCH_PART    /* *= */
};

enum
{
    COMBINE_NONE,
    COMBINE_DESCENDANT,
    COMBINE_CHILD,
    COMBINE_NEXT,
    COMBINE_SIBLING
};

enum
{
    PSEUDO_NONE,
    PSEUDO_BEFORE,
    PSEUDO_AFTER
};

typedef struct complex complex_t;

typedef struct simple
{
    uint8_t kind;
    uint8_t match;
    bool nocase;
    const char *name;
    const char *value;
    uint32_t value_length;
    int32_t a;
    int32_t b;
    complex_t *list;
    struct simple *next;
} simple_t;

typedef struct compound
{
    simple_t *first;
    uint8_t combinator; /* how the compound on the left relates to this one */
    struct compound *left;
} compound_t;

struct complex
{
    compound_t *right;
    uint32_t specificity;
    uint8_t pseudo;
    complex_t *next;
    uint16_t ancestors[4]; /* places in the filter of ancestors that must match, plus 1; 0 ends */
    /* slot::slotted(list): right matches the slot, slotted the elements it shows */
    complex_t *slotted;
    /* host::part(name):state: right matches the host, part_state the part */
    const char *part;
    compound_t *part_state;
};

typedef struct rule
{
    complex_t *selector;
    block_t *block;
    uint32_t order;
    uint16_t scope; /* SCOPE_DOCUMENT, or the sheets of shadow trees it came with */
    struct rule *next;
} rule_t;

typedef struct
{
    const char *key;
    rule_t *rules;
    uint32_t count;
} bucket_t;

struct custom
{
    uint32_t capacity; /* a power of two */
    uint32_t count;
    struct
    {
        const char *name;
        const char *value;
        uint32_t length;
    } items[];
};

typedef struct
{
    const char *name;
    uint32_t rgb;
} named_color_t;

typedef struct
{
    const char *name;
    uint8_t family;
} font_name_t;

static named_color_t *colors;
static uint32_t color_count;
static font_name_t *font_names;
static uint32_t font_name_count;
static bool names_sorted;

static css_media_t media;
static const node_t *state_hover, *state_active, *state_focus, *state_target;
static bucket_t *index_ids;
static bucket_t *index_classes;
static bucket_t *index_tags;
static rule_t *universal;
/* Rules for the hosts of shadow trees (:host), for what slots show (::slotted) and for the
   parts of shadow trees (::part) */
static rule_t *host_rules, *slotted_rules, *part_rules;
static uint16_t sheet_scope; /* of the sheet being read */
static uint32_t rule_order;
static const char *imports[16];
static const char *sheet_base; /* of the sheet being read */
static unsigned import_count;
static style_t initial;
static int32_t root_font;

/* Atoms the matching uses */
static const char *a_href, *a_type, *a_lang, *a_style, *a_placeholder, *a_value, *a_disabled,
    *a_class, *a_id, *a_part, *a_exportparts;

/* While rules of a shadow tree are matched: its host, which only :host matches there */
static const node_t *match_host;

/* Text helpers */

static bool word_is(const char *text, uint32_t length, const char *word)
{
    return same_nocase(text, length, word);
}

static int compare_text(const char *a, uint32_t length, const char *b)
{
    for (uint32_t i = 0; i < length; ++i)
    {
        int c = (uint8_t)ascii_lower(a[i]) - (uint8_t)b[i];
        if (c || !b[i])
            return c ? c : 1;
    }
    return b[length] ? -1 : 0;
}

/* Persistent tables */

static uint32_t count_lines(const char *text, uint32_t size)
{
    uint32_t lines = 1;
    for (uint32_t i = 0; i < size; ++i)
        lines += text[i] == '\n';
    return lines;
}

static uint32_t hex_value(const char *p, unsigned digits)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < digits; ++i)
    {
        char c = ascii_lower(p[i]);
        value = value << 4 | (uint32_t)(c >= 'a' ? c - 'a' + 10 : c - '0');
    }
    return value;
}

static bool hex_digits(const char *p, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i)
    {
        char c = ascii_lower(p[i]);
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

void css_set_colors(const char *text, uint32_t size)
{
    uint32_t lines = count_lines(text, size);
    heap_free(colors);
    colors = heap_alloc(lines * sizeof(named_color_t) + size + 1);
    color_count = 0;
    if (!colors)
        return;
    char *copy = (char *)(colors + lines);
    memcpy(copy, text, size);
    copy[size] = '\0';
    for (char *p = copy; *p;)
    {
        char *line = p;
        while (*p && *p != '\n')
            ++p;
        char *next = *p ? p + 1 : p;
        *p = '\0';
        char *space = line;
        while (*space && *space != ' ')
            ++space;
        if (*line != '#' && *space == ' ' && text_size(space + 1) >= 6 && hex_digits(space + 1, 6))
        {
            *space = '\0';
            for (char *c = line; *c; ++c)
                *c = ascii_lower(*c);
            colors[color_count].name = line;
            colors[color_count++].rgb = hex_value(space + 1, 6);
        }
        p = next;
    }
    names_sorted = false;
}

void css_set_font_names(const char *text, uint32_t size)
{
    uint32_t lines = count_lines(text, size);
    heap_free(font_names);
    font_names = heap_alloc(lines * sizeof(font_name_t) + size + 1);
    font_name_count = 0;
    if (!font_names)
        return;
    char *copy = (char *)(font_names + lines);
    memcpy(copy, text, size);
    copy[size] = '\0';
    for (char *p = copy; *p;)
    {
        char *line = p;
        while (*p && *p != '\n')
            ++p;
        char *next = *p ? p + 1 : p;
        *p = '\0';
        while (p > line && is_space(p[-1]))
            *--p = '\0';
        char *space = line;
        while (*space && *space != ' ')
            ++space;
        if (*line != '#' && *space == ' ')
        {
            *space = '\0';
            uint8_t family = word_is(line, text_size(line), "serif")  ? FAMILY_SERIF
                             : word_is(line, text_size(line), "mono") ? FAMILY_MONO
                             : word_is(line, text_size(line), "ui")   ? FAMILY_UI
                                                                      : FAMILY_SANS;
            char *name = space + 1;
            for (char *c = name; *c; ++c)
                *c = ascii_lower(*c);
            font_names[font_name_count].name = name;
            font_names[font_name_count++].family = family;
        }
        p = next;
    }
}

static int strcmp_simple(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return (uint8_t)*a - (uint8_t)*b;
}

static void sort_names(void)
{
    if (names_sorted)
        return;
    for (uint32_t i = 1; i < PROPERTY_COUNT; ++i)
        for (uint32_t j = i;
             j && strcmp_simple(property_names[j - 1].name, property_names[j].name) > 0; --j)
        {
            property_name_t t = property_names[j];
            property_names[j] = property_names[j - 1];
            property_names[j - 1] = t;
        }
    /* Shell sort of the colors, which may come in any order. */
    for (uint32_t gap = color_count / 2; gap; gap /= 2)
        for (uint32_t i = gap; i < color_count; ++i)
            for (uint32_t j = i;
                 j >= gap && strcmp_simple(colors[j - gap].name, colors[j].name) > 0; j -= gap)
            {
                named_color_t t = colors[j];
                colors[j] = colors[j - gap];
                colors[j - gap] = t;
            }
    names_sorted = true;
}

static int find_property(const char *name, uint32_t length)
{
    uint32_t low = 0, high = PROPERTY_COUNT;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        int order = compare_text(name, length, property_names[middle].name);
        if (!order)
            return property_names[middle].id;
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return -1;
}

static bool find_color(const char *name, uint32_t length, uint32_t *rgb)
{
    uint32_t low = 0, high = color_count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        int order = compare_text(name, length, colors[middle].name);
        if (!order)
        {
            *rgb = colors[middle].rgb;
            return true;
        }
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return false;
}

/* Values */

enum
{
    TK_END,
    TK_IDENT,
    TK_NUMBER,
    TK_PERCENT,
    TK_DIMENSION,
    TK_HASH,
    TK_STRING,
    TK_FUNCTION, /* also a bare ( ), with no name */
    TK_COMMA,
    TK_SLASH,
    TK_DELIM
};

typedef struct
{
    uint8_t type;
    char delim;
    int32_t number; /* thousandths */
    const char *raw; /* numbers: where they start in the sheet, for integers beyond thousandths */
    const char *text;
    uint32_t length;
    const char *args;
    uint32_t args_length;
} token_t;

static bool ident_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (uint8_t)c >= 0x80 ||
           c == '\\';
}

static bool ident_char(char c)
{
    return ident_start(c) || (c >= '0' && c <= '9') || c == '-';
}

static const char *skip_comment(const char *p, const char *end)
{
    for (p += 2; p + 1 < end && !(p[0] == '*' && p[1] == '/'); ++p)
        ;
    return p + 1 < end ? p + 2 : end;
}

static const char *skip_blank(const char *p, const char *end)
{
    for (;;)
    {
        while (p < end && is_space(*p))
            ++p;
        if (p + 1 < end && p[0] == '/' && p[1] == '*')
        {
            p = skip_comment(p, end);
            continue;
        }
        return p;
    }
}

static const char *skip_string(const char *p, const char *end)
{
    char quote = *p++;
    while (p < end && *p != quote && *p != '\n')
        p += *p == '\\' && p + 1 < end ? 2 : 1;
    return p < end ? p + 1 : end;
}

/* The length of what is inside a string from open (its quote) to after, which skip_string
   gave: without the closing quote (or the newline that ended it), and 0 for a string cut off
   at once, such as [a="] */
static uint32_t string_inside(const char *open, const char *after)
{
    long inside = (long)(after - open) - 1;
    if (inside > 0 && (after[-1] == *open || after[-1] == '\n'))
        --inside;
    return inside > 0 ? (uint32_t)inside : 0;
}

/* Past the bracket that closes the one before p; strings and comments may hold brackets. */
static const char *skip_nested(const char *p, const char *end, char open, char close)
{
    int depth = 1;
    while (p < end)
    {
        char c = *p;
        if (c == '"' || c == '\'')
            p = skip_string(p, end);
        else if (c == '/' && p + 1 < end && p[1] == '*')
            p = skip_comment(p, end);
        else if (c == '\\')
            p += 2;
        else
        {
            ++p;
            if (c == open)
                ++depth;
            else if (c == close && !--depth)
                return p;
        }
    }
    return end;
}

static const char *read_ident(const char *p, const char *end)
{
    while (p < end && ident_char(*p))
        p += *p == '\\' && p + 1 < end ? 2 : 1;
    return p;
}

static unsigned tokenize(const char *p, const char *end, token_t *tokens, unsigned limit)
{
    unsigned count = 0;
    for (;;)
    {
        p = skip_blank(p, end);
        if (p >= end || count == limit)
            return count;
        token_t *t = &tokens[count++];
        *t = (token_t){0};
        char c = *p;
        if (c == ',' || c == '/')
        {
            t->type = c == ',' ? TK_COMMA : TK_SLASH;
            ++p;
        }
        else if (c == '"' || c == '\'')
        {
            const char *start = p;
            p = skip_string(p, end);
            t->type = TK_STRING;
            t->text = start + 1;
            t->length = (uint32_t)(p - start - 2 >= 0 ? p - start - 2 : 0);
            if (p == end && (end[-1] != *start || end - 1 == start))
                t->length = (uint32_t)(end - start - 1);
        }
        else if (c == '#')
        {
            const char *start = ++p;
            p = read_ident(p, end);
            t->type = TK_HASH;
            t->text = start;
            t->length = (uint32_t)(p - start);
        }
        else if ((c >= '0' && c <= '9') ||
                 (c == '.' && p + 1 < end && p[1] >= '0' && p[1] <= '9') ||
                 ((c == '-' || c == '+') && p + 1 < end &&
                  ((p[1] >= '0' && p[1] <= '9') ||
                   (p[1] == '.' && p + 2 < end && p[2] >= '0' && p[2] <= '9'))))
        {
            t->raw = p;
            if (!parse_thousandths(&p, end, &t->number))
            {
                t->type = TK_DELIM;
                t->delim = *p++;
                continue;
            }
            if (p < end && *p == '%')
            {
                t->type = TK_PERCENT;
                ++p;
            }
            else if (p < end && ident_start(*p))
            {
                const char *start = p;
                p = read_ident(p, end);
                t->type = TK_DIMENSION;
                t->text = start;
                t->length = (uint32_t)(p - start);
            }
            else
                t->type = TK_NUMBER;
        }
        else if (ident_start(c) || (c == '-' && p + 1 < end && (ident_start(p[1]) || p[1] == '-')))
        {
            const char *start = p;
            p = read_ident(p + 1, end);
            t->text = start;
            t->length = (uint32_t)(p - start);
            if (p < end && *p == '(')
            {
                const char *args = ++p;
                p = skip_nested(p, end, '(', ')');
                t->type = TK_FUNCTION;
                t->args = args;
                t->args_length = (uint32_t)(p - args - (p[-1] == ')' ? 1 : 0));
            }
            else
                t->type = TK_IDENT;
        }
        else if (c == '(')
        {
            const char *args = ++p;
            p = skip_nested(p, end, '(', ')');
            t->type = TK_FUNCTION;
            t->text = args;
            t->length = 0;
            t->args = args;
            t->args_length = (uint32_t)(p - args - (p[-1] == ')' ? 1 : 0));
        }
        else
        {
            t->type = TK_DELIM;
            t->delim = c;
            ++p;
        }
    }
}

static bool is_word(const token_t *t, const char *word)
{
    return t->type == TK_IDENT && word_is(t->text, t->length, word);
}

static int keyword(const token_t *t, const char *const *words)
{
    if (t->type != TK_IDENT)
        return -1;
    for (int i = 0; words[i]; ++i)
        if (word_is(t->text, t->length, words[i]))
            return i;
    return -1;
}

/* Lengths in 1/64 device pixel */

/* Where a declaration comes from, from the weakest: the cascade sorts by it first. */
enum
{
    LEVEL_UA,
    LEVEL_HINT,
    LEVEL_AUTHOR,
    LEVEL_INLINE
};

typedef struct
{
    style_t *style;
    const style_t *parent;
    const node_t *node;
    bool for_font_size; /* em and % refer to the parent's font size */
    bool validate;      /* only tell whether the value parses */
    bool current_border[4];
    bool current_decoration;
    bool current_outline;
    const char *base; /* of the block applied */
    bool masked;      /* a mask image, which is not drawn: neither is the background it shapes */
    bool svg_owned;   /* style->svg is this style's own copy */
    uint8_t overflow[2];
    uint8_t level; /* of the declaration applied, for revert */
    uint8_t pseudo;
} context_t;

static int32_t scale(int32_t n, int32_t multiply, int32_t divide)
{
    return n / divide * multiply + n % divide * multiply / divide;
}

static int32_t limit(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : value > high ? high : value;
}

static int32_t px_to_device64(int32_t thousandths)
{
    return scale(scale(limit(thousandths, -100000000, 100000000), 64, 1000), media.zoom, 100);
}

static int32_t em_size(const context_t *c)
{
    return c->for_font_size ? c->parent->font_size : c->style->font_size;
}

/* A dimension in 1/64 device pixel; false for units that are not lengths. */
static bool unit_value(const context_t *c, int32_t n, const char *unit, uint32_t length,
                       int32_t *out)
{
    n = limit(n, -10000000, 10000000);
    if (word_is(unit, length, "px"))
        *out = px_to_device64(n);
    else if (word_is(unit, length, "em"))
        *out = scale(n, em_size(c), 1000);
    else if (word_is(unit, length, "rem"))
        *out = scale(n, root_font ? root_font : initial.font_size, 1000);
    else if (word_is(unit, length, "ex") || word_is(unit, length, "ch") ||
             word_is(unit, length, "cap"))
        *out = scale(n, em_size(c), 2000);
    else if (word_is(unit, length, "lh"))
        *out = scale(n, em_size(c) * 6 / 5, 1000);
    else if (word_is(unit, length, "pt"))
        *out = px_to_device64(scale(n, 4, 3));
    else if (word_is(unit, length, "pc"))
        *out = px_to_device64(n * 16);
    else if (word_is(unit, length, "in"))
        *out = px_to_device64(limit(n, -1000000, 1000000) * 96);
    else if (word_is(unit, length, "cm"))
        *out = px_to_device64(scale(n, 3780, 100));
    else if (word_is(unit, length, "mm"))
        *out = px_to_device64(scale(n, 378, 100));
    else if (word_is(unit, length, "q"))
        *out = px_to_device64(scale(n, 945, 1000));
    else if (word_is(unit, length, "vw") || word_is(unit, length, "svw") ||
             word_is(unit, length, "dvw") || word_is(unit, length, "lvw"))
        *out = scale(scale(n, media.width * media.zoom / 100, 1000), 64, 100);
    else if (word_is(unit, length, "vh") || word_is(unit, length, "svh") ||
             word_is(unit, length, "dvh") || word_is(unit, length, "lvh"))
        *out = scale(scale(n, media.height * media.zoom / 100, 1000), 64, 100);
    else if (word_is(unit, length, "vmin") || word_is(unit, length, "vmax"))
    {
        bool smaller = word_is(unit, length, "vmin");
        int32_t side = (media.width < media.height) == smaller ? media.width : media.height;
        *out = scale(scale(n, side * media.zoom / 100, 1000), 64, 100);
    }
    else
        return false;
    return true;
}

typedef struct
{
    int32_t px64;
    int32_t percent; /* hundredths */
    int32_t number;  /* thousandths */
    bool is_number;
} quantity_t;

static bool calc_sum(const context_t *c, const token_t *t, unsigned n, quantity_t *out);

static bool calc_function(const context_t *c, const token_t *t, quantity_t *out)
{
    token_t args[TOKEN_LIMIT];
    unsigned n = tokenize(t->args, t->args + t->args_length, args, TOKEN_LIMIT);
    if (!t->length || word_is(t->text, t->length, "calc") ||
        word_is(t->text, t->length, "-webkit-calc"))
        return calc_sum(c, args, n, out);
    bool is_min = word_is(t->text, t->length, "min"), is_max = word_is(t->text, t->length, "max");
    bool is_clamp = word_is(t->text, t->length, "clamp");
    if (!is_min && !is_max && !is_clamp)
        return false;
    quantity_t values[3];
    unsigned count = 0, start = 0;
    for (unsigned i = 0; i <= n; ++i)
        if (i == n || args[i].type == TK_COMMA)
        {
            if (count == 3 || !calc_sum(c, args + start, i - start, &values[count]))
                return false;
            ++count;
            start = i + 1;
        }
    if (!count || (is_clamp && count != 3))
        return false;
    /* Mixed percentages cannot be compared before layout; the first value stands. */
    quantity_t chosen = is_clamp ? values[1] : values[0];
    bool comparable = true;
    for (unsigned i = 0; i < count; ++i)
        comparable = comparable && values[i].percent == values[0].percent &&
                     values[i].is_number == values[0].is_number;
    if (comparable)
    {
        if (is_clamp)
        {
            if (chosen.px64 < values[0].px64 ||
                (chosen.is_number && chosen.number < values[0].number))
                chosen = values[0];
            if (chosen.px64 > values[2].px64 ||
                (chosen.is_number && chosen.number > values[2].number))
                chosen = values[2];
        }
        else
            for (unsigned i = 1; i < count; ++i)
            {
                bool smaller = values[i].is_number ? values[i].number < chosen.number
                                                   : values[i].px64 < chosen.px64;
                if (smaller == is_min && (values[i].is_number ? values[i].number != chosen.number
                                                              : values[i].px64 != chosen.px64))
                    chosen = values[i];
            }
    }
    *out = chosen;
    return true;
}

static bool calc_factor(const context_t *c, const token_t *t, quantity_t *out)
{
    *out = (quantity_t){0};
    switch (t->type)
    {
    case TK_NUMBER:
        out->number = t->number;
        out->is_number = true;
        return true;
    case TK_PERCENT:
        out->percent = t->number / 10;
        return true;
    case TK_DIMENSION:
        return unit_value(c, t->number, t->text, t->length, &out->px64);
    case TK_FUNCTION:
        return calc_function(c, t, out);
    default:
        return false;
    }
}

static bool calc_product(const context_t *c, const token_t *t, unsigned n, quantity_t *out)
{
    if (!n || !calc_factor(c, &t[0], out))
        return false;
    for (unsigned i = 1; i + 1 < n + 1; i += 2)
    {
        if (i + 1 >= n)
            return false;
        quantity_t right;
        if (!calc_factor(c, &t[i + 1], &right))
            return false;
        bool times = t[i].type == TK_DELIM && t[i].delim == '*';
        bool divide = t[i].type == TK_SLASH;
        if (!times && !divide)
            return false;
        if (divide)
        {
            if (!right.is_number || !right.number)
                return false;
            out->px64 = scale(out->px64, 1000, right.number);
            out->percent = scale(out->percent, 1000, right.number);
            out->number = scale(out->number, 1000, right.number);
            continue;
        }
        if (!out->is_number && !right.is_number)
            return false;
        quantity_t length = out->is_number ? right : *out;
        int32_t factor = out->is_number ? out->number : right.number;
        out->px64 = scale(length.px64, factor, 1000);
        out->percent = scale(length.percent, factor, 1000);
        out->number = scale(length.is_number ? length.number : 0, factor, 1000);
        out->is_number = length.is_number;
    }
    return true;
}

static bool calc_sum(const context_t *c, const token_t *t, unsigned n, quantity_t *out)
{
    unsigned start = 0;
    bool first = true;
    int sign = 1;
    *out = (quantity_t){0};
    for (unsigned i = 0; i <= n; ++i)
    {
        bool operator = i < n && t[i].type == TK_DELIM && (t[i].delim == '+' || t[i].delim == '-');
        if (i < n && !operator)
            continue;
        quantity_t part;
        if (!calc_product(c, t + start, i - start, &part))
            return false;
        if (first)
            *out = part;
        else
        {
            if (part.is_number != out->is_number)
                return false;
            out->px64 += sign * part.px64;
            out->percent += sign * part.percent;
            out->number += sign * part.number;
        }
        first = false;
        if (i < n)
            sign = t[i].delim == '-' ? -1 : 1;
        start = i + 1;
    }
    return true;
}

static int32_t round64(int32_t px64)
{
    return px64 >= 0 ? (px64 + 32) >> 6 : -((-px64 + 32) >> 6);
}

/* A length or percentage; unitless zero counts. */
static bool get_length(const context_t *c, const token_t *t, length_t *out, bool percent_allowed)
{
    *out = (length_t){0, 0, LENGTH_FIXED};
    if (t->type == TK_NUMBER && t->number == 0)
        return true;
    if (t->type == TK_PERCENT && percent_allowed)
    {
        out->percent = t->number / 10;
        return true;
    }
    quantity_t q;
    if (t->type == TK_DIMENSION || (t->type == TK_FUNCTION && t->length))
    {
        if (!calc_factor(c, t, &q) || q.is_number || (q.percent && !percent_allowed))
            return false;
        out->px = round64(q.px64);
        out->percent = q.percent;
        /* A border of a fraction of a pixel still shows. */
        if (!out->px && q.px64 > 0 && t->type == TK_DIMENSION)
            out->px = 1;
        return true;
    }
    return false;
}

static bool get_number(const context_t *c, const token_t *t, int32_t *out)
{
    if (t->type == TK_NUMBER)
    {
        *out = t->number;
        return true;
    }
    quantity_t q;
    if (t->type == TK_FUNCTION && t->length && calc_factor(c, t, &q) && q.is_number)
    {
        *out = q.number;
        return true;
    }
    return false;
}

/* Colors */

static int32_t channel(const token_t *t, int32_t full)
{
    if (t->type == TK_PERCENT)
        return limit(scale(t->number, full, 100000), 0, full);
    if (t->type == TK_NUMBER)
        return limit(t->number / 1000 + (t->number % 1000 >= 500), 0, full);
    if (is_word(t, "none"))
        return 0;
    return -1;
}

static int32_t hue_part(int32_t p, int32_t q, int32_t h) /* h in 0..3600 tenths of a degree */
{
    if (h < 0)
        h += 3600;
    if (h >= 3600)
        h -= 3600;
    if (h < 600)
        return p + (q - p) * h / 600;
    if (h < 1800)
        return q;
    if (h < 2400)
        return p + (q - p) * (2400 - h) / 600;
    return p;
}

static bool color_function(const token_t *t, uint32_t *out)
{
    token_t args[TOKEN_LIMIT];
    unsigned n = tokenize(t->args, t->args + t->args_length, args, TOKEN_LIMIT);
    token_t parts[4];
    unsigned count = 0;
    for (unsigned i = 0; i < n; ++i)
        if (args[i].type != TK_COMMA && args[i].type != TK_SLASH)
        {
            if (count == 4)
                return false;
            parts[count++] = args[i];
        }
    if (count < 3)
        return false;
    uint32_t alpha = 255;
    if (count == 4)
    {
        int32_t a = parts[3].type == TK_PERCENT  ? parts[3].number / 100
                    : parts[3].type == TK_NUMBER ? parts[3].number
                                                 : -1;
        if (a < 0 && !is_word(&parts[3], "none"))
            return false;
        alpha = (uint32_t)limit(scale(a < 0 ? 0 : a, 255, 1000), 0, 255);
    }
    if (word_is(t->text, t->length, "rgb") || word_is(t->text, t->length, "rgba"))
    {
        int32_t r = channel(&parts[0], 255), g = channel(&parts[1], 255),
                b = channel(&parts[2], 255);
        if (r < 0 || g < 0 || b < 0)
            return false;
        *out = alpha << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
        return true;
    }
    if (word_is(t->text, t->length, "hsl") || word_is(t->text, t->length, "hsla"))
    {
        int32_t h;
        if (parts[0].type == TK_NUMBER ||
            (parts[0].type == TK_DIMENSION && word_is(parts[0].text, parts[0].length, "deg")))
            h = parts[0].number / 100;
        else if (parts[0].type == TK_DIMENSION && word_is(parts[0].text, parts[0].length, "turn"))
            h = scale(parts[0].number, 3600, 1000);
        else
            return false;
        h %= 3600;
        int32_t s = parts[1].type == TK_PERCENT || parts[1].type == TK_NUMBER
                        ? limit(parts[1].number / 100, 0, 1000)
                        : -1;
        int32_t l = parts[2].type == TK_PERCENT || parts[2].type == TK_NUMBER
                        ? limit(parts[2].number / 100, 0, 1000)
                        : -1;
        if (s < 0 || l < 0)
            return false;
        /* In thousandths: q is the top of the channels, p the bottom. */
        int32_t q = l < 500 ? l * (1000 + s) / 1000 : l + s - l * s / 1000;
        int32_t p = 2 * l - q;
        int32_t r = hue_part(p, q, h + 1200), g = hue_part(p, q, h), b = hue_part(p, q, h - 1200);
        *out = alpha << 24 | (uint32_t)(r * 255 / 1000) << 16 | (uint32_t)(g * 255 / 1000) << 8 |
               (uint32_t)(b * 255 / 1000);
        return true;
    }
    return false;
}

static bool get_color(const context_t *c, const token_t *t, uint32_t *out, bool *current)
{
    if (current)
        *current = false;
    if (t->type == TK_HASH)
    {
        uint32_t n = t->length;
        if (!hex_digits(t->text, n))
            return false;
        if (n == 3 || n == 4)
        {
            uint32_t r = hex_value(t->text, 1), g = hex_value(t->text + 1, 1),
                     b = hex_value(t->text + 2, 1);
            uint32_t a = n == 4 ? hex_value(t->text + 3, 1) * 17 : 255;
            *out = a << 24 | r * 17 << 16 | g * 17 << 8 | b * 17;
            return true;
        }
        if (n == 6 || n == 8)
        {
            *out = (n == 8 ? hex_value(t->text + 6, 2) : 255u) << 24 | hex_value(t->text, 6);
            return true;
        }
        return false;
    }
    if (t->type == TK_IDENT)
    {
        uint32_t rgb;
        if (word_is(t->text, t->length, "transparent"))
            *out = 0;
        else if (word_is(t->text, t->length, "currentcolor"))
        {
            *out = c->style->color;
            if (current)
                *current = true;
        }
        else if (find_color(t->text, t->length, &rgb))
            *out = 0xFF000000u | rgb;
        else
            return false;
        return true;
    }
    if (t->type == TK_FUNCTION && t->length)
        return color_function(t, out);
    return false;
}

bool css_parse_color(const char *text, uint32_t length, uint32_t *color)
{
    token_t t[2];
    context_t c = {.style = &initial, .parent = &initial};
    sort_names();
    return tokenize(text, text + length, t, 2) == 1 && get_color(&c, &t[0], color, 0);
}

/* Properties */

static uint8_t web_family_find(const char *name, uint32_t length, bool add);

/* The family of the built-in fonts for a font-family list, 255 when none is named; web is
   set to the first family of @font-face rules named before it. */
static uint8_t family_of(context_t *c, const token_t *t, unsigned n, uint8_t *web)
{
    if (web)
        *web = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        /* One name: a string, or identifiers up to the next comma. */
        char name[64];
        uint32_t length = 0;
        if (t[i].type == TK_STRING)
        {
            for (uint32_t k = 0; k < t[i].length && length + 1 < sizeof(name); ++k)
                name[length++] = ascii_lower(t[i].text[k]);
            ++i;
        }
        else
            for (; i < n && t[i].type == TK_IDENT; ++i)
            {
                if (length && length + 1 < sizeof(name))
                    name[length++] = ' ';
                for (uint32_t k = 0; k < t[i].length && length + 1 < sizeof(name); ++k)
                    name[length++] = ascii_lower(t[i].text[k]);
            }
        while (i < n && t[i].type != TK_COMMA)
            ++i;
        name[length] = '\0';
        if (web && !*web)
            *web = web_family_find(name, length, false);
        if (word_is(name, length, "serif"))
            return FAMILY_SERIF;
        if (word_is(name, length, "system-ui") || word_is(name, length, "ui-sans-serif") ||
            word_is(name, length, "-apple-system"))
            return FAMILY_UI;
        if (word_is(name, length, "sans-serif") || word_is(name, length, "cursive") ||
            word_is(name, length, "fantasy"))
            return FAMILY_SANS;
        if (word_is(name, length, "monospace") || word_is(name, length, "ui-monospace"))
            return FAMILY_MONO;
        for (uint32_t k = 0; k < font_name_count; ++k)
            if (word_is(name, length, font_names[k].name))
                return font_names[k].family;
    }
    (void)c;
    return 255;
}

static const int32_t font_keywords[] = {9, 10, 13, 16, 18, 24, 32, 48};

static bool font_size_value(context_t *c, const token_t *t)
{
    static const char *const words[] = {"xx-small", "x-small", "small",    "medium",
                                        "large",    "x-large", "xx-large", "xxx-large",
                                        "smaller",  "larger",  "math",     0};
    int k = keyword(t, words);
    int32_t size;
    if (k >= 0 && k < 8)
        size = scale(font_keywords[k] * 64, media.zoom, 100);
    else if (k == 8)
        size = c->parent->font_size * 5 / 6;
    else if (k == 9)
        size = c->parent->font_size * 6 / 5;
    else if (k == 10)
        size = c->parent->font_size;
    else
    {
        quantity_t q;
        c->for_font_size = true;
        bool ok = calc_factor(c, t, &q);
        c->for_font_size = false;
        if (!ok || (q.is_number && q.number))
            return false;
        size = q.is_number ? 0 : q.px64 + scale(c->parent->font_size, q.percent, 10000);
        if (size < 0)
            return false;
    }
    if (!c->validate)
        c->style->font_size = limit(size, 0, 256 * 64 * 4);
    return true;
}

static bool font_weight_value(context_t *c, const token_t *t)
{
    int32_t weight;
    if (is_word(t, "normal"))
        weight = 400;
    else if (is_word(t, "bold"))
        weight = 700;
    else if (is_word(t, "bolder"))
        weight = c->parent->font_weight < 400 ? 400 : c->parent->font_weight < 600 ? 700 : 900;
    else if (is_word(t, "lighter"))
        weight = c->parent->font_weight < 600 ? 100 : c->parent->font_weight < 800 ? 400 : 700;
    else if (t->type == TK_NUMBER && t->number >= 1000 && t->number <= 1000000)
        weight = t->number / 1000;
    else
        return false;
    if (!c->validate)
        c->style->font_weight = (uint16_t)weight;
    return true;
}

static bool line_height_value(context_t *c, const token_t *t)
{
    style_t *s = c->style;
    if (is_word(t, "normal"))
    {
        if (!c->validate)
            s->line_height_kind = 0;
        return true;
    }
    int32_t number;
    if (get_number(c, t, &number))
    {
        if (number < 0)
            return false;
        if (!c->validate)
        {
            s->line_height_kind = 1;
            s->line_height = number;
        }
        return true;
    }
    /* Percentages and em follow the font size of the element, which may come later. */
    if (t->type == TK_PERCENT || (t->type == TK_DIMENSION && word_is(t->text, t->length, "em")))
    {
        if (t->number < 0)
            return false;
        if (!c->validate)
        {
            s->line_height_kind = 3;
            s->line_height = t->type == TK_PERCENT ? t->number / 100 : t->number;
        }
        return true;
    }
    length_t length;
    if (!get_length(c, t, &length, false) || length.px < 0)
        return false;
    if (!c->validate)
    {
        s->line_height_kind = 2;
        s->line_height = length.px;
    }
    return true;
}

static bool border_width_value(context_t *c, const token_t *t, int16_t *out)
{
    static const char *const words[] = {"thin", "medium", "thick", 0};
    int k = keyword(t, words);
    int32_t width;
    if (k >= 0)
        width = scale(k == 0 ? 1 : k == 1 ? 3 : 5, media.zoom, 100);
    else
    {
        length_t length;
        if (!get_length(c, t, &length, false) || length.px < 0)
            return false;
        width = length.px;
    }
    if (!c->validate)
        *out = (int16_t)limit(width, 0, 1000);
    return true;
}

static bool border_style_value(const token_t *t, uint8_t *out, bool validate)
{
    static const char *const words[] = {"none",   "hidden", "solid", "dotted", "dashed", "double",
                                        "groove", "ridge",  "inset", "outset", 0};
    static const uint8_t styles[] = {BORDER_NONE,   BORDER_NONE,   BORDER_SOLID, BORDER_DOTTED,
                                     BORDER_DASHED, BORDER_DOUBLE, BORDER_OTHER, BORDER_OTHER,
                                     BORDER_OTHER,  BORDER_OTHER};
    int k = keyword(t, words);
    if (k < 0)
        return false;
    if (!validate)
        *out = styles[k];
    return true;
}

static bool length_value(context_t *c, const token_t *t, length_t *out, bool autos, bool none,
                         bool negative)
{
    length_t length;
    if (autos && (is_word(t, "auto") || is_word(t, "fit-content") || is_word(t, "max-content") ||
                  is_word(t, "min-content") || is_word(t, "-webkit-fill-available") ||
                  is_word(t, "stretch")))
        length = (length_t){0, 0, LENGTH_AUTO};
    else if (none && is_word(t, "none"))
        length = (length_t){0, 0, LENGTH_NONE};
    /* calc() may have a negative part, such as calc(100% - 560px); it is clamped when used. */
    else if (!get_length(c, t, &length, true) ||
             (!negative && t->type != TK_FUNCTION && (length.px < 0 || length.percent < 0)))
        return false;
    if (!c->validate)
        *out = length;
    return true;
}

static const char *content_text(context_t *c, const token_t *t, unsigned n)
{
    static char text[512];
    uint32_t length = 0;
    if (n == 1 && (is_word(&t[0], "none") || is_word(&t[0], "normal")))
        return 0;
    for (unsigned i = 0; i < n; ++i)
    {
        const char *part = 0;
        uint32_t part_length = 0;
        char buffer[8];
        if (t[i].type == TK_STRING)
        {
            /* Escapes such as \2022 or \" */
            for (uint32_t k = 0; k < t[i].length && length + 4 < sizeof(text); ++k)
            {
                char ch = t[i].text[k];
                if (ch != '\\' || k + 1 >= t[i].length)
                {
                    text[length++] = ch;
                    continue;
                }
                uint32_t digits = 0, code = 0;
                while (k + 1 + digits < t[i].length && digits < 6 &&
                       hex_digits(t[i].text + k + 1 + digits, 1))
                    ++digits;
                if (!digits)
                {
                    text[length++] = t[i].text[++k];
                    continue;
                }
                code = hex_value(t[i].text + k + 1, digits);
                k += digits;
                if (k + 1 < t[i].length && t[i].text[k + 1] == ' ')
                    ++k;
                length += utf8_put(text + length, code ? code : 0xFFFD);
            }
            continue;
        }
        if (t[i].type == TK_FUNCTION && word_is(t[i].text, t[i].length, "attr") && c->node)
        {
            const char *name = t[i].args;
            uint32_t name_length = 0;
            while (name_length < t[i].args_length && ident_char(name[name_length]))
                ++name_length;
            part = node_attribute(c->node, atom_lower(name, name_length));
            part_length = part ? text_size(part) : 0;
        }
        else if (is_word(&t[i], "open-quote"))
            part = buffer, part_length = utf8_put(buffer, 0x201C);
        else if (is_word(&t[i], "close-quote"))
            part = buffer, part_length = utf8_put(buffer, 0x201D);
        else if (t[i].type == TK_FUNCTION || is_word(&t[i], "no-open-quote") ||
                 is_word(&t[i], "no-close-quote"))
            continue;
        else if (t[i].type == TK_SLASH)
            break; /* alternative text for speech */
        else
            return (const char *)-1;
        for (uint32_t k = 0; part && k < part_length && length + 1 < sizeof(text); ++k)
            text[length++] = part[k];
    }
    text[length] = '\0';
    return text;
}

static bool flex_value(context_t *c, const token_t *t, unsigned n)
{
    style_t *s = c->style;
    int32_t grow = 1000, shrink = 1000;
    length_t basis = {0, 0, LENGTH_FIXED};
    if (n == 1 && is_word(&t[0], "none"))
        grow = 0, shrink = 0, basis.kind = LENGTH_AUTO;
    else if (n == 1 && is_word(&t[0], "auto"))
        basis.kind = LENGTH_AUTO;
    else
    {
        unsigned numbers = 0;
        bool have_basis = false;
        for (unsigned i = 0; i < n; ++i)
        {
            int32_t number;
            if (t[i].type == TK_NUMBER && t[i].number != 0 && numbers < 2
                    ? true
                    : (t[i].type == TK_NUMBER && numbers < 2 &&
                       (have_basis || i + 1 < n || numbers == 0)))
            {
                if (!get_number(c, &t[i], &number) || number < 0)
                    return false;
                if (numbers++ == 0)
                    grow = number;
                else
                    shrink = number;
            }
            else if (!have_basis && (is_word(&t[i], "content") ||
                                     length_value(c, &t[i], &basis, true, false, false)))
            {
                if (is_word(&t[i], "content"))
                    basis = (length_t){0, 0, LENGTH_AUTO};
                have_basis = true;
            }
            else
                return false;
        }
        if (!numbers && !have_basis)
            return false;
    }
    if (!c->validate)
    {
        s->flex_grow = grow;
        s->flex_shrink = shrink;
        s->flex_basis = basis;
    }
    return true;
}

static uint8_t place_keyword(const token_t *t, bool *ok)
{
    static const char *const words[] = {
        "normal",       "flex-start",   "start",    "self-start", "left",    "flex-end",
        "end",          "self-end",     "right",    "center",     "stretch", "space-between",
        "space-around", "space-evenly", "baseline", "auto",       0};
    static const uint8_t values[] = {PLACE_NORMAL, PLACE_START,  PLACE_START,    PLACE_START,
                                     PLACE_START,  PLACE_END,    PLACE_END,      PLACE_END,
                                     PLACE_END,    PLACE_CENTER, PLACE_STRETCH,  PLACE_BETWEEN,
                                     PLACE_AROUND, PLACE_EVENLY, PLACE_BASELINE, PLACE_AUTO};
    int k = keyword(t, words);
    *ok = k >= 0;
    return k >= 0 ? values[k] : 0;
}

static bool apply_longhand(context_t *c, unsigned id, const token_t *t, unsigned n);

/* Box sides from one to four values: top, right, bottom, left. */
static bool four_sides(context_t *c, unsigned first_id, const token_t *t, unsigned n, unsigned step)
{
    static const unsigned pick[4][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 1, 2, 1}, {0, 1, 2, 3}};
    if (!n || n > 4)
        return false;
    for (unsigned side = 0; side < 4; ++side)
        if (!apply_longhand(c, first_id + side * step, &t[pick[n - 1][side]], 1))
            return false;
    return true;
}

static bool border_side(context_t *c, unsigned side, const token_t *t, unsigned n, bool reset)
{
    style_t *s = c->style;
    int16_t width = (int16_t)scale(3, media.zoom, 100);
    uint8_t style = BORDER_NONE;
    uint32_t color = s->color;
    bool current = true, have_width = false, have_style = false, have_color = false;
    context_t probe = *c;
    probe.validate = false;
    for (unsigned i = 0; i < n; ++i)
    {
        int16_t w;
        uint8_t st;
        uint32_t col;
        bool cur;
        context_t quiet = probe;
        quiet.validate = false;
        if (!have_width && border_width_value(&quiet, &t[i], &w))
            width = w, have_width = true;
        else if (!have_style && border_style_value(&t[i], &st, false))
            style = st, have_style = true;
        else if (!have_color && get_color(c, &t[i], &col, &cur))
            color = col, current = cur, have_color = true;
        else
            return false;
    }
    if (c->validate)
        return n > 0;
    (void)reset;
    s->border_width[side] = width;
    s->border_style[side] = style;
    s->border_color[side] = color;
    c->current_border[side] = current;
    return n > 0;
}

/* Backgrounds: layers of pictures and gradients */

#define LAYER_LIMIT 4u
#define SHADOW_LIMIT 4u

/* An angle in tenths of a degree, from 0 to 3599. */
static bool angle_value(const token_t *t, int32_t *tenths)
{
    int32_t value;
    if (t->type == TK_NUMBER && !t->number)
        value = 0;
    else if (t->type != TK_DIMENSION)
        return false;
    else if (word_is(t->text, t->length, "deg"))
        value = t->number / 100;
    else if (word_is(t->text, t->length, "grad"))
        value = scale(t->number, 9, 1000);
    else if (word_is(t->text, t->length, "rad"))
        value = scale(t->number, 18000, 31416);
    else if (word_is(t->text, t->length, "turn"))
        value = scale(t->number, 3600, 1000);
    else
        return false;
    value %= 3600;
    *tenths = value < 0 ? value + 3600 : value;
    return true;
}

static const length_t percent_0 = {0, 0, LENGTH_FIXED}, percent_50 = {0, 5000, LENGTH_FIXED},
                      percent_100 = {0, 10000, LENGTH_FIXED};

/* A place in a box, as background-position and "at" of gradients take it: one to four values of
   keywords and lengths. out gets the horizontal and the vertical place. */
static bool position_value(context_t *c, const token_t *t, unsigned n, length_t *out)
{
    /* Up to two places, each a length or a keyword with an axis: 0 either, 1 across, 2 down */
    length_t places[2];
    int axes[2];
    unsigned count = 0;
    if (!n || n > 4)
        return false;
    for (unsigned i = 0; i < n; ++i)
    {
        if (count == 2)
            return false;
        length_t length;
        bool near = is_word(&t[i], "left") || is_word(&t[i], "top");
        bool far = is_word(&t[i], "right") || is_word(&t[i], "bottom");
        if (near || far || is_word(&t[i], "center"))
        {
            length_t place = near ? percent_0 : far ? percent_100 : percent_50;
            int axis = is_word(&t[i], "center")                            ? 0
                       : is_word(&t[i], "left") || is_word(&t[i], "right") ? 1
                                                                           : 2;
            /* An offset after a side: right 10px is 10px from the right edge. */
            if (n > 2 && (near || far) && i + 1 < n && get_length(c, &t[i + 1], &length, true))
            {
                place.px = far ? -length.px : length.px;
                place.percent = far ? 10000 - length.percent : length.percent;
                ++i;
            }
            places[count] = place;
            axes[count++] = axis;
        }
        else if (get_length(c, &t[i], &length, true))
        {
            places[count] = length;
            axes[count++] = 0;
        }
        else
            return false;
    }
    if (count == 1)
    {
        out[0] = axes[0] == 2 ? percent_50 : places[0];
        out[1] = axes[0] == 2 ? places[0] : percent_50;
        return true;
    }
    if (axes[0] == 2 || axes[1] == 1)
    {
        length_t place = places[0];
        int axis = axes[0];
        places[0] = places[1], axes[0] = axes[1];
        places[1] = place, axes[1] = axis;
    }
    if (axes[0] == 2 || axes[1] == 1)
        return false;
    out[0] = places[0];
    out[1] = places[1];
    return true;
}

/* The stops of a gradient: color [place [place]], separated by commas. Places may be angles in
   conic gradients, kept as percents of a turn. */
static bool stops_value(context_t *c, const token_t *t, unsigned n, layer_t *layer)
{
    unsigned start = 0;
    for (unsigned i = 0; i <= n; ++i)
    {
        if (i < n && t[i].type != TK_COMMA)
            continue;
        const token_t *g = t + start;
        unsigned count = i - start;
        start = i + 1;
        if (!count)
            return false;
        uint32_t color = 0;
        bool have_color = false;
        length_t places[2];
        unsigned place_count = 0;
        for (unsigned k = 0; k < count; ++k)
        {
            int32_t tenths;
            if (!have_color && get_color(c, &g[k], &color, 0))
                have_color = true;
            else if (place_count < 2 && get_length(c, &g[k], &places[place_count], true))
                ++place_count;
            else if (place_count < 2 && layer->kind == LAYER_CONIC && angle_value(&g[k], &tenths))
                places[place_count++] = (length_t){0, tenths * 10000 / 3600, LENGTH_FIXED};
            else
                return false;
        }
        if (!have_color)
        {
            if (place_count == 1)
                continue; /* a hint where the middle color is: taken as halfway */
            return false;
        }
        for (unsigned k = 0; k < (place_count ? place_count : 1); ++k)
        {
            if (layer->stop_count == STOP_LIMIT)
                break;
            stop_t *stop = &layer->stops[layer->stop_count++];
            stop->color = color;
            stop->at = place_count ? places[k] : (length_t){0, 0, LENGTH_AUTO};
        }
    }
    return layer->stop_count >= 1;
}

/* linear-gradient(), radial-gradient(), conic-gradient(), repeating and prefixed forms. */
static bool gradient_value(context_t *c, const token_t *f, layer_t *layer)
{
    const char *name = f->text;
    uint32_t length = f->length;
    bool legacy = false;
    static const char *const prefixes[] = {"-webkit-", "-moz-", "-o-", "-ms-"};
    for (unsigned i = 0; i < 4; ++i)
    {
        uint32_t size = text_size(prefixes[i]);
        if (length > size && word_is(name, size, prefixes[i]))
        {
            name += size;
            length -= size;
            legacy = true;
            break;
        }
    }
    *layer = (layer_t){.angle = 1800, .center = {percent_50, percent_50}};
    if (length > 10 && word_is(name, 10, "repeating-"))
    {
        layer->repeating = true;
        name += 10;
        length -= 10;
    }
    if (word_is(name, length, "linear-gradient"))
        layer->kind = LAYER_LINEAR;
    else if (word_is(name, length, "radial-gradient"))
        layer->kind = LAYER_RADIAL;
    else if (word_is(name, length, "conic-gradient") && !legacy)
        layer->kind = LAYER_CONIC, layer->angle = 0;
    else
        return false;
    token_t args[TOKEN_LIMIT];
    unsigned n = tokenize(f->args, f->args + f->args_length, args, TOKEN_LIMIT);
    unsigned first = 0;
    while (first < n && args[first].type != TK_COMMA)
        ++first;
    uint32_t color;
    bool direction = first && !get_color(c, &args[0], &color, 0);
    const token_t *d = args;
    if (direction && layer->kind == LAYER_LINEAR)
    {
        int32_t tenths;
        unsigned at = 0;
        bool to = is_word(&d[0], "to");
        if (first == 1 && angle_value(&d[0], &tenths))
            layer->angle = (int16_t)(legacy ? (4500 - tenths) % 3600 : tenths);
        else
        {
            at = to ? 1 : 0;
            if (!legacy && !to)
                return false;
            int x = 0, y = 0;
            for (; at < first; ++at)
                if (is_word(&d[at], "left"))
                    x = -1;
                else if (is_word(&d[at], "right"))
                    x = 1;
                else if (is_word(&d[at], "top"))
                    y = -1;
                else if (is_word(&d[at], "bottom"))
                    y = 1;
                else
                    return false;
            if (!to)
                x = -x, y = -y; /* the old syntax names the side it starts from */
            if (!x && !y)
                return false;
            if (x && y)
                layer->corner = (uint8_t)(y < 0 ? (x > 0 ? 1 : 4) : (x > 0 ? 2 : 3));
            else
                layer->angle = (int16_t)(y < 0 ? 0 : x > 0 ? 900 : y > 0 ? 1800 : 2700);
        }
    }
    else if (direction && layer->kind == LAYER_RADIAL)
    {
        unsigned at = 0;
        unsigned sizes = 0;
        bool ellipse = false;
        for (; at < first && !is_word(&d[at], "at"); ++at)
        {
            static const char *const extents[] = {"farthest-corner",
                                                  "farthest-side",
                                                  "closest-corner",
                                                  "closest-side",
                                                  "cover",
                                                  "contain",
                                                  0};
            static const uint8_t values[] = {EXTENT_FARTHEST_CORNER, EXTENT_FARTHEST_SIDE,
                                             EXTENT_CLOSEST_CORNER,  EXTENT_CLOSEST_SIDE,
                                             EXTENT_FARTHEST_CORNER, EXTENT_CLOSEST_SIDE};
            int k = keyword(&d[at], extents);
            if (is_word(&d[at], "circle"))
                layer->circle = true;
            else if (is_word(&d[at], "ellipse"))
                ellipse = true;
            else if (k >= 0)
                layer->extent = values[k];
            else if (sizes < 2 && get_length(c, &d[at], &layer->size[sizes], true))
                ++sizes, layer->extent = EXTENT_LENGTH;
            else if (legacy && position_value(c, d + at, first - at, layer->center))
                break;
            else
                return false;
        }
        if (sizes == 1 && !ellipse)
            layer->circle = true, layer->size[1] = layer->size[0];
        else if (sizes == 1 || (sizes == 2 && layer->circle))
            return false;
        if (at < first && is_word(&d[at], "at") &&
            !position_value(c, d + at + 1, first - at - 1, layer->center))
            return false;
        /* -webkit-radial-gradient(center, ellipse cover, ...): the shape comes second */
        if (legacy && first + 1 < n)
        {
            unsigned second = first + 1, end = second;
            while (end < n && args[end].type != TK_COMMA)
                ++end;
            bool shape = end > second;
            for (unsigned k = second; k < end && shape; ++k)
                shape = is_word(&args[k], "circle") || is_word(&args[k], "ellipse") ||
                        is_word(&args[k], "cover") || is_word(&args[k], "contain") ||
                        is_word(&args[k], "closest-side") || is_word(&args[k], "farthest-corner");
            if (shape)
            {
                for (unsigned k = second; k < end; ++k)
                    if (is_word(&args[k], "circle"))
                        layer->circle = true;
                    else if (is_word(&args[k], "contain") || is_word(&args[k], "closest-side"))
                        layer->extent = EXTENT_CLOSEST_SIDE;
                first = end;
            }
        }
    }
    else if (direction && layer->kind == LAYER_CONIC)
    {
        unsigned at = 0;
        int32_t tenths;
        if (is_word(&d[0], "from"))
        {
            if (first < 2 || !angle_value(&d[1], &tenths))
                return false;
            layer->angle = (int16_t)tenths;
            at = 2;
        }
        if (at < first && (!is_word(&d[at], "at") ||
                           !position_value(c, d + at + 1, first - at - 1, layer->center)))
            return false;
    }
    unsigned from = direction ? first + 1 : 0;
    return from <= n && stops_value(c, args + from, n - from, layer);
}

static bool layer_value(context_t *c, const token_t *t, layer_t *layer)
{
    if (t->type == TK_FUNCTION && word_is(t->text, t->length, "url"))
    {
        token_t inner[2];
        const char *text = t->args;
        uint32_t length = t->args_length;
        if (tokenize(t->args, t->args + t->args_length, inner, 2) == 1 &&
            inner[0].type == TK_STRING)
            text = inner[0].text, length = inner[0].length;
        while (length && is_space(*text))
            ++text, --length;
        while (length && is_space(text[length - 1]))
            --length;
        *layer = (layer_t){.kind = LAYER_URL};
        if (!c->validate)
            layer->url = page_text(text, length);
        return true;
    }
    if (t->type == TK_FUNCTION && (word_is(t->text, t->length, "image-set") ||
                                   word_is(t->text, t->length, "-webkit-image-set")))
    {
        token_t inner[TOKEN_LIMIT];
        unsigned n = tokenize(t->args, t->args + t->args_length, inner, TOKEN_LIMIT);
        if (n && inner[0].type == TK_STRING)
        {
            *layer = (layer_t){.kind = LAYER_URL};
            if (!c->validate)
                layer->url = page_text(inner[0].text, inner[0].length);
            return true;
        }
        return n && layer_value(c, &inner[0], layer);
    }
    return t->type == TK_FUNCTION && gradient_value(c, t, layer);
}

static bool size_value(context_t *c, const token_t *t, unsigned n, uint8_t *kind, length_t *size)
{
    if (n == 1 && (is_word(&t[0], "cover") || is_word(&t[0], "contain")))
    {
        *kind = is_word(&t[0], "cover") ? BACKGROUND_SIZE_COVER : BACKGROUND_SIZE_CONTAIN;
        return true;
    }
    if (!n || n > 2)
        return false;
    length_t sides[2];
    for (unsigned i = 0; i < n; ++i)
        if (!length_value(
                &(context_t){
                    .style = c->style, .parent = c->parent, .node = c->node, .validate = false},
                &t[i], &sides[i], true, false, false))
            return false;
    if (n == 1)
        sides[1] = (length_t){0, 0, LENGTH_AUTO};
    *kind = sides[0].kind == LENGTH_AUTO && sides[1].kind == LENGTH_AUTO ? BACKGROUND_SIZE_AUTO
                                                                         : BACKGROUND_SIZE_LENGTH;
    size[0] = sides[0];
    size[1] = sides[1];
    return true;
}

static bool repeat_value(const token_t *t, unsigned n, uint8_t *out)
{
    static const char *const words[] = {"repeat", "no-repeat", "space", "round", 0};
    if (n == 1 && is_word(&t[0], "repeat-x"))
        return *out = REPEAT_X, true;
    if (n == 1 && is_word(&t[0], "repeat-y"))
        return *out = REPEAT_Y, true;
    if (!n || n > 2)
        return false;
    int x = keyword(&t[0], words), y = keyword(&t[n - 1], words);
    if (x < 0 || y < 0)
        return false;
    *out = (uint8_t)((x != 1 ? REPEAT_X : 0) | (y != 1 ? REPEAT_Y : 0));
    return true;
}

/* background-image, or the background shorthand: layers separated by commas, each a picture or
   a gradient, with its place, size and repetition in the shorthand. The color goes with the
   last. One place, size and repetition serve all layers. */
static bool background_value(context_t *c, const token_t *t, unsigned n, bool shorthand)
{
    static layer_t found[LAYER_LIMIT];
    unsigned count = 0;
    uint32_t color = 0;
    uint8_t size_kind = BACKGROUND_SIZE_AUTO, repeat = REPEAT_X | REPEAT_Y;
    length_t size[2] = {{0, 0, LENGTH_AUTO}, {0, 0, LENGTH_AUTO}};
    length_t position[2] = {percent_0, percent_0};
    bool have_position = false, have_size = false, have_repeat = false;
    unsigned start = 0;
    for (unsigned i = 0; i <= n; ++i)
    {
        if (i < n && t[i].type != TK_COMMA)
            continue;
        const token_t *g = t + start;
        unsigned m = i - start;
        start = i + 1;
        if (!m)
            return false;
        bool image = false;
        for (unsigned k = 0; k < m; ++k)
        {
            uint32_t value;
            unsigned run = 0;
            if (!image && is_word(&g[k], "none"))
                image = true;
            else if (!image && g[k].type == TK_FUNCTION && g[k].length &&
                     !word_is(g[k].text, g[k].length, "rgb") &&
                     !word_is(g[k].text, g[k].length, "rgba") &&
                     !word_is(g[k].text, g[k].length, "hsl") &&
                     !word_is(g[k].text, g[k].length, "hsla") &&
                     !word_is(g[k].text, g[k].length, "var") &&
                     !word_is(g[k].text, g[k].length, "calc"))
            {
                layer_t layer;
                image = true;
                if (!layer_value(c, &g[k], &layer))
                {
                    if (!shorthand)
                        return false;
                    continue; /* an image the browser cannot make, such as element() */
                }
                if (count < LAYER_LIMIT)
                    found[count++] = layer;
            }
            else if (!shorthand)
                return false;
            else if (get_color(c, &g[k], &value, 0))
                color = value;
            else if (is_word(&g[k], "repeat") || is_word(&g[k], "no-repeat") ||
                     is_word(&g[k], "repeat-x") || is_word(&g[k], "repeat-y") ||
                     is_word(&g[k], "space") || is_word(&g[k], "round"))
            {
                run = 1;
                if (k + 1 < m && !is_word(&g[k], "repeat-x") && !is_word(&g[k], "repeat-y") &&
                    (is_word(&g[k + 1], "repeat") || is_word(&g[k + 1], "no-repeat") ||
                     is_word(&g[k + 1], "space") || is_word(&g[k + 1], "round")))
                    run = 2;
                uint8_t value8;
                if (!repeat_value(&g[k], run, &value8))
                    return false;
                if (!have_repeat)
                    repeat = value8, have_repeat = true;
                k += run - 1;
            }
            else if (is_word(&g[k], "scroll") || is_word(&g[k], "fixed") ||
                     is_word(&g[k], "local") || is_word(&g[k], "border-box") ||
                     is_word(&g[k], "padding-box") || is_word(&g[k], "content-box") ||
                     is_word(&g[k], "text"))
                continue;
            else
            {
                /* The place, and after a slash the size */
                unsigned end = k;
                while (
                    end < m && g[end].type != TK_SLASH &&
                    (g[end].type == TK_DIMENSION || g[end].type == TK_PERCENT ||
                     g[end].type == TK_NUMBER || is_word(&g[end], "left") ||
                     is_word(&g[end], "right") || is_word(&g[end], "top") ||
                     is_word(&g[end], "bottom") || is_word(&g[end], "center") ||
                     (g[end].type == TK_FUNCTION && !g[end].length) ||
                     (g[end].type == TK_FUNCTION && word_is(g[end].text, g[end].length, "calc"))))
                    ++end;
                length_t place[2];
                if (end == k || !position_value(c, g + k, end - k, place))
                    continue; /* something else of a newer syntax: the rest still counts */
                if (!have_position)
                    position[0] = place[0], position[1] = place[1], have_position = true;
                k = end - 1;
                if (end < m && g[end].type == TK_SLASH)
                {
                    unsigned size_end = end + 1;
                    while (size_end < m && size_end < end + 3 &&
                           (g[size_end].type == TK_DIMENSION || g[size_end].type == TK_PERCENT ||
                            g[size_end].type == TK_NUMBER || is_word(&g[size_end], "auto") ||
                            is_word(&g[size_end], "cover") || is_word(&g[size_end], "contain")))
                        ++size_end;
                    uint8_t kind8;
                    length_t sides[2];
                    if (!size_value(c, g + end + 1, size_end - end - 1, &kind8, sides))
                        return false;
                    if (!have_size)
                        size_kind = kind8, size[0] = sides[0], size[1] = sides[1], have_size = true;
                    k = size_end - 1;
                }
            }
        }
    }
    if (c->validate)
        return true;
    style_t *s = c->style;
    layer_t *layers = count ? page_alloc(count * (uint32_t)sizeof(layer_t)) : 0;
    s->layers = layers;
    s->layer_count = layers ? (uint8_t)count : 0;
    s->background_image = 0;
    s->background_base = c->base;
    for (unsigned i = 0; layers && i < count; ++i)
    {
        layers[i] = found[i];
        if (found[i].kind == LAYER_URL && !s->background_image)
            s->background_image = found[i].url;
    }
    if (shorthand)
    {
        s->background = color;
        s->background_size_kind = size_kind;
        s->background_size[0] = size[0];
        s->background_size[1] = size[1];
        s->background_position[0] = position[0];
        s->background_position[1] = position[1];
        s->background_repeat = repeat;
    }
    return true;
}

/* mask and mask-image: layers as for backgrounds (the shorthand with their size, position
   and repeat), kept apart from the background; gradients and the first picture shape the box.
   A value that cannot be read hides the background, as most masks hide most of it. */
static bool mask_value(context_t *c, const token_t *t, unsigned n, bool shorthand)
{
    if (c->validate)
        return true;
    style_t *s = c->style;
    style_t keep = *s;
    s->background_size_kind = BACKGROUND_SIZE_AUTO;
    s->background_size[0] = s->background_size[1] = (length_t){0};
    s->background_position[0] = s->background_position[1] = (length_t){0};
    s->background_repeat = REPEAT_X | REPEAT_Y;
    bool parsed = background_value(c, t, n, shorthand);
    style_t got = *s;
    *s = keep;
    bool none = n == 1 && is_word(&t[0], "none");
    c->masked = !parsed && !none;
    s->masks = parsed && !none ? got.layers : 0;
    s->mask_count = parsed && !none ? got.layer_count : 0;
    s->mask_image = parsed && !none ? got.background_image : 0;
    s->mask_base = got.background_base;
    if (shorthand && parsed)
    {
        s->mask_size_kind = got.background_size_kind;
        s->mask_size[0] = got.background_size[0];
        s->mask_size[1] = got.background_size[1];
        s->mask_position[0] = got.background_position[0];
        s->mask_position[1] = got.background_position[1];
        s->mask_repeat = got.background_repeat;
    }
    return true;
}

/* box-shadow and text-shadow: offsets, blur and spread in any order with a color and inset. */
static bool shadow_value(context_t *c, const token_t *t, unsigned n, bool text, shadow_t *out,
                         unsigned *count)
{
    *count = 0;
    if (n == 1 && is_word(&t[0], "none"))
        return true;
    unsigned start = 0;
    for (unsigned i = 0; i <= n; ++i)
    {
        if (i < n && t[i].type != TK_COMMA)
            continue;
        shadow_t shadow = {0};
        bool have_color = false;
        int32_t lengths[4];
        unsigned length_count = 0;
        for (unsigned k = start; k < i; ++k)
        {
            length_t length;
            uint32_t color;
            if (!text && is_word(&t[k], "inset") && !shadow.inset)
                shadow.inset = true;
            else if (!have_color && get_color(c, &t[k], &color, 0))
                shadow.color = color, have_color = true;
            else if (length_count < (text ? 3u : 4u) && get_length(c, &t[k], &length, false))
                lengths[length_count++] = length.px;
            else
                return false;
        }
        start = i + 1;
        if (length_count < 2 || (length_count > 2 && lengths[2] < 0))
            return false;
        if (!have_color)
            shadow.color = c->style->color;
        shadow.x = (int16_t)limit(lengths[0], -2000, 2000);
        shadow.y = (int16_t)limit(lengths[1], -2000, 2000);
        shadow.blur = (int16_t)(length_count > 2 ? limit(lengths[2], 0, 500) : 0);
        shadow.spread = (int16_t)(length_count > 3 ? limit(lengths[3], -500, 500) : 0);
        if (*count < SHADOW_LIMIT)
            out[(*count)++] = shadow;
    }
    return true;
}

static bool radius_value(context_t *c, const token_t *t, unsigned n, length_t *x, length_t *y)
{
    if (!n || n > 2)
        return false;
    length_t sides[2];
    for (unsigned i = 0; i < n; ++i)
        if (!get_length(c, &t[i], &sides[i], true) || sides[i].px < 0 || sides[i].percent < 0)
            return false;
    if (!c->validate)
    {
        *x = sides[0];
        *y = sides[n - 1];
    }
    return true;
}

/* border-radius: one to four horizontal radii, then after a slash the vertical ones. */
static bool radii_value(context_t *c, const token_t *t, unsigned n)
{
    length_t values[2][4];
    unsigned counts[2] = {0, 0}, part = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        if (t[i].type == TK_SLASH)
        {
            if (part || !counts[0])
                return false;
            part = 1;
            continue;
        }
        if (counts[part] == 4 || !get_length(c, &t[i], &values[part][counts[part]], true) ||
            values[part][counts[part]].px < 0 || values[part][counts[part]].percent < 0)
            return false;
        ++counts[part];
    }
    if (!counts[0] || (part && !counts[1]))
        return false;
    if (c->validate)
        return true;
    for (unsigned p = 0; p < 2; ++p)
    {
        unsigned k = p && counts[1] ? 1 : 0, m = counts[k];
        length_t *v = values[k];
        length_t corners[4] = {v[0], m > 1 ? v[1] : v[0], m > 2 ? v[2] : v[0],
                               m > 3   ? v[3]
                               : m > 1 ? v[1]
                                       : v[0]};
        for (unsigned corner = 0; corner < 4; ++corner)
            *(p ? &c->style->radius_y[corner] : &c->style->radius[corner]) = corners[corner];
    }
    return true;
}

/* Grids */

#define TRACK_LIMIT 256u

/* One track size: a length, fr, auto, min-content, max-content, minmax() or fit-content(). */
static bool track_value(context_t *c, const token_t *t, track_t *out, bool inner)
{
    length_t length;
    *out = (track_t){TRACK_AUTO, TRACK_AUTO, {0, 0, LENGTH_FIXED}, {0, 0, LENGTH_FIXED}, 0};
    if (t->type == TK_DIMENSION && word_is(t->text, t->length, "fr"))
    {
        if (t->number < 0 || inner)
            return false;
        out->max_kind = TRACK_FR;
        out->fr = t->number;
        return true;
    }
    if (is_word(t, "auto"))
        return true;
    if (is_word(t, "min-content") || is_word(t, "max-content"))
    {
        out->min_kind = out->max_kind =
            is_word(t, "min-content") ? TRACK_MIN_CONTENT : TRACK_MAX_CONTENT;
        return true;
    }
    if (t->type == TK_FUNCTION && word_is(t->text, t->length, "minmax") && !inner)
    {
        token_t args[8];
        unsigned n = tokenize(t->args, t->args + t->args_length, args, 8);
        track_t low, high;
        if (n != 3 || args[1].type != TK_COMMA || !track_value(c, &args[0], &low, true) ||
            !track_value(c, &args[2], &high, false))
            return false;
        out->min_kind = low.min_kind;
        out->min = low.min;
        out->max_kind = high.max_kind;
        out->max = high.max;
        out->fr = high.fr;
        return true;
    }
    if (t->type == TK_FUNCTION && word_is(t->text, t->length, "fit-content") && !inner)
    {
        token_t args[2];
        if (tokenize(t->args, t->args + t->args_length, args, 2) != 1 ||
            !get_length(c, &args[0], &length, true))
            return false;
        out->max_kind = TRACK_FIT;
        out->max = length;
        return true;
    }
    if (!get_length(c, t, &length, true) || length.px < 0 || length.percent < 0)
        return false;
    out->min_kind = out->max_kind = TRACK_LENGTH;
    out->min = out->max = length;
    return true;
}

/* Tracks of grid-template-rows or -columns into tracks; names in brackets are passed over. */
static bool tracks_value(context_t *c, const token_t *t, unsigned n, track_t *tracks,
                         unsigned *count, track_list_t *list, int depth)
{
    for (unsigned i = 0; i < n; ++i)
    {
        if (t[i].type == TK_DELIM && t[i].delim == '[')
        {
            while (i < n && !(t[i].type == TK_DELIM && t[i].delim == ']'))
                ++i;
            if (i == n)
                return false;
            continue;
        }
        if (t[i].type == TK_FUNCTION && word_is(t[i].text, t[i].length, "repeat") && !depth)
        {
            token_t args[TOKEN_LIMIT];
            unsigned m = tokenize(t[i].args, t[i].args + t[i].args_length, args, TOKEN_LIMIT);
            if (m < 3 || args[1].type != TK_COMMA)
                return false;
            bool fill = is_word(&args[0], "auto-fill"), fit = is_word(&args[0], "auto-fit");
            int32_t times = 1;
            if (fill || fit)
            {
                if (list->repeat_count)
                    return false;
                list->repeat_at = (uint16_t)*count;
                list->fit = fit;
            }
            else if (args[0].type != TK_NUMBER || args[0].number < 1000)
                return false;
            else
                times = limit(args[0].number / 1000, 1, (int32_t)TRACK_LIMIT);
            unsigned first = *count;
            if (!tracks_value(c, args + 2, m - 2, tracks, count, list, depth + 1) ||
                *count == first)
                return false;
            if (fill || fit)
                list->repeat_count = (uint16_t)(*count - first);
            unsigned pattern = *count - first;
            for (int32_t k = 1; k < times && *count + pattern <= TRACK_LIMIT; ++k)
                for (unsigned j = 0; j < pattern; ++j)
                    tracks[(*count)++] = tracks[first + j];
            continue;
        }
        if (*count == TRACK_LIMIT || !track_value(c, &t[i], &tracks[*count], false))
            return false;
        ++*count;
    }
    return true;
}

static bool track_list_value(context_t *c, const token_t *t, unsigned n, track_list_t *out)
{
    static track_t tracks[TRACK_LIMIT];
    track_list_t list = {0};
    unsigned count = 0;
    if (n == 1 &&
        (is_word(&t[0], "none") || is_word(&t[0], "subgrid") || is_word(&t[0], "masonry")))
        count = 0;
    else if (!n || !tracks_value(c, t, n, tracks, &count, &list, 0) || !count)
        return false;
    if (c->validate)
        return true;
    track_t *kept = count ? page_alloc(count * (uint32_t)sizeof(track_t)) : 0;
    for (unsigned i = 0; kept && i < count; ++i)
        kept[i] = tracks[i];
    list.tracks = kept;
    list.count = kept ? (uint16_t)count : 0;
    *out = list;
    return true;
}

/* grid-template-areas: strings of cell names, one string for each row. */
static bool areas_value(context_t *c, const token_t *t, unsigned n, const grid_areas_t **out)
{
    if (n == 1 && is_word(&t[0], "none"))
    {
        if (!c->validate)
            *out = 0;
        return true;
    }
    unsigned columns = 0;
    static const char *names[TRACK_LIMIT * 4];
    unsigned count = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        if (t[i].type != TK_STRING)
            return false;
        unsigned row_cells = 0;
        const char *p = t[i].text, *end = t[i].text + t[i].length;
        while (p < end)
        {
            while (p < end && is_space(*p))
                ++p;
            if (p >= end)
                break;
            const char *start = p;
            if (*p == '.')
                while (p < end && *p == '.')
                    ++p;
            else
                while (p < end && !is_space(*p) && *p != '.')
                    ++p;
            if (count == sizeof(names) / sizeof(names[0]))
                return false;
            names[count++] = *start == '.' ? 0 : atom(start, (uint32_t)(p - start));
            ++row_cells;
        }
        if (!row_cells || (columns && row_cells != columns))
            return false;
        columns = row_cells;
    }
    if (c->validate)
        return true;
    grid_areas_t *areas = page_alloc((uint32_t)(sizeof(grid_areas_t) + count * sizeof(char *)));
    if (!areas)
        return true;
    areas->rows = (uint16_t)n;
    areas->columns = (uint16_t)columns;
    for (unsigned i = 0; i < count; ++i)
        areas->names[i] = names[i];
    *out = areas;
    return true;
}

/* grid-row-start and the like: auto, a line number, span n, or an area name. */
static bool line_value(context_t *c, const token_t *t, unsigned n, grid_line_t *out)
{
    grid_line_t line = {0, 0, 0};
    if (n == 1 && is_word(&t[0], "auto"))
        ;
    else
        for (unsigned i = 0; i < n; ++i)
        {
            if (is_word(&t[i], "span") && !line.span)
                line.span = 1;
            else if (t[i].type == TK_NUMBER && t[i].number && t[i].number % 1000 == 0 && !line.line)
            {
                int32_t value = t[i].number / 1000;
                value = value < -10000 ? -10000 : value > 10000 ? 10000 : value;
                if (line.span && value < 0)
                    return false;
                line.line = value;
            }
            else if (t[i].type == TK_IDENT && !line.name && !is_word(&t[i], "auto"))
                line.name = atom(t[i].text, t[i].length);
            else
                return false;
        }
    if (line.span)
    {
        line.span = line.line > 0 ? line.line : 1;
        line.line = 0;
    }
    if (!c->validate)
        *out = line;
    return true;
}

/* The parts of grid-row, grid-column and grid-area, separated by slashes. */
static unsigned slash_parts(const token_t *t, unsigned n, unsigned *starts, unsigned *lengths,
                            unsigned limit)
{
    unsigned parts = 0, start = 0;
    for (unsigned i = 0; i <= n; ++i)
        if (i == n || t[i].type == TK_SLASH)
        {
            if (parts == limit)
                return limit + 1;
            starts[parts] = start;
            lengths[parts++] = i - start;
            start = i + 1;
        }
    return parts;
}

static bool lines_value(context_t *c, const token_t *t, unsigned n, unsigned first, unsigned count)
{
    unsigned starts[4], lengths[4];
    unsigned parts = slash_parts(t, n, starts, lengths, count);
    if (parts > count)
        return false;
    grid_line_t lines[4];
    for (unsigned i = 0; i < parts; ++i)
        if (!lengths[i] || !line_value(&(context_t){.style = c->style, .parent = c->parent},
                                       t + starts[i], lengths[i], &lines[i]))
            return false;
    /* A missing part repeats a name before it, or is auto. */
    for (unsigned i = parts; i < count; ++i)
    {
        unsigned from = count == 4 ? (i >= 2 ? i - 2 : 0) : 0;
        lines[i] = lines[from].name && !lines[from].line && !lines[from].span
                       ? lines[from]
                       : (grid_line_t){0, 0, 0};
    }
    if (c->validate)
        return true;
    /* grid_place is row start, column start, row end, column end */
    static const unsigned order_area[4] = {0, 1, 2, 3};
    for (unsigned i = 0; i < count; ++i)
    {
        unsigned slot = count == 4 ? order_area[i] : first + i * 2;
        c->style->grid_place[slot] = lines[i];
    }
    return true;
}

static bool flow_value(context_t *c, const token_t *t, unsigned n, uint8_t *out)
{
    uint8_t flow = 0;
    bool axis = false;
    if (!n || n > 2)
        return false;
    for (unsigned i = 0; i < n; ++i)
        if (!axis && (is_word(&t[i], "row") || is_word(&t[i], "column")))
            axis = true, flow |= is_word(&t[i], "column") ? FLOW_COLUMN : 0;
        else if (is_word(&t[i], "dense") && !(flow & FLOW_DENSE))
            flow |= FLOW_DENSE;
        else
            return false;
    if (!c->validate)
        *out = flow;
    return true;
}

/* grid-template: none, rows / columns, or strings of areas with the size of each row after it,
   then / columns. */
static bool template_value(context_t *c, const token_t *t, unsigned n)
{
    style_t *s = c->style;
    if (n == 1 && is_word(&t[0], "none"))
    {
        if (!c->validate)
        {
            s->grid_rows = s->grid_columns = (track_list_t){0};
            s->areas = 0;
        }
        return true;
    }
    unsigned slash = 0;
    while (slash < n && t[slash].type != TK_SLASH)
        ++slash;
    bool strings = false;
    for (unsigned i = 0; i < slash; ++i)
        strings = strings || t[i].type == TK_STRING;
    if (!strings)
        return slash < n && track_list_value(c, t, slash, &s->grid_rows) &&
               track_list_value(c, t + slash + 1, n - slash - 1, &s->grid_columns);
    token_t texts[TOKEN_LIMIT], sizes[TOKEN_LIMIT];
    unsigned text_count = 0, size_count = 0;
    for (unsigned i = 0; i < slash; ++i)
    {
        if (t[i].type == TK_DELIM && t[i].delim == '[')
        {
            while (i < slash && !(t[i].type == TK_DELIM && t[i].delim == ']'))
                ++i;
            continue;
        }
        if (t[i].type == TK_STRING)
        {
            texts[text_count++] = t[i];
            if (i + 1 >= slash || t[i + 1].type == TK_STRING ||
                (t[i + 1].type == TK_DELIM && t[i + 1].delim == '['))
                sizes[size_count++] = (token_t){.type = TK_IDENT, .text = "auto", .length = 4};
        }
        else if (size_count < text_count)
            sizes[size_count++] = t[i];
        else
            return false;
    }
    if (!areas_value(c, texts, text_count, &s->areas) ||
        !track_list_value(c, sizes, size_count, &s->grid_rows))
        return false;
    if (slash < n)
        return track_list_value(c, t + slash + 1, n - slash - 1, &s->grid_columns);
    if (!c->validate)
        s->grid_columns = (track_list_t){0};
    return true;
}

/* grid: a template, or auto-flow with the sizes of implicit tracks on one side of the slash. */
static bool grid_value(context_t *c, const token_t *t, unsigned n)
{
    style_t *s = c->style;
    unsigned slash = 0;
    while (slash < n && t[slash].type != TK_SLASH)
        ++slash;
    bool left_flow = false, right_flow = false;
    for (unsigned i = 0; i < n; ++i)
        if (is_word(&t[i], "auto-flow"))
            *(i < slash ? &left_flow : &right_flow) = true;
    if (!left_flow && !right_flow)
    {
        if (!template_value(c, t, n))
            return false;
        if (!c->validate)
        {
            s->grid_flow = 0;
            s->auto_rows = s->auto_columns =
                (track_t){.min_kind = TRACK_AUTO, .max_kind = TRACK_AUTO};
        }
        return true;
    }
    if (slash == n || (left_flow && right_flow))
        return false;
    const token_t *flow_side = left_flow ? t : t + slash + 1;
    unsigned flow_n = left_flow ? slash : n - slash - 1;
    uint8_t flow = left_flow ? 0 : FLOW_COLUMN;
    unsigned i = 0;
    for (; i < flow_n && (is_word(&flow_side[i], "auto-flow") || is_word(&flow_side[i], "dense"));
         ++i)
        if (is_word(&flow_side[i], "dense"))
            flow |= FLOW_DENSE;
    track_t implicit = {.min_kind = TRACK_AUTO, .max_kind = TRACK_AUTO};
    if (i < flow_n && (flow_n - i != 1 || !track_value(c, &flow_side[i], &implicit, false)))
        return false;
    track_list_t other;
    if (!track_list_value(c, left_flow ? t + slash + 1 : t, left_flow ? n - slash - 1 : slash,
                          &other))
        return false;
    if (!c->validate)
    {
        s->grid_flow = flow;
        s->areas = 0;
        if (left_flow)
        {
            s->auto_rows = implicit;
            s->grid_rows = (track_list_t){0};
            s->grid_columns = other;
        }
        else
        {
            s->auto_columns = implicit;
            s->grid_columns = (track_list_t){0};
            s->grid_rows = other;
        }
    }
    return true;
}

static bool font_value(context_t *c, const token_t *t, unsigned n)
{
    static const char *const systems[] = {"caption",       "icon",       "menu", "message-box",
                                          "small-caption", "status-bar", 0};
    if (n == 1 && keyword(&t[0], systems) >= 0)
        return true;
    style_t *s = c->style;
    bool italic = false, small_caps = false;
    uint16_t weight = 400;
    unsigned i = 0;
    for (; i < n; ++i)
    {
        context_t probe = *c;
        probe.validate = true;
        if (is_word(&t[i], "normal"))
            continue;
        if (is_word(&t[i], "italic") || is_word(&t[i], "oblique"))
            italic = true;
        else if (is_word(&t[i], "small-caps"))
            small_caps = true;
        else if (t[i].type == TK_IDENT && (word_is(t[i].text, t[i].length, "condensed") ||
                                           word_is(t[i].text, t[i].length, "expanded") ||
                                           word_is(t[i].text, t[i].length, "semi-condensed") ||
                                           word_is(t[i].text, t[i].length, "semi-expanded")))
            continue;
        else if (font_weight_value(&probe, &t[i]) &&
                 !(t[i].type == TK_NUMBER && i + 1 < n && t[i + 1].type == TK_SLASH))
        {
            context_t real = *c;
            real.validate = false;
            style_t temporary = *s;
            real.style = &temporary;
            font_weight_value(&real, &t[i]);
            weight = temporary.font_weight;
        }
        else
            break;
    }
    if (i >= n)
        return false;
    const token_t *size = &t[i++];
    const token_t *height = 0;
    if (i + 1 < n && t[i].type == TK_SLASH)
    {
        height = &t[i + 1];
        i += 2;
    }
    if (i >= n)
        return false;
    context_t probe = *c;
    probe.validate = true;
    if (!font_size_value(&probe, size) || (height && !line_height_value(&probe, height)) ||
        family_of(c, t + i, n - i, 0) == 254)
        return false;
    if (c->validate)
        return true;
    s->italic = italic;
    s->small_caps = small_caps;
    s->font_weight = weight;
    font_size_value(c, size);
    s->line_height_kind = 0;
    if (height)
        line_height_value(c, height);
    uint8_t web;
    uint8_t family = family_of(c, t + i, n - i, &web);
    s->font_family = family == 255 ? media.family : family;
    s->web_family = web;
    return true;
}

/* The SVG paint of a style, copied before the first change. */
static svg_paint_t *own_svg(context_t *c)
{
    if (!c->svg_owned)
    {
        svg_paint_t *copy = page_alloc(sizeof(svg_paint_t));
        if (!copy)
            return 0;
        *copy = *c->style->svg;
        c->style->svg = copy;
        c->svg_owned = true;
    }
    return (svg_paint_t *)c->style->svg;
}

/* fill and stroke: none, a color, currentColor, or url(#id) with a fallback */
static bool paint_value(context_t *c, const token_t *t, unsigned n, uint8_t *kind, uint32_t *color,
                        const char **url)
{
    *url = 0;
    *color = 0;
    if (t[0].type == TK_FUNCTION && word_is(t[0].text, t[0].length, "url"))
    {
        token_t inner[2];
        const char *text = t[0].args;
        uint32_t length = t[0].args_length;
        if (tokenize(t[0].args, t[0].args + t[0].args_length, inner, 2) == 1 &&
            inner[0].type == TK_STRING)
            text = inner[0].text, length = inner[0].length;
        while (length && is_space(*text))
            ++text, --length;
        while (length && is_space(text[length - 1]))
            --length;
        if (!length || *text != '#' || n > 2)
            return false;
        if (n == 2 && !is_word(&t[1], "none") && !get_color(c, &t[1], color, 0))
            return false;
        *kind = PAINT_URL;
        if (!c->validate)
            *url = page_text(text + 1, length - 1);
        return true;
    }
    if (n != 1)
        return false;
    if (is_word(&t[0], "none"))
        *kind = PAINT_NONE;
    else if (is_word(&t[0], "currentcolor"))
        *kind = PAINT_CURRENT;
    else if (get_color(c, &t[0], color, 0))
        *kind = PAINT_COLOR;
    else
        return false;
    return true;
}

/* Transforms, animations and transitions */

/* What a property changes for animations and transitions */
static uint32_t channels_of(unsigned id)
{
    switch (id)
    {
    case P_OPACITY:
        return 1u << CHANNEL_OPACITY;
    case P_TRANSFORM:
        return 1u << CHANNEL_TRANSFORM;
    case P_TRANSFORM_ORIGIN:
        return 1u << CHANNEL_ORIGIN;
    case P_COLOR:
        return 1u << CHANNEL_COLOR;
    case P_BACKGROUND_COLOR:
        return 1u << CHANNEL_BACKGROUND;
    case P_BACKGROUND:
        return 1u << CHANNEL_BACKGROUND | 1u << CHANNEL_POSITION;
    case P_BORDER_TOP_COLOR:
    case P_BORDER_RIGHT_COLOR:
    case P_BORDER_BOTTOM_COLOR:
    case P_BORDER_LEFT_COLOR:
    case P_BORDER_COLOR:
    case P_BORDER:
    case P_BORDER_TOP:
    case P_BORDER_RIGHT:
    case P_BORDER_BOTTOM:
    case P_BORDER_LEFT:
        return 1u << CHANNEL_BORDER_COLOR;
    case P_OUTLINE_COLOR:
    case P_OUTLINE:
        return 1u << CHANNEL_OUTLINE_COLOR;
    case P_BACKGROUND_POSITION:
    case P_BACKGROUND_POSITION_X:
    case P_BACKGROUND_POSITION_Y:
        return 1u << CHANNEL_POSITION;
    case P_VISIBILITY:
        return 1u << CHANNEL_VISIBILITY;
    case P_TOP:
    case P_RIGHT:
    case P_BOTTOM:
    case P_LEFT:
    case P_INSET:
        return 1u << CHANNEL_INSET;
    case P_WIDTH:
        return 1u << CHANNEL_WIDTH;
    case P_HEIGHT:
        return 1u << CHANNEL_HEIGHT;
    case P_MAX_HEIGHT:
        return 1u << CHANNEL_MAX_HEIGHT;
    case P_MARGIN_TOP:
    case P_MARGIN_RIGHT:
    case P_MARGIN_BOTTOM:
    case P_MARGIN_LEFT:
    case P_MARGIN:
        return 1u << CHANNEL_MARGIN;
    case P_PADDING_TOP:
    case P_PADDING_RIGHT:
    case P_PADDING_BOTTOM:
    case P_PADDING_LEFT:
    case P_PADDING:
        return 1u << CHANNEL_PADDING;
    default:
        return 0;
    }
}

/* An angle in hundredths of a degree, as it is: rotations may go round more than once */
static bool turn_value(const token_t *t, int32_t *out)
{
    if (t->type == TK_NUMBER && !t->number)
        *out = 0;
    else if (t->type != TK_DIMENSION)
        return false;
    else if (word_is(t->text, t->length, "deg"))
        *out = t->number / 10;
    else if (word_is(t->text, t->length, "grad"))
        *out = scale(t->number, 9, 100);
    else if (word_is(t->text, t->length, "rad"))
        *out = scale(t->number, 18000, 3142);
    else if (word_is(t->text, t->length, "turn"))
    {
        int64_t turns = (int64_t)t->number * 36; /* hundredths of a degree, kept in range */
        *out = turns > INT32_MAX ? INT32_MAX : turns < -INT32_MAX ? -INT32_MAX : (int32_t)turns;
    }
    else
        return false;
    return true;
}

/* The arguments of a function, without the commas; limit + 1 when there are more */
static unsigned arguments(const token_t *f, token_t *out, unsigned limit)
{
    token_t all[TOKEN_LIMIT];
    unsigned n = tokenize(f->args, f->args + f->args_length, all, TOKEN_LIMIT), count = 0;
    for (unsigned i = 0; i < n; ++i)
        if (all[i].type != TK_COMMA)
        {
            if (count == limit)
                return limit + 1;
            out[count++] = all[i];
        }
    return count;
}

/* A number or percentage in 1/10000 */
static bool ratio_value(const context_t *c, const token_t *t, int32_t *out)
{
    int32_t value;
    if (t->type == TK_PERCENT)
        value = t->number / 100;
    else if (!get_number(c, t, &value))
        return false;
    *out = limit(value, -1000000, 1000000) * 10;
    return true;
}

static bool translate_value(const context_t *c, const token_t *t, transform_t *op, int axis)
{
    length_t length;
    if (!get_length(c, t, &length, true))
        return false;
    op->v[axis] = length.px;
    op->percent[axis] = length.percent;
    return true;
}

/* One function of transform; skip for those that change nothing seen from the front */
static bool transform_function(const context_t *c, const token_t *f, transform_t *op, bool *skip)
{
    static const char *const names[] = {
        "translate", "translatex", "translatey", "translate3d", "translatez", "scale",
        "scalex",    "scaley",     "scale3d",    "scalez",      "rotate",     "rotatez",
        "rotatex",   "rotatey",    "rotate3d",   "skew",        "skewx",      "skewy",
        "matrix",    "matrix3d",   "perspective", 0};
    int which = -1;
    for (int i = 0; names[i] && which < 0; ++i)
        if (word_is(f->text, f->length, names[i]))
            which = i;
    token_t a[17];
    unsigned n = arguments(f, a, 16);
    *op = (transform_t){0};
    *skip = false;
    switch (which)
    {
    case 0: /* translate */
        op->kind = XF_TRANSLATE;
        return (n == 1 || n == 2) && translate_value(c, &a[0], op, 0) &&
               (n == 1 || translate_value(c, &a[1], op, 1));
    case 1:
    case 2:
        op->kind = XF_TRANSLATE;
        return n == 1 && translate_value(c, &a[0], op, which - 1);
    case 3:
    {
        length_t z;
        op->kind = XF_TRANSLATE;
        return n == 3 && translate_value(c, &a[0], op, 0) && translate_value(c, &a[1], op, 1) &&
               get_length(c, &a[2], &z, false);
    }
    case 4:
    {
        length_t z;
        *skip = true;
        return n == 1 && get_length(c, &a[0], &z, false);
    }
    case 5: /* scale */
        op->kind = XF_SCALE;
        if ((n != 1 && n != 2) || !ratio_value(c, &a[0], &op->v[0]))
            return false;
        op->v[1] = op->v[0];
        return n == 1 || ratio_value(c, &a[1], &op->v[1]);
    case 6:
    case 7:
        op->kind = XF_SCALE;
        op->v[0] = op->v[1] = 10000;
        return n == 1 && ratio_value(c, &a[0], &op->v[which - 6]);
    case 8:
    {
        int32_t z;
        op->kind = XF_SCALE;
        return n == 3 && ratio_value(c, &a[0], &op->v[0]) && ratio_value(c, &a[1], &op->v[1]) &&
               ratio_value(c, &a[2], &z);
    }
    case 9:
    {
        int32_t z;
        *skip = true;
        return n == 1 && ratio_value(c, &a[0], &z);
    }
    case 10:
    case 11:
        op->kind = XF_ROTATE;
        return n == 1 && turn_value(&a[0], &op->v[0]);
    case 12:
    case 13:
        op->kind = which == 12 ? XF_ROTATE_X : XF_ROTATE_Y;
        return n == 1 && turn_value(&a[0], &op->v[0]);
    case 14: /* rotate3d: about the z axis only */
    {
        int32_t x, y, z;
        if (n != 4 || !get_number(c, &a[0], &x) || !get_number(c, &a[1], &y) ||
            !get_number(c, &a[2], &z) || !turn_value(&a[3], &op->v[0]))
            return false;
        op->kind = XF_ROTATE;
        if (z < 0)
            op->v[0] = -op->v[0];
        *skip = x || y || !z;
        return true;
    }
    case 15:
        op->kind = XF_SKEW;
        return (n == 1 || n == 2) && turn_value(&a[0], &op->v[0]) &&
               (n == 1 || turn_value(&a[1], &op->v[1]));
    case 16:
    case 17:
        op->kind = XF_SKEW;
        return n == 1 && turn_value(&a[0], &op->v[which - 16]);
    case 18:
    case 19:
    {
        /* matrix3d gives its 2D part: a b at 0 1, c d at 4 5, e f at 12 13 */
        static const unsigned places[2][6] = {{0, 1, 2, 3, 4, 5}, {0, 1, 4, 5, 12, 13}};
        if (n != (which == 18 ? 6u : 16u))
            return false;
        int32_t v[16];
        for (unsigned i = 0; i < n; ++i)
            if (!get_number(c, &a[i], &v[i]))
                return false;
        op->kind = XF_MATRIX;
        for (unsigned i = 0; i < 6; ++i)
        {
            int32_t value = limit(v[places[which - 18][i]], -1000000000, 1000000000);
            op->v[i] = i < 4 ? scale(limit(value, -30000000, 30000000), 8192, 125)
                             : value / 1000;
        }
        return true;
    }
    case 20:
    {
        length_t d;
        *skip = true;
        return n == 1 && (is_word(&a[0], "none") || get_length(c, &a[0], &d, false));
    }
    default:
        return false;
    }
}

static bool transform_value(context_t *c, const token_t *t, unsigned n)
{
    if (n == 1 && is_word(&t[0], "none"))
    {
        if (!c->validate)
            c->style->transform = 0, c->style->transform_count = 0;
        return true;
    }
    transform_t ops[TRANSFORM_LIMIT];
    unsigned count = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        bool skip;
        transform_t op;
        if (t[i].type != TK_FUNCTION || !t[i].length || !transform_function(c, &t[i], &op, &skip))
            return false;
        if (skip)
            continue;
        if (count == TRANSFORM_LIMIT)
            return false;
        ops[count++] = op;
    }
    if (c->validate)
        return true;
    transform_t *kept = count ? page_alloc(count * (uint32_t)sizeof(transform_t)) : 0;
    if (count && !kept)
        return false;
    for (unsigned i = 0; i < count; ++i)
        kept[i] = ops[i];
    c->style->transform = kept;
    c->style->transform_count = (uint8_t)count;
    return true;
}

/* A time in ms */
static bool time_value(const token_t *t, int32_t *out)
{
    if (t->type == TK_NUMBER && !t->number)
        *out = 0;
    else if (t->type != TK_DIMENSION)
        return false;
    else if (word_is(t->text, t->length, "s"))
        *out = t->number;
    else if (word_is(t->text, t->length, "ms"))
        *out = t->number / 1000;
    else
        return false;
    return true;
}

static easing_t bezier(int16_t x1, int16_t y1, int16_t x2, int16_t y2)
{
    return (easing_t){.kind = EASE_BEZIER, .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2};
}

static bool easing_value(const context_t *c, const token_t *t, easing_t *out)
{
    static const char *const words[] = {"ease",       "linear",   "ease-in", "ease-out",
                                        "ease-in-out", "step-start", "step-end", 0};
    switch (keyword(t, words))
    {
    case 0:
        *out = bezier(250, 100, 250, 1000);
        return true;
    case 1:
        *out = bezier(0, 0, 1000, 1000);
        return true;
    case 2:
        *out = bezier(420, 0, 1000, 1000);
        return true;
    case 3:
        *out = bezier(0, 0, 580, 1000);
        return true;
    case 4:
        *out = bezier(420, 0, 580, 1000);
        return true;
    case 5:
    case 6:
        *out = (easing_t){.kind = EASE_STEPS, .steps = 1, .jump = t->length == 10 ? 1 : 0};
        return true;
    default:
        break;
    }
    if (t->type != TK_FUNCTION)
        return false;
    token_t a[TOKEN_LIMIT + 1];
    unsigned n = arguments(t, a, TOKEN_LIMIT);
    if (word_is(t->text, t->length, "cubic-bezier"))
    {
        int32_t v[4];
        if (n != 4)
            return false;
        for (unsigned i = 0; i < 4; ++i)
            if (!get_number(c, &a[i], &v[i]))
                return false;
        if (v[0] < 0 || v[0] > 1000 || v[2] < 0 || v[2] > 1000)
            return false;
        *out = bezier((int16_t)v[0], (int16_t)limit(v[1], -10000, 10000), (int16_t)v[2],
                      (int16_t)limit(v[3], -10000, 10000));
        return true;
    }
    if (word_is(t->text, t->length, "steps"))
    {
        static const char *const jumps[] = {"jump-end", "end",       "jump-start",
                                            "start",    "jump-none", "jump-both", 0};
        static const uint8_t kinds[] = {0, 0, 1, 1, 2, 3};
        int32_t count;
        if ((n != 1 && n != 2) || !get_number(c, &a[0], &count) || count < 1000 || count % 1000)
            return false;
        int jump = n == 2 ? keyword(&a[1], jumps) : 0;
        if (jump < 0 || (kinds[jump] == 2 && count < 2000))
            return false;
        *out = (easing_t){.kind = EASE_STEPS,
                          .steps = (uint8_t)(count > 255000 ? 255 : count / 1000),
                          .jump = kinds[jump]};
        return true;
    }
    if (word_is(t->text, t->length, "linear"))
    {
        *out = bezier(0, 0, 1000, 1000);
        return n > 0;
    }
    return false;
}

/* The values between commas: their starts and token counts */
static unsigned comma_parts(const token_t *t, unsigned n, unsigned *starts, unsigned *counts)
{
    unsigned parts = 0, start = 0;
    for (unsigned i = 0; i <= n; ++i)
        if (i == n || t[i].type == TK_COMMA)
        {
            if (parts == ANIMATION_LIMIT)
                break;
            starts[parts] = start;
            counts[parts++] = i - start;
            start = i + 1;
        }
    return parts;
}

static const animation_t animation_initial = {
    .iterations = 1000, .easing = {EASE_BEZIER, 0, 0, 0, 250, 100, 250, 1000}};

static animations_t *own_animations(context_t *c)
{
    animations_t *list = page_alloc(sizeof(animations_t));
    if (!list)
        return 0;
    if (c->style->animations)
        *list = *c->style->animations;
    else
        for (unsigned i = 0; i < ANIMATION_LIMIT; ++i)
            list->items[i] = animation_initial;
    c->style->animations = list;
    return list;
}

static transitions_t *own_transitions(context_t *c)
{
    transitions_t *list = page_alloc(sizeof(transitions_t));
    if (!list)
        return 0;
    if (c->style->transitions)
        *list = *c->style->transitions;
    else
    {
        *list = (transitions_t){0};
        for (unsigned i = 0; i < ANIMATION_LIMIT; ++i)
        {
            list->channels[i] = CHANNELS_ALL;
            list->easing[i] = animation_initial.easing;
        }
    }
    c->style->transitions = list;
    return list;
}

/* The name of an animation: an identifier or a string, kept as written */
static bool animation_name(const token_t *t, const char **out, uint32_t *length)
{
    if (is_word(t, "none"))
        *out = 0;
    else if (t->type == TK_IDENT || t->type == TK_STRING)
        *out = t->text, *length = t->length;
    else
        return false;
    return true;
}

/* One longhand of animation or transition, field of A_ or T_ */
static bool animation_part(const context_t *c, unsigned field, bool transition, const token_t *t,
                           animation_t *a, uint32_t *channels)
{
    if (transition)
    {
        if (field == T_PROPERTY)
        {
            if (is_word(t, "all"))
                *channels = CHANNELS_ALL;
            else if (is_word(t, "none"))
                *channels = 0;
            else if (t->type == TK_IDENT)
            {
                int id = find_property(t->text, t->length);
                *channels = id < 0 ? 0 : channels_of((unsigned)id);
            }
            else
                return false;
            return true;
        }
        field = field == T_DURATION ? A_DURATION : field == T_EASING ? A_EASING : A_DELAY;
    }
    static const char *const directions[] = {"normal", "reverse", "alternate", "alternate-reverse",
                                             0};
    static const char *const fills[] = {"none", "backwards", "forwards", "both", 0};
    int word;
    switch (field)
    {
    case A_DURATION:
        if (is_word(t, "auto"))
            return a->duration = 0, true;
        return time_value(t, &a->duration) && a->duration >= 0;
    case A_EASING:
        return easing_value(c, t, &a->easing);
    case A_DELAY:
        return time_value(t, &a->delay);
    case A_ITERATIONS:
        if (is_word(t, "infinite"))
            return a->iterations = -1, true;
        return get_number(c, t, &a->iterations) && a->iterations >= 0;
    case A_DIRECTION:
        word = keyword(t, directions);
        a->direction = (uint8_t)(word == 1 ? DIRECTION_REVERSE : word == 2 ? DIRECTION_ALTERNATE
                                 : word == 3 ? DIRECTION_ALTERNATE | DIRECTION_REVERSE : 0);
        return word >= 0;
    case A_FILL:
        word = keyword(t, fills);
        a->fill = (uint8_t)(word < 0 ? 0 : word);
        return word >= 0;
    case A_STATE:
        a->paused = is_word(t, "paused");
        return a->paused || is_word(t, "running");
    default:
        return false;
    }
}

/* A longhand of animation or transition: a list with one value each */
static bool animation_longhand(context_t *c, unsigned field, bool transition, const token_t *t,
                               unsigned n)
{
    unsigned starts[ANIMATION_LIMIT], counts[ANIMATION_LIMIT];
    unsigned parts = comma_parts(t, n, starts, counts);
    animation_t values[ANIMATION_LIMIT];
    uint32_t channels[ANIMATION_LIMIT], lengths[ANIMATION_LIMIT];
    for (unsigned i = 0; i < parts; ++i)
    {
        values[i] = animation_initial;
        if (counts[i] != 1)
            return false;
        if (!transition && field == A_NAME
                ? !animation_name(&t[starts[i]], &values[i].name, &lengths[i])
                : !animation_part(c, field, transition, &t[starts[i]], &values[i], &channels[i]))
            return false;
    }
    if (c->validate)
        return true;
    if (transition)
    {
        transitions_t *list = own_transitions(c);
        if (!list)
            return false;
        list->counts[field] = (uint8_t)parts;
        for (unsigned i = 0; i < parts; ++i)
            if (field == T_PROPERTY)
                list->channels[i] = channels[i];
            else if (field == T_DURATION)
                list->duration[i] = values[i].duration;
            else if (field == T_EASING)
                list->easing[i] = values[i].easing;
            else
                list->delay[i] = values[i].delay;
        return true;
    }
    animations_t *list = own_animations(c);
    if (!list)
        return false;
    list->counts[field] = (uint8_t)parts;
    for (unsigned i = 0; i < parts; ++i)
    {
        animation_t *item = &list->items[i];
        switch (field)
        {
        case A_NAME:
            item->name = values[i].name ? page_text(values[i].name, lengths[i]) : 0;
            break;
        case A_DURATION:
            item->duration = values[i].duration;
            break;
        case A_EASING:
            item->easing = values[i].easing;
            break;
        case A_DELAY:
            item->delay = values[i].delay;
            break;
        case A_ITERATIONS:
            item->iterations = values[i].iterations;
            break;
        case A_DIRECTION:
            item->direction = values[i].direction;
            break;
        case A_FILL:
            item->fill = values[i].fill;
            break;
        default:
            item->paused = values[i].paused;
            break;
        }
    }
    return true;
}

/* The animation and transition shorthands: each part in any order, the first time the duration
   and the second the delay */
static bool animation_shorthand(context_t *c, bool transition, const token_t *t, unsigned n)
{
    unsigned starts[ANIMATION_LIMIT], counts[ANIMATION_LIMIT];
    unsigned parts = comma_parts(t, n, starts, counts);
    animation_t values[ANIMATION_LIMIT];
    uint32_t channels[ANIMATION_LIMIT], lengths[ANIMATION_LIMIT];
    for (unsigned i = 0; i < parts; ++i)
    {
        animation_t *a = &values[i];
        *a = animation_initial;
        channels[i] = CHANNELS_ALL;
        bool times = false, named = false, eased = false, counted = false, directed = false,
             filled = false, stated = false;
        for (unsigned k = starts[i]; k < starts[i] + counts[i]; ++k)
        {
            const token_t *p = &t[k];
            int32_t time;
            animation_t probe = *a;
            if (p->type == TK_DIMENSION && time_value(p, &time))
            {
                if (times)
                    a->delay = time;
                else if (time < 0)
                    return false;
                else
                    a->duration = time, times = true;
                continue;
            }
            if (!eased && easing_value(c, p, &probe.easing))
            {
                a->easing = probe.easing, eased = true;
                continue;
            }
            if (transition)
            {
                if (named || p->type != TK_IDENT ||
                    !animation_part(c, T_PROPERTY, true, p, a, &channels[i]))
                    return false;
                named = true;
                continue;
            }
            if (!counted && animation_part(c, A_ITERATIONS, false, p, &probe, 0))
                a->iterations = probe.iterations, counted = true;
            else if (!directed && animation_part(c, A_DIRECTION, false, p, &probe, 0))
                a->direction = probe.direction, directed = true;
            else if (!filled && animation_part(c, A_FILL, false, p, &probe, 0))
                a->fill = probe.fill, filled = true;
            else if (!stated && animation_part(c, A_STATE, false, p, &probe, 0))
                a->paused = probe.paused, stated = true;
            else if (!named && animation_name(p, &a->name, &lengths[i]))
                named = true;
            else
                return false;
        }
    }
    if (c->validate)
        return true;
    if (transition)
    {
        transitions_t *list = own_transitions(c);
        if (!list)
            return false;
        for (unsigned f = 0; f < T_FIELDS; ++f)
            list->counts[f] = (uint8_t)parts;
        for (unsigned i = 0; i < parts; ++i)
        {
            list->channels[i] = channels[i];
            list->duration[i] = values[i].duration;
            list->easing[i] = values[i].easing;
            list->delay[i] = values[i].delay;
        }
        return true;
    }
    animations_t *list = own_animations(c);
    if (!list)
        return false;
    for (unsigned f = 0; f < A_FIELDS; ++f)
        list->counts[f] = (uint8_t)parts;
    for (unsigned i = 0; i < parts; ++i)
    {
        list->items[i] = values[i];
        if (values[i].name)
            list->items[i].name = page_text(values[i].name, lengths[i]);
    }
    return true;
}

static bool apply_longhand(context_t *c, unsigned id, const token_t *t, unsigned n)
{
    style_t *s = c->style;
    bool ok = true;
    if (!n)
        return false;
    if (n > 1 && id != P_FONT_FAMILY && id != P_CONTENT && id != P_BORDER_SPACING &&
        id != P_DISPLAY && id != P_TEXT_DECORATION_LINE && id != P_BACKGROUND_IMAGE &&
        id != P_FONT_VARIANT && id != P_MASK_IMAGE && id != P_MASK_SIZE && id != P_MASK_POSITION &&
        id != P_MASK_REPEAT && id != P_BACKDROP_FILTER && id != P_BACKGROUND_SIZE &&
        id != P_BACKGROUND_POSITION_X && id != P_BACKGROUND_POSITION_Y &&
        id != P_BACKGROUND_REPEAT && id != P_BOX_SHADOW && id != P_TEXT_SHADOW &&
        id != P_TEXT_OVERFLOW && id != P_FILL && id != P_STROKE &&
        !(id >= P_BORDER_TOP_LEFT_RADIUS && id <= P_BORDER_BOTTOM_LEFT_RADIUS) &&
        !(id >= P_GRID_TEMPLATE_COLUMNS && id <= P_GRID_COLUMN_END) && id != P_OBJECT_POSITION &&
        id != P_ASPECT_RATIO && !(id >= P_TRANSFORM && id <= P_TRANSITION_DELAY))
        return false;
    switch (id)
    {
    case P_TRANSFORM:
        return transform_value(c, t, n);
    case P_TRANSFORM_ORIGIN:
    {
        length_t place[2];
        if (!position_value(c, t, n, place) && (n != 3 || !position_value(c, t, 2, place)))
            return false;
        if (!c->validate)
            s->transform_origin[0] = place[0], s->transform_origin[1] = place[1];
        return true;
    }
    case P_ANIMATION_NAME:
    case P_ANIMATION_DURATION:
    case P_ANIMATION_TIMING_FUNCTION:
    case P_ANIMATION_DELAY:
    case P_ANIMATION_ITERATION_COUNT:
    case P_ANIMATION_DIRECTION:
    case P_ANIMATION_FILL_MODE:
    case P_ANIMATION_PLAY_STATE:
        return animation_longhand(c, id - P_ANIMATION_NAME, false, t, n);
    case P_TRANSITION_PROPERTY:
    case P_TRANSITION_DURATION:
    case P_TRANSITION_TIMING_FUNCTION:
    case P_TRANSITION_DELAY:
        return animation_longhand(c, id - P_TRANSITION_PROPERTY, true, t, n);
    case P_DISPLAY:
    {
        static const char *const words[] = {"none",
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
                                            "table-column-group",
                                            "flex",
                                            "inline-flex",
                                            "grid",
                                            "inline-grid",
                                            "flow-root",
                                            "contents",
                                            "run-in",
                                            "ruby",
                                            "ruby-text",
                                            "-webkit-box",
                                            "-webkit-inline-box",
                                            "-ms-flexbox",
                                            "-webkit-flex",
                                            "flow",
                                            0};
        static const uint8_t values[] = {DISPLAY_NONE,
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
                                         DISPLAY_TABLE_COLUMN,
                                         DISPLAY_FLEX,
                                         DISPLAY_INLINE_FLEX,
                                         DISPLAY_GRID,
                                         DISPLAY_INLINE_GRID,
                                         DISPLAY_BLOCK,
                                         DISPLAY_CONTENTS,
                                         DISPLAY_BLOCK,
                                         DISPLAY_INLINE,
                                         DISPLAY_INLINE,
                                         DISPLAY_BLOCK,
                                         DISPLAY_INLINE_BLOCK,
                                         DISPLAY_FLEX,
                                         DISPLAY_FLEX,
                                         DISPLAY_BLOCK};
        int k = keyword(&t[0], words);
        if (n == 2)
        {
            /* outer and inner: block flow, inline flex, block flow-root and the like */
            int inner = keyword(&t[1], words);
            bool outer_inline = is_word(&t[0], "inline");
            if (!(is_word(&t[0], "block") || outer_inline) || inner < 0)
                return false;
            uint8_t display = values[inner];
            if (outer_inline)
                display = display == DISPLAY_FLEX    ? DISPLAY_INLINE_FLEX
                          : display == DISPLAY_TABLE ? DISPLAY_INLINE_TABLE
                          : display == DISPLAY_GRID  ? DISPLAY_INLINE_GRID
                          : is_word(&t[1], "flow")   ? DISPLAY_INLINE
                                                     : DISPLAY_INLINE_BLOCK;
            if (!c->validate)
            {
                s->display = display;
                s->flow_root = is_word(&t[1], "flow-root");
            }
            return true;
        }
        if (k < 0 || n != 1)
            return false;
        if (!c->validate)
        {
            s->display = values[k];
            s->flow_root = k == 19;
        }
        return true;
    }
    case P_POSITION:
    {
        static const char *const words[] = {"static", "relative",       "absolute", "fixed",
                                            "sticky", "-webkit-sticky", 0};
        static const uint8_t values[] = {POSITION_STATIC, POSITION_RELATIVE, POSITION_ABSOLUTE,
                                         POSITION_FIXED,  POSITION_RELATIVE, POSITION_RELATIVE};
        int k = keyword(&t[0], words);
        if (k < 0)
            return false;
        if (!c->validate)
            s->position = values[k];
        return true;
    }
    case P_FLOAT:
    case P_CLEAR:
    {
        static const char *const words[] = {"none",         "left",       "right", "both",
                                            "inline-start", "inline-end", 0};
        static const uint8_t floats[] = {FLOAT_NONE, FLOAT_LEFT, FLOAT_RIGHT,
                                         0,          FLOAT_LEFT, FLOAT_RIGHT};
        static const uint8_t clears[] = {CLEAR_NONE, CLEAR_LEFT, CLEAR_RIGHT,
                                         CLEAR_BOTH, CLEAR_LEFT, CLEAR_RIGHT};
        int k = keyword(&t[0], words);
        if (k < 0 || (id == P_FLOAT && k == 3))
            return false;
        if (!c->validate)
        {
            if (id == P_FLOAT)
                s->float_side = floats[k];
            else
                s->clear = clears[k];
        }
        return true;
    }
    case P_TOP:
    case P_RIGHT:
    case P_BOTTOM:
    case P_LEFT:
        return length_value(c, &t[0], &s->inset[id - P_TOP], true, false, true);
    case P_WIDTH:
        return length_value(c, &t[0], &s->width, true, false, false);
    case P_HEIGHT:
        return length_value(c, &t[0], &s->height, true, false, false);
    case P_MIN_WIDTH:
        return length_value(c, &t[0], &s->min_width, true, false, false);
    case P_MIN_HEIGHT:
        return length_value(c, &t[0], &s->min_height, true, false, false);
    case P_MAX_WIDTH:
        return length_value(c, &t[0], &s->max_width, false, true, false) ||
               ((is_word(&t[0], "max-content") || is_word(&t[0], "fit-content")) &&
                length_value(c, &(token_t){.type = TK_IDENT, .text = "none", .length = 4},
                             &s->max_width, false, true, false));
    case P_MAX_HEIGHT:
        return length_value(c, &t[0], &s->max_height, false, true, false);
    case P_MARGIN_TOP:
    case P_MARGIN_RIGHT:
    case P_MARGIN_BOTTOM:
    case P_MARGIN_LEFT:
        return length_value(c, &t[0], &s->margin[id - P_MARGIN_TOP], true, false, true);
    case P_PADDING_TOP:
    case P_PADDING_RIGHT:
    case P_PADDING_BOTTOM:
    case P_PADDING_LEFT:
        return length_value(c, &t[0], &s->padding[id - P_PADDING_TOP], false, false, false);
    case P_BORDER_TOP_WIDTH:
    case P_BORDER_RIGHT_WIDTH:
    case P_BORDER_BOTTOM_WIDTH:
    case P_BORDER_LEFT_WIDTH:
        return border_width_value(c, &t[0], &s->border_width[id - P_BORDER_TOP_WIDTH]);
    case P_BORDER_TOP_STYLE:
    case P_BORDER_RIGHT_STYLE:
    case P_BORDER_BOTTOM_STYLE:
    case P_BORDER_LEFT_STYLE:
        return border_style_value(&t[0], &s->border_style[id - P_BORDER_TOP_STYLE], c->validate);
    case P_BORDER_TOP_COLOR:
    case P_BORDER_RIGHT_COLOR:
    case P_BORDER_BOTTOM_COLOR:
    case P_BORDER_LEFT_COLOR:
    {
        uint32_t color;
        bool current;
        if (!get_color(c, &t[0], &color, &current))
            return false;
        if (!c->validate)
        {
            s->border_color[id - P_BORDER_TOP_COLOR] = color;
            c->current_border[id - P_BORDER_TOP_COLOR] = current;
        }
        return true;
    }
    case P_BOX_SIZING:
        if (!is_word(&t[0], "border-box") && !is_word(&t[0], "content-box") &&
            !is_word(&t[0], "padding-box"))
            return false;
        if (!c->validate)
            s->border_box = is_word(&t[0], "border-box");
        return true;
    case P_COLOR:
    {
        uint32_t color;
        context_t parent_context = *c;
        style_t parent_copy = *c->parent;
        parent_context.style = &parent_copy; /* currentcolor here means the parent's color */
        if (!get_color(&parent_context, &t[0], &color, 0))
            return false;
        if (!c->validate)
            s->color = color;
        return true;
    }
    case P_BACKGROUND_COLOR:
    {
        uint32_t color;
        if (!get_color(c, &t[0], &color, 0))
            return false;
        if (!c->validate)
            s->background = color;
        return true;
    }
    case P_BACKGROUND_IMAGE:
        return background_value(c, t, n, false);

    case P_BACKGROUND_SIZE:
    {
        unsigned first = 0;
        while (first < n && t[first].type != TK_COMMA)
            ++first;
        uint8_t kind;
        length_t size[2];
        if (!size_value(c, t, first, &kind, size))
            return false;
        if (!c->validate)
        {
            s->background_size_kind = kind;
            s->background_size[0] = size[0];
            s->background_size[1] = size[1];
        }
        return true;
    }
    case P_BACKGROUND_POSITION_X:
    case P_BACKGROUND_POSITION_Y:
    {
        unsigned first = 0;
        while (first < n && t[first].type != TK_COMMA)
            ++first;
        length_t place[2];
        bool across = id == P_BACKGROUND_POSITION_X;
        if (first != 1 ||
            (across ? is_word(&t[0], "top") || is_word(&t[0], "bottom")
                    : is_word(&t[0], "left") || is_word(&t[0], "right")) ||
            !position_value(c, t, 1, place))
            return false;
        if (!c->validate)
            s->background_position[across ? 0 : 1] =
                across || t[0].type != TK_IDENT || is_word(&t[0], "center") ? place[0] : place[1];
        return true;
    }
    case P_BACKGROUND_REPEAT:
    {
        unsigned first = 0;
        while (first < n && t[first].type != TK_COMMA)
            ++first;
        uint8_t repeat;
        if (!repeat_value(t, first, &repeat))
            return false;
        if (!c->validate)
            s->background_repeat = repeat;
        return true;
    }
    case P_BORDER_TOP_LEFT_RADIUS:
    case P_BORDER_TOP_RIGHT_RADIUS:
    case P_BORDER_BOTTOM_RIGHT_RADIUS:
    case P_BORDER_BOTTOM_LEFT_RADIUS:
    {
        unsigned corner = id - P_BORDER_TOP_LEFT_RADIUS;
        return radius_value(c, t, n, &s->radius[corner], &s->radius_y[corner]);
    }
    case P_BOX_SHADOW:
    case P_TEXT_SHADOW:
    {
        shadow_t found[SHADOW_LIMIT];
        unsigned count;
        if (!shadow_value(c, t, n, id == P_TEXT_SHADOW, found, &count))
            return false;
        if (c->validate)
            return true;
        shadow_t *kept = count ? page_alloc(count * (uint32_t)sizeof(shadow_t)) : 0;
        for (unsigned i = 0; kept && i < count; ++i)
            kept[i] = found[i];
        if (id == P_TEXT_SHADOW)
            s->text_shadow = kept;
        else
        {
            s->shadows = kept;
            s->shadow_count = kept ? (uint8_t)count : 0;
        }
        return true;
    }
    case P_OUTLINE_WIDTH:
        return border_width_value(c, &t[0], &s->outline_width);
    case P_OUTLINE_STYLE:
        if (is_word(&t[0], "auto"))
        {
            if (!c->validate)
                s->outline_style = BORDER_SOLID;
            return true;
        }
        return border_style_value(&t[0], &s->outline_style, c->validate);
    case P_OUTLINE_COLOR:
    {
        uint32_t color;
        bool current;
        if (is_word(&t[0], "invert") || is_word(&t[0], "auto"))
            color = s->color, current = true;
        else if (!get_color(c, &t[0], &color, &current))
            return false;
        if (!c->validate)
        {
            s->outline_color = color;
            c->current_outline = current;
        }
        return true;
    }
    case P_OUTLINE_OFFSET:
    {
        length_t length;
        if (!get_length(c, &t[0], &length, false))
            return false;
        if (!c->validate)
            s->outline_offset = (int16_t)limit(length.px, -500, 500);
        return true;
    }
    case P_GRID_TEMPLATE_COLUMNS:
        return track_list_value(c, t, n, &s->grid_columns);
    case P_GRID_TEMPLATE_ROWS:
        return track_list_value(c, t, n, &s->grid_rows);
    case P_GRID_TEMPLATE_AREAS:
        return areas_value(c, t, n, &s->areas);
    case P_GRID_AUTO_COLUMNS:
    case P_GRID_AUTO_ROWS:
    {
        track_t track;
        if (!track_value(c, &t[0], &track, false))
            return false;
        if (!c->validate)
            *(id == P_GRID_AUTO_COLUMNS ? &s->auto_columns : &s->auto_rows) = track;
        return true; /* more sizes than one: the first serves all */
    }
    case P_GRID_AUTO_FLOW:
        return flow_value(c, t, n, &s->grid_flow);
    case P_GRID_ROW_START:
    case P_GRID_COLUMN_START:
    case P_GRID_ROW_END:
    case P_GRID_COLUMN_END:
        return line_value(c, t, n, &s->grid_place[id - P_GRID_ROW_START]);
    case P_JUSTIFY_ITEMS:
    case P_JUSTIFY_SELF:
    {
        uint8_t value = is_word(&t[0], "legacy") ? PLACE_NORMAL : place_keyword(&t[0], &ok);
        if (!ok && !is_word(&t[0], "legacy"))
            return false;
        if (!c->validate)
            *(id == P_JUSTIFY_ITEMS ? &s->justify_items : &s->justify_self) = value;
        return true;
    }
    case P_OBJECT_FIT:
    {
        static const char *const fits[] = {"fill", "contain", "cover", "none", "scale-down", 0};
        for (unsigned k = 0; fits[k]; ++k)
            if (is_word(&t[0], fits[k]))
            {
                if (!c->validate)
                    s->object_fit = (uint8_t)k;
                return true;
            }
        return false;
    }
    case P_OBJECT_POSITION:
    {
        length_t place[2];
        if (!position_value(c, t, n, place))
            return false;
        if (!c->validate)
            s->object_position[0] = place[0], s->object_position[1] = place[1];
        return true;
    }
    case P_ASPECT_RATIO:
    {
        /* auto, a ratio such as 16 / 9 or 1.5, or both */
        bool automatic = false;
        int32_t parts[2] = {0, 1000};
        unsigned numbers = 0;
        bool slash = false;
        for (unsigned i = 0; i < n; ++i)
            if (is_word(&t[i], "auto") && !automatic)
                automatic = true;
            else if (t[i].type == TK_NUMBER && t[i].number >= 0 && numbers < 2 &&
                     (numbers == 0 || slash))
                parts[numbers++] = t[i].number;
            else if (t[i].type == TK_SLASH && numbers == 1 && !slash)
                slash = true;
            else
                return false;
        if ((slash && numbers != 2) || (!automatic && !numbers))
            return false;
        if (!c->validate)
        {
            bool usable = numbers && parts[0] > 0 && parts[1] > 0;
            s->ratio[0] = usable ? parts[0] : 0;
            s->ratio[1] = usable ? parts[1] : 0;
            s->ratio_auto = automatic;
        }
        return true;
    }
    case P_TEXT_OVERFLOW:
        if (n > 2 || t[0].type != TK_IDENT)
            return false;
        if (!c->validate)
            s->ellipsis = is_word(&t[n - 1], "ellipsis");
        return true;
    case P_FONT_FAMILY:
    {
        uint8_t web;
        uint8_t family = family_of(c, t, n, &web);
        if (!c->validate)
        {
            s->font_family = family == 255 ? media.family : family;
            s->web_family = web;
        }
        return true;
    }
    case P_MASK_IMAGE:
        /* The images as for backgrounds, kept apart: gradients and the first picture */
        return mask_value(c, t, n, false);
    case P_MASK_SIZE:
    case P_MASK_POSITION:
    case P_MASK_REPEAT:
    {
        /* As background-size, -position and -repeat, for the mask */
        unsigned first = 0;
        while (first < n && t[first].type != TK_COMMA)
            ++first;
        uint8_t kind = 0, repeat = 0;
        length_t pair[2];
        bool ok = id == P_MASK_SIZE       ? size_value(c, t, first, &kind, pair)
                  : id == P_MASK_POSITION ? position_value(c, t, first, pair)
                                          : repeat_value(t, first, &repeat);
        if (!ok || c->validate)
            return ok;
        if (id == P_MASK_SIZE)
        {
            s->mask_size_kind = kind;
            s->mask_size[0] = pair[0];
            s->mask_size[1] = pair[1];
        }
        else if (id == P_MASK_POSITION)
            s->mask_position[0] = pair[0], s->mask_position[1] = pair[1];
        else
            s->mask_repeat = repeat;
        return true;
    }
    case P_FONT_SIZE:
        return font_size_value(c, &t[0]);
    case P_FONT_WEIGHT:
        return font_weight_value(c, &t[0]);
    case P_FONT_STYLE:
        if (!is_word(&t[0], "normal") && !is_word(&t[0], "italic") && !is_word(&t[0], "oblique"))
            return false;
        if (!c->validate)
            s->italic = !is_word(&t[0], "normal");
        return true;
    case P_FONT_VARIANT:
        if (!c->validate)
            s->small_caps = is_word(&t[0], "small-caps") || is_word(&t[0], "all-small-caps");
        return t[0].type == TK_IDENT;
    case P_LINE_HEIGHT:
        return line_height_value(c, &t[0]);
    case P_TEXT_ALIGN:
    {
        static const char *const words[] = {"left",           "right",
                                            "center",         "justify",
                                            "start",          "end",
                                            "-webkit-center", "-moz-center",
                                            "-webkit-left",   "-webkit-right",
                                            "match-parent",   "-webkit-match-parent",
                                            "justify-all",    0};
        static const uint8_t values[] = {ALIGN_LEFT,   ALIGN_RIGHT, ALIGN_CENTER, ALIGN_JUSTIFY,
                                         ALIGN_LEFT,   ALIGN_RIGHT, ALIGN_CENTER, ALIGN_CENTER,
                                         ALIGN_LEFT,   ALIGN_RIGHT, 255,          255,
                                         ALIGN_JUSTIFY};
        int k = keyword(&t[0], words);
        if (k < 0)
            return false;
        if (!c->validate)
            s->text_align = values[k] == 255 ? c->parent->text_align : values[k];
        return true;
    }
    case P_TEXT_DECORATION_LINE:
    {
        uint8_t lines = 0;
        for (unsigned i = 0; i < n; ++i)
        {
            if (is_word(&t[i], "underline"))
                lines |= DECORATION_UNDERLINE;
            else if (is_word(&t[i], "overline"))
                lines |= DECORATION_OVERLINE;
            else if (is_word(&t[i], "line-through"))
                lines |= DECORATION_THROUGH;
            else if (!is_word(&t[i], "none") && !is_word(&t[i], "blink"))
                return false;
        }
        if (!c->validate)
            s->decoration = lines;
        return true;
    }
    case P_TEXT_DECORATION_COLOR:
    {
        uint32_t color;
        bool current;
        if (!get_color(c, &t[0], &color, &current))
            return false;
        if (!c->validate)
        {
            s->decoration_color = color;
            c->current_decoration = current;
        }
        return true;
    }
    case P_TEXT_TRANSFORM:
    {
        static const char *const words[] = {"none",       "uppercase",  "lowercase",
                                            "capitalize", "full-width", 0};
        static const uint8_t values[] = {TRANSFORM_NONE, TRANSFORM_UPPER, TRANSFORM_LOWER,
                                         TRANSFORM_CAPITALIZE, TRANSFORM_NONE};
        int k = keyword(&t[0], words);
        if (k < 0)
            return false;
        if (!c->validate)
            s->text_transform = values[k];
        return true;
    }
    case P_TEXT_INDENT:
    {
        length_t length;
        if (!get_length(c, &t[0], &length, true))
            return false;
        if (!c->validate)
        {
            s->text_indent_px = length.px;
            s->text_indent_percent = length.percent;
        }
        return true;
    }
    case P_WHITE_SPACE:
    {
        static const char *const words[] = {"normal",   "nowrap",       "pre", "pre-wrap",
                                            "pre-line", "break-spaces", 0};
        static const uint8_t values[] = {SPACE_NORMAL,   SPACE_NOWRAP,   SPACE_PRE,
                                         SPACE_PRE_WRAP, SPACE_PRE_LINE, SPACE_PRE_WRAP};
        int k = keyword(&t[0], words);
        if (k < 0)
            return false;
        if (!c->validate)
            s->white_space = values[k];
        return true;
    }
    case P_VERTICAL_ALIGN:
    {
        static const char *const words[] = {"baseline", "sub",      "super",       "top", "middle",
                                            "bottom",   "text-top", "text-bottom", 0};
        int k = keyword(&t[0], words);
        if (k >= 0)
        {
            if (!c->validate)
                s->vertical_align = (uint8_t)k;
            return true;
        }
        length_t length;
        if (!get_length(c, &t[0], &length, true))
            return false;
        if (!c->validate)
        {
            s->vertical_align = VALIGN_LENGTH;
            s->vertical_shift = length.px + scale(line_height_of(s), length.percent, 10000);
        }
        return true;
    }
    case P_VISIBILITY:
        if (!is_word(&t[0], "visible") && !is_word(&t[0], "hidden") && !is_word(&t[0], "collapse"))
            return false;
        if (!c->validate)
            s->hidden = !is_word(&t[0], "visible");
        return true;
    case P_POINTER_EVENTS:
        /* The SVG values count as auto. */
        if (t[0].type != TK_IDENT)
            return false;
        if (!c->validate)
            s->no_pointer = is_word(&t[0], "none");
        return true;
    case P_OVERFLOW_X:
    case P_OVERFLOW_Y:
    {
        static const char *const words[] = {"visible", "hidden",  "clip", "scroll",
                                            "auto",    "overlay", 0};
        int k = keyword(&t[0], words);
        if (k < 0)
            return false;
        if (!c->validate)
            c->overflow[id - P_OVERFLOW_X] = (uint8_t)k;
        return true;
    }
    case P_LIST_STYLE_TYPE:
    {
        static const char *const words[] = {"none",
                                            "disc",
                                            "circle",
                                            "square",
                                            "decimal",
                                            "decimal-leading-zero",
                                            "lower-alpha",
                                            "lower-latin",
                                            "upper-alpha",
                                            "upper-latin",
                                            "lower-roman",
                                            "upper-roman",
                                            "lower-greek",
                                            "disclosure-closed",
                                            "disclosure-open",
                                            0};
        static const uint8_t values[] = {LIST_NONE,           LIST_DISC,
                                         LIST_CIRCLE,         LIST_SQUARE,
                                         LIST_DECIMAL,        LIST_DECIMAL_ZERO,
                                         LIST_LOWER_ALPHA,    LIST_LOWER_ALPHA,
                                         LIST_UPPER_ALPHA,    LIST_UPPER_ALPHA,
                                         LIST_LOWER_ROMAN,    LIST_UPPER_ROMAN,
                                         LIST_LOWER_GREEK,    LIST_DISCLOSURE_CLOSED,
                                         LIST_DISCLOSURE_OPEN};
        int k = keyword(&t[0], words);
        if (k < 0 && t[0].type != TK_STRING)
            return false;
        if (!c->validate)
            s->list_style = k < 0 ? LIST_NONE : values[k];
        return true;
    }
    case P_LIST_STYLE_POSITION:
        if (!is_word(&t[0], "inside") && !is_word(&t[0], "outside"))
            return false;
        if (!c->validate)
            s->list_inside = is_word(&t[0], "inside");
        return true;
    case P_BORDER_COLLAPSE:
        if (!is_word(&t[0], "collapse") && !is_word(&t[0], "separate"))
            return false;
        if (!c->validate)
            s->collapse = is_word(&t[0], "collapse");
        return true;
    case P_BORDER_SPACING:
    {
        length_t h, v;
        if (n > 2 || !get_length(c, &t[0], &h, false) || !get_length(c, &t[n - 1], &v, false) ||
            h.px < 0 || v.px < 0)
            return false;
        if (!c->validate)
        {
            s->border_spacing[0] = (int16_t)limit(h.px, 0, 1000);
            s->border_spacing[1] = (int16_t)limit(v.px, 0, 1000);
        }
        return true;
    }
    case P_CAPTION_SIDE:
        if (!is_word(&t[0], "top") && !is_word(&t[0], "bottom"))
            return false;
        if (!c->validate)
            s->caption_bottom = is_word(&t[0], "bottom");
        return true;
    case P_TABLE_LAYOUT:
        if (!is_word(&t[0], "auto") && !is_word(&t[0], "fixed"))
            return false;
        if (!c->validate)
            s->fixed_table = is_word(&t[0], "fixed");
        return true;
    case P_CONTENT:
    {
        const char *text = content_text(c, t, n);
        if (text == (const char *)-1)
            return false;
        if (!c->validate)
            s->content = text ? page_text(text, text_size(text)) : 0;
        return true;
    }
    case P_FLEX_DIRECTION:
    {
        static const char *const words[] = {"row", "row-reverse", "column", "column-reverse", 0};
        int k = keyword(&t[0], words);
        if (k < 0)
            return false;
        if (!c->validate)
            s->flex_direction = (uint8_t)k;
        return true;
    }
    case P_FLEX_WRAP:
        if (!is_word(&t[0], "nowrap") && !is_word(&t[0], "wrap") && !is_word(&t[0], "wrap-reverse"))
            return false;
        if (!c->validate)
            s->flex_wrap = !is_word(&t[0], "nowrap");
        return true;
    case P_JUSTIFY_CONTENT:
    case P_ALIGN_ITEMS:
    case P_ALIGN_SELF:
    case P_ALIGN_CONTENT:
    {
        uint8_t value = place_keyword(&t[0], &ok);
        if (!ok)
            return false;
        if (!c->validate)
        {
            if (id == P_JUSTIFY_CONTENT)
                s->justify_content = value;
            else if (id == P_ALIGN_ITEMS)
                s->align_items = value;
            else if (id == P_ALIGN_SELF)
                s->align_self = value;
            else
                s->align_content = value;
        }
        return true;
    }
    case P_FLEX_GROW:
    case P_FLEX_SHRINK:
    {
        int32_t number;
        if (!get_number(c, &t[0], &number) || number < 0)
            return false;
        if (!c->validate)
            *(id == P_FLEX_GROW ? &s->flex_grow : &s->flex_shrink) = number;
        return true;
    }
    case P_FLEX_BASIS:
        if (is_word(&t[0], "content"))
        {
            if (!c->validate)
                s->flex_basis = (length_t){0, 0, LENGTH_AUTO};
            return true;
        }
        return length_value(c, &t[0], &s->flex_basis, true, false, false);
    case P_ORDER:
        if (t[0].type != TK_NUMBER)
            return false;
        if (!c->validate)
            s->order = (int16_t)limit(t[0].number / 1000, -30000, 30000);
        return true;
    case P_ROW_GAP:
    case P_COLUMN_GAP:
        if (is_word(&t[0], "normal"))
        {
            if (!c->validate)
                s->gap[id - P_ROW_GAP] = (length_t){0, 0, LENGTH_FIXED};
            return true;
        }
        return length_value(c, &t[0], &s->gap[id - P_ROW_GAP], false, false, false);
    case P_LETTER_SPACING:
    {
        if (is_word(&t[0], "normal"))
        {
            if (!c->validate)
                s->letter_spacing = 0;
            return true;
        }
        quantity_t q;
        if (t[0].type == TK_NUMBER && !t[0].number)
            q.px64 = 0;
        else if (t[0].type != TK_DIMENSION || !calc_factor(c, &t[0], &q))
            return false;
        if (!c->validate)
            s->letter_spacing = q.px64;
        return true;
    }
    case P_OVERFLOW_WRAP:
        if (!is_word(&t[0], "normal") && !is_word(&t[0], "break-word") &&
            !is_word(&t[0], "anywhere"))
            return false;
        if (!c->validate)
            s->break_words = !is_word(&t[0], "normal");
        return true;
    case P_WORD_BREAK:
        if (t[0].type != TK_IDENT)
            return false;
        if (!c->validate)
            s->break_words = is_word(&t[0], "break-all") || is_word(&t[0], "break-word");
        return true;
    case P_OPACITY:
    {
        int32_t number;
        if (t[0].type == TK_PERCENT)
            number = t[0].number / 100;
        else if (!get_number(c, &t[0], &number))
            return false;
        if (!c->validate)
            s->opacity = limit(number, 0, 1000);
        return true;
    }
    case P_BACKDROP_FILTER:
    {
        /* blur(), saturate() and brightness(); other filters are left out */
        uint16_t blur = 0, saturate = 0, brightness = 0;
        if (n == 1 && is_word(&t[0], "none"))
            ;
        else
            for (unsigned i = 0; i < n; ++i)
            {
                if (t[i].type != TK_FUNCTION || !t[i].length)
                    return false;
                token_t args[4];
                unsigned count = tokenize(t[i].args, t[i].args + t[i].args_length, args, 4);
                if (word_is(t[i].text, t[i].length, "blur"))
                {
                    length_t length;
                    if (count && (!get_length(c, &args[0], &length, false) || length.px < 0))
                        return false;
                    blur = (uint16_t)(count ? limit(length.px, 0, 200) : 0);
                }
                else if (word_is(t[i].text, t[i].length, "saturate") ||
                         word_is(t[i].text, t[i].length, "brightness"))
                {
                    int32_t number = 1000;
                    if (count && args[0].type == TK_PERCENT)
                        number = args[0].number / 100;
                    else if (count && !get_number(c, &args[0], &number))
                        return false;
                    number = limit(number, 0, 5000);
                    if (t[i].text[0] == 's')
                        saturate = (uint16_t)(number + 1);
                    else
                        brightness = (uint16_t)(number + 1);
                }
            }
        if (!c->validate)
        {
            s->backdrop_blur = blur;
            s->backdrop_saturate = saturate;
            s->backdrop_brightness = brightness;
        }
        return true;
    }
    case P_Z_INDEX:
    {
        int32_t number = 0;
        if (!is_word(&t[0], "auto") && (!get_number(c, &t[0], &number) || number % 1000))
            return false;
        int32_t z = number / 1000;
        /* Overlays use values up to 2147483647, beyond thousandths: read again whole */
        if (t[0].type == TK_NUMBER && t[0].raw)
        {
            const char *p = t[0].raw;
            bool negative = *p == '-';
            if (*p == '-' || *p == '+')
                ++p;
            int64_t whole = 0;
            while (*p >= '0' && *p <= '9')
            {
                whole = whole < 10000000000ll ? whole * 10 + (*p - '0') : whole;
                ++p;
            }
            if (*p != '.' && *p != 'e' && *p != 'E')
                z = (int32_t)(negative ? (whole > 2147483648ll ? INT32_MIN : -whole)
                                       : (whole > 2147483647ll ? INT32_MAX : whole));
        }
        if (!c->validate)
            s->z_index = z;
        return true;
    }
    case P_FILL:
    case P_STROKE:
    {
        uint8_t kind;
        uint32_t color;
        const char *url;
        if (!paint_value(c, t, n, &kind, &color, &url))
            return false;
        svg_paint_t *svg = c->validate ? 0 : own_svg(c);
        if (svg && id == P_FILL)
            svg->fill_kind = kind, svg->fill = color, svg->fill_url = url;
        else if (svg)
            svg->stroke_kind = kind, svg->stroke = color, svg->stroke_url = url;
        return true;
    }
    case P_STROKE_WIDTH:
    {
        int32_t width;
        quantity_t q;
        if (t[0].type == TK_NUMBER)
            width = t[0].number * 64 / 1000;
        else if (t[0].type == TK_DIMENSION && calc_factor(c, &t[0], &q) && !q.is_number &&
                 !q.percent)
            width = q.px64;
        else
            return false;
        if (width < 0)
            return false;
        svg_paint_t *svg = c->validate ? 0 : own_svg(c);
        if (svg)
            svg->stroke_width = width;
        return true;
    }
    case P_FILL_OPACITY:
    case P_STROKE_OPACITY:
    {
        int32_t number;
        if (t[0].type == TK_PERCENT)
            number = t[0].number / 100;
        else if (!get_number(c, &t[0], &number))
            return false;
        svg_paint_t *svg = c->validate ? 0 : own_svg(c);
        if (svg)
            *(id == P_FILL_OPACITY ? &svg->fill_opacity : &svg->stroke_opacity) =
                (int16_t)limit(number, 0, 1000);
        return true;
    }
    case P_FILL_RULE:
    {
        if (!is_word(&t[0], "evenodd") && !is_word(&t[0], "nonzero"))
            return false;
        svg_paint_t *svg = c->validate ? 0 : own_svg(c);
        if (svg)
            svg->even_odd = is_word(&t[0], "evenodd");
        return true;
    }
    case P_STROKE_LINECAP:
    {
        uint8_t cap = is_word(&t[0], "butt")    ? CAP_BUTT
                      : is_word(&t[0], "round") ? CAP_ROUND
                      : is_word(&t[0], "square") ? CAP_SQUARE
                                                 : 255;
        if (cap == 255)
            return false;
        svg_paint_t *svg = c->validate ? 0 : own_svg(c);
        if (svg)
            svg->linecap = cap;
        return true;
    }
    case P_STROKE_LINEJOIN:
    {
        if (!is_word(&t[0], "miter") && !is_word(&t[0], "round") && !is_word(&t[0], "bevel") &&
            !is_word(&t[0], "miter-clip") && !is_word(&t[0], "arcs"))
            return false;
        svg_paint_t *svg = c->validate ? 0 : own_svg(c);
        if (svg)
            svg->round_join = is_word(&t[0], "round");
        return true;
    }
    default:
        return false;
    }
}

static bool apply_shorthand(context_t *c, unsigned id, const token_t *t, unsigned n)
{
    if (!n)
        return false;
    switch (id)
    {
    case P_ANIMATION:
        return animation_shorthand(c, false, t, n);
    case P_TRANSITION:
        return animation_shorthand(c, true, t, n);
    case P_MARGIN:
        return four_sides(c, P_MARGIN_TOP, t, n, 1);
    case P_PADDING:
        return four_sides(c, P_PADDING_TOP, t, n, 1);
    case P_INSET:
        return four_sides(c, P_TOP, t, n, 1);
    case P_BORDER_WIDTH:
        return four_sides(c, P_BORDER_TOP_WIDTH, t, n, 1);
    case P_BORDER_STYLE:
        return four_sides(c, P_BORDER_TOP_STYLE, t, n, 1);
    case P_BORDER_COLOR:
        return four_sides(c, P_BORDER_TOP_COLOR, t, n, 1);
    case P_BORDER:
        for (unsigned side = 0; side < 4; ++side)
            if (!border_side(c, side, t, n, true))
                return false;
        return true;
    case P_BORDER_TOP:
    case P_BORDER_RIGHT:
    case P_BORDER_BOTTOM:
    case P_BORDER_LEFT:
        return border_side(c, id - P_BORDER_TOP, t, n, true);
    case P_BORDER_INLINE:
        return border_side(c, LEFT, t, n, true) && border_side(c, RIGHT, t, n, true);
    case P_BORDER_BLOCK:
        return border_side(c, TOP, t, n, true) && border_side(c, BOTTOM, t, n, true);
    case P_MARGIN_INLINE:
    case P_MARGIN_BLOCK:
    case P_PADDING_INLINE:
    case P_PADDING_BLOCK:
    case P_INSET_INLINE:
    case P_INSET_BLOCK:
    {
        if (n > 2)
            return false;
        const uint8_t *longhands = shorthands[id - P_LONGHANDS];
        return apply_longhand(c, longhands[1], &t[0], 1) &&
               apply_longhand(c, longhands[2], &t[n - 1], 1);
    }
    case P_BACKGROUND:
        return background_value(c, t, n, true);
    case P_MASK:
        return mask_value(c, t, n, true);
    case P_BACKGROUND_POSITION:
    {
        unsigned first = 0;
        while (first < n && t[first].type != TK_COMMA)
            ++first;
        length_t place[2];
        if (!position_value(c, t, first, place))
            return false;
        if (!c->validate)
        {
            c->style->background_position[0] = place[0];
            c->style->background_position[1] = place[1];
        }
        return true;
    }
    case P_BORDER_RADIUS:
        return radii_value(c, t, n);
    case P_GRID_TEMPLATE:
        return template_value(c, t, n);
    case P_GRID:
        return grid_value(c, t, n);
    case P_GRID_ROW:
        return lines_value(c, t, n, 0, 2);
    case P_GRID_COLUMN:
        return lines_value(c, t, n, 1, 2);
    case P_GRID_AREA:
        return lines_value(c, t, n, 0, 4);
    case P_PLACE_ITEMS:
    case P_PLACE_SELF:
    case P_PLACE_CONTENT:
    {
        const uint8_t *longhands = shorthands[id - P_LONGHANDS];
        return n <= 2 && apply_longhand(c, longhands[1], &t[0], 1) &&
               apply_longhand(c, longhands[2], &t[n - 1], 1);
    }
    case P_OUTLINE:
    {
        bool width = false, style = false, color = false;
        if (!c->validate)
        {
            c->style->outline_width = (int16_t)scale(3, media.zoom, 100);
            c->style->outline_style = BORDER_NONE;
            c->current_outline = true;
        }
        for (unsigned i = 0; i < n; ++i)
            if (!style && apply_longhand(c, P_OUTLINE_STYLE, &t[i], 1))
                style = true;
            else if (!width && apply_longhand(c, P_OUTLINE_WIDTH, &t[i], 1))
                width = true;
            else if (!color && apply_longhand(c, P_OUTLINE_COLOR, &t[i], 1))
                color = true;
            else
                return false;
        return true;
    }
    case P_FONT:
        return font_value(c, t, n);
    case P_LIST_STYLE:
    {
        bool type = false, position = false;
        for (unsigned i = 0; i < n; ++i)
        {
            if (!position && (is_word(&t[i], "inside") || is_word(&t[i], "outside")))
                position = apply_longhand(c, P_LIST_STYLE_POSITION, &t[i], 1);
            else if (t[i].type == TK_FUNCTION && word_is(t[i].text, t[i].length, "url"))
                continue;
            else if (!type && apply_longhand(c, P_LIST_STYLE_TYPE, &t[i], 1))
                type = true;
            else if (!is_word(&t[i], "none"))
                return false;
        }
        if (!type && !c->validate)
            c->style->list_style = n == 1 && is_word(&t[0], "none") ? LIST_NONE : LIST_DISC;
        if (!position && !c->validate)
            c->style->list_inside = false;
        return true;
    }
    case P_FLEX:
        return flex_value(c, t, n);
    case P_FLEX_FLOW:
        for (unsigned i = 0; i < n; ++i)
            if (!apply_longhand(c, P_FLEX_DIRECTION, &t[i], 1) &&
                !apply_longhand(c, P_FLEX_WRAP, &t[i], 1))
                return false;
        return n <= 2;
    case P_GAP:
        return n <= 2 && apply_longhand(c, P_ROW_GAP, &t[0], 1) &&
               apply_longhand(c, P_COLUMN_GAP, &t[n - 1], 1);
    case P_OVERFLOW:
        return n <= 2 && apply_longhand(c, P_OVERFLOW_X, &t[0], 1) &&
               apply_longhand(c, P_OVERFLOW_Y, &t[n - 1], 1);
    case P_TEXT_DECORATION:
    {
        uint8_t lines = 0;
        bool have_color = false;
        for (unsigned i = 0; i < n; ++i)
        {
            uint32_t color;
            if (is_word(&t[i], "underline"))
                lines |= DECORATION_UNDERLINE;
            else if (is_word(&t[i], "overline"))
                lines |= DECORATION_OVERLINE;
            else if (is_word(&t[i], "line-through"))
                lines |= DECORATION_THROUGH;
            else if (is_word(&t[i], "none") || is_word(&t[i], "blink") || is_word(&t[i], "solid") ||
                     is_word(&t[i], "double") || is_word(&t[i], "dotted") ||
                     is_word(&t[i], "dashed") || is_word(&t[i], "wavy") ||
                     t[i].type == TK_DIMENSION || is_word(&t[i], "auto") ||
                     is_word(&t[i], "from-font"))
                continue;
            else if (!have_color && get_color(c, &t[i], &color, 0))
            {
                have_color = true;
                if (!c->validate)
                    apply_longhand(c, P_TEXT_DECORATION_COLOR, &t[i], 1);
            }
            else
                return false;
        }
        if (!c->validate)
        {
            c->style->decoration = lines;
            if (!have_color)
            {
                c->style->decoration_color = c->style->color;
                c->current_decoration = true;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

/* Copies one longhand for inherit, initial and unset. */
static void copy_longhand(context_t *c, unsigned id, const style_t *from)
{
    style_t *s = c->style;
    switch (id)
    {
    case P_DISPLAY:
        s->display = from->display;
        s->flow_root = from->flow_root;
        break;
    case P_POSITION:
        s->position = from->position;
        break;
    case P_FLOAT:
        s->float_side = from->float_side;
        break;
    case P_CLEAR:
        s->clear = from->clear;
        break;
    case P_TOP:
    case P_RIGHT:
    case P_BOTTOM:
    case P_LEFT:
        s->inset[id - P_TOP] = from->inset[id - P_TOP];
        break;
    case P_WIDTH:
        s->width = from->width;
        break;
    case P_HEIGHT:
        s->height = from->height;
        break;
    case P_MIN_WIDTH:
        s->min_width = from->min_width;
        break;
    case P_MIN_HEIGHT:
        s->min_height = from->min_height;
        break;
    case P_MAX_WIDTH:
        s->max_width = from->max_width;
        break;
    case P_MAX_HEIGHT:
        s->max_height = from->max_height;
        break;
    case P_MARGIN_TOP:
    case P_MARGIN_RIGHT:
    case P_MARGIN_BOTTOM:
    case P_MARGIN_LEFT:
        s->margin[id - P_MARGIN_TOP] = from->margin[id - P_MARGIN_TOP];
        break;
    case P_PADDING_TOP:
    case P_PADDING_RIGHT:
    case P_PADDING_BOTTOM:
    case P_PADDING_LEFT:
        s->padding[id - P_PADDING_TOP] = from->padding[id - P_PADDING_TOP];
        break;
    case P_BORDER_TOP_WIDTH:
    case P_BORDER_RIGHT_WIDTH:
    case P_BORDER_BOTTOM_WIDTH:
    case P_BORDER_LEFT_WIDTH:
        s->border_width[id - P_BORDER_TOP_WIDTH] = from->border_width[id - P_BORDER_TOP_WIDTH];
        break;
    case P_BORDER_TOP_STYLE:
    case P_BORDER_RIGHT_STYLE:
    case P_BORDER_BOTTOM_STYLE:
    case P_BORDER_LEFT_STYLE:
        s->border_style[id - P_BORDER_TOP_STYLE] = from->border_style[id - P_BORDER_TOP_STYLE];
        break;
    case P_BORDER_TOP_COLOR:
    case P_BORDER_RIGHT_COLOR:
    case P_BORDER_BOTTOM_COLOR:
    case P_BORDER_LEFT_COLOR:
        s->border_color[id - P_BORDER_TOP_COLOR] = from->border_color[id - P_BORDER_TOP_COLOR];
        c->current_border[id - P_BORDER_TOP_COLOR] = from == &initial;
        break;
    case P_BOX_SIZING:
        s->border_box = from->border_box;
        break;
    case P_COLOR:
        s->color = from->color;
        break;
    case P_BACKGROUND_COLOR:
        s->background = from->background;
        break;
    case P_BACKGROUND_IMAGE:
        s->background_image = from->background_image;
        s->background_base = from->background_base;
        s->layers = from->layers;
        s->layer_count = from->layer_count;
        break;

    case P_BACKGROUND_SIZE:
        s->background_size_kind = from->background_size_kind;
        s->background_size[0] = from->background_size[0];
        s->background_size[1] = from->background_size[1];
        break;
    case P_BACKGROUND_POSITION_X:
    case P_BACKGROUND_POSITION_Y:
        s->background_position[id - P_BACKGROUND_POSITION_X] =
            from->background_position[id - P_BACKGROUND_POSITION_X];
        break;
    case P_BACKGROUND_REPEAT:
        s->background_repeat = from->background_repeat;
        break;
    case P_BORDER_TOP_LEFT_RADIUS:
    case P_BORDER_TOP_RIGHT_RADIUS:
    case P_BORDER_BOTTOM_RIGHT_RADIUS:
    case P_BORDER_BOTTOM_LEFT_RADIUS:
        s->radius[id - P_BORDER_TOP_LEFT_RADIUS] = from->radius[id - P_BORDER_TOP_LEFT_RADIUS];
        s->radius_y[id - P_BORDER_TOP_LEFT_RADIUS] = from->radius_y[id - P_BORDER_TOP_LEFT_RADIUS];
        break;
    case P_BOX_SHADOW:
        s->shadows = from->shadows;
        s->shadow_count = from->shadow_count;
        break;
    case P_TEXT_SHADOW:
        s->text_shadow = from->text_shadow;
        break;
    case P_OUTLINE_WIDTH:
        s->outline_width = from->outline_width;
        break;
    case P_OUTLINE_STYLE:
        s->outline_style = from->outline_style;
        break;
    case P_OUTLINE_COLOR:
        s->outline_color = from->outline_color;
        c->current_outline = from == &initial;
        break;
    case P_OUTLINE_OFFSET:
        s->outline_offset = from->outline_offset;
        break;
    case P_TEXT_OVERFLOW:
        s->ellipsis = from->ellipsis;
        break;
    case P_GRID_TEMPLATE_COLUMNS:
        s->grid_columns = from->grid_columns;
        break;
    case P_GRID_TEMPLATE_ROWS:
        s->grid_rows = from->grid_rows;
        break;
    case P_GRID_TEMPLATE_AREAS:
        s->areas = from->areas;
        break;
    case P_GRID_AUTO_COLUMNS:
        s->auto_columns = from->auto_columns;
        break;
    case P_GRID_AUTO_ROWS:
        s->auto_rows = from->auto_rows;
        break;
    case P_GRID_AUTO_FLOW:
        s->grid_flow = from->grid_flow;
        break;
    case P_GRID_ROW_START:
    case P_GRID_COLUMN_START:
    case P_GRID_ROW_END:
    case P_GRID_COLUMN_END:
        s->grid_place[id - P_GRID_ROW_START] = from->grid_place[id - P_GRID_ROW_START];
        break;
    case P_JUSTIFY_ITEMS:
        s->justify_items = from->justify_items;
        break;
    case P_JUSTIFY_SELF:
        s->justify_self = from->justify_self;
        break;
    case P_OBJECT_FIT:
        s->object_fit = from->object_fit;
        break;
    case P_OBJECT_POSITION:
        s->object_position[0] = from->object_position[0];
        s->object_position[1] = from->object_position[1];
        break;
    case P_ASPECT_RATIO:
        s->ratio[0] = from->ratio[0];
        s->ratio[1] = from->ratio[1];
        s->ratio_auto = from->ratio_auto;
        break;
    case P_MASK_IMAGE:
        c->masked = false;
        s->masks = from->masks;
        s->mask_count = from->mask_count;
        s->mask_image = from->mask_image;
        s->mask_base = from->mask_base;
        break;
    case P_MASK_SIZE:
        s->mask_size_kind = from->mask_size_kind;
        s->mask_size[0] = from->mask_size[0];
        s->mask_size[1] = from->mask_size[1];
        break;
    case P_MASK_POSITION:
        s->mask_position[0] = from->mask_position[0];
        s->mask_position[1] = from->mask_position[1];
        break;
    case P_MASK_REPEAT:
        s->mask_repeat = from->mask_repeat;
        break;
    case P_FONT_FAMILY:
        s->font_family = from == &initial ? media.family : from->font_family;
        s->web_family = from->web_family;
        break;
    case P_FONT_SIZE:
        s->font_size = from->font_size;
        break;
    case P_FONT_WEIGHT:
        s->font_weight = from->font_weight;
        break;
    case P_FONT_STYLE:
        s->italic = from->italic;
        break;
    case P_FONT_VARIANT:
        s->small_caps = from->small_caps;
        break;
    case P_LINE_HEIGHT:
        s->line_height = from->line_height;
        s->line_height_kind = from->line_height_kind;
        break;
    case P_TEXT_ALIGN:
        s->text_align = from->text_align;
        break;
    case P_TEXT_DECORATION_LINE:
        s->decoration = from->decoration;
        break;
    case P_TEXT_DECORATION_COLOR:
        s->decoration_color = from->decoration_color;
        c->current_decoration = from == &initial;
        break;
    case P_TEXT_TRANSFORM:
        s->text_transform = from->text_transform;
        break;
    case P_TEXT_INDENT:
        s->text_indent_px = from->text_indent_px;
        s->text_indent_percent = from->text_indent_percent;
        break;
    case P_WHITE_SPACE:
        s->white_space = from->white_space;
        break;
    case P_VERTICAL_ALIGN:
        s->vertical_align = from->vertical_align;
        s->vertical_shift = from->vertical_shift;
        break;
    case P_VISIBILITY:
        s->hidden = from->hidden;
        break;
    case P_POINTER_EVENTS:
        s->no_pointer = from->no_pointer;
        break;
    case P_OVERFLOW_X:
    case P_OVERFLOW_Y:
        c->overflow[id - P_OVERFLOW_X] = 0;
        break;
    case P_LIST_STYLE_TYPE:
        s->list_style = from->list_style;
        break;
    case P_LIST_STYLE_POSITION:
        s->list_inside = from->list_inside;
        break;
    case P_BORDER_COLLAPSE:
        s->collapse = from->collapse;
        break;
    case P_BORDER_SPACING:
        s->border_spacing[0] = from->border_spacing[0];
        s->border_spacing[1] = from->border_spacing[1];
        break;
    case P_CAPTION_SIDE:
        s->caption_bottom = from->caption_bottom;
        break;
    case P_TABLE_LAYOUT:
        s->fixed_table = from->fixed_table;
        break;
    case P_CONTENT:
        s->content = from->content;
        break;
    case P_FLEX_DIRECTION:
        s->flex_direction = from->flex_direction;
        break;
    case P_FLEX_WRAP:
        s->flex_wrap = from->flex_wrap;
        break;
    case P_JUSTIFY_CONTENT:
        s->justify_content = from->justify_content;
        break;
    case P_ALIGN_ITEMS:
        s->align_items = from->align_items;
        break;
    case P_ALIGN_SELF:
        s->align_self = from->align_self;
        break;
    case P_ALIGN_CONTENT:
        s->align_content = from->align_content;
        break;
    case P_FLEX_GROW:
        s->flex_grow = from->flex_grow;
        break;
    case P_FLEX_SHRINK:
        s->flex_shrink = from->flex_shrink;
        break;
    case P_FLEX_BASIS:
        s->flex_basis = from->flex_basis;
        break;
    case P_ORDER:
        s->order = from->order;
        break;
    case P_ROW_GAP:
    case P_COLUMN_GAP:
        s->gap[id - P_ROW_GAP] = from->gap[id - P_ROW_GAP];
        break;
    case P_LETTER_SPACING:
        s->letter_spacing = from->letter_spacing;
        break;
    case P_OVERFLOW_WRAP:
    case P_WORD_BREAK:
        s->break_words = from->break_words;
        break;
    case P_OPACITY:
        s->opacity = from->opacity;
        break;
    case P_BACKDROP_FILTER:
        s->backdrop_blur = from->backdrop_blur;
        s->backdrop_saturate = from->backdrop_saturate;
        s->backdrop_brightness = from->backdrop_brightness;
        break;
    case P_Z_INDEX:
        s->z_index = from->z_index;
        break;
    case P_TRANSFORM:
        s->transform = from->transform;
        s->transform_count = from->transform_count;
        break;
    case P_TRANSFORM_ORIGIN:
        s->transform_origin[0] = from->transform_origin[0];
        s->transform_origin[1] = from->transform_origin[1];
        break;
    case P_ANIMATION_NAME:
    case P_ANIMATION_DURATION:
    case P_ANIMATION_TIMING_FUNCTION:
    case P_ANIMATION_DELAY:
    case P_ANIMATION_ITERATION_COUNT:
    case P_ANIMATION_DIRECTION:
    case P_ANIMATION_FILL_MODE:
    case P_ANIMATION_PLAY_STATE:
        s->animations = from->animations;
        break;
    case P_TRANSITION_PROPERTY:
    case P_TRANSITION_DURATION:
    case P_TRANSITION_TIMING_FUNCTION:
    case P_TRANSITION_DELAY:
        s->transitions = from->transitions;
        break;
    case P_FILL:
    case P_STROKE:
    case P_STROKE_WIDTH:
    case P_FILL_RULE:
    case P_FILL_OPACITY:
    case P_STROKE_OPACITY:
    case P_STROKE_LINECAP:
    case P_STROKE_LINEJOIN:
    {
        svg_paint_t *svg = own_svg(c);
        const svg_paint_t *f = from->svg;
        if (!svg || !f)
            break;
        if (id == P_FILL)
            svg->fill_kind = f->fill_kind, svg->fill = f->fill, svg->fill_url = f->fill_url;
        else if (id == P_STROKE)
            svg->stroke_kind = f->stroke_kind, svg->stroke = f->stroke,
            svg->stroke_url = f->stroke_url;
        else if (id == P_STROKE_WIDTH)
            svg->stroke_width = f->stroke_width;
        else if (id == P_FILL_RULE)
            svg->even_odd = f->even_odd;
        else if (id == P_FILL_OPACITY)
            svg->fill_opacity = f->fill_opacity;
        else if (id == P_STROKE_OPACITY)
            svg->stroke_opacity = f->stroke_opacity;
        else if (id == P_STROKE_LINECAP)
            svg->linecap = f->linecap;
        else
            svg->round_join = f->round_join;
        break;
    }
    default:
        break;
    }
}

/* var(--name, fallback), recursively; false when a variable is missing without a fallback.
   A variable whose value cannot be made (one it uses is missing, or it uses itself, a cycle)
   is invalid, and var() takes its fallback, as in other browsers. */
static const char *expanding[VAR_DEPTH + 1];
static const char *cycle_key; /* the variable found to use itself, until its var() is reached */

static bool substitute(const custom_t *custom, const char *p, const char *end, char *out,
                       uint32_t *length, int depth)
{
    while (p < end)
    {
        if (end - p >= 4 && word_is(p, 4, "var("))
        {
            const char *args = p + 4;
            const char *close = skip_nested(args, end, '(', ')');
            const char *inner_end = close > args && close[-1] == ')' ? close - 1 : close;
            const char *name = skip_blank(args, inner_end);
            const char *name_end = read_ident(name, inner_end);
            const char *rest = skip_blank(name_end, inner_end);
            const char *value = 0;
            uint32_t value_length = 0;
            if (custom && name_end > name)
            {
                const char *key = atom(name, (uint32_t)(name_end - name));
                uint32_t mask = custom->capacity - 1;
                for (uint32_t slot = ((uint32_t)(uintptr_t)key >> 3) * 2654435761u & mask;
                     custom->items[slot].name; slot = (slot + 1) & mask)
                    if (custom->items[slot].name == key)
                    {
                        value = custom->items[slot].value;
                        value_length = custom->items[slot].length;
                        break;
                    }
            }
            if (depth >= VAR_DEPTH)
                return false;
            const char *key = value ? atom(name, (uint32_t)(name_end - name)) : 0;
            for (int i = 0; key && i < depth; ++i)
                if (expanding[i] == key)
                {
                    /* a cycle: the variable is invalid, up to the var() that first used it */
                    cycle_key = key;
                    return false;
                }
            uint32_t before = *length;
            bool made = false;
            if (value)
            {
                expanding[depth] = key;
                made = substitute(custom, value, value + value_length, out, length, depth + 1);
                if (!made)
                    *length = before;
                if (!made && cycle_key && cycle_key != key)
                    return false;
                if (cycle_key == key)
                    cycle_key = 0;
            }
            if (!made)
            {
                if (rest >= inner_end || *rest != ',')
                    return false;
                expanding[depth] = 0;
                if (!substitute(custom, rest + 1, inner_end, out, length, depth + 1))
                    return false;
            }
            p = close;
            continue;
        }
        if (*length + 1 >= VALUE_LIMIT)
            return false;
        out[(*length)++] = *p++;
    }
    return true;
}

static void revert_property(context_t *c, unsigned property);

/* all goes with the pass of the fonts for the font properties and with the other pass for the
   rest */
static bool all_fonts;

/* inherit, initial and unset for a property and the longhands of a shorthand. */
static void reset_property(context_t *c, unsigned property, bool inherit, bool unset)
{
    unsigned count = property == P_ALL       ? P_LONGHANDS
                     : property < P_LONGHANDS ? 1
                                              : shorthands[property - P_LONGHANDS][0];
    for (unsigned i = 0; i < count; ++i)
    {
        unsigned id = property == P_ALL       ? i
                      : property < P_LONGHANDS ? property
                                               : shorthands[property - P_LONGHANDS][i + 1];
        if (property == P_ALL && font_property(id) != all_fonts)
            continue;
        bool from_parent = inherit || (unset && inherited(id));
        copy_longhand(c, id, from_parent ? c->parent : &initial);
        if (!from_parent && id == P_FONT_SIZE)
            c->style->font_size = scale(16 * 64, media.zoom, 100);
        if (!from_parent && id == P_COLOR)
            c->style->color = 0xFF000000u;
    }
}

static void apply_declaration(context_t *c, const declaration_t *d)
{
    static char buffer[VALUE_LIMIT];
    const char *value = d->value;
    uint32_t length = d->length;
    if (d->uses_var)
    {
        uint32_t used = 0;
        cycle_key = 0;
        if (!substitute(c->style->custom, value, value + length, buffer, &used, 0))
            return; /* invalid at computed-value time: the property keeps what it had */
        value = buffer;
        length = used;
    }
    token_t tokens[TOKEN_LIMIT];
    unsigned n = tokenize(value, value + length, tokens, TOKEN_LIMIT);
    if (n == 1 && tokens[0].type == TK_IDENT)
    {
        bool inherit = is_word(&tokens[0], "inherit"),
             initial_value = is_word(&tokens[0], "initial");
        bool unset = is_word(&tokens[0], "unset");
        bool revert = is_word(&tokens[0], "revert") || is_word(&tokens[0], "revert-layer");
        if (revert && c->level > LEVEL_UA)
        {
            revert_property(c, d->property);
            return;
        }
        if (inherit || initial_value || unset || revert)
        {
            reset_property(c, d->property, inherit, unset || revert);
            return;
        }
    }
    if (d->property < P_LONGHANDS)
        apply_longhand(c, d->property, tokens, n);
    else if (d->property != P_ALL)
        apply_shorthand(c, d->property, tokens, n);
}

/* Selectors */

static const char *unescape_ident(const char *p, const char *end, const char **after)
{
    char text[256];
    uint32_t length = 0;
    while (p < end && ident_char(*p))
    {
        if (*p == '\\' && p + 1 < end)
        {
            ++p;
            uint32_t digits = 0;
            while (p + digits < end && digits < 6 && hex_digits(p + digits, 1))
                ++digits;
            if (digits)
            {
                char utf[4];
                unsigned bytes = utf8_put(utf, hex_value(p, digits));
                for (unsigned k = 0; k < bytes && length < sizeof(text); ++k)
                    text[length++] = utf[k];
                p += digits;
                if (p < end && is_space(*p))
                    ++p;
                continue;
            }
        }
        if (length < sizeof(text))
            text[length++] = *p;
        ++p;
    }
    *after = p;
    return atom(text, length);
}

static complex_t *parse_list(const char *p, const char *end, bool forgiving, bool *valid);

static bool parse_nth(const char *p, const char *end, int32_t *a, int32_t *b)
{
    p = skip_blank(p, end);
    while (end > p && is_space(end[-1]))
        --end;
    if (word_is(p, (uint32_t)(end - p), "odd"))
        return *a = 2, *b = 1, true;
    if (word_is(p, (uint32_t)(end - p), "even"))
        return *a = 2, *b = 0, true;
    int32_t sign = 1, value = 0;
    bool digits = false;
    if (p < end && (*p == '-' || *p == '+'))
        sign = *p++ == '-' ? -1 : 1;
    while (p < end && *p >= '0' && *p <= '9') /* more than 9 digits stay at 10^8 and more */
        value = value < 100000000 ? value * 10 + (*p - '0') : value, ++p, digits = true;
    if (p < end && (*p == 'n' || *p == 'N'))
    {
        *a = sign * (digits ? value : 1);
        p = skip_blank(p + 1, end);
        *b = 0;
        if (p >= end)
            return true;
        int32_t b_sign = *p == '-' ? -1 : *p == '+' ? 1 : 0;
        if (!b_sign)
            return false;
        p = skip_blank(p + 1, end);
        int32_t number = 0;
        bool b_digits = false;
        while (p < end && *p >= '0' && *p <= '9')
            number = number < 100000000 ? number * 10 + (*p - '0') : number, ++p, b_digits = true;
        *b = b_sign * number;
        return b_digits && p == end;
    }
    *a = 0;
    *b = sign * value;
    return digits && p == end;
}

/* One compound selector; returns 0 when invalid. */
/* The selector parse_complex makes: ::slotted and ::part go into it */
static complex_t *building;

static compound_t *parse_compound(const char **cursor, const char *end, uint32_t *specificity,
                                  uint8_t *pseudo, bool *never)
{
    const char *p = *cursor;
    compound_t *compound = page_alloc(sizeof(compound_t));
    if (!compound)
        return 0;
    simple_t **last = &compound->first;
    bool any = false;
    for (;;)
    {
        simple_t *s = 0;
        if (p >= end)
            break;
        char c = *p;
        if (!(c == '*' || c == '|' || c == '#' || c == '.' || c == '[' || c == ':' || c == '-' ||
              ident_start(c)))
            break;
        if (*pseudo)
            return 0; /* nothing may follow ::before */
        if (c == '*' || (c == '|' && p + 1 < end && p[1] != '='))
        {
            ++p;
            if (p < end && *p == '|')
                ++p;
            any = true;
            continue;
        }
        if (ident_start(c) || (c == '-' && p + 1 < end && ident_start(p[1])))
        {
            const char *after;
            const char *start = p;
            p = read_ident(p, end);
            if (p < end && *p == '|')
            {
                ++p;
                continue; /* namespace prefix */
            }
            s = page_alloc(sizeof(simple_t));
            if (!s)
                return 0;
            s->kind = S_TAG;
            s->name = atom_lower(start, (uint32_t)(p - start));
            (void)after;
            *specificity += 1;
        }
        else if (c == '#' || c == '.')
        {
            const char *after;
            ++p;
            if (p >= end || !(ident_start(*p) || *p == '-' || (c == '#' && *p >= '0' && *p <= '9')))
                return 0;
            s = page_alloc(sizeof(simple_t));
            if (!s)
                return 0;
            s->kind = c == '#' ? S_ID : S_CLASS;
            s->name = unescape_ident(p, end, &after);
            p = after;
            *specificity += c == '#' ? 1u << 20 : 1u << 10;
        }
        else if (c == '[')
        {
            const char *close = skip_nested(p + 1, end, '[', ']');
            const char *q = skip_blank(p + 1, close - 1);
            const char *name_start = q;
            q = read_ident(q, close - 1);
            if (q < close - 1 && *q == '|' && q[1] != '=')
            {
                name_start = ++q;
                q = read_ident(q, close - 1);
            }
            if (q == name_start)
                return 0;
            s = page_alloc(sizeof(simple_t));
            if (!s)
                return 0;
            s->kind = S_ATTRIBUTE;
            s->name = atom_lower(name_start, (uint32_t)(q - name_start));
            q = skip_blank(q, close - 1);
            s->match = MATCH_EXISTS;
            if (q < close - 1)
            {
                static const char operators[] = "=~|^$*";
                char op = *q;
                unsigned k = 0;
                while (operators[k] && operators[k] != op)
                    ++k;
                if (!operators[k])
                    return 0;
                q += op == '=' ? 1 : 2;
                if (op != '=' && q[-1] != '=')
                    return 0;
                s->match = (uint8_t)(MATCH_EQUAL + k);
                q = skip_blank(q, close - 1);
                const char *value = q;
                if (q < close - 1 && (*q == '"' || *q == '\''))
                {
                    q = skip_string(q, close - 1);
                    s->value_length = string_inside(value, q);
                    s->value = page_text(value + 1, s->value_length);
                }
                else
                {
                    q = read_ident(q, close - 1);
                    s->value = page_text(value, (uint32_t)(q - value));
                    s->value_length = (uint32_t)(q - value);
                }
                q = skip_blank(q, close - 1);
                if (q < close - 1 && (*q == 'i' || *q == 'I'))
                    s->nocase = true, ++q;
                else if (q < close - 1 && (*q == 's' || *q == 'S'))
                    ++q;
                q = skip_blank(q, close - 1);
                if (q != close - 1 || !s->value)
                    return 0;
            }
            p = close;
            *specificity += 1u << 10;
        }
        else if (c == ':')
        {
            bool element = p + 1 < end && p[1] == ':';
            p += element ? 2 : 1;
            const char *name = p;
            p = read_ident(p, end);
            uint32_t length = (uint32_t)(p - name);
            const char *args = 0, *args_end = 0;
            if (p < end && *p == '(')
            {
                args = p + 1;
                p = skip_nested(args, end, '(', ')');
                /* an unclosed ( takes the rest, which may be nothing */
                args_end = p > args && p[-1] == ')' ? p - 1 : p;
            }
            if (!length)
                return 0;
            if (word_is(name, length, "before") || word_is(name, length, "after"))
            {
                *pseudo = word_is(name, length, "before") ? PSEUDO_BEFORE : PSEUDO_AFTER;
                *specificity += 1;
                continue;
            }
            if (element && args && building && !building->slotted && !building->part &&
                word_is(name, length, "slotted"))
            {
                bool valid = true;
                building->slotted = parse_list(args, args_end, false, &valid);
                for (complex_t *x = building->slotted; x && valid; x = x->next)
                    valid = !x->right->left && !x->pseudo && !x->slotted && !x->part;
                if (!valid || !building->slotted || building->slotted->next)
                    return 0;
                *specificity += 1 + building->slotted->specificity;
                any = true;
                continue;
            }
            if (element && args && building && !building->slotted && !building->part &&
                word_is(name, length, "part"))
            {
                const char *q = skip_blank(args, args_end), *start = q;
                q = read_ident(q, args_end);
                if (q == start || skip_blank(q, args_end) != args_end)
                    return 0; /* one name; parts with several are rare */
                building->part = page_text(start, (uint32_t)(q - start));
                building->part_state = page_alloc(sizeof(compound_t));
                if (!building->part || !building->part_state)
                    return 0;
                last = &building->part_state->first;
                *specificity += 1;
                any = true;
                continue;
            }
            if (element || word_is(name, length, "first-line") ||
                word_is(name, length, "first-letter"))
            {
                if (name[0] == '-')
                    return 0; /* vendor pseudo-elements: the rule is dropped */
                *never = true;
                continue;
            }
            s = page_alloc(sizeof(simple_t));
            if (!s)
                return 0;
            *specificity += 1u << 10;
            static const char *const plain[] = {"first-child",
                                                "last-child",
                                                "only-child",
                                                "first-of-type",
                                                "last-of-type",
                                                "only-of-type",
                                                "root",
                                                "empty",
                                                "link",
                                                "any-link",
                                                "-webkit-any-link",
                                                "checked",
                                                "disabled",
                                                "enabled",
                                                "placeholder-shown",
                                                "defined",
                                                "scope",
                                                0};
            static const uint8_t kinds[] = {
                S_FIRST_CHILD,  S_LAST_CHILD, S_ONLY_CHILD, S_FIRST_OF_TYPE, S_LAST_OF_TYPE,
                S_ONLY_OF_TYPE, S_ROOT,       S_EMPTY,      S_LINK,          S_LINK,
                S_LINK,         S_CHECKED,    S_DISABLED,   S_ENABLED,       S_PLACEHOLDER_SHOWN,
                S_DEFINED,      S_ROOT};
            static const char *const dynamic[] = {
                "hover",      "active",     "focus",         "focus-visible", "focus-within",
                "visited",    "target",     "target-within", "required",      "optional",
                "read-only",  "read-write", "default",       "indeterminate", "valid",
                "invalid",    "in-range",   "out-of-range",  "playing",       "paused",
                "fullscreen", "modal",      "popover-open",  "autofill",      "user-invalid",
                "user-valid", "dir",        "has",           "host",          "current",
                "past",       "future",     "open",          "closed",        0};
            int k = -1;
            if (!args)
                for (int i = 0; plain[i]; ++i)
                    if (word_is(name, length, plain[i]))
                        k = i;
            if (k >= 0)
                s->kind = kinds[k];
            else if (word_is(name, length, "host") || word_is(name, length, "host-context"))
            {
                bool context = length > 4;
                if (context && !args)
                    return 0;
                s->kind = !args ? S_HOST : context ? S_HOST_CONTEXT : S_HOST_FN;
                if (args)
                {
                    bool valid = true;
                    s->list = parse_list(args, args_end, false, &valid);
                    for (complex_t *x = s->list; x && valid; x = x->next)
                        valid = !x->right->left && !x->pseudo && !x->slotted && !x->part;
                    if (!valid || !s->list || s->list->next)
                        return 0;
                    *specificity += s->list->specificity;
                }
            }
            else if (args &&
                     (word_is(name, length, "not") || word_is(name, length, "is") ||
                      word_is(name, length, "where") || word_is(name, length, "matches") ||
                      word_is(name, length, "-webkit-any") || word_is(name, length, "-moz-any")))
            {
                bool valid = true;
                bool is_not = word_is(name, length, "not");
                s->kind = is_not ? S_NOT : S_IS;
                s->list = parse_list(args, args_end, !is_not, &valid);
                if ((!valid || !s->list) && is_not)
                    return 0;
                /* :is() and :where() with no selector they understand match nothing (github
                   has :is(){position:absolute;...}); S_IS without a list is :defined */
                if (!s->list)
                    s->kind = S_NEVER;
                *specificity -= 1u << 10;
                uint32_t most = 0;
                for (complex_t *x = s->list; x; x = x->next)
                    most = x->specificity > most ? x->specificity : most;
                if (!word_is(name, length, "where"))
                    *specificity += most;
            }
            else if (args && (word_is(name, length, "nth-child") ||
                              word_is(name, length, "nth-last-child") ||
                              word_is(name, length, "nth-of-type") ||
                              word_is(name, length, "nth-last-of-type")))
            {
                s->kind = word_is(name, length, "nth-child")        ? S_NTH_CHILD
                          : word_is(name, length, "nth-last-child") ? S_NTH_LAST_CHILD
                          : word_is(name, length, "nth-of-type")    ? S_NTH_OF_TYPE
                                                                    : S_NTH_LAST_OF_TYPE;
                const char *of = args;
                while (of + 2 < args_end && !(is_space(of[0]) && (of[1] == 'o' || of[1] == 'O') &&
                                              (of[2] == 'f' || of[2] == 'F')))
                    ++of;
                if (of + 2 < args_end)
                    s->kind = S_NEVER;
                else if (!parse_nth(args, args_end, &s->a, &s->b))
                    return 0;
            }
            else if (args && word_is(name, length, "lang"))
            {
                const char *q = skip_blank(args, args_end), *start = q;
                if (q < args_end && (*q == '"' || *q == '\''))
                {
                    q = skip_string(q, args_end);
                    s->value = page_text(start + 1, string_inside(start, q));
                }
                else
                {
                    q = read_ident(q, args_end);
                    s->value = page_text(start, (uint32_t)(q - start));
                }
                s->kind = S_LANG;
                s->value_length = s->value ? text_size(s->value) : 0;
            }
            else
            {
                static const uint8_t dynamic_kinds[] = {
                    S_HOVER,     S_ACTIVE,       S_FOCUS,         S_FOCUS,    S_FOCUS_WITHIN,
                    S_NEVER,     S_TARGET,       S_TARGET_WITHIN, S_REQUIRED, S_OPTIONAL,
                    S_READ_ONLY, S_READ_WRITE,   S_NEVER,         S_NEVER,    S_FORM_CONTROL,
                    S_NEVER,     S_FORM_CONTROL, S_NEVER,         S_NEVER,    S_NEVER,
                    S_NEVER,     S_NEVER,        S_POPOVER_OPEN,  S_NEVER,    S_NEVER,
                    S_NEVER,     S_NEVER,        S_NEVER,         S_NEVER,    S_NEVER,
                    S_NEVER,     S_NEVER,        S_OPEN,          S_NEVER};
                int known = -1;
                for (int i = 0; dynamic[i] && known < 0; ++i)
                    if (word_is(name, length, dynamic[i]))
                        known = i;
                if (known < 0)
                    return 0;
                s->kind = args ? S_NEVER : dynamic_kinds[known];
            }
        }
        else
            break;
        if (s)
        {
            *last = s;
            last = &s->next;
            any = true;
        }
    }
    *cursor = p;
    return any || *pseudo || *never ? compound : 0;
}

static complex_t *parse_complex_into(complex_t *complex, const char *p, const char *end);

static complex_t *parse_complex(const char *p, const char *end)
{
    complex_t *complex = page_alloc(sizeof(complex_t));
    if (!complex)
        return 0;
    complex_t *outer = building;
    building = complex;
    complex_t *made = parse_complex_into(complex, p, end);
    building = outer;
    return made;
}

static complex_t *parse_complex_into(complex_t *complex, const char *p, const char *end)
{
    compound_t *right = 0;
    uint8_t combinator = COMBINE_NONE;
    bool never = false, expecting = true;
    p = skip_blank(p, end);
    while (p < end)
    {
        expecting = false;
        uint8_t pseudo = complex->pseudo;
        compound_t *compound = parse_compound(&p, end, &complex->specificity, &pseudo, &never);
        if (!compound || (complex->pseudo && pseudo))
            return 0;
        complex->pseudo = pseudo;
        compound->left = right;
        compound->combinator = right ? combinator : COMBINE_NONE;
        right = compound;
        const char *before = p;
        p = skip_blank(p, end);
        if (p >= end)
            break;
        if (*p == '>' || *p == '+' || *p == '~')
        {
            combinator = *p == '>' ? COMBINE_CHILD : *p == '+' ? COMBINE_NEXT : COMBINE_SIBLING;
            p = skip_blank(p + 1, end);
            expecting = true;
        }
        else if (p > before)
            combinator = COMBINE_DESCENDANT;
        else
            return 0;
        if (complex->pseudo || complex->slotted || complex->part)
            return 0;
    }
    if (!right || expecting)
        return 0;
    if (never)
    {
        simple_t *s = page_alloc(sizeof(simple_t));
        if (!s)
            return 0;
        s->kind = S_NEVER;
        s->next = right->first;
        right->first = s;
    }
    complex->right = right;
    return complex;
}

/* A selector list; with forgiving, bad selectors are left out instead of spoiling the list. */
static complex_t *parse_list(const char *p, const char *end, bool forgiving, bool *valid)
{
    complex_t *first = 0, **last = &first;
    while (p < end)
    {
        const char *stop = p;
        while (stop < end && *stop != ',')
        {
            if (*stop == '\\') /* an escaped character, such as Tailwind's .h-\[22px\] */
                stop += stop + 1 < end ? 2 : 1;
            else if (*stop == '(' || *stop == '[')
                stop = skip_nested(stop + 1, end, *stop, *stop == '(' ? ')' : ']');
            else if (*stop == '"' || *stop == '\'')
                stop = skip_string(stop, end);
            else
                ++stop;
        }
        complex_t *complex = parse_complex(p, stop);
        if (complex)
        {
            *last = complex;
            last = &complex->next;
        }
        else if (!forgiving)
            *valid = false;
        p = stop < end ? stop + 1 : end;
    }
    return first;
}

/* Matching */

static node_t *parent_element(const node_t *e)
{
    if (e == match_host)
        return 0;
    if (e->parent && e->parent->type == NODE_ELEMENT)
        return e->parent;
    /* in a shadow tree whose rules are matched, the host is above its top elements */
    if (match_host && node_is_shadow_root(e->parent) && e->parent->shadow == match_host)
        return (node_t *)match_host;
    return 0;
}

static node_t *previous_element(const node_t *e)
{
    if (e == match_host)
        return 0;
    for (node_t *s = e->previous; s; s = s->previous)
        if (s->type == NODE_ELEMENT)
            return s;
    return 0;
}

static bool nth(int32_t a, int32_t b, int32_t index)
{
    if (!a)
        return index == b;
    int32_t steps = index - b;
    return steps % a == 0 && steps / a >= 0;
}

static int32_t type_index(const node_t *e, bool from_end)
{
    int32_t index = 1;
    for (const node_t *s = from_end ? e->next : e->previous; s;
         s = from_end ? s->next : s->previous)
        index += s->type == NODE_ELEMENT && s->name == e->name;
    return index;
}

static bool contains_word(const char *text, const char *word, uint32_t length, bool nocase)
{
    for (const char *p = text; *p;)
    {
        while (*p && is_space(*p))
            ++p;
        const char *start = p;
        while (*p && !is_space(*p))
            ++p;
        if ((uint32_t)(p - start) == length)
        {
            uint32_t i = 0;
            while (i < length &&
                   (nocase ? ascii_lower(start[i]) == ascii_lower(word[i]) : start[i] == word[i]))
                ++i;
            if (i == length)
                return true;
        }
    }
    return false;
}

static bool equal_part(const char *a, const char *b, uint32_t length, bool nocase)
{
    for (uint32_t i = 0; i < length; ++i)
        if (nocase ? ascii_lower(a[i]) != ascii_lower(b[i]) : a[i] != b[i])
            return false;
    return true;
}

static bool match_attribute(const simple_t *s, const node_t *e)
{
    const char *value = node_attribute(e, s->name);
    if (!value)
        return false;
    uint32_t length = text_size(value), want = s->value_length;
    bool nocase = s->nocase || s->name == a_type;
    switch (s->match)
    {
    case MATCH_EXISTS:
        return true;
    case MATCH_EQUAL:
        return length == want && equal_part(value, s->value, want, nocase);
    case MATCH_WORD:
        return want && contains_word(value, s->value, want, nocase);
    case MATCH_DASH:
        return length >= want && equal_part(value, s->value, want, nocase) &&
               (length == want || value[want] == '-');
    case MATCH_PREFIX:
        return want && length >= want && equal_part(value, s->value, want, nocase);
    case MATCH_SUFFIX:
        return want && length >= want && equal_part(value + length - want, s->value, want, nocase);
    case MATCH_PART:
        if (!want)
            return false;
        for (uint32_t i = 0; i + want <= length; ++i)
            if (equal_part(value + i, s->value, want, nocase))
                return true;
        return false;
    default:
        return false;
    }
}

static bool matches(const compound_t *c, const node_t *e);

static bool match_list(const complex_t *list, const node_t *e)
{
    for (; list; list = list->next)
        if (!list->pseudo && matches(list->right, e))
            return true;
    return false;
}

static bool match_simple(const simple_t *s, const node_t *e)
{
    switch (s->kind)
    {
    case S_ID:
        return e->id == s->name;
    case S_CLASS:
        for (uint32_t i = 0; i < e->class_count; ++i)
            if (e->classes[i] == s->name)
                return true;
        return false;
    case S_TAG:
        return e->name == s->name;
    case S_ATTRIBUTE:
        return match_attribute(s, e);
    case S_FIRST_CHILD:
        return e->index == 1;
    case S_LAST_CHILD:
        return e->index == e->siblings;
    case S_ONLY_CHILD:
        return e->siblings == 1;
    case S_NTH_CHILD:
        return nth(s->a, s->b, (int32_t)e->index);
    case S_NTH_LAST_CHILD:
        return nth(s->a, s->b, (int32_t)(e->siblings - e->index + 1));
    case S_FIRST_OF_TYPE:
        return type_index(e, false) == 1;
    case S_LAST_OF_TYPE:
        return type_index(e, true) == 1;
    case S_ONLY_OF_TYPE:
        return type_index(e, false) == 1 && type_index(e, true) == 1;
    case S_NTH_OF_TYPE:
        return nth(s->a, s->b, type_index(e, false));
    case S_NTH_LAST_OF_TYPE:
        return nth(s->a, s->b, type_index(e, true));
    case S_NOT:
        return !match_list(s->list, e);
    case S_IS:
        return !s->list || match_list(s->list, e);
    case S_DEFINED:
        return !(e->flags & NODE_UNDEFINED);
    case S_HOST:
        return e == match_host;
    case S_HOST_FN:
    case S_HOST_CONTEXT:
    {
        if (e != match_host)
            return false;
        const node_t *saved = match_host;
        match_host = 0;
        bool found = false;
        for (const node_t *n = e; n && !found; n = node_host_parent(n))
        {
            found = n->type == NODE_ELEMENT && match_list(s->list, n);
            if (s->kind == S_HOST_FN)
                break;
        }
        match_host = saved;
        return found;
    }
    case S_ROOT:
        return e->tag == TAG_HTML && !parent_element(e);
    case S_EMPTY:
        for (const node_t *child = e->first; child; child = child->next)
            if (child->type == NODE_ELEMENT || (child->type == NODE_TEXT && child->length))
                return false;
        return true;
    case S_LINK:
        return (e->tag == TAG_A || e->tag == TAG_AREA) && node_attribute(e, a_href);
    case S_CHECKED:
        return e->checked;
    case S_DISABLED:
        return node_attribute(e, a_disabled) != 0;
    case S_ENABLED:
        return (e->tag == TAG_INPUT || e->tag == TAG_BUTTON || e->tag == TAG_SELECT ||
                e->tag == TAG_TEXTAREA) &&
               !node_attribute(e, a_disabled);
    case S_PLACEHOLDER_SHOWN:
        return node_attribute(e, a_placeholder) && (!e->value || !e->value[0]) &&
               (!node_attribute(e, a_value) || !node_attribute(e, a_value)[0]);
    case S_HOVER:
    case S_ACTIVE:
    case S_FOCUS:
    case S_FOCUS_WITHIN:
    case S_TARGET:
    case S_TARGET_WITHIN:
    {
        unsigned which = s->kind == S_HOVER                                ? 0
                         : s->kind == S_ACTIVE                             ? 1
                         : s->kind == S_FOCUS || s->kind == S_FOCUS_WITHIN ? 2
                                                                           : 3;
        ((node_t *)e)->dynamic |= (uint8_t)(1u << which);
        const node_t *state = which == 0   ? state_hover
                              : which == 1 ? state_active
                              : which == 2 ? state_focus
                                           : state_target;
        if (s->kind == S_TARGET)
            return state == e;
        /* a host has the focus of what its shadow tree focused */
        if (s->kind == S_FOCUS)
        {
            for (const node_t *n = state; n; n = node_tree_host(n))
                if (n == e)
                    return true;
            return false;
        }
        for (const node_t *n = state; n; n = node_flat_parent(n))
            if (n == e)
                return true;
        return false;
    }
    case S_REQUIRED:
    case S_OPTIONAL:
        return (e->tag == TAG_INPUT || e->tag == TAG_SELECT || e->tag == TAG_TEXTAREA) &&
               (node_attribute_text(e, "required") != 0) == (s->kind == S_REQUIRED);
    case S_READ_ONLY:
    case S_READ_WRITE:
    {
        bool writable = (e->tag == TAG_INPUT || e->tag == TAG_TEXTAREA) &&
                        !node_attribute_text(e, "readonly") && !node_attribute(e, a_disabled);
        return writable == (s->kind == S_READ_WRITE);
    }
    case S_OPEN:
        return (e->tag == TAG_DETAILS || e->tag == TAG_DIALOG) && node_attribute_text(e, "open");
    case S_POPOVER_OPEN:
        return node_attribute_text(e, "popover") && node_attribute_text(e, "data-popover-open");
    case S_FORM_CONTROL:
        return e->tag == TAG_INPUT || e->tag == TAG_SELECT || e->tag == TAG_TEXTAREA ||
               e->tag == TAG_FORM || e->tag == TAG_FIELDSET;
    case S_LANG:
        for (const node_t *n = e; n; n = parent_element(n))
        {
            const char *lang = node_attribute(n, a_lang);
            if (lang)
                return text_size(lang) >= s->value_length &&
                       equal_part(lang, s->value, s->value_length, true) &&
                       (!lang[s->value_length] || lang[s->value_length] == '-');
        }
        return false;
    default:
        return false;
    }
}

static bool host_kind(const simple_t *s)
{
    return s->kind == S_HOST || s->kind == S_HOST_FN || s->kind == S_HOST_CONTEXT;
}

static bool match_compound(const compound_t *c, const node_t *e)
{
    /* The host in the rules of its shadow tree has no features but :host */
    if (e == match_host)
    {
        bool any = false;
        for (const simple_t *s = c->first; s; s = s->next)
        {
            if (!host_kind(s) || !match_simple(s, e))
                return false;
            any = true;
        }
        return any;
    }
    for (const simple_t *s = c->first; s; s = s->next)
        if (host_kind(s) || !match_simple(s, e))
            return false;
    return true;
}

static bool matches(const compound_t *c, const node_t *e)
{
    if (!match_compound(c, e))
        return false;
    if (!c->left)
        return true;
    switch (c->combinator)
    {
    case COMBINE_CHILD:
    {
        node_t *p = parent_element(e);
        return p && matches(c->left, p);
    }
    case COMBINE_DESCENDANT:
        for (node_t *p = parent_element(e); p; p = parent_element(p))
            if (matches(c->left, p))
                return true;
        return false;
    case COMBINE_NEXT:
    {
        node_t *s = previous_element(e);
        return s && matches(c->left, s);
    }
    case COMBINE_SIBLING:
        for (node_t *s = previous_element(e); s; s = previous_element(s))
            if (matches(c->left, s))
                return true;
        return false;
    default:
        return false;
    }
}

/* Selectors of scripts, for querySelector and matches */

const void *css_selector(const char *text, uint32_t length)
{
    bool valid = true;
    const char *end = text + length;
    while (end > text && is_space(end[-1]))
        --end;
    complex_t *list = parse_list(text, end, false, &valid);
    for (const complex_t *c = list; c && valid; c = c->next)
        valid = !c->pseudo;
    return valid ? list : 0;
}

bool css_selector_match(const void *selector, const node_t *element)
{
    return element && element->type == NODE_ELEMENT && match_list(selector, element);
}

/* Sheets */

static bucket_t *bucket_for(bucket_t *table, const char *key, bool create)
{
    if (!table) /* no memory was left for the index: the page shows without its rules */
        return 0;
    uint32_t mask = INDEX_SLOTS - 1;
    for (uint32_t slot = ((uint32_t)(uintptr_t)key >> 3) * 2654435761u & mask, tries = 0;
         tries < INDEX_SLOTS; slot = (slot + 1) & mask, ++tries)
    {
        if (table[slot].key == key)
            return &table[slot];
        if (!table[slot].key)
        {
            if (!create)
                return 0;
            table[slot].key = key;
            return &table[slot];
        }
    }
    return 0;
}

/* While the document is styled, a counting Bloom filter holds the ids, classes and tags of the
   ancestors of the element styled: a rule that needs an ancestor that is surely missing is
   passed over without walking up the tree. */
#define FILTER_BITS 12u
static uint16_t ancestor_filter[1u << FILTER_BITS];
static bool filtering;

static uint32_t filter_place(const char *word)
{
    return ((uint32_t)(uintptr_t)word >> 3) * 2654435761u >> (32u - FILTER_BITS);
}

static void filter_element(const node_t *e, int step)
{
    if (e->id)
        ancestor_filter[filter_place(e->id)] += (uint16_t)step;
    for (uint32_t i = 0; i < e->class_count; ++i)
        ancestor_filter[filter_place(e->classes[i])] += (uint16_t)step;
    if (e->name)
        ancestor_filter[filter_place(e->name)] += (uint16_t)step;
}

static void note_ancestors(complex_t *c)
{
    unsigned n = 0;
    for (const compound_t *k = c->right;
         k->left && (k->combinator == COMBINE_CHILD || k->combinator == COMBINE_DESCENDANT) && n < 4;)
    {
        k = k->left;
        for (const simple_t *s = k->first; s && n < 4; s = s->next)
            if (s->kind == S_ID || s->kind == S_CLASS || s->kind == S_TAG)
                c->ancestors[n++] = (uint16_t)(filter_place(s->name) + 1u);
    }
}

static bool ancestors_may_match(const complex_t *c)
{
    for (unsigned i = 0; i < 4 && c->ancestors[i]; ++i)
        if (!ancestor_filter[c->ancestors[i] - 1u])
            return false;
    return true;
}

static void add_rule(complex_t *selector, block_t *block)
{
    rule_t *rule = page_alloc(sizeof(rule_t));
    if (!rule)
        return;
    rule->selector = selector;
    rule->block = block;
    rule->order = ++rule_order;
    rule->scope = sheet_scope;
    note_ancestors(selector);
    rule_t **special = selector->slotted ? &slotted_rules : selector->part ? &part_rules : 0;
    for (const simple_t *s = selector->right->first; s && !special; s = s->next)
        if (host_kind(s))
            special = &host_rules;
    if (special)
    {
        rule->next = *special;
        *special = rule;
        return;
    }
    /* The rule goes with the id, or else with the class or tag that has the fewest rules so far:
       scoped sheets put one class on every selector of a component */
    bucket_t *bucket = 0;
    for (simple_t *s = selector->right->first; s; s = s->next)
    {
        bucket_t *b = s->kind == S_ID      ? bucket_for(index_ids, s->name, true)
                      : s->kind == S_CLASS ? bucket_for(index_classes, s->name, true)
                      : s->kind == S_TAG   ? bucket_for(index_tags, s->name, true)
                                           : 0;
        if (!b)
            continue;
        if (s->kind == S_ID)
        {
            bucket = b;
            break;
        }
        if (!bucket || b->count < bucket->count)
            bucket = b;
    }
    if (bucket)
        ++bucket->count;
    rule_t **list = bucket ? &bucket->rules : &universal;
    rule->next = *list;
    *list = rule;
}

static block_t *parse_declarations(const char *p, const char *end, uint8_t origin)
{
    unsigned count = 0;
    for (const char *q = p; q < end; ++q)
        count += *q == ';';
    block_t *block = page_alloc(sizeof(block_t));
    if (!block || !(block->items = page_alloc((count + 1) * sizeof(declaration_t))))
        return 0;
    block->origin = origin;
    block->base = sheet_base;
    while (p < end)
    {
        p = skip_blank(p, end);
        const char *name = p;
        while (p < end && *p != ':' && *p != ';' && *p != '{' && *p != '}')
            ++p;
        const char *name_end = p;
        while (name_end > name && is_space(name_end[-1]))
            --name_end;
        if (p >= end || *p != ':')
        {
            /* not a declaration: a nested rule is skipped whole */
            if (p < end && *p == '{')
                p = skip_nested(p + 1, end, '{', '}');
            else if (p < end)
                ++p;
            continue;
        }
        const char *value = ++p;
        while (p < end && *p != ';')
        {
            if (*p == '\\')
                p += p + 1 < end ? 2 : 1;
            else if (*p == '(' || *p == '[' || *p == '{')
                p = skip_nested(p + 1, end, *p, *p == '(' ? ')' : *p == '[' ? ']' : '}');
            else if (*p == '"' || *p == '\'')
                p = skip_string(p, end);
            else if (*p == '/' && p + 1 < end && p[1] == '*')
                p = skip_comment(p, end);
            else
                ++p;
        }
        const char *value_end = p;
        p += p < end;
        value = skip_blank(value, value_end);
        while (value_end > value && is_space(value_end[-1]))
            --value_end;
        bool important = false;
        const char *bang = value_end;
        while (bang > value && bang[-1] != '!')
            --bang;
        if (bang > value &&
            word_is(skip_blank(bang, value_end),
                    (uint32_t)(value_end - skip_blank(bang, value_end)), "important"))
        {
            important = true;
            value_end = bang - 1;
            while (value_end > value && is_space(value_end[-1]))
                --value_end;
        }
        uint32_t name_length = (uint32_t)(name_end - name);
        declaration_t *d = &block->items[block->count];
        *d = (declaration_t){
            .value = value, .length = (uint32_t)(value_end - value), .important = important};
        if (name_length > 2 && name[0] == '-' && name[1] == '-')
        {
            d->property = P_CUSTOM;
            d->name = atom(name, name_length);
            if (block->count < count + 1)
                ++block->count;
            continue;
        }
        int id = find_property(name, name_length);
        if (id < 0 || !d->length)
            continue;
        d->property = (uint8_t)id;
        for (const char *q = value; q + 3 < value_end && !d->uses_var; ++q)
            d->uses_var = word_is(q, 4, "var(");
        if (!d->uses_var)
        {
            /* Drop what does not parse, as browsers do. */
            style_t scratch = initial;
            context_t c = {.style = &scratch, .parent = &initial, .validate = true};
            token_t tokens[TOKEN_LIMIT];
            unsigned n = tokenize(value, value_end, tokens, TOKEN_LIMIT);
            bool keyword_only =
                n == 1 && (is_word(&tokens[0], "inherit") || is_word(&tokens[0], "initial") ||
                           is_word(&tokens[0], "unset") || is_word(&tokens[0], "revert") ||
                           is_word(&tokens[0], "revert-layer"));
            if (!keyword_only && !(id < P_LONGHANDS ? apply_longhand(&c, (unsigned)id, tokens, n)
                                                    : apply_shorthand(&c, (unsigned)id, tokens, n)))
                continue;
            /* Grids are not supported; the boxes fall back to blocks. */
        }
        if (block->count < count + 1)
            ++block->count;
    }
    return block;
}

static bool media_feature(const char *p, const char *end)
{
    p = skip_blank(p, end);
    while (end > p && is_space(end[-1]))
        --end;
    const char *name = p;
    p = read_ident(p, end);
    uint32_t length = (uint32_t)(p - name);
    p = skip_blank(p, end);
    const char *value = 0;
    char op = ':';
    bool or_equal = false;
    if (p < end && (*p == ':' || *p == '<' || *p == '>' || *p == '='))
    {
        op = *p++;
        if (p < end && *p == '=')
            or_equal = true, ++p;
        value = skip_blank(p, end);
    }
    else if (p < end)
    {
        /* range form: 400px < width */
        return false;
    }
    token_t t[4];
    unsigned n = value ? tokenize(value, end, t, 4) : 0;
    int32_t px = -1;
    context_t c = {.style = &initial, .parent = &initial};
    if (n == 1 && (t[0].type == TK_DIMENSION || (t[0].type == TK_NUMBER && !t[0].number)))
    {
        int32_t px64 = 0;
        if (t[0].type == TK_NUMBER || unit_value(&c, t[0].number, t[0].text, t[0].length, &px64))
            px = (px64 * 100 / (media.zoom ? media.zoom : 100) + 32) >> 6;
        if (t[0].type == TK_DIMENSION &&
            (word_is(t[0].text, t[0].length, "em") || word_is(t[0].text, t[0].length, "rem")))
            px = t[0].number * 16 / 1000;
    }
    bool width = word_is(name, length, "width") || word_is(name, length, "min-width") ||
                 word_is(name, length, "max-width") || word_is(name, length, "device-width") ||
                 word_is(name, length, "min-device-width") ||
                 word_is(name, length, "max-device-width");
    bool height = word_is(name, length, "height") || word_is(name, length, "min-height") ||
                  word_is(name, length, "max-height");
    if (width || height)
    {
        if (px < 0)
            return false;
        int32_t size = width ? media.width : media.height;
        bool min = name[0] == 'm' && name[1] == 'i';
        bool max = name[0] == 'm' && name[1] == 'a';
        if (op == ':')
            return min ? size >= px : max ? size <= px : size == px;
        if (op == '<')
            return or_equal ? size <= px : size < px;
        if (op == '>')
            return or_equal ? size >= px : size > px;
        return size == px;
    }
    if (word_is(name, length, "orientation"))
        return n == 1 && is_word(&t[0], media.width >= media.height ? "landscape" : "portrait");
    if (word_is(name, length, "prefers-color-scheme"))
        return n == 1 && is_word(&t[0], "light");
    if (word_is(name, length, "prefers-reduced-motion"))
        return n == 1 && is_word(&t[0], media.reduced_motion ? "reduce" : "no-preference");
    if (word_is(name, length, "prefers-contrast") ||
        word_is(name, length, "prefers-reduced-transparency") ||
        word_is(name, length, "forced-colors") || word_is(name, length, "inverted-colors"))
        return n == 1 && (is_word(&t[0], "no-preference") || is_word(&t[0], "none"));
    if (word_is(name, length, "hover") || word_is(name, length, "any-hover"))
        return !n || is_word(&t[0], "hover");
    if (word_is(name, length, "pointer") || word_is(name, length, "any-pointer"))
        return !n || is_word(&t[0], "fine");
    if (word_is(name, length, "color"))
        return true;
    if (word_is(name, length, "scripting"))
        return n == 1 && is_word(&t[0], media.scripting ? "enabled" : "none");
    if (word_is(name, length, "display-mode"))
        return n == 1 && is_word(&t[0], "browser");
    if (word_is(name, length, "min-resolution") ||
        word_is(name, length, "-webkit-min-device-pixel-ratio") ||
        word_is(name, length, "min--moz-device-pixel-ratio"))
        return n == 1 && t[0].number <= 1000;
    if (word_is(name, length, "max-resolution") ||
        word_is(name, length, "-webkit-max-device-pixel-ratio"))
        return n == 1 && t[0].number >= 1000;
    return false;
}

/* One media query: [not|only] type [and (feature)]... or (feature) [and ...]. */
static bool media_query(const char *p, const char *end)
{
    p = skip_blank(p, end);
    bool negate = false, result = true, first = true;
    while (p < end)
    {
        if (*p == '(')
        {
            const char *close = skip_nested(p + 1, end, '(', ')');
            const char *inner = p + 1, *inner_end = close - 1;
            inner = skip_blank(inner, inner_end);
            if (inner < inner_end && *inner == '(')
                result = result && media_query(inner, inner_end);
            else if (inner_end - inner > 4 && word_is(inner, 4, "not "))
                result = result && !media_feature(inner + 4, inner_end);
            else
                result = result && media_feature(inner, inner_end);
            p = skip_blank(close, end);
            first = false;
            continue;
        }
        const char *word = p;
        p = read_ident(p, end);
        uint32_t length = (uint32_t)(p - word);
        if (!length)
            return false;
        if (word_is(word, length, "not") && first)
            negate = true;
        else if (word_is(word, length, "only") && first)
            ;
        else if (word_is(word, length, "and"))
            ;
        else if (word_is(word, length, "or"))
        {
            if (result)
                return !negate;
            result = true;
        }
        else
        {
            result = result && (word_is(word, length, "all") || word_is(word, length, "screen"));
            first = false;
        }
        p = skip_blank(p, end);
    }
    return negate ? !result : result;
}

static bool media_list(const char *p, const char *end)
{
    p = skip_blank(p, end);
    if (p >= end)
        return true;
    while (p < end)
    {
        const char *stop = p;
        while (stop < end && *stop != ',')
            stop = *stop == '(' ? skip_nested(stop + 1, end, '(', ')') : stop + 1;
        if (media_query(p, stop))
            return true;
        p = stop < end ? stop + 1 : end;
    }
    return false;
}

/* matchMedia of scripts, for the media of the last layout */
bool css_media_matches(const char *text, uint32_t length)
{
    return media_list(text, text + length);
}

static bool supports(const char *p, const char *end)
{
    p = skip_blank(p, end);
    while (end > p && is_space(end[-1]))
        --end;
    if (end - p > 4 && word_is(p, 4, "not "))
        return !supports(p + 4, end);
    bool result = true, any = false, use_or = false;
    while (p < end)
    {
        if (*p == '(')
        {
            const char *close = skip_nested(p + 1, end, '(', ')');
            const char *inner = skip_blank(p + 1, close - 1), *inner_end = close - 1;
            bool value;
            if (inner < inner_end &&
                (*inner == '(' || (inner_end - inner > 4 && word_is(inner, 4, "not "))))
                value = supports(inner, inner_end);
            else
            {
                const char *colon = inner;
                while (colon < inner_end && *colon != ':')
                    ++colon;
                const char *name_end = colon;
                while (name_end > inner && is_space(name_end[-1]))
                    --name_end;
                int id = find_property(inner, (uint32_t)(name_end - inner));
                value = id >= 0 && colon < inner_end;
                if (value)
                {
                    const char *v = skip_blank(colon + 1, inner_end);
                    for (const char *q = v; q + 3 < inner_end; ++q)
                        if (word_is(q, 4, "grid") || word_is(q, 4, "subg"))
                            value = false;
                    style_t scratch = initial;
                    context_t c = {.style = &scratch, .parent = &initial, .validate = true};
                    token_t tokens[TOKEN_LIMIT];
                    unsigned n = tokenize(v, inner_end, tokens, TOKEN_LIMIT);
                    value =
                        value && (id < P_LONGHANDS ? apply_longhand(&c, (unsigned)id, tokens, n)
                                                   : apply_shorthand(&c, (unsigned)id, tokens, n));
                }
            }
            result = !any ? value : use_or ? result || value : result && value;
            any = true;
            p = skip_blank(close, end);
            continue;
        }
        const char *word = p;
        p = read_ident(p, end);
        if (p == word)
            return false;
        if (word_is(word, (uint32_t)(p - word), "or"))
            use_or = true;
        else if (word_is(word, (uint32_t)(p - word), "and"))
            use_or = false;
        else if (word_is(word, (uint32_t)(p - word), "selector") && p < end && *p == '(')
        {
            const char *close = skip_nested(p + 1, end, '(', ')');
            bool valid = true;
            bool value = parse_list(p + 1, close - 1, false, &valid) && valid;
            result = !any ? value : use_or ? result || value : result && value;
            any = true;
            p = close;
        }
        else
            return false;
        p = skip_blank(p, end);
    }
    return any && result;
}

/* @font-face */

#define WEB_FAMILY_LIMIT 64u
#define FONT_FACE_LIMIT 160u

static const char *web_families[WEB_FAMILY_LIMIT]; /* lowercase names */
static unsigned web_family_count;
static css_font_face_t font_faces[FONT_FACE_LIMIT];
static unsigned font_face_count;
static uint32_t font_generation;

const css_font_face_t *css_font_faces(unsigned *count)
{
    *count = font_face_count;
    return font_faces;
}

uint32_t css_font_generation(void)
{
    return font_generation;
}

/* The number of a family of @font-face rules from 1, 0 when the page has none of the name */
static uint8_t web_family_find(const char *name, uint32_t length, bool add)
{
    for (unsigned i = 0; i < web_family_count; ++i)
        if (word_is(name, length, web_families[i]))
            return (uint8_t)(i + 1);
    if (!add || web_family_count == WEB_FAMILY_LIMIT || !length)
        return 0;
    char *copy = page_alloc(length + 1);
    if (!copy)
        return 0;
    for (uint32_t i = 0; i < length; ++i)
        copy[i] = ascii_lower(name[i]);
    copy[length] = '\0';
    web_families[web_family_count++] = copy;
    return (uint8_t)web_family_count;
}

static int hex_digit(char c)
{
    c = ascii_lower(c);
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Whether a unicode-range value takes in the letter A: u+41, u+0-7f, u+0?? */
static bool range_has_latin(const char *p, const char *end)
{
    while (p < end)
    {
        if (!((*p == 'u' || *p == 'U') && p + 1 < end && p[1] == '+'))
        {
            ++p;
            continue;
        }
        p += 2;
        uint32_t low = 0, high = 0;
        bool wild = false;
        for (unsigned digits = 0; p < end && digits < 6; ++p, ++digits)
        {
            int d = hex_digit(*p);
            if (*p == '?')
            {
                wild = true;
                low = low * 16;
                high = high * 16 + 15;
            }
            else if (d >= 0 && !wild)
            {
                low = low * 16 + (uint32_t)d;
                high = high * 16 + (uint32_t)d;
            }
            else
                break;
        }
        if (!wild && p < end && *p == '-')
        {
            high = 0;
            ++p;
            for (unsigned digits = 0; p < end && digits < 6 && hex_digit(*p) >= 0; ++p, ++digits)
                high = high * 16 + (uint32_t)hex_digit(*p);
        }
        if (low <= 'A' && 'A' <= high)
            return true;
    }
    return false;
}

static bool font_file_usable(const char *url, uint32_t length, const token_t *format)
{
    if (format)
    {
        token_t inner[2];
        if (tokenize(format->args, format->args + format->args_length, inner, 2) < 1)
            return false;
        const char *f = inner[0].text;
        uint32_t n = inner[0].length;
        return word_is(f, n, "woff") || word_is(f, n, "truetype") || word_is(f, n, "opentype") ||
               word_is(f, n, "ttf");
    }
    /* No format(): the end of the name tells */
    uint32_t end = 0;
    while (end < length && url[end] != '?' && url[end] != '#')
        ++end;
    return (end >= 5 && word_is(url + end - 5, 5, ".woff")) ||
           (end >= 4 && (word_is(url + end - 4, 4, ".ttf") || word_is(url + end - 4, 4, ".otf")));
}

static void parse_font_face(const char *p, const char *end)
{
    if (font_face_count == FONT_FACE_LIMIT)
        return;
    css_font_face_t face = {.weight_low = 400, .weight_high = 400, .latin = true};
    const char *family = 0, *url = 0;
    uint32_t family_length = 0, url_length = 0;
    while (p < end)
    {
        p = skip_blank(p, end);
        const char *name = p;
        while (p < end && *p != ':' && *p != ';')
            ++p;
        const char *name_end = p;
        while (name_end > name && is_space(name_end[-1]))
            --name_end;
        if (p >= end || *p == ';')
        {
            p += p < end;
            continue;
        }
        const char *value = ++p;
        while (p < end && *p != ';')
        {
            if (*p == '"' || *p == '\'')
                p = skip_string(p, end);
            else if (*p == '(')
                p = skip_nested(p + 1, end, '(', ')');
            else
                ++p;
        }
        const char *value_end = p;
        p += p < end;
        uint32_t length = (uint32_t)(name_end - name);
        token_t t[24];
        unsigned n = tokenize(value, value_end, t, 24);
        if (word_is(name, length, "font-family") && n >= 1)
        {
            if (t[0].type == TK_STRING || t[0].type == TK_IDENT)
            {
                /* identifiers with spaces between them are one name */
                family = t[0].text;
                family_length = t[0].type == TK_STRING
                                    ? t[0].length
                                    : (uint32_t)(t[n - 1].text + t[n - 1].length - t[0].text);
            }
        }
        else if (word_is(name, length, "src"))
        {
            for (unsigned i = 0; i < n && !url; ++i)
            {
                if (t[i].type != TK_FUNCTION || !word_is(t[i].text, t[i].length, "url"))
                    continue;
                const char *address = t[i].args;
                uint32_t address_length = t[i].args_length;
                token_t inner[2];
                if (tokenize(t[i].args, t[i].args + t[i].args_length, inner, 2) == 1 &&
                    inner[0].type == TK_STRING)
                    address = inner[0].text, address_length = inner[0].length;
                const token_t *format =
                    i + 1 < n && t[i + 1].type == TK_FUNCTION &&
                            word_is(t[i + 1].text, t[i + 1].length, "format")
                        ? &t[i + 1]
                        : 0;
                if (address_length && font_file_usable(address, address_length, format))
                    url = address, url_length = address_length;
            }
        }
        else if (word_is(name, length, "font-weight") && n >= 1)
        {
            uint16_t w[2] = {400, 400};
            for (unsigned i = 0; i < n && i < 2; ++i)
                w[i] = is_word(&t[i], "bold")     ? 700
                       : t[i].type == TK_NUMBER ? (uint16_t)(t[i].number / 1000)
                                                : 400;
            face.weight_low = w[0];
            face.weight_high = n >= 2 ? w[1] : w[0];
        }
        else if (word_is(name, length, "font-style") && n >= 1)
            face.italic = is_word(&t[0], "italic") || is_word(&t[0], "oblique");
        else if (word_is(name, length, "unicode-range"))
            face.latin = range_has_latin(value, value_end);
    }
    if (!family || !url)
        return;
    /* The name with single spaces, as family_of makes it */
    char name[64];
    uint32_t length = 0;
    for (uint32_t i = 0; i < family_length && length + 1 < sizeof(name); ++i)
    {
        if (is_space(family[i]))
        {
            if (length && name[length - 1] != ' ')
                name[length++] = ' ';
        }
        else
            name[length++] = ascii_lower(family[i]);
    }
    while (length && name[length - 1] == ' ')
        --length;
    face.family = web_family_find(name, length, true);
    face.url = page_text(url, url_length);
    face.base = sheet_base;
    if (face.family && face.url)
    {
        font_faces[font_face_count++] = face;
        ++font_generation;
    }
}

/* @keyframes */

#define KEYFRAME_LIMIT 32u

static keyframes_t *keyframes_first; /* the last one of a name first */

static void parse_keyframes(const char *prelude, const char *prelude_end, const char *p,
                            const char *end, uint8_t origin)
{
    token_t name[2];
    if (tokenize(prelude, prelude_end, name, 2) != 1 ||
        (name[0].type != TK_IDENT && name[0].type != TK_STRING) || is_word(&name[0], "none"))
        return;
    keyframe_t frames[KEYFRAME_LIMIT];
    unsigned count = 0;
    while (p < end && count < KEYFRAME_LIMIT)
    {
        p = skip_blank(p, end);
        const char *selectors = p;
        while (p < end && *p != '{')
            ++p;
        if (p >= end)
            break;
        const char *selectors_end = p;
        const char *body = p + 1;
        const char *close = skip_nested(body, end, '{', '}');
        const char *body_end = close > body && close[-1] == '}' ? close - 1 : close;
        p = close;
        block_t *block = parse_declarations(body, body_end, origin);
        if (!block)
            continue;
        keyframe_t frame = {.block = block};
        for (uint32_t i = 0; i < block->count; ++i)
        {
            const declaration_t *d = &block->items[i];
            if (d->property == P_ANIMATION_TIMING_FUNCTION)
            {
                token_t t[TOKEN_LIMIT];
                context_t c = {.style = &initial, .parent = &initial, .validate = true};
                frame.eased = tokenize(d->value, d->value + d->length, t, TOKEN_LIMIT) == 1 &&
                              easing_value(&c, &t[0], &frame.easing);
            }
            else
                frame.channels |= channels_of(d->property);
        }
        token_t s[TOKEN_LIMIT];
        unsigned n = tokenize(selectors, selectors_end, s, TOKEN_LIMIT);
        for (unsigned i = 0; i < n && count < KEYFRAME_LIMIT; ++i)
        {
            if (is_word(&s[i], "from"))
                frame.offset = 0;
            else if (is_word(&s[i], "to"))
                frame.offset = 1000;
            else if (s[i].type == TK_PERCENT && s[i].number >= 0 && s[i].number <= 100000)
                frame.offset = s[i].number / 100;
            else
                continue;
            /* by offset, keeping the order of equal ones */
            unsigned at = count++;
            while (at && frames[at - 1].offset > frame.offset)
            {
                frames[at] = frames[at - 1];
                --at;
            }
            frames[at] = frame;
        }
    }
    keyframes_t *k = page_alloc((uint32_t)(sizeof(keyframes_t) + count * sizeof(keyframe_t)));
    if (!k)
        return;
    k->name = page_text(name[0].text, name[0].length);
    k->count = count;
    for (unsigned i = 0; i < count; ++i)
        k->frames[i] = frames[i];
    k->next = keyframes_first;
    keyframes_first = k;
}

const keyframes_t *css_keyframes(const char *name)
{
    for (const keyframes_t *k = keyframes_first; k && name; k = k->next)
        if (k->name && !strcmp_simple(k->name, name))
            return k;
    return 0;
}

void css_keyframe_style(const keyframe_t *frame, const node_t *element, const style_t *parent,
                        style_t *style)
{
    const block_t *block = frame->block;
    context_t c = {.style = style,
                   .parent = parent ? parent : &initial,
                   .node = element,
                   .base = block->base,
                   .level = LEVEL_AUTHOR};
    for (uint32_t i = 0; i < block->count; ++i)
    {
        unsigned id = block->items[i].property;
        if (id == P_CUSTOM || id == P_ANIMATION || id == P_TRANSITION ||
            (id >= P_ANIMATION_NAME && id <= P_TRANSITION_DELAY))
            continue;
        apply_declaration(&c, &block->items[i]);
    }
}

static void parse_rules(const char *p, const char *end, uint8_t origin, int depth)
{
    while (p < end && !page_full())
    {
        p = skip_blank(p, end);
        if (p >= end)
            break;
        if (end - p >= 4 && p[0] == '<' && p[1] == '!' && p[2] == '-' && p[3] == '-')
        {
            p += 4;
            continue;
        }
        if (end - p >= 3 && p[0] == '-' && p[1] == '-' && p[2] == '>')
        {
            p += 3;
            continue;
        }
        if (*p == '}')
        {
            ++p;
            continue;
        }
        /* The prelude runs to { or ; */
        const char *prelude = p;
        while (p < end && *p != '{' && *p != ';')
        {
            if (*p == '\\') /* an escaped character, such as Tailwind's .h-\[22px\] */
                p += p + 1 < end ? 2 : 1;
            else if (*p == '"' || *p == '\'')
                p = skip_string(p, end);
            else if (*p == '(' || *p == '[')
                p = skip_nested(p + 1, end, *p, *p == '(' ? ')' : ']');
            else if (*p == '/' && p + 1 < end && p[1] == '*')
                p = skip_comment(p, end);
            else
                ++p;
        }
        const char *prelude_end = p;
        if (*prelude == '@')
        {
            const char *name = prelude + 1;
            const char *name_end = read_ident(name, prelude_end);
            uint32_t length = (uint32_t)(name_end - name);
            if (p >= end || *p == ';')
            {
                if (word_is(name, length, "import") && import_count < 16 &&
                    sheet_scope == SCOPE_DOCUMENT)
                {
                    token_t t[TOKEN_LIMIT];
                    unsigned n = tokenize(name_end, prelude_end, t, TOKEN_LIMIT);
                    const char *url = 0;
                    uint32_t url_length = 0;
                    if (n && t[0].type == TK_STRING)
                        url = t[0].text, url_length = t[0].length;
                    else if (n && t[0].type == TK_FUNCTION &&
                             word_is(t[0].text, t[0].length, "url"))
                    {
                        token_t inner[2];
                        if (tokenize(t[0].args, t[0].args + t[0].args_length, inner, 2) == 1 &&
                            inner[0].type == TK_STRING)
                            url = inner[0].text, url_length = inner[0].length;
                        else
                            url = t[0].args, url_length = t[0].args_length;
                    }
                    const char *rest = n > 1 ? t[1].text ? t[1].text : name_end : prelude_end;
                    if (url && (n == 1 || media_list(rest, prelude_end)))
                        imports[import_count++] = page_text(url, url_length);
                }
                p += p < end;
                continue;
            }
            const char *body = p + 1;
            const char *close = skip_nested(body, end, '{', '}');
            const char *body_end = close > body && close[-1] == '}' ? close - 1 : close;
            if (word_is(name, length, "keyframes") || word_is(name, length, "-webkit-keyframes") ||
                word_is(name, length, "-moz-keyframes"))
                parse_keyframes(name_end, prelude_end, body, body_end, origin);
            else if (word_is(name, length, "font-face"))
                parse_font_face(body, body_end);
            else if (depth < 8)
            {
                if (word_is(name, length, "media"))
                {
                    if (media_list(name_end, prelude_end))
                        parse_rules(body, body_end, origin, depth + 1);
                }
                else if (word_is(name, length, "supports"))
                {
                    if (supports(name_end, prelude_end))
                        parse_rules(body, body_end, origin, depth + 1);
                }
                else if (word_is(name, length, "layer") || word_is(name, length, "scope") ||
                         word_is(name, length, "document") ||
                         word_is(name, length, "-moz-document") ||
                         word_is(name, length, "starting-style"))
                    parse_rules(body, body_end, origin, depth + 1);
            }
            p = close;
            continue;
        }
        if (p >= end || *p == ';')
        {
            p += p < end;
            continue;
        }
        const char *body = p + 1;
        const char *close = skip_nested(body, end, '{', '}');
        const char *body_end = close > body && close[-1] == '}' ? close - 1 : close;
        p = close;
        bool valid = true;
        complex_t *list = parse_list(prelude, prelude_end, false, &valid);
        if (!valid || !list)
            continue;
        block_t *block = parse_declarations(body, body_end, origin);
        if (!block || !block->count)
            continue;
        for (complex_t *selector = list, *next; selector; selector = next)
        {
            next = selector->next;
            selector->next = 0;
            add_rule(selector, block);
        }
    }
}

static bool root_overflow; /* the root element has an overflow other than visible */
static bool window_locked; /* overflow: hidden went to the window: the user cannot scroll it */

void css_begin(const css_media_t *wanted)
{
    media = *wanted;
    root_overflow = window_locked = false;
    if (media.zoom < 30)
        media.zoom = 30;
    if (media.zoom > 300)
        media.zoom = 300;
    sort_names();
    index_ids = page_alloc(INDEX_SLOTS * sizeof(bucket_t));
    index_classes = page_alloc(INDEX_SLOTS * sizeof(bucket_t));
    index_tags = page_alloc(INDEX_SLOTS * sizeof(bucket_t));
    universal = 0;
    host_rules = slotted_rules = part_rules = 0;
    rule_order = 0;
    import_count = 0;
    if (web_family_count || font_face_count)
        ++font_generation;
    web_family_count = font_face_count = 0;
    a_href = atom_lower("href", 4);
    a_type = atom_lower("type", 4);
    a_lang = atom_lower("lang", 4);
    a_style = atom_lower("style", 5);
    a_placeholder = atom_lower("placeholder", 11);
    a_value = atom_lower("value", 5);
    a_class = atom_lower("class", 5);
    a_id = atom_lower("id", 2);
    a_disabled = atom_lower("disabled", 8);
    a_part = atom_lower("part", 4);
    a_exportparts = atom_lower("exportparts", 11);
    initial = (style_t){0};
    initial.color = 0xFF000000u;
    initial.font_size = scale(16 * 64, media.zoom, 100);
    initial.font_weight = 400;
    initial.font_family = media.family;
    initial.list_style = LIST_DISC;
    initial.display = DISPLAY_INLINE;
    initial.flex_shrink = 1000;
    initial.opacity = 1000;
    static const svg_paint_t svg_initial = {.fill = 0xFF000000u,
                                            .stroke_width = 64,
                                            .fill_opacity = 1000,
                                            .stroke_opacity = 1000,
                                            .fill_kind = PAINT_COLOR};
    initial.svg = &svg_initial;
    initial.max_width.kind = initial.max_height.kind = LENGTH_NONE;
    initial.width.kind = initial.height.kind = LENGTH_AUTO;
    initial.min_width.kind = initial.min_height.kind = LENGTH_AUTO;
    for (unsigned i = 0; i < 4; ++i)
    {
        initial.margin[i].kind = LENGTH_FIXED;
        initial.padding[i].kind = LENGTH_FIXED;
        initial.inset[i].kind = LENGTH_AUTO;
        initial.border_width[i] = (int16_t)scale(3, media.zoom, 100);
    }
    initial.flex_basis.kind = LENGTH_AUTO;
    initial.gap[0].kind = initial.gap[1].kind = LENGTH_FIXED;
    initial.align_self = PLACE_AUTO;
    initial.background_repeat = REPEAT_X | REPEAT_Y;
    initial.mask_repeat = REPEAT_X | REPEAT_Y;
    initial.object_position[0] = initial.object_position[1] = (length_t){0, 5000, LENGTH_FIXED};
    initial.auto_columns = initial.auto_rows =
        (track_t){.min_kind = TRACK_AUTO, .max_kind = TRACK_AUTO};
    initial.justify_self = PLACE_AUTO;
    initial.transform_origin[0] = initial.transform_origin[1] = (length_t){0, 5000, LENGTH_FIXED};
    keyframes_first = 0;
    initial.outline_width = (int16_t)scale(3, media.zoom, 100);
    for (unsigned i = 0; i < 4; ++i)
        initial.radius[i].kind = initial.radius_y[i].kind = LENGTH_FIXED;
    root_font = 0;
}

void css_again(void)
{
    root_overflow = window_locked = false;
    root_font = 0;
}

void css_add_sheet(const char *text, uint32_t size, uint8_t origin, const char *base)
{
    css_add_scoped_sheet(text, size, origin, base, SCOPE_DOCUMENT);
}

void css_add_scoped_sheet(const char *text, uint32_t size, uint8_t origin, const char *base,
                          uint16_t scope)
{
    if (!index_ids || !index_classes || !index_tags)
        return;
    if (origin == ORIGIN_AUTHOR && !media.author_styles)
        return;
    sheet_base = base;
    sheet_scope = scope;
    parse_rules(text, text + size, origin, 0);
    sheet_base = 0;
    sheet_scope = SCOPE_DOCUMENT;
}

const char *css_import(unsigned index)
{
    return index < import_count ? imports[index] : 0;
}

/* Cascade */

typedef struct
{
    const block_t *block;
    uint32_t specificity;
    uint32_t order;
    uint8_t level;
    uint8_t pseudo;
    /* The shadow-tree context: 0 for the element's own tree, below 0 for rules of shadow trees
       inside it (:host, ::slotted), above 0 for trees outside it (::part). Normal declarations
       of outer trees win, important ones of inner trees. */
    int8_t context;
} hit_t;

static hit_t hits[HIT_LIMIT];
static unsigned hit_count;

static bool alone; /* css_style_alone: the page's rules do not apply */
static uint16_t element_scope; /* the sheets of the tree of the element styled */

static void add_hit(const rule_t *rule, int context)
{
    if (hit_count < HIT_LIMIT)
        hits[hit_count++] = (hit_t){rule->block,
                                    rule->selector->specificity,
                                    rule->order,
                                    rule->block->origin == ORIGIN_UA ? LEVEL_UA : LEVEL_AUTHOR,
                                    rule->selector->pseudo,
                                    (int8_t)context};
}

static void add_hits(const rule_t *rule, const node_t *e)
{
    for (; rule; rule = rule->next)
        if (hit_count < HIT_LIMIT && (!alone || rule->block->origin == ORIGIN_UA) &&
            (rule->scope == element_scope || rule->block->origin == ORIGIN_UA) &&
            (!filtering || ancestors_may_match(rule->selector)) &&
            matches(rule->selector->right, e))
            add_hit(rule, 0);
}

static bool same_text(const char *a, const char *b);

/* The sheets of the tree a node is in */
static uint16_t scope_of(const node_t *n)
{
    const node_t *root = node_tree_root(n);
    return node_is_shadow_root(root) ? root->scope : SCOPE_DOCUMENT;
}

/* exportparts of a host: the names its parts have outside, from names inside; false when none
   goes out */
static bool export_parts(const node_t *host, const char **names, unsigned *count)
{
    const char *list = node_attribute(host, a_exportparts);
    unsigned kept = 0;
    const char *out[8];
    for (const char *p = list; p && *p && kept < 8;)
    {
        while (*p == ',' || is_space(*p))
            ++p;
        const char *inner = p;
        while (*p && *p != ',' && *p != ':' && !is_space(*p))
            ++p;
        uint32_t inner_length = (uint32_t)(p - inner);
        while (is_space(*p))
            ++p;
        const char *outer = inner;
        uint32_t outer_length = inner_length;
        if (*p == ':')
        {
            ++p;
            while (is_space(*p))
                ++p;
            outer = p;
            while (*p && *p != ',' && !is_space(*p))
                ++p;
            outer_length = (uint32_t)(p - outer);
        }
        while (*p && *p != ',')
            ++p;
        for (unsigned i = 0; inner_length && outer_length && i < *count && kept < 8; ++i)
            if (text_size(names[i]) == inner_length && equal_part(names[i], inner, inner_length, false))
                out[kept++] = page_text(outer, outer_length);
    }
    *count = 0;
    for (unsigned i = 0; i < kept; ++i)
        if (out[i])
            names[(*count)++] = out[i];
    return *count > 0;
}

/* The rules of other trees for an element: :host rules of its own shadow tree, ::slotted rules
   of the trees whose slots show it, ::part rules of the trees around its tree */
static void add_tree_hits(const node_t *e, const node_t *tree_host)
{
    if (alone || !media.author_styles)
        return;
    const node_t *saved = match_host;
    if (e->shadow && e->shadow->scope != SCOPE_NONE)
    {
        match_host = e;
        for (const rule_t *rule = host_rules; rule; rule = rule->next)
            if (rule->scope == e->shadow->scope && matches(rule->selector->right, e))
                add_hit(rule, -1);
    }
    int depth = 0;
    for (const node_t *slot = e->slot; slot && depth < 32; slot = slot->slot)
    {
        ++depth;
        const node_t *slot_host = node_tree_host(slot);
        uint16_t scope = slot_host ? slot_host->shadow->scope : SCOPE_NONE;
        if (scope == SCOPE_NONE)
            continue;
        for (const rule_t *rule = slotted_rules; rule; rule = rule->next)
        {
            if (rule->scope != scope)
                continue;
            match_host = 0;
            if (!match_list(rule->selector->slotted, e))
                continue;
            match_host = slot_host;
            if (matches(rule->selector->right, slot))
                add_hit(rule, -depth);
        }
        if (!slot->parent || !slot->parent->shadow)
            break; /* the slot is not shown by another slot */
    }
    const char *list = tree_host ? node_attribute(e, a_part) : 0;
    if (list && part_rules)
    {
        const char *names[8];
        unsigned count = 0;
        for (const char *p = list; *p && count < 8;)
        {
            while (is_space(*p))
                ++p;
            const char *start = p;
            while (*p && !is_space(*p))
                ++p;
            if (p > start)
                names[count++] = page_text(start, (uint32_t)(p - start));
            if (!names[count - 1])
                --count;
        }
        depth = 0;
        for (const node_t *host = tree_host; host && count && depth < 32;)
        {
            ++depth;
            uint16_t scope = scope_of(host);
            for (const rule_t *rule = part_rules; rule; rule = rule->next)
            {
                if (rule->scope != scope)
                    continue;
                bool named = false;
                for (unsigned i = 0; i < count && !named; ++i)
                    named = same_text(names[i], rule->selector->part);
                if (!named)
                    continue;
                match_host = 0;
                if (rule->selector->part_state->first &&
                    !match_compound(rule->selector->part_state, e))
                    continue;
                match_host = node_tree_host(host);
                if (matches(rule->selector->right, host))
                    add_hit(rule, depth);
            }
            const node_t *outer = node_tree_host(host);
            if (!outer || !export_parts(host, names, &count))
                break;
            host = outer;
        }
    }
    match_host = saved;
}

static bool hit_before(const hit_t *a, const hit_t *b)
{
    if (a->level != b->level)
        return a->level < b->level;
    if (a->context != b->context)
        return a->context < b->context;
    if (a->specificity != b->specificity)
        return a->specificity < b->specificity;
    return a->order < b->order;
}

static void sort_hits(void)
{
    for (unsigned i = 1; i < hit_count; ++i)
    {
        hit_t h = hits[i];
        unsigned j = i;
        while (j && hit_before(&h, &hits[j - 1]))
        {
            hits[j] = hits[j - 1];
            --j;
        }
        hits[j] = h;
    }
}

enum
{
    PASS_CUSTOM,
    PASS_FONT,
    PASS_REST
};

static void apply_hits(context_t *c, uint8_t pseudo, int pass, custom_t **local)
{
    /* Normal declarations by level, then important ones: author and inline, then UA. Important
       ones of inner shadow trees win over outer ones. */
    int low = 0, high = 0;
    for (unsigned i = 0; i < hit_count; ++i)
    {
        low = hits[i].context < low ? hits[i].context : low;
        high = hits[i].context > high ? hits[i].context : high;
    }
    for (int round = 0, context = high; round < 3;
         round == 1 && context > low ? --context : (++round, context = high))
        for (unsigned i = 0; i < hit_count; ++i)
        {
            const hit_t *h = &hits[i];
            if (h->pseudo != pseudo)
                continue;
            if (round == 1 && h->context != context)
                continue;
            if (round == 1 && h->level < LEVEL_AUTHOR)
                continue;
            if (round == 2 && h->level != LEVEL_UA)
                continue;
            for (uint32_t k = 0; k < h->block->count; ++k)
            {
                const declaration_t *d = &h->block->items[k];
                if (d->important != (round > 0))
                    continue;
                if (pass == PASS_CUSTOM)
                {
                    if (d->property != P_CUSTOM || !local)
                        continue;
                    custom_t *table = *local;
                    if (!table || (table->count + 1) * 2 > table->capacity)
                    {
                        uint32_t capacity = table ? table->capacity * 2 : 64;
                        custom_t *larger =
                            page_alloc(sizeof(custom_t) + capacity * sizeof(table->items[0]));
                        if (!larger)
                            continue;
                        larger->capacity = capacity;
                        for (uint32_t s = 0; table && s < table->capacity; ++s)
                            if (table->items[s].name)
                            {
                                const char *key = table->items[s].name;
                                uint32_t slot =
                                    ((uint32_t)(uintptr_t)key >> 3) * 2654435761u & (capacity - 1);
                                while (larger->items[slot].name)
                                    slot = (slot + 1) & (capacity - 1);
                                larger->items[slot] = table->items[s];
                                ++larger->count;
                            }
                        *local = table = larger;
                    }
                    uint32_t slot =
                        ((uint32_t)(uintptr_t)d->name >> 3) * 2654435761u & (table->capacity - 1);
                    while (table->items[slot].name && table->items[slot].name != d->name)
                        slot = (slot + 1) & (table->capacity - 1);
                    if (!table->items[slot].name)
                        ++table->count;
                    table->items[slot].name = d->name;
                    table->items[slot].value = d->value;
                    table->items[slot].length = d->length;
                    continue;
                }
                all_fonts = pass == PASS_FONT;
                if (d->property == P_CUSTOM ||
                    (d->property != P_ALL && font_property(d->property) != all_fonts))
                    continue;
                c->level = h->level;
                c->pseudo = pseudo;
                c->base = h->block->base;
                apply_declaration(c, d);
            }
        }
}

/* revert in a page's sheet: the property gets what the browser's own sheet gives it. */
static void revert_property(context_t *c, unsigned property)
{
    reset_property(c, property, false, true);
    uint8_t level = c->level;
    c->level = LEVEL_UA;
    for (unsigned i = 0; i < hit_count && hits[i].level == LEVEL_UA; ++i)
    {
        if (hits[i].pseudo != c->pseudo)
            continue;
        for (uint32_t k = 0; k < hits[i].block->count; ++k)
        {
            const declaration_t *d = &hits[i].block->items[k];
            bool part = property == P_ALL && d->property < P_LONGHANDS &&
                        font_property(d->property) == all_fonts;
            for (unsigned j = 0; property >= P_LONGHANDS && property != P_ALL &&
                                 j < shorthands[property - P_LONGHANDS][0];
                 ++j)
                part = part || shorthands[property - P_LONGHANDS][j + 1] == d->property;
            if (!d->important && (d->property == property || part))
                apply_declaration(c, d);
        }
    }
    c->level = level;
}

static custom_t *copy_custom(const custom_t *from)
{
    if (!from)
        return 0;
    custom_t *copy = page_alloc(sizeof(custom_t) + from->capacity * sizeof(from->items[0]));
    if (copy)
        memcpy(copy, from, sizeof(custom_t) + from->capacity * sizeof(from->items[0]));
    return copy;
}

static void compute(style_t *s, const style_t *parent, const node_t *e, uint8_t pseudo)
{
    /* Inherited values come from the parent, the rest start at their initial values. */
    *s = initial;
    s->color = parent->color;
    s->font_size = parent->font_size;
    s->line_height = parent->line_height;
    s->line_height_kind = parent->line_height_kind;
    s->text_indent_px = parent->text_indent_px;
    s->text_indent_percent = parent->text_indent_percent;
    s->letter_spacing = parent->letter_spacing;
    s->border_spacing[0] = parent->border_spacing[0];
    s->border_spacing[1] = parent->border_spacing[1];
    s->font_weight = parent->font_weight;
    s->font_family = parent->font_family;
    s->web_family = parent->web_family;
    s->italic = parent->italic;
    s->text_align = parent->text_align;
    s->white_space = parent->white_space;
    s->text_transform = parent->text_transform;
    s->list_style = parent->list_style;
    s->list_inside = parent->list_inside;
    s->hidden = parent->hidden;
    s->no_pointer = parent->no_pointer;
    s->collapse = parent->collapse;
    s->caption_bottom = parent->caption_bottom;
    s->break_words = parent->break_words;
    s->small_caps = parent->small_caps;
    s->text_shadow = parent->text_shadow;
    s->custom = parent->custom;
    s->svg = parent->svg;
    context_t c = {.style = s, .parent = parent, .node = e};
    for (unsigned i = 0; i < 4; ++i)
        c.current_border[i] = true;
    c.current_decoration = true;
    c.current_outline = true;
    custom_t *local = 0;
    bool has_custom = false;
    for (unsigned i = 0; i < hit_count && !has_custom; ++i)
        if (hits[i].pseudo == pseudo)
            for (uint32_t k = 0; k < hits[i].block->count && !has_custom; ++k)
                has_custom = hits[i].block->items[k].property == P_CUSTOM;
    if (has_custom)
    {
        local = copy_custom(parent->custom);
        apply_hits(&c, pseudo, PASS_CUSTOM, &local);
        if (local)
            s->custom = local;
    }
    apply_hits(&c, pseudo, PASS_FONT, 0);
    if (s->line_height_kind == 3)
    {
        s->line_height_kind = 2;
        s->line_height = round64(scale(s->font_size, s->line_height, 1000));
    }
    apply_hits(&c, pseudo, PASS_REST, 0);
    for (unsigned i = 0; i < 4; ++i)
    {
        if (c.current_border[i])
            s->border_color[i] = s->color;
        if (s->border_style[i] == BORDER_NONE)
            s->border_width[i] = 0;
    }
    if (c.current_decoration)
        s->decoration_color = s->color;
    if (c.current_outline)
        s->outline_color = s->color;
    if (s->outline_style == BORDER_NONE)
        s->outline_width = 0;
    /* Decorations reach the text inside, except through boxes that stand on their own. */
    bool atomic = s->display == DISPLAY_INLINE_BLOCK || s->display == DISPLAY_INLINE_TABLE ||
                  s->display == DISPLAY_INLINE_FLEX || s->display == DISPLAY_INLINE_GRID ||
                  s->float_side != FLOAT_NONE || s->position == POSITION_ABSOLUTE ||
                  s->position == POSITION_FIXED;
    if (!atomic && parent->decoration && !(s->decoration & parent->decoration))
    {
        if (!s->decoration)
            s->decoration_color = parent->decoration_color;
        s->decoration |= parent->decoration;
    }
    uint8_t x = c.overflow[0], y = c.overflow[1];
    if (x || y)
    {
        /* visible, hidden, clip, scroll, auto, overlay; next to hidden, scroll or auto,
           visible is auto and clip is hidden */
        if (x == 1 || x >= 3 || y == 1 || y >= 3)
        {
            x = x == 0 ? 4 : x == 2 ? 1 : x;
            y = y == 0 ? 4 : y == 2 ? 1 : y;
        }
        s->clip = x == 1 || x == 2 || y == 1 || y == 2;
        s->scrolls = (uint8_t)((x >= 3 ? SCROLLS_X : 0) | (y >= 3 ? SCROLLS_Y : 0));
    }
    if (c.masked)
    {
        s->background = 0;
        s->background_image = 0;
        s->layers = 0;
        s->layer_count = 0;
    }
    /* Floated and absolute boxes become blocks. */
    if ((s->float_side != FLOAT_NONE || s->position == POSITION_ABSOLUTE ||
         s->position == POSITION_FIXED) &&
        (s->display == DISPLAY_INLINE || s->display == DISPLAY_INLINE_BLOCK ||
         s->display == DISPLAY_TABLE_CELL || s->display == DISPLAY_TABLE_ROW ||
         s->display == DISPLAY_TABLE_ROW_GROUP || s->display == DISPLAY_TABLE_CAPTION))
        s->display = DISPLAY_BLOCK;
    if (s->display == DISPLAY_INLINE_TABLE && (s->float_side || s->position >= POSITION_ABSOLUTE))
        s->display = DISPLAY_TABLE;
    if (s->display == DISPLAY_INLINE_FLEX && (s->float_side || s->position >= POSITION_ABSOLUTE))
        s->display = DISPLAY_FLEX;
    if (s->display == DISPLAY_INLINE_GRID && (s->float_side || s->position >= POSITION_ABSOLUTE))
        s->display = DISPLAY_GRID;
    if (s->position == POSITION_ABSOLUTE || s->position == POSITION_FIXED)
        s->float_side = FLOAT_NONE;
}

/* HTML attributes that act as styles, such as width and bgcolor. */
static block_t *hints(const node_t *e)
{
    static char text[1024];
    uint32_t length = 0;
#define HINT(...)                                                                                  \
    do                                                                                             \
    {                                                                                              \
        const char *parts[] = {__VA_ARGS__};                                                       \
        for (unsigned i_ = 0; i_ < sizeof(parts) / sizeof(parts[0]); ++i_)                         \
            for (const char *q_ = parts[i_]; *q_ && length + 2 < sizeof(text); ++q_)               \
                text[length++] = *q_;                                                              \
        text[length++] = ';';                                                                      \
    } while (0)
    const char *v;
    bool any = false;
    for (const attribute_t *a = e->attributes; a && !any; a = a->next)
        any = a->name != a_class && a->name != a_id && a->name != a_style;
    if (!any)
        return 0;
    char number[48];
    /* A length attribute: digits, optionally with % or px. */
#define LENGTH_OF(value)                                                                           \
    ({                                                                                             \
        uint32_t n_ = 0;                                                                           \
        const char *q_ = (value);                                                                  \
        while (*q_ == ' ')                                                                         \
            ++q_;                                                                                  \
        while (((*q_ >= '0' && *q_ <= '9') || *q_ == '.') && n_ + 4 < sizeof(number))              \
            number[n_++] = *q_++;                                                                  \
        if (n_ && *q_ == '%')                                                                      \
            number[n_++] = '%';                                                                    \
        else if (n_)                                                                               \
            number[n_++] = 'p', number[n_++] = 'x';                                                \
        number[n_] = '\0';                                                                         \
        n_;                                                                                        \
    })
    switch (e->tag)
    {
    case TAG_IMG:
    case TAG_TABLE:
    case TAG_TD:
    case TAG_TH:
    case TAG_COL:
    case TAG_IFRAME:
    case TAG_VIDEO:
    case TAG_CANVAS:
    case TAG_EMBED:
    case TAG_OBJECT:
    case TAG_HR:
    case TAG_SVG:
        if ((v = node_attribute_text(e, "width")) && LENGTH_OF(v) &&
            (number[0] != '0' || e->tag != TAG_TD))
            HINT("width:", number);
        if (e->tag != TAG_HR && (v = node_attribute_text(e, "height")) && LENGTH_OF(v))
            HINT("height:", number);
        break;
    default:
        break;
    }
    /* Presentation attributes of SVG elements, below every rule */
    static const char *const presentation[] = {
        "fill",           "stroke",          "stroke-width", "fill-rule", "fill-opacity",
        "stroke-opacity", "stroke-linecap",  "stroke-linejoin", "opacity", "visibility",
        "display",        "color",           "clip-rule"};
    for (unsigned i = 0; e->foreign && i < sizeof(presentation) / sizeof(presentation[0]); ++i)
        if ((v = node_attribute_text(e, presentation[i])) && *v)
        {
            char clean[128];
            unsigned k = 0;
            for (; v[k] && v[k] != ';' && v[k] != '{' && v[k] != '}' && k + 1 < sizeof(clean); ++k)
                clean[k] = v[k];
            clean[k] = '\0';
            HINT(presentation[i], ":", clean);
        }
    if ((v = node_attribute_text(e, "bgcolor")) && *v)
    {
        bool bare_hex = (text_size(v) == 6 || text_size(v) == 3) && hex_digits(v, text_size(v));
        HINT("background-color:", bare_hex ? "#" : "", v);
    }
    if (node_attribute_text(e, "hidden"))
        HINT("display:none");
    if ((v = node_attribute_text(e, "align")))
    {
        bool left = same_nocase(v, text_size(v), "left"),
             right = same_nocase(v, text_size(v), "right");
        bool center =
            same_nocase(v, text_size(v), "center") || same_nocase(v, text_size(v), "middle");
        if (e->tag == TAG_TABLE || e->tag == TAG_IMG || e->tag == TAG_IFRAME)
        {
            if (left)
                HINT("float:left");
            else if (right)
                HINT("float:right");
            else if (center && e->tag == TAG_TABLE)
                HINT("margin-left:auto;margin-right:auto");
            else if (center)
                HINT("vertical-align:middle");
        }
        else if (e->tag == TAG_HR)
        {
            if (left)
                HINT("margin-left:0;margin-right:auto");
            else if (right)
                HINT("margin-left:auto;margin-right:0");
        }
        else if (left || right || center || same_nocase(v, text_size(v), "justify"))
            HINT("text-align:", center ? "center" : v);
    }
    if ((e->tag == TAG_TD || e->tag == TAG_TH || e->tag == TAG_TR || e->tag == TAG_TBODY ||
         e->tag == TAG_THEAD) &&
        (v = node_attribute_text(e, "valign")) && *v)
        HINT("vertical-align:", v);
    if ((e->tag == TAG_TD || e->tag == TAG_TH) && node_attribute_text(e, "nowrap"))
        HINT("white-space:nowrap");
    if (e->tag == TAG_TABLE)
    {
        if ((v = node_attribute_text(e, "cellspacing")) && LENGTH_OF(v))
            HINT("border-spacing:", number);
        if ((v = node_attribute_text(e, "border")) && (LENGTH_OF(v) || !*v))
            HINT("border:", *v ? number : "1px", " outset gray");
    }
    if (e->tag == TAG_TD || e->tag == TAG_TH)
    {
        const node_t *table = e->parent;
        while (table && table->tag != TAG_TABLE)
            table = table->parent;
        if (table && (v = node_attribute_text(table, "cellpadding")) && LENGTH_OF(v))
            HINT("padding:", number);
        if (table && (v = node_attribute_text(table, "border")) &&
            (!*v || (LENGTH_OF(v) && number[0] != '0')))
            HINT("border:1px inset gray");
        const node_t *row = e->parent;
        if (row && row->tag == TAG_TR && (v = node_attribute_text(row, "valign")) && *v)
            HINT("vertical-align:", v);
    }
    if (e->tag == TAG_IMG)
    {
        if ((v = node_attribute_text(e, "border")) && LENGTH_OF(v))
            HINT("border:", number, " solid");
        if ((v = node_attribute_text(e, "hspace")) && LENGTH_OF(v))
            HINT("margin-left:", number, ";margin-right:", number);
        if ((v = node_attribute_text(e, "vspace")) && LENGTH_OF(v))
            HINT("margin-top:", number, ";margin-bottom:", number);
    }
    if (e->tag == TAG_BODY && (v = node_attribute_text(e, "text")) && *v)
        HINT("color:", v);
    if (e->tag == TAG_OTHER && e->name[0] == 'f' && e->name[1] == 'o' && e->name[2] == 'n' &&
        e->name[3] == 't' && !e->name[4])
    {
        if ((v = node_attribute_text(e, "color")) && *v)
            HINT("color:", v);
        if ((v = node_attribute_text(e, "face")) && *v)
            HINT("font-family:", v);
        if ((v = node_attribute_text(e, "size")) && *v)
        {
            static const char *const sizes[] = {"x-small", "small",    "medium",   "large",
                                                "x-large", "xx-large", "xxx-large"};
            int32_t n = 0;
            const char *q = v;
            bool relative = *q == '+' || *q == '-';
            int32_t sign = *q == '-' ? -1 : 1;
            q += relative;
            while (*q >= '0' && *q <= '9')
                n = n < 1000 ? n * 10 + (*q - '0') : n, ++q; /* 1 to 7 in the end */
            n = relative ? 3 + sign * n : n;
            n = n < 1 ? 1 : n > 7 ? 7 : n;
            HINT("font-size:", sizes[n - 1]);
        }
    }
    if ((e->tag == TAG_OL || e->tag == TAG_UL || e->tag == TAG_LI) &&
        (v = node_attribute_text(e, "type")) && *v)
    {
        const char *type = v[0] == '1'   ? "decimal"
                           : v[0] == 'a' ? "lower-alpha"
                           : v[0] == 'A' ? "upper-alpha"
                           : v[0] == 'i' ? "lower-roman"
                           : v[0] == 'I' ? "upper-roman"
                                         : v;
        HINT("list-style-type:", type);
    }
    if (e->tag == TAG_BR && (v = node_attribute_text(e, "clear")) && *v)
        HINT("clear:", same_nocase(v, text_size(v), "all") ? "both" : v);
    if (e->tag == TAG_HR && node_attribute_text(e, "noshade"))
        HINT("border-style:solid;background-color:gray");
    if (e->tag == TAG_HR && (v = node_attribute_text(e, "size")) && LENGTH_OF(v))
        HINT("height:", number, ";border-width:0;background-color:gray");
#undef HINT
#undef LENGTH_OF
    if (!length)
        return 0;
    return parse_declarations(text, text + length, ORIGIN_AUTHOR);
}

static void style_element(node_t *e, const style_t *parent)
{
    hit_count = 0;
    e->before = e->after = 0;
    /* The rules of the element's tree, with its host as :host */
    const node_t *tree_host = node_tree_host(e);
    element_scope = tree_host ? tree_host->shadow->scope : SCOPE_DOCUMENT;
    match_host = tree_host;
    if (e->id)
    {
        bucket_t *b = bucket_for(index_ids, e->id, false);
        if (b)
            add_hits(b->rules, e);
    }
    for (uint32_t i = 0; i < e->class_count; ++i)
    {
        bool repeated = false;
        for (uint32_t k = 0; k < i && !repeated; ++k)
            repeated = e->classes[k] == e->classes[i];
        bucket_t *b = repeated ? 0 : bucket_for(index_classes, e->classes[i], false);
        if (b)
            add_hits(b->rules, e);
    }
    bucket_t *b = bucket_for(index_tags, e->name, false);
    if (b)
        add_hits(b->rules, e);
    add_hits(universal, e);
    add_tree_hits(e, tree_host);
    match_host = 0;
    if (media.author_styles)
    {
        block_t *hint = hints(e);
        if (hint && hit_count < HIT_LIMIT)
            hits[hit_count++] = (hit_t){hint, 0, 0, LEVEL_HINT, PSEUDO_NONE, 0};
        const char *inline_style = node_attribute(e, a_style);
        if (inline_style && *inline_style && hit_count < HIT_LIMIT)
        {
            block_t *block = parse_declarations(
                inline_style, inline_style + text_size(inline_style), ORIGIN_AUTHOR);
            if (block)
                hits[hit_count++] = (hit_t){block, 0xFFFFFFFFu, 0, LEVEL_INLINE, PSEUDO_NONE, 0};
        }
    }
    sort_hits();
    e->style = page_alloc(sizeof(style_t));
    if (!e->style)
        return;
    compute(e->style, parent, e, PSEUDO_NONE);
    if (e->tag == TAG_HTML && !parent_element(e) && !tree_host)
        root_font = e->style->font_size;
    /* The overflow of the root, or of the body when the root has none, belongs to the window */
    const node_t *up = parent_element(e);
    if (!tree_host &&
        ((e->tag == TAG_HTML && !up) || (e->tag == TAG_BODY && up && up->tag == TAG_HTML &&
                                         !parent_element(up) && !root_overflow)))
    {
        style_t *s = e->style;
        if (e->tag == TAG_HTML)
            root_overflow = s->clip || s->scrolls;
        if (e->tag == TAG_HTML || !root_overflow)
            window_locked = s->clip && !s->scrolls;
        s->clip = false;
        s->scrolls = 0;
    }
    for (uint8_t pseudo = PSEUDO_BEFORE; pseudo <= PSEUDO_AFTER; ++pseudo)
    {
        bool any = false;
        for (unsigned i = 0; i < hit_count && !any; ++i)
            any = hits[i].pseudo == pseudo;
        if (!any || e->style->display == DISPLAY_NONE)
            continue;
        style_t *s = page_alloc(sizeof(style_t));
        if (!s)
            continue;
        compute(s, e->style, e, pseudo);
        if (s->content && s->display != DISPLAY_NONE)
            *(pseudo == PSEUDO_BEFORE ? &e->before : &e->after) = s;
    }
}

static void number_children(node_t *parent)
{
    uint32_t count = 0;
    for (node_t *child = parent->first; child; child = child->next)
        if (child->type == NODE_ELEMENT)
            child->index = ++count;
    for (node_t *child = parent->first; child; child = child->next)
        if (child->type == NODE_ELEMENT)
            child->siblings = count;
}

bool css_window_locked(void)
{
    return window_locked;
}

void css_style_alone(node_t *top)
{
    if (!top || !index_ids)
        return;
    bool saved_filtering = filtering, saved_root_overflow = root_overflow,
         saved_window_locked = window_locked;
    int32_t saved_root_font = root_font;
    filtering = false;
    alone = true;
    for (node_t *node = top; node;)
    {
        if (node->first)
            number_children(node);
        if (node->type == NODE_ELEMENT)
        {
            const style_t *parent =
                node->parent && node->parent->style ? node->parent->style : &initial;
            style_element(node, parent);
            if (page_full())
                break;
        }
        if (node->first)
            node = node->first;
        else
        {
            while (node && node != top && !node->next)
                node = node->parent;
            node = node && node != top ? node->next : 0;
        }
    }
    alone = false;
    filtering = saved_filtering;
    root_overflow = saved_root_overflow;
    window_locked = saved_window_locked;
    root_font = saved_root_font;
}

/* The style of the flat parent, for inheritance */
static const style_t *parent_style(const node_t *node)
{
    const node_t *p = node_flat_parent(node);
    return p && p->style ? p->style : &initial;
}

static void number_tree(node_t *node)
{
    if (node->first)
        number_children(node);
    if (node->type == NODE_ELEMENT && node->shadow && node->shadow->first)
        number_children(node->shadow);
}

void css_style_document(node_t *document)
{
    svg_forget();
    if (!document || !index_ids)
        return;
    for (uint32_t i = 0; i < (1u << FILTER_BITS); ++i)
        ancestor_filter[i] = 0;
    /* The styles of the last layout were in the memory just freed; nodes the flat tree does
       not show (children no slot shows, what slots with assigned nodes hold, what is under
       display: none) must not keep them */
    for (node_t *n = document; n; n = node_walk_next(n, document))
        n->style = n->before = n->after = 0;
    filtering = true;
    /* The flat tree: hosts show their shadow trees, slots what is assigned to them */
    for (node_t *node = document; node;)
    {
        number_tree(node);
        if (node->type == NODE_ELEMENT)
        {
            if (node->shadow)
                node_assign_slots(node);
            style_element(node, parent_style(node));
            if (page_full())
            {
                filtering = false;
                return;
            }
        }
        /* Elements under display: none need no styles; neither do scripts. The styles they
           had came from the memory of an older layout, which is gone. */
        bool skip =
            node->type == NODE_ELEMENT && (!node->style || node->style->display == DISPLAY_NONE);
        node_t *first = skip ? 0 : node_flat_first(node);
        if (first)
        {
            if (node->type == NODE_ELEMENT)
                filter_element(node, 1);
            node = first;
        }
        else
        {
            for (;;)
            {
                node_t *up = node_flat_parent(node);
                node_t *next = up ? node_flat_next(node, up) : 0;
                if (next || !up)
                {
                    node = next;
                    break;
                }
                node = up;
                if (node->type == NODE_ELEMENT)
                    filter_element(node, -1);
            }
            if (!node)
                break;
        }
    }
    filtering = false;
}

void css_set_state(const node_t *hover, const node_t *active, const node_t *focus,
                   const node_t *target)
{
    state_hover = hover;
    state_active = active;
    state_focus = focus;
    state_target = target;
}

static bool same_text(const char *a, const char *b)
{
    if (!a || !b)
        return a == b;
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static bool same_bytes(const void *a, const void *b, uint32_t size)
{
    const uint8_t *p = a, *q = b;
    if (!p || !q)
        return p == q;
    for (uint32_t i = 0; i < size; ++i)
        if (p[i] != q[i])
            return false;
    return true;
}

static bool same_areas(const grid_areas_t *a, const grid_areas_t *b)
{
    if (!a || !b)
        return a == b;
    return a->rows == b->rows && a->columns == b->columns &&
           same_bytes(a->names, b->names, (uint32_t)(a->rows * a->columns * sizeof(char *)));
}

/* Whether two styles lay out the same: equal but for the parts that are only painted. */
static bool same_layout(const style_t *a, const style_t *b)
{
    static style_t x, y;
    x = *a;
    y = *b;
    style_t *pair[2] = {&x, &y};
    for (unsigned k = 0; k < 2; ++k)
    {
        style_t *s = pair[k];
        s->color = s->background = s->decoration_color = s->outline_color = 0;
        s->decoration = 0;
        s->opacity = 0;
        s->z_index = 0;
        s->masks = 0;
        s->mask_count = 0;
        s->mask_image = s->mask_base = 0;
        s->mask_size_kind = s->mask_repeat = 0;
        s->mask_size[0] = s->mask_size[1] = s->mask_position[0] = s->mask_position[1] = (length_t){0};
        s->hidden = false;
        s->outline_style = 0;
        s->outline_width = s->outline_offset = 0;
        for (unsigned i = 0; i < 4; ++i)
            s->border_color[i] = 0;
        s->layers = 0;
        s->layer_count = 0;
        s->background_base = 0;
        s->shadows = 0;
        s->shadow_count = 0;
        s->text_shadow = 0;
        s->custom = 0;
        s->transform = 0;
        s->transform_count = 0;
        s->transform_origin[0] = s->transform_origin[1] = (length_t){0};
        s->animations = 0;
        s->transitions = 0;
        s->background_size_kind = s->background_repeat = 0;
        s->background_size[0] = s->background_size[1] = (length_t){0};
        s->background_position[0] = s->background_position[1] = (length_t){0};
        for (unsigned i = 0; i < 4; ++i)
            s->radius[i] = s->radius_y[i] = (length_t){0};
    }
    /* Generated text and picture addresses count by what they say */
    if (same_text(x.content, y.content))
        x.content = y.content;
    if (same_text(x.background_image, y.background_image))
        x.background_image = y.background_image;
    /* Tracks and areas are made again for each style */
    if (x.grid_columns.count == y.grid_columns.count &&
        same_bytes(x.grid_columns.tracks, y.grid_columns.tracks,
                   x.grid_columns.count * (uint32_t)sizeof(track_t)))
        x.grid_columns.tracks = y.grid_columns.tracks;
    if (x.grid_rows.count == y.grid_rows.count &&
        same_bytes(x.grid_rows.tracks, y.grid_rows.tracks,
                   x.grid_rows.count * (uint32_t)sizeof(track_t)))
        x.grid_rows.tracks = y.grid_rows.tracks;
    if (same_areas(x.areas, y.areas))
        x.areas = y.areas;
    const uint8_t *p = (const uint8_t *)&x, *q = (const uint8_t *)&y;
    for (uint32_t i = 0; i < sizeof(style_t); ++i)
        if (p[i] != q[i])
            return false;
    return true;
}

/* New styles for an element and what is inside it, put into the old ones where the layout
   stays the same. */
void (*css_restyled)(node_t *element);

static int restyle_subtree(node_t *top)
{
    int result = RESTYLE_NONE;
    for (node_t *node = top; node;)
    {
        bool inside = true;
        if (node->type == NODE_ELEMENT && node->style)
        {
            style_t *old = node->style, *old_before = node->before, *old_after = node->after;
            style_element(node, parent_style(node));
            if (css_restyled && node->style)
                css_restyled(node);
            style_t *fresh = node->style;
            if (!fresh || page_full())
            {
                node->style = old;
                node->before = old_before;
                node->after = old_after;
                return RESTYLE_LAYOUT;
            }
            bool same = same_layout(old, fresh) && !old_before == !node->before &&
                        !old_after == !node->after &&
                        (!old_before || (same_layout(old_before, node->before) &&
                                         same_text(old_before->content, node->before->content))) &&
                        (!old_after || (same_layout(old_after, node->after) &&
                                        same_text(old_after->content, node->after->content)));
            if (!same)
                return RESTYLE_LAYOUT;
            uint8_t *a = (uint8_t *)old;
            const uint8_t *b = (const uint8_t *)fresh;
            bool changed = false;
            for (uint32_t i = 0; i < sizeof(style_t) && !changed; ++i)
                changed = a[i] != b[i];
            if (changed)
            {
                *old = *fresh;
                result = RESTYLE_PAINT;
            }
            if (old_before)
                *old_before = *node->before;
            if (old_after)
                *old_after = *node->after;
            node->style = old;
            node->before = old_before;
            node->after = old_after;
            inside = old->display != DISPLAY_NONE; /* nothing inside is shown */
        }
        node_t *first = inside ? node_flat_first(node) : 0;
        if (first)
            node = first;
        else
        {
            for (;;)
            {
                if (node == top)
                    return result;
                node_t *up = node_flat_parent(node);
                node_t *next = up ? node_flat_next(node, up) : 0;
                if (next || !up)
                {
                    node = next;
                    break;
                }
                node = up;
            }
        }
    }
    return result;
}

/* Restyles the elements that depend on a state, along the paths from the old and the new
   elements of the state up to where they meet: the subtree of the top one on each path. */
static int restyle_paths(const node_t *before, const node_t *after, uint8_t bit, int result)
{
    const node_t *ends[2] = {before, after};
    for (unsigned k = 0; k < 2 && result != RESTYLE_LAYOUT; ++k)
    {
        const node_t *top = 0;
        for (const node_t *n = ends[k]; n; n = node_flat_parent(n))
        {
            /* Common ancestors keep their state */
            bool common = false;
            for (const node_t *m = ends[1 - k]; m && !common; m = node_flat_parent(m))
                common = m == n;
            if (common)
                break;
            if ((n->dynamic & bit) && n->type == NODE_ELEMENT)
                top = n;
        }
        if (top)
        {
            int got = restyle_subtree((node_t *)top);
            if (got > result)
                result = got;
        }
    }
    return result;
}

int css_restyle_node(node_t *top)
{
    svg_forget();
    if (!index_ids)
        return RESTYLE_LAYOUT;
    return restyle_subtree(top);
}

int css_restyle_state(const node_t *hover, const node_t *active, const node_t *focus,
                      const node_t *target)
{
    const node_t *old[4] = {state_hover, state_active, state_focus, state_target};
    const node_t *fresh[4] = {hover, active, focus, target};
    css_set_state(hover, active, focus, target);
    svg_forget();
    if (!index_ids)
        return RESTYLE_LAYOUT;
    int result = RESTYLE_NONE;
    for (unsigned i = 0; i < 4 && result != RESTYLE_LAYOUT; ++i)
        if (old[i] != fresh[i])
            result = restyle_paths(old[i], fresh[i], (uint8_t)(1u << i), result);
    return result;
}

style_t *css_anonymous(const style_t *parent, uint8_t display)
{
    style_t *s = page_alloc(sizeof(style_t));
    if (!s)
        return 0;
    hit_count = 0;
    compute(s, parent, 0, PSEUDO_NONE);
    s->display = display;
    s->decoration = parent->decoration;
    s->decoration_color = parent->decoration_color;
    return s;
}
