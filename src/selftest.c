/* SurfaceNote - end-to-end self test (run with: surfacenote --selftest DIR)
 * Drives the real UI through the same input code paths as pen/touch events, takes
 * screenshots, checks the document model, saving/loading, export/import and measures
 * input-processing and frame times. Uses a private data dir (DIR/data, DIR/config). */
#include "app.h"
#include "canvas.h"
#include "settings.h"
#include "render.h"
#include "geom.h"
#include <math.h>
#include <string.h>
#include <glib/gstdio.h>

static char *OUT;
static GString *rep;
static int fails, passes, step_i, result = 1;
static guint32 T = 1000;
static gint64 t_start;

int sn_selftest_result(void) { return result; }

#define CHECK(cond, ...) do { gboolean _c = (cond); if (_c) passes++; else fails++; \
    g_string_append(rep, _c ? "PASS  " : "FAIL  "); g_string_append_printf(rep, __VA_ARGS__); \
    g_string_append_c(rep, '\n'); g_print("%s ", _c ? "PASS" : "FAIL"); g_print(__VA_ARGS__); g_print("\n"); } while (0)
#define INFO(...) do { g_string_append(rep, "INFO  "); g_string_append_printf(rep, __VA_ARGS__); \
    g_string_append_c(rep, '\n'); g_print("INFO "); g_print(__VA_ARGS__); g_print("\n"); } while (0)

static SnCanvas *CV(void) { return sn_editor_canvas(sn_app()->ed); }
static Note *NOTE(void) { return sn_editor_note(sn_app()->ed); }
static Page *PAGE(int i) { return NOTE()->pages->pdata[i]; }
static guint n_items(int page) { return NOTE() && (guint)page < NOTE()->pages->len ? PAGE(page)->items->len : 0; }

static void snap(const char *name)
{
    char *p = g_build_filename(OUT, name, NULL);
    gboolean ok = sn_app_save_window_png(p);
    CHECK(ok, "screenshot %s", name);
    g_free(p);
    /* optionally also grab what the X server really shows (ImageMagick), because the
     * in-process widget snapshot of older GTK versions can miss parts of some widgets */
    if (g_getenv("SN_REAL_SHOT") && g_getenv("DISPLAY")) {
        char *rp = g_strdup_printf("%s/real_%s", OUT, name);
        char *argv[] = { "import", "-window", "root", rp, NULL };
        g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL, NULL, NULL);
        g_free(rp);
    }
}

static void W(int page, double lx, double ly, double *x, double *y) { sn_canvas_page_to_widget(CV(), page, lx, ly, x, y); }

static void show_local(int page, double ly)
{
    double x, y;
    W(page, 0, ly, &x, &y);
    int H = gtk_widget_get_height(GTK_WIDGET(CV()));
    sn_canvas_test_scroll(CV(), 0, y - H / 2.0, FALSE, 0, 0);
}

/* draw a pen path given in page-local coordinates */
static void pen_path_local(int page, const double *xy, const double *pr, int n, int tool)
{
    double x, y;
    W(page, xy[0], xy[1], &x, &y);
    sn_canvas_test_pen(CV(), SN_IN_DOWN, x, y, pr ? pr[0] : 0.5, T, tool);
    for (int i = 1; i < n; i++) {
        T += 4;
        W(page, xy[2 * i], xy[2 * i + 1], &x, &y);
        sn_canvas_test_pen(CV(), SN_IN_MOVE, x, y, pr ? pr[i] : 0.5, T, tool);
    }
    T += 4;
    sn_canvas_test_pen(CV(), SN_IN_UP, x, y, 0, T, tool);
}

static void loops(int page, double x0, double y0, double len, double amp, int tool)
{
    int n = 300;
    double *xy = g_new(double, 2 * n), *pr = g_new(double, n);
    double turns = 5, a = len / (turns * 2 * M_PI), b = amp;
    for (int i = 0; i < n; i++) {
        double t = (double)i / (n - 1) * turns * 2 * M_PI;
        xy[2 * i] = x0 + a * t - b * 0.9 * sin(t);
        xy[2 * i + 1] = y0 + b * cos(t);
        pr[i] = 0.2 + 0.75 * sin((double)i / (n - 1) * M_PI) * (0.6 + 0.4 * fabs(sin(t)));
    }
    pen_path_local(page, xy, pr, n, tool);
    g_free(xy); g_free(pr);
}

static void line_local(int page, double x0, double y0, double x1, double y1, int steps, int tool)
{
    double *xy = g_new(double, 2 * (steps + 1));
    for (int i = 0; i <= steps; i++) {
        xy[2 * i] = x0 + (x1 - x0) * i / steps;
        xy[2 * i + 1] = y0 + (y1 - y0) * i / steps;
    }
    pen_path_local(page, xy, NULL, steps + 1, tool);
    g_free(xy);
}

static void tap_local(int page, double lx, double ly, int tool)
{
    double x, y;
    W(page, lx, ly, &x, &y);
    sn_canvas_test_pen(CV(), SN_IN_DOWN, x, y, 0.5, T, tool);
    T += 30;
    sn_canvas_test_pen(CV(), SN_IN_UP, x, y, 0.5, T, tool);
}

static Item *find_item(int page, ItemType t, guint32 flags_any)
{
    Page *p = PAGE(page);
    for (guint i = 0; i < p->items->len; i++) {
        Item *it = p->items->pdata[i];
        if (it->type == t && (!flags_any || (it->flags & flags_any))) return it;
    }
    return NULL;
}

/* ------------------------------------------------------------------ steps */
static int s_wait_map(void)
{
    if (!gtk_widget_get_mapped(GTK_WIDGET(sn_app()->win))) return 1;
    CHECK(sn_library_count(sn_app()->lib) == 0, "library starts empty");
    snap("01_library_empty.png");
    return 0;
}

static int s_new_note(void)
{
    sn_library_new_note(sn_app()->lib);
    CHECK(NOTE() != NULL, "new note created and opened");
    CHECK(sn_app_editor_visible(), "editor page visible");
    return 0;
}

static int s_pens(void)
{
    if (!gtk_widget_get_mapped(GTK_WIDGET(CV())) || gtk_widget_get_width(GTK_WIDGET(CV())) < 100) return 1;
    SnSettings *s = sn_settings();
    const guint32 cols[PEN_N] = { 0xFF1A1A1A, 0xFF1E5EFF, 0xFF5F6368, 0xFFC2185B, 0xFF2E7D32, 0xFFFFC400 };
    s->tool = TOOL_PEN;
    sn_canvas_tool_changed(CV());
    for (int i = 0; i < PEN_N; i++) {
        s->pen = (PenType)i;
        s->pens[i].color = cols[i];
        loops(0, 50, 90 + i * 62, 470, 16, -1);
    }
    CHECK(n_items(0) == PEN_N, "6 pen strokes committed (got %u)", n_items(0));
    gboolean pts_ok = TRUE;
    double wmin = 1e9, wmax = 0;
    for (guint i = 0; i < n_items(0); i++) {
        Item *it = PAGE(0)->items->pdata[i];
        if (it->npts < 100) pts_ok = FALSE;
        if (it->pen == PEN_FOUNTAIN)
            for (guint k = 0; k < it->npts; k++) { wmin = MIN(wmin, it->pts[k].w); wmax = MAX(wmax, it->pts[k].w); }
    }
    CHECK(pts_ok, "every stroke kept its samples (>=100 points each)");
    CHECK(wmax / MAX(wmin, 1e-3) > 1.4 && wmax / MAX(wmin, 1e-3) < 3.5,
          "fountain pen width follows pressure, within a calm range (%.2f .. %.2f pt)", wmin, wmax);
    Item *hl = PAGE(0)->items->pdata[PEN_HIGHLIGHT];
    CHECK(((hl->color >> 24) & 255) < 128, "highlighter is translucent (alpha %u)", (hl->color >> 24) & 255);
    sn_editor_sync_tools(sn_app()->ed);
    return 0;
}

static int s_snap_pens(void) { snap("02_pens.png"); return 0; }

static int s_shapes(void)
{
    SnSettings *s = sn_settings();
    s->shape_mode = TRUE;
    s->pen = PEN_BALL;
    s->pens[PEN_BALL].color = 0xFFE53935;
    guint before = n_items(0);
    GRand *r = g_rand_new_with_seed(7);
    /* wobbly circle */
    int n = 120;
    double *xy = g_new(double, 2 * (n + 1));
    for (int i = 0; i <= n; i++) {
        double t = 2 * M_PI * i / n, rr = 48 + g_rand_double_range(r, -2.5, 2.5);
        xy[2 * i] = 110 + rr * cos(t);
        xy[2 * i + 1] = 560 + rr * sin(t);
    }
    pen_path_local(0, xy, NULL, n + 1, TOOL_PEN);
    /* rough rectangle */
    double rect[][2] = { { 200, 515 }, { 360, 518 }, { 358, 610 }, { 202, 607 }, { 201, 520 } };
    GArray *a = g_array_new(FALSE, FALSE, sizeof(double));
    for (int k = 0; k < 4; k++)
        for (int j = 0; j < 20; j++) {
            double t = j / 20.0;
            double v[2] = { rect[k][0] + (rect[k + 1][0] - rect[k][0]) * t + g_rand_double_range(r, -1.2, 1.2),
                            rect[k][1] + (rect[k + 1][1] - rect[k][1]) * t + g_rand_double_range(r, -1.2, 1.2) };
            g_array_append_vals(a, v, 2);
        }
    pen_path_local(0, (double *)a->data, NULL, (int)a->len / 2, TOOL_PEN);
    g_array_set_size(a, 0);
    /* rough triangle */
    double tri[][2] = { { 460, 510 }, { 530, 615 }, { 390, 612 }, { 458, 514 } };
    for (int k = 0; k < 3; k++)
        for (int j = 0; j < 25; j++) {
            double t = j / 25.0;
            double v[2] = { tri[k][0] + (tri[k + 1][0] - tri[k][0]) * t + g_rand_double_range(r, -1, 1),
                            tri[k][1] + (tri[k + 1][1] - tri[k][1]) * t + g_rand_double_range(r, -1, 1) };
            g_array_append_vals(a, v, 2);
        }
    pen_path_local(0, (double *)a->data, NULL, (int)a->len / 2, TOOL_PEN);
    g_array_unref(a);
    /* line */
    for (int i = 0; i <= 40; i++) {
        xy[2 * i] = 60 + 480.0 * i / 40;
        xy[2 * i + 1] = 650 + g_rand_double_range(r, -2, 2) + 3 * sin(i / 6.0);
    }
    pen_path_local(0, xy, NULL, 41, TOOL_PEN);
    g_free(xy);
    g_rand_free(r);
    s->shape_mode = FALSE;
    guint straight = 0;
    for (guint i = before; i < n_items(0); i++)
        if (((Item *)PAGE(0)->items->pdata[i])->flags & STROKE_STRAIGHT) straight++;
    CHECK(n_items(0) == before + 4 && straight == 4, "auto-shape recognised circle, rectangle, triangle, line (%u/4)", straight);
    return 0;
}

static int s_show_shapes(void) { show_local(0, 520); return 0; }
static int s_snap_shapes(void) { snap("03_shapes.png"); sn_canvas_scroll_to_page(CV(), 0); return 0; }

static int s_eraser(void)
{
    SnSettings *s = sn_settings();
    guint before = n_items(0);
    s->eraser_stroke_mode = 0;
    s->eraser_size = 10;
    line_local(0, 300, 60, 302, 470, 60, TOOL_ERASER);
    guint after = n_items(0);
    CHECK(after > before, "partial eraser split strokes (%u -> %u items)", before, after);
    sn_canvas_undo(CV());
    CHECK(n_items(0) == before, "undo restores erased strokes (%u)", n_items(0));
    sn_canvas_redo(CV());
    CHECK(n_items(0) == after, "redo re-applies erase (%u)", n_items(0));
    /* whole-stroke eraser on the triangle */
    s->eraser_stroke_mode = 1;
    guint b2 = n_items(0);
    tap_local(0, 530, 615, TOOL_ERASER);
    CHECK(n_items(0) == b2 - 1, "stroke eraser removed one whole stroke (%u -> %u)", b2, n_items(0));
    s->eraser_stroke_mode = 0;
    return 0;
}

static int s_snap_eraser(void) { snap("04_eraser.png"); return 0; }

static Rect circle_box;
static int s_lasso(void)
{
    /* lasso around circle + rectangle */
    double poly[] = { 40, 490, 380, 490, 380, 630, 40, 630, 40, 495 };
    GArray *a = g_array_new(FALSE, FALSE, sizeof(double));
    for (int k = 0; k < 4; k++)
        for (int j = 0; j < 15; j++) {
            double t = j / 15.0;
            double v[2] = { poly[2 * k] + (poly[2 * k + 2] - poly[2 * k]) * t, poly[2 * k + 1] + (poly[2 * k + 3] - poly[2 * k + 1]) * t };
            g_array_append_vals(a, v, 2);
        }
    pen_path_local(0, (double *)a->data, NULL, (int)a->len / 2, TOOL_LASSO);
    g_array_unref(a);
    CHECK(sn_canvas_has_selection(CV()), "lasso selected items");
    Item *circ = NULL;
    for (guint i = 0; i < n_items(0); i++) {
        Item *it = PAGE(0)->items->pdata[i];
        if ((it->flags & STROKE_STRAIGHT) && it->npts > 50) circ = it;
    }
    circle_box = circ ? circ->bbox : (Rect){ 0, 0, 0, 0 };
    CHECK(circ && circ->hidden, "selected items are lifted into the floating layer");
    /* drag the selection */
    double cx, cy;
    W(0, 200, 560, &cx, &cy);
    sn_canvas_test_pen(CV(), SN_IN_DOWN, cx, cy, 0.5, T, TOOL_LASSO);
    for (int i = 1; i <= 10; i++) { T += 8; sn_canvas_test_pen(CV(), SN_IN_MOVE, cx + 8 * i, cy + 3 * i, 0.5, T, TOOL_LASSO); }
    sn_canvas_test_pen(CV(), SN_IN_UP, cx + 80, cy + 30, 0.5, T, TOOL_LASSO);
    circ = NULL;
    for (guint i = 0; i < n_items(0); i++) {
        Item *it = PAGE(0)->items->pdata[i];
        if ((it->flags & STROKE_STRAIGHT) && it->npts > 50) circ = it;
    }
    double zoom = 0;
    {
        double x0, y0, x1, y1;
        W(0, 0, 0, &x0, &y0); W(0, 100, 0, &x1, &y1);
        zoom = (x1 - x0) / 100;
    }
    double moved = circ ? circ->bbox.x0 - circle_box.x0 : 0;
    CHECK(circ && fabs(moved - 80 / zoom) < 1.0, "selection moved by drag (dx=%.1f pt, expected %.1f)", moved, 80 / zoom);
    /* scale from bottom-right handle */
    Rect before = circ ? circ->bbox : (Rect){ 0 };
    Rect box = rect_empty();
    for (guint i = 0; i < n_items(0); i++) {
        Item *it = PAGE(0)->items->pdata[i];
        if (it->hidden) rect_union(&box, &it->bbox);
    }
    double hx, hy;
    W(0, box.x1, box.y1, &hx, &hy);
    sn_canvas_test_pen(CV(), SN_IN_DOWN, hx, hy, 0.5, T, TOOL_LASSO);
    for (int i = 1; i <= 6; i++) { T += 8; sn_canvas_test_pen(CV(), SN_IN_MOVE, hx + 6 * i, hy + 6 * i, 0.5, T, TOOL_LASSO); }
    sn_canvas_test_pen(CV(), SN_IN_UP, hx + 36, hy + 36, 0.5, T, TOOL_LASSO);
    circ = NULL;
    for (guint i = 0; i < n_items(0); i++) {
        Item *it = PAGE(0)->items->pdata[i];
        if ((it->flags & STROKE_STRAIGHT) && it->npts > 50) circ = it;
    }
    CHECK(circ && (circ->bbox.x1 - circ->bbox.x0) > (before.x1 - before.x0) * 1.05, "selection scaled from corner handle");
    return 0;
}

static int s_show_lasso(void) { show_local(0, 470); return 0; }
static int s_snap_lasso(void) { snap("05_lasso.png"); return 0; }

static int s_lasso_ops(void)
{
    guint c0 = n_items(0);
    sn_canvas_copy(CV());
    sn_canvas_paste(CV());
    guint c1 = n_items(0);
    CHECK(c1 == c0 + 2, "copy + paste duplicated the selection (%u -> %u)", c0, c1);
    sn_canvas_delete_selection(CV());
    CHECK(n_items(0) == c0, "delete removed pasted items");
    sn_canvas_undo(CV());
    CHECK(n_items(0) == c1, "undo restores deleted items");
    sn_canvas_undo(CV());
    CHECK(n_items(0) == c0, "undo removes the paste");
    sn_canvas_end_selection(CV());
    gboolean any_hidden = FALSE;
    for (guint i = 0; i < n_items(0); i++) if (((Item *)PAGE(0)->items->pdata[i])->hidden) any_hidden = TRUE;
    CHECK(!any_hidden, "no item left hidden after selection ends");
    return 0;
}

static int s_text(void)
{
    sn_settings()->tool = TOOL_TEXT;
    sn_canvas_tool_changed(CV());
    tap_local(0, 60, 735, TOOL_TEXT);
    CHECK(sn_canvas_text_editing(CV()), "text tool opens an editor");
    sn_canvas_test_set_text(CV(), "你好，SurfaceNote！手写 + 文字混排 Hello 123");
    return 0;
}

static int s_text2(void)
{
    sn_canvas_commit_text(CV());
    Item *t = find_item(0, ITEM_TEXT, 0);
    CHECK(t && t->h > 5 && strstr(t->text, "SurfaceNote"), "text box committed (h=%.1f)", t ? t->h : 0);
    guint c = n_items(0);
    if (t) {
        tap_local(0, t->x + 10, t->y + 5, TOOL_TEXT);
        CHECK(sn_canvas_text_editing(CV()), "tapping existing text re-opens it");
        sn_canvas_test_set_text(CV(), "你好，SurfaceNote！（已编辑）手写 + 文字混排");
        sn_canvas_commit_text(CV());
        t = find_item(0, ITEM_TEXT, 0);
        CHECK(t && strstr(t->text, "已编辑") && n_items(0) == c, "text edited in place");
    }
    sn_settings()->tool = TOOL_PEN;
    sn_canvas_tool_changed(CV());
    sn_editor_sync_tools(sn_app()->ed);
    return 0;
}

static int s_show_text(void) { show_local(0, 640); return 0; }
static int s_snap_text(void) { snap("06_text.png"); return 0; }

static cairo_status_t wr(void *c, const unsigned char *d, unsigned int l) { g_byte_array_append(c, d, l); return CAIRO_STATUS_SUCCESS; }

static int s_image(void)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 400, 260);
    cairo_t *cr = cairo_create(s);
    cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 400, 260);
    cairo_pattern_add_color_stop_rgb(g, 0, 0.2, 0.5, 1);
    cairo_pattern_add_color_stop_rgb(g, 1, 1, 0.4, 0.6);
    cairo_set_source(cr, g);
    cairo_paint(cr);
    cairo_arc(cr, 200, 130, 70, 0, 2 * M_PI);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_pattern_destroy(g);
    GByteArray *ba = g_byte_array_new();
    cairo_surface_write_to_png_stream(s, wr, ba);
    cairo_surface_destroy(s);
    GBytes *b = g_byte_array_free_to_bytes(ba);
    sn_canvas_scroll_to_page(CV(), 0);
    sn_canvas_insert_image(CV(), b, 400, 260);
    g_bytes_unref(b);
    CHECK(find_item(0, ITEM_IMAGE, 0) != NULL && sn_canvas_has_selection(CV()), "image inserted and selected for placement");
    return 0;
}

static int s_snap_image(void) { snap("07_image.png"); sn_canvas_end_selection(CV()); return 0; }

static int s_pages(void)
{
    sn_canvas_set_page_style(CV(), TPL_LINED, -1, TRUE);
    CHECK(PAGE(0)->tpl == TPL_LINED, "page template set to lined");
    sn_canvas_add_page(CV(), -1);
    CHECK(NOTE()->pages->len == 2, "page added (%u pages)", NOTE()->pages->len);
    sn_canvas_scroll_to_page(CV(), 1);
    sn_canvas_set_page_style(CV(), TPL_GRID, 0xFFFFF8E1, FALSE);
    CHECK(PAGE(1)->tpl == TPL_GRID && PAGE(0)->tpl == TPL_LINED, "per-page template (page 2 = grid)");
    sn_settings()->pen = PEN_BRUSH;
    sn_settings()->pens[PEN_BRUSH].color = 0xFF1A1A1A;
    loops(1, 60, 120, 450, 30, TOOL_PEN);
    sn_settings()->pen = PEN_CALLI;
    loops(1, 60, 220, 450, 22, TOOL_PEN);
    CHECK(n_items(1) == 2, "strokes land on page 2");
    return 0;
}

static int s_snap_pages(void) { snap("08_page2_grid.png"); return 0; }

static int s_dots(void)
{
    sn_canvas_set_page_style(CV(), TPL_DOTS, 0xFF2B2B2B, FALSE);
    sn_settings()->pen = PEN_FOUNTAIN;
    sn_settings()->pens[PEN_FOUNTAIN].color = 0xFFFFFFFF;
    loops(1, 60, 330, 450, 18, TOOL_PEN);
    return 0;
}

static int s_snap_dots(void) { snap("08b_page2_dark_dots.png"); sn_canvas_set_page_style(CV(), TPL_GRID, 0xFFFFF8E1, FALSE); return 0; }

static int s_zoom(void)
{
    sn_canvas_scroll_to_page(CV(), 0);
    sn_canvas_zoom_by(CV(), 2.5);
    sn_canvas_settle(CV());
    CHECK(fabs(sn_canvas_get_zoom_rel(CV()) - 2.5) < 0.01, "zoom to 250%%");
    return 0;
}

static int s_snap_zoom(void)
{
    snap("09_zoom250.png");
    sn_canvas_zoom_fit(CV());
    sn_canvas_settle(CV());
    sn_canvas_scroll_to_page(CV(), 0);
    return 0;
}

static void spin_ms(int ms)
{
    gint64 end = g_get_monotonic_time() + ms * 1000;
    while (g_get_monotonic_time() < end) { g_main_context_iteration(NULL, FALSE); g_usleep(2000); }
}

static int s_prediction(void)
{
    SnCanvas *cv = CV();
    gboolean prev = sn_settings()->prediction;
    sn_settings()->prediction = TRUE;
    double x, y, px, py, lx, ly;
    /* steady straight stroke: the guess lies ahead, in the direction of travel, and stays short */
    W(0, 100, 900, &x, &y);
    sn_canvas_test_pen(cv, SN_IN_DOWN, x, y, 0.5, T, TOOL_PEN);
    int ahead = 0, bad = 0;
    double maxlen = 0;
    for (int i = 1; i <= 30; i++) {
        T += 6;
        sn_canvas_test_pen(cv, SN_IN_MOVE, x + 5 * i, y, 0.5, T, TOOL_PEN);
        if (sn_canvas_test_prediction(cv, &px, &py, &lx, &ly)) {
            if (px > lx && fabs(py - ly) < 1) ahead++; else bad++;
            maxlen = MAX(maxlen, hypot(px - lx, py - ly));
        }
    }
    CHECK(ahead > 15 && bad == 0 && maxlen <= 24.5, "straight stroke: prediction ahead of the pen (%d ok, %d wrong, max %.1f px)",
          ahead, bad, maxlen);
    /* pen pauses: the guess disappears within a few frames */
    spin_ms(80);
    CHECK(!sn_canvas_test_prediction(cv, &px, &py, &lx, &ly), "prediction disappears when the pen pauses");
    sn_canvas_test_pen(cv, SN_IN_UP, x + 150, y, 0.5, T, TOOL_PEN);
    /* fast zig-zag: never a guess pointing away from where the pen is heading */
    W(0, 100, 1000, &x, &y);
    sn_canvas_test_pen(cv, SN_IN_DOWN, x, y, 0.5, T, TOOL_PEN);
    double cx = x, dir = 1, ox = x;
    bad = 0;
    int shown = 0;
    for (int i = 1; i <= 60; i++) {
        T += 5;
        if (i % 8 == 0) dir = -dir;
        ox = cx;
        cx += dir * 9;
        sn_canvas_test_pen(cv, SN_IN_MOVE, cx, y + i * 0.5, 0.5, T, TOOL_PEN);
        if (sn_canvas_test_prediction(cv, &px, &py, &lx, &ly)) {
            shown++;
            if ((px - lx) * (cx - ox) < 0) bad++;
        }
    }
    sn_canvas_test_pen(cv, SN_IN_UP, cx, y, 0.5, T, TOOL_PEN);
    CHECK(bad == 0, "zig-zag: no prediction pointing the wrong way (%d shown, %d wrong)", shown, bad);
    sn_settings()->prediction = prev;
    return 0;
}

static int s_touch(void)
{
    SnCanvas *cv = CV();
    double sy0 = sn_canvas_get_scroll_y(cv);
    sn_canvas_test_touch(cv, SN_IN_DOWN, 0, 300, 500, T);
    for (int i = 1; i <= 20; i++) { T += 10; sn_canvas_test_touch(cv, SN_IN_MOVE, 0, 300, 500 - 15 * i, T); }
    T += 200;
    sn_canvas_test_touch(cv, SN_IN_UP, 0, 300, 200, T);
    CHECK(sn_canvas_get_scroll_y(cv) > sy0 + 100, "one-finger drag scrolls (%.0f -> %.0f)", sy0, sn_canvas_get_scroll_y(cv));
    CHECK(n_items(0) + n_items(1) > 0, "finger did not draw with pen-only mode");
    /* palm handling */
    double sy1 = sn_canvas_get_scroll_y(cv);
    /* (1) while the pen hovers, a small touch movement (a resting palm) does not move the page */
    sn_canvas_test_pen_seen(cv, TRUE, 0.1);
    sn_canvas_test_touch_raw(cv, SN_IN_DOWN, 4, 300, 200, T);
    for (int i = 1; i <= 5; i++) { T += 10; sn_canvas_test_touch_raw(cv, SN_IN_MOVE, 4, 300 + 3 * i, 200 + 5 * i, T); }
    CHECK(fabs(sn_canvas_get_scroll_y(cv) - sy1) < 0.5, "a palm resting near the hovering pen does not move the page");
    /* (2) ... and if it does slide and then the pen lands, the page goes back */
    for (int i = 1; i <= 10; i++) { T += 10; sn_canvas_test_touch_raw(cv, SN_IN_MOVE, 4, 315, 225 + 15 * i, T); }
    double sy_palm = sn_canvas_get_scroll_y(cv);
    double px, py;
    W(0, 300, 300, &px, &py);
    T += 10;
    sn_canvas_test_pen(cv, SN_IN_DOWN, px, py, 0.5, T, TOOL_PEN);
    double sy_after = sn_canvas_get_scroll_y(cv);
    sn_canvas_test_pen(cv, SN_IN_UP, px, py, 0.5, T, TOOL_PEN);
    sn_canvas_test_touch_raw(cv, SN_IN_UP, 4, 315, 375, T);
    CHECK(sy_palm < sy1 - 50 && fabs(sy_after - sy1) < 0.5,
          "the pen landing undoes the palm's scroll (%.0f -> %.0f -> %.0f)", sy1, sy_palm, sy_after);
    /* (3) a deliberate swipe with the pen hovering nearby still scrolls */
    sn_canvas_test_pen_seen(cv, TRUE, 0.1);
    sn_canvas_test_touch_raw(cv, SN_IN_DOWN, 5, 300, 200, T);
    for (int i = 1; i <= 12; i++) { T += 10; sn_canvas_test_touch_raw(cv, SN_IN_MOVE, 5, 300, 200 + 15 * i, T); }
    T += 200;
    sn_canvas_test_touch_raw(cv, SN_IN_UP, 5, 300, 380, T);
    CHECK(sn_canvas_get_scroll_y(cv) < sy1 - 50, "a deliberate swipe scrolls even with the pen hovering (%.0f -> %.0f)",
          sy1, sn_canvas_get_scroll_y(cv));
    /* (4) a stale "pen near" state (proximity-out never arrived) never blocks fingers */
    double sy2 = sn_canvas_get_scroll_y(cv);
    sn_canvas_test_pen_seen(cv, TRUE, 3.0);
    sn_canvas_test_touch_raw(cv, SN_IN_DOWN, 6, 300, 400, T);
    for (int i = 1; i <= 10; i++) { T += 10; sn_canvas_test_touch_raw(cv, SN_IN_MOVE, 6, 300, 400 - 15 * i, T); }
    T += 200;
    sn_canvas_test_touch_raw(cv, SN_IN_UP, 6, 300, 250, T);
    CHECK(sn_canvas_get_scroll_y(cv) > sy2 + 50, "finger scrolls when the pen's proximity-out was lost (%.0f -> %.0f)",
          sy2, sn_canvas_get_scroll_y(cv));
    /* (5) after writing a stroke and lifting the pen, a finger scrolls */
    W(0, 150, 500, &px, &py);
    sn_canvas_test_pen(cv, SN_IN_DOWN, px, py, 0.5, T, TOOL_PEN);
    for (int i = 1; i <= 10; i++) { T += 8; sn_canvas_test_pen(cv, SN_IN_MOVE, px + 8 * i, py, 0.5, T, TOOL_PEN); }
    sn_canvas_test_pen(cv, SN_IN_UP, px + 80, py, 0.5, T, TOOL_PEN);
    sn_canvas_test_pen_seen(cv, FALSE, 0.5);
    double sy3 = sn_canvas_get_scroll_y(cv);
    sn_canvas_test_touch_raw(cv, SN_IN_DOWN, 7, 300, 200, T);
    for (int i = 1; i <= 10; i++) { T += 10; sn_canvas_test_touch_raw(cv, SN_IN_MOVE, 7, 300, 200 + 15 * i, T); }
    T += 200;
    sn_canvas_test_touch_raw(cv, SN_IN_UP, 7, 300, 350, T);
    CHECK(sn_canvas_get_scroll_y(cv) < sy3 - 50, "finger scrolls after writing (%.0f -> %.0f)", sy3, sn_canvas_get_scroll_y(cv));
    sn_canvas_test_pen_seen(cv, FALSE, 10.0);
    double z0 = sn_canvas_get_zoom_rel(cv);
    sn_canvas_test_touch(cv, SN_IN_DOWN, 1, 300, 300, T);
    sn_canvas_test_touch(cv, SN_IN_DOWN, 2, 400, 300, T);
    for (int i = 1; i <= 10; i++) {
        T += 10;
        sn_canvas_test_touch(cv, SN_IN_MOVE, 1, 300 - 5 * i, 300, T);
        sn_canvas_test_touch(cv, SN_IN_MOVE, 2, 400 + 5 * i, 300, T);
    }
    sn_canvas_test_touch(cv, SN_IN_UP, 1, 250, 300, T);
    sn_canvas_test_touch(cv, SN_IN_UP, 2, 450, 300, T);
    double z1 = sn_canvas_get_zoom_rel(cv);
    CHECK(fabs(z1 / z0 - 2.0) < 0.05, "two-finger pinch zooms (%.2f -> %.2f)", z0, z1);
    sn_canvas_settle(cv);
    sn_canvas_zoom_fit(cv);
    sn_canvas_settle(cv);
    /* finger drawing when enabled */
    guint c = n_items(0);
    sn_canvas_scroll_to_page(cv, 0);
    sn_settings()->pen_only = FALSE;
    sn_settings()->pen = PEN_BALL;
    double x, y;
    W(0, 100, 700, &x, &y);
    sn_canvas_test_touch(cv, SN_IN_DOWN, 3, x, y, T);
    for (int i = 1; i <= 20; i++) { T += 8; sn_canvas_test_touch(cv, SN_IN_MOVE, 3, x + 10 * i, y + 2 * sin(i), T); }
    sn_canvas_test_touch(cv, SN_IN_UP, 3, x + 200, y, T);
    CHECK(n_items(0) == c + 1, "finger writes when finger-drawing is enabled");
    sn_settings()->pen_only = TRUE;
    return 0;
}

static guint total_before_undo, pages_before_undo;
static int s_undo_all(void)
{
    total_before_undo = note_count_items(NOTE());
    pages_before_undo = NOTE()->pages->len;
    int k = 0;
    while (sn_canvas_can_undo(CV()) && k < 1000) { sn_canvas_undo(CV()); k++; }
    CHECK(note_count_items(NOTE()) == 0 && NOTE()->pages->len == 1, "undo all (%d steps) returns to empty note", k);
    int j = 0;
    while (sn_canvas_can_redo(CV()) && j < 1000) { sn_canvas_redo(CV()); j++; }
    CHECK(note_count_items(NOTE()) == total_before_undo && NOTE()->pages->len == pages_before_undo,
          "redo all (%d steps) restores everything (%u items, %u pages)", j, note_count_items(NOTE()), NOTE()->pages->len);
    return 0;
}

static int s_snap_after_redo(void) { sn_canvas_scroll_to_page(CV(), 0); return 0; }
static int s_snap_after_redo2(void) { snap("10_after_undo_redo.png"); return 0; }

/* ---------------- real-time drawing benchmark: samples arrive at 240 Hz while frames render */
static int bench_phase = 0, bench_i = 0, bench_n = 0;
static guint bench_id;
static double bench_zoom;

static gboolean bench_tick(gpointer d)
{
    (void)d;
    SnCanvas *cv = CV();
    double t = (double)bench_i / bench_n * 7 * 2 * M_PI;
    int Wd = gtk_widget_get_width(GTK_WIDGET(cv)), Hd = gtk_widget_get_height(GTK_WIDGET(cv));
    double x = Wd * (0.08 + 0.84 * bench_i / bench_n) - 30 * sin(t), y = Hd * 0.5 + 34 * cos(t) + Hd * 0.25 * sin(bench_i * 0.006);
    T += 4;
    double p = 0.3 + 0.6 * fabs(sin(t * 0.5));
    if (bench_i == 0) sn_canvas_test_pen(cv, SN_IN_DOWN, x, y, p, T, TOOL_PEN);
    else sn_canvas_test_pen(cv, SN_IN_MOVE, x, y, p, T, TOOL_PEN);
    bench_i++;
    if (bench_i >= bench_n) {
        sn_canvas_test_pen(cv, SN_IN_UP, x, y, 0, T, TOOL_PEN);
        bench_id = 0;
        bench_phase = 2;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static int bench(double zoom, const char *label)
{
    SnCanvas *cv = CV();
    if (bench_phase == 0) {
        sn_canvas_zoom_fit(cv);
        if (zoom != 1.0) sn_canvas_zoom_by(cv, zoom);
        sn_canvas_settle(cv);
        sn_canvas_scroll_to_page(cv, 0);
        show_local(0, 380);
        bench_zoom = zoom; (void)bench_zoom;
        bench_phase = 1;
        return 1;
    }
    if (bench_phase == 1) {
        if (!bench_id && bench_i == 0) {
            sn_settings()->pen = PEN_FOUNTAIN;
            sn_settings()->pens[PEN_FOUNTAIN].color = 0xFF1E5EFF;
            sn_canvas_reset_stats(cv);
            bench_n = 480; /* 2 seconds at 240 Hz */
            bench_id = g_timeout_add(4, bench_tick, NULL);
        }
        return 1;
    }
    SnCanvasStats st;
    sn_canvas_get_stats(cv, &st);
    INFO("[%s] %u samples, %u frames painted; per-sample processing avg %.1f µs (max %.1f µs); "
         "frame build avg %.2f ms (max %.2f ms); input→frame avg %.2f ms; tiles cached %u",
         label, bench_n, st.frames, st.sample_us_avg, st.sample_us_max, st.snap_ms_avg, st.snap_ms_max,
         st.input_to_snap_ms_avg, st.tiles);
    CHECK(st.frames > 10, "[%s] canvas kept painting while ink streamed in (%u frames)", label, st.frames);
    CHECK(st.sample_us_avg < 2000, "[%s] pen sample processing is fast (%.1f µs avg)", label, st.sample_us_avg);
    bench_phase = 3;
    return 1;
}

static int bench_snap(const char *label)
{
    char *name = g_strdup_printf("11_bench_%s.png", label);
    snap(name);
    g_free(name);
    sn_canvas_undo(CV());
    bench_phase = 0; bench_i = 0;
    return 0;
}


static int s_bench1(void) { return bench_phase == 3 ? bench_snap("zoom100") : bench(1.0, "zoom100"); }
static int s_bench3(void) { return bench_phase == 3 ? bench_snap("zoom300") : bench(3.0, "zoom300"); }

static int s_bench_done(void)
{
    sn_canvas_zoom_fit(CV());
    sn_canvas_settle(CV());
    return 0;
}

static char *saved_id;
static guint saved_items, saved_pages, saved_npts0;
static float saved_x0;
static int s_save_reload(void)
{
    Note *n = NOTE();
    saved_id = g_strdup(n->id);
    saved_items = note_count_items(n);
    saved_pages = n->pages->len;
    Item *s0 = PAGE(0)->items->pdata[0];
    saved_npts0 = s0->npts;
    saved_x0 = s0->pts[s0->npts / 2].x;
    g_free(n->title);
    n->title = g_strdup("自测笔记 Self-test");
    gboolean ok = note_save(n, NULL);
    CHECK(ok, "note saved");
    char *p = note_path(n->id);
    GError *e = NULL;
    Note *m = note_load(p, &e);
    CHECK(m != NULL, "note reloads from disk%s%s", e ? ": " : "", e ? e->message : "");
    if (m) {
        Item *t0 = ((Page *)m->pages->pdata[0])->items->pdata[0];
        CHECK(note_count_items(m) == saved_items && m->pages->len == saved_pages && t0->npts == saved_npts0 &&
              t0->pts[t0->npts / 2].x == saved_x0 && !strcmp(m->title, "自测笔记 Self-test"),
              "reloaded note is identical (%u items, %u pages)", note_count_items(m), m->pages->len);
        Item *img = NULL;
        for (guint i = 0; i < ((Page *)m->pages->pdata[0])->items->len; i++) {
            Item *it = ((Page *)m->pages->pdata[0])->items->pdata[i];
            if (it->type == ITEM_IMAGE) img = it;
        }
        CHECK(img && img->png && g_bytes_get_size(img->png) > 100, "embedded image survives save/load");
        note_free(m);
    }
    g_clear_error(&e);
    /* truncated file must be rejected, not crash */
    gchar *data; gsize len;
    if (g_file_get_contents(p, &data, &len, NULL)) {
        char *bad = g_build_filename(sn_notes_dir(), "broken.snote", NULL);
        g_file_set_contents(bad, data, (gssize)(len / 2), NULL);
        Note *b = note_load(bad, NULL);
        CHECK(b == NULL, "truncated/corrupt note file is detected");
        g_unlink(bad);
        g_free(bad);
        g_free(data);
    }
    g_free(p);
    return 0;
}

static int s_export(void)
{
    char *pdf = g_build_filename(OUT, "export.pdf", NULL), *png = g_build_filename(OUT, "export_page1.png", NULL);
    GError *e = NULL;
    CHECK(sn_export_pdf(NOTE(), pdf, &e), "export to PDF");
    GStatBuf st;
    CHECK(g_stat(pdf, &st) == 0 && st.st_size > 2000, "PDF file written (%ld bytes)", (long)st.st_size);
    CHECK(sn_export_png(NOTE(), 0, png, 2.0, &e), "export page as PNG");
    g_clear_error(&e);
    g_free(pdf); g_free(png);
    return 0;
}

static int s_close(void)
{
    sn_app_close_editor();
    return 0;
}

static int s_library(void)
{
    if (sn_app_editor_visible()) return 1;
    CHECK(sn_library_count(sn_app()->lib) == 1, "library lists the note");
    char *tp = note_thumb_path(saved_id);
    CHECK(g_file_test(tp, G_FILE_TEST_EXISTS), "thumbnail generated");
    g_free(tp);
    snap("12_library.png");
    return 0;
}

static int s_import(void)
{
    char *pdf = g_build_filename(OUT, "export.pdf", NULL);
    sn_library_import_pdf_path(sn_app()->lib, pdf);
    g_free(pdf);
    CHECK(NOTE() && NOTE()->pages->len == 2 && PAGE(0)->pdf_page == 0, "PDF imported as a note with PDF page backgrounds");
    return 0;
}

static int s_annotate(void)
{
    if (!gtk_widget_get_mapped(GTK_WIDGET(CV()))) return 1;
    sn_settings()->pen = PEN_HIGHLIGHT;
    line_local(0, 50, 742, 400, 742, 60, TOOL_PEN);
    sn_settings()->pen = PEN_BALL;
    sn_settings()->pens[PEN_BALL].color = 0xFFE53935;
    loops(0, 420, 700, 120, 10, TOOL_PEN);
    CHECK(n_items(0) == 2, "annotations added over the PDF page");
    return 0;
}

static int s_show_pdf(void) { show_local(0, 640); return 0; }
static int s_snap_pdf(void) { snap("13_pdf_annotate.png"); sn_app_close_editor(); return 0; }

static int s_library2(void)
{
    if (sn_app_editor_visible()) return 1;
    CHECK(sn_library_count(sn_app()->lib) == 2, "library lists 2 notes");
    CHECK(gtk_widget_is_sensitive(sn_library_test_new_folder_button(sn_app()->lib)),
          "library buttons still usable after returning from the editor");
    GtkWidget *page = sn_library_page(sn_app()->lib);
    gtk_widget_activate_action(page, "lib.fav", "s", saved_id);
    gtk_widget_activate_action(page, "lib.trash", "s", saved_id);
    CHECK(sn_library_count(sn_app()->lib) == 1, "move to recycle bin");
    gtk_widget_activate_action(page, "lib.restore", "s", saved_id);
    CHECK(sn_library_count(sn_app()->lib) == 2, "restore from recycle bin");
    char *p = note_path(saved_id);
    Note *h = note_load_header(p);
    CHECK(h && h->fav && !h->trashed, "favourite flag stored");
    if (h) note_free(h);
    g_free(p);
    return 0;
}

static int s_snap_lib2(void) { snap("14_library_2notes.png"); return 0; }

static int s_reopen(void)
{
    /* open the saved note again through the UI path and check it renders */
    char *p = note_path(saved_id);
    Note *n = note_load(p, NULL);
    g_free(p);
    CHECK(n != NULL, "re-open saved note");
    if (n) sn_app_open_note(n, NULL);
    return 0;
}

static int s_reopen_snap(void)
{
    if (!gtk_widget_get_mapped(GTK_WIDGET(CV()))) return 1;
    snap("15_reopened.png");
    CHECK(note_count_items(NOTE()) == saved_items, "re-opened note has all %u items", saved_items);
    GtkWidget *ub = sn_editor_test_undo_button(sn_app()->ed);
    line_local(0, 60, 700, 300, 700, 30, TOOL_PEN);
    CHECK(gtk_widget_is_sensitive(ub), "undo button usable in a re-opened note");
    sn_canvas_undo(CV());
    CHECK(note_count_items(NOTE()) == saved_items && !gtk_widget_is_sensitive(ub), "undo in re-opened note");
    sn_app_close_editor();
    return 0;
}

typedef int (*StepFn)(void);
static StepFn steps[] = {
    s_wait_map, s_new_note, s_pens, s_snap_pens, s_shapes, s_show_shapes, s_snap_shapes, s_eraser, s_snap_eraser,
    s_lasso, s_show_lasso, s_snap_lasso, s_lasso_ops, s_text, s_text2, s_show_text, s_snap_text, s_image, s_snap_image, s_pages, s_snap_pages, s_dots, s_snap_dots,
    s_zoom, s_snap_zoom, s_prediction, s_touch, s_undo_all, s_snap_after_redo, s_snap_after_redo2,
    s_bench1, s_bench3, s_bench_done, s_save_reload, s_export, s_close, s_library, s_import, s_annotate,
    s_show_pdf, s_snap_pdf, s_library2, s_snap_lib2, s_reopen, s_reopen_snap,
};

static void finish(void)
{
    g_string_append_printf(rep, "\nRESULT: %d passed, %d failed (%.1f s)\n", passes, fails,
                           (g_get_monotonic_time() - t_start) / 1e6);
    char *p = g_build_filename(OUT, "report.txt", NULL);
    g_file_set_contents(p, rep->str, -1, NULL);
    g_free(p);
    g_print("\nRESULT: %d passed, %d failed\n", passes, fails);
    result = fails ? 1 : 0;
    g_application_quit(G_APPLICATION(sn_app()->app));
}

static gboolean run_step(gpointer d)
{
    (void)d;
    if (g_get_monotonic_time() - t_start > 240 * G_USEC_PER_SEC) {
        CHECK(FALSE, "self-test timed out at step %d", step_i);
        finish();
        return G_SOURCE_REMOVE;
    }
    if (step_i >= (int)G_N_ELEMENTS(steps)) { finish(); return G_SOURCE_REMOVE; }
    int r = steps[step_i]();
    if (r == 0) step_i++;
    g_timeout_add(r == 0 ? 300 : 60, run_step, NULL);
    return G_SOURCE_REMOVE;
}

void sn_selftest_start(const char *outdir)
{
    OUT = g_strdup(outdir);
    rep = g_string_new("SurfaceNote self-test\n");
    const char *be = g_getenv("GDK_BACKEND");
    GdkDisplay *disp = gdk_display_get_default();
    g_string_append_printf(rep, "GTK %u.%u.%u, libadwaita %u.%u.%u, display %s (%s), GDK_BACKEND=%s\n\n",
                           gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version(),
                           adw_get_major_version(), adw_get_minor_version(), adw_get_micro_version(),
                           G_OBJECT_TYPE_NAME(disp), gdk_display_get_name(disp), be ? be : "(auto)");
    t_start = g_get_monotonic_time();
    g_timeout_add(500, run_step, NULL);
}
