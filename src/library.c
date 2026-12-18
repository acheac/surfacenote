/* SurfaceNote - notes library (home screen) */
#include "library.h"
#include "compat.h"
#include "app.h"
#include "render.h"
#include "settings.h"
#include <string.h>
#include <glib/gstdio.h>

typedef enum { F_ALL, F_FAV, F_FOLDER, F_TRASH } FilterKind;

struct _SnLibrary {
    GtkWindow *win;
    SnOpenNoteCb open_cb;
    gpointer open_data;
    GtkWidget *page, *split, *newfolder, *sidebar, *flow, *stack, *search_entry, *search_bar, *toast, *big_title, *big_sub;
    GtkWidget *fab, *empty_trash_btn, *empty_page;
    GPtrArray *notes;          /* Note* headers */
    FilterKind fk;
    char *folder;
    char *query;
    gboolean building;
};

void sn_library_toast(SnLibrary *lib, const char *msg)
{
    adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(lib->toast), adw_toast_new(msg));
}

static Note *find_header(SnLibrary *lib, const char *id)
{
    for (guint i = 0; i < lib->notes->len; i++) {
        Note *n = lib->notes->pdata[i];
        if (!strcmp(n->id, id)) return n;
    }
    return NULL;
}

static void scan(SnLibrary *lib)
{
    g_ptr_array_set_size(lib->notes, 0);
    GDir *d = g_dir_open(sn_notes_dir(), 0, NULL);
    if (!d) return;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        if (!g_str_has_suffix(name, ".snote")) continue;
        char *p = g_build_filename(sn_notes_dir(), name, NULL);
        Note *n = note_load_header(p);
        if (n) g_ptr_array_add(lib->notes, n);
        g_free(p);
    }
    g_dir_close(d);
}

static int cmp_notes(gconstpointer a, gconstpointer b)
{
    const Note *x = *(Note *const *)a, *y = *(Note *const *)b;
    switch (sn_settings()->sort) {
    case SORT_CREATED: return x->created < y->created ? 1 : x->created > y->created ? -1 : 0;
    case SORT_TITLE: return g_utf8_collate(x->title, y->title);
    default: return x->modified < y->modified ? 1 : x->modified > y->modified ? -1 : 0;
    }
}

static gboolean matches(SnLibrary *lib, Note *n)
{
    switch (lib->fk) {
    case F_TRASH: if (!n->trashed) return FALSE; break;
    case F_FAV: if (n->trashed || !n->fav) return FALSE; break;
    case F_FOLDER: if (n->trashed || g_strcmp0(n->folder, lib->folder) != 0) return FALSE; break;
    default: if (n->trashed) return FALSE;
    }
    if (lib->query && *lib->query) {
        char *t = g_utf8_casefold(n->title ? n->title : "", -1), *q = g_utf8_casefold(lib->query, -1);
        gboolean ok = strstr(t, q) != NULL;
        g_free(t); g_free(q);
        if (!ok) return FALSE;
    }
    return TRUE;
}

/* --------------------------------------------------------- note meta edits */
typedef void (*MetaFn)(Note *n, gpointer data);

static gboolean edit_meta(SnLibrary *lib, const char *id, MetaFn fn, gpointer data)
{
    char *p = note_path(id);
    GError *e = NULL;
    Note *n = note_load(p, &e);
    g_free(p);
    if (!n) {
        sn_library_toast(lib, e ? e->message : "无法打开笔记");
        g_clear_error(&e);
        return FALSE;
    }
    fn(n, data);
    gboolean ok = note_save(n, NULL);
    note_free(n);
    if (!ok) sn_library_toast(lib, "保存失败");
    return ok;
}

static void m_title(Note *n, gpointer d) { g_free(n->title); n->title = g_strdup(d); }
static void m_fav(Note *n, gpointer d) { (void)d; n->fav = !n->fav; }
static void m_trash(Note *n, gpointer d) { n->trashed = GPOINTER_TO_INT(d); }
static void m_folder(Note *n, gpointer d) { g_free(n->folder); n->folder = g_strdup(d); }

/* ---------------------------------------------------------------- cards */
static void thumb_draw(GtkDrawingArea *da, cairo_t *cr, int w, int h, gpointer d)
{
    cairo_surface_t *img = d;
    int iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img);
    if (iw <= 0 || ih <= 0 || w <= 0 || h <= 0) return;
    double r = 16, sc = MAX((double)w / iw, (double)h / ih);
    cairo_new_sub_path(cr);
    cairo_arc(cr, w - r, r, r, -G_PI / 2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, G_PI / 2);
    cairo_arc(cr, r, h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
    cairo_clip(cr);
    cairo_translate(cr, (w - iw * sc) / 2, (h - ih * sc) / 2);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
}

static GtkWidget *thumb_new(const char *path)
{
    cairo_surface_t *img = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(img); return NULL; }
    GtkWidget *da = gtk_drawing_area_new();
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(da), thumb_draw, img, (GDestroyNotify)cairo_surface_destroy);
    return da;
}

static void card_menu(SnLibrary *lib, GtkWidget *card, double x, double y);

static void card_right_click(GtkGestureClick *g, int n, double x, double y, SnLibrary *lib)
{
    (void)n;
    card_menu(lib, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g)), x, y);
}

static void card_long_press(GtkGestureLongPress *g, double x, double y, SnLibrary *lib)
{
    card_menu(lib, gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g)), x, y);
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}

static GtkWidget *make_card(SnLibrary *lib, Note *n)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(box, "sn-card");
    GtkWidget *ov = gtk_overlay_new();
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(frame, "sn-thumb");
    gtk_widget_set_size_request(frame, 168, 224);
    char *tp = note_thumb_path(n->id);
    GtkWidget *pic = g_file_test(tp, G_FILE_TEST_EXISTS) ? thumb_new(tp) : NULL;
    if (!pic) {
        pic = gtk_image_new_from_icon_name("x-office-document-symbolic");
        gtk_image_set_pixel_size(GTK_IMAGE(pic), 48);
        gtk_widget_add_css_class(pic, "dim-label");
    }
    g_free(tp);
    gtk_widget_set_vexpand(pic, TRUE);
    gtk_widget_set_hexpand(pic, TRUE);
    gtk_box_append(GTK_BOX(frame), pic);
    gtk_overlay_set_child(GTK_OVERLAY(ov), frame);
    if (n->fav) {
        GtkWidget *star = gtk_image_new_from_icon_name("starred-symbolic");
        gtk_widget_add_css_class(star, "sn-star");
        gtk_widget_set_halign(star, GTK_ALIGN_END);
        gtk_widget_set_valign(star, GTK_ALIGN_START);
        gtk_widget_set_margin_top(star, 6);
        gtk_widget_set_margin_end(star, 6);
        gtk_overlay_add_overlay(GTK_OVERLAY(ov), star);
    }
    if (n->pdf_file && *n->pdf_file) {
        GtkWidget *tag = gtk_label_new("PDF");
        gtk_widget_add_css_class(tag, "sn-tag");
        gtk_widget_set_halign(tag, GTK_ALIGN_START);
        gtk_widget_set_valign(tag, GTK_ALIGN_END);
        gtk_widget_set_margin_start(tag, 6);
        gtk_widget_set_margin_bottom(tag, 6);
        gtk_overlay_add_overlay(GTK_OVERLAY(ov), tag);
    }
    gtk_box_append(GTK_BOX(box), ov);
    GtkWidget *t = gtk_label_new(n->title && *n->title ? n->title : "无标题");
    gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(t), 16);
    gtk_widget_add_css_class(t, "sn-cardtitle");
    gtk_box_append(GTK_BOX(box), t);
    GDateTime *dt = g_date_time_new_from_unix_local(n->modified);
    char *ds = dt ? g_date_time_format(dt, "%Y/%m/%d %H:%M") : g_strdup("");
    GtkWidget *dl = gtk_label_new(ds);
    gtk_widget_add_css_class(dl, "dim-label");
    gtk_widget_add_css_class(dl, "caption");
    gtk_box_append(GTK_BOX(box), dl);
    g_free(ds);
    if (dt) g_date_time_unref(dt);
    g_object_set_data_full(G_OBJECT(box), "sn-id", g_strdup(n->id), g_free);
    GtkGesture *rc = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(rc), GDK_BUTTON_SECONDARY);
    g_signal_connect(rc, "pressed", G_CALLBACK(card_right_click), lib);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(rc));
    GtkGesture *lp = gtk_gesture_long_press_new();
    gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(lp), TRUE);
    g_signal_connect(lp, "pressed", G_CALLBACK(card_long_press), lib);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(lp));
    return box;
}

static void popover_closed(GtkPopover *p, gpointer d)
{
    (void)d;
    sn_idle_unparent(GTK_WIDGET(p));
}

static void card_menu(SnLibrary *lib, GtkWidget *card, double x, double y)
{
    const char *id = g_object_get_data(G_OBJECT(card), "sn-id");
    Note *n = find_header(lib, id);
    if (!n) return;
    GMenu *m = g_menu_new();
#define ADD(label, act) do { GMenuItem *it = g_menu_item_new(label, NULL); \
        g_menu_item_set_action_and_target_value(it, act, g_variant_new_string(id)); \
        g_menu_append_item(m, it); g_object_unref(it); } while (0)
    if (n->trashed) {
        ADD("恢复", "lib.restore");
        ADD("永久删除", "lib.purge");
    } else {
        ADD("打开", "lib.open");
        ADD("重命名…", "lib.rename");
        ADD(n->fav ? "取消收藏" : "收藏", "lib.fav");
        ADD("移动到文件夹…", "lib.move");
        ADD("导出为 PDF…", "lib.export");
        ADD("移到回收站", "lib.trash");
    }
#undef ADD
    GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
    g_object_unref(m);
    gtk_widget_set_parent(pop, card);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){ (int)x, (int)y, 1, 1 });
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), TRUE);
    g_signal_connect(pop, "closed", G_CALLBACK(popover_closed), NULL);
    gtk_popover_popup(GTK_POPOVER(pop));
}

static void open_note_id(SnLibrary *lib, const char *id)
{
    char *p = note_path(id);
    GError *e = NULL;
    Note *n = note_load(p, &e);
    g_free(p);
    if (!n) {
        sn_library_toast(lib, e ? e->message : "无法打开笔记");
        g_clear_error(&e);
        return;
    }
    lib->open_cb(n, lib->open_data);
}

static void child_activated(GtkFlowBox *fb, GtkFlowBoxChild *ch, SnLibrary *lib)
{
    (void)fb;
    GtkWidget *card = gtk_flow_box_child_get_child(ch);
    const char *id = g_object_get_data(G_OBJECT(card), "sn-id");
    Note *n = find_header(lib, id);
    if (!n) return;
    if (n->trashed) {
        graphene_rect_t b;
        if (gtk_widget_compute_bounds(card, card, &b)) card_menu(lib, card, b.size.width / 2, b.size.height / 2);
        return;
    }
    open_note_id(lib, id);
}

/* -------------------------------------------------------------- sidebar */
static GtkWidget *side_row(const char *icon, const char *label, guint count, const char *key)
{
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_start(box, 6); gtk_widget_set_margin_end(box, 6);
    gtk_widget_set_margin_top(box, 6); gtk_widget_set_margin_bottom(box, 6);
    gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon));
    GtkWidget *l = gtk_label_new(label);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(l, TRUE);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), l);
    char buf[16];
    g_snprintf(buf, sizeof buf, "%u", count);
    GtkWidget *c = gtk_label_new(buf);
    gtk_widget_add_css_class(c, "dim-label");
    gtk_box_append(GTK_BOX(box), c);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    g_object_set_data_full(G_OBJECT(row), "sn-key", g_strdup(key), g_free);
    return row;
}

static void folder_menu(SnLibrary *lib, GtkWidget *row, const char *folder, double x, double y)
{
    GMenu *m = g_menu_new();
    GMenuItem *it = g_menu_item_new("重命名文件夹…", NULL);
    g_menu_item_set_action_and_target_value(it, "lib.folder-rename", g_variant_new_string(folder));
    g_menu_append_item(m, it); g_object_unref(it);
    it = g_menu_item_new("删除文件夹（笔记保留）", NULL);
    g_menu_item_set_action_and_target_value(it, "lib.folder-delete", g_variant_new_string(folder));
    g_menu_append_item(m, it); g_object_unref(it);
    GtkWidget *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(m));
    g_object_unref(m);
    gtk_widget_set_parent(pop, row);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){ (int)x, (int)y, 1, 1 });
    g_signal_connect(pop, "closed", G_CALLBACK(popover_closed), NULL);
    gtk_popover_popup(GTK_POPOVER(pop));
    (void)lib;
}

static void folder_row_click(GtkGestureClick *g, int n, double x, double y, SnLibrary *lib)
{
    (void)n;
    GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    const char *key = g_object_get_data(G_OBJECT(row), "sn-key");
    if (key && g_str_has_prefix(key, "f:")) folder_menu(lib, row, key + 2, x, y);
}

static void folder_row_long(GtkGestureLongPress *g, double x, double y, SnLibrary *lib)
{
    GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    const char *key = g_object_get_data(G_OBJECT(row), "sn-key");
    if (key && g_str_has_prefix(key, "f:")) folder_menu(lib, row, key + 2, x, y);
}

static void rebuild_cards(SnLibrary *lib);

static void row_selected(GtkListBox *lb, GtkListBoxRow *row, SnLibrary *lib)
{
    (void)lb;
    if (lib->building || !row) return;
    const char *key = g_object_get_data(G_OBJECT(row), "sn-key");
    if (!key) return;
    g_free(lib->folder);
    lib->folder = NULL;
    if (!strcmp(key, "all")) lib->fk = F_ALL;
    else if (!strcmp(key, "fav")) lib->fk = F_FAV;
    else if (!strcmp(key, "trash")) lib->fk = F_TRASH;
    else { lib->fk = F_FOLDER; lib->folder = g_strdup(key + 2); }
    rebuild_cards(lib);
    if (adw_flap_get_folded(ADW_FLAP(lib->split)))
        adw_flap_set_reveal_flap(ADW_FLAP(lib->split), FALSE);
}

static void rebuild_sidebar(SnLibrary *lib)
{
    lib->building = TRUE;
    sn_list_box_clear(GTK_LIST_BOX(lib->sidebar));
    guint all = 0, fav = 0, trash = 0;
    for (guint i = 0; i < lib->notes->len; i++) {
        Note *n = lib->notes->pdata[i];
        if (n->trashed) trash++;
        else { all++; if (n->fav) fav++; }
    }
    char *selkey = lib->fk == F_ALL ? g_strdup("all") : lib->fk == F_FAV ? g_strdup("fav") :
                   lib->fk == F_TRASH ? g_strdup("trash") : g_strconcat("f:", lib->folder, NULL);
    GtkWidget *sel = NULL, *r;
    r = side_row("view-grid-symbolic", "全部笔记", all, "all");
    gtk_list_box_append(GTK_LIST_BOX(lib->sidebar), r);
    if (!strcmp(selkey, "all")) sel = r;
    r = side_row("starred-symbolic", "收藏", fav, "fav");
    gtk_list_box_append(GTK_LIST_BOX(lib->sidebar), r);
    if (!strcmp(selkey, "fav")) sel = r;
    GPtrArray *folders = sn_settings()->folders;
    /* folders referenced by notes but missing in settings get re-added */
    for (guint i = 0; i < lib->notes->len; i++) {
        Note *n = lib->notes->pdata[i];
        if (!n->folder || !*n->folder) continue;
        gboolean found = FALSE;
        for (guint j = 0; j < folders->len; j++) if (!strcmp(folders->pdata[j], n->folder)) found = TRUE;
        if (!found) g_ptr_array_add(folders, g_strdup(n->folder));
    }
    for (guint j = 0; j < folders->len; j++) {
        const char *f = folders->pdata[j];
        guint c = 0;
        for (guint i = 0; i < lib->notes->len; i++) {
            Note *n = lib->notes->pdata[i];
            if (!n->trashed && !g_strcmp0(n->folder, f)) c++;
        }
        char *key = g_strconcat("f:", f, NULL);
        r = side_row("folder-symbolic", f, c, key);
        GtkGesture *rc = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(rc), GDK_BUTTON_SECONDARY);
        g_signal_connect(rc, "pressed", G_CALLBACK(folder_row_click), lib);
        gtk_widget_add_controller(r, GTK_EVENT_CONTROLLER(rc));
        GtkGesture *lp = gtk_gesture_long_press_new();
        gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(lp), TRUE);
        g_signal_connect(lp, "pressed", G_CALLBACK(folder_row_long), lib);
        gtk_widget_add_controller(r, GTK_EVENT_CONTROLLER(lp));
        gtk_list_box_append(GTK_LIST_BOX(lib->sidebar), r);
        if (!strcmp(selkey, key)) sel = r;
        g_free(key);
    }
    r = side_row("user-trash-symbolic", "回收站", trash, "trash");
    gtk_list_box_append(GTK_LIST_BOX(lib->sidebar), r);
    if (!strcmp(selkey, "trash")) sel = r;
    if (!sel) { lib->fk = F_ALL; sel = gtk_widget_get_first_child(lib->sidebar); }
    gtk_list_box_select_row(GTK_LIST_BOX(lib->sidebar), GTK_LIST_BOX_ROW(sel));
    g_free(selkey);
    lib->building = FALSE;
}

static void rebuild_cards(SnLibrary *lib)
{
    sn_flow_box_clear(GTK_FLOW_BOX(lib->flow));
    g_ptr_array_sort(lib->notes, cmp_notes);
    guint shown = 0;
    for (guint i = 0; i < lib->notes->len; i++) {
        Note *n = lib->notes->pdata[i];
        if (!matches(lib, n)) continue;
        gtk_flow_box_append(GTK_FLOW_BOX(lib->flow), make_card(lib, n));
        shown++;
    }
    const char *title = lib->fk == F_ALL ? "全部笔记" : lib->fk == F_FAV ? "收藏" : lib->fk == F_TRASH ? "回收站" : lib->folder;
    char sub[64];
    g_snprintf(sub, sizeof sub, "%u 条笔记", shown);
    gtk_label_set_text(GTK_LABEL(lib->big_title), title);
    gtk_label_set_text(GTK_LABEL(lib->big_sub), sub);
    gtk_widget_set_visible(lib->fab, lib->fk != F_TRASH);
    gtk_widget_set_visible(lib->empty_trash_btn, lib->fk == F_TRASH && shown > 0);
    if (shown) gtk_stack_set_visible_child_name(GTK_STACK(lib->stack), "grid");
    else {
        AdwStatusPage *sp = ADW_STATUS_PAGE(lib->empty_page);
        if (lib->query && *lib->query) {
            adw_status_page_set_title(sp, "没有匹配的笔记");
            adw_status_page_set_description(sp, "试试其他关键词");
        } else if (lib->fk == F_TRASH) {
            adw_status_page_set_title(sp, "回收站是空的");
            adw_status_page_set_description(sp, "");
        } else {
            adw_status_page_set_title(sp, "还没有笔记");
            adw_status_page_set_description(sp, "点击右下角的「新建」按钮开始手写笔记，\n或在菜单中导入 PDF 进行批注。");
        }
        gtk_stack_set_visible_child_name(GTK_STACK(lib->stack), "empty");
    }
}

void sn_library_refresh(SnLibrary *lib)
{
    scan(lib);
    rebuild_sidebar(lib);
    rebuild_cards(lib);
}

guint sn_library_count(SnLibrary *lib)
{
    guint c = 0;
    for (guint i = 0; i < lib->notes->len; i++) if (!((Note *)lib->notes->pdata[i])->trashed) c++;
    return c;
}

/* ------------------------------------------------------------- dialogs */
typedef struct { SnLibrary *lib; char *id; GtkWidget *entry; GtkWidget *dd; GStrv folders; int kind; } DlgCtx;

static void dlg_ctx_free(DlgCtx *c) { g_free(c->id); g_strfreev(c->folders); g_free(c); }

static void entry_dialog_response(const char *resp, gpointer data)
{
    DlgCtx *c = data;
    if (!strcmp(resp, "ok")) {
        const char *t = gtk_editable_get_text(GTK_EDITABLE(c->entry));
        char *v = g_strstrip(g_strdup(t));
        if (c->kind == 0) {                      /* rename note */
            edit_meta(c->lib, c->id, m_title, v);
        } else if (c->kind == 1 && *v) {         /* new folder */
            GPtrArray *f = sn_settings()->folders;
            gboolean exists = FALSE;
            for (guint i = 0; i < f->len; i++) if (!strcmp(f->pdata[i], v)) exists = TRUE;
            if (!exists) g_ptr_array_add(f, g_strdup(v));
            sn_settings_save();
        } else if (c->kind == 2 && *v && strcmp(v, c->id)) {   /* rename folder */
            GPtrArray *f = sn_settings()->folders;
            for (guint i = 0; i < f->len; i++)
                if (!strcmp(f->pdata[i], c->id)) { g_free(f->pdata[i]); f->pdata[i] = g_strdup(v); }
            for (guint i = 0; i < c->lib->notes->len; i++) {
                Note *n = c->lib->notes->pdata[i];
                if (!g_strcmp0(n->folder, c->id)) edit_meta(c->lib, n->id, m_folder, v);
            }
            if (c->lib->fk == F_FOLDER && !g_strcmp0(c->lib->folder, c->id)) { g_free(c->lib->folder); c->lib->folder = g_strdup(v); }
            sn_settings_save();
        }
        g_free(v);
        sn_library_refresh(c->lib);
    }
    dlg_ctx_free(c);
}

static void entry_dialog(SnLibrary *lib, int kind, const char *heading, const char *initial, const char *id)
{
    DlgCtx *c = g_new0(DlgCtx, 1);
    c->lib = lib; c->id = g_strdup(id); c->kind = kind;
    c->entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(c->entry), initial ? initial : "");
    gtk_entry_set_activates_default(GTK_ENTRY(c->entry), TRUE);
    sn_alert(lib->win, heading, NULL, c->entry, "ok", "cancel", entry_dialog_response, c,
             "cancel", "取消", NULL, "ok", "确定", "suggested", NULL);
}

static void move_response(const char *resp, gpointer data)
{
    DlgCtx *c = data;
    if (!strcmp(resp, "ok")) {
        guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(c->dd));
        const char *f = i == 0 ? "" : c->folders[i];
        edit_meta(c->lib, c->id, m_folder, (gpointer)f);
        sn_library_refresh(c->lib);
    }
    dlg_ctx_free(c);
}

static void move_dialog(SnLibrary *lib, const char *id)
{
    Note *n = find_header(lib, id);
    GPtrArray *f = sn_settings()->folders;
    if (!f->len) {
        sn_library_toast(lib, "还没有文件夹，请先在侧边栏点击“新建文件夹”");
        return;
    }
    DlgCtx *c = g_new0(DlgCtx, 1);
    c->lib = lib; c->id = g_strdup(id);
    c->folders = g_new0(char *, f->len + 2);
    c->folders[0] = g_strdup("（不在文件夹中）");
    guint sel = 0;
    for (guint i = 0; i < f->len; i++) {
        c->folders[i + 1] = g_strdup(f->pdata[i]);
        if (n && !g_strcmp0(n->folder, f->pdata[i])) sel = i + 1;
    }
    c->dd = gtk_drop_down_new_from_strings((const char *const *)c->folders);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(c->dd), sel);
    sn_alert(lib->win, "移动到文件夹", NULL, c->dd, "ok", "cancel", move_response, c,
             "cancel", "取消", NULL, "ok", "移动", "suggested", NULL);
}

static void purge_response(const char *resp, gpointer data)
{
    DlgCtx *c = data;
    if (!strcmp(resp, "delete")) {
        for (guint i = 0; i < c->lib->notes->len; i++) {
            Note *n = c->lib->notes->pdata[i];
            if (c->id ? !strcmp(n->id, c->id) : n->trashed) note_delete_files(n);
        }
        sn_library_refresh(c->lib);
        sn_library_toast(c->lib, "已永久删除");
    }
    dlg_ctx_free(c);
}

static void purge_dialog(SnLibrary *lib, const char *id)
{
    DlgCtx *c = g_new0(DlgCtx, 1);
    c->lib = lib; c->id = g_strdup(id);
    sn_alert(lib->win, id ? "永久删除这条笔记？" : "清空回收站？", "此操作无法撤销。", NULL, "cancel", "cancel",
             purge_response, c, "cancel", "取消", NULL, "delete", "永久删除", "destructive", NULL);
}

/* ------------------------------------------------------------- actions */
static void export_done(GFile *f, gpointer d)
{
    DlgCtx *c = d;
    if (f) {
        char *path = g_file_get_path(f), *np = note_path(c->id);
        Note *n = note_load(np, NULL);
        if (n && path && sn_export_pdf(n, path, NULL)) sn_library_toast(c->lib, "已导出 PDF");
        else sn_library_toast(c->lib, "导出失败");
        if (n) { sn_pdf_cache_drop(n); note_free(n); }
        g_free(path); g_free(np);
    }
    dlg_ctx_free(c);
}

static void act_note(GSimpleAction *a, GVariant *v, gpointer d)
{
    SnLibrary *lib = d;
    const char *name = g_action_get_name(G_ACTION(a));
    const char *id = g_variant_get_string(v, NULL);
    Note *n = find_header(lib, id);
    if (!n) return;
    if (!strcmp(name, "open")) open_note_id(lib, id);
    else if (!strcmp(name, "rename")) entry_dialog(lib, 0, "重命名笔记", n->title, id);
    else if (!strcmp(name, "fav")) { edit_meta(lib, id, m_fav, NULL); sn_library_refresh(lib); }
    else if (!strcmp(name, "move")) move_dialog(lib, id);
    else if (!strcmp(name, "trash")) { edit_meta(lib, id, m_trash, GINT_TO_POINTER(1)); sn_library_refresh(lib); sn_library_toast(lib, "已移到回收站"); }
    else if (!strcmp(name, "restore")) { edit_meta(lib, id, m_trash, GINT_TO_POINTER(0)); sn_library_refresh(lib); sn_library_toast(lib, "已恢复"); }
    else if (!strcmp(name, "purge")) purge_dialog(lib, id);
    else if (!strcmp(name, "export")) {
        char *t = g_strdup(n->title && *n->title ? n->title : "笔记");
        g_strdelimit(t, "/\\:*?\"<>|", '_');
        char *fn = g_strconcat(t, ".pdf", NULL);
        DlgCtx *c = g_new0(DlgCtx, 1);
        c->lib = lib; c->id = g_strdup(id);
        sn_file_save(lib->win, "导出为 PDF", fn, export_done, c);
        g_free(t); g_free(fn);
    }
}

static void act_folder(GSimpleAction *a, GVariant *v, gpointer d)
{
    SnLibrary *lib = d;
    const char *name = g_action_get_name(G_ACTION(a));
    const char *f = g_variant_get_string(v, NULL);
    if (!strcmp(name, "folder-rename")) entry_dialog(lib, 2, "重命名文件夹", f, f);
    else {
        GPtrArray *fs = sn_settings()->folders;
        for (guint i = 0; i < lib->notes->len; i++) {
            Note *n = lib->notes->pdata[i];
            if (!g_strcmp0(n->folder, f)) edit_meta(lib, n->id, m_folder, "");
        }
        for (guint i = 0; i < fs->len; i++) if (!strcmp(fs->pdata[i], f)) { g_ptr_array_remove_index(fs, i); break; }
        sn_settings_save();
        if (lib->fk == F_FOLDER) lib->fk = F_ALL;
        sn_library_refresh(lib);
    }
}

void sn_library_new_note(SnLibrary *lib)
{
    SnSettings *s = sn_settings();
    Note *n = note_new(s->default_tpl, s->default_bg);
    GDateTime *dt = g_date_time_new_now_local();
    g_free(n->title);
    n->title = g_date_time_format(dt, "笔记 %m月%d日 %H:%M");
    g_date_time_unref(dt);
    if (lib->fk == F_FOLDER && lib->folder) { g_free(n->folder); n->folder = g_strdup(lib->folder); }
    if (lib->fk == F_FAV) n->fav = TRUE;
    note_save(n, NULL);
    sn_write_thumbnail(n);
    lib->open_cb(n, lib->open_data);
}

static void fab_clicked(GtkButton *b, SnLibrary *lib) { (void)b; sn_library_new_note(lib); }

void sn_library_import_pdf_path(SnLibrary *lib, const char *path)
{
    GError *e = NULL;
    Note *n = sn_import_pdf(path, &e);
    if (!n) {
        char *m = g_strdup_printf("导入失败：%s", e ? e->message : "未知错误");
        sn_library_toast(lib, m);
        g_free(m);
        g_clear_error(&e);
        return;
    }
    if (lib->fk == F_FOLDER && lib->folder) { g_free(n->folder); n->folder = g_strdup(lib->folder); }
    note_save(n, NULL);
    sn_write_thumbnail(n);
    lib->open_cb(n, lib->open_data);
}

static void import_done(GFile *f, gpointer d)
{
    SnLibrary *lib = d;
    if (!f) return;
    char *path = g_file_get_path(f);
    if (path) sn_library_import_pdf_path(lib, path);
    g_free(path);
}

static void act_import(GSimpleAction *a, GVariant *v, gpointer d)
{
    (void)a; (void)v;
    SnLibrary *lib = d;
    GtkFileFilter *ff = gtk_file_filter_new();
    gtk_file_filter_set_name(ff, "PDF 文档");
    gtk_file_filter_add_mime_type(ff, "application/pdf");
    gtk_file_filter_add_suffix(ff, "pdf");
    sn_file_open(lib->win, "导入 PDF", ff, import_done, lib);
    g_object_unref(ff);
}

static void act_sort(GSimpleAction *a, GVariant *v, gpointer d)
{
    SnLibrary *lib = d;
    const char *s = g_variant_get_string(v, NULL);
    sn_settings()->sort = !strcmp(s, "created") ? SORT_CREATED : !strcmp(s, "title") ? SORT_TITLE : SORT_MODIFIED;
    g_simple_action_set_state(a, v);
    sn_settings_save();
    rebuild_cards(lib);
}

static void act_new_folder(GSimpleAction *a, GVariant *v, gpointer d)
{
    (void)a; (void)v;
    entry_dialog(d, 1, "新建文件夹", "", NULL);
}

static void act_empty_trash(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; purge_dialog(d, NULL); }

static void search_changed(GtkSearchEntry *e, SnLibrary *lib)
{
    g_free(lib->query);
    lib->query = g_strdup(gtk_editable_get_text(GTK_EDITABLE(e)));
    rebuild_cards(lib);
}

static gboolean search_shortcut(GtkWidget *w, GVariant *a, gpointer d)
{
    SnLibrary *lib = d;
    (void)w; (void)a;
    if (sn_app_editor_visible()) return FALSE;
    gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(lib->search_bar), TRUE);
    gtk_widget_grab_focus(lib->search_entry);
    return TRUE;
}

/* --------------------------------------------------------------- build */
SnLibrary *sn_library_new(GtkWindow *win, SnOpenNoteCb cb, gpointer data)
{
    SnLibrary *lib = g_new0(SnLibrary, 1);
    lib->win = win;
    lib->open_cb = cb;
    lib->open_data = data;
    lib->notes = g_ptr_array_new_with_free_func((GDestroyNotify)note_free);
    lib->fk = F_ALL;

    /* sidebar */
    GtkWidget *sbview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(sbview, "sn-sidebar");
    gtk_widget_set_size_request(sbview, 240, -1);
    GtkWidget *sbhead = adw_header_bar_new();
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(sbhead), adw_window_title_new("SurfaceNote", NULL));
    adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(sbhead), FALSE);
    gtk_box_append(GTK_BOX(sbview), sbhead);
    lib->sidebar = gtk_list_box_new();
    gtk_widget_add_css_class(lib->sidebar, "navigation-sidebar");
    g_signal_connect(lib->sidebar, "row-selected", G_CALLBACK(row_selected), lib);
    GtkWidget *sbscroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sbscroll), lib->sidebar);
    gtk_widget_set_vexpand(sbscroll, TRUE);
    GtkWidget *sbbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(sbbox), sbscroll);
    GtkWidget *nf = gtk_button_new();
    lib->newfolder = nf;
    GtkWidget *nfb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(nfb), gtk_image_new_from_icon_name("folder-new-symbolic"));
    gtk_box_append(GTK_BOX(nfb), gtk_label_new("新建文件夹"));
    gtk_button_set_child(GTK_BUTTON(nf), nfb);
    gtk_widget_add_css_class(nf, "flat");
    gtk_widget_set_margin_start(nf, 6); gtk_widget_set_margin_end(nf, 6);
    gtk_widget_set_margin_bottom(nf, 6);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(nf), "lib.new-folder");
    gtk_box_append(GTK_BOX(sbbox), nf);
    gtk_widget_set_vexpand(sbbox, TRUE);
    gtk_box_append(GTK_BOX(sbview), sbbox);

    /* content */
    GtkWidget *cview = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(cview, TRUE);
    gtk_widget_add_css_class(cview, "sn-libcontent");
    GtkWidget *chead = adw_header_bar_new();
    gtk_widget_add_css_class(chead, "flat");
    gtk_widget_add_css_class(chead, "sn-libhead");
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(chead), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    /* One UI "viewing area": a large centred title with the note count, scrolling away with the notes */
    GtkWidget *tbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_margin_start(tbox, 28); gtk_widget_set_margin_end(tbox, 28);
    gtk_widget_set_margin_top(tbox, 22); gtk_widget_set_margin_bottom(tbox, 6);
    lib->big_title = gtk_label_new("全部笔记");
    gtk_widget_add_css_class(lib->big_title, "sn-bigtitle");
    gtk_label_set_xalign(GTK_LABEL(lib->big_title), 0.5);
    gtk_label_set_ellipsize(GTK_LABEL(lib->big_title), PANGO_ELLIPSIZE_END);
    lib->big_sub = gtk_label_new("");
    gtk_widget_add_css_class(lib->big_sub, "sn-bigsub");
    gtk_label_set_xalign(GTK_LABEL(lib->big_sub), 0.5);
    gtk_box_append(GTK_BOX(tbox), lib->big_title);
    gtk_box_append(GTK_BOX(tbox), lib->big_sub);
    GtkWidget *sbtoggle = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(sbtoggle), "sidebar-show-symbolic");
    gtk_widget_set_tooltip_text(sbtoggle, "侧边栏");
    adw_header_bar_pack_start(ADW_HEADER_BAR(chead), sbtoggle);
    GtkWidget *menu = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu), "open-menu-symbolic");
    GMenu *m = g_menu_new();
    GMenu *s1 = g_menu_new();
    g_menu_append(s1, "导入 PDF…", "lib.import");
    g_menu_append(s1, "新建文件夹…", "lib.new-folder");
    g_menu_append_section(m, NULL, G_MENU_MODEL(s1));
    GMenu *s2 = g_menu_new();
    g_menu_append(s2, "按修改时间", "lib.sort::modified");
    g_menu_append(s2, "按创建时间", "lib.sort::created");
    g_menu_append(s2, "按标题", "lib.sort::title");
    g_menu_append_section(m, "排序", G_MENU_MODEL(s2));
    GMenu *s3 = g_menu_new();
    g_menu_append(s3, "关于 SurfaceNote", "app.about");
    g_menu_append_section(m, NULL, G_MENU_MODEL(s3));
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu), G_MENU_MODEL(m));
    g_object_unref(s1); g_object_unref(s2); g_object_unref(s3); g_object_unref(m);
    adw_header_bar_pack_end(ADW_HEADER_BAR(chead), menu);
    GtkWidget *search_btn = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(search_btn), "system-search-symbolic");
    gtk_widget_set_tooltip_text(search_btn, "搜索");
    adw_header_bar_pack_end(ADW_HEADER_BAR(chead), search_btn);
    lib->empty_trash_btn = gtk_button_new_with_label("清空回收站");
    gtk_widget_add_css_class(lib->empty_trash_btn, "destructive-action");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(lib->empty_trash_btn), "lib.empty-trash");
    adw_header_bar_pack_end(ADW_HEADER_BAR(chead), lib->empty_trash_btn);
    gtk_box_append(GTK_BOX(cview), chead);

    lib->search_bar = gtk_search_bar_new();
    lib->search_entry = gtk_search_entry_new();
    gtk_widget_set_size_request(lib->search_entry, 320, -1);
    gtk_search_bar_set_child(GTK_SEARCH_BAR(lib->search_bar), lib->search_entry);
    gtk_search_bar_connect_entry(GTK_SEARCH_BAR(lib->search_bar), GTK_EDITABLE(lib->search_entry));
    g_object_bind_property(search_btn, "active", lib->search_bar, "search-mode-enabled", G_BINDING_BIDIRECTIONAL);
    g_signal_connect(lib->search_entry, "search-changed", G_CALLBACK(search_changed), lib);
    gtk_box_append(GTK_BOX(cview), lib->search_bar);

    lib->flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(lib->flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(lib->flow), TRUE);
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(lib->flow), TRUE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(lib->flow), 12);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(lib->flow), 12);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(lib->flow), 12);
    gtk_widget_set_valign(lib->flow, GTK_ALIGN_START);
    gtk_widget_set_margin_start(lib->flow, 18); gtk_widget_set_margin_end(lib->flow, 18);
    gtk_widget_set_margin_top(lib->flow, 10); gtk_widget_set_margin_bottom(lib->flow, 104);
    g_signal_connect(lib->flow, "child-activated", G_CALLBACK(child_activated), lib);
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *gbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(gbox), tbox);
    gtk_box_append(GTK_BOX(gbox), lib->flow);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), gbox);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);

    lib->empty_page = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(lib->empty_page), "sn-fountain-symbolic");
    lib->stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(lib->stack), scroll, "grid");
    gtk_stack_add_named(GTK_STACK(lib->stack), lib->empty_page, "empty");

    GtkWidget *ov = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(ov), lib->stack);
    lib->fab = gtk_button_new_from_icon_name("sn-compose-symbolic");
    gtk_widget_add_css_class(lib->fab, "sn-fab");
    gtk_widget_add_css_class(lib->fab, "circular");
    gtk_widget_set_tooltip_text(lib->fab, "新建笔记");
    gtk_widget_set_halign(lib->fab, GTK_ALIGN_END);
    gtk_widget_set_valign(lib->fab, GTK_ALIGN_END);
    gtk_widget_set_margin_end(lib->fab, 28);
    gtk_widget_set_margin_bottom(lib->fab, 28);
    g_signal_connect(lib->fab, "clicked", G_CALLBACK(fab_clicked), lib);
    gtk_overlay_add_overlay(GTK_OVERLAY(ov), lib->fab);
    lib->toast = adw_toast_overlay_new();
    adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(lib->toast), ov);
    gtk_widget_set_vexpand(lib->toast, TRUE);
    gtk_box_append(GTK_BOX(cview), lib->toast);

    /* sidebar beside the grid on wide windows, sliding over it on narrow ones */
    lib->split = adw_flap_new();
    adw_flap_set_flap(ADW_FLAP(lib->split), sbview);
    adw_flap_set_separator(ADW_FLAP(lib->split), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    adw_flap_set_content(ADW_FLAP(lib->split), cview);
    adw_flap_set_swipe_to_open(ADW_FLAP(lib->split), FALSE);
    adw_flap_set_fold_threshold_policy(ADW_FLAP(lib->split), ADW_FOLD_THRESHOLD_POLICY_MINIMUM);
    g_object_bind_property(sbtoggle, "active", lib->split, "reveal-flap", G_BINDING_BIDIRECTIONAL | G_BINDING_SYNC_CREATE);
    adw_flap_set_reveal_flap(ADW_FLAP(lib->split), TRUE);

    lib->page = lib->split;
    g_object_ref_sink(lib->page);

    GSimpleActionGroup *ag = g_simple_action_group_new();
    const char *sortv = sn_settings()->sort == SORT_CREATED ? "'created'" : sn_settings()->sort == SORT_TITLE ? "'title'" : "'modified'";
    const GActionEntry entries[] = {
        { "open", act_note, "s", NULL, NULL, { 0 } },
        { "rename", act_note, "s", NULL, NULL, { 0 } },
        { "fav", act_note, "s", NULL, NULL, { 0 } },
        { "move", act_note, "s", NULL, NULL, { 0 } },
        { "trash", act_note, "s", NULL, NULL, { 0 } },
        { "restore", act_note, "s", NULL, NULL, { 0 } },
        { "purge", act_note, "s", NULL, NULL, { 0 } },
        { "export", act_note, "s", NULL, NULL, { 0 } },
        { "folder-rename", act_folder, "s", NULL, NULL, { 0 } },
        { "folder-delete", act_folder, "s", NULL, NULL, { 0 } },
        { "import", act_import, NULL, NULL, NULL, { 0 } },
        { "new-folder", act_new_folder, NULL, NULL, NULL, { 0 } },
        { "empty-trash", act_empty_trash, NULL, NULL, NULL, { 0 } },
        { "sort", NULL, "s", sortv, act_sort, { 0 } },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(ag), entries, G_N_ELEMENTS(entries), lib);
    gtk_widget_insert_action_group(lib->page, "lib", G_ACTION_GROUP(ag));
    g_object_unref(ag);

    GtkEventController *sc = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(sc),
        gtk_shortcut_new(gtk_shortcut_trigger_parse_string("<Control>f"),
                         gtk_callback_action_new(search_shortcut, lib, NULL)));
    gtk_widget_add_controller(lib->page, sc);
    gtk_search_bar_set_key_capture_widget(GTK_SEARCH_BAR(lib->search_bar), lib->page);

    sn_library_refresh(lib);
    return lib;
}

GtkWidget *sn_library_page(SnLibrary *lib) { return lib->page; }
GtkWidget *sn_library_test_new_folder_button(SnLibrary *lib) { return lib->newfolder; }
