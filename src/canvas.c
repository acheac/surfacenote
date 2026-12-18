/* SurfaceNote - the ink canvas widget
 *
 * Low-latency design:
 *  - committed content is rasterised into 256x256 device-pixel tiles that are cached as GPU
 *    textures; scrolling / redraws only reuse textures (no CPU work).
 *  - the stroke being drawn is rendered incrementally into a separate set of "active" tiles:
 *    each pen sample only rasterises its own short segment and re-uploads 1-2 small tiles.
 *  - every pen sample is used (motion history / coalesced events are unpacked).
 *  - the newest segment plus a prediction of where the pen tip is *now* (quadratic least-squares
 *    fit of the last ~40 ms of samples, extrapolated ~1.5 frames) is drawn as a tiny vector
 *    overlay every frame. The compositor pipeline on GNOME is 2-3 frames long; prediction is
 *    what makes the ink feel attached to the tip, as Windows Ink does.
 *  - the system cursor is hidden while the pen is down so it never visibly runs ahead of the ink.
 */
#include "canvas.h"
#include "compat.h"
#include "render.h"
#include "geom.h"
#include "settings.h"
#include "widgets.h"
#include <math.h>
#include <string.h>

#define TILE 256
#define MAX_TILES 240
#define VIEW_MARGIN 16.0
#define GAP_R 0.945
#define GAP_G 0.949
#define GAP_B 0.957

typedef struct { cairo_surface_t *surf; GdkTexture *tex; guint64 used; } Tile;
typedef struct { double x, y, p; guint32 t; } Sample;
typedef struct { double x, y; } TouchPt;

enum { M_IDLE, M_DRAW, M_ERASE, M_LASSO, M_SEL_MOVE, M_SEL_SCALE, M_PAN, M_PINCH, M_TAP };
enum { SRC_PEN, SRC_MOUSE, SRC_TOUCH };

struct _SnCanvas {
    GtkWidget parent_instance;
    Note *note;
    UndoStack *undo;
    /* view */
    double zoom_rel, zoom, sx, sy, scale, dpu_r;
    gboolean zooming;
    guint settle_id;
    GHashTable *tiles, *atiles;
    guint64 tick;
    int last_w;
    /* input state */
    int mode, mode_src;
    gboolean barrel, pen_prox;
    gint64 last_pen_us, last_pen_up_us, last_nontouch_us;
    /* palm handling: where the view was when the current touch began */
    gint64 pan_start_us;
    double pan_sx0, pan_sy0, pan_rel0;
    gboolean pan_guard;            /* the touch began while the pen hovered: needs a deliberate swipe */
    guint touch_events;
    char touch_diag[96];
    /* prediction expiry */
    gint64 last_sample_us;
    guint pred_id;
    double press_x, press_y;
    gboolean moved;
    /* current stroke */
    GArray *cur;
    int cur_page;
    PenType cur_pen;
    guint32 cur_color;
    double cur_base;
    guint32 last_t;
    double pf;                       /* smoothed pressure */
    struct { double x, y, t; } hist[16];   /* recent samples for prediction (page units, s) */
    int nhist;
    gboolean pred_ok;
    SPoint pred_mid, pred;
    double top_inset;                /* widget px covered by the floating tool bar */
    /* eraser */
    UndoEntry *erase_entry;
    double erase_lx, erase_ly;
    gboolean erase_has_last, erase_changed;
    /* lasso */
    GArray *lasso;
    int lasso_page;
    /* selection */
    GPtrArray *sel;
    int sel_page;
    Rect sel_box;
    double ss, stx, sty, s0, tx0, ty0;
    double grab_x, grab_y, anchor_x, anchor_y, corner_x, corner_y;
    GdkTexture *sel_tex;
    Rect sel_tex_rect;
    GtkWidget *selbar, *selcolor_pop;
    /* text editing */
    GtkWidget *text_view;
    Item *text_old;
    int text_page;
    double text_x, text_y, text_w, text_size;
    guint32 text_color;
    GtkCssProvider *text_css;
    double text_css_zoom;
    /* touch */
    GHashTable *touches;
    gpointer draw_seq;
    double pinch_d0, pinch_rel0, pinch_docx, pinch_docy;
    double pan_x, pan_y;
    guint32 pan_t;
    double kin_vx, kin_vy;
    guint kin_id;
    gint64 kin_t;
    double tp_rel0;
    /* cursors */
    GdkCursor *cur_pen_cursor, *cur_eraser_cursor;
    double eraser_cursor_size;
    /* indicators */
    gint64 last_scroll_us;
    guint hide_id;
    /* stats */
    gint64 pending_input_us;
    double st_sample_sum, st_sample_max, st_snap_sum, st_snap_max, st_lat_sum;
    guint st_samples, st_frames, st_lat_n, st_tiles_rendered;
    gint64 fps_t0;
    guint fps_frames;
    double fps;
};

G_DEFINE_FINAL_TYPE(SnCanvas, sn_canvas, GTK_TYPE_WIDGET)

enum { SIG_MODIFIED, SIG_HISTORY, N_SIGS };
static guint sigs[N_SIGS];

static Item **clipboard;
static guint clipboard_n;
static Rect clipboard_box;

static void sel_end(SnCanvas *cv);
static void text_commit(SnCanvas *cv);
static void update_cursor(SnCanvas *cv);

/* ------------------------------------------------------------ helpers */
static inline Page *PG(SnCanvas *cv, int i) { return cv->note->pages->pdata[i]; }
static inline double w2dx(SnCanvas *cv, double x) { return cv->sx + x / cv->zoom; }
static inline double w2dy(SnCanvas *cv, double y) { return cv->sy + y / cv->zoom; }
static inline double d2wx(SnCanvas *cv, double x) { return (x - cv->sx) * cv->zoom; }
static inline double d2wy(SnCanvas *cv, double y) { return (y - cv->sy) * cv->zoom; }
static inline gpointer tkey(int tx, int ty) { return GSIZE_TO_POINTER(((guint64)(guint32)tx << 32) | (guint32)ty); }
static inline int tkx(gpointer k) { return (int)(gint32)(guint32)(GPOINTER_TO_SIZE(k) >> 32); }
static inline int tky(gpointer k) { return (int)(gint32)(guint32)(GPOINTER_TO_SIZE(k) & 0xFFFFFFFFu); }

static void emit_modified(SnCanvas *cv) { g_signal_emit(cv, sigs[SIG_MODIFIED], 0); }
static void emit_history(SnCanvas *cv) { g_signal_emit(cv, sigs[SIG_HISTORY], 0); }

static Rect page_to_doc(SnCanvas *cv, int page, Rect r)
{
    Page *p = PG(cv, page);
    Rect o = { r.x0 + p->x, r.y0 + p->y, r.x1 + p->x, r.y1 + p->y };
    return o;
}

static void tile_free(Tile *t)
{
    if (t->surf) cairo_surface_destroy(t->surf);
    if (t->tex) g_object_unref(t->tex);
    g_free(t);
}

/* ------------------------------------------------------------- view */
static double fit_zoom(SnCanvas *cv)
{
    int W = gtk_widget_get_width(GTK_WIDGET(cv));
    if (W <= 0 || !cv->note) return 1.0;
    return MAX(0.05, (W - 2 * VIEW_MARGIN) / cv->note->doc_w);
}

static void clamp_view(SnCanvas *cv)
{
    if (!cv->note) return;
    int W = gtk_widget_get_width(GTK_WIDGET(cv)), H = gtk_widget_get_height(GTK_WIDGET(cv));
    if (W <= 0 || H <= 0) return;
    cv->zoom = cv->zoom_rel * fit_zoom(cv);
    double vw = W / cv->zoom, vh = H / cv->zoom, m = VIEW_MARGIN / cv->zoom;
    double dw = cv->note->doc_w, dh = cv->note->doc_h + ADD_PAGE_H;
    if (dw + 2 * m <= vw) cv->sx = -(vw - dw) / 2;
    else cv->sx = CLAMP(cv->sx, -m, dw - vw + m);
    /* the top of the first page may scroll up to just below the floating tool bar */
    double ymin = 0;
    if (cv->top_inset > 0 && cv->note->pages->len)
        ymin = MIN(0, PG(cv, 0)->y - (cv->top_inset + 10) / cv->zoom);
    double ymax = MAX(ymin, dh - vh);
    cv->sy = CLAMP(cv->sy, ymin, ymax);
    if (!cv->zooming && cv->scale > 0) {
        double d = cv->zoom * cv->scale;
        cv->sx = round(cv->sx * d) / d;
        cv->sy = round(cv->sy * d) / d;
    }
}

static void mark_scrolled(SnCanvas *cv);

static void view_changed(SnCanvas *cv)
{
    clamp_view(cv);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
    if ((cv->text_view && gtk_widget_get_visible(cv->text_view)) || cv->sel) gtk_widget_queue_allocate(GTK_WIDGET(cv));
}

static void update_scale(SnCanvas *cv)
{
    /* GTK 4.14 (Ubuntu 24.04) renders windows at the integer scale factor even with fractional
     * desktop scaling (150%: rendered at 2x, then scaled by the compositor). Rendering the ink
     * tiles at exactly that buffer scale keeps them pixel-aligned (1 texel = 1 pixel, no blur). */
    double sc = gtk_widget_get_scale_factor(GTK_WIDGET(cv));
    if (sc <= 0) sc = 1;
    if (sc != cv->scale) { cv->scale = sc; clamp_view(cv); }
}

static void active_redraw_all(SnCanvas *cv);

static void set_dpu(SnCanvas *cv, double d)
{
    if (fabs(cv->dpu_r - d) < 1e-9) return;
    cv->dpu_r = d;
    g_hash_table_remove_all(cv->tiles);
    if (cv->mode == M_DRAW) active_redraw_all(cv);
}

static void ensure_dpu(SnCanvas *cv) { set_dpu(cv, cv->zoom * cv->scale); }

static gboolean settle_cb(gpointer d)
{
    SnCanvas *cv = d;
    cv->settle_id = 0;
    cv->zooming = FALSE;
    view_changed(cv);
    return G_SOURCE_REMOVE;
}

static void settle_now(SnCanvas *cv)
{
    if (cv->settle_id) { g_source_remove(cv->settle_id); cv->settle_id = 0; }
    if (cv->zooming) { cv->zooming = FALSE; clamp_view(cv); }
    if (cv->scale > 0) ensure_dpu(cv);
}

static void schedule_settle(SnCanvas *cv, guint ms)
{
    if (cv->settle_id) g_source_remove(cv->settle_id);
    cv->settle_id = g_timeout_add(ms, settle_cb, cv);
}

static void zoom_at(SnCanvas *cv, double wx, double wy, double factor)
{
    if (!cv->note) return;
    double dx = w2dx(cv, wx), dy = w2dy(cv, wy);
    cv->zoom_rel = CLAMP(cv->zoom_rel * factor, 0.25, 6.0);
    cv->zoom = cv->zoom_rel * fit_zoom(cv);
    cv->sx = dx - wx / cv->zoom;
    cv->sy = dy - wy / cv->zoom;
    cv->zooming = TRUE;
    mark_scrolled(cv);
    view_changed(cv);
    schedule_settle(cv, 180);
}

static gboolean hide_cb(gpointer d)
{
    SnCanvas *cv = d;
    cv->hide_id = 0;
    gtk_widget_queue_draw(GTK_WIDGET(cv));
    return G_SOURCE_REMOVE;
}

static void mark_scrolled(SnCanvas *cv)
{
    cv->last_scroll_us = g_get_monotonic_time();
    if (cv->hide_id) g_source_remove(cv->hide_id);
    cv->hide_id = g_timeout_add(1300, hide_cb, cv);
}

/* ------------------------------------------------------------- tiles */
static void tile_render(SnCanvas *cv, Tile *t, int tx, int ty)
{
    cairo_t *cr = cairo_create(t->surf);
    cairo_set_source_rgb(cr, GAP_R, GAP_G, GAP_B);
    cairo_paint(cr);
    double d = cv->dpu_r;
    Rect dr = { tx * (double)TILE / d, ty * (double)TILE / d, (tx + 1) * (double)TILE / d, (ty + 1) * (double)TILE / d };
    cairo_translate(cr, -tx * (double)TILE, -ty * (double)TILE);
    cairo_scale(cr, d, d);
    for (guint i = 0; i < cv->note->pages->len; i++) {
        Page *p = PG(cv, (int)i);
        Rect sh = { p->x - 8, p->y - 8, p->x + p->w + 8, p->y + p->h + 10 };
        if (!rect_intersects(&sh, &dr)) continue;
        for (int k = 3; k >= 1; k--) {
            cairo_rectangle(cr, p->x - k * 0.7, p->y - k * 0.5, p->w + k * 1.4, p->h + k * 1.4);
            cairo_set_source_rgba(cr, 0, 0, 0, 0.045);
            cairo_fill(cr);
        }
        Rect pr = { p->x, p->y, p->x + p->w, p->y + p->h };
        if (!rect_intersects(&pr, &dr)) continue;
        cairo_save(cr);
        cairo_translate(cr, p->x, p->y);
        cairo_rectangle(cr, 0, 0, p->w, p->h);
        cairo_clip(cr);
        Rect lc = { dr.x0 - p->x, dr.y0 - p->y, dr.x1 - p->x, dr.y1 - p->y };
        sn_render_page_bg(cr, cv->note, p, d, &lc, FALSE);
        for (guint j = 0; j < p->items->len; j++) {
            Item *it = p->items->pdata[j];
            if (it->hidden || !rect_intersects(&it->bbox, &lc)) continue;
            sn_render_item(cr, it, d, &lc);
        }
        cairo_restore(cr);
    }
    cairo_destroy(cr);
    cv->st_tiles_rendered++;
}

static Tile *tile_get(SnCanvas *cv, int tx, int ty)
{
    Tile *t = g_hash_table_lookup(cv->tiles, tkey(tx, ty));
    if (!t) {
        t = g_new0(Tile, 1);
        t->surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, TILE, TILE);
        tile_render(cv, t, tx, ty);
        g_hash_table_insert(cv->tiles, tkey(tx, ty), t);
    }
    t->used = cv->tick;
    return t;
}

static GdkTexture *tile_tex(Tile *t)
{
    if (!t->tex) {
        cairo_surface_flush(t->surf);
        int stride = cairo_image_surface_get_stride(t->surf);
        GBytes *b = g_bytes_new(cairo_image_surface_get_data(t->surf), (gsize)stride * TILE);
        t->tex = gdk_memory_texture_new(TILE, TILE, GDK_MEMORY_DEFAULT, b, (gsize)stride);
        g_bytes_unref(b);
    }
    return t->tex;
}

static void tile_range(SnCanvas *cv, Rect r, int *tx0, int *ty0, int *tx1, int *ty1)
{
    double d = cv->dpu_r;
    *tx0 = (int)floor(r.x0 * d / TILE);
    *ty0 = (int)floor(r.y0 * d / TILE);
    *tx1 = (int)floor(r.x1 * d / TILE);
    *ty1 = (int)floor(r.y1 * d / TILE);
}

static void tiles_invalidate_doc(SnCanvas *cv, Rect r)
{
    if (rect_is_empty(&r) || cv->dpu_r <= 0) return;
    double m = 3.0 / cv->dpu_r;
    r.x0 -= m; r.y0 -= m; r.x1 += m; r.y1 += m;
    int tx0, ty0, tx1, ty1;
    tile_range(cv, r, &tx0, &ty0, &tx1, &ty1);
    if ((gint64)(tx1 - tx0 + 1) * (ty1 - ty0 + 1) > (gint64)g_hash_table_size(cv->tiles) * 2) {
        GHashTableIter it; gpointer k;
        g_hash_table_iter_init(&it, cv->tiles);
        while (g_hash_table_iter_next(&it, &k, NULL)) {
            int x = tkx(k), y = tky(k);
            if (x >= tx0 && x <= tx1 && y >= ty0 && y <= ty1) g_hash_table_iter_remove(&it);
        }
    } else {
        for (int y = ty0; y <= ty1; y++)
            for (int x = tx0; x <= tx1; x++) g_hash_table_remove(cv->tiles, tkey(x, y));
    }
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

void sn_canvas_invalidate(SnCanvas *cv)
{
    g_hash_table_remove_all(cv->tiles);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

/* draw a newly added (top-most) item onto already cached tiles */
static void tiles_draw_item(SnCanvas *cv, int page, Item *it)
{
    if (cv->dpu_r <= 0) return;
    Page *p = PG(cv, page);
    Rect r = page_to_doc(cv, page, it->bbox);
    int tx0, ty0, tx1, ty1;
    tile_range(cv, r, &tx0, &ty0, &tx1, &ty1);
    double d = cv->dpu_r;
    for (int ty = ty0; ty <= ty1; ty++)
        for (int tx = tx0; tx <= tx1; tx++) {
            Tile *t = g_hash_table_lookup(cv->tiles, tkey(tx, ty));
            if (!t) continue;
            cairo_t *cr = cairo_create(t->surf);
            cairo_translate(cr, -tx * (double)TILE, -ty * (double)TILE);
            cairo_scale(cr, d, d);
            cairo_translate(cr, p->x, p->y);
            cairo_rectangle(cr, 0, 0, p->w, p->h);
            cairo_clip(cr);
            Rect lc = { tx * (double)TILE / d - p->x, ty * (double)TILE / d - p->y,
                        (tx + 1) * (double)TILE / d - p->x, (ty + 1) * (double)TILE / d - p->y };
            sn_render_item(cr, it, d, &lc);
            cairo_destroy(cr);
            g_clear_object(&t->tex);
        }
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

static void tiles_evict(SnCanvas *cv)
{
    if (g_hash_table_size(cv->tiles) <= MAX_TILES) return;
    /* drop tiles that were not visible in the last couple of frames */
    guint64 cutoff = cv->tick > 2 ? cv->tick - 2 : 0;
    GHashTableIter it; gpointer k, v;
    g_hash_table_iter_init(&it, cv->tiles);
    while (g_hash_table_iter_next(&it, &k, &v) && g_hash_table_size(cv->tiles) > MAX_TILES)
        if (((Tile *)v)->used < cutoff) g_hash_table_iter_remove(&it);
}

/* ---------------------------------------------------- active (live) layer */
static void active_draw(SnCanvas *cv, guint i)
{
    SPoint *p = (SPoint *)cv->cur->data;
    guint n = cv->cur->len;
    if (i >= n || cv->dpu_r <= 0) return;
    Page *pg = PG(cv, cv->cur_page);
    double d = cv->dpu_r;
    guint lo = i >= 2 ? i - 2 : 0, hi = i + 1 < n ? i + 1 : i;
    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18, mw = 0;
    for (guint j = lo; j <= hi; j++) {
        x0 = MIN(x0, p[j].x); x1 = MAX(x1, p[j].x);
        y0 = MIN(y0, p[j].y); y1 = MAX(y1, p[j].y);
        mw = MAX(mw, p[j].w);
    }
    mw = mw * 0.5 + 2.0 / d;
    Rect r = { pg->x + x0 - mw, pg->y + y0 - mw, pg->x + x1 + mw, pg->y + y1 + mw };
    int tx0, ty0, tx1, ty1;
    tile_range(cv, r, &tx0, &ty0, &tx1, &ty1);
    for (int ty = ty0; ty <= ty1; ty++)
        for (int tx = tx0; tx <= tx1; tx++) {
            Tile *t = g_hash_table_lookup(cv->atiles, tkey(tx, ty));
            if (!t) {
                t = g_new0(Tile, 1);
                t->surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, TILE, TILE);
                g_hash_table_insert(cv->atiles, tkey(tx, ty), t);
            }
            cairo_t *cr = cairo_create(t->surf);
            cairo_translate(cr, -tx * (double)TILE, -ty * (double)TILE);
            cairo_scale(cr, d, d);
            cairo_translate(cr, pg->x, pg->y);
            cairo_rectangle(cr, 0, 0, pg->w, pg->h);
            cairo_clip(cr);
            sn_path_segment(cr, p, n, i, FALSE, d);
            sn_set_color(cr, cv->cur_color, TRUE);
            cairo_fill(cr);
            cairo_destroy(cr);
            g_clear_object(&t->tex);
        }
}

static void active_redraw_all(SnCanvas *cv)
{
    g_hash_table_remove_all(cv->atiles);
    guint n = cv->cur->len;
    if (!n) return;
    active_draw(cv, 0);
    for (guint i = 1; i + 1 < n; i++) active_draw(cv, i);
}

/* -------------------------------------------------------------- strokes */
/* Width model (closer to OneNote / Samsung Notes than a "physical" pen):
 *  - pressure is low-pass filtered (digitiser pressure is noisy and ramps up on contact,
 *    which otherwise gives blobs and thin "tadpole" starts);
 *  - a gamma curve gives light hands a usable range;
 *  - speed does not change the width (it made fast writing look starved);
 *  - the range is scaled by the user's pressure-sensitivity setting (0 = constant width). */
static double pen_width(SnCanvas *cv, double p, double angle)
{
    double b = cv->cur_base, sens = CLAMP(sn_settings()->pressure, 0.0, 1.0);
    guint n = cv->cur->len;
    p = CLAMP(p, 0.0, 1.0);
    if (n == 0) cv->pf = p;
    else if (n < 4) cv->pf = MAX(cv->pf + (p - cv->pf) * 0.5, p);   /* no thin start */
    else cv->pf += (p - cv->pf) * 0.35;
    if (cv->cur_pen == PEN_CALLI) {
        double f = pow(CLAMP(cv->pf, 0.0, 1.0), 0.65);
        double nib = n ? 0.15 + 0.85 * fabs(sin(angle - M_PI / 4)) : 0.9;
        double target = 2.0 * b * nib * (1.0 - 0.3 * sens + 0.6 * sens * f);
        return n ? g_array_index(cv->cur, SPoint, n - 1).w * 0.5 + target * 0.5 : target;
    }
    return b * sn_pen_pressure_factor(cv->cur_pen, cv->pf, sens);
}

/* Predict where the pen tip is now: least-squares fit x(t), y(t) = a + b t + c t^2 over the
 * last ~40 ms, extrapolated by `horizon`. Acceleration is damped so turns don't overshoot. */
/* Where is the pen tip now? A deliberately cautious guess: a straight-line fit over the last ~30 ms,
 * only while the pen moves steadily in one direction, never longer than the distance it really
 * covered over the same time. Turning, slowing down, zig-zagging or pausing => no prediction. */
static gboolean predict_tip(SnCanvas *cv, double horizon, double *px, double *py, double *mx, double *my)
{
    int n = cv->nhist;
    if (n < 4) return FALSE;
    double tn = cv->hist[n - 1].t;
    int i0 = n - 1;
    while (i0 > 0 && tn - cv->hist[i0 - 1].t <= 0.030) i0--;
    int m = n - i0;
    double span = tn - cv->hist[i0].t;
    if (m < 3 || span < 0.008) return FALSE;
    double S0 = 0, S1 = 0, S2 = 0, X0 = 0, X1 = 0, Y0 = 0, Y1 = 0;
    for (int i = i0; i < n; i++) {
        double t = cv->hist[i].t - tn, x = cv->hist[i].x, y = cv->hist[i].y;
        S0 += 1; S1 += t; S2 += t * t; X0 += x; X1 += t * x; Y0 += y; Y1 += t * y;
    }
    double dl = S0 * S2 - S1 * S1;
    if (fabs(dl) < 1e-12) return FALSE;
    double vx = (S0 * X1 - S1 * X0) / dl, vy = (S0 * Y1 - S1 * Y0) / dl;
    double v = hypot(vx, vy);
    if (v * cv->zoom < 80) return FALSE;                       /* slow or still */
    /* the newest segment must point the same way as the fit (no turn in progress) */
    double sx = cv->hist[n - 1].x - cv->hist[n - 2].x, sy = cv->hist[n - 1].y - cv->hist[n - 2].y;
    double sl = hypot(sx, sy);
    if (sl <= 0 || (sx * vx + sy * vy) / (sl * v) < 0.87) return FALSE;   /* > ~30 degrees */
    /* the older half and the newer half of the window must agree too, and not be slowing down */
    int mid = i0 + m / 2;
    double ax = cv->hist[mid].x - cv->hist[i0].x, ay = cv->hist[mid].y - cv->hist[i0].y;
    double bx = cv->hist[n - 1].x - cv->hist[mid].x, by = cv->hist[n - 1].y - cv->hist[mid].y;
    double at = cv->hist[mid].t - cv->hist[i0].t, bt = cv->hist[n - 1].t - cv->hist[mid].t;
    double la = hypot(ax, ay), lb = hypot(bx, by);
    if (at <= 0 || bt <= 0 || la <= 0 || lb <= 0) return FALSE;
    if ((ax * bx + ay * by) / (la * lb) < 0.87) return FALSE;
    if (lb / bt < 0.75 * (la / at)) return FALSE;              /* decelerating: about to stop or turn */
    /* never reach further than the pen actually travelled during the last `horizon` seconds */
    double trav = 0;
    for (int i = n - 1; i > 0 && tn - cv->hist[i - 1].t <= horizon + 1e-6; i--)
        trav += hypot(cv->hist[i].x - cv->hist[i - 1].x, cv->hist[i].y - cv->hist[i - 1].y);
    double len = MIN(v * horizon, 24.0 / cv->zoom);
    if (trav > 0) len = MIN(len, trav);
    double ux = vx / v, uy = vy / v;
    *px = cv->hist[n - 1].x + ux * len; *py = cv->hist[n - 1].y + uy * len;
    *mx = cv->hist[n - 1].x + ux * len * 0.5; *my = cv->hist[n - 1].y + uy * len * 0.5;
    return TRUE;
}

/* a prediction must not linger when the samples stop coming (pen paused or slowed down) */
static gboolean pred_expire(gpointer data)
{
    SnCanvas *cv = data;
    if (!cv->pred_ok) { cv->pred_id = 0; return G_SOURCE_REMOVE; }
    if (g_get_monotonic_time() - cv->last_sample_us < 30000) return G_SOURCE_CONTINUE;
    cv->pred_ok = FALSE;
    cv->pred_id = 0;
    gtk_widget_queue_draw(GTK_WIDGET(cv));
    return G_SOURCE_REMOVE;
}

static void stroke_add(SnCanvas *cv, double wx, double wy, double p, guint32 t)
{
    Page *pg = PG(cv, cv->cur_page);
    double lx = w2dx(cv, wx) - pg->x, ly = w2dy(cv, wy) - pg->y;
    guint n = cv->cur->len;
    double angle = 0;
    double ts = t / 1000.0;   /* GDK times are whole ms */
    cv->last_sample_us = g_get_monotonic_time();
    if (n) {
        SPoint *last = &g_array_index(cv->cur, SPoint, n - 1);
        double dx = lx - last->x, dy = ly - last->y, dist = hypot(dx, dy);
        if (dist * cv->dpu_r < 0.6) {
            /* the pen is (almost) still: drop any prediction at once */
            if (cv->pred_ok) { cv->pred_ok = FALSE; gtk_widget_queue_draw(GTK_WIDGET(cv)); }
            return;
        }
        angle = atan2(dy, dx);
    }
    if (cv->nhist && ts <= cv->hist[cv->nhist - 1].t) {
        /* same millisecond as the previous sample: its true spacing is unknown, so keep only the newest
         * position instead of inventing a tiny time step (that made huge, jumpy velocities) */
        cv->hist[cv->nhist - 1].x = lx; cv->hist[cv->nhist - 1].y = ly;
    } else {
        if (cv->nhist == G_N_ELEMENTS(cv->hist)) {
            memmove(cv->hist, cv->hist + 1, sizeof(cv->hist[0]) * (G_N_ELEMENTS(cv->hist) - 1));
            cv->nhist--;
        }
        cv->hist[cv->nhist].x = lx; cv->hist[cv->nhist].y = ly; cv->hist[cv->nhist].t = ts;
        cv->nhist++;
    }
    SPoint sp = { (float)lx, (float)ly, (float)pen_width(cv, p, angle) };
    g_array_append_val(cv->cur, sp);
    cv->last_t = t;
    n = cv->cur->len;
    if (n == 1) active_draw(cv, 0);
    else if (n >= 3) active_draw(cv, n - 2);
    /* prediction of where the pen tip is now (hides the compositor's frames of latency) */
    cv->pred_ok = FALSE;
    double px, py, mx, my;
    if (sn_settings()->prediction && n >= 4 && predict_tip(cv, 0.018, &px, &py, &mx, &my)) {
        cv->pred_mid = (SPoint){ (float)mx, (float)my, sp.w };
        cv->pred = (SPoint){ (float)px, (float)py, sp.w };
        cv->pred_ok = TRUE;
        if (!cv->pred_id) cv->pred_id = g_timeout_add(16, pred_expire, cv);
    }
}

static void stroke_begin(SnCanvas *cv, double wx, double wy, double p, guint32 t)
{
    SnSettings *s = sn_settings();
    cv->cur_pen = s->pen;
    guint32 base = s->pens[s->pen].color;
    double a = sn_pen_opacity(s->pen) * ((base >> 24) & 255) / 255.0;
    cv->cur_color = (base & 0xFFFFFFu) | ((guint32)lround(a * 255) << 24);
    cv->cur_base = sn_pen_base_width(s->pen, s->pens[s->pen].size);
    cv->cur_page = note_page_at(cv->note, w2dy(cv, wy));
    g_array_set_size(cv->cur, 0);
    g_hash_table_remove_all(cv->atiles);
    cv->nhist = 0;
    cv->pred_ok = FALSE;
    cv->last_t = t;
    cv->mode = M_DRAW;
    gtk_widget_set_cursor_from_name(GTK_WIDGET(cv), "none");
    stroke_add(cv, wx, wy, p, t);
}

static void stroke_cancel(SnCanvas *cv)
{
    g_array_set_size(cv->cur, 0);
    g_hash_table_remove_all(cv->atiles);
    cv->pred_ok = FALSE;
    cv->mode = M_IDLE;
    update_cursor(cv);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

static void stroke_end(SnCanvas *cv)
{
    guint n = cv->cur->len;
    cv->mode = M_IDLE;
    cv->pred_ok = FALSE;
    update_cursor(cv);
    if (!n) return;
    Item *it = item_new(ITEM_STROKE);
    it->pen = cv->cur_pen;
    it->color = cv->cur_color;
    SPoint *shape = NULL; guint ns = 0;
    if (sn_settings()->shape_mode && n >= 4 &&
        shape_recognize((SPoint *)cv->cur->data, n, &shape, &ns) != SHAPE_NONE) {
        it->pts = shape; it->npts = ns;
        it->flags |= STROKE_STRAIGHT;
    } else {
        it->pts = g_memdup2(cv->cur->data, sizeof(SPoint) * n);
        it->npts = n;
    }
    it->z = note_next_z(cv->note);
    item_update_bbox(it);
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    undo_do_add(e, cv->note, cv->cur_page, it);
    undo_push(cv->undo, e);
    tiles_draw_item(cv, cv->cur_page, it);
    item_unref(it);
    g_array_set_size(cv->cur, 0);
    g_hash_table_remove_all(cv->atiles);
    emit_modified(cv);
    emit_history(cv);
}

/* --------------------------------------------------------------- eraser */
static void erase_at(SnCanvas *cv, double dx, double dy, double r)
{
    int pi = note_page_at(cv->note, dy);
    Page *pg = PG(cv, pi);
    double lx = dx - pg->x, ly = dy - pg->y;
    Rect dirty = rect_empty();
    gboolean whole = sn_settings()->eraser_stroke_mode == 1;
    for (guint i = pg->items->len; i-- > 0;) {
        if (i >= pg->items->len) continue;
        Item *it = pg->items->pdata[i];
        if (it->type != ITEM_STROKE || it->hidden) continue;
        if (whole) {
            if (stroke_hit(it, lx, ly, r)) {
                rect_union(&dirty, &it->bbox);
                undo_do_remove(cv->erase_entry, cv->note, pi, it);
            }
        } else {
            GPtrArray *fr = stroke_erase_area(it, lx, ly, r);
            if (!fr) continue;
            rect_union(&dirty, &it->bbox);
            item_ref(it);
            undo_do_remove(cv->erase_entry, cv->note, pi, it);
            for (guint k = 0; k < fr->len; k++) undo_do_add(cv->erase_entry, cv->note, pi, fr->pdata[k]);
            item_unref(it);
            g_ptr_array_unref(fr);
        }
    }
    if (!rect_is_empty(&dirty)) {
        cv->erase_changed = TRUE;
        tiles_invalidate_doc(cv, page_to_doc(cv, pi, dirty));
    }
}

static void erase_to(SnCanvas *cv, double wx, double wy)
{
    double dx = w2dx(cv, wx), dy = w2dy(cv, wy);
    double r = sn_settings()->eraser_size / cv->zoom;
    if (cv->erase_has_last) {
        double dist = hypot(dx - cv->erase_lx, dy - cv->erase_ly);
        int steps = (int)ceil(dist / (r * 0.5));
        if (steps > 200) steps = 200;
        for (int j = 1; j <= steps; j++) {
            double t = (double)j / steps;
            erase_at(cv, cv->erase_lx + (dx - cv->erase_lx) * t, cv->erase_ly + (dy - cv->erase_ly) * t, r);
        }
    } else erase_at(cv, dx, dy, r);
    cv->erase_lx = dx; cv->erase_ly = dy;
    cv->erase_has_last = TRUE;
}

static void erase_begin(SnCanvas *cv, double wx, double wy)
{
    cv->erase_entry = undo_entry_new(UNDO_ITEMS);
    cv->erase_has_last = FALSE;
    cv->erase_changed = FALSE;
    cv->mode = M_ERASE;
    erase_to(cv, wx, wy);
}

static void erase_end(SnCanvas *cv)
{
    cv->mode = M_IDLE;
    if (!cv->erase_entry) return;
    undo_push(cv->undo, cv->erase_entry);
    cv->erase_entry = NULL;
    if (cv->erase_changed) { emit_modified(cv); emit_history(cv); }
}

/* ------------------------------------------------------------ selection */
static void sel_render_tex(SnCanvas *cv)
{
    g_clear_object(&cv->sel_tex);
    if (!cv->sel || !cv->sel->len) return;
    double d = cv->dpu_r > 0 ? cv->dpu_r : 1;
    Rect r = cv->sel_box;
    double m = 2;
    r.x0 -= m; r.y0 -= m; r.x1 += m; r.y1 += m;
    double W = (r.x1 - r.x0) * d, H = (r.y1 - r.y0) * d;
    if (W * H > 4096.0 * 4096.0) { double f = sqrt(4096.0 * 4096.0 / (W * H)); d *= f; W *= f; H *= f; }
    int iw = MAX(1, (int)ceil(W)), ih = MAX(1, (int)ceil(H));
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, iw, ih);
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, d, d);
    cairo_translate(cr, -r.x0, -r.y0);
    for (guint i = 0; i < cv->sel->len; i++) sn_render_item(cr, cv->sel->pdata[i], d, NULL);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    GBytes *b = g_bytes_new(cairo_image_surface_get_data(s), (gsize)cairo_image_surface_get_stride(s) * ih);
    cv->sel_tex = gdk_memory_texture_new(iw, ih, GDK_MEMORY_DEFAULT, b, (gsize)cairo_image_surface_get_stride(s));
    g_bytes_unref(b);
    cairo_surface_destroy(s);
    r.x1 = r.x0 + iw / d;
    r.y1 = r.y0 + ih / d;
    cv->sel_tex_rect = r;
}

static void sel_compute_box(SnCanvas *cv)
{
    cv->sel_box = rect_empty();
    for (guint i = 0; i < cv->sel->len; i++) rect_union(&cv->sel_box, &((Item *)cv->sel->pdata[i])->bbox);
}

static void sel_begin(SnCanvas *cv, int page, GPtrArray *items)
{
    sel_end(cv);
    if (!items->len) return;
    cv->sel = g_ptr_array_new_with_free_func((GDestroyNotify)item_unref);
    for (guint i = 0; i < items->len; i++) {
        Item *it = items->pdata[i];
        it->hidden = TRUE;
        g_ptr_array_add(cv->sel, item_ref(it));
    }
    cv->sel_page = page;
    cv->ss = 1; cv->stx = cv->sty = 0;
    sel_compute_box(cv);
    tiles_invalidate_doc(cv, page_to_doc(cv, page, cv->sel_box));
    sel_render_tex(cv);
    gtk_widget_set_visible(cv->selbar, TRUE);
    gtk_widget_queue_allocate(GTK_WIDGET(cv));
}

static void sel_drop(SnCanvas *cv)
{
    for (guint i = 0; i < cv->sel->len; i++) ((Item *)cv->sel->pdata[i])->hidden = FALSE;
    g_ptr_array_unref(cv->sel);
    cv->sel = NULL;
    g_clear_object(&cv->sel_tex);
    gtk_widget_set_visible(cv->selbar, FALSE);
    if (cv->selcolor_pop) gtk_popover_popdown(GTK_POPOVER(cv->selcolor_pop));
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

static void sel_end(SnCanvas *cv)
{
    if (!cv->sel) return;
    Rect box = cv->sel_box;
    int page = cv->sel_page;
    sel_drop(cv);
    if ((guint)page < cv->note->pages->len) tiles_invalidate_doc(cv, page_to_doc(cv, page, box));
}

/* replace selection items with transformed/modified copies, recorded for undo */
typedef Item *(*ItemMap)(SnCanvas *cv, Item *it, gpointer data);

static void sel_replace(SnCanvas *cv, ItemMap map, gpointer data)
{
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    GPtrArray *nsel = g_ptr_array_new_with_free_func((GDestroyNotify)item_unref);
    for (guint i = 0; i < cv->sel->len; i++) {
        Item *it = cv->sel->pdata[i];
        Item *c = map(cv, it, data);
        c->hidden = TRUE;
        undo_do_remove(e, cv->note, cv->sel_page, it);
        it->hidden = FALSE;
        undo_do_add(e, cv->note, cv->sel_page, c);
        g_ptr_array_add(nsel, c);
    }
    undo_push(cv->undo, e);
    g_ptr_array_unref(cv->sel);
    cv->sel = nsel;
    cv->ss = 1; cv->stx = cv->sty = 0;
    sel_compute_box(cv);
    sel_render_tex(cv);
    gtk_widget_queue_allocate(GTK_WIDGET(cv));
    gtk_widget_queue_draw(GTK_WIDGET(cv));
    emit_modified(cv);
    emit_history(cv);
}

static Item *map_transform(SnCanvas *cv, Item *it, gpointer d)
{
    Item *c = item_transformed(it, cv->ss, cv->stx, cv->sty);
    if (c->type == ITEM_TEXT) sn_text_measure(c);
    (void)d;
    return c;
}

static Item *map_color(SnCanvas *cv, Item *it, gpointer d)
{
    guint32 col = GPOINTER_TO_UINT(d);
    Item *c = item_copy(it);
    if (c->type != ITEM_IMAGE) c->color = (it->color & 0xFF000000u) | (col & 0xFFFFFFu);
    (void)cv;
    return c;
}

static void sel_apply_transform(SnCanvas *cv)
{
    if (!cv->sel) return;
    if (fabs(cv->ss - 1) < 1e-9 && fabs(cv->stx) < 1e-9 && fabs(cv->sty) < 1e-9) return;
    sel_replace(cv, map_transform, NULL);
}

/* box corners in widget coords: 0=TL 1=TR 2=BR 3=BL */
static void sel_corners(SnCanvas *cv, double *cx, double *cy)
{
    Page *p = PG(cv, cv->sel_page);
    Rect b = cv->sel_box;
    double xs[4] = { b.x0, b.x1, b.x1, b.x0 }, ys[4] = { b.y0, b.y0, b.y1, b.y1 };
    for (int i = 0; i < 4; i++) {
        cx[i] = d2wx(cv, p->x + xs[i] * cv->ss + cv->stx);
        cy[i] = d2wy(cv, p->y + ys[i] * cv->ss + cv->sty);
    }
}

static int sel_hit(SnCanvas *cv, double x, double y)
{
    if (!cv->sel) return -1;
    double cx[4], cy[4];
    sel_corners(cv, cx, cy);
    for (int i = 0; i < 4; i++)
        if (hypot(x - cx[i], y - cy[i]) < 22) return i + 1;
    if (x >= cx[0] - 8 && x <= cx[2] + 8 && y >= cy[0] - 8 && y <= cy[2] + 8) return 0;
    return -1;
}

static void sel_press(SnCanvas *cv, int hit, double x, double y)
{
    cv->grab_x = x; cv->grab_y = y;
    cv->s0 = cv->ss; cv->tx0 = cv->stx; cv->ty0 = cv->sty;
    if (hit == 0) { cv->mode = M_SEL_MOVE; return; }
    Rect b = cv->sel_box;
    double xs[4] = { b.x0, b.x1, b.x1, b.x0 }, ys[4] = { b.y0, b.y0, b.y1, b.y1 };
    int c = hit - 1, o = (c + 2) % 4;
    cv->corner_x = xs[c] * cv->ss + cv->stx; cv->corner_y = ys[c] * cv->ss + cv->sty;
    cv->anchor_x = xs[o] * cv->ss + cv->stx; cv->anchor_y = ys[o] * cv->ss + cv->sty;
    cv->mode = M_SEL_SCALE;
}

static void sel_motion(SnCanvas *cv, double x, double y)
{
    if (cv->mode == M_SEL_MOVE) {
        cv->stx = cv->tx0 + (x - cv->grab_x) / cv->zoom;
        cv->sty = cv->ty0 + (y - cv->grab_y) / cv->zoom;
    } else {
        Page *p = PG(cv, cv->sel_page);
        double px = w2dx(cv, x) - p->x, py = w2dy(cv, y) - p->y;
        double vx = cv->corner_x - cv->anchor_x, vy = cv->corner_y - cv->anchor_y;
        double l2 = vx * vx + vy * vy;
        if (l2 < 1e-9) return;
        double k = ((px - cv->anchor_x) * vx + (py - cv->anchor_y) * vy) / l2;
        double minsize = 6.0 / sqrt(l2);
        if (k < minsize) k = minsize;
        cv->ss = cv->s0 * k;
        cv->stx = cv->anchor_x + k * (cv->tx0 - cv->anchor_x);
        cv->sty = cv->anchor_y + k * (cv->ty0 - cv->anchor_y);
    }
    gtk_widget_queue_allocate(GTK_WIDGET(cv));
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

/* ---------------------------------------------------------------- lasso */
static void lasso_add(SnCanvas *cv, double wx, double wy)
{
    double p[2] = { w2dx(cv, wx), w2dy(cv, wy) };
    guint n = cv->lasso->len / 2;
    if (n) {
        double *l = &g_array_index(cv->lasso, double, (n - 1) * 2);
        if (hypot(p[0] - l[0], p[1] - l[1]) * cv->zoom < 2) return;
    }
    g_array_append_vals(cv->lasso, p, 2);
}

static void lasso_end(SnCanvas *cv)
{
    cv->mode = M_IDLE;
    int n = (int)cv->lasso->len / 2;
    if (n >= 3) {
        Page *pg = PG(cv, cv->lasso_page);
        double *xy = g_new(double, n * 2);
        for (int i = 0; i < n; i++) {
            xy[2 * i] = g_array_index(cv->lasso, double, 2 * i) - pg->x;
            xy[2 * i + 1] = g_array_index(cv->lasso, double, 2 * i + 1) - pg->y;
        }
        GPtrArray *found = g_ptr_array_new();
        for (guint i = 0; i < pg->items->len; i++) {
            Item *it = pg->items->pdata[i];
            if (!it->hidden && item_in_lasso(it, xy, n)) g_ptr_array_add(found, it);
        }
        g_free(xy);
        if (found->len) sel_begin(cv, cv->lasso_page, found);
        g_ptr_array_unref(found);
    }
    g_array_set_size(cv->lasso, 0);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

/* ----------------------------------------------------------------- text */
static void text_update_css(SnCanvas *cv)
{
    char col[8];
    g_snprintf(col, sizeof col, "#%06X", cv->text_color & 0xFFFFFFu);
    char *css = g_strdup_printf(
        "textview.sn-text-edit, textview.sn-text-edit > text { background: transparent; color: %s;"
        " font-family: Sans; font-size: %.3fpx; caret-color: #1e5eff; }"
        " textview.sn-text-edit { outline: 1px dashed rgba(30,94,255,0.8); outline-offset: 3px; }",
        col, cv->text_size * cv->zoom);
    sn_css_load(cv->text_css, css);
    g_free(css);
    cv->text_css_zoom = cv->zoom;
}

static void text_begin(SnCanvas *cv, int page, double lx, double ly, Item *existing)
{
    sel_end(cv);
    SnSettings *s = sn_settings();
    Page *pg = PG(cv, page);
    cv->text_page = page;
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(cv->text_view));
    if (existing) {
        cv->text_old = item_ref(existing);
        existing->hidden = TRUE;
        tiles_invalidate_doc(cv, page_to_doc(cv, page, existing->bbox));
        cv->text_x = existing->x; cv->text_y = existing->y; cv->text_w = existing->w;
        cv->text_size = existing->font_size;
        cv->text_color = existing->color;
        gtk_text_buffer_set_text(buf, existing->text ? existing->text : "", -1);
    } else {
        cv->text_old = NULL;
        cv->text_size = s->text_size;
        cv->text_color = s->text_color;
        cv->text_w = MIN(360.0, pg->w - 32);
        cv->text_x = CLAMP(lx, 8, pg->w - cv->text_w - 8);
        cv->text_y = CLAMP(ly - cv->text_size * 0.7, 4, pg->h - cv->text_size * 1.5);
        gtk_text_buffer_set_text(buf, "", -1);
    }
    text_update_css(cv);
    gtk_widget_set_visible(cv->text_view, TRUE);
    gtk_widget_grab_focus(cv->text_view);
    gtk_widget_queue_allocate(GTK_WIDGET(cv));
}

static void text_commit(SnCanvas *cv)
{
    if (!cv->text_view || !gtk_widget_get_visible(cv->text_view)) return;
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(cv->text_view));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buf, &a, &b);
    char *txt = gtk_text_buffer_get_text(buf, &a, &b, FALSE);
    gtk_widget_set_visible(cv->text_view, FALSE);
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    Rect dirty = rect_empty();
    guint64 z = 0;
    if (cv->text_old) {
        cv->text_old->hidden = FALSE;
        rect_union(&dirty, &cv->text_old->bbox);
        z = cv->text_old->z;
        if (g_strcmp0(cv->text_old->text, txt) == 0 && cv->text_old->color == cv->text_color &&
            cv->text_old->font_size == cv->text_size) {
            /* unchanged */
            item_unref(cv->text_old);
            cv->text_old = NULL;
            tiles_invalidate_doc(cv, page_to_doc(cv, cv->text_page, dirty));
            undo_entry_free(e);
            g_free(txt);
            return;
        }
        undo_do_remove(e, cv->note, cv->text_page, cv->text_old);
        item_unref(cv->text_old);
        cv->text_old = NULL;
    }
    char *chk = g_strstrip(g_strdup(txt));
    if (*chk) {
        Item *it = item_new(ITEM_TEXT);
        it->x = cv->text_x; it->y = cv->text_y; it->w = cv->text_w;
        it->font_size = cv->text_size;
        it->color = cv->text_color;
        it->text = g_strdup(txt);
        it->z = z ? z : note_next_z(cv->note);
        sn_text_measure(it);
        undo_do_add(e, cv->note, cv->text_page, it);
        rect_union(&dirty, &it->bbox);
        item_unref(it);
    }
    g_free(chk);
    g_free(txt);
    gboolean changed = !undo_entry_empty(e);
    undo_push(cv->undo, e);
    tiles_invalidate_doc(cv, page_to_doc(cv, cv->text_page, dirty));
    if (changed) { emit_modified(cv); emit_history(cv); }
}

void sn_canvas_commit_text(SnCanvas *cv) { text_commit(cv); }

static Item *text_item_at(SnCanvas *cv, int page, double lx, double ly)
{
    Page *pg = PG(cv, page);
    for (guint i = pg->items->len; i-- > 0;) {
        Item *it = pg->items->pdata[i];
        if (it->type == ITEM_TEXT && !it->hidden && lx >= it->bbox.x0 - 4 && lx <= it->bbox.x1 + 4 &&
            ly >= it->bbox.y0 - 4 && ly <= it->bbox.y1 + 4)
            return it;
    }
    return NULL;
}

static gboolean text_key(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType st, SnCanvas *cv)
{
    if (keyval == GDK_KEY_Escape) { text_commit(cv); return TRUE; }
    (void)k; (void)code; (void)st;
    return FALSE;
}

/* ------------------------------------------------------------ pages */
void sn_canvas_set_top_inset(SnCanvas *cv, double px)
{
    cv->top_inset = MAX(0, px);
    clamp_view(cv);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

int sn_canvas_current_page(SnCanvas *cv)
{
    if (!cv->note) return 0;
    int H = gtk_widget_get_height(GTK_WIDGET(cv));
    return note_page_at(cv->note, cv->sy + (cv->top_inset + (H - cv->top_inset) / 3.0) / cv->zoom);
}

static gboolean add_page_hit(SnCanvas *cv, double wx, double wy)
{
    double dy = w2dy(cv, wy), dx = w2dx(cv, wx);
    return dy > cv->note->doc_h - PAGE_GAP * 0.5 && dy < cv->note->doc_h + ADD_PAGE_H - 8 && dx >= 0 &&
           dx <= cv->note->doc_w;
}

void sn_canvas_scroll_to_page(SnCanvas *cv, int page)
{
    if (!cv->note || page < 0 || (guint)page >= cv->note->pages->len) return;
    cv->sy = cv->top_inset > 0 ? PG(cv, page)->y - (cv->top_inset + 10) / cv->zoom : PG(cv, page)->y - PAGE_GAP / 2;
    mark_scrolled(cv);
    view_changed(cv);
}

void sn_canvas_add_page(SnCanvas *cv, int index)
{
    if (!cv->note) return;
    text_commit(cv);
    sel_end(cv);
    int cur = sn_canvas_current_page(cv);
    if (index < 0) index = cur + 1;
    if (index > (int)cv->note->pages->len) index = (int)cv->note->pages->len;
    Page *ref = PG(cv, MIN(cur, (int)cv->note->pages->len - 1));
    gboolean pdf = ref->pdf_page >= 0;
    Page *p = page_new(pdf ? A4_W : ref->w, pdf ? A4_H : ref->h, pdf ? sn_settings()->default_tpl : ref->tpl,
                       pdf ? 0xFFFFFFFF : ref->bg);
    undo_page_add(cv->undo, cv->note, index, p);
    g_hash_table_remove_all(cv->tiles);
    clamp_view(cv);
    sn_canvas_scroll_to_page(cv, index);
    emit_modified(cv);
    emit_history(cv);
}

gboolean sn_canvas_delete_page(SnCanvas *cv)
{
    if (!cv->note || cv->note->pages->len <= 1) return FALSE;
    text_commit(cv);
    sel_end(cv);
    int cur = sn_canvas_current_page(cv);
    undo_page_delete(cv->undo, cv->note, cur);
    g_hash_table_remove_all(cv->tiles);
    view_changed(cv);
    emit_modified(cv);
    emit_history(cv);
    return TRUE;
}

void sn_canvas_clear_page(SnCanvas *cv)
{
    if (!cv->note) return;
    text_commit(cv);
    sel_end(cv);
    int cur = sn_canvas_current_page(cv);
    Page *p = PG(cv, cur);
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    while (p->items->len) undo_do_remove(e, cv->note, cur, p->items->pdata[p->items->len - 1]);
    undo_push(cv->undo, e);
    Rect r = { p->x, p->y, p->x + p->w, p->y + p->h };
    tiles_invalidate_doc(cv, r);
    emit_modified(cv);
    emit_history(cv);
}

void sn_canvas_set_page_style(SnCanvas *cv, int tpl, gint64 bg, gboolean all)
{
    if (!cv->note) return;
    int cur = sn_canvas_current_page(cv);
    for (guint i = 0; i < cv->note->pages->len; i++) {
        if (!all && (int)i != cur) continue;
        Page *p = PG(cv, (int)i);
        if (tpl >= 0) p->tpl = (Template)tpl;
        if (bg >= 0) p->bg = (guint32)bg;
    }
    sn_canvas_invalidate(cv);
    emit_modified(cv);
}

/* ------------------------------------------------------------ pointer core */
static int effective_tool(SnCanvas *cv, gboolean eraser_tip)
{
    SnSettings *s = sn_settings();
    if (eraser_tip) return TOOL_ERASER;
    if (cv->barrel) {
        if (s->barrel == BARREL_ERASER) return TOOL_ERASER;
        if (s->barrel == BARREL_LASSO) return TOOL_LASSO;
    }
    return s->tool;
}

static void pointer_down(SnCanvas *cv, double x, double y, double p, guint32 t, int tool, int src)
{
    if (!cv->note) return;
    if (cv->kin_id) { gtk_widget_remove_tick_callback(GTK_WIDGET(cv), cv->kin_id); cv->kin_id = 0; }
    settle_now(cv);
    cv->press_x = x; cv->press_y = y;
    cv->moved = FALSE;
    cv->mode_src = src;
    if (gtk_widget_get_visible(cv->text_view)) {
        text_commit(cv);
        cv->mode = M_TAP;
        return;
    }
    if (add_page_hit(cv, x, y)) {
        sn_canvas_add_page(cv, (int)cv->note->pages->len);
        cv->mode = M_TAP;
        return;
    }
    if (cv->sel) {
        int h = sel_hit(cv, x, y);
        if (h >= 0) { sel_press(cv, h, x, y); return; }
        sel_end(cv);
        if (tool != TOOL_LASSO) { cv->mode = M_TAP; return; }
    }
    double dx = w2dx(cv, x), dy = w2dy(cv, y);
    switch (tool) {
    case TOOL_PEN: stroke_begin(cv, x, y, p, t); break;
    case TOOL_ERASER: erase_begin(cv, x, y); break;
    case TOOL_LASSO:
        g_array_set_size(cv->lasso, 0);
        cv->lasso_page = note_page_at(cv->note, dy);
        cv->mode = M_LASSO;
        lasso_add(cv, x, y);
        break;
    case TOOL_TEXT: {
        int pi = note_page_at(cv->note, dy);
        Page *pg = PG(cv, pi);
        Item *ex = text_item_at(cv, pi, dx - pg->x, dy - pg->y);
        text_begin(cv, pi, dx - pg->x, dy - pg->y, ex);
        cv->mode = M_TAP;
        break;
    }
    default: cv->mode = M_TAP;
    }
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

static void pointer_move(SnCanvas *cv, const Sample *s, int n)
{
    if (!n || cv->mode == M_IDLE) return;
    gint64 t0 = g_get_monotonic_time();
    for (int i = 0; i < n; i++) {
        if (!cv->moved && hypot(s[i].x - cv->press_x, s[i].y - cv->press_y) > 4) cv->moved = TRUE;
        switch (cv->mode) {
        case M_DRAW: stroke_add(cv, s[i].x, s[i].y, s[i].p, s[i].t); break;
        case M_ERASE: erase_to(cv, s[i].x, s[i].y); break;
        case M_LASSO: lasso_add(cv, s[i].x, s[i].y); break;
        default: break;
        }
    }
    if (cv->mode == M_SEL_MOVE || cv->mode == M_SEL_SCALE) sel_motion(cv, s[n - 1].x, s[n - 1].y);
    gint64 t1 = g_get_monotonic_time();
    double us = (double)(t1 - t0) / n;
    cv->st_sample_sum += (double)(t1 - t0);
    cv->st_samples += (guint)n;
    if (us > cv->st_sample_max) cv->st_sample_max = us;
    if (!cv->pending_input_us) cv->pending_input_us = t0;
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

static void pointer_up(SnCanvas *cv)
{
    switch (cv->mode) {
    case M_DRAW: stroke_end(cv); break;
    case M_ERASE: erase_end(cv); break;
    case M_LASSO: lasso_end(cv); break;
    case M_SEL_MOVE:
    case M_SEL_SCALE:
        cv->mode = M_IDLE;
        if (cv->moved) sel_apply_transform(cv);
        break;
    default: break;
    }
    cv->mode = M_IDLE;
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

/* The pen touched the screen. A touch that is still down and began while the pen hovered was a
 * resting palm: end it and put the page back where it was. */
static void pen_contact(SnCanvas *cv)
{
    if ((cv->mode == M_PINCH || cv->mode == M_PAN) && cv->mode_src == SRC_TOUCH) {
        if (cv->pan_guard && g_get_monotonic_time() - cv->pan_start_us < 3000000) {
            cv->zoom_rel = cv->pan_rel0;
            cv->sx = cv->pan_sx0; cv->sy = cv->pan_sy0;
            cv->zooming = FALSE;
            g_snprintf(cv->touch_diag, sizeof cv->touch_diag, "笔落下，撤销了手掌造成的移动");
            view_changed(cv);
        }
        g_hash_table_remove_all(cv->touches);
        cv->draw_seq = NULL;
        cv->mode = M_IDLE;
    } else if (cv->mode == M_PAN || cv->mode == M_PINCH) {
        g_hash_table_remove_all(cv->touches);
        cv->mode = M_IDLE;
    }
    if (cv->kin_id) { gtk_widget_remove_tick_callback(GTK_WIDGET(cv), cv->kin_id); cv->kin_id = 0; }
}

/* ----------------------------------------------------------------- touch */
static gboolean kin_tick(GtkWidget *w, GdkFrameClock *fc, gpointer d)
{
    SnCanvas *cv = SN_CANVAS(w);
    gint64 now = gdk_frame_clock_get_frame_time(fc);
    double dt = (now - cv->kin_t) / 1e6;
    cv->kin_t = now;
    if (dt <= 0 || dt > 0.1) dt = 0.016;
    double decay = exp(-dt / 0.33);
    cv->kin_vx *= decay; cv->kin_vy *= decay;
    double osx = cv->sx, osy = cv->sy;
    cv->sx -= cv->kin_vx * dt / cv->zoom;
    cv->sy -= cv->kin_vy * dt / cv->zoom;
    mark_scrolled(cv);
    view_changed(cv);
    if (hypot(cv->kin_vx, cv->kin_vy) < 25 || (osx == cv->sx && osy == cv->sy)) {
        cv->kin_id = 0;
        return G_SOURCE_REMOVE;
    }
    (void)d;
    return G_SOURCE_CONTINUE;
}

static void touch_tap(SnCanvas *cv, double x, double y)
{
    if (gtk_widget_get_visible(cv->text_view)) { text_commit(cv); return; }
    if (add_page_hit(cv, x, y)) { sn_canvas_add_page(cv, (int)cv->note->pages->len); return; }
    if (cv->sel && sel_hit(cv, x, y) < 0) sel_end(cv);
}

static void pinch_start(SnCanvas *cv)
{
    GHashTableIter it; gpointer v;
    TouchPt *a = NULL, *b = NULL;
    g_hash_table_iter_init(&it, cv->touches);
    while (g_hash_table_iter_next(&it, NULL, &v)) { if (!a) a = v; else if (!b) b = v; }
    if (!a || !b) return;
    double cx = (a->x + b->x) / 2, cy = (a->y + b->y) / 2;
    cv->pinch_d0 = MAX(hypot(a->x - b->x, a->y - b->y), 1);
    cv->pinch_rel0 = cv->zoom_rel;
    cv->pinch_docx = w2dx(cv, cx);
    cv->pinch_docy = w2dy(cv, cy);
    cv->mode = M_PINCH;
    cv->mode_src = SRC_TOUCH;
    cv->zooming = TRUE;
}

static void pinch_update(SnCanvas *cv)
{
    GHashTableIter it; gpointer v;
    TouchPt *a = NULL, *b = NULL;
    g_hash_table_iter_init(&it, cv->touches);
    while (g_hash_table_iter_next(&it, NULL, &v)) { if (!a) a = v; else if (!b) b = v; }
    if (!a || !b) return;
    double cx = (a->x + b->x) / 2, cy = (a->y + b->y) / 2;
    double d = MAX(hypot(a->x - b->x, a->y - b->y), 1);
    cv->zoom_rel = CLAMP(cv->pinch_rel0 * d / cv->pinch_d0, 0.25, 6.0);
    cv->zoom = cv->zoom_rel * fit_zoom(cv);
    cv->sx = cv->pinch_docx - cx / cv->zoom;
    cv->sy = cv->pinch_docy - cy / cv->zoom;
    mark_scrolled(cv);
    view_changed(cv);
}

static void touch_event(SnCanvas *cv, SnInPhase ph, gpointer seq, double x, double y, guint32 t, gboolean cancel)
{
    gint64 now = g_get_monotonic_time();
    SnSettings *s = sn_settings();
    if (ph == SN_IN_DOWN) {
        cv->touch_events++;
        /* Palm handling. Fingers are only refused while the pen (or mouse) is actually pressed, and
         * briefly after the pen lifts. A pen that merely hovers does not block fingers (the proximity
         * state is unreliable: X11 never reports it, Wayland may report it to another widget), but a
         * touch that starts while it hovers must be a deliberate swipe, and is undone if the pen lands. */
        if (cv->mode != M_IDLE && cv->mode_src != SRC_TOUCH) {
            if (now - cv->last_nontouch_us > 1000000) {
                pointer_up(cv);   /* the release never arrived: do not stay stuck */
                g_snprintf(cv->touch_diag, sizeof cv->touch_diag, "复位了未结束的笔画");
            } else {
                g_snprintf(cv->touch_diag, sizeof cv->touch_diag, "忽略（笔正在书写）");
                return;
            }
        }
        if (cv->last_pen_up_us && now - cv->last_pen_up_us < 150000) {
            g_snprintf(cv->touch_diag, sizeof cv->touch_diag, "忽略（刚抬笔，视为手掌）");
            return;
        }
        if (cv->kin_id) { gtk_widget_remove_tick_callback(GTK_WIDGET(cv), cv->kin_id); cv->kin_id = 0; }
        TouchPt *tp = g_new0(TouchPt, 1);
        tp->x = x; tp->y = y;
        g_hash_table_insert(cv->touches, seq, tp);
        guint cnt = g_hash_table_size(cv->touches);
        if (cnt == 1) {
            int tool = s->tool;
            gboolean finger_draws = !s->pen_only && (tool == TOOL_PEN || tool == TOOL_ERASER || tool == TOOL_LASSO);
            cv->draw_seq = seq;
            if (finger_draws || (cv->sel && sel_hit(cv, x, y) >= 0) || (!s->pen_only && tool == TOOL_TEXT)) {
                pointer_down(cv, x, y, 0.5, t, tool, SRC_TOUCH);
            } else {
                cv->mode = M_PAN; cv->mode_src = SRC_TOUCH;
                cv->pan_x = cv->press_x = x; cv->pan_y = cv->press_y = y;
                cv->pan_t = t;
                cv->moved = FALSE;
                cv->kin_vx = cv->kin_vy = 0;
                cv->pan_guard = cv->last_pen_us && now - cv->last_pen_us < 400000;
                g_snprintf(cv->touch_diag, sizeof cv->touch_diag, cv->pan_guard ? "滑动（笔在附近，需明显滑动）" : "滑动");
            }
            cv->pan_start_us = now;
            cv->pan_sx0 = cv->sx; cv->pan_sy0 = cv->sy; cv->pan_rel0 = cv->zoom_rel;
        } else if (cnt == 2) {
            if (cv->mode_src == SRC_TOUCH) {
                if (cv->mode == M_DRAW) stroke_cancel(cv);
                else if (cv->mode == M_ERASE) erase_end(cv);
                else if (cv->mode == M_LASSO) { g_array_set_size(cv->lasso, 0); cv->mode = M_IDLE; }
                else if (cv->mode == M_SEL_MOVE || cv->mode == M_SEL_SCALE) pointer_up(cv);
            }
            pinch_start(cv);
        }
        return;
    }
    TouchPt *tp = g_hash_table_lookup(cv->touches, seq);
    if (!tp) return;
    if (ph == SN_IN_MOVE) {
        double ox = tp->x, oy = tp->y;
        tp->x = x; tp->y = y;
        if (cv->mode == M_PINCH) { pinch_update(cv); return; }
        if (seq != cv->draw_seq) return;
        if (cv->mode == M_PAN) {
            double dx = x - ox, dy = y - oy;
            if (!cv->moved) {
                /* small jitters do not move the page; near a hovering pen it takes a real swipe */
                if (hypot(x - cv->press_x, y - cv->press_y) <= (cv->pan_guard ? 40 : 6)) return;
                cv->moved = TRUE;
                dx = x - cv->press_x; dy = y - cv->press_y;
            }
            guint32 dt = t > cv->pan_t ? t - cv->pan_t : 0;
            if (dt > 0) {
                double ivx = dx * 1000.0 / dt, ivy = dy * 1000.0 / dt;
                cv->kin_vx = cv->kin_vx * 0.3 + ivx * 0.7;
                cv->kin_vy = cv->kin_vy * 0.3 + ivy * 0.7;
                cv->pan_t = t;
            }
            cv->sx -= dx / cv->zoom;
            cv->sy -= dy / cv->zoom;
            mark_scrolled(cv);
            view_changed(cv);
        } else if (cv->mode != M_IDLE && cv->mode_src == SRC_TOUCH) {
            Sample smp = { x, y, 0.5, t };
            pointer_move(cv, &smp, 1);
        }
        return;
    }
    /* up / cancel */
    g_hash_table_remove(cv->touches, seq);
    guint cnt = g_hash_table_size(cv->touches);
    if (cv->mode == M_PINCH) {
        if (cnt < 2) {
            schedule_settle(cv, 120);
            cv->mode = M_IDLE;
            if (cnt == 1) {
                GHashTableIter it; gpointer k, v;
                g_hash_table_iter_init(&it, cv->touches);
                if (g_hash_table_iter_next(&it, &k, &v)) {
                    cv->draw_seq = k;
                    cv->mode = M_PAN; cv->mode_src = SRC_TOUCH;
                    cv->moved = TRUE;
                    cv->kin_vx = cv->kin_vy = 0;
                    cv->pan_t = t;
                }
            }
        }
        return;
    }
    if (seq != cv->draw_seq) return;
    cv->draw_seq = NULL;
    if (cv->mode == M_PAN) {
        cv->mode = M_IDLE;
        if (!cv->moved) touch_tap(cv, x, y);
        else if (t - cv->pan_t < 80 && hypot(cv->kin_vx, cv->kin_vy) > 150) {
            cv->kin_t = g_get_monotonic_time();
            GdkFrameClock *fc = gtk_widget_get_frame_clock(GTK_WIDGET(cv));
            if (fc) cv->kin_t = gdk_frame_clock_get_frame_time(fc);
            cv->kin_id = gtk_widget_add_tick_callback(GTK_WIDGET(cv), kin_tick, NULL, NULL);
        }
    } else if (cv->mode_src == SRC_TOUCH) {
        if (cancel && cv->mode == M_DRAW) stroke_cancel(cv);
        else pointer_up(cv);
    }
}

/* ---------------------------------------------------------- raw events */
static void ev_offset(SnCanvas *cv, double *ox, double *oy)
{
    GtkWidget *w = GTK_WIDGET(cv);
    GtkNative *nat = gtk_widget_get_native(w);
    double nx = 0, ny = 0;
    gtk_native_get_surface_transform(nat, &nx, &ny);
    graphene_point_t p = GRAPHENE_POINT_INIT(0, 0), out;
    if (!gtk_widget_compute_point(GTK_WIDGET(nat), w, &p, &out)) out.x = out.y = 0;
    *ox = out.x - nx;
    *oy = out.y - ny;
}

static int collect_samples(SnCanvas *cv, GdkEvent *ev, gboolean pen, Sample **out)
{
    double ox, oy;
    ev_offset(cv, &ox, &oy);
    guint nh = 0;
    GdkTimeCoord *h = gdk_event_get_history(ev, &nh);
    Sample *s = g_new(Sample, nh + 1);
    int n = 0;
    for (guint i = 0; i < nh; i++) {
        if (!(h[i].flags & GDK_AXIS_FLAG_X) || !(h[i].flags & GDK_AXIS_FLAG_Y)) continue;
        s[n].x = h[i].axes[GDK_AXIS_X] + ox;
        s[n].y = h[i].axes[GDK_AXIS_Y] + oy;
        s[n].p = (pen && (h[i].flags & GDK_AXIS_FLAG_PRESSURE)) ? h[i].axes[GDK_AXIS_PRESSURE] : 0.5;
        s[n].t = h[i].time;
        n++;
    }
    g_free(h);
    double x, y, p = 0.5;
    if (gdk_event_get_position(ev, &x, &y)) {
        if (pen && !gdk_event_get_axis(ev, GDK_AXIS_PRESSURE, &p)) p = 0.5;
        s[n].x = x + ox; s[n].y = y + oy; s[n].p = p;
        s[n].t = gdk_event_get_time(ev);
        n++;
    }
    *out = s;
    return n;
}

static void event_pos(SnCanvas *cv, GdkEvent *ev, double *x, double *y)
{
    double ox, oy;
    ev_offset(cv, &ox, &oy);
    if (!gdk_event_get_position(ev, x, y)) { *x = *y = 0; }
    *x += ox; *y += oy;
}

static gboolean on_event(GtkEventControllerLegacy *c, GdkEvent *ev, gpointer data)
{
    SnCanvas *cv = data;
    (void)c;
    if (!cv->note) return FALSE;
    GdkEventType type = gdk_event_get_event_type(ev);
    GdkDevice *dev = gdk_event_get_device(ev);
    GdkInputSource src = dev ? gdk_device_get_source(dev) : GDK_SOURCE_MOUSE;
    GdkDeviceTool *tool = gdk_event_get_device_tool(ev);
    GdkDeviceToolType ttype = tool ? gdk_device_tool_get_tool_type(tool) : GDK_DEVICE_TOOL_TYPE_UNKNOWN;
    gboolean is_pen = src == GDK_SOURCE_PEN ||
                      (tool && ttype != GDK_DEVICE_TOOL_TYPE_MOUSE && ttype != GDK_DEVICE_TOOL_TYPE_LENS &&
                       ttype != GDK_DEVICE_TOOL_TYPE_UNKNOWN);
    gboolean is_eraser = ttype == GDK_DEVICE_TOOL_TYPE_ERASER;
    gint64 now = g_get_monotonic_time();

    switch ((int)type) {
    case GDK_TOUCH_BEGIN:
    case GDK_TOUCH_UPDATE:
    case GDK_TOUCH_END:
    case GDK_TOUCH_CANCEL: {
        double x, y;
        event_pos(cv, ev, &x, &y);
        SnInPhase ph = type == GDK_TOUCH_BEGIN ? SN_IN_DOWN : type == GDK_TOUCH_UPDATE ? SN_IN_MOVE : SN_IN_UP;
        touch_event(cv, ph, gdk_event_get_event_sequence(ev), x, y, gdk_event_get_time(ev), type == GDK_TOUCH_CANCEL);
        return TRUE;
    }
    case GDK_BUTTON_PRESS: {
        if (src == GDK_SOURCE_TOUCHSCREEN) return TRUE;
        guint btn = gdk_button_event_get_button(ev);
        double x, y, p = 0.5;
        event_pos(cv, ev, &x, &y);
        cv->last_nontouch_us = now;
        if (is_pen) {
            cv->pen_prox = TRUE;
            cv->last_pen_us = now;
            if (btn == GDK_BUTTON_PRIMARY) {
                GdkModifierType st = gdk_event_get_modifier_state(ev);
                if (st & (GDK_BUTTON2_MASK | GDK_BUTTON3_MASK)) cv->barrel = TRUE;
                if (!gdk_event_get_axis(ev, GDK_AXIS_PRESSURE, &p)) p = 0.5;
                pen_contact(cv);
                if (cv->mode == M_IDLE) pointer_down(cv, x, y, p, gdk_event_get_time(ev), effective_tool(cv, is_eraser), SRC_PEN);
            } else {
                cv->barrel = TRUE;
                update_cursor(cv);
            }
            return TRUE;
        }
        if (btn == GDK_BUTTON_PRIMARY) {
            if (cv->mode == M_IDLE) pointer_down(cv, x, y, 0.5, gdk_event_get_time(ev), sn_settings()->tool, SRC_MOUSE);
        } else if (btn == GDK_BUTTON_MIDDLE && cv->mode == M_IDLE) {
            cv->mode = M_PAN; cv->mode_src = SRC_MOUSE;
            cv->pan_x = x; cv->pan_y = y;
        }
        return TRUE;
    }
    case GDK_BUTTON_RELEASE: {
        if (src == GDK_SOURCE_TOUCHSCREEN) return TRUE;
        guint btn = gdk_button_event_get_button(ev);
        cv->last_nontouch_us = now;
        if (is_pen) {
            cv->last_pen_us = now;
            if (btn == GDK_BUTTON_PRIMARY) {
                cv->last_pen_up_us = now;
                if (cv->mode != M_IDLE && cv->mode_src == SRC_PEN) {
                    pointer_up(cv);
                }
            } else {
                cv->barrel = FALSE;
                update_cursor(cv);
            }
            return TRUE;
        }
        if (btn == GDK_BUTTON_PRIMARY && cv->mode != M_IDLE && cv->mode_src == SRC_MOUSE) pointer_up(cv);
        else if (btn == GDK_BUTTON_MIDDLE && cv->mode == M_PAN && cv->mode_src == SRC_MOUSE) cv->mode = M_IDLE;
        return TRUE;
    }
    case GDK_MOTION_NOTIFY: {
        if (src == GDK_SOURCE_TOUCHSCREEN) return TRUE;
        cv->last_nontouch_us = now;
        if (is_pen) {
            cv->last_pen_us = now;
            cv->pen_prox = TRUE;
        }
        int want = is_pen ? SRC_PEN : SRC_MOUSE;
        if (cv->mode != M_IDLE && cv->mode_src == want) {
            if (cv->mode == M_PAN) {
                double x, y;
                event_pos(cv, ev, &x, &y);
                cv->sx -= (x - cv->pan_x) / cv->zoom;
                cv->sy -= (y - cv->pan_y) / cv->zoom;
                cv->pan_x = x; cv->pan_y = y;
                mark_scrolled(cv);
                view_changed(cv);
            } else {
                Sample *s;
                int n = collect_samples(cv, ev, is_pen, &s);
                pointer_move(cv, s, n);
                g_free(s);
            }
        }
        return TRUE;
    }
    case GDK_PROXIMITY_IN:
        cv->pen_prox = TRUE;
        cv->last_pen_us = now;
        return TRUE;
    case GDK_PROXIMITY_OUT:
        cv->pen_prox = FALSE;
        cv->barrel = FALSE;
        cv->last_pen_us = now;
        return TRUE;
    case GDK_SCROLL: {
        double x, y, dx = 0, dy = 0;
        event_pos(cv, ev, &x, &y);
        GdkScrollDirection dir = gdk_scroll_event_get_direction(ev);
        if (dir == GDK_SCROLL_SMOOTH) {
            gdk_scroll_event_get_deltas(ev, &dx, &dy);
#if GTK_CHECK_VERSION(4, 8, 0)
            if (gdk_scroll_event_get_unit(ev) == GDK_SCROLL_UNIT_WHEEL) { dx *= 60; dy *= 60; }
#else
            /* GTK < 4.8 reports every smooth scroll (wheel and touchpad) in wheel-sized steps */
            dx *= 60; dy *= 60;
#endif
        } else if (dir == GDK_SCROLL_UP) dy = -60;
        else if (dir == GDK_SCROLL_DOWN) dy = 60;
        else if (dir == GDK_SCROLL_LEFT) dx = -60;
        else if (dir == GDK_SCROLL_RIGHT) dx = 60;
        sn_canvas_test_scroll(cv, dx, dy, (gdk_event_get_modifier_state(ev) & GDK_CONTROL_MASK) != 0, x, y);
        return TRUE;
    }
    case GDK_TOUCHPAD_PINCH: {
        double x, y;
        event_pos(cv, ev, &x, &y);
        GdkTouchpadGesturePhase ph = gdk_touchpad_event_get_gesture_phase(ev);
        if (ph == GDK_TOUCHPAD_GESTURE_PHASE_BEGIN) cv->tp_rel0 = cv->zoom_rel;
        else if (ph == GDK_TOUCHPAD_GESTURE_PHASE_UPDATE) {
            double target = cv->tp_rel0 * gdk_touchpad_event_get_pinch_scale(ev);
            zoom_at(cv, x, y, target / cv->zoom_rel);
        }
        return TRUE;
    }
    case GDK_GRAB_BROKEN:
        if (cv->mode == M_DRAW) stroke_end(cv);
        else if (cv->mode != M_IDLE && cv->mode != M_PINCH) pointer_up(cv);
        return FALSE;
    default:
        return FALSE;
    }
}

/* ------------------------------------------------------------ cursors */
static GdkCursor *make_ring_cursor(double radius, gboolean dot)
{
    int sz = (int)ceil(radius * 2 + 4);
    if (sz < 8) sz = 8;
    if (sz > 256) sz = 256;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sz, sz);
    cairo_t *cr = cairo_create(s);
    double c = sz / 2.0;
    if (dot) {
        /* pen hover: a small see-through ring (no solid dot hiding the spot where ink will land) */
        double r = MIN(radius, c - 1.5);
        cairo_arc(cr, c, c, r, 0, 2 * M_PI);
        cairo_set_line_width(cr, 2.2);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.55);
        cairo_stroke_preserve(cr);
        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgba(cr, 0.1, 0.1, 0.12, 0.45);
        cairo_stroke(cr);
    } else {
        double r = MIN(radius, c - 1.5);
        cairo_arc(cr, c, c, r, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
        cairo_fill_preserve(cr);
        cairo_set_line_width(cr, 2.5);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
        cairo_stroke_preserve(cr);
        cairo_set_line_width(cr, 1.2);
        cairo_set_source_rgba(cr, 0.15, 0.15, 0.15, 0.95);
        cairo_stroke(cr);
    }
    cairo_destroy(cr);
    cairo_surface_flush(s);
    GBytes *b = g_bytes_new(cairo_image_surface_get_data(s), (gsize)cairo_image_surface_get_stride(s) * sz);
    GdkTexture *t = gdk_memory_texture_new(sz, sz, GDK_MEMORY_DEFAULT, b, (gsize)cairo_image_surface_get_stride(s));
    g_bytes_unref(b);
    cairo_surface_destroy(s);
    GdkCursor *cur = gdk_cursor_new_from_texture(t, sz / 2, sz / 2, NULL);
    g_object_unref(t);
    return cur;
}

static void update_cursor(SnCanvas *cv)
{
    SnSettings *s = sn_settings();
    int tool = effective_tool(cv, FALSE);
    if (tool == TOOL_ERASER) {
        double r = s->eraser_size;
        if (!cv->cur_eraser_cursor || fabs(cv->eraser_cursor_size - r) > 0.01) {
            g_clear_object(&cv->cur_eraser_cursor);
            cv->cur_eraser_cursor = make_ring_cursor(r, FALSE);
            cv->eraser_cursor_size = r;
        }
        gtk_widget_set_cursor(GTK_WIDGET(cv), cv->cur_eraser_cursor);
    } else if (tool == TOOL_PEN) {
        if (!cv->cur_pen_cursor) cv->cur_pen_cursor = make_ring_cursor(5, TRUE);
        gtk_widget_set_cursor(GTK_WIDGET(cv), cv->cur_pen_cursor);
    } else if (tool == TOOL_TEXT) gtk_widget_set_cursor_from_name(GTK_WIDGET(cv), "text");
    else gtk_widget_set_cursor_from_name(GTK_WIDGET(cv), "crosshair");
}

void sn_canvas_tool_changed(SnCanvas *cv)
{
    if (sn_settings()->tool != TOOL_TEXT) text_commit(cv);
    update_cursor(cv);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

/* ------------------------------------------------------------ snapshot */
static void append_cairo_bounds(GtkSnapshot *s, double x0, double y0, double x1, double y1, int W, int H,
                                graphene_rect_t *out)
{
    x0 = MAX(floor(x0), 0); y0 = MAX(floor(y0), 0);
    x1 = MIN(ceil(x1), W); y1 = MIN(ceil(y1), H);
    *out = GRAPHENE_RECT_INIT((float)x0, (float)y0, (float)MAX(x1 - x0, 0), (float)MAX(y1 - y0, 0));
    (void)s;
}

static void draw_live_tip(SnCanvas *cv, GtkSnapshot *s, int W, int H)
{
    guint n = cv->cur->len;
    if (!n) return;
    Page *pg = PG(cv, cv->cur_page);
    SPoint *p = (SPoint *)cv->cur->data;
    /* bounds: last two points + prediction */
    double x0 = p[n - 1].x, y0 = p[n - 1].y, x1 = x0, y1 = y0, mw = p[n - 1].w;
    if (n >= 2) {
        x0 = MIN(x0, p[n - 2].x); x1 = MAX(x1, p[n - 2].x);
        y0 = MIN(y0, p[n - 2].y); y1 = MAX(y1, p[n - 2].y);
        mw = MAX(mw, p[n - 2].w);
    }
    if (n >= 3) {
        x0 = MIN(x0, p[n - 3].x); x1 = MAX(x1, p[n - 3].x);
        y0 = MIN(y0, p[n - 3].y); y1 = MAX(y1, p[n - 3].y);
    }
    if (cv->pred_ok) {
        x0 = MIN(x0, MIN(cv->pred.x, cv->pred_mid.x)); x1 = MAX(x1, MAX(cv->pred.x, cv->pred_mid.x));
        y0 = MIN(y0, MIN(cv->pred.y, cv->pred_mid.y)); y1 = MAX(y1, MAX(cv->pred.y, cv->pred_mid.y));
    }
    mw = mw * 0.5 + 2;
    graphene_rect_t b;
    append_cairo_bounds(s, d2wx(cv, pg->x + x0 - mw), d2wy(cv, pg->y + y0 - mw), d2wx(cv, pg->x + x1 + mw),
                        d2wy(cv, pg->y + y1 + mw), W, H, &b);
    if (b.size.width <= 0 || b.size.height <= 0) return;
    cairo_t *cr = gtk_snapshot_append_cairo(s, &b);
    cairo_scale(cr, cv->zoom, cv->zoom);
    cairo_translate(cr, -cv->sx + pg->x, -cv->sy + pg->y);
    cairo_rectangle(cr, 0, 0, pg->w, pg->h);
    cairo_clip(cr);
    double d = cv->zoom * cv->scale;
    if (n >= 2) sn_path_segment(cr, p, n, n - 1, FALSE, d);
    if (cv->pred_ok) {
        SPoint seg[3] = { p[n - 1], cv->pred_mid, cv->pred };
        sn_path_segment(cr, seg, 3, 1, TRUE, d);
        sn_path_segment(cr, seg, 3, 2, TRUE, d);
    }
    sn_set_color(cr, cv->cur_color, TRUE);
    cairo_fill(cr);
    cairo_destroy(cr);
}

static void draw_overlay_text(SnCanvas *cv, GtkSnapshot *s, const char *txt, double cx, double y, gboolean pill)
{
    PangoLayout *l = gtk_widget_create_pango_layout(GTK_WIDGET(cv), txt);
    int lw, lh;
    pango_layout_get_pixel_size(l, &lw, &lh);
    double x = cx - lw / 2.0;
    if (pill) {
        GskRoundedRect rr;
        gsk_rounded_rect_init_from_rect(&rr, &GRAPHENE_RECT_INIT((float)(x - 12), (float)(y - 5), (float)(lw + 24), (float)(lh + 10)),
                                        (float)((lh + 10) / 2.0));
        gtk_snapshot_push_rounded_clip(s, &rr);
        gtk_snapshot_append_color(s, &(GdkRGBA){ 0.1f, 0.1f, 0.12f, 0.72f }, &rr.bounds);
        gtk_snapshot_pop(s);
    }
    gtk_snapshot_save(s);
    gtk_snapshot_translate(s, &GRAPHENE_POINT_INIT((float)x, (float)y));
    GdkRGBA fg = pill ? (GdkRGBA){ 1, 1, 1, 1 } : (GdkRGBA){ 0.35f, 0.38f, 0.45f, 1 };
    gtk_snapshot_append_layout(s, l, &fg);
    gtk_snapshot_restore(s);
    g_object_unref(l);
}

static void sn_canvas_snapshot(GtkWidget *w, GtkSnapshot *s)
{
    SnCanvas *cv = SN_CANVAS(w);
    gint64 t0 = g_get_monotonic_time();
    int W = gtk_widget_get_width(w), H = gtk_widget_get_height(w);
    gtk_snapshot_append_color(s, &(GdkRGBA){ GAP_R, GAP_G, GAP_B, 1 }, &GRAPHENE_RECT_INIT(0, 0, W, H));
    if (!cv->note || W <= 0 || H <= 0) goto children;
    update_scale(cv);
    cv->tick++;
    double target = cv->zoom * cv->scale;
    if (!cv->zooming || cv->dpu_r <= 0 || target / cv->dpu_r < 0.5 || target / cv->dpu_r > 2.0) ensure_dpu(cv);
    double d = cv->dpu_r, k = cv->zoom / d;
    double X0 = cv->sx * d, Y0 = cv->sy * d;
    if (!cv->zooming) { X0 = round(X0); Y0 = round(Y0); }
    int tx0 = (int)floor(X0 / TILE), ty0 = (int)floor(Y0 / TILE);
    int tx1 = (int)floor((X0 + W / k - 1e-3) / TILE), ty1 = (int)floor((Y0 + H / k - 1e-3) / TILE);
    for (int ty = ty0; ty <= ty1; ty++)
        for (int tx = tx0; tx <= tx1; tx++) {
            Tile *t = tile_get(cv, tx, ty);
            graphene_rect_t r = GRAPHENE_RECT_INIT((float)((tx * (double)TILE - X0) * k), (float)((ty * (double)TILE - Y0) * k),
                                                   (float)(TILE * k), (float)(TILE * k));
            gtk_snapshot_append_texture(s, tile_tex(t), &r);
        }

    /* live stroke */
    if (cv->mode == M_DRAW && cv->cur->len) {
        double a = ((cv->cur_color >> 24) & 255) / 255.0;
        if (a < 0.999) gtk_snapshot_push_opacity(s, a);
        GHashTableIter it; gpointer key, val;
        g_hash_table_iter_init(&it, cv->atiles);
        while (g_hash_table_iter_next(&it, &key, &val)) {
            int tx = tkx(key), ty = tky(key);
            if (tx < tx0 || tx > tx1 || ty < ty0 || ty > ty1) continue;
            graphene_rect_t r = GRAPHENE_RECT_INIT((float)((tx * (double)TILE - X0) * k), (float)((ty * (double)TILE - Y0) * k),
                                                   (float)(TILE * k), (float)(TILE * k));
            gtk_snapshot_append_texture(s, tile_tex(val), &r);
        }
        draw_live_tip(cv, s, W, H);
        if (a < 0.999) gtk_snapshot_pop(s);
    }

    /* lasso */
    if (cv->mode == M_LASSO && cv->lasso->len >= 4) {
        int n = (int)cv->lasso->len / 2;
        double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
        for (int i = 0; i < n; i++) {
            double x = d2wx(cv, g_array_index(cv->lasso, double, 2 * i)), y = d2wy(cv, g_array_index(cv->lasso, double, 2 * i + 1));
            x0 = MIN(x0, x); x1 = MAX(x1, x); y0 = MIN(y0, y); y1 = MAX(y1, y);
        }
        graphene_rect_t b;
        append_cairo_bounds(s, x0 - 3, y0 - 3, x1 + 3, y1 + 3, W, H, &b);
        if (b.size.width > 0 && b.size.height > 0) {
            cairo_t *cr = gtk_snapshot_append_cairo(s, &b);
            for (int i = 0; i < n; i++)
                cairo_line_to(cr, d2wx(cv, g_array_index(cv->lasso, double, 2 * i)), d2wy(cv, g_array_index(cv->lasso, double, 2 * i + 1)));
            cairo_close_path(cr);
            cairo_set_source_rgba(cr, 0.12, 0.37, 1, 0.08);
            cairo_fill_preserve(cr);
            double dash[] = { 6, 4 };
            cairo_set_dash(cr, dash, 2, 0);
            cairo_set_line_width(cr, 1.5);
            cairo_set_source_rgba(cr, 0.12, 0.37, 1, 0.9);
            cairo_stroke(cr);
            cairo_destroy(cr);
        }
    }

    /* selection */
    if (cv->sel && cv->sel_tex) {
        Page *pg = PG(cv, cv->sel_page);
        Rect r = cv->sel_tex_rect;
        double x0 = d2wx(cv, pg->x + r.x0 * cv->ss + cv->stx), y0 = d2wy(cv, pg->y + r.y0 * cv->ss + cv->sty);
        double x1 = d2wx(cv, pg->x + r.x1 * cv->ss + cv->stx), y1 = d2wy(cv, pg->y + r.y1 * cv->ss + cv->sty);
        gtk_snapshot_append_texture(s, cv->sel_tex, &GRAPHENE_RECT_INIT((float)x0, (float)y0, (float)(x1 - x0), (float)(y1 - y0)));
        double cx[4], cy[4];
        sel_corners(cv, cx, cy);
        graphene_rect_t b;
        append_cairo_bounds(s, cx[0] - 14, cy[0] - 14, cx[2] + 14, cy[2] + 14, W, H, &b);
        if (b.size.width > 0 && b.size.height > 0) {
            cairo_t *cr = gtk_snapshot_append_cairo(s, &b);
            double dash[] = { 5, 4 };
            cairo_set_dash(cr, dash, 2, 0);
            cairo_set_line_width(cr, 1.5);
            cairo_set_source_rgba(cr, 0.12, 0.37, 1, 0.9);
            cairo_rectangle(cr, cx[0] - 4.5, cy[0] - 4.5, cx[2] - cx[0] + 9, cy[2] - cy[0] + 9);
            cairo_stroke(cr);
            cairo_set_dash(cr, NULL, 0, 0);
            for (int i = 0; i < 4; i++) {
                double hx = cx[i] + (i == 0 || i == 3 ? -4.5 : 4.5), hy = cy[i] + (i < 2 ? -4.5 : 4.5);
                cairo_arc(cr, hx, hy, 7, 0, 2 * M_PI);
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_fill_preserve(cr);
                cairo_set_source_rgb(cr, 0.12, 0.37, 1);
                cairo_set_line_width(cr, 2);
                cairo_stroke(cr);
            }
            cairo_destroy(cr);
        }
    }

    /* "add page" button below the last page */
    {
        double y0 = d2wy(cv, cv->note->doc_h), y1 = d2wy(cv, cv->note->doc_h + ADD_PAGE_H - 16);
        if (y1 > 0 && y0 < H) {
            double x0 = d2wx(cv, 0), x1 = d2wx(cv, cv->note->doc_w);
            graphene_rect_t b;
            append_cairo_bounds(s, x0 - 2, y0 - 2, x1 + 2, y1 + 2, W, H, &b);
            if (b.size.width > 0 && b.size.height > 0) {
                cairo_t *cr = gtk_snapshot_append_cairo(s, &b);
                double dash[] = { 6, 5 };
                cairo_set_dash(cr, dash, 2, 0);
                cairo_set_line_width(cr, 1.5);
                cairo_set_source_rgba(cr, 0.35, 0.38, 0.45, 0.6);
                double rr = 10, w = x1 - x0, h = y1 - y0;
                cairo_new_sub_path(cr);
                cairo_arc(cr, x0 + w - rr, y0 + rr, rr, -M_PI / 2, 0);
                cairo_arc(cr, x0 + w - rr, y0 + h - rr, rr, 0, M_PI / 2);
                cairo_arc(cr, x0 + rr, y0 + h - rr, rr, M_PI / 2, M_PI);
                cairo_arc(cr, x0 + rr, y0 + rr, rr, M_PI, 1.5 * M_PI);
                cairo_close_path(cr);
                cairo_stroke(cr);
                cairo_destroy(cr);
            }
            draw_overlay_text(cv, s, "＋ 添加页面", (x0 + x1) / 2, (y0 + y1) / 2 - 9, FALSE);
        }
    }

    /* page indicator + scrollbar while scrolling */
    if (g_get_monotonic_time() - cv->last_scroll_us < 1200000) {
        char buf[64];
        g_snprintf(buf, sizeof buf, "%d / %u", sn_canvas_current_page(cv) + 1, cv->note->pages->len);
        draw_overlay_text(cv, s, buf, W / 2.0, H - 44, TRUE);
        double total = cv->note->doc_h + ADD_PAGE_H, vis = H / cv->zoom;
        if (total > vis) {
            double bh = MAX(H * vis / total, 32), by = (H - bh) * CLAMP(cv->sy / (total - vis), 0, 1);
            GskRoundedRect rr;
            gsk_rounded_rect_init_from_rect(&rr, &GRAPHENE_RECT_INIT((float)(W - 8), (float)by, 5, (float)bh), 2.5f);
            gtk_snapshot_push_rounded_clip(s, &rr);
            gtk_snapshot_append_color(s, &(GdkRGBA){ 0, 0, 0, 0.35f }, &rr.bounds);
            gtk_snapshot_pop(s);
        }
    }

    if (sn_settings()->show_stats) {
        SnCanvasStats st;
        sn_canvas_get_stats(cv, &st);
        char buf[256];
        g_snprintf(buf, sizeof buf, "%.0f fps · 输入→绘制 %.1f ms · 帧 %.2f ms (max %.1f) · 采样 %.1f µs · 缩放 %.0f%% · 瓦片 %u",
                   st.fps, st.input_to_snap_ms_avg, st.snap_ms_avg, st.snap_ms_max, st.sample_us_avg,
                   cv->zoom_rel * 100, st.tiles);
        draw_overlay_text(cv, s, buf, W / 2.0, cv->top_inset + 10, TRUE);
        gint64 now = g_get_monotonic_time();
        const char *pen = cv->mode != M_IDLE && cv->mode_src == SRC_PEN ? "书写中"
                          : cv->last_pen_us && now - cv->last_pen_us < 400000 ? "悬停" : "离开";
        g_snprintf(buf, sizeof buf, "触摸事件 %u 次 · 最近一次：%s · 笔：%s", cv->touch_events,
                   cv->touch_diag[0] ? cv->touch_diag : "无", pen);
        draw_overlay_text(cv, s, buf, W / 2.0, cv->top_inset + 40, TRUE);
    }

    tiles_evict(cv);
    {
        gint64 t1 = g_get_monotonic_time();
        double ms = (t1 - t0) / 1000.0;
        cv->st_snap_sum += ms;
        if (ms > cv->st_snap_max) cv->st_snap_max = ms;
        cv->st_frames++;
        if (cv->pending_input_us) {
            cv->st_lat_sum += (t1 - cv->pending_input_us) / 1000.0;
            cv->st_lat_n++;
            cv->pending_input_us = 0;
        }
        cv->fps_frames++;
        if (!cv->fps_t0) cv->fps_t0 = t1;
        if (t1 - cv->fps_t0 > 500000) {
            cv->fps = cv->fps_frames * 1e6 / (t1 - cv->fps_t0);
            cv->fps_t0 = t1;
            cv->fps_frames = 0;
        }
    }
children:
    if (gtk_widget_get_visible(cv->selbar)) gtk_widget_snapshot_child(w, cv->selbar, s);
    if (gtk_widget_get_visible(cv->text_view)) gtk_widget_snapshot_child(w, cv->text_view, s);
}

/* ------------------------------------------------------- layout / children */
static void sn_canvas_measure(GtkWidget *w, GtkOrientation o, int for_size, int *min, int *nat, int *minb, int *natb)
{
    *min = 0; *nat = 400;
    *minb = *natb = -1;
    (void)w; (void)o; (void)for_size;
}

static void sn_canvas_size_allocate(GtkWidget *w, int W, int H, int baseline)
{
    SnCanvas *cv = SN_CANVAS(w);
    (void)baseline;
    if (cv->note && W != cv->last_w) {
        cv->last_w = W;
        clamp_view(cv);
    } else clamp_view(cv);
    if (gtk_widget_get_visible(cv->text_view) && cv->note) {
        if (fabs(cv->text_css_zoom - cv->zoom) > 1e-6) text_update_css(cv);
        Page *pg = PG(cv, cv->text_page);
        int tw = MAX(40, (int)(cv->text_w * cv->zoom));
        int mh, nh;
        gtk_widget_measure(cv->text_view, GTK_ORIENTATION_VERTICAL, tw, &mh, &nh, NULL, NULL);
        GtkAllocation a = { (int)d2wx(cv, pg->x + cv->text_x), (int)d2wy(cv, pg->y + cv->text_y), tw, MAX(nh, (int)(cv->text_size * cv->zoom * 1.4)) };
        gtk_widget_size_allocate(cv->text_view, &a, -1);
    }
    if (gtk_widget_get_visible(cv->selbar) && cv->sel) {
        int mw, nw, mh, nh;
        gtk_widget_measure(cv->selbar, GTK_ORIENTATION_HORIZONTAL, -1, &mw, &nw, NULL, NULL);
        gtk_widget_measure(cv->selbar, GTK_ORIENTATION_VERTICAL, nw, &mh, &nh, NULL, NULL);
        double cx[4], cy[4];
        sel_corners(cv, cx, cy);
        double x = (cx[0] + cx[1]) / 2 - nw / 2.0, y = cy[0] - nh - 22;
        if (y < 6) y = cy[2] + 22;
        if (y + nh > H - 6) y = MAX(6, H - nh - 6);
        x = CLAMP(x, 6, MAX(6, W - nw - 6));
        GtkAllocation a = { (int)x, (int)y, nw, nh };
        gtk_widget_size_allocate(cv->selbar, &a, -1);
    }
}

/* ---------------------------------------------------------- public API */
static void selbar_delete(GtkButton *b, SnCanvas *cv) { sn_canvas_delete_selection(cv); (void)b; }
static void selbar_copy(GtkButton *b, SnCanvas *cv) { sn_canvas_copy(cv); (void)b; }
static void selbar_cut(GtkButton *b, SnCanvas *cv) { sn_canvas_cut(cv); (void)b; }

static void selbar_dup(GtkButton *b, SnCanvas *cv)
{
    (void)b;
    if (!cv->sel) return;
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    GPtrArray *n = g_ptr_array_new_with_free_func((GDestroyNotify)item_unref);
    for (guint i = 0; i < cv->sel->len; i++) {
        Item *c = item_transformed(cv->sel->pdata[i], 1, 16, 16);
        c->z = note_next_z(cv->note);
        undo_do_add(e, cv->note, cv->sel_page, c);
        g_ptr_array_add(n, c);
    }
    undo_push(cv->undo, e);
    int page = cv->sel_page;
    sel_end(cv);
    sel_begin(cv, page, n);
    g_ptr_array_unref(n);
    emit_modified(cv);
    emit_history(cv);
}

static void selbar_color_chosen(guint32 c, gpointer d)
{
    SnCanvas *cv = d;
    if (cv->selcolor_pop) gtk_popover_popdown(GTK_POPOVER(cv->selcolor_pop));
    if (!cv->sel) return;
    sel_replace(cv, map_color, GUINT_TO_POINTER(c));
}

static GtkWidget *selbar_button(const char *icon, const char *label)
{
    GtkWidget *b = gtk_button_new();
    GtkWidget *bx = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    if (icon) gtk_box_append(GTK_BOX(bx), gtk_image_new_from_icon_name(icon));
    gtk_box_append(GTK_BOX(bx), gtk_label_new(label));
    gtk_button_set_child(GTK_BUTTON(b), bx);
    gtk_widget_add_css_class(b, "flat");
    return b;
}

static void sn_canvas_init(SnCanvas *cv)
{
    GtkWidget *w = GTK_WIDGET(cv);
    gtk_widget_set_focusable(w, TRUE);
    gtk_widget_set_hexpand(w, TRUE);
    gtk_widget_set_vexpand(w, TRUE);
    gtk_widget_set_overflow(w, GTK_OVERFLOW_HIDDEN);
    cv->zoom_rel = 1.0;
    cv->zoom = 1.0;
    cv->scale = 0;
    cv->tiles = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)tile_free);
    cv->atiles = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)tile_free);
    cv->touches = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    cv->cur = g_array_new(FALSE, FALSE, sizeof(SPoint));
    cv->lasso = g_array_new(FALSE, FALSE, sizeof(double));
    cv->undo = undo_stack_new();

    GtkEventController *lc = gtk_event_controller_legacy_new();
    g_signal_connect(lc, "event", G_CALLBACK(on_event), cv);
    gtk_widget_add_controller(w, lc);

    /* selection action bar */
    cv->selbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_add_css_class(cv->selbar, "sn-selbar");
    GtkWidget *b;
    b = selbar_button("edit-delete-symbolic", "删除");
    g_signal_connect(b, "clicked", G_CALLBACK(selbar_delete), cv);
    gtk_box_append(GTK_BOX(cv->selbar), b);
    b = selbar_button("edit-cut-symbolic", "剪切");
    g_signal_connect(b, "clicked", G_CALLBACK(selbar_cut), cv);
    gtk_box_append(GTK_BOX(cv->selbar), b);
    b = selbar_button("edit-copy-symbolic", "复制");
    g_signal_connect(b, "clicked", G_CALLBACK(selbar_copy), cv);
    gtk_box_append(GTK_BOX(cv->selbar), b);
    b = selbar_button("list-add-symbolic", "再制");
    g_signal_connect(b, "clicked", G_CALLBACK(selbar_dup), cv);
    gtk_box_append(GTK_BOX(cv->selbar), b);
    GtkWidget *mb = gtk_menu_button_new();
    GtkWidget *bx = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(bx), gtk_image_new_from_icon_name("color-select-symbolic"));
    gtk_box_append(GTK_BOX(bx), gtk_label_new("颜色"));
    gtk_menu_button_set_child(GTK_MENU_BUTTON(mb), bx);
    gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(mb), FALSE);
    gtk_widget_add_css_class(mb, "flat");
    cv->selcolor_pop = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(cv->selcolor_pop), sn_palette_new(selbar_color_chosen, cv));
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(mb), cv->selcolor_pop);
    gtk_box_append(GTK_BOX(cv->selbar), mb);
    gtk_widget_set_parent(cv->selbar, w);
    gtk_widget_set_visible(cv->selbar, FALSE);

    /* text editor */
    cv->text_view = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(cv->text_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(cv->text_view), FALSE);
    gtk_widget_add_css_class(cv->text_view, "sn-text-edit");
    GtkEventController *kc = gtk_event_controller_key_new();
    g_signal_connect(kc, "key-pressed", G_CALLBACK(text_key), cv);
    gtk_widget_add_controller(cv->text_view, kc);
    gtk_widget_set_parent(cv->text_view, w);
    gtk_widget_set_visible(cv->text_view, FALSE);
    cv->text_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(cv->text_css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    update_cursor(cv);
}

static void sn_canvas_dispose(GObject *o)
{
    SnCanvas *cv = SN_CANVAS(o);
    if (cv->settle_id) { g_source_remove(cv->settle_id); cv->settle_id = 0; }
    if (cv->hide_id) { g_source_remove(cv->hide_id); cv->hide_id = 0; }
    if (cv->pred_id) { g_source_remove(cv->pred_id); cv->pred_id = 0; }
    if (cv->sel) sel_drop(cv);
    if (cv->selbar) { gtk_widget_unparent(cv->selbar); cv->selbar = NULL; }
    if (cv->text_view) { gtk_widget_unparent(cv->text_view); cv->text_view = NULL; }
    if (cv->text_css) {
        gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(cv->text_css));
        g_clear_object(&cv->text_css);
    }
    g_clear_object(&cv->cur_pen_cursor);
    g_clear_object(&cv->cur_eraser_cursor);
    G_OBJECT_CLASS(sn_canvas_parent_class)->dispose(o);
}

static void sn_canvas_finalize(GObject *o)
{
    SnCanvas *cv = SN_CANVAS(o);
    g_hash_table_unref(cv->tiles);
    g_hash_table_unref(cv->atiles);
    g_hash_table_unref(cv->touches);
    g_array_unref(cv->cur);
    g_array_unref(cv->lasso);
    if (cv->erase_entry) undo_entry_free(cv->erase_entry);
    undo_stack_free(cv->undo);
    G_OBJECT_CLASS(sn_canvas_parent_class)->finalize(o);
}

static void sn_canvas_class_init(SnCanvasClass *k)
{
    GObjectClass *oc = G_OBJECT_CLASS(k);
    GtkWidgetClass *wc = GTK_WIDGET_CLASS(k);
    oc->dispose = sn_canvas_dispose;
    oc->finalize = sn_canvas_finalize;
    wc->snapshot = sn_canvas_snapshot;
    wc->measure = sn_canvas_measure;
    wc->size_allocate = sn_canvas_size_allocate;
    gtk_widget_class_set_css_name(wc, "sncanvas");
    sigs[SIG_MODIFIED] = g_signal_new("modified", G_TYPE_FROM_CLASS(k), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
    sigs[SIG_HISTORY] = g_signal_new("history-changed", G_TYPE_FROM_CLASS(k), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

GtkWidget *sn_canvas_new(void) { return g_object_new(SN_TYPE_CANVAS, NULL); }

void sn_canvas_set_note(SnCanvas *cv, Note *n)
{
    if (cv->note) {
        text_commit(cv);
        if (cv->sel) sel_drop(cv);
        if (cv->mode == M_DRAW) stroke_end(cv);
        if (cv->mode == M_ERASE) erase_end(cv);
        sn_pdf_cache_drop(cv->note);
    }
    cv->mode = M_IDLE;
    cv->note = n;
    undo_stack_clear(cv->undo);
    g_hash_table_remove_all(cv->tiles);
    g_hash_table_remove_all(cv->atiles);
    g_hash_table_remove_all(cv->touches);
    cv->zoom_rel = 1.0;
    cv->sx = 0; cv->sy = -1e9;   /* clamp_view puts the first page just below the tool bar */
    cv->dpu_r = 0;
    cv->last_w = -1;
    if (n) clamp_view(cv);
    emit_history(cv);
    update_cursor(cv);
    gtk_widget_queue_draw(GTK_WIDGET(cv));
}

Note *sn_canvas_get_note(SnCanvas *cv) { return cv->note; }
gboolean sn_canvas_busy(SnCanvas *cv) { return cv->mode != M_IDLE && cv->mode != M_TAP; }
gboolean sn_canvas_can_undo(SnCanvas *cv) { return cv->undo->undo->len > 0; }
gboolean sn_canvas_can_redo(SnCanvas *cv) { return cv->undo->redo->len > 0; }

static void history_step(SnCanvas *cv, gboolean redo)
{
    if (!cv->note || sn_canvas_busy(cv)) return;
    text_commit(cv);
    if (cv->sel) sel_end(cv);
    Rect dirty = rect_empty();
    gboolean relayout = FALSE;
    gboolean ok = redo ? undo_redo(cv->undo, cv->note, &dirty, &relayout) : undo_undo(cv->undo, cv->note, &dirty, &relayout);
    if (!ok) return;
    if (relayout) { g_hash_table_remove_all(cv->tiles); view_changed(cv); }
    else tiles_invalidate_doc(cv, dirty);
    emit_modified(cv);
    emit_history(cv);
}

void sn_canvas_undo(SnCanvas *cv) { history_step(cv, FALSE); }
void sn_canvas_redo(SnCanvas *cv) { history_step(cv, TRUE); }

gboolean sn_canvas_has_selection(SnCanvas *cv) { return cv->sel != NULL; }
void sn_canvas_end_selection(SnCanvas *cv) { sel_end(cv); }

void sn_canvas_copy(SnCanvas *cv)
{
    if (!cv->sel) return;
    for (guint i = 0; i < clipboard_n; i++) item_unref(clipboard[i]);
    g_free(clipboard);
    clipboard_n = cv->sel->len;
    clipboard = g_new(Item *, clipboard_n);
    for (guint i = 0; i < clipboard_n; i++) clipboard[i] = item_transformed(cv->sel->pdata[i], cv->ss, cv->stx, cv->sty);
    clipboard_box = rect_empty();
    for (guint i = 0; i < clipboard_n; i++) rect_union(&clipboard_box, &clipboard[i]->bbox);
}

void sn_canvas_delete_selection(SnCanvas *cv)
{
    if (!cv->sel) return;
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    for (guint i = 0; i < cv->sel->len; i++) {
        Item *it = cv->sel->pdata[i];
        undo_do_remove(e, cv->note, cv->sel_page, it);
        it->hidden = FALSE;
    }
    undo_push(cv->undo, e);
    sel_drop(cv);
    emit_modified(cv);
    emit_history(cv);
}

void sn_canvas_cut(SnCanvas *cv) { sn_canvas_copy(cv); sn_canvas_delete_selection(cv); }

void sn_canvas_paste(SnCanvas *cv)
{
    if (!cv->note || !clipboard_n) return;
    text_commit(cv);
    sel_end(cv);
    int page = sn_canvas_current_page(cv);
    Page *pg = PG(cv, page);
    int W = gtk_widget_get_width(GTK_WIDGET(cv)), H = gtk_widget_get_height(GTK_WIDGET(cv));
    double cx = w2dx(cv, W / 2.0) - pg->x, cy = w2dy(cv, H / 2.0) - pg->y;
    double bw = clipboard_box.x1 - clipboard_box.x0, bh = clipboard_box.y1 - clipboard_box.y0;
    cx = CLAMP(cx, bw / 2, MAX(bw / 2, pg->w - bw / 2));
    cy = CLAMP(cy, bh / 2, MAX(bh / 2, pg->h - bh / 2));
    double tx = cx - (clipboard_box.x0 + bw / 2), ty = cy - (clipboard_box.y0 + bh / 2);
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    GPtrArray *n = g_ptr_array_new_with_free_func((GDestroyNotify)item_unref);
    for (guint i = 0; i < clipboard_n; i++) {
        Item *c = item_transformed(clipboard[i], 1, tx, ty);
        c->z = note_next_z(cv->note);
        undo_do_add(e, cv->note, page, c);
        g_ptr_array_add(n, c);
    }
    undo_push(cv->undo, e);
    sel_begin(cv, page, n);
    g_ptr_array_unref(n);
    emit_modified(cv);
    emit_history(cv);
}

void sn_canvas_select_all(SnCanvas *cv)
{
    if (!cv->note) return;
    text_commit(cv);
    int page = sn_canvas_current_page(cv);
    GPtrArray *all = g_ptr_array_new();
    Page *pg = PG(cv, page);
    for (guint i = 0; i < pg->items->len; i++) g_ptr_array_add(all, pg->items->pdata[i]);
    sel_begin(cv, page, all);
    g_ptr_array_unref(all);
}

void sn_canvas_insert_image(SnCanvas *cv, GBytes *png, int iw, int ih)
{
    if (!cv->note || iw <= 0 || ih <= 0) return;
    text_commit(cv);
    sel_end(cv);
    int page = sn_canvas_current_page(cv);
    Page *pg = PG(cv, page);
    int W = gtk_widget_get_width(GTK_WIDGET(cv)), H = gtk_widget_get_height(GTK_WIDGET(cv));
    double w = MIN(iw * 0.75, pg->w * 0.6), h = w * ih / iw;
    if (h > pg->h * 0.6) { h = pg->h * 0.6; w = h * iw / ih; }
    double cx = w2dx(cv, W / 2.0) - pg->x, cy = w2dy(cv, H / 2.0) - pg->y;
    Item *it = item_new(ITEM_IMAGE);
    it->png = g_bytes_ref(png);
    it->w = w; it->h = h;
    it->x = CLAMP(cx - w / 2, 0, MAX(0, pg->w - w));
    it->y = CLAMP(cy - h / 2, 0, MAX(0, pg->h - h));
    it->z = note_next_z(cv->note);
    item_update_bbox(it);
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    undo_do_add(e, cv->note, page, it);
    undo_push(cv->undo, e);
    GPtrArray *one = g_ptr_array_new();
    g_ptr_array_add(one, it);
    sel_begin(cv, page, one);
    g_ptr_array_unref(one);
    item_unref(it);
    emit_modified(cv);
    emit_history(cv);
}

void sn_canvas_zoom_fit(SnCanvas *cv)
{
    if (!cv->note) return;
    int W = gtk_widget_get_width(GTK_WIDGET(cv)), H = gtk_widget_get_height(GTK_WIDGET(cv));
    zoom_at(cv, W / 2.0, H / 2.0, 1.0 / cv->zoom_rel);
}

void sn_canvas_zoom_by(SnCanvas *cv, double f)
{
    int W = gtk_widget_get_width(GTK_WIDGET(cv)), H = gtk_widget_get_height(GTK_WIDGET(cv));
    zoom_at(cv, W / 2.0, H / 2.0, f);
}

void sn_canvas_settle(SnCanvas *cv) { settle_now(cv); gtk_widget_queue_draw(GTK_WIDGET(cv)); }

void sn_canvas_page_to_widget(SnCanvas *cv, int page, double lx, double ly, double *wx, double *wy)
{
    Page *p = PG(cv, page);
    *wx = d2wx(cv, p->x + lx);
    *wy = d2wy(cv, p->y + ly);
}

double sn_canvas_get_zoom_rel(SnCanvas *cv) { return cv->zoom_rel; }
double sn_canvas_get_scroll_y(SnCanvas *cv) { return cv->sy; }
gboolean sn_canvas_text_editing(SnCanvas *cv) { return cv->text_view && gtk_widget_get_visible(cv->text_view); }

/* ---------------------------------------------------------- test hooks */
void sn_canvas_test_pen(SnCanvas *cv, SnInPhase ph, double x, double y, double p, guint32 t, int tool)
{
    if (ph == SN_IN_DOWN) {
        cv->last_pen_us = cv->last_nontouch_us = g_get_monotonic_time();
        pen_contact(cv);
        if (cv->mode == M_IDLE) pointer_down(cv, x, y, p, t, tool < 0 ? effective_tool(cv, FALSE) : tool, SRC_PEN);
    } else if (ph == SN_IN_MOVE) {
        Sample s = { x, y, p, t };
        if (cv->mode != M_IDLE) pointer_move(cv, &s, 1);
    } else if (cv->mode != M_IDLE) pointer_up(cv);
}

void sn_canvas_test_touch(SnCanvas *cv, SnInPhase ph, int id, double x, double y, guint32 t)
{
    cv->pen_prox = FALSE;
    cv->last_pen_us = cv->last_pen_up_us = cv->last_nontouch_us = 0;
    touch_event(cv, ph, GINT_TO_POINTER(id + 1), x, y, t, FALSE);
}

/* the live prediction, in widget coordinates, with the newest real sample */
gboolean sn_canvas_test_prediction(SnCanvas *cv, double *px, double *py, double *lx, double *ly)
{
    if (!cv->cur->len) return FALSE;
    Page *pg = PG(cv, cv->cur_page);
    SPoint *l = &g_array_index(cv->cur, SPoint, cv->cur->len - 1);
    *lx = d2wx(cv, pg->x + l->x); *ly = d2wy(cv, pg->y + l->y);
    if (!cv->pred_ok) return FALSE;
    *px = d2wx(cv, pg->x + cv->pred.x); *py = d2wy(cv, pg->y + cv->pred.y);
    return TRUE;
}

/* pretend the pen was last seen `ago` seconds ago, with the proximity flag left as given */
void sn_canvas_test_pen_seen(SnCanvas *cv, gboolean prox, double ago)
{
    cv->pen_prox = prox;
    cv->last_pen_us = cv->last_nontouch_us = g_get_monotonic_time() - (gint64)(ago * 1e6);
    cv->last_pen_up_us = 0;
}

/* a touch event that keeps the pen state set by sn_canvas_test_pen_seen() */
void sn_canvas_test_touch_raw(SnCanvas *cv, SnInPhase ph, int id, double x, double y, guint32 t)
{
    touch_event(cv, ph, GINT_TO_POINTER(id + 1), x, y, t, FALSE);
}

void sn_canvas_test_set_text(SnCanvas *cv, const char *text)
{
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(cv->text_view)), text, -1);
}

void sn_canvas_test_scroll(SnCanvas *cv, double dx, double dy, gboolean ctrl, double x, double y)
{
    if (!cv->note) return;
    if (cv->kin_id) { gtk_widget_remove_tick_callback(GTK_WIDGET(cv), cv->kin_id); cv->kin_id = 0; }
    if (ctrl) {
        zoom_at(cv, x, y, exp(-dy * 0.004));
        return;
    }
    cv->sx += dx / cv->zoom;
    cv->sy += dy / cv->zoom;
    mark_scrolled(cv);
    view_changed(cv);
}

void sn_canvas_get_stats(SnCanvas *cv, SnCanvasStats *st)
{
    memset(st, 0, sizeof *st);
    st->sample_us_avg = cv->st_samples ? cv->st_sample_sum / cv->st_samples : 0;
    st->sample_us_max = cv->st_sample_max;
    st->snap_ms_avg = cv->st_frames ? cv->st_snap_sum / cv->st_frames : 0;
    st->snap_ms_max = cv->st_snap_max;
    st->input_to_snap_ms_avg = cv->st_lat_n ? cv->st_lat_sum / cv->st_lat_n : 0;
    st->fps = cv->fps;
    st->frames = cv->st_frames;
    st->tiles = g_hash_table_size(cv->tiles);
    st->tiles_rendered = cv->st_tiles_rendered;
}

void sn_canvas_reset_stats(SnCanvas *cv)
{
    cv->st_sample_sum = cv->st_sample_max = cv->st_snap_sum = cv->st_snap_max = cv->st_lat_sum = 0;
    cv->st_samples = cv->st_frames = cv->st_lat_n = cv->st_tiles_rendered = 0;
}
