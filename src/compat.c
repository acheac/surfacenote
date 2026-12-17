/* SurfaceNote - helpers that work on GTK 4.6 / libadwaita 1.1 (Ubuntu 22.04 LTS) and newer */
#include "compat.h"
#include <string.h>

G_GNUC_BEGIN_IGNORE_DEPRECATIONS

/* ----------------------------------------------------------- file chooser */
typedef struct { SnFileCb cb; gpointer data; } FileCtx;

static void file_response(GtkNativeDialog *d, int resp, FileCtx *c)
{
    GFile *f = resp == GTK_RESPONSE_ACCEPT ? gtk_file_chooser_get_file(GTK_FILE_CHOOSER(d)) : NULL;
    c->cb(f, c->data);
    if (f) g_object_unref(f);
    g_free(c);
    gtk_native_dialog_destroy(d);
    g_object_unref(d);
}

static void file_run(GtkFileChooserNative *n, SnFileCb cb, gpointer data)
{
    FileCtx *c = g_new0(FileCtx, 1);
    c->cb = cb; c->data = data;
    gtk_native_dialog_set_modal(GTK_NATIVE_DIALOG(n), TRUE);
    g_signal_connect(n, "response", G_CALLBACK(file_response), c);
    gtk_native_dialog_show(GTK_NATIVE_DIALOG(n));
}

void sn_file_save(GtkWindow *parent, const char *title, const char *initial_name, SnFileCb cb, gpointer data)
{
    GtkFileChooserNative *n = gtk_file_chooser_native_new(title, parent, GTK_FILE_CHOOSER_ACTION_SAVE, "保存", "取消");
    if (initial_name) gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(n), initial_name);
    file_run(n, cb, data);
}

void sn_file_open(GtkWindow *parent, const char *title, GtkFileFilter *filter, SnFileCb cb, gpointer data)
{
    GtkFileChooserNative *n = gtk_file_chooser_native_new(title, parent, GTK_FILE_CHOOSER_ACTION_OPEN, "打开", "取消");
    if (filter) gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(n), filter);
    file_run(n, cb, data);
}

/* ---------------------------------------------------------- color chooser */
typedef struct { SnRgbaCb cb; gpointer data; } ColorCtx;

static void color_response(GtkDialog *d, int resp, ColorCtx *c)
{
    if (resp == GTK_RESPONSE_OK) {
        GdkRGBA rgba;
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(d), &rgba);
        c->cb(&rgba, c->data);
    } else c->cb(NULL, c->data);
    g_free(c);
    gtk_window_destroy(GTK_WINDOW(d));
}

void sn_color_choose(GtkWindow *parent, const char *title, SnRgbaCb cb, gpointer data)
{
    GtkWidget *d = gtk_color_chooser_dialog_new(title, parent);
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(d), FALSE);
    gtk_window_set_modal(GTK_WINDOW(d), TRUE);
    ColorCtx *c = g_new0(ColorCtx, 1);
    c->cb = cb; c->data = data;
    g_signal_connect(d, "response", G_CALLBACK(color_response), c);
    gtk_window_present(GTK_WINDOW(d));
}

/* ------------------------------------------------------------------ alert */
typedef struct { SnAlertCb cb; gpointer data; GPtrArray *ids; char *close_id; } AlertCtx;

static void alert_response(GtkDialog *d, int resp, AlertCtx *c)
{
    const char *id = resp >= 0 && (guint)resp < c->ids->len ? c->ids->pdata[resp] : c->close_id;
    c->cb(id, c->data);
    g_ptr_array_unref(c->ids);
    g_free(c->close_id);
    g_free(c);
    gtk_window_destroy(GTK_WINDOW(d));
}

void sn_alert(GtkWindow *parent, const char *heading, const char *body, GtkWidget *extra,
              const char *default_id, const char *close_id, SnAlertCb cb, gpointer data, ...)
{
    GtkWidget *d = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                          GTK_MESSAGE_OTHER, GTK_BUTTONS_NONE, "%s", heading);
    if (body) gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", body);
    if (extra) {
        gtk_widget_set_margin_top(extra, 6);
        gtk_box_append(GTK_BOX(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d))), extra);
    }
    AlertCtx *c = g_new0(AlertCtx, 1);
    c->cb = cb; c->data = data;
    c->ids = g_ptr_array_new_with_free_func(g_free);
    c->close_id = g_strdup(close_id);
    va_list ap;
    va_start(ap, data);
    const char *id;
    while ((id = va_arg(ap, const char *))) {
        const char *label = va_arg(ap, const char *);
        const char *style = va_arg(ap, const char *);
        int r = (int)c->ids->len;
        g_ptr_array_add(c->ids, g_strdup(id));
        GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), label, r);
        if (style && !strcmp(style, "suggested")) gtk_widget_add_css_class(b, "suggested-action");
        if (style && !strcmp(style, "destructive")) gtk_widget_add_css_class(b, "destructive-action");
        if (default_id && !strcmp(default_id, id)) gtk_dialog_set_default_response(GTK_DIALOG(d), r);
    }
    va_end(ap);
    g_signal_connect(d, "response", G_CALLBACK(alert_response), c);
    gtk_window_present(GTK_WINDOW(d));
    if (extra) gtk_widget_grab_focus(extra);
}

G_GNUC_END_IGNORE_DEPRECATIONS

/* ------------------------------------------------------------------- misc */
void sn_css_load(GtkCssProvider *p, const char *css)
{
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_css_provider_load_from_string(p, css);
#else
    gtk_css_provider_load_from_data(p, css, -1);
#endif
}

void sn_list_box_clear(GtkListBox *box)
{
    GtkWidget *c;
    while ((c = gtk_widget_get_first_child(GTK_WIDGET(box)))) gtk_list_box_remove(box, c);
}

void sn_flow_box_clear(GtkFlowBox *box)
{
    GtkWidget *c;
    while ((c = gtk_widget_get_first_child(GTK_WIDGET(box)))) gtk_flow_box_remove(box, c);
}

static gboolean unparent_cb(gpointer w)
{
    if (gtk_widget_get_parent(w)) gtk_widget_unparent(w);
    g_object_unref(w);
    return G_SOURCE_REMOVE;
}

void sn_idle_unparent(GtkWidget *w) { g_idle_add(unparent_cb, g_object_ref(w)); }
