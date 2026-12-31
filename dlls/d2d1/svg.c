/*
 * SVG documents
 *
 * Copyright 2026 Christian Kassler, CAD-KAS Kassler Computersoftware GbR, for MyOS
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/* MyOS (0278): ID2D1SvgDocument and its relatives - the pictures of WinUI programs (SvgImageSource).
 *
 * Direct2D knows a part of SVG 1.1: shapes, paths, groups, gradients, clip paths, "use", embedded pictures; attributes and the "style" attribute, no
 * style sheets, texts, masks, patterns, filters.  What it does not know it leaves out, with all that lies inside.  Measured with
 * build/apptest/apps/d2dsvg.cpp on Windows 11: a document that is no well-formed XML is refused (E_INVALIDARG), a value that cannot be read counts as not
 * there, fill-opacity does nothing to gradients, a paint server that does not exist is black. */

#include "d2d1_private.h"

#include "wincodec.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

/* the interfaces (d2d1svg.h); their tables stand below as lists of functions */
static const GUID IID_svg_document  = {0x86b88e4d, 0xafa4, 0x4d7b, {0x88, 0xe4, 0x68, 0xa5, 0x1c, 0x4a, 0x0a, 0xec}};
static const GUID IID_svg_element   = {0xac7b67a6, 0x183e, 0x49c1, {0xa8, 0x23, 0x0e, 0xbe, 0x40, 0xb0, 0xdb, 0x29}};
static const GUID IID_svg_attribute = {0xc9cdb0dd, 0xf8c9, 0x4e70, {0xb7, 0xc2, 0x30, 0x1c, 0x80, 0x29, 0x2c, 0x5e}};
static const GUID IID_svg_paint     = {0xd59bab0a, 0x68a2, 0x455b, {0xa5, 0xdc, 0x9e, 0xb2, 0x85, 0x4e, 0x24, 0x90}};
static const GUID IID_svg_dashes    = {0xf1c0ca52, 0x92a3, 0x4f00, {0xb4, 0xce, 0xf3, 0x56, 0x91, 0xef, 0xd9, 0xd9}};
static const GUID IID_svg_points    = {0x9dbe4c0d, 0x3572, 0x4dd9, {0x98, 0x25, 0x55, 0x30, 0x81, 0x3b, 0xb7, 0x12}};
static const GUID IID_svg_path      = {0xc095e4f4, 0xbb98, 0x43d6, {0x97, 0x45, 0x4d, 0x1b, 0x84, 0xec, 0x98, 0x88}};

/* The kinds of values: up to SVG_LENGTH they have the numbers of D2D1_SVG_ATTRIBUTE_POD_TYPE. */
enum svg_type
{
    SVG_FLOAT, SVG_COLOR, SVG_FILL_MODE, SVG_DISPLAY, SVG_OVERFLOW, SVG_LINE_CAP, SVG_LINE_JOIN, SVG_VISIBILITY, SVG_MATRIX, SVG_UNIT, SVG_EXTEND,
    SVG_ASPECT, SVG_VIEWBOX, SVG_LENGTH, SVG_PAINT, SVG_DASHES, SVG_POINTS, SVG_PATH, SVG_ID, SVG_URL, SVG_HREF,
};

enum svg_paint_type { PAINT_NONE, PAINT_COLOR, PAINT_CURRENT, PAINT_URI, PAINT_URI_NONE, PAINT_URI_COLOR, PAINT_URI_CURRENT };

enum svg_command
{
    CMD_CLOSE, CMD_MOVE, CMD_MOVE_REL, CMD_LINE, CMD_LINE_REL, CMD_CUBIC, CMD_CUBIC_REL, CMD_QUAD, CMD_QUAD_REL, CMD_ARC, CMD_ARC_REL,
    CMD_HORIZONTAL, CMD_HORIZONTAL_REL, CMD_VERTICAL, CMD_VERTICAL_REL, CMD_CUBIC_SMOOTH, CMD_CUBIC_SMOOTH_REL, CMD_QUAD_SMOOTH, CMD_QUAD_SMOOTH_REL,
    CMD_COUNT,
};
static const char command_letters[] = "ZMmLlCcQqAaHhVvSsTt";
static const unsigned char command_numbers[] = {0, 2, 2, 2, 2, 6, 6, 4, 4, 7, 7, 1, 1, 1, 1, 4, 4, 2, 2};

struct svg_length { float value; UINT32 units; };               /* 0 = number, 1 = percent */
struct svg_aspect { BOOL defer; UINT32 align; UINT32 slice; };  /* align: 0 = none, 1 .. 9 */
struct svg_viewbox { float x, y, width, height; };

union svg_value
{
    float f;
    UINT32 e;
    D2D1_COLOR_F color;
    D2D1_MATRIX_3X2_F matrix;
    struct svg_aspect aspect;
    struct svg_viewbox viewbox;
    struct svg_length length;
};

/* the names of the values that are words, by their number */
static const WCHAR *const fill_modes[] = {L"evenodd", L"nonzero", NULL};
static const WCHAR *const displays[] = {L"inline", L"none", NULL};
static const WCHAR *const overflows[] = {L"visible", L"hidden", NULL};
static const WCHAR *const line_caps[] = {L"butt", L"square", L"round", NULL};
static const WCHAR *const line_joins[] = {L"", L"bevel", L"round", L"miter", NULL};     /* (D2D1_LINE_JOIN) */
static const WCHAR *const visibilities[] = {L"visible", L"hidden", NULL};
static const WCHAR *const units[] = {L"userSpaceOnUse", L"objectBoundingBox", NULL};
static const WCHAR *const extends[] = {L"pad", L"repeat", L"reflect", NULL};
static const WCHAR *const *const words[] =
{
    [SVG_FILL_MODE] = fill_modes, [SVG_DISPLAY] = displays, [SVG_OVERFLOW] = overflows, [SVG_LINE_CAP] = line_caps, [SVG_LINE_JOIN] = line_joins,
    [SVG_VISIBILITY] = visibilities, [SVG_UNIT] = units, [SVG_EXTEND] = extends,
};
static const unsigned char value_sizes[] =
{
    [SVG_FLOAT] = sizeof(float), [SVG_COLOR] = sizeof(D2D1_COLOR_F), [SVG_FILL_MODE] = 4, [SVG_DISPLAY] = 4, [SVG_OVERFLOW] = 4, [SVG_LINE_CAP] = 4,
    [SVG_LINE_JOIN] = 4, [SVG_VISIBILITY] = 4, [SVG_MATRIX] = sizeof(D2D1_MATRIX_3X2_F), [SVG_UNIT] = 4, [SVG_EXTEND] = 4,
    [SVG_ASPECT] = sizeof(struct svg_aspect), [SVG_VIEWBOX] = sizeof(struct svg_viewbox), [SVG_LENGTH] = sizeof(struct svg_length),
};

enum svg_name
{
    A_CLIP_PATH, A_CLIP_RULE, A_CLIP_UNITS, A_COLOR, A_CX, A_CY, A_D, A_DISPLAY, A_FILL, A_FILL_OPACITY, A_FILL_RULE, A_FX, A_FY, A_GRADIENT_TRANSFORM,
    A_GRADIENT_UNITS, A_HEIGHT, A_ID, A_OFFSET, A_OPACITY, A_OVERFLOW, A_POINTS, A_ASPECT, A_R, A_RX, A_RY, A_SPREAD, A_STOP_COLOR, A_STOP_OPACITY,
    A_STROKE, A_STROKE_DASHES, A_STROKE_DASH_OFFSET, A_STROKE_CAP, A_STROKE_JOIN, A_STROKE_MITER, A_STROKE_OPACITY, A_STROKE_WIDTH, A_TRANSFORM,
    A_VIEWBOX, A_VISIBILITY, A_WIDTH, A_X, A_X1, A_X2, A_HREF, A_Y, A_Y1, A_Y2,
};
static const struct { const WCHAR *name; enum svg_type type; BOOL style; } names[] =    /* in the order of the letters; style: also in "style" */
{
    {L"clip-path", SVG_URL, TRUE}, {L"clip-rule", SVG_FILL_MODE, TRUE}, {L"clipPathUnits", SVG_UNIT}, {L"color", SVG_COLOR, TRUE},
    {L"cx", SVG_LENGTH}, {L"cy", SVG_LENGTH}, {L"d", SVG_PATH}, {L"display", SVG_DISPLAY, TRUE}, {L"fill", SVG_PAINT, TRUE},
    {L"fill-opacity", SVG_FLOAT, TRUE}, {L"fill-rule", SVG_FILL_MODE, TRUE}, {L"fx", SVG_LENGTH}, {L"fy", SVG_LENGTH},
    {L"gradientTransform", SVG_MATRIX}, {L"gradientUnits", SVG_UNIT}, {L"height", SVG_LENGTH}, {L"id", SVG_ID}, {L"offset", SVG_LENGTH},
    {L"opacity", SVG_FLOAT, TRUE}, {L"overflow", SVG_OVERFLOW, TRUE}, {L"points", SVG_POINTS}, {L"preserveAspectRatio", SVG_ASPECT},
    {L"r", SVG_LENGTH}, {L"rx", SVG_LENGTH}, {L"ry", SVG_LENGTH}, {L"spreadMethod", SVG_EXTEND}, {L"stop-color", SVG_PAINT, TRUE},
    {L"stop-opacity", SVG_FLOAT, TRUE}, {L"stroke", SVG_PAINT, TRUE}, {L"stroke-dasharray", SVG_DASHES, TRUE},
    {L"stroke-dashoffset", SVG_LENGTH, TRUE}, {L"stroke-linecap", SVG_LINE_CAP, TRUE}, {L"stroke-linejoin", SVG_LINE_JOIN, TRUE},
    {L"stroke-miterlimit", SVG_FLOAT, TRUE}, {L"stroke-opacity", SVG_FLOAT, TRUE}, {L"stroke-width", SVG_LENGTH, TRUE}, {L"transform", SVG_MATRIX},
    {L"viewBox", SVG_VIEWBOX}, {L"visibility", SVG_VISIBILITY, TRUE}, {L"width", SVG_LENGTH}, {L"x", SVG_LENGTH}, {L"x1", SVG_LENGTH},
    {L"x2", SVG_LENGTH}, {L"xlink:href", SVG_HREF}, {L"y", SVG_LENGTH}, {L"y1", SVG_LENGTH}, {L"y2", SVG_LENGTH},
};

enum svg_tag
{
    TAG_TEXT, TAG_CIRCLE, TAG_CLIP_PATH, TAG_DEFS, TAG_DESC, TAG_ELLIPSE, TAG_G, TAG_IMAGE, TAG_LINE, TAG_LINEAR, TAG_PATH, TAG_POLYGON, TAG_POLYLINE,
    TAG_RADIAL, TAG_RECT, TAG_STOP, TAG_SVG, TAG_TITLE, TAG_USE,
};
static const WCHAR *const tags[] =
{
    L"", L"circle", L"clipPath", L"defs", L"desc", L"ellipse", L"g", L"image", L"line", L"linearGradient", L"path", L"polygon", L"polyline",
    L"radialGradient", L"rect", L"stop", L"svg", L"title", L"use",
};

struct svg_document;
struct svg_element;

/* A value that is an object of its own: a paint, dashes, points, a path. */
struct svg_object
{
    const void *vtbl;
    LONG refcount;
    enum svg_type type;
    ID2D1Factory *factory;
    struct svg_element *element;        /* not a reference */

    enum svg_paint_type paint;
    D2D1_COLOR_F color;
    WCHAR *id;
    float *numbers;                     /* points: two each; dashes: value and unit */
    size_t numbers_size, count;
    UINT32 *commands;
    size_t commands_size, command_count;
};

struct svg_attribute
{
    enum svg_name name;
    BOOL inherited;                     /* "inherit" */
    union svg_value v;
    WCHAR *text;
    struct svg_object *object;
};

struct svg_element
{
    const void *vtbl;
    LONG refcount;                      /* what programs hold; the tree does not count */
    struct svg_document *document;
    struct svg_element *parent;
    struct list entry, children;
    enum svg_tag tag;
    WCHAR *text;
    struct svg_attribute *attributes;
    size_t attributes_size, attribute_count;
    BOOL busy;                          /* is being drawn: a "use" of itself inside is nothing */

    ID2D1Geometry *geometry;            /* its shape, good for this state of the document and this room */
    LONG version;
    float width, height;
    UINT32 mode;
    IWICBitmapSource *picture;
};

struct svg_document
{
    const void *vtbl;
    LONG refcount;
    ID2D1Factory *factory;
    D2D1_SIZE_F viewport;
    struct svg_element *root;
    LONG version;                       /* counts the changes */
};

static const D2D1_MATRIX_3X2_F svg_identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};

static D2D1_MATRIX_3X2_F svg_multiply(const D2D1_MATRIX_3X2_F *a, const D2D1_MATRIX_3X2_F *b)
{
    D2D1_MATRIX_3X2_F m;

    m._11 = a->_11 * b->_11 + a->_12 * b->_21;
    m._12 = a->_11 * b->_12 + a->_12 * b->_22;
    m._21 = a->_21 * b->_11 + a->_22 * b->_21;
    m._22 = a->_21 * b->_12 + a->_22 * b->_22;
    m._31 = a->_31 * b->_11 + a->_32 * b->_21 + b->_31;
    m._32 = a->_31 * b->_12 + a->_32 * b->_22 + b->_32;
    return m;
}

static D2D1_MATRIX_3X2_F svg_matrix(float a, float b, float c, float d, float e, float f)
{
    D2D1_MATRIX_3X2_F m;

    m._11 = a;
    m._12 = b;
    m._21 = c;
    m._22 = d;
    m._31 = e;
    m._32 = f;
    return m;
}

static WCHAR *svg_copy(const WCHAR *text, size_t length)
{
    WCHAR *copy;

    if ((copy = malloc((length + 1) * sizeof(*copy))))
    {
        memcpy(copy, text, length * sizeof(*copy));
        copy[length] = 0;
    }
    return copy;
}

/* ---- reading values ---- */

static BOOL svg_is_space(WCHAR c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void svg_skip_space(const WCHAR **p)
{
    while (svg_is_space(**p))
        ++*p;
}

static void svg_skip_comma(const WCHAR **p)
{
    svg_skip_space(p);
    if (**p == ',')
    {
        ++*p;
        svg_skip_space(p);
    }
}

static BOOL svg_at_end(const WCHAR *p)
{
    svg_skip_space(&p);
    return !*p;
}

static BOOL svg_read_number(const WCHAR **text, float *value)
{
    const WCHAR *p = *text, *q;
    double v = 0.0, scale = 1.0;
    BOOL minus = FALSE, digits = FALSE;
    int exponent = 0;

    if (*p == '+' || *p == '-')
        minus = *p++ == '-';
    for (; *p >= '0' && *p <= '9'; ++p, digits = TRUE)
        v = v * 10.0 + (*p - '0');
    if (*p == '.' && ((p[1] >= '0' && p[1] <= '9') || digits))
    {
        for (++p; *p >= '0' && *p <= '9'; ++p, digits = TRUE)
            v += (*p - '0') * (scale /= 10.0);
    }
    if (!digits)
        return FALSE;
    if (*p == 'e' || *p == 'E')
    {
        q = p + 1;
        if (*q == '+' || *q == '-')
            ++q;
        if (*q >= '0' && *q <= '9')
        {
            for (; *q >= '0' && *q <= '9'; ++q)
                exponent = min(exponent * 10 + (*q - '0'), 99);
            v *= pow(10.0, p[1] == '-' ? -exponent : exponent);
            p = q;
        }
    }
    *value = minus ? -v : v;
    if (!isfinite(*value))
        return FALSE;
    *text = p;
    return TRUE;
}

static BOOL svg_read_length(const WCHAR **text, struct svg_length *length)
{
    static const struct { const WCHAR *name; float factor; } sizes[] =
            {{L"px", 1.0f}, {L"pt", 96.0f / 72.0f}, {L"pc", 16.0f}, {L"mm", 96.0f / 25.4f}, {L"cm", 96.0f / 2.54f}, {L"in", 96.0f}};
    const WCHAR *p = *text;
    unsigned int i;

    if (!svg_read_number(&p, &length->value))
        return FALSE;
    length->units = 0;
    if (*p == '%')
    {
        length->units = 1;
        ++p;
    }
    else for (i = 0; i < ARRAY_SIZE(sizes); ++i)
    {
        if (!wcsnicmp(p, sizes[i].name, 2))
        {
            length->value *= sizes[i].factor;
            p += 2;
            break;
        }
    }
    if (*p && *p != ',' && !svg_is_space(*p))
        return FALSE;
    *text = p;
    return TRUE;
}

static const struct { const char *name; unsigned int rgb; } color_names[] =
{
    {"aliceblue", 0xf0f8ff}, {"antiquewhite", 0xfaebd7}, {"aqua", 0x00ffff}, {"aquamarine", 0x7fffd4}, {"azure", 0xf0ffff}, {"beige", 0xf5f5dc},
    {"bisque", 0xffe4c4}, {"black", 0x000000}, {"blanchedalmond", 0xffebcd}, {"blue", 0x0000ff}, {"blueviolet", 0x8a2be2}, {"brown", 0xa52a2a},
    {"burlywood", 0xdeb887}, {"cadetblue", 0x5f9ea0}, {"chartreuse", 0x7fff00}, {"chocolate", 0xd2691e}, {"coral", 0xff7f50},
    {"cornflowerblue", 0x6495ed}, {"cornsilk", 0xfff8dc}, {"crimson", 0xdc143c}, {"cyan", 0x00ffff}, {"darkblue", 0x00008b}, {"darkcyan", 0x008b8b},
    {"darkgoldenrod", 0xb8860b}, {"darkgray", 0xa9a9a9}, {"darkgreen", 0x006400}, {"darkgrey", 0xa9a9a9}, {"darkkhaki", 0xbdb76b},
    {"darkmagenta", 0x8b008b}, {"darkolivegreen", 0x556b2f}, {"darkorange", 0xff8c00}, {"darkorchid", 0x9932cc}, {"darkred", 0x8b0000},
    {"darksalmon", 0xe9967a}, {"darkseagreen", 0x8fbc8f}, {"darkslateblue", 0x483d8b}, {"darkslategray", 0x2f4f4f}, {"darkslategrey", 0x2f4f4f},
    {"darkturquoise", 0x00ced1}, {"darkviolet", 0x9400d3}, {"deeppink", 0xff1493}, {"deepskyblue", 0x00bfff}, {"dimgray", 0x696969},
    {"dimgrey", 0x696969}, {"dodgerblue", 0x1e90ff}, {"firebrick", 0xb22222}, {"floralwhite", 0xfffaf0}, {"forestgreen", 0x228b22},
    {"fuchsia", 0xff00ff}, {"gainsboro", 0xdcdcdc}, {"ghostwhite", 0xf8f8ff}, {"gold", 0xffd700}, {"goldenrod", 0xdaa520}, {"gray", 0x808080},
    {"green", 0x008000}, {"greenyellow", 0xadff2f}, {"grey", 0x808080}, {"honeydew", 0xf0fff0}, {"hotpink", 0xff69b4}, {"indianred", 0xcd5c5c},
    {"indigo", 0x4b0082}, {"ivory", 0xfffff0}, {"khaki", 0xf0e68c}, {"lavender", 0xe6e6fa}, {"lavenderblush", 0xfff0f5}, {"lawngreen", 0x7cfc00},
    {"lemonchiffon", 0xfffacd}, {"lightblue", 0xadd8e6}, {"lightcoral", 0xf08080}, {"lightcyan", 0xe0ffff}, {"lightgoldenrodyellow", 0xfafad2},
    {"lightgray", 0xd3d3d3}, {"lightgreen", 0x90ee90}, {"lightgrey", 0xd3d3d3}, {"lightpink", 0xffb6c1}, {"lightsalmon", 0xffa07a},
    {"lightseagreen", 0x20b2aa}, {"lightskyblue", 0x87cefa}, {"lightslategray", 0x778899}, {"lightslategrey", 0x778899}, {"lightsteelblue", 0xb0c4de},
    {"lightyellow", 0xffffe0}, {"lime", 0x00ff00}, {"limegreen", 0x32cd32}, {"linen", 0xfaf0e6}, {"magenta", 0xff00ff}, {"maroon", 0x800000},
    {"mediumaquamarine", 0x66cdaa}, {"mediumblue", 0x0000cd}, {"mediumorchid", 0xba55d3}, {"mediumpurple", 0x9370db}, {"mediumseagreen", 0x3cb371},
    {"mediumslateblue", 0x7b68ee}, {"mediumspringgreen", 0x00fa9a}, {"mediumturquoise", 0x48d1cc}, {"mediumvioletred", 0xc71585},
    {"midnightblue", 0x191970}, {"mintcream", 0xf5fffa}, {"mistyrose", 0xffe4e1}, {"moccasin", 0xffe4b5}, {"navajowhite", 0xffdead}, {"navy", 0x000080},
    {"oldlace", 0xfdf5e6}, {"olive", 0x808000}, {"olivedrab", 0x6b8e23}, {"orange", 0xffa500}, {"orangered", 0xff4500}, {"orchid", 0xda70d6},
    {"palegoldenrod", 0xeee8aa}, {"palegreen", 0x98fb98}, {"paleturquoise", 0xafeeee}, {"palevioletred", 0xdb7093}, {"papayawhip", 0xffefd5},
    {"peachpuff", 0xffdab9}, {"peru", 0xcd853f}, {"pink", 0xffc0cb}, {"plum", 0xdda0dd}, {"powderblue", 0xb0e0e6}, {"purple", 0x800080},
    {"red", 0xff0000}, {"rosybrown", 0xbc8f8f}, {"royalblue", 0x4169e1}, {"saddlebrown", 0x8b4513}, {"salmon", 0xfa8072}, {"sandybrown", 0xf4a460},
    {"seagreen", 0x2e8b57}, {"seashell", 0xfff5ee}, {"sienna", 0xa0522d}, {"silver", 0xc0c0c0}, {"skyblue", 0x87ceeb}, {"slateblue", 0x6a5acd},
    {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xfffafa}, {"springgreen", 0x00ff7f}, {"steelblue", 0x4682b4}, {"tan", 0xd2b48c},
    {"teal", 0x008080}, {"thistle", 0xd8bfd8}, {"tomato", 0xff6347}, {"turquoise", 0x40e0d0}, {"violet", 0xee82ee}, {"wheat", 0xf5deb3},
    {"white", 0xffffff}, {"whitesmoke", 0xf5f5f5}, {"yellow", 0xffff00}, {"yellowgreen", 0x9acd32},
};

static void svg_set_rgb(D2D1_COLOR_F *color, unsigned int rgb)
{
    color->r = (rgb >> 16 & 255) / 255.0f;
    color->g = (rgb >> 8 & 255) / 255.0f;
    color->b = (rgb & 255) / 255.0f;
    color->a = 1.0f;
}

/* all of the text is a colour */
static BOOL svg_read_color(const WCHAR *p, D2D1_COLOR_F *color)
{
    unsigned int i, digits = 0, rgb = 0;
    const WCHAR *q;
    float v[3];
    size_t n;

    svg_skip_space(&p);
    if (*p == '#')
    {
        for (++p; iswxdigit(*p) && *p < 128; ++p, ++digits)
            rgb = rgb << 4 | (*p <= '9' ? *p - '0' : (*p | 32) - 'a' + 10);
        if ((digits != 3 && digits != 6) || !svg_at_end(p))
            return FALSE;
        if (digits == 3)
            rgb = (rgb & 0xf00) * 0x1100 | (rgb & 0xf0) * 0x110 | (rgb & 0xf) * 0x11;
        svg_set_rgb(color, rgb);
        return TRUE;
    }
    if (!wcsnicmp(p, L"rgb(", 4))
    {
        p += 4;
        for (i = 0; i < 3; ++i)
        {
            svg_skip_space(&p);
            if (!svg_read_number(&p, &v[i]))
                return FALSE;
            if (*p == '%')
            {
                v[i] /= 100.0f;
                ++p;
            }
            else
                v[i] /= 255.0f;
            v[i] = max(0.0f, min(1.0f, v[i]));
            if (i < 2)
                svg_skip_comma(&p);
        }
        svg_skip_space(&p);
        if (*p++ != ')' || !svg_at_end(p))
            return FALSE;
        color->r = v[0];
        color->g = v[1];
        color->b = v[2];
        color->a = 1.0f;
        return TRUE;
    }
    for (q = p; (*q | 32) >= 'a' && (*q | 32) <= 'z'; ++q)
        ;
    if (!(n = q - p) || !svg_at_end(q))
        return FALSE;
    for (i = 0; i < ARRAY_SIZE(color_names); ++i)
    {
        const char *name = color_names[i].name;
        size_t k = 0;

        while (k < n && name[k] && (p[k] | 32) == name[k])
            ++k;
        if (k == n && !name[k])
        {
            svg_set_rgb(color, color_names[i].rgb);
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL svg_is_word(const WCHAR *p, const WCHAR *word)
{
    size_t n = wcslen(word);

    svg_skip_space(&p);
    return !wcsncmp(p, word, n) && svg_at_end(p + n);
}

/* "url(#id)": the name of the element; the rest: what comes behind it */
static WCHAR *svg_read_url(const WCHAR *p, const WCHAR **rest)
{
    const WCHAR *start;
    WCHAR quote = 0;

    svg_skip_space(&p);
    if (wcsnicmp(p, L"url(", 4))
        return NULL;
    p += 4;
    svg_skip_space(&p);
    if (*p == '\'' || *p == '"')
        quote = *p++;
    if (*p++ != '#')
        return NULL;
    for (start = p; *p && *p != ')' && *p != quote && !svg_is_space(*p); ++p)
        ;
    if (rest)
    {
        *rest = p;
        while (**rest && **rest != ')')
            ++*rest;
        if (**rest != ')')
            return NULL;
        ++*rest;
    }
    return svg_copy(start, p - start);
}

static BOOL svg_read_matrix(const WCHAR *p, D2D1_MATRIX_3X2_F *matrix)
{
    static const struct { const WCHAR *name; unsigned int counts; } functions[] =       /* counts: a bit for each number of arguments that is right */
            {{L"matrix", 1 << 6}, {L"translate", 1 << 1 | 1 << 2}, {L"scale", 1 << 1 | 1 << 2}, {L"rotate", 1 << 1 | 1 << 3}, {L"skewX", 1 << 1}, {L"skewY", 1 << 1}};
    D2D1_MATRIX_3X2_F m = svg_identity, f, o;
    unsigned int i, n;
    float v[7], s, c;

    for (svg_skip_space(&p); *p; svg_skip_comma(&p))
    {
        for (i = 0; i < ARRAY_SIZE(functions); ++i)
            if (!wcsncmp(p, functions[i].name, wcslen(functions[i].name)))
                break;
        if (i == ARRAY_SIZE(functions))
            return FALSE;
        p += wcslen(functions[i].name);
        svg_skip_space(&p);
        if (*p++ != '(')
            return FALSE;
        svg_skip_space(&p);
        for (n = 0; n < 7 && svg_read_number(&p, &v[n]); ++n)
            svg_skip_comma(&p);
        if (*p++ != ')' || !(functions[i].counts >> n & 1))
            return FALSE;
        switch (i)
        {
            case 0:
                f = svg_matrix(v[0], v[1], v[2], v[3], v[4], v[5]);
                break;
            case 1:
                f = svg_matrix(1.0f, 0.0f, 0.0f, 1.0f, v[0], n > 1 ? v[1] : 0.0f);
                break;
            case 2:
                f = svg_matrix(v[0], 0.0f, 0.0f, n > 1 ? v[1] : v[0], 0.0f, 0.0f);
                break;
            case 3:
                s = sinf(v[0] * M_PI / 180.0f);
                c = cosf(v[0] * M_PI / 180.0f);
                f = svg_matrix(c, s, -s, c, 0.0f, 0.0f);
                if (n > 1)
                {
                    o = svg_matrix(1.0f, 0.0f, 0.0f, 1.0f, -v[1], -v[2]);
                    f = svg_multiply(&o, &f);
                    f._31 += v[1];
                    f._32 += v[2];
                }
                break;
            case 4:
                f = svg_matrix(1.0f, 0.0f, tanf(v[0] * M_PI / 180.0f), 1.0f, 0.0f, 0.0f);
                break;
            default:
                f = svg_matrix(1.0f, tanf(v[0] * M_PI / 180.0f), 0.0f, 1.0f, 0.0f, 0.0f);
                break;
        }
        m = svg_multiply(&f, &m);
    }
    *matrix = m;
    return TRUE;
}

static BOOL svg_read_aspect(const WCHAR *p, struct svg_aspect *aspect)
{
    static const WCHAR *const places[] = {L"none", L"xMinYMin", L"xMidYMin", L"xMaxYMin", L"xMinYMid", L"xMidYMid", L"xMaxYMid", L"xMinYMax", L"xMidYMax", L"xMaxYMax"};
    unsigned int i;

    memset(aspect, 0, sizeof(*aspect));
    svg_skip_space(&p);
    if (!wcsncmp(p, L"defer", 5) && svg_is_space(p[5]))
    {
        aspect->defer = TRUE;
        p += 5;
        svg_skip_space(&p);
    }
    for (i = 0; i < ARRAY_SIZE(places); ++i)
        if (!wcsncmp(p, places[i], wcslen(places[i])))
            break;
    if (i == ARRAY_SIZE(places))
        return FALSE;
    aspect->align = i;
    p += wcslen(places[i]);
    if (svg_at_end(p) || svg_is_word(p, L"meet"))
        return TRUE;
    aspect->slice = 1;
    return svg_is_word(p, L"slice");
}

/* ---- objects that are values ---- */

static const void *svg_object_vtbl(enum svg_type type);

static struct svg_object *svg_object_create(ID2D1Factory *factory, enum svg_type type)
{
    struct svg_object *object;

    if (!(object = calloc(1, sizeof(*object))))
        return NULL;
    object->vtbl = svg_object_vtbl(type);
    object->refcount = 1;
    object->type = type;
    object->color.a = 1.0f;
    ID2D1Factory_AddRef(object->factory = factory);
    return object;
}

static ULONG svg_object_release(struct svg_object *object)
{
    ULONG refcount = InterlockedDecrement(&object->refcount);

    if (!refcount)
    {
        ID2D1Factory_Release(object->factory);
        free(object->id);
        free(object->numbers);
        free(object->commands);
        free(object);
    }
    return refcount;
}

static BOOL svg_add_numbers(struct svg_object *object, const float *numbers, unsigned int count)
{
    if (!d2d_array_reserve((void **)&object->numbers, &object->numbers_size, object->count + count, sizeof(*object->numbers)))
        return FALSE;
    memcpy(object->numbers + object->count, numbers, count * sizeof(*numbers));
    object->count += count;
    return TRUE;
}

static BOOL svg_add_command(struct svg_object *object, UINT32 command)
{
    if (!d2d_array_reserve((void **)&object->commands, &object->commands_size, object->command_count + 1, sizeof(*object->commands)))
        return FALSE;
    object->commands[object->command_count++] = command;
    return TRUE;
}

static BOOL svg_read_paint(const WCHAR *p, struct svg_object *paint)
{
    enum svg_paint_type with = PAINT_NONE;
    const WCHAR *rest;

    if (svg_is_word(p, L"none"))
        paint->paint = PAINT_NONE;
    else if (svg_is_word(p, L"currentColor"))
        paint->paint = PAINT_CURRENT;
    else if (svg_read_color(p, &paint->color))
        paint->paint = PAINT_COLOR;
    else if ((paint->id = svg_read_url(p, &rest)))
    {
        if (svg_at_end(rest))
            with = PAINT_URI;
        else if (svg_is_word(rest, L"none"))
            with = PAINT_URI_NONE;
        else if (svg_is_word(rest, L"currentColor"))
            with = PAINT_URI_CURRENT;
        else if (svg_read_color(rest, &paint->color))
            with = PAINT_URI_COLOR;
        else
            return FALSE;
        paint->paint = with;
    }
    else
        return FALSE;
    return TRUE;
}

/* A mistake ends the path, what stands before it counts. */
static BOOL svg_read_path(const WCHAR *p, struct svg_object *path)
{
    unsigned int i, n, command = CMD_COUNT;
    const char *letter;
    float v[7];

    for (svg_skip_space(&p); *p; svg_skip_comma(&p))
    {
        if (*p < 128 && (letter = strchr(command_letters, *p == 'z' ? 'Z' : *p)))
        {
            command = letter - command_letters;
            ++p;
            svg_skip_space(&p);
        }
        else if (command == CMD_COUNT || command == CMD_CLOSE)
            break;                      /* numbers without a command, or something else */
        else if (command == CMD_MOVE || command == CMD_MOVE_REL)
            command += CMD_LINE - CMD_MOVE;     /* (what follows a point to begin with are lines) */
        if (!path->command_count && command != CMD_MOVE && command != CMD_MOVE_REL)
            break;
        n = command_numbers[command];
        for (i = 0; i < n; ++i)
        {
            if (i)
                svg_skip_comma(&p);
            if ((command == CMD_ARC || command == CMD_ARC_REL) && (i == 3 || i == 4))
            {
                if (*p != '0' && *p != '1')
                    break;
                v[i] = *p++ - '0';
            }
            else if (!svg_read_number(&p, &v[i]))
                break;
        }
        if (i < n)
            break;
        if (!svg_add_numbers(path, v, n) || !svg_add_command(path, command))
            return FALSE;
    }
    return TRUE;
}

static BOOL svg_read_points(const WCHAR *p, struct svg_object *points)
{
    float v[2];

    for (svg_skip_space(&p); *p; svg_skip_comma(&p))
    {
        if (!svg_read_number(&p, &v[0]))
            break;
        svg_skip_comma(&p);
        if (!svg_read_number(&p, &v[1]))
            break;
        if (!svg_add_numbers(points, v, 2))
            return FALSE;
    }
    return TRUE;
}

static BOOL svg_read_dashes(const WCHAR *p, struct svg_object *dashes)
{
    struct svg_length length;

    if (svg_is_word(p, L"none"))
        return TRUE;
    for (svg_skip_space(&p); *p; svg_skip_comma(&p))
    {
        float v[2];

        if (!svg_read_length(&p, &length) || length.value < 0.0f)
            return FALSE;
        v[0] = length.value;
        v[1] = length.units;
        if (!svg_add_numbers(dashes, v, 2))
            return FALSE;
    }
    return TRUE;
}

/* ---- attributes ---- */

static void svg_changed(struct svg_element *element)
{
    if (element && element->document)
        InterlockedIncrement(&element->document->version);
}

static int svg_find_name(const WCHAR *name)
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(names); ++i)
        if (!wcscmp(names[i].name, name))
            return i;
    return -1;
}

static struct svg_attribute *svg_find(const struct svg_element *element, enum svg_name name)
{
    size_t i;

    for (i = 0; i < element->attribute_count; ++i)
        if (element->attributes[i].name == name)
            return &element->attributes[i];
    return NULL;
}

/* one that has a value */
static const struct svg_attribute *svg_get(const struct svg_element *element, enum svg_name name)
{
    const struct svg_attribute *a = svg_find(element, name);

    return a && !a->inherited ? a : NULL;
}

static void svg_attribute_cleanup(struct svg_attribute *a)
{
    free(a->text);
    if (a->object)
    {
        a->object->element = NULL;
        svg_object_release(a->object);
    }
}

/* takes over what the new value holds */
static HRESULT svg_set(struct svg_element *element, const struct svg_attribute *value)
{
    struct svg_attribute *a;
    size_t i;

    if ((a = svg_find(element, value->name)))
        svg_attribute_cleanup(a);
    else
    {
        if (!d2d_array_reserve((void **)&element->attributes, &element->attributes_size, element->attribute_count + 1, sizeof(*element->attributes)))
            return E_OUTOFMEMORY;
        for (i = element->attribute_count++; i && element->attributes[i - 1].name > value->name; --i)
            element->attributes[i] = element->attributes[i - 1];
        a = &element->attributes[i];
    }
    *a = *value;
    if (a->object)
        a->object->element = element;
    if (value->name == A_HREF && element->picture)
    {
        IWICBitmapSource_Release(element->picture);
        element->picture = NULL;
    }
    svg_changed(element);
    return S_OK;
}

static HRESULT svg_set_text(struct svg_element *element, enum svg_name name, const WCHAR *text)
{
    enum svg_type type = names[name].type;
    struct svg_attribute a = {0};
    const WCHAR *p = text;
    BOOL ok = FALSE;
    unsigned int i;
    HRESULT hr;

    a.name = name;
    if (names[name].style && svg_is_word(text, L"inherit"))
    {
        a.inherited = TRUE;
        return svg_set(element, &a);
    }
    svg_skip_space(&p);
    switch (type)
    {
        case SVG_FLOAT:
            ok = svg_read_number(&p, &a.v.f) && svg_at_end(p);
            break;
        case SVG_LENGTH:
            ok = svg_read_length(&p, &a.v.length) && svg_at_end(p);
            break;
        case SVG_COLOR:
            ok = svg_read_color(p, &a.v.color);
            break;
        case SVG_MATRIX:
            ok = svg_read_matrix(p, &a.v.matrix);
            break;
        case SVG_ASPECT:
            ok = svg_read_aspect(p, &a.v.aspect);
            break;
        case SVG_VIEWBOX:
            ok = svg_read_number(&p, &a.v.viewbox.x) && (svg_skip_comma(&p), svg_read_number(&p, &a.v.viewbox.y))
                    && (svg_skip_comma(&p), svg_read_number(&p, &a.v.viewbox.width)) && (svg_skip_comma(&p), svg_read_number(&p, &a.v.viewbox.height))
                    && svg_at_end(p) && a.v.viewbox.width >= 0.0f && a.v.viewbox.height >= 0.0f;
            break;
        case SVG_ID:
            ok = !!(a.text = svg_copy(text, wcslen(text)));
            break;
        case SVG_HREF:
            for (i = wcslen(p); i && svg_is_space(p[i - 1]); --i)
                ;
            ok = !!(a.text = svg_copy(p, i));
            break;
        case SVG_URL:
            ok = svg_is_word(p, L"none") || (a.text = svg_read_url(p, NULL));
            break;
        case SVG_PAINT:
        case SVG_DASHES:
        case SVG_POINTS:
        case SVG_PATH:
            if (!(a.object = svg_object_create(element->document->factory, type)))
                return E_OUTOFMEMORY;
            ok = type == SVG_PAINT ? svg_read_paint(p, a.object) : type == SVG_DASHES ? svg_read_dashes(p, a.object)
                    : type == SVG_POINTS ? svg_read_points(p, a.object) : svg_read_path(p, a.object);
            break;
        default:
            for (i = 0; !ok && words[type][i]; ++i)
            {
                if (*words[type][i] && svg_is_word(p, words[type][i]))
                {
                    a.v.e = i;
                    ok = TRUE;
                }
            }
            break;
    }
    hr = ok ? svg_set(element, &a) : E_INVALIDARG;
    if (FAILED(hr))
        svg_attribute_cleanup(&a);
    return hr;
}

/* "name: value; name: value" */
static void svg_set_style(struct svg_element *element, const WCHAR *style)
{
    const WCHAR *p = style, *colon, *end, *e;
    WCHAR *name, *value;
    int i;

    while (*p)
    {
        for (end = p; *end && *end != ';'; ++end)
            ;
        for (colon = p; colon < end && *colon != ':'; ++colon)
            ;
        if (colon < end)
        {
            svg_skip_space(&p);
            for (e = colon; e > p && svg_is_space(e[-1]); --e)
                ;
            name = svg_copy(p, e > p ? e - p : 0);
            value = svg_copy(colon + 1, end - colon - 1);
            if (name && value && (i = svg_find_name(name)) >= 0 && names[i].style)
                svg_set_text(element, i, value);
            free(name);
            free(value);
        }
        p = *end ? end + 1 : end;
    }
}

struct svg_writer { WCHAR *text; size_t size, count; };

static void svg_write(struct svg_writer *w, const WCHAR *text)
{
    size_t n = wcslen(text);

    if (!d2d_array_reserve((void **)&w->text, &w->size, w->count + n + 1, sizeof(*w->text)))
        return;
    memcpy(w->text + w->count, text, (n + 1) * sizeof(*text));
    w->count += n;
}

static void svg_write_number(struct svg_writer *w, float f, const WCHAR *before)
{
    WCHAR text[40];

    svg_write(w, before);
    swprintf(text, ARRAY_SIZE(text), L"%g", f);
    svg_write(w, text);
}

static void svg_write_color(struct svg_writer *w, const D2D1_COLOR_F *c)
{
    WCHAR text[16];

    swprintf(text, ARRAY_SIZE(text), L"#%02X%02X%02X", (int)(max(0.0f, min(1.0f, c->r)) * 255.0f + 0.5f), (int)(max(0.0f, min(1.0f, c->g)) * 255.0f + 0.5f),
            (int)(max(0.0f, min(1.0f, c->b)) * 255.0f + 0.5f));
    svg_write(w, text);
}

/* The value as a text; only the name of an element with id.  The caller frees it. */
static WCHAR *svg_value_text(const struct svg_attribute *a, BOOL id)
{
    static const WCHAR *const places[] = {L"none", L"xMinYMin", L"xMidYMin", L"xMaxYMin", L"xMinYMid", L"xMidYMid", L"xMaxYMid", L"xMinYMax", L"xMidYMax", L"xMaxYMax"};
    enum svg_type type = names[a->name].type;
    const struct svg_object *o = a->object;
    struct svg_writer w = {0};
    size_t i, k, n;

    svg_write(&w, L"");
    if (id)
    {
        if (type == SVG_ID || type == SVG_URL)
            svg_write(&w, a->text ? a->text : L"");
        else if (type == SVG_HREF && a->text[0] == '#')
            svg_write(&w, a->text + 1);
        else if (type == SVG_PAINT && o->id)
            svg_write(&w, o->id);
        else
        {
            free(w.text);
            return NULL;
        }
        return w.text;
    }
    if (a->inherited)
    {
        svg_write(&w, L"inherit");
        return w.text;
    }
    switch (type)
    {
        case SVG_FLOAT:
            svg_write_number(&w, a->v.f, L"");
            break;
        case SVG_LENGTH:
            svg_write_number(&w, a->v.length.value, L"");
            if (a->v.length.units)
                svg_write(&w, L"%");
            break;
        case SVG_COLOR:
            svg_write_color(&w, &a->v.color);
            break;
        case SVG_MATRIX:
            svg_write_number(&w, a->v.matrix._11, L"matrix(");
            svg_write_number(&w, a->v.matrix._12, L" ");
            svg_write_number(&w, a->v.matrix._21, L" ");
            svg_write_number(&w, a->v.matrix._22, L" ");
            svg_write_number(&w, a->v.matrix._31, L" ");
            svg_write_number(&w, a->v.matrix._32, L" ");
            svg_write(&w, L")");
            break;
        case SVG_ASPECT:
            svg_write(&w, a->v.aspect.defer ? L"defer " : L"");
            svg_write(&w, places[min(a->v.aspect.align, 9)]);
            svg_write(&w, a->v.aspect.slice ? L" slice" : L" meet");
            break;
        case SVG_VIEWBOX:
            svg_write_number(&w, a->v.viewbox.x, L"");
            svg_write_number(&w, a->v.viewbox.y, L" ");
            svg_write_number(&w, a->v.viewbox.width, L" ");
            svg_write_number(&w, a->v.viewbox.height, L" ");
            break;
        case SVG_ID:
        case SVG_HREF:
            svg_write(&w, a->text);
            break;
        case SVG_URL:
            svg_write(&w, a->text ? L"url(#" : L"none");
            svg_write(&w, a->text ? a->text : L"");
            svg_write(&w, a->text ? L")" : L"");
            break;
        case SVG_PAINT:
            if (o->paint >= PAINT_URI)
            {
                svg_write(&w, L"url(#");
                svg_write(&w, o->id ? o->id : L"");
                svg_write(&w, o->paint == PAINT_URI ? L")" : L") ");
            }
            if (o->paint == PAINT_NONE || o->paint == PAINT_URI_NONE)
                svg_write(&w, L"none");
            else if (o->paint == PAINT_CURRENT || o->paint == PAINT_URI_CURRENT)
                svg_write(&w, L"currentColor");
            else if (o->paint != PAINT_URI)
                svg_write_color(&w, &o->color);
            break;
        case SVG_DASHES:
            for (i = 0; i + 1 < o->count; i += 2)
            {
                svg_write_number(&w, o->numbers[i], i ? L" " : L"");
                if (o->numbers[i + 1])
                    svg_write(&w, L"%");
            }
            if (!o->count)
                svg_write(&w, L"none");
            break;
        case SVG_POINTS:
            for (i = 0; i + 1 < o->count; i += 2)
            {
                svg_write_number(&w, o->numbers[i], i ? L" " : L"");
                svg_write_number(&w, o->numbers[i + 1], L",");
            }
            break;
        case SVG_PATH:
            for (i = 0, n = 0; i < o->command_count; ++i)
            {
                WCHAR letter[2] = {command_letters[o->commands[i]], 0};

                svg_write(&w, letter);
                for (k = 0; k < command_numbers[o->commands[i]] && n < o->count; ++k)
                    svg_write_number(&w, o->numbers[n++], k ? L"," : L"");
            }
            break;
        default:
            svg_write(&w, words[type][a->v.e]);
            break;
    }
    return w.text;
}

/* ---- the tree ---- */

static const void * const svg_element_vtbl[];

static struct svg_element *svg_element_create(struct svg_document *document, enum svg_tag tag)
{
    struct svg_element *element;

    if (!(element = calloc(1, sizeof(*element))))
        return NULL;
    element->vtbl = svg_element_vtbl;
    element->document = document;
    element->tag = tag;
    list_init(&element->children);
    return element;
}

/* An element that is in no tree any more, and that no program holds.  What a program holds of its children lives on by itself. */
static void svg_element_free(struct svg_element *element)
{
    struct svg_element *child, *next;
    size_t i;

    LIST_FOR_EACH_ENTRY_SAFE(child, next, &element->children, struct svg_element, entry)
    {
        list_remove(&child->entry);
        child->parent = NULL;
        if (!child->refcount)
            svg_element_free(child);
    }
    for (i = 0; i < element->attribute_count; ++i)
        svg_attribute_cleanup(&element->attributes[i]);
    if (element->geometry)
        ID2D1Geometry_Release(element->geometry);
    if (element->picture)
        IWICBitmapSource_Release(element->picture);
    free(element->attributes);
    free(element->text);
    free(element);
}

static void svg_leave_parent(struct svg_element *element)
{
    if (element->parent)
        list_remove(&element->entry);
    else if (element->document && element->document->root == element)
        element->document->root = NULL;
    element->parent = NULL;
}

static struct svg_element *svg_find_id(struct svg_element *element, const WCHAR *id)
{
    const struct svg_attribute *a = svg_get(element, A_ID);
    struct svg_element *child, *found;

    if (a && !wcscmp(a->text, id))
        return element;
    LIST_FOR_EACH_ENTRY(child, &element->children, struct svg_element, entry)
        if ((found = svg_find_id(child, id)))
            return found;
    return NULL;
}

/* ---- XML ---- */

struct xml_name { const WCHAR *prefix, *name; size_t prefix_length, length; };
struct xml_pair { WCHAR *name, *value; unsigned int depth; };

struct xml
{
    struct svg_document *document;
    const WCHAR *p;
    struct xml_pair *entities, *spaces;         /* spaces: prefixes and what they stand for */
    size_t entities_size, entity_count, spaces_size, space_count;
};

static const WCHAR svg_space[] = L"http://www.w3.org/2000/svg", xlink_space[] = L"http://www.w3.org/1999/xlink";

static BOOL xml_add_pair(struct xml_pair **pairs, size_t *size, size_t *count, WCHAR *name, WCHAR *value, unsigned int depth)
{
    if (!name || !value || !d2d_array_reserve((void **)pairs, size, *count + 1, sizeof(**pairs)))
    {
        free(name);
        free(value);
        return FALSE;
    }
    (*pairs)[*count].name = name;
    (*pairs)[*count].value = value;
    (*pairs)[(*count)++].depth = depth;
    return TRUE;
}

static BOOL xml_name_start(WCHAR c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0xc0;
}

static BOOL xml_read_name(const WCHAR **p, struct xml_name *name)
{
    const WCHAR *q = *p;

    memset(name, 0, sizeof(*name));
    if (!xml_name_start(*q))
        return FALSE;
    for (name->name = q; xml_name_start(*q) || (*q >= '0' && *q <= '9') || *q == '-' || *q == '.' || *q == 0xb7; ++q)
        ;
    name->length = q - name->name;
    if (*q == ':' && xml_name_start(q[1]))
    {
        name->prefix = name->name;
        name->prefix_length = name->length;
        for (name->name = ++q; xml_name_start(*q) || (*q >= '0' && *q <= '9') || *q == '-' || *q == '.' || *q == 0xb7; ++q)
            ;
        name->length = q - name->name;
    }
    *p = q;
    return TRUE;
}

static BOOL xml_same_name(const struct xml_name *a, const struct xml_name *b)
{
    return a->length == b->length && a->prefix_length == b->prefix_length && !wcsncmp(a->name, b->name, a->length)
            && (!a->prefix_length || !wcsncmp(a->prefix, b->prefix, a->prefix_length));
}

/* A text without its marks (&lt; &#65; ...); white: line ends and tabs become spaces (values of attributes). */
static WCHAR *xml_text(struct xml *xml, const WCHAR *start, const WCHAR *end, BOOL white, unsigned int depth)
{
    static const struct { const WCHAR *name; WCHAR c; } known[] = {{L"lt", '<'}, {L"gt", '>'}, {L"amp", '&'}, {L"quot", '"'}, {L"apos", '\''}};
    struct svg_writer w = {0};
    WCHAR one[3];
    size_t i, n;

    svg_write(&w, L"");
    while (start < end)
    {
        const WCHAR *semicolon;

        one[0] = *start;
        one[1] = one[2] = 0;
        if (*start != '&')
        {
            if (white && svg_is_space(*start))
                one[0] = ' ';
            ++start;
            svg_write(&w, one);
            continue;
        }
        for (semicolon = ++start; semicolon < end && *semicolon != ';'; ++semicolon)
            ;
        n = semicolon - start;
        if (semicolon == end || !n)
            goto wrong;
        if (*start == '#')
        {
            BOOL hex = start[1] == 'x';
            unsigned int c = 0;

            for (start += hex ? 2 : 1, n = 0; start < semicolon; ++start, ++n)
            {
                if (*start >= '0' && *start <= '9')
                    c = c * (hex ? 16 : 10) + (*start - '0');
                else if (hex && (*start | 32) >= 'a' && (*start | 32) <= 'f')
                    c = c * 16 + (*start | 32) - 'a' + 10;
                else
                    goto wrong;
                if (c > 0x10ffff)
                    goto wrong;
            }
            if (!n || !c)
                goto wrong;
            if (c >= 0x10000)
            {
                one[0] = 0xd800 + ((c - 0x10000) >> 10);
                one[1] = 0xdc00 + ((c - 0x10000) & 0x3ff);
            }
            else
                one[0] = c;
            svg_write(&w, one);
        }
        else
        {
            for (i = 0; i < ARRAY_SIZE(known); ++i)
                if (wcslen(known[i].name) == n && !wcsncmp(known[i].name, start, n))
                    break;
            if (i < ARRAY_SIZE(known))
            {
                one[0] = known[i].c;
                svg_write(&w, one);
            }
            else
            {
                WCHAR *inner;

                for (i = 0; i < xml->entity_count; ++i)
                    if (wcslen(xml->entities[i].name) == n && !wcsncmp(xml->entities[i].name, start, n))
                        break;
                /* (one that holds itself, or that grows without end) */
                if (i == xml->entity_count || depth > 8 || w.count > 1000000)
                    goto wrong;
                if (!(inner = xml_text(xml, xml->entities[i].value, xml->entities[i].value + wcslen(xml->entities[i].value), white, depth + 1)))
                    goto wrong;
                svg_write(&w, inner);
                free(inner);
            }
        }
        start = semicolon + 1;
    }
    return w.text;

wrong:
    free(w.text);
    return NULL;
}

/* what stands between tags and is nothing: spaces (if they may be there), comments, instructions */
static BOOL xml_skip(struct xml *xml, BOOL spaces)
{
    const WCHAR *end;

    for (;;)
    {
        if (spaces)
            svg_skip_space(&xml->p);
        if (!wcsncmp(xml->p, L"<!--", 4))
        {
            if (!(end = wcsstr(xml->p + 4, L"--")) || end[2] != '>')
                return FALSE;
            xml->p = end + 3;
        }
        else if (!wcsncmp(xml->p, L"<?", 2))
        {
            if (!(end = wcsstr(xml->p + 2, L"?>")))
                return FALSE;
            xml->p = end + 2;
        }
        else
            return TRUE;
    }
}

static BOOL xml_quoted(const WCHAR **p, const WCHAR **start, const WCHAR **end)
{
    WCHAR quote = **p;

    if (quote != '"' && quote != '\'')
        return FALSE;
    for (*start = ++*p; **p && **p != quote; ++*p)
        ;
    if (!**p)
        return FALSE;
    *end = (*p)++;
    return TRUE;
}

static BOOL xml_doctype(struct xml *xml)
{
    const WCHAR *start, *end;
    struct xml_name name;
    WCHAR *text;

    for (xml->p += 9; *xml->p && *xml->p != '>' && *xml->p != '['; )
    {
        if (*xml->p == '"' || *xml->p == '\'')
        {
            if (!xml_quoted(&xml->p, &start, &end))
                return FALSE;
        }
        else
            ++xml->p;
    }
    if (*xml->p == '[')
    {
        for (++xml->p; *xml->p && *xml->p != ']'; )
        {
            if (!xml_skip(xml, TRUE))
                return FALSE;
            if (!wcsncmp(xml->p, L"<!ENTITY", 8) && svg_is_space(xml->p[8]))
            {
                xml->p += 8;
                svg_skip_space(&xml->p);
                if (xml_read_name(&xml->p, &name) && (svg_skip_space(&xml->p), xml_quoted(&xml->p, &start, &end)))
                {
                    text = svg_copy(start, end - start);
                    if (!xml_add_pair(&xml->entities, &xml->entities_size, &xml->entity_count, svg_copy(name.name, name.length), text, 0))
                        return FALSE;
                }
            }
            if (*xml->p == '<' || (*xml->p && *xml->p != ']'))
            {
                while (*xml->p && *xml->p != '>')
                {
                    if (*xml->p == '"' || *xml->p == '\'')
                    {
                        if (!xml_quoted(&xml->p, &start, &end))
                            return FALSE;
                    }
                    else
                        ++xml->p;
                }
                if (*xml->p)
                    ++xml->p;
            }
        }
        if (*xml->p++ != ']')
            return FALSE;
        svg_skip_space(&xml->p);
    }
    return *xml->p++ == '>';
}

/* what the prefix of a name stands for; NULL: not known */
static const WCHAR *xml_space_of(const struct xml *xml, const struct xml_name *name)
{
    size_t i;

    for (i = xml->space_count; i--; )
        if (wcslen(xml->spaces[i].name) == name->prefix_length && !wcsncmp(xml->spaces[i].name, name->prefix ? name->prefix : L"", name->prefix_length))
            return xml->spaces[i].value;
    if (!name->prefix_length)
        return L"";
    return name->prefix_length == 3 && !wcsncmp(name->prefix, L"xml", 3) ? L"xml" : NULL;
}

struct xml_attribute { struct xml_name name; WCHAR *value; };

/* An element with all that lies in it, xml->p behind its '<'; it goes into parent (NULL: it is the first one).  One that Direct2D does not know is read
 * for its mistakes only (wanted FALSE).  out: the element */
static BOOL xml_element(struct xml *xml, struct svg_element *parent, BOOL wanted, unsigned int depth, struct svg_element **out)
{
    struct xml_attribute *attributes = NULL;
    size_t size = 0, count = 0, i, spaces = xml->space_count;
    struct svg_element *element = NULL, *child;
    const WCHAR *start, *end, *space;
    WCHAR *text, *style = NULL;
    struct xml_name name, last;
    BOOL ok = FALSE, empty;
    struct svg_writer w = {0};
    unsigned int tag;
    int n;

    *out = NULL;
    if (depth > 500 || !xml_read_name(&xml->p, &name))
        return FALSE;
    for (;;)
    {
        struct xml_attribute a;

        start = xml->p;
        svg_skip_space(&xml->p);
        if (*xml->p == '>' || *xml->p == '/')
            break;
        if (xml->p == start || !xml_read_name(&xml->p, &a.name))
            goto done;
        svg_skip_space(&xml->p);
        if (*xml->p++ != '=')
            goto done;
        svg_skip_space(&xml->p);
        if (!xml_quoted(&xml->p, &start, &end))
            goto done;
        for (i = 0; start + i < end; ++i)
            if (start[i] == '<')
                goto done;
        for (i = 0; i < count; ++i)
            if (xml_same_name(&attributes[i].name, &a.name))
                goto done;
        if (!(a.value = xml_text(xml, start, end, TRUE, 0)))
            goto done;
        if (!d2d_array_reserve((void **)&attributes, &size, count + 1, sizeof(*attributes)))
        {
            free(a.value);
            goto done;
        }
        attributes[count++] = a;
        if (a.name.prefix_length == 5 && !wcsncmp(a.name.prefix, L"xmlns", 5))
            text = svg_copy(a.name.name, a.name.length);
        else if (!a.name.prefix_length && a.name.length == 5 && !wcsncmp(a.name.name, L"xmlns", 5))
            text = svg_copy(L"", 0);
        else
            continue;
        if (!xml_add_pair(&xml->spaces, &xml->spaces_size, &xml->space_count, text, svg_copy(a.value, wcslen(a.value)), depth))
            goto done;
    }
    if ((empty = *xml->p == '/'))
        ++xml->p;
    if (*xml->p++ != '>' || !(space = xml_space_of(xml, &name)))
        goto done;

    if (wanted && (!*space || !wcscmp(space, svg_space)))
    {
        for (tag = 1; tag < ARRAY_SIZE(tags); ++tag)
            if (wcslen(tags[tag]) == name.length && !wcsncmp(tags[tag], name.name, name.length))
                break;
        if (tag < ARRAY_SIZE(tags) && (parent || tag == TAG_SVG) && !(element = svg_element_create(xml->document, tag)))
            goto done;
    }
    if (!element && !depth)
        goto done;
    for (i = 0; i < count; ++i)
    {
        const struct xml_name *a = &attributes[i].name;
        WCHAR short_name[32];

        if (a->prefix_length == 5 && !wcsncmp(a->prefix, L"xmlns", 5))
            continue;
        if (!(space = a->prefix_length ? xml_space_of(xml, a) : L""))
            goto done;
        if (!element || a->length >= ARRAY_SIZE(short_name))
            continue;
        memcpy(short_name, a->name, a->length * sizeof(WCHAR));
        short_name[a->length] = 0;
        if (*space)
        {
            if (!wcscmp(space, xlink_space) && !wcscmp(short_name, L"href"))
                svg_set_text(element, A_HREF, attributes[i].value);
        }
        else if (!wcscmp(short_name, L"style"))
            style = attributes[i].value;
        else if ((n = svg_find_name(short_name)) >= 0)
            svg_set_text(element, n, attributes[i].value);
    }
    if (style)
        svg_set_style(element, style);

    while (!empty)
    {
        for (start = xml->p; *xml->p && *xml->p != '<'; ++xml->p)
            ;
        if (!*xml->p)
            goto done;
        if (xml->p > start)
        {
            if (!(text = xml_text(xml, start, xml->p, FALSE, 0)))
                goto done;
            svg_write(&w, text);
            free(text);
        }
        if (!wcsncmp(xml->p, L"<![CDATA[", 9))
        {
            if (!(end = wcsstr(xml->p, L"]]>")) || !(text = svg_copy(xml->p + 9, end - xml->p - 9)))
                goto done;
            svg_write(&w, text);
            free(text);
            xml->p = end + 3;
            continue;
        }
        if (xml->p[1] == '!' || xml->p[1] == '?')
        {
            start = xml->p;
            if (!xml_skip(xml, FALSE) || xml->p == start)
                goto done;
            continue;
        }
        if (xml->p[1] == '/')
        {
            xml->p += 2;
            if (!xml_read_name(&xml->p, &last) || !xml_same_name(&name, &last))
                goto done;
            svg_skip_space(&xml->p);
            if (*xml->p++ != '>')
                goto done;
            break;
        }
        ++xml->p;
        if (!xml_element(xml, element, wanted && element, depth + 1, &child))
            goto done;
    }
    if (element && w.count && (element->tag == TAG_TITLE || element->tag == TAG_DESC) && (child = svg_element_create(xml->document, TAG_TEXT)))
    {
        child->text = svg_copy(w.text, w.count);
        child->parent = element;
        list_add_tail(&element->children, &child->entry);
    }
    ok = TRUE;

done:
    free(w.text);
    for (i = 0; i < count; ++i)
        free(attributes[i].value);
    free(attributes);
    while (xml->space_count > spaces)
    {
        free(xml->spaces[--xml->space_count].name);
        free(xml->spaces[xml->space_count].value);
    }
    if (element)
    {
        if (!ok)
            svg_element_free(element);
        else
        {
            if (parent)
            {
                element->parent = parent;
                list_add_tail(&parent->children, &element->entry);
            }
            *out = element;
        }
    }
    return ok;
}

/* the bytes of a document as a text */
static WCHAR *xml_decode(const BYTE *data, size_t size)
{
    UINT code_page = CP_UTF8;
    WCHAR *text;
    size_t i;
    int n;

    if (size >= 2 && ((data[0] == 0xff && data[1] == 0xfe) || (data[0] == '<' && !data[1])))
    {
        i = data[0] == 0xff ? 2 : 0;
        return svg_copy((const WCHAR *)(data + i), (size - i) / sizeof(WCHAR));
    }
    if (size >= 2 && ((data[0] == 0xfe && data[1] == 0xff) || (!data[0] && data[1] == '<')))
    {
        i = data[0] == 0xfe ? 2 : 0;
        if ((text = svg_copy((const WCHAR *)(data + i), (size - i) / sizeof(WCHAR))))
            for (n = 0; n < (size - i) / sizeof(WCHAR); ++n)
                text[n] = text[n] >> 8 | text[n] << 8;
        return text;
    }
    if (size >= 3 && data[0] == 0xef && data[1] == 0xbb && data[2] == 0xbf)
    {
        data += 3;
        size -= 3;
    }
    else if (size > 5 && !memcmp(data, "<?xml", 5))
    {
        char head[200], *p;

        n = min(size, sizeof(head) - 1);
        memcpy(head, data, n);
        head[n] = 0;
        if ((p = strstr(head, "?>")))
            *p = 0;
        if ((p = strstr(head, "encoding")) && (p = strpbrk(p, "\"'")))
        {
            ++p;
            if (!_strnicmp(p, "windows-125", 11) && p[11] >= '0' && p[11] <= '8')
                code_page = 1250 + p[11] - '0';
            else if (!_strnicmp(p, "iso-8859-1", 10) || !_strnicmp(p, "us-ascii", 8))
                code_page = 1252;
        }
    }
    if (!size || size > INT_MAX || !(n = MultiByteToWideChar(code_page, 0, (const char *)data, size, NULL, 0)))
        return NULL;
    if ((text = malloc((n + 1) * sizeof(*text))))
    {
        MultiByteToWideChar(code_page, 0, (const char *)data, size, text, n);
        text[n] = 0;
    }
    return text;
}

static HRESULT svg_read_document(struct svg_document *document, IStream *stream, struct svg_element **root)
{
    struct xml xml = {document};
    BYTE *data = NULL;
    size_t size = 0, count = 0;
    WCHAR *text;
    ULONG read;
    HRESULT hr;
    BOOL ok;

    *root = NULL;
    do
    {
        if (count > 256 * 1024 * 1024 || !d2d_array_reserve((void **)&data, &size, count + 65536, 1))
        {
            free(data);
            return E_OUTOFMEMORY;
        }
        read = 0;
        if (FAILED(hr = IStream_Read(stream, data + count, 65536, &read)))
        {
            free(data);
            return hr;
        }
        count += read;
    } while (read);

    text = count ? xml_decode(data, count) : NULL;
    free(data);
    if (!text)
        return E_INVALIDARG;
    xml.p = text;
    ok = xml_skip(&xml, TRUE);
    if (ok && !wcsncmp(xml.p, L"<!DOCTYPE", 9))
        ok = xml_doctype(&xml) && xml_skip(&xml, TRUE);
    if (ok)
        ok = *xml.p++ == '<' && xml_element(&xml, NULL, TRUE, 0, root) && xml_skip(&xml, TRUE) && !*xml.p;
    while (xml.entity_count)
    {
        free(xml.entities[--xml.entity_count].name);
        free(xml.entities[xml.entity_count].value);
    }
    free(xml.entities);
    free(xml.spaces);
    free(text);
    if (!ok)
    {
        if (*root)
            svg_element_free(*root);
        *root = NULL;
        WARN("This is no document, or one with mistakes.\n");
        return E_INVALIDARG;
    }
    return S_OK;
}

/* ---- shapes ---- */

static float svg_length_value(const struct svg_length *length, float whole)
{
    return length->units ? length->value * whole / 100.0f : length->value;
}

static float svg_get_length(const struct svg_element *element, enum svg_name name, float whole, float otherwise)
{
    const struct svg_attribute *a = svg_get(element, name);

    return a ? svg_length_value(&a->v.length, whole) : otherwise;
}

static float svg_diagonal(float width, float height)
{
    return sqrtf((width * width + height * height) / 2.0f);
}

struct svg_pen { ID2D1GeometrySink *sink; D2D1_POINT_2F at, start, control; BOOL open; };

static void svg_pen_need_figure(struct svg_pen *pen)
{
    if (!pen->open)
        ID2D1GeometrySink_BeginFigure(pen->sink, pen->at, D2D1_FIGURE_BEGIN_FILLED);
    pen->open = TRUE;
}

static void svg_pen_end(struct svg_pen *pen, D2D1_FIGURE_END end)
{
    if (pen->open)
        ID2D1GeometrySink_EndFigure(pen->sink, end);
    pen->open = FALSE;
}

static void svg_pen_arc(struct svg_pen *pen, const float *v, D2D1_POINT_2F to)
{
    float rx = fabsf(v[0]), ry = fabsf(v[1]), s = sinf(v[2] * M_PI / 180.0f), c = cosf(v[2] * M_PI / 180.0f), x, y, k;
    float dx = (pen->at.x - to.x) / 2.0f, dy = (pen->at.y - to.y) / 2.0f;
    D2D1_ARC_SEGMENT arc;

    if (to.x == pen->at.x && to.y == pen->at.y)
        return;
    if (rx == 0.0f || ry == 0.0f)
    {
        ID2D1GeometrySink_AddLine(pen->sink, to);
        return;
    }
    x = c * dx + s * dy;                /* radii that do not reach grow */
    y = -s * dx + c * dy;
    k = x * x / (rx * rx) + y * y / (ry * ry);
    if (k > 1.0f)
    {
        rx *= sqrtf(k);
        ry *= sqrtf(k);
    }
    arc.point = to;
    arc.size.width = rx;
    arc.size.height = ry;
    arc.rotationAngle = v[2];
    arc.sweepDirection = v[4] ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE;
    arc.arcSize = v[3] ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL;
    ID2D1GeometrySink_AddArc(pen->sink, &arc);
}

static HRESULT svg_path_geometry(const struct svg_object *path, D2D1_FILL_MODE mode, ID2D1PathGeometry **out)
{
    struct svg_pen pen = {0};
    ID2D1PathGeometry *geometry;
    const float *v = path->numbers;
    UINT32 command, last = CMD_COUNT;
    size_t i, k, used = 0;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = ID2D1Factory_CreatePathGeometry(path->factory, &geometry)))
        return hr;
    if (FAILED(hr = ID2D1PathGeometry_Open(geometry, &pen.sink)))
    {
        ID2D1PathGeometry_Release(geometry);
        return hr;
    }
    ID2D1GeometrySink_SetFillMode(pen.sink, mode);
    if (path->type == SVG_POINTS)
    {
        for (i = 0; i + 1 < path->count; i += 2)
        {
            pen.at.x = v[i];
            pen.at.y = v[i + 1];
            if (i)
                ID2D1GeometrySink_AddLine(pen.sink, pen.at);
            else
                svg_pen_need_figure(&pen);
        }
        svg_pen_end(&pen, D2D1_FIGURE_END_OPEN);
    }
    else for (i = 0; i < path->command_count; ++i)
    {
        D2D1_BEZIER_SEGMENT cubic;
        D2D1_QUADRATIC_BEZIER_SEGMENT quad;
        D2D1_POINT_2F to = pen.at, by = {0.0f, 0.0f};

        command = path->commands[i];
        if (command >= CMD_COUNT || used + command_numbers[command] > path->count)
            break;
        /* the relative ones have the even numbers up to VERTICAL and those after it; all of them are one behind the others */
        if (command == CMD_MOVE_REL || command == CMD_LINE_REL || command == CMD_CUBIC_REL || command == CMD_QUAD_REL || command == CMD_ARC_REL
                || command == CMD_HORIZONTAL_REL || command == CMD_VERTICAL_REL || command == CMD_CUBIC_SMOOTH_REL || command == CMD_QUAD_SMOOTH_REL)
        {
            by = pen.at;
            --command;
        }
        k = command_numbers[command];
        if (command == CMD_HORIZONTAL)
            to.x = by.x + v[0];
        else if (command == CMD_VERTICAL)
            to.y = by.y + v[0];
        else if (k >= 2)
        {
            to.x = by.x + v[k - 2];
            to.y = by.y + v[k - 1];
        }
        if (command == CMD_CLOSE)
        {
            svg_pen_end(&pen, D2D1_FIGURE_END_CLOSED);
            pen.at = pen.start;
        }
        else if (command == CMD_MOVE)
        {
            svg_pen_end(&pen, D2D1_FIGURE_END_OPEN);
            pen.at = pen.start = to;
        }
        else
        {
            svg_pen_need_figure(&pen);
            switch (command)
            {
                case CMD_CUBIC:
                case CMD_CUBIC_SMOOTH:
                    if (command == CMD_CUBIC)
                    {
                        cubic.point1.x = by.x + v[0];
                        cubic.point1.y = by.y + v[1];
                    }
                    else
                    {
                        cubic.point1 = pen.at;
                        if (last == CMD_CUBIC || last == CMD_CUBIC_SMOOTH)
                        {
                            cubic.point1.x += pen.at.x - pen.control.x;
                            cubic.point1.y += pen.at.y - pen.control.y;
                        }
                    }
                    cubic.point2.x = by.x + v[k - 4];
                    cubic.point2.y = by.y + v[k - 3];
                    cubic.point3 = to;
                    ID2D1GeometrySink_AddBezier(pen.sink, &cubic);
                    pen.control = cubic.point2;
                    break;
                case CMD_QUAD:
                case CMD_QUAD_SMOOTH:
                    if (command == CMD_QUAD)
                    {
                        quad.point1.x = by.x + v[0];
                        quad.point1.y = by.y + v[1];
                    }
                    else
                    {
                        quad.point1 = pen.at;
                        if (last == CMD_QUAD || last == CMD_QUAD_SMOOTH)
                        {
                            quad.point1.x += pen.at.x - pen.control.x;
                            quad.point1.y += pen.at.y - pen.control.y;
                        }
                    }
                    quad.point2 = to;
                    ID2D1GeometrySink_AddQuadraticBezier(pen.sink, &quad);
                    pen.control = quad.point1;
                    break;
                case CMD_ARC:
                    svg_pen_arc(&pen, v, to);
                    break;
                default:
                    ID2D1GeometrySink_AddLine(pen.sink, to);
                    break;
            }
            pen.at = to;
        }
        last = command;
        v += k;
        used += k;
    }
    svg_pen_end(&pen, D2D1_FIGURE_END_OPEN);
    hr = ID2D1GeometrySink_Close(pen.sink);
    ID2D1GeometrySink_Release(pen.sink);
    if (FAILED(hr))
        ID2D1PathGeometry_Release(geometry);
    else
        *out = geometry;
    return hr;
}

/* The shape of an element in a room of width x height; NULL: it has none.  The element keeps it. */
static ID2D1Geometry *svg_shape(struct svg_element *element, float width, float height, D2D1_FILL_MODE mode)
{
    LONG version = element->document->version;
    ID2D1Factory *factory = element->document->factory;
    const struct svg_attribute *a;
    struct svg_object points = {0};
    ID2D1Geometry *geometry = NULL;
    D2D1_ROUNDED_RECT rect;
    D2D1_ELLIPSE ellipse;
    float v[4];

    if (element->geometry && element->version == version && element->width == width && element->height == height && element->mode == mode)
        return element->geometry;
    if (element->geometry)
        ID2D1Geometry_Release(element->geometry);
    element->geometry = NULL;

    switch (element->tag)
    {
        case TAG_RECT:
            rect.rect.left = svg_get_length(element, A_X, width, 0.0f);
            rect.rect.top = svg_get_length(element, A_Y, height, 0.0f);
            v[0] = svg_get_length(element, A_WIDTH, width, 0.0f);
            v[1] = svg_get_length(element, A_HEIGHT, height, 0.0f);
            if (!(v[0] > 0.0f) || !(v[1] > 0.0f))
                break;
            rect.rect.right = rect.rect.left + v[0];
            rect.rect.bottom = rect.rect.top + v[1];
            rect.radiusX = svg_get_length(element, A_RX, width, -1.0f);
            rect.radiusY = svg_get_length(element, A_RY, height, -1.0f);
            if (rect.radiusX < 0.0f)
                rect.radiusX = max(0.0f, rect.radiusY);
            if (rect.radiusY < 0.0f)
                rect.radiusY = rect.radiusX;
            rect.radiusX = min(rect.radiusX, v[0] / 2.0f);
            rect.radiusY = min(rect.radiusY, v[1] / 2.0f);
            if (rect.radiusX > 0.0f && rect.radiusY > 0.0f)
                ID2D1Factory_CreateRoundedRectangleGeometry(factory, &rect, (ID2D1RoundedRectangleGeometry **)&geometry);
            else
                ID2D1Factory_CreateRectangleGeometry(factory, &rect.rect, (ID2D1RectangleGeometry **)&geometry);
            break;
        case TAG_CIRCLE:
        case TAG_ELLIPSE:
            ellipse.point.x = svg_get_length(element, A_CX, width, 0.0f);
            ellipse.point.y = svg_get_length(element, A_CY, height, 0.0f);
            if (element->tag == TAG_CIRCLE)
                ellipse.radiusX = ellipse.radiusY = svg_get_length(element, A_R, svg_diagonal(width, height), 0.0f);
            else
            {
                ellipse.radiusX = svg_get_length(element, A_RX, width, 0.0f);
                ellipse.radiusY = svg_get_length(element, A_RY, height, 0.0f);
            }
            if (ellipse.radiusX > 0.0f && ellipse.radiusY > 0.0f)
                ID2D1Factory_CreateEllipseGeometry(factory, &ellipse, (ID2D1EllipseGeometry **)&geometry);
            break;
        case TAG_LINE:
            v[0] = svg_get_length(element, A_X1, width, 0.0f);
            v[1] = svg_get_length(element, A_Y1, height, 0.0f);
            v[2] = svg_get_length(element, A_X2, width, 0.0f);
            v[3] = svg_get_length(element, A_Y2, height, 0.0f);
            points.type = SVG_POINTS;
            points.factory = factory;
            points.numbers = v;
            points.count = 4;
            svg_path_geometry(&points, mode, (ID2D1PathGeometry **)&geometry);
            break;
        case TAG_POLYLINE:
            if ((a = svg_get(element, A_POINTS)))
                svg_path_geometry(a->object, mode, (ID2D1PathGeometry **)&geometry);
            break;
        case TAG_POLYGON:
            if ((a = svg_get(element, A_POINTS)) && a->object->count >= 4)
            {
                /* the same as a path that is closed */
                size_t i;

                points.type = SVG_PATH;
                points.factory = factory;
                points.numbers = a->object->numbers;
                points.count = a->object->count & ~1;
                points.command_count = points.count / 2 + 1;
                if ((points.commands = malloc(points.command_count * sizeof(*points.commands))))
                {
                    for (i = 0; i < points.command_count; ++i)
                        points.commands[i] = !i ? CMD_MOVE : i + 1 < points.command_count ? CMD_LINE : CMD_CLOSE;
                    svg_path_geometry(&points, mode, (ID2D1PathGeometry **)&geometry);
                    free(points.commands);
                }
            }
            break;
        case TAG_PATH:
            if ((a = svg_get(element, A_D)))
                svg_path_geometry(a->object, mode, (ID2D1PathGeometry **)&geometry);
            break;
        default:
            break;
    }
    element->geometry = geometry;
    element->version = version;
    element->width = width;
    element->height = height;
    element->mode = mode;
    return geometry;
}

/* ---- drawing ---- */

/* What an element hands on to those inside it. */
struct svg_style
{
    const struct svg_object *fill, *stroke;     /* NULL: nothing is said (black, none) */
    const struct svg_object *dashes;
    float fill_opacity, stroke_opacity, miter;
    struct svg_length stroke_width, dash_offset;
    UINT32 cap, join, fill_mode, clip_mode, visibility;
    D2D1_COLOR_F color;
    float width, height;                        /* the room percentages mean */
};

struct svg_drawing
{
    ID2D1DeviceContext *context;
    struct svg_document *document;
    unsigned int depth;
};

static void svg_apply(const struct svg_element *element, struct svg_style *style)
{
    size_t i;

    for (i = 0; i < element->attribute_count; ++i)
    {
        const struct svg_attribute *a = &element->attributes[i];

        if (a->inherited)
            continue;
        switch (a->name)
        {
            case A_COLOR: style->color = a->v.color; break;
            case A_FILL: style->fill = a->object; break;
            case A_FILL_OPACITY: style->fill_opacity = max(0.0f, min(1.0f, a->v.f)); break;
            case A_FILL_RULE: style->fill_mode = a->v.e; break;
            case A_CLIP_RULE: style->clip_mode = a->v.e; break;
            case A_STROKE: style->stroke = a->object; break;
            case A_STROKE_DASHES: style->dashes = a->object; break;
            case A_STROKE_DASH_OFFSET: style->dash_offset = a->v.length; break;
            case A_STROKE_CAP: style->cap = a->v.e; break;
            case A_STROKE_JOIN: style->join = a->v.e; break;
            case A_STROKE_MITER: style->miter = a->v.f; break;
            case A_STROKE_OPACITY: style->stroke_opacity = max(0.0f, min(1.0f, a->v.f)); break;
            case A_STROKE_WIDTH: style->stroke_width = a->v.length; break;
            case A_VISIBILITY: style->visibility = a->v.e; break;
            default: break;
        }
    }
}

static struct svg_element *svg_linked(struct svg_document *document, const WCHAR *id)
{
    return id && document->root ? svg_find_id(document->root, id) : NULL;
}

static struct svg_element *svg_href(struct svg_element *element)
{
    const struct svg_attribute *a = svg_get(element, A_HREF);

    return a && a->text[0] == '#' ? svg_linked(element->document, a->text + 1) : NULL;
}

/* an attribute of a gradient, or of the one it links to */
static const struct svg_attribute *svg_gradient_get(struct svg_element *gradient, enum svg_name name)
{
    const struct svg_attribute *a;
    unsigned int i;

    for (i = 0; gradient && i < 16; ++i)
    {
        if ((a = svg_get(gradient, name)))
            return a;
        gradient = svg_href(gradient);
        if (gradient && gradient->tag != TAG_LINEAR && gradient->tag != TAG_RADIAL)
            break;
    }
    return NULL;
}

static float svg_gradient_length(struct svg_element *gradient, enum svg_name name, BOOL box, float whole, float otherwise)
{
    const struct svg_attribute *a = svg_gradient_get(gradient, name);
    struct svg_length length = {otherwise, 1};

    if (a)
        length = a->v.length;
    return svg_length_value(&length, box ? 1.0f : whole);
}

static unsigned int svg_gradient_stops(struct svg_drawing *drawing, struct svg_element *gradient, D2D1_GRADIENT_STOP **out)
{
    D2D1_GRADIENT_STOP *stops = NULL;
    size_t size = 0, count = 0;
    struct svg_element *child;
    unsigned int i;

    for (i = 0; gradient && i < 16 && !count; ++i)
    {
        LIST_FOR_EACH_ENTRY(child, &gradient->children, struct svg_element, entry)
        {
            const struct svg_attribute *color, *opacity, *current;
            D2D1_GRADIENT_STOP stop = {0};

            if (child->tag != TAG_STOP || !d2d_array_reserve((void **)&stops, &size, count + 1, sizeof(*stops)))
                continue;
            stop.position = max(0.0f, min(1.0f, svg_get_length(child, A_OFFSET, 1.0f, 0.0f)));
            if (count)
                stop.position = max(stop.position, stops[count - 1].position);
            stop.color.a = 1.0f;
            if ((color = svg_get(child, A_STOP_COLOR)))
            {
                stop.color = color->object->color;
                if (color->object->paint == PAINT_CURRENT)
                {
                    struct svg_element *e;

                    for (e = child, current = NULL; e && !(current = svg_get(e, A_COLOR)); e = e->parent)
                        ;
                    if (current)
                        stop.color = current->v.color;
                }
            }
            if ((opacity = svg_get(child, A_STOP_OPACITY)))
                stop.color.a = max(0.0f, min(1.0f, opacity->v.f));
            stops[count++] = stop;
        }
        gradient = svg_href(gradient);
        if (gradient && gradient->tag != TAG_LINEAR && gradient->tag != TAG_RADIAL)
            break;
    }
    *out = stops;
    return count;
}

/* NULL: nothing is painted */
static ID2D1Brush *svg_gradient_brush(struct svg_drawing *drawing, struct svg_element *gradient, ID2D1Geometry *shape, const struct svg_style *style,
        float opacity)
{
    D2D1_BRUSH_PROPERTIES properties = {opacity, svg_identity};
    ID2D1GradientStopCollection *collection = NULL;
    const struct svg_attribute *a;
    D2D1_GRADIENT_STOP *stops;
    ID2D1Brush *brush = NULL;
    D2D1_MATRIX_3X2_F place;
    unsigned int count;
    D2D1_RECT_F bounds;
    BOOL box, solid;

    if (!(count = svg_gradient_stops(drawing, gradient, &stops)))
    {
        free(stops);
        return NULL;
    }
    solid = count == 1;
    box = !(a = svg_gradient_get(gradient, A_GRADIENT_UNITS)) || a->v.e;
    if ((a = svg_gradient_get(gradient, A_GRADIENT_TRANSFORM)))
        properties.transform = a->v.matrix;
    if (box)
    {
        if (FAILED(ID2D1Geometry_GetBounds(shape, NULL, &bounds)) || !(bounds.right > bounds.left) || !(bounds.bottom > bounds.top))
        {
            free(stops);
            return NULL;
        }
        place = svg_matrix(bounds.right - bounds.left, 0.0f, 0.0f, bounds.bottom - bounds.top, bounds.left, bounds.top);
        properties.transform = svg_multiply(&properties.transform, &place);
    }
    if (!solid && FAILED(ID2D1RenderTarget_CreateGradientStopCollection((ID2D1RenderTarget *)drawing->context, stops, count, D2D1_GAMMA_2_2,
            (a = svg_gradient_get(gradient, A_SPREAD)) ? a->v.e : D2D1_EXTEND_MODE_CLAMP, &collection)))
        solid = TRUE;
    if (!solid && gradient->tag == TAG_LINEAR)
    {
        D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES line;

        line.startPoint.x = svg_gradient_length(gradient, A_X1, box, style->width, 0.0f);
        line.startPoint.y = svg_gradient_length(gradient, A_Y1, box, style->height, 0.0f);
        line.endPoint.x = svg_gradient_length(gradient, A_X2, box, style->width, 100.0f);
        line.endPoint.y = svg_gradient_length(gradient, A_Y2, box, style->height, 0.0f);
        if (!(solid = line.startPoint.x == line.endPoint.x && line.startPoint.y == line.endPoint.y))
            ID2D1RenderTarget_CreateLinearGradientBrush((ID2D1RenderTarget *)drawing->context, &line, &properties, collection,
                    (ID2D1LinearGradientBrush **)&brush);
    }
    else if (!solid)
    {
        D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES circle;
        float x, y, d;

        circle.center.x = svg_gradient_length(gradient, A_CX, box, style->width, 50.0f);
        circle.center.y = svg_gradient_length(gradient, A_CY, box, style->height, 50.0f);
        circle.radiusX = circle.radiusY = svg_gradient_length(gradient, A_R, box, svg_diagonal(style->width, style->height), 50.0f);
        x = (svg_gradient_get(gradient, A_FX) ? svg_gradient_length(gradient, A_FX, box, style->width, 0.0f) : circle.center.x) - circle.center.x;
        y = (svg_gradient_get(gradient, A_FY) ? svg_gradient_length(gradient, A_FY, box, style->height, 0.0f) : circle.center.y) - circle.center.y;
        if ((d = sqrtf(x * x + y * y)) > circle.radiusX * 0.999f)
        {
            x *= circle.radiusX * 0.999f / d;
            y *= circle.radiusX * 0.999f / d;
        }
        circle.gradientOriginOffset.x = x;
        circle.gradientOriginOffset.y = y;
        if (!(solid = !(circle.radiusX > 0.0f)))
            ID2D1RenderTarget_CreateRadialGradientBrush((ID2D1RenderTarget *)drawing->context, &circle, &properties, collection,
                    (ID2D1RadialGradientBrush **)&brush);
    }
    if (solid)
    {
        D2D1_COLOR_F color = stops[count - 1].color;

        color.a *= opacity;
        ID2D1RenderTarget_CreateSolidColorBrush((ID2D1RenderTarget *)drawing->context, &color, NULL, (ID2D1SolidColorBrush **)&brush);
    }
    if (collection)
        ID2D1GradientStopCollection_Release(collection);
    free(stops);
    return brush;
}

/* paint_opacity: fill-opacity, stroke-opacity; opacity: of the element, when it is not a layer */
static ID2D1Brush *svg_brush(struct svg_drawing *drawing, const struct svg_object *paint, ID2D1Geometry *shape, const struct svg_style *style,
        float paint_opacity, float opacity)
{
    enum svg_paint_type type = paint ? paint->paint : PAINT_COLOR;
    D2D1_COLOR_F color = {0.0f, 0.0f, 0.0f, 1.0f};
    struct svg_element *server;
    ID2D1Brush *brush = NULL;

    if (type >= PAINT_URI)
    {
        if ((server = svg_linked(drawing->document, paint->id)) && (server->tag == TAG_LINEAR || server->tag == TAG_RADIAL))
            return svg_gradient_brush(drawing, server, shape, style, opacity);
        type = type == PAINT_URI_NONE ? PAINT_NONE : type == PAINT_URI_CURRENT ? PAINT_CURRENT : PAINT_COLOR;
    }
    if (type == PAINT_NONE)
        return NULL;
    if (type == PAINT_CURRENT)
        color = style->color;
    else if (paint)
        color = paint->color;
    color.a *= paint_opacity * opacity;
    ID2D1RenderTarget_CreateSolidColorBrush((ID2D1RenderTarget *)drawing->context, &color, NULL, (ID2D1SolidColorBrush **)&brush);
    return brush;
}

static ID2D1StrokeStyle *svg_stroke_style(struct svg_drawing *drawing, const struct svg_style *style, float width)
{
    float diagonal = svg_diagonal(style->width, style->height), sum = 0.0f, *dashes = NULL;
    D2D1_STROKE_STYLE_PROPERTIES properties;
    ID2D1StrokeStyle *stroke = NULL;
    unsigned int i, n = 0;

    if (style->dashes && (n = style->dashes->count / 2) && (dashes = malloc(2 * n * sizeof(*dashes))))
    {
        for (i = 0; i < n; ++i)
        {
            struct svg_length length = {style->dashes->numbers[2 * i], style->dashes->numbers[2 * i + 1]};

            dashes[i] = dashes[n + i] = svg_length_value(&length, diagonal) / width;
            sum += dashes[i];
        }
        if (n & 1)
            n *= 2;                     /* an odd number is taken twice */
    }
    if (!(sum > 0.0f))
        n = 0;
    properties.startCap = properties.endCap = properties.dashCap = style->cap;
    properties.lineJoin = style->join;
    properties.miterLimit = max(1.0f, style->miter);
    properties.dashStyle = n ? D2D1_DASH_STYLE_CUSTOM : D2D1_DASH_STYLE_SOLID;
    properties.dashOffset = n ? svg_length_value(&style->dash_offset, diagonal) / width : 0.0f;
    ID2D1Factory_CreateStrokeStyle(drawing->document->factory, &properties, n ? dashes : NULL, n, &stroke);
    free(dashes);
    return stroke;
}

/* All that an element and those inside it cover, for a clip path; the transform of the element is part of it. */
static void svg_clip_add(struct svg_drawing *drawing, struct svg_element *element, const struct svg_style *parent, const D2D1_MATRIX_3X2_F *matrix,
        ID2D1Geometry **sum)
{
    struct svg_style style = *parent;
    const struct svg_attribute *a;
    struct svg_element *child;
    ID2D1Geometry *shape, *part = NULL;
    D2D1_MATRIX_3X2_F m = *matrix, move;

    if (element->busy || drawing->depth > 100 || ((a = svg_get(element, A_DISPLAY)) && a->v.e))
        return;
    svg_apply(element, &style);
    if ((a = svg_get(element, A_TRANSFORM)))
        m = svg_multiply(&a->v.matrix, &m);
    element->busy = TRUE;
    ++drawing->depth;
    if (element->tag == TAG_CLIP_PATH)
    {
        LIST_FOR_EACH_ENTRY(child, &element->children, struct svg_element, entry)
            svg_clip_add(drawing, child, &style, &m, sum);
    }
    else if (element->tag == TAG_USE)
    {
        if ((child = svg_href(element)))
        {
            move = svg_matrix(1.0f, 0.0f, 0.0f, 1.0f, svg_get_length(element, A_X, style.width, 0.0f), svg_get_length(element, A_Y, style.height, 0.0f));
            m = svg_multiply(&move, &m);
            svg_clip_add(drawing, child, &style, &m, sum);
        }
    }
    else if (!style.visibility && (shape = svg_shape(element, style.width, style.height, style.clip_mode))
            && SUCCEEDED(ID2D1Factory_CreateTransformedGeometry(drawing->document->factory, shape, &m, (ID2D1TransformedGeometry **)&part)))
    {
        ID2D1PathGeometry *both;
        ID2D1GeometrySink *sink;

        if (!*sum)
            *sum = part;
        else
        {
            if (SUCCEEDED(ID2D1Factory_CreatePathGeometry(drawing->document->factory, &both)))
            {
                if (SUCCEEDED(ID2D1PathGeometry_Open(both, &sink)))
                {
                    ID2D1Geometry_CombineWithGeometry(*sum, part, D2D1_COMBINE_MODE_UNION, NULL, D2D1_DEFAULT_FLATTENING_TOLERANCE,
                            (ID2D1SimplifiedGeometrySink *)sink);
                    ID2D1GeometrySink_Close(sink);
                    ID2D1GeometrySink_Release(sink);
                    ID2D1Geometry_Release(*sum);
                    *sum = (ID2D1Geometry *)both;
                }
                else
                    ID2D1PathGeometry_Release(both);
            }
            ID2D1Geometry_Release(part);
        }
    }
    --drawing->depth;
    element->busy = FALSE;
}

static void svg_draw_element(struct svg_drawing *drawing, struct svg_element *element, const struct svg_style *parent);

/* what an element covers, without its line: the box of a clip path */
static BOOL svg_box(struct svg_element *element, const struct svg_style *style, D2D1_RECT_F *box)
{
    ID2D1Geometry *shape = svg_shape(element, style->width, style->height, style->fill_mode);

    return shape && SUCCEEDED(ID2D1Geometry_GetBounds(shape, NULL, box)) && box->right > box->left && box->bottom > box->top;
}

/* the matrix of a view box in a room of width x height */
static BOOL svg_fit(const struct svg_viewbox *box, const struct svg_aspect *aspect, float width, float height, D2D1_MATRIX_3X2_F *matrix)
{
    static const struct svg_aspect middle = {FALSE, 5, 0};
    float x = box->width > 0.0f ? width / box->width : 0.0f, y = box->height > 0.0f ? height / box->height : 0.0f;
    unsigned int column, row;

    if (!(x > 0.0f) || !(y > 0.0f))
        return FALSE;
    if (!aspect)
        aspect = &middle;
    *matrix = svg_identity;
    if (aspect->align)
    {
        x = y = aspect->slice ? max(x, y) : min(x, y);
        column = (aspect->align - 1) % 3;
        row = (aspect->align - 1) / 3;
        matrix->_31 = (width - x * box->width) * column / 2.0f;
        matrix->_32 = (height - y * box->height) * row / 2.0f;
    }
    matrix->_11 = x;
    matrix->_22 = y;
    matrix->_31 -= x * box->x;
    matrix->_32 -= y * box->y;
    return TRUE;
}

static IWICBitmapSource *svg_picture(struct svg_element *element)
{
    static HRESULT (WINAPI *create)(UINT, IWICImagingFactory **);
    const struct svg_attribute *a = svg_get(element, A_HREF);
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICStream *stream = NULL;
    IWICBitmap *bitmap = NULL;
    unsigned int bits = 0, n = 0;
    const WCHAR *p;
    size_t size = 0;
    BYTE *data;

    if (element->picture || !a || wcsncmp(a->text, L"data:", 5) || !(p = wcsstr(a->text, L"base64,")))
        return element->picture;
    if (!(data = malloc(wcslen(p) * 3 / 4 + 4)))
        return NULL;
    for (p += 7; *p && *p != '='; ++p)
    {
        unsigned int c = *p;

        c = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : 64;
        if (c == 64)
            continue;
        bits = bits << 6 | c;
        if ((n += 6) >= 8)
            data[size++] = bits >> (n -= 8);
    }
    if (!create)
        create = (void *)GetProcAddress(LoadLibraryW(L"windowscodecs.dll"), "WICCreateImagingFactory_Proxy");
    /* (a copy: the bytes go) */
    if (create && SUCCEEDED(create(WINCODEC_SDK_VERSION, &factory)) && SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream))
            && SUCCEEDED(IWICStream_InitializeFromMemory(stream, data, size))
            && SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder))
            && SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &converter))
            && SUCCEEDED(IWICFormatConverter_Initialize(converter, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                    NULL, 0.0, WICBitmapPaletteTypeCustom)))
        IWICImagingFactory_CreateBitmapFromSource(factory, (IWICBitmapSource *)converter, WICBitmapCacheOnLoad, &bitmap);
    else
        WARN("The picture of an element cannot be read.\n");
    if (converter)
        IWICFormatConverter_Release(converter);
    if (frame)
        IWICBitmapFrameDecode_Release(frame);
    if (decoder)
        IWICBitmapDecoder_Release(decoder);
    if (stream)
        IWICStream_Release(stream);
    if (factory)
        IWICImagingFactory_Release(factory);
    free(data);
    return element->picture = (IWICBitmapSource *)bitmap;
}

static void svg_draw_image(struct svg_drawing *drawing, struct svg_element *element, const struct svg_style *style, float opacity)
{
    float width = svg_get_length(element, A_WIDTH, style->width, 0.0f), height = svg_get_length(element, A_HEIGHT, style->height, 0.0f);
    float x = svg_get_length(element, A_X, style->width, 0.0f), y = svg_get_length(element, A_Y, style->height, 0.0f);
    IWICBitmapSource *picture = svg_picture(element);
    const struct svg_attribute *aspect = svg_get(element, A_ASPECT);
    struct svg_viewbox box = {0};
    D2D1_MATRIX_3X2_F fit;
    ID2D1Bitmap *bitmap;
    D2D1_RECT_F to, room = {x, y, x + width, y + height};
    UINT w, h;

    if (!picture || !(width > 0.0f) || !(height > 0.0f) || FAILED(IWICBitmapSource_GetSize(picture, &w, &h)))
        return;
    box.width = w;
    box.height = h;
    if (!svg_fit(&box, aspect ? &aspect->v.aspect : NULL, width, height, &fit)
            || FAILED(ID2D1RenderTarget_CreateBitmapFromWicBitmap((ID2D1RenderTarget *)drawing->context, picture, NULL, &bitmap)))
        return;
    to.left = x + fit._31;
    to.top = y + fit._32;
    to.right = to.left + w * fit._11;
    to.bottom = to.top + h * fit._22;
    ID2D1DeviceContext_PushAxisAlignedClip(drawing->context, &room, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    ID2D1RenderTarget_DrawBitmap((ID2D1RenderTarget *)drawing->context, bitmap, &to, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, NULL);
    ID2D1DeviceContext_PopAxisAlignedClip(drawing->context);
    ID2D1Bitmap_Release(bitmap);
}

/* the elements in a room of their own: "svg"; the matrix leads to the place of the element */
static void svg_draw_room(struct svg_drawing *drawing, struct svg_element *element, const struct svg_style *parent, struct svg_style *style, BOOL outer)
{
    const struct svg_attribute *box = svg_get(element, A_VIEWBOX), *aspect = svg_get(element, A_ASPECT), *overflow = svg_get(element, A_OVERFLOW);
    float width = svg_get_length(element, A_WIDTH, parent->width, parent->width), height = svg_get_length(element, A_HEIGHT, parent->height, parent->height);
    D2D1_MATRIX_3X2_F at, m = svg_identity, move;
    struct svg_element *child;
    D2D1_RECT_F room;
    BOOL clip;

    if (!(width > 0.0f) || !(height > 0.0f) || (box && !svg_fit(&box->v.viewbox, aspect ? &aspect->v.aspect : NULL, width, height, &m)))
        return;
    ID2D1DeviceContext_GetTransform(drawing->context, &at);
    if (!outer)
    {
        move = svg_matrix(1.0f, 0.0f, 0.0f, 1.0f, svg_get_length(element, A_X, parent->width, 0.0f), svg_get_length(element, A_Y, parent->height, 0.0f));
        at = svg_multiply(&move, &at);
        ID2D1DeviceContext_SetTransform(drawing->context, &at);
    }
    if ((clip = !outer && (!overflow || overflow->v.e)))        /* (what goes beyond the outer one is seen, measured) */
    {
        room.left = room.top = 0.0f;
        room.right = width;
        room.bottom = height;
        ID2D1DeviceContext_PushAxisAlignedClip(drawing->context, &room, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    }
    m = svg_multiply(&m, &at);
    ID2D1DeviceContext_SetTransform(drawing->context, &m);
    style->width = box ? box->v.viewbox.width : width;
    style->height = box ? box->v.viewbox.height : height;
    LIST_FOR_EACH_ENTRY(child, &element->children, struct svg_element, entry)
        svg_draw_element(drawing, child, style);
    if (clip)
        ID2D1DeviceContext_PopAxisAlignedClip(drawing->context);
}

static void svg_draw_element(struct svg_drawing *drawing, struct svg_element *element, const struct svg_style *parent)
{
    const struct svg_attribute *a, *clip_to;
    struct svg_style style = *parent;
    ID2D1Geometry *shape = NULL, *clip = NULL;
    ID2D1Brush *fill = NULL, *stroke = NULL;
    ID2D1StrokeStyle *stroke_style;
    struct svg_element *child;
    D2D1_MATRIX_3X2_F before, m;
    float opacity = 1.0f, width = 0.0f;
    BOOL layer = FALSE, is_shape = FALSE;

    switch (element->tag)
    {
        case TAG_CIRCLE: case TAG_ELLIPSE: case TAG_LINE: case TAG_PATH: case TAG_POLYGON: case TAG_POLYLINE: case TAG_RECT:
            is_shape = TRUE;
            break;
        case TAG_G: case TAG_IMAGE: case TAG_SVG: case TAG_USE:
            break;
        default:
            return;
    }
    if (element->busy || drawing->depth > 100 || ((a = svg_get(element, A_DISPLAY)) && a->v.e))
        return;
    svg_apply(element, &style);
    if ((a = svg_get(element, A_OPACITY)) && !((opacity = max(0.0f, min(1.0f, a->v.f))) > 0.0f))
        return;
    if ((is_shape || element->tag == TAG_IMAGE) && style.visibility)
        return;

    element->busy = TRUE;
    ++drawing->depth;
    ID2D1DeviceContext_GetTransform(drawing->context, &before);
    if ((a = svg_get(element, A_TRANSFORM)))
    {
        m = svg_multiply(&a->v.matrix, &before);
        ID2D1DeviceContext_SetTransform(drawing->context, &m);
    }

    if (is_shape && (shape = svg_shape(element, style.width, style.height, style.fill_mode)))
    {
        width = svg_length_value(&style.stroke_width, svg_diagonal(style.width, style.height));
        layer = opacity < 1.0f && style.stroke && style.stroke->paint != PAINT_NONE && width > 0.0f && !(style.fill && style.fill->paint == PAINT_NONE);
    }
    else if (!is_shape && element->tag != TAG_IMAGE)
        layer = opacity < 1.0f;

    if ((clip_to = svg_get(element, A_CLIP_PATH)) && (child = svg_linked(drawing->document, clip_to->text)) && child->tag == TAG_CLIP_PATH)
    {
        struct svg_style plain = style;
        D2D1_RECT_F box;

        m = svg_identity;
        layer = TRUE;
        plain.clip_mode = D2D1_FILL_MODE_WINDING;
        plain.visibility = 0;
        if (!(a = svg_get(child, A_CLIP_UNITS)) || !a->v.e)
            svg_clip_add(drawing, child, &plain, &m, &clip);
        else if (svg_box(element, &style, &box))
        {
            m = svg_matrix(box.right - box.left, 0.0f, 0.0f, box.bottom - box.top, box.left, box.top);
            svg_clip_add(drawing, child, &plain, &m, &clip);
        }
        if (!clip)
            goto done;                  /* a clip path without anything in it: nothing is seen */
    }
    if (layer)
    {
        D2D1_LAYER_PARAMETERS parameters = {{-1e8f, -1e8f, 1e8f, 1e8f}, clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, svg_identity, opacity, NULL,
                D2D1_LAYER_OPTIONS_NONE};

        ID2D1RenderTarget_PushLayer((ID2D1RenderTarget *)drawing->context, &parameters, NULL);
        opacity = 1.0f;
    }

    if (shape)
    {
        if (element->tag != TAG_LINE && (fill = svg_brush(drawing, style.fill, shape, &style, style.fill_opacity, opacity)))
        {
            ID2D1DeviceContext_FillGeometry(drawing->context, shape, fill, NULL);
            ID2D1Brush_Release(fill);
        }
        if (width > 0.0f && style.stroke && (stroke = svg_brush(drawing, style.stroke, shape, &style, style.stroke_opacity, opacity)))
        {
            stroke_style = svg_stroke_style(drawing, &style, width);
            ID2D1DeviceContext_DrawGeometry(drawing->context, shape, stroke, width, stroke_style);
            if (stroke_style)
                ID2D1StrokeStyle_Release(stroke_style);
            ID2D1Brush_Release(stroke);
        }
    }
    else if (element->tag == TAG_IMAGE)
        svg_draw_image(drawing, element, &style, opacity);
    else if (element->tag == TAG_SVG)
        svg_draw_room(drawing, element, parent, &style, FALSE);
    else if (element->tag == TAG_USE)
    {
        if ((child = svg_href(element)))
        {
            D2D1_MATRIX_3X2_F move = svg_matrix(1.0f, 0.0f, 0.0f, 1.0f, svg_get_length(element, A_X, style.width, 0.0f),
                    svg_get_length(element, A_Y, style.height, 0.0f));

            ID2D1DeviceContext_GetTransform(drawing->context, &m);
            m = svg_multiply(&move, &m);
            ID2D1DeviceContext_SetTransform(drawing->context, &m);
            svg_draw_element(drawing, child, &style);
        }
    }
    else if (element->tag == TAG_G)
    {
        LIST_FOR_EACH_ENTRY(child, &element->children, struct svg_element, entry)
            svg_draw_element(drawing, child, &style);
    }
    if (layer)
        ID2D1DeviceContext_PopLayer(drawing->context);
done:
    if (clip)
        ID2D1Geometry_Release(clip);
    ID2D1DeviceContext_SetTransform(drawing->context, &before);
    --drawing->depth;
    element->busy = FALSE;
}

/* ---- the interfaces ---- */

static HRESULT svg_give_text(const WCHAR *text, WCHAR *buffer, UINT32 size)
{
    size_t n = wcslen(text);

    if (!buffer || size <= n)
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    memcpy(buffer, text, (n + 1) * sizeof(*text));
    return S_OK;
}

static ULONG STDMETHODCALLTYPE svg_object_AddRef(struct svg_object *object)
{
    return InterlockedIncrement(&object->refcount);
}

static ULONG STDMETHODCALLTYPE svg_object_Release(struct svg_object *object)
{
    return svg_object_release(object);
}

static HRESULT STDMETHODCALLTYPE svg_object_QueryInterface(struct svg_object *object, REFIID iid, void **out)
{
    const GUID *own = object->type == SVG_PAINT ? &IID_svg_paint : object->type == SVG_DASHES ? &IID_svg_dashes : object->type == SVG_POINTS
            ? &IID_svg_points : &IID_svg_path;

    TRACE("object %p, iid %s, out %p.\n", object, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_ID2D1Resource) || IsEqualGUID(iid, &IID_svg_attribute) || IsEqualGUID(iid, own))
    {
        svg_object_AddRef(object);
        *out = object;
        return S_OK;
    }
    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static void STDMETHODCALLTYPE svg_object_GetFactory(struct svg_object *object, ID2D1Factory **factory)
{
    ID2D1Factory_AddRef(*factory = object->factory);
}

static ULONG STDMETHODCALLTYPE svg_element_AddRef(struct svg_element *element);

static void STDMETHODCALLTYPE svg_object_GetElement(struct svg_object *object, struct svg_element **element)
{
    if ((*element = object->element))
        svg_element_AddRef(*element);
}

static struct svg_object *svg_object_copy(const struct svg_object *object)
{
    struct svg_object *copy;
    size_t i;

    if (!(copy = svg_object_create(object->factory, object->type)))
        return NULL;
    copy->paint = object->paint;
    copy->color = object->color;
    if (object->id)
        copy->id = svg_copy(object->id, wcslen(object->id));
    svg_add_numbers(copy, object->numbers, object->count);
    for (i = 0; i < object->command_count; ++i)
        svg_add_command(copy, object->commands[i]);
    return copy;
}

static HRESULT STDMETHODCALLTYPE svg_object_Clone(struct svg_object *object, struct svg_object **out)
{
    return (*out = svg_object_copy(object)) ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE svg_paint_SetPaintType(struct svg_object *paint, enum svg_paint_type type)
{
    if ((unsigned int)type > PAINT_URI_CURRENT)
        return E_INVALIDARG;
    paint->paint = type;
    svg_changed(paint->element);
    return S_OK;
}

static enum svg_paint_type STDMETHODCALLTYPE svg_paint_GetPaintType(struct svg_object *paint)
{
    return paint->paint;
}

static HRESULT STDMETHODCALLTYPE svg_paint_SetColor(struct svg_object *paint, const D2D1_COLOR_F *color)
{
    paint->color = *color;
    svg_changed(paint->element);
    return S_OK;
}

static void STDMETHODCALLTYPE svg_paint_GetColor(struct svg_object *paint, D2D1_COLOR_F *color)
{
    *color = paint->color;
}

static HRESULT STDMETHODCALLTYPE svg_paint_SetId(struct svg_object *paint, const WCHAR *id)
{
    WCHAR *copy = svg_copy(id, wcslen(id));

    if (!copy)
        return E_OUTOFMEMORY;
    free(paint->id);
    paint->id = copy;
    svg_changed(paint->element);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_paint_GetId(struct svg_object *paint, WCHAR *id, UINT32 size)
{
    return svg_give_text(paint->id ? paint->id : L"", id, size);
}

static UINT32 STDMETHODCALLTYPE svg_paint_GetIdLength(struct svg_object *paint)
{
    return paint->id ? wcslen(paint->id) : 0;
}

/* the numbers of dashes, points and paths: "each" of them belong together */
static HRESULT svg_numbers_remove(struct svg_object *object, UINT32 count, unsigned int each)
{
    if ((size_t)count * each > object->count)
        return E_INVALIDARG;
    object->count -= (size_t)count * each;
    svg_changed(object->element);
    return S_OK;
}

static HRESULT svg_numbers_update(struct svg_object *object, const float *numbers, UINT32 count, UINT32 start, unsigned int each)
{
    size_t end = ((size_t)start + count) * each;

    if (start * each > object->count)
        return E_INVALIDARG;
    if (end > object->count)
    {
        if (!d2d_array_reserve((void **)&object->numbers, &object->numbers_size, end, sizeof(*object->numbers)))
            return E_OUTOFMEMORY;
        object->count = end;
    }
    memcpy(object->numbers + (size_t)start * each, numbers, (size_t)count * each * sizeof(*numbers));
    svg_changed(object->element);
    return S_OK;
}

static HRESULT svg_numbers_get(struct svg_object *object, float *numbers, UINT32 count, UINT32 start, unsigned int each)
{
    if (((size_t)start + count) * each > object->count)
        return E_INVALIDARG;
    memcpy(numbers, object->numbers + (size_t)start * each, (size_t)count * each * sizeof(*numbers));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_dashes_Remove(struct svg_object *object, UINT32 count)
{
    return svg_numbers_remove(object, count, 2);
}

static HRESULT STDMETHODCALLTYPE svg_dashes_UpdateLengths(struct svg_object *object, const struct svg_length *dashes, UINT32 count, UINT32 start)
{
    UINT32 i;
    HRESULT hr = S_OK;

    for (i = 0; i < count && SUCCEEDED(hr); ++i)
    {
        float v[2] = {dashes[i].value, dashes[i].units};

        hr = svg_numbers_update(object, v, 1, start + i, 2);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_dashes_UpdateNumbers(struct svg_object *object, const float *dashes, UINT32 count, UINT32 start)
{
    UINT32 i;
    HRESULT hr = S_OK;

    for (i = 0; i < count && SUCCEEDED(hr); ++i)
    {
        float v[2] = {dashes[i], 0.0f};

        hr = svg_numbers_update(object, v, 1, start + i, 2);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_dashes_GetLengths(struct svg_object *object, struct svg_length *dashes, UINT32 count, UINT32 start)
{
    UINT32 i;

    if (((size_t)start + count) * 2 > object->count)
        return E_INVALIDARG;
    for (i = 0; i < count; ++i)
    {
        dashes[i].value = object->numbers[2 * (start + i)];
        dashes[i].units = object->numbers[2 * (start + i) + 1];
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_dashes_GetNumbers(struct svg_object *object, float *dashes, UINT32 count, UINT32 start)
{
    UINT32 i;

    if (((size_t)start + count) * 2 > object->count)
        return E_INVALIDARG;
    for (i = 0; i < count; ++i)
        dashes[i] = object->numbers[2 * (start + i)];
    return S_OK;
}

static UINT32 STDMETHODCALLTYPE svg_pairs_GetCount(struct svg_object *object)
{
    return object->count / 2;
}

static HRESULT STDMETHODCALLTYPE svg_points_Update(struct svg_object *object, const D2D1_POINT_2F *points, UINT32 count, UINT32 start)
{
    return svg_numbers_update(object, (const float *)points, count, start, 2);
}

static HRESULT STDMETHODCALLTYPE svg_points_Get(struct svg_object *object, D2D1_POINT_2F *points, UINT32 count, UINT32 start)
{
    return svg_numbers_get(object, (float *)points, count, start, 2);
}

static HRESULT STDMETHODCALLTYPE svg_path_RemoveData(struct svg_object *object, UINT32 count)
{
    return svg_numbers_remove(object, count, 1);
}

static HRESULT STDMETHODCALLTYPE svg_path_UpdateData(struct svg_object *object, const float *data, UINT32 count, UINT32 start)
{
    return svg_numbers_update(object, data, count, start, 1);
}

static HRESULT STDMETHODCALLTYPE svg_path_GetData(struct svg_object *object, float *data, UINT32 count, UINT32 start)
{
    return svg_numbers_get(object, data, count, start, 1);
}

static UINT32 STDMETHODCALLTYPE svg_path_GetDataCount(struct svg_object *object)
{
    return object->count;
}

static HRESULT STDMETHODCALLTYPE svg_path_RemoveCommands(struct svg_object *object, UINT32 count)
{
    if (count > object->command_count)
        return E_INVALIDARG;
    object->command_count -= count;
    svg_changed(object->element);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_path_UpdateCommands(struct svg_object *object, const UINT32 *commands, UINT32 count, UINT32 start)
{
    UINT32 i;

    if (start > object->command_count)
        return E_INVALIDARG;
    for (i = 0; i < count; ++i)
    {
        if (commands[i] >= CMD_COUNT)
            return E_INVALIDARG;
        if (start + i < object->command_count)
            object->commands[start + i] = commands[i];
        else if (!svg_add_command(object, commands[i]))
            return E_OUTOFMEMORY;
    }
    svg_changed(object->element);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_path_GetCommands(struct svg_object *object, UINT32 *commands, UINT32 count, UINT32 start)
{
    if ((size_t)start + count > object->command_count)
        return E_INVALIDARG;
    memcpy(commands, object->commands + start, count * sizeof(*commands));
    return S_OK;
}

static UINT32 STDMETHODCALLTYPE svg_path_GetCommandsCount(struct svg_object *object)
{
    return object->command_count;
}

static HRESULT STDMETHODCALLTYPE svg_path_CreatePathGeometry(struct svg_object *object, D2D1_FILL_MODE mode, ID2D1PathGeometry1 **out)
{
    ID2D1PathGeometry *geometry;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = svg_path_geometry(object, mode, &geometry)))
        return hr;
    hr = ID2D1PathGeometry_QueryInterface(geometry, &IID_ID2D1PathGeometry1, (void **)out);
    ID2D1PathGeometry_Release(geometry);
    return hr;
}

#define SVG_OBJECT svg_object_QueryInterface, svg_object_AddRef, svg_object_Release, svg_object_GetFactory, svg_object_GetElement, svg_object_Clone

static const void * const svg_paint_vtbl[] =
{
    SVG_OBJECT, svg_paint_SetPaintType, svg_paint_GetPaintType, svg_paint_SetColor, svg_paint_GetColor, svg_paint_SetId, svg_paint_GetId,
    svg_paint_GetIdLength,
};

/* (of functions with the same name the last one stands first in the table) */
static const void * const svg_dashes_vtbl[] =
{
    SVG_OBJECT, svg_dashes_Remove, svg_dashes_UpdateLengths, svg_dashes_UpdateNumbers, svg_dashes_GetLengths, svg_dashes_GetNumbers, svg_pairs_GetCount,
};

static const void * const svg_points_vtbl[] =
{
    SVG_OBJECT, svg_dashes_Remove, svg_points_Update, svg_points_Get, svg_pairs_GetCount,
};

static const void * const svg_path_vtbl[] =
{
    SVG_OBJECT, svg_path_RemoveData, svg_path_UpdateData, svg_path_GetData, svg_path_GetDataCount, svg_path_RemoveCommands, svg_path_UpdateCommands,
    svg_path_GetCommands, svg_path_GetCommandsCount, svg_path_CreatePathGeometry,
};

static const void *svg_object_vtbl(enum svg_type type)
{
    return type == SVG_PAINT ? svg_paint_vtbl : type == SVG_DASHES ? svg_dashes_vtbl : type == SVG_POINTS ? svg_points_vtbl : svg_path_vtbl;
}

/* elements: as long as a program holds one its document lives */
static ULONG STDMETHODCALLTYPE svg_document_AddRef(struct svg_document *document)
{
    return InterlockedIncrement(&document->refcount);
}

static ULONG STDMETHODCALLTYPE svg_document_Release(struct svg_document *document)
{
    ULONG refcount = InterlockedDecrement(&document->refcount);

    if (!refcount)
    {
        if (document->root)
            svg_element_free(document->root);
        ID2D1Factory_Release(document->factory);
        free(document);
    }
    return refcount;
}

static ULONG STDMETHODCALLTYPE svg_element_AddRef(struct svg_element *element)
{
    ULONG refcount = InterlockedIncrement(&element->refcount);

    if (refcount == 1)
        svg_document_AddRef(element->document);
    return refcount;
}

static ULONG STDMETHODCALLTYPE svg_element_Release(struct svg_element *element)
{
    struct svg_document *document = element->document;
    ULONG refcount = InterlockedDecrement(&element->refcount);

    if (!refcount)
    {
        if (!element->parent && document->root != element)
            svg_element_free(element);
        svg_document_Release(document);
    }
    return refcount;
}

static HRESULT STDMETHODCALLTYPE svg_element_QueryInterface(struct svg_element *element, REFIID iid, void **out)
{
    TRACE("element %p, iid %s, out %p.\n", element, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_ID2D1Resource) || IsEqualGUID(iid, &IID_svg_element))
    {
        svg_element_AddRef(element);
        *out = element;
        return S_OK;
    }
    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static void STDMETHODCALLTYPE svg_element_GetFactory(struct svg_element *element, ID2D1Factory **factory)
{
    ID2D1Factory_AddRef(*factory = element->document->factory);
}

static void STDMETHODCALLTYPE svg_element_GetDocument(struct svg_element *element, struct svg_document **document)
{
    svg_document_AddRef(*document = element->document);
}

static HRESULT STDMETHODCALLTYPE svg_element_GetTagName(struct svg_element *element, WCHAR *name, UINT32 size)
{
    return svg_give_text(tags[element->tag], name, size);
}

static UINT32 STDMETHODCALLTYPE svg_element_GetTagNameLength(struct svg_element *element)
{
    return wcslen(tags[element->tag]);
}

static BOOL STDMETHODCALLTYPE svg_element_IsTextContent(struct svg_element *element)
{
    return element->tag == TAG_TEXT;
}

static struct svg_element *svg_held(struct svg_element *element)
{
    if (element)
        svg_element_AddRef(element);
    return element;
}

static void STDMETHODCALLTYPE svg_element_GetParent(struct svg_element *element, struct svg_element **parent)
{
    *parent = svg_held(element->parent);
}

static BOOL STDMETHODCALLTYPE svg_element_HasChildren(struct svg_element *element)
{
    return !list_empty(&element->children);
}

static struct svg_element *svg_from_entry(struct list *entry)
{
    return entry ? LIST_ENTRY(entry, struct svg_element, entry) : NULL;
}

static void STDMETHODCALLTYPE svg_element_GetFirstChild(struct svg_element *element, struct svg_element **child)
{
    *child = svg_held(svg_from_entry(list_head(&element->children)));
}

static void STDMETHODCALLTYPE svg_element_GetLastChild(struct svg_element *element, struct svg_element **child)
{
    *child = svg_held(svg_from_entry(list_tail(&element->children)));
}

static HRESULT STDMETHODCALLTYPE svg_element_GetPreviousChild(struct svg_element *element, struct svg_element *reference, struct svg_element **child)
{
    *child = NULL;
    if (!reference || reference->parent != element)
        return E_INVALIDARG;
    *child = svg_held(svg_from_entry(list_prev(&element->children, &reference->entry)));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetNextChild(struct svg_element *element, struct svg_element *reference, struct svg_element **child)
{
    *child = NULL;
    if (!reference || reference->parent != element)
        return E_INVALIDARG;
    *child = svg_held(svg_from_entry(list_next(&element->children, &reference->entry)));
    return S_OK;
}

static BOOL svg_is_inside(const struct svg_element *element, const struct svg_element *tree)
{
    for (; element; element = element->parent)
        if (element == tree)
            return TRUE;
    return FALSE;
}

/* An element that has left its tree belongs to another document from now on, with all inside it. */
static void svg_adopt(struct svg_element *element, struct svg_document *document)
{
    struct svg_document *before = element->document;
    struct svg_element *child;

    if (before == document)
        return;
    element->document = document;
    if (element->geometry)
        ID2D1Geometry_Release(element->geometry);
    element->geometry = NULL;
    LIST_FOR_EACH_ENTRY(child, &element->children, struct svg_element, entry)
        svg_adopt(child, document);
    if (element->refcount)
    {
        svg_document_AddRef(document);
        svg_document_Release(before);
    }
}

static HRESULT STDMETHODCALLTYPE svg_element_InsertChildBefore(struct svg_element *element, struct svg_element *child, struct svg_element *before)
{
    if (!child || svg_is_inside(element, child) || (before && before->parent != element) || child == before)
        return E_INVALIDARG;
    svg_leave_parent(child);
    svg_adopt(child, element->document);
    if (before)
        list_add_before(&before->entry, &child->entry);
    else
        list_add_tail(&element->children, &child->entry);
    child->parent = element;
    svg_changed(element);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_AppendChild(struct svg_element *element, struct svg_element *child)
{
    return svg_element_InsertChildBefore(element, child, NULL);
}

static HRESULT STDMETHODCALLTYPE svg_element_RemoveChild(struct svg_element *element, struct svg_element *child)
{
    if (!child || child->parent != element)
        return E_INVALIDARG;
    svg_leave_parent(child);
    if (!child->refcount)
        svg_element_free(child);
    svg_changed(element);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_ReplaceChild(struct svg_element *element, struct svg_element *child, struct svg_element *old)
{
    HRESULT hr;

    if (!old || old->parent != element)
        return E_INVALIDARG;
    if (child == old)
        return S_OK;
    if (FAILED(hr = svg_element_InsertChildBefore(element, child, old)))
        return hr;
    return svg_element_RemoveChild(element, old);
}

static HRESULT STDMETHODCALLTYPE svg_element_CreateChild(struct svg_element *element, const WCHAR *name, struct svg_element **out)
{
    struct svg_element *child;
    unsigned int tag;

    *out = NULL;
    for (tag = *name ? 1 : 0; tag < ARRAY_SIZE(tags); ++tag)
        if (!wcscmp(tags[tag], name))
            break;
    if (tag == ARRAY_SIZE(tags))
        return E_INVALIDARG;
    if (!(child = svg_element_create(element->document, tag)))
        return E_OUTOFMEMORY;
    svg_element_InsertChildBefore(element, child, NULL);
    *out = svg_held(child);
    return S_OK;
}

static BOOL STDMETHODCALLTYPE svg_element_IsAttributeSpecified(struct svg_element *element, const WCHAR *name, BOOL *inherited)
{
    int i = svg_find_name(name);
    const struct svg_attribute *a = i < 0 ? NULL : svg_find(element, i);

    if (inherited)
        *inherited = a && a->inherited;
    return !!a;
}

static UINT32 STDMETHODCALLTYPE svg_element_GetSpecifiedAttributeCount(struct svg_element *element)
{
    return element->attribute_count;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetSpecifiedAttributeName(struct svg_element *element, UINT32 index, WCHAR *name, UINT32 size, BOOL *inherited)
{
    if (index >= element->attribute_count)
        return E_INVALIDARG;
    if (inherited)
        *inherited = element->attributes[index].inherited;
    return svg_give_text(names[element->attributes[index].name].name, name, size);
}

static HRESULT STDMETHODCALLTYPE svg_element_GetSpecifiedAttributeNameLength(struct svg_element *element, UINT32 index, UINT32 *length, BOOL *inherited)
{
    if (index >= element->attribute_count)
        return E_INVALIDARG;
    if (inherited)
        *inherited = element->attributes[index].inherited;
    *length = wcslen(names[element->attributes[index].name].name);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_RemoveAttribute(struct svg_element *element, const WCHAR *name)
{
    int i = svg_find_name(name);
    struct svg_attribute *a;

    if (i < 0)
        return E_INVALIDARG;
    if (!(a = svg_find(element, i)))
        return S_OK;
    svg_attribute_cleanup(a);
    --element->attribute_count;
    memmove(a, a + 1, (element->attribute_count - (a - element->attributes)) * sizeof(*a));
    if (i == A_HREF && element->picture)
    {
        IWICBitmapSource_Release(element->picture);
        element->picture = NULL;
    }
    svg_changed(element);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_SetTextValue(struct svg_element *element, const WCHAR *text, UINT32 length)
{
    WCHAR *copy;

    if (element->tag != TAG_TEXT)
        return E_INVALIDARG;
    if (!(copy = svg_copy(text, length)))
        return E_OUTOFMEMORY;
    free(element->text);
    element->text = copy;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetTextValue(struct svg_element *element, WCHAR *text, UINT32 size)
{
    return element->tag == TAG_TEXT ? svg_give_text(element->text ? element->text : L"", text, size) : E_INVALIDARG;
}

static UINT32 STDMETHODCALLTYPE svg_element_GetTextValueLength(struct svg_element *element)
{
    return element->text ? wcslen(element->text) : 0;
}

static HRESULT STDMETHODCALLTYPE svg_element_SetAttributeText(struct svg_element *element, const WCHAR *name, UINT32 type, const WCHAR *value)
{
    int i = svg_find_name(name);
    struct svg_writer w = {0};
    HRESULT hr;

    TRACE("element %p, name %s, type %u, value %s.\n", element, debugstr_w(name), type, debugstr_w(value));

    if (i < 0 || !value)
        return E_INVALIDARG;
    if (type != 1 || names[i].type == SVG_ID)
        return svg_set_text(element, i, value);
    if (names[i].type != SVG_URL && names[i].type != SVG_HREF && names[i].type != SVG_PAINT)
        return E_INVALIDARG;
    svg_write(&w, names[i].type == SVG_HREF ? L"#" : L"url(#");
    svg_write(&w, value);
    svg_write(&w, names[i].type == SVG_HREF ? L"" : L")");
    hr = svg_set_text(element, i, w.text);
    free(w.text);
    return hr;
}

static WCHAR *svg_element_text(struct svg_element *element, const WCHAR *name, UINT32 type)
{
    int i = svg_find_name(name);
    const struct svg_attribute *a = i < 0 ? NULL : svg_find(element, i);

    return a ? svg_value_text(a, type == 1) : NULL;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetAttributeText(struct svg_element *element, const WCHAR *name, UINT32 type, WCHAR *value, UINT32 size)
{
    WCHAR *text = svg_element_text(element, name, type);
    HRESULT hr = text ? svg_give_text(text, value, size) : E_INVALIDARG;

    free(text);
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetAttributeTextLength(struct svg_element *element, const WCHAR *name, UINT32 type, UINT32 *length)
{
    WCHAR *text = svg_element_text(element, name, type);

    *length = text ? wcslen(text) : 0;
    free(text);
    return text ? S_OK : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE svg_element_SetAttributeValue(struct svg_element *element, const WCHAR *name, UINT32 type, const void *value, UINT32 size)
{
    int i = svg_find_name(name);
    struct svg_attribute a = {0};
    HRESULT hr;

    TRACE("element %p, name %s, type %u, value %p, size %u.\n", element, debugstr_w(name), type, value, size);

    if (i < 0 || !value || type > SVG_LENGTH || size != value_sizes[type])
        return E_INVALIDARG;
    a.name = i;
    if (names[i].type == type)
        memcpy(&a.v, value, size);
    else if (names[i].type == SVG_LENGTH && type == SVG_FLOAT)
        a.v.length.value = *(const float *)value;
    else if (names[i].type == SVG_PAINT && type == SVG_COLOR)
    {
        if (!(a.object = svg_object_create(element->document->factory, SVG_PAINT)))
            return E_OUTOFMEMORY;
        a.object->paint = PAINT_COLOR;
        a.object->color = *(const D2D1_COLOR_F *)value;
    }
    else
        return E_INVALIDARG;
    if (type != SVG_FLOAT && type < SVG_LENGTH && words[type])
    {
        UINT32 k;

        for (k = 0; words[type][k]; ++k)
            ;
        if (a.v.e >= k)
            return E_INVALIDARG;
    }
    if (FAILED(hr = svg_set(element, &a)))
        svg_attribute_cleanup(&a);
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetAttributeValue(struct svg_element *element, const WCHAR *name, UINT32 type, void *value, UINT32 size)
{
    int i = svg_find_name(name);
    const struct svg_attribute *a = i < 0 ? NULL : svg_get(element, i);

    TRACE("element %p, name %s, type %u, value %p, size %u.\n", element, debugstr_w(name), type, value, size);

    if (!a || !value || type > SVG_LENGTH || size != value_sizes[type])
        return E_INVALIDARG;
    if (names[i].type == type)
        memcpy(value, &a->v, size);
    else if (names[i].type == SVG_LENGTH && type == SVG_FLOAT && !a->v.length.units)
        *(float *)value = a->v.length.value;
    else if (names[i].type == SVG_PAINT && type == SVG_COLOR && a->object->paint == PAINT_COLOR)
        *(D2D1_COLOR_F *)value = a->object->color;
    else
        return E_INVALIDARG;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_element_SetAttributeObject(struct svg_element *element, const WCHAR *name, struct svg_object *value)
{
    int i = svg_find_name(name);
    struct svg_attribute a = {0};
    HRESULT hr;

    TRACE("element %p, name %s, value %p.\n", element, debugstr_w(name), value);

    if (i < 0 || !value || names[i].type != value->type || value->element)      /* (one object belongs to one element) */
        return E_INVALIDARG;
    a.name = i;
    svg_object_AddRef(a.object = value);
    if (FAILED(hr = svg_set(element, &a)))
        svg_attribute_cleanup(&a);
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_element_GetAttributeObject(struct svg_element *element, const WCHAR *name, REFIID iid, void **value)
{
    int i = svg_find_name(name);
    const struct svg_attribute *a = i < 0 ? NULL : svg_get(element, i);

    TRACE("element %p, name %s, iid %s, value %p.\n", element, debugstr_w(name), debugstr_guid(iid), value);

    *value = NULL;
    if (!a || !a->object)
        return E_INVALIDARG;
    return svg_object_QueryInterface(a->object, iid, value);
}

/* (of functions with the same name the last one stands first in the table, all of them where the first one is) */
static const void * const svg_element_vtbl[] =
{
    svg_element_QueryInterface, svg_element_AddRef, svg_element_Release, svg_element_GetFactory, svg_element_GetDocument, svg_element_GetTagName,
    svg_element_GetTagNameLength, svg_element_IsTextContent, svg_element_GetParent, svg_element_HasChildren, svg_element_GetFirstChild,
    svg_element_GetLastChild, svg_element_GetPreviousChild, svg_element_GetNextChild, svg_element_InsertChildBefore, svg_element_AppendChild,
    svg_element_ReplaceChild, svg_element_RemoveChild, svg_element_CreateChild, svg_element_IsAttributeSpecified,
    svg_element_GetSpecifiedAttributeCount, svg_element_GetSpecifiedAttributeName, svg_element_GetSpecifiedAttributeNameLength,
    svg_element_RemoveAttribute, svg_element_SetTextValue, svg_element_GetTextValue, svg_element_GetTextValueLength, svg_element_SetAttributeObject,
    svg_element_SetAttributeValue, svg_element_SetAttributeText, svg_element_GetAttributeObject, svg_element_GetAttributeValue,
    svg_element_GetAttributeText, svg_element_GetAttributeTextLength,
};

static HRESULT STDMETHODCALLTYPE svg_document_QueryInterface(struct svg_document *document, REFIID iid, void **out)
{
    TRACE("document %p, iid %s, out %p.\n", document, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_ID2D1Resource) || IsEqualGUID(iid, &IID_svg_document))
    {
        svg_document_AddRef(document);
        *out = document;
        return S_OK;
    }
    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static void STDMETHODCALLTYPE svg_document_GetFactory(struct svg_document *document, ID2D1Factory **factory)
{
    ID2D1Factory_AddRef(*factory = document->factory);
}

static HRESULT STDMETHODCALLTYPE svg_document_SetViewportSize(struct svg_document *document, D2D1_SIZE_F size)
{
    if (!(size.width > 0.0f) || !(size.height > 0.0f))
        return E_INVALIDARG;
    document->viewport = size;
    return S_OK;
}

static D2D1_SIZE_F * STDMETHODCALLTYPE svg_document_GetViewportSize(struct svg_document *document, D2D1_SIZE_F *size)
{
    *size = document->viewport;
    return size;
}

static HRESULT STDMETHODCALLTYPE svg_document_SetRoot(struct svg_document *document, struct svg_element *root)
{
    struct svg_element *old = document->root;

    if (root == old)
        return S_OK;
    if (root && root->tag != TAG_SVG)
        return E_INVALIDARG;
    if (root)
    {
        svg_leave_parent(root);
        svg_adopt(root, document);
    }
    document->root = root;
    if (old && !old->refcount)
        svg_element_free(old);
    InterlockedIncrement(&document->version);
    return S_OK;
}

static void STDMETHODCALLTYPE svg_document_GetRoot(struct svg_document *document, struct svg_element **root)
{
    *root = svg_held(document->root);
}

static HRESULT STDMETHODCALLTYPE svg_document_FindElementById(struct svg_document *document, const WCHAR *id, struct svg_element **element)
{
    *element = svg_held(svg_linked(document, id));
    return S_OK;
}

static void svg_write_escaped(struct svg_writer *w, const WCHAR *text)
{
    WCHAR one[2] = {0};

    for (; *text; ++text)
    {
        one[0] = *text;
        svg_write(w, *text == '<' ? L"&lt;" : *text == '>' ? L"&gt;" : *text == '&' ? L"&amp;" : *text == '"' ? L"&quot;" : one);
    }
}

static void svg_write_element(struct svg_writer *w, const struct svg_element *element, BOOL first)
{
    const struct svg_element *child;
    WCHAR *text;
    size_t i;

    if (element->tag == TAG_TEXT)
    {
        svg_write_escaped(w, element->text ? element->text : L"");
        return;
    }
    svg_write(w, L"<");
    svg_write(w, tags[element->tag]);
    if (first)
        svg_write(w, L" xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\"");
    for (i = 0; i < element->attribute_count; ++i)
    {
        if (!(text = svg_value_text(&element->attributes[i], FALSE)))
            continue;
        svg_write(w, L" ");
        svg_write(w, names[element->attributes[i].name].name);
        svg_write(w, L"=\"");
        svg_write_escaped(w, text);
        svg_write(w, L"\"");
        free(text);
    }
    if (list_empty(&element->children))
    {
        svg_write(w, L"/>");
        return;
    }
    svg_write(w, L">");
    LIST_FOR_EACH_ENTRY(child, &element->children, const struct svg_element, entry)
        svg_write_element(w, child, FALSE);
    svg_write(w, L"</");
    svg_write(w, tags[element->tag]);
    svg_write(w, L">");
}

static HRESULT STDMETHODCALLTYPE svg_document_Serialize(struct svg_document *document, IStream *stream, struct svg_element *subtree)
{
    struct svg_writer w = {0};
    char *bytes;
    HRESULT hr;
    int n;

    TRACE("document %p, stream %p, subtree %p.\n", document, stream, subtree);

    if (!stream || (subtree && subtree->document != document))
        return E_INVALIDARG;
    if (!subtree && !(subtree = document->root))
        return S_OK;
    svg_write_element(&w, subtree, TRUE);
    n = WideCharToMultiByte(CP_UTF8, 0, w.text, w.count, NULL, 0, NULL, NULL);
    if ((bytes = malloc(n + 1)))
    {
        WideCharToMultiByte(CP_UTF8, 0, w.text, w.count, bytes, n, NULL, NULL);
        hr = IStream_Write(stream, bytes, n, NULL);
        free(bytes);
    }
    else
        hr = E_OUTOFMEMORY;
    free(w.text);
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_document_Deserialize(struct svg_document *document, IStream *stream, struct svg_element **subtree)
{
    struct svg_element *element;
    HRESULT hr;

    TRACE("document %p, stream %p, subtree %p.\n", document, stream, subtree);

    *subtree = NULL;
    if (!stream)
        return E_INVALIDARG;
    if (SUCCEEDED(hr = svg_read_document(document, stream, &element)))
        *subtree = svg_held(element);
    return hr;
}

static HRESULT STDMETHODCALLTYPE svg_document_CreatePaint(struct svg_document *document, enum svg_paint_type type, const D2D1_COLOR_F *color,
        const WCHAR *id, struct svg_object **out)
{
    struct svg_object *paint;

    *out = NULL;
    if ((unsigned int)type > PAINT_URI_CURRENT)
        return E_INVALIDARG;
    if (!(paint = svg_object_create(document->factory, SVG_PAINT)))
        return E_OUTOFMEMORY;
    paint->paint = type;
    if (color)
        paint->color = *color;
    if (id)
        paint->id = svg_copy(id, wcslen(id));
    *out = paint;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_document_CreateStrokeDashArray(struct svg_document *document, const struct svg_length *dashes, UINT32 count,
        struct svg_object **out)
{
    if (!(*out = svg_object_create(document->factory, SVG_DASHES)))
        return E_OUTOFMEMORY;
    return dashes ? svg_dashes_UpdateLengths(*out, dashes, count, 0) : S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_document_CreatePointCollection(struct svg_document *document, const D2D1_POINT_2F *points, UINT32 count,
        struct svg_object **out)
{
    if (!(*out = svg_object_create(document->factory, SVG_POINTS)))
        return E_OUTOFMEMORY;
    return points ? svg_points_Update(*out, points, count, 0) : S_OK;
}

static HRESULT STDMETHODCALLTYPE svg_document_CreatePathData(struct svg_document *document, const float *data, UINT32 count, const UINT32 *commands,
        UINT32 command_count, struct svg_object **out)
{
    HRESULT hr = S_OK;

    if (!(*out = svg_object_create(document->factory, SVG_PATH)))
        return E_OUTOFMEMORY;
    if (data)
        hr = svg_path_UpdateData(*out, data, count, 0);
    if (SUCCEEDED(hr) && commands)
        hr = svg_path_UpdateCommands(*out, commands, command_count, 0);
    if (FAILED(hr))
    {
        svg_object_release(*out);
        *out = NULL;
    }
    return hr;
}

static const void * const svg_document_vtbl[] =
{
    svg_document_QueryInterface, svg_document_AddRef, svg_document_Release, svg_document_GetFactory, svg_document_SetViewportSize,
    svg_document_GetViewportSize, svg_document_SetRoot, svg_document_GetRoot, svg_document_FindElementById, svg_document_Serialize,
    svg_document_Deserialize, svg_document_CreatePaint, svg_document_CreateStrokeDashArray, svg_document_CreatePointCollection,
    svg_document_CreatePathData,
};

HRESULT d2d_svg_document_create(ID2D1Factory *factory, IStream *stream, D2D1_SIZE_F viewport, ID2D1SvgDocument **out)
{
    struct svg_document *document;
    HRESULT hr = S_OK;

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!(viewport.width > 0.0f) || !(viewport.height > 0.0f))
        return E_INVALIDARG;
    if (!(document = calloc(1, sizeof(*document))))
        return E_OUTOFMEMORY;
    document->vtbl = svg_document_vtbl;
    document->refcount = 1;
    ID2D1Factory_AddRef(document->factory = factory);
    document->viewport = viewport;
    if (stream)
        hr = svg_read_document(document, stream, &document->root);
    else if (!(document->root = svg_element_create(document, TAG_SVG)))
        hr = E_OUTOFMEMORY;
    if (FAILED(hr))
    {
        svg_document_Release(document);
        return hr;
    }
    TRACE("Created document %p.\n", document);
    *out = (ID2D1SvgDocument *)document;
    return S_OK;
}

void d2d_svg_document_draw(ID2D1DeviceContext *context, ID2D1SvgDocument *svg)
{
    struct svg_document *document = (struct svg_document *)svg;
    struct svg_drawing drawing = {context, document};
    struct svg_style style = {0}, own;
    const struct svg_attribute *a;
    D2D1_MATRIX_3X2_F before;
    BOOL layer = FALSE;

    if (!document || document->vtbl != svg_document_vtbl || !document->root)
        return;
    style.fill_opacity = style.stroke_opacity = 1.0f;
    style.miter = 4.0f;
    style.stroke_width.value = 1.0f;
    style.join = D2D1_LINE_JOIN_MITER_OR_BEVEL;
    style.fill_mode = style.clip_mode = D2D1_FILL_MODE_WINDING;
    style.color.a = 1.0f;
    style.width = document->viewport.width;
    style.height = document->viewport.height;
    if ((a = svg_get(document->root, A_DISPLAY)) && a->v.e)
        return;
    own = style;
    svg_apply(document->root, &own);
    ID2D1DeviceContext_GetTransform(context, &before);
    if ((a = svg_get(document->root, A_OPACITY)) && a->v.f < 1.0f)
    {
        D2D1_LAYER_PARAMETERS parameters = {{-1e8f, -1e8f, 1e8f, 1e8f}, NULL, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, svg_identity, max(0.0f, a->v.f), NULL,
                D2D1_LAYER_OPTIONS_NONE};

        ID2D1RenderTarget_PushLayer((ID2D1RenderTarget *)context, &parameters, NULL);
        layer = TRUE;
    }
    document->root->busy = TRUE;
    svg_draw_room(&drawing, document->root, &style, &own, TRUE);
    document->root->busy = FALSE;
    if (layer)
        ID2D1DeviceContext_PopLayer(context);
    ID2D1DeviceContext_SetTransform(context, &before);
}
