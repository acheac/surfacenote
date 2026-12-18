/* SurfaceNote - small shared widgets */
#include "widgets.h"
#include "compat.h"
#include <math.h>

const guint32 sn_palette_colors[24] = {
    0xFF1A1A1A, 0xFF5F6368, 0xFF9AA0A6, 0xFFFFFFFF, 0xFF8B4513, 0xFFC2185B,
    0xFFE53935, 0xFFFF7043, 0xFFFF8F00, 0xFFFFC400, 0xFFFFE135, 0xFFC0CA33,
    0xFF7CB342, 0xFF2E7D32, 0xFF00897B, 0xFF00ACC1, 0xFF29B6F6, 0xFF1E5EFF,
    0xFF283593, 0xFF5E35B1, 0xFF8E24AA, 0xFFD81B60, 0xFFF48FB1, 0xFFB39DDB,
};

typedef struct { guint32 c; gboolean sel; } SwatchData;

static void swatch_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer d)
{
    SwatchData *sd = d;
    double r = MIN(w, h) / 2.0 - 2;
    double cx = w / 2.0, cy = h / 2.0;
    cairo_arc(cr, cx, cy, r - (sd->sel ? 3 : 0), 0, 2 * M_PI);
    cairo_set_source_rgb(cr, ((sd->c >> 16) & 255) / 255.0, ((sd->c >> 8) & 255) / 255.0, (sd->c & 255) / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    if (sd->sel) {
        cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
        cairo_set_source_rgb(cr, 0.12, 0.37, 1.0);
        cairo_set_line_width(cr, 2);
        cairo_stroke(cr);
    }
    (void)a;
}

GtkWidget *sn_swatch_new(guint32 argb, double size)
{
    GtkWidget *a = gtk_drawing_area_new();
    SwatchData *sd = g_new0(SwatchData, 1);
    sd->c = argb;
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(a), (int)size);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(a), (int)size);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a), swatch_draw, sd, g_free);
    g_object_set_data(G_OBJECT(a), "sn-swatch", sd);
    return a;
}

void sn_swatch_set_color(GtkWidget *s, guint32 argb)
{
    SwatchData *sd = g_object_get_data(G_OBJECT(s), "sn-swatch");
    if (sd && sd->c != argb) { sd->c = argb; gtk_widget_queue_draw(s); }
}

void sn_swatch_set_selected(GtkWidget *s, gboolean sel)
{
    SwatchData *sd = g_object_get_data(G_OBJECT(s), "sn-swatch");
    if (sd && sd->sel != sel) { sd->sel = sel; gtk_widget_queue_draw(s); }
}

GtkWidget *sn_icon_button(const char *icon, const char *tooltip)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon);
    gtk_widget_set_tooltip_text(b, tooltip);
    gtk_widget_add_css_class(b, "flat");
    return b;
}

typedef struct { SnColorCb cb; gpointer data; GtkWidget *root; } PaletteData;

static void pal_clicked(GtkButton *b, PaletteData *pd)
{
    guint32 c = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(b), "sn-color"));
    pd->cb(c, pd->data);
}

static void custom_done(const GdkRGBA *rgba, gpointer d)
{
    PaletteData *pd = d;
    if (rgba) {
        guint32 c = 0xFF000000u | ((guint32)lround(rgba->red * 255) << 16) | ((guint32)lround(rgba->green * 255) << 8) |
                    (guint32)lround(rgba->blue * 255);
        pd->cb(c, pd->data);
    }
    g_object_unref(pd->root);
}

static void custom_clicked(GtkButton *b, PaletteData *pd)
{
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(b));
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
    g_object_ref(pd->root);
    sn_color_choose(GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, "自定义颜色", custom_done, pd);
}

GtkWidget *sn_palette_new(SnColorCb cb, gpointer data)
{
    return sn_palette_new_cols(cb, data, 6);
}

GtkWidget *sn_palette_new_cols(SnColorCb cb, gpointer data, int cols)
{
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 2);
    PaletteData *pd = g_new0(PaletteData, 1);
    pd->cb = cb; pd->data = data; pd->root = grid;
    g_object_set_data_full(G_OBJECT(grid), "sn-palette", pd, g_free);
    for (int i = 0; i < 24; i++) {
        GtkWidget *b = gtk_button_new();
        gtk_widget_add_css_class(b, "flat");
        gtk_widget_add_css_class(b, "sn-swatch-btn");
        gtk_button_set_child(GTK_BUTTON(b), sn_swatch_new(sn_palette_colors[i], 26));
        g_object_set_data(G_OBJECT(b), "sn-color", GUINT_TO_POINTER(sn_palette_colors[i]));
        g_signal_connect(b, "clicked", G_CALLBACK(pal_clicked), pd);
        gtk_grid_attach(GTK_GRID(grid), b, i % cols, i / cols, 1, 1);
    }
    GtkWidget *custom = gtk_button_new_with_label("自定义颜色…");
    gtk_widget_add_css_class(custom, "flat");
    g_signal_connect(custom, "clicked", G_CALLBACK(custom_clicked), pd);
    gtk_grid_attach(GTK_GRID(grid), custom, 0, (24 + cols - 1) / cols, cols, 1);
    return grid;
}

/* ------------------------------------------------------------------ colour strip
 * Samsung-Notes-style colour picker: two continuous rounded bars of colour segments. The chosen
 * colour pops out as a raised tile with a check mark; the last segment (four colours) opens the
 * custom colour dialog and shows the current colour when it is not one of the palette's. */
#define STRIP_COLS 12
#define STRIP_ROW_H 30.0
#define STRIP_GAP 10.0
#define STRIP_PAD 5.0

typedef struct {
    SnColorCb cb;
    guint32 (*current)(gpointer);
    gpointer data;
    GtkWidget *area;
} StripData;

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

static void set_rgb(cairo_t *cr, guint32 c)
{
    cairo_set_source_rgb(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0);
}

static const guint32 strip_custom_quads[4] = { 0xFF2ED3A0, 0xFFA040FF, 0xFFFFE000, 0xFFFF3D8B };

static void strip_cell(int w, int row, int col, double *x, double *y, double *cw)
{
    *cw = (w - 2 * STRIP_PAD) / STRIP_COLS;
    *x = STRIP_PAD + col * *cw;
    *y = STRIP_PAD + row * (STRIP_ROW_H + STRIP_GAP);
}

static void strip_draw(GtkDrawingArea *a, cairo_t *cr, int w, int h, gpointer d)
{
    StripData *sd = d;
    (void)a; (void)h;
    guint32 cur = (sd->current ? sd->current(sd->data) : 0) & 0xFFFFFFu;
    int sel = -1;
    for (int i = 0; i < 2 * STRIP_COLS - 1; i++)
        if ((sn_palette_colors[i] & 0xFFFFFFu) == cur) { sel = i; break; }
    if (sel < 0) sel = 2 * STRIP_COLS - 1;   /* a custom colour: highlight the custom segment */
    double x, y, cw;
    for (int row = 0; row < 2; row++) {
        strip_cell(w, row, 0, &x, &y, &cw);
        cairo_save(cr);
        rounded_rect(cr, x, y, cw * STRIP_COLS, STRIP_ROW_H, 9);
        cairo_clip(cr);
        for (int col = 0; col < STRIP_COLS; col++) {
            int i = row * STRIP_COLS + col;
            strip_cell(w, row, col, &x, &y, &cw);
            if (i == 2 * STRIP_COLS - 1) {
                for (int q = 0; q < 4; q++) {
                    set_rgb(cr, strip_custom_quads[q]);
                    cairo_rectangle(cr, x + (q % 2) * cw / 2, y + (q / 2) * STRIP_ROW_H / 2, cw / 2 + 0.5, STRIP_ROW_H / 2 + 0.5);
                    cairo_fill(cr);
                }
            } else {
                set_rgb(cr, sn_palette_colors[i]);
                cairo_rectangle(cr, x, y, cw + 0.5, STRIP_ROW_H);
                cairo_fill(cr);
            }
        }
        cairo_restore(cr);
        /* hairline so white segments stay visible */
        strip_cell(w, row, 0, &x, &y, &cw);
        rounded_rect(cr, x + 0.5, y + 0.5, cw * STRIP_COLS - 1, STRIP_ROW_H - 1, 8.5);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.10);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    /* the raised tile of the chosen colour */
    strip_cell(w, sel / STRIP_COLS, sel % STRIP_COLS, &x, &y, &cw);
    guint32 c = sel == 2 * STRIP_COLS - 1 ? (cur | 0xFF000000u) : sn_palette_colors[sel];
    double tx = x - 3, ty = y - 4, tw = cw + 6, th = STRIP_ROW_H + 8;
    for (int k = 3; k >= 1; k--) {
        rounded_rect(cr, tx - k + 0.5, ty - k + 2.5, tw + 2 * k - 1, th + 2 * k - 1, 8 + k);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.06);
        cairo_fill(cr);
    }
    rounded_rect(cr, tx, ty, tw, th, 8);
    set_rgb(cr, c);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    double lum = (0.2126 * ((c >> 16) & 255) + 0.7152 * ((c >> 8) & 255) + 0.0722 * (c & 255)) / 255.0;
    double mx = tx + tw / 2, my = ty + th / 2;
    cairo_move_to(cr, mx - 6, my + 0.5);
    cairo_line_to(cr, mx - 1.5, my + 5);
    cairo_line_to(cr, mx + 6.5, my - 4.5);
    if (lum > 0.72) cairo_set_source_rgba(cr, 0.1, 0.1, 0.1, 0.9);
    else cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 2.4);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);
}

static void strip_custom_done(const GdkRGBA *rgba, gpointer d)
{
    StripData *sd = d;
    if (rgba) {
        guint32 c = 0xFF000000u | ((guint32)lround(rgba->red * 255) << 16) | ((guint32)lround(rgba->green * 255) << 8) |
                    (guint32)lround(rgba->blue * 255);
        sd->cb(c, sd->data);
        gtk_widget_queue_draw(sd->area);
    }
    g_object_unref(sd->area);
}

static void strip_released(GtkGestureClick *g, int n, double px, double py, gpointer d)
{
    StripData *sd = d;
    (void)n;
    int w = gtk_widget_get_width(sd->area);
    double x, y, cw;
    strip_cell(w, 0, 0, &x, &y, &cw);
    int row = py < STRIP_PAD + STRIP_ROW_H + STRIP_GAP / 2 ? 0 : 1;
    int col = (int)floor((px - STRIP_PAD) / cw);
    if (col < 0 || col >= STRIP_COLS) return;
    int i = row * STRIP_COLS + col;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    if (i == 2 * STRIP_COLS - 1) {
        GtkRoot *root = gtk_widget_get_root(sd->area);
        GtkWidget *pop = gtk_widget_get_ancestor(sd->area, GTK_TYPE_POPOVER);
        if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
        g_object_ref(sd->area);
        sn_color_choose(GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, "自定义颜色", strip_custom_done, sd);
        return;
    }
    sd->cb(sn_palette_colors[i], sd->data);
    gtk_widget_queue_draw(sd->area);
}

GtkWidget *sn_color_strip_new(SnColorCb cb, guint32 (*current)(gpointer), gpointer data)
{
    StripData *sd = g_new0(StripData, 1);
    sd->cb = cb; sd->current = current; sd->data = data;
    GtkWidget *a = gtk_drawing_area_new();
    sd->area = a;
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(a), 12 * 30 + (int)(2 * STRIP_PAD));
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(a), (int)(2 * STRIP_ROW_H + STRIP_GAP + 2 * STRIP_PAD));
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a), strip_draw, sd, g_free);
    gtk_widget_set_tooltip_text(a, "点选颜色；最后一格：自定义颜色");
    GtkGesture *g = gtk_gesture_click_new();
    g_signal_connect(g, "released", G_CALLBACK(strip_released), sd);
    gtk_widget_add_controller(a, GTK_EVENT_CONTROLLER(g));
    return a;
}
