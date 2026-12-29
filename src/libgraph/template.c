// SPDX-License-Identifier: GPL-2.0-only

#include "ncollectd.h"
#include "libutils/common.h"
#include "libutils/strbuf.h"
#include "libmetric/metric_chars.h"
#include "libxson/tree.h"

#include <sys/stat.h>

#include "libgraph/parsetime.h"
#include "libgraph/template.h"
#include "libgraph/internal.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stddef.h>

#define GRAPH_TEMPLATE_MAX_SIZE (1024 * 1024)

#define GRAPH_KEY_SIZE 128

/* The longest dash of the grid, in pixels */
#define GRAPH_DASH_MAX 100

/* The range of the query of a parameter is the last hour */

/*
 * How the options are set
 */

typedef struct {
    const char *name;
    int value;
} graph_name_t;

/* The setters return 0, -1 if the value is not valid, or -2 if it is not valid
 * and the message is already in errbuf. */
typedef struct graph_setter {
    enum {
        SET_STRING,
        SET_BOOL,
        SET_NOT,    /* a field that is false with the option */
        SET_BIT,    /* bit of extra_flags */
        SET_NOBIT,
        SET_LONG,
        SET_INT,
        SET_REAL,
        SET_NAME,
        SET_CUSTOM
    } type;
    size_t offset;
    double min, max;
    int bit;
    const graph_name_t *names;
    int (*custom)(graph_def_t *def, const char *value, char *errbuf);
} graph_setter_t;

static const graph_name_t formatter_names[] = {
    {"numeric",   VALUE_FORMATTER_NUMERIC},
    {"timestamp", VALUE_FORMATTER_TIMESTAMP},
    {"duration",  VALUE_FORMATTER_DURATION},
    {NULL, 0}
};

static const graph_name_t position_names[] = {
    {"top",   GRAPH_NORTH}, {"bottom", GRAPH_SOUTH}, {"left", GRAPH_WEST}, {"right", GRAPH_EAST},
    {"north", GRAPH_NORTH}, {"south",  GRAPH_SOUTH}, {"west", GRAPH_WEST}, {"east",  GRAPH_EAST},
    {NULL, 0}
};

static const graph_name_t direction_names[] = {
    {"topdown", GRAPH_TOP_DOWN}, {"bottomup", GRAPH_BOTTOM_UP}, {"bottomup2", GRAPH_BOTTOM_UP2}, {NULL, 0}
};

static const graph_name_t color_scale_names[] = {
    {"linear", HEATMAP_COLOR_LINEAR}, {"sqrt", HEATMAP_COLOR_SQRT}, {"log", HEATMAP_COLOR_LOG},
    {NULL, 0}
};

static const graph_name_t scale_names[] = {
    {"linear", 0}, {"log", 1}, {NULL, 0}
};

static const graph_name_t graph_render_names[] = {
    {"normal", 0}, {"mono", 1}, {NULL, 0}
};

/* there is no hinting: light is as normal */
static const graph_name_t font_render_names[] = {
    {"normal", 0}, {"light", 0}, {"mono", 1}, {NULL, 0}
};

static const graph_name_t units_names[] = {
    {"si", GRAPH_FORCE_UNITS_SI}, {NULL, 0}
};

static const graph_name_t axis_names[] = {
    {"left", 0}, {"right", 1}, {NULL, 0}
};

static const graph_name_t unit_prefixes_names[] = {
    {"si", GRAPH_UNIT_PREFIXES_SI}, {"count", GRAPH_UNIT_PREFIXES_COUNT},
    {"none", GRAPH_UNIT_PREFIXES_NONE}, {NULL, 0}
};

static const graph_name_t stats_names[] = {
    {"avg", GRAPH_CF_AVERAGE}, {"min", GRAPH_CF_MINIMUM}, {"max", GRAPH_CF_MAXIMUM}, {"last", GRAPH_CF_LAST}, {NULL, 0}
};

static const graph_name_t consolidation_names[] = {
    {"avg", 0}, {"min", 0}, {"max", 0}, {"last", 0}, {NULL, 0}
};

static const graph_name_t color_parts[] = {
    {"canvas", GRC_CANVAS}, {"back",  GRC_BACK},  {"shadea", GRC_SHADEA}, {"shadeb", GRC_SHADEB},
    {"grid",   GRC_GRID},   {"mgrid", GRC_MGRID}, {"font",   GRC_FONT},   {"arrow",  GRC_ARROW},
    {"axis",   GRC_AXIS},   {"frame", GRC_FRAME}, {NULL, 0}
};

static const graph_name_t font_parts[] = {
    {"default", TEXT_PROP_DEFAULT}, {"title",  TEXT_PROP_TITLE},  {"axis", TEXT_PROP_AXIS},
    {"unit",    TEXT_PROP_UNIT},    {"legend", TEXT_PROP_LEGEND},
    {"watermark", TEXT_PROP_WATERMARK}, {NULL, 0}
};

/* The units, with their meaning. A text that is not one of them is not a unit: it is
 * unit-text, that is only written after the values, with the prefixes of unit-prefixes.
 * In the same key a unit with other letters, as Bytes, was a text, with the prefixes of
 * 1000. */
static const struct {
    const char *name;
    const char *symbol;
    long base;
    bool prefix;    /* with the prefixes k, M, G ... */
    bool whole;     /* but not the ones of less than one: there are no parts of it */
    bool parts;     /* but not the ones of more than one: there are no kiloseconds */
    double factor;  /* the values by it are of the unit of the symbol: the milliseconds
                       are written as seconds, 7200 of them are 7.2 s and not 7.2 kms, and
                       the ratios as percentages, 0.47 is 47% */
    const char *raw;    /* symbol of the values as they are, NULL: the same one */
} units[] = {
    {"none",         "",    1000, false, false, false, 1,     NULL},
    {"percent",      "%",   1000, false, false, false, 1,     NULL},
    {"%",            "%",   1000, false, false, false, 1,     NULL},
    {"ratio",        "%",   1000, false, false, false, 100,   ""},
    {"bytes",        "B",   1024, true,  true,  false, 1,     NULL},
    {"bytes/s",      "B/s", 1024, true,  true,  false, 1,     NULL},
    {"bits",         "b",   1000, true,  true,  false, 1,     NULL},
    {"bits/s",       "b/s", 1000, true,  true,  false, 1,     NULL},
    {"seconds",      "s",   1000, true,  false, true,  1,     NULL},
    {"milliseconds", "s",   1000, true,  false, true,  0.001, "ms"},
};

static int set_string(char **dst, const char *value)
{
    char *str = strdup(value);
    if (str == NULL)
        return -1;
    free(*dst);
    *dst = str;
    return 0;
}

/* set_string for a setter: without memory it is not an invalid value, it returns -2
 * with the message */
static int set_text(char **dst, const char *value, char *errbuf)
{
    if (set_string(dst, value) == 0)
        return 0;
    graph_error(errbuf, "out of memory");
    return -2;
}

/* The text from str to end is a number in decimal, as 12, -0.5 or 1e3: strtod also takes
 * spaces before it, hexadecimal and the names inf and nan, that are not numbers of a
 * template */
static bool plain_number(const char *str, const char *end)
{
    if ((end <= str) || (strchr("0123456789+-.", *str) == NULL))
        return false;
    for (const char *p = str; p < end; p++) {
        if (strchr("0123456789+-.eE", *p) == NULL)
            return false;
    }
    return true;
}

static int parse_real(const char *str, double *value)
{
    char *end = NULL;
    double number = strtod(str, &end);
    if ((end == str) || (*end != '\0') || !isfinite(number) || !plain_number(str, end))
        return -1;
    *value = number;
    return 0;
}

static int parse_long(const char *str, long min, long max, long *value)
{
    char *end = NULL;
    errno = 0;
    long number = strtol(str, &end, 10);
    if ((end == str) || (*end != '\0') || (errno != 0) || (number < min) || (number > max) ||
        (str[strspn(str, "0123456789+-")] != '\0') || !isdigit((unsigned char)end[-1]))
        return -1;
    *value = number;
    return 0;
}

static int parse_bool(const char *str, bool *value)
{
    if ((strcasecmp(str, "true") == 0) || (strcasecmp(str, "yes") == 0)) {
        *value = true;
        return 0;
    }
    if ((strcasecmp(str, "false") == 0) || (strcasecmp(str, "no") == 0)) {
        *value = false;
        return 0;
    }
    return -1;
}

/* Two numbers joined with ':' */
static int parse_two(const char *str, double *a, double *b)
{
    char *end = NULL;
    double na = strtod(str, &end);
    if ((end == str) || (*end != ':') || !isfinite(na) || !plain_number(str, end))
        return -1;
    if (parse_real(end + 1, b) != 0)
        return -1;
    *a = na;
    return 0;
}

static int parse_name(const char *str, const graph_name_t *names, int *value)
{
    for (; names->name != NULL; names++) {
        if (strcasecmp(str, names->name) == 0) {
            *value = names->value;
            return 0;
        }
    }
    return -1;
}

/* The format is used by printf with a double and a string: only one
 * conversion of a double followed, if any, by one %s or %S is accepted. */
static bool format_is_valid(const char *format, size_t max)
{
    if (strlen(format) >= max)
        return false;

    int numbers = 0;
    int strings = 0;
    for (const char *p = format; *p != '\0'; p++) {
        if (*p != '%')
            continue;
        p++;
        if (*p == '%')
            continue;
        if ((*p == 's') || (*p == 'S')) {
            if ((numbers != 1) || (strings++ > 0))
                return false;
            continue;
        }
        while ((*p != '\0') && (strchr("-+ 0#", *p) != NULL))
            p++;
        for (int n = 0; isdigit((unsigned char)*p); p++) {
            if (++n > 2)
                return false;
        }
        if (*p == '.') {
            p++;
            for (int n = 0; isdigit((unsigned char)*p); p++) {
                if (++n > 2)
                    return false;
            }
        }
        if (*p == 'l')
            p++;
        if ((*p == '\0') || (strchr("efgEG", *p) == NULL) || (numbers++ > 0))
            return false;
    }

    return numbers == 1;
}

/* The format of the values of the legend is a part of its text, where a backslash and
 * the character after it at its end are a control code: it has none */
static bool stats_format_is_valid(const char *format)
{
    return format_is_valid(format, 64) && (strchr(format, '\\') == NULL);
}

/* A color, or the number of a color of the palette. The numbers have one or two digits
 * and the colors in hexadecimal their #: the digits alone were one or the other by how
 * many they were, 111 a color of the palette and 111111 a gray. */
static int check_color(const char *value, char *errbuf)
{
    if (value[0] == '\0') {
        graph_error(errbuf, "the color is empty: in YAML a color that starts with # needs quotes");
        return -2;
    }
    /* the number of a color of the palette, as get_color of build.c reads it */
    if (graph_palette_number(value) >= 1)
        return 0;
    xvg_color_t color;
    if (graph_color_parse(value, &color) == 0)
        return 0;
    if (value[strspn(value, "0123456789")] == '\0') {
        graph_error(errbuf, "invalid color '%.100s': the colors of the palette are from 1 to %d, "
                            "and a color in hexadecimal starts with #, that in YAML needs quotes",
                            value, GRAPH_PALETTE_NUMBER_MAX);
        return -2;
    }
    if (graph_color_without_hash(value)) {
        graph_error(errbuf, "invalid color '%.100s': a color in hexadecimal starts with #, that "
                            "in YAML needs quotes", value);
        return -2;
    }
    return -1;
}

static int parse_stats(const char *value, unsigned int *stats)
{
    unsigned int bits = 0;

    if (strcasecmp(value, "none") == 0) {
        *stats = 0;
        return 0;
    }

    for (const char *p = value; ; ) {
        p += strspn(p, " ,");
        size_t len = strcspn(p, " ,");
        if (len == 0)
            break;
        char stat[8];
        int n = 0;
        if (len >= sizeof(stat))
            return -1;
        sstrnncpy(stat, sizeof(stat), p, len);
        if (parse_name(stat, stats_names, &n) != 0)
            return -1;
        bits |= 1u << n;
        p += len;
    }

    if (bits == 0)
        return -1;
    *stats = bits;
    return 0;
}

static int set_font_part(graph_def_t *def, const char *part_name, const char *value,
                         char *errbuf)
{
    int part = 0;
    if (parse_name(part_name, font_parts, &part) != 0) {
        int pos = graph_error(errbuf, "unknown part '%.100s', the parts with font are:", part_name);
        for (const graph_name_t *name = font_parts;
             (name->name != NULL) && (pos >= 0) && (pos < GRAPH_ERROR_SIZE); name++)
            pos += snprintf(errbuf + pos, GRAPH_ERROR_SIZE - pos, " %s", name->name);
        return -2;
    }

    /* SIZE[:NAME] */
    char *end = NULL;
    double size = strtod(value, &end);
    if ((end == value) || ((*end != '\0') && (*end != ':')) || ((*end == ':') && (end[1] == '\0')) ||
        !(size >= 0) || (size > 200) || !plain_number(value, end)) {
        graph_error(errbuf, "invalid font '%.100s' of '%.100s': it is SIZE or SIZE:NAME, with a size "
                            "up to 200 (0: the one that it has)", value, part_name);
        return -2;
    }

    /* the default font is the one of all the parts */
    size_t first = part == TEXT_PROP_DEFAULT ? 0 : (size_t)part;
    size_t last = part == TEXT_PROP_DEFAULT ? TEXT_PROP_MAX - 1 : (size_t)part;
    for (size_t i = first; i <= last; i++) {
        if (size > 0)
            def->im.text_prop[i].size = (float)size;
        if (*end == ':') {
            /* the name, the default ones when it is not there, and the end of the list.
             * The names of the default ones are literals: they are not freed */
            char **fallback = DEFAULT_FONT;
            size_t num = 0;
            while (fallback[num] != NULL)
                num++;
            if ((def->fonts[i] == NULL) &&
                ((def->fonts[i] = calloc(num + 2, sizeof(*def->fonts[i]))) == NULL)) {
                graph_error(errbuf, "out of memory");
                return -2;
            }
            if (set_text(&def->fonts[i][0], end + 1, errbuf) != 0)
                return -2;
            for (size_t j = 0; j < num; j++)
                def->fonts[i][j + 1] = fallback[j];
            def->im.text_prop[i].font = def->fonts[i];
        }
    }

    return 0;
}

/* PART:SIZE[:NAME] */
static int set_font(graph_def_t *def, const char *value, char *errbuf)
{
    const char *sep = strchr(value, ':');
    char part[16];
    if ((sep == NULL) || ((size_t)(sep - value) >= sizeof(part)))
        return -1;
    sstrnncpy(part, sizeof(part), value, (size_t)(sep - value));
    return set_font_part(def, part, sep + 1, errbuf);
}

static int set_color_part(graph_def_t *def, const char *part_name, const char *value,
                          char *errbuf)
{
    int part = 0;
    if (parse_name(part_name, color_parts, &part) != 0) {
        int pos = graph_error(errbuf, "unknown part '%.100s', the parts with color are:", part_name);
        for (const graph_name_t *name = color_parts;
             (name->name != NULL) && (pos >= 0) && (pos < GRAPH_ERROR_SIZE); name++)
            pos += snprintf(errbuf + pos, GRAPH_ERROR_SIZE - pos, " %s", name->name);
        return -2;
    }

    if (graph_color_parse(value, &def->im.graph_col[part]) != 0) {
        graph_error(errbuf, "invalid color '%.100s' of '%.100s'%s", value, part_name,
                            value[0] == '\0' ? ": in YAML a color that starts with # needs quotes" :
                            graph_color_without_hash(value) ?
                            ": a color in hexadecimal starts with #, that in YAML needs quotes" : "");
        return -2;
    }

    return 0;
}

/* PART#rrggbb as in rrdtool, or PART#name */
static int set_color(graph_def_t *def, const char *value, char *errbuf)
{
    const char *sep = strchr(value, '#');
    char part[16];
    if ((sep == NULL) || ((size_t)(sep - value) >= sizeof(part)))
        return -1;
    sstrnncpy(part, sizeof(part), value, (size_t)(sep - value));

    xvg_color_t color;
    if (graph_color_parse(sep, &color) != 0)
        sep++;
    return set_color_part(def, part, sep, errbuf);
}

/* The biggest steps of the grid of time, in milliseconds, and the biggest precision of
 * its labels, in seconds: a hundred years */
#define GRAPH_X_GRID_STEP_MAX       (100LL * 366 * 86400 * 1000)
#define GRAPH_X_GRID_PRECISION_MAX  (100LL * 366 * 86400) /* more than a long of 32 bits */

/* GRID:N:MAJOR:N:LABEL:N:PRECISION:FORMAT */
/* A field of letters that ends with a : */
static int x_grid_name(const char **str, char *name, size_t size)
{
    size_t len = 0;
    while (isalpha((unsigned char)(*str)[len]))
        len++;
    if ((len == 0) || (len >= size) || ((*str)[len] != ':'))
        return -1;
    sstrnncpy(name, size, *str, len);
    *str += len + 1;
    return 0;
}

/* A field of digits that ends with a :, that fits in a long */
static int x_grid_number(const char **str, long *number)
{
    if (!isdigit((unsigned char)**str))
        return -1;
    char *end = NULL;
    errno = 0;
    *number = strtol(*str, &end, 10);
    if ((errno != 0) || (*end != ':'))
        return -1;
    *str = end + 1;
    return 0;
}

/* The units of the times of the grid of time: their name in a program and in a template,
 * the milliseconds of the longest one of every unit, for the limit of a step, and the
 * seconds of the time of a label, where the months and the years are the usual ones */
static const struct {
    const char *name;
    const char *suffix;
    long long milliseconds;
    long long seconds;
} x_grid_units[] = {
    [TMT_MILLISECOND] = {"millisecond", "ms", 1, 0},
    [TMT_SECOND] = {"second", "s", 1000, 1},
    [TMT_MINUTE] = {"minute", "m", 60000, 60},
    [TMT_HOUR] = {"hour", "h", 3600000, 3600},
    [TMT_DAY] = {"day", "d", 86400000LL, 86400},
    [TMT_WEEK] = {"week", "w", 7 * 86400000LL, 7 * 86400},
    [TMT_MONTH] = {"month", "mon", 31 * 86400000LL, 30 * 86400},
    [TMT_YEAR] = {"year", "y", 366 * 86400000LL, 365 * 86400},
};

/* The grid of time of a program, in one value: none, or
 * UNIT:NUM:UNIT:NUM:UNIT:NUM:SPAN:FORMAT, the lines, the major lines and the labels,
 * with units as MINUTE. A template has it in a map: set_x_grid_part. */
static int set_x_grid(graph_def_t *def, const char *value, char *errbuf)
{
    /* it is all the grid: not the parts of the one of the template */
    if (strcasecmp(value, "none") == 0) {
        def->im.draw_x_grid = 0;
        def->x_grid_parts = 0;
        return 0;
    }

    /* UNIT:NUM:UNIT:NUM:UNIT:NUM:PRECISION:FORMAT, the format can have : */
    char name[3][16];
    long num[3];
    long precision = 0;
    const char *str = value;
    for (size_t i = 0; i < 3; i++) {
        if ((x_grid_name(&str, name[i], sizeof(name[i])) != 0) ||
            (x_grid_number(&str, &num[i]) != 0))
            return -1;
    }
    if (x_grid_number(&str, &precision) != 0)
        return -1;
    size_t pos = (size_t)(str - value);

    int unit[3];
    for (size_t i = 0; i < 3; i++) {
        unit[i] = -1;
        for (size_t n = 0; n < STATIC_ARRAY_SIZE(x_grid_units); n++) {
            if (strcasecmp(name[i], x_grid_units[n].name) == 0)
                unit[i] = (int)n;
        }
        if ((unit[i] < 0) || (num[i] <= 0) ||
            (num[i] > GRAPH_X_GRID_STEP_MAX / x_grid_units[unit[i]].milliseconds))
            return -1;
    }
    if ((value[pos] == '\0') || (precision < 0) ||
        ((long long)precision > GRAPH_X_GRID_PRECISION_MAX))
        return -1;

    if (set_text(&def->x_grid_format, value + pos, errbuf) != 0)
        return -2;

    def->im.draw_x_grid = 1;
    def->x_grid_parts = 0;
    def->im.xlab_user = (xlab_t){
        .minsec = 1, /* not -1: the grid is not automatic */
        .gridtm = unit[0], .gridst = num[0],
        .mgridtm = unit[1], .mgridst = num[1],
        .labtm = unit[2], .labst = num[2],
        .precis = precision,
        .stst = def->x_grid_format
    };
    return 0;
}

/* The grid of time of a template is a map: the parts that are set, that are a grid when
 * the definition is checked. It was one value with eight fields, the last one with
 * colons, and any error in it was an invalid value. */
enum {
    X_GRID_LINES  = 1u << 0,
    X_GRID_MAJOR  = 1u << 1,
    X_GRID_LABELS = 1u << 2,
    X_GRID_FORMAT = 1u << 3,
    X_GRID_SPAN   = 1u << 4,
};

/* A time of the grid: a number and a unit, as the ones of the times, 10m or 1mon, or a
 * number of seconds. It is not a duration of any units: the lines are at the times of
 * the clock that are multiples of it, and the months and the years are not the same. */
static int x_grid_time(const char *value, int *unit, long *num, char *errbuf)
{
    size_t digits = strspn(value, "0123456789");
    const char *suffix = value + digits;

    *unit = suffix[0] == '\0' ? TMT_SECOND : -1;
    for (size_t n = 0; (*unit < 0) && (n < STATIC_ARRAY_SIZE(x_grid_units)); n++) {
        if (strcmp(suffix, x_grid_units[n].suffix) == 0)
            *unit = (int)n;
    }
    if ((digits == 0) || (*unit < 0)) {
        graph_error(errbuf, "invalid time '%.100s': it is a number and a unit, ms s m h d w "
                            "mon or y, as 10m, or a number of seconds", value);
        return -2;
    }

    errno = 0;
    long long number = strtoll(value, NULL, 10);
    if (number <= 0) {
        graph_error(errbuf, "invalid time '%.100s': it is more than zero", value);
        return -2;
    }
    if ((errno != 0) || (number > GRAPH_X_GRID_STEP_MAX / x_grid_units[*unit].milliseconds)) {
        graph_error(errbuf, "invalid time '%.100s': it is more than a hundred years", value);
        return -2;
    }
    *num = (long)number;
    return 0;
}

static int set_x_grid_part(graph_def_t *def, unsigned int part, const char *value, char *errbuf)
{
    int unit = 0;
    long num = 0;
    if (x_grid_time(value, &unit, &num, errbuf) != 0)
        return -2;

    xlab_t *grid = &def->im.xlab_user;
    if (part == X_GRID_LINES) {
        grid->gridtm = unit;
        grid->gridst = num;
    } else if (part == X_GRID_MAJOR) {
        grid->mgridtm = unit;
        grid->mgridst = num;
    } else {
        grid->labtm = unit;
        grid->labst = num;
    }
    def->x_grid_parts |= part;
    return 0;
}

static int set_x_grid_lines(graph_def_t *def, const char *value, char *errbuf)
{
    return set_x_grid_part(def, X_GRID_LINES, value, errbuf);
}

static int set_x_grid_major(graph_def_t *def, const char *value, char *errbuf)
{
    return set_x_grid_part(def, X_GRID_MAJOR, value, errbuf);
}

static int set_x_grid_labels(graph_def_t *def, const char *value, char *errbuf)
{
    return set_x_grid_part(def, X_GRID_LABELS, value, errbuf);
}

static int set_x_grid_format(graph_def_t *def, const char *value, char *errbuf)
{
    if (value[0] == '\0') {
        graph_error(errbuf, "the format of the labels is empty");
        return -2;
    }
    if (set_text(&def->x_grid_format, value, errbuf) != 0)
        return -2;
    def->x_grid_parts |= X_GRID_FORMAT;
    return 0;
}

/* The time that a label is of: it is in the middle of it, as the name of a day in its
 * day. 0 is none, the label is at its line, as an hour. */
static int set_x_grid_span(graph_def_t *def, const char *value, char *errbuf)
{
    long long seconds = 0;
    if (strcmp(value, "0") != 0) {
        int unit = 0;
        long num = 0;
        if (x_grid_time(value, &unit, &num, errbuf) != 0)
            return -2;
        if (unit == TMT_MILLISECOND) {
            graph_error(errbuf, "invalid time '%.100s': the one of a label is of seconds at "
                                "least", value);
            return -2;
        }
        seconds = (long long)num * x_grid_units[unit].seconds;
        if (seconds > GRAPH_X_GRID_PRECISION_MAX) {
            graph_error(errbuf, "invalid time '%.100s': it is more than a hundred years", value);
            return -2;
        }
    }
    def->im.xlab_user.precis = (long)seconds;
    def->x_grid_parts |= X_GRID_SPAN;
    return 0;
}

/* In a template the grid of time is none, or a map with its parts */
static int set_x_grid_none(graph_def_t *def, const char *value, char *errbuf)
{
    if (strcasecmp(value, "none") != 0) {
        graph_error(errbuf, "invalid grid '%.100s': it is none, or a map with 'lines', "
                            "'labels' and 'format'", value);
        return -2;
    }
    def->im.draw_x_grid = 0;
    def->x_grid_parts = 0;
    return 0;
}

/* The milliseconds of a time of the grid, the longest ones that it can be */
static long long x_grid_ms(int unit, long num)
{
    return (long long)num * x_grid_units[unit].milliseconds;
}

/* The grid of time of the template, when all its parts are read: the ones that it needs,
 * and the default ones of the others */
static int check_x_grid(graph_def_t *def, char *errbuf)
{
    static const struct {
        unsigned int part;
        const char *key;
    } needed[] = {
        {X_GRID_LINES, "lines"}, {X_GRID_LABELS, "labels"}, {X_GRID_FORMAT, "format"},
    };
    xlab_t *grid = &def->im.xlab_user;

    if (def->x_grid_parts == 0)
        return 0;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(needed); i++) {
        if ((def->x_grid_parts & needed[i].part) == 0) {
            graph_error(errbuf, "the grid of the bottom axis has no '%s': it is a map with "
                                "'lines', 'labels' and 'format'", needed[i].key);
            return -1;
        }
    }

    long long lines = x_grid_ms(grid->gridtm, grid->gridst);
    /* the major lines are the ones of the labels, if they are not more than the lines */
    if ((def->x_grid_parts & X_GRID_MAJOR) == 0) {
        bool labels = x_grid_ms(grid->labtm, grid->labst) >= lines;
        grid->mgridtm = labels ? grid->labtm : grid->gridtm;
        grid->mgridst = labels ? grid->labst : grid->gridst;
    }
    /* a major line is one of the lines: with more of them all the lines were major */
    if (x_grid_ms(grid->mgridtm, grid->mgridst) < lines) {
        graph_error(errbuf, "the major lines of the grid of the bottom axis, every %ld%s, are "
                            "more than its lines, every %ld%s", grid->mgridst,
                            x_grid_units[grid->mgridtm].suffix, grid->gridst,
                            x_grid_units[grid->gridtm].suffix);
        return -1;
    }
    if ((def->x_grid_parts & X_GRID_SPAN) == 0)
        grid->precis = 0;
    grid->minsec = 1;   /* not -1: the grid is not automatic */
    grid->stst = def->x_grid_format;
    def->im.draw_x_grid = 1;
    return 0;
}

static int set_y_grid(graph_def_t *def, const char *value, char *errbuf)
{
    if (strcasecmp(value, "none") == 0) {
        def->im.draw_y_grid = 0;
        return 0;
    }

    double step = 0;
    double labels = 0;
    /* the lines between two labels are a whole number: 2.5 was 2 */
    if ((parse_two(value, &step, &labels) != 0) || (step <= 0) || (labels < 1) ||
        (labels > 1000) || (labels != floor(labels))) {
        graph_error(errbuf, "invalid grid '%.100s': it is none, or STEP:LABELS, the values "
                            "between two lines, more than zero, and the lines between two "
                            "labels, a whole number from 1 to 1000", value);
        return -2;
    }

    def->im.draw_y_grid = 1;
    def->im.ygridstep = step;
    def->im.ylabfact = (int)labels;
    return 0;
}

/* The dashes of the grid, of a pixel at least: smaller ones are drawn as millions of them */
static int set_grid_dash(graph_def_t *def, const char *value, char *errbuf)
{
    double on = 0;
    double off = 0;
    if ((parse_two(value, &on, &off) != 0) || (on < 0) || (off < 0) || (on > GRAPH_DASH_MAX) ||
        (off > GRAPH_DASH_MAX) || ((on + off > 0) && (on + off < 1))) {
        graph_error(errbuf, "invalid dashes '%.100s': they are ON:OFF, the pixels of a dash "
                            "and of the place after it, from 0 to %d, and 1 at least in both "
                            "or 0:0 for a line", value, GRAPH_DASH_MAX);
        return -2;
    }
    def->im.grid_dash[0] = (float)on;
    def->im.grid_dash[1] = (float)off;
    return 0;
}

static int set_palette(graph_def_t *def, const char *value, char *errbuf)
{
    return graph_palette_parse(&def->palette, value, errbuf) == 0 ? 0 : -2;
}

static int set_heatmap_palette(graph_def_t *def, const char *value, char *errbuf)
{
    return graph_palette_parse(&def->heatmap.palette, value, errbuf) == 0 ? 0 : -2;
}

static int set_base(graph_def_t *def, const char *value, __attribute__((unused)) char *errbuf)
{
    long base = 0;
    if ((parse_long(value, 1000, 1024, &base) != 0) || ((base != 1000) && (base != 1024)))
        return -1;
    def->base = base;
    return 0;
}

/* The unit of an axis in the definition: the one of the left axis, or of the right one */
typedef struct {
    char **unit;
    bool *text;
    int *prefixes;
} unit_fields_t;

static unit_fields_t left_unit(graph_def_t *def)
{
    return (unit_fields_t){&def->unit, &def->unit_text, &def->unit_prefixes};
}

static unit_fields_t right_unit(graph_def_t *def)
{
    return (unit_fields_t){&def->right_unit, &def->right_unit_text, &def->right_unit_prefixes};
}

/* One of the units, as the other names of the templates with any letters: it is kept
 * with the name of the list */
static int unit_set(unit_fields_t axis, const char *value, char *errbuf)
{
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(units); i++) {
        if (strcasecmp(value, units[i].name) != 0)
            continue;
        if (set_text(axis.unit, units[i].name, errbuf) != 0)
            return -2;
        *axis.text = false;
        /* the unit has its prefixes: the ones of the text that it was are not for it */
        *axis.prefixes = GRAPH_UNIT_PREFIXES_UNSET;
        return 0;
    }

    int pos = graph_error(errbuf, "unknown unit '%.100s', the units are:", value);
    for (size_t i = 0; (i < STATIC_ARRAY_SIZE(units)) && (pos >= 0) && (pos < GRAPH_ERROR_SIZE); i++) {
        if (strcmp(units[i].name, "%") != 0)
            pos += snprintf(errbuf + pos, GRAPH_ERROR_SIZE - pos, " %s", units[i].name);
    }
    if ((pos >= 0) && (pos < GRAPH_ERROR_SIZE))
        snprintf(errbuf + pos, GRAPH_ERROR_SIZE - pos, ". A text that is not one of them is "
                                                       "'unit-text'");
    return -2;
}

/* A text after the values, that is not one of the units: its prefixes are the ones of
 * unit-prefixes */
static int unit_set_text(unit_fields_t axis, const char *value, char *errbuf)
{
    /* the unit ends in a format of printf and in the legend, where these
     * characters have a meaning */
    if ((strlen(value) >= GRAPH_UNIT_SIZE) || (strpbrk(value, "%\\") != NULL))
        return -1;
    if (set_text(axis.unit, value, errbuf) != 0)
        return -2;
    *axis.text = true;
    return 0;
}

/* The prefixes of the text after the values, or of the values without unit. A unit of
 * the list has its own ones: the bytes are not written without them. */
static int unit_set_prefixes(unit_fields_t axis, const char *value, char *errbuf)
{
    int prefixes = 0;
    if (parse_name(value, unit_prefixes_names, &prefixes) != 0) {
        graph_error(errbuf, "unknown prefixes '%.100s', they are: count si none", value);
        return -2;
    }
    if ((*axis.unit != NULL) && !*axis.text) {
        graph_error(errbuf, "the unit '%s' has its prefixes: 'unit-prefixes' is for "
                            "'unit-text', or for the values without unit", *axis.unit);
        return -2;
    }
    *axis.prefixes = prefixes;
    return 0;
}

static int set_unit(graph_def_t *def, const char *value, char *errbuf)
{
    return unit_set(left_unit(def), value, errbuf);
}

static int set_unit_text(graph_def_t *def, const char *value, char *errbuf)
{
    return unit_set_text(left_unit(def), value, errbuf);
}

static int set_unit_prefixes(graph_def_t *def, const char *value, char *errbuf)
{
    return unit_set_prefixes(left_unit(def), value, errbuf);
}

/* The unit of the right axis: the one of the elements that are in it, and of its labels */
static int set_right_unit(graph_def_t *def, const char *value, char *errbuf)
{
    return unit_set(right_unit(def), value, errbuf);
}

static int set_right_unit_text(graph_def_t *def, const char *value, char *errbuf)
{
    return unit_set_text(right_unit(def), value, errbuf);
}

static int set_right_unit_prefixes(graph_def_t *def, const char *value, char *errbuf)
{
    return unit_set_prefixes(right_unit(def), value, errbuf);
}

static int set_units_length(graph_def_t *def, const char *value,
                            __attribute__((unused)) char *errbuf)
{
    long number = 0;
    if (parse_long(value, 0, GRAPH_LABELS_WIDTH_MAX, &number) != 0)
        return -1;
    def->im.unitslength = (int)number;
    def->im.forceleftspace = 1;
    def->im.unit_length = 0;    /* the width set has no place added for the unit */
    return 0;
}

static int set_units_exponent(graph_def_t *def, const char *value,
                              __attribute__((unused)) char *errbuf)
{
    long number = 0;
    if (parse_long(value, -24, 24, &number) != 0)
        return -1;
    def->im.unitsexponent = (int)number;
    return 0;
}

static int set_right_axis(graph_def_t *def, const char *value,
                          __attribute__((unused)) char *errbuf)
{
    if (parse_two(value, &def->im.second_axis_scale, &def->im.second_axis_shift) != 0)
        return -1;
    def->im.second_axis_auto = 0;
    return 0;
}

/* A factor that is set is not the one that the values of the elements of the right axis
 * had before */
static int set_right_factor(graph_def_t *def, const char *value,
                            __attribute__((unused)) char *errbuf)
{
    double factor = 0;
    if (parse_real(value, &factor) != 0)
        return -1;
    def->im.second_axis_scale = factor;
    def->im.second_axis_auto = 0;
    return 0;
}

static int set_consolidation(char **dst, const char *value, char *errbuf)
{
    int unused = 0;
    if (parse_name(value, consolidation_names, &unused) != 0)
        return -1;
    return set_text(dst, value, errbuf);
}

static int set_graph_consolidation(graph_def_t *def, const char *value, char *errbuf)
{
    int status = set_consolidation(&def->consolidation, value, errbuf);
    if (status == 0)
        def->consolidation_set = true;
    return status;
}

static int set_graph_stats(graph_def_t *def, const char *value,
                           __attribute__((unused)) char *errbuf)
{
    return parse_stats(value, &def->stats);
}

static int set_graph_stats_format(graph_def_t *def, const char *value, char *errbuf)
{
    return stats_format_is_valid(value) ? set_text(&def->stats_format, value, errbuf) : -1;
}

#define AT(field)            .offset = offsetof(graph_def_t, field)
#define STRING(field)        &(const graph_setter_t){.type = SET_STRING, AT(field)}
#define BOOL(field)          &(const graph_setter_t){.type = SET_BOOL, AT(field)}
#define NOT(field)           &(const graph_setter_t){.type = SET_NOT, AT(field)}
#define BIT(value)           &(const graph_setter_t){.type = SET_BIT, .bit = (value)}
#define NOBIT(value)         &(const graph_setter_t){.type = SET_NOBIT, .bit = (value)}
#define LONG(field, lo, hi)  &(const graph_setter_t){.type = SET_LONG, AT(field), .min = (lo), .max = (hi)}
#define INT(field, lo, hi)   &(const graph_setter_t){.type = SET_INT, AT(field), .min = (lo), .max = (hi)}
#define REAL(field, lo, hi)  &(const graph_setter_t){.type = SET_REAL, AT(field), .min = (lo), .max = (hi)}
#define NAME(field, list)    &(const graph_setter_t){.type = SET_NAME, AT(field), .names = (list)}
#define CUSTOM(function)     &(const graph_setter_t){.type = SET_CUSTOM, .custom = (function)}

#define TS "timeseries."
#define HM "heatmap."
#define ST "state-timeline."

#define FLAG  GRAPH_ARG_FLAG
#define VALUE GRAPH_ARG_VALUE

/* The grid of time of a type of graph: none, or a map with these keys */
#define X_GRID_KEYS(type) \
    {NULL, type "axis.bottom.grid", 0, VALUE, "none, or a map with the grid of time", \
           CUSTOM(set_x_grid_none)}, \
    {NULL, type "axis.bottom.grid.lines", 0, VALUE, \
           "Time between the lines of the grid, as 10m", CUSTOM(set_x_grid_lines)}, \
    {NULL, type "axis.bottom.grid.major", 0, VALUE, \
           "Time between its major lines (the one of the labels)", CUSTOM(set_x_grid_major)}, \
    {NULL, type "axis.bottom.grid.labels", 0, VALUE, \
           "Time between its labels, as 1h", CUSTOM(set_x_grid_labels)}, \
    {NULL, type "axis.bottom.grid.format", 0, VALUE, \
           "Format of the labels, as in strftime", CUSTOM(set_x_grid_format)}, \
    {NULL, type "axis.bottom.grid.span", 0, VALUE, \
           "Time that a label is of, to be in its middle (0: at its line)", \
           CUSTOM(set_x_grid_span)},

const graph_option_t graph_options[] = {
    {"start",                "start", 's', VALUE, "Start of the graph (end-1h)", STRING(start)},
    {"end",                  "end", 'e', VALUE, "End of the graph (now)", STRING(end)},
    {"step",                 "step", 'S', VALUE, "Step of the queries, seconds or a duration",
                             STRING(step)},
    {"utc",                  "utc", 0, FLAG, "Times in UTC, not in the local time zone",
                             BIT(GRAPH_FORCE_UTC_TIME)},
    {"title",                "title", 't', VALUE, "Title of the graph", STRING(im.title)},
    {NULL,                   "description", 0, VALUE, "Text about the template",
                             STRING(description)},
    {"width",                "width", 'w', VALUE, "Width of the graph area in pixels",
                             LONG(im.xsize, 10, 10000)},
    {"height",               "height", 'h', VALUE, "Height of the graph area in pixels",
                             LONG(im.ysize, 10, 10000)},
    {"full-size-mode",       "full-size-mode", 'D', FLAG,
                             "Width and height are the ones of the image", BIT(GRAPH_FULL_SIZE_MODE)},
    {"only-graph",           "only-graph", 'j', FLAG, "Only the graph area, without labels",
                             BIT(GRAPH_ONLY_GRAPH)},
    {"zoom",                 NULL, 0, VALUE, "Scale of the image", REAL(im.zoom, 0.1, 10)},
    {"watermark",            "watermark", 'W', VALUE, "Text at the bottom of the image",
                             STRING(im.watermark)},

    {"vertical-label",       TS "axis.left.label", 'v', VALUE, "Label of the left axis",
                             STRING(im.ylegend)},
    {"unit",                 TS "axis.left.unit", 0, VALUE,
                             "Unit of the values: none, percent, ratio, bytes, bytes/s, bits, "
                             "bits/s, seconds or milliseconds", CUSTOM(set_unit)},
    {"unit-text",            TS "axis.left.unit-text", 0, VALUE,
                             "Text after the values, that is not one of the units",
                             CUSTOM(set_unit_text)},
    {"unit-prefixes",        TS "axis.left.unit-prefixes", 0, VALUE,
                             "Prefixes of that text: si (1.5 kW), count (1.5 k errors) or none",
                             CUSTOM(set_unit_prefixes)},
    {"upper-limit",          TS "axis.left.max", 'u', VALUE, "Upper limit of the left axis",
                             REAL(im.maxval_set, -INFINITY, INFINITY)},
    {"lower-limit",          TS "axis.left.min", 'l', VALUE, "Lower limit of the left axis",
                             REAL(im.minval_set, -INFINITY, INFINITY)},
    {"rigid",                TS "axis.left.rigid", 'r', FLAG,
                             "Do not expand the limits to the data", BOOL(im.rigid)},
    {"allow-shrink",         TS "axis.left.allow-shrink", 0, FLAG,
                             "With rigid, shrink the limits to the data", BOOL(im.allow_shrink)},
    {"alt-autoscale",        TS "axis.left.alt-autoscale", 'A', FLAG,
                             "Alternative scale of the axis", BIT(GRAPH_ALTAUTOSCALE)},
    {"alt-autoscale-min",    TS "axis.left.alt-autoscale-min", 'J', FLAG,
                             "Alternative scale only for the minimum", BIT(GRAPH_ALTAUTOSCALE_MIN)},
    {"alt-autoscale-max",    TS "axis.left.alt-autoscale-max", 'M', FLAG,
                             "Alternative scale only for the maximum", BIT(GRAPH_ALTAUTOSCALE_MAX)},
    {"logarithmic",          NULL, 'o', FLAG, "Logarithmic left axis", BOOL(im.logarithmic)},
    {NULL,                   TS "axis.left.scale", 0, VALUE, "linear or log",
                             NAME(im.logarithmic, scale_names)},
    {"base",                 TS "axis.left.base", 'b', VALUE,
                             "Base of the unit prefixes: 1000 or 1024", CUSTOM(set_base)},
    {"units",                NULL, 0, VALUE, "si: SI units in a logarithmic axis",
                             &(const graph_setter_t){.type = SET_NAME, .bit = GRAPH_FORCE_UNITS_SI,
                                                     .names = units_names}},
    {NULL,                   TS "axis.left.si-units", 0, FLAG, "SI units in a logarithmic axis",
                             BIT(GRAPH_FORCE_UNITS_SI)},
    {"units-exponent",       TS "axis.left.exponent", 'X', VALUE,
                             "Exponent of the units of the left axis",
                             CUSTOM(set_units_exponent)},
    {"units-length",         TS "axis.left.width", 'L', VALUE, "Width of the labels of the axis",
                             CUSTOM(set_units_length)},
    {"y-grid",               TS "axis.left.grid", 'y', VALUE, "none, or STEP:LABELS",
                             CUSTOM(set_y_grid)},
    {"alt-y-grid",           TS "axis.left.alt-grid", 'Y', FLAG,
                             "Alternative grid of the left axis", BIT(GRAPH_ALTYGRID)},
    {"left-axis-formatter",  TS "axis.left.formatter", 0, VALUE,
                             "numeric, timestamp or duration",
                             NAME(im.primary_axis_formatter, formatter_names)},
    {"left-axis-format",     TS "axis.left.format", 0, VALUE,
                             "Format of the labels of the left axis",
                             STRING(im.primary_axis_format)},
    {"right-axis",           NULL, 0, VALUE, "Axis on the right: FACTOR:SHIFT",
                             CUSTOM(set_right_axis)},
    {NULL,                   TS "axis.right.factor", 0, VALUE,
                             "The right axis is the left one by this factor",
                             CUSTOM(set_right_factor)},
    {NULL,                   TS "axis.right.shift", 0, VALUE, "and plus this value",
                             REAL(im.second_axis_shift, -INFINITY, INFINITY)},
    {"right-axis-label",     TS "axis.right.label", 0, VALUE, "Label of the right axis",
                             STRING(im.second_axis_legend)},
    {"right-axis-formatter", TS "axis.right.formatter", 0, VALUE,
                             "numeric, timestamp or duration",
                             NAME(im.second_axis_formatter, formatter_names)},
    {"right-axis-format",    TS "axis.right.format", 0, VALUE,
                             "Format of the labels of the right axis",
                             STRING(im.second_axis_format)},
    {"right-axis-unit",      TS "axis.right.unit", 0, VALUE,
                             "Unit of the right axis and of its elements, as the one of the "
                             "left axis", CUSTOM(set_right_unit)},
    {"right-axis-unit-text", TS "axis.right.unit-text", 0, VALUE,
                             "Text after its values, that is not one of the units",
                             CUSTOM(set_right_unit_text)},
    {"right-axis-unit-prefixes", TS "axis.right.unit-prefixes", 0, VALUE,
                             "Prefixes of that text: si, count or none",
                             CUSTOM(set_right_unit_prefixes)},
    {"x-grid",               NULL, 'x', VALUE,
                             "Grid of time: none, or LINES:N:MAJOR:N:LABELS:N:SPAN:FORMAT, with "
                             "units as MINUTE and the span in seconds", CUSTOM(set_x_grid)},
    X_GRID_KEYS(TS)

    {"week-fmt",             TS "axis.bottom.week-format", 0, VALUE,
                             "Format of the labels of weeks, as in strftime (Week %V)",
                             STRING(im.week_format)},

    {"no-legend",            NULL, 'g', FLAG, "Without legend", BIT(GRAPH_NOLEGEND)},
    {NULL,                   TS "legend.show", 0, FLAG, "With legend", NOBIT(GRAPH_NOLEGEND)},
    {"legend-position",      TS "legend.position", 0, VALUE, "top, bottom, left or right",
                             NAME(im.legendposition, position_names)},
    {"legend-direction",     TS "legend.direction", 0, VALUE, "topdown, bottomup or bottomup2",
                             NAME(im.legenddirection, direction_names)},
    {NULL,                   TS "legend.stats", 0, VALUE,
                             "Values in the legend: min avg max last", CUSTOM(set_graph_stats)},
    {NULL,                   TS "legend.stats-format", 0, VALUE, "Format of these values",
                             CUSTOM(set_graph_stats_format)},
    {"force-rules-legend",   TS "legend.force-rules", 'F', FLAG,
                             "Legend also of the rules out of the graph",
                             BIT(GRAPH_FORCE_RULES_LEGEND)},
    {"dynamic-labels",       TS "legend.dynamic-marks", 0, FLAG,
                             "The marks of the legend are as the lines", BOOL(im.dynamic_labels)},

    {"consolidation",        TS "consolidation", 0, VALUE,
                             "How the samples of a step are joined: avg, min, max or last",
                             CUSTOM(set_graph_consolidation)},
    {"palette",              TS "palette", 'p', VALUE, "Name of a palette, or a list of colors",
                             CUSTOM(set_palette)},
    {"slope-mode",           TS "slope-mode", 'E', FLAG,
                             "Join the points with slopes, not with steps", BOOL(im.slopemode)},

    /* The keys of a heatmap: the ones of the axis and of the legend are as in the
     * time series */
    {NULL,                   HM "consolidation", 0, VALUE,
                             "How the samples of a step are joined: avg, min, max or last",
                             CUSTOM(set_graph_consolidation)},
    {NULL,                   HM "buckets.label", 0, VALUE,
                             "Label of the series with the name of their row, like le",
                             STRING(heatmap.label)},
    {NULL,                   HM "buckets.cumulative", 0, FLAG,
                             "A bucket has also what the lower ones have (true if the label is le)",
                             BOOL(heatmap.cumulative)},
    {NULL,                   HM "buckets.count", 0, VALUE,
                             "Without label: number of buckets where the values are counted (20)",
                             LONG(heatmap.count, 1, 1000)},
    {NULL,                   HM "color.palette", 0, VALUE,
                             "Name of a palette, or a list of colors from the lowest value (oranges)",
                             CUSTOM(set_heatmap_palette)},
    {NULL,                   HM "color.reverse", 0, FLAG, "The palette from its last color",
                             BOOL(heatmap.reverse)},
    {NULL,                   HM "color.scale", 0, VALUE, "linear, sqrt or log",
                             NAME(heatmap.color_scale, color_scale_names)},
    {NULL,                   HM "color.min", 0, VALUE, "Value of the first color",
                             REAL(heatmap.color_min, -INFINITY, INFINITY)},
    {NULL,                   HM "color.max", 0, VALUE, "Value of the last color",
                             REAL(heatmap.color_max, -INFINITY, INFINITY)},
    {NULL,                   HM "cells.gap", 0, VALUE, "Pixels between the cells (1)",
                             REAL(heatmap.gap, 0, 100)},
    {NULL,                   HM "cells.show-zero", 0, FLAG, "Draw also the cells that are zero",
                             BOOL(heatmap.show_zero)},
    {NULL,                   HM "axis.left.label", 0, VALUE, "Label of the left axis",
                             STRING(im.ylegend)},
    {NULL,                   HM "axis.left.unit", 0, VALUE, "Unit of the values of the axis",
                             CUSTOM(set_unit)},
    {NULL,                   HM "axis.left.unit-text", 0, VALUE,
                             "Text after the values, that is not one of the units",
                             CUSTOM(set_unit_text)},
    {NULL,                   HM "axis.left.unit-prefixes", 0, VALUE,
                             "Prefixes of that text: si, count or none",
                             CUSTOM(set_unit_prefixes)},
    {NULL,                   HM "axis.left.max", 0, VALUE, "Upper limit of the buckets",
                             REAL(im.maxval_set, -INFINITY, INFINITY)},
    {NULL,                   HM "axis.left.min", 0, VALUE, "Lower limit of the buckets",
                             REAL(im.minval_set, -INFINITY, INFINITY)},
    {NULL,                   HM "axis.left.scale", 0, VALUE, "linear or log",
                             NAME(im.logarithmic, scale_names)},
    {NULL,                   HM "axis.left.base", 0, VALUE,
                             "Base of the unit prefixes: 1000 or 1024", CUSTOM(set_base)},
    {NULL,                   HM "axis.left.width", 0, VALUE, "Width of the labels of the axis",
                             CUSTOM(set_units_length)},
    X_GRID_KEYS(HM)
    {NULL,                   HM "axis.bottom.week-format", 0, VALUE,
                             "Format of the labels of weeks, as in strftime (Week %V)",
                             STRING(im.week_format)},
    {NULL,                   HM "legend.show", 0, FLAG, "With the colors in the legend",
                             NOBIT(GRAPH_NOLEGEND)},
    {NULL,                   HM "legend.position", 0, VALUE, "top, bottom, left or right",
                             NAME(im.legendposition, position_names)},

    /* The keys of a state timeline. query, colors, state.order,
     * state.values and rows.legend are not options: they are read in parse_group. */
    {NULL,                   ST "consolidation", 0, VALUE,
                             "How the samples of a step are joined: avg, min, max or last (last)",
                             CUSTOM(set_graph_consolidation)},
    {NULL,                   ST "palette", 0, VALUE, "Name of a palette, or a list of colors",
                             CUSTOM(set_palette)},
    {NULL,                   ST "state.label", 0, VALUE,
                             "Label of the series with the state (the one with the name of the metric)",
                             STRING(state.label)},
    {NULL,                   ST "rows.height", 0, VALUE,
                             "Part of the height of the row that is drawn (0.8)",
                             REAL(state.height, 0.1, 1)},
    {NULL,                   ST "rows.show-value", 0, FLAG,
                             "Write the name of the state where it fits (true)",
                             BOOL(state.show_value)},
    {NULL,                   ST "axis.left.label", 0, VALUE, "Label of the left axis",
                             STRING(im.ylegend)},
    X_GRID_KEYS(ST)
    {NULL,                   ST "axis.bottom.week-format", 0, VALUE,
                             "Format of the labels of weeks, as in strftime (Week %V)",
                             STRING(im.week_format)},
    {NULL,                   ST "legend.show", 0, FLAG, "With the states in the legend",
                             NOBIT(GRAPH_NOLEGEND)},
    {NULL,                   ST "legend.position", 0, VALUE, "top, bottom, left or right",
                             NAME(im.legendposition, position_names)},

    {"color",                NULL, 'c', VALUE, "Color of a part of the graph: PART#COLOR",
                             CUSTOM(set_color)},
    {"font",                 NULL, 'n', VALUE, "Font: PART:SIZE[:NAME]", CUSTOM(set_font)},
    {"graph-render-mode",    "theme.graph-render-mode", 'G', VALUE,
                             "normal, or mono to draw without smoothing",
                             NAME(im.graph_mono, graph_render_names)},
    {"font-render-mode",     "theme.font-render-mode", 'R', VALUE,
                             "normal, light or mono, that is without smoothing",
                             NAME(im.font_mono, font_render_names)},
    {"font-smoothing-threshold", "theme.font-smoothing-threshold", 'B', VALUE,
                             "The fonts up to this size are drawn without smoothing",
                             REAL(im.font_smoothing_threshold, 0, 1000)},
    {"border",               "theme.border", 0, VALUE, "Width of the border in pixels",
                             INT(im.draw_3d_border, 0, 100)},
    {"grid-dash",            "theme.grid-dash", 0, VALUE, "Dashes of the grid: ON:OFF",
                             CUSTOM(set_grid_dash)},
    {NULL, NULL, 0, FLAG, NULL, NULL}
};

#define T_LINE    (1u << GRAPH_ELEM_LINE)
#define T_AREA    (1u << GRAPH_ELEM_AREA)
#define T_TICK    (1u << GRAPH_ELEM_TICK)
#define T_BAND    (1u << GRAPH_ELEM_BAND)
#define T_RULE    ((1u << GRAPH_ELEM_HRULE) | (1u << GRAPH_ELEM_VRULE))
#define T_QUERY   (T_LINE | T_AREA | T_TICK)
/* the ones with values of an axis: a tick has none, and a vrule is at a time */
#define T_VALUE   (T_LINE | T_AREA | T_BAND | (1u << GRAPH_ELEM_HRULE))
#define T_COLOR   (T_QUERY | T_BAND | T_RULE)

const graph_elem_option_t graph_elem_types[] = {
    {"line",    VALUE, "Line for every series of the query", 0},
    {"area",    VALUE, "Area for every series of the query", 0},
    {"tick",    VALUE, "Mark where the value of the query is not zero", 0},
    {"band",    VALUE, "Horizontal band between two values: MIN:MAX, one can be empty", 0},
    {"hrule",   VALUE, "Horizontal line at a value", 0},
    {"vrule",   VALUE, "Vertical line at a time", 0},
    {"comment", VALUE, "Text in the legend", 0},
    {NULL, FLAG, NULL, 0}
};

const graph_elem_option_t graph_elem_options[] = {
    {"legend",        VALUE, "Text of the legend, with {{label}}", T_COLOR},
    {"color",         VALUE, "Color, or number of a color of the palette", T_COLOR},
    {"palette",       VALUE, "Palette for the series of the element", T_QUERY},
    {"line-width",    VALUE, "Width of the line, also the border of an area (0: none)", T_LINE | T_AREA},
    {"border-color",  VALUE, "Color of the border of an area (the one of the area)", T_AREA},
    {"opacity",       VALUE, "From 0 (transparent) to 1 (opaque), in an area only the fill", T_COLOR},
    {"stack",         FLAG,  "Stack the series over the ones of the same stack", T_LINE | T_AREA},
    {"dashed",        FLAG,  "Dashed line", T_LINE | T_AREA | T_RULE},
    {"stats",         VALUE, "Values in the legend: min avg max last, or none", T_LINE | T_AREA},
    {"stats-format",  VALUE, "Format of these values, like %6.2lf%s", T_LINE | T_AREA},
    {"consolidation", VALUE, "Consolidation of the query of the element", T_QUERY},
    {"axis",          VALUE, "Axis of its values: left or right", T_VALUE},
    {NULL, FLAG, NULL, 0}
};

static int option_set(graph_def_t *def, const graph_option_t *option, const char *value,
                      char *errbuf)
{
    const graph_setter_t *setter = option->setter;
    void *field = (char *)def + setter->offset;
    bool flag = false;
    long number = 0;
    int integer = 0;
    double real = 0;

    switch (setter->type) {
    case SET_STRING:
        return set_text(field, value, errbuf);
    case SET_BOOL:
    case SET_NOT:
        if (parse_bool(value, &flag) != 0)
            return -1;
        integer = setter->type == SET_BOOL ? flag : !flag;
        memcpy(field, &integer, sizeof(integer));
        return 0;
    case SET_BIT:
    case SET_NOBIT:
        if (parse_bool(value, &flag) != 0)
            return -1;
        if (flag == (setter->type == SET_BIT))
            def->im.extra_flags |= setter->bit;
        else
            def->im.extra_flags &= ~setter->bit;
        return 0;
    case SET_LONG:
    case SET_INT:
        if (parse_long(value, (long)setter->min, (long)setter->max, &number) != 0)
            return -1;
        integer = (int)number;
        if (setter->type == SET_LONG)
            memcpy(field, &number, sizeof(number));
        else
            memcpy(field, &integer, sizeof(integer));
        return 0;
    case SET_REAL:
        if ((parse_real(value, &real) != 0) || (real < setter->min) || (real > setter->max))
            return -1;
        memcpy(field, &real, sizeof(real));
        return 0;
    case SET_NAME:
        if (parse_name(value, setter->names, &integer) != 0)
            return -1;
        if (setter->bit != 0)
            def->im.extra_flags |= setter->bit;
        else
            memcpy(field, &integer, sizeof(integer));
        return 0;
    case SET_CUSTOM:
        return setter->custom(def, value, errbuf);
    }

    return -1;
}
static int graph_def_set_c(graph_def_t *def, const char *name, const char *value, char *errbuf)
{
    for (const graph_option_t *option = graph_options; option->help != NULL; option++) {
        if ((option->name == NULL) || (strcmp(option->name, name) != 0))
            continue;
        int status = option_set(def, option, value, errbuf);
        if (status == -1)
            graph_error(errbuf, "invalid value '%.200s' of '%s'", value, name);
        return status == 0 ? 0 : -1;
    }

    graph_error(errbuf, "unknown option '%.200s'", name);
    return -1;
}


int graph_def_set(graph_def_t *def, const char *name, const char *value, char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_def_set_c(def, name, value, errbuf);
    graph_locale_leave(old);
    return result;
}

const char *graph_color_key_label(const char *key, size_t *name_len)
{
    size_t len = label_valid_name_len(key);
    if ((len == 0) || (key[len] != '='))
        return NULL;
    if (name_len != NULL)
        *name_len = len;
    return key + len + 1;
}

/* A key LABEL=VALUE has a value, that is the text after the =: the quotes of a selector
 * of a query would be a part of it, and the key would not be the one of any series */
static int check_color_key(const char *key, char *errbuf)
{
    size_t name_len = 0;
    const char *value = graph_color_key_label(key, &name_len);
    if (value == NULL)
        return 0;
    size_t len = strlen(value);
    if (len == 0) {
        graph_error(errbuf, "the key '%.100s' of colors has no value of the label after the '='",
                            key);
        return -1;
    }
    if ((len >= 2) && (value[0] == '"') && (value[len - 1] == '"')) {
        graph_error(errbuf, "the key '%.100s' of colors has quotes: the value of the label "
                            "is written without them, as %.*s=%.*s", key, (int)name_len, key,
                            len - 2 > 100 ? 100 : (int)(len - 2), value + 1);
        return -1;
    }
    return 0;
}

int graph_def_set_color(graph_def_t *def, graph_elem_t *elem, const char *key,
                        const char *color, char *errbuf)
{
    if ((key == NULL) || (key[0] == '\0')) {
        graph_error(errbuf, "the key of a color is empty");
        return -1;
    }
    /* the keys of a state timeline are the names of its states, with any text */
    if ((def->type != GRAPH_TYPE_STATE_TIMELINE) && (check_color_key(key, errbuf) != 0))
        return -1;
    if ((elem != NULL) && !graph_elem_has_query(elem)) {
        graph_error(errbuf, "the element has no 'colors': it has no query");
        return -1;
    }
    int status = check_color(color != NULL ? color : "", errbuf);
    if (status != 0) {
        if (status == -1)
            graph_error(errbuf, "invalid color '%.100s' of '%.100s'", color, key);
        return -1;
    }
    graph_pairs_t *colors = elem != NULL ? &elem->colors : &def->colors;
    if (graph_pairs_set(colors, key, color) != 0) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    return 0;
}

int graph_pairs_set(graph_pairs_t *pairs, const char *key, const char *value)
{
    for (size_t i = 0; i < pairs->num; i++) {
        if (strcmp(pairs->ptr[i].key, key) == 0)
            return set_string(&pairs->ptr[i].value, value);
    }

    return graph_pairs_add(pairs, key, value);
}

int graph_pairs_add(graph_pairs_t *pairs, const char *key, const char *value)
{
    graph_pair_t *tmp = realloc(pairs->ptr, sizeof(*tmp) * (pairs->num + 1));
    if (tmp == NULL)
        return -1;
    pairs->ptr = tmp;

    graph_pair_t pair = {.key = strdup(key), .value = strdup(value)};
    if ((pair.key == NULL) || (pair.value == NULL)) {
        free(pair.key);
        free(pair.value);
        return -1;
    }
    pairs->ptr[pairs->num++] = pair;
    return 0;
}

const char *graph_pairs_get(const graph_pairs_t *pairs, const char *key)
{
    for (size_t i = 0; i < pairs->num; i++) {
        if (strcmp(pairs->ptr[i].key, key) == 0)
            return pairs->ptr[i].value;
    }
    return NULL;
}

void graph_pairs_reset(graph_pairs_t *pairs)
{
    for (size_t i = 0; i < pairs->num; i++) {
        free(pairs->ptr[i].key);
        free(pairs->ptr[i].value);
    }
    free(pairs->ptr);
    *pairs = (graph_pairs_t){0};
}

/* The values of a parameter: they are compared with the ones before, and a request with
 * many more would take long */
#define GRAPH_PARAM_VALUES_MAX 1000
/* The bytes of a value of a parameter, and the ones of all the texts of a definition
 * that have parameters, with their values: a text can have a parameter many times, and
 * a request with long values made queries of hundreds of megabytes */
#define GRAPH_PARAM_VALUE_MAX_SIZE 4096
/* The parameters, the elements and the keys of a map of colors of a template: every one
 * is searched in the others, and every element is a query of every request */
#define GRAPH_PARAMS_MAX 100
#define GRAPH_ELEMS_MAX  500
#define GRAPH_COLORS_MAX 1000
/* The values of a gauge that have a name: they are compared with the ones before */
#define GRAPH_STATE_VALUES_MAX 1000
#define GRAPH_EXPANDED_MAX_SIZE (4 * 1024 * 1024)

/* Add a value that is not there: -1 without memory, -2 if there are already
 * GRAPH_PARAM_VALUES_MAX */
static int strings_add(graph_strings_t *strings, const char *value, size_t len)
{
    for (size_t i = 0; i < strings->num; i++) {
        if ((strlen(strings->ptr[i]) == len) && (strncmp(strings->ptr[i], value, len) == 0))
            return 0;
    }

    if (strings->num >= GRAPH_PARAM_VALUES_MAX)
        return -2;
    char **tmp = realloc(strings->ptr, sizeof(*tmp) * (strings->num + 1));
    if (tmp == NULL)
        return -1;
    strings->ptr = tmp;
    strings->ptr[strings->num] = strndup(value, len);
    if (strings->ptr[strings->num] == NULL)
        return -1;
    strings->num++;
    return 0;
}

static void strings_reset(graph_strings_t *strings)
{
    for (size_t i = 0; i < strings->num; i++)
        free(strings->ptr[i]);
    free(strings->ptr);
    *strings = (graph_strings_t){0};
}

void graph_params_reset(graph_params_t *params)
{
    for (size_t i = 0; i < params->num; i++) {
        graph_param_t *param = &params->ptr[i];
        free(param->name);
        strings_reset(&param->values);
    }
    free(params->ptr);
    *params = (graph_params_t){0};
}

static void elem_reset(graph_elem_t *elem)
{
    free(elem->value);
    free(elem->legend);
    free(elem->color);
    free(elem->border_color);
    free(elem->stack);
    free(elem->stats_format);
    free(elem->consolidation);
    graph_pairs_reset(&elem->colors);
    graph_palette_reset(&elem->palette);
}

int graph_def_init(graph_def_t *def)
{
    char errbuf[GRAPH_ERROR_SIZE];

    memset(def, 0, sizeof(*def));
    graph_image_init(&def->im);
    def->im.xsize = 600;
    def->im.ysize = 150;
    def->heatmap.cumulative = -1;
    def->heatmap.color_min = NAN;
    def->heatmap.color_max = NAN;
    def->heatmap.gap = 1;
    def->state.height = 0.8;
    def->state.show_value = 1;

    if ((set_string(&def->start, "end-1h") != 0) || (set_string(&def->end, "now") != 0) ||
        (set_string(&def->consolidation, "avg") != 0) ||
        (graph_palette_parse(&def->palette, "default", errbuf) != 0) ||
        (graph_palette_parse(&def->heatmap.palette, "oranges", errbuf) != 0)) {
        graph_def_reset(def);
        return -1;
    }

    return 0;
}

void graph_def_reset(graph_def_t *def)
{
    free(def->description);
    free(def->start);
    free(def->end);
    free(def->step);
    free(def->consolidation);
    free(def->unit);
    free(def->right_unit);
    free(def->stats_format);
    free(def->x_grid_format);
    free(def->heatmap.query);
    free(def->heatmap.label);
    graph_palette_reset(&def->heatmap.palette);
    free(def->state.query);
    free(def->state.label);
    free(def->state.legend);
    strings_reset(&def->state.order);
    for (size_t i = 0; i < def->state.values.num; i++)
        free(def->state.values.ptr[i].name);
    free(def->state.values.ptr);
    graph_palette_reset(&def->palette);
    graph_pairs_reset(&def->colors);
    graph_params_reset(&def->params);
    for (size_t i = 0; i < TEXT_PROP_MAX; i++) {
        if (def->fonts[i] != NULL)
            free(def->fonts[i][0]);
        free(def->fonts[i]);
    }
    for (size_t i = 0; i < def->elems_num; i++)
        elem_reset(&def->elems[i]);
    free(def->elems);
    graph_image_free(&def->im);
    memset(def, 0, sizeof(*def));
}

/*
 * Elements
 */

static const graph_elem_option_t *elem_option_find(const graph_elem_option_t *options,
                                                   const char *name)
{
    for (; options->name != NULL; options++) {
        if (strcmp(options->name, name) == 0)
            return options;
    }
    return NULL;
}

bool graph_elem_has_query(const graph_elem_t *elem)
{
    return ((1u << elem->type) & T_QUERY) != 0;
}
static graph_elem_t *graph_def_elem_append_c(graph_def_t *def, const char *type_name, const char *value,
                                             char *errbuf)
{
    const graph_elem_option_t *option = elem_option_find(graph_elem_types, type_name);
    if (option == NULL) {
        graph_error(errbuf, "unknown element '%.200s'", type_name);
        return NULL;
    }
    graph_elem_type_t type = (graph_elem_type_t)(option - graph_elem_types);

    if (value[0] == '\0') {
        graph_error(errbuf, "'%s' is empty", type_name);
        return NULL;
    }

    double number = 0;
    if (type == GRAPH_ELEM_HRULE) {
        if (parse_real(value, &number) != 0) {
            graph_error(errbuf, "invalid value '%.200s' of 'hrule': it has to be a number", value);
            return NULL;
        }
    } else if (type == GRAPH_ELEM_BAND) {
        double min = 0;
        double max = 0;
        if (graph_band_parse(value, &min, &max) != 0) {
            graph_error(errbuf, "invalid value '%.200s' of 'band': it has to be MIN:MAX", value);
            return NULL;
        }
    } else if (type == GRAPH_ELEM_VRULE) {
        graph_ms_t time = 0;
        if (graph_parse_time(value, 1000000000000LL, 1000000000000LL, false, &time, errbuf,
                             GRAPH_ERROR_SIZE) != 0)
            return NULL;
    }

    graph_elem_t *tmp = realloc(def->elems, sizeof(*tmp) * (def->elems_num + 1));
    if (tmp == NULL) {
        graph_error(errbuf, "out of memory");
        return NULL;
    }
    def->elems = tmp;

    graph_elem_t *elem = &def->elems[def->elems_num];
    *elem = (graph_elem_t){
        .type = type,
        .value = strdup(value),
        .line_width = NAN,
        .opacity = NAN,
    };
    if (elem->value == NULL) {
        graph_error(errbuf, "out of memory");
        return NULL;
    }
    def->elems_num++;

    return elem;
}


graph_elem_t *graph_def_elem_append(graph_def_t *def, const char *type_name, const char *value,
                                    char *errbuf)
{
    locale_t old = graph_locale_enter();
    graph_elem_t *result = graph_def_elem_append_c(def, type_name, value, errbuf);
    graph_locale_leave(old);
    return result;
}

static int elem_set(graph_elem_t *elem, const char *name, const char *value, char *errbuf)
{
    if (strcmp(name, "legend") == 0)
        return set_text(&elem->legend, value, errbuf);

    if (strcmp(name, "color") == 0) {
        int status = check_color(value, errbuf);
        return status == 0 ? set_text(&elem->color, value, errbuf) : status;
    }

    if (strcmp(name, "border-color") == 0) {
        int status = check_color(value, errbuf);
        return status == 0 ? set_text(&elem->border_color, value, errbuf) : status;
    }

    if (strcmp(name, "palette") == 0)
        return graph_palette_parse(&elem->palette, value, errbuf) == 0 ? 0 : -2;

    if (strcmp(name, "line-width") == 0) {
        double width = 0;
        if ((parse_real(value, &width) != 0) || (width < 0) || (width > 100))
            return -1;
        elem->line_width = width;
        return 0;
    }

    if (strcmp(name, "opacity") == 0) {
        double opacity = 0;
        if ((parse_real(value, &opacity) != 0) || (opacity < 0) || (opacity > 1))
            return -1;
        elem->opacity = opacity;
        return 0;
    }

    /* the name of the stack: "true" is one like any other */
    if (strcmp(name, "stack") == 0) {
        bool flag = true;
        if (value[0] == '\0')
            return -1;
        if ((parse_bool(value, &flag) == 0) && !flag) {
            free(elem->stack);
            elem->stack = NULL;
            return 0;
        }
        /* the flags that are true are the same stack, as the ones that are false are
         * none: yes and TRUE were stacks of their own */
        if (parse_bool(value, &flag) == 0)
            value = "true";
        return set_text(&elem->stack, value, errbuf);
    }

    if (strcmp(name, "dashed") == 0)
        return parse_bool(value, &elem->dashed);

    if (strcmp(name, "stats") == 0) {
        if (parse_stats(value, &elem->stats) != 0)
            return -1;
        elem->has_stats = true;
        return 0;
    }

    if (strcmp(name, "stats-format") == 0)
        return stats_format_is_valid(value) ? set_text(&elem->stats_format, value, errbuf) : -1;

    if (strcmp(name, "consolidation") == 0)
        return set_consolidation(&elem->consolidation, value, errbuf);

    if (strcmp(name, "axis") == 0) {
        int right = 0;
        if (parse_name(value, axis_names, &right) != 0)
            return -1;
        elem->right = right != 0;
        return 0;
    }

    return -1;
}
static int graph_def_elem_set_c(graph_elem_t *elem, const char *name, const char *value, char *errbuf)
{
    const graph_elem_option_t *option = elem_option_find(graph_elem_options, name);
    if (option == NULL) {
        graph_error(errbuf, "unknown option '%.200s'", name);
        return -1;
    }
    if ((option->types & (1u << elem->type)) == 0) {
        graph_error(errbuf, "'%s' has no '%s'", graph_elem_types[elem->type].name, name);
        return -1;
    }

    int status = elem_set(elem, name, value, errbuf);
    if (status == -1)
        graph_error(errbuf, "invalid value '%.200s' of '%s'", value, name);
    return status == 0 ? 0 : -1;
}


int graph_def_elem_set(graph_elem_t *elem, const char *name, const char *value, char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_def_elem_set_c(elem, name, value, errbuf);
    graph_locale_leave(old);
    return result;
}

/* MIN:MAX, without one of them the band has no end on that side */
static int graph_band_parse_c(const char *value, double *min, double *max)
{
    const char *sep = strchr(value, ':');
    if ((sep == NULL) || (strlen(value) < 2))
        return -1;

    *min = -INFINITY;
    *max = INFINITY;
    if (sep != value) {
        /* the number ends at the ':', without copying it to a buffer that cuts it */
        char *end = NULL;
        double number = strtod(value, &end);
        if ((end != sep) || !isfinite(number) || !plain_number(value, end))
            return -1;
        *min = number;
    }
    if ((sep[1] != '\0') && (parse_real(sep + 1, max) != 0))
        return -1;
    return *min < *max ? 0 : -1;
}

int graph_band_parse(const char *value, double *min, double *max)
{
    locale_t old = graph_locale_enter();
    int result = graph_band_parse_c(value, min, max);
    graph_locale_leave(old);
    return result;
}

/* The unit of an axis, as it is written: the one of the list with that name, or a text
 * with its prefixes. raw is the symbol of the values as they are. */
static graph_unit_t unit_of(const char *name, bool text, int prefixes, const char **raw)
{
    const char *symbol = name != NULL ? name : "";
    graph_unit_t unit = {.base = 1000, .factor = 1};
    bool prefix = true;

    *raw = NULL;
    /* a text is not one of the units, also with the name of one */
    for (size_t i = 0; (name != NULL) && !text && (i < STATIC_ARRAY_SIZE(units)); i++) {
        if (strcmp(name, units[i].name) == 0) {
            symbol = units[i].symbol;
            unit.base = units[i].base;
            prefix = units[i].prefix;
            unit.whole = units[i].whole;
            unit.parts = units[i].parts;
            unit.factor = units[i].factor;
            *raw = units[i].raw;
            break;
        }
    }
    /* A text, or no unit: the prefixes are the ones that were asked for. A text is the
     * name of what is counted more times than the symbol of a unit: it has no parts, and
     * it is a word after the prefix. Without unit they are all, as they were. */
    if ((name == NULL) || text) {
        if (prefixes == GRAPH_UNIT_PREFIXES_UNSET)
            prefixes = name != NULL ? GRAPH_UNIT_PREFIXES_COUNT : GRAPH_UNIT_PREFIXES_SI;
        prefix = prefixes != GRAPH_UNIT_PREFIXES_NONE;
        unit.whole = prefixes == GRAPH_UNIT_PREFIXES_COUNT;
        /* only the symbol of a unit is joined to its prefix, and a text that starts
         * with a slash, as /s: 1.5 k/s. A text without prefixes has one with an
         * exponent of the axis. */
        unit.apart = (prefixes != GRAPH_UNIT_PREFIXES_SI) && (symbol[0] != '\0') &&
                     (symbol[0] != '/');
    }
    unit.no_prefix = !prefix;
    sstrncpy(unit.text, symbol, sizeof(unit.text));
    if (*raw == NULL)
        *raw = symbol;
    return unit;
}

/* Apply the units, that say the defaults of other options */
static void apply_unit(graph_def_t *def)
{
    graph_image_t *im = &def->im;
    const char *raw = NULL;
    graph_unit_t unit = unit_of(def->unit, def->unit_text, def->unit_prefixes, &raw);

    im->unit_whole = unit.whole;
    im->unit_parts = unit.parts;
    im->unit_apart = unit.apart;
    im->unit_factor = unit.factor;
    sstrncpy(im->unit, unit.text, sizeof(im->unit));
    sstrncpy(im->unit_raw, raw, sizeof(im->unit_raw));
    im->base = def->base != 0 ? def->base : unit.base;
    /* without prefixes the exponent is 0 (graph_axis_units_exponent), and with them the
     * labels have place for the unit after the prefix (graph_axis_labels_length) */
    im->unit_no_prefix = unit.no_prefix;
    im->unit_length = !im->forceleftspace && !unit.no_prefix
                      ? (int)graph_utf8_chars(unit.text) + unit.apart : 0;

    /* The right axis without a unit of its own is as it was: numbers with the prefixes
     * of the left one, that are of its base, and without its text and its factor. */
    if ((def->right_unit == NULL) && (def->right_unit_prefixes == GRAPH_UNIT_PREFIXES_UNSET))
        im->right_unit = (graph_unit_t){.base = im->base, .whole = im->unit_whole,
                                        .parts = im->unit_parts, .factor = 1};
    else
        im->right_unit = unit_of(def->right_unit, def->right_unit_text,
                                 def->right_unit_prefixes, &raw);
}

/* The query of a heatmap or of a state timeline is the one of an element, with a legend
 * or NULL. It is the only element: replace says that it is there, and it is made again. */
static int query_elem(graph_def_t *def, const char *query, const char *legend, bool replace,
                      char *errbuf)
{
    if (query[0] == '\0') {
        graph_error(errbuf, "'query' is empty");
        return -1;
    }

    graph_elem_t *elem = NULL;
    if (replace && (def->elems_num == 1)) {
        elem = &def->elems[0];
        if ((set_string(&elem->value, query) != 0)) {
            graph_error(errbuf, "out of memory");
            return -1;
        }
        free(elem->legend);
        elem->legend = NULL;
    } else {
        elem = graph_def_elem_append_c(def, "line", query, errbuf);
        if (elem == NULL)
            return -1;
    }
    if ((legend != NULL) && (graph_def_elem_set_c(elem, "legend", legend, errbuf) != 0))
        return -1;
    return 0;
}

/* The series are the rows, with the value of the label as legend, or what is counted */
static int heatmap_elem(graph_def_t *def, bool replace, char *errbuf)
{
    const graph_heatmap_def_t *heatmap = &def->heatmap;
    if (heatmap->query == NULL)
        return 0;   /* graph_def_check says that it has none */
    char legend[GRAPH_KEY_SIZE + 8];
    if (heatmap->label != NULL)
        ssnprintf(legend, sizeof(legend), "{{%.*s}}", GRAPH_KEY_SIZE, heatmap->label);
    return query_elem(def, heatmap->query, heatmap->label != NULL ? legend : NULL, replace, errbuf);
}

/* The legend of the series is the name of their row */
static int state_elem(graph_def_t *def, bool replace, char *errbuf)
{
    if (def->state.query == NULL)
        return 0;
    /* the names of the values are in the order that they have, after state.order */
    for (size_t i = 0; i < def->state.values.num; i++) {
        const char *name = def->state.values.ptr[i].name;
        if (strings_add(&def->state.order, name, strlen(name)) != 0) {
            graph_error(errbuf, "too many states, or out of memory");
            return -1;
        }
    }
    return query_elem(def, def->state.query, def->state.legend, replace, errbuf);
}

/* The element of the query of the types that have only one */
static int type_elem(graph_def_t *def, char *errbuf)
{
    switch (def->type) {
    case GRAPH_TYPE_HEATMAP:
        return heatmap_elem(def, false, errbuf);
    case GRAPH_TYPE_STATE_TIMELINE:
        return state_elem(def, false, errbuf);
    case GRAPH_TYPE_TIMESERIES:
        break;
    }
    return 0;
}

/* The type of a definition, with its default values of the options that were not set */
static int set_type(graph_def_t *def, graph_type_t type)
{
    def->type = type;
    /* the average of the samples of a state is not a state */
    if ((type == GRAPH_TYPE_STATE_TIMELINE) && !def->consolidation_set)
        return set_string(&def->consolidation, "last");
    return 0;
}

int graph_def_set_heatmap(graph_def_t *def, const char *query, const char *label, char *errbuf)
{
    /* the texts are made before anything is changed: without memory the definition is
     * as it was */
    char *new_query = strdup(query);
    char *new_label = label != NULL ? strdup(label) : NULL;
    if ((new_query == NULL) || ((label != NULL) && (new_label == NULL))) {
        free(new_query);
        free(new_label);
        graph_error(errbuf, "out of memory");
        return -1;
    }

    /* a definition that was a heatmap has the element of its query */
    bool was_heatmap = def->type == GRAPH_TYPE_HEATMAP;
    def->type = GRAPH_TYPE_HEATMAP;
    free(def->heatmap.query);
    def->heatmap.query = new_query;
    /* without label the values are counted: the one of before is not kept */
    free(def->heatmap.label);
    def->heatmap.label = new_label;
    return heatmap_elem(def, was_heatmap, errbuf);
}

int graph_def_set_state_timeline(graph_def_t *def, const char *query, const char *label,
                                 char *errbuf)
{
    char *new_query = strdup(query);
    char *new_label = label != NULL ? strdup(label) : NULL;
    bool was_state = def->type == GRAPH_TYPE_STATE_TIMELINE;
    if ((new_query == NULL) || ((label != NULL) && (new_label == NULL)) ||
        (!was_state && (set_type(def, GRAPH_TYPE_STATE_TIMELINE) != 0))) {
        free(new_query);
        free(new_label);
        graph_error(errbuf, "out of memory");
        return -1;
    }

    free(def->state.query);
    def->state.query = new_query;
    free(def->state.label);
    def->state.label = new_label;
    return state_elem(def, was_state, errbuf);
}

static int add_state_value(graph_def_t *def, const char *value, const char *name, char *errbuf)
{
    graph_state_values_t *values = &def->state.values;
    char *end = NULL;
    double number = strtod(value, &end);

    if ((end == value) || (*end != '\0') || !isfinite(number) || !plain_number(value, end)) {
        graph_error(errbuf, "the value '%.100s' of a state is not a number", value);
        return -1;
    }
    if (name[0] == '\0') {
        graph_error(errbuf, "the state of the value %.100s has no name", value);
        return -1;
    }
    if (values->num >= GRAPH_STATE_VALUES_MAX) {
        graph_error(errbuf, "there are more than %d values with the name of a state",
                            GRAPH_STATE_VALUES_MAX);
        return -1;
    }
    for (size_t i = 0; i < values->num; i++) {
        if (values->ptr[i].value == number) {
            graph_error(errbuf, "the value %.100s has already a state", value);
            return -1;
        }
    }

    graph_state_value_t *tmp = realloc(values->ptr, sizeof(*tmp) * (values->num + 1));
    if (tmp != NULL)
        values->ptr = tmp;
    char *copy = strdup(name);
    if ((tmp == NULL) || (copy == NULL)) {
        free(copy);
        graph_error(errbuf, "out of memory");
        return -1;
    }
    values->ptr[values->num++] = (graph_state_value_t){.value = number, .name = copy};
    return 0;
}

int graph_def_add_state_value(graph_def_t *def, const char *value, const char *name,
                              char *errbuf)
{
    locale_t old = graph_locale_enter();
    int status = add_state_value(def, value, name, errbuf);
    if ((status == 0) && (strings_add(&def->state.order, name, strlen(name)) != 0)) {
        graph_error(errbuf, "too many states, or out of memory");
        status = -1;
    }
    graph_locale_leave(old);
    return status;
}

bool graph_heatmap_cumulative(const graph_def_t *def)
{
    if (def->heatmap.cumulative >= 0)
        return def->heatmap.cumulative != 0;
    return (def->heatmap.label != NULL) && (strcmp(def->heatmap.label, "le") == 0);
}

/* What graph_def_check checks. In a template that is loaded a check is not done when
 * a value that it reads has parameters: it is done in every request, with their values.
 * The other checks are errors of the template. */
enum {
    CHECK_LEFT_FORMAT    = 1u << 0,
    CHECK_RIGHT_FORMAT   = 1u << 1,
    CHECK_MIN            = 1u << 2,
    CHECK_MAX            = 1u << 3,
    CHECK_LOG            = 1u << 4,
    CHECK_HM_QUERY       = 1u << 5,
    CHECK_HM_LABEL       = 1u << 6,
    CHECK_HM_COLOR_MIN   = 1u << 7,
    CHECK_HM_COLOR_MAX   = 1u << 8,
    CHECK_HM_COLOR_SCALE = 1u << 9,
    CHECK_ST_QUERY       = 1u << 10,
    CHECK_ST_LABEL       = 1u << 11,
    /* the times: they are only checked when the template is loaded, see template_check */
    CHECK_START          = 1u << 12,
    CHECK_END            = 1u << 13,
    CHECK_STEP           = 1u << 14,
    /* the options of the axes of values that can not be together: the checks of all of
     * them, that read flags and values of options without a field */
    CHECK_AXIS           = 1u << 15,
};

/* The fields of the options that the checks read */
static const struct {
    size_t offset;
    unsigned int checks;
} checked_fields[] = {
    {offsetof(graph_def_t, im.primary_axis_format),    CHECK_LEFT_FORMAT},
    {offsetof(graph_def_t, im.primary_axis_formatter), CHECK_LEFT_FORMAT},
    {offsetof(graph_def_t, im.second_axis_format),     CHECK_RIGHT_FORMAT},
    {offsetof(graph_def_t, im.second_axis_formatter),  CHECK_RIGHT_FORMAT},
    {offsetof(graph_def_t, im.minval_set),             CHECK_MIN},
    {offsetof(graph_def_t, im.maxval_set),             CHECK_MAX},
    {offsetof(graph_def_t, im.logarithmic),            CHECK_LOG},
    {offsetof(graph_def_t, heatmap.label),             CHECK_HM_LABEL},
    {offsetof(graph_def_t, heatmap.color_min),         CHECK_HM_COLOR_MIN},
    {offsetof(graph_def_t, heatmap.color_max),         CHECK_HM_COLOR_MAX},
    {offsetof(graph_def_t, heatmap.color_scale),       CHECK_HM_COLOR_SCALE},
    {offsetof(graph_def_t, state.label),               CHECK_ST_LABEL},
    {offsetof(graph_def_t, start),                     CHECK_START},
    {offsetof(graph_def_t, end),                       CHECK_END},
    {offsetof(graph_def_t, step),                      CHECK_STEP},
};

/* The checks that read the field of an option */
static unsigned int option_checks(const graph_option_t *option)
{
    const graph_setter_t *setter = option->setter;
    /* any option of an axis of values is read by the checks of the ones that can not be
     * together */
    unsigned int axis = (option->key != NULL) && ((strstr(option->key, "axis.left.") != NULL) ||
                                                  (strstr(option->key, "axis.right.") != NULL))
                        ? CHECK_AXIS : 0;
    /* the bits and the custom ones have no field: none of the other checks is of them */
    if ((setter->type == SET_BIT) || (setter->type == SET_NOBIT) || (setter->type == SET_CUSTOM))
        return axis;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(checked_fields); i++) {
        if (checked_fields[i].offset == setter->offset)
            return checked_fields[i].checks | axis;
    }
    return axis;
}

/* None of the checks is skipped */
static bool check(unsigned int skip, unsigned int checks)
{
    return (skip & checks) == 0;
}

/* The heatmap has the element of its query, and only it */
static int check_heatmap(const graph_def_t *def, unsigned int skip, char *errbuf)
{
    const graph_heatmap_def_t *heatmap = &def->heatmap;

    if (check(skip, CHECK_HM_QUERY) && ((heatmap->query == NULL) || (heatmap->query[0] == '\0'))) {
        graph_error(errbuf, "the heatmap has no 'query'");
        return -1;
    }
    if (check(skip, CHECK_HM_QUERY) &&
        ((def->elems_num != 1) || (strcmp(def->elems[0].value, heatmap->query) != 0))) {
        graph_error(errbuf, "a heatmap has only a query, not elements to draw");
        return -1;
    }
    /* the label is in the legend {{label}} of the element */
    if (check(skip, CHECK_HM_LABEL) && (heatmap->label != NULL) && ((heatmap->label[0] == '\0') ||
                                     (strlen(heatmap->label) > GRAPH_KEY_SIZE) ||
                                     (strpbrk(heatmap->label, "{}") != NULL))) {
        graph_error(errbuf, "invalid label '%.100s' of the buckets", heatmap->label);
        return -1;
    }
    if (check(skip, CHECK_HM_COLOR_MIN | CHECK_HM_COLOR_MAX) &&
        isfinite(heatmap->color_min) && isfinite(heatmap->color_max) &&
        (heatmap->color_min >= heatmap->color_max)) {
        graph_error(errbuf, "the value of the first color, %g, is not less than the one of the last, %g",
                            heatmap->color_min, heatmap->color_max);
        return -1;
    }
    if (check(skip, CHECK_HM_COLOR_SCALE | CHECK_HM_COLOR_MIN) &&
        (heatmap->color_scale == HEATMAP_COLOR_LOG) && (heatmap->color_min <= 0)) {
        graph_error(errbuf, "with a logarithmic scale of colors the value of the first one has to be "
                            "more than zero");
        return -1;
    }
    if (check(skip, CHECK_HM_COLOR_SCALE | CHECK_HM_COLOR_MAX) &&
        (heatmap->color_scale == HEATMAP_COLOR_LOG) && (heatmap->color_max <= 0)) {
        graph_error(errbuf, "with a logarithmic scale of colors the value of the last one has to be "
                            "more than zero");
        return -1;
    }
    if (check(skip, CHECK_LOG | CHECK_HM_LABEL | CHECK_MIN) &&
        def->im.logarithmic && (heatmap->label == NULL) && (def->im.minval_set <= 0)) {
        graph_error(errbuf, "with a logarithmic axis the lower limit has to be more than zero");
        return -1;
    }
    /* it was an error of the values that were found, when the graph was made */
    if (check(skip, CHECK_LOG | CHECK_HM_LABEL | CHECK_MAX) &&
        def->im.logarithmic && (heatmap->label == NULL) && (def->im.maxval_set <= 0)) {
        graph_error(errbuf, "with a logarithmic axis the upper limit has to be more than zero");
        return -1;
    }

    /* What is for the other rows is an error, as the names of the values of a state
     * timeline with the label of the states. It was not used and there was no error:
     * the heatmap was not the one of the template. With a label the rows are its names:
     * there are no buckets where the values are counted, nor an axis of values, with
     * limits, a scale and prefixes. Without it the rows are not the ones of a histogram.
     * It does not depend on the values: it is an error of the template also with
     * parameters. */
    if (heatmap->label != NULL) {
        const char *key = heatmap->count != 0 ? "buckets.count"
                        : !isnan(def->im.minval_set) ? "axis.left.min"
                        : !isnan(def->im.maxval_set) ? "axis.left.max"
                        : def->im.logarithmic ? "axis.left.scale"
                        : def->base != 0 ? "axis.left.base"
                        : def->unit_prefixes != GRAPH_UNIT_PREFIXES_UNSET ? "axis.left.unit-prefixes"
                        : NULL;
        if (key != NULL) {
            graph_error(errbuf, "'%s' can not be together with 'buckets.label': it is for "
                                "the buckets where the values are counted and for their axis, "
                                "and the rows of a label are its names", key);
            return -1;
        }
    } else if (heatmap->cumulative >= 0) {
        graph_error(errbuf, "'buckets.cumulative' needs 'buckets.label': it is for the rows "
                            "of a label, and without it the values are counted in buckets");
        return -1;
    }
    return 0;
}

/* The state timeline has the element of its query, and only it */
static int check_state(const graph_def_t *def, unsigned int skip, char *errbuf)
{
    const graph_state_def_t *state = &def->state;

    if (check(skip, CHECK_ST_QUERY) && ((state->query == NULL) || (state->query[0] == '\0'))) {
        graph_error(errbuf, "the state timeline has no 'query'");
        return -1;
    }
    if (check(skip, CHECK_ST_QUERY) &&
        ((def->elems_num != 1) || (strcmp(def->elems[0].value, state->query) != 0))) {
        graph_error(errbuf, "a state timeline has only a query, not elements to draw");
        return -1;
    }
    if (check(skip, CHECK_ST_LABEL) && (state->label != NULL) && (state->label[0] == '\0')) {
        graph_error(errbuf, "the label of the states is empty");
        return -1;
    }
    if ((state->label != NULL) && (state->values.num > 0)) {
        graph_error(errbuf, "the states are in a label or in the values of the series: "
                            "the label and the names of the values can not be together");
        return -1;
    }
    return 0;
}

/* A format of strftime, with %L for the milliseconds: all its conversions are of it,
 * with the flags, the width and the modifiers that they can have. strftime writes what
 * is not one of them as it is: with a format of printf, as %6.2lf, all the labels of the
 * axis were that text. */
static bool strftime_format_is_valid(const char *format)
{
    for (const char *f = format; *f != '\0'; f++) {
        if (*f != '%')
            continue;
        f++;
        if (*f == 'L')
            continue;
        while ((*f != '\0') && (strchr("_-0^#", *f) != NULL))
            f++;
        while (isdigit((unsigned char)*f))
            f++;
        if ((*f == 'E') || (*f == 'O'))
            f++;
        if ((*f == '\0') || (strchr("aAbBcCdDeFgGhHIjklmMnpPrRsStTuUVwWxXyYzZ+%", *f) == NULL))
            return false;
    }
    return true;
}

/* The values of a formatter of time are times: their unit, if they have one, is of
 * time, or none, that is only written without prefixes */
static bool unit_of_time(const char *unit, bool text, int prefixes)
{
    if (unit == NULL)
        return prefixes == GRAPH_UNIT_PREFIXES_UNSET;
    return !text && ((strcmp(unit, "seconds") == 0) || (strcmp(unit, "milliseconds") == 0) ||
                     (strcmp(unit, "none") == 0));
}

static const char *formatter_name(enum value_formatter_en formatter)
{
    return formatter == VALUE_FORMATTER_TIMESTAMP ? "timestamp" : "duration";
}

/* The options of the axes of values that can not be together. One that is for other
 * scale, or for other unit, was not used and there was no error, as the SI units out of
 * a logarithmic axis, or it was used with what it is not for: a base of 1024 made the
 * milliseconds 1/1024 of a second, and the values of a date had the unit of the axis in
 * the legend. It is after apply_unit: it reads the prefixes of the unit. */
static int check_axes(const graph_def_t *def, char *errbuf)
{
    const graph_image_t *im = &def->im;
    bool timeseries = def->type == GRAPH_TYPE_TIMESERIES;
    bool log = im->logarithmic != 0;
    bool time = timeseries && (im->primary_axis_formatter != VALUE_FORMATTER_NUMERIC);
    bool grid_step = !isnan(im->ygridstep);
    const char *together = NULL;    /* the other option */
    const char *key = NULL;
    const char *reason = NULL;

    /* the base of the prefixes: of a unit that has them, and that are not of 1000 */
    if ((def->base != 0) && (def->type != GRAPH_TYPE_STATE_TIMELINE)) {
        /* the one that the seconds have is not other */
        bool seconds = (def->unit != NULL) && !def->unit_text && (def->base != 1000) &&
                       ((strcmp(def->unit, "seconds") == 0) ||
                        (strcmp(def->unit, "milliseconds") == 0));
        if (time) {
            graph_error(errbuf, "'axis.left.base' can not be together with the formatter '%s': "
                                "the labels of the axis are times, without prefixes",
                                formatter_name(im->primary_axis_formatter));
            return -1;
        }
        if (im->unit_no_prefix || seconds) {
            graph_error(errbuf, "'axis.left.base' can not be together with %s%s%s: %s",
                                def->unit != NULL ? "the unit '" : "'unit-prefixes' none",
                                def->unit != NULL ? def->unit : "", def->unit != NULL ? "'" : "",
                                seconds ? "the prefixes of the seconds are of 1000"
                                        : "it has no prefixes");
            return -1;
        }
    }
    if (!timeseries)
        return 0;

    /* what is of a scale that the axis has not */
    if (im->extra_flags & GRAPH_FORCE_UNITS_SI) {
        if (!log) {
            graph_error(errbuf, "'axis.left.si-units' needs 'axis.left.scale' log: it is for the "
                                "labels of a logarithmic axis, and the ones of the other have "
                                "their prefixes always");
            return -1;
        }
    }
    if (im->unitsexponent != 9999) {
        key = "axis.left.exponent";
        if (log) {
            together = "'axis.left.scale' log";
            reason = "the labels of a logarithmic axis have no prefix";
        } else if (time) {
            together = "a formatter of time";
            reason = "the labels of the axis are times, without prefixes";
        }
    }
    if ((together == NULL) && grid_step && log) {
        key = "axis.left.grid";
        together = "'axis.left.scale' log";
        reason = "a logarithmic axis has its own lines";
    }

    /* the alternative scales are one or the other: with two of them only one was used,
     * the first one of this list, and there was no error. They are for the limits that
     * are made round: the ones of a logarithmic axis, of a grid and the rigid ones are
     * not. */
    static const struct {
        unsigned int flag;
        const char *key;
    } scales[] = {
        {GRAPH_ALTAUTOSCALE, "alt-autoscale"}, {GRAPH_ALTAUTOSCALE_MIN, "alt-autoscale-min"},
        {GRAPH_ALTAUTOSCALE_MAX, "alt-autoscale-max"},
    };
    const char *scale = NULL;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(scales); i++) {
        if ((im->extra_flags & scales[i].flag) == 0)
            continue;
        if (scale != NULL) {
            graph_error(errbuf, "'%s' and '%s' can not be together: 'alt-autoscale' is the "
                                "margin at both limits of the axis, and the others at one "
                                "of them", scale, scales[i].key);
            return -1;
        }
        scale = scales[i].key;
    }
    char scale_key[64] = "";
    if ((together == NULL) && (scale != NULL)) {
        ssnprintf(scale_key, sizeof(scale_key), "axis.left.%s", scale);
        key = scale_key;
        reason = "it is a margin for the limits of the values, and the axis has not them";
        if (log)
            together = "'axis.left.scale' log";
        else if (grid_step)
            together = "'axis.left.grid'";
        else if (im->rigid && !im->allow_shrink)
            together = "'axis.left.rigid' without 'axis.left.allow-shrink'";
    }
    if ((together == NULL) && (im->extra_flags & GRAPH_ALTYGRID)) {
        key = "axis.left.alt-grid";
        reason = "it is other way to place the lines of the grid, and the axis has not them";
        if (log)
            together = "'axis.left.scale' log";
        else if (grid_step || !im->draw_y_grid)
            together = "'axis.left.grid'";
    }
    if (together != NULL) {
        graph_error(errbuf, "'%s' can not be together with %s: %s", key, together, reason);
        return -1;
    }

    if (im->allow_shrink && !im->rigid) {
        graph_error(errbuf, "'axis.left.allow-shrink' needs 'axis.left.rigid': it is for the "
                            "limits that are not made wider for the values");
        return -1;
    }

    /* the values of a formatter of time are times, in seconds or in milliseconds */
    const struct {
        const char *axis;
        enum value_formatter_en formatter;
        const char *unit;
        bool text;
        int prefixes;
    } times[] = {
        {"left", im->primary_axis_formatter, def->unit, def->unit_text, def->unit_prefixes},
        {"right", im->second_axis_formatter, def->right_unit, def->right_unit_text,
         def->right_unit_prefixes},
    };
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(times); i++) {
        if ((times[i].formatter == VALUE_FORMATTER_NUMERIC) ||
            unit_of_time(times[i].unit, times[i].text, times[i].prefixes))
            continue;
        graph_error(errbuf, "the unit of the %s axis can not be together with its formatter "
                            "'%s': the values are times, and their unit is seconds, "
                            "milliseconds or none", times[i].axis,
                            formatter_name(times[i].formatter));
        return -1;
    }
    return 0;
}

/* The checks of skip are not done */
static int graph_def_check_c(graph_def_t *def, unsigned int skip, char *errbuf)
{
    graph_image_t *im = &def->im;
    const struct {
        const char *name;
        enum value_formatter_en formatter;
        const char *format;
        unsigned int check;
    } axes[] = {
        {"left", im->primary_axis_formatter, im->primary_axis_format, CHECK_LEFT_FORMAT},
        {"right", im->second_axis_formatter, im->second_axis_format, CHECK_RIGHT_FORMAT},
    };

    for (size_t i = 0; i < STATIC_ARRAY_SIZE(axes); i++) {
        if (!check(skip, axes[i].check) || (axes[i].format == NULL) ||
            (axes[i].format[0] == '\0'))
            continue;
        /* the one of a timestamp is of strftime, that takes any text: what is not one
         * of its conversions is written as it is */
        char label[512];
        bool valid = true;
        const char *hint = "";
        if (axes[i].formatter == VALUE_FORMATTER_NUMERIC) {
            valid = format_is_valid(axes[i].format, 64);
        } else if (axes[i].formatter == VALUE_FORMATTER_DURATION) {
            valid = graph_strfduration(label, sizeof(label), axes[i].format, 90061001.0) >= 0;
        } else {
            valid = strftime_format_is_valid(axes[i].format);
            hint = ": with the formatter timestamp it is one of strftime, as %H:%M";
        }
        if (!valid) {
            graph_error(errbuf, "invalid format '%.200s' of the %s axis%s", axes[i].format,
                                axes[i].name, hint);
            return -1;
        }
    }

    if ((def->type == GRAPH_TYPE_HEATMAP) && (check_heatmap(def, skip, errbuf) != 0))
        return -1;

    if ((def->type == GRAPH_TYPE_STATE_TIMELINE) && (check_state(def, skip, errbuf) != 0))
        return -1;

    if (def->elems_num == 0) {
        graph_error(errbuf, "there is nothing to draw");
        return -1;
    }

    if (check(skip, CHECK_MIN | CHECK_MAX) && isfinite(im->minval_set) &&
        isfinite(im->maxval_set) && (im->minval_set >= im->maxval_set)) {
        graph_error(errbuf, "the lower limit, %g, is not less than the upper one, %g",
                            im->minval_set, im->maxval_set);
        return -1;
    }

    /* the heatmap checks its own axis: with names in the rows it is not logarithmic */
    if (check(skip, CHECK_LOG | CHECK_MIN | CHECK_MAX) && (def->type != GRAPH_TYPE_HEATMAP) &&
        im->logarithmic && ((im->minval_set <= 0) || (im->maxval_set <= 0))) {
        graph_error(errbuf, "with a logarithmic axis the limits have to be more than zero");
        return -1;
    }

    if (check_x_grid(def, errbuf) != 0)
        return -1;

    /* The elements of a stack are in the same axis: the values of the right one are
     * drawn where they are in the left one, and they are not added to the ones of it. */
    bool right_elems = false;
    for (size_t i = 0; i < def->elems_num; i++) {
        const graph_elem_t *elem = &def->elems[i];
        right_elems = right_elems || elem->right;
        for (size_t j = 0; (elem->stack != NULL) && (j < i); j++) {
            const graph_elem_t *other = &def->elems[j];
            if ((other->stack != NULL) && (strcmp(other->stack, elem->stack) == 0) &&
                (other->right != elem->right)) {
                graph_error(errbuf, "the elements %zu and %zu of draw are in the stack '%.100s' "
                                    "and in different axes: a stack is of one axis", j + 1, i + 1,
                                    elem->stack);
                return -1;
            }
        }
    }

    /* The factor that was the one of the values is not one that was set: it is made
     * again, or there is none if there are no elements in the right axis now */
    if (im->second_axis_auto) {
        im->second_axis_scale = 0;
        im->second_axis_auto = 0;
    }
    /* Any of its options shows the right axis, that is as the left one without a factor.
     * With only a format or a formatter they did nothing. With elements in it and
     * without a factor it is the one of their values: graph_data_proc. */
    if ((im->second_axis_scale == 0) && right_elems) {
        im->second_axis_scale = 1;
        im->second_axis_auto = 1;
    } else if ((im->second_axis_scale == 0) &&
               ((im->second_axis_shift != 0) || (im->second_axis_legend != NULL) ||
                ((im->second_axis_format != NULL) && (im->second_axis_format[0] != '\0')) ||
                (im->second_axis_formatter != VALUE_FORMATTER_NUMERIC) ||
                (def->right_unit != NULL) ||
                (def->right_unit_prefixes != GRAPH_UNIT_PREFIXES_UNSET)))
        im->second_axis_scale = 1;

    apply_unit(def);

    /* with their units: the ones that have prefixes, and the ones of time */
    if (check(skip, CHECK_AXIS) && (check_axes(def, errbuf) != 0))
        return -1;

    return 0;
}


int graph_def_check(graph_def_t *def, char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_def_check_c(def, 0, errbuf);
    graph_locale_leave(old);
    return result;
}

/*
 * Parameters in the values of the template
 */

/* A string of MQL, with its quotes. It returns -1 without memory. */
static int put_quoted(strbuf_t *buf, const char *value, bool regex)
{
    int status = 0;
    for (; *value != '\0'; value++) {
        if (regex && (strchr("\\.[]{}()*+?^$|", *value) != NULL))
            status |= strbuf_putstr(buf, "\\\\"); /* a backslash in a string of MQL */
        switch (*value) {
        case '"':
            status |= strbuf_putstr(buf, "\\\"");
            break;
        case '\\':
            status |= strbuf_putstr(buf, "\\\\");
            break;
        case '\n':
            status |= strbuf_putstr(buf, "\\n");
            break;
        case '\r':
            status |= strbuf_putstr(buf, "\\r");
            break;
        case '\t':
            status |= strbuf_putstr(buf, "\\t");
            break;
        default:
            status |= strbuf_putchar(buf, *value);
            break;
        }
    }
    return status != 0 ? -1 : 0;
}

/* Numbers, durations and names can not change the meaning of a query */
static bool is_plain(const char *value)
{
    if (value[0] == '\0')
        return false;
    if (value[strspn(value, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:")]
        == '\0')
        return true;
    double number = 0;
    return (value[strspn(value, "0123456789.eE+-")] == '\0') && (parse_real(value, &number) == 0);
}

/* What put_param returns without memory, without a message */
#define GRAPH_NO_MEMORY (-3)

/* Where the text of a template is, for its parameters */
typedef enum {
    SCALAR_RAW,     /* the parameters are not replaced */
    SCALAR_TEXT,
    SCALAR_QUERY,
    SCALAR_LEGEND,  /* of an element with series: it can have {{label}} */
    SCALAR_KEY      /* of a map, as colors: a parameter has only one value */
} scalar_kind_t;

/* In a legend with {{label}} a value can not add others: its { are \{, and its \ are \\
 * for one at its end not to escape the { of a {{label}} after it */
static int put_legend_text(strbuf_t *buf, const char *value)
{
    int status = 0;
    for (; *value != '\0'; value++) {
        if ((*value == '{') || (*value == '\\'))
            status |= strbuf_putchar(buf, '\\');
        status |= strbuf_putchar(buf, *value);
    }
    return status != 0 ? -1 : 0;
}

static int put_param(strbuf_t *buf, const graph_param_t *param, const char *modifier,
                     scalar_kind_t kind, char quote, char *errbuf)
{
    const graph_strings_t *values = &param->values;
    bool query = kind == SCALAR_QUERY;
    bool legend = kind == SCALAR_LEGEND;
    int put = 0;    /* not 0: without memory */

    /* a key is of one value: the colors of several are several keys */
    if ((kind == SCALAR_KEY) && (values->num > 1)) {
        graph_error(errbuf, "'%s' has several values, and a key has only one", param->name);
        return -2;
    }

    if (modifier[0] == '\0') {
        for (size_t i = 0; i < values->num; i++) {
            if (query && (values->num > 1)) {
                graph_error(errbuf, "'%s' has several values, that in a query are a list: use "
                                    "${%s:quotelist}%s", param->name, param->name,
                                    quote != '\0' ? " without the quotes around it" : "");
                return -2;
            }
            if (query && !is_plain(values->ptr[i])) {
                graph_error(errbuf, "the value '%.100s' of '%s' in a query needs quotes: use ${%s:quote}%s",
                                    values->ptr[i], param->name, param->name,
                                    quote != '\0' ? " without the quotes around it" : "");
                return -2;
            }
            if (i > 0)
                put |= strbuf_putstr(buf, ", ");
            if (legend)
                put |= put_legend_text(buf, values->ptr[i]);
            else
                put |= strbuf_putstr(buf, values->ptr[i]);
        }
        return put != 0 ? GRAPH_NO_MEMORY : 0;
    }

    bool regex = strcmp(modifier, "regex") == 0;
    bool list = strcmp(modifier, "quotelist") == 0;
    if (!regex && !list && (strcmp(modifier, "quote") != 0)) {
        graph_error(errbuf, "unknown '%s' in '${%s:%s}': it can be quote, quotelist or regex",
                            modifier, param->name, modifier);
        return -1;
    }
    /* out of a query the value is text: the quotes of MQL would be seen */
    if (!query) {
        graph_error(errbuf, "'${%s:%s}' is only for queries: out of them use ${%s}", param->name,
                            modifier, param->name);
        return -1;
    }
    if (quote != '\0') {
        graph_error(errbuf, "'${%s:%s}' puts the quotes, it can not be inside others", param->name,
                            modifier);
        return -1;
    }
    if (!regex && !list && (values->num > 1)) {
        graph_error(errbuf, "'${%s:quote}' is a string and '%s' has several values: use "
                            "${%s:quotelist} for a list of them", param->name, param->name, param->name);
        return -2;
    }

    /* "a", ("a","b") or, as a regular expression, "a|b". The list is also with one
     * value, ("a"), as the one of a selector of several values. */
    if (list)
        put |= strbuf_putchar(buf, '(');
    put |= strbuf_putchar(buf, '"');
    for (size_t i = 0; i < values->num; i++) {
        if (i > 0)
            put |= strbuf_putstr(buf, regex ? "|" : "\",\"");
        put |= put_quoted(buf, values->ptr[i], regex);
    }
    put |= strbuf_putchar(buf, '"');
    if (list)
        put |= strbuf_putchar(buf, ')');
    return put != 0 ? GRAPH_NO_MEMORY : 0;
}

/* The text that is being made fits with the ones that the request already has: 0, or -2
 * with a message if they are more than the ones of a graph. It is checked also when the
 * text ends: what is after its last parameter was not, and once over the limit the size
 * that was left wrapped around and there was none. */
static int check_expanded(size_t expanded, size_t len, char *errbuf)
{
    if ((expanded <= GRAPH_EXPANDED_MAX_SIZE) && (len <= GRAPH_EXPANDED_MAX_SIZE - expanded))
        return 0;
    graph_error(errbuf, "the texts with the values of the parameters have more than "
                        "%d bytes", GRAPH_EXPANDED_MAX_SIZE);
    return -2;
}

/* Replace the ${name}, ${name:quote}, ${name:quotelist} and ${name:regex} of the text
 * with the values
 * of the params, $${ is a ${ that is not replaced. In a query they are not replaced
 * in the comments, from a # that is not in a string to the end of the line. In a
 * legend of series the values do not have {{label}}, that is of the template. */
static int expand(strbuf_t *buf, const char *text, const graph_params_t *params,
                  scalar_kind_t kind, size_t *replaced, size_t *expanded, char *errbuf)
{
    bool query = kind == SCALAR_QUERY;
    char quote = '\0'; /* of the string of MQL where the text is */
    int put = 0;        /* not 0: without memory */
    size_t count = 0;   /* parameters that were replaced */

    strbuf_reset(buf);

    while (*text != '\0') {
        if (query && (quote == '\0') && (*text == '#')) {
            /* a comment of MQL: its quotes do not start a string */
            size_t len = strcspn(text, "\n");
            put |= strbuf_putstrn(buf, text, len);
            text += len;
            continue;
        }
        if (strncmp(text, "$${", 3) == 0) {
            put |= strbuf_putstr(buf, "${");
            text += 3;
            continue;
        }
        if (strncmp(text, "${", 2) != 0) {
            if (query && (quote == '\0') && (strchr("\"'`", *text) != NULL)) {
                quote = *text;
            } else if (quote != '\0') {
                if ((*text == '\\') && (quote != '`') && (text[1] != '\0'))
                    put |= strbuf_putchar(buf, *text++);
                else if (*text == quote)
                    quote = '\0';
            }
            put |= strbuf_putchar(buf, *text++);
            continue;
        }

        const char *name = text + 2;
        size_t len = strcspn(name, "}");
        char key[64];
        if ((name[len] != '}') || (len == 0) || (len >= sizeof(key))) {
            graph_error(errbuf, "invalid parameter in '%.100s'", text);
            return -1;
        }
        sstrnncpy(key, sizeof(key), name, len);
        char *modifier = strchr(key, ':');
        if (modifier != NULL) {
            *modifier++ = '\0';
            if (modifier[0] == '\0') {
                graph_error(errbuf, "'${%s:}' has no modifier after the ':': it can be quote, "
                                    "quotelist or regex", key);
                return -1;
            }
        }

        const graph_param_t *param = NULL;
        for (size_t i = 0; (param == NULL) && (i < params->num); i++) {
            if (strcmp(params->ptr[i].name, key) == 0)
                param = &params->ptr[i];
        }
        if (param == NULL) {
            graph_error(errbuf, "unknown parameter '${%s}': it is not in 'params'", key);
            return -1;
        }
        /* -2: the values of the parameter are not valid there, other ones can be */
        int status = put_param(buf, param, modifier != NULL ? modifier : "", kind, quote, errbuf);
        if (status == GRAPH_NO_MEMORY)
            put = -1;
        else if (status != 0)
            return status;
        /* it depends on the values: other ones can fit */
        status = check_expanded(*expanded, strbuf_len(buf), errbuf);
        if (status != 0)
            return status;
        count++;
        text = name + len + 1;
    }

    if (put != 0) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    if (count > 0) {
        /* with what is after the last parameter */
        int status = check_expanded(*expanded, strbuf_len(buf), errbuf);
        if (status != 0)
            return status;
        *expanded += strbuf_len(buf);
    }
    if (replaced != NULL)
        *replaced += count;
    return 0;
}

/*
 * Templates
 */

typedef struct {
    graph_def_t *def;
    strbuf_t buf;
    char *errbuf;
    /* A template that is loaded is checked with the default values of its parameters,
     * or with 1 if they have none: what is not valid with a value of a parameter is
     * checked again in every request, with the values that it has. */
    bool load;
    bool expanded;          /* the value that is applied has some parameter */
    size_t expanded_size;   /* bytes of the texts with parameters, with their values */
    unsigned int unchecked; /* the checks of graph_def_check that read values with them */
} graph_parser_t;

/* An error of a value that has parameters is not one of the template that is loaded */
static int deferred(graph_parser_t *parser, int status)
{
    if ((status != 0) && parser->load && parser->expanded) {
        parser->errbuf[0] = '\0';
        return 0;
    }
    return status;
}

static void error_prefix(char *errbuf, const char *prefix)
{
    char msg[GRAPH_ERROR_SIZE];
    sstrncpy(msg, errbuf, sizeof(msg));
    snprintf(errbuf, GRAPH_ERROR_SIZE, "%.200s: %.800s", prefix, msg);
}


/* The text of a scalar, valid until the next call */
static const char *scalar(graph_parser_t *parser, const xson_value_t *value, scalar_kind_t kind)
{
    char *errbuf = parser->errbuf;
    strbuf_t *buf = &parser->buf;

    strbuf_reset(buf);

    switch (value->type) {
    case XSON_TYPE_STRING:
        if (kind == SCALAR_RAW) {
            if (strbuf_putstr(buf, value->string) != 0)
                goto nomem;
        } else {
            size_t replaced = 0;
            int status = expand(buf, value->string, &parser->def->params, kind, &replaced,
                                &parser->expanded_size, errbuf);
            /* in a template that is loaded the values that are not valid there are of the
             * defaults: the ones of the requests are checked again */
            if ((status == -2) && parser->load) {
                strbuf_reset(buf);
                if (strbuf_putstr(buf, "1") != 0)
                    goto nomem;
                errbuf[0] = '\0';
                replaced = 1;
                status = 0;
            }
            if (status != 0)
                return NULL;
            if (replaced > 0)
                parser->expanded = true;
        }
        break;
    case XSON_TYPE_NUMBER:
        /* the shortest text that is the same number: 0.1 and not 0.10000000000000001,
         * but all the digits of one that has more than 15 */
        if (strbuf_printf(buf, "%.15g", value->number) != 0)
            goto nomem;
        if (strtod(buf->ptr, NULL) != value->number) {
            strbuf_reset(buf);
            if (strbuf_printf(buf, "%.17g", value->number) != 0)
                goto nomem;
        }
        break;
    case XSON_TYPE_TRUE:
        if (strbuf_putstr(buf, "true") != 0)
            goto nomem;
        break;
    case XSON_TYPE_FALSE:
        if (strbuf_putstr(buf, "false") != 0)
            goto nomem;
        break;
    case XSON_TYPE_NULL:
        /* only a parameter can be without value: an option with null is not empty */
        if (kind != SCALAR_RAW) {
            graph_error(errbuf, "it has no value");
            return NULL;
        }
        break;
    case XSON_TYPE_OBJECT:
    case XSON_TYPE_ARRAY:
        graph_error(errbuf, "it has to be a single value");
        return NULL;
    }

    return buf->ptr != NULL ? buf->ptr : "";
nomem:
    graph_error(errbuf, "out of memory");
    return NULL;
}

/* A scalar or a list of them, joined with spaces */
static const char *scalar_list(graph_parser_t *parser, const xson_value_t *value)
{
    if (value->type != XSON_TYPE_ARRAY)
        return scalar(parser, value, SCALAR_TEXT);

    strbuf_t list = STRBUF_CREATE;
    int put = 0;
    for (size_t i = 0; i < value->array.len; i++) {
        const char *str = scalar(parser, &value->array.values[i], SCALAR_TEXT);
        if (str == NULL) {
            strbuf_destroy(&list);
            return NULL;
        }
        if (i > 0)
            put |= strbuf_putchar(&list, ' ');
        put |= strbuf_putstr(&list, str);
    }
    strbuf_reset(&parser->buf);
    if (list.ptr != NULL)
        put |= strbuf_putstr(&parser->buf, list.ptr);
    strbuf_destroy(&list);
    if (put != 0) {
        graph_error(parser->errbuf, "out of memory");
        return NULL;
    }

    return parser->buf.ptr != NULL ? parser->buf.ptr : "";
}

static int key_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* A key that is twice in a map, or NULL. The maps of a template are small, and the
 * keys are compared in order; a big one, that is not of a template, is sorted. */
static const char *repeated_key(const xson_value_t *node, bool *nomem)
{
    size_t len = node->object.len;
    if (len <= 32) {
        for (size_t i = 0; i < len; i++) {
            for (size_t j = 0; j < i; j++) {
                if (strcmp(node->object.keyval[j].key, node->object.keyval[i].key) == 0)
                    return node->object.keyval[i].key;
            }
        }
        return NULL;
    }

    const char **keys = malloc(sizeof(*keys) * len);
    if (keys == NULL) {
        *nomem = true;
        return NULL;
    }
    for (size_t i = 0; i < len; i++)
        keys[i] = node->object.keyval[i].key;
    qsort(keys, len, sizeof(*keys), key_cmp);
    const char *found = NULL;
    for (size_t i = 1; (found == NULL) && (i < len); i++) {
        if (strcmp(keys[i - 1], keys[i]) == 0)
            found = keys[i];
    }
    free(keys);
    return found;
}

/* A repeated key is not an error of the parsers: one of them would be ignored */
static int check_repeated(const xson_value_t *node, const char *path, char *errbuf)
{
    char child[GRAPH_KEY_SIZE];

    if (node->type == XSON_TYPE_ARRAY) {
        for (size_t i = 0; i < node->array.len; i++) {
            ssnprintf(child, sizeof(child), "%s[%zu]", path, i + 1);
            if (check_repeated(&node->array.values[i], child, errbuf) != 0)
                return -1;
        }
        return 0;
    }

    if (node->type != XSON_TYPE_OBJECT)
        return 0;

    bool nomem = false;
    const char *repeated = repeated_key(node, &nomem);
    if (nomem) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    if (repeated != NULL) {
        graph_error(errbuf, "the key '%.100s' is repeated%s%s", repeated, path[0] != '\0' ? " in " : "",
                            path);
        return -1;
    }

    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        ssnprintf(child, sizeof(child), "%s%s%s", path, path[0] != '\0' ? "." : "", kv->key);
        if (check_repeated(&kv->value, child, errbuf) != 0)
            return -1;
    }

    return 0;
}

/* The default values of a parameter: a value, a list of them or nothing */
static int parse_param_defaults(graph_parser_t *parser, graph_param_t *param,
                                const xson_value_t *node)
{
    char *errbuf = parser->errbuf;

    if (node->type == XSON_TYPE_OBJECT) {
        graph_error(errbuf, "it has to be a default value, a list of them or nothing");
        return -1;
    }

    bool array = node->type == XSON_TYPE_ARRAY;
    size_t num = array ? node->array.len : 1;
    for (size_t i = 0; i < num; i++) {
        const char *str = scalar(parser, array ? &node->array.values[i] : node, SCALAR_RAW);
        if (str == NULL)
            return -1;
        if (str[0] == '\0') {
            if (!array)
                break;
            graph_error(errbuf, "it has an empty value");
            return -1;
        }
        if (strlen(str) > GRAPH_PARAM_VALUE_MAX_SIZE) {
            graph_error(errbuf, "it has a value of more than %d bytes",
                        GRAPH_PARAM_VALUE_MAX_SIZE);
            return -1;
        }
        int status = strings_add(&param->values, str, strlen(str));
        if (status != 0) {
            if (status == -2)
                graph_error(errbuf, "it has more than %d values", GRAPH_PARAM_VALUES_MAX);
            else
                graph_error(errbuf, "out of memory");
            return -1;
        }
    }

    return 0;
}

/* Read the names and the default values of the parameters */
static int parse_params_defaults(graph_parser_t *parser, const xson_value_t *node,
                                 graph_params_t *params)
{
    char *errbuf = parser->errbuf;

    graph_params_reset(params);
    if ((node == NULL) || (node->type == XSON_TYPE_NULL))
        return 0;
    if (node->type != XSON_TYPE_OBJECT) {
        graph_error(errbuf, "'params' has to be a map of names to default values");
        return -1;
    }
    if (node->object.len == 0)
        return 0;
    if (node->object.len > GRAPH_PARAMS_MAX) {
        graph_error(errbuf, "'params' has more than %d parameters", GRAPH_PARAMS_MAX);
        return -1;
    }

    params->ptr = calloc(node->object.len, sizeof(*params->ptr));
    if (params->ptr == NULL) {
        graph_error(errbuf, "out of memory");
        return -1;
    }

    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        if ((kv->key[0] == '\0') || (strlen(kv->key) > 32) || (strpbrk(kv->key, ":}{$=") != NULL)) {
            graph_error(errbuf, "invalid name '%.100s' of a parameter", kv->key);
            return -1;
        }

        graph_param_t *param = &params->ptr[params->num];
        param->name = strdup(kv->key);
        if (param->name == NULL) {
            graph_error(errbuf, "out of memory");
            return -1;
        }
        params->num++;
        if (parse_param_defaults(parser, param, &kv->value) != 0) {
            error_prefix(errbuf, param->name);
            return -1;
        }
    }

    return 0;
}

/* A copy of the parameters of the template, with their default values */
static int params_copy(graph_params_t *dst, const graph_params_t *src)
{
    graph_params_reset(dst);
    if (src->num == 0)
        return 0;
    dst->ptr = calloc(src->num, sizeof(*dst->ptr));
    if (dst->ptr == NULL)
        return -1;
    for (size_t i = 0; i < src->num; i++) {
        graph_param_t *param = &dst->ptr[dst->num++];
        param->name = strdup(src->ptr[i].name);
        if (param->name == NULL)
            return -1;
        for (size_t j = 0; j < src->ptr[i].values.num; j++) {
            const char *value = src->ptr[i].values.ptr[j];
            if (strings_add(&param->values, value, strlen(value)) != 0)
                return -1;
        }
    }
    return 0;
}

/* The values given replace the default ones: a parameter can be several times */
static int params_apply(graph_params_t *params, const graph_pairs_t *values, char *errbuf)
{
    for (size_t i = 0; i < values->num; i++) {
        bool found = false;
        for (size_t j = 0; !found && (j < params->num); j++)
            found = strcmp(params->ptr[j].name, values->ptr[i].key) == 0;
        if (!found) {
            graph_error(errbuf, "the template has no parameter '%.200s'", values->ptr[i].key);
            return -1;
        }
    }

    size_t missing = 0;
    for (size_t i = 0; i < params->num; i++) {
        graph_param_t *param = &params->ptr[i];
        bool given = false;
        for (size_t j = 0; j < values->num; j++) {
            const char *value = values->ptr[j].value;
            if (strcmp(values->ptr[j].key, param->name) != 0)
                continue;
            if (!given)
                strings_reset(&param->values);
            given = true;
            if (value[0] == '\0') {
                graph_error(errbuf, "the parameter '%s' is empty", param->name);
                return -1;
            }
            if (strlen(value) > GRAPH_PARAM_VALUE_MAX_SIZE) {
                graph_error(errbuf, "a value of the parameter '%s' has more than %d bytes",
                            param->name, GRAPH_PARAM_VALUE_MAX_SIZE);
                return -1;
            }
            int status = strings_add(&param->values, value, strlen(value));
            if (status != 0) {
                if (status == -2)
                    graph_error(errbuf, "the parameter '%s' has more than %d values", param->name,
                                GRAPH_PARAM_VALUES_MAX);
                else
                    graph_error(errbuf, "out of memory");
                return -1;
            }
        }
        if (param->values.num == 0)
            missing++;
    }

    if (missing > 0) {
        int pos = graph_error(errbuf, "the template needs a value of:");
        for (size_t i = 0; (i < params->num) && (pos < GRAPH_ERROR_SIZE); i++) {
            if (params->ptr[i].values.num == 0)
                pos += snprintf(errbuf + pos, GRAPH_ERROR_SIZE - pos, " %s", params->ptr[i].name);
        }
        return -1;
    }

    return 0;
}

static int parse_colors(graph_parser_t *parser, const xson_value_t *node, graph_pairs_t *colors)
{
    char *errbuf = parser->errbuf;

    if (node->type != XSON_TYPE_OBJECT) {
        graph_error(errbuf, "'colors' has to be a map of legends, or of LABEL=VALUE, to colors");
        return -1;
    }

    /* The keys have parameters, as the values: the key is expanded in its own
     * buffer, as scalar() writes in the one of the parser */
    if (node->object.len > GRAPH_COLORS_MAX) {
        graph_error(errbuf, "'colors' has more than %d keys", GRAPH_COLORS_MAX);
        return -1;
    }

    strbuf_t key = STRBUF_CREATE;
    int status = 0;
    bool with_params = false;   /* some key that is in the map had parameters */
    for (size_t i = 0; (status == 0) && (i < node->object.len); i++) {
        const xson_keyval_t *entry = &node->object.keyval[i];
        size_t replaced = 0;
        parser->expanded = false;
        status = expand(&key, entry->key, &parser->def->params, SCALAR_KEY, &replaced,
                        &parser->expanded_size, errbuf);
        if ((status == -2) && parser->load) {
            strbuf_reset(&key);
            if (strbuf_putstr(&key, "1") != 0) {
                graph_error(errbuf, "out of memory");
                status = -1;
                break;
            }
            errbuf[0] = '\0';
            replaced = 1;
            status = 0;
        }
        if (status != 0) {
            status = -1;
            break;
        }
        if (replaced > 0)
            parser->expanded = true;
        const char *name = key.ptr != NULL ? key.ptr : "";
        if (name[0] == '\0') {
            graph_error(errbuf, "the key '%.100s' of colors is empty", entry->key);
            status = -1;
            break;
        }
        /* the value of a label can be the one of a parameter. The keys of a state
         * timeline are the names of its states, with any text. */
        if ((parser->def->type != GRAPH_TYPE_STATE_TIMELINE) &&
            (check_color_key(name, errbuf) != 0)) {
            status = deferred(parser, -1);
            if (status != 0)
                break;
            continue;
        }
        /* two keys can be the same one with the values of the parameters: the one that
         * has them can be this one or the one that is in the map, with any order */
        if (graph_pairs_get(colors, name) != NULL) {
            graph_error(errbuf, "the key '%.100s' is repeated in colors", name);
            if (parser->load && with_params) {
                errbuf[0] = '\0';
                continue;
            }
            status = deferred(parser, -1);
            if (status != 0)
                break;
            continue;
        }

        const char *value = scalar(parser, &entry->value, SCALAR_TEXT);
        if (value == NULL) {
            error_prefix(errbuf, name);
            status = -1;
            break;
        }
        status = check_color(value, errbuf);
        if (status != 0) {
            if (status == -1)
                graph_error(errbuf, "invalid color '%.100s'", value);
            error_prefix(errbuf, name);
            status = deferred(parser, -1);
            if (status != 0)
                break;
            continue;
        }
        if (graph_pairs_set(colors, name, value) != 0) {
            graph_error(errbuf, "out of memory");
            status = -1;
        }
        /* scalar() sets it again with the parameters of the value */
        with_params = with_params || (replaced > 0);
    }
    strbuf_destroy(&key);

    return status;
}

/* A band is a map with min and max, or MIN:MAX */
static const char *parse_band(graph_parser_t *parser, const xson_value_t *node)
{
    char *errbuf = parser->errbuf;

    if (node->type != XSON_TYPE_OBJECT)
        return scalar(parser, node, SCALAR_TEXT);

    /* scalar() writes in parser->buf: the limits are kept in other buffer */
    strbuf_t limits[2] = {STRBUF_CREATE, STRBUF_CREATE};
    const char *result = NULL;
    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        bool max = strcmp(kv->key, "max") == 0;
        if (!max && (strcmp(kv->key, "min") != 0)) {
            graph_error(errbuf, "unknown key '%.200s' of 'band': it can be min or max", kv->key);
            goto out;
        }
        const char *value = scalar(parser, &kv->value, SCALAR_TEXT);
        if (value == NULL)
            goto out;
        strbuf_reset(&limits[max]);
        if (strbuf_putstr(&limits[max], value) != 0) {
            graph_error(errbuf, "out of memory");
            goto out;
        }
    }

    strbuf_reset(&parser->buf);
    if ((strbuf_printf(&parser->buf, "%s:%s", limits[0].ptr != NULL ? limits[0].ptr : "",
                       limits[1].ptr != NULL ? limits[1].ptr : "") != 0) ||
        (parser->buf.ptr == NULL)) {
        graph_error(errbuf, "out of memory");
        goto out;
    }
    result = parser->buf.ptr;
out:
    strbuf_destroy(&limits[0]);
    strbuf_destroy(&limits[1]);
    return result;
}

/* A value that is valid in an element of the type */
static const char *elem_placeholder(const char *type)
{
    static const char *const placeholders[] = {
        [GRAPH_ELEM_LINE] = "1",
        [GRAPH_ELEM_AREA] = "1",
        [GRAPH_ELEM_TICK] = "1",
        [GRAPH_ELEM_BAND] = "0:1",
        [GRAPH_ELEM_HRULE] = "0",
        [GRAPH_ELEM_VRULE] = "now",
        [GRAPH_ELEM_COMMENT] = "-",
    };
    const graph_elem_option_t *option = elem_option_find(graph_elem_types, type);
    return placeholders[option - graph_elem_types];
}

static int parse_elem(graph_parser_t *parser, const xson_value_t *node)
{
    char *errbuf = parser->errbuf;

    if (node->type != XSON_TYPE_OBJECT) {
        graph_error(errbuf, "it has to be a map, like 'line: QUERY'");
        return -1;
    }

    /* the type can be in any position */
    graph_elem_t *elem = NULL;
    const char *type = NULL;
    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        if (elem_option_find(graph_elem_types, kv->key) == NULL)
            continue;
        if (type != NULL) {
            graph_error(errbuf, "it has '%s' and '%s', only one is possible", type, kv->key);
            return -1;
        }
        type = kv->key;

        bool query = (strcmp(type, "line") == 0) || (strcmp(type, "area") == 0) ||
                     (strcmp(type, "tick") == 0);
        parser->expanded = false;
        const char *value = strcmp(type, "band") == 0
                          ? parse_band(parser, &kv->value)
                          : scalar(parser, &kv->value, query ? SCALAR_QUERY : SCALAR_TEXT);
        if (value == NULL) {
            error_prefix(errbuf, type);
            return -1;
        }
        elem = graph_def_elem_append_c(parser->def, type, value, errbuf);
        /* an element whose value has parameters is checked in the requests: in a
         * template that is loaded it has one that is valid, for its options to be
         * checked */
        if ((elem == NULL) && (deferred(parser, -1) == 0))
            elem = graph_def_elem_append_c(parser->def, type, elem_placeholder(type), errbuf);
        if (elem == NULL)
            return -1;
    }

    if (elem == NULL) {
        graph_error(errbuf, "it has no line, area, tick, band, hrule, vrule or comment");
        return -1;
    }

    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        if (elem_option_find(graph_elem_types, kv->key) != NULL)
            continue;

        if (strcmp(kv->key, "colors") == 0) {
            if (!graph_elem_has_query(elem)) {
                graph_error(errbuf, "'%s' has no 'colors'", type);
                return -1;
            }
            if (parse_colors(parser, &kv->value, &elem->colors) != 0)
                return -1;
            continue;
        }

        /* an option that the element does not have is an error of the template, also
         * with a value that has parameters */
        const graph_elem_option_t *option = elem_option_find(graph_elem_options, kv->key);
        if (option == NULL) {
            graph_error(errbuf, "unknown option '%.200s'", kv->key);
            return -1;
        }
        if ((option->types & (1u << elem->type)) == 0) {
            graph_error(errbuf, "'%s' has no '%s'", graph_elem_types[elem->type].name, kv->key);
            return -1;
        }

        bool list = (strcmp(kv->key, "stats") == 0) || (strcmp(kv->key, "palette") == 0);
        bool legend = (strcmp(kv->key, "legend") == 0) && graph_elem_has_query(elem);
        parser->expanded = false;
        const char *value = list ? scalar_list(parser, &kv->value)
                                 : scalar(parser, &kv->value,
                                          legend ? SCALAR_LEGEND : SCALAR_TEXT);
        if (value == NULL) {
            error_prefix(errbuf, kv->key);
            return -1;
        }
        if (deferred(parser, graph_def_elem_set_c(elem, kv->key, value, errbuf)) != 0)
            return -1;
    }

    return 0;
}

static int parse_draw(graph_parser_t *parser, const xson_value_t *node)
{
    char *errbuf = parser->errbuf;

    if (node->type != XSON_TYPE_ARRAY) {
        graph_error(errbuf, "'draw' has to be a list");
        return -1;
    }
    if (node->array.len > GRAPH_ELEMS_MAX) {
        graph_error(errbuf, "'draw' has more than %d elements", GRAPH_ELEMS_MAX);
        return -1;
    }
    for (size_t i = 0; i < node->array.len; i++) {
        if (parse_elem(parser, &node->array.values[i]) != 0) {
            char prefix[48];
            ssnprintf(prefix, sizeof(prefix), "element %zu of draw", i + 1);
            error_prefix(errbuf, prefix);
            return -1;
        }
    }
    return 0;
}

/* theme.colors and theme.fonts are maps of the parts of the graph */
static int parse_theme_parts(graph_parser_t *parser, const xson_value_t *node, bool fonts)
{
    char *errbuf = parser->errbuf;

    if (node->type != XSON_TYPE_OBJECT) {
        graph_error(errbuf, "it has to be a map of the parts of the graph");
        return -1;
    }

    /* the default font is the one of all the parts: it is the first one,
     * whatever its position is */
    for (int round = 0; round < 2; round++) {
        for (size_t i = 0; i < node->object.len; i++) {
            const xson_keyval_t *kv = &node->object.keyval[i];
            if ((strcmp(kv->key, "default") == 0) != (round == 0))
                continue;
            parser->expanded = false;
            const char *value = scalar(parser, &kv->value, SCALAR_TEXT);
            if (value == NULL)
                return -1;
            int status = fonts ? set_font_part(parser->def, kv->key, value, errbuf)
                               : set_color_part(parser->def, kv->key, value, errbuf);
            if (status == -1)
                graph_error(errbuf, "invalid value '%.100s' of '%.100s'", value, kv->key);
            if (deferred(parser, status) != 0)
                return -1;
        }
    }

    return 0;
}

/* It is the key of an option */
static bool is_option_key(const char *key)
{
    for (const graph_option_t *option = graph_options; option->help != NULL; option++) {
        if ((option->key != NULL) && (strcmp(option->key, key) == 0))
            return true;
    }
    return false;
}

/* Some key starts with the path and a dot */
static bool is_group(const char *path)
{
    size_t len = strlen(path);
    for (const graph_option_t *option = graph_options; option->help != NULL; option++) {
        if ((option->key != NULL) && (strncmp(option->key, path, len) == 0) &&
            (option->key[len] == '.'))
            return true;
    }
    return false;
}

static const char *const graph_types[] = {
    "timeseries", "state-timeline", "heatmap", "dashboard"
};

/* The types that are drawn: the prefix of their keys and their name in the errors */
static const struct {
    graph_type_t type;
    const char *key;
    const char *name;
} type_names[] = {
    {GRAPH_TYPE_TIMESERIES,     "timeseries",     "a graph of time series"},
    {GRAPH_TYPE_HEATMAP,        "heatmap",        "a heatmap"},
    {GRAPH_TYPE_STATE_TIMELINE, "state-timeline", "a state timeline"},
};

/* The key, without the one of the type, is of that type of graph */
static bool type_has_key(size_t type, const char *name)
{
    char key[GRAPH_KEY_SIZE];
    ssnprintf(key, sizeof(key), "%s.%s", type_names[type].key, name);
    if (is_group(key) || is_option_key(key))
        return true;
    if (type_names[type].type == GRAPH_TYPE_HEATMAP)
        return false;
    return (strcmp(name, "colors") == 0) ||
           ((type_names[type].type == GRAPH_TYPE_TIMESERIES) && (strcmp(name, "draw") == 0));
}

/* A key that is not known: it can be of a type of graph, but out of it */
static void unknown_key(const graph_parser_t *parser, const char *name, const char *path)
{
    char *errbuf = parser->errbuf;
    size_t type = 0;
    while (type_names[type].type != parser->def->type)
        type++;

    size_t owner = type;
    if (!type_has_key(type, name)) {
        owner = 0;
        while ((owner < STATIC_ARRAY_SIZE(type_names)) && !type_has_key(owner, name))
            owner++;
    }

    if ((path[0] != '\0') || (owner == STATIC_ARRAY_SIZE(type_names)))
        graph_error(errbuf, "unknown key '%.100s'%s%s", name, path[0] != '\0' ? " in " : "", path);
    else if (owner == type)
        graph_error(errbuf, "'%s' has to be inside '%s'", name, type_names[type].key);
    else if ((parser->def->type == GRAPH_TYPE_HEATMAP) && (strcmp(name, "palette") == 0))
        graph_error(errbuf, "the palette of a heatmap is 'color.palette' inside 'heatmap'");
    else
        graph_error(errbuf, "'%s' is of '%s', %s has not it", name, type_names[owner].key,
                            type_names[type].name);
}

/* The names of the values of a gauge: a map of numbers to names */
static int parse_state_values(graph_parser_t *parser, const xson_value_t *node)
{
    if ((node->type != XSON_TYPE_OBJECT) || (node->object.len == 0)) {
        graph_error(parser->errbuf, "it has to be a map of values to names of states");
        return -1;
    }
    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        parser->expanded = false;
        const char *name = scalar(parser, &kv->value, SCALAR_TEXT);
        if (name == NULL) {
            error_prefix(parser->errbuf, kv->key);
            return -1;
        }
        if (deferred(parser, add_state_value(parser->def, kv->key, name, parser->errbuf)) != 0)
            return -1;
    }
    return 0;
}

/* The states in the order of the legend: a list, or only one */
static int parse_order(graph_parser_t *parser, const xson_value_t *node)
{
    bool list = node->type == XSON_TYPE_ARRAY;
    size_t num = list ? node->array.len : 1;

    for (size_t i = 0; i < num; i++) {
        const char *value = scalar(parser, list ? &node->array.values[i] : node, SCALAR_TEXT);
        if (value == NULL)
            return -1;
        int status = strings_add(&parser->def->state.order, value, strlen(value));
        if (status != 0) {
            graph_error(parser->errbuf, status == -2 ? "it has too many states" : "out of memory");
            return -1;
        }
    }
    return 0;
}

/* path is the one of the node: "", "timeseries", "timeseries.axis" ... */
static int parse_group(graph_parser_t *parser, const xson_value_t *node, const char *path)
{
    char *errbuf = parser->errbuf;

    if (node->type != XSON_TYPE_OBJECT) {
        graph_error(errbuf, "%s has to be a map", path[0] != '\0' ? path : "the template");
        return -1;
    }

    /* the last one would be the unit, whatever the other is */
    bool unit = false;
    bool unit_text = false;
    bool unit_prefixes = false;
    for (size_t i = 0; i < node->object.len; i++) {
        unit = unit || (strcmp(node->object.keyval[i].key, "unit") == 0);
        unit_text = unit_text || (strcmp(node->object.keyval[i].key, "unit-text") == 0);
        unit_prefixes = unit_prefixes ||
                        (strcmp(node->object.keyval[i].key, "unit-prefixes") == 0);
    }
    if (unit && unit_text) {
        graph_error(errbuf, "%s has 'unit' and 'unit-text': the unit is one of the list or a text",
                            path);
        return -1;
    }
    /* and the unit before the prefixes was an error, and after them it was not */
    if (unit && unit_prefixes) {
        graph_error(errbuf, "%s has 'unit' and 'unit-prefixes': a unit of the list has its "
                            "prefixes, the ones of 'unit-prefixes' are for 'unit-text'", path);
        return -1;
    }

    for (size_t i = 0; i < node->object.len; i++) {
        const xson_keyval_t *kv = &node->object.keyval[i];
        /* a key with dots would be another name of the one inside the maps, and then a
         * key could be twice */
        if (strchr(kv->key, '.') != NULL) {
            graph_error(errbuf, "unknown key '%.100s'%s%s: the keys inside others are in maps",
                                kv->key, path[0] != '\0' ? " in " : "", path);
            return -1;
        }
        char key[GRAPH_KEY_SIZE];
        ssnprintf(key, sizeof(key), "%s%s%s", path, path[0] != '\0' ? "." : "", kv->key);

        int status = 0;
        const graph_option_t *option = graph_options;
        while ((option->help != NULL) &&
               ((option->key == NULL) || (strcmp(option->key, key) != 0)))
            option++;

        /* a key that is a value or a map, as the grid of time, that is none or its
         * parts: the map is a group */
        if ((option->help != NULL) && (kv->value.type == XSON_TYPE_OBJECT) && is_group(key)) {
            status = parse_group(parser, &kv->value, key);
        } else if (option->help != NULL) {
            bool list = (kv->value.type == XSON_TYPE_ARRAY) &&
                        ((strcmp(key, TS "palette") == 0) || (strcmp(key, TS "legend.stats") == 0) ||
                         (strcmp(key, HM "color.palette") == 0) || (strcmp(key, ST "palette") == 0));
            parser->expanded = false;
            const char *value = list ? scalar_list(parser, &kv->value)
                                     : scalar(parser, &kv->value, SCALAR_TEXT);
            if (parser->expanded)
                parser->unchecked |= option_checks(option);
            if (value == NULL) {
                status = -1;
            } else {
                status = option_set(parser->def, option, value, errbuf);
                if (status == -1)
                    graph_error(errbuf, "invalid value '%.200s'", value);
                status = deferred(parser, status);
            }
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (strcmp(key, "params") == 0) {
            continue;   /* they are already read */
        } else if (strcmp(key, HM "query") == 0) {
            parser->expanded = false;
            const char *value = scalar(parser, &kv->value, SCALAR_QUERY);
            if (parser->expanded)
                parser->unchecked |= CHECK_HM_QUERY;
            status = value != NULL ? set_text(&parser->def->heatmap.query, value, errbuf) : -1;
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (strcmp(key, ST "query") == 0) {
            parser->expanded = false;
            const char *value = scalar(parser, &kv->value, SCALAR_QUERY);
            if (parser->expanded)
                parser->unchecked |= CHECK_ST_QUERY;
            status = value != NULL ? set_text(&parser->def->state.query, value, errbuf) : -1;
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (strcmp(key, ST "rows.legend") == 0) {
            const char *value = scalar(parser, &kv->value, SCALAR_LEGEND);
            status = value != NULL ? set_text(&parser->def->state.legend, value, errbuf) : -1;
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (strcmp(key, ST "state.values") == 0) {
            status = parse_state_values(parser, &kv->value);
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (strcmp(key, ST "state.order") == 0) {
            status = parse_order(parser, &kv->value);
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (strcmp(key, TS "draw") == 0) {
            status = parse_draw(parser, &kv->value);
        } else if ((strcmp(key, TS "colors") == 0) || (strcmp(key, ST "colors") == 0)) {
            status = parse_colors(parser, &kv->value, &parser->def->colors);
            if (status != 0)
                error_prefix(errbuf, key);
        } else if ((strcmp(key, "theme.colors") == 0) || (strcmp(key, "theme.fonts") == 0)) {
            status = parse_theme_parts(parser, &kv->value, strcmp(key, "theme.fonts") == 0);
            if (status != 0)
                error_prefix(errbuf, key);
        } else if (is_group(key)) {
            status = parse_group(parser, &kv->value, key);
        } else {
            status = -1;
            unknown_key(parser, kv->key, path);
        }

        if (status != 0)
            return -1;
    }

    return 0;
}

/* A template that is loaded */
struct graph_template {
    xson_value_t *tree;
    graph_type_t type;
    graph_params_t params;  /* with their default values */
};

/* The template is a map with one type of graph, and without keys that are twice */
static int template_type(graph_parser_t *parser, const xson_value_t *tree, graph_type_t *gtype,
                         bool *has_type)
{
    char *errbuf = parser->errbuf;

    if (tree->type != XSON_TYPE_OBJECT) {
        graph_error(errbuf, "the template has to be a map");
        return -1;
    }
    if (check_repeated(tree, "", errbuf) != 0)
        return -1;

    const char *type = NULL;
    for (size_t i = 0; i < tree->object.len; i++) {
        const xson_keyval_t *kv = &tree->object.keyval[i];
        for (size_t j = 0; j < STATIC_ARRAY_SIZE(graph_types); j++) {
            if (strcmp(kv->key, graph_types[j]) != 0)
                continue;
            if (type != NULL) {
                graph_error(errbuf, "it has '%s' and '%s': a graph has only one type", type,
                            kv->key);
                return -1;
            }
            type = graph_types[j];
        }
    }
    *gtype = GRAPH_TYPE_TIMESERIES;
    if (type != NULL) {
        size_t n = 0;
        while ((n < STATIC_ARRAY_SIZE(type_names)) && (strcmp(type, type_names[n].key) != 0))
            n++;
        if (n == STATIC_ARRAY_SIZE(type_names)) {
            graph_error(errbuf, "'%s' is not implemented yet", type);
            return -1;
        }
        *gtype = type_names[n].type;
    }
    *has_type = type != NULL;
    return 0;
}

/* The keys of the template, with the parameters of the definition */
static int parse_body(graph_parser_t *parser, const xson_value_t *tree, bool has_type)
{
    if (parse_group(parser, tree, "") != 0)
        return -1;
    /* after the unknown keys, that explain better what is wrong */
    if (!has_type) {
        graph_error(parser->errbuf, "it has no type of graph: the key 'timeseries', 'heatmap' or "
                                    "'state-timeline'");
        return -1;
    }
    return 0;
}

static xson_value_t *parse_tree(const char *text, char *errbuf)
{
    /* StrictYAML has no braces nor brackets: a list of JSON is read as JSON, to say that
     * the template has to be a map */
    char first = text[strspn(text, " \t\r\n")];
    bool json = (first == '{') || (first == '[');

    errbuf[0] = '\0';
    xson_value_t *tree = json ? xson_tree_parser(text, errbuf, GRAPH_ERROR_SIZE)
                              : xson_tree_parser_syaml(text, errbuf, GRAPH_ERROR_SIZE);
    if (tree == NULL) {
        if (errbuf[0] == '\0')
            graph_error(errbuf, "invalid %s", json ? "JSON" : "YAML");
    }
    return tree;
}

void graph_template_free(graph_template_t *tpl)
{
    if (tpl == NULL)
        return;
    xson_value_free(tpl->tree);
    graph_params_reset(&tpl->params);
    free(tpl);
}

const graph_params_t *graph_template_params(const graph_template_t *tpl)
{
    return &tpl->params;
}

/* Check the template with the default values of its parameters, or 1 without them.
 * What is not valid with them, but can be with other values, is checked in every
 * request. */
static int template_check(const graph_template_t *tpl, bool has_type, char *errbuf)
{
    graph_def_t def;
    if (graph_def_init(&def) != 0) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    graph_parser_t parser = {.def = &def, .buf = STRBUF_CREATE, .errbuf = errbuf, .load = true};

    int status = set_type(&def, tpl->type);
    if (status == 0)
        status = params_copy(&def.params, &tpl->params);
    for (size_t i = 0; (status == 0) && (i < def.params.num); i++) {
        if (def.params.ptr[i].values.num == 0)
            status = strings_add(&def.params.ptr[i].values, "1", 1);
    }
    if (status != 0)
        graph_error(errbuf, "out of memory");
    if (status == 0)
        status = parse_body(&parser, tpl->tree, has_type);
    if (status == 0) {
        status = type_elem(&def, errbuf);
        /* it fails with an empty query, that can be of a parameter */
        bool is_state = def.type == GRAPH_TYPE_STATE_TIMELINE;
        const char *query = is_state ? def.state.query : def.heatmap.query;
        if ((status != 0) && (query != NULL) && (query[0] == '\0') &&
            !check(parser.unchecked, is_state ? CHECK_ST_QUERY : CHECK_HM_QUERY)) {
            errbuf[0] = '\0';
            status = 0;
        }
    }
    /* what depends on other options: the checks of values with parameters are done in
     * the requests, the other ones are errors of the template */
    if (status == 0)
        status = graph_def_check_c(&def, parser.unchecked, errbuf);
    /* The times without parameters can be read: a request can set others, and its range
     * is checked when it is resolved, but a time that is not one failed in all of them.
     * A date that the year of now does not have, as feb 29, is also an error here. */
    bool utc = (def.im.extra_flags & GRAPH_FORCE_UTC_TIME) != 0;
    if ((status == 0) && check(parser.unchecked, CHECK_START))
        status = graph_time_check(def.start, "start", utc, errbuf, GRAPH_ERROR_SIZE);
    if ((status == 0) && check(parser.unchecked, CHECK_END))
        status = graph_time_check(def.end, "end", utc, errbuf, GRAPH_ERROR_SIZE);
    if ((status == 0) && (def.step != NULL) && check(parser.unchecked, CHECK_STEP)) {
        graph_ms_t step = 0;
        status = graph_step_parse(def.step, &step, errbuf);
    }

    strbuf_destroy(&parser.buf);
    graph_def_reset(&def);
    return status;
}

static graph_template_t *graph_template_parse_c(const char *text, char *errbuf)
{
    graph_template_t *tpl = calloc(1, sizeof(*tpl));
    if (tpl == NULL) {
        graph_error(errbuf, "out of memory");
        return NULL;
    }
    /* as the ones that are read from a file */
    if (strnlen(text, GRAPH_TEMPLATE_MAX_SIZE + 1) > GRAPH_TEMPLATE_MAX_SIZE) {
        graph_error(errbuf, "the template has more than %d bytes", GRAPH_TEMPLATE_MAX_SIZE);
        free(tpl);
        return NULL;
    }
    tpl->tree = parse_tree(text, errbuf);
    if (tpl->tree == NULL) {
        free(tpl);
        return NULL;
    }

    graph_parser_t parser = {.buf = STRBUF_CREATE, .errbuf = errbuf};
    bool has_type = false;
    int status = template_type(&parser, tpl->tree, &tpl->type, &has_type);

    const xson_value_t *params_node = NULL;
    for (size_t i = 0; (status == 0) && (i < tpl->tree->object.len); i++) {
        if (strcmp(tpl->tree->object.keyval[i].key, "params") == 0)
            params_node = &tpl->tree->object.keyval[i].value;
    }
    if (status == 0)
        status = parse_params_defaults(&parser, params_node, &tpl->params);
    strbuf_destroy(&parser.buf);

    if (status == 0)
        status = template_check(tpl, has_type, errbuf);
    if (status != 0) {
        graph_template_free(tpl);
        return NULL;
    }
    errbuf[0] = '\0';
    return tpl;
}

graph_template_t *graph_template_parse(const char *text, char *errbuf)
{
    locale_t old = graph_locale_enter();
    graph_template_t *tpl = graph_template_parse_c(text, errbuf);
    graph_locale_leave(old);
    return tpl;
}

static int graph_def_from_template_c(graph_def_t *def, const graph_template_t *tpl,
                                     const graph_pairs_t *params, char *errbuf)
{
    /* without values the parameters have the default ones */
    static const graph_pairs_t none = {0};
    if (params == NULL)
        params = &none;

    /* nothing of what the definition had before: after an error it is as
     * graph_def_init leaves it */
    graph_def_reset(def);
    if (graph_def_init(def) != 0) {
        graph_error(errbuf, "out of memory");
        return -1;
    }
    graph_parser_t parser = {.def = def, .buf = STRBUF_CREATE, .errbuf = errbuf};
    int status = set_type(def, tpl->type);
    if (status == 0)
        status = params_copy(&def->params, &tpl->params);
    if (status != 0)
        graph_error(errbuf, "out of memory");
    if (status == 0)
        status = params_apply(&def->params, params, errbuf);
    if (status == 0)
        status = parse_body(&parser, tpl->tree, true);
    if (status == 0)
        status = type_elem(def, errbuf);
    if (status != 0) {
        graph_def_reset(def);
        graph_def_init(def); /* without memory it is as graph_def_reset leaves it */
    }
    strbuf_destroy(&parser.buf);
    return status;
}

int graph_def_from_template(graph_def_t *def, const graph_template_t *tpl,
                            const graph_pairs_t *params, char *errbuf)
{
    locale_t old = graph_locale_enter();
    int result = graph_def_from_template_c(def, tpl, params, errbuf);
    graph_locale_leave(old);
    return result;
}

int graph_def_parse(graph_def_t *def, const char *text, const graph_pairs_t *params,
                    char *errbuf)
{
    graph_template_t *tpl = graph_template_parse(text, errbuf);
    if (tpl == NULL) {
        graph_def_reset(def);
        graph_def_init(def);
        return -1;
    }
    int status = graph_def_from_template(def, tpl, params, errbuf);
    graph_template_free(tpl);
    return status;
}

/* The file is in the directory, also after its links are followed. The path without
 * links is written in real_path. */
static bool path_is_inside(const char *dir, const char *path, char *real_path)
{
    char real_dir[PATH_MAX];

    if ((realpath(dir, real_dir) == NULL) || (realpath(path, real_path) == NULL))
        return false;
    size_t len = strlen(real_dir);
    /* the root ends with its slash */
    if ((len > 0) && (real_dir[len - 1] == '/'))
        len--;
    return (strncmp(real_path, real_dir, len) == 0) && (real_path[len] == '/');
}

/* With inside, a file that a link takes out of the directory is not found, and the path
 * is the one without links: the one that was checked. */
static const char *const template_suffixes[] = {".yaml", ".yml", ".json"};

/* The name ends with the suffix of a template */
static bool template_has_suffix(const char *name)
{
    size_t len = strlen(name);
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(template_suffixes); i++) {
        size_t slen = strlen(template_suffixes[i]);
        if ((len > slen) && (name[len - slen - 1] != '/') &&
            (strcmp(name + len - slen, template_suffixes[i]) == 0))
            return true;
    }
    return false;
}

/* too_long is set if a path did not fit in path_size: then that it is not found is not
 * that there is no template */
static bool template_find_dir(const char *dir, const char *name, char *path, size_t path_size,
                              bool inside, bool *too_long)
{
    /* Only the files of templates: the name is with its suffix, or without it and it
     * is added */
    bool has_suffix = template_has_suffix(name);
    size_t num = has_suffix ? 1 : STATIC_ARRAY_SIZE(template_suffixes);
    struct stat st;

    for (size_t i = 0; (dir[0] != '\0') && (i < num); i++) {
        int len = snprintf(path, path_size, "%s/%s%s", dir, name,
                           has_suffix ? "" : template_suffixes[i]);
        if ((len > 0) && ((size_t)len >= path_size))
            *too_long = true;
        if ((len <= 0) || ((size_t)len >= path_size) || (stat(path, &st) != 0) ||
            !S_ISREG(st.st_mode) || (access(path, R_OK) != 0))
            continue;
        if (!inside)
            return true;
        char real_path[PATH_MAX];
        if (path_is_inside(dir, path, real_path)) {
            if (strlen(real_path) < path_size) {
                sstrncpy(path, real_path, path_size);
                return true;
            }
            *too_long = true;
        }
    }
    return false;
}

/* The name has a directory that is this one, as .. */
static bool name_has_component(const char *name, const char *component)
{
    size_t len = strlen(component);
    for (const char *p = name; *p != '\0'; ) {
        size_t part = strcspn(p, "/");
        if ((part == len) && (strncmp(p, component, len) == 0))
            return true;
        p += part;
        if (*p == '/')
            p++;
    }
    return false;
}

/* where the templates are by default */
static const char graph_template_dir[] = PKGLOCALSTATEDIR "/graph";

int graph_template_find(const char *name, const char *base_path, char *path, size_t path_size,
                        char *errbuf)
{
    /* a path that says where it is: the current directory is not searched */
    bool literal = (name[0] == '/') || (strncmp(name, "./", 2) == 0) ||
                   (strncmp(name, "../", 3) == 0);
    if (literal) {
        if (strlen(name) >= path_size) {
            graph_error(errbuf, "the path of the template is too long");
            return -1;
        }
        sstrncpy(path, name, path_size);
        return 0;
    }

    if (name_has_component(name, "..")) {
        graph_error(errbuf, "the template '%.200s' is out of the directories of templates", name);
        return -1;
    }
    if (name[0] == '\0') {
        graph_error(errbuf, "the template has no name");   /* it was the file .yaml */
        return -1;
    }

    bool too_long = false;
    if ((base_path != NULL) &&
        template_find_dir(base_path, name, path, path_size, false, &too_long))
        return 0;

    if (template_find_dir(graph_template_dir, name, path, path_size, false, &too_long))
        return 0;

    if (too_long) {
        graph_error(errbuf, "the path of the template '%.200s' is too long", name);
        return -1;
    }
    bool has_base = (base_path != NULL) && (base_path[0] != '\0');
    graph_error(errbuf, "there is no template '%.200s' in %.300s%s%s", name,
                        has_base ? base_path : "", has_base ? " or in " : "", graph_template_dir);
    return -1;
}

int graph_template_find_inside(const char *name, const char *base_path, char *path,
                               size_t path_size, char *errbuf)
{
    /* only a name, with directories, that stays in the directory where it is searched */
    if ((name[0] == '\0') || (name[0] == '/') || (strstr(name, "//") != NULL) ||
        (name[strlen(name) - 1] == '/') || name_has_component(name, "..") ||
        name_has_component(name, ".")) {
        graph_error(errbuf, "'%.200s' is not the name of a template", name);
        return -1;
    }

    const char *dirs[] = {base_path, graph_template_dir};
    bool too_long = false;
    for (size_t i = 0; i < STATIC_ARRAY_SIZE(dirs); i++) {
        /* a link in the directory can not take the template out of it */
        if ((dirs[i] != NULL) &&
            template_find_dir(dirs[i], name, path, path_size, true, &too_long))
            return 0;
    }
    if (too_long) {
        graph_error(errbuf, "the path of the template '%.200s' is too long", name);
        return -1;
    }

    /* the message is for who asked: it does not say where the templates are */
    graph_error(errbuf, "there is no template '%.200s'", name);
    return -1;
}

static int read_template(const char *path, strbuf_t *buf, char *errbuf)
{
    FILE *fh = fopen(path, "r");
    if (fh == NULL) {
        graph_error(errbuf, "cannot open '%.500s': %s", path, STRERRNO);
        return -1;
    }

    char chunk[4096];
    size_t size = 0;
    bool nomem = false;
    while (!nomem && ((size = fread(chunk, 1, sizeof(chunk), fh)) > 0)) {
        nomem = strbuf_putstrn(buf, chunk, size) != 0;
        if (strbuf_len(buf) > GRAPH_TEMPLATE_MAX_SIZE)
            break;
    }
    bool failed = ferror(fh) != 0;
    fclose(fh);

    if (nomem)
        graph_error(errbuf, "out of memory");
    else if (failed)
        graph_error(errbuf, "cannot read it");
    else if (strbuf_len(buf) > GRAPH_TEMPLATE_MAX_SIZE)
        graph_error(errbuf, "it is too big");
    else if (strbuf_len(buf) == 0)
        graph_error(errbuf, "it is empty");
    else if (memchr(buf->ptr, '\0', strbuf_len(buf)) != NULL)
        graph_error(errbuf, "it is not a text: it has a byte 0");    /* the rest would be lost */
    else
        return 0;

    error_prefix(errbuf, path);
    return -1;
}

graph_template_t *graph_template_load(const char *path, char *errbuf)
{
    strbuf_t buf = STRBUF_CREATE;
    graph_template_t *tpl = NULL;
    if (read_template(path, &buf, errbuf) == 0) {
        tpl = graph_template_parse(buf.ptr, errbuf);
        if (tpl == NULL)
            error_prefix(errbuf, path);
    }
    strbuf_destroy(&buf);
    return tpl;
}
