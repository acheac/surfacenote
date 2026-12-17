/* SurfaceNote - rendering */
#include "render.h"
#include <math.h>
#include <string.h>
#include <pango/pangocairo.h>
#include <poppler.h>
#include <cairo-pdf.h>
#include <glib/gstdio.h>

/* ------------------------------------------------------------ stroke paths */
typedef struct { double x, y; } V;

static inline void add_circle(cairo_t *cr, double x, double y, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, 0, 2 * M_PI);
    cairo_close_path(cr);
}

/* quad connecting two circles; orientation matches cairo_arc so nonzero fill = union */
static inline void add_quad(cairo_t *cr, double ax, double ay, double ra, double bx, double by, double rb)
{
    double dx = bx - ax, dy = by - ay, l = sqrt(dx * dx + dy * dy);
    if (l < 1e-6) return;
    double nx = -dy / l, ny = dx / l;
    cairo_new_sub_path(cr);
    cairo_move_to(cr, ax - nx * ra, ay - ny * ra);
    cairo_line_to(cr, bx - nx * rb, by - ny * rb);
    cairo_line_to(cr, bx + nx * rb, by + ny * rb);
    cairo_line_to(cr, ax + nx * ra, ay + ny * ra);
    cairo_close_path(cr);
}

static inline double rad(float w) { return w > 0.3f ? w * 0.5 : 0.15; }

void sn_path_segment(cairo_t *cr, const SPoint *pts, guint n, guint i, gboolean straight, double dpu)
{
    if (i >= n) return;
    if (i == 0) { add_circle(cr, pts[0].x, pts[0].y, rad(pts[0].w)); return; }
    SPoint a = pts[i - 1], b = pts[i];
    double ra = rad(a.w), rb = rad(b.w);
    if (i == 1) add_circle(cr, a.x, a.y, ra);
    double d12 = hypot(b.x - a.x, b.y - a.y);
    int k = (int)ceil(d12 * dpu / 2.5);
    if (k > 24) k = 24;
    if (straight || k <= 1 || n < 3) {
        add_quad(cr, a.x, a.y, ra, b.x, b.y, rb);
        add_circle(cr, b.x, b.y, rb);
        return;
    }
    V P1 = { a.x, a.y }, P2 = { b.x, b.y }, P0, P3;
    if (i >= 2) P0 = (V){ pts[i - 2].x, pts[i - 2].y };
    else P0 = (V){ 2 * P1.x - P2.x, 2 * P1.y - P2.y };
    if (i + 1 < n) P3 = (V){ pts[i + 1].x, pts[i + 1].y };
    else P3 = (V){ 2 * P2.x - P1.x, 2 * P2.y - P1.y };
    /* centripetal Catmull-Rom (alpha = 0.5): no cusps or overshoot on uneven spacing */
    double t0 = 0;
    double t1 = t0 + MAX(sqrt(hypot(P1.x - P0.x, P1.y - P0.y)), 1e-3);
    double t2 = t1 + MAX(sqrt(d12), 1e-3);
    double t3 = t2 + MAX(sqrt(hypot(P3.x - P2.x, P3.y - P2.y)), 1e-3);
    double px = a.x, py = a.y, pr = ra;
    for (int j = 1; j <= k; j++) {
        double qx, qy;
        if (j == k) { qx = b.x; qy = b.y; }
        else {
            double t = t1 + (t2 - t1) * j / k;
            double a1x = (t1 - t) / (t1 - t0) * P0.x + (t - t0) / (t1 - t0) * P1.x;
            double a1y = (t1 - t) / (t1 - t0) * P0.y + (t - t0) / (t1 - t0) * P1.y;
            double a2x = (t2 - t) / (t2 - t1) * P1.x + (t - t1) / (t2 - t1) * P2.x;
            double a2y = (t2 - t) / (t2 - t1) * P1.y + (t - t1) / (t2 - t1) * P2.y;
            double a3x = (t3 - t) / (t3 - t2) * P2.x + (t - t2) / (t3 - t2) * P3.x;
            double a3y = (t3 - t) / (t3 - t2) * P2.y + (t - t2) / (t3 - t2) * P3.y;
            double b1x = (t2 - t) / (t2 - t0) * a1x + (t - t0) / (t2 - t0) * a2x;
            double b1y = (t2 - t) / (t2 - t0) * a1y + (t - t0) / (t2 - t0) * a2y;
            double b2x = (t3 - t) / (t3 - t1) * a2x + (t - t1) / (t3 - t1) * a3x;
            double b2y = (t3 - t) / (t3 - t1) * a2y + (t - t1) / (t3 - t1) * a3y;
            qx = (t2 - t) / (t2 - t1) * b1x + (t - t1) / (t2 - t1) * b2x;
            qy = (t2 - t) / (t2 - t1) * b1y + (t - t1) / (t2 - t1) * b2y;
        }
        double qr = ra + (rb - ra) * j / k;
        add_quad(cr, px, py, pr, qx, qy, qr);
        if (j == k || (j & 1) == 0) add_circle(cr, qx, qy, qr);
        px = qx; py = qy; pr = qr;
    }
}

void sn_set_color(cairo_t *cr, guint32 c, gboolean opaque)
{
    cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0,
                          opaque ? 1.0 : ((c >> 24) & 255) / 255.0);
}

static void render_stroke(cairo_t *cr, Item *it, double dpu, const Rect *clip)
{
    guint n = it->npts;
    if (!n) return;
    gboolean straight = (it->flags & STROKE_STRAIGHT) != 0;
    cairo_new_path(cr);
    /* Raster targets: fill segment by segment exactly like the live (incremental) renderer does,
     * so the ink does not change by a single pixel when the pen is lifted. Translucent pens go
     * through a group so overlaps inside one stroke never darken. Vector targets (PDF) get one
     * clean union path instead. */
    gboolean raster = cairo_surface_get_type(cairo_get_target(cr)) == CAIRO_SURFACE_TYPE_IMAGE;
    if (raster) {
        double a = ((it->color >> 24) & 255) / 255.0;
        if (a < 0.999) cairo_push_group(cr);
        sn_set_color(cr, it->color, TRUE);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
        for (guint i = 0; i < n; i++) {
            if (clip && i > 0) {
                guint lo = i >= 2 ? i - 2 : 0, hi = i + 1 < n ? i + 1 : i;
                double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18, mw = 0;
                for (guint j = lo; j <= hi; j++) {
                    x0 = MIN(x0, it->pts[j].x); x1 = MAX(x1, it->pts[j].x);
                    y0 = MIN(y0, it->pts[j].y); y1 = MAX(y1, it->pts[j].y);
                    mw = MAX(mw, it->pts[j].w);
                }
                mw = mw * 0.5 + 1;
                if (x1 + mw < clip->x0 || x0 - mw > clip->x1 || y1 + mw < clip->y0 || y0 - mw > clip->y1) continue;
            }
            sn_path_segment(cr, it->pts, n, i, straight, dpu);
            cairo_fill(cr);
        }
        if (a < 0.999) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, a);
        }
        return;
    }
    if (n == 1) sn_path_segment(cr, it->pts, n, 0, straight, dpu);
    for (guint i = 1; i < n; i++) {
        if (clip) {
            guint lo = i >= 2 ? i - 2 : 0, hi = i + 1 < n ? i + 1 : i;
            double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18, mw = 0;
            for (guint j = lo; j <= hi; j++) {
                x0 = MIN(x0, it->pts[j].x); x1 = MAX(x1, it->pts[j].x);
                y0 = MIN(y0, it->pts[j].y); y1 = MAX(y1, it->pts[j].y);
                mw = MAX(mw, it->pts[j].w);
            }
            mw = mw * 0.5 + 1;
            if (x1 + mw < clip->x0 || x0 - mw > clip->x1 || y1 + mw < clip->y0 || y0 - mw > clip->y1) continue;
        }
        sn_path_segment(cr, it->pts, n, i, straight, dpu);
    }
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
    sn_set_color(cr, it->color, FALSE);
    cairo_fill(cr);
}

/* --------------------------------------------------------------- text */
static PangoLayout *text_layout(cairo_t *cr, const Item *it)
{
    PangoLayout *l = pango_cairo_create_layout(cr);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
    pango_cairo_context_set_font_options(pango_layout_get_context(l), fo);
    cairo_font_options_destroy(fo);
    pango_layout_context_changed(l);
    PangoFontDescription *fd = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(fd, MAX(it->font_size, 1) * PANGO_SCALE);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
    pango_layout_set_width(l, (int)(MAX(it->w, 10) * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_text(l, it->text ? it->text : "", -1);
    return l;
}

void sn_text_measure(Item *it)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(s);
    PangoLayout *l = text_layout(cr, it);
    int w, h;
    pango_layout_get_size(l, &w, &h);
    it->h = MAX((double)h / PANGO_SCALE, it->font_size * 1.2);
    g_object_unref(l);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    item_update_bbox(it);
}

/* --------------------------------------------------------------- images */
typedef struct { const guint8 *d; gsize len, pos; } PngRd;
static cairo_status_t png_read(void *closure, unsigned char *data, unsigned int len)
{
    PngRd *r = closure;
    if (r->len - r->pos < len) return CAIRO_STATUS_READ_ERROR;
    memcpy(data, r->d + r->pos, len);
    r->pos += len;
    return CAIRO_STATUS_SUCCESS;
}

static void render_image(cairo_t *cr, Item *it)
{
    if (!it->surf && it->png) {
        PngRd r = { g_bytes_get_data(it->png, NULL), g_bytes_get_size(it->png), 0 };
        it->surf = cairo_image_surface_create_from_png_stream(png_read, &r);
    }
    if (!it->surf || cairo_surface_status(it->surf) != CAIRO_STATUS_SUCCESS) {
        cairo_rectangle(cr, it->x, it->y, it->w, it->h);
        cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.3);
        cairo_fill(cr);
        return;
    }
    int iw = cairo_image_surface_get_width(it->surf), ih = cairo_image_surface_get_height(it->surf);
    if (iw <= 0 || ih <= 0) return;
    cairo_save(cr);
    cairo_rectangle(cr, it->x, it->y, it->w, it->h);
    cairo_clip(cr);
    cairo_translate(cr, it->x, it->y);
    cairo_scale(cr, it->w / iw, it->h / ih);
    cairo_set_source_surface(cr, it->surf, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_restore(cr);
}

void sn_render_item(cairo_t *cr, Item *it, double dpu, const Rect *clip)
{
    switch (it->type) {
    case ITEM_STROKE: render_stroke(cr, it, dpu, clip); break;
    case ITEM_TEXT: {
        PangoLayout *l = text_layout(cr, it);
        cairo_move_to(cr, it->x, it->y);
        sn_set_color(cr, it->color, FALSE);
        pango_cairo_show_layout(cr, l);
        g_object_unref(l);
        cairo_new_path(cr);
        break;
    }
    case ITEM_IMAGE: render_image(cr, it); break;
    }
}

/* ----------------------------------------------------------------- PDF */
GObject *sn_note_pdf(Note *n)
{
    if (n->pdf_doc) return n->pdf_doc;
    if (!n->pdf_file || !*n->pdf_file) return NULL;
    char *path = g_build_filename(sn_notes_dir(), n->pdf_file, NULL);
    char *uri = g_filename_to_uri(path, NULL, NULL);
    GError *e = NULL;
    PopplerDocument *doc = uri ? poppler_document_new_from_file(uri, NULL, &e) : NULL;
    if (!doc && e) { g_warning("PDF open failed: %s", e->message); g_error_free(e); }
    g_free(uri); g_free(path);
    n->pdf_doc = (GObject *)doc;
    return n->pdf_doc;
}

typedef struct { Note *n; int page; double dpu; cairo_surface_t *s; guint64 used; } PdfCache;
#define PDF_CACHE 4
static PdfCache pcache[PDF_CACHE];
static guint64 pcache_tick;

void sn_pdf_cache_drop(Note *n)
{
    for (int i = 0; i < PDF_CACHE; i++)
        if (pcache[i].s && (!n || pcache[i].n == n)) {
            cairo_surface_destroy(pcache[i].s);
            memset(&pcache[i], 0, sizeof pcache[i]);
        }
}

static void render_pdf_page(cairo_t *cr, Note *n, Page *p, double dpu, const Rect *clip, gboolean vector)
{
    PopplerDocument *doc = (PopplerDocument *)sn_note_pdf(n);
    if (!doc || p->pdf_page < 0 || p->pdf_page >= poppler_document_get_n_pages(doc)) return;
    PopplerPage *pp = poppler_document_get_page(doc, p->pdf_page);
    if (!pp) return;
    double pw, ph;
    poppler_page_get_size(pp, &pw, &ph);
    if (pw <= 0 || ph <= 0) { g_object_unref(pp); return; }
    double pxw = p->w * dpu, pxh = p->h * dpu;
    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, p->w, p->h);
    cairo_clip(cr);
    if (vector || pxw * pxh > 16e6 || pxw < 1 || pxh < 1) {
        cairo_scale(cr, p->w / pw, p->h / ph);
        if (vector) poppler_page_render_for_printing(pp, cr);
        else poppler_page_render(pp, cr);
    } else {
        int slot = -1, idx = (int)(intptr_t)p->pdf_page;
        for (int i = 0; i < PDF_CACHE; i++)
            if (pcache[i].s && pcache[i].n == n && pcache[i].page == idx && fabs(pcache[i].dpu - dpu) < 1e-9) { slot = i; break; }
        if (slot < 0) {
            slot = 0;
            for (int i = 0; i < PDF_CACHE; i++) {
                if (!pcache[i].s) { slot = i; break; }
                if (pcache[i].used < pcache[slot].used) slot = i;
            }
            if (pcache[slot].s) cairo_surface_destroy(pcache[slot].s);
            int W = (int)ceil(pxw), H = (int)ceil(pxh);
            cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
            cairo_t *c2 = cairo_create(s);
            cairo_set_source_rgb(c2, 1, 1, 1);
            cairo_paint(c2);
            cairo_scale(c2, (double)W / pw, (double)H / ph);
            poppler_page_render(pp, c2);
            cairo_destroy(c2);
            pcache[slot] = (PdfCache){ n, idx, dpu, s, 0 };
        }
        pcache[slot].used = ++pcache_tick;
        int W = cairo_image_surface_get_width(pcache[slot].s), H = cairo_image_surface_get_height(pcache[slot].s);
        cairo_scale(cr, p->w / W, p->h / H);
        cairo_set_source_surface(cr, pcache[slot].s, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
        cairo_paint(cr);
    }
    (void)clip;
    cairo_restore(cr);
    g_object_unref(pp);
}

/* ---------------------------------------------------------- page background */
void sn_render_page_bg(cairo_t *cr, Note *n, Page *p, double dpu, const Rect *clip, gboolean vector)
{
    Rect c = clip ? *clip : (Rect){ 0, 0, p->w, p->h };
    c.x0 = MAX(c.x0, 0); c.y0 = MAX(c.y0, 0); c.x1 = MIN(c.x1, p->w); c.y1 = MIN(c.y1, p->h);
    sn_set_color(cr, p->bg | 0xFF000000u, TRUE);
    cairo_rectangle(cr, 0, 0, p->w, p->h);
    cairo_fill(cr);
    if (p->pdf_page >= 0) render_pdf_page(cr, n, p, dpu, &c, vector);
    if (p->tpl == TPL_BLANK || c.x1 <= c.x0 || c.y1 <= c.y0) return;
    double lum = (((p->bg >> 16) & 255) * 0.3 + ((p->bg >> 8) & 255) * 0.59 + (p->bg & 255) * 0.11) / 255.0;
    if (lum < 0.45) cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
    else cairo_set_source_rgba(cr, 0.42, 0.55, 0.75, 0.55);
    double lw = MAX(0.5, 1.0 / dpu);
    cairo_set_line_width(cr, lw);
    double off = fmod(lw * dpu, 2) > 0.5 ? 0.5 / dpu : 0; /* crisp hairlines */
    if (p->tpl == TPL_LINED) {
        const double sp = 28, top = 84;
        int i0 = (int)MAX(0, floor((c.y0 - top) / sp)), i1 = (int)ceil((c.y1 - top) / sp);
        for (int i = i0; i <= i1; i++) {
            double y = top + i * sp;
            if (y < top || y > p->h - 28) continue;
            double yy = round(y * dpu) / dpu + off;
            cairo_move_to(cr, MAX(c.x0, 0), yy);
            cairo_line_to(cr, MIN(c.x1, p->w), yy);
        }
        cairo_stroke(cr);
    } else if (p->tpl == TPL_GRID) {
        const double sp = 20;
        double ox = fmod(p->w, sp) / 2, oy = fmod(p->h, sp) / 2;
        for (double x = ox + floor((c.x0 - ox) / sp) * sp; x <= c.x1; x += sp) {
            if (x < 0) continue;
            double xx = round(x * dpu) / dpu + off;
            cairo_move_to(cr, xx, c.y0); cairo_line_to(cr, xx, c.y1);
        }
        for (double y = oy + floor((c.y0 - oy) / sp) * sp; y <= c.y1; y += sp) {
            if (y < 0) continue;
            double yy = round(y * dpu) / dpu + off;
            cairo_move_to(cr, c.x0, yy); cairo_line_to(cr, c.x1, yy);
        }
        cairo_stroke(cr);
    } else if (p->tpl == TPL_DOTS) {
        const double sp = 20;
        double r = MAX(0.8, 1.1 / dpu);
        double ox = fmod(p->w, sp) / 2, oy = fmod(p->h, sp) / 2;
        for (double y = oy + floor((c.y0 - oy - r) / sp) * sp; y <= c.y1 + r; y += sp)
            for (double x = ox + floor((c.x0 - ox - r) / sp) * sp; x <= c.x1 + r; x += sp) {
                if (x < 0 || y < 0) continue;
                add_circle(cr, x, y, r);
            }
        cairo_fill(cr);
    }
}

void sn_render_page(cairo_t *cr, Note *n, Page *p, double dpu, gboolean vector)
{
    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, p->w, p->h);
    cairo_clip(cr);
    sn_render_page_bg(cr, n, p, dpu, NULL, vector);
    for (guint i = 0; i < p->items->len; i++) sn_render_item(cr, p->items->pdata[i], dpu, NULL);
    cairo_restore(cr);
}

/* -------------------------------------------------------------- export */
gboolean sn_export_pdf(Note *n, const char *path, GError **err)
{
    if (!n->pages->len) return FALSE;
    Page *p0 = n->pages->pdata[0];
    cairo_surface_t *s = cairo_pdf_surface_create(path, p0->w, p0->h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_FAILED, "无法创建 PDF: %s", path);
        cairo_surface_destroy(s);
        return FALSE;
    }
    if (n->title && *n->title) cairo_pdf_surface_set_metadata(s, CAIRO_PDF_METADATA_TITLE, n->title);
    cairo_pdf_surface_set_metadata(s, CAIRO_PDF_METADATA_CREATOR, "SurfaceNote");
    cairo_t *cr = cairo_create(s);
    for (guint i = 0; i < n->pages->len; i++) {
        Page *p = n->pages->pdata[i];
        cairo_pdf_surface_set_size(s, p->w, p->h);
        sn_render_page(cr, n, p, 8.0, TRUE);
        cairo_show_page(cr);
    }
    cairo_destroy(cr);
    cairo_surface_finish(s);
    gboolean ok = cairo_surface_status(s) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(s);
    if (!ok) g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_FAILED, "写入 PDF 失败");
    return ok;
}

static cairo_surface_t *render_page_image(Note *n, Page *p, double scale)
{
    int W = (int)ceil(p->w * scale), H = (int)ceil(p->h * scale);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, scale, scale);
    sn_render_page(cr, n, p, scale, FALSE);
    cairo_destroy(cr);
    return s;
}

gboolean sn_export_png(Note *n, int page, const char *path, double scale, GError **err)
{
    if (page < 0 || (guint)page >= n->pages->len) return FALSE;
    cairo_surface_t *s = render_page_image(n, n->pages->pdata[page], scale);
    gboolean ok = cairo_surface_write_to_png(s, path) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(s);
    if (!ok) g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_FAILED, "写入图片失败: %s", path);
    return ok;
}

gboolean sn_write_thumbnail(Note *n)
{
    if (!n->pages->len) return FALSE;
    Page *p = n->pages->pdata[0];
    cairo_surface_t *s = render_page_image(n, p, 320.0 / p->w);
    char *path = note_thumb_path(n->id);
    char *tmp = g_strconcat(path, ".tmp", NULL);
    gboolean ok = cairo_surface_write_to_png(s, tmp) == CAIRO_STATUS_SUCCESS;
    if (ok) ok = g_rename(tmp, path) == 0;
    g_free(tmp); g_free(path);
    cairo_surface_destroy(s);
    return ok;
}

Note *sn_import_pdf(const char *path, GError **err)
{
    char *uri = g_filename_to_uri(path, NULL, err);
    if (!uri) return NULL;
    PopplerDocument *doc = poppler_document_new_from_file(uri, NULL, err);
    g_free(uri);
    if (!doc) return NULL;
    int np = poppler_document_get_n_pages(doc);
    if (np <= 0) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "PDF 没有页面");
        g_object_unref(doc);
        return NULL;
    }
    Note *n = note_new((Template)-1, 0);
    g_free(n->pdf_file);
    n->pdf_file = g_strconcat(n->id, ".pdf", NULL);
    char *dst = g_build_filename(sn_notes_dir(), n->pdf_file, NULL);
    GFile *fs = g_file_new_for_path(path), *fd = g_file_new_for_path(dst);
    gboolean ok = g_file_copy(fs, fd, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, err);
    g_object_unref(fs); g_object_unref(fd);
    g_free(dst);
    if (!ok) { g_object_unref(doc); note_free(n); return NULL; }
    for (int i = 0; i < np; i++) {
        PopplerPage *pp = poppler_document_get_page(doc, i);
        double w = A4_W, h = A4_H;
        if (pp) { poppler_page_get_size(pp, &w, &h); g_object_unref(pp); }
        if (w < 10 || h < 10) { w = A4_W; h = A4_H; }
        Page *p = page_new(w, h, TPL_BLANK, 0xFFFFFFFF);
        p->pdf_page = i;
        g_ptr_array_add(n->pages, p);
    }
    char *base = g_path_get_basename(path);
    if (g_str_has_suffix(base, ".pdf") || g_str_has_suffix(base, ".PDF")) base[strlen(base) - 4] = 0;
    g_free(n->title);
    n->title = base;
    n->pdf_doc = (GObject *)doc;
    note_layout(n);
    return n;
}
