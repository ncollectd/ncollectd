
/***************************************************************************/
/*                                                                         */
/*  ftstroke.c                                                             */
/*                                                                         */
/*    FreeType path stroker (body).                                        */
/*                                                                         */
/*  Copyright 2002-2006, 2008-2011, 2013 by                                */
/*  David Turner, Robert Wilhelm, and Werner Lemberg.                      */
/*                                                                         */
/*  This file is part of the FreeType project, and may only be used,       */
/*  modified, and distributed under the terms of the FreeType project      */
/*  license, FTL.TXT.  By continuing to use, modify, or distribute     */
/*  this file you indicate that you have read the license and              */
/*  understand and accept it fully.                                        */
/*                                                                         */
/***************************************************************************/

#include "libutils/common.h"
#include "ft-stroker.h"
#include "ft-math.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC diagnostic ignored "-Wsign-compare"

/*************************************************************************/
/*************************************************************************/
/*****                                                               *****/
/*****                      BEZIER COMPUTATIONS                      *****/
/*****                                                               *****/
/*************************************************************************/
/*************************************************************************/

#define XVG_FT_SMALL_CONIC_THRESHOLD (XVG_FT_ANGLE_PI / 6)
#define XVG_FT_SMALL_CUBIC_THRESHOLD (XVG_FT_ANGLE_PI / 8)

#define XVG_FT_EPSILON 2

#define XVG_FT_IS_SMALL(x) ((x) > -XVG_FT_EPSILON && (x) < XVG_FT_EPSILON)

static XVG_FT_Pos ft_pos_abs(XVG_FT_Pos x)
{
    return x >= 0 ? x : -x;
}

static void ft_conic_split(XVG_FT_Vector *base)
{
    XVG_FT_Pos a, b;

    base[4].x = base[2].x;
    a = base[0].x + base[1].x;
    b = base[1].x + base[2].x;
    base[3].x = b >> 1;
    base[2].x = ( a + b ) >> 2;
    base[1].x = a >> 1;

    base[4].y = base[2].y;
    a = base[0].y + base[1].y;
    b = base[1].y + base[2].y;
    base[3].y = b >> 1;
    base[2].y = ( a + b ) >> 2;
    base[1].y = a >> 1;
}

static XVG_FT_Bool ft_conic_is_small_enough(XVG_FT_Vector *base,
                                            XVG_FT_Angle *angle_in, XVG_FT_Angle *angle_out)
{
    XVG_FT_Vector d1, d2;
    XVG_FT_Angle  theta;
    XVG_FT_Int    close1, close2;

    d1.x = base[1].x - base[2].x;
    d1.y = base[1].y - base[2].y;
    d2.x = base[0].x - base[1].x;
    d2.y = base[0].y - base[1].y;

    close1 = XVG_FT_IS_SMALL(d1.x) && XVG_FT_IS_SMALL(d1.y);
    close2 = XVG_FT_IS_SMALL(d2.x) && XVG_FT_IS_SMALL(d2.y);

    if (close1) {
        if (close2) {
            /* basically a point;                      */
            /* do nothing to retain original direction */
        } else {
            *angle_in = *angle_out = XVG_FT_Atan2(d2.x, d2.y);
        }
    } else { /* !close1 */
        if (close2) {
            *angle_in = *angle_out = XVG_FT_Atan2(d1.x, d1.y);
        } else {
            *angle_in = XVG_FT_Atan2(d1.x, d1.y);
            *angle_out = XVG_FT_Atan2(d2.x, d2.y);
        }
    }

    theta = ft_pos_abs(XVG_FT_Angle_Diff(*angle_in, *angle_out));

    return XVG_FT_BOOL(theta < XVG_FT_SMALL_CONIC_THRESHOLD);
}

static void ft_cubic_split(XVG_FT_Vector *base)
{
    XVG_FT_Pos a, b, c;

    base[6].x = base[3].x;
    a = base[0].x + base[1].x;
    b = base[1].x + base[2].x;
    c = base[2].x + base[3].x;
    base[5].x = c >> 1;
    c += b;
    base[4].x = c >> 2;
    base[1].x = a >> 1;
    a += b;
    base[2].x = a >> 2;
    base[3].x = ( a + c ) >> 3;

    base[6].y = base[3].y;
    a = base[0].y + base[1].y;
    b = base[1].y + base[2].y;
    c = base[2].y + base[3].y;
    base[5].y = c >> 1;
    c += b;
    base[4].y = c >> 2;
    base[1].y = a >> 1;
    a += b;
    base[2].y = a >> 2;
    base[3].y = ( a + c ) >> 3;
}

/* Return the average of `angle1' and `angle2'.            */
/* This gives correct result even if `angle1' and `angle2' */
/* have opposite signs.                                    */
static XVG_FT_Angle ft_angle_mean(XVG_FT_Angle angle1, XVG_FT_Angle angle2)
{
    return angle1 + XVG_FT_Angle_Diff(angle1, angle2) / 2;
}

static XVG_FT_Bool ft_cubic_is_small_enough(XVG_FT_Vector *base,
                                            XVG_FT_Angle *angle_in, XVG_FT_Angle *angle_mid,
                                            XVG_FT_Angle *angle_out)
{
    XVG_FT_Vector d1, d2, d3;
    XVG_FT_Angle  theta1, theta2;
    XVG_FT_Int    close1, close2, close3;

    d1.x = base[2].x - base[3].x;
    d1.y = base[2].y - base[3].y;
    d2.x = base[1].x - base[2].x;
    d2.y = base[1].y - base[2].y;
    d3.x = base[0].x - base[1].x;
    d3.y = base[0].y - base[1].y;

    close1 = XVG_FT_IS_SMALL(d1.x) && XVG_FT_IS_SMALL(d1.y);
    close2 = XVG_FT_IS_SMALL(d2.x) && XVG_FT_IS_SMALL(d2.y);
    close3 = XVG_FT_IS_SMALL(d3.x) && XVG_FT_IS_SMALL(d3.y);

    if (close1) {
        if (close2) {
            if (close3) {
                /* basically a point;                      */
                /* do nothing to retain original direction */
            } else { /* !close3 */
                *angle_in = *angle_mid = *angle_out = XVG_FT_Atan2(d3.x, d3.y);
            }
        } else /* !close2 */
        {
            if (close3) {
                *angle_in = *angle_mid = *angle_out = XVG_FT_Atan2(d2.x, d2.y);
            } else { /* !close3 */
                *angle_in = *angle_mid = XVG_FT_Atan2(d2.x, d2.y);
                *angle_out = XVG_FT_Atan2(d3.x, d3.y);
            }
        }
    } else /* !close1 */
    {
        if (close2) {
            if (close3) {
                *angle_in = *angle_mid = *angle_out = XVG_FT_Atan2(d1.x, d1.y);
            } else { /* !close3 */
                *angle_in = XVG_FT_Atan2(d1.x, d1.y);
                *angle_out = XVG_FT_Atan2(d3.x, d3.y);
                *angle_mid = ft_angle_mean(*angle_in, *angle_out);
            }
        } else /* !close2 */
        {
            if (close3) {
                *angle_in = XVG_FT_Atan2(d1.x, d1.y);
                *angle_mid = *angle_out = XVG_FT_Atan2(d2.x, d2.y);
            } else { /* !close3 */
                *angle_in = XVG_FT_Atan2(d1.x, d1.y);
                *angle_mid = XVG_FT_Atan2(d2.x, d2.y);
                *angle_out = XVG_FT_Atan2(d3.x, d3.y);
            }
        }
    }

    theta1 = ft_pos_abs(XVG_FT_Angle_Diff(*angle_in, *angle_mid));
    theta2 = ft_pos_abs(XVG_FT_Angle_Diff(*angle_mid, *angle_out));

    return XVG_FT_BOOL(theta1 < XVG_FT_SMALL_CUBIC_THRESHOLD &&
                       theta2 < XVG_FT_SMALL_CUBIC_THRESHOLD);
}

/*************************************************************************/
/*************************************************************************/
/*****                                                               *****/
/*****                       STROKE BORDERS                          *****/
/*****                                                               *****/
/*************************************************************************/
/*************************************************************************/

typedef enum XVG_FT_StrokeTags_ {
    XVG_FT_STROKE_TAG_ON    = 1, /* on-curve point  */
    XVG_FT_STROKE_TAG_CUBIC = 2, /* cubic off-point */
    XVG_FT_STROKE_TAG_BEGIN = 4, /* sub-path start  */
    XVG_FT_STROKE_TAG_END   = 8  /* sub-path end    */
} XVG_FT_StrokeTags;

#define XVG_FT_STROKE_TAG_BEGIN_END \
    (XVG_FT_STROKE_TAG_BEGIN | XVG_FT_STROKE_TAG_END)

typedef struct XVG_FT_StrokeBorderRec_ {
    XVG_FT_UInt    num_points;
    XVG_FT_UInt    max_points;
    XVG_FT_Vector *points;
    XVG_FT_Byte   *tags;
    XVG_FT_Bool    movable; /* TRUE for ends of lineto borders */
    XVG_FT_Int     start;   /* index of current sub-path start point */
    XVG_FT_Bool    valid;
} XVG_FT_StrokeBorderRec, *XVG_FT_StrokeBorder;

static XVG_FT_Error ft_stroke_border_grow(XVG_FT_StrokeBorder border, XVG_FT_UInt new_points)
{
    XVG_FT_UInt old_max = border->max_points;
    XVG_FT_UInt new_max = border->num_points + new_points;
    XVG_FT_Error error = 0;

    if (new_max > old_max) {
        XVG_FT_UInt cur_max = old_max;

        while (cur_max < new_max) cur_max += (cur_max >> 1) + 16;

        XVG_FT_Vector *new_pts = realloc(border->points, cur_max * sizeof(XVG_FT_Vector));
        if (new_pts == NULL) {
            error = XVG_FT_ERR_OUT_OF_MEMORY;
            goto exit;
        }
        /* the old points are already released, also if there is no memory for the tags */
        border->points = new_pts;

        XVG_FT_Byte *new_tags = realloc(border->tags, cur_max * sizeof(XVG_FT_Byte));
        if (new_tags == NULL) {
            error = XVG_FT_ERR_OUT_OF_MEMORY;
            goto exit;
        }
        border->tags = new_tags;

        border->max_points = cur_max;
    }

exit:
    return error;
}

static void ft_stroke_border_close(XVG_FT_StrokeBorder border, XVG_FT_Bool reverse)
{
    XVG_FT_UInt start = border->start;
    XVG_FT_UInt count = border->num_points;

    assert(border->start >= 0);

    /* don't record empty paths! */
    if (count <= start + 1U) {
        border->num_points = start;
    } else {
        /* copy the last point to the start of this sub-path, since */
        /* it contains the `adjusted' starting coordinates          */
        border->num_points = --count;
        border->points[start] = border->points[count];
        border->tags[start] = border->tags[count];

        if (reverse) {
            /* reverse the points */
            XVG_FT_Vector* vec1 = border->points + start + 1;
            XVG_FT_Vector* vec2 = border->points + count - 1;

            for (; vec1 < vec2; vec1++, vec2--) {
                XVG_FT_Vector tmp = *vec1;
                *vec1 = *vec2;
                *vec2 = tmp;
            }

            /* then the tags */
            XVG_FT_Byte* tag1 = border->tags + start + 1;
            XVG_FT_Byte* tag2 = border->tags + count - 1;

            for (; tag1 < tag2; tag1++, tag2--) {
                XVG_FT_Byte tmp = *tag1;
                *tag1 = *tag2;
                *tag2 = tmp;
            }
        }

        border->tags[start] |= XVG_FT_STROKE_TAG_BEGIN;
        border->tags[count - 1] |= XVG_FT_STROKE_TAG_END;
    }

    border->start = -1;
    border->movable = FALSE;
}

static XVG_FT_Error ft_stroke_border_lineto(XVG_FT_StrokeBorder border,
                                            XVG_FT_Vector *to, XVG_FT_Bool movable)
{
    XVG_FT_Error error = 0;

    assert(border->start >= 0);

    if (border->movable) {
        /* move last point */
        border->points[border->num_points - 1] = *to;
    } else {
        /* don't add zero-length lineto, but always add moveto */
        if (border->num_points > border->start &&
            XVG_FT_IS_SMALL(border->points[border->num_points - 1].x - to->x) &&
            XVG_FT_IS_SMALL(border->points[border->num_points - 1].y - to->y))
            return error;

        /* add one point */
        error = ft_stroke_border_grow(border, 1);
        if (!error) {
            XVG_FT_Vector* vec = border->points + border->num_points;
            XVG_FT_Byte*   tag = border->tags + border->num_points;

            vec[0] = *to;
            tag[0] = XVG_FT_STROKE_TAG_ON;

            border->num_points += 1;
        }
    }
    border->movable = movable;
    return error;
}

static XVG_FT_Error ft_stroke_border_conicto(XVG_FT_StrokeBorder border,
                                             XVG_FT_Vector *control, XVG_FT_Vector *to)
{
    XVG_FT_Error error;

    assert(border->start >= 0);

    error = ft_stroke_border_grow(border, 2);
    if (!error) {
        XVG_FT_Vector *vec = border->points + border->num_points;
        XVG_FT_Byte   *tag = border->tags + border->num_points;

        vec[0] = *control;
        vec[1] = *to;

        tag[0] = 0;
        tag[1] = XVG_FT_STROKE_TAG_ON;

        border->num_points += 2;
    }

    border->movable = FALSE;

    return error;
}

static XVG_FT_Error ft_stroke_border_cubicto(XVG_FT_StrokeBorder border,
                                             XVG_FT_Vector *control1, XVG_FT_Vector *control2,
                                             XVG_FT_Vector *to)
{
    XVG_FT_Error error;

    assert(border->start >= 0);

    error = ft_stroke_border_grow(border, 3);
    if (!error) {
        XVG_FT_Vector *vec = border->points + border->num_points;
        XVG_FT_Byte   *tag = border->tags + border->num_points;

        vec[0] = *control1;
        vec[1] = *control2;
        vec[2] = *to;

        tag[0] = XVG_FT_STROKE_TAG_CUBIC;
        tag[1] = XVG_FT_STROKE_TAG_CUBIC;
        tag[2] = XVG_FT_STROKE_TAG_ON;

        border->num_points += 3;
    }

    border->movable = FALSE;

    return error;
}

#define XVG_FT_ARC_CUBIC_ANGLE (XVG_FT_ANGLE_PI / 2)


static XVG_FT_Error ft_stroke_border_arcto(XVG_FT_StrokeBorder border, XVG_FT_Vector *center,
                                           XVG_FT_Fixed radius, XVG_FT_Angle angle_start,
                                           XVG_FT_Angle angle_diff)
{
    XVG_FT_Vector  a0, a1, a2, a3;
    XVG_FT_Int     arcs = 1;
    XVG_FT_Error   error = 0;

    /* number of cubic arcs to draw */
    while (( angle_diff > XVG_FT_ARC_CUBIC_ANGLE * arcs) ||
           (-angle_diff > XVG_FT_ARC_CUBIC_ANGLE * arcs))
        arcs++;

    /* control tangents */
    XVG_FT_Fixed coef  = XVG_FT_Tan( angle_diff / ( 4 * arcs ) );
    coef += coef / 3;

    /* compute start and first control point */
    XVG_FT_Vector_From_Polar( &a0, radius, angle_start );
    a1.x = XVG_FT_MulFix( -a0.y, coef );
    a1.y = XVG_FT_MulFix(  a0.x, coef );

    a0.x += center->x;
    a0.y += center->y;
    a1.x += a0.x;
    a1.y += a0.y;

    for (XVG_FT_Int i = 1; i <= arcs; i++) {
        /* compute end and second control point */
        XVG_FT_Vector_From_Polar( &a3, radius,
                              angle_start + i * angle_diff / arcs );
        a2.x = XVG_FT_MulFix(  a3.y, coef );
        a2.y = XVG_FT_MulFix( -a3.x, coef );
      
        a3.x += center->x;
        a3.y += center->y;
        a2.x += a3.x;
        a2.y += a3.y;
      
        /* add cubic arc */
        error = ft_stroke_border_cubicto( border, &a1, &a2, &a3 );
        if (error)
            break;
      
        /* a0 = a3; */
        a1.x = a3.x - a2.x + a3.x;
        a1.y = a3.y - a2.y + a3.y;
    }

    return error;
}

static XVG_FT_Error ft_stroke_border_moveto(XVG_FT_StrokeBorder border, XVG_FT_Vector *to)
{
    /* close current open path if any ? */
    if (border->start >= 0)
        ft_stroke_border_close(border, FALSE);

    border->start = border->num_points;
    border->movable = FALSE;

    return ft_stroke_border_lineto(border, to, FALSE);
}

static void ft_stroke_border_init(XVG_FT_StrokeBorder border)
{
    border->points = NULL;
    border->tags = NULL;

    border->num_points = 0;
    border->max_points = 0;
    border->start = -1;
    border->valid = FALSE;
}

static void ft_stroke_border_reset(XVG_FT_StrokeBorder border)
{
    border->num_points = 0;
    border->start = -1;
    border->valid = FALSE;
}

static void ft_stroke_border_done(XVG_FT_StrokeBorder border)
{
    sfree(&border->points);
    sfree(&border->tags);

    border->num_points = 0;
    border->max_points = 0;
    border->start = -1;
    border->valid = FALSE;
}

static XVG_FT_Error ft_stroke_border_get_counts(XVG_FT_StrokeBorder border,
                                                XVG_FT_UInt *anum_points,
                                                XVG_FT_UInt *anum_contours)
{
    XVG_FT_Error error = 0;
    XVG_FT_UInt num_points = 0;
    XVG_FT_UInt num_contours = 0;

    XVG_FT_UInt count = border->num_points;
    XVG_FT_Byte *tags = border->tags;
    XVG_FT_Int in_contour = 0;

    for (; count > 0; count--, num_points++, tags++) {
        if (tags[0] & XVG_FT_STROKE_TAG_BEGIN) {
            if (in_contour != 0)
                goto fail;
            in_contour = 1;
        } else if (in_contour == 0) {
            goto fail;
        }
        if (tags[0] & XVG_FT_STROKE_TAG_END) {
            in_contour = 0;
            num_contours++;
        }
    }

    if (in_contour != 0)
        goto fail;

    border->valid = TRUE;

exit:
    *anum_points = num_points;
    *anum_contours = num_contours;
    return error;

fail:
    num_points = 0;
    num_contours = 0;
    goto exit;
}

static void ft_stroke_border_export(XVG_FT_StrokeBorder border, XVG_FT_Outline *outline)
{
    /* a border without points has no memory: memcpy does not take NULL */
    if (border->num_points == 0)
        return;

    /* copy point locations */
    memcpy(outline->points + outline->n_points, border->points,
           border->num_points * sizeof(XVG_FT_Vector));

    /* copy tags */
    {
        XVG_FT_UInt  count = border->num_points;
        XVG_FT_Byte *read = border->tags;
        XVG_FT_Byte *write = (XVG_FT_Byte*)outline->tags + outline->n_points;

        for (; count > 0; count--, read++, write++) {
            if (*read & XVG_FT_STROKE_TAG_ON)
                *write = XVG_FT_CURVE_TAG_ON;
            else if (*read & XVG_FT_STROKE_TAG_CUBIC)
                *write = XVG_FT_CURVE_TAG_CUBIC;
            else
                *write = XVG_FT_CURVE_TAG_CONIC;
        }
    }

    /* copy contours */
    {
        XVG_FT_UInt count = border->num_points;
        XVG_FT_Byte *tags = border->tags;
        XVG_FT_Int *write = outline->contours + outline->n_contours;
        XVG_FT_Int    idx = (XVG_FT_Int)outline->n_points;

        for (; count > 0; count--, tags++, idx++) {
            if (*tags & XVG_FT_STROKE_TAG_END) {
                *write++ = idx;
                outline->n_contours++;
            }
        }
    }

    outline->n_points = (int)(outline->n_points + border->num_points);

    assert(XVG_FT_Outline_Check(outline) == 0);
}

/*************************************************************************/
/*************************************************************************/
/*****                                                               *****/
/*****                           STROKER                             *****/
/*****                                                               *****/
/*************************************************************************/
/*************************************************************************/

#define XVG_FT_SIDE_TO_ROTATE(s) (XVG_FT_ANGLE_PI2 - (s)*XVG_FT_ANGLE_PI)

typedef struct XVG_FT_StrokerRec_ {
    XVG_FT_Angle  angle_in;            /* direction into curr join */
    XVG_FT_Angle  angle_out;           /* direction out of join  */
    XVG_FT_Vector center;              /* current position */
    XVG_FT_Fixed  line_length;         /* length of last lineto */
    XVG_FT_Bool   first_point;         /* is this the start? */
    XVG_FT_Bool   subpath_open;        /* is the subpath open? */
    XVG_FT_Angle  subpath_angle;       /* subpath start direction */
    XVG_FT_Vector subpath_start;       /* subpath start position */
    XVG_FT_Fixed  subpath_line_length; /* subpath start lineto len */
    XVG_FT_Bool   handle_wide_strokes; /* use wide strokes logic? */

    XVG_FT_Stroker_LineCap  line_cap;
    XVG_FT_Stroker_LineJoin line_join;
    XVG_FT_Stroker_LineJoin line_join_saved;
    XVG_FT_Fixed            miter_limit;
    XVG_FT_Fixed            radius;

    XVG_FT_StrokeBorderRec borders[2];
} XVG_FT_StrokerRec;

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_New(XVG_FT_Stroker *astroker)
{
    XVG_FT_Error   error = 0; /* assigned in XVG_FT_NEW */
    XVG_FT_Stroker stroker = NULL;

    stroker = (XVG_FT_StrokerRec*)calloc(1, sizeof(XVG_FT_StrokerRec));
    if (stroker) {
        ft_stroke_border_init(&stroker->borders[0]);
        ft_stroke_border_init(&stroker->borders[1]);
    } else {
        error = XVG_FT_ERR_OUT_OF_MEMORY;
    }

    *astroker = stroker;

    return error;
}

void XVG_FT_Stroker_Rewind(XVG_FT_Stroker stroker)
{
    if (stroker) {
        ft_stroke_border_reset(&stroker->borders[0]);
        ft_stroke_border_reset(&stroker->borders[1]);
    }
}

/* documentation is in ftstroke.h */
void XVG_FT_Stroker_Set(XVG_FT_Stroker stroker, XVG_FT_Fixed radius,
                        XVG_FT_Stroker_LineCap line_cap, XVG_FT_Stroker_LineJoin line_join,
                        XVG_FT_Fixed miter_limit)
{
    stroker->radius = radius;
    stroker->line_cap = line_cap;
    stroker->line_join = line_join;
    stroker->miter_limit = miter_limit;

    /* ensure miter limit has sensible value */
    if (stroker->miter_limit < 0x10000)
        stroker->miter_limit = 0x10000;

    /* save line join style:                                           */
    /* line join style can be temporarily changed when stroking curves */
    stroker->line_join_saved = line_join;

    XVG_FT_Stroker_Rewind(stroker);
}

/* documentation is in ftstroke.h */
void XVG_FT_Stroker_Done(XVG_FT_Stroker stroker)
{
    if (stroker) {
        ft_stroke_border_done(&stroker->borders[0]);
        ft_stroke_border_done(&stroker->borders[1]);

        free(stroker);
    }
}

/* create a circular arc at a corner or cap */
static XVG_FT_Error ft_stroker_arcto(XVG_FT_Stroker stroker, XVG_FT_Int side)
{
    XVG_FT_Angle        total, rotate;
    XVG_FT_Fixed        radius = stroker->radius;
    XVG_FT_Error        error = 0;
    XVG_FT_StrokeBorder border = stroker->borders + side;

    rotate = XVG_FT_SIDE_TO_ROTATE(side);

    total = XVG_FT_Angle_Diff(stroker->angle_in, stroker->angle_out);
    if (total == XVG_FT_ANGLE_PI) total = -rotate * 2;

    error = ft_stroke_border_arcto(border, &stroker->center, radius,
                                   stroker->angle_in + rotate, total);
    border->movable = FALSE;
    return error;
}

/* add a cap at the end of an opened path */
static XVG_FT_Error ft_stroker_cap(XVG_FT_Stroker stroker, XVG_FT_Angle angle, XVG_FT_Int side)
{
    XVG_FT_Error error = 0;

    if (stroker->line_cap == XVG_FT_STROKER_LINECAP_ROUND) {
        /* add a round cap */
        stroker->angle_in = angle;
        stroker->angle_out = angle + XVG_FT_ANGLE_PI;

        error = ft_stroker_arcto(stroker, side);
    } else {
        /* add a square or butt cap */
        XVG_FT_Vector        middle, delta;
        XVG_FT_Fixed         radius = stroker->radius;
        XVG_FT_StrokeBorder  border = stroker->borders + side;

        /* compute middle point and first angle point */
        XVG_FT_Vector_From_Polar( &middle, radius, angle );
        delta.x = side ?  middle.y : -middle.y;
        delta.y = side ? -middle.x :  middle.x;

        if (stroker->line_cap == XVG_FT_STROKER_LINECAP_SQUARE) {
            middle.x += stroker->center.x;
            middle.y += stroker->center.y;
        } else { /* XVG_FT_STROKER_LINECAP_BUTT */
            middle.x  = stroker->center.x;
            middle.y  = stroker->center.y;
        }

        delta.x  += middle.x;
        delta.y  += middle.y;

        error = ft_stroke_border_lineto(border, &delta, FALSE);
        if (error)
            goto exit;

        /* compute second angle point */
        delta.x = middle.x - delta.x + middle.x;
        delta.y = middle.y - delta.y + middle.y;

        error = ft_stroke_border_lineto(border, &delta, FALSE);
    }

exit:
    return error;
}

/* process an inside corner, i.e. compute intersection */
static XVG_FT_Error ft_stroker_inside(XVG_FT_Stroker stroker, XVG_FT_Int side,
                                      XVG_FT_Fixed line_length)
{
    XVG_FT_StrokeBorder border = stroker->borders + side;
    XVG_FT_Vector sigma = {0, 0};
    XVG_FT_Vector delta;
    XVG_FT_Bool intersect; /* use intersection of lines? */

    XVG_FT_Angle rotate = XVG_FT_SIDE_TO_ROTATE(side);

    XVG_FT_Angle theta = XVG_FT_Angle_Diff(stroker->angle_in, stroker->angle_out) / 2;

    /* Only intersect borders if between two lineto's and both */
    /* lines are long enough (line_length is zero for curves). */
    if (!border->movable || (line_length == 0)  || (theta > 0x59C000) || (theta < -0x59C000)) {
        intersect = FALSE;
    } else {
      /* compute minimum required length of lines */
        XVG_FT_Vector_Unit(&sigma, theta);
        XVG_FT_Fixed min_length = ft_pos_abs(XVG_FT_MulDiv(stroker->radius, sigma.y, sigma.x ));

        intersect = XVG_FT_BOOL(min_length && (stroker->line_length >= min_length) &&
                                (line_length >= min_length));
    }

    if (!intersect) {
        XVG_FT_Vector_From_Polar(&delta, stroker->radius, stroker->angle_out + rotate);
        delta.x += stroker->center.x;
        delta.y += stroker->center.y;

        border->movable = FALSE;
    } else {
        /* compute median angle */
        XVG_FT_Angle phi = stroker->angle_in + theta + rotate;

        XVG_FT_Fixed length = XVG_FT_DivFix(stroker->radius, sigma.x);

        XVG_FT_Vector_From_Polar(&delta, length, phi);
        delta.x += stroker->center.x;
        delta.y += stroker->center.y;
    }

    XVG_FT_Error error = ft_stroke_border_lineto(border, &delta, FALSE);

    return error;
}

  /* process an outside corner, i.e. compute bevel/miter/round */
static XVG_FT_Error ft_stroker_outside(XVG_FT_Stroker stroker, XVG_FT_Int side,
                                       XVG_FT_Fixed line_length)
{
    XVG_FT_StrokeBorder border = stroker->borders + side;
    XVG_FT_Error error;
    XVG_FT_Angle rotate;

    if ( stroker->line_join == XVG_FT_STROKER_LINEJOIN_ROUND ) {
        error = ft_stroker_arcto(stroker, side);
    } else {
        /* this is a mitered (pointed) or beveled (truncated) corner */
        XVG_FT_Fixed radius = stroker->radius;
        XVG_FT_Vector sigma = {0, 0};
        XVG_FT_Angle theta = 0, phi = 0;
        XVG_FT_Bool bevel, fixed_bevel;
      
      
        rotate = XVG_FT_SIDE_TO_ROTATE(side);
      
        bevel = XVG_FT_BOOL(stroker->line_join == XVG_FT_STROKER_LINEJOIN_BEVEL);
      
        fixed_bevel = XVG_FT_BOOL(stroker->line_join != XVG_FT_STROKER_LINEJOIN_MITER_VARIABLE);
      
        /* check miter limit first */
        if ( !bevel ) {
            theta = XVG_FT_Angle_Diff( stroker->angle_in, stroker->angle_out ) / 2;
          
            if ( theta == XVG_FT_ANGLE_PI2 )
              theta = -rotate;
          
            phi = stroker->angle_in + theta + rotate;
          
            XVG_FT_Vector_From_Polar(&sigma, stroker->miter_limit, theta);
          
            /* is miter limit exceeded? */
            if (sigma.x < 0x10000L) {
                /* don't create variable bevels for very small deviations; */
                /* FT_Sin(x) = 0 for x <= 57                               */
                if ( fixed_bevel || ft_pos_abs( theta ) > 57 )
                    bevel = TRUE;
            }
        }
      
        if (bevel) { /* this is a bevel (broken angle) */
          if (fixed_bevel) {
              /* the outer corners are simply joined together */
              XVG_FT_Vector delta;
            
              /* add bevel */
              XVG_FT_Vector_From_Polar(&delta, radius, stroker->angle_out + rotate);
              delta.x += stroker->center.x;
              delta.y += stroker->center.y;
            
              border->movable = FALSE;
              error = ft_stroke_border_lineto(border, &delta, FALSE);
          } else { /* variable bevel or clipped miter */
              /* the miter is truncated */
              XVG_FT_Vector  middle, delta;
              XVG_FT_Fixed   coef;
      
              /* compute middle point and first angle point */
              XVG_FT_Vector_From_Polar(&middle, XVG_FT_MulFix(radius, stroker->miter_limit), phi);
      
              coef    = XVG_FT_DivFix(0x10000L - sigma.x, sigma.y);
              delta.x = XVG_FT_MulFix(middle.y, coef);
              delta.y = XVG_FT_MulFix(-middle.x, coef);
             
              middle.x += stroker->center.x;
              middle.y += stroker->center.y;
              delta.x  += middle.x;
              delta.y  += middle.y;
             
              error = ft_stroke_border_lineto(border, &delta, FALSE);
              if (error)
                goto exit;
             
              /* compute second angle point */
              delta.x = middle.x - delta.x + middle.x;
              delta.y = middle.y - delta.y + middle.y;
             
              error = ft_stroke_border_lineto(border, &delta, FALSE);
              if (error)
                goto exit;
      
              /* finally, add an end point; only needed if not lineto */
              /* (line_length is zero for curves)                     */
              if ( line_length == 0 ) {
                XVG_FT_Vector_From_Polar(&delta, radius, stroker->angle_out + rotate);
             
                delta.x += stroker->center.x;
                delta.y += stroker->center.y;
             
                error = ft_stroke_border_lineto(border, &delta, FALSE);
              }
           }
        } else { /* this is a miter (intersection) */
            XVG_FT_Fixed   length;
            XVG_FT_Vector  delta;
          
            length = XVG_FT_MulDiv(stroker->radius, stroker->miter_limit, sigma.x);
          
            XVG_FT_Vector_From_Polar(&delta, length, phi);
            delta.x += stroker->center.x;
            delta.y += stroker->center.y;
          
            error = ft_stroke_border_lineto(border, &delta, FALSE);
            if (error)
                goto exit;
          
            /* now add an end point; only needed if not lineto */
            /* (line_length is zero for curves)                */
            if (line_length == 0) {
                XVG_FT_Vector_From_Polar(&delta, stroker->radius, stroker->angle_out + rotate);
                delta.x += stroker->center.x;
                delta.y += stroker->center.y;
              
                error = ft_stroke_border_lineto(border, &delta, FALSE);
            }
        }
    }

exit:
    return error;
}

static XVG_FT_Error ft_stroker_process_corner(XVG_FT_Stroker stroker, XVG_FT_Fixed line_length)
{
    XVG_FT_Error error = 0;

    XVG_FT_Angle turn = XVG_FT_Angle_Diff(stroker->angle_in, stroker->angle_out);

    /* no specific corner processing is required if the turn is 0 */
    if (turn == 0)
        goto exit;

    /* when we turn to the right, the inside side is 0 */
    XVG_FT_Int inside_side = 0;

    /* otherwise, the inside side is 1 */
    if (turn < 0)
        inside_side = 1;

    /* process the inside side */
    error = ft_stroker_inside(stroker, inside_side, line_length);
    if (error)
        goto exit;

    /* process the outside side */
    error = ft_stroker_outside(stroker, 1 - inside_side, line_length);

exit:
    return error;
}

/* add two points to the left and right borders corresponding to the */
/* start of the subpath                                              */
static XVG_FT_Error ft_stroker_subpath_start(XVG_FT_Stroker stroker, XVG_FT_Angle start_angle,
                                             XVG_FT_Fixed line_length)
{
    XVG_FT_Vector delta;
    XVG_FT_Vector point;
    XVG_FT_Error error;
    XVG_FT_StrokeBorder border;

    XVG_FT_Vector_From_Polar(&delta, stroker->radius, start_angle + XVG_FT_ANGLE_PI2);

    point.x = stroker->center.x + delta.x;
    point.y = stroker->center.y + delta.y;

    border = stroker->borders;
    error = ft_stroke_border_moveto(border, &point);
    if (error)
        goto exit;

    point.x = stroker->center.x - delta.x;
    point.y = stroker->center.y - delta.y;

    border++;
    error = ft_stroke_border_moveto(border, &point);

    /* save angle, position, and line length for last join */
    /* (line_length is zero for curves)                    */
    stroker->subpath_angle = start_angle;
    stroker->first_point = FALSE;
    stroker->subpath_line_length = line_length;

exit:
    return error;
}

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_LineTo(XVG_FT_Stroker stroker, XVG_FT_Vector *to)
{
    XVG_FT_Error error = 0;
    XVG_FT_StrokeBorder border;
    XVG_FT_Vector delta;
    XVG_FT_Angle angle;
    XVG_FT_Int side;
    XVG_FT_Fixed line_length;

    delta.x = to->x - stroker->center.x;
    delta.y = to->y - stroker->center.y;

    /* a zero-length lineto is a no-op; avoid creating a spurious corner */
    if ((delta.x == 0) && (delta.y == 0))
        goto exit;

    /* compute length of line */
    line_length = XVG_FT_Vector_Length(&delta);

    angle = XVG_FT_Atan2(delta.x, delta.y);
    XVG_FT_Vector_From_Polar(&delta, stroker->radius, angle + XVG_FT_ANGLE_PI2);

    /* process corner if necessary */
    if (stroker->first_point) {
        /* This is the first segment of a subpath.  We need to     */
        /* add a point to each border at their respective starting */
        /* point locations.                                        */
        error = ft_stroker_subpath_start(stroker, angle, line_length);
        if (error)
            goto exit;
    } else {
        /* process the current corner */
        stroker->angle_out = angle;
        error = ft_stroker_process_corner(stroker, line_length);
        if (error)
            goto exit;
    }

    /* now add a line segment to both the `inside' and `outside' paths */
    for (border = stroker->borders, side = 1; side >= 0; side--, border++) {
        XVG_FT_Vector point;

        point.x = to->x + delta.x;
        point.y = to->y + delta.y;

        /* the ends of lineto borders are movable */
        error = ft_stroke_border_lineto(border, &point, TRUE);
        if (error)
            goto exit;

        delta.x = -delta.x;
        delta.y = -delta.y;
    }

    stroker->angle_in = angle;
    stroker->center = *to;
    stroker->line_length = line_length;

exit:
    return error;
}

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_ConicTo(XVG_FT_Stroker stroker, XVG_FT_Vector *control,
                                    XVG_FT_Vector *to)
{
    XVG_FT_Error error = 0;
    XVG_FT_Vector bez_stack[34];
    XVG_FT_Vector *arc;
    XVG_FT_Vector *limit = bez_stack + 30;
    XVG_FT_Bool first_arc = TRUE;

    /* if all control points are coincident, this is a no-op; */
    /* avoid creating a spurious corner                       */
    if (XVG_FT_IS_SMALL(stroker->center.x - control->x) &&
        XVG_FT_IS_SMALL(stroker->center.y - control->y) &&
        XVG_FT_IS_SMALL(control->x - to->x) &&
        XVG_FT_IS_SMALL(control->y - to->y)) {
        stroker->center = *to;
        goto exit;
    }

    arc = bez_stack;
    arc[0] = *to;
    arc[1] = *control;
    arc[2] = stroker->center;

    while (arc >= bez_stack) {
        XVG_FT_Angle angle_in, angle_out;

        /* initialize with current direction */
        angle_in = angle_out = stroker->angle_in;

        if ((arc < limit) && !ft_conic_is_small_enough(arc, &angle_in, &angle_out)) {
            if (stroker->first_point)
                stroker->angle_in = angle_in;

            ft_conic_split(arc);
            arc += 2;
            continue;
        }

        if (first_arc) {
            first_arc = FALSE;

            /* process corner if necessary */
            if (stroker->first_point) {
                error = ft_stroker_subpath_start(stroker, angle_in, 0);
            } else {
                stroker->angle_out = angle_in;
                error = ft_stroker_process_corner(stroker, 0);
            }
        } else if (ft_pos_abs(XVG_FT_Angle_Diff(stroker->angle_in, angle_in)) >
                   XVG_FT_SMALL_CONIC_THRESHOLD / 4) {
            /* if the deviation from one arc to the next is too great, */
            /* add a round corner                                      */
            stroker->center = arc[2];
            stroker->angle_out = angle_in;
            stroker->line_join = XVG_FT_STROKER_LINEJOIN_ROUND;

            error = ft_stroker_process_corner(stroker, 0);

            /* reinstate line join style */
            stroker->line_join = stroker->line_join_saved;
        }

        if (error)
            goto exit;

        /* the arc's angle is small enough; we can add it directly to each border */
        {
            XVG_FT_Vector ctrl, end;
            XVG_FT_Angle theta, phi, rotate, alpha0 = 0;
            XVG_FT_Fixed length;
            XVG_FT_StrokeBorder border;
            XVG_FT_Int side;

            theta = XVG_FT_Angle_Diff(angle_in, angle_out) / 2;
            phi = angle_in + theta;
            length = XVG_FT_DivFix(stroker->radius, XVG_FT_Cos(theta));

            /* compute direction of original arc */
            if (stroker->handle_wide_strokes)
                alpha0 = XVG_FT_Atan2(arc[0].x - arc[2].x, arc[0].y - arc[2].y);

            for (border = stroker->borders, side = 0; side <= 1;
                 side++, border++) {
                rotate = XVG_FT_SIDE_TO_ROTATE(side);

                /* compute control point */
                XVG_FT_Vector_From_Polar(&ctrl, length, phi + rotate);
                ctrl.x += arc[1].x;
                ctrl.y += arc[1].y;

                /* compute end point */
                XVG_FT_Vector_From_Polar(&end, stroker->radius, angle_out + rotate);
                end.x += arc[0].x;
                end.y += arc[0].y;

                if (stroker->handle_wide_strokes) {
                    XVG_FT_Vector start;
                    XVG_FT_Angle  alpha1;

                    /* determine whether the border radius is greater than the
                     */
                    /* radius of curvature of the original arc */
                    start = border->points[border->num_points - 1];

                    alpha1 = XVG_FT_Atan2(end.x - start.x, end.y - start.y);

                    /* is the direction of the border arc opposite to */
                    /* that of the original arc? */
                    if (ft_pos_abs(XVG_FT_Angle_Diff(alpha0, alpha1)) > XVG_FT_ANGLE_PI / 2) {
                        XVG_FT_Angle  beta, gamma;
                        XVG_FT_Vector bvec, delta;
                        XVG_FT_Fixed  blen, sinA, sinB, alen;

                        /* use the sine rule to find the intersection point */
                        beta = XVG_FT_Atan2(arc[2].x - start.x, arc[2].y - start.y);
                        gamma = XVG_FT_Atan2(arc[0].x - end.x, arc[0].y - end.y);

                        bvec.x = end.x - start.x;
                        bvec.y = end.y - start.y;

                        blen = XVG_FT_Vector_Length(&bvec);

                        sinA = ft_pos_abs(XVG_FT_Sin(alpha1 - gamma));
                        sinB = ft_pos_abs(XVG_FT_Sin(beta - gamma));

                        alen = XVG_FT_MulDiv(blen, sinA, sinB);

                        XVG_FT_Vector_From_Polar(&delta, alen, beta);
                        delta.x += start.x;
                        delta.y += start.y;

                        /* circumnavigate the negative sector backwards */
                        border->movable = FALSE;
                        error = ft_stroke_border_lineto(border, &delta, FALSE);
                        if (error)
                            goto exit;
                        error = ft_stroke_border_lineto(border, &end, FALSE);
                        if (error)
                            goto exit;
                        error = ft_stroke_border_conicto(border, &ctrl, &start);
                        if (error)
                            goto exit;
                        /* and then move to the endpoint */
                        error = ft_stroke_border_lineto(border, &end, FALSE);
                        if (error)
                            goto exit;

                        continue;
                    }

                    /* else fall through */
                }

                /* simply add an arc */
                error = ft_stroke_border_conicto(border, &ctrl, &end);
                if (error)
                    goto exit;
            }
        }

        arc -= 2;
        stroker->angle_in = angle_out;
    }

    stroker->center = *to;
    stroker->line_length = 0;

exit:
    return error;
}

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_CubicTo(XVG_FT_Stroker stroker, XVG_FT_Vector *control1,
                                    XVG_FT_Vector *control2, XVG_FT_Vector *to)
{
    XVG_FT_Error   error = 0;
    XVG_FT_Vector  bez_stack[37];
    XVG_FT_Vector *arc;
    XVG_FT_Vector *limit = bez_stack + 32;
    XVG_FT_Bool    first_arc = TRUE;

    /* if all control points are coincident, this is a no-op; */
    /* avoid creating a spurious corner */
    if (XVG_FT_IS_SMALL(stroker->center.x - control1->x) &&
        XVG_FT_IS_SMALL(stroker->center.y - control1->y) &&
        XVG_FT_IS_SMALL(control1->x - control2->x) &&
        XVG_FT_IS_SMALL(control1->y - control2->y) &&
        XVG_FT_IS_SMALL(control2->x - to->x) &&
        XVG_FT_IS_SMALL(control2->y - to->y)) {
        stroker->center = *to;
        goto exit;
    }

    arc = bez_stack;
    arc[0] = *to;
    arc[1] = *control2;
    arc[2] = *control1;
    arc[3] = stroker->center;

    while (arc >= bez_stack) {
        XVG_FT_Angle angle_in, angle_mid, angle_out;

        /* initialize with current direction */
        angle_in = angle_out = angle_mid = stroker->angle_in;

        if ((arc < limit) && !ft_cubic_is_small_enough(arc, &angle_in, &angle_mid, &angle_out)) {
            if (stroker->first_point)
                stroker->angle_in = angle_in;

            ft_cubic_split(arc);
            arc += 3;
            continue;
        }

        if (first_arc) {
            first_arc = FALSE;

            /* process corner if necessary */
            if (stroker->first_point)
                error = ft_stroker_subpath_start(stroker, angle_in, 0);
            else {
                stroker->angle_out = angle_in;
                error = ft_stroker_process_corner(stroker, 0);
            }
        } else if (ft_pos_abs(XVG_FT_Angle_Diff(stroker->angle_in, angle_in)) >
                   XVG_FT_SMALL_CUBIC_THRESHOLD / 4) {
            /* if the deviation from one arc to the next is too great, */
            /* add a round corner                                      */
            stroker->center = arc[3];
            stroker->angle_out = angle_in;
            stroker->line_join = XVG_FT_STROKER_LINEJOIN_ROUND;

            error = ft_stroker_process_corner(stroker, 0);

            /* reinstate line join style */
            stroker->line_join = stroker->line_join_saved;
        }

        if (error)
            goto exit;

        /* the arc's angle is small enough; we can add it directly to each */
        /* border                                                          */
        {
            XVG_FT_Vector       ctrl1, ctrl2, end;
            XVG_FT_Angle        theta1, phi1, theta2, phi2, rotate, alpha0 = 0;
            XVG_FT_Fixed        length1, length2;
            XVG_FT_StrokeBorder border;
            XVG_FT_Int          side;

            theta1 = XVG_FT_Angle_Diff(angle_in, angle_mid) / 2;
            theta2 = XVG_FT_Angle_Diff(angle_mid, angle_out) / 2;
            phi1 = ft_angle_mean(angle_in, angle_mid);
            phi2 = ft_angle_mean(angle_mid, angle_out);
            length1 = XVG_FT_DivFix(stroker->radius, XVG_FT_Cos(theta1));
            length2 = XVG_FT_DivFix(stroker->radius, XVG_FT_Cos(theta2));

            /* compute direction of original arc */
            if (stroker->handle_wide_strokes)
                alpha0 = XVG_FT_Atan2(arc[0].x - arc[3].x, arc[0].y - arc[3].y);

            for (border = stroker->borders, side = 0; side <= 1; side++, border++) {
                rotate = XVG_FT_SIDE_TO_ROTATE(side);

                /* compute control points */
                XVG_FT_Vector_From_Polar(&ctrl1, length1, phi1 + rotate);
                ctrl1.x += arc[2].x;
                ctrl1.y += arc[2].y;

                XVG_FT_Vector_From_Polar(&ctrl2, length2, phi2 + rotate);
                ctrl2.x += arc[1].x;
                ctrl2.y += arc[1].y;

                /* compute end point */
                XVG_FT_Vector_From_Polar(&end, stroker->radius, angle_out + rotate);
                end.x += arc[0].x;
                end.y += arc[0].y;

                if (stroker->handle_wide_strokes) {
                    XVG_FT_Vector start;
                    XVG_FT_Angle  alpha1;

                    /* determine whether the border radius is greater than the
                     */
                    /* radius of curvature of the original arc */
                    start = border->points[border->num_points - 1];

                    alpha1 = XVG_FT_Atan2(end.x - start.x, end.y - start.y);

                    /* is the direction of the border arc opposite to */
                    /* that of the original arc? */
                    if (ft_pos_abs(XVG_FT_Angle_Diff(alpha0, alpha1)) > XVG_FT_ANGLE_PI / 2) {
                        XVG_FT_Angle  beta, gamma;
                        XVG_FT_Vector bvec, delta;
                        XVG_FT_Fixed  blen, sinA, sinB, alen;

                        /* use the sine rule to find the intersection point */
                        beta = XVG_FT_Atan2(arc[3].x - start.x, arc[3].y - start.y);
                        gamma = XVG_FT_Atan2(arc[0].x - end.x, arc[0].y - end.y);

                        bvec.x = end.x - start.x;
                        bvec.y = end.y - start.y;

                        blen = XVG_FT_Vector_Length(&bvec);

                        sinA = ft_pos_abs(XVG_FT_Sin(alpha1 - gamma));
                        sinB = ft_pos_abs(XVG_FT_Sin(beta - gamma));

                        alen = XVG_FT_MulDiv(blen, sinA, sinB);

                        XVG_FT_Vector_From_Polar(&delta, alen, beta);
                        delta.x += start.x;
                        delta.y += start.y;

                        /* circumnavigate the negative sector backwards */
                        border->movable = FALSE;
                        error = ft_stroke_border_lineto(border, &delta, FALSE);
                        if (error)
                            goto exit;
                        error = ft_stroke_border_lineto(border, &end, FALSE);
                        if (error)
                            goto exit;
                        error = ft_stroke_border_cubicto(border, &ctrl2, &ctrl1, &start);
                        if (error)
                            goto exit;
                        /* and then move to the endpoint */
                        error = ft_stroke_border_lineto(border, &end, FALSE);
                        if (error)
                            goto exit;

                        continue;
                    }

                    /* else fall through */
                }

                /* simply add an arc */
                error = ft_stroke_border_cubicto(border, &ctrl1, &ctrl2, &end);
                if (error)
                    goto exit;
            }
        }

        arc -= 3;

        stroker->angle_in = angle_out;
    }

    stroker->center = *to;
    stroker->line_length = 0;

exit:
    return error;
}

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_BeginSubPath(XVG_FT_Stroker stroker, XVG_FT_Vector *to,
                                         XVG_FT_Bool open)
{
    /* We cannot process the first point, because there is not enough      */
    /* information regarding its corner/cap.  The latter will be processed */
    /* in the `XVG_FT_Stroker_EndSubPath' routine.                             */
    /*                                                                     */
    stroker->first_point = TRUE;
    stroker->center = *to;
    stroker->subpath_open = open;

    /* Determine if we need to check whether the border radius is greater */
    /* than the radius of curvature of a curve, to handle this case       */
    /* specially.  This is only required if bevel joins or butt caps may  */
    /* be created, because round & miter joins and round & square caps    */
    /* cover the negative sector created with wide strokes.               */
    stroker->handle_wide_strokes =
        XVG_FT_BOOL((stroker->line_join != XVG_FT_STROKER_LINEJOIN_ROUND) ||
                   (stroker->subpath_open && (stroker->line_cap == XVG_FT_STROKER_LINECAP_BUTT)));

    /* record the subpath start point for each border */
    stroker->subpath_start = *to;

    stroker->angle_in = 0;

    return 0;
}

static XVG_FT_Error ft_stroker_add_reverse_left(XVG_FT_Stroker stroker, XVG_FT_Bool open)
{
    XVG_FT_StrokeBorder right = stroker->borders + 0;
    XVG_FT_StrokeBorder left = stroker->borders + 1;
    XVG_FT_Int          new_points;
    XVG_FT_Error        error = 0;

    assert(left->start >= 0);

    new_points = left->num_points - left->start;
    if (new_points > 0) {
        error = ft_stroke_border_grow(right, (XVG_FT_UInt)new_points);
        if (error)
            goto exit;

        {
            XVG_FT_Vector *dst_point = right->points + right->num_points;
            XVG_FT_Byte     *dst_tag = right->tags + right->num_points;
            XVG_FT_Vector *src_point = left->points + left->num_points - 1;
            XVG_FT_Byte     *src_tag = left->tags + left->num_points - 1;

            while (src_point >= left->points + left->start) {
                *dst_point = *src_point;
                *dst_tag = *src_tag;

                if (open) {
                    dst_tag[0] &= ~XVG_FT_STROKE_TAG_BEGIN_END;
                } else {
                    XVG_FT_Byte ttag = (XVG_FT_Byte)(dst_tag[0] & XVG_FT_STROKE_TAG_BEGIN_END);

                    /* switch begin/end tags if necessary */
                    if ((ttag == XVG_FT_STROKE_TAG_BEGIN) || (ttag == XVG_FT_STROKE_TAG_END))
                        dst_tag[0] ^= XVG_FT_STROKE_TAG_BEGIN_END;
                }

                src_point--;
                src_tag--;
                dst_point++;
                dst_tag++;
            }
        }

        left->num_points = left->start;
        right->num_points += new_points;

        right->movable = FALSE;
        left->movable = FALSE;
    }

exit:
    return error;
}

/* documentation is in ftstroke.h */

/* there's a lot of magic in this function! */
XVG_FT_Error XVG_FT_Stroker_EndSubPath(XVG_FT_Stroker stroker)
{
    XVG_FT_Error error = 0;

    if (stroker->subpath_open) {
        XVG_FT_StrokeBorder right = stroker->borders;

        /* All right, this is an opened path, we need to add a cap between */
        /* right & left, add the reverse of left, then add a final cap     */
        /* between left & right.                                           */
        error = ft_stroker_cap(stroker, stroker->angle_in, 0);
        if (error)
            goto exit;

        /* add reversed points from `left' to `right' */
        error = ft_stroker_add_reverse_left(stroker, TRUE);
        if (error)
            goto exit;

        /* now add the final cap */
        stroker->center = stroker->subpath_start;
        error = ft_stroker_cap(stroker, stroker->subpath_angle + XVG_FT_ANGLE_PI, 0);
        if (error)
            goto exit;

        /* Now end the right subpath accordingly.  The left one is */
        /* rewind and doesn't need further processing.             */
        ft_stroke_border_close(right, FALSE);
    } else {
        XVG_FT_Angle turn;
        XVG_FT_Int inside_side;

        /* close the path if needed */
        if (stroker->center.x != stroker->subpath_start.x ||
            stroker->center.y != stroker->subpath_start.y) {
            error = XVG_FT_Stroker_LineTo(stroker, &stroker->subpath_start);
            if (error)
                goto exit;
        }

        /* process the corner */
        stroker->angle_out = stroker->subpath_angle;
        turn = XVG_FT_Angle_Diff(stroker->angle_in, stroker->angle_out);

        /* no specific corner processing is required if the turn is 0 */
        if (turn != 0) {
            /* when we turn to the right, the inside side is 0 */
            inside_side = 0;

            /* otherwise, the inside side is 1 */
            if (turn < 0) inside_side = 1;

            error = ft_stroker_inside(stroker, inside_side, stroker->subpath_line_length);
            if (error)
                goto exit;

            /* process the outside side */
            error = ft_stroker_outside(stroker, 1 - inside_side, stroker->subpath_line_length);
            if (error)
                goto exit;
        }

        /* then end our two subpaths */
        ft_stroke_border_close(stroker->borders + 0, FALSE);
        ft_stroke_border_close(stroker->borders + 1, TRUE);
    }

exit:
    return error;
}

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_GetBorderCounts(XVG_FT_Stroker stroker, XVG_FT_StrokerBorder border,
                                            XVG_FT_UInt *anum_points, XVG_FT_UInt *anum_contours)
{
    XVG_FT_UInt num_points = 0, num_contours = 0;
    XVG_FT_Error error;

    if (!stroker || border > 1) {
        error = -1;  // XVG_FT_THROW( Invalid_Argument );
        goto exit;
    }

    error = ft_stroke_border_get_counts(stroker->borders + border, &num_points, &num_contours);
exit:
    if (anum_points)
        *anum_points = num_points;

    if (anum_contours)
        *anum_contours = num_contours;

    return error;
}

/* documentation is in ftstroke.h */

XVG_FT_Error XVG_FT_Stroker_GetCounts(XVG_FT_Stroker stroker, XVG_FT_UInt *anum_points,
                                      XVG_FT_UInt *anum_contours)
{
    XVG_FT_UInt  count1, count2, num_points = 0;
    XVG_FT_UInt  count3, count4, num_contours = 0;
    XVG_FT_Error error;

    error = ft_stroke_border_get_counts(stroker->borders + 0, &count1, &count2);
    if (error)
        goto exit;

    error = ft_stroke_border_get_counts(stroker->borders + 1, &count3, &count4);
    if (error)
        goto exit;

    num_points = count1 + count3;
    num_contours = count2 + count4;

exit:
    *anum_points = num_points;
    *anum_contours = num_contours;
    return error;
}

/* documentation is in ftstroke.h */

void XVG_FT_Stroker_ExportBorder(XVG_FT_Stroker stroker, XVG_FT_StrokerBorder border,
                                 XVG_FT_Outline *outline)
{
    if ((border == XVG_FT_STROKER_BORDER_LEFT) || (border == XVG_FT_STROKER_BORDER_RIGHT)) {
        XVG_FT_StrokeBorder sborder = &stroker->borders[border];

        if (sborder->valid)
            ft_stroke_border_export(sborder, outline);
    }
}

/* documentation is in ftstroke.h */

void XVG_FT_Stroker_Export(XVG_FT_Stroker stroker, XVG_FT_Outline* outline)
{
    XVG_FT_Stroker_ExportBorder(stroker, XVG_FT_STROKER_BORDER_LEFT, outline);
    XVG_FT_Stroker_ExportBorder(stroker, XVG_FT_STROKER_BORDER_RIGHT, outline);
}

/* documentation is in ftstroke.h */

/*
 *  The following is very similar to XVG_FT_Outline_Decompose, except
 *  that we do support opened paths, and do not scale the outline.
 */
XVG_FT_Error XVG_FT_Stroker_ParseOutline(XVG_FT_Stroker stroker, const XVG_FT_Outline *outline)
{
    XVG_FT_Vector v_last;
    XVG_FT_Vector v_control;
    XVG_FT_Vector v_start;

    XVG_FT_Vector* point;
    XVG_FT_Vector* limit;
    char *tags;

    XVG_FT_Error error;

    XVG_FT_Int  n;     /* index of contour in outline     */
    XVG_FT_UInt first; /* index of first point in contour */
    XVG_FT_Int  tag;   /* current point's state           */

    if (!outline || !stroker)
        return -1;  // XVG_FT_THROW( Invalid_Argument );

    XVG_FT_Stroker_Rewind(stroker);

    first = 0;

    for (n = 0; n < outline->n_contours; n++) {
        XVG_FT_UInt last; /* index of last point in contour */

        last = outline->contours[n];
        limit = outline->points + last;

        /* skip empty points; we don't stroke these */
        if (last <= first) {
            first = last + 1;
            continue;
        }

        v_start = outline->points[first];
        v_last = outline->points[last];

        v_control = v_start;

        point = outline->points + first;
        tags = outline->tags + first;
        tag = XVG_FT_CURVE_TAG(tags[0]);

        /* A contour cannot start with a cubic control point! */
        if (tag == XVG_FT_CURVE_TAG_CUBIC)
            goto invalid_outline;

        /* check first point to determine origin */
        if (tag == XVG_FT_CURVE_TAG_CONIC) {
            /* First point is conic control.  Yes, this happens. */
            if (XVG_FT_CURVE_TAG(outline->tags[last]) == XVG_FT_CURVE_TAG_ON) {
                /* start at last point if it is on the curve */
                v_start = v_last;
                limit--;
            } else {
                /* if both first and last points are conic, */
                /* start at their middle                    */
                v_start.x = (v_start.x + v_last.x) / 2;
                v_start.y = (v_start.y + v_last.y) / 2;
            }
            point--;
            tags--;
        }

        error = XVG_FT_Stroker_BeginSubPath(stroker, &v_start, outline->contours_flag[n]);
        if (error)
            goto exit;

        while (point < limit) {
            point++;
            tags++;

            tag = XVG_FT_CURVE_TAG(tags[0]);
            switch (tag) {
            case XVG_FT_CURVE_TAG_ON: { /* emit a single line_to */
                XVG_FT_Vector vec;

                vec.x = point->x;
                vec.y = point->y;

                error = XVG_FT_Stroker_LineTo(stroker, &vec);
                if (error)
                    goto exit;
                continue;
            }
            case XVG_FT_CURVE_TAG_CONIC: /* consume conic arcs */
                v_control.x = point->x;
                v_control.y = point->y;

do_conic:
                if (point < limit) {
                    XVG_FT_Vector vec;
                    XVG_FT_Vector v_middle;

                    point++;
                    tags++;
                    tag = XVG_FT_CURVE_TAG(tags[0]);

                    vec = point[0];

                    if (tag == XVG_FT_CURVE_TAG_ON) {
                        error = XVG_FT_Stroker_ConicTo(stroker, &v_control, &vec);
                        if (error)
                            goto exit;
                        continue;
                    }

                    if ((tag != XVG_FT_CURVE_TAG_CONIC))
                        goto invalid_outline;

                    v_middle.x = (v_control.x + vec.x) / 2;
                    v_middle.y = (v_control.y + vec.y) / 2;

                    error = XVG_FT_Stroker_ConicTo(stroker, &v_control, &v_middle);
                    if (error)
                        goto exit;

                    v_control = vec;
                    goto do_conic;
                }

                error = XVG_FT_Stroker_ConicTo(stroker, &v_control, &v_start);
                goto close;
            default: { /* XVG_FT_CURVE_TAG_CUBIC */
                XVG_FT_Vector vec1, vec2;

                if ((point + 1 > limit) || (XVG_FT_CURVE_TAG(tags[1]) != XVG_FT_CURVE_TAG_CUBIC))
                    goto invalid_outline;

                point += 2;
                tags += 2;

                vec1 = point[-2];
                vec2 = point[-1];

                if (point <= limit) {
                    XVG_FT_Vector vec;

                    vec = point[0];

                    error = XVG_FT_Stroker_CubicTo(stroker, &vec1, &vec2, &vec);
                    if (error)
                        goto exit;
                    continue;
                }

                error = XVG_FT_Stroker_CubicTo(stroker, &vec1, &vec2, &v_start);
                goto close;
            }
            }
        }

close:
        if (error)
            goto exit;

        if (stroker->first_point) {
            stroker->subpath_open = TRUE;
            error = ft_stroker_subpath_start(stroker, 0, 0);
            if (error)
                goto exit;
        }

        error = XVG_FT_Stroker_EndSubPath(stroker);
        if (error)
            goto exit;

        first = last + 1;
    }

    return 0;

exit:
    return error;

invalid_outline:
    return -2;  // XVG_FT_THROW( Invalid_Outline );
}
