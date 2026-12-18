/* SurfaceNote - note editor page */
#include "editor.h"
#include "compat.h"
#include "app.h"
#include "render.h"
#include "settings.h"
#include "widgets.h"
#include <math.h>
#include <string.h>

static const guint32 bg_colors[6] = { 0xFFFFFFFF, 0xFFFFF8E1, 0xFFF1F3F4, 0xFFE8F5E9, 0xFFE3F2FD, 0xFF2B2B2B };
static const char *tpl_names[TPL_N] = { "空白", "横线", "方格", "点阵" };

struct _SnEditor {
    GtkWindow *win;
    GtkWidget *page, *tview, *header, *title, *canvas, *toast;
    GtkWidget *tool_btn[TOOL_N], *pen_img;
    GtkWidget *pop[TOOL_N];
    GtkWidget *pen_name, *pen_size, *pen_pressure, *pen_preview, *floatbar, *pen_strip, *text_strip;
    GtkCssProvider *pen_css;
    guint32 pen_css_color;
    GtkWidget *recent_btn[6], *recent_sw[6];
    GtkWidget *shape_btn, *finger_btn, *fs_btn, *undo_btn, *redo_btn;
    GtkWidget *er_mode[2], *er_size, *tx_size;
    GtkWidget *tpl_btn[TPL_N], *bg_sw[6], *all_pages;
    GSimpleActionGroup *actions;
    Note *note;
    gboolean dirty, syncing;
    guint save_id;
    gint64 last_thumb;
};

static void sync_tools(SnEditor *ed);

void sn_editor_toast(SnEditor *ed, const char *msg)
{
    adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(ed->toast), adw_toast_new(msg));
}

/* ------------------------------------------------------------ saving */
gboolean sn_editor_save(SnEditor *ed)
{
    if (!ed->note) return TRUE;
    if (ed->save_id) { g_source_remove(ed->save_id); ed->save_id = 0; }
    if (!ed->dirty) return TRUE;
    GError *e = NULL;
    ed->note->modified = g_get_real_time() / 1000000;
    if (!note_save(ed->note, &e)) {
        char *m = g_strdup_printf("保存失败：%s", e ? e->message : "未知错误");
        sn_editor_toast(ed, m);
        g_free(m);
        g_clear_error(&e);
        return FALSE;
    }
    ed->dirty = FALSE;
    gint64 now = g_get_monotonic_time();
    if (now - ed->last_thumb > 20 * G_USEC_PER_SEC) {
        sn_write_thumbnail(ed->note);
        ed->last_thumb = now;
    }
    return TRUE;
}

static gboolean autosave_cb(gpointer d)
{
    SnEditor *ed = d;
    ed->save_id = 0;
    if (sn_canvas_busy(SN_CANVAS(ed->canvas))) {
        ed->save_id = g_timeout_add(600, autosave_cb, ed);
        return G_SOURCE_REMOVE;
    }
    sn_editor_save(ed);
    return G_SOURCE_REMOVE;
}

static void mark_dirty(SnEditor *ed)
{
    ed->dirty = TRUE;
    if (ed->save_id) g_source_remove(ed->save_id);
    ed->save_id = g_timeout_add(1500, autosave_cb, ed);
}

static void on_modified(SnCanvas *cv, SnEditor *ed) { (void)cv; mark_dirty(ed); }

static void on_history(SnCanvas *cv, SnEditor *ed)
{
    gtk_widget_set_sensitive(ed->undo_btn, sn_canvas_can_undo(cv));
    gtk_widget_set_sensitive(ed->redo_btn, sn_canvas_can_redo(cv));
}

/* ------------------------------------------------------------- title */
static void title_editing(GObject *o, GParamSpec *ps, SnEditor *ed)
{
    (void)ps;
    if (!ed->note || gtk_editable_label_get_editing(GTK_EDITABLE_LABEL(o))) return;
    const char *t = gtk_editable_get_text(GTK_EDITABLE(o));
    if (g_strcmp0(t, ed->note->title) != 0) {
        g_free(ed->note->title);
        ed->note->title = g_strdup(t);
        mark_dirty(ed);
    }
}

/* ------------------------------------------------------- pen preview */
/* a sample stroke with the current pen, size, colour and pressure curve inside the box (x0,y0,w,h) */
static void draw_sample(cairo_t *cr, double x0, double y0, double w, double h, double scale, double maxw)
{
    SnSettings *s = sn_settings();
    PenType pen = s->pen;
    double base = sn_pen_base_width(pen, s->pens[pen].size);
    int n = 70;
    Item *it = item_new(ITEM_STROKE);
    it->pts = g_new(SPoint, n);
    it->npts = n;
    double prev = 0;
    for (int i = 0; i < n; i++) {
        double t = (double)i / (n - 1);
        double x = x0 + t * w, y = y0 + h / 2.0 + sin(t * 2 * M_PI * 1.1) * h * 0.30;
        double p = 0.25 + 0.75 * sin(t * M_PI);
        double ang = atan2(cos(t * 2 * M_PI * 1.1), 1);
        double wd;
        if (pen == PEN_CALLI) {
            double f = pow(p, 0.65);
            wd = 2.0 * base * (0.15 + 0.85 * fabs(sin(ang - M_PI / 4))) * (1.0 - 0.3 * s->pressure + 0.6 * s->pressure * f);
        } else wd = base * sn_pen_pressure_factor(pen, p, s->pressure);
        wd = MIN(wd * scale, maxw);
        if (i && pen == PEN_CALLI) wd = prev * 0.5 + wd * 0.5;
        prev = wd;
        it->pts[i] = (SPoint){ (float)x, (float)y, (float)wd };
    }
    guint32 c = s->pens[pen].color;
    it->color = (c & 0xFFFFFFu) | ((guint32)lround(sn_pen_opacity(pen) * 255) << 24);
    sn_render_item(cr, it, 1.0, NULL);
    item_unref(it);
}

/* --------------------------------------------------- pen rack (Samsung-Notes-style pen picker) */
#define RACK_H 124.0
#define RACK_TIP 40.0      /* height of the tip part of a pen */
#define RACK_RAISE 16.0    /* the chosen pen stands taller */

static void silver(cairo_t *cr, double cx, double hw)
{
    cairo_pattern_t *g = cairo_pattern_create_linear(cx - hw, 0, cx + hw, 0);
    cairo_pattern_add_color_stop_rgb(g, 0.0, 0.56, 0.57, 0.60);
    cairo_pattern_add_color_stop_rgb(g, 0.42, 0.95, 0.95, 0.96);
    cairo_pattern_add_color_stop_rgb(g, 1.0, 0.50, 0.51, 0.54);
    cairo_set_source(cr, g);
    cairo_pattern_destroy(g);
}

static void dark_body(cairo_t *cr, double cx, double hw)
{
    cairo_pattern_t *g = cairo_pattern_create_linear(cx - hw, 0, cx + hw, 0);
    cairo_pattern_add_color_stop_rgb(g, 0.0, 0.13, 0.13, 0.14);
    cairo_pattern_add_color_stop_rgb(g, 0.40, 0.33, 0.33, 0.35);
    cairo_pattern_add_color_stop_rgb(g, 1.0, 0.10, 0.10, 0.11);
    cairo_set_source(cr, g);
    cairo_pattern_destroy(g);
}

static void draw_rack_pen(cairo_t *cr, PenType p, double cx, double top, double bottom, guint32 ink)
{
    double hw = p == PEN_HIGHLIGHT ? 13 : 11, bt = top + RACK_TIP;
    /* body */
    cairo_rectangle(cr, cx - hw, bt, 2 * hw, bottom - bt);
    dark_body(cr, cx, hw);
    cairo_fill(cr);
    double t = top;
    switch (p) {
    case PEN_BALL:
        cairo_move_to(cr, cx - 10, bt); cairo_line_to(cr, cx - 3, t + 6); cairo_line_to(cr, cx + 3, t + 6); cairo_line_to(cr, cx + 10, bt);
        cairo_close_path(cr); silver(cr, cx, 10); cairo_fill(cr);
        cairo_rectangle(cr, cx - 10, bt - 4, 20, 4); cairo_set_source_rgb(cr, 0.70, 0.71, 0.74); cairo_fill(cr);
        cairo_arc(cr, cx, t + 5, 2.3, 0, 2 * M_PI); cairo_set_source_rgb(cr, 0.2, 0.2, 0.22); cairo_fill(cr);
        break;
    case PEN_FOUNTAIN:
        cairo_move_to(cr, cx - 10, bt);
        cairo_curve_to(cr, cx - 10, t + 22, cx - 3, t + 8, cx, t);
        cairo_curve_to(cr, cx + 3, t + 8, cx + 10, t + 22, cx + 10, bt);
        cairo_close_path(cr); silver(cr, cx, 10); cairo_fill(cr);
        cairo_move_to(cr, cx, t + 3); cairo_line_to(cr, cx, t + 24);
        cairo_set_source_rgba(cr, 0.15, 0.15, 0.17, 0.9); cairo_set_line_width(cr, 1.1); cairo_stroke(cr);
        cairo_arc(cr, cx, t + 25.5, 1.8, 0, 2 * M_PI); cairo_fill(cr);
        cairo_rectangle(cr, cx - 11, bt - 3, 22, 3); cairo_set_source_rgb(cr, 0.78, 0.79, 0.82); cairo_fill(cr);
        break;
    case PEN_PENCIL:
        cairo_move_to(cr, cx - 11, bt); cairo_line_to(cr, cx - 3.6, t + 13); cairo_line_to(cr, cx + 3.6, t + 13); cairo_line_to(cr, cx + 11, bt);
        cairo_close_path(cr); cairo_set_source_rgb(cr, 0.96, 0.84, 0.66); cairo_fill(cr);
        cairo_move_to(cr, cx - 3.6, t + 13); cairo_line_to(cr, cx, t + 1); cairo_line_to(cr, cx + 3.6, t + 13);
        cairo_close_path(cr); cairo_set_source_rgb(cr, 0.22, 0.22, 0.24); cairo_fill(cr);
        break;
    case PEN_BRUSH:
        cairo_rectangle(cr, cx - 9, bt - 7, 18, 7); silver(cr, cx, 9); cairo_fill(cr);
        cairo_move_to(cr, cx - 8, bt - 7);
        cairo_curve_to(cr, cx - 9, t + 16, cx - 2, t + 6, cx + 1, t);
        cairo_curve_to(cr, cx + 4, t + 10, cx + 9, t + 18, cx + 8, bt - 7);
        cairo_close_path(cr); cairo_set_source_rgb(cr, 0.12, 0.12, 0.13); cairo_fill(cr);
        break;
    case PEN_CALLI:
        cairo_move_to(cr, cx - 10, bt); cairo_line_to(cr, cx - 7, t + 9); cairo_line_to(cr, cx + 7, t + 1); cairo_line_to(cr, cx + 10, bt);
        cairo_close_path(cr); silver(cr, cx, 10); cairo_fill(cr);
        cairo_move_to(cr, cx, t + 6); cairo_line_to(cr, cx, t + 26);
        cairo_set_source_rgba(cr, 0.15, 0.15, 0.17, 0.9); cairo_set_line_width(cr, 1.1); cairo_stroke(cr);
        break;
    case PEN_HIGHLIGHT:
    default:
        cairo_rectangle(cr, cx - 12, bt - 10, 24, 10); cairo_set_source_rgb(cr, 0.80, 0.81, 0.84); cairo_fill(cr);
        cairo_move_to(cr, cx - 8, bt - 10); cairo_line_to(cr, cx - 8, t + 14); cairo_line_to(cr, cx + 8, t + 5); cairo_line_to(cr, cx + 8, bt - 10);
        cairo_close_path(cr);
        cairo_set_source_rgb(cr, ((ink >> 16) & 255) / 255.0, ((ink >> 8) & 255) / 255.0, (ink & 255) / 255.0);
        cairo_fill(cr);
        break;
    }
}

static void rack_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer d)
{
    (void)a; (void)d;
    SnSettings *s = sn_settings();
    double cw = (double)w / PEN_N;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < PEN_N; i++) {
            gboolean sel = (int)s->pen == i;
            if (sel != (pass == 1)) continue;
            double cx = (i + 0.5) * cw, top = h - RACK_TIP - 40 - (sel ? RACK_RAISE : 0);
            draw_rack_pen(cr, (PenType)i, cx, top, h, s->pens[i].color);
        }
    /* the chosen pen writes a little squiggle above its tip, in its colour */
    double cx = ((int)s->pen + 0.5) * cw, top = h - RACK_TIP - 40 - RACK_RAISE;
    double sw = MIN(76, w - cx - 4);
    draw_sample(cr, cx - 2, 4, MAX(sw, 30), top - 8, 1.0, 9);
}

static void rack_released(GtkGestureClick *g, int n, double x, double y, SnEditor *ed)
{
    (void)n; (void)y;
    int w = gtk_widget_get_width(ed->pen_preview);
    if (w <= 0) return;
    int i = (int)(x / ((double)w / PEN_N));
    if (i < 0 || i >= PEN_N) return;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    sn_settings()->pen = (PenType)i;
    sync_tools(ed);
}

static gboolean rack_tooltip(GtkWidget *wdg, int x, int y, gboolean kb, GtkTooltip *tip, gpointer d)
{
    (void)y; (void)kb; (void)d;
    int w = gtk_widget_get_width(wdg);
    int i = w > 0 ? (int)(x / ((double)w / PEN_N)) : -1;
    if (i < 0 || i >= PEN_N) return FALSE;
    gtk_tooltip_set_text(tip, sn_pen_name((PenType)i));
    return TRUE;
}

/* ---------------------------------------------------------- tools */
static void set_tool(SnEditor *ed, ToolKind t)
{
    SnSettings *s = sn_settings();
    if (s->tool == t) return;
    s->tool = t;
    sn_canvas_tool_changed(SN_CANVAS(ed->canvas));
    sync_tools(ed);
}

static void tool_clicked(GtkButton *b, SnEditor *ed)
{
    if (ed->syncing) return;
    ToolKind t = (ToolKind)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sn-tool"));
    if (sn_settings()->tool == t) {
        if (ed->pop[t]) gtk_popover_popup(GTK_POPOVER(ed->pop[t]));
    } else set_tool(ed, t);
    sync_tools(ed);
}

static guint32 current_color(void)
{
    SnSettings *s = sn_settings();
    return s->tool == TOOL_TEXT ? s->text_color : s->pens[s->pen].color;
}

static void apply_color(SnEditor *ed, guint32 c)
{
    SnSettings *s = sn_settings();
    if (s->tool == TOOL_TEXT) s->text_color = c;
    else {
        s->pens[s->pen].color = c;
        if (s->tool != TOOL_PEN) set_tool(ed, TOOL_PEN);
    }
    sn_settings_push_recent(c);
    sync_tools(ed);
    gtk_widget_queue_draw(ed->pen_preview);
}

static void palette_chosen(guint32 c, gpointer d) { apply_color(d, c); }

static void recent_clicked(GtkButton *b, SnEditor *ed)
{
    int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sn-idx"));
    SnSettings *s = sn_settings();
    guint32 c = s->recent[i];
    if (s->tool == TOOL_TEXT) s->text_color = c;
    else {
        s->pens[s->pen].color = c;
        if (s->tool != TOOL_PEN) set_tool(ed, TOOL_PEN);
    }
    sync_tools(ed);
}

static guint32 strip_current(gpointer d) { (void)d; return current_color(); }

static void pen_size_step(GtkButton *b, SnEditor *ed)
{
    double step = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sn-step")) * 0.5;
    gtk_range_set_value(GTK_RANGE(ed->pen_size), gtk_range_get_value(GTK_RANGE(ed->pen_size)) + step);
}

static void pen_size_changed(GtkRange *r, SnEditor *ed)
{
    if (ed->syncing) return;
    SnSettings *s = sn_settings();
    s->pens[s->pen].size = gtk_range_get_value(r);
    gtk_widget_queue_draw(ed->pen_preview);
}

static void pen_pressure_changed(GtkRange *r, SnEditor *ed)
{
    if (ed->syncing) return;
    sn_settings()->pressure = gtk_range_get_value(r) / 100.0;
    gtk_widget_queue_draw(ed->pen_preview);
}

static void er_mode_clicked(GtkButton *b, SnEditor *ed)
{
    if (ed->syncing) return;
    sn_settings()->eraser_stroke_mode = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sn-mode"));
    sync_tools(ed);
}

static void er_size_changed(GtkRange *r, SnEditor *ed)
{
    if (ed->syncing) return;
    sn_settings()->eraser_size = gtk_range_get_value(r);
    sn_canvas_tool_changed(SN_CANVAS(ed->canvas));
}

static void tx_size_changed(GtkRange *r, SnEditor *ed)
{
    if (ed->syncing) return;
    sn_settings()->text_size = gtk_range_get_value(r);
}

static void clear_page_clicked(GtkButton *b, SnEditor *ed)
{
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    sn_canvas_clear_page(SN_CANVAS(ed->canvas));
    sn_editor_toast(ed, "已清空当前页（可撤销）");
}

static void select_all_clicked(GtkButton *b, SnEditor *ed)
{
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    sn_canvas_select_all(SN_CANVAS(ed->canvas));
}

static void toggle_shape(GtkToggleButton *b, SnEditor *ed)
{
    if (ed->syncing) return;
    sn_settings()->shape_mode = gtk_toggle_button_get_active(b);
    sn_editor_toast(ed, sn_settings()->shape_mode ? "自动形状：开（画圆/矩形/三角形/直线会自动规整）" : "自动形状：关");
}

static void toggle_finger(GtkToggleButton *b, SnEditor *ed)
{
    if (ed->syncing) return;
    sn_settings()->pen_only = !gtk_toggle_button_get_active(b);
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(ed->actions), "pen-only");
    if (a) g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(sn_settings()->pen_only));
    sn_editor_toast(ed, sn_settings()->pen_only ? "手指：滚动/缩放（仅触控笔书写）" : "手指：可以书写（双指滚动/缩放）");
}

static void toggle_fullscreen(GtkToggleButton *b, SnEditor *ed)
{
    if (ed->syncing) return;
    if (gtk_toggle_button_get_active(b)) gtk_window_fullscreen(ed->win);
    else gtk_window_unfullscreen(ed->win);
}

static void win_fullscreened(GObject *o, GParamSpec *p, SnEditor *ed)
{
    (void)p;
    gboolean fs = gtk_window_is_fullscreen(GTK_WINDOW(o));
    gtk_widget_set_visible(ed->header, !fs);
    ed->syncing = TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->fs_btn), fs);
    ed->syncing = FALSE;
}

/* ------------------------------------------------------- page popover */
static void tpl_clicked(GtkButton *b, SnEditor *ed)
{
    if (ed->syncing) return;
    int t = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sn-tpl"));
    gboolean all = gtk_check_button_get_active(GTK_CHECK_BUTTON(ed->all_pages));
    sn_canvas_set_page_style(SN_CANVAS(ed->canvas), t, -1, all);
    sn_settings()->default_tpl = (Template)t;
    sync_tools(ed);
}

static void bg_clicked(GtkButton *b, SnEditor *ed)
{
    int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "sn-bg"));
    gboolean all = gtk_check_button_get_active(GTK_CHECK_BUTTON(ed->all_pages));
    sn_canvas_set_page_style(SN_CANVAS(ed->canvas), -1, bg_colors[i], all);
    sn_settings()->default_bg = bg_colors[i];
    sync_tools(ed);
}

static void page_add_clicked(GtkButton *b, SnEditor *ed)
{
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    sn_canvas_add_page(SN_CANVAS(ed->canvas), -1);
}

static void page_del_clicked(GtkButton *b, SnEditor *ed)
{
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    if (sn_canvas_delete_page(SN_CANVAS(ed->canvas))) sn_editor_toast(ed, "已删除页面（可撤销）");
    else sn_editor_toast(ed, "至少需要保留一页");
}

static void page_pop_show(GtkPopover *p, SnEditor *ed) { (void)p; sync_tools(ed); }

/* -------------------------------------------------------------- sync */
static void sync_tools(SnEditor *ed)
{
    SnSettings *s = sn_settings();
    ed->syncing = TRUE;
    for (int i = 0; i < TOOL_N; i++)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->tool_btn[i]), (int)s->tool == i);
    gtk_image_set_from_icon_name(GTK_IMAGE(ed->pen_img), sn_pen_icon(s->pen));
    guint32 pc = s->pens[s->pen].color & 0xFFFFFF;
    if (pc != ed->pen_css_color) {
        double lum = (0.2126 * ((pc >> 16) & 255) + 0.7152 * ((pc >> 8) & 255) + 0.0722 * (pc & 255)) / 255.0;
        char css[160];
        if (lum > 0.70) g_snprintf(css, sizeof css, ".sn-pen-tool image { color: inherit; }");
        else g_snprintf(css, sizeof css, ".sn-pen-tool image, .sn-pen-tool:checked image { color: #%06X; }", pc);
        sn_css_load(ed->pen_css, css);
        ed->pen_css_color = pc;
    }
    gtk_label_set_text(GTK_LABEL(ed->pen_name), sn_pen_name(s->pen));
    gtk_widget_queue_draw(ed->pen_strip);
    gtk_widget_queue_draw(ed->text_strip);
    gtk_range_set_value(GTK_RANGE(ed->pen_size), s->pens[s->pen].size);
    gtk_range_set_value(GTK_RANGE(ed->pen_pressure), s->pressure * 100);
    gtk_widget_set_sensitive(ed->pen_pressure, s->pen != PEN_HIGHLIGHT);
    guint32 cur = current_color();
    for (int i = 0; i < 6; i++) {
        sn_swatch_set_color(ed->recent_sw[i], s->recent[i]);
        sn_swatch_set_selected(ed->recent_sw[i], (s->recent[i] & 0xFFFFFF) == (cur & 0xFFFFFF));
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->er_mode[0]), s->eraser_stroke_mode == 0);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->er_mode[1]), s->eraser_stroke_mode == 1);
    gtk_range_set_value(GTK_RANGE(ed->er_size), s->eraser_size);
    gtk_range_set_value(GTK_RANGE(ed->tx_size), s->text_size);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->shape_btn), s->shape_mode);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->finger_btn), !s->pen_only);
    if (ed->note) {
        int cp = sn_canvas_current_page(SN_CANVAS(ed->canvas));
        Page *p = ed->note->pages->pdata[MIN(cp, (int)ed->note->pages->len - 1)];
        for (int i = 0; i < TPL_N; i++) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ed->tpl_btn[i]), (int)p->tpl == i);
        for (int i = 0; i < 6; i++) sn_swatch_set_selected(ed->bg_sw[i], (p->bg | 0xFF000000u) == bg_colors[i]);
    }
    ed->syncing = FALSE;
    gtk_widget_queue_draw(ed->pen_preview);
}

void sn_editor_sync_tools(SnEditor *ed) { sync_tools(ed); }

/* ------------------------------------------------------------ actions */
static void act_undo(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; sn_canvas_undo(SN_CANVAS(((SnEditor *)d)->canvas)); }
static void act_redo(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; sn_canvas_redo(SN_CANVAS(((SnEditor *)d)->canvas)); }
static void act_paste(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; sn_canvas_paste(SN_CANVAS(((SnEditor *)d)->canvas)); }
static void act_zoom_fit(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; sn_canvas_zoom_fit(SN_CANVAS(((SnEditor *)d)->canvas)); }

static void export_pdf_done(GFile *f, gpointer d)
{
    SnEditor *ed = d;
    if (!f || !ed->note) return;
    char *path = g_file_get_path(f);
    GError *e = NULL;
    if (path && sn_export_pdf(ed->note, path, &e)) sn_editor_toast(ed, "已导出 PDF");
    else {
        char *m = g_strdup_printf("导出失败：%s", e ? e->message : "无法写入");
        sn_editor_toast(ed, m);
        g_free(m);
    }
    g_clear_error(&e);
    g_free(path);
}

static void export_png_done(GFile *f, gpointer d)
{
    SnEditor *ed = d;
    if (!f || !ed->note) return;
    char *path = g_file_get_path(f);
    GError *e = NULL;
    if (path && sn_export_png(ed->note, sn_canvas_current_page(SN_CANVAS(ed->canvas)), path, 2.5, &e))
        sn_editor_toast(ed, "已导出图片");
    else sn_editor_toast(ed, "导出图片失败");
    g_clear_error(&e);
    g_free(path);
}

static char *safe_title(Note *n, const char *ext)
{
    char *t = g_strdup(n->title && *n->title ? n->title : "笔记");
    g_strdelimit(t, "/\\:*?\"<>|", '_');
    char *r = g_strconcat(t, ext, NULL);
    g_free(t);
    return r;
}

static void act_export_pdf(GSimpleAction *a, GVariant *v, gpointer d)
{
    (void)a; (void)v;
    SnEditor *ed = d;
    if (!ed->note) return;
    sn_canvas_commit_text(SN_CANVAS(ed->canvas));
    char *name = safe_title(ed->note, ".pdf");
    sn_file_save(ed->win, "导出为 PDF", name, export_pdf_done, ed);
    g_free(name);
}

static void act_export_png(GSimpleAction *a, GVariant *v, gpointer d)
{
    (void)a; (void)v;
    SnEditor *ed = d;
    if (!ed->note) return;
    sn_canvas_commit_text(SN_CANVAS(ed->canvas));
    char *name = safe_title(ed->note, ".png");
    sn_file_save(ed->win, "导出当前页为图片", name, export_png_done, ed);
    g_free(name);
}

static void image_open_done(GFile *f, gpointer d)
{
    SnEditor *ed = d;
    if (!f || !ed->note) return;
    char *path = g_file_get_path(f);
    GError *e = NULL;
    GdkPixbuf *pb = path ? gdk_pixbuf_new_from_file(path, &e) : NULL;
    g_free(path);
    if (!pb) {
        sn_editor_toast(ed, "无法打开该图片");
        g_clear_error(&e);
        return;
    }
    GdkPixbuf *o = gdk_pixbuf_apply_embedded_orientation(pb);
    g_object_unref(pb);
    pb = o;
    int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
    if (MAX(w, h) > 2400) {
        double f2 = 2400.0 / MAX(w, h);
        GdkPixbuf *sc = gdk_pixbuf_scale_simple(pb, MAX(1, (int)(w * f2)), MAX(1, (int)(h * f2)), GDK_INTERP_HYPER);
        g_object_unref(pb);
        pb = sc;
        w = gdk_pixbuf_get_width(pb); h = gdk_pixbuf_get_height(pb);
    }
    gchar *buf; gsize len;
    if (gdk_pixbuf_save_to_buffer(pb, &buf, &len, "png", NULL, NULL)) {
        GBytes *b = g_bytes_new_take(buf, len);
        sn_canvas_insert_image(SN_CANVAS(ed->canvas), b, w, h);
        g_bytes_unref(b);
    }
    g_object_unref(pb);
}

static void insert_image_clicked(GtkButton *btn, SnEditor *ed)
{
    (void)btn;
    GtkFileFilter *ff = gtk_file_filter_new();
    gtk_file_filter_set_name(ff, "图片");
    gtk_file_filter_add_pixbuf_formats(ff);
    sn_file_open(ed->win, "插入图片", ff, image_open_done, ed);
    g_object_unref(ff);
}

static void act_bool(GSimpleAction *a, GVariant *v, gpointer d)
{
    SnEditor *ed = d;
    const char *name = g_action_get_name(G_ACTION(a));
    gboolean b = g_variant_get_boolean(v);
    SnSettings *s = sn_settings();
    if (!strcmp(name, "pen-only")) s->pen_only = b;
    else if (!strcmp(name, "prediction")) s->prediction = b;
    else if (!strcmp(name, "stats")) s->show_stats = b;
    g_simple_action_set_state(a, v);
    sn_settings_save();
    sync_tools(ed);
    gtk_widget_queue_draw(ed->canvas);
}

static void act_barrel(GSimpleAction *a, GVariant *v, gpointer d)
{
    (void)d;
    const char *s = g_variant_get_string(v, NULL);
    sn_settings()->barrel = !strcmp(s, "eraser") ? BARREL_ERASER : !strcmp(s, "lasso") ? BARREL_LASSO : BARREL_NONE;
    g_simple_action_set_state(a, v);
    sn_settings_save();
}

/* ------------------------------------------------------------ shortcuts */
static gboolean sc_cb(GtkWidget *w, GVariant *args, gpointer d)
{
    SnEditor *ed = d;
    (void)w;
    if (!sn_app_editor_visible() || !ed->note) return FALSE;
    SnCanvas *cv = SN_CANVAS(ed->canvas);
    const char *what = g_variant_get_string(args, NULL);
    GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(ed->win));
    gboolean typing = focus && (GTK_IS_TEXT_VIEW(focus) || GTK_IS_TEXT(focus));
    if (!ed->note) return FALSE;
    if (!strcmp(what, "undo")) { if (typing) return FALSE; sn_canvas_undo(cv); }
    else if (!strcmp(what, "redo")) { if (typing) return FALSE; sn_canvas_redo(cv); }
    else if (!strcmp(what, "copy")) { if (typing || !sn_canvas_has_selection(cv)) return FALSE; sn_canvas_copy(cv); }
    else if (!strcmp(what, "cut")) { if (typing || !sn_canvas_has_selection(cv)) return FALSE; sn_canvas_cut(cv); }
    else if (!strcmp(what, "paste")) { if (typing) return FALSE; sn_canvas_paste(cv); }
    else if (!strcmp(what, "delete")) { if (typing || !sn_canvas_has_selection(cv)) return FALSE; sn_canvas_delete_selection(cv); }
    else if (!strcmp(what, "selall")) { if (typing) return FALSE; sn_canvas_select_all(cv); }
    else if (!strcmp(what, "escape")) { if (typing) return FALSE; sn_canvas_end_selection(cv); if (gtk_window_is_fullscreen(ed->win)) gtk_window_unfullscreen(ed->win); }
    else if (!strcmp(what, "save")) { sn_canvas_commit_text(cv); ed->dirty = TRUE; if (sn_editor_save(ed)) sn_editor_toast(ed, "已保存"); }
    else if (!strcmp(what, "fullscreen")) { if (gtk_window_is_fullscreen(ed->win)) gtk_window_unfullscreen(ed->win); else gtk_window_fullscreen(ed->win); }
    else if (!strcmp(what, "zoomfit")) sn_canvas_zoom_fit(cv);
    else if (!strcmp(what, "zoomin")) sn_canvas_zoom_by(cv, 1.25);
    else if (!strcmp(what, "zoomout")) sn_canvas_zoom_by(cv, 0.8);
    else if (!strcmp(what, "pgdn")) { if (typing) return FALSE; sn_canvas_test_scroll(cv, 0, gtk_widget_get_height(ed->canvas) * 0.85, FALSE, 0, 0); }
    else if (!strcmp(what, "pgup")) { if (typing) return FALSE; sn_canvas_test_scroll(cv, 0, -gtk_widget_get_height(ed->canvas) * 0.85, FALSE, 0, 0); }
    return TRUE;
}

static void add_sc(GtkShortcutController *c, const char *trigger, const char *what, SnEditor *ed)
{
    GtkShortcut *s = gtk_shortcut_new(gtk_shortcut_trigger_parse_string(trigger), gtk_callback_action_new(sc_cb, ed, NULL));
    gtk_shortcut_set_arguments(s, g_variant_new_string(what));
    gtk_shortcut_controller_add_shortcut(c, s);
}

/* -------------------------------------------------------------- build */
static GtkWidget *tool_toggle(SnEditor *ed, ToolKind t, const char *icon, const char *tip, GtkWidget *group)
{
    GtkWidget *b = gtk_toggle_button_new();
    GtkWidget *img = gtk_image_new_from_icon_name(icon);
    gtk_button_set_child(GTK_BUTTON(b), img);
    gtk_widget_set_tooltip_text(b, tip);
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_add_css_class(b, "sn-tool");
    if (group) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(b), GTK_TOGGLE_BUTTON(group));
    g_object_set_data(G_OBJECT(b), "sn-tool", GINT_TO_POINTER(t));
    g_signal_connect(b, "clicked", G_CALLBACK(tool_clicked), ed);
    ed->tool_btn[t] = b;
    if (t == TOOL_PEN) { ed->pen_img = img; gtk_widget_add_css_class(b, "sn-pen-tool"); }
    return b;
}

/* On a small or 2x-scaled screen (Surface Go: ~900x600 logical) a tall popover would be cut off,
 * so every popover scrolls and is capped to the space left in the window below the tool bar. */
static void pop_fit(GtkPopover *p, gpointer sw)
{
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(p));
    int h = root ? gtk_widget_get_height(GTK_WIDGET(root)) : 0;
    int maxh = h > 0 ? MAX(160, h - 150) : 600;
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), maxh);
}

static GtkWidget *popover_new_scrolling(GtkWidget *child)
{
    GtkWidget *p = gtk_popover_new();
    gtk_widget_add_css_class(p, "sn-pop");
    GtkWidget *sw = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(sw), TRUE);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(sw), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 600);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sw), child);
    gtk_popover_set_child(GTK_POPOVER(p), sw);
    g_signal_connect(p, "show", G_CALLBACK(pop_fit), sw);
    return p;
}

static GtkWidget *popover_for(GtkWidget *parent, GtkWidget *child)
{
    GtkWidget *p = popover_new_scrolling(child);
    gtk_widget_set_parent(p, parent);
    return p;
}

static GtkWidget *section_label(const char *t)
{
    GtkWidget *l = gtk_label_new(t);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_widget_add_css_class(l, "heading");
    return l;
}

static GtkWidget *slider_row(const char *label, GtkWidget *scale)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *l = section_label(label);
    gtk_widget_set_size_request(l, 44, -1);
    gtk_box_append(GTK_BOX(row), l);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_box_append(GTK_BOX(row), scale);
    return row;
}

static GtkWidget *round_icon_button(const char *icon, const char *tip)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon);
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_add_css_class(b, "circular");
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(b, tip);
    return b;
}

/* laid out after Samsung Notes' pen picker: a rack of pens (the chosen one raised, writing a sample
 * squiggle), a size slider between - and +, then continuous colour bars. Fits a 900x600 screen. */
static GtkWidget *build_pen_popover(SnEditor *ed)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(box, 6); gtk_widget_set_margin_end(box, 6);
    gtk_widget_set_margin_top(box, 4); gtk_widget_set_margin_bottom(box, 6);
    ed->pen_preview = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(ed->pen_preview), PEN_N * 60);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(ed->pen_preview), (int)RACK_H);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(ed->pen_preview), rack_draw, ed, NULL);
    gtk_widget_set_has_tooltip(ed->pen_preview, TRUE);
    g_signal_connect(ed->pen_preview, "query-tooltip", G_CALLBACK(rack_tooltip), ed);
    GtkGesture *g = gtk_gesture_click_new();
    g_signal_connect(g, "released", G_CALLBACK(rack_released), ed);
    gtk_widget_add_controller(ed->pen_preview, GTK_EVENT_CONTROLLER(g));
    gtk_widget_add_css_class(ed->pen_preview, "sn-rack");
    gtk_box_append(GTK_BOX(box), ed->pen_preview);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    ed->pen_name = gtk_label_new("");
    gtk_widget_add_css_class(ed->pen_name, "sn-penname");
    gtk_box_append(GTK_BOX(box), ed->pen_name);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *minus = round_icon_button("list-remove-symbolic", "细一点");
    g_object_set_data(G_OBJECT(minus), "sn-step", GINT_TO_POINTER(-1));
    g_signal_connect(minus, "clicked", G_CALLBACK(pen_size_step), ed);
    ed->pen_size = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 30, 0.5);
    gtk_scale_set_draw_value(GTK_SCALE(ed->pen_size), TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(ed->pen_size), GTK_POS_TOP);
    gtk_scale_set_digits(GTK_SCALE(ed->pen_size), 1);
    gtk_widget_set_hexpand(ed->pen_size, TRUE);
    gtk_widget_set_tooltip_text(ed->pen_size, "粗细");
    g_signal_connect(ed->pen_size, "value-changed", G_CALLBACK(pen_size_changed), ed);
    GtkWidget *plus = round_icon_button("list-add-symbolic", "粗一点");
    g_object_set_data(G_OBJECT(plus), "sn-step", GINT_TO_POINTER(1));
    g_signal_connect(plus, "clicked", G_CALLBACK(pen_size_step), ed);
    gtk_box_append(GTK_BOX(row), minus);
    gtk_box_append(GTK_BOX(row), ed->pen_size);
    gtk_box_append(GTK_BOX(row), plus);
    gtk_box_append(GTK_BOX(box), row);

    ed->pen_pressure = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 5);
    gtk_scale_set_draw_value(GTK_SCALE(ed->pen_pressure), TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(ed->pen_pressure), GTK_POS_RIGHT);
    gtk_scale_set_digits(GTK_SCALE(ed->pen_pressure), 0);
    gtk_scale_add_mark(GTK_SCALE(ed->pen_pressure), 50, GTK_POS_BOTTOM, NULL);
    g_signal_connect(ed->pen_pressure, "value-changed", G_CALLBACK(pen_pressure_changed), ed);
    GtkWidget *pv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(pv), slider_row("压感", ed->pen_pressure));
    GtkWidget *hint = gtk_label_new("越大，用力时笔画越粗；0 = 粗细不变");
    gtk_widget_add_css_class(hint, "caption");
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_widget_set_halign(hint, GTK_ALIGN_START);
    gtk_widget_set_margin_start(hint, 52);
    gtk_box_append(GTK_BOX(pv), hint);
    gtk_box_append(GTK_BOX(box), pv);

    ed->pen_strip = sn_color_strip_new(palette_chosen, strip_current, ed);
    gtk_widget_set_margin_top(ed->pen_strip, 4);
    gtk_box_append(GTK_BOX(box), ed->pen_strip);
    return box;
}

static GtkWidget *build_eraser_popover(SnEditor *ed)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 10); gtk_widget_set_margin_end(box, 10);
    gtk_widget_set_margin_top(box, 10); gtk_widget_set_margin_bottom(box, 10);
    gtk_widget_set_size_request(box, 280, -1);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(row, "linked");
    const char *names[2] = { "局部擦除", "整笔擦除" };
    for (int i = 0; i < 2; i++) {
        ed->er_mode[i] = gtk_toggle_button_new_with_label(names[i]);
        gtk_widget_set_hexpand(ed->er_mode[i], TRUE);
        if (i) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(ed->er_mode[i]), GTK_TOGGLE_BUTTON(ed->er_mode[0]));
        g_object_set_data(G_OBJECT(ed->er_mode[i]), "sn-mode", GINT_TO_POINTER(i));
        g_signal_connect(ed->er_mode[i], "clicked", G_CALLBACK(er_mode_clicked), ed);
        gtk_box_append(GTK_BOX(row), ed->er_mode[i]);
    }
    gtk_box_append(GTK_BOX(box), row);
    gtk_box_append(GTK_BOX(box), section_label("橡皮大小"));
    ed->er_size = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 3, 80, 1);
    gtk_scale_set_draw_value(GTK_SCALE(ed->er_size), TRUE);
    g_signal_connect(ed->er_size, "value-changed", G_CALLBACK(er_size_changed), ed);
    gtk_box_append(GTK_BOX(box), ed->er_size);
    GtkWidget *clr = gtk_button_new_with_label("清除当前页全部内容");
    gtk_widget_add_css_class(clr, "destructive-action");
    g_signal_connect(clr, "clicked", G_CALLBACK(clear_page_clicked), ed);
    gtk_box_append(GTK_BOX(box), clr);
    GtkWidget *hint = gtk_label_new("提示：触控笔尾端橡皮擦 / 按住笔侧键 也可擦除");
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_widget_add_css_class(hint, "caption");
    gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
    gtk_box_append(GTK_BOX(box), hint);
    return box;
}

static GtkWidget *build_lasso_popover(SnEditor *ed)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 10); gtk_widget_set_margin_end(box, 10);
    gtk_widget_set_margin_top(box, 10); gtk_widget_set_margin_bottom(box, 10);
    GtkWidget *l = gtk_label_new("圈选笔迹、文字或图片后，可拖动移动、拖动四角缩放，\n并可删除、剪切、复制、再制或更改颜色。");
    gtk_widget_add_css_class(l, "dim-label");
    gtk_box_append(GTK_BOX(box), l);
    GtkWidget *b = gtk_button_new_with_label("全选当前页");
    g_signal_connect(b, "clicked", G_CALLBACK(select_all_clicked), ed);
    gtk_box_append(GTK_BOX(box), b);
    return box;
}

static GtkWidget *build_text_popover(SnEditor *ed)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 8); gtk_widget_set_margin_end(box, 8);
    gtk_widget_set_margin_top(box, 8); gtk_widget_set_margin_bottom(box, 8);
    ed->tx_size = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 8, 72, 1);
    gtk_scale_set_draw_value(GTK_SCALE(ed->tx_size), TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(ed->tx_size), GTK_POS_RIGHT);
    g_signal_connect(ed->tx_size, "value-changed", G_CALLBACK(tx_size_changed), ed);
    gtk_box_append(GTK_BOX(box), slider_row("字号", ed->tx_size));
    gtk_box_append(GTK_BOX(box), section_label("文字颜色"));
    ed->text_strip = sn_color_strip_new(palette_chosen, strip_current, ed);
    gtk_box_append(GTK_BOX(box), ed->text_strip);
    GtkWidget *hint = gtk_label_new("在页面上点击即可输入文字；点击已有文字可再次编辑");
    gtk_widget_add_css_class(hint, "dim-label");
    gtk_widget_add_css_class(hint, "caption");
    gtk_box_append(GTK_BOX(box), hint);
    return box;
}

static GtkWidget *build_page_popover(SnEditor *ed)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 10); gtk_widget_set_margin_end(box, 10);
    gtk_widget_set_margin_top(box, 10); gtk_widget_set_margin_bottom(box, 10);
    gtk_box_append(GTK_BOX(box), section_label("纸张模板"));
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(row, "linked");
    for (int i = 0; i < TPL_N; i++) {
        ed->tpl_btn[i] = gtk_toggle_button_new_with_label(tpl_names[i]);
        gtk_widget_set_hexpand(ed->tpl_btn[i], TRUE);
        if (i) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(ed->tpl_btn[i]), GTK_TOGGLE_BUTTON(ed->tpl_btn[0]));
        g_object_set_data(G_OBJECT(ed->tpl_btn[i]), "sn-tpl", GINT_TO_POINTER(i));
        g_signal_connect(ed->tpl_btn[i], "clicked", G_CALLBACK(tpl_clicked), ed);
        gtk_box_append(GTK_BOX(row), ed->tpl_btn[i]);
    }
    gtk_box_append(GTK_BOX(box), row);
    gtk_box_append(GTK_BOX(box), section_label("纸张颜色"));
    GtkWidget *bgrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    for (int i = 0; i < 6; i++) {
        GtkWidget *b = gtk_button_new();
        gtk_widget_add_css_class(b, "flat");
        ed->bg_sw[i] = sn_swatch_new(bg_colors[i], 30);
        gtk_button_set_child(GTK_BUTTON(b), ed->bg_sw[i]);
        g_object_set_data(G_OBJECT(b), "sn-bg", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked", G_CALLBACK(bg_clicked), ed);
        gtk_box_append(GTK_BOX(bgrow), b);
    }
    gtk_box_append(GTK_BOX(box), bgrow);
    ed->all_pages = gtk_check_button_new_with_label("应用到所有页面");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(ed->all_pages), TRUE);
    gtk_box_append(GTK_BOX(box), ed->all_pages);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    GtkWidget *add = gtk_button_new_with_label("在当前页后添加页面");
    g_signal_connect(add, "clicked", G_CALLBACK(page_add_clicked), ed);
    gtk_box_append(GTK_BOX(box), add);
    GtkWidget *del = gtk_button_new_with_label("删除当前页面");
    gtk_widget_add_css_class(del, "destructive-action");
    g_signal_connect(del, "clicked", G_CALLBACK(page_del_clicked), ed);
    gtk_box_append(GTK_BOX(box), del);
    return box;
}

static GMenuModel *build_more_menu(void)
{
    GMenu *m = g_menu_new();
    GMenu *s1 = g_menu_new();
    g_menu_append(s1, "导出为 PDF…", "ed.export-pdf");
    g_menu_append(s1, "导出当前页为图片…", "ed.export-png");
    g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
    GMenu *s2 = g_menu_new();
    g_menu_append(s2, "粘贴", "ed.paste");
    g_menu_append(s2, "适合页宽", "ed.zoom-fit");
    g_menu_append_section(m, NULL, G_MENU_MODEL(s2));
    GMenu *s3 = g_menu_new();
    g_menu_append(s3, "仅用触控笔书写（手指用于滚动）", "ed.pen-only");
    g_menu_append(s3, "笔迹预测（降低感知延迟）", "ed.prediction");
    g_menu_append(s3, "显示性能 / 延迟信息", "ed.stats");
    GMenu *barrel = g_menu_new();
    g_menu_append(barrel, "橡皮擦", "ed.barrel::eraser");
    g_menu_append(barrel, "套索选择", "ed.barrel::lasso");
    g_menu_append(barrel, "不使用", "ed.barrel::none");
    g_menu_append_submenu(s3, "笔侧键功能", G_MENU_MODEL(barrel));
    g_menu_append_section(m, "设置", G_MENU_MODEL(s3));
    g_object_unref(s1); g_object_unref(s2); g_object_unref(s3); g_object_unref(barrel);
    return G_MENU_MODEL(m);
}

/* the page starts just below the floating bar; scrolled content slides under it */
static void floatbar_mapped(GtkWidget *bar, SnEditor *ed)
{
    int mh = 0, nh = 0;
    gtk_widget_measure(bar, GTK_ORIENTATION_VERTICAL, -1, &mh, &nh, NULL, NULL);
    sn_canvas_set_top_inset(SN_CANVAS(ed->canvas), nh + gtk_widget_get_margin_top(bar) + 6);
}

static void back_clicked(GtkButton *b, SnEditor *ed) { (void)b; (void)ed; sn_app_close_editor(); }

SnEditor *sn_editor_new(GtkWindow *win)
{
    SnEditor *ed = g_new0(SnEditor, 1);
    SnSettings *s = sn_settings();
    ed->win = win;
    ed->canvas = sn_canvas_new();
    g_signal_connect(ed->canvas, "modified", G_CALLBACK(on_modified), ed);
    g_signal_connect(ed->canvas, "history-changed", G_CALLBACK(on_history), ed);

    /* header */
    ed->header = adw_header_bar_new();
    gtk_widget_add_css_class(ed->header, "flat");
    gtk_widget_add_css_class(ed->header, "sn-edhead");
    ed->pen_css = gtk_css_provider_new();
    ed->pen_css_color = 0xFFFFFFFF;
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(ed->pen_css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    ed->title = gtk_editable_label_new("");
    gtk_widget_set_tooltip_text(ed->title, "点击修改标题");
    /* as in Samsung Notes: the title sits left, right after the back arrow */
    gtk_editable_set_alignment(GTK_EDITABLE(ed->title), 0.0);
    gtk_editable_set_width_chars(GTK_EDITABLE(ed->title), 22);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(ed->title), 40);
    gtk_widget_add_css_class(ed->title, "sn-edtitle");
    g_signal_connect(ed->title, "notify::editing", G_CALLBACK(title_editing), ed);
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(ed->header), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    GtkWidget *back = sn_icon_button("go-previous-symbolic", "返回笔记列表");
    g_signal_connect(back, "clicked", G_CALLBACK(back_clicked), ed);
    adw_header_bar_pack_start(ADW_HEADER_BAR(ed->header), back);
    adw_header_bar_pack_start(ADW_HEADER_BAR(ed->header), ed->title);
    GtkWidget *more = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(more), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(more), build_more_menu());
    gtk_widget_set_tooltip_text(more, "更多");
    adw_header_bar_pack_end(ADW_HEADER_BAR(ed->header), more);
    ed->redo_btn = sn_icon_button("edit-redo-symbolic", "重做 (Ctrl+Shift+Z)");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(ed->redo_btn), "ed.redo");
    ed->undo_btn = sn_icon_button("edit-undo-symbolic", "撤销 (Ctrl+Z)");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(ed->undo_btn), "ed.undo");
    adw_header_bar_pack_end(ADW_HEADER_BAR(ed->header), ed->redo_btn);
    adw_header_bar_pack_end(ADW_HEADER_BAR(ed->header), ed->undo_btn);

    /* tool bar */
    GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_add_css_class(tb, "sn-toolbar");
    gtk_widget_set_halign(tb, GTK_ALIGN_FILL);
    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_halign(center, GTK_ALIGN_CENTER);
    GtkWidget *pen = tool_toggle(ed, TOOL_PEN, sn_pen_icon(s->pen), "笔（再次点击：笔型 / 粗细 / 颜色）", NULL);
    gtk_box_append(GTK_BOX(center), pen);
    gtk_box_append(GTK_BOX(center), tool_toggle(ed, TOOL_ERASER, "sn-eraser-symbolic", "橡皮擦（再次点击：设置）", pen));
    gtk_box_append(GTK_BOX(center), tool_toggle(ed, TOOL_LASSO, "sn-lasso-symbolic", "套索选择", pen));
    gtk_box_append(GTK_BOX(center), tool_toggle(ed, TOOL_TEXT, "sn-text-symbolic", "文字（再次点击：字号 / 颜色）", pen));
    GtkWidget *img = sn_icon_button("insert-image-symbolic", "插入图片");
    gtk_widget_add_css_class(img, "sn-tool");
    g_signal_connect(img, "clicked", G_CALLBACK(insert_image_clicked), ed);
    gtk_box_append(GTK_BOX(center), img);
    gtk_box_append(GTK_BOX(center), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    for (int i = 0; i < 6; i++) {
        GtkWidget *b = gtk_button_new();
        gtk_widget_add_css_class(b, "flat");
        gtk_widget_add_css_class(b, "sn-tool");
        ed->recent_sw[i] = sn_swatch_new(s->recent[i], 28);
        gtk_button_set_child(GTK_BUTTON(b), ed->recent_sw[i]);
        g_object_set_data(G_OBJECT(b), "sn-idx", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked", G_CALLBACK(recent_clicked), ed);
        gtk_widget_set_tooltip_text(b, "最近使用的颜色");
        ed->recent_btn[i] = b;
        gtk_box_append(GTK_BOX(center), b);
    }
    gtk_box_append(GTK_BOX(center), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    ed->shape_btn = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(ed->shape_btn), "sn-shape-symbolic");
    gtk_widget_set_tooltip_text(ed->shape_btn, "自动形状（手绘图形自动规整）");
    gtk_widget_add_css_class(ed->shape_btn, "flat");
    gtk_widget_add_css_class(ed->shape_btn, "sn-tool");
    g_signal_connect(ed->shape_btn, "toggled", G_CALLBACK(toggle_shape), ed);
    gtk_box_append(GTK_BOX(center), ed->shape_btn);
    ed->finger_btn = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(ed->finger_btn), "sn-finger-symbolic");
    gtk_widget_set_tooltip_text(ed->finger_btn, "手指书写（关闭时手指用于滚动和缩放）");
    gtk_widget_add_css_class(ed->finger_btn, "flat");
    gtk_widget_add_css_class(ed->finger_btn, "sn-tool");
    g_signal_connect(ed->finger_btn, "toggled", G_CALLBACK(toggle_finger), ed);
    gtk_box_append(GTK_BOX(center), ed->finger_btn);
    GtkWidget *pagebtn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(pagebtn), "sn-page-symbolic");
    gtk_widget_set_tooltip_text(pagebtn, "页面：模板 / 纸张颜色 / 添加或删除页面");
    gtk_widget_add_css_class(pagebtn, "flat");
    gtk_widget_add_css_class(pagebtn, "sn-tool");
    GtkWidget *pagepop = popover_new_scrolling(build_page_popover(ed));
    g_signal_connect(pagepop, "show", G_CALLBACK(page_pop_show), ed);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(pagebtn), pagepop);
    gtk_box_append(GTK_BOX(center), pagebtn);
    ed->fs_btn = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(ed->fs_btn), "view-fullscreen-symbolic");
    gtk_widget_set_tooltip_text(ed->fs_btn, "全屏 (F11)");
    gtk_widget_add_css_class(ed->fs_btn, "flat");
    gtk_widget_add_css_class(ed->fs_btn, "sn-tool");
    g_signal_connect(ed->fs_btn, "toggled", G_CALLBACK(toggle_fullscreen), ed);
    gtk_box_append(GTK_BOX(center), ed->fs_btn);
    gtk_box_append(GTK_BOX(tb), center);
    g_signal_connect(win, "notify::fullscreened", G_CALLBACK(win_fullscreened), ed);

    ed->pop[TOOL_PEN] = popover_for(ed->tool_btn[TOOL_PEN], build_pen_popover(ed));
    ed->pop[TOOL_ERASER] = popover_for(ed->tool_btn[TOOL_ERASER], build_eraser_popover(ed));
    ed->pop[TOOL_LASSO] = popover_for(ed->tool_btn[TOOL_LASSO], build_lasso_popover(ed));
    ed->pop[TOOL_TEXT] = popover_for(ed->tool_btn[TOOL_TEXT], build_text_popover(ed));

    /* floating, translucent tool bar over the page (scrolls sideways on narrow screens) */
    GtkWidget *tbs = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tbs), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(tbs), TRUE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(tbs), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(tbs), tb);
    ed->floatbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(ed->floatbar, "sn-floatbar");
    gtk_widget_set_halign(ed->floatbar, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(ed->floatbar, GTK_ALIGN_START);
    gtk_widget_set_margin_top(ed->floatbar, 6);
    gtk_widget_set_margin_start(ed->floatbar, 8);
    gtk_widget_set_margin_end(ed->floatbar, 8);
    gtk_box_append(GTK_BOX(ed->floatbar), tbs);
    g_signal_connect(ed->floatbar, "map", G_CALLBACK(floatbar_mapped), ed);

    GtkWidget *ov = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(ov), ed->canvas);
    gtk_overlay_add_overlay(GTK_OVERLAY(ov), ed->floatbar);
    ed->toast = adw_toast_overlay_new();
    adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(ed->toast), ov);
    gtk_widget_set_vexpand(ed->toast, TRUE);

    ed->tview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(ed->tview, "sn-editor");
    gtk_box_append(GTK_BOX(ed->tview), ed->header);
    gtk_box_append(GTK_BOX(ed->tview), ed->toast);

    ed->page = ed->tview;
    g_object_ref_sink(ed->page);

    /* actions */
    ed->actions = g_simple_action_group_new();
    const GActionEntry entries[] = {
        { "undo", act_undo, NULL, NULL, NULL, { 0 } },
        { "redo", act_redo, NULL, NULL, NULL, { 0 } },
        { "paste", act_paste, NULL, NULL, NULL, { 0 } },
        { "zoom-fit", act_zoom_fit, NULL, NULL, NULL, { 0 } },
        { "export-pdf", act_export_pdf, NULL, NULL, NULL, { 0 } },
        { "export-png", act_export_png, NULL, NULL, NULL, { 0 } },
        { "pen-only", NULL, NULL, s->pen_only ? "true" : "false", act_bool, { 0 } },
        { "prediction", NULL, NULL, s->prediction ? "true" : "false", act_bool, { 0 } },
        { "stats", NULL, NULL, s->show_stats ? "true" : "false", act_bool, { 0 } },
        { "barrel", NULL, "s", s->barrel == BARREL_ERASER ? "'eraser'" : s->barrel == BARREL_LASSO ? "'lasso'" : "'none'", act_barrel, { 0 } },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(ed->actions), entries, G_N_ELEMENTS(entries), ed);
    gtk_widget_insert_action_group(ed->page, "ed", G_ACTION_GROUP(ed->actions));

    GtkEventController *sc = gtk_shortcut_controller_new();
    gtk_shortcut_controller_set_scope(GTK_SHORTCUT_CONTROLLER(sc), GTK_SHORTCUT_SCOPE_GLOBAL);
    GtkShortcutController *c = GTK_SHORTCUT_CONTROLLER(sc);
    add_sc(c, "<Control>z", "undo", ed);
    add_sc(c, "<Control><Shift>z", "redo", ed);
    add_sc(c, "<Control>y", "redo", ed);
    add_sc(c, "<Control>c", "copy", ed);
    add_sc(c, "<Control>x", "cut", ed);
    add_sc(c, "<Control>v", "paste", ed);
    add_sc(c, "Delete", "delete", ed);
    add_sc(c, "<Control>a", "selall", ed);
    add_sc(c, "Escape", "escape", ed);
    add_sc(c, "<Control>s", "save", ed);
    add_sc(c, "F11", "fullscreen", ed);
    add_sc(c, "<Control>0", "zoomfit", ed);
    add_sc(c, "<Control>plus", "zoomin", ed);
    add_sc(c, "<Control>equal", "zoomin", ed);
    add_sc(c, "<Control>minus", "zoomout", ed);
    add_sc(c, "Page_Down", "pgdn", ed);
    add_sc(c, "Page_Up", "pgup", ed);
    gtk_widget_add_controller(ed->page, sc);

    sync_tools(ed);
    on_history(SN_CANVAS(ed->canvas), ed);
    return ed;
}

GtkWidget *sn_editor_page(SnEditor *ed) { return ed->page; }
GtkWidget *sn_editor_test_undo_button(SnEditor *ed) { return ed->undo_btn; }
SnCanvas *sn_editor_canvas(SnEditor *ed) { return SN_CANVAS(ed->canvas); }
Note *sn_editor_note(SnEditor *ed) { return ed->note; }

void sn_editor_open(SnEditor *ed, Note *n)
{
    if (ed->note) sn_editor_close(ed);
    ed->note = n;
    ed->dirty = FALSE;
    ed->last_thumb = 0;
    gtk_editable_set_text(GTK_EDITABLE(ed->title), n->title ? n->title : "");
    sn_canvas_set_note(SN_CANVAS(ed->canvas), n);
    sn_canvas_tool_changed(SN_CANVAS(ed->canvas));
    sync_tools(ed);
}

void sn_editor_close(SnEditor *ed)
{
    if (!ed->note) return;
    SnCanvas *cv = SN_CANVAS(ed->canvas);
    sn_canvas_commit_text(cv);
    sn_canvas_end_selection(cv);
    if (gtk_editable_label_get_editing(GTK_EDITABLE_LABEL(ed->title)))
        gtk_editable_label_stop_editing(GTK_EDITABLE_LABEL(ed->title), TRUE);
    title_editing(G_OBJECT(ed->title), NULL, ed);
    sn_canvas_set_note(cv, NULL);
    if (ed->dirty) sn_editor_save(ed);
    if (ed->save_id) { g_source_remove(ed->save_id); ed->save_id = 0; }
    sn_write_thumbnail(ed->note);
    sn_pdf_cache_drop(ed->note);
    sn_settings_save();
    if (gtk_window_is_fullscreen(ed->win)) gtk_window_unfullscreen(ed->win);
    note_free(ed->note);
    ed->note = NULL;
}
