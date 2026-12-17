/* SurfaceNote - note editor page */
#pragma once
#include <adwaita.h>
#include "model.h"
#include "canvas.h"

typedef struct _SnEditor SnEditor;

SnEditor *sn_editor_new(GtkWindow *win);
GtkWidget *sn_editor_page(SnEditor *ed);        /* AdwNavigationPage */
SnCanvas *sn_editor_canvas(SnEditor *ed);
GtkWidget *sn_editor_test_undo_button(SnEditor *ed);
void sn_editor_open(SnEditor *ed, Note *n);      /* takes ownership of n */
void sn_editor_close(SnEditor *ed);              /* saves and frees the note */
gboolean sn_editor_save(SnEditor *ed);
Note *sn_editor_note(SnEditor *ed);
void sn_editor_toast(SnEditor *ed, const char *msg);
/* refresh tool buttons after programmatic settings changes */
void sn_editor_sync_tools(SnEditor *ed);
