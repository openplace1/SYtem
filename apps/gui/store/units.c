#include "ui.h"

/* UNITS.BIN, a sample program of SYStore (/Store/UNITS): converts lengths, masses,
   temperatures, areas, volumes, speeds, times and data sizes. The value converts as it is
   typed; the list below shows it in every unit of the kind at once. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Units",
    .keys = "ywkbo",
    .colors = {0xF2CC60u, 0xFFFFFFu, 0x5C4813u, 0x0969DAu, 0xD29922u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "  kkkkkkkkkkkkkkkkkkkkkkkkkkkk  ",
        "  kyyyyyyyyyyyyyyyyyyyyyyyyyyk  ",
        "  kykyyykyyykyyykyyykyyykyyyyk  ",
        "  kykyyykyyykyyykyyykyyykyyyyk  ",
        "  kykyyyyyyykyyyyyyykyyyyyyyyk  ",
        "  kykyyyyyyykyyyyyyykyyyyyyyyk  ",
        "  kyyyyyyyyyyyyyyyyyyyyyyyyyyk  ",
        "  kyyyyyyyyyyyyyyyyyyyyyyyyyyk  ",
        "  kooooooooooooooooooooooooook  ",
        "  kkkkkkkkkkkkkkkkkkkkkkkkkkkk  ",
        "                                ",
        "         bbb        bbb         ",
        "        bbbbbbbbbbbbbbbb        ",
        "         bbb        bbb         ",
        "                                ",
        "                                ",
        "                                ",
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

typedef struct
{
    const char *name;
    double factor; /* to the first unit of the kind with factor 1 */
} unit_t;

typedef struct
{
    const char *name;
    const unit_t *units;
    int count;
    int from, to; /* chosen at the start */
} kind_t;

static const unit_t lengths[] = {{"millimetre (mm)", 0.001}, {"centimetre (cm)", 0.01}, {"metre (m)", 1},
                                 {"kilometre (km)", 1000},   {"inch (in)", 0.0254},     {"foot (ft)", 0.3048},
                                 {"yard (yd)", 0.9144},      {"mile (mi)", 1609.344},   {"nautical mile", 1852}};
static const unit_t masses[] = {{"milligram (mg)", 1e-6}, {"gram (g)", 0.001},         {"kilogram (kg)", 1},
                                {"tonne (t)", 1000},      {"ounce (oz)", 0.028349523125}, {"pound (lb)", 0.45359237},
                                {"stone (st)", 6.35029318}};
static const unit_t temperatures[] = {{"Celsius (\xC2\xB0" "C)", 0}, {"Fahrenheit (\xC2\xB0" "F)", 0}, {"kelvin (K)", 0}};
static const unit_t areas[] = {{"square millimetre", 1e-6}, {"square centimetre", 1e-4}, {"square metre", 1},
                               {"hectare (ha)", 1e4},       {"square kilometre", 1e6},  {"square inch", 0.00064516},
                               {"square foot", 0.09290304}, {"acre", 4046.8564224}};
static const unit_t volumes[] = {{"millilitre (ml)", 0.001},     {"litre (l)", 1},
                                 {"cubic metre", 1000},          {"teaspoon (US)", 0.00492892159375},
                                 {"tablespoon (US)", 0.01478676478125}, {"cup (US)", 0.2365882365},
                                 {"pint (US)", 0.473176473},     {"gallon (US)", 3.785411784},
                                 {"gallon (UK)", 4.54609}};
static const unit_t speeds[] = {{"metre per second", 1},   {"kilometre per hour", 1 / 3.6}, {"mile per hour", 0.44704},
                                {"knot", 1852.0 / 3600.0}, {"foot per second", 0.3048}};
static const unit_t times[] = {{"millisecond", 0.001}, {"second", 1},     {"minute", 60},          {"hour", 3600},
                               {"day", 86400},         {"week", 604800}, {"year (365 days)", 31536000}};
static const unit_t data_sizes[] = {{"bit", 0.125},           {"byte (B)", 1},          {"kilobyte (kB)", 1e3},
                                    {"kibibyte (KiB)", 1024}, {"megabyte (MB)", 1e6},   {"mebibyte (MiB)", 1048576},
                                    {"gigabyte (GB)", 1e9},   {"gibibyte (GiB)", 1073741824.0},
                                    {"terabyte (TB)", 1e12},  {"tebibyte (TiB)", 1099511627776.0}};

#define KIND(name, list, from, to) {name, list, (int)(sizeof(list) / sizeof(list[0])), from, to}
static const kind_t kinds[] = {KIND("Length", lengths, 3, 7),     KIND("Mass", masses, 2, 5),
                               KIND("Temperature", temperatures, 0, 1), KIND("Area", areas, 2, 6),
                               KIND("Volume", volumes, 1, 7),     KIND("Speed", speeds, 1, 2),
                               KIND("Time", times, 3, 1),         KIND("Data", data_sizes, 6, 7)};
#define KIND_COUNT ((int)(sizeof(kinds) / sizeof(kinds[0])))
#define UNIT_LIMIT 10

static ui_widget_t widgets[20];
static ui_widget_t *kind_choice, *from_choice, *to_choice, *value_field, *result, *table;
static const char *kind_names[KIND_COUNT];
static const char *unit_names[UNIT_LIMIT];
static char value_text[32] = "1";
static char result_text[96];
static char rows[UNIT_LIMIT][96];
static const char *row_texts[UNIT_LIMIT];
static int kind;

/* Numbers: "12.5", "-3", "1e-3"; a comma works as the decimal point. */
static bool parse(const char *text, double *value)
{
    double number = 0, scale = 1;
    bool negative = false, digits = false, point = false;
    while (*text == ' ')
        ++text;
    if (*text == '-' || *text == '+')
        negative = *text++ == '-';
    for (; *text; ++text)
    {
        if (*text >= '0' && *text <= '9')
        {
            digits = true;
            if (point)
            {
                scale /= 10;
                number += (*text - '0') * scale;
            }
            else
                number = number * 10 + (*text - '0');
        }
        else if ((*text == '.' || *text == ',') && !point)
            point = true;
        else
            break;
    }
    if (digits && (*text == 'e' || *text == 'E'))
    {
        ++text;
        bool down = *text == '-';
        if (*text == '-' || *text == '+')
            ++text;
        int exponent = 0;
        while (*text >= '0' && *text <= '9' && exponent < 400)
            exponent = exponent * 10 + (*text++ - '0');
        while (exponent--)
            number = down ? number / 10 : number * 10;
    }
    while (*text == ' ')
        ++text;
    if (!digits || *text)
        return false;
    *value = negative ? -number : number;
    return true;
}

/* Up to ten significant digits, without trailing zeros; very big or small numbers as 1.5e-9. */
static char *format(char *out, double value)
{
    if (value != value)
        return text_append(out, "?");
    if (value < 0)
    {
        *out++ = '-';
        value = -value;
    }
    int exponent = 0;
    bool scientific = value != 0 && (value >= 1e15 || value < 1e-6);
    if (scientific)
    {
        while (value >= 10)
        {
            value /= 10;
            ++exponent;
        }
        while (value < 1)
        {
            value *= 10;
            --exponent;
        }
    }
    /* digits before the point, then as many after it as keep ten in all */
    int whole = 1;
    for (double limit = 10; value >= limit && whole < 16; limit *= 10)
        ++whole;
    int decimals = whole >= 10 ? 0 : 10 - whole;
    double rounding = 0.5;
    for (int i = 0; i < decimals; ++i)
        rounding /= 10;
    value += rounding;
    uint64_t integer = (uint64_t)value;
    double fraction = value - (double)integer;
    char digits[24];
    int count = 0;
    do
    {
        digits[count++] = (char)('0' + integer % 10u);
        integer /= 10u;
    } while (integer);
    while (count)
        *out++ = digits[--count];
    char *point = out;
    *out++ = '.';
    for (int i = 0; i < decimals; ++i)
    {
        fraction *= 10;
        int digit = (int)fraction;
        if (digit > 9)
            digit = 9;
        *out++ = (char)('0' + digit);
        fraction -= digit;
    }
    while (out > point + 1 && out[-1] == '0')
        --out;
    if (out == point + 1)
        out = point;
    *out = '\0';
    if (scientific)
    {
        *out++ = 'e';
        if (exponent < 0)
        {
            *out++ = '-';
            exponent = -exponent;
        }
        out = text_append_number(out, (uint32_t)exponent);
    }
    return out;
}

static double to_base(int unit, double value)
{
    if (kind != 2)
        return value * kinds[kind].units[unit].factor;
    return unit == 0 ? value : unit == 1 ? (value - 32) * 5 / 9 : value - 273.15; /* to Celsius */
}

static double from_base(int unit, double value)
{
    if (kind != 2)
        return value / kinds[kind].units[unit].factor;
    return unit == 0 ? value : unit == 1 ? value * 9 / 5 + 32 : value + 273.15;
}

/* The unit's short name: what is in brackets, else the whole name */
static const char *short_name(const char *name, char *out)
{
    const char *open = name;
    while (*open && *open != '(')
        ++open;
    if (!*open)
        return name;
    char *end = out;
    for (++open; *open && *open != ')'; ++open)
        *end++ = *open;
    *end = '\0';
    return out;
}

static void convert(void)
{
    const kind_t *k = &kinds[kind];
    double value;
    if (!parse(value_text, &value))
    {
        text_copy(result_text, value_text[0] ? "Type a number, such as 12.5" : "", sizeof(result_text));
        for (int i = 0; i < k->count; ++i)
            rows[i][0] = '\0';
    }
    else
    {
        double base = to_base(from_choice->value, value);
        char name[24];
        char *end = format(result_text, value);
        end = text_append(text_append(end, " "), short_name(k->units[from_choice->value].name, name));
        end = text_append(end, " = ");
        end = format(end, from_base(to_choice->value, base));
        text_append(text_append(end, " "), short_name(k->units[to_choice->value].name, name));
        for (int i = 0; i < k->count; ++i)
        {
            char *row = format(rows[i], from_base(i, base));
            text_append(text_append(row, "  "), k->units[i].name);
        }
    }
    for (int i = 0; i < k->count; ++i)
        row_texts[i] = rows[i];
    ui_set_items(table, row_texts, k->count);
    ui_refresh(result);
    ui_refresh(table);
}

static void set_kind(int chosen)
{
    kind = chosen;
    const kind_t *k = &kinds[kind];
    for (int i = 0; i < k->count; ++i)
        unit_names[i] = k->units[i].name;
    ui_set_items(from_choice, unit_names, k->count);
    ui_set_items(to_choice, unit_names, k->count);
    ui_set_value(from_choice, k->from);
    ui_set_value(to_choice, k->to);
    convert();
}

static void kind_changed(ui_widget_t *widget)
{
    set_kind(widget->value);
}

static void changed(ui_widget_t *widget)
{
    (void)widget;
    convert();
}

static void swap(ui_widget_t *widget)
{
    (void)widget;
    int from = from_choice->value;
    ui_set_value(from_choice, to_choice->value);
    ui_set_value(to_choice, from);
    convert();
}

static void row_chosen(ui_widget_t *widget)
{
    /* a row of the table becomes the unit to convert to */
    if (widget->value >= 0 && widget->value < kinds[kind].count)
    {
        ui_set_value(to_choice, widget->value);
        convert();
    }
}

static void paint_result(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_round_box(a.x, a.y, a.w, a.h, 8, 0xFFF8E1u, 0xF2CC60u);
    int width = gfx_text_width(result_text);
    if (width * 2 <= a.w - 24)
        gfx_text_scaled(a.x + 12, a.y + (a.h - 32) / 2, result_text, 2, 0x5C4813u);
    else
        gfx_text_fit(a.x + 12, a.y + (a.h - 16) / 2, result_text, a.w - 24, 0x5C4813u);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = "Units", .width = 520, .height = 430, .min_width = 480, .min_height = 360,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    for (int i = 0; i < KIND_COUNT; ++i)
        kind_names[i] = kinds[i].name;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_label(14, 18, 60, "Kind");
    kind_choice = ui_dropdown(80, 14, 180, kind_names, KIND_COUNT, 0, kind_changed);
    ui_label(14, 54, 60, "Value");
    value_field = ui_field(80, 50, -14, value_text, sizeof(value_text), changed);
    ui_label(14, 90, 60, "From");
    from_choice = ui_dropdown(80, 86, 170, unit_names, 1, 0, changed);
    ui_button(258, 86, 40, "<>", swap);
    ui_label(306, 90, 24, "to");
    to_choice = ui_dropdown(334, 86, -14, unit_names, 1, 0, changed);
    result = ui_canvas(14, 126, -14, 56, paint_result, 0);
    ui_label(14, 194, -14, "In every unit (a click converts to that unit):")->flags |= UI_MUTED;
    table = ui_list(14, 216, -14, -14, row_texts, 0, row_chosen);
    ui_layout();
    set_kind(0);
    ui_focus(value_field);
    ui_run(0);
    return 0;
}
