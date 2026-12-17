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
    double pressure;          /* pressure sensitivity 0 (constant width) .. 1 (strong), default 0.5 */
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
/* width multiplier for a (filtered) pressure p in 0..1 at pressure sensitivity sens in 0..1;
 * not used for the calligraphy pen, whose width comes from the nib angle */
double sn_pen_pressure_factor(PenType pen, double p, double sens);
const char *sn_pen_name(PenType pen);
const char *sn_pen_icon(PenType pen);
