/* SurfaceNote - geometry helpers: eraser, lasso, shape recognition */
#pragma once
#include "model.h"

double seg_dist2(double px, double py, double ax, double ay, double bx, double by);
gboolean poly_contains(const double *xy, int n, double x, double y);

/* whole-stroke eraser: does a circle touch the stroke? */
gboolean stroke_hit(const Item *s, double cx, double cy, double r);

/* partial eraser: returns NULL if untouched, else array (maybe empty) of fragment items */
GPtrArray *stroke_erase_area(const Item *s, double cx, double cy, double r);

/* lasso selection test (polygon in page-local coords) */
gboolean item_in_lasso(const Item *it, const double *xy, int n);

typedef enum { SHAPE_NONE, SHAPE_LINE, SHAPE_TRIANGLE, SHAPE_RECT, SHAPE_QUAD, SHAPE_ELLIPSE } ShapeKind;
/* Recognise a hand-drawn shape. On success *out (g_free) holds polyline points of uniform width */
ShapeKind shape_recognize(const SPoint *pts, guint n, SPoint **out, guint *nout);
