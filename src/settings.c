/* SurfaceNote - persistent user settings */
#include "settings.h"
#include <math.h>
#include <string.h>

static SnSettings S;
static gboolean loaded = FALSE;

static char *settings_path(void)
{
    char *dir = g_build_filename(g_get_user_config_dir(), "surfacenote", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *p = g_build_filename(dir, "settings.ini", NULL);
    g_free(dir);
    return p;
}

static const char *pen_keys[PEN_N] = { "ball", "fountain", "pencil", "brush", "calligraphy", "highlighter" };

static void defaults(void)
{
    S.tool = TOOL_PEN;
    S.pen = PEN_FOUNTAIN;
    const PenPreset def[PEN_N] = {
        { 6, 0xFF1A1A1A }, { 8, 0xFF1A1A1A }, { 6, 0xFF3C3C3C },
        { 10, 0xFF1A1A1A }, { 10, 0xFF1A1A1A }, { 14, 0xFFFFE135 },
    };
    memcpy(S.pens, def, sizeof def);
    S.eraser_stroke_mode = 0;
    S.eraser_size = 14;
    S.shape_mode = FALSE;
    S.pen_only = TRUE;
    S.prediction = TRUE;
    S.pressure = 0.5;
    S.show_stats = FALSE;
    S.barrel = BARREL_ERASER;
    S.default_tpl = TPL_BLANK;
    S.default_bg = 0xFFFFFFFF;
    const guint32 rec[6] = { 0xFF1A1A1A, 0xFF1E5EFF, 0xFFE53935, 0xFF2E7D32, 0xFFFF8F00, 0xFF8E24AA };
    memcpy(S.recent, rec, sizeof rec);
    S.text_size = 16;
    S.text_color = 0xFF1A1A1A;
    S.sort = SORT_MODIFIED;
    S.folders = g_ptr_array_new_with_free_func(g_free);
}

SnSettings *sn_settings(void)
{
    if (loaded) return &S;
    loaded = TRUE;
    defaults();
    char *path = settings_path();
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        GError *e = NULL;
#define GETI(grp, key, dst, lo, hi) do { int v = g_key_file_get_integer(kf, grp, key, &e); \
        if (!e) { if (v >= (lo) && v <= (hi)) dst = v; } else g_clear_error(&e); } while (0)
#define GETD(grp, key, dst, lo, hi) do { double v = g_key_file_get_double(kf, grp, key, &e); \
        if (!e) { if (v >= (lo) && v <= (hi)) dst = v; } else g_clear_error(&e); } while (0)
#define GETB(grp, key, dst) do { gboolean v = g_key_file_get_boolean(kf, grp, key, &e); \
        if (!e) dst = v; else g_clear_error(&e); } while (0)
#define GETC(grp, key, dst) do { char *v = g_key_file_get_string(kf, grp, key, NULL); \
        if (v) { dst = (guint32)g_ascii_strtoull(v, NULL, 16); g_free(v); } } while (0)
        int tool = S.tool, pen = S.pen, barrel = S.barrel, tpl = S.default_tpl, sort = S.sort;
        GETI("tools", "tool", tool, 0, TOOL_N - 1);
        GETI("tools", "pen", pen, 0, PEN_N - 1);
        S.tool = tool; S.pen = pen;
        for (int i = 0; i < PEN_N; i++) {
            char *k1 = g_strdup_printf("%s-size", pen_keys[i]), *k2 = g_strdup_printf("%s-color", pen_keys[i]);
            GETD("pens", k1, S.pens[i].size, 1, 60);
            GETC("pens", k2, S.pens[i].color);
            g_free(k1); g_free(k2);
        }
        GETI("tools", "eraser-stroke-mode", S.eraser_stroke_mode, 0, 1);
        GETD("tools", "eraser-size", S.eraser_size, 2, 120);
        GETB("tools", "shape-mode", S.shape_mode);
        GETB("input", "pen-only", S.pen_only);
        GETB("input", "prediction", S.prediction);
        GETD("input", "pressure", S.pressure, 0, 1);
        GETB("input", "show-stats", S.show_stats);
        GETI("input", "barrel", barrel, 0, 2);
        S.barrel = barrel;
        GETI("page", "template", tpl, 0, TPL_N - 1);
        S.default_tpl = tpl;
        GETC("page", "background", S.default_bg);
        GETD("text", "size", S.text_size, 6, 120);
        GETC("text", "color", S.text_color);
        GETI("library", "sort", sort, 0, 2);
        S.sort = sort;
        gsize n = 0;
        char **rec = g_key_file_get_string_list(kf, "tools", "recent", &n, NULL);
        for (gsize i = 0; rec && i < n && i < 6; i++) S.recent[i] = (guint32)g_ascii_strtoull(rec[i], NULL, 16);
        g_strfreev(rec);
        char **f = g_key_file_get_string_list(kf, "library", "folders", &n, NULL);
        for (gsize i = 0; f && i < n; i++) if (*f[i]) g_ptr_array_add(S.folders, g_strdup(f[i]));
        g_strfreev(f);
    }
    g_key_file_free(kf);
    g_free(path);
    return &S;
}

void sn_settings_save(void)
{
    sn_settings();
    GKeyFile *kf = g_key_file_new();
    char buf[16];
#define SETC(grp, key, v) do { g_snprintf(buf, sizeof buf, "%08X", (guint)(v)); g_key_file_set_string(kf, grp, key, buf); } while (0)
    g_key_file_set_integer(kf, "tools", "tool", S.tool);
    g_key_file_set_integer(kf, "tools", "pen", S.pen);
    for (int i = 0; i < PEN_N; i++) {
        char *k1 = g_strdup_printf("%s-size", pen_keys[i]), *k2 = g_strdup_printf("%s-color", pen_keys[i]);
        g_key_file_set_double(kf, "pens", k1, S.pens[i].size);
        SETC("pens", k2, S.pens[i].color);
        g_free(k1); g_free(k2);
    }
    g_key_file_set_integer(kf, "tools", "eraser-stroke-mode", S.eraser_stroke_mode);
    g_key_file_set_double(kf, "tools", "eraser-size", S.eraser_size);
    g_key_file_set_boolean(kf, "tools", "shape-mode", S.shape_mode);
    char *rec[7] = { 0 };
    for (int i = 0; i < 6; i++) rec[i] = g_strdup_printf("%08X", S.recent[i]);
    g_key_file_set_string_list(kf, "tools", "recent", (const char *const *)rec, 6);
    for (int i = 0; i < 6; i++) g_free(rec[i]);
    g_key_file_set_boolean(kf, "input", "pen-only", S.pen_only);
    g_key_file_set_boolean(kf, "input", "prediction", S.prediction);
    g_key_file_set_double(kf, "input", "pressure", S.pressure);
    g_key_file_set_boolean(kf, "input", "show-stats", S.show_stats);
    g_key_file_set_integer(kf, "input", "barrel", S.barrel);
    g_key_file_set_integer(kf, "page", "template", S.default_tpl);
    SETC("page", "background", S.default_bg);
    g_key_file_set_double(kf, "text", "size", S.text_size);
    SETC("text", "color", S.text_color);
    g_key_file_set_integer(kf, "library", "sort", S.sort);
    g_key_file_set_string_list(kf, "library", "folders", (const char *const *)S.folders->pdata, S.folders->len);
    char *path = settings_path();
    g_key_file_save_to_file(kf, path, NULL);
    g_free(path);
    g_key_file_free(kf);
}

void sn_settings_push_recent(guint32 color)
{
    sn_settings();
    int at = 5;
    for (int i = 0; i < 6; i++) if (S.recent[i] == color) { at = i; break; }
    for (int i = at; i > 0; i--) S.recent[i] = S.recent[i - 1];
    S.recent[0] = color;
}

/* size slider (1..30) -> nominal stroke width in document points */
double sn_pen_base_width(PenType pen, double size)
{
    switch (pen) {
    case PEN_HIGHLIGHT: return size * 1.2;
    case PEN_BRUSH: return size * 0.45;
    case PEN_CALLI: return size * 0.4;
    default: return size * 0.22;
    }
}

double sn_pen_opacity(PenType pen)
{
    switch (pen) {
    case PEN_HIGHLIGHT: return 0.38;
    case PEN_PENCIL: return 0.82;
    default: return 1.0;
    }
}

const char *sn_pen_name(PenType pen)
{
    static const char *names[PEN_N] = { "圆珠笔", "钢笔", "铅笔", "毛笔", "书法笔", "荧光笔" };
    return names[pen];
}

const char *sn_pen_icon(PenType pen)
{
    static const char *icons[PEN_N] = { "sn-ballpen-symbolic", "sn-fountain-symbolic", "sn-pencil-symbolic",
                                        "sn-brush-symbolic", "sn-calligraphy-symbolic", "sn-highlighter-symbolic" };
    return icons[pen];
}

double sn_pen_pressure_factor(PenType pen, double p, double sens)
{
    double lo, hi;
    switch (pen) {
    case PEN_HIGHLIGHT: return 1.0;
    case PEN_BALL: lo = 0.80; hi = 1.20; break;
    case PEN_PENCIL: lo = 0.65; hi = 1.25; break;
    case PEN_BRUSH: lo = 0.12; hi = 2.10; break;
    default: lo = 0.45; hi = 1.45; break;      /* fountain */
    }
    double f = pow(CLAMP(p, 0.0, 1.0), 0.65);  /* gamma: light hands still get a usable range */
    double k = 2.0 * CLAMP(sens, 0.0, 1.0);    /* sens 0.5 -> the ranges above, 0 -> constant */
    double l = MAX(0.05, 1.0 - (1.0 - lo) * k), h = 1.0 + (hi - 1.0) * k;
    return l + (h - l) * f;
}
