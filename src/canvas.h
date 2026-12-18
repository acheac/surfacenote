/* SurfaceNote - the ink canvas widget */
#pragma once
#include <gtk/gtk.h>
#include "model.h"

#define SN_TYPE_CANVAS (sn_canvas_get_type())
G_DECLARE_FINAL_TYPE(SnCanvas, sn_canvas, SN, CANVAS, GtkWidget)

GtkWidget *sn_canvas_new(void);
void sn_canvas_set_note(SnCanvas *cv, Note *n);   /* canvas does not own the note */
Note *sn_canvas_get_note(SnCanvas *cv);
void sn_canvas_tool_changed(SnCanvas *cv);
gboolean sn_canvas_busy(SnCanvas *cv);

gboolean sn_canvas_can_undo(SnCanvas *cv);
gboolean sn_canvas_can_redo(SnCanvas *cv);
void sn_canvas_undo(SnCanvas *cv);
void sn_canvas_redo(SnCanvas *cv);

void sn_canvas_insert_image(SnCanvas *cv, GBytes *png, int w, int h);
gboolean sn_canvas_has_selection(SnCanvas *cv);
void sn_canvas_copy(SnCanvas *cv);
void sn_canvas_cut(SnCanvas *cv);
void sn_canvas_paste(SnCanvas *cv);
void sn_canvas_delete_selection(SnCanvas *cv);
void sn_canvas_select_all(SnCanvas *cv);
void sn_canvas_end_selection(SnCanvas *cv);
void sn_canvas_commit_text(SnCanvas *cv);

int sn_canvas_current_page(SnCanvas *cv);
/* widget px at the top that are covered by a floating tool bar */
void sn_canvas_set_top_inset(SnCanvas *cv, double px);
void sn_canvas_add_page(SnCanvas *cv, int index);   /* -1 = after current */
gboolean sn_canvas_delete_page(SnCanvas *cv);
void sn_canvas_clear_page(SnCanvas *cv);
void sn_canvas_set_page_style(SnCanvas *cv, int tpl, gint64 bg, gboolean all);
void sn_canvas_zoom_fit(SnCanvas *cv);
void sn_canvas_zoom_by(SnCanvas *cv, double factor);
void sn_canvas_scroll_to_page(SnCanvas *cv, int page);
void sn_canvas_invalidate(SnCanvas *cv);

/* test / benchmark hooks (drive the same code paths as real input) */
typedef enum { SN_IN_DOWN, SN_IN_MOVE, SN_IN_UP } SnInPhase;
void sn_canvas_test_pen(SnCanvas *cv, SnInPhase ph, double x, double y, double p, guint32 t, int tool);
void sn_canvas_test_touch(SnCanvas *cv, SnInPhase ph, int id, double x, double y, guint32 t);
void sn_canvas_test_pen_seen(SnCanvas *cv, gboolean prox, double ago);
gboolean sn_canvas_test_prediction(SnCanvas *cv, double *px, double *py, double *lx, double *ly);
void sn_canvas_test_touch_raw(SnCanvas *cv, SnInPhase ph, int id, double x, double y, guint32 t);
void sn_canvas_test_set_text(SnCanvas *cv, const char *text);
void sn_canvas_test_scroll(SnCanvas *cv, double dx, double dy, gboolean ctrl, double x, double y);
void sn_canvas_settle(SnCanvas *cv);
void sn_canvas_page_to_widget(SnCanvas *cv, int page, double lx, double ly, double *wx, double *wy);
double sn_canvas_get_zoom_rel(SnCanvas *cv);
double sn_canvas_get_scroll_y(SnCanvas *cv);
gboolean sn_canvas_text_editing(SnCanvas *cv);
typedef struct {
    double sample_us_avg, sample_us_max;
    double snap_ms_avg, snap_ms_max;
    double input_to_snap_ms_avg;
    double fps;
    guint frames, tiles, tiles_rendered;
} SnCanvasStats;
void sn_canvas_get_stats(SnCanvas *cv, SnCanvasStats *st);
void sn_canvas_reset_stats(SnCanvas *cv);
