/* SurfaceNote - rendering of strokes, pages, export */
#pragma once
#include "model.h"

/* Add the outline of segment i (pts[i-1] -> pts[i]; i==0: start dot) to the current path.
 * Uses pts[i-2] and pts[i+1] (when they exist) for centripetal Catmull-Rom smoothing.
 * dpu = device pixels per document unit (controls subdivision). */
void sn_path_segment(cairo_t *cr, const SPoint *pts, guint n, guint i, gboolean straight, double dpu);
void sn_set_color(cairo_t *cr, guint32 argb, gboolean opaque);

/* Render one item in page-local coordinates. clip (page-local) may be NULL. */
void sn_render_item(cairo_t *cr, Item *it, double dpu, const Rect *clip);
/* Page background, template and PDF page, page-local coordinates */
void sn_render_page_bg(cairo_t *cr, Note *n, Page *p, double dpu, const Rect *clip, gboolean vector);
void sn_render_page(cairo_t *cr, Note *n, Page *p, double dpu, gboolean vector);

void sn_text_measure(Item *it);
GObject *sn_note_pdf(Note *n);             /* PopplerDocument* */
void sn_pdf_cache_drop(Note *n);

gboolean sn_export_pdf(Note *n, const char *path, GError **err);
gboolean sn_export_png(Note *n, int page, const char *path, double scale, GError **err);
gboolean sn_write_thumbnail(Note *n);
/* creates a new note from a PDF file (copies the file into the notes dir) */
Note *sn_import_pdf(const char *path, GError **err);
