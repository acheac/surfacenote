/* SurfaceNote - a low-latency handwriting notes app for pen tablets (Surface Go) */
#include "app.h"
#include "render.h"
#include "settings.h"
#include "compat.h"
#include <string.h>
#include <glib/gstdio.h>
#include <locale.h>

static SnApp A;
static char *selftest_dir;

SnApp *sn_app(void) { return &A; }

static const char *app_css =
    ".sn-toolbar { padding: 2px 6px; }\n"
    "button.sn-tool { min-width: 36px; min-height: 36px; padding: 2px 4px; }\n"
    "button.sn-tool:checked { background: alpha(@accent_bg_color, 0.18); color: @accent_color; }\n"
    ".sn-card { padding: 4px; }\n"
    "flowboxchild { border-radius: 14px; padding: 6px; }\n"
    "flowboxchild:hover { background: alpha(currentColor, 0.06); }\n"
    ".sn-thumb { background: white; border-radius: 8px;"
    "  box-shadow: 0 1px 3px alpha(black, 0.22), 0 0 0 1px alpha(black, 0.06); }\n"
    ".sn-star { color: #f5b400; }\n"
    ".sn-tag { background: #e53935; color: white; font-size: 8pt; font-weight: bold; padding: 1px 6px; border-radius: 4px; }\n"
    ".sn-fab { min-width: 60px; min-height: 60px; border-radius: 30px; box-shadow: 0 3px 10px alpha(black, 0.35); }\n"
    ".sn-selbar { background: @popover_bg_color; color: @popover_fg_color; border-radius: 12px; padding: 4px;"
    "  box-shadow: 0 2px 12px alpha(black, 0.3), 0 0 0 1px alpha(black, 0.08); }\n"
    ".sn-preview { border-radius: 8px; border: 1px solid alpha(currentColor, 0.15); }\n"
    "button.sn-swatch-btn { padding: 2px; min-width: 30px; min-height: 30px; }\n"
    ".sn-topbars { background-color: @headerbar_bg_color; color: @headerbar_fg_color;"
    "  box-shadow: inset 0 -1px @headerbar_shade_color; }\n"
    ".sn-topbars headerbar { box-shadow: none; }\n"
    ".sn-sidebar { background-color: shade(@window_bg_color, 0.97); }\n"
    ".sn-sidebar headerbar { background-color: transparent; }\n";

gboolean sn_app_editor_visible(void)
{
    return A.stack && A.ed && gtk_stack_get_visible_child(GTK_STACK(A.stack)) == sn_editor_page(A.ed);
}

/* both pages stay in the stack for the whole session: on GTK 4.6, re-parenting a page
 * leaves its action-bound buttons insensitive. Shortcut handlers check which page is shown. */
static void show_page(GtkWidget *page)
{
    gtk_stack_set_visible_child(GTK_STACK(A.stack), page);
}

void sn_app_open_note(Note *n, gpointer data)
{
    (void)data;
    sn_editor_open(A.ed, n);
    if (!sn_app_editor_visible()) show_page(sn_editor_page(A.ed));
}

void sn_app_close_editor(void)
{
    if (!sn_app_editor_visible()) return;
    show_page(sn_library_page(A.lib));
    sn_editor_close(A.ed);
    sn_library_refresh(A.lib);
}

static gboolean on_close_request(GtkWindow *w, gpointer d)
{
    (void)w; (void)d;
    sn_editor_close(A.ed);
    sn_settings_save();
    return FALSE;
}

gboolean sn_app_save_window_png(const char *path)
{
    GtkWidget *w = GTK_WIDGET(A.win);
    int W = gtk_widget_get_width(w), H = gtk_widget_get_height(w);
    if (W <= 0 || H <= 0) return FALSE;
    GdkPaintable *p = gtk_widget_paintable_new(w);
    GtkSnapshot *s = gtk_snapshot_new();
    gdk_paintable_snapshot(p, s, W, H);
    GskRenderNode *node = gtk_snapshot_free_to_node(s);
    g_object_unref(p);
    if (!node) { g_printerr("screenshot: empty render node (layout pending?)\n"); return FALSE; }
    GskRenderer *r = gtk_native_get_renderer(GTK_NATIVE(w));
    GdkTexture *t = gsk_renderer_render_texture(r, node, &GRAPHENE_RECT_INIT(0, 0, W, H));
    gboolean ok = t && gdk_texture_save_to_png(t, path);
    if (!ok) g_printerr("screenshot: render/save failed (%s)\n", t ? "save" : "render");
    if (t) g_object_unref(t);
    gsk_render_node_unref(node);
    return ok;
}

static void act_about(GSimpleAction *a, GVariant *v, gpointer d)
{
    (void)a; (void)v; (void)d;
    gtk_show_about_dialog(A.win,
        "program-name", "SurfaceNote",
        "logo-icon-name", "io.github.surfacenote.SurfaceNote",
        "version", SN_VERSION,
        "comments", "为 Surface Go + Ubuntu 打造的低延迟手写笔记。\n"
                    "压感笔迹、6 种笔型、橡皮擦、套索、自动形状、文字、图片、PDF 批注与导出。",
        "license-type", GTK_LICENSE_MIT_X11,
        "website", "https://github.com/acheac/surfacenote",
        NULL);
}

static void build_ui(GtkApplication *app)
{
    if (A.win) return;
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    gtk_icon_theme_add_resource_path(theme, "/io/github/surfacenote/SurfaceNote/icons");
    GtkCssProvider *css = gtk_css_provider_new();
    sn_css_load(css, app_css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    A.win = GTK_WINDOW(adw_application_window_new(app));
    gtk_window_set_title(A.win, "SurfaceNote");
    gtk_window_set_icon_name(A.win, "io.github.surfacenote.SurfaceNote");
    gtk_window_set_default_size(A.win, 1200, 800);
    gtk_widget_set_size_request(GTK_WIDGET(A.win), 360, 400);
    A.lib = sn_library_new(A.win, sn_app_open_note, NULL);
    A.ed = sn_editor_new(A.win);
    A.stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(A.stack), sn_library_page(A.lib), "library");
    gtk_stack_add_named(GTK_STACK(A.stack), sn_editor_page(A.ed), "editor");
    gtk_stack_set_visible_child_name(GTK_STACK(A.stack), "library");
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(A.win), A.stack);
    g_signal_connect(A.win, "close-request", G_CALLBACK(on_close_request), NULL);

    const GActionEntry ae[] = { { "about", act_about, NULL, NULL, NULL, { 0 } } };
    g_action_map_add_action_entries(G_ACTION_MAP(app), ae, 1, NULL);
    if (!selftest_dir) gtk_window_maximize(A.win);
}

static void on_activate(GtkApplication *app, gpointer d)
{
    (void)d;
    build_ui(app);
    gtk_window_present(A.win);
    if (selftest_dir) sn_selftest_start(selftest_dir);
}

static void on_open(GApplication *app, GFile **files, int n, const char *hint, gpointer d)
{
    (void)hint; (void)d;
    build_ui(GTK_APPLICATION(app));
    gtk_window_present(A.win);
    for (int i = 0; i < n; i++) {
        char *p = g_file_get_path(files[i]);
        if (p && (g_str_has_suffix(p, ".pdf") || g_str_has_suffix(p, ".PDF"))) {
            sn_app_close_editor();
            sn_library_import_pdf_path(A.lib, p);
        }
        g_free(p);
    }
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "--selftest")) {
        selftest_dir = g_canonicalize_filename(argv[2], NULL);
        g_mkdir_with_parents(selftest_dir, 0700);
        char *d = g_build_filename(selftest_dir, "data", NULL), *c = g_build_filename(selftest_dir, "config", NULL);
        g_setenv("XDG_DATA_HOME", d, TRUE);
        g_setenv("XDG_CONFIG_HOME", c, TRUE);
        g_free(d); g_free(c);
        argc = 1;
    }
    if (argc >= 3 && !strcmp(argv[1], "--dump")) {
        setlocale(LC_ALL, "");
        /* print a summary of a note file (used by tests) */
        GError *e = NULL;
        Note *n = note_load(argv[2], &e);
        if (!n) { g_printerr("error: %s\n", e ? e->message : "?"); return 1; }
        guint s = 0, t = 0, im = 0, pts = 0;
        for (guint i = 0; i < n->pages->len; i++) {
            Page *p = n->pages->pdata[i];
            for (guint j = 0; j < p->items->len; j++) {
                Item *it = p->items->pdata[j];
                if (it->type == ITEM_STROKE) { s++; pts += it->npts; } else if (it->type == ITEM_TEXT) t++; else im++;
            }
        }
        g_print("title=%s pages=%u strokes=%u points=%u texts=%u images=%u\n", n->title, n->pages->len, s, pts, t, im);
        note_free(n);
        return 0;
    }
    if (argc >= 2 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v"))) {
        g_print("SurfaceNote %s\n", SN_VERSION);
        return 0;
    }
    A.app = adw_application_new("io.github.surfacenote.SurfaceNote",
                                selftest_dir ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(A.app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(A.app, "open", G_CALLBACK(on_open), NULL);
    int st = g_application_run(G_APPLICATION(A.app), argc, argv);
    g_object_unref(A.app);
    if (selftest_dir) return sn_selftest_result();
    return st;
}
