#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#include "app.h"
#include "shm_render.h"

#define MAX_HALF_KEYS 72

typedef enum {
    ACT_NONE = 0,
    ACT_EVDEV,       /* Normal XKB-resolved key */
    ACT_FIXED,       /* Fixed label + evdev (Esc, F1..F12, arrows, Space, etc.) */
    ACT_KEYSYM,      /* Direct XKB keysym lookup across current layout */
    ACT_MOD,         /* Shift, Ctrl, Alt, Super, AltGr, Caps */
    ACT_COMBO,       /* Macro shortcut (Ctrl+C, Alt+Tab, etc.) */
    ACT_UI           /* Topbar / clipboard UI button */
} KeyActionType;

typedef enum {
    MOD_SHIFT = 0,
    MOD_CTRL,
    MOD_ALT,
    MOD_SUPER,
    MOD_ALTGR,
    MOD_COUNT
} ModIndex;

typedef enum {
    UI_DRAG = 1,
    UI_LANG,
    UI_FN_TOGGLE,
    UI_NUM_TOGGLE,
    UI_MACRO_TOGGLE,
    UI_CLIP_TOGGLE,
    UI_EDIT_TOGGLE,
    UI_SYM_TOGGLE,
    UI_TRACKPAD_TOGGLE,
    UI_DOCK_TOGGLE,
    UI_COMBINE_TOGGLE,
    UI_OPACITY,
    UI_CLOSE,
    UI_CLIP_PASTE_MODE,
    UI_CLIP_CLEAR,
    UI_EDIT_SEL_MODE,
    UI_EDIT_ALL,
    UI_EDIT_CUT,
    UI_EDIT_COPY,
    UI_EDIT_PASTE,
    UI_EDIT_TERM_COPY,
    UI_EDIT_TERM_PASTE,
    UI_EDIT_UNDO,
    UI_EDIT_REDO,
    UI_EDIT_UP,
    UI_EDIT_DOWN,
    UI_EDIT_LEFT,
    UI_EDIT_RIGHT,
    UI_EDIT_HOME,
    UI_EDIT_END,
    UI_EDIT_WORD_L,
    UI_EDIT_WORD_R,
    UI_EDIT_BS,
    UI_CLIP_CARD_BASE = 100, /* 100..115 */
    UI_CLIP_PIN_BASE  = 200, /* 200..215 */
    UI_CLIP_DEL_BASE  = 300  /* 300..315 */
} UiButtonId;

typedef struct {
    double x, y, w, h;
    KeyActionType type;
    uint32_t evdev;
    uint32_t mod1;
    uint32_t mod2;
    xkb_keysym_t keysym;
    xkb_keysym_t swipe_keysym;
    ModIndex mod_idx;
    UiButtonId ui_id;
    bool repeatable;
    bool accent;
    bool is_mod_key;
    char label[24];
    char sub_label[12];
} KbdKey;

typedef struct {
    ShmSurface surf;
    bool is_right;
    int width;
    int height;
    int margin_side;
    int margin_bottom;

    KbdKey keys[MAX_HALF_KEYS];
    int key_count;
    bool key_pressed[MAX_HALF_KEYS];

    bool dragging_y;
    double drag_anchor_y;
} KbdHalf;

struct KeyboardState {
    KbdHalf left;
    KbdHalf right;
    ShmSurface dock_spacer;
    bool visible;

    bool show_fn;
    bool show_numbers;
    bool show_macros;
    bool show_sym;
    bool show_clip;
    bool show_edit;
    bool edit_select_mode;
    bool docked;
    bool combined;
    int float_margin_bottom;

    double opacity;
    int opacity_idx;

    bool mod_held[MOD_COUNT];
    bool mod_oneshot[MOD_COUNT];
    bool caps_lock;
    uint64_t last_shift_tap_ms;
};

bool keyboard_init(AppState *app);
void keyboard_destroy(AppState *app);
void keyboard_set_visible(AppState *app, bool visible);
bool keyboard_is_visible(AppState *app);
void keyboard_raise_if_visible(AppState *app);
bool keyboard_hit_screen_point(AppState *app, double px, double py, int margin);
void keyboard_render_half(AppState *app, bool is_right, int dirty_key_idx);
void keyboard_render_dock_spacer(AppState *app);
void keyboard_reposition_for_screen(AppState *app);
void keyboard_refresh_layouts(AppState *app);
void keyboard_release_all(AppState *app);

void keyboard_on_touch_down(AppState *app, bool is_right, TouchSlot *slot);
void keyboard_on_touch_motion(AppState *app, bool is_right, TouchSlot *slot, double x, double y);
void keyboard_on_touch_up(AppState *app, bool is_right, TouchSlot *slot);

#endif
