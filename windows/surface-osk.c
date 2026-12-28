/*
 * surface-osk (Windows 10/11) — Native Win32 On-Screen Keyboard
 * with Embedded Center Touchpad (tap=key, slide=mouse, 2/3-finger gestures),
 * Dual EN/AR Auto-Detection, Non-Focus-Stealing Layered Window,
 * System Tray Toggle, Floating Mini-Toggle Pill, and Win+Alt+K Hotkey.
 *
 * Zero external dependencies — pure Win32 C (MinGW-w64 or MSVC).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>

#define WM_TRAYICON       (WM_USER + 101)
#define HOTKEY_TOGGLE     1
#define TIMER_REPEAT      1
#define TIMER_FLASH       2

#define ID_TRAY_TOGGLE    1001
#define ID_TRAY_AUTO      1002
#define ID_TRAY_PAD       1003
#define ID_TRAY_KEYS      1004
#define ID_TRAY_SIZE_S    1005
#define ID_TRAY_SIZE_M    1006
#define ID_TRAY_SIZE_L    1007
#define ID_TRAY_PILL      1008
#define ID_TRAY_EXIT      1009

#define TOTAL_UNITS       15.0
#define HEADER_H          38.0
#define PAD_X             10.0
#define PAD_TOP           6.0
#define PAD_BOT           8.0
#define GAP_X             4.0
#define GAP_Y             4.0

/* Center touchpad overlay spans Rows 1..4, x = 3.75u .. 11.25u (7.5u wide) */
#define TP_U_START        3.75
#define TP_U_END          11.25
#define TP_ROW_START      1
#define TP_ROW_END        4
#define TP_DRAG_THRESH    8.0
#define TP_SWIPE_THRESH   48.0
#define MAX_PTS           12

/* Colors (matching dark Surface glass + Material accent) */
#define COL_BG            RGB(18, 22, 29)
#define COL_KEY           RGB(42, 49, 60)
#define COL_MOD           RGB(28, 34, 44)
#define COL_PRESSED       RGB(61, 90, 120)
#define COL_ACCENT_BG     RGB(25, 73, 117)
#define COL_ACCENT        RGB(160, 202, 253)
#define COL_BORDER        RGB(80, 92, 110)
#define COL_TEXT          RGB(239, 243, 248)
#define COL_DIM           RGB(148, 156, 168)
#define COL_URGENT        RGB(255, 180, 171)

typedef enum { TP_AUTO = 0, TP_PAD = 1, TP_KEYS = 2 } TpMode;
typedef enum { SZ_S = 0, SZ_M = 1, SZ_L = 2 } SizePreset;
typedef enum { OSK_MOD_NONE = 0, OSK_MOD_SHIFT = 1, OSK_MOD_CTRL = 2, OSK_MOD_ALT = 3, OSK_MOD_WIN = 4, OSK_MOD_FN = 5 } ModKind;
typedef enum { MS_OFF = 0, MS_LATCH = 1, MS_LOCK = 2 } ModState;
typedef enum { KK_NORMAL = 0, KK_MOD, KK_CAPS, KK_SPACE, KK_FN_DUAL, KK_ARROW, KK_ACTION } KeyKind;

typedef struct {
    int            row;
    double         ux, uy, uw, uh;
    WORD           vk;
    WORD           fn_vk;
    bool           ext;
    bool           fn_ext;
    KeyKind        kind;
    ModKind        mod;
    bool           repeatable;
    const wchar_t *en;
    const wchar_t *en_shift;
    const wchar_t *ar;
    const wchar_t *fn_label;
    const wchar_t *fn_sub;
    bool           in_tp;
    RECT           rc;
    int            pressed;
} KeyDef;

typedef enum {
    HB_LMB = 0, HB_DRAG, HB_MMB, HB_RMB,
    HB_MODE, HB_SDOWN, HB_SUP,
    HB_LANG, HB_SIZE, HB_HIDE, HB_COUNT
} HBtnId;

typedef struct {
    HBtnId id;
    RECT   rc;
    bool   pressed;
} HBtn;

typedef struct {
    bool   active;
    UINT32 pid;
    int    kind;     /* 0=none, 1=key, 2=header, 3=tp_armed, 4=tp_move, 5=tp_multi */
    int    key_idx;
    int    hb_idx;
    WORD   sent_vk;
    bool   sent_ext;
    ModKind held_mod;
    bool   mod_used;
    double sx, sy, lx, ly;
} PtState;

static KeyDef g_keys[] = {
    /* Row 0: Function & Media row */
    {0, 0.00, 0.00, 1.00, 0.72, VK_ESCAPE,          0,       false, false, KK_ACTION,  OSK_MOD_NONE, false, L"Esc",   NULL, NULL, NULL,   NULL,  0,{0},0},
    {0, 1.00, 0.00, 0.96, 0.72, VK_VOLUME_MUTE,     VK_F1,   false, false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F1",    NULL, NULL, L"Mute",L"F1", 0,{0},0},
    {0, 1.96, 0.00, 0.96, 0.72, VK_VOLUME_DOWN,     VK_F2,   false, false, KK_FN_DUAL, OSK_MOD_NONE, true,  L"F2",    NULL, NULL, L"Vol-",L"F2", 0,{0},0},
    {0, 2.92, 0.00, 0.96, 0.72, VK_VOLUME_UP,       VK_F3,   false, false, KK_FN_DUAL, OSK_MOD_NONE, true,  L"F3",    NULL, NULL, L"Vol+",L"F3", 0,{0},0},
    {0, 3.88, 0.00, 0.96, 0.72, VK_MEDIA_PREV_TRACK,VK_F4,   false, false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F4",    NULL, NULL, L"Prev",L"F4", 0,{0},0},
    {0, 4.84, 0.00, 0.96, 0.72, VK_MEDIA_PLAY_PAUSE,VK_F5,   false, false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F5",    NULL, NULL, L"Play",L"F5", 0,{0},0},
    {0, 5.80, 0.00, 0.96, 0.72, VK_MEDIA_NEXT_TRACK,VK_F6,   false, false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F6",    NULL, NULL, L"Next",L"F6", 0,{0},0},
    {0, 6.76, 0.00, 0.96, 0.72, VK_F7,              VK_F7,   false, false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F7",    NULL, NULL, L"F7",  L"F7", 0,{0},0},
    {0, 7.72, 0.00, 0.96, 0.72, VK_F8,              VK_F8,   false, false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F8",    NULL, NULL, L"F8",  L"F8", 0,{0},0},
    {0, 8.68, 0.00, 0.96, 0.72, VK_HOME,            VK_F9,   true,  false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F9",    NULL, NULL, L"Home",L"F9", 0,{0},0},
    {0, 9.64, 0.00, 0.96, 0.72, VK_END,             VK_F10,  true,  false, KK_FN_DUAL, OSK_MOD_NONE, false, L"F10",   NULL, NULL, L"End", L"F10",0,{0},0},
    {0,10.60, 0.00, 0.96, 0.72, VK_PRIOR,           VK_F11,  true,  false, KK_FN_DUAL, OSK_MOD_NONE, true,  L"F11",   NULL, NULL, L"PgUp",L"F11",0,{0},0},
    {0,11.56, 0.00, 0.96, 0.72, VK_NEXT,            VK_F12,  true,  false, KK_FN_DUAL, OSK_MOD_NONE, true,  L"F12",   NULL, NULL, L"PgDn",L"F12",0,{0},0},
    {0,12.52, 0.00, 1.18, 0.72, VK_SNAPSHOT,        0,       true,  false, KK_ACTION,  OSK_MOD_NONE, false, L"PrtSc", NULL, NULL, NULL,   NULL,  0,{0},0},
    {0,13.70, 0.00, 1.30, 0.72, VK_DELETE,          VK_INSERT,true, true,  KK_ACTION,  OSK_MOD_NONE, true,  L"Del",   NULL, NULL, L"Ins", L"Del",0,{0},0},

    /* Row 1: Numbers */
    {1, 0.00, 0.72, 1.00, 1.00, VK_OEM_3, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"`", L"~", L"\x0630", NULL, NULL, 0,{0},0},
    {1, 1.00, 0.72, 1.00, 1.00, '1',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"1", L"!", L"1",      NULL, NULL, 0,{0},0},
    {1, 2.00, 0.72, 1.00, 1.00, '2',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"2", L"@", L"2",      NULL, NULL, 0,{0},0},
    {1, 3.00, 0.72, 1.00, 1.00, '3',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"3", L"#", L"3",      NULL, NULL, 0,{0},0},
    {1, 4.00, 0.72, 1.00, 1.00, '4',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"4", L"$", L"4",      NULL, NULL, 0,{0},0},
    {1, 5.00, 0.72, 1.00, 1.00, '5',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"5", L"%", L"5",      NULL, NULL, 0,{0},0},
    {1, 6.00, 0.72, 1.00, 1.00, '6',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"6", L"^", L"6",      NULL, NULL, 0,{0},0},
    {1, 7.00, 0.72, 1.00, 1.00, '7',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"7", L"&", L"7",      NULL, NULL, 0,{0},0},
    {1, 8.00, 0.72, 1.00, 1.00, '8',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"8", L"*", L"8",      NULL, NULL, 0,{0},0},
    {1, 9.00, 0.72, 1.00, 1.00, '9',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"9", L"(", L"9",      NULL, NULL, 0,{0},0},
    {1,10.00, 0.72, 1.00, 1.00, '0',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"0", L")", L"0",      NULL, NULL, 0,{0},0},
    {1,11.00, 0.72, 1.00, 1.00, VK_OEM_MINUS,0,false,false,KK_NORMAL, OSK_MOD_NONE, true, L"-", L"_", L"-",      NULL, NULL, 0,{0},0},
    {1,12.00, 0.72, 1.00, 1.00, VK_OEM_PLUS, 0,false,false,KK_NORMAL, OSK_MOD_NONE, true, L"=", L"+", L"=",      NULL, NULL, 0,{0},0},
    {1,13.00, 0.72, 2.00, 1.00, VK_BACK,  0, false, false, KK_ACTION, OSK_MOD_NONE, true, L"\x232B", NULL, NULL, NULL, NULL, 0,{0},0},

    /* Row 2: QWERTY */
    {2, 0.00, 1.72, 1.50, 1.00, VK_TAB,   0, false, false, KK_ACTION, OSK_MOD_NONE, true, L"Tab", NULL, NULL, NULL, NULL, 0,{0},0},
    {2, 1.50, 1.72, 1.00, 1.00, 'Q',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"q", L"Q", L"\x0636", NULL, NULL, 0,{0},0},
    {2, 2.50, 1.72, 1.00, 1.00, 'W',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"w", L"W", L"\x0635", NULL, NULL, 0,{0},0},
    {2, 3.50, 1.72, 1.00, 1.00, 'E',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"e", L"E", L"\x062B", NULL, NULL, 0,{0},0},
    {2, 4.50, 1.72, 1.00, 1.00, 'R',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"r", L"R", L"\x0642", NULL, NULL, 0,{0},0},
    {2, 5.50, 1.72, 1.00, 1.00, 'T',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"t", L"T", L"\x0641", NULL, NULL, 0,{0},0},
    {2, 6.50, 1.72, 1.00, 1.00, 'Y',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"y", L"Y", L"\x063A", NULL, NULL, 0,{0},0},
    {2, 7.50, 1.72, 1.00, 1.00, 'U',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"u", L"U", L"\x0639", NULL, NULL, 0,{0},0},
    {2, 8.50, 1.72, 1.00, 1.00, 'I',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"i", L"I", L"\x0647", NULL, NULL, 0,{0},0},
    {2, 9.50, 1.72, 1.00, 1.00, 'O',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"o", L"O", L"\x062E", NULL, NULL, 0,{0},0},
    {2,10.50, 1.72, 1.00, 1.00, 'P',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"p", L"P", L"\x062D", NULL, NULL, 0,{0},0},
    {2,11.50, 1.72, 1.00, 1.00, VK_OEM_4, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"[", L"{", L"\x062C", NULL, NULL, 0,{0},0},
    {2,12.50, 1.72, 1.00, 1.00, VK_OEM_6, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"]", L"}", L"\x062F", NULL, NULL, 0,{0},0},
    {2,13.50, 1.72, 1.50, 1.00, VK_OEM_5, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"\\",L"|", L"\\",     NULL, NULL, 0,{0},0},

    /* Row 3: Home */
    {3, 0.00, 2.72, 1.75, 1.00, VK_CAPITAL,0,false, false, KK_CAPS,   OSK_MOD_NONE, false,L"Caps",NULL,NULL,      NULL, NULL, 0,{0},0},
    {3, 1.75, 2.72, 1.00, 1.00, 'A',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"a", L"A", L"\x0634", NULL, NULL, 0,{0},0},
    {3, 2.75, 2.72, 1.00, 1.00, 'S',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"s", L"S", L"\x0633", NULL, NULL, 0,{0},0},
    {3, 3.75, 2.72, 1.00, 1.00, 'D',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"d", L"D", L"\x064A", NULL, NULL, 0,{0},0},
    {3, 4.75, 2.72, 1.00, 1.00, 'F',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"f", L"F", L"\x0628", NULL, NULL, 0,{0},0},
    {3, 5.75, 2.72, 1.00, 1.00, 'G',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"g", L"G", L"\x0644", NULL, NULL, 0,{0},0},
    {3, 6.75, 2.72, 1.00, 1.00, 'H',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"h", L"H", L"\x0627", NULL, NULL, 0,{0},0},
    {3, 7.75, 2.72, 1.00, 1.00, 'J',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"j", L"J", L"\x062A", NULL, NULL, 0,{0},0},
    {3, 8.75, 2.72, 1.00, 1.00, 'K',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"k", L"K", L"\x0646", NULL, NULL, 0,{0},0},
    {3, 9.75, 2.72, 1.00, 1.00, 'L',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"l", L"L", L"\x0645", NULL, NULL, 0,{0},0},
    {3,10.75, 2.72, 1.00, 1.00, VK_OEM_1, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L";", L":", L"\x0643", NULL, NULL, 0,{0},0},
    {3,11.75, 2.72, 1.00, 1.00, VK_OEM_7, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"'", L"\"",L"\x0637", NULL, NULL, 0,{0},0},
    {3,12.75, 2.72, 2.25, 1.00, VK_RETURN,0, false, false, KK_ACTION, OSK_MOD_NONE, false,L"Enter",NULL,NULL,     NULL, NULL, 0,{0},0},

    /* Row 4: Bottom alpha */
    {4, 0.00, 3.72, 2.25, 1.00, VK_LSHIFT,0, false, false, KK_MOD,    OSK_MOD_SHIFT,false,L"\x21E7 Shift",NULL,NULL,NULL,NULL,0,{0},0},
    {4, 2.25, 3.72, 1.00, 1.00, 'Z',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"z", L"Z", L"\x0626", NULL, NULL, 0,{0},0},
    {4, 3.25, 3.72, 1.00, 1.00, 'X',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"x", L"X", L"\x0621", NULL, NULL, 0,{0},0},
    {4, 4.25, 3.72, 1.00, 1.00, 'C',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"c", L"C", L"\x0624", NULL, NULL, 0,{0},0},
    {4, 5.25, 3.72, 1.00, 1.00, 'V',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"v", L"V", L"\x0631", NULL, NULL, 0,{0},0},
    {4, 6.25, 3.72, 1.00, 1.00, 'B',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"b", L"B", L"\x0644\x0627",NULL,NULL,0,{0},0},
    {4, 7.25, 3.72, 1.00, 1.00, 'N',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"n", L"N", L"\x0649", NULL, NULL, 0,{0},0},
    {4, 8.25, 3.72, 1.00, 1.00, 'M',      0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"m", L"M", L"\x0629", NULL, NULL, 0,{0},0},
    {4, 9.25, 3.72, 1.00, 1.00, VK_OEM_COMMA,0,false,false,KK_NORMAL, OSK_MOD_NONE, true, L",", L"<", L"\x0648", NULL, NULL, 0,{0},0},
    {4,10.25, 3.72, 1.00, 1.00, VK_OEM_PERIOD,0,false,false,KK_NORMAL,OSK_MOD_NONE, true, L".", L">", L"\x0632", NULL, NULL, 0,{0},0},
    {4,11.25, 3.72, 1.00, 1.00, VK_OEM_2, 0, false, false, KK_NORMAL, OSK_MOD_NONE, true, L"/", L"?", L"\x0638", NULL, NULL, 0,{0},0},
    {4,12.25, 3.72, 2.75, 1.00, VK_RSHIFT,0, false, false, KK_MOD,    OSK_MOD_SHIFT,false,L"\x21E7 Shift",NULL,NULL,NULL,NULL,0,{0},0},

    /* Row 5: Modifiers, Space, Arrows */
    {5, 0.00, 4.72, 1.25, 1.00, VK_LCONTROL,0,false,false, KK_MOD,    OSK_MOD_CTRL, false,L"Ctrl",NULL,NULL,NULL,NULL,0,{0},0},
    {5, 1.25, 4.72, 1.00, 1.00, 0,          0,false,false, KK_MOD,    OSK_MOD_FN,   false,L"Fn",  NULL,NULL,NULL,NULL,0,{0},0},
    {5, 2.25, 4.72, 1.00, 1.00, VK_LWIN,    0,true, false, KK_MOD,    OSK_MOD_WIN,  false,L"Win", NULL,NULL,NULL,NULL,0,{0},0},
    {5, 3.25, 4.72, 1.00, 1.00, VK_LMENU,   0,false,false, KK_MOD,    OSK_MOD_ALT,  false,L"Alt", NULL,NULL,NULL,NULL,0,{0},0},
    {5, 4.25, 4.72, 5.00, 1.00, VK_SPACE,   VK_SNAPSHOT,false,true,KK_SPACE,OSK_MOD_NONE,true,L"Space",NULL,NULL,L"PrtSc",NULL,0,{0},0},
    {5, 9.25, 4.72, 1.00, 1.00, VK_RMENU,   0,true, false, KK_MOD,    OSK_MOD_ALT,  false,L"Alt", NULL,NULL,NULL,NULL,0,{0},0},
    {5,10.25, 4.72, 1.00, 1.00, VK_APPS,    0,true, false, KK_ACTION, OSK_MOD_NONE, false,L"Menu",NULL,NULL,NULL,NULL,0,{0},0},
    {5,11.25, 4.72, 1.00, 1.00, VK_RCONTROL,0,true, false, KK_MOD,    OSK_MOD_CTRL, false,L"Ctrl",NULL,NULL,NULL,NULL,0,{0},0},
    {5,12.25, 4.72, 0.90, 1.00, VK_LEFT,    VK_HOME,true,true,KK_ARROW,OSK_MOD_NONE,true, L"\x25C4",NULL,NULL,L"Home",NULL,0,{0},0},
    {5,13.15, 4.72, 0.95, 0.50, VK_UP,      VK_PRIOR,true,true,KK_ARROW,OSK_MOD_NONE,true,L"\x25B2",NULL,NULL,L"PgUp",NULL,0,{0},0},
    {5,13.15, 5.22, 0.95, 0.50, VK_DOWN,    VK_NEXT,true,true,KK_ARROW,OSK_MOD_NONE,true, L"\x25BC",NULL,NULL,L"PgDn",NULL,0,{0},0},
    {5,14.10, 4.72, 0.90, 1.00, VK_RIGHT,   VK_END,true,true,KK_ARROW,OSK_MOD_NONE,true,  L"\x25BA",NULL,NULL,L"End", NULL,0,{0},0},
};

static const int g_num_keys = (int)(sizeof(g_keys) / sizeof(g_keys[0]));

typedef struct {
    HWND        hwnd;
    HWND        pill_hwnd;
    NOTIFYICONDATAW nid;
    bool        visible;
    bool        show_pill;
    bool        has_arabic;
    TpMode      tp_mode;
    SizePreset  size_preset;
    double      tp_sens;
    int         opacity_pct;

    ModState    mod_state[6];
    int         mod_hold[6];
    bool        mod_sent[6];
    bool        lmb_held, drag_lock, rmb_held, mmb_held;

    int         w, h;
    double      unit_w, row_h, kbd_x0, kbd_y0;
    RECT        tp_rc;
    HBtn        hbtns[HB_COUNT];

    PtState     pts[MAX_PTS];
    double      accum_rx, accum_ry, accum_sx, accum_sy;
    double      two_scx, two_scy, two_lcx, two_lcy;
    bool        two_scrolled;
    double      multi_acc_x, multi_acc_y;
    int         multi_axis;
    bool        multi_fired;
    int         peak_tp;

    WORD        rep_vk;
    bool        rep_ext;
    bool        rep_first;

    wchar_t     flash[64];
} App;

static App g_app;

static double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static int size_height(SizePreset s) {
    return s == SZ_S ? 268 : (s == SZ_L ? 430 : 348);
}

static bool detect_arabic_layout(void) {
    int n = GetKeyboardLayoutList(0, NULL);
    if (n <= 0 || n > 32) return false;
    HKL hkls[32];
    n = GetKeyboardLayoutList(n, hkls);
    for (int i = 0; i < n; i++) {
        if (PRIMARYLANGID(LOWORD((UINT_PTR)hkls[i])) == LANG_ARABIC) return true;
    }
    return false;
}

static bool is_arabic_active(void) {
    HWND fg = GetForegroundWindow();
    DWORD tid = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    HKL hkl = GetKeyboardLayout(tid);
    return PRIMARYLANGID(LOWORD((UINT_PTR)hkl)) == LANG_ARABIC;
}

static WORD mod_vk(ModKind m) {
    switch (m) {
        case OSK_MOD_SHIFT: return VK_LSHIFT;
        case OSK_MOD_CTRL:  return VK_LCONTROL;
        case OSK_MOD_ALT:   return VK_LMENU;
        case OSK_MOD_WIN:   return VK_LWIN;
        default:        return 0;
    }
}

static bool mod_active(ModKind m) {
    return g_app.mod_state[m] != MS_OFF || g_app.mod_hold[m] > 0;
}

static void send_vk(WORD vk, bool ext, bool up) {
    if (!vk) return;
    INPUT in;
    memset(&in, 0, sizeof(in));
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = (ext ? KEYEVENTF_EXTENDEDKEY : 0) | (up ? KEYEVENTF_KEYUP : 0);
    SendInput(1, &in, sizeof(INPUT));
}

static void send_mouse_btn(DWORD flag) {
    INPUT in;
    memset(&in, 0, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    SendInput(1, &in, sizeof(INPUT));
}

static void send_mouse_move(double dx, double dy) {
    double spd = hypot(dx, dy);
    double accel = g_app.tp_sens * (0.72 + clampd(spd / 14.0, 0.0, 1.55));
    g_app.accum_rx += dx * accel;
    g_app.accum_ry += dy * accel;
    int ix = (int)trunc(g_app.accum_rx);
    int iy = (int)trunc(g_app.accum_ry);
    if (!ix && !iy) return;
    g_app.accum_rx -= ix;
    g_app.accum_ry -= iy;
    INPUT in;
    memset(&in, 0, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dx = ix;
    in.mi.dy = iy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(INPUT));
}

static void send_mouse_wheel(double dx, double dy) {
    double scale = 4.0 * g_app.tp_sens;
    g_app.accum_sy += dy * scale;
    g_app.accum_sx += -dx * scale;
    int wy = (int)trunc(g_app.accum_sy);
    int wx = (int)trunc(g_app.accum_sx);
    if (wy) {
        g_app.accum_sy -= wy;
        INPUT in;
        memset(&in, 0, sizeof(in));
        in.type = INPUT_MOUSE;
        in.mi.mouseData = (DWORD)wy;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        SendInput(1, &in, sizeof(INPUT));
    }
    if (wx) {
        g_app.accum_sx -= wx;
        INPUT in;
        memset(&in, 0, sizeof(in));
        in.type = INPUT_MOUSE;
        in.mi.mouseData = (DWORD)wx;
        in.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        SendInput(1, &in, sizeof(INPUT));
    }
}

static void send_combo2(WORD m1, bool e1, WORD k, bool ek) {
    send_vk(m1, e1, false);
    send_vk(k, ek, false);
    send_vk(k, ek, true);
    send_vk(m1, e1, true);
}

static void send_combo3(WORD m1, WORD m2, WORD k, bool ek) {
    send_vk(m1, false, false);
    send_vk(m2, false, false);
    send_vk(k, ek, false);
    send_vk(k, ek, true);
    send_vk(m2, false, true);
    send_vk(m1, false, true);
}

static void sync_mods(bool force_latch) {
    for (int m = OSK_MOD_SHIFT; m <= OSK_MOD_WIN; m++) {
        bool want = g_app.mod_hold[m] > 0 || (force_latch && g_app.mod_state[m] != MS_OFF);
        if (want != g_app.mod_sent[m]) {
            send_vk(mod_vk((ModKind)m), m == OSK_MOD_WIN, !want);
            g_app.mod_sent[m] = want;
        }
    }
}

static void consume_latches(void) {
    for (int m = OSK_MOD_SHIFT; m <= OSK_MOD_FN; m++) {
        if (g_app.mod_state[m] == MS_LATCH) g_app.mod_state[m] = MS_OFF;
    }
}

static void set_flash(const wchar_t *msg) {
    wcsncpy(g_app.flash, msg, 63);
    g_app.flash[63] = 0;
    SetTimer(g_app.hwnd, TIMER_FLASH, 1400, NULL);
}

static void compute_layout(void) {
    double aw = g_app.w - 2.0 * PAD_X;
    double ah = g_app.h - HEADER_H - PAD_TOP - PAD_BOT;
    g_app.unit_w = aw / TOTAL_UNITS;
    g_app.row_h = ah / 5.72;
    g_app.kbd_x0 = PAD_X;
    g_app.kbd_y0 = HEADER_H + PAD_TOP;

    g_app.tp_rc.left   = (LONG)(g_app.kbd_x0 + TP_U_START * g_app.unit_w);
    g_app.tp_rc.top    = (LONG)(g_app.kbd_y0 + 0.72 * g_app.row_h);
    g_app.tp_rc.right  = (LONG)(g_app.kbd_x0 + TP_U_END * g_app.unit_w);
    g_app.tp_rc.bottom = (LONG)(g_app.kbd_y0 + 4.72 * g_app.row_h);

    for (int i = 0; i < g_num_keys; i++) {
        KeyDef *k = &g_keys[i];
        k->rc.left   = (LONG)(g_app.kbd_x0 + k->ux * g_app.unit_w + GAP_X * 0.5);
        k->rc.top    = (LONG)(g_app.kbd_y0 + k->uy * g_app.row_h + GAP_Y * 0.5);
        k->rc.right  = (LONG)(g_app.kbd_x0 + (k->ux + k->uw) * g_app.unit_w - GAP_X * 0.5);
        k->rc.bottom = (LONG)(g_app.kbd_y0 + (k->uy + k->uh) * g_app.row_h - GAP_Y * 0.5);
        int cx = (k->rc.left + k->rc.right) / 2;
        int cy = (k->rc.top + k->rc.bottom) / 2;
        k->in_tp = (k->row >= TP_ROW_START && k->row <= TP_ROW_END && k->kind == KK_NORMAL &&
                    cx >= g_app.tp_rc.left && cx <= g_app.tp_rc.right &&
                    cy >= g_app.tp_rc.top  && cy <= g_app.tp_rc.bottom);
    }

    int hy = 6, hh = (int)HEADER_H - 10, gap = 5;
    int lx = (int)PAD_X;
    int lw[] = {44, 54, 36, 44};
    HBtnId lids[] = {HB_LMB, HB_DRAG, HB_MMB, HB_RMB};
    for (int i = 0; i < 4; i++) {
        g_app.hbtns[lids[i]].id = lids[i];
        g_app.hbtns[lids[i]].rc = (RECT){lx, hy, lx + lw[i], hy + hh};
        lx += lw[i] + gap;
    }

    int rx = g_app.w - (int)PAD_X;
    g_app.hbtns[HB_HIDE].id = HB_HIDE;
    g_app.hbtns[HB_HIDE].rc = (RECT){rx - 34, hy, rx, hy + hh};
    rx -= 34 + gap;
    g_app.hbtns[HB_SIZE].id = HB_SIZE;
    g_app.hbtns[HB_SIZE].rc = (RECT){rx - 36, hy, rx, hy + hh};
    rx -= 36 + gap;
    g_app.hbtns[HB_LANG].id = HB_LANG;
    g_app.hbtns[HB_LANG].rc = (RECT){rx - 48, hy, rx, hy + hh};

    int cw = 92 + gap + 28 + 44 + 28;
    int cx = (g_app.w - cw) / 2;
    g_app.hbtns[HB_MODE].id = HB_MODE;
    g_app.hbtns[HB_MODE].rc = (RECT){cx, hy, cx + 92, hy + hh};
    cx += 92 + gap;
    g_app.hbtns[HB_SDOWN].id = HB_SDOWN;
    g_app.hbtns[HB_SDOWN].rc = (RECT){cx, hy, cx + 28, hy + hh};
    cx += 28 + 44;
    g_app.hbtns[HB_SUP].id = HB_SUP;
    g_app.hbtns[HB_SUP].rc = (RECT){cx, hy, cx + 28, hy + hh};
}

static void position_window(void) {
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int ww = wa.right - wa.left - 16;
    int wh = size_height(g_app.size_preset);
    int x = wa.left + 8;
    int y = wa.bottom - wh - 4;
    g_app.w = ww;
    g_app.h = wh;
    SetWindowPos(g_app.hwnd, HWND_TOPMOST, x, y, ww, wh, SWP_NOACTIVATE);
    HRGN rgn = CreateRoundRectRgn(0, 0, ww + 1, wh + 1, 20, 20);
    SetWindowRgn(g_app.hwnd, rgn, TRUE);
    compute_layout();
    InvalidateRect(g_app.hwnd, NULL, FALSE);
}

static void set_visible(bool show) {
    if (g_app.visible == show) return;
    g_app.visible = show;
    if (!show) {
        KillTimer(g_app.hwnd, TIMER_REPEAT);
        for (int m = OSK_MOD_SHIFT; m <= OSK_MOD_FN; m++) {
            if (g_app.mod_sent[m]) send_vk(mod_vk((ModKind)m), m == OSK_MOD_WIN, true);
            g_app.mod_sent[m] = false;
            g_app.mod_hold[m] = 0;
            g_app.mod_state[m] = MS_OFF;
        }
        if (g_app.lmb_held || g_app.drag_lock) send_mouse_btn(MOUSEEVENTF_LEFTUP);
        if (g_app.rmb_held) send_mouse_btn(MOUSEEVENTF_RIGHTUP);
        if (g_app.mmb_held) send_mouse_btn(MOUSEEVENTF_MIDDLEUP);
        g_app.lmb_held = g_app.drag_lock = g_app.rmb_held = g_app.mmb_held = false;
        memset(g_app.pts, 0, sizeof(g_app.pts));
        for (int i = 0; i < g_num_keys; i++) g_keys[i].pressed = 0;
        ShowWindow(g_app.hwnd, SW_HIDE);
        if (g_app.show_pill && g_app.pill_hwnd) ShowWindow(g_app.pill_hwnd, SW_SHOWNOACTIVATE);
    } else {
        if (g_app.pill_hwnd) ShowWindow(g_app.pill_hwnd, SW_HIDE);
        g_app.has_arabic = detect_arabic_layout();
        position_window();
        ShowWindow(g_app.hwnd, SW_SHOWNOACTIVATE);
    }
}

static void draw_round_box(HDC hdc, RECT r, int rad, COLORREF fill, COLORREF border, int bw) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, bw, border);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, pen);
    RoundRect(hdc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static HFONT make_font(int h, int weight) {
    return CreateFontW(-h, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

static void paint_window(HDC hdc) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, g_app.w, g_app.h);
    HGDIOBJ oldbmp = SelectObject(mem, bmp);

    RECT full = {0, 0, g_app.w, g_app.h};
    HBRUSH bgb = CreateSolidBrush(COL_BG);
    FillRect(mem, &full, bgb);
    DeleteObject(bgb);
    SetBkMode(mem, TRANSPARENT);

    HFONT f_hdr  = make_font(13, FW_SEMIBOLD);
    HFONT f_main = make_font(17, FW_BOLD);
    HFONT f_sub  = make_font(11, FW_NORMAL);
    HFONT f_ar   = make_font(14, FW_SEMIBOLD);
    HFONT f_act  = make_font(13, FW_SEMIBOLD);
    HFONT f_bdg  = make_font(10, FW_BOLD);

    bool fn_on = mod_active(OSK_MOD_FN);
    bool sh_on = mod_active(OSK_MOD_SHIFT);
    bool caps_on = (GetKeyState(VK_CAPITAL) & 1) != 0;
    bool ar_on = g_app.has_arabic && is_arabic_active();

    /* Header buttons */
    for (int i = 0; i < HB_COUNT; i++) {
        HBtn *b = &g_app.hbtns[i];
        bool act = false;
        const wchar_t *lbl = L"";
        COLORREF tc = COL_TEXT;
        switch (b->id) {
            case HB_LMB:  lbl = L"L"; act = g_app.lmb_held || g_app.drag_lock; break;
            case HB_DRAG: lbl = g_app.drag_lock ? L"\x25CF Drag" : L"Drag"; act = g_app.drag_lock; break;
            case HB_MMB:  lbl = L"M"; act = g_app.mmb_held; break;
            case HB_RMB:  lbl = L"R"; act = g_app.rmb_held; break;
            case HB_MODE: lbl = g_app.tp_mode == TP_AUTO ? L"Auto" : (g_app.tp_mode == TP_PAD ? L"Pad Only" : L"Keys Only"); act = g_app.tp_mode != TP_KEYS; break;
            case HB_SDOWN:lbl = L"\x2212"; break;
            case HB_SUP:  lbl = L"+"; break;
            case HB_LANG: lbl = ar_on ? L"AR" : L"EN"; act = true; break;
            case HB_SIZE: lbl = g_app.size_preset == SZ_S ? L"S" : (g_app.size_preset == SZ_L ? L"L" : L"M"); break;
            case HB_HIDE: lbl = L"\x2715"; tc = COL_URGENT; break;
            default: break;
        }
        draw_round_box(mem, b->rc, 10, b->pressed ? COL_PRESSED : (act ? COL_ACCENT_BG : COL_KEY),
                       act || b->pressed ? COL_ACCENT : COL_BORDER, 1);
        SelectObject(mem, f_hdr);
        SetTextColor(mem, tc);
        DrawTextW(mem, lbl, -1, &b->rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    /* Sensitivity readout */
    RECT src = {g_app.hbtns[HB_SDOWN].rc.right, g_app.hbtns[HB_SDOWN].rc.top,
                g_app.hbtns[HB_SUP].rc.left, g_app.hbtns[HB_SDOWN].rc.bottom};
    wchar_t sbuf[16];
    swprintf(sbuf, 16, L"%.1f\x00D7", g_app.tp_sens);
    SelectObject(mem, f_hdr);
    SetTextColor(mem, COL_TEXT);
    DrawTextW(mem, sbuf, -1, &src, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    if (g_app.flash[0]) {
        RECT frc = {g_app.hbtns[HB_RMB].rc.right + 12, 6, g_app.hbtns[HB_MODE].rc.left - 8, (int)HEADER_H - 4};
        SetTextColor(mem, COL_ACCENT);
        DrawTextW(mem, g_app.flash, -1, &frc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    /* Keys */
    for (int i = 0; i < g_num_keys; i++) {
        KeyDef *k = &g_keys[i];
        bool mod_on = (k->kind == KK_MOD && mod_active(k->mod));
        bool mod_lk = (k->kind == KK_MOD && g_app.mod_state[k->mod] == MS_LOCK);
        bool c_on = (k->kind == KK_CAPS && caps_on);

        COLORREF bg = (k->kind == KK_NORMAL || k->kind == KK_SPACE) ? COL_KEY : COL_MOD;
        COLORREF bd = COL_BORDER;
        if (k->pressed) { bg = COL_PRESSED; bd = COL_ACCENT; }
        else if (mod_lk || c_on || mod_on) { bg = COL_ACCENT_BG; bd = COL_ACCENT; }
        else if (k->in_tp && g_app.tp_mode == TP_PAD) { bg = RGB(26, 33, 44); }

        draw_round_box(mem, k->rc, 9, bg, bd, (k->pressed || mod_lk || c_on) ? 2 : 1);

        RECT ir = {k->rc.left + 6, k->rc.top + 3, k->rc.right - 6, k->rc.bottom - 3};
        if (k->kind == KK_NORMAL) {
            wchar_t eb[4] = {0};
            const wchar_t *em = k->en;
            const wchar_t *es = k->en_shift;
            if (wcslen(k->en) == 1 && iswalpha(k->en[0])) {
                eb[0] = (sh_on ^ caps_on) ? towupper(k->en[0]) : k->en[0];
                em = eb; es = NULL;
            } else if (sh_on && k->en_shift) {
                em = k->en_shift; es = k->en;
            }
            if (!ar_on) {
                if (es) { SelectObject(mem, f_sub); SetTextColor(mem, COL_DIM); DrawTextW(mem, es, -1, &ir, DT_LEFT | DT_TOP | DT_SINGLELINE); }
                SelectObject(mem, f_main); SetTextColor(mem, COL_TEXT);
                DrawTextW(mem, em, -1, &ir, (g_app.has_arabic && k->ar ? DT_LEFT : DT_CENTER) | DT_VCENTER | DT_SINGLELINE);
                if (g_app.has_arabic && k->ar && wcscmp(k->ar, k->en) != 0) {
                    SelectObject(mem, f_ar); SetTextColor(mem, COL_ACCENT);
                    DrawTextW(mem, k->ar, -1, &ir, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE);
                }
            } else {
                SelectObject(mem, f_sub); SetTextColor(mem, COL_DIM);
                DrawTextW(mem, em, -1, &ir, DT_LEFT | DT_TOP | DT_SINGLELINE);
                SelectObject(mem, f_main); SetTextColor(mem, COL_TEXT);
                DrawTextW(mem, k->ar ? k->ar : em, -1, &ir, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        } else if (k->kind == KK_FN_DUAL) {
            SelectObject(mem, f_sub); SetTextColor(mem, COL_DIM);
            DrawTextW(mem, fn_on ? k->fn_label : k->fn_sub, -1, &ir, DT_LEFT | DT_TOP | DT_SINGLELINE);
            SelectObject(mem, f_act); SetTextColor(mem, fn_on ? COL_ACCENT : COL_TEXT);
            DrawTextW(mem, fn_on ? k->fn_sub : k->fn_label, -1, &ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (k->kind == KK_SPACE) {
            SelectObject(mem, f_act); SetTextColor(mem, fn_on ? COL_ACCENT : COL_DIM);
            DrawTextW(mem, fn_on ? L"PrtSc" : (ar_on ? L"Space \x2022 Arabic" : L"Space \x2022 English"),
                      -1, &ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else {
            SelectObject(mem, f_act); SetTextColor(mem, (mod_on || c_on) ? COL_ACCENT : COL_TEXT);
            DrawTextW(mem, (fn_on && k->fn_label) ? k->fn_label : k->en, -1, &ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    /* Touchpad overlay border & badge */
    if (g_app.tp_mode != TP_KEYS) {
        HPEN tpen = CreatePen(PS_SOLID, 2, COL_ACCENT);
        HGDIOBJ op = SelectObject(mem, tpen);
        HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
        RoundRect(mem, g_app.tp_rc.left, g_app.tp_rc.top, g_app.tp_rc.right, g_app.tp_rc.bottom, 16, 16);
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(tpen);

        int bx = (g_app.tp_rc.left + g_app.tp_rc.right) / 2;
        RECT brc = {bx - 48, g_app.tp_rc.top - 8, bx + 48, g_app.tp_rc.top + 8};
        draw_round_box(mem, brc, 8, COL_BG, COL_ACCENT, 1);
        SelectObject(mem, f_bdg); SetTextColor(mem, COL_ACCENT);
        DrawTextW(mem, L"TOUCHPAD", -1, &brc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    BitBlt(hdc, 0, 0, g_app.w, g_app.h, mem, 0, 0, SRCCOPY);
    DeleteObject(f_hdr); DeleteObject(f_main); DeleteObject(f_sub);
    DeleteObject(f_ar); DeleteObject(f_act); DeleteObject(f_bdg);
    SelectObject(mem, oldbmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static PtState *find_pt(UINT32 pid) {
    for (int i = 0; i < MAX_PTS; i++) if (g_app.pts[i].active && g_app.pts[i].pid == pid) return &g_app.pts[i];
    return NULL;
}
static PtState *alloc_pt(UINT32 pid) {
    for (int i = 0; i < MAX_PTS; i++) {
        if (!g_app.pts[i].active) { memset(&g_app.pts[i], 0, sizeof(PtState)); g_app.pts[i].active = true; g_app.pts[i].pid = pid; return &g_app.pts[i]; }
    }
    return NULL;
}
static int count_tp(void) {
    int c = 0;
    for (int i = 0; i < MAX_PTS; i++) if (g_app.pts[i].active && g_app.pts[i].kind >= 3) c++;
    return c;
}
static void tp_centroid(double *cx, double *cy) {
    double sx = 0, sy = 0; int c = 0;
    for (int i = 0; i < MAX_PTS; i++) if (g_app.pts[i].active && g_app.pts[i].kind >= 3) { sx += g_app.pts[i].lx; sy += g_app.pts[i].ly; c++; }
    if (c) { *cx = sx / c; *cy = sy / c; }
}
static int hit_key(int x, int y) {
    POINT p = {x, y};
    for (int i = 0; i < g_num_keys; i++) if (PtInRect(&g_keys[i].rc, p)) return i;
    return -1;
}
static int hit_hb(int x, int y) {
    POINT p = {x, y};
    for (int i = 0; i < HB_COUNT; i++) if (PtInRect(&g_app.hbtns[i].rc, p)) return i;
    return -1;
}

static void on_down(UINT32 pid, int x, int y) {
    PtState *pt = alloc_pt(pid);
    if (!pt) return;
    pt->sx = pt->lx = x; pt->sy = pt->ly = y;
    pt->key_idx = pt->hb_idx = -1;

    int hi = hit_hb(x, y);
    if (hi >= 0) {
        pt->kind = 2; pt->hb_idx = hi; g_app.hbtns[hi].pressed = true;
        if (g_app.hbtns[hi].id == HB_LMB && !g_app.drag_lock) { g_app.lmb_held = true; send_mouse_btn(MOUSEEVENTF_LEFTDOWN); }
        else if (g_app.hbtns[hi].id == HB_RMB) { g_app.rmb_held = true; send_mouse_btn(MOUSEEVENTF_RIGHTDOWN); }
        else if (g_app.hbtns[hi].id == HB_MMB) { g_app.mmb_held = true; send_mouse_btn(MOUSEEVENTF_MIDDLEDOWN); }
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        return;
    }

    POINT p = {x, y};
    bool in_tp = g_app.tp_mode != TP_KEYS && PtInRect(&g_app.tp_rc, p);
    if (in_tp) {
        int ex = count_tp();
        if (ex >= 1) {
            for (int i = 0; i < MAX_PTS; i++) {
                if (g_app.pts[i].active && g_app.pts[i].kind >= 3) {
                    if (g_app.pts[i].key_idx >= 0) { g_keys[g_app.pts[i].key_idx].pressed--; g_app.pts[i].key_idx = -1; }
                    g_app.pts[i].kind = 5;
                }
            }
            pt->kind = 5;
            if (ex + 1 > g_app.peak_tp) g_app.peak_tp = ex + 1;
            double cx = x, cy = y; tp_centroid(&cx, &cy);
            g_app.two_scx = g_app.two_lcx = cx; g_app.two_scy = g_app.two_lcy = cy;
            g_app.two_scrolled = false; g_app.multi_acc_x = g_app.multi_acc_y = 0;
            g_app.multi_axis = 0; g_app.multi_fired = false;
            InvalidateRect(g_app.hwnd, NULL, FALSE);
            return;
        }
        g_app.peak_tp = 1;
        if (g_app.tp_mode == TP_PAD) { pt->kind = 4; return; }
        int ki = hit_key(x, y);
        pt->kind = 3; pt->key_idx = ki;
        if (ki >= 0) g_keys[ki].pressed++;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        return;
    }

    int ki = hit_key(x, y);
    if (ki < 0) { pt->active = false; return; }
    KeyDef *k = &g_keys[ki];
    pt->kind = 1; pt->key_idx = ki; k->pressed++;
    if (k->kind == KK_MOD) {
        pt->held_mod = k->mod;
        g_app.mod_hold[k->mod]++;
        sync_mods(false);
    } else if (k->kind == KK_CAPS) {
        send_vk(VK_CAPITAL, false, false);
        send_vk(VK_CAPITAL, false, true);
    } else {
        bool fn = mod_active(OSK_MOD_FN);
        WORD vk = (k->fn_vk && fn) ? k->fn_vk : k->vk;
        bool ext = (k->fn_vk && fn) ? k->fn_ext : k->ext;
        pt->sent_vk = vk; pt->sent_ext = ext;
        sync_mods(true);
        send_vk(vk, ext, false);
        for (int i = 0; i < MAX_PTS; i++) if (g_app.pts[i].active && g_app.pts[i].held_mod) g_app.pts[i].mod_used = true;
        if (k->repeatable) { g_app.rep_vk = vk; g_app.rep_ext = ext; g_app.rep_first = true; SetTimer(g_app.hwnd, TIMER_REPEAT, 400, NULL); }
    }
    InvalidateRect(g_app.hwnd, NULL, FALSE);
}

static void on_move(UINT32 pid, int x, int y) {
    PtState *pt = find_pt(pid);
    if (!pt) return;
    double dx = x - pt->lx, dy = y - pt->ly;
    pt->lx = x; pt->ly = y;

    if (pt->kind == 3) {
        if (hypot(x - pt->sx, y - pt->sy) >= TP_DRAG_THRESH) {
            if (pt->key_idx >= 0) { g_keys[pt->key_idx].pressed--; pt->key_idx = -1; }
            pt->kind = 4;
            send_mouse_move(x - pt->sx, y - pt->sy);
            InvalidateRect(g_app.hwnd, NULL, FALSE);
        }
    } else if (pt->kind == 4) {
        send_mouse_move(dx, dy);
    } else if (pt->kind == 5) {
        int c = count_tp();
        double cx = x, cy = y; tp_centroid(&cx, &cy);
        double cdx = cx - g_app.two_lcx, cdy = cy - g_app.two_lcy;
        g_app.two_lcx = cx; g_app.two_lcy = cy;
        if (c == 2) {
            if (!g_app.two_scrolled && hypot(cx - g_app.two_scx, cy - g_app.two_scy) >= 9.0) g_app.two_scrolled = true;
            if (g_app.two_scrolled) send_mouse_wheel(cdx, cdy);
        } else if (c >= 3 && !g_app.multi_fired) {
            g_app.multi_acc_x += cdx; g_app.multi_acc_y += cdy;
            if (!g_app.multi_axis && hypot(g_app.multi_acc_x, g_app.multi_acc_y) >= 10.0) {
                g_app.multi_axis = (fabs(g_app.multi_acc_x) >= fabs(g_app.multi_acc_y) * 0.85) ? 1 : 2;
            }
            if (g_app.multi_axis == 1 && fabs(g_app.multi_acc_x) >= TP_SWIPE_THRESH) {
                g_app.multi_fired = true;
                send_combo3(VK_LWIN, VK_LCONTROL, g_app.multi_acc_x < 0 ? VK_RIGHT : VK_LEFT, true);
            } else if (g_app.multi_axis == 2 && fabs(g_app.multi_acc_y) >= TP_SWIPE_THRESH) {
                g_app.multi_fired = true;
                if (g_app.multi_acc_y < 0) send_combo2(VK_LWIN, true, VK_TAB, false);
                else send_combo2(VK_LWIN, true, 'D', false);
            }
        }
    }
}

static void on_up(UINT32 pid) {
    PtState *pt = find_pt(pid);
    if (!pt) return;
    int kind = pt->kind;
    pt->active = false;

    if (kind == 2 && pt->hb_idx >= 0) {
        HBtn *b = &g_app.hbtns[pt->hb_idx]; b->pressed = false;
        switch (b->id) {
            case HB_LMB: if (g_app.lmb_held && !g_app.drag_lock) { g_app.lmb_held = false; send_mouse_btn(MOUSEEVENTF_LEFTUP); } break;
            case HB_DRAG: g_app.drag_lock = !g_app.drag_lock; g_app.lmb_held = g_app.drag_lock; send_mouse_btn(g_app.drag_lock ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP); set_flash(g_app.drag_lock ? L"Drag lock ON" : L"Drag lock OFF"); break;
            case HB_RMB: if (g_app.rmb_held) { g_app.rmb_held = false; send_mouse_btn(MOUSEEVENTF_RIGHTUP); } break;
            case HB_MMB: if (g_app.mmb_held) { g_app.mmb_held = false; send_mouse_btn(MOUSEEVENTF_MIDDLEUP); } break;
            case HB_MODE: g_app.tp_mode = (TpMode)((g_app.tp_mode + 1) % 3); set_flash(g_app.tp_mode == TP_AUTO ? L"Auto Mode" : (g_app.tp_mode == TP_PAD ? L"Pad Only" : L"Keys Only")); break;
            case HB_SDOWN: g_app.tp_sens = clampd(g_app.tp_sens - 0.2, 0.8, 5.0); break;
            case HB_SUP:   g_app.tp_sens = clampd(g_app.tp_sens + 0.2, 0.8, 5.0); break;
            case HB_LANG:  send_combo2(VK_LWIN, true, VK_SPACE, false); break;
            case HB_SIZE:  g_app.size_preset = (SizePreset)((g_app.size_preset + 1) % 3); position_window(); break;
            case HB_HIDE:  set_visible(false); return;
            default: break;
        }
    } else if (kind == 3 && pt->key_idx >= 0) {
        KeyDef *k = &g_keys[pt->key_idx];
        k->pressed--;
        bool fn = mod_active(OSK_MOD_FN);
        WORD vk = (k->fn_vk && fn) ? k->fn_vk : k->vk;
        bool ext = (k->fn_vk && fn) ? k->fn_ext : k->ext;
        sync_mods(true);
        send_vk(vk, ext, false);
        send_vk(vk, ext, true);
        consume_latches();
        sync_mods(false);
    } else if (kind == 5) {
        if (count_tp() == 0) {
            if (!g_app.two_scrolled && !g_app.multi_fired) {
                if (g_app.peak_tp == 2) { send_mouse_btn(MOUSEEVENTF_RIGHTDOWN); send_mouse_btn(MOUSEEVENTF_RIGHTUP); }
                else if (g_app.peak_tp == 3) { send_mouse_btn(MOUSEEVENTF_MIDDLEDOWN); send_mouse_btn(MOUSEEVENTF_MIDDLEUP); }
                else if (g_app.peak_tp >= 4) { set_visible(false); return; }
            }
            g_app.peak_tp = 0;
        }
    } else if (kind == 1) {
        if (pt->key_idx >= 0) g_keys[pt->key_idx].pressed--;
        if (pt->held_mod) {
            g_app.mod_hold[pt->held_mod]--;
            if (!pt->mod_used && g_app.mod_hold[pt->held_mod] == 0) {
                g_app.mod_state[pt->held_mod] = (ModState)((g_app.mod_state[pt->held_mod] + 1) % 3);
            }
            sync_mods(false);
        } else if (pt->sent_vk) {
            if (g_app.rep_vk == pt->sent_vk) { KillTimer(g_app.hwnd, TIMER_REPEAT); g_app.rep_vk = 0; }
            send_vk(pt->sent_vk, pt->sent_ext, true);
            consume_latches();
            sync_mods(false);
        }
    }
    InvalidateRect(g_app.hwnd, NULL, FALSE);
}

static LRESULT CALLBACK PillProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r = {0, 0, 48, 48};
        draw_round_box(hdc, r, 24, COL_ACCENT_BG, COL_ACCENT, 2);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, COL_TEXT);
        HFONT f = make_font(18, FW_BOLD);
        SelectObject(hdc, f);
        DrawTextW(hdc, L"\x2328", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DeleteObject(f);
        EndPaint(hwnd, &ps);
        return 0;
    } else if (msg == WM_LBUTTONUP || msg == WM_POINTERUP) {
        set_visible(true);
        return 0;
    } else if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void show_tray_menu(HWND hwnd) {
    POINT pt; GetCursorPos(&pt);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_TRAY_TOGGLE, g_app.visible ? L"Hide Keyboard" : L"Show Keyboard");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_app.tp_mode == TP_AUTO ? MF_CHECKED : 0), ID_TRAY_AUTO, L"Touchpad: Auto (Tap=Key)");
    AppendMenuW(m, MF_STRING | (g_app.tp_mode == TP_PAD ? MF_CHECKED : 0), ID_TRAY_PAD, L"Touchpad: Pad Only");
    AppendMenuW(m, MF_STRING | (g_app.tp_mode == TP_KEYS ? MF_CHECKED : 0), ID_TRAY_KEYS, L"Touchpad: Keys Only");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_app.size_preset == SZ_S ? MF_CHECKED : 0), ID_TRAY_SIZE_S, L"Size: Compact (S)");
    AppendMenuW(m, MF_STRING | (g_app.size_preset == SZ_M ? MF_CHECKED : 0), ID_TRAY_SIZE_M, L"Size: Standard (M)");
    AppendMenuW(m, MF_STRING | (g_app.size_preset == SZ_L ? MF_CHECKED : 0), ID_TRAY_SIZE_L, L"Size: Tall (L)");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_app.show_pill ? MF_CHECKED : 0), ID_TRAY_PILL, L"Show Floating Toggle Button");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_TRAY_EXIT, L"Exit");
    SetForegroundWindow(hwnd);
    TrackPopupMenu(m, TPM_BOTTOMALIGN | TPM_RIGHTALIGN, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_PAINT: { PAINTSTRUCT ps; HDC hdc = BeginPaint(hwnd, &ps); paint_window(hdc); EndPaint(hwnd, &ps); return 0; }
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP:
        case WM_POINTERCAPTURECHANGED: {
            UINT32 pid = GET_POINTERID_WPARAM(wp);
            POINTER_INFO pi;
            if (GetPointerInfo(pid, &pi)) {
                POINT pt = pi.ptPixelLocation;
                ScreenToClient(hwnd, &pt);
                if (msg == WM_POINTERDOWN) on_down(pid, pt.x, pt.y);
                else if (msg == WM_POINTERUPDATE) on_move(pid, pt.x, pt.y);
                else on_up(pid);
            }
            return 0;
        }
        case WM_LBUTTONDOWN:
            if ((GetMessageExtraInfo() & 0xFFFFFF00) == 0xFF515700) return 0;
            SetCapture(hwnd); on_down(0xBEEF0001u, (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
        case WM_MOUSEMOVE:
            if ((GetMessageExtraInfo() & 0xFFFFFF00) == 0xFF515700) return 0;
            if (find_pt(0xBEEF0001u)) { on_move(0xBEEF0001u, (short)LOWORD(lp), (short)HIWORD(lp)); return 0; }
            break;
        case WM_LBUTTONUP:
            if ((GetMessageExtraInfo() & 0xFFFFFF00) == 0xFF515700) return 0;
            ReleaseCapture(); on_up(0xBEEF0001u); return 0;
        case WM_TIMER:
            if (wp == TIMER_REPEAT && g_app.rep_vk) {
                send_vk(g_app.rep_vk, g_app.rep_ext, false);
                if (g_app.rep_first) { g_app.rep_first = false; SetTimer(hwnd, TIMER_REPEAT, 45, NULL); }
            } else if (wp == TIMER_FLASH) {
                KillTimer(hwnd, TIMER_FLASH); g_app.flash[0] = 0; InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_HOTKEY:
            if (wp == HOTKEY_TOGGLE) set_visible(!g_app.visible);
            return 0;
        case WM_TRAYICON:
            if (lp == WM_LBUTTONUP) set_visible(!g_app.visible);
            else if (lp == WM_RBUTTONUP) show_tray_menu(hwnd);
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case ID_TRAY_TOGGLE: set_visible(!g_app.visible); break;
                case ID_TRAY_AUTO: g_app.tp_mode = TP_AUTO; InvalidateRect(hwnd, NULL, FALSE); break;
                case ID_TRAY_PAD:  g_app.tp_mode = TP_PAD;  InvalidateRect(hwnd, NULL, FALSE); break;
                case ID_TRAY_KEYS: g_app.tp_mode = TP_KEYS; InvalidateRect(hwnd, NULL, FALSE); break;
                case ID_TRAY_SIZE_S: g_app.size_preset = SZ_S; position_window(); break;
                case ID_TRAY_SIZE_M: g_app.size_preset = SZ_M; position_window(); break;
                case ID_TRAY_SIZE_L: g_app.size_preset = SZ_L; position_window(); break;
                case ID_TRAY_PILL:
                    g_app.show_pill = !g_app.show_pill;
                    if (g_app.pill_hwnd) ShowWindow(g_app.pill_hwnd, (!g_app.visible && g_app.show_pill) ? SW_SHOWNOACTIVATE : SW_HIDE);
                    break;
                case ID_TRAY_EXIT: DestroyWindow(hwnd); break;
            }
            return 0;
        case WM_DISPLAYCHANGE:
            if (g_app.visible) position_window();
            return 0;
        case WM_DESTROY:
            UnregisterHotKey(hwnd, HOTKEY_TOGGLE);
            Shell_NotifyIconW(NIM_DELETE, &g_app.nid);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmd, int nShow) {
    (void)hPrev; (void)lpCmd; (void)nShow;
    memset(&g_app, 0, sizeof(g_app));
    g_app.tp_mode = TP_AUTO;
    g_app.size_preset = SZ_M;
    g_app.tp_sens = 1.8;
    g_app.opacity_pct = 78;
    g_app.show_pill = true;
    g_app.has_arabic = detect_arabic_layout();

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"SurfaceOSKMain";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassExW(&wc);

    WNDCLASSEXW pc = {0};
    pc.cbSize = sizeof(pc);
    pc.lpfnWndProc = PillProc;
    pc.hInstance = hInst;
    pc.lpszClassName = L"SurfaceOSKPill";
    pc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassExW(&pc);

    g_app.hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        L"SurfaceOSKMain", L"Surface OSK", WS_POPUP,
        0, 0, 1280, 348, NULL, NULL, hInst, NULL);
    SetLayeredWindowAttributes(g_app.hwnd, 0, (BYTE)(g_app.opacity_pct * 255 / 100), LWA_ALPHA);

    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_app.pill_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        L"SurfaceOSKPill", L"OSK", WS_POPUP,
        wa.right - 64, wa.bottom - 64, 48, 48, NULL, NULL, hInst, NULL);
    SetLayeredWindowAttributes(g_app.pill_hwnd, 0, 220, LWA_ALPHA);
    SetWindowRgn(g_app.pill_hwnd, CreateRoundRectRgn(0, 0, 49, 49, 48, 48), TRUE);

    RegisterHotKey(g_app.hwnd, HOTKEY_TOGGLE, MOD_WIN | MOD_ALT, 'K');

    g_app.nid.cbSize = sizeof(g_app.nid);
    g_app.nid.hWnd = g_app.hwnd;
    g_app.nid.uID = 1;
    g_app.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_app.nid.uCallbackMessage = WM_TRAYICON;
    g_app.nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wcscpy(g_app.nid.szTip, L"Surface OSK (Win+Alt+K)");
    Shell_NotifyIconW(NIM_ADD, &g_app.nid);

    g_app.visible = false;
    set_visible(true);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
