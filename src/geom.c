/* SurfaceNote - geometry helpers */
#include "geom.h"
#include <math.h>
#include <string.h>

double seg_dist2(double px, double py, double ax, double ay, double bx, double by)
{
    double dx = bx - ax, dy = by - ay;
    double l2 = dx * dx + dy * dy;
    double t = l2 > 1e-12 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
    if (t < 0) t = 0; else if (t > 1) t = 1;
    double qx = ax + t * dx - px, qy = ay + t * dy - py;
    return qx * qx + qy * qy;
}

gboolean poly_contains(const double *xy, int n, double x, double y)
{
    gboolean in = FALSE;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        double xi = xy[2 * i], yi = xy[2 * i + 1], xj = xy[2 * j], yj = xy[2 * j + 1];
        if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi)) in = !in;
    }
    return in;
}

static gboolean circle_touches_bbox(const Item *s, double cx, double cy, double r)
{
    return !(cx + r < s->bbox.x0 || cx - r > s->bbox.x1 || cy + r < s->bbox.y0 || cy - r > s->bbox.y1);
}

gboolean stroke_hit(const Item *s, double cx, double cy, double r)
{
    if (s->type != ITEM_STROKE || !circle_touches_bbox(s, cx, cy, r)) return FALSE;
    if (s->npts == 1) {
        double rr = r + s->pts[0].w * 0.5;
        return (s->pts[0].x - cx) * (s->pts[0].x - cx) + (s->pts[0].y - cy) * (s->pts[0].y - cy) < rr * rr;
    }
    for (guint i = 1; i < s->npts; i++) {
        double rr = r + MAX(s->pts[i - 1].w, s->pts[i].w) * 0.5;
        if (seg_dist2(cx, cy, s->pts[i - 1].x, s->pts[i - 1].y, s->pts[i].x, s->pts[i].y) < rr * rr) return TRUE;
    }
    return FALSE;
}

static Item *fragment(const Item *s, const SPoint *p, guint n)
{
    Item *it = item_new(ITEM_STROKE);
    it->pen = s->pen;
    it->color = s->color;
    it->flags = s->flags;
    it->z = s->z;
    it->npts = n;
    it->pts = g_memdup2(p, sizeof(SPoint) * n);
    item_update_bbox(it);
    return it;
}

GPtrArray *stroke_erase_area(const Item *s, double cx, double cy, double r)
{
    if (s->type != ITEM_STROKE || s->npts == 0 || !circle_touches_bbox(s, cx, cy, r)) return NULL;
    /* densify segments near the eraser so the cut follows the circle closely */
    GArray *d = g_array_sized_new(FALSE, FALSE, sizeof(SPoint), s->npts + 32);
    double step = MAX(r / 3.0, 0.4);
    g_array_append_val(d, s->pts[0]);
    for (guint i = 1; i < s->npts; i++) {
        SPoint a = s->pts[i - 1], b = s->pts[i];
        double len = hypot(b.x - a.x, b.y - a.y);
        double rr = r + MAX(a.w, b.w) * 0.5;
        if (len > step && seg_dist2(cx, cy, a.x, a.y, b.x, b.y) < rr * rr) {
            int k = (int)ceil(len / step);
            if (k > 4000) k = 4000;
            for (int j = 1; j < k; j++) {
                double t = (double)j / k;
                SPoint q = { (float)(a.x + (b.x - a.x) * t), (float)(a.y + (b.y - a.y) * t),
                             (float)(a.w + (b.w - a.w) * t) };
                g_array_append_val(d, q);
            }
        }
        g_array_append_val(d, b);
    }
    guint n = d->len;
    SPoint *p = (SPoint *)d->data;
    gboolean *gone = g_new0(gboolean, n);
    gboolean any = FALSE;
    for (guint i = 0; i < n; i++) {
        double rr = r + p[i].w * 0.5;
        if ((p[i].x - cx) * (p[i].x - cx) + (p[i].y - cy) * (p[i].y - cy) < rr * rr) { gone[i] = TRUE; any = TRUE; }
    }
    if (!any) { g_free(gone); g_array_unref(d); return NULL; }
    GPtrArray *res = g_ptr_array_new_with_free_func((GDestroyNotify)item_unref);
    guint start = 0;
    while (start < n) {
        while (start < n && gone[start]) start++;
        guint end = start;
        while (end < n && !gone[end]) end++;
        if (end > start + 1 || (end == start + 1 && s->npts == 1))
            g_ptr_array_add(res, fragment(s, p + start, end - start));
        start = end;
    }
    g_free(gone);
    g_array_unref(d);
    return res;
}

gboolean item_in_lasso(const Item *it, const double *xy, int n)
{
    if (n < 3) return FALSE;
    if (it->type != ITEM_STROKE) {
        double cx = (it->bbox.x0 + it->bbox.x1) / 2, cy = (it->bbox.y0 + it->bbox.y1) / 2;
        return poly_contains(xy, n, cx, cy);
    }
    /* quick reject on bbox of polygon */
    double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
    for (int i = 0; i < n; i++) {
        minx = MIN(minx, xy[2 * i]); maxx = MAX(maxx, xy[2 * i]);
        miny = MIN(miny, xy[2 * i + 1]); maxy = MAX(maxy, xy[2 * i + 1]);
    }
    if (it->bbox.x1 < minx || it->bbox.x0 > maxx || it->bbox.y1 < miny || it->bbox.y0 > maxy) return FALSE;
    guint inside = 0, step = it->npts > 200 ? it->npts / 100 : 1, total = 0;
    for (guint i = 0; i < it->npts; i += step) {
        total++;
        if (poly_contains(xy, n, it->pts[i].x, it->pts[i].y)) inside++;
    }
    return total > 0 && inside * 2 >= total;
}

/* ---------------------------------------------------- shape recognition */
typedef struct { double x, y; } V2;

static double pt_seg_dist(V2 p, V2 a, V2 b) { return sqrt(seg_dist2(p.x, p.y, a.x, a.y, b.x, b.y)); }

static void dp(const V2 *p, int i0, int i1, double eps, gboolean *keep)
{
    double dmax = 0; int idx = -1;
    for (int i = i0 + 1; i < i1; i++) {
        double d = pt_seg_dist(p[i], p[i0], p[i1]);
        if (d > dmax) { dmax = d; idx = i; }
    }
    if (idx >= 0 && dmax > eps) {
        keep[idx] = TRUE;
        dp(p, i0, idx, eps, keep);
        dp(p, idx, i1, eps, keep);
    }
}

static SPoint mk(double x, double y, double w) { SPoint s = { (float)x, (float)y, (float)w }; return s; }

ShapeKind shape_recognize(const SPoint *pts, guint n, SPoint **out, guint *nout)
{
    *out = NULL; *nout = 0;
    if (n < 4) return SHAPE_NONE;
    double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18, L = 0, wsum = 0;
    for (guint i = 0; i < n; i++) {
        minx = MIN(minx, pts[i].x); maxx = MAX(maxx, pts[i].x);
        miny = MIN(miny, pts[i].y); maxy = MAX(maxy, pts[i].y);
        wsum += pts[i].w;
        if (i) L += hypot(pts[i].x - pts[i - 1].x, pts[i].y - pts[i - 1].y);
    }
    double D = hypot(maxx - minx, maxy - miny);
    double w = wsum / n;
    if (D < 12 || L < 1e-6) return SHAPE_NONE;
    double chord = hypot(pts[n - 1].x - pts[0].x, pts[n - 1].y - pts[0].y);

    if (chord / L > 0.94) {
        double ax = pts[0].x, ay = pts[0].y, bx = pts[n - 1].x, by = pts[n - 1].y;
        double ang = atan2(by - ay, bx - ax);
        double snap = round(ang / (M_PI / 4)) * (M_PI / 4);
        if (fabs(ang - snap) < 5.0 * M_PI / 180) {
            double len = hypot(bx - ax, by - ay);
            bx = ax + cos(snap) * len; by = ay + sin(snap) * len;
        }
        *out = g_new(SPoint, 2);
        (*out)[0] = mk(ax, ay, w); (*out)[1] = mk(bx, by, w);
        *nout = 2;
        return SHAPE_LINE;
    }
    if (chord > 0.25 * D) return SHAPE_NONE;

    /* resample the closed outline to M evenly spaced points */
    enum { M = 96 };
    V2 rs[M + 1];
    double total = L + chord, seg = total / M, acc = 0;
    int k = 0;
    rs[k++] = (V2){ pts[0].x, pts[0].y };
    for (guint i = 1; i <= n && k < M; i++) {
        V2 a = { pts[i - 1].x, pts[i - 1].y };
        V2 b = i < n ? (V2){ pts[i].x, pts[i].y } : (V2){ pts[0].x, pts[0].y };
        double l = hypot(b.x - a.x, b.y - a.y), pos = 0;
        while (acc + (l - pos) >= seg && k < M) {
            pos += seg - acc;
            acc = 0;
            double t = l > 0 ? pos / l : 0;
            rs[k++] = (V2){ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t };
        }
        acc += l - pos;
    }
    while (k < M) { rs[k] = rs[k - 1]; k++; }
    rs[M] = rs[0];

    /* polygon via Douglas-Peucker on the closed loop, split at the farthest point */
    gboolean keep[M + 1];
    memset(keep, 0, sizeof keep);
    int far = 0; double fd = 0;
    for (int i = 1; i < M; i++) {
        double d = hypot(rs[i].x - rs[0].x, rs[i].y - rs[0].y);
        if (d > fd) { fd = d; far = i; }
    }
    keep[0] = keep[far] = keep[M] = TRUE;
    double eps = 0.055 * D;
    dp(rs, 0, far, eps, keep);
    dp(rs, far, M, eps, keep);
    V2 v[M + 1]; int nv = 0;
    for (int i = 0; i < M; i++) if (keep[i]) v[nv++] = rs[i];
    /* prune nearly collinear vertices */
    gboolean changed = TRUE;
    while (changed && nv > 3) {
        changed = FALSE;
        for (int i = 0; i < nv; i++) {
            V2 a = v[(i + nv - 1) % nv], b = v[i], c = v[(i + 1) % nv];
            double a1 = atan2(b.y - a.y, b.x - a.x), a2 = atan2(c.y - b.y, c.x - b.x);
            double dd = fabs(remainder(a2 - a1, 2 * M_PI));
            if (dd < 22.0 * M_PI / 180 || hypot(c.x - b.x, c.y - b.y) < 0.06 * D) {
                memmove(&v[i], &v[i + 1], sizeof(V2) * (nv - i - 1));
                nv--; changed = TRUE; break;
            }
        }
    }
    double perr = 0;
    for (int i = 0; i < M; i++) {
        double best = 1e18;
        for (int j = 0; j < nv; j++) best = MIN(best, pt_seg_dist(rs[i], v[j], v[(j + 1) % nv]));
        perr += best;
    }
    perr /= M * D;

    /* ellipse fit (axis aligned) */
    double eminx = 1e18, eminy = 1e18, emaxx = -1e18, emaxy = -1e18;
    for (int i = 0; i < M; i++) {
        eminx = MIN(eminx, rs[i].x); emaxx = MAX(emaxx, rs[i].x);
        eminy = MIN(eminy, rs[i].y); emaxy = MAX(emaxy, rs[i].y);
    }
    double cx = (eminx + emaxx) / 2, cy = (eminy + emaxy) / 2;
    double rx = MAX((emaxx - eminx) / 2, 1e-3), ry = MAX((emaxy - eminy) / 2, 1e-3);
    double eerr = 0;
    for (int i = 0; i < M; i++)
        eerr += fabs(hypot((rs[i].x - cx) / rx, (rs[i].y - cy) / ry) - 1.0);
    eerr /= M;

    if ((nv == 3 || nv == 4) && perr < 0.028 && eerr > 0.06) {
        if (nv == 4) {
            gboolean aligned = TRUE;
            for (int i = 0; i < 4; i++) {
                V2 a = v[i], b = v[(i + 1) % 4];
                double ang = fabs(remainder(atan2(b.y - a.y, b.x - a.x), M_PI / 2));
                if (ang > 14.0 * M_PI / 180) aligned = FALSE;
            }
            *out = g_new(SPoint, 5);
            if (aligned) {
                double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
                for (int i = 0; i < 4; i++) {
                    x0 = MIN(x0, v[i].x); x1 = MAX(x1, v[i].x); y0 = MIN(y0, v[i].y); y1 = MAX(y1, v[i].y);
                }
                (*out)[0] = mk(x0, y0, w); (*out)[1] = mk(x1, y0, w); (*out)[2] = mk(x1, y1, w);
                (*out)[3] = mk(x0, y1, w); (*out)[4] = mk(x0, y0, w);
            } else {
                for (int i = 0; i < 4; i++) (*out)[i] = mk(v[i].x, v[i].y, w);
                (*out)[4] = (*out)[0];
            }
            *nout = 5;
            return aligned ? SHAPE_RECT : SHAPE_QUAD;
        }
        *out = g_new(SPoint, 4);
        for (int i = 0; i < 3; i++) (*out)[i] = mk(v[i].x, v[i].y, w);
        (*out)[3] = (*out)[0];
        *nout = 4;
        return SHAPE_TRIANGLE;
    }
    if (eerr < 0.14) {
        if (fabs(rx - ry) / MAX(rx, ry) < 0.12) rx = ry = (rx + ry) / 2;
        int ne = 96;
        *out = g_new(SPoint, ne + 1);
        for (int i = 0; i <= ne; i++) {
            double t = 2 * M_PI * i / ne;
            (*out)[i] = mk(cx + rx * cos(t), cy + ry * sin(t), w);
        }
        *nout = ne + 1;
        return SHAPE_ELLIPSE;
    }
    return SHAPE_NONE;
}
