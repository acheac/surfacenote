/* SurfaceNote - application shell */
#pragma once
#include <adwaita.h>
#include "library.h"
#include "editor.h"

#define SN_VERSION "1.0.0"

typedef struct {
    AdwApplication *app;
    GtkWindow *win;
    AdwNavigationView *nav;
    SnLibrary *lib;
    SnEditor *ed;
} SnApp;

SnApp *sn_app(void);
void sn_app_open_note(Note *n, gpointer data);
void sn_app_close_editor(void);
gboolean sn_app_editor_visible(void);
gboolean sn_app_save_window_png(const char *path);

/* selftest.c */
void sn_selftest_start(const char *outdir);
int sn_selftest_result(void);
