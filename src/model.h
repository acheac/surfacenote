/* SurfaceNote - data model: notes, pages, items, undo history, file format */
#pragma once
#include <glib.h>
#include <glib-object.h>
#include <cairo.h>

#define PAGE_GAP 24.0
#define A4_W 595.0
#define A4_H 842.0
#define ADD_PAGE_H 72.0

typedef enum { PEN_BALL, PEN_FOUNTAIN, PEN_PENCIL, PEN_BRUSH, PEN_CALLI, PEN_HIGHLIGHT, PEN_N } PenType;
typedef enum { ITEM_STROKE, ITEM_TEXT, ITEM_IMAGE } ItemType;
typedef enum { TPL_BLANK, TPL_LINED, TPL_GRID, TPL_DOTS, TPL_N } Template;

#define STROKE_STRAIGHT 1u /* polyline (shapes): no spline smoothing */

typedef struct { float x, y, w; } SPoint;   /* w = stroke diameter at this point */
typedef struct { double x0, y0, x1, y1; } Rect;

typedef struct {
    int ref;
    ItemType type;
    guint64 z;
    guint32 color;          /* 0xAARRGGBB */
    guint32 flags;
    Rect bbox;              /* page-local */
    gboolean hidden;        /* transient (selection / text editing) */
    /* stroke */
    PenType pen;
    SPoint *pts;
    guint npts;
    /* text / image */
    double x, y, w, h;
    double font_size;
    char *text;
    GBytes *png;
    cairo_surface_t *surf;  /* decoded image cache */
} Item;

typedef struct {
    double w, h;
    Template tpl;
    guint32 bg;
    int pdf_page;           /* -1 = none */
    GPtrArray *items;       /* Item*, sorted by z */
    double x, y;            /* layout position in document */
} Page;

typedef struct {
    char *id, *title, *folder, *pdf_file;
    gint64 created, modified;
    gboolean fav, trashed;
    int npages_hdr;         /* page count read from header */
    GPtrArray *pages;       /* Page* */
    guint64 next_z;
    double doc_w, doc_h;
    GObject *pdf_doc;       /* PopplerDocument*, lazily opened */
} Note;

/* items */
Item *item_new(ItemType t);
Item *item_ref(Item *it);
void item_unref(Item *it);
Item *item_copy(const Item *src);
Item *item_transformed(const Item *src, double s, double tx, double ty);
void item_update_bbox(Item *it);
gboolean rect_intersects(const Rect *a, const Rect *b);
void rect_union(Rect *a, const Rect *b);
Rect rect_empty(void);
gboolean rect_is_empty(const Rect *r);

/* pages */
Page *page_new(double w, double h, Template tpl, guint32 bg);
void page_free(Page *p);
void page_insert_item(Page *p, Item *it);   /* adds a ref */
gboolean page_remove_item(Page *p, Item *it);
int page_index_of(Page *p, Item *it);

/* notes */
const char *sn_data_dir(void);
const char *sn_notes_dir(void);
Note *note_new(Template tpl, guint32 bg);
void note_free(Note *n);
void note_layout(Note *n);
int note_page_at(Note *n, double doc_y);
guint64 note_next_z(Note *n);
char *note_path(const char *id);
char *note_thumb_path(const char *id);
gboolean note_save(Note *n, GError **err);
Note *note_load(const char *path, GError **err);
Note *note_load_header(const char *path);
gboolean note_delete_files(Note *n);
guint note_count_items(Note *n);

/* undo */
typedef enum { UNDO_ITEMS, UNDO_PAGE_ADD, UNDO_PAGE_DEL } UndoKind;
typedef struct { int page; Item *item; } PItem;
typedef struct {
    UndoKind kind;
    GArray *removed, *added;   /* PItem */
    int page_index;
    Page *page;
    gboolean owns_page;
} UndoEntry;
typedef struct { GPtrArray *undo, *redo; } UndoStack;

UndoStack *undo_stack_new(void);
void undo_stack_free(UndoStack *s);
void undo_stack_clear(UndoStack *s);
UndoEntry *undo_entry_new(UndoKind k);
void undo_entry_free(UndoEntry *e);
/* perform + record */
void undo_do_add(UndoEntry *e, Note *n, int page, Item *it);
void undo_do_remove(UndoEntry *e, Note *n, int page, Item *it);
gboolean undo_entry_empty(UndoEntry *e);
void undo_push(UndoStack *s, UndoEntry *e);   /* frees e if empty */
/* returns FALSE if nothing to do. dirty: doc-space union; relayout set when pages changed */
gboolean undo_undo(UndoStack *s, Note *n, Rect *dirty, gboolean *relayout);
gboolean undo_redo(UndoStack *s, Note *n, Rect *dirty, gboolean *relayout);
/* page ops (recorded) */
void undo_page_add(UndoStack *s, Note *n, int index, Page *p);
void undo_page_delete(UndoStack *s, Note *n, int index);
