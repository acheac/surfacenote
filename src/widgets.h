/* SurfaceNote - small shared widgets (color swatches, palette) */
#pragma once
#include <gtk/gtk.h>

typedef void (*SnColorCb)(guint32 argb, gpointer data);

extern const guint32 sn_palette_colors[24];

GtkWidget *sn_swatch_new(guint32 argb, double size);          /* a round color dot */
void sn_swatch_set_color(GtkWidget *swatch, guint32 argb);
void sn_swatch_set_selected(GtkWidget *swatch, gboolean sel);
/* grid of color buttons + "custom" button; calls cb when a color is chosen */
GtkWidget *sn_palette_new(SnColorCb cb, gpointer data);
GtkWidget *sn_palette_new_cols(SnColorCb cb, gpointer data, int cols);
GtkWidget *sn_color_strip_new(SnColorCb cb, guint32 (*current)(gpointer), gpointer data); /* Samsung-style bars */
GtkWidget *sn_icon_button(const char *icon, const char *tooltip);
