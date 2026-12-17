/* SurfaceNote - persistent user settings */
#pragma once
#include "model.h"

typedef enum { TOOL_PEN, TOOL_ERASER, TOOL_LASSO, TOOL_TEXT, TOOL_N } ToolKind;
typedef enum { BARREL_ERASER, BARREL_LASSO, BARREL_NONE } BarrelAction;
typedef enum { SORT_MODIFIED, SORT_CREATED, SORT_TITLE } SortMode;

typedef struct { double size; guint32 color; } PenPreset;

typedef struct {
    ToolKind tool;
    PenType pen;
    PenPreset pens[PEN_N];
    int eraser_stroke_mode;   /* 0 = partial (area), 1 = whole stroke */
    double eraser_size;       /* screen px radius */
    gboolean shape_mode, pen_only, prediction, show_stats;
    BarrelAction barrel;
    Template default_tpl;
    guint32 default_bg;
    guint32 recent[6];
    double text_size;
    guint32 text_color;
    SortMode sort;
    GPtrArray *folders;       /* char* */
} SnSettings;

SnSettings *sn_settings(void);
void sn_settings_save(void);
void sn_settings_push_recent(guint32 color);
double sn_pen_base_width(PenType pen, double size);
double sn_pen_opacity(PenType pen);
const char *sn_pen_name(PenType pen);
const char *sn_pen_icon(PenType pen);
