/* SurfaceNote - core unit tests (no display needed) */
#include "model.h"
#include "geom.h"
#include "render.h"
#include "settings.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <glib/gstdio.h>

static int fails, passes;
#define CHECK(c, ...) do { if (c) { passes++; printf("PASS "); } else { fails++; printf("FAIL "); } printf(__VA_ARGS__); printf("\n"); } while (0)

static Item *mk_stroke(const double *xy, int n, double w)
{
    Item *it = item_new(ITEM_STROKE);
    it->pts = g_new(SPoint, n);
    it->npts = n;
    for (int i = 0; i < n; i++) it->pts[i] = (SPoint){ (float)xy[2 * i], (float)xy[2 * i + 1], (float)w };
    item_update_bbox(it);
    return it;
}

static Item *line_stroke(double x0, double y0, double x1, double y1, int n)
{
    double *xy = g_new(double, 2 * n);
    for (int i = 0; i < n; i++) { xy[2 * i] = x0 + (x1 - x0) * i / (n - 1); xy[2 * i + 1] = y0 + (y1 - y0) * i / (n - 1); }
    Item *it = mk_stroke(xy, n, 2);
    g_free(xy);
    return it;
}

static ShapeKind recog(double *xy, int n)
{
    SPoint *p = g_new(SPoint, n);
    for (int i = 0; i < n; i++) p[i] = (SPoint){ (float)xy[2 * i], (float)xy[2 * i + 1], 2 };
    SPoint *out; guint no;
    ShapeKind k = shape_recognize(p, (guint)n, &out, &no);
    g_free(out); g_free(p);
    return k;
}

static void test_shapes(void)
{
    GRand *r = g_rand_new_with_seed(42);
    double xy[2 * 400];
    int n;
    /* circle */
    n = 100;
    for (int i = 0; i < n; i++) { double t = 2 * M_PI * i / (n - 1), rr = 50 + g_rand_double_range(r, -2, 2); xy[2 * i] = 100 + rr * cos(t); xy[2 * i + 1] = 100 + rr * sin(t); }
    CHECK(recog(xy, n) == SHAPE_ELLIPSE, "circle -> ellipse");
    /* ellipse */
    for (int i = 0; i < n; i++) { double t = 2 * M_PI * i / (n - 1); xy[2 * i] = 100 + 90 * cos(t) + g_rand_double_range(r, -2, 2); xy[2 * i + 1] = 100 + 40 * sin(t); }
    CHECK(recog(xy, n) == SHAPE_ELLIPSE, "ellipse -> ellipse");
    /* rectangle starting mid-edge */
    double R[][2] = { { 50, 0 }, { 100, 0 }, { 100, 70 }, { 0, 70 }, { 0, 0 }, { 50, 0 } };
    n = 0;
    for (int k = 0; k < 5; k++) for (int j = 0; j < 20; j++) { double t = j / 20.0; xy[2 * n] = R[k][0] + (R[k + 1][0] - R[k][0]) * t + g_rand_double_range(r, -1, 1); xy[2 * n + 1] = R[k][1] + (R[k + 1][1] - R[k][1]) * t + g_rand_double_range(r, -1, 1); n++; }
    CHECK(recog(xy, n) == SHAPE_RECT, "rectangle (started mid-edge) -> rect");
    /* triangle */
    double Tr[][2] = { { 0, 100 }, { 60, 0 }, { 120, 100 }, { 2, 98 } };
    n = 0;
    for (int k = 0; k < 3; k++) for (int j = 0; j < 25; j++) { double t = j / 25.0; xy[2 * n] = Tr[k][0] + (Tr[k + 1][0] - Tr[k][0]) * t; xy[2 * n + 1] = Tr[k][1] + (Tr[k + 1][1] - Tr[k][1]) * t + g_rand_double_range(r, -1, 1); n++; }
    CHECK(recog(xy, n) == SHAPE_TRIANGLE, "triangle -> triangle");
    /* line */
    n = 30;
    for (int i = 0; i < n; i++) { xy[2 * i] = i * 10; xy[2 * i + 1] = 5 + g_rand_double_range(r, -1.5, 1.5); }
    CHECK(recog(xy, n) == SHAPE_LINE, "line -> line");
    /* handwriting-like scribble must NOT be converted */
    n = 300;
    for (int i = 0; i < n; i++) { double t = i / 299.0 * 10 * M_PI; xy[2 * i] = i * 1.5 - 14 * sin(t); xy[2 * i + 1] = 16 * cos(t); }
    CHECK(recog(xy, n) == SHAPE_NONE, "cursive loops are left alone");
    /* open arc (U shape) not converted */
    n = 60;
    for (int i = 0; i < n; i++) { double t = M_PI * i / (n - 1); xy[2 * i] = 100 + 50 * cos(t); xy[2 * i + 1] = 100 + 50 * sin(t); }
    CHECK(recog(xy, n) == SHAPE_NONE, "open arc is left alone");
    g_rand_free(r);
}

static void test_eraser(void)
{
    Item *s = line_stroke(0, 0, 100, 0, 3); /* sparse points: eraser must still cut between them */
    GPtrArray *fr = stroke_erase_area(s, 50, 0, 5);
    CHECK(fr && fr->len == 2, "partial eraser cuts a sparse segment into 2 pieces (%u)", fr ? fr->len : 0);
    if (fr && fr->len == 2) {
        Item *a = fr->pdata[0], *b = fr->pdata[1];
        CHECK(a->bbox.x1 < 50 && b->bbox.x0 > 50, "gap is located at the eraser");
    }
    if (fr) g_ptr_array_unref(fr);
    CHECK(stroke_erase_area(s, 50, 30, 5) == NULL, "eraser away from stroke does nothing");
    CHECK(stroke_hit(s, 50, 2, 3) && !stroke_hit(s, 50, 20, 3), "whole-stroke hit test");
    fr = stroke_erase_area(s, 0, 0, 500);
    CHECK(fr && fr->len == 0, "big eraser removes stroke completely");
    if (fr) g_ptr_array_unref(fr);
    item_unref(s);
}

static void test_lasso(void)
{
    Item *s = line_stroke(10, 10, 20, 20, 10);
    double poly[] = { 0, 0, 30, 0, 30, 30, 0, 30 };
    CHECK(item_in_lasso(s, poly, 4), "stroke inside lasso selected");
    double poly2[] = { 100, 100, 130, 100, 130, 130 };
    CHECK(!item_in_lasso(s, poly2, 3), "stroke outside lasso not selected");
    item_unref(s);
}

static void test_undo(void)
{
    Note *n = note_new(TPL_BLANK, 0xFFFFFFFF);
    UndoStack *u = undo_stack_new();
    Item *a = line_stroke(0, 0, 10, 10, 5);
    a->z = note_next_z(n);
    UndoEntry *e = undo_entry_new(UNDO_ITEMS);
    undo_do_add(e, n, 0, a);
    undo_push(u, e);
    item_unref(a);
    CHECK(note_count_items(n) == 1, "add item");
    Rect d = rect_empty(); gboolean rl = FALSE;
    undo_undo(u, n, &d, &rl);
    CHECK(note_count_items(n) == 0 && !rect_is_empty(&d), "undo add (dirty rect reported)");
    undo_redo(u, n, &d, &rl);
    CHECK(note_count_items(n) == 1, "redo add");
    undo_page_add(u, n, 1, page_new(A4_W, A4_H, TPL_GRID, 0xFFFFFFFF));
    CHECK(n->pages->len == 2 && ((Page *)n->pages->pdata[1])->y > A4_H, "page add + layout");
    undo_page_delete(u, n, 0);
    CHECK(n->pages->len == 1 && ((Page *)n->pages->pdata[0])->tpl == TPL_GRID, "page delete");
    undo_undo(u, n, &d, &rl);
    CHECK(n->pages->len == 2 && note_count_items(n) == 1 && rl, "undo page delete restores page with its items");
    undo_undo(u, n, &d, &rl);
    CHECK(n->pages->len == 1, "undo page add");
    /* new action clears redo (frees owned pages) */
    Item *b = line_stroke(0, 0, 5, 5, 3);
    b->z = note_next_z(n);
    e = undo_entry_new(UNDO_ITEMS);
    undo_do_add(e, n, 0, b);
    undo_do_remove(e, n, 0, b); /* add+remove in one entry = nothing */
    CHECK(undo_entry_empty(e), "add then remove in same entry cancels out");
    undo_push(u, e);
    item_unref(b);
    undo_stack_free(u);
    note_free(n);
}

static void test_save_load(void)
{
    Note *n = note_new(TPL_DOTS, 0xFFFFF8E1);
    g_free(n->title); n->title = g_strdup("测试 ✍️ title");
    g_free(n->folder); n->folder = g_strdup("学习");
    n->fav = TRUE;
    for (int i = 0; i < 50; i++) {
        Item *s = line_stroke(i, i, i + 100, i * 2, 40);
        s->z = note_next_z(n);
        s->pen = (PenType)(i % PEN_N);
        s->color = 0x80123456 + i;
        page_insert_item(n->pages->pdata[0], s);
        item_unref(s);
    }
    Item *t = item_new(ITEM_TEXT);
    t->x = 10; t->y = 20; t->w = 200; t->font_size = 14; t->text = g_strdup("多行\n文字 text");
    t->z = note_next_z(n);
    sn_text_measure(t);
    CHECK(t->h > 14 * 1.5, "text measured as 2 lines (h=%.1f)", t->h);
    page_insert_item(n->pages->pdata[0], t);
    item_unref(t);
    g_ptr_array_add(n->pages, page_new(800, 600, TPL_LINED, 0xFF2B2B2B));
    CHECK(note_save(n, NULL), "save");
    char *p = note_path(n->id);
    GError *e = NULL;
    Note *m = note_load(p, &e);
    CHECK(m != NULL, "load");
    if (m) {
        CHECK(!strcmp(m->title, n->title) && !strcmp(m->folder, "学习") && m->fav, "metadata roundtrip");
        CHECK(m->pages->len == 2 && note_count_items(m) == 51, "pages/items roundtrip");
        Page *p0 = m->pages->pdata[0], *q0 = n->pages->pdata[0];
        gboolean same = TRUE;
        for (guint i = 0; i < p0->items->len; i++) {
            Item *a = p0->items->pdata[i], *b = q0->items->pdata[i];
            if (a->type != b->type || a->z != b->z || a->color != b->color || a->npts != b->npts) same = FALSE;
            else if (a->npts && memcmp(a->pts, b->pts, a->npts * sizeof(SPoint))) same = FALSE;
        }
        CHECK(same, "stroke data identical after roundtrip");
        CHECK(((Page *)m->pages->pdata[1])->w == 800 && ((Page *)m->pages->pdata[1])->tpl == TPL_LINED, "page size/template roundtrip");
        CHECK(m->next_z > 51, "z counter restored");
        note_free(m);
    }
    Note *h = note_load_header(p);
    CHECK(h && !strcmp(h->title, n->title) && h->npages_hdr == 2, "header-only load");
    if (h) note_free(h);
    /* corruption */
    gchar *data; gsize len;
    g_file_get_contents(p, &data, &len, NULL);
    for (gsize cut = 0; cut < len; cut += len / 37 + 1) {
        char *bp = g_strconcat(p, ".bad", NULL);
        g_file_set_contents(bp, data, (gssize)cut, NULL);
        Note *b = note_load(bp, NULL);
        if (b) { fails++; printf("FAIL truncated file (%zu bytes) accepted\n", cut); note_free(b); }
        g_unlink(bp);
        g_free(bp);
    }
    passes++; printf("PASS truncated files are rejected\n");
    g_free(data);
    note_delete_files(n);
    g_free(p);
    note_free(n);
}

static int count_ink(cairo_surface_t *s)
{
    cairo_surface_flush(s);
    int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
    unsigned char *d = cairo_image_surface_get_data(s);
    int c = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (d[y * st + 4 * x + 3] > 128) c++;
    return c;
}

static void test_render(void)
{
    /* highlighter alpha must be uniform (no darker overlaps inside one stroke) */
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 100);
    cairo_t *cr = cairo_create(s);
    double xy[2 * 100];
    for (int i = 0; i < 100; i++) { xy[2 * i] = 20 + i * 1.6; xy[2 * i + 1] = 50 + 10 * sin(i * 0.2); }
    Item *it = mk_stroke(xy, 100, 14);
    it->color = 0x66FFE135;
    sn_render_item(cr, it, 1.0, NULL);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    unsigned char *d = cairo_image_surface_get_data(s);
    int st = cairo_image_surface_get_stride(s), maxa = 0;
    for (int y = 0; y < 100; y++) for (int x = 0; x < 200; x++) maxa = MAX(maxa, d[y * st + 4 * x + 3]);
    CHECK(maxa <= 0x67, "translucent stroke has no overlap darkening (max alpha %d)", maxa);
    cairo_surface_destroy(s);
    item_unref(it);
    /* segment-by-segment rendering covers the same pixels as whole-stroke rendering */
    s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 100);
    cairo_surface_t *s2 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 100);
    it = mk_stroke(xy, 100, 4);
    for (guint i = 0; i < it->npts; i++) it->pts[i].w = 2 + 4 * fabs(sin(i * 0.1));
    it->color = 0xFF000000;
    cr = cairo_create(s);
    sn_render_item(cr, it, 1.0, NULL);
    cairo_destroy(cr);
    cr = cairo_create(s2);
    for (guint i = 0; i < it->npts; i++) {
        if (i == 0) sn_path_segment(cr, it->pts, it->npts, 0, FALSE, 1.0);
        else sn_path_segment(cr, it->pts, it->npts, i, FALSE, 1.0);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_fill(cr);
    }
    cairo_destroy(cr);
    int a = count_ink(s), b = count_ink(s2);
    CHECK(a > 500 && abs(a - b) <= a / 50, "incremental live rendering matches final rendering (%d vs %d px)", a, b);
    cairo_surface_destroy(s);
    cairo_surface_destroy(s2);
    item_unref(it);
}

static void test_pressure(void)
{
    /* sensitivity 0: constant width for every pen */
    gboolean flat = TRUE;
    for (int pen = 0; pen < PEN_N; pen++)
        for (double p = 0; p <= 1.0001; p += 0.1)
            if (fabs(sn_pen_pressure_factor((PenType)pen, p, 0) - 1.0) > 1e-9) flat = FALSE;
    CHECK(flat, "pressure sensitivity 0 gives constant width");
    /* monotone in pressure and in sensitivity */
    gboolean mono = TRUE;
    for (int pen = 0; pen < PEN_N; pen++)
        for (double p = 0; p < 1.0; p += 0.05)
            if (sn_pen_pressure_factor((PenType)pen, p + 0.05, 0.5) < sn_pen_pressure_factor((PenType)pen, p, 0.5) - 1e-12) mono = FALSE;
    CHECK(mono, "width never decreases with more pressure");
    double f_light = sn_pen_pressure_factor(PEN_FOUNTAIN, 0.15, 0.5), f_mid = sn_pen_pressure_factor(PEN_FOUNTAIN, 0.4, 0.5),
           f_hard = sn_pen_pressure_factor(PEN_FOUNTAIN, 0.9, 0.5);
    CHECK(fabs(f_mid - 1.0) < 0.12, "fountain pen: normal writing pressure gives about the set size (x%.2f)", f_mid);
    CHECK(f_hard / f_light > 1.5 && f_hard / f_light < 3.0, "fountain pen: light vs hard within a calm range (x%.2f)", f_hard / f_light);
    double b_light = sn_pen_pressure_factor(PEN_BALL, 0.15, 0.5), b_hard = sn_pen_pressure_factor(PEN_BALL, 0.9, 0.5);
    CHECK(b_hard / b_light < 1.5, "ballpoint stays nearly constant (x%.2f)", b_hard / b_light);
    CHECK(sn_pen_pressure_factor(PEN_FOUNTAIN, 0.9, 1.0) - sn_pen_pressure_factor(PEN_FOUNTAIN, 0.15, 1.0) >
          f_hard - f_light, "higher sensitivity widens the range");
}

int main(void)
{
    char *tmp = g_dir_make_tmp("sntest-XXXXXX", NULL);
    g_setenv("XDG_DATA_HOME", tmp, TRUE);
    test_shapes();
    test_pressure();
    test_eraser();
    test_lasso();
    test_undo();
    test_save_load();
    test_render();
    printf("\nUNIT TESTS: %d passed, %d failed\n", passes, fails);
    g_free(tmp);
    return fails ? 1 : 0;
}
