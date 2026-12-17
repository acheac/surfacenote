/* SurfaceNote - data model implementation */
#include "model.h"
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <glib/gstdio.h>

/* ---------------------------------------------------------------- rects */
Rect rect_empty(void) { Rect r = { 1e18, 1e18, -1e18, -1e18 }; return r; }
gboolean rect_is_empty(const Rect *r) { return r->x1 < r->x0 || r->y1 < r->y0; }
gboolean rect_intersects(const Rect *a, const Rect *b)
{
    return !(a->x1 < b->x0 || b->x1 < a->x0 || a->y1 < b->y0 || b->y1 < a->y0);
}
void rect_union(Rect *a, const Rect *b)
{
    if (rect_is_empty(b)) return;
    if (b->x0 < a->x0) a->x0 = b->x0;
    if (b->y0 < a->y0) a->y0 = b->y0;
    if (b->x1 > a->x1) a->x1 = b->x1;
    if (b->y1 > a->y1) a->y1 = b->y1;
}

/* ---------------------------------------------------------------- items */
Item *item_new(ItemType t)
{
    Item *it = g_new0(Item, 1);
    it->ref = 1;
    it->type = t;
    it->color = 0xFF000000;
    return it;
}

Item *item_ref(Item *it) { it->ref++; return it; }

void item_unref(Item *it)
{
    if (!it || --it->ref > 0) return;
    g_free(it->pts);
    g_free(it->text);
    if (it->png) g_bytes_unref(it->png);
    if (it->surf) cairo_surface_destroy(it->surf);
    g_free(it);
}

Item *item_copy(const Item *s)
{
    Item *it = g_new0(Item, 1);
    *it = *s;
    it->ref = 1;
    it->hidden = FALSE;
    it->pts = s->npts ? g_memdup2(s->pts, sizeof(SPoint) * s->npts) : NULL;
    it->text = g_strdup(s->text);
    if (s->png) it->png = g_bytes_ref(s->png);
    if (s->surf) it->surf = cairo_surface_reference(s->surf);
    return it;
}

Item *item_transformed(const Item *src, double s, double tx, double ty)
{
    Item *it = item_copy(src);
    for (guint i = 0; i < it->npts; i++) {
        it->pts[i].x = (float)(it->pts[i].x * s + tx);
        it->pts[i].y = (float)(it->pts[i].y * s + ty);
        it->pts[i].w = (float)(it->pts[i].w * s);
    }
    it->x = it->x * s + tx;
    it->y = it->y * s + ty;
    it->w *= s;
    it->h *= s;
    it->font_size *= s;
    item_update_bbox(it);
    return it;
}

void item_update_bbox(Item *it)
{
    if (it->type == ITEM_STROKE) {
        Rect r = rect_empty();
        for (guint i = 0; i < it->npts; i++) {
            double h = it->pts[i].w * 0.5 + 0.5;
            Rect p = { it->pts[i].x - h, it->pts[i].y - h, it->pts[i].x + h, it->pts[i].y + h };
            rect_union(&r, &p);
        }
        it->bbox = r;
    } else {
        Rect r = { it->x, it->y, it->x + it->w, it->y + it->h };
        it->bbox = r;
    }
}

/* ---------------------------------------------------------------- pages */
Page *page_new(double w, double h, Template tpl, guint32 bg)
{
    Page *p = g_new0(Page, 1);
    p->w = w; p->h = h; p->tpl = tpl; p->bg = bg;
    p->pdf_page = -1;
    p->items = g_ptr_array_new_with_free_func((GDestroyNotify)item_unref);
    return p;
}

void page_free(Page *p)
{
    if (!p) return;
    g_ptr_array_unref(p->items);
    g_free(p);
}

void page_insert_item(Page *p, Item *it)
{
    guint i = p->items->len;
    while (i > 0 && ((Item *)p->items->pdata[i - 1])->z > it->z) i--;
    g_ptr_array_insert(p->items, (gint)i, item_ref(it));
}

gboolean page_remove_item(Page *p, Item *it) { return g_ptr_array_remove(p->items, it); }

int page_index_of(Page *p, Item *it)
{
    for (guint i = 0; i < p->items->len; i++)
        if (p->items->pdata[i] == it) return (int)i;
    return -1;
}

/* ---------------------------------------------------------------- notes */
const char *sn_data_dir(void)
{
    static char *d = NULL;
    if (!d) {
        d = g_build_filename(g_get_user_data_dir(), "surfacenote", NULL);
        g_mkdir_with_parents(d, 0700);
    }
    return d;
}

const char *sn_notes_dir(void)
{
    static char *d = NULL;
    if (!d) {
        d = g_build_filename(sn_data_dir(), "notes", NULL);
        g_mkdir_with_parents(d, 0700);
    }
    return d;
}

char *note_path(const char *id)
{
    char *f = g_strconcat(id, ".snote", NULL);
    char *p = g_build_filename(sn_notes_dir(), f, NULL);
    g_free(f);
    return p;
}

char *note_thumb_path(const char *id)
{
    char *f = g_strconcat(id, ".png", NULL);
    char *p = g_build_filename(sn_notes_dir(), f, NULL);
    g_free(f);
    return p;
}

Note *note_new(Template tpl, guint32 bg)
{
    Note *n = g_new0(Note, 1);
    n->id = g_uuid_string_random();
    n->title = g_strdup("");
    n->folder = g_strdup("");
    n->pdf_file = g_strdup("");
    n->created = n->modified = g_get_real_time() / 1000000;
    n->pages = g_ptr_array_new_with_free_func((GDestroyNotify)page_free);
    n->next_z = 1;
    if (tpl != (Template)-1) g_ptr_array_add(n->pages, page_new(A4_W, A4_H, tpl, bg));
    note_layout(n);
    return n;
}

void note_free(Note *n)
{
    if (!n) return;
    g_free(n->id); g_free(n->title); g_free(n->folder); g_free(n->pdf_file);
    g_ptr_array_unref(n->pages);
    if (n->pdf_doc) g_object_unref(n->pdf_doc);
    g_free(n);
}

void note_layout(Note *n)
{
    double maxw = A4_W;
    for (guint i = 0; i < n->pages->len; i++) {
        Page *p = n->pages->pdata[i];
        if (p->w > maxw) maxw = p->w;
    }
    double y = PAGE_GAP;
    for (guint i = 0; i < n->pages->len; i++) {
        Page *p = n->pages->pdata[i];
        p->x = (maxw - p->w) / 2.0;
        p->y = y;
        y += p->h + PAGE_GAP;
    }
    n->doc_w = maxw;
    n->doc_h = y;
}

int note_page_at(Note *n, double y)
{
    int best = 0;
    for (guint i = 0; i < n->pages->len; i++) {
        Page *p = n->pages->pdata[i];
        if (y >= p->y - PAGE_GAP / 2) best = (int)i;
    }
    return best;
}

guint64 note_next_z(Note *n) { return n->next_z++; }

guint note_count_items(Note *n)
{
    guint c = 0;
    for (guint i = 0; i < n->pages->len; i++) c += ((Page *)n->pages->pdata[i])->items->len;
    return c;
}

/* ------------------------------------------------------- serialization */
#define MAGIC "SNOTE\x01\x00\x00"
#define FMT_VERSION 1u

static void w_u8(GByteArray *b, guint8 v) { g_byte_array_append(b, &v, 1); }
static void w_u32(GByteArray *b, guint32 v) { v = GUINT32_TO_LE(v); g_byte_array_append(b, (guint8 *)&v, 4); }
static void w_u64(GByteArray *b, guint64 v) { v = GUINT64_TO_LE(v); g_byte_array_append(b, (guint8 *)&v, 8); }
static void w_f64(GByteArray *b, double d) { guint64 v; memcpy(&v, &d, 8); w_u64(b, v); }
static void w_f32(GByteArray *b, float f) { guint32 v; memcpy(&v, &f, 4); w_u32(b, v); }
static void w_str(GByteArray *b, const char *s)
{
    guint32 l = s ? (guint32)strlen(s) : 0;
    w_u32(b, l);
    if (l) g_byte_array_append(b, (const guint8 *)s, l);
}

typedef struct { const guint8 *d; gsize len, pos; gboolean err; } Rd;
static gboolean r_need(Rd *r, gsize n) { if (r->err || r->len - r->pos < n) { r->err = TRUE; return FALSE; } return TRUE; }
static guint8 r_u8(Rd *r) { if (!r_need(r, 1)) return 0; return r->d[r->pos++]; }
static guint32 r_u32(Rd *r) { guint32 v; if (!r_need(r, 4)) return 0; memcpy(&v, r->d + r->pos, 4); r->pos += 4; return GUINT32_FROM_LE(v); }
static guint64 r_u64(Rd *r) { guint64 v; if (!r_need(r, 8)) return 0; memcpy(&v, r->d + r->pos, 8); r->pos += 8; return GUINT64_FROM_LE(v); }
static double r_f64(Rd *r) { guint64 v = r_u64(r); double d; memcpy(&d, &v, 8); return d; }
static float r_f32(Rd *r) { guint32 v = r_u32(r); float f; memcpy(&f, &v, 4); return f; }
static char *r_str(Rd *r)
{
    guint32 l = r_u32(r);
    if (!r_need(r, l)) return g_strdup("");
    char *s = g_strndup((const char *)r->d + r->pos, l);
    r->pos += l;
    if (!g_utf8_validate(s, -1, NULL)) { g_free(s); s = g_strdup(""); }
    return s;
}

static void write_header(GByteArray *b, Note *n)
{
    g_byte_array_append(b, (const guint8 *)MAGIC, 8);
    w_u32(b, FMT_VERSION);
    w_str(b, n->title);
    w_str(b, n->folder);
    w_u64(b, (guint64)n->created);
    w_u64(b, (guint64)n->modified);
    w_u8(b, n->fav ? 1 : 0);
    w_u8(b, n->trashed ? 1 : 0);
    w_str(b, n->pdf_file);
    w_u64(b, n->next_z);
    w_u32(b, n->pages->len);
}

static gboolean read_header(Rd *r, Note *n)
{
    if (!r_need(r, 8) || memcmp(r->d, MAGIC, 8) != 0) return FALSE;
    r->pos = 8;
    guint32 ver = r_u32(r);
    if (ver != FMT_VERSION) return FALSE;
    g_free(n->title); n->title = r_str(r);
    g_free(n->folder); n->folder = r_str(r);
    n->created = (gint64)r_u64(r);
    n->modified = (gint64)r_u64(r);
    n->fav = r_u8(r) != 0;
    n->trashed = r_u8(r) != 0;
    g_free(n->pdf_file); n->pdf_file = r_str(r);
    n->next_z = r_u64(r);
    n->npages_hdr = (int)r_u32(r);
    return !r->err;
}

static GBytes *serialize(Note *n)
{
    GByteArray *b = g_byte_array_sized_new(65536);
    write_header(b, n);
    for (guint i = 0; i < n->pages->len; i++) {
        Page *p = n->pages->pdata[i];
        w_f64(b, p->w); w_f64(b, p->h);
        w_u32(b, p->tpl); w_u32(b, p->bg);
        w_u32(b, (guint32)p->pdf_page);
        w_u32(b, p->items->len);
        for (guint j = 0; j < p->items->len; j++) {
            Item *it = p->items->pdata[j];
            w_u8(b, (guint8)it->type);
            w_u64(b, it->z);
            w_u32(b, it->color);
            w_u32(b, it->flags);
            if (it->type == ITEM_STROKE) {
                w_u8(b, (guint8)it->pen);
                w_u32(b, it->npts);
                for (guint k = 0; k < it->npts; k++) {
                    w_f32(b, it->pts[k].x); w_f32(b, it->pts[k].y); w_f32(b, it->pts[k].w);
                }
            } else {
                w_f64(b, it->x); w_f64(b, it->y); w_f64(b, it->w); w_f64(b, it->h);
                w_f64(b, it->font_size);
                w_str(b, it->text);
                gsize l = it->png ? g_bytes_get_size(it->png) : 0;
                w_u32(b, (guint32)l);
                if (l) g_byte_array_append(b, g_bytes_get_data(it->png, NULL), (guint)l);
            }
        }
    }
    w_u32(b, 0x454E4421); /* "END!" trailer: detects truncated files */
    return g_byte_array_free_to_bytes(b);
}

gboolean note_save(Note *n, GError **err)
{
    char *path = note_path(n->id);
    GBytes *data = serialize(n);
    gboolean ok = g_file_set_contents_full(path, g_bytes_get_data(data, NULL), (gssize)g_bytes_get_size(data),
                                           G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
    g_bytes_unref(data);
    g_free(path);
    return ok;
}

Note *note_load(const char *path, GError **err)
{
    gchar *data; gsize len;
    if (!g_file_get_contents(path, &data, &len, err)) return NULL;
    Rd r = { (const guint8 *)data, len, 0, FALSE };
    Note *n = note_new((Template)-1, 0);
    char *base = g_path_get_basename(path);
    char *dot = strrchr(base, '.');
    if (dot) *dot = 0;
    g_free(n->id); n->id = base;
    if (!read_header(&r, n)) goto bad;
    for (int i = 0; i < n->npages_hdr && !r.err; i++) {
        double w = r_f64(&r), h = r_f64(&r);
        Template tpl = (Template)r_u32(&r);
        guint32 bg = r_u32(&r);
        if (tpl >= TPL_N) tpl = TPL_BLANK;
        if (!(w > 1 && w < 100000 && h > 1 && h < 100000)) goto bad;
        Page *p = page_new(w, h, tpl, bg);
        p->pdf_page = (int)r_u32(&r);
        g_ptr_array_add(n->pages, p);
        guint32 ni = r_u32(&r);
        for (guint32 j = 0; j < ni && !r.err; j++) {
            ItemType t = (ItemType)r_u8(&r);
            if (t > ITEM_IMAGE) goto bad;
            Item *it = item_new(t);
            it->z = r_u64(&r);
            it->color = r_u32(&r);
            it->flags = r_u32(&r);
            if (t == ITEM_STROKE) {
                it->pen = (PenType)r_u8(&r);
                if (it->pen >= PEN_N) it->pen = PEN_BALL;
                guint32 np = r_u32(&r);
                if (!r_need(&r, (gsize)np * 12)) { item_unref(it); goto bad; }
                it->npts = np;
                it->pts = g_new(SPoint, np ? np : 1);
                for (guint32 k = 0; k < np; k++) {
                    it->pts[k].x = r_f32(&r); it->pts[k].y = r_f32(&r); it->pts[k].w = r_f32(&r);
                }
            } else {
                it->x = r_f64(&r); it->y = r_f64(&r); it->w = r_f64(&r); it->h = r_f64(&r);
                it->font_size = r_f64(&r);
                it->text = r_str(&r);
                guint32 l = r_u32(&r);
                if (l) {
                    if (!r_need(&r, l)) { item_unref(it); goto bad; }
                    it->png = g_bytes_new(r.d + r.pos, l);
                    r.pos += l;
                }
            }
            item_update_bbox(it);
            if (it->z >= n->next_z) n->next_z = it->z + 1;
            g_ptr_array_add(p->items, it);   /* file order == z order */
        }
    }
    if (r.err || r_u32(&r) != 0x454E4421) goto bad;
    if (n->pages->len == 0) g_ptr_array_add(n->pages, page_new(A4_W, A4_H, TPL_BLANK, 0xFFFFFFFF));
    g_free(data);
    note_layout(n);
    return n;
bad:
    g_free(data);
    note_free(n);
    g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "笔记文件已损坏: %s", path);
    return NULL;
}

Note *note_load_header(const char *path)
{
    FILE *f = g_fopen(path, "rb");
    if (!f) return NULL;
    guint8 *buf = g_malloc(65536);
    gsize len = fread(buf, 1, 65536, f);
    fclose(f);
    Rd r = { buf, len, 0, FALSE };
    Note *n = note_new((Template)-1, 0);
    char *base = g_path_get_basename(path);
    char *dot = strrchr(base, '.');
    if (dot) *dot = 0;
    g_free(n->id); n->id = base;
    gboolean ok = read_header(&r, n);
    g_free(buf);
    if (!ok) { note_free(n); return NULL; }
    return n;
}

gboolean note_delete_files(Note *n)
{
    char *p = note_path(n->id), *t = note_thumb_path(n->id);
    g_unlink(p); g_unlink(t);
    if (n->pdf_file && *n->pdf_file) {
        char *pdf = g_build_filename(sn_notes_dir(), n->pdf_file, NULL);
        g_unlink(pdf);
        g_free(pdf);
    }
    g_free(p); g_free(t);
    return TRUE;
}

/* ---------------------------------------------------------------- undo */
#define UNDO_LIMIT 300

UndoStack *undo_stack_new(void)
{
    UndoStack *s = g_new0(UndoStack, 1);
    s->undo = g_ptr_array_new_with_free_func((GDestroyNotify)undo_entry_free);
    s->redo = g_ptr_array_new_with_free_func((GDestroyNotify)undo_entry_free);
    return s;
}

void undo_stack_clear(UndoStack *s)
{
    g_ptr_array_set_size(s->undo, 0);
    g_ptr_array_set_size(s->redo, 0);
}

void undo_stack_free(UndoStack *s)
{
    if (!s) return;
    g_ptr_array_unref(s->undo);
    g_ptr_array_unref(s->redo);
    g_free(s);
}

static void pitem_clear(gpointer p) { item_unref(((PItem *)p)->item); }

UndoEntry *undo_entry_new(UndoKind k)
{
    UndoEntry *e = g_new0(UndoEntry, 1);
    e->kind = k;
    e->removed = g_array_new(FALSE, FALSE, sizeof(PItem));
    e->added = g_array_new(FALSE, FALSE, sizeof(PItem));
    g_array_set_clear_func(e->removed, pitem_clear);
    g_array_set_clear_func(e->added, pitem_clear);
    return e;
}

void undo_entry_free(UndoEntry *e)
{
    if (!e) return;
    g_array_unref(e->removed);
    g_array_unref(e->added);
    if (e->owns_page) page_free(e->page);
    g_free(e);
}

void undo_do_add(UndoEntry *e, Note *n, int page, Item *it)
{
    page_insert_item(n->pages->pdata[page], it);
    PItem pi = { page, item_ref(it) };
    g_array_append_val(e->added, pi);
}

void undo_do_remove(UndoEntry *e, Note *n, int page, Item *it)
{
    /* removing something added in this same entry: just forget it */
    for (guint i = 0; i < e->added->len; i++) {
        PItem *pi = &g_array_index(e->added, PItem, i);
        if (pi->item == it) {
            page_remove_item(n->pages->pdata[page], it);
            g_array_remove_index(e->added, i);
            return;
        }
    }
    PItem pi = { page, item_ref(it) };
    g_array_append_val(e->removed, pi);
    page_remove_item(n->pages->pdata[page], it);
}

gboolean undo_entry_empty(UndoEntry *e)
{
    return e->kind == UNDO_ITEMS && e->removed->len == 0 && e->added->len == 0;
}

void undo_push(UndoStack *s, UndoEntry *e)
{
    if (undo_entry_empty(e)) { undo_entry_free(e); return; }
    g_ptr_array_add(s->undo, e);
    g_ptr_array_set_size(s->redo, 0);
    while (s->undo->len > UNDO_LIMIT) g_ptr_array_remove_index(s->undo, 0);
}

static void dirty_add(Note *n, Rect *dirty, int page, Item *it)
{
    if (!dirty || page < 0 || (guint)page >= n->pages->len) return;
    Page *p = n->pages->pdata[page];
    Rect r = { it->bbox.x0 + p->x, it->bbox.y0 + p->y, it->bbox.x1 + p->x, it->bbox.y1 + p->y };
    rect_union(dirty, &r);
}

static void apply(UndoEntry *e, Note *n, gboolean reverse, Rect *dirty, gboolean *relayout)
{
    if (e->kind == UNDO_ITEMS) {
        GArray *rm = reverse ? e->added : e->removed;
        GArray *ad = reverse ? e->removed : e->added;
        for (guint i = 0; i < rm->len; i++) {
            PItem *pi = &g_array_index(rm, PItem, i);
            dirty_add(n, dirty, pi->page, pi->item);
            page_remove_item(n->pages->pdata[pi->page], pi->item);
        }
        for (guint i = 0; i < ad->len; i++) {
            PItem *pi = &g_array_index(ad, PItem, i);
            pi->item->hidden = FALSE;
            page_insert_item(n->pages->pdata[pi->page], pi->item);
            dirty_add(n, dirty, pi->page, pi->item);
        }
        return;
    }
    gboolean insert = (e->kind == UNDO_PAGE_ADD) != reverse;
    if (insert) {
        g_ptr_array_insert(n->pages, e->page_index, e->page);
        e->owns_page = FALSE;
    } else {
        g_ptr_array_steal_index(n->pages, (guint)e->page_index);
        e->owns_page = TRUE;
    }
    note_layout(n);
    if (relayout) *relayout = TRUE;
}

gboolean undo_undo(UndoStack *s, Note *n, Rect *dirty, gboolean *relayout)
{
    if (!s->undo->len) return FALSE;
    UndoEntry *e = g_ptr_array_steal_index(s->undo, s->undo->len - 1);
    apply(e, n, TRUE, dirty, relayout);
    g_ptr_array_add(s->redo, e);
    return TRUE;
}

gboolean undo_redo(UndoStack *s, Note *n, Rect *dirty, gboolean *relayout)
{
    if (!s->redo->len) return FALSE;
    UndoEntry *e = g_ptr_array_steal_index(s->redo, s->redo->len - 1);
    apply(e, n, FALSE, dirty, relayout);
    g_ptr_array_add(s->undo, e);
    return TRUE;
}

void undo_page_add(UndoStack *s, Note *n, int index, Page *p)
{
    UndoEntry *e = undo_entry_new(UNDO_PAGE_ADD);
    e->page_index = index;
    e->page = p;
    g_ptr_array_insert(n->pages, index, p);
    note_layout(n);
    undo_push(s, e);
}

void undo_page_delete(UndoStack *s, Note *n, int index)
{
    if (n->pages->len <= 1) return;
    UndoEntry *e = undo_entry_new(UNDO_PAGE_DEL);
    e->page_index = index;
    e->page = g_ptr_array_steal_index(n->pages, (guint)index);
    e->owns_page = TRUE;
    note_layout(n);
    undo_push(s, e);
}
