/*
 * surface-osk — Microsoft Surface Pro 7 Type Cover On-Screen Keyboard
 * with Overlaid Center Touchpad (tap=key, slide=mouse), Dual EN/AR Legends,
 * Multi-Touch Support, DMS Dynamic Theme Sync, and Unix Socket Daemon.
 *
 * Wayland / niri / gtk4-layer-shell + /dev/uinput
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cairo.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <gtk4-layer-shell.h>
#include <pango/pangocairo.h>

/* -------------------------------------------------------------------------- */
/* Constants & Types                                                          */
/* -------------------------------------------------------------------------- */

#define TOTAL_UNITS           15.0
#define HEADER_H_LOGICAL      36.0
#define PAD_OUTER_X           10.0
#define PAD_OUTER_TOP          6.0
#define PAD_OUTER_BOTTOM       8.0
#define KEY_GAP_X              4.0
#define KEY_GAP_Y              4.0

/* Center touchpad overlay spans Rows 1..4, x = 3.75u .. 11.25u (7.5u wide, centered at 7.5u) */
#define TP_U_START             3.75
#define TP_U_END              11.25
#define TP_ROW_START           1
#define TP_ROW_END             4

#define TS_MAX_SLOTS           10
#define TS_TAP_MAX_MS          420
#define TS_TAP_MAX_TRAVEL      0.045 /* normalized screen fraction (~10mm) */
#define TS_TAP_DEBOUNCE_US     650000LL

#define TP_DRAG_THRESHOLD      7.5   /* logical px before armed key becomes mouse/gesture */
#define TP_MAX_SLOTS           5     /* 1..5 simultaneous fingers for libinput/niri gestures */
#define TP_MAX_MM_X          360.0
#define TP_MAX_MM_Y          220.0
#define TP_ABS_RES            20     /* units per mm */
#define TP_ABS_MAX_X        7200     /* 360mm at 20 units/mm */
#define TP_ABS_MAX_Y        4400     /* 220mm at 20 units/mm */
#define REPEAT_DELAY_MS        400
#define REPEAT_INTERVAL_MS      42
#define MAX_TOUCHES             12
#define MAX_WATCHERS            16
#define MAX_TRAIL               24

typedef enum {
    TP_MODE_AUTO = 0,  /* Tap middle keys = type key; slide = move mouse */
    TP_MODE_PAD  = 1,  /* Middle area acts purely as touchpad (tap=LMB, slide=move) */
    TP_MODE_KEYS = 2   /* Middle area acts purely as normal keys */
} TouchpadMode;

typedef enum {
    SIZE_COMPACT  = 0,
    SIZE_STANDARD = 1,
    SIZE_TALL     = 2
} SizePreset;

typedef enum {
    MOD_NONE  = 0,
    MOD_SHIFT = 1,
    MOD_CTRL  = 2,
    MOD_ALT   = 3,
    MOD_SUPER = 4,
    MOD_FN    = 5
} ModKind;

typedef enum {
    MOD_STATE_OFF    = 0,
    MOD_STATE_LATCH  = 1,
    MOD_STATE_LOCK   = 2
} ModState;

typedef enum {
    KK_NORMAL   = 0,
    KK_MODIFIER = 1,
    KK_CAPS     = 2,
    KK_SPACE    = 3,
    KK_FN_DUAL  = 4,  /* F1-F12 row with Surface media/nav primary icon */
    KK_ARROW    = 5,
    KK_ACTION   = 6   /* Enter, Backspace, Tab, Esc, Del, PrtSc, Menu */
} KeyKind;

typedef struct {
    int         row;          /* 0..5 */
    double      ux, uy;       /* grid units */
    double      uw, uh;       /* grid units */
    int         code;         /* primary evdev keycode */
    int         fn_code;      /* alternate evdev keycode when Fn active (0 = same) */
    KeyKind     kind;
    ModKind     mod;
    bool        repeatable;
    const char *en;           /* English unshifted legend */
    const char *en_shift;     /* English shifted legend (NULL = uppercase en or none) */
    const char *ar;           /* Arabic unshifted legend (NULL = same as en) */
    const char *ar_shift;     /* Arabic shifted legend (NULL = none) */
    const char *fn_label;     /* Label when Fn-mode icon is shown (for F-row / arrows / etc.) */
    const char *fn_sub;       /* Secondary label (e.g. "F1" when icon active) */
    /* Computed at layout build */
    bool        in_tp_zone;
    double      px, py, pw, ph;
    /* Visual state */
    int         pressed_count;
} KeyDef;

typedef enum {
    HBTN_LMB = 0,
    HBTN_DRAG_LOCK,
    HBTN_MMB,
    HBTN_RMB,
    HBTN_MODE_AUTO,
    HBTN_MODE_PAD,
    HBTN_MODE_KEYS,
    HBTN_SENS_DOWN,
    HBTN_SENS_UP,
    HBTN_4TAP,
    HBTN_LANG,
    HBTN_SIZE,
    HBTN_HIDE,
    HBTN_COUNT
} HeaderBtnId;

typedef struct {
    HeaderBtnId id;
    double px, py, pw, ph;
    bool   pressed;
} HeaderBtn;

typedef struct {
    double r, g, b;
} Color;

typedef struct {
    Color bg;
    Color key_bg;
    Color key_mod_bg;
    Color key_pressed_bg;
    Color key_border;
    Color accent;
    Color accent_container;
    Color text;
    Color text_dim;
    Color urgent;
} ThemeColors;

typedef enum {
    TC_NONE = 0,
    TC_KEY,           /* Direct key press outside touchpad (or Keys-Only mode) */
    TC_HEADER,        /* Header button */
    TC_TP_ARMED,      /* Auto mode: 1st finger waiting tap vs slide/multi-finger */
    TC_TP_MT,         /* Active finger forwarded live to virtual MT touchpad (libinput/niri) */
    TC_TP_CLICK       /* 2nd finger clicking/dragging LMB while 1st finger moves pointer */
} TouchKind;

typedef struct {
    bool              active;
    void             *seq;         /* GdkEventSequence* or fake pointer token for mouse */
    TouchKind         kind;
    int               key_idx;
    int               header_idx;
    int               mt_slot;     /* 0..TP_MAX_SLOTS-1 when kind == TC_TP_MT, else -1 */
    int               sent_code;   /* Actual evdev code sent on press (for TC_KEY) */
    ModKind           held_mod;    /* Modifier held directly by this finger */
    bool              mod_used;    /* Whether another key was pressed while holding mod */
    double            start_x, start_y;
    double            last_x, last_y;
    gint64            start_time_us;
} TouchPoint;

typedef struct {
    bool              used;
    int               tracking_id;
    int               x, y;
    double            vx, vy;      /* virtual position in mm */
    double            raw_x, raw_y;/* last screen-logical position */
} MtSlot;

typedef struct {
    double x, y;
    double alpha;
} TrailPoint;

typedef struct {
    /* GTK / Layer Shell */
    GtkApplication    *app;
    GtkWidget         *window;
    GtkWidget         *darea;
    bool               visible;
    double             width, height;
    double             row_base_h;
    double             unit_w;
    double             kbd_x0, kbd_y0;
    double             tp_px, tp_py, tp_pw, tp_ph;

    /* uinput FDs */
    int                kbd_fd;
    int                tp_fd;          /* True Type-B MT Precision Touchpad for libinput/niri */
    int                btn_fd;         /* Companion pointer buttons (L / Drag / M / R header btns) */

    /* Keyboard state */
    ModState           mod_state[6];
    int                mod_hold_count[6];
    bool               mod_evdev_down[6];
    bool               caps_lock;
    int                layout_idx;     /* 0 = EN (us), 1 = AR (ara) */
    bool               lmb_held;
    bool               drag_lock;
    bool               rmb_held;
    bool               mmb_held;

    /* Preferences */
    TouchpadMode       tp_mode;
    SizePreset         size_preset;
    double             tp_sens;        /* 0.8 .. 5.0 */
    double             scroll_sens;
    double             opacity;        /* 0.20 .. 0.98 (panel alpha) */
    bool               four_finger_tap;/* Toggle OSK via 4-finger screen tap */
    int                secondary_mode; /* -1 = auto from niri layouts, 0 = off, 1 = Arabic */
    bool               has_arabic;     /* Computed from niri layout names */

    /* Global touchscreen 4-finger tap detector */
    int                ts_fd;
    guint              ts_watch_id;
    guint              ts_retry_id;
    int                ts_cur_slot;
    int                ts_prev_active;
    int32_t            ts_span_x, ts_span_y;
    struct {
        bool   used;
        bool   need_sx;
        bool   need_sy;
        int    id;
        int    sx, sy;
        int    cx, cy;
    } ts_slots[TS_MAX_SLOTS];
    int                ts_peak_fingers;
    gint64             ts_start_us;
    gint64             ts_last_toggle_us;
    bool               ts_canceled;

    /* Touchpad runtime */
    TouchPoint         touches[MAX_TOUCHES];
    MtSlot             mt_slots[TP_MAX_SLOTS];
    int                mt_next_id;
    int                mt_active_count;
    int                mt_peak_fingers;
    bool               tp_anchor_set;
    double             tp_anchor_x, tp_anchor_y;
    double             swipe_accum_x, swipe_accum_y;
    int                swipe_axis;     /* 0 = unlocked, 1 = horizontal, 2 = vertical */
    bool               tp_cursor_moved;/* True once 1st finger already moving cursor alone */
    gint64             tp_first_down_us;
    bool               tp_click_held;  /* True when 2nd finger holds LMB during pointer move */
    double             tp_glow;        /* 0..1 */
    TrailPoint         trail[MAX_TRAIL];

    /* Pointer ghost / click-through mode when mouse is under the keyboard */
    bool               pointer_ghost;
    double             ghost_y;        /* Estimated mouse Y inside keyboard [0..height] */
    int                ptr_fds[16];
    guint              ptr_watches[16];
    bool               ptr_is_abs[16];
    int                ptr_last_y[16];
    bool               ptr_have_y[16];
    int                num_ptr_fds;
    gint64             ghost_entered_us;
    int                trail_count;
    guint              anim_timer_id;
    char               status_flash[64];
    gint64             status_flash_until_us;

    /* Key repeat */
    guint              repeat_timer_id;
    int                repeat_code;
    bool               repeat_initial;

    /* Layout & Controls */
    KeyDef            *keys;
    int                num_keys;
    HeaderBtn          hbtns[HBTN_COUNT];

    /* Theme */
    ThemeColors        theme;

    /* IPC */
    int                sock_fd;
    guint              sock_source_id;
    int                watchers[MAX_WATCHERS];
    int                num_watchers;
    char               sock_path[256];
    char               state_path[256];
    char               config_path[512];

    /* niri layout watcher */
    GSubprocess       *niri_proc;
    GDataInputStream  *niri_stream;
    GCancellable      *niri_cancel;
} AppState;

static AppState *g_app = NULL;
static volatile sig_atomic_t g_pending_toggle = 0;
static volatile sig_atomic_t g_pending_quit = 0;

/* -------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* -------------------------------------------------------------------------- */

static double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static bool parse_hex_color(const char *s, Color *out) {
    if (!s) return false;
    while (*s && (*s == ' ' || *s == '\t' || *s == '"')) s++;
    if (*s != '#') return false;
    s++;
    size_t len = 0;
    while (isxdigit((unsigned char)s[len])) len++;
    if (len < 6) return false;
    unsigned int r = 0, g = 0, b = 0;
    if (sscanf(s, "%02x%02x%02x", &r, &g, &b) != 3) return false;
    out->r = r / 255.0;
    out->g = g / 255.0;
    out->b = b / 255.0;
    return true;
}

static void init_default_theme(ThemeColors *t) {
    parse_hex_color("#12161d", &t->bg);
    parse_hex_color("#282e38", &t->key_bg);
    parse_hex_color("#1c2129", &t->key_mod_bg);
    parse_hex_color("#3d5a78", &t->key_pressed_bg);
    parse_hex_color("#465060", &t->key_border);
    parse_hex_color("#a0cafd", &t->accent);
    parse_hex_color("#194975", &t->accent_container);
    parse_hex_color("#eff3f8", &t->text);
    parse_hex_color("#8d9199", &t->text_dim);
    parse_hex_color("#ffb4ab", &t->urgent);
}

static void load_dms_theme(AppState *st) {
    init_default_theme(&st->theme);
    const char *home = g_get_home_dir();
    if (!home) return;
    char *path = g_build_filename(home, ".config", "niri", "dms", "colors.kdl", NULL);
    FILE *f = fopen(path, "r");
    g_free(path);
    if (!f) return;

    char line[256];
    bool in_focus_ring = false;
    bool in_highlight = false;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "focus-ring")) in_focus_ring = true;
        if (strstr(line, "highlight")) in_highlight = true;
        if (strchr(line, '}')) {
            in_focus_ring = false;
            in_highlight = false;
        }
        char *hash = strchr(line, '#');
        if (!hash) continue;
        if (in_focus_ring && strstr(line, "active-color")) {
            parse_hex_color(hash, &st->theme.accent);
        } else if (in_focus_ring && strstr(line, "inactive-color")) {
            parse_hex_color(hash, &st->theme.text_dim);
        } else if (in_focus_ring && strstr(line, "urgent-color")) {
            parse_hex_color(hash, &st->theme.urgent);
        } else if (in_highlight && strstr(line, "active-color")) {
            parse_hex_color(hash, &st->theme.accent_container);
        }
    }
    fclose(f);
}

static void load_paths(AppState *st) {
    const char *rt = g_get_user_runtime_dir();
    if (rt && rt[0]) {
        snprintf(st->sock_path, sizeof(st->sock_path), "%s/surface-osk.sock", rt);
        snprintf(st->state_path, sizeof(st->state_path), "%s/surface-osk.state", rt);
    } else {
        snprintf(st->sock_path, sizeof(st->sock_path), "/tmp/surface-osk-%d.sock", (int)getuid());
        snprintf(st->state_path, sizeof(st->state_path), "/tmp/surface-osk-%d.state", (int)getuid());
    }
    const char *cfg = g_get_user_config_dir();
    if (cfg && cfg[0]) {
        snprintf(st->config_path, sizeof(st->config_path), "%s/surface-osk/config", cfg);
    } else {
        snprintf(st->config_path, sizeof(st->config_path), "%s/.config/surface-osk/config", g_get_home_dir());
    }
}

static void load_prefs(AppState *st) {
    st->tp_mode = TP_MODE_AUTO;
    st->size_preset = SIZE_STANDARD;
    st->tp_sens = 1.9;
    st->scroll_sens = 1.15;
    st->opacity = 0.46;
    st->four_finger_tap = true;
    st->secondary_mode = -1; /* auto-detect from active compositor layouts */

    FILE *f = fopen(st->config_path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        int iv = 0;
        double dv = 0.0;
        if (sscanf(line, "tp_mode=%d", &iv) == 1 && iv >= 0 && iv <= 2) {
            st->tp_mode = (TouchpadMode)iv;
        } else if (sscanf(line, "size_preset=%d", &iv) == 1 && iv >= 0 && iv <= 2) {
            st->size_preset = (SizePreset)iv;
        } else if (sscanf(line, "tp_sens=%lf", &dv) == 1) {
            st->tp_sens = clampd(dv, 0.8, 5.0);
        } else if (sscanf(line, "opacity=%lf", &dv) == 1) {
            st->opacity = clampd(dv, 0.20, 0.98);
        } else if (sscanf(line, "four_finger_tap=%d", &iv) == 1) {
            st->four_finger_tap = (iv != 0);
        } else if (sscanf(line, "secondary_mode=%d", &iv) == 1 && iv >= -1 && iv <= 1) {
            st->secondary_mode = iv;
        }
    }
    fclose(f);
}

static void save_prefs(AppState *st) {
    char *dir = g_path_get_dirname(st->config_path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    FILE *f = fopen(st->config_path, "w");
    if (!f) return;
    fprintf(f, "tp_mode=%d\nsize_preset=%d\ntp_sens=%.2f\nopacity=%.2f\nfour_finger_tap=%d\nsecondary_mode=%d\n",
            (int)st->tp_mode, (int)st->size_preset, st->tp_sens,
            st->opacity, st->four_finger_tap ? 1 : 0, st->secondary_mode);
    fclose(f);
}

static void write_state_file(AppState *st) {
    FILE *f = fopen(st->state_path, "w");
    if (!f) return;
    fprintf(f, "%s\n", st->visible ? "visible" : "hidden");
    fclose(f);
}

static void flash_status(AppState *st, const char *msg, int duration_ms) {
    g_strlcpy(st->status_flash, msg, sizeof(st->status_flash));
    st->status_flash_until_us = g_get_monotonic_time() + (gint64)duration_ms * 1000;
}

static double size_preset_height(SizePreset p) {
    switch (p) {
        case SIZE_COMPACT:  return 268.0;
        case SIZE_TALL:     return 430.0;
        case SIZE_STANDARD:
        default:            return 348.0;
    }
}

static void apply_size_preset(AppState *st) {
    if (!st->window || !st->darea) return;
    int h = (int)size_preset_height(st->size_preset);
    /* Update both drawing area and layer-shell window so GTK4 grows AND shrinks cleanly */
    gtk_widget_set_size_request(st->darea, -1, h);
    gtk_widget_set_size_request(st->window, -1, h);
    gtk_window_set_default_size(GTK_WINDOW(st->window), -1, h);
    gtk_widget_queue_resize(st->darea);
    gtk_widget_queue_resize(st->window);
    gtk_widget_queue_draw(st->darea);
}

/* -------------------------------------------------------------------------- */
/* Surface Pro 7 Type Cover (US ANSI) + Fedora ara Keymap Definition          */
/* -------------------------------------------------------------------------- */

static KeyDef g_surface_keys[] = {
    /* Row 0: Function & Media Row (15.0u total, height 0.72u) */
    {0, 0.00, 0.00, 1.00, 0.72, KEY_ESC,        0,                KK_ACTION,  MOD_NONE, false, "Esc",   NULL, NULL, NULL, NULL,  NULL,  false,0,0,0,0,0},
    {0, 1.00, 0.00, 0.96, 0.72, KEY_KBDILLUMDOWN, KEY_F1,         KK_FN_DUAL, MOD_NONE, false, "F1",    NULL, NULL, NULL, "⌨−",  "F1",  false,0,0,0,0,0},
    {0, 1.96, 0.00, 0.96, 0.72, KEY_KBDILLUMUP,   KEY_F2,         KK_FN_DUAL, MOD_NONE, false, "F2",    NULL, NULL, NULL, "⌨+",  "F2",  false,0,0,0,0,0},
    {0, 2.92, 0.00, 0.96, 0.72, KEY_MUTE,         KEY_F3,         KK_FN_DUAL, MOD_NONE, false, "F3",    NULL, NULL, NULL, "🔇",  "F3",  false,0,0,0,0,0},
    {0, 3.88, 0.00, 0.96, 0.72, KEY_VOLUMEDOWN,   KEY_F4,         KK_FN_DUAL, MOD_NONE, true,  "F4",    NULL, NULL, NULL, "🔉",  "F4",  false,0,0,0,0,0},
    {0, 4.84, 0.00, 0.96, 0.72, KEY_VOLUMEUP,     KEY_F5,         KK_FN_DUAL, MOD_NONE, true,  "F5",    NULL, NULL, NULL, "🔊",  "F5",  false,0,0,0,0,0},
    {0, 5.80, 0.00, 0.96, 0.72, KEY_PLAYPAUSE,    KEY_F6,         KK_FN_DUAL, MOD_NONE, false, "F6",    NULL, NULL, NULL, "⏯",   "F6",  false,0,0,0,0,0},
    {0, 6.76, 0.00, 0.96, 0.72, KEY_BRIGHTNESSDOWN, KEY_F7,       KK_FN_DUAL, MOD_NONE, true,  "F7",    NULL, NULL, NULL, "☀−",  "F7",  false,0,0,0,0,0},
    {0, 7.72, 0.00, 0.96, 0.72, KEY_BRIGHTNESSUP, KEY_F8,         KK_FN_DUAL, MOD_NONE, true,  "F8",    NULL, NULL, NULL, "☀+",  "F8",  false,0,0,0,0,0},
    {0, 8.68, 0.00, 0.96, 0.72, KEY_HOME,         KEY_F9,         KK_FN_DUAL, MOD_NONE, false, "F9",    NULL, NULL, NULL, "Home","F9",  false,0,0,0,0,0},
    {0, 9.64, 0.00, 0.96, 0.72, KEY_END,          KEY_F10,        KK_FN_DUAL, MOD_NONE, false, "F10",   NULL, NULL, NULL, "End", "F10", false,0,0,0,0,0},
    {0, 10.60,0.00, 0.96, 0.72, KEY_PAGEUP,       KEY_F11,        KK_FN_DUAL, MOD_NONE, true,  "F11",   NULL, NULL, NULL, "PgUp","F11", false,0,0,0,0,0},
    {0, 11.56,0.00, 0.96, 0.72, KEY_PAGEDOWN,     KEY_F12,        KK_FN_DUAL, MOD_NONE, true,  "F12",   NULL, NULL, NULL, "PgDn","F12", false,0,0,0,0,0},
    {0, 12.52,0.00, 1.18, 0.72, KEY_SYSRQ,        0,              KK_ACTION,  MOD_NONE, false, "PrtSc", NULL, NULL, NULL, NULL,  NULL,  false,0,0,0,0,0},
    {0, 13.70,0.00, 1.30, 0.72, KEY_DELETE,       KEY_INSERT,     KK_ACTION,  MOD_NONE, true,  "Del",   NULL, NULL, NULL, "Ins", "Del", false,0,0,0,0,0},

    /* Row 1: Number Row (15.0u total, uy=0.72) */
    {1, 0.00, 0.72, 1.00, 1.00, KEY_GRAVE,     0, KK_NORMAL, MOD_NONE, true, "`",  "~", "ذ", "◌ّ",  NULL, NULL, false,0,0,0,0,0},
    {1, 1.00, 0.72, 1.00, 1.00, KEY_1,         0, KK_NORMAL, MOD_NONE, true, "1",  "!", "1", "!",  NULL, NULL, false,0,0,0,0,0},
    {1, 2.00, 0.72, 1.00, 1.00, KEY_2,         0, KK_NORMAL, MOD_NONE, true, "2",  "@", "2", "@",  NULL, NULL, false,0,0,0,0,0},
    {1, 3.00, 0.72, 1.00, 1.00, KEY_3,         0, KK_NORMAL, MOD_NONE, true, "3",  "#", "3", "#",  NULL, NULL, false,0,0,0,0,0},
    {1, 4.00, 0.72, 1.00, 1.00, KEY_4,         0, KK_NORMAL, MOD_NONE, true, "4",  "$", "4", "$",  NULL, NULL, false,0,0,0,0,0},
    {1, 5.00, 0.72, 1.00, 1.00, KEY_5,         0, KK_NORMAL, MOD_NONE, true, "5",  "%", "5", "%",  NULL, NULL, false,0,0,0,0,0},
    {1, 6.00, 0.72, 1.00, 1.00, KEY_6,         0, KK_NORMAL, MOD_NONE, true, "6",  "^", "6", "^",  NULL, NULL, false,0,0,0,0,0},
    {1, 7.00, 0.72, 1.00, 1.00, KEY_7,         0, KK_NORMAL, MOD_NONE, true, "7",  "&", "7", "&",  NULL, NULL, false,0,0,0,0,0},
    {1, 8.00, 0.72, 1.00, 1.00, KEY_8,         0, KK_NORMAL, MOD_NONE, true, "8",  "*", "8", "*",  NULL, NULL, false,0,0,0,0,0},
    {1, 9.00, 0.72, 1.00, 1.00, KEY_9,         0, KK_NORMAL, MOD_NONE, true, "9",  "(", "9", ")",  NULL, NULL, false,0,0,0,0,0},
    {1, 10.00,0.72, 1.00, 1.00, KEY_0,         0, KK_NORMAL, MOD_NONE, true, "0",  ")", "0", "(",  NULL, NULL, false,0,0,0,0,0},
    {1, 11.00,0.72, 1.00, 1.00, KEY_MINUS,     0, KK_NORMAL, MOD_NONE, true, "-",  "_", "-", "_",  NULL, NULL, false,0,0,0,0,0},
    {1, 12.00,0.72, 1.00, 1.00, KEY_EQUAL,     0, KK_NORMAL, MOD_NONE, true, "=",  "+", "=", "+",  NULL, NULL, false,0,0,0,0,0},
    {1, 13.00,0.72, 2.00, 1.00, KEY_BACKSPACE, 0, KK_ACTION, MOD_NONE, true, "⌫",  NULL, NULL, NULL, NULL, NULL, false,0,0,0,0,0},

    /* Row 2: QWERTY Row (15.0u total, uy=1.72) */
    {2, 0.00, 1.72, 1.50, 1.00, KEY_TAB,        0, KK_ACTION, MOD_NONE, true, "Tab", NULL, NULL, NULL, NULL, NULL, false,0,0,0,0,0},
    {2, 1.50, 1.72, 1.00, 1.00, KEY_Q,          0, KK_NORMAL, MOD_NONE, true, "q", "Q", "ض", "◌َ",  NULL, NULL, false,0,0,0,0,0},
    {2, 2.50, 1.72, 1.00, 1.00, KEY_W,          0, KK_NORMAL, MOD_NONE, true, "w", "W", "ص", "◌ً",  NULL, NULL, false,0,0,0,0,0},
    {2, 3.50, 1.72, 1.00, 1.00, KEY_E,          0, KK_NORMAL, MOD_NONE, true, "e", "E", "ث", "◌ُ",  NULL, NULL, false,0,0,0,0,0},
    {2, 4.50, 1.72, 1.00, 1.00, KEY_R,          0, KK_NORMAL, MOD_NONE, true, "r", "R", "ق", "◌ٌ",  NULL, NULL, false,0,0,0,0,0},
    {2, 5.50, 1.72, 1.00, 1.00, KEY_T,          0, KK_NORMAL, MOD_NONE, true, "t", "T", "ف", "ﻹ",  NULL, NULL, false,0,0,0,0,0},
    {2, 6.50, 1.72, 1.00, 1.00, KEY_Y,          0, KK_NORMAL, MOD_NONE, true, "y", "Y", "غ", "إ",  NULL, NULL, false,0,0,0,0,0},
    {2, 7.50, 1.72, 1.00, 1.00, KEY_U,          0, KK_NORMAL, MOD_NONE, true, "u", "U", "ع", "`",  NULL, NULL, false,0,0,0,0,0},
    {2, 8.50, 1.72, 1.00, 1.00, KEY_I,          0, KK_NORMAL, MOD_NONE, true, "i", "I", "ه", "÷",  NULL, NULL, false,0,0,0,0,0},
    {2, 9.50, 1.72, 1.00, 1.00, KEY_O,          0, KK_NORMAL, MOD_NONE, true, "o", "O", "خ", "×",  NULL, NULL, false,0,0,0,0,0},
    {2, 10.50,1.72, 1.00, 1.00, KEY_P,          0, KK_NORMAL, MOD_NONE, true, "p", "P", "ح", "؛",  NULL, NULL, false,0,0,0,0,0},
    {2, 11.50,1.72, 1.00, 1.00, KEY_LEFTBRACE,  0, KK_NORMAL, MOD_NONE, true, "[", "{", "ج", "<",  NULL, NULL, false,0,0,0,0,0},
    {2, 12.50,1.72, 1.00, 1.00, KEY_RIGHTBRACE, 0, KK_NORMAL, MOD_NONE, true, "]", "}", "د", ">",  NULL, NULL, false,0,0,0,0,0},
    {2, 13.50,1.72, 1.50, 1.00, KEY_BACKSLASH,  0, KK_NORMAL, MOD_NONE, true, "\\","|", "\\","|",  NULL, NULL, false,0,0,0,0,0},

    /* Row 3: Home Row (15.0u total, uy=2.72) */
    {3, 0.00, 2.72, 1.75, 1.00, KEY_CAPSLOCK,   0, KK_CAPS,   MOD_NONE, false, "Caps", NULL, NULL, NULL, NULL, NULL, false,0,0,0,0,0},
    {3, 1.75, 2.72, 1.00, 1.00, KEY_A,          0, KK_NORMAL, MOD_NONE, true, "a", "A", "ش", "◌ِ",  NULL, NULL, false,0,0,0,0,0},
    {3, 2.75, 2.72, 1.00, 1.00, KEY_S,          0, KK_NORMAL, MOD_NONE, true, "s", "S", "س", "◌ٍ",  NULL, NULL, false,0,0,0,0,0},
    {3, 3.75, 2.72, 1.00, 1.00, KEY_D,          0, KK_NORMAL, MOD_NONE, true, "d", "D", "ي", "]",  NULL, NULL, false,0,0,0,0,0},
    {3, 4.75, 2.72, 1.00, 1.00, KEY_F,          0, KK_NORMAL, MOD_NONE, true, "f", "F", "ب", "[",  NULL, NULL, false,0,0,0,0,0},
    {3, 5.75, 2.72, 1.00, 1.00, KEY_G,          0, KK_NORMAL, MOD_NONE, true, "g", "G", "ل", "ﻷ",  NULL, NULL, false,0,0,0,0,0},
    {3, 6.75, 2.72, 1.00, 1.00, KEY_H,          0, KK_NORMAL, MOD_NONE, true, "h", "H", "ا", "أ",  NULL, NULL, false,0,0,0,0,0},
    {3, 7.75, 2.72, 1.00, 1.00, KEY_J,          0, KK_NORMAL, MOD_NONE, true, "j", "J", "ت", "ـ",  NULL, NULL, false,0,0,0,0,0},
    {3, 8.75, 2.72, 1.00, 1.00, KEY_K,          0, KK_NORMAL, MOD_NONE, true, "k", "K", "ن", "،",  NULL, NULL, false,0,0,0,0,0},
    {3, 9.75, 2.72, 1.00, 1.00, KEY_L,          0, KK_NORMAL, MOD_NONE, true, "l", "L", "م", "/",  NULL, NULL, false,0,0,0,0,0},
    {3, 10.75,2.72, 1.00, 1.00, KEY_SEMICOLON,  0, KK_NORMAL, MOD_NONE, true, ";", ":", "ك", ":",  NULL, NULL, false,0,0,0,0,0},
    {3, 11.75,2.72, 1.00, 1.00, KEY_APOSTROPHE, 0, KK_NORMAL, MOD_NONE, true, "'", "\"","ط", "\"", NULL, NULL, false,0,0,0,0,0},
    {3, 12.75,2.72, 2.25, 1.00, KEY_ENTER,      0, KK_ACTION, MOD_NONE, false,"Enter", NULL, NULL, NULL, NULL, NULL, false,0,0,0,0,0},

    /* Row 4: Bottom Alpha Row (15.0u total, uy=3.72) */
    {4, 0.00, 3.72, 2.25, 1.00, KEY_LEFTSHIFT,  0, KK_MODIFIER, MOD_SHIFT, false, "⇧ Shift", NULL, NULL, NULL, NULL, NULL, false,0,0,0,0,0},
    {4, 2.25, 3.72, 1.00, 1.00, KEY_Z,          0, KK_NORMAL,   MOD_NONE,  true,  "z", "Z", "ئ", "~",  NULL, NULL, false,0,0,0,0,0},
    {4, 3.25, 3.72, 1.00, 1.00, KEY_X,          0, KK_NORMAL,   MOD_NONE,  true,  "x", "X", "ء", "◌ْ",  NULL, NULL, false,0,0,0,0,0},
    {4, 4.25, 3.72, 1.00, 1.00, KEY_C,          0, KK_NORMAL,   MOD_NONE,  true,  "c", "C", "ؤ", "}",  NULL, NULL, false,0,0,0,0,0},
    {4, 5.25, 3.72, 1.00, 1.00, KEY_V,          0, KK_NORMAL,   MOD_NONE,  true,  "v", "V", "ر", "{",  NULL, NULL, false,0,0,0,0,0},
    {4, 6.25, 3.72, 1.00, 1.00, KEY_B,          0, KK_NORMAL,   MOD_NONE,  true,  "b", "B", "لا","ﻵ",  NULL, NULL, false,0,0,0,0,0},
    {4, 7.25, 3.72, 1.00, 1.00, KEY_N,          0, KK_NORMAL,   MOD_NONE,  true,  "n", "N", "ى", "آ",  NULL, NULL, false,0,0,0,0,0},
    {4, 8.25, 3.72, 1.00, 1.00, KEY_M,          0, KK_NORMAL,   MOD_NONE,  true,  "m", "M", "ة", "'",  NULL, NULL, false,0,0,0,0,0},
    {4, 9.25, 3.72, 1.00, 1.00, KEY_COMMA,      0, KK_NORMAL,   MOD_NONE,  true,  ",", "<", "و", ",",  NULL, NULL, false,0,0,0,0,0},
    {4, 10.25,3.72, 1.00, 1.00, KEY_DOT,        0, KK_NORMAL,   MOD_NONE,  true,  ".", ">", "ز", ".",  NULL, NULL, false,0,0,0,0,0},
    {4, 11.25,3.72, 1.00, 1.00, KEY_SLASH,      0, KK_NORMAL,   MOD_NONE,  true,  "/", "?", "ظ", "؟",  NULL, NULL, false,0,0,0,0,0},
    {4, 12.25,3.72, 2.75, 1.00, KEY_RIGHTSHIFT, 0, KK_MODIFIER, MOD_SHIFT, false, "⇧ Shift", NULL, NULL, NULL, NULL, NULL, false,0,0,0,0,0},

    /* Row 5: Modifiers, Space, Half-height Arrows (15.0u total, uy=4.72) */
    {5, 0.00, 4.72, 1.25, 1.00, KEY_LEFTCTRL,   0,          KK_MODIFIER, MOD_CTRL,  false, "Ctrl",  NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 1.25, 4.72, 1.00, 1.00, 0,              0,          KK_MODIFIER, MOD_FN,    false, "Fn",    NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 2.25, 4.72, 1.00, 1.00, KEY_LEFTMETA,   0,          KK_MODIFIER, MOD_SUPER, false, "⊞",     NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 3.25, 4.72, 1.00, 1.00, KEY_LEFTALT,    0,          KK_MODIFIER, MOD_ALT,   false, "Alt",   NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 4.25, 4.72, 5.00, 1.00, KEY_SPACE,      KEY_SYSRQ,  KK_SPACE,    MOD_NONE,  true,  "Space", NULL, NULL, NULL, "PrtSc", NULL, false,0,0,0,0,0},
    {5, 9.25, 4.72, 1.00, 1.00, KEY_RIGHTALT,   0,          KK_MODIFIER, MOD_ALT,   false, "Alt",   NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 10.25,4.72, 1.00, 1.00, KEY_COMPOSE,    0,          KK_ACTION,   MOD_NONE,  false, "▤",     NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 11.25,4.72, 1.00, 1.00, KEY_RIGHTCTRL,  0,          KK_MODIFIER, MOD_CTRL,  false, "Ctrl",  NULL, NULL, NULL, NULL,  NULL, false,0,0,0,0,0},
    {5, 12.25,4.72, 0.90, 1.00, KEY_LEFT,       KEY_HOME,   KK_ARROW,    MOD_NONE,  true,  "◄",     NULL, NULL, NULL, "Home",  NULL, false,0,0,0,0,0},
    {5, 13.15,4.72, 0.95, 0.50, KEY_UP,         KEY_PAGEUP, KK_ARROW,    MOD_NONE,  true,  "▲",     NULL, NULL, NULL, "PgUp",  NULL, false,0,0,0,0,0},
    {5, 13.15,5.22, 0.95, 0.50, KEY_DOWN,       KEY_PAGEDOWN,KK_ARROW,   MOD_NONE,  true,  "▼",     NULL, NULL, NULL, "PgDn",  NULL, false,0,0,0,0,0},
    {5, 14.10,4.72, 0.90, 1.00, KEY_RIGHT,      KEY_END,    KK_ARROW,    MOD_NONE,  true,  "►",     NULL, NULL, NULL, "End",   NULL, false,0,0,0,0,0},
};

/* -------------------------------------------------------------------------- */
/* /dev/uinput Virtual Keyboard & Virtual Mouse                               */
/* -------------------------------------------------------------------------- */

static int write_event(int fd, uint16_t type, uint16_t code, int32_t value) {
    if (fd < 0) return -1;
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    ssize_t n = write(fd, &ev, sizeof(ev));
    return (n == (ssize_t)sizeof(ev)) ? 0 : -1;
}

static void sync_dev(int fd) {
    write_event(fd, EV_SYN, SYN_REPORT, 0);
}

static int create_uinput_keyboard(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "surface-osk: failed to open /dev/uinput for keyboard: %s\n", strerror(errno));
        return -1;
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);

    /* Enable all standard keys through KEY_MICMUTE plus our key array */
    for (int k = 1; k < 248; k++) {
        ioctl(fd, UI_SET_KEYBIT, k);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(g_surface_keys); i++) {
        if (g_surface_keys[i].code > 0) ioctl(fd, UI_SET_KEYBIT, g_surface_keys[i].code);
        if (g_surface_keys[i].fn_code > 0) ioctl(fd, UI_SET_KEYBIT, g_surface_keys[i].fn_code);
    }

    struct uinput_setup us;
    memset(&us, 0, sizeof(us));
    us.id.bustype = BUS_USB;
    us.id.vendor  = 0x045e;
    us.id.product = 0x09c1;
    snprintf(us.name, sizeof(us.name), "Surface Pro OSK Keyboard");

    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "surface-osk: UI_DEV_CREATE keyboard failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void setup_abs_axis(int fd, uint16_t code, int32_t min, int32_t max, int32_t res) {
    struct uinput_abs_setup abs;
    memset(&abs, 0, sizeof(abs));
    abs.code = code;
    abs.absinfo.minimum = min;
    abs.absinfo.maximum = max;
    abs.absinfo.resolution = res;
    ioctl(fd, UI_SET_ABSBIT, code);
    if (ioctl(fd, UI_ABS_SETUP, &abs) < 0) {
        fprintf(stderr, "surface-osk: UI_ABS_SETUP(%u) failed: %s\n", code, strerror(errno));
    }
}

/* True Type-B Multi-Touch Precision Touchpad recognized by udev/libinput/niri */
static int create_uinput_touchpad(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "surface-osk: failed to open /dev/uinput for touchpad: %s\n", strerror(errno));
        return -1;
    }
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);

    /* Identify as laptop clickpad/touchpad (NOT touchscreen) */
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_POINTER);
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_BUTTONPAD);

    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_FINGER);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_DOUBLETAP);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_TRIPLETAP);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_QUADTAP);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_QUINTTAP);

    setup_abs_axis(fd, ABS_X, 0, TP_ABS_MAX_X, TP_ABS_RES);
    setup_abs_axis(fd, ABS_Y, 0, TP_ABS_MAX_Y, TP_ABS_RES);
    setup_abs_axis(fd, ABS_MT_SLOT, 0, TP_MAX_SLOTS - 1, 0);
    setup_abs_axis(fd, ABS_MT_TRACKING_ID, 0, 65535, 0);
    setup_abs_axis(fd, ABS_MT_POSITION_X, 0, TP_ABS_MAX_X, TP_ABS_RES);
    setup_abs_axis(fd, ABS_MT_POSITION_Y, 0, TP_ABS_MAX_Y, TP_ABS_RES);

    struct uinput_setup us;
    memset(&us, 0, sizeof(us));
    us.id.bustype = BUS_USB;
    us.id.vendor  = 0x045e;
    us.id.product = 0x09c2;
    us.id.version = 0x0100;
    snprintf(us.name, sizeof(us.name), "Surface Pro OSK Touchpad");

    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "surface-osk: UI_DEV_CREATE touchpad failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/* Companion mouse device exclusively for header L/Drag/M/R buttons */
static int create_uinput_buttons(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "surface-osk: failed to open /dev/uinput for buttons: %s\n", strerror(errno));
        return -1;
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);

    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
    ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
    ioctl(fd, UI_SET_RELBIT, REL_X);
    ioctl(fd, UI_SET_RELBIT, REL_Y);

    struct uinput_setup us;
    memset(&us, 0, sizeof(us));
    us.id.bustype = BUS_USB;
    us.id.vendor  = 0x045e;
    us.id.product = 0x09c3;
    us.id.version = 0x0100;
    snprintf(us.name, sizeof(us.name), "Surface Pro OSK Buttons");

    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "surface-osk: UI_DEV_CREATE buttons failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static bool is_mod_active(AppState *st, ModKind m) {
    return (st->mod_state[m] != MOD_STATE_OFF) || (st->mod_hold_count[m] > 0);
}

static int mod_evdev_code(ModKind m) {
    switch (m) {
        case MOD_SHIFT: return KEY_LEFTSHIFT;
        case MOD_CTRL:  return KEY_LEFTCTRL;
        case MOD_ALT:   return KEY_LEFTALT;
        case MOD_SUPER: return KEY_LEFTMETA;
        default:        return 0;
    }
}

static void emit_kbd_state(AppState *st, int code, int val) {
    if (code <= 0 || st->kbd_fd < 0) return;
    write_event(st->kbd_fd, EV_KEY, (uint16_t)code, val);
    sync_dev(st->kbd_fd);
}

static void emit_mouse_btn(AppState *st, int btn, int val) {
    if (st->btn_fd < 0) return;
    write_event(st->btn_fd, EV_KEY, (uint16_t)btn, val);
    sync_dev(st->btn_fd);
}

static void tp_sync_tools(AppState *st) {
    if (st->tp_fd < 0) return;
    int count = 0;
    int primary_slot = -1;
    for (int i = 0; i < TP_MAX_SLOTS; i++) {
        if (st->mt_slots[i].used) {
            if (primary_slot < 0) primary_slot = i;
            count++;
        }
    }
    st->mt_active_count = count;
    if (count > st->mt_peak_fingers) st->mt_peak_fingers = count;

    write_event(st->tp_fd, EV_KEY, BTN_TOUCH, count > 0 ? 1 : 0);
    write_event(st->tp_fd, EV_KEY, BTN_TOOL_FINGER,    count == 1 ? 1 : 0);
    write_event(st->tp_fd, EV_KEY, BTN_TOOL_DOUBLETAP, count == 2 ? 1 : 0);
    write_event(st->tp_fd, EV_KEY, BTN_TOOL_TRIPLETAP, count == 3 ? 1 : 0);
    write_event(st->tp_fd, EV_KEY, BTN_TOOL_QUADTAP,   count == 4 ? 1 : 0);
    write_event(st->tp_fd, EV_KEY, BTN_TOOL_QUINTTAP,  count >= 5 ? 1 : 0);

    if (primary_slot >= 0) {
        write_event(st->tp_fd, EV_ABS, ABS_X, st->mt_slots[primary_slot].x);
        write_event(st->tp_fd, EV_ABS, ABS_Y, st->mt_slots[primary_slot].y);
    }
    sync_dev(st->tp_fd);

    if (count == 0) {
        st->tp_anchor_set = false;
        st->mt_peak_fingers = 0;
        st->swipe_accum_x = 0.0;
        st->swipe_accum_y = 0.0;
        st->swipe_axis = 0;
    } else if (count < 3) {
        st->swipe_accum_x = 0.0;
        st->swipe_accum_y = 0.0;
        st->swipe_axis = 0;
    }
}

static int tp_mt_begin(AppState *st, double x, double y, bool sync_now) {
    if (st->tp_fd < 0) return -1;
    int slot = -1;
    for (int i = 0; i < TP_MAX_SLOTS; i++) {
        if (!st->mt_slots[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;

    if (!st->tp_anchor_set) {
        st->tp_anchor_set = true;
        st->tp_anchor_x = x;
        st->tp_anchor_y = y;
    }
    /* Preserve real inter-finger separation cleanly in mm for libinput pinch/swipe */
    double vx = clampd(TP_MAX_MM_X * 0.5 + (x - st->tp_anchor_x) * 0.38, 0.0, TP_MAX_MM_X);
    double vy = clampd(TP_MAX_MM_Y * 0.5 + (y - st->tp_anchor_y) * 0.48, 0.0, TP_MAX_MM_Y);
    int ax = (int)llround(vx * TP_ABS_RES);
    int ay = (int)llround(vy * TP_ABS_RES);

    st->mt_next_id = (st->mt_next_id % 65534) + 1;
    st->mt_slots[slot].used = true;
    st->mt_slots[slot].tracking_id = st->mt_next_id;
    st->mt_slots[slot].vx = vx;
    st->mt_slots[slot].vy = vy;
    st->mt_slots[slot].raw_x = x;
    st->mt_slots[slot].raw_y = y;
    st->mt_slots[slot].x = ax;
    st->mt_slots[slot].y = ay;

    write_event(st->tp_fd, EV_ABS, ABS_MT_SLOT, slot);
    write_event(st->tp_fd, EV_ABS, ABS_MT_TRACKING_ID, st->mt_slots[slot].tracking_id);
    write_event(st->tp_fd, EV_ABS, ABS_MT_POSITION_X, ax);
    write_event(st->tp_fd, EV_ABS, ABS_MT_POSITION_Y, ay);
    if (sync_now) tp_sync_tools(st);
    return slot;
}

static void tp_mt_update(AppState *st, int slot, double x, double y, bool sync_now) {
    if (st->tp_fd < 0 || slot < 0 || slot >= TP_MAX_SLOTS || !st->mt_slots[slot].used) return;
    MtSlot *ms = &st->mt_slots[slot];
    double rdx = x - ms->raw_x;
    double rdy = y - ms->raw_y;
    ms->raw_x = x;
    ms->raw_y = y;

    double sens_scale = st->tp_sens / 1.9;
    double dx_mm = 0.0, dy_mm = 0.0;

    if (st->mt_active_count >= 3) {
        /* Effortless 3/4-finger swipes for niri, independent of low cursor sensitivity,
         * plus smart axis-lock so curved wrist movement stays locked on horizontal columns! */
        double eff = fmax(sens_scale, 1.0);
        double n = (double)st->mt_active_count;
        st->swipe_accum_x += rdx / n;
        st->swipe_accum_y += rdy / n;
        if (st->swipe_axis == 0 && hypot(st->swipe_accum_x, st->swipe_accum_y) >= 8.0) {
            /* Slightly favor horizontal lock because sideways 3-finger swipes naturally arc */
            if (fabs(st->swipe_accum_x) >= fabs(st->swipe_accum_y) * 0.85) {
                st->swipe_axis = 1;
            } else {
                st->swipe_axis = 2;
            }
        }
        dx_mm = rdx * 0.90 * eff;
        dy_mm = rdy * 0.80 * eff;
        if (st->swipe_axis == 1) dy_mm *= 0.06;
        else if (st->swipe_axis == 2) dx_mm *= 0.06;
    } else if (st->mt_active_count == 2) {
        double eff = fmax(sens_scale, 0.95);
        dx_mm = rdx * 0.42 * eff;
        dy_mm = rdy * 0.62 * eff;
    } else {
        dx_mm = rdx * 0.38 * sens_scale;
        dy_mm = rdy * 0.48 * sens_scale;
    }

    ms->vx = clampd(ms->vx + dx_mm, 0.0, TP_MAX_MM_X);
    ms->vy = clampd(ms->vy + dy_mm, 0.0, TP_MAX_MM_Y);
    int ax = (int)llround(ms->vx * TP_ABS_RES);
    int ay = (int)llround(ms->vy * TP_ABS_RES);
    if (ax == ms->x && ay == ms->y) return;

    ms->x = ax;
    ms->y = ay;
    write_event(st->tp_fd, EV_ABS, ABS_MT_SLOT, slot);
    write_event(st->tp_fd, EV_ABS, ABS_MT_POSITION_X, ax);
    write_event(st->tp_fd, EV_ABS, ABS_MT_POSITION_Y, ay);
    if (sync_now) tp_sync_tools(st);
}

static void tp_mt_end(AppState *st, int slot, bool sync_now) {
    if (st->tp_fd < 0 || slot < 0 || slot >= TP_MAX_SLOTS || !st->mt_slots[slot].used) return;
    st->mt_slots[slot].used = false;
    st->mt_slots[slot].tracking_id = -1;
    write_event(st->tp_fd, EV_ABS, ABS_MT_SLOT, slot);
    write_event(st->tp_fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
    if (sync_now) tp_sync_tools(st);
}

static void tp_mt_release_all(AppState *st) {
    bool any = false;
    for (int i = 0; i < TP_MAX_SLOTS; i++) {
        if (st->mt_slots[i].used) {
            tp_mt_end(st, i, false);
            any = true;
        }
    }
    if (any) tp_sync_tools(st);
    st->tp_anchor_set = false;
    st->mt_active_count = 0;
    st->mt_peak_fingers = 0;
}

static bool any_non_mod_key_held(AppState *st) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (st->touches[i].active && st->touches[i].kind == TC_KEY && st->touches[i].sent_code > 0) {
            return true;
        }
    }
    return false;
}

static void sync_modifiers_to_evdev(AppState *st, bool force_active) {
    if (st->kbd_fd < 0) return;
    bool changed = false;
    for (int m = MOD_SHIFT; m <= MOD_SUPER; m++) {
        bool want = (st->mod_hold_count[m] > 0) ||
                    (force_active && st->mod_state[m] != MOD_STATE_OFF) ||
                    (st->mod_state[m] == MOD_STATE_LOCK && any_non_mod_key_held(st));
        if (want != st->mod_evdev_down[m]) {
            int mc = mod_evdev_code((ModKind)m);
            if (mc > 0) {
                write_event(st->kbd_fd, EV_KEY, (uint16_t)mc, want ? 1 : 0);
                st->mod_evdev_down[m] = want;
                changed = true;
            }
        }
    }
    if (changed) sync_dev(st->kbd_fd);
}

static void emit_key_with_mods(AppState *st, int code, bool press, bool release) {
    if (code <= 0 || st->kbd_fd < 0) return;
    if (press) {
        sync_modifiers_to_evdev(st, true);
        write_event(st->kbd_fd, EV_KEY, (uint16_t)code, 1);
        sync_dev(st->kbd_fd);
    }
    if (release) {
        write_event(st->kbd_fd, EV_KEY, (uint16_t)code, 0);
        sync_dev(st->kbd_fd);
        if (!any_non_mod_key_held(st)) {
            sync_modifiers_to_evdev(st, false);
        }
    }
}

static void consume_latched_mods(AppState *st) {
    for (int m = MOD_SHIFT; m <= MOD_FN; m++) {
        if (st->mod_state[m] == MOD_STATE_LATCH) {
            st->mod_state[m] = MOD_STATE_OFF;
        }
    }
}

static void mark_held_mods_used(AppState *st) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (st->touches[i].active && st->touches[i].held_mod != MOD_NONE) {
            st->touches[i].mod_used = true;
        }
    }
}

static int resolve_key_code(AppState *st, const KeyDef *k) {
    bool fn = is_mod_active(st, MOD_FN);
    if (k->fn_code > 0 && fn) {
        return k->fn_code;
    }
    return k->code;
}

static void emit_switch_layout(AppState *st) {
    /* Matches options "grp:alt_shift_toggle" in ~/.config/niri/dms/input.kdl */
    if (st->kbd_fd < 0) return;
    write_event(st->kbd_fd, EV_KEY, KEY_LEFTALT, 1);
    write_event(st->kbd_fd, EV_KEY, KEY_LEFTSHIFT, 1);
    sync_dev(st->kbd_fd);
    write_event(st->kbd_fd, EV_KEY, KEY_LEFTSHIFT, 0);
    write_event(st->kbd_fd, EV_KEY, KEY_LEFTALT, 0);
    sync_dev(st->kbd_fd);
    /* Optimistically flip immediately; niri event-stream will confirm */
    st->layout_idx = (st->layout_idx == 0) ? 1 : 0;
    gtk_widget_queue_draw(st->darea);
}

static void stop_repeat(AppState *st) {
    if (st->repeat_timer_id > 0) {
        g_source_remove(st->repeat_timer_id);
        st->repeat_timer_id = 0;
    }
    st->repeat_code = 0;
}

static gboolean on_repeat_tick(gpointer data) {
    AppState *st = (AppState *)data;
    if (st->repeat_code <= 0 || !st->visible) {
        st->repeat_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    /* Re-press repeat pulse: evdev value=2 */
    write_event(st->kbd_fd, EV_KEY, (uint16_t)st->repeat_code, 2);
    sync_dev(st->kbd_fd);
    if (st->repeat_initial) {
        st->repeat_initial = false;
        st->repeat_timer_id = g_timeout_add(REPEAT_INTERVAL_MS, on_repeat_tick, st);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void start_repeat(AppState *st, int code) {
    stop_repeat(st);
    st->repeat_code = code;
    st->repeat_initial = true;
    st->repeat_timer_id = g_timeout_add(REPEAT_DELAY_MS, on_repeat_tick, st);
}

static void release_all_inputs(AppState *st) {
    stop_repeat(st);
    tp_mt_release_all(st);
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (st->touches[i].active) {
            if (st->touches[i].sent_code > 0) {
                emit_kbd_state(st, st->touches[i].sent_code, 0);
            }
            st->touches[i].active = false;
            st->touches[i].mt_slot = -1;
            st->touches[i].sent_code = 0;
            st->touches[i].held_mod = MOD_NONE;
        }
    }
    for (int i = 0; i < st->num_keys; i++) {
        st->keys[i].pressed_count = 0;
    }
    for (int i = 0; i < HBTN_COUNT; i++) {
        st->hbtns[i].pressed = false;
    }
    for (int m = MOD_SHIFT; m <= MOD_FN; m++) {
        if (st->mod_evdev_down[m] || st->mod_hold_count[m] > 0 || st->mod_state[m] != MOD_STATE_OFF) {
            int mc = mod_evdev_code((ModKind)m);
            if (mc > 0) emit_kbd_state(st, mc, 0);
        }
        st->mod_evdev_down[m] = false;
        st->mod_hold_count[m] = 0;
        st->mod_state[m] = MOD_STATE_OFF;
    }
    if (st->lmb_held || st->drag_lock || st->tp_click_held) {
        emit_mouse_btn(st, BTN_LEFT, 0);
        st->lmb_held = false;
        st->drag_lock = false;
        st->tp_click_held = false;
    }
    st->tp_cursor_moved = false;
    st->tp_first_down_us = 0;
    if (st->rmb_held) {
        emit_mouse_btn(st, BTN_RIGHT, 0);
        st->rmb_held = false;
    }
    if (st->mmb_held) {
        emit_mouse_btn(st, BTN_MIDDLE, 0);
        st->mmb_held = false;
    }
    st->trail_count = 0;
    st->tp_glow = 0.0;
}

/* -------------------------------------------------------------------------- */
/* Layout Geometry Computation                                                */
/* -------------------------------------------------------------------------- */

static void compute_layout(AppState *st, double w, double h) {
    st->width = w;
    st->height = h;

    double avail_w = w - 2.0 * PAD_OUTER_X;
    double avail_h = h - HEADER_H_LOGICAL - PAD_OUTER_TOP - PAD_OUTER_BOTTOM;
    if (avail_w < 200) avail_w = 200;
    if (avail_h < 120) avail_h = 120;

    st->unit_w = avail_w / TOTAL_UNITS;
    /* Total grid height is 0.72 + 5 * 1.0 = 5.72 units */
    st->row_base_h = avail_h / 5.72;
    st->kbd_x0 = PAD_OUTER_X;
    st->kbd_y0 = HEADER_H_LOGICAL + PAD_OUTER_TOP;

    /* Compute center touchpad overlay box spanning Rows 1..4 (4 full rows), x = 3.5u..11.5u */
    st->tp_px = st->kbd_x0 + TP_U_START * st->unit_w;
    st->tp_py = st->kbd_y0 + 0.72 * st->row_base_h;
    st->tp_pw = (TP_U_END - TP_U_START) * st->unit_w;
    st->tp_ph = 4.00 * st->row_base_h;

    for (int i = 0; i < st->num_keys; i++) {
        KeyDef *k = &st->keys[i];
        k->px = st->kbd_x0 + k->ux * st->unit_w + KEY_GAP_X * 0.5;
        k->py = st->kbd_y0 + k->uy * st->row_base_h + KEY_GAP_Y * 0.5;
        k->pw = k->uw * st->unit_w - KEY_GAP_X;
        k->ph = k->uh * st->row_base_h - KEY_GAP_Y;

        double cx = k->px + k->pw * 0.5;
        double cy = k->py + k->ph * 0.5;
        k->in_tp_zone = (k->row >= TP_ROW_START && k->row <= TP_ROW_END &&
                         k->kind == KK_NORMAL &&
                         cx >= st->tp_px && cx <= st->tp_px + st->tp_pw &&
                         cy >= st->tp_py && cy <= st->tp_py + st->tp_ph);
    }

    /* Header strip buttons */
    double hy = 5.0;
    double hh = HEADER_H_LOGICAL - 8.0;
    double gap = 5.0;
    double lx = PAD_OUTER_X;

    /* Left mouse buttons */
    double lw[] = { 46, 56, 36, 46 };
    HeaderBtnId lids[] = { HBTN_LMB, HBTN_DRAG_LOCK, HBTN_MMB, HBTN_RMB };
    for (int i = 0; i < 4; i++) {
        st->hbtns[lids[i]] = (HeaderBtn){ lids[i], lx, hy, lw[i], hh, st->hbtns[lids[i]].pressed };
        lx += lw[i] + gap;
    }

    /* Right controls: Hide, Size, Lang, 4T */
    double rx = w - PAD_OUTER_X;
    double rw_hide = 34;
    rx -= rw_hide;
    st->hbtns[HBTN_HIDE] = (HeaderBtn){ HBTN_HIDE, rx, hy, rw_hide, hh, st->hbtns[HBTN_HIDE].pressed };
    rx -= gap + 34;
    st->hbtns[HBTN_SIZE] = (HeaderBtn){ HBTN_SIZE, rx, hy, 34, hh, st->hbtns[HBTN_SIZE].pressed };
    rx -= gap + 44;
    st->hbtns[HBTN_LANG] = (HeaderBtn){ HBTN_LANG, rx, hy, 44, hh, st->hbtns[HBTN_LANG].pressed };
    rx -= gap + 36;
    st->hbtns[HBTN_4TAP] = (HeaderBtn){ HBTN_4TAP, rx, hy, 36, hh, st->hbtns[HBTN_4TAP].pressed };

    /* Center cluster: Expanded segmented mode buttons (Auto | Pad | Keys) + sensitivity (- / +) */
    double w_auto = 50, w_pad = 44, w_keys = 48, sgap = 2.0;
    double modes_w = w_auto + sgap + w_pad + sgap + w_keys;
    double sens_btn = 28, sens_gap = 42;
    double cluster_w = modes_w + 8.0 + sens_btn + sens_gap + sens_btn;
    double cx0 = (w - cluster_w) * 0.5;
    if (cx0 < lx + 8) cx0 = lx + 8;
    if (cx0 + cluster_w > rx - 8) cx0 = rx - 8 - cluster_w;

    st->hbtns[HBTN_MODE_AUTO] = (HeaderBtn){ HBTN_MODE_AUTO, cx0, hy, w_auto, hh, st->hbtns[HBTN_MODE_AUTO].pressed };
    cx0 += w_auto + sgap;
    st->hbtns[HBTN_MODE_PAD]  = (HeaderBtn){ HBTN_MODE_PAD,  cx0, hy, w_pad,  hh, st->hbtns[HBTN_MODE_PAD].pressed };
    cx0 += w_pad + sgap;
    st->hbtns[HBTN_MODE_KEYS] = (HeaderBtn){ HBTN_MODE_KEYS, cx0, hy, w_keys, hh, st->hbtns[HBTN_MODE_KEYS].pressed };
    cx0 += w_keys + 8.0;
    st->hbtns[HBTN_SENS_DOWN] = (HeaderBtn){ HBTN_SENS_DOWN, cx0, hy, sens_btn, hh, st->hbtns[HBTN_SENS_DOWN].pressed };
    cx0 += sens_btn + sens_gap;
    st->hbtns[HBTN_SENS_UP] = (HeaderBtn){ HBTN_SENS_UP, cx0, hy, sens_btn, hh, st->hbtns[HBTN_SENS_UP].pressed };
}

static int hit_test_key(AppState *st, double x, double y) {
    for (int i = 0; i < st->num_keys; i++) {
        const KeyDef *k = &st->keys[i];
        if (x >= k->px && x <= k->px + k->pw && y >= k->py && y <= k->py + k->ph) {
            return i;
        }
    }
    return -1;
}

static int hit_test_header(AppState *st, double x, double y) {
    for (int i = 0; i < HBTN_COUNT; i++) {
        const HeaderBtn *b = &st->hbtns[i];
        if (x >= b->px && x <= b->px + b->pw && y >= b->py && y <= b->py + b->ph) {
            return i;
        }
    }
    return -1;
}

static bool point_in_tp(AppState *st, double x, double y) {
    return (x >= st->tp_px && x <= st->tp_px + st->tp_pw &&
            y >= st->tp_py && y <= st->tp_py + st->tp_ph);
}

/* Generous margin so a 3rd/4th finger grazing outside the frame still joins the swipe */
static bool point_in_tp_join(AppState *st, double x, double y) {
    double mx = st->unit_w * 0.85;
    double my = st->row_base_h * 0.40;
    return (x >= st->tp_px - mx && x <= st->tp_px + st->tp_pw + mx &&
            y >= st->tp_py - my && y <= st->tp_py + st->tp_ph + my);
}

/* -------------------------------------------------------------------------- */
/* Rendering (Cairo + Pango/HarfBuzz for Crisp Arabic & English)              */
/* -------------------------------------------------------------------------- */

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    cairo_new_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI_2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
}

static void draw_text_aligned(cairo_t *cr, PangoLayout *layout,
                              const char *text, const char *font_desc_str,
                              Color c, double alpha,
                              double x, double y, double w, double h,
                              int halign, int valign) {
    if (!text || !text[0]) return;
    PangoFontDescription *desc = pango_font_description_from_string(font_desc_str);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(layout, text, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);

    double tx = x;
    if (halign == 0)      tx = x + (w - tw) * 0.5;
    else if (halign > 0)  tx = x + w - tw;

    double ty = y;
    if (valign == 0)      ty = y + (h - th) * 0.5;
    else if (valign > 0)  ty = y + h - th;

    cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
    cairo_move_to(cr, tx, ty);
    pango_cairo_show_layout(cr, layout);
}

static double effective_opacity(AppState *st) {
    return st->pointer_ghost ? 0.08 : st->opacity;
}

static void draw_header(cairo_t *cr, PangoLayout *layout, AppState *st) {
    const ThemeColors *t = &st->theme;
    double gf = st->pointer_ghost ? 0.28 : 1.0;

    /* Subtle divider line between header and keybed */
    cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, 0.14 * gf);
    cairo_rectangle(cr, PAD_OUTER_X, HEADER_H_LOGICAL - 0.5, st->width - 2.0 * PAD_OUTER_X, 1.0);
    cairo_fill(cr);

    bool show_ar_hdr = (st->secondary_mode == 1) || (st->secondary_mode == -1 && st->has_arabic);
    const char *size_lbl = (st->size_preset == SIZE_COMPACT) ? "S" :
                           (st->size_preset == SIZE_TALL)    ? "L" : "M";
    const char *lang_lbl = (show_ar_hdr && st->layout_idx == 1) ? "AR" : "EN";

    for (int i = 0; i < HBTN_COUNT; i++) {
        const HeaderBtn *b = &st->hbtns[i];
        bool active = false;
        bool accent_strong = false;
        const char *label = "";
        Color txt_col = t->text;

        switch (b->id) {
            case HBTN_LMB:
                label = "L";
                active = st->lmb_held || st->drag_lock || st->tp_click_held;
                break;
            case HBTN_DRAG_LOCK:
                label = st->drag_lock ? "● Drag" : "Drag";
                active = st->drag_lock;
                accent_strong = st->drag_lock;
                break;
            case HBTN_MMB:
                label = "M";
                active = st->mmb_held;
                break;
            case HBTN_RMB:
                label = "R";
                active = st->rmb_held;
                break;
            case HBTN_MODE_AUTO:
                label = "Auto";
                active = (st->tp_mode == TP_MODE_AUTO);
                accent_strong = active;
                break;
            case HBTN_MODE_PAD:
                label = "Pad";
                active = (st->tp_mode == TP_MODE_PAD);
                accent_strong = active;
                break;
            case HBTN_MODE_KEYS:
                label = "Keys";
                active = (st->tp_mode == TP_MODE_KEYS);
                accent_strong = active;
                break;
            case HBTN_SENS_DOWN:
                label = "−";
                break;
            case HBTN_SENS_UP:
                label = "+";
                break;
            case HBTN_4TAP:
                label = "4T";
                active = st->four_finger_tap;
                accent_strong = st->four_finger_tap;
                break;
            case HBTN_LANG:
                label = lang_lbl;
                active = true;
                accent_strong = (show_ar_hdr && st->layout_idx == 1);
                break;
            case HBTN_SIZE:
                label = size_lbl;
                break;
            case HBTN_HIDE:
                label = "✕";
                txt_col = t->urgent;
                break;
            default:
                break;
        }

        double br = (b->id == HBTN_MODE_AUTO || b->id == HBTN_MODE_PAD || b->id == HBTN_MODE_KEYS) ? 6.0 : 8.0;
        rounded_rect(cr, b->px, b->py, b->pw, b->ph, br);
        if (b->pressed) {
            cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, 0.36 * gf);
        } else if (accent_strong) {
            cairo_set_source_rgba(cr, t->accent_container.r, t->accent_container.g, t->accent_container.b, 0.78 * gf);
        } else if (active) {
            cairo_set_source_rgba(cr, t->accent_container.r, t->accent_container.g, t->accent_container.b, 0.56 * gf);
        } else {
            cairo_set_source_rgba(cr, t->key_bg.r, t->key_bg.g, t->key_bg.b, 0.48 * gf);
        }
        cairo_fill_preserve(cr);

        cairo_set_line_width(cr, active || b->pressed ? 1.25 : 0.8);
        if (active || b->pressed) {
            cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, 0.86 * gf);
        } else {
            cairo_set_source_rgba(cr, t->key_border.r, t->key_border.g, t->key_border.b, 0.50 * gf);
        }
        cairo_stroke(cr);

        /* Subtle LED dot on enabled 4T button so default-ON state is unmistakable */
        if (b->id == HBTN_4TAP && st->four_finger_tap && !st->pointer_ghost) {
            cairo_new_path(cr);
            cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, 0.98);
            cairo_arc(cr, b->px + b->pw - 5.5, b->py + 5.5, 2.2, 0, 2 * M_PI);
            cairo_fill(cr);
        }

        const char *fstr = (b->id == HBTN_MODE_AUTO || b->id == HBTN_MODE_PAD ||
                            b->id == HBTN_MODE_KEYS || b->id == HBTN_DRAG_LOCK)
                               ? (active ? "Sans Bold 9.2" : "Sans Medium 9.2")
                               : "Sans Bold 10";
        draw_text_aligned(cr, layout, label, fstr, txt_col, 0.98 * (st->pointer_ghost ? 0.34 : 1.0),
                          b->px, b->py, b->pw, b->ph, 0, 0);
    }

    /* Sensitivity readout between - and + buttons */
    double sx = st->hbtns[HBTN_SENS_DOWN].px + st->hbtns[HBTN_SENS_DOWN].pw;
    double sw = st->hbtns[HBTN_SENS_UP].px - sx;
    char sbuf[16];
    snprintf(sbuf, sizeof(sbuf), "%.1f×", st->tp_sens);
    draw_text_aligned(cr, layout, sbuf, "Sans Bold 9.5", t->text, 0.95 * (st->pointer_ghost ? 0.32 : 1.0),
                      sx, st->hbtns[HBTN_SENS_DOWN].py, sw, st->hbtns[HBTN_SENS_DOWN].ph, 0, 0);

    /* Subtle live status flash or ghost indicator next to left cluster */
    gint64 now = g_get_monotonic_time();
    const char *msg = NULL;
    if (st->pointer_ghost) {
        msg = "Pass-through (mouse under keyboard)";
    } else if (st->status_flash[0] && now < st->status_flash_until_us) {
        msg = st->status_flash;
    }
    if (msg) {
        double fx = st->hbtns[HBTN_RMB].px + st->hbtns[HBTN_RMB].pw + 12.0;
        double fw = st->hbtns[HBTN_MODE_AUTO].px - fx - 8.0;
        if (fw > 70) {
            draw_text_aligned(cr, layout, msg, "Sans Medium 9",
                              t->accent, st->pointer_ghost ? 0.60 : 0.92,
                              fx, 5.0, fw, HEADER_H_LOGICAL - 8.0, -1, 0);
        }
    }
}

static void draw_fn_vector_icon(cairo_t *cr, int code, Color c, double alpha, double cx, double cy, double sz) {
    cairo_save(cr);
    cairo_new_path(cr);
    cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
    cairo_set_line_width(cr, 1.45);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (code) {
        case KEY_KBDILLUMDOWN:
        case KEY_KBDILLUMUP: {
            /* Keyboard bar + subtle rays */
            double bw = sz * 1.15, bh = sz * 0.42;
            cairo_move_to(cr, cx - bw * 0.5, cy + bh * 0.45);
            cairo_line_to(cr, cx + bw * 0.5, cy + bh * 0.45);
            cairo_stroke(cr);
            int rays = (code == KEY_KBDILLUMUP) ? 5 : 3;
            double len = (code == KEY_KBDILLUMUP) ? sz * 0.34 : sz * 0.18;
            for (int i = 0; i < rays; i++) {
                double ang = M_PI + (M_PI * (i + 1)) / (rays + 1);
                double r0 = sz * 0.22;
                cairo_move_to(cr, cx + cos(ang) * r0, cy + bh * 0.25 + sin(ang) * r0);
                cairo_line_to(cr, cx + cos(ang) * (r0 + len), cy + bh * 0.25 + sin(ang) * (r0 + len));
            }
            cairo_stroke(cr);
            break;
        }
        case KEY_MUTE:
        case KEY_VOLUMEDOWN:
        case KEY_VOLUMEUP: {
            /* Speaker cone */
            double ox = cx - sz * 0.18;
            cairo_move_to(cr, ox - sz * 0.32, cy - sz * 0.18);
            cairo_line_to(cr, ox - sz * 0.12, cy - sz * 0.18);
            cairo_line_to(cr, ox + sz * 0.12, cy - sz * 0.38);
            cairo_line_to(cr, ox + sz * 0.12, cy + sz * 0.38);
            cairo_line_to(cr, ox - sz * 0.12, cy + sz * 0.18);
            cairo_line_to(cr, ox - sz * 0.32, cy + sz * 0.18);
            cairo_close_path(cr);
            cairo_fill(cr);
            if (code == KEY_MUTE) {
                cairo_move_to(cr, ox + sz * 0.26, cy - sz * 0.18);
                cairo_line_to(cr, ox + sz * 0.54, cy + sz * 0.18);
                cairo_move_to(cr, ox + sz * 0.54, cy - sz * 0.18);
                cairo_line_to(cr, ox + sz * 0.26, cy + sz * 0.18);
                cairo_stroke(cr);
            } else {
                cairo_new_sub_path(cr);
                cairo_arc(cr, ox + sz * 0.14, cy, sz * 0.24, -0.75, 0.75);
                if (code == KEY_VOLUMEUP) {
                    cairo_new_sub_path(cr);
                    cairo_arc(cr, ox + sz * 0.14, cy, sz * 0.44, -0.75, 0.75);
                }
                cairo_stroke(cr);
            }
            break;
        }
        case KEY_PLAYPAUSE: {
            /* Play triangle + two pause bars */
            cairo_move_to(cr, cx - sz * 0.42, cy - sz * 0.30);
            cairo_line_to(cr, cx - sz * 0.02, cy);
            cairo_line_to(cr, cx - sz * 0.42, cy + sz * 0.30);
            cairo_close_path(cr);
            cairo_fill(cr);
            cairo_rectangle(cr, cx + sz * 0.12, cy - sz * 0.28, sz * 0.11, sz * 0.56);
            cairo_rectangle(cr, cx + sz * 0.31, cy - sz * 0.28, sz * 0.11, sz * 0.56);
            cairo_fill(cr);
            break;
        }
        case KEY_BRIGHTNESSDOWN:
        case KEY_BRIGHTNESSUP: {
            /* Sun */
            double cr_r = (code == KEY_BRIGHTNESSUP) ? sz * 0.22 : sz * 0.18;
            cairo_arc(cr, cx, cy, cr_r, 0, 2 * M_PI);
            cairo_stroke(cr);
            double r0 = cr_r + sz * 0.11;
            double r1 = (code == KEY_BRIGHTNESSUP) ? sz * 0.50 : sz * 0.39;
            for (int i = 0; i < 8; i++) {
                double ang = i * M_PI * 0.25;
                cairo_move_to(cr, cx + cos(ang) * r0, cy + sin(ang) * r0);
                cairo_line_to(cr, cx + cos(ang) * r1, cy + sin(ang) * r1);
            }
            cairo_stroke(cr);
            break;
        }
        case KEY_LEFTMETA: {
            /* Clean 4-pane Surface/Windows grid */
            double g = sz * 0.08, p = sz * 0.32;
            cairo_rectangle(cr, cx - p - g * 0.5, cy - p - g * 0.5, p, p);
            cairo_rectangle(cr, cx + g * 0.5,     cy - p - g * 0.5, p, p);
            cairo_rectangle(cr, cx - p - g * 0.5, cy + g * 0.5,     p, p);
            cairo_rectangle(cr, cx + g * 0.5,     cy + g * 0.5,     p, p);
            cairo_fill(cr);
            break;
        }
        case KEY_COMPOSE: {
            /* Context menu icon */
            double mw = sz * 0.72, mh = sz * 0.72;
            cairo_rectangle(cr, cx - mw * 0.5, cy - mh * 0.5, mw, mh);
            cairo_move_to(cr, cx - mw * 0.28, cy - mh * 0.18); cairo_line_to(cr, cx + mw * 0.28, cy - mh * 0.18);
            cairo_move_to(cr, cx - mw * 0.28, cy);             cairo_line_to(cr, cx + mw * 0.28, cy);
            cairo_move_to(cr, cx - mw * 0.28, cy + mh * 0.18); cairo_line_to(cr, cx + mw * 0.28, cy + mh * 0.18);
            cairo_stroke(cr);
            break;
        }
        default:
            break;
    }
    cairo_restore(cr);
}

static bool has_vector_icon(int code) {
    return (code == KEY_KBDILLUMDOWN || code == KEY_KBDILLUMUP ||
            code == KEY_MUTE || code == KEY_VOLUMEDOWN || code == KEY_VOLUMEUP ||
            code == KEY_PLAYPAUSE || code == KEY_BRIGHTNESSDOWN || code == KEY_BRIGHTNESSUP ||
            code == KEY_LEFTMETA || code == KEY_COMPOSE);
}

static void draw_key(cairo_t *cr, PangoLayout *layout, AppState *st, const KeyDef *k) {
    const ThemeColors *t = &st->theme;
    bool pressed = (k->pressed_count > 0);
    bool mod_on = false;
    bool mod_locked = false;
    bool caps_on = (k->kind == KK_CAPS && st->caps_lock);
    bool fn_on = is_mod_active(st, MOD_FN);
    bool shift_on = is_mod_active(st, MOD_SHIFT);

    if (k->kind == KK_MODIFIER && k->mod != MOD_NONE) {
        mod_on = is_mod_active(st, k->mod);
        mod_locked = (st->mod_state[k->mod] == MOD_STATE_LOCK);
    }

    double eff_op = effective_opacity(st);
    double gf = st->pointer_ghost ? 0.25 : 1.0;
    double key_base_a = st->pointer_ghost ? 0.08 : clampd(eff_op + 0.06, 0.24, 0.96);
    double key_tp_a   = st->pointer_ghost ? 0.05 : clampd(eff_op - 0.02, 0.18, 0.92);
    Color fill = (k->kind == KK_NORMAL || k->kind == KK_SPACE) ? t->key_bg : t->key_mod_bg;
    double fill_a = (k->in_tp_zone && st->tp_mode != TP_MODE_KEYS) ? key_tp_a : key_base_a;

    if (pressed) {
        fill = t->key_pressed_bg;
        fill_a = st->pointer_ghost ? 0.18 : clampd(eff_op + 0.36, 0.65, 0.98);
    } else if (mod_locked || caps_on) {
        fill = t->accent_container;
        fill_a = st->pointer_ghost ? 0.16 : clampd(eff_op + 0.32, 0.60, 0.96);
    } else if (mod_on) {
        fill = t->accent_container;
        fill_a = st->pointer_ghost ? 0.14 : clampd(eff_op + 0.16, 0.48, 0.88);
    } else if (k->in_tp_zone && st->tp_mode == TP_MODE_PAD) {
        fill_a = st->pointer_ghost ? 0.03 : clampd(eff_op * 0.52, 0.12, 0.50);
    }

    double radius = 6.5;
    /* Subtle bottom shadow/depth like real matte keycap */
    rounded_rect(cr, k->px, k->py + 1.2, k->pw, k->ph, radius);
    cairo_set_source_rgba(cr, 0, 0, 0, st->pointer_ghost ? 0.04 : 0.18);
    cairo_fill(cr);

    rounded_rect(cr, k->px, k->py, k->pw, k->ph, radius);
    cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, fill_a);
    cairo_fill_preserve(cr);

    /* Crisp border */
    if (pressed || mod_locked || caps_on || mod_on) {
        cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, (pressed ? 0.96 : 0.82) * gf);
        cairo_set_line_width(cr, pressed || mod_locked ? 1.5 : 1.1);
    } else {
        cairo_set_source_rgba(cr, t->key_border.r, t->key_border.g, t->key_border.b, 0.52 * gf);
        cairo_set_line_width(cr, 0.85);
    }
    cairo_stroke(cr);

    /* LED dot for Caps Lock and Modifier Latch/Lock */
    if (caps_on || mod_on) {
        cairo_new_path(cr);
        cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, 0.98 * gf);
        cairo_arc(cr, k->px + k->pw - 9.0, k->py + 9.0, mod_locked || caps_on ? 3.2 : 2.3, 0, 2 * M_PI);
        cairo_fill(cr);
    }

    /* Key legends */
    double pad = 6.0;
    bool show_ar = (st->secondary_mode == 1) || (st->secondary_mode == -1 && st->has_arabic);
    bool ar_active = show_ar && (st->layout_idx == 1);
    double primary_alpha = ((k->in_tp_zone && st->tp_mode == TP_MODE_PAD) ? 0.40 : 0.97) * (st->pointer_ghost ? 0.28 : 1.0);
    double sec_alpha     = ((k->in_tp_zone && st->tp_mode == TP_MODE_PAD) ? 0.25 : 0.56) * (st->pointer_ghost ? 0.22 : 1.0);

    double gf_txt = st->pointer_ghost ? 0.24 : 1.0;
    if (k->kind == KK_NORMAL) {
        bool eff_shift_en = shift_on ^ st->caps_lock;
        char en_buf[8];
        const char *en_main = k->en;
        const char *en_sec  = k->en_shift;

        if (strlen(k->en) == 1 && isalpha((unsigned char)k->en[0])) {
            en_buf[0] = (char)(eff_shift_en ? toupper((unsigned char)k->en[0]) : k->en[0]);
            en_buf[1] = '\0';
            en_main = en_buf;
            en_sec = NULL;
        } else if (shift_on && k->en_shift) {
            en_main = k->en_shift;
            en_sec  = k->en;
        }

        const char *ar_main = (shift_on && k->ar_shift) ? k->ar_shift : (k->ar ? k->ar : en_main);
        const char *ar_sec  = (shift_on && k->ar_shift) ? k->ar : k->ar_shift;

        if (!ar_active) {
            /* English primary, optional Arabic muted in bottom-right corner */
            if (en_sec) {
                draw_text_aligned(cr, layout, en_sec, "Sans 8.5", t->text_dim, sec_alpha,
                                  k->px + pad, k->py + 3.0, k->pw - 2 * pad, 14, -1, -1);
            }
            draw_text_aligned(cr, layout, en_main, "Sans Bold 13", t->text, primary_alpha,
                              k->px + pad, k->py + 2.0, k->pw - 2 * pad, k->ph - 4.0,
                              (show_ar && k->ar) ? -1 : 0, 0);
            if (show_ar && k->ar && strcmp(k->ar, k->en) != 0) {
                draw_text_aligned(cr, layout, ar_main, "Sans Medium 10.5", t->accent, sec_alpha * 1.15,
                                  k->px + pad, k->py + k->ph * 0.44, k->pw - 2 * pad, k->ph * 0.50, 1, 1);
            }
        } else {
            /* Arabic primary (bright & larger), English muted in top-left corner, subtle AR-shift hint in bottom-left */
            draw_text_aligned(cr, layout, en_main, "Sans 8.5", t->text_dim, sec_alpha,
                              k->px + pad, k->py + 3.0, k->pw - 2 * pad, 14, -1, -1);
            draw_text_aligned(cr, layout, ar_main, "Sans Bold 15", t->text, primary_alpha,
                              k->px + pad, k->py + 2.0, k->pw - 2 * pad, k->ph - 2.0, 1, 0);
            if (ar_sec && strcmp(ar_sec, en_main) != 0) {
                draw_text_aligned(cr, layout, ar_sec, "Sans 8.2", t->accent, sec_alpha * 0.78,
                                  k->px + pad, k->py + k->ph * 0.56, k->pw - 2 * pad, k->ph * 0.36, -1, 1);
            }
        }
    } else if (k->kind == KK_FN_DUAL) {
        const char *main_lbl = fn_on ? k->fn_sub : k->fn_label;
        const char *sub_lbl  = fn_on ? k->fn_label : k->fn_sub;
        draw_text_aligned(cr, layout, sub_lbl, "Sans 7.2", t->text_dim, 0.62 * gf_txt,
                          k->px + 4, k->py + 2, k->pw - 8, 12, -1, -1);
        if (!fn_on && has_vector_icon(k->code)) {
            draw_fn_vector_icon(cr, k->code, t->text, 0.94 * gf_txt,
                                k->px + k->pw * 0.52, k->py + k->ph * 0.58,
                                fmin(k->pw, k->ph) * 0.39);
        } else {
            draw_text_aligned(cr, layout, main_lbl, fn_on ? "Sans Bold 10.2" : "Sans Medium 9.2",
                              fn_on ? t->accent : t->text, 0.96 * gf_txt,
                              k->px + 3, k->py + 6, k->pw - 6, k->ph - 6, 0, 0);
        }
    } else if (k->kind == KK_SPACE) {
        const char *sp_lbl = fn_on ? "PrtSc" : (ar_active ? "مسافة  •  العربية" : "Space  •  English");
        draw_text_aligned(cr, layout, sp_lbl, "Sans Medium 10",
                          fn_on ? t->accent : t->text_dim, 0.88 * gf_txt,
                          k->px, k->py, k->pw, k->ph, 0, 0);
    } else if (k->kind == KK_ARROW) {
        const char *lbl = (fn_on && k->fn_label) ? k->fn_label : k->en;
        const char *fstr = (fn_on && k->fn_label) ? "Sans Bold 8.5" : "Sans 10";
        draw_text_aligned(cr, layout, lbl, fstr, fn_on ? t->accent : t->text, 0.94 * gf_txt,
                          k->px, k->py, k->pw, k->ph, 0, 0);
    } else if (has_vector_icon(k->code)) {
        Color ic = (mod_on || caps_on) ? t->accent : t->text;
        draw_fn_vector_icon(cr, k->code, ic, 0.95 * gf_txt,
                            k->px + k->pw * 0.5, k->py + k->ph * 0.5,
                            fmin(k->pw, k->ph) * 0.40);
    } else {
        const char *lbl = (fn_on && k->fn_label) ? k->fn_label : k->en;
        const char *fstr = (k->code == KEY_BACKSPACE) ? "Sans 14" : "Sans Medium 9.8";
        Color tc = (mod_on || caps_on) ? t->accent : t->text;
        draw_text_aligned(cr, layout, lbl, fstr, tc, 0.95 * gf_txt,
                          k->px + 4, k->py, k->pw - 8, k->ph, 0, 0);
    }
}

static void draw_touchpad_overlay(cairo_t *cr, PangoLayout *layout, AppState *st) {
    if (st->tp_mode == TP_MODE_KEYS) return;

    const ThemeColors *t = &st->theme;
    double x = st->tp_px - 1.5;
    double y = st->tp_py - 1.5;
    double w = st->tp_pw + 3.0;
    double h = st->tp_ph + 3.0;
    double glow = st->tp_glow;
    double gf = st->pointer_ghost ? 0.25 : 1.0;
    bool pad_only = (st->tp_mode == TP_MODE_PAD);

    /* Subtle frosted glass tint across middle letters */
    rounded_rect(cr, x, y, w, h, 11.0);
    cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b,
                          (pad_only ? 0.14 + glow * 0.10 : 0.035 + glow * 0.09) * gf);
    cairo_fill_preserve(cr);

    /* Thin translucent perimeter */
    cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b,
                          (pad_only ? 0.58 + glow * 0.35 : 0.24 + glow * 0.58) * gf);
    cairo_set_line_width(cr, 1.2 + glow * 1.1);
    cairo_stroke(cr);

    /* Precision rounded L-shaped corner brackets hugging the 11px border radius */
    double r = 11.0;
    double bl = 22.0;
    cairo_new_path(cr);
    cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b,
                          (0.64 + glow * 0.36) * gf);
    cairo_set_line_width(cr, 2.2);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

    /* Top-left */
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x, y + bl);
    cairo_line_to(cr, x, y + r);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
    cairo_line_to(cr, x + bl, y);
    /* Top-right */
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x + w - bl, y);
    cairo_line_to(cr, x + w - r, y);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
    cairo_line_to(cr, x + w, y + bl);
    /* Bottom-left */
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x, y + h - bl);
    cairo_line_to(cr, x, y + h - r);
    cairo_arc_negative(cr, x + r, y + h - r, r, M_PI, M_PI_2);
    cairo_line_to(cr, x + bl, y + h);
    /* Bottom-right */
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x + w - bl, y + h);
    cairo_line_to(cr, x + w - r, y + h);
    cairo_arc_negative(cr, x + w - r, y + h - r, r, M_PI_2, 0);
    cairo_line_to(cr, x + w, y + h - bl);
    cairo_stroke(cr);

    /* Subtle center watermark label in Pad-Only mode */
    if (pad_only) {
        draw_text_aligned(cr, layout, "1: Move/Tap  •  2: Scroll/Zoom/R-Click  •  3: Columns/Workspaces  •  4: Overview",
                          "Sans Bold 9.8", t->accent, 0.78,
                          x, y, w, h, 0, 0);
    }

    /* Tiny micro badge centered cleanly along top border of touchpad frame */
    const char *tp_badge = "TOUCHPAD";
    double bw = 88.0;
    if (st->tp_click_held) {
        tp_badge = "L-Click / Drag";
        bw = 108.0;
    } else if (st->mt_active_count >= 4) {
        tp_badge = "4F • Overview";
        bw = 112.0;
    } else if (st->mt_active_count == 3) {
        if (st->swipe_axis == 1) {
            tp_badge = "⇄ 3F • Columns";
            bw = 122.0;
        } else if (st->swipe_axis == 2) {
            tp_badge = "⇅ 3F • Workspaces";
            bw = 132.0;
        } else {
            tp_badge = "3F • Columns / WS";
            bw = 132.0;
        }
    } else if (st->mt_active_count == 2) {
        tp_badge = "2F • Scroll / Zoom";
        bw = 130.0;
    } else if (st->mt_active_count == 1 || glow > 0.15) {
        tp_badge = "Pointer";
        bw = 82.0;
    }
    double bh = 14.0;
    double bx = x + (w - bw) * 0.5;
    double by = y - bh * 0.5 + 0.5;
    rounded_rect(cr, bx, by, bw, bh, 7.0);
    cairo_set_source_rgba(cr, t->bg.r, t->bg.g, t->bg.b, 0.72 * gf);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, (0.45 + glow * 0.50) * gf);
    cairo_set_line_width(cr, 0.95);
    cairo_stroke(cr);
    draw_text_aligned(cr, layout, tp_badge,
                      "Sans Bold 7.2", t->accent, (0.90 + glow * 0.10) * gf,
                      bx, by, bw, bh, 0, 0);

    /* Fading finger trail while sliding */
    for (int i = 0; i < st->trail_count; i++) {
        const TrailPoint *tp = &st->trail[i];
        if (tp->alpha <= 0.02) continue;
        double tr = 3.0 + tp->alpha * 7.5;
        cairo_new_path(cr);
        cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, tp->alpha * 0.45);
        cairo_arc(cr, tp->x, tp->y, tr, 0, 2 * M_PI);
        cairo_fill(cr);
    }
}

static void on_draw(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data) {
    (void)area;
    AppState *st = (AppState *)data;
    compute_layout(st, (double)width, (double)height);

    const ThemeColors *t = &st->theme;
    PangoLayout *layout = pango_cairo_create_layout(cr);

    /* Clear transparent outer margin */
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Main chassis — sleek semi-transparent Surface glass panel */
    double gf = st->pointer_ghost ? 0.25 : 1.0;
    rounded_rect(cr, 4.0, 2.0, width - 8.0, height - 4.0, 14.0);
    cairo_set_source_rgba(cr, t->bg.r, t->bg.g, t->bg.b, effective_opacity(st));
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, t->accent.r, t->accent.g, t->accent.b, 0.32 * gf);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);

    draw_header(cr, layout, st);

    for (int i = 0; i < st->num_keys; i++) {
        draw_key(cr, layout, st, &st->keys[i]);
    }

    draw_touchpad_overlay(cr, layout, st);

    g_object_unref(layout);
}

/* -------------------------------------------------------------------------- */
/* Animation Timer for Touchpad Glow & Trail Decay                            */
/* -------------------------------------------------------------------------- */

static gboolean on_anim_tick(gpointer data) {
    AppState *st = (AppState *)data;
    bool active_tp = false;
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (st->touches[i].active &&
            (st->touches[i].kind == TC_TP_MT || st->touches[i].kind == TC_TP_CLICK)) {
            active_tp = true;
            break;
        }
    }

    bool need_redraw = false;
    if (active_tp && st->tp_glow < 1.0) {
        st->tp_glow = clampd(st->tp_glow + 0.22, 0.0, 1.0);
        need_redraw = true;
    } else if (!active_tp && st->tp_glow > 0.0) {
        st->tp_glow = clampd(st->tp_glow - 0.10, 0.0, 1.0);
        need_redraw = true;
    }

    int kept = 0;
    for (int i = 0; i < st->trail_count; i++) {
        st->trail[i].alpha -= 0.09;
        if (st->trail[i].alpha > 0.02) {
            st->trail[kept++] = st->trail[i];
            need_redraw = true;
        }
    }
    st->trail_count = kept;

    gint64 now = g_get_monotonic_time();
    if (st->status_flash[0] && now >= st->status_flash_until_us) {
        st->status_flash[0] = '\0';
        need_redraw = true;
    }

    if (need_redraw && st->visible) {
        gtk_widget_queue_draw(st->darea);
    }

    if (!active_tp && st->tp_glow <= 0.0 && st->trail_count == 0 && !st->status_flash[0]) {
        st->anim_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void ensure_anim(AppState *st) {
    if (st->anim_timer_id == 0) {
        st->anim_timer_id = g_timeout_add(16, on_anim_tick, st);
    }
}

static void push_trail(AppState *st, double x, double y) {
    if (st->trail_count >= MAX_TRAIL) {
        memmove(&st->trail[0], &st->trail[1], sizeof(TrailPoint) * (MAX_TRAIL - 1));
        st->trail_count = MAX_TRAIL - 1;
    }
    st->trail[st->trail_count++] = (TrailPoint){ x, y, 1.0 };
    ensure_anim(st);
}

/* -------------------------------------------------------------------------- */
/* Show / Hide / IPC Notification                                             */
/* -------------------------------------------------------------------------- */

static void notify_watchers(AppState *st) {
    const char *msg = st->visible ? "visible\n" : "hidden\n";
    size_t len = strlen(msg);
    int kept = 0;
    for (int i = 0; i < st->num_watchers; i++) {
        int fd = st->watchers[i];
        ssize_t n = send(fd, msg, len, MSG_NOSIGNAL);
        if (n == (ssize_t)len) {
            st->watchers[kept++] = fd;
        } else {
            close(fd);
        }
    }
    st->num_watchers = kept;
}

static void query_niri_layout_once(AppState *st);

static void close_pointer_watchers(AppState *st) {
    for (int i = 0; i < st->num_ptr_fds; i++) {
        if (st->ptr_watches[i] > 0) g_source_remove(st->ptr_watches[i]);
        if (st->ptr_fds[i] >= 0) close(st->ptr_fds[i]);
        st->ptr_watches[i] = 0;
        st->ptr_fds[i] = -1;
        st->ptr_have_y[i] = false;
    }
    st->num_ptr_fds = 0;
}

static void set_pointer_ghost(AppState *st, bool ghost, double enter_y) {
    if (st->pointer_ghost == ghost) return;
    st->pointer_ghost = ghost;

    if (st->window) {
        GdkSurface *surf = gtk_native_get_surface(GTK_NATIVE(st->window));
        if (surf) {
            if (ghost) {
                cairo_region_t *empty = cairo_region_create();
                gdk_surface_set_input_region(surf, empty);
                cairo_region_destroy(empty);
            } else {
                cairo_rectangle_int_t full = { 0, 0, (int)st->width, (int)st->height };
                cairo_region_t *reg = (full.width > 0 && full.height > 0)
                                          ? cairo_region_create_rectangle(&full)
                                          : NULL;
                gdk_surface_set_input_region(surf, reg);
                if (reg) cairo_region_destroy(reg);
            }
        }
    }

    if (ghost) {
        st->ghost_y = clampd(enter_y, 0.0, st->height);
        st->ghost_entered_us = g_get_monotonic_time();
        for (int i = 0; i < st->num_ptr_fds; i++) st->ptr_have_y[i] = false;
    } else {
        close_pointer_watchers(st);
    }

    if (st->darea && st->visible) gtk_widget_queue_draw(st->darea);
}

static bool bit_test(const unsigned long *arr, int bit);

static gboolean on_ptr_ev(GIOChannel *src, GIOCondition cond, gpointer data) {
    (void)src;
    AppState *st = (AppState *)data;
    if (!st->pointer_ghost) return G_SOURCE_CONTINUE;

    int fd = g_io_channel_unix_get_fd(src);
    int idx = -1;
    for (int i = 0; i < st->num_ptr_fds; i++) {
        if (st->ptr_fds[i] == fd) { idx = i; break; }
    }
    if (idx < 0 || (cond & (G_IO_ERR | G_IO_HUP | G_IO_NVAL))) {
        return G_SOURCE_REMOVE;
    }

    struct input_event evs[32];
    ssize_t n;
    while ((n = read(fd, evs, sizeof(evs))) > 0) {
        int count = (int)(n / (ssize_t)sizeof(struct input_event));
        for (int i = 0; i < count; i++) {
            const struct input_event *ev = &evs[i];
            if (!st->ptr_is_abs[idx] && ev->type == EV_REL && ev->code == REL_Y) {
                /* Physical relative mouse delta (approximate logical pixels) */
                st->ghost_y += (double)ev->value * 0.85;
            } else if (st->ptr_is_abs[idx] && ev->type == EV_ABS &&
                       (ev->code == ABS_MT_POSITION_Y || ev->code == ABS_Y)) {
                if (st->ptr_have_y[idx]) {
                    int dy = ev->value - st->ptr_last_y[idx];
                    if (abs(dy) < 600) {
                        st->ghost_y += (double)dy * 0.35;
                    }
                }
                st->ptr_last_y[idx] = ev->value;
                st->ptr_have_y[idx] = true;
            }
        }
    }
    if (st->pointer_ghost && st->ghost_y < -28.0 &&
        (g_get_monotonic_time() - st->ghost_entered_us) > 120000) {
        set_pointer_ghost(st, false, 0.0);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void open_pointer_watchers(AppState *st) {
    close_pointer_watchers(st);
    DIR *dir = opendir("/dev/input");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL && st->num_ptr_fds < 16) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        char name[128] = {0};
        (void)ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        if (strcasestr(name, "Surface Pro OSK Buttons")) { close(fd); continue; }

        unsigned long evbits[(EV_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
        unsigned long relbits[(REL_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
        unsigned long props[(INPUT_PROP_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
        bool keep = false;
        bool is_abs = false;
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) >= 0) {
            if (bit_test(evbits, EV_REL) && ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relbits)), relbits) >= 0 &&
                bit_test(relbits, REL_Y)) {
                keep = true;
                is_abs = false;
            } else if (bit_test(evbits, EV_ABS) && ioctl(fd, EVIOCGPROP(sizeof(props)), props) >= 0 &&
                       !bit_test(props, INPUT_PROP_DIRECT) &&
                       (strcasestr(name, "Touchpad") != NULL)) {
                keep = true;
                is_abs = true;
            }
        }
        if (!keep) { close(fd); continue; }

        int idx = st->num_ptr_fds++;
        st->ptr_fds[idx] = fd;
        st->ptr_is_abs[idx] = is_abs;
        st->ptr_have_y[idx] = false;
        GIOChannel *ch = g_io_channel_unix_new(fd);
        st->ptr_watches[idx] = g_io_add_watch(ch, G_IO_IN | G_IO_ERR | G_IO_HUP | G_IO_NVAL, on_ptr_ev, st);
        g_io_channel_unref(ch);
    }
    closedir(dir);
}

static void on_pointer_enter(GtkEventControllerMotion *ctrl, double x, double y, gpointer data) {
    (void)x;
    AppState *st = (AppState *)data;
    if (!st->visible || st->pointer_ghost) return;
    GdkEvent *ev = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(ctrl));
    if (ev && gdk_event_get_pointer_emulated(ev)) return;
    GdkDevice *dev = ev ? gdk_event_get_device(ev) : NULL;
    if (dev) {
        GdkInputSource src = gdk_device_get_source(dev);
        if (src == GDK_SOURCE_TOUCHSCREEN) return;
    }
    set_pointer_ghost(st, true, y);
    open_pointer_watchers(st);
}

static void set_visible(AppState *st, bool show) {
    if (st->visible == show) return;
    st->visible = show;
    set_pointer_ghost(st, false, 0.0);
    if (show) {
        load_dms_theme(st);
        query_niri_layout_once(st);
        apply_size_preset(st);
        gtk_widget_set_visible(st->window, TRUE);
        gtk_widget_queue_draw(st->darea);
    } else {
        release_all_inputs(st);
        gtk_widget_set_visible(st->window, FALSE);
    }
    write_state_file(st);
    notify_watchers(st);
}

/* -------------------------------------------------------------------------- */
/* Multi-Touch & Pointer Input State Machine                                  */
/* -------------------------------------------------------------------------- */

static TouchPoint *find_touch(AppState *st, void *seq) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (st->touches[i].active && st->touches[i].seq == seq) return &st->touches[i];
    }
    return NULL;
}

static TouchPoint *alloc_touch(AppState *st, void *seq) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (!st->touches[i].active) {
            memset(&st->touches[i], 0, sizeof(TouchPoint));
            st->touches[i].active = true;
            st->touches[i].seq = seq;
            st->touches[i].mt_slot = -1;
            return &st->touches[i];
        }
    }
    return NULL;
}

static int count_tp_touches(AppState *st) {
    int c = 0;
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (st->touches[i].active &&
            (st->touches[i].kind == TC_TP_ARMED ||
             st->touches[i].kind == TC_TP_MT)) {
            c++;
        }
    }
    return c;
}

/* Promote any TC_TP_ARMED fingers into real virtual MT touchpad slots */
static void promote_armed_tp_touches(AppState *st) {
    bool any = false;
    for (int i = 0; i < MAX_TOUCHES; i++) {
        TouchPoint *t = &st->touches[i];
        if (t->active && t->kind == TC_TP_ARMED) {
            if (t->key_idx >= 0 && st->keys[t->key_idx].pressed_count > 0) {
                st->keys[t->key_idx].pressed_count--;
            }
            t->key_idx = -1;
            t->kind = TC_TP_MT;
            /* Start MT contact at original touch-down position so swipes stay true 1:1 */
            t->mt_slot = tp_mt_begin(st, t->start_x, t->start_y, false);
            /* Catch up immediately to latest coordinates if finger already slid */
            if (t->mt_slot >= 0 && (t->last_x != t->start_x || t->last_y != t->start_y)) {
                tp_mt_update(st, t->mt_slot, t->last_x, t->last_y, false);
            }
            any = true;
        }
    }
    if (any) tp_sync_tools(st);
}

static void handle_header_press(AppState *st, int idx) {
    HeaderBtn *b = &st->hbtns[idx];
    b->pressed = true;
    switch (b->id) {
        case HBTN_LMB:
            if (st->drag_lock) {
                st->drag_lock = false;
                st->lmb_held = false;
                emit_mouse_btn(st, BTN_LEFT, 0);
            } else {
                st->lmb_held = true;
                emit_mouse_btn(st, BTN_LEFT, 1);
            }
            break;
        case HBTN_RMB:
            st->rmb_held = true;
            emit_mouse_btn(st, BTN_RIGHT, 1);
            break;
        case HBTN_MMB:
            st->mmb_held = true;
            emit_mouse_btn(st, BTN_MIDDLE, 1);
            break;
        default:
            break;
    }
    gtk_widget_queue_draw(st->darea);
}

static void sync_touchscreen_detector(AppState *st);

static void handle_header_release(AppState *st, int idx) {
    HeaderBtn *b = &st->hbtns[idx];
    b->pressed = false;
    switch (b->id) {
        case HBTN_LMB:
            if (st->lmb_held && !st->drag_lock) {
                st->lmb_held = false;
                emit_mouse_btn(st, BTN_LEFT, 0);
            }
            break;
        case HBTN_DRAG_LOCK:
            st->drag_lock = !st->drag_lock;
            emit_mouse_btn(st, BTN_LEFT, st->drag_lock ? 1 : 0);
            st->lmb_held = st->drag_lock;
            flash_status(st, st->drag_lock ? "Drag lock ON" : "Drag lock OFF", 1200);
            ensure_anim(st);
            break;
        case HBTN_RMB:
            if (st->rmb_held) {
                st->rmb_held = false;
                emit_mouse_btn(st, BTN_RIGHT, 0);
            }
            break;
        case HBTN_MMB:
            if (st->mmb_held) {
                st->mmb_held = false;
                emit_mouse_btn(st, BTN_MIDDLE, 0);
            }
            break;
        case HBTN_MODE_AUTO:
            st->tp_mode = TP_MODE_AUTO;
            save_prefs(st);
            flash_status(st, "Mode: Auto (tap=key, slide=mouse)", 1400);
            ensure_anim(st);
            break;
        case HBTN_MODE_PAD:
            st->tp_mode = TP_MODE_PAD;
            save_prefs(st);
            flash_status(st, "Mode: Pad Only", 1400);
            ensure_anim(st);
            break;
        case HBTN_MODE_KEYS:
            st->tp_mode = TP_MODE_KEYS;
            save_prefs(st);
            flash_status(st, "Mode: Keys Only", 1400);
            ensure_anim(st);
            break;
        case HBTN_SENS_DOWN:
            st->tp_sens = clampd(st->tp_sens - 0.2, 0.8, 5.0);
            save_prefs(st);
            break;
        case HBTN_SENS_UP:
            st->tp_sens = clampd(st->tp_sens + 0.2, 0.8, 5.0);
            save_prefs(st);
            break;
        case HBTN_4TAP:
            st->four_finger_tap = !st->four_finger_tap;
            save_prefs(st);
            sync_touchscreen_detector(st);
            flash_status(st, st->four_finger_tap ? "4-finger tap toggle ON" : "4-finger tap toggle OFF", 1500);
            ensure_anim(st);
            break;
        case HBTN_LANG:
            emit_switch_layout(st);
            break;
        case HBTN_SIZE:
            st->size_preset = (SizePreset)((st->size_preset + 1) % 3);
            save_prefs(st);
            apply_size_preset(st);
            flash_status(st, st->size_preset == SIZE_COMPACT ? "Size: Compact (S)" :
                             st->size_preset == SIZE_TALL    ? "Size: Tall (L)" :
                                                               "Size: Standard (M)", 1200);
            ensure_anim(st);
            break;
        case HBTN_HIDE:
            set_visible(st, false);
            return;
        default:
            break;
    }
    gtk_widget_queue_draw(st->darea);
}

static void handle_down(AppState *st, void *seq, double x, double y) {
    TouchPoint *tp = alloc_touch(st, seq);
    if (!tp) return;
    tp->start_x = tp->last_x = x;
    tp->start_y = tp->last_y = y;
    tp->start_time_us = g_get_monotonic_time();
    tp->key_idx = -1;
    tp->header_idx = -1;

    /* 1. Header buttons */
    int hi = hit_test_header(st, x, y);
    if (hi >= 0) {
        tp->kind = TC_HEADER;
        tp->header_idx = hi;
        handle_header_press(st, hi);
        return;
    }

    /* 2. Check if touch started in (or joins) the center overlaid touchpad zone */
    int ki = hit_test_key(st, x, y);
    int existing_tp = count_tp_touches(st);
    bool allow_join = (existing_tp >= 1) && (ki < 0 || st->keys[ki].kind == KK_NORMAL) &&
                      point_in_tp_join(st, x, y);
    bool in_tp = (st->tp_mode != TP_MODE_KEYS) && (point_in_tp(st, x, y) || allow_join);

    if (in_tp) {
        /* Second finger tap/hold while 1st finger is ALREADY moving the pointer:
         * emit Left-Click / Click-and-Drag (BTN_LEFT) without hijacking into scroll! */
        if (existing_tp == 1 && !st->tp_click_held &&
            (st->tp_cursor_moved ||
             (st->tp_first_down_us > 0 && (g_get_monotonic_time() - st->tp_first_down_us) >= 180000))) {
            tp->kind = TC_TP_CLICK;
            st->tp_click_held = true;
            emit_mouse_btn(st, BTN_LEFT, 1);
            push_trail(st, x, y);
            ensure_anim(st);
            gtk_widget_queue_draw(st->darea);
            return;
        }

        if (st->tp_mode == TP_MODE_PAD || existing_tp >= 1) {
            /* Pad-Only mode OR simultaneous multi-finger gesture (2/3/4/5 fingers):
             * Promote any armed 1st finger and forward ALL fingers live to libinput/niri! */
            if (existing_tp == 0) {
                st->tp_first_down_us = g_get_monotonic_time();
                st->tp_cursor_moved = false;
            }
            promote_armed_tp_touches(st);
            tp->kind = TC_TP_MT;
            tp->mt_slot = tp_mt_begin(st, x, y, true);
            push_trail(st, x, y);
            ensure_anim(st);
            gtk_widget_queue_draw(st->darea);
            return;
        }

        /* Auto mode, 1st finger: arm key underneath, wait to see tap vs slide/multi-finger */
        tp->kind = TC_TP_ARMED;
        tp->key_idx = ki;
        st->tp_first_down_us = g_get_monotonic_time();
        st->tp_cursor_moved = false;
        if (ki >= 0) {
            st->keys[ki].pressed_count++;
        }
        gtk_widget_queue_draw(st->darea);
        return;
    }

    /* 3. Normal key outside touchpad zone (or Keys-Only mode) */
    if (ki < 0) {
        tp->active = false;
        return;
    }
    KeyDef *k = &st->keys[ki];
    tp->kind = TC_KEY;
    tp->key_idx = ki;
    k->pressed_count++;

    if (k->kind == KK_MODIFIER && k->mod != MOD_NONE) {
        tp->held_mod = k->mod;
        tp->mod_used = false;
        st->mod_hold_count[k->mod]++;
        sync_modifiers_to_evdev(st, false);
    } else if (k->kind == KK_CAPS) {
        st->caps_lock = !st->caps_lock;
        emit_kbd_state(st, KEY_CAPSLOCK, 1);
        emit_kbd_state(st, KEY_CAPSLOCK, 0);
        tp->sent_code = 0;
    } else {
        int code = resolve_key_code(st, k);
        tp->sent_code = code;
        sync_modifiers_to_evdev(st, true);
        emit_kbd_state(st, code, 1);
        mark_held_mods_used(st);
        if (k->repeatable) {
            start_repeat(st, code);
        }
    }

    gtk_widget_queue_draw(st->darea);
}

static void handle_motion(AppState *st, void *seq, double x, double y) {
    TouchPoint *tp = find_touch(st, seq);
    if (!tp) return;
    tp->last_x = x;
    tp->last_y = y;

    if (tp->kind == TC_TP_ARMED) {
        double dist = hypot(x - tp->start_x, y - tp->start_y);
        if (dist >= TP_DRAG_THRESHOLD) {
            /* Cancel armed key and promote into true MT touchpad gesture/pointer! */
            promote_armed_tp_touches(st);
            push_trail(st, x, y);
            ensure_anim(st);
            gtk_widget_queue_draw(st->darea);
        }
        return;
    }

    if (tp->kind == TC_TP_MT) {
        if (st->mt_active_count == 1 && !st->tp_cursor_moved &&
            hypot(x - tp->start_x, y - tp->start_y) >= 12.0) {
            st->tp_cursor_moved = true;
        }
        tp_mt_update(st, tp->mt_slot, x, y, true);
        push_trail(st, x, y);
        return;
    }
}

static void handle_up(AppState *st, void *seq, bool canceled) {
    TouchPoint *tp = find_touch(st, seq);
    if (!tp) return;

    if (tp->kind == TC_HEADER) {
        int hi = tp->header_idx;
        tp->active = false;
        if (!canceled && hi >= 0) handle_header_release(st, hi);
        else if (hi >= 0) {
            st->hbtns[hi].pressed = false;
            gtk_widget_queue_draw(st->darea);
        }
        return;
    }

    if (tp->kind == TC_TP_ARMED) {
        int ki = tp->key_idx;
        tp->active = false;
        if (ki >= 0) {
            if (st->keys[ki].pressed_count > 0) st->keys[ki].pressed_count--;
            if (!canceled) {
                /* Clean tap on middle key -> type the key! */
                int code = resolve_key_code(st, &st->keys[ki]);
                emit_key_with_mods(st, code, true, true);
                mark_held_mods_used(st);
                consume_latched_mods(st);
            }
        }
        gtk_widget_queue_draw(st->darea);
        return;
    }

    if (tp->kind == TC_TP_CLICK) {
        tp->active = false;
        st->tp_click_held = false;
        if (!st->drag_lock && !st->lmb_held) {
            emit_mouse_btn(st, BTN_LEFT, 0);
        }
        ensure_anim(st);
        gtk_widget_queue_draw(st->darea);
        return;
    }

    if (tp->kind == TC_TP_MT) {
        int slot = tp->mt_slot;
        tp->active = false;
        tp->mt_slot = -1;
        tp_mt_end(st, slot, true);
        if (count_tp_touches(st) == 0 && !st->tp_click_held) {
            st->tp_cursor_moved = false;
            st->tp_first_down_us = 0;
        }
        ensure_anim(st);
        gtk_widget_queue_draw(st->darea);
        return;
    }

    if (tp->kind == TC_KEY) {
        int ki = tp->key_idx;
        ModKind held = tp->held_mod;
        bool used = tp->mod_used;
        int sent = tp->sent_code;
        tp->active = false;

        if (ki >= 0 && st->keys[ki].pressed_count > 0) {
            st->keys[ki].pressed_count--;
        }

        if (held != MOD_NONE) {
            if (st->mod_hold_count[held] > 0) st->mod_hold_count[held]--;
            if (!used && !canceled) {
                /* Standalone tap cycles OFF -> LATCH -> LOCK -> OFF */
                if (st->mod_hold_count[held] == 0) {
                    st->mod_state[held] = (ModState)((st->mod_state[held] + 1) % 3);
                }
            }
            sync_modifiers_to_evdev(st, false);
        } else if (sent > 0) {
            if (st->repeat_code == sent) stop_repeat(st);
            emit_kbd_state(st, sent, 0);
            if (!any_non_mod_key_held(st)) {
                sync_modifiers_to_evdev(st, false);
            }
            consume_latched_mods(st);
            sync_modifiers_to_evdev(st, false);
        }

        gtk_widget_queue_draw(st->darea);
    }
}

static gboolean on_legacy_event(GtkEventControllerLegacy *ctrl, GdkEvent *ev, gpointer data) {
    (void)ctrl;
    AppState *st = (AppState *)data;
    GdkEventType type = gdk_event_get_event_type(ev);
    double x = 0, y = 0;

    switch (type) {
        case GDK_TOUCH_BEGIN:
            gdk_event_get_position(ev, &x, &y);
            handle_down(st, gdk_event_get_event_sequence(ev), x, y);
            return TRUE;

        case GDK_TOUCH_UPDATE:
            gdk_event_get_position(ev, &x, &y);
            handle_motion(st, gdk_event_get_event_sequence(ev), x, y);
            return TRUE;

        case GDK_TOUCH_END:
            handle_up(st, gdk_event_get_event_sequence(ev), false);
            return TRUE;

        case GDK_TOUCH_CANCEL:
            handle_up(st, gdk_event_get_event_sequence(ev), true);
            return TRUE;

        case GDK_BUTTON_PRESS:
        case GDK_MOTION_NOTIFY:
        case GDK_BUTTON_RELEASE:
            /* Mouse clicks/moves pass straight through to the screen underneath */
            return FALSE;

        default:
            break;
    }
    return FALSE;
}

/* -------------------------------------------------------------------------- */
/* niri Keyboard Layout Real-Time Sync                                        */
/* -------------------------------------------------------------------------- */

static void parse_layout_from_text(AppState *st, const char *line) {
    /* Detect whether Arabic layout is configured in niri */
    if (strstr(line, "\"names\"")) {
        bool ar = (strcasestr(line, "arabic") != NULL);
        if (ar != st->has_arabic) {
            st->has_arabic = ar;
            if (st->visible) gtk_widget_queue_draw(st->darea);
        }
    }
    /* Look for "current_idx":0 or "current_idx":1 or "idx":1 in niri JSON */
    const char *p = strstr(line, "\"current_idx\":");
    if (!p) p = strstr(line, "\"KeyboardLayoutSwitched\"");
    if (p) {
        const char *idxp = strstr(p, "idx\":");
        if (idxp) {
            int idx = atoi(idxp + 5);
            if (idx >= 0 && idx != st->layout_idx) {
                st->layout_idx = idx;
                if (st->visible) gtk_widget_queue_draw(st->darea);
            }
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Optional Global Touchscreen 4-Finger Tap Toggle Detector                   */
/* -------------------------------------------------------------------------- */

static bool bit_test(const unsigned long *arr, int bit) {
    return (arr[bit / (8 * (int)sizeof(unsigned long))] >> (bit % (8 * (int)sizeof(unsigned long)))) & 1UL;
}

static int open_touchscreen_dev(int32_t *out_span_x, int32_t *out_span_y) {
    DIR *dir = opendir("/dev/input");
    if (!dir) return -1;

    char best_path[280] = {0};
    int32_t best_sx = 1, best_sy = 1;
    int best_score = 0;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[280];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        char name[128] = {0};
        (void)ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);

        unsigned long props[(INPUT_PROP_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
        unsigned long absbits[(ABS_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
        if (ioctl(fd, EVIOCGPROP(sizeof(props)), props) >= 0 &&
            ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) >= 0) {
            bool direct = bit_test(props, INPUT_PROP_DIRECT);
            bool has_mt = bit_test(absbits, ABS_MT_SLOT) &&
                          bit_test(absbits, ABS_MT_POSITION_X) &&
                          bit_test(absbits, ABS_MT_POSITION_Y);
            bool is_stylus = (strcasestr(name, "stylus") != NULL || strcasestr(name, "pen") != NULL);
            if (direct && has_mt && !is_stylus) {
                struct input_absinfo ax, ay;
                memset(&ax, 0, sizeof(ax));
                memset(&ay, 0, sizeof(ay));
                if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) >= 0 &&
                    ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) >= 0) {
                    int score = (strcasestr(name, "IPTSD Virtual Touchscreen") != NULL) ? 10 :
                                (strcasestr(name, "Touchscreen") != NULL) ? 5 : 1;
                    if (score > best_score) {
                        best_score = score;
                        g_strlcpy(best_path, path, sizeof(best_path));
                        best_sx = (ax.maximum > ax.minimum) ? (ax.maximum - ax.minimum) : 1;
                        best_sy = (ay.maximum > ay.minimum) ? (ay.maximum - ay.minimum) : 1;
                    }
                }
            }
        }
        close(fd);
    }
    closedir(dir);

    if (best_score <= 0) return -1;
    int fd = open(best_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    *out_span_x = best_sx;
    *out_span_y = best_sy;
    return fd;
}

static int ts_active_count(AppState *st) {
    int c = 0;
    for (int i = 0; i < TS_MAX_SLOTS; i++) {
        if (st->ts_slots[i].used) c++;
    }
    return c;
}

static void close_touchscreen_detector(AppState *st) {
    if (st->ts_watch_id > 0) {
        g_source_remove(st->ts_watch_id);
        st->ts_watch_id = 0;
    }
    if (st->ts_fd >= 0) {
        close(st->ts_fd);
        st->ts_fd = -1;
    }
    memset(st->ts_slots, 0, sizeof(st->ts_slots));
    st->ts_peak_fingers = 0;
    st->ts_prev_active = 0;
    st->ts_canceled = false;
    st->ts_cur_slot = 0;
}

static gboolean on_ts_retry(gpointer data) {
    AppState *st = (AppState *)data;
    st->ts_retry_id = 0;
    if (st->four_finger_tap && st->ts_fd < 0) {
        sync_touchscreen_detector(st);
    }
    return G_SOURCE_REMOVE;
}

static void schedule_ts_retry(AppState *st) {
    if (st->ts_retry_id == 0 && st->four_finger_tap) {
        st->ts_retry_id = g_timeout_add(3000, on_ts_retry, st);
    }
}

static gboolean on_ts_event(GIOChannel *src, GIOCondition cond, gpointer data) {
    (void)src;
    AppState *st = (AppState *)data;
    if (cond & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) {
        close_touchscreen_detector(st);
        schedule_ts_retry(st);
        return G_SOURCE_REMOVE;
    }

    struct input_event evs[64];
    ssize_t n;
    while ((n = read(st->ts_fd, evs, sizeof(evs))) > 0) {
        int count = (int)(n / (ssize_t)sizeof(struct input_event));
        for (int i = 0; i < count; i++) {
            const struct input_event *ev = &evs[i];
            if (ev->type == EV_ABS) {
                if (ev->code == ABS_MT_SLOT) {
                    if (ev->value >= 0 && ev->value < TS_MAX_SLOTS) {
                        st->ts_cur_slot = ev->value;
                    }
                } else if (ev->code == ABS_MT_TRACKING_ID) {
                    int s = st->ts_cur_slot;
                    if (ev->value >= 0) {
                        int prev = ts_active_count(st);
                        st->ts_slots[s].used = true;
                        st->ts_slots[s].need_sx = true;
                        st->ts_slots[s].need_sy = true;
                        st->ts_slots[s].id = ev->value;
                        st->ts_slots[s].sx = 0;
                        st->ts_slots[s].sy = 0;
                        st->ts_slots[s].cx = 0;
                        st->ts_slots[s].cy = 0;
                        if (prev == 0) {
                            st->ts_start_us = g_get_monotonic_time();
                            st->ts_peak_fingers = 1;
                            st->ts_canceled = false;
                        } else {
                            int nowc = prev + 1;
                            if (nowc > st->ts_peak_fingers) st->ts_peak_fingers = nowc;
                            if (nowc > 4) st->ts_canceled = true;
                        }
                    } else {
                        st->ts_slots[s].used = false;
                        st->ts_slots[s].id = -1;
                    }
                } else if (ev->code == ABS_MT_POSITION_X) {
                    int s = st->ts_cur_slot;
                    st->ts_slots[s].cx = ev->value;
                    if (st->ts_slots[s].need_sx) {
                        st->ts_slots[s].sx = ev->value;
                        st->ts_slots[s].need_sx = false;
                    }
                } else if (ev->code == ABS_MT_POSITION_Y) {
                    int s = st->ts_cur_slot;
                    st->ts_slots[s].cy = ev->value;
                    if (st->ts_slots[s].need_sy) {
                        st->ts_slots[s].sy = ev->value;
                        st->ts_slots[s].need_sy = false;
                    }
                }
            } else if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
                /* Check travel distance while fingers are down */
                int active = ts_active_count(st);
                bool fresh_touch = (st->ts_prev_active == 0 && active > 0);
                st->ts_prev_active = active;
                if (fresh_touch && st->pointer_ghost && st->visible && st->mt_active_count == 0) {
                    /* Fresh finger touch inside bottom keyboard band -> restore normal opacity & input */
                    for (int s = 0; s < TS_MAX_SLOTS; s++) {
                        if (!st->ts_slots[s].used || st->ts_slots[s].need_sy) continue;
                        double yn = (double)st->ts_slots[s].cy / (double)st->ts_span_y;
                        if (yn >= 0.55) {
                            set_pointer_ghost(st, false, 0.0);
                            break;
                        }
                    }
                }
                if (active > 0 && !st->ts_canceled) {
                    for (int s = 0; s < TS_MAX_SLOTS; s++) {
                        if (!st->ts_slots[s].used) continue;
                        double dx = (double)(st->ts_slots[s].cx - st->ts_slots[s].sx) / (double)st->ts_span_x;
                        double dy = (double)(st->ts_slots[s].cy - st->ts_slots[s].sy) / (double)st->ts_span_y;
                        if (hypot(dx, dy) > TS_TAP_MAX_TRAVEL) {
                            st->ts_canceled = true;
                            break;
                        }
                    }
                } else if (active == 0 && st->ts_peak_fingers > 0) {
                    gint64 now = g_get_monotonic_time();
                    gint64 dur_ms = (now - st->ts_start_us) / 1000;
                    bool ok = st->four_finger_tap &&
                              st->ts_peak_fingers == 4 &&
                              !st->ts_canceled &&
                              dur_ms <= TS_TAP_MAX_MS &&
                              (now - st->ts_last_toggle_us) >= TS_TAP_DEBOUNCE_US &&
                              !(st->visible && st->mt_active_count >= 1);
                    st->ts_peak_fingers = 0;
                    st->ts_canceled = false;
                    if (ok) {
                        st->ts_last_toggle_us = now;
                        set_visible(st, !st->visible);
                    }
                }
            }
        }
    }
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        close_touchscreen_detector(st);
        schedule_ts_retry(st);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void sync_touchscreen_detector(AppState *st) {
    if (!st->four_finger_tap) {
        if (st->ts_retry_id > 0) {
            g_source_remove(st->ts_retry_id);
            st->ts_retry_id = 0;
        }
        close_touchscreen_detector(st);
        return;
    }
    if (st->ts_fd >= 0) return;
    int32_t sx = 1, sy = 1;
    int fd = open_touchscreen_dev(&sx, &sy);
    if (fd < 0) {
        schedule_ts_retry(st);
        return;
    }
    st->ts_fd = fd;
    st->ts_span_x = sx;
    st->ts_span_y = sy;
    GIOChannel *ch = g_io_channel_unix_new(fd);
    st->ts_watch_id = g_io_add_watch(ch, G_IO_IN | G_IO_ERR | G_IO_HUP | G_IO_NVAL, on_ts_event, st);
    g_io_channel_unref(ch);
}

static void query_niri_layout_once(AppState *st) {
    char *out = NULL;
    int status = 0;
    GError *err = NULL;
    if (g_spawn_command_line_sync("niri msg -j keyboard-layouts", &out, NULL, &status, &err)) {
        if (status == 0 && out) {
            parse_layout_from_text(st, out);
        }
        g_free(out);
    }
    if (err) g_error_free(err);
}

static void read_next_niri_line(AppState *st);

static void on_niri_line(GObject *source, GAsyncResult *res, gpointer data) {
    AppState *st = (AppState *)data;
    GError *err = NULL;
    gsize len = 0;
    char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), res, &len, &err);
    if (err) {
        g_error_free(err);
        return;
    }
    if (!line) return;
    if (strstr(line, "KeyboardLayout")) {
        parse_layout_from_text(st, line);
    }
    g_free(line);
    read_next_niri_line(st);
}

static void read_next_niri_line(AppState *st) {
    if (!st->niri_stream) return;
    g_data_input_stream_read_line_async(st->niri_stream, G_PRIORITY_DEFAULT,
                                        st->niri_cancel, on_niri_line, st);
}

static void start_niri_watcher(AppState *st) {
    GError *err = NULL;
    st->niri_cancel = g_cancellable_new();
    st->niri_proc = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                     &err, "niri", "msg", "-j", "event-stream", NULL);
    if (!st->niri_proc) {
        if (err) g_error_free(err);
        return;
    }
    GInputStream *in = g_subprocess_get_stdout_pipe(st->niri_proc);
    st->niri_stream = g_data_input_stream_new(in);
    read_next_niri_line(st);
}

/* -------------------------------------------------------------------------- */
/* Unix Socket IPC Server                                                     */
/* -------------------------------------------------------------------------- */

static gboolean on_ipc_accept(GIOChannel *src, GIOCondition cond, gpointer data) {
    (void)src;
    (void)cond;
    AppState *st = (AppState *)data;

    int cfd = accept(st->sock_fd, NULL, NULL);
    if (cfd < 0) return G_SOURCE_CONTINUE;

    char buf[64];
    ssize_t n = recv(cfd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        close(cfd);
        return G_SOURCE_CONTINUE;
    }
    buf[n] = '\0';
    char *nl = strpbrk(buf, "\r\n ");
    if (nl) *nl = '\0';

    if (strcmp(buf, "toggle") == 0) {
        set_visible(st, !st->visible);
        const char *rep = st->visible ? "visible\n" : "hidden\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "show") == 0) {
        set_visible(st, true);
        (void)send(cfd, "visible\n", 8, MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "hide") == 0) {
        set_visible(st, false);
        (void)send(cfd, "hidden\n", 7, MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "status") == 0) {
        const char *rep = st->visible ? "visible\n" : "hidden\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "watch") == 0) {
        const char *rep = st->visible ? "visible\n" : "hidden\n";
        if (send(cfd, rep, strlen(rep), MSG_NOSIGNAL) > 0 && st->num_watchers < MAX_WATCHERS) {
            st->watchers[st->num_watchers++] = cfd;
        } else {
            close(cfd);
        }
    } else if (strcmp(buf, "size") == 0 || strncmp(buf, "size:", 5) == 0) {
        if (strcmp(buf, "size:s") == 0 || strcmp(buf, "size:S") == 0) {
            st->size_preset = SIZE_COMPACT;
        } else if (strcmp(buf, "size:m") == 0 || strcmp(buf, "size:M") == 0) {
            st->size_preset = SIZE_STANDARD;
        } else if (strcmp(buf, "size:l") == 0 || strcmp(buf, "size:L") == 0) {
            st->size_preset = SIZE_TALL;
        } else {
            st->size_preset = (SizePreset)((st->size_preset + 1) % 3);
        }
        save_prefs(st);
        apply_size_preset(st);
        const char *rep = st->size_preset == SIZE_COMPACT ? "S\n" :
                          st->size_preset == SIZE_TALL    ? "L\n" : "M\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "geom") == 0) {
        char gbuf[64];
        snprintf(gbuf, sizeof(gbuf), "%.0fx%.0f\n", st->width, st->height);
        (void)send(cfd, gbuf, strlen(gbuf), MSG_NOSIGNAL);
        close(cfd);
    } else if (strncmp(buf, "mode:", 5) == 0) {
        const char *m = buf + 5;
        if (strcmp(m, "auto") == 0) st->tp_mode = TP_MODE_AUTO;
        else if (strcmp(m, "pad") == 0) st->tp_mode = TP_MODE_PAD;
        else if (strcmp(m, "keys") == 0) st->tp_mode = TP_MODE_KEYS;
        else st->tp_mode = (TouchpadMode)((st->tp_mode + 1) % 3);
        save_prefs(st);
        if (st->visible) gtk_widget_queue_draw(st->darea);
        const char *rep = st->tp_mode == TP_MODE_AUTO ? "auto\n" :
                          st->tp_mode == TP_MODE_PAD  ? "pad\n" : "keys\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strncmp(buf, "4tap:", 5) == 0) {
        const char *v = buf + 5;
        if (strcmp(v, "on") == 0 || strcmp(v, "1") == 0) st->four_finger_tap = true;
        else if (strcmp(v, "off") == 0 || strcmp(v, "0") == 0) st->four_finger_tap = false;
        else st->four_finger_tap = !st->four_finger_tap;
        save_prefs(st);
        sync_touchscreen_detector(st);
        if (st->visible) gtk_widget_queue_draw(st->darea);
        const char *rep = st->four_finger_tap ? "on\n" : "off\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strncmp(buf, "opacity:", 8) == 0) {
        int pct = atoi(buf + 8);
        if (pct >= 20 && pct <= 98) {
            st->opacity = pct / 100.0;
            save_prefs(st);
            if (st->visible) gtk_widget_queue_draw(st->darea);
        }
        char obuf[32];
        snprintf(obuf, sizeof(obuf), "%d\n", (int)llround(st->opacity * 100.0));
        (void)send(cfd, obuf, strlen(obuf), MSG_NOSIGNAL);
        close(cfd);
    } else if (strncmp(buf, "sens:", 5) == 0) {
        double v = atof(buf + 5);
        if (v >= 0.8 && v <= 5.0) {
            st->tp_sens = v;
            save_prefs(st);
            if (st->visible) gtk_widget_queue_draw(st->darea);
        }
        char sbuf[32];
        snprintf(sbuf, sizeof(sbuf), "%.2f\n", st->tp_sens);
        (void)send(cfd, sbuf, strlen(sbuf), MSG_NOSIGNAL);
        close(cfd);
    } else if (strncmp(buf, "secondary:", 10) == 0) {
        const char *v = buf + 10;
        if (strcmp(v, "auto") == 0) st->secondary_mode = -1;
        else if (strcmp(v, "off") == 0) st->secondary_mode = 0;
        else if (strcmp(v, "ara") == 0 || strcmp(v, "on") == 0) st->secondary_mode = 1;
        save_prefs(st);
        if (st->visible) gtk_widget_queue_draw(st->darea);
        const char *rep = st->secondary_mode == -1 ? "auto\n" :
                          st->secondary_mode == 1  ? "ara\n" : "off\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strncmp(buf, "ghost:", 6) == 0) {
        const char *v = buf + 6;
        bool want = (strcmp(v, "on") == 0 || strcmp(v, "1") == 0) ? true :
                    (strcmp(v, "off") == 0 || strcmp(v, "0") == 0) ? false : !st->pointer_ghost;
        set_pointer_ghost(st, want, st->height * 0.5);
        if (want) open_pointer_watchers(st);
        const char *rep = st->pointer_ghost ? "on\n" : "off\n";
        (void)send(cfd, rep, strlen(rep), MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "config") == 0) {
        char cbuf[256];
        snprintf(cbuf, sizeof(cbuf),
                 "mode=%d\nsize=%d\nsens=%.2f\nopacity=%d\n4tap=%d\nsecondary=%d\nts_active=%d\nghost=%d\n",
                 (int)st->tp_mode, (int)st->size_preset, st->tp_sens,
                 (int)llround(st->opacity * 100.0), st->four_finger_tap ? 1 : 0,
                 st->secondary_mode, st->ts_fd >= 0 ? 1 : 0, st->pointer_ghost ? 1 : 0);
        (void)send(cfd, cbuf, strlen(cbuf), MSG_NOSIGNAL);
        close(cfd);
    } else if (strcmp(buf, "quit") == 0) {
        (void)send(cfd, "bye\n", 4, MSG_NOSIGNAL);
        close(cfd);
        g_application_quit(G_APPLICATION(st->app));
    } else {
        (void)send(cfd, "unknown\n", 8, MSG_NOSIGNAL);
        close(cfd);
    }
    return G_SOURCE_CONTINUE;
}

static bool start_ipc_server(AppState *st) {
    unlink(st->sock_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    g_strlcpy(addr.sun_path, st->sock_path, sizeof(addr.sun_path));

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
        close(fd);
        return false;
    }
    st->sock_fd = fd;
    GIOChannel *ch = g_io_channel_unix_new(fd);
    st->sock_source_id = g_io_add_watch(ch, G_IO_IN, on_ipc_accept, st);
    g_io_channel_unref(ch);
    return true;
}

static gboolean on_signal_poll(gpointer data) {
    AppState *st = (AppState *)data;
    if (g_pending_toggle) {
        g_pending_toggle = 0;
        set_visible(st, !st->visible);
    }
    if (g_pending_quit) {
        g_pending_quit = 0;
        g_application_quit(G_APPLICATION(st->app));
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void sig_handler(int sig) {
    if (sig == SIGUSR1) g_pending_toggle = 1;
    else if (sig == SIGTERM || sig == SIGINT) g_pending_quit = 1;
}

/* -------------------------------------------------------------------------- */
/* GTK Application Activation                                                 */
/* -------------------------------------------------------------------------- */

static bool g_start_visible = false;

static void on_activate(GtkApplication *app, gpointer data) {
    AppState *st = (AppState *)data;
    if (st->window) {
        set_visible(st, !st->visible);
        return;
    }

    st->app = app;
    st->keys = g_surface_keys;
    st->num_keys = (int)G_N_ELEMENTS(g_surface_keys);

    load_dms_theme(st);
    load_prefs(st);
    query_niri_layout_once(st);

    st->kbd_fd = create_uinput_keyboard();
    st->tp_fd = create_uinput_touchpad();
    st->btn_fd = create_uinput_buttons();

    GtkWidget *win = gtk_application_window_new(app);
    st->window = win;
    gtk_window_set_title(GTK_WINDOW(win), "Surface OSK");
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);

    /* Transparent window background */
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        "window, window.background { background: transparent; border: none; box-shadow: none; }");
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    /* Wayland Layer-Shell setup: Overlay, never steals focus, anchored across bottom */
    gtk_layer_init_for_window(GTK_WINDOW(win));
    gtk_layer_set_namespace(GTK_WINDOW(win), "surface-osk");
    gtk_layer_set_layer(GTK_WINDOW(win), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_keyboard_mode(GTK_WINDOW(win), GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    gtk_layer_set_exclusive_zone(GTK_WINDOW(win), 0);
    gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    gtk_layer_set_margin(GTK_WINDOW(win), GTK_LAYER_SHELL_EDGE_BOTTOM, 4);

    GtkWidget *darea = gtk_drawing_area_new();
    st->darea = darea;
    gtk_widget_set_hexpand(darea, TRUE);
    gtk_widget_set_vexpand(darea, TRUE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(darea), on_draw, st, NULL);

    GtkEventController *legacy = gtk_event_controller_legacy_new();
    g_signal_connect(legacy, "event", G_CALLBACK(on_legacy_event), st);
    gtk_widget_add_controller(darea, legacy);

    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_pointer_enter), st);
    gtk_widget_add_controller(darea, motion);

    gtk_window_set_child(GTK_WINDOW(win), darea);
    apply_size_preset(st);

    start_ipc_server(st);
    start_niri_watcher(st);
    sync_touchscreen_detector(st);

    signal(SIGUSR1, sig_handler);
    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);
    g_timeout_add(100, on_signal_poll, st);

    /* Keep application alive even when window is hidden */
    g_application_hold(G_APPLICATION(app));

    st->visible = g_start_visible;
    gtk_widget_set_visible(win, st->visible);
    write_state_file(st);
}

/* -------------------------------------------------------------------------- */
/* CLI Client Mode                                                            */
/* -------------------------------------------------------------------------- */

static int ipc_send_cmd(const char *sock_path, const char *cmd, bool stream) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    g_strlcpy(addr.sun_path, sock_path, sizeof(addr.sun_path));

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    if (send(fd, cmd, strlen(cmd), 0) < 0) {
        close(fd);
        return -1;
    }

    char buf[128];
    if (stream) {
        while (true) {
            ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
            if (n <= 0) break;
            buf[n] = '\0';
            fputs(buf, stdout);
            fflush(stdout);
        }
    } else {
        ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            buf[n] = '\0';
            fputs(buf, stdout);
            fflush(stdout);
        }
    }
    close(fd);
    return 0;
}

static int spawn_daemon(const char *self_path, bool show_immediately) {
    char exe_buf[512];
    ssize_t el = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (el > 0) {
        exe_buf[el] = '\0';
        self_path = exe_buf;
    }
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setsid();
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > 2) close(nullfd);
        }
        /* Close inherited caller file descriptors (e.g. locks/sockets) */
        for (int fd = 3; fd < 1024; fd++) close(fd);
        if (show_immediately) {
            execvp(self_path, (char *const[]){ (char *)self_path, "--daemon", "--show", NULL });
        } else {
            execvp(self_path, (char *const[]){ (char *)self_path, "--daemon", NULL });
        }
        _exit(127);
    }
    return 0;
}

int main(int argc, char **argv) {
    AppState st;
    memset(&st, 0, sizeof(st));
    st.kbd_fd = -1;
    st.tp_fd = -1;
    st.btn_fd = -1;
    st.ts_fd = -1;
    st.sock_fd = -1;
    for (int i = 0; i < 16; i++) st.ptr_fds[i] = -1;
    g_app = &st;
    load_paths(&st);

    bool run_daemon = false;
    const char *cmd = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--daemon") == 0) run_daemon = true;
        else if (strcmp(argv[i], "--show") == 0) g_start_visible = true;
        else if (strcmp(argv[i], "toggle") == 0 ||
                 strcmp(argv[i], "show") == 0 ||
                 strcmp(argv[i], "hide") == 0 ||
                 strcmp(argv[i], "status") == 0 ||
                 strcmp(argv[i], "watch") == 0 ||
                 strcmp(argv[i], "size") == 0 ||
                 strncmp(argv[i], "size:", 5) == 0 ||
                 strncmp(argv[i], "mode:", 5) == 0 ||
                 strncmp(argv[i], "4tap:", 5) == 0 ||
                 strncmp(argv[i], "ghost:", 6) == 0 ||
                 strncmp(argv[i], "opacity:", 8) == 0 ||
                 strncmp(argv[i], "sens:", 5) == 0 ||
                 strncmp(argv[i], "secondary:", 10) == 0 ||
                 strcmp(argv[i], "config") == 0 ||
                 strcmp(argv[i], "geom") == 0 ||
                 strcmp(argv[i], "quit") == 0) {
            cmd = argv[i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: surface-osk [--daemon [--show]] | toggle | show | hide | status | watch | config | geom | quit\n"
                   "       surface-osk size[:s|m|l] | mode:auto|pad|keys|cycle | 4tap:on|off|toggle\n"
                   "       surface-osk opacity:<20-98> | sens:<0.8-5.0> | secondary:auto|ara|off\n");
            return 0;
        }
    }

    if (cmd) {
        if (strcmp(cmd, "watch") == 0) {
            if (ipc_send_cmd(st.sock_path, "watch", true) == 0) return 0;
            fprintf(stdout, "hidden\n");
            fflush(stdout);
            return 1;
        }
        if (ipc_send_cmd(st.sock_path, cmd, false) == 0) return 0;

        /* Daemon not running yet */
        if (strcmp(cmd, "status") == 0) {
            printf("hidden\n");
            return 0;
        }
        if (strcmp(cmd, "hide") == 0 || strcmp(cmd, "quit") == 0) {
            return 0;
        }
        /* toggle or show: spawn daemon visibly! */
        spawn_daemon(argv[0], true);
        printf("visible\n");
        return 0;
    }

    if (!run_daemon) {
        /* Default invocation with no args toggles */
        if (ipc_send_cmd(st.sock_path, "toggle", false) == 0) return 0;
        spawn_daemon(argv[0], true);
        printf("visible\n");
        return 0;
    }

    /* Check if another daemon is already listening */
    if (ipc_send_cmd(st.sock_path, "status", false) == 0) {
        if (g_start_visible) ipc_send_cmd(st.sock_path, "show", false);
        return 0;
    }

    GtkApplication *app = gtk_application_new(NULL, G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &st);
    int ret = g_application_run(G_APPLICATION(app), 0, NULL);

    /* Clean shutdown */
    release_all_inputs(&st);
    close_pointer_watchers(&st);
    if (st.ts_retry_id > 0) g_source_remove(st.ts_retry_id);
    close_touchscreen_detector(&st);
    if (st.niri_cancel) {
        g_cancellable_cancel(st.niri_cancel);
        g_object_unref(st.niri_cancel);
    }
    if (st.niri_stream) g_object_unref(st.niri_stream);
    if (st.niri_proc) {
        g_subprocess_force_exit(st.niri_proc);
        g_object_unref(st.niri_proc);
    }
    if (st.sock_fd >= 0) {
        close(st.sock_fd);
        unlink(st.sock_path);
    }
    unlink(st.state_path);
    if (st.kbd_fd >= 0) {
        ioctl(st.kbd_fd, UI_DEV_DESTROY);
        close(st.kbd_fd);
    }
    if (st.tp_fd >= 0) {
        ioctl(st.tp_fd, UI_DEV_DESTROY);
        close(st.tp_fd);
    }
    if (st.btn_fd >= 0) {
        ioctl(st.btn_fd, UI_DEV_DESTROY);
        close(st.btn_fd);
    }
    g_object_unref(app);
    return ret;
}
