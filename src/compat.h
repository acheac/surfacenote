/* SurfaceNote - small helpers that work on GTK 4.6 / libadwaita 1.1 (Ubuntu 22.04 LTS) and newer */
#pragma once
#include <adwaita.h>

/* file chooser: cb receives the chosen file (borrowed) or NULL when cancelled */
typedef void (*SnFileCb)(GFile *file, gpointer data);
void sn_file_save(GtkWindow *parent, const char *title, const char *initial_name, SnFileCb cb, gpointer data);
void sn_file_open(GtkWindow *parent, const char *title, GtkFileFilter *filter, SnFileCb cb, gpointer data);

/* color chooser: cb receives the colour or NULL when cancelled */
typedef void (*SnRgbaCb)(const GdkRGBA *rgba, gpointer data);
void sn_color_choose(GtkWindow *parent, const char *title, SnRgbaCb cb, gpointer data);

/* modal alert: responses are NULL-terminated triples (id, label, style) where style is
 * "suggested", "destructive" or NULL. cb is always called exactly once; closing the
 * dialog reports close_id. */
typedef void (*SnAlertCb)(const char *response, gpointer data);
void sn_alert(GtkWindow *parent, const char *heading, const char *body, GtkWidget *extra,
              const char *default_id, const char *close_id, SnAlertCb cb, gpointer data, ...) G_GNUC_NULL_TERMINATED;

void sn_css_load(GtkCssProvider *p, const char *css);
void sn_list_box_clear(GtkListBox *box);
void sn_flow_box_clear(GtkFlowBox *box);
void sn_idle_unparent(GtkWidget *w);
