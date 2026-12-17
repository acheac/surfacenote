/* SurfaceNote - notes library (home screen) */
#pragma once
#include <adwaita.h>
#include "model.h"

typedef struct _SnLibrary SnLibrary;
typedef void (*SnOpenNoteCb)(Note *n, gpointer data);   /* receives ownership */

SnLibrary *sn_library_new(GtkWindow *win, SnOpenNoteCb cb, gpointer data);
GtkWidget *sn_library_page(SnLibrary *lib);
GtkWidget *sn_library_test_new_folder_button(SnLibrary *lib);
void sn_library_refresh(SnLibrary *lib);
void sn_library_new_note(SnLibrary *lib);
guint sn_library_count(SnLibrary *lib);
void sn_library_toast(SnLibrary *lib, const char *msg);
void sn_library_import_pdf_path(SnLibrary *lib, const char *path);
