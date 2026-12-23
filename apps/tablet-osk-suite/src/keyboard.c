#include "keyboard.h"
#include "clipboard.h"
#include "input_virt.h"
#include "trackpad.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const double KBD_OPACITIES[5] = {0.92, 1.00, 0.78, 0.62, 0.45};

static const uint32_t MOD_EVDEV[MOD_COUNT] = {
    [MOD_SHIFT] = KEY_LEFTSHIFT,
    [MOD_CTRL]  = KEY_LEFTCTRL,
    [MOD_ALT]   = KEY_LEFTALT,
    [MOD_SUPER] = KEY_LEFTMETA,
    [MOD_ALTGR] = KEY_RIGHTALT,
};

static int clamp_k(int v, int lo, int hi) {
    if (hi < lo) return lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

static bool shift_effective(struct KeyboardState *ks) {
    return ks->mod_held[MOD_SHIFT] || ks->mod_oneshot[MOD_SHIFT] || ks->caps_lock;
}

static void add_key(KbdHalf *half, double x, double y, double w, double h,
                    KeyActionType type, const char *label, const char *sub) {
    if (half->key_count >= MAX_HALF_KEYS) return;
    KbdKey *k = &half->keys[half->key_count++];
    memset(k, 0, sizeof(*k));
    k->x = x; k->y = y; k->w = w; k->h = h;
    k->type = type;
    if (label) snprintf(k->label, sizeof(k->label), "%s", label);
    if (sub) snprintf(k->sub_label, sizeof(k->sub_label), "%s", sub);
}

typedef struct {
    KeyActionType type;
    uint32_t evdev;
    xkb_keysym_t keysym;
    xkb_keysym_t swipe_keysym;
    ModIndex mod_idx;
    double weight;
    bool repeatable;
    bool accent;
    const char *label;
} KeySpec;

static void add_spec_row(AppState *app, KbdHalf *half,
                         const KeySpec *specs, int count,
                         double rx, double ry, double rw, double rh, double gap) {
    struct KeyboardState *ks = app->kbd;
    bool sh = shift_effective(ks);
    bool ag = ks->mod_held[MOD_ALTGR] || ks->mod_oneshot[MOD_ALTGR];

    double total_w_units = 0.0;
    for (int i = 0; i < count; i++) total_w_units += (specs[i].weight > 0 ? specs[i].weight : 1.0);
    double avail_w = rw - gap * (count - 1);
    double cx = rx;

    for (int i = 0; i < count; i++) {
        double wt = specs[i].weight > 0 ? specs[i].weight : 1.0;
        double kw = (avail_w * wt) / total_w_units;
        if (half->key_count >= MAX_HALF_KEYS) break;

        KbdKey *k = &half->keys[half->key_count++];
        memset(k, 0, sizeof(*k));
        k->x = cx; k->y = ry; k->w = kw; k->h = rh;
        k->type = specs[i].type;
        k->evdev = specs[i].evdev;
        k->keysym = specs[i].keysym;
        k->swipe_keysym = specs[i].swipe_keysym;
        k->mod_idx = specs[i].mod_idx;
        k->repeatable = specs[i].repeatable;
        k->accent = specs[i].accent;
        k->is_mod_key = (specs[i].type == ACT_MOD);

        if (specs[i].type == ACT_EVDEV) {
            input_virt_resolve_label(app, specs[i].evdev, sh, ag, k->label, sizeof(k->label));
            if (!k->label[0] && specs[i].label) {
                snprintf(k->label, sizeof(k->label), "%s", specs[i].label);
            }
            if (!sh) {
                input_virt_resolve_label(app, specs[i].evdev, true, false,
                                         k->sub_label, sizeof(k->sub_label));
                /* Hide trivial uppercase mirror on plain alpha keys */
                if (strlen(k->label) == 1 && strlen(k->sub_label) == 1 &&
                    k->label[0] >= 'a' && k->label[0] <= 'z' &&
                    k->sub_label[0] == k->label[0] - 32) {
                    k->sub_label[0] = '\0';
                }
            }
        } else if (specs[i].label) {
            snprintf(k->label, sizeof(k->label), "%s", specs[i].label);
        }

        cx += kw + gap;
    }
}

static void build_left_keys(AppState *app, KbdHalf *half) {
    struct KeyboardState *ks = app->kbd;
    half->key_count = 0;

    double pad = 8.0, gap = 5.0;
    double w = half->width - 2 * pad;
    double y = pad;

    /* Top bar (30px) */
    double tb_h = 30.0;
    double bw1 = 34.0, bw2 = 44.0, bw3 = 62.0, bw_num = 46.0, bw4 = 68.0;
    double x = pad;
    add_key(half, x, y, bw1, tb_h, ACT_UI, "≡", NULL);
    half->keys[half->key_count - 1].ui_id = UI_DRAG;
    x += bw1 + gap;

    add_key(half, x, y, bw2, tb_h, ACT_UI, input_virt_current_short(app), NULL);
    half->keys[half->key_count - 1].ui_id = UI_LANG;
    half->keys[half->key_count - 1].accent = true;
    x += bw2 + gap;

    add_key(half, x, y, bw3, tb_h, ACT_UI, "F1-F12", NULL);
    half->keys[half->key_count - 1].ui_id = UI_FN_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->show_fn;
    x += bw3 + gap;

    add_key(half, x, y, bw_num, tb_h, ACT_UI, "1-0", NULL);
    half->keys[half->key_count - 1].ui_id = UI_NUM_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->show_numbers;
    x += bw_num + gap;

    add_key(half, x, y, bw4, tb_h, ACT_UI, "Macros", NULL);
    half->keys[half->key_count - 1].ui_id = UI_MACRO_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->show_macros;

    double b_dock = 68.0;
    double b_comb = 68.0;
    add_key(half, half->width - pad - b_dock - gap - b_comb, y, b_comb, tb_h, ACT_UI,
            ks->combined ? "◫ Div" : "▭ Unir", NULL);
    half->keys[half->key_count - 1].ui_id = UI_COMBINE_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->combined;

    add_key(half, half->width - pad - b_dock, y, b_dock, tb_h, ACT_UI,
            ks->docked ? "📌 Fijo" : "🪟 Flot", NULL);
    half->keys[half->key_count - 1].ui_id = UI_DOCK_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->docked;

    y += tb_h + 6.0;

    /* Optional macros row */
    if (ks->show_macros) {
        double mh = 32.0;
        double mw = (w - 3 * gap) / 4.0;
        const char *ml[4] = {"Ctrl+C", "Ctrl+V", "Ctrl+Z", "Ctrl+A"};
        const uint32_t mk[4] = {KEY_C, KEY_V, KEY_Z, KEY_A};
        for (int i = 0; i < 4; i++) {
            add_key(half, pad + i * (mw + gap), y, mw, mh, ACT_COMBO, ml[i], NULL);
            KbdKey *k = &half->keys[half->key_count - 1];
            k->mod1 = KEY_LEFTCTRL;
            k->evdev = mk[i];
        }
        y += mh + 5.0;
    }

    /* Optional Fn row */
    if (ks->show_fn) {
        double fh = 34.0;
        const KeySpec fn_left[7] = {
            {.type = ACT_FIXED, .evdev = KEY_ESC, .weight = 1.0, .label = "Esc", .accent = true},
            {.type = ACT_FIXED, .evdev = KEY_F1,  .weight = 1.0, .label = "F1"},
            {.type = ACT_FIXED, .evdev = KEY_F2,  .weight = 1.0, .label = "F2"},
            {.type = ACT_FIXED, .evdev = KEY_F3,  .weight = 1.0, .label = "F3"},
            {.type = ACT_FIXED, .evdev = KEY_F4,  .weight = 1.0, .label = "F4"},
            {.type = ACT_FIXED, .evdev = KEY_F5,  .weight = 1.0, .label = "F5"},
            {.type = ACT_FIXED, .evdev = KEY_F6,  .weight = 1.0, .label = "F6"},
        };
        add_spec_row(app, half, fn_left, 7, pad, y, w, fh, gap);
        y += fh + 5.0;
    }

    double rem_h = (half->height - pad) - y;
    int main_rows = (!ks->show_sym && !ks->show_numbers) ? 4 : 5;
    double row_h = (rem_h - (main_rows - 1) * gap) / (double)main_rows;

    if (!ks->show_sym) {
        const KeySpec r1[6] = {
            {.type = ACT_EVDEV, .evdev = KEY_GRAVE, .weight = 1.0, .label = "º"},
            {.type = ACT_EVDEV, .evdev = KEY_1, .weight = 1.0, .swipe_keysym = XKB_KEY_exclam},
            {.type = ACT_EVDEV, .evdev = KEY_2, .weight = 1.0, .swipe_keysym = XKB_KEY_at},
            {.type = ACT_EVDEV, .evdev = KEY_3, .weight = 1.0, .swipe_keysym = XKB_KEY_numbersign},
            {.type = ACT_EVDEV, .evdev = KEY_4, .weight = 1.0, .swipe_keysym = XKB_KEY_dollar},
            {.type = ACT_EVDEV, .evdev = KEY_5, .weight = 1.0, .swipe_keysym = XKB_KEY_percent},
        };
        const KeySpec r2[6] = {
            {.type = ACT_FIXED, .evdev = KEY_TAB, .weight = 1.15, .label = "Tab"},
            {.type = ACT_EVDEV, .evdev = KEY_Q, .weight = 1.0, .swipe_keysym = XKB_KEY_backslash},
            {.type = ACT_EVDEV, .evdev = KEY_W, .weight = 1.0, .swipe_keysym = XKB_KEY_asciitilde},
            {.type = ACT_EVDEV, .evdev = KEY_E, .weight = 1.0, .swipe_keysym = XKB_KEY_EuroSign},
            {.type = ACT_EVDEV, .evdev = KEY_R, .weight = 1.0, .swipe_keysym = XKB_KEY_grave},
            {.type = ACT_EVDEV, .evdev = KEY_T, .weight = 1.0, .swipe_keysym = XKB_KEY_asciicircum},
        };
        const KeySpec r3[6] = {
            {.type = ACT_FIXED, .evdev = KEY_CAPSLOCK, .weight = 1.20, .label = "Caps"},
            {.type = ACT_EVDEV, .evdev = KEY_A, .weight = 1.0, .swipe_keysym = XKB_KEY_at},
            {.type = ACT_EVDEV, .evdev = KEY_S, .weight = 1.0, .swipe_keysym = XKB_KEY_numbersign},
            {.type = ACT_EVDEV, .evdev = KEY_D, .weight = 1.0, .swipe_keysym = XKB_KEY_dollar},
            {.type = ACT_EVDEV, .evdev = KEY_F, .weight = 1.0, .swipe_keysym = XKB_KEY_underscore},
            {.type = ACT_EVDEV, .evdev = KEY_G, .weight = 1.0, .swipe_keysym = XKB_KEY_ampersand},
        };
        const KeySpec r4[6] = {
            {.type = ACT_MOD, .mod_idx = MOD_SHIFT, .evdev = KEY_LEFTSHIFT, .weight = 1.30, .label = "⇧ Shift"},
            {.type = ACT_EVDEV, .evdev = KEY_Z, .weight = 1.0, .swipe_keysym = XKB_KEY_asterisk},
            {.type = ACT_EVDEV, .evdev = KEY_X, .weight = 1.0, .swipe_keysym = XKB_KEY_quotedbl},
            {.type = ACT_EVDEV, .evdev = KEY_C, .weight = 1.0, .swipe_keysym = XKB_KEY_apostrophe},
            {.type = ACT_EVDEV, .evdev = KEY_V, .weight = 1.0, .swipe_keysym = XKB_KEY_colon},
            {.type = ACT_EVDEV, .evdev = KEY_APOSTROPHE, .weight = 1.0, .label = "´"},
        };
        const KeySpec r5[4] = {
            {.type = ACT_MOD, .mod_idx = MOD_CTRL,  .evdev = KEY_LEFTCTRL, .weight = 1.05, .label = "Ctrl"},
            {.type = ACT_MOD, .mod_idx = MOD_SUPER, .evdev = KEY_LEFTMETA, .weight = 0.90, .label = "⌘"},
            {.type = ACT_MOD, .mod_idx = MOD_ALT,   .evdev = KEY_LEFTALT,  .weight = 0.95, .label = "Alt"},
            {.type = ACT_FIXED, .evdev = KEY_SPACE, .weight = 2.60, .label = "Espacio", .repeatable = true},
        };
        int row_idx = 0;
        if (ks->show_numbers) {
            add_spec_row(app, half, r1, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        }
        add_spec_row(app, half, r2, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, r3, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, r4, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, r5, 4, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
    } else {
        const KeySpec s1[6] = {
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_asciitilde, .weight = 1.0, .label = "~"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_exclam,     .weight = 1.0, .label = "!"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_at,         .weight = 1.0, .label = "@"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_numbersign, .weight = 1.0, .label = "#"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_dollar,     .weight = 1.0, .label = "$"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_percent,    .weight = 1.0, .label = "%"},
        };
        const KeySpec s2[6] = {
            {.type = ACT_FIXED,  .evdev = KEY_TAB,             .weight = 1.15, .label = "Tab"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_braceleft,  .weight = 1.0, .label = "{"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_braceright, .weight = 1.0, .label = "}"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_bracketleft,.weight = 1.0, .label = "["},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_bracketright,.weight = 1.0, .label = "]"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_bar,        .weight = 1.0, .label = "|"},
        };
        const KeySpec s3[6] = {
            {.type = ACT_FIXED,  .evdev = KEY_HOME,            .weight = 1.15, .label = "Home"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_less,       .weight = 1.0, .label = "<"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_greater,    .weight = 1.0, .label = ">"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_slash,      .weight = 1.0, .label = "/"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_backslash,  .weight = 1.0, .label = "\\"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_underscore, .weight = 1.0, .label = "_"},
        };
        const KeySpec s4[6] = {
            {.type = ACT_FIXED,  .evdev = KEY_END,             .weight = 1.15, .label = "End"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_exclamdown, .weight = 1.0, .label = "¡"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_questiondown,.weight = 1.0, .label = "¿"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_quotedbl,   .weight = 1.0, .label = "\""},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_apostrophe, .weight = 1.0, .label = "'"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_grave,      .weight = 1.0, .label = "`"},
        };
        const KeySpec s5[4] = {
            {.type = ACT_MOD, .mod_idx = MOD_CTRL,  .evdev = KEY_LEFTCTRL, .weight = 1.05, .label = "Ctrl"},
            {.type = ACT_MOD, .mod_idx = MOD_ALTGR, .evdev = KEY_RIGHTALT, .weight = 0.90, .label = "AltGr"},
            {.type = ACT_MOD, .mod_idx = MOD_ALT,   .evdev = KEY_LEFTALT,  .weight = 0.95, .label = "Alt"},
            {.type = ACT_FIXED, .evdev = KEY_SPACE, .weight = 2.60, .label = "Espacio", .repeatable = true},
        };
        add_spec_row(app, half, s1, 6, pad, y + 0 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s2, 6, pad, y + 1 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s3, 6, pad, y + 2 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s4, 6, pad, y + 3 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s5, 4, pad, y + 4 * (row_h + gap), w, row_h, gap);
    }
}

static void build_right_keys(AppState *app, KbdHalf *half) {
    struct KeyboardState *ks = app->kbd;
    half->key_count = 0;

    double pad = 8.0, gap = 5.0;
    double w = half->width - 2 * pad;
    double y = pad;

    /* Top bar right */
    double tb_h = 30.0;
    double x = pad;
    double b_clip = 40.0, b_edit = 44.0, b_sym = 78.0, b_tp = 74.0, b_op = 44.0, b_cls = 32.0;
    double b_drag = 32.0;

    add_key(half, x, y, b_clip, tb_h, ACT_UI, "📋", NULL);
    half->keys[half->key_count - 1].ui_id = UI_CLIP_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->show_clip;
    x += b_clip + gap;

    add_key(half, x, y, b_edit, tb_h, ACT_UI, "✂ Sel", NULL);
    half->keys[half->key_count - 1].ui_id = UI_EDIT_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->show_edit;
    x += b_edit + gap;

    add_key(half, x, y, b_sym, tb_h, ACT_UI, "123/Sym", NULL);
    half->keys[half->key_count - 1].ui_id = UI_SYM_TOGGLE;
    half->keys[half->key_count - 1].accent = ks->show_sym;
    x += b_sym + gap;

    add_key(half, x, y, b_tp, tb_h, ACT_UI, "Trackpad", NULL);
    half->keys[half->key_count - 1].ui_id = UI_TRACKPAD_TOGGLE;
    half->keys[half->key_count - 1].accent = trackpad_is_visible(app);
    x += b_tp + gap;

    char op_lbl[12];
    snprintf(op_lbl, sizeof(op_lbl), "%d%%", (int)round(ks->opacity * 100.0));
    add_key(half, x, y, b_op, tb_h, ACT_UI, op_lbl, NULL);
    half->keys[half->key_count - 1].ui_id = UI_OPACITY;
    x += b_op + gap;

    add_key(half, x, y, b_drag, tb_h, ACT_UI, "≡", NULL);
    half->keys[half->key_count - 1].ui_id = UI_DRAG;

    /* Close button pinned on far right */
    add_key(half, half->width - pad - b_cls, y, b_cls, tb_h, ACT_UI, "✕", NULL);
    half->keys[half->key_count - 1].ui_id = UI_CLOSE;

    y += tb_h + 6.0;

    /* Gboard-style Text Selection & Editing Panel */
    if (ks->show_edit) {
        double rem = (half->height - pad) - y;
        double rh = (rem - 3.0 * gap) / 4.0;
        double bw4 = (w - 3.0 * gap) / 4.0;

        /* Row 1: Select All, Cut, Copy, Paste */
        const struct { UiButtonId id; const char *lbl; bool acc; } r1[4] = {
            {UI_EDIT_ALL,   "☑ Todo",   true},
            {UI_EDIT_CUT,   "✂ Cortar", false},
            {UI_EDIT_COPY,  "📄 Copiar", true},
            {UI_EDIT_PASTE, "📋 Pegar",  true},
        };
        for (int i = 0; i < 4; i++) {
            add_key(half, pad + i * (bw4 + gap), y, bw4, rh, ACT_UI, r1[i].lbl, NULL);
            half->keys[half->key_count - 1].ui_id = r1[i].id;
            half->keys[half->key_count - 1].accent = r1[i].acc;
        }
        y += rh + gap;

        /* Row 2: Undo, Terminal Copy (Ctrl+Shift+C), Up, Terminal Paste (Ctrl+Shift+V), Redo */
        double bw3 = (w - 2.0 * gap) / 3.0;
        double bw5 = (w - 4.0 * gap) / 5.0;
        const struct { UiButtonId id; const char *lbl; bool acc; } r2[5] = {
            {UI_EDIT_UNDO,       "↶ Desh",    false},
            {UI_EDIT_TERM_COPY,  ">_ Copiar", true},
            {UI_EDIT_UP,         "▲",         false},
            {UI_EDIT_TERM_PASTE, ">_ Pegar",  true},
            {UI_EDIT_REDO,       "↷ Reha",    false},
        };
        for (int i = 0; i < 5; i++) {
            add_key(half, pad + i * (bw5 + gap), y, bw5, rh, ACT_UI, r2[i].lbl, NULL);
            half->keys[half->key_count - 1].ui_id = r2[i].id;
            half->keys[half->key_count - 1].accent = r2[i].acc;
        }
        y += rh + gap;

        /* Row 3: Left, SEL toggle (Gboard Select), Right */
        add_key(half, pad, y, bw3, rh, ACT_UI, "◀", NULL);
        half->keys[half->key_count - 1].ui_id = UI_EDIT_LEFT;
        add_key(half, pad + bw3 + gap, y, bw3, rh, ACT_UI,
                ks->edit_select_mode ? "SEL: ON" : "Seleccionar", NULL);
        half->keys[half->key_count - 1].ui_id = UI_EDIT_SEL_MODE;
        half->keys[half->key_count - 1].accent = ks->edit_select_mode;
        add_key(half, pad + 2.0 * (bw3 + gap), y, bw3, rh, ACT_UI, "▶", NULL);
        half->keys[half->key_count - 1].ui_id = UI_EDIT_RIGHT;
        y += rh + gap;

        /* Row 4: Home, Word Left, Down, Word Right, End, Backspace */
        double bw6 = (w - 5.0 * gap) / 6.0;
        const struct { UiButtonId id; const char *lbl; bool acc; } r4[6] = {
            {UI_EDIT_HOME,   "Inicio", false},
            {UI_EDIT_WORD_L, "◀ Pal",  false},
            {UI_EDIT_DOWN,   "▼",      false},
            {UI_EDIT_WORD_R, "Pal ▶",  false},
            {UI_EDIT_END,    "Fin",    false},
            {UI_EDIT_BS,     "⌫",      true},
        };
        for (int i = 0; i < 6; i++) {
            if (r4[i].id == UI_EDIT_BS) {
                add_key(half, pad + i * (bw6 + gap), y, bw6, rh, ACT_FIXED, r4[i].lbl, NULL);
                half->keys[half->key_count - 1].evdev = KEY_BACKSPACE;
                half->keys[half->key_count - 1].repeatable = true;
                half->keys[half->key_count - 1].accent = r4[i].acc;
            } else {
                add_key(half, pad + i * (bw6 + gap), y, bw6, rh, ACT_UI, r4[i].lbl, NULL);
                half->keys[half->key_count - 1].ui_id = r4[i].id;
                half->keys[half->key_count - 1].accent = r4[i].acc;
            }
        }
        return;
    }

    /* Gboard-style Clipboard panel */
    if (ks->show_clip) {
        struct ClipboardState *cs = app->clip;
        double hdr_h = 32.0;
        double mode_w = w * 0.64;
        double clr_w = w - mode_w - gap;
        add_key(half, pad, y, mode_w, hdr_h, ACT_UI,
                (cs && cs->terminal_paste_mode) ? "Pegado: Ctrl+Shift+V" : "Pegado: Ctrl+V",
                NULL);
        half->keys[half->key_count - 1].ui_id = UI_CLIP_PASTE_MODE;
        half->keys[half->key_count - 1].accent = true;

        add_key(half, pad + mode_w + gap, y, clr_w, hdr_h, ACT_UI, "Limpiar", NULL);
        half->keys[half->key_count - 1].ui_id = UI_CLIP_CLEAR;
        y += hdr_h + 6.0;

        int show_n = (cs && cs->count > 0) ? (cs->count < 6 ? cs->count : 6) : 0;
        double cw = (w - gap) / 2.0;
        double ch = ((half->height - pad) - y - 2 * gap) / 3.0;
        for (int i = 0; i < show_n; i++) {
            int col = i % 2;
            int row = i / 2;
            double cx = pad + col * (cw + gap);
            double cy = y + row * (ch + gap);

            /* Card main click area */
            char snippet[24];
            size_t sl = cs->items[i].len;
            size_t copy_n = sl < 20 ? sl : 20;
            for (size_t j = 0; j < copy_n; j++) {
                char c = cs->items[i].text[j];
                snippet[j] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
            }
            snippet[copy_n] = '\0';
            add_key(half, cx, cy, cw, ch, ACT_UI, snippet, cs->items[i].pinned ? "📌" : NULL);
            half->keys[half->key_count - 1].ui_id = (UiButtonId)(UI_CLIP_CARD_BASE + i);

            /* Pin button (top-right inside card) */
            add_key(half, cx + cw - 54, cy + 4, 24, 24, ACT_UI, "📌", NULL);
            half->keys[half->key_count - 1].ui_id = (UiButtonId)(UI_CLIP_PIN_BASE + i);
            half->keys[half->key_count - 1].accent = cs->items[i].pinned;

            /* Delete button (bottom-right inside card) */
            add_key(half, cx + cw - 27, cy + 4, 24, 24, ACT_UI, "🗑", NULL);
            half->keys[half->key_count - 1].ui_id = (UiButtonId)(UI_CLIP_DEL_BASE + i);
        }
        return;
    }

    if (ks->show_macros) {
        double mh = 32.0;
        double mw = (w - 3 * gap) / 4.0;
        const char *ml[4] = {"C+Sh+C", "C+Sh+V", "Ctrl+L", "Alt+Tab"};
        const uint32_t mm1[4] = {KEY_LEFTCTRL, KEY_LEFTCTRL, KEY_LEFTCTRL, KEY_LEFTALT};
        const uint32_t mm2[4] = {KEY_LEFTSHIFT, KEY_LEFTSHIFT, 0, 0};
        const uint32_t mk[4] = {KEY_C, KEY_V, KEY_L, KEY_TAB};
        for (int i = 0; i < 4; i++) {
            add_key(half, pad + i * (mw + gap), y, mw, mh, ACT_COMBO, ml[i], NULL);
            KbdKey *k = &half->keys[half->key_count - 1];
            k->mod1 = mm1[i];
            k->mod2 = mm2[i];
            k->evdev = mk[i];
        }
        y += mh + 5.0;
    }

    if (ks->show_fn) {
        double fh = 34.0;
        const KeySpec fn_right[7] = {
            {.type = ACT_FIXED, .evdev = KEY_F7,     .weight = 1.0, .label = "F7"},
            {.type = ACT_FIXED, .evdev = KEY_F8,     .weight = 1.0, .label = "F8"},
            {.type = ACT_FIXED, .evdev = KEY_F9,     .weight = 1.0, .label = "F9"},
            {.type = ACT_FIXED, .evdev = KEY_F10,    .weight = 1.0, .label = "F10"},
            {.type = ACT_FIXED, .evdev = KEY_F11,    .weight = 1.0, .label = "F11"},
            {.type = ACT_FIXED, .evdev = KEY_F12,    .weight = 1.0, .label = "F12"},
            {.type = ACT_FIXED, .evdev = KEY_DELETE, .weight = 1.0, .label = "Del", .repeatable = true, .accent = true},
        };
        add_spec_row(app, half, fn_right, 7, pad, y, w, fh, gap);
        y += fh + 5.0;
    }

    double rem_h = (half->height - pad) - y;
    int main_rows = (!ks->show_sym && !ks->show_numbers) ? 4 : 5;
    double row_h = (rem_h - (main_rows - 1) * gap) / (double)main_rows;

    if (!ks->show_sym) {
        const KeySpec r1[6] = {
            {.type = ACT_EVDEV, .evdev = KEY_6, .weight = 1.0, .swipe_keysym = XKB_KEY_ampersand},
            {.type = ACT_EVDEV, .evdev = KEY_7, .weight = 1.0, .swipe_keysym = XKB_KEY_slash},
            {.type = ACT_EVDEV, .evdev = KEY_8, .weight = 1.0, .swipe_keysym = XKB_KEY_parenleft},
            {.type = ACT_EVDEV, .evdev = KEY_9, .weight = 1.0, .swipe_keysym = XKB_KEY_parenright},
            {.type = ACT_EVDEV, .evdev = KEY_0, .weight = 1.0, .swipe_keysym = XKB_KEY_equal},
            {.type = ACT_EVDEV, .evdev = KEY_MINUS, .weight = 1.0, .label = "'"},
        };
        const KeySpec r2[6] = {
            {.type = ACT_EVDEV, .evdev = KEY_Y, .weight = 1.0, .swipe_keysym = XKB_KEY_bracketleft},
            {.type = ACT_EVDEV, .evdev = KEY_U, .weight = 1.0, .swipe_keysym = XKB_KEY_bracketright},
            {.type = ACT_EVDEV, .evdev = KEY_I, .weight = 1.0, .swipe_keysym = XKB_KEY_braceleft},
            {.type = ACT_EVDEV, .evdev = KEY_O, .weight = 1.0, .swipe_keysym = XKB_KEY_braceright},
            {.type = ACT_EVDEV, .evdev = KEY_P, .weight = 1.0, .swipe_keysym = XKB_KEY_asterisk},
            {.type = ACT_FIXED, .evdev = KEY_BACKSPACE, .weight = 1.25, .label = "⌫", .repeatable = true},
        };
        const KeySpec r3[6] = {
            {.type = ACT_EVDEV, .evdev = KEY_H, .weight = 1.0, .swipe_keysym = XKB_KEY_minus},
            {.type = ACT_EVDEV, .evdev = KEY_J, .weight = 1.0, .swipe_keysym = XKB_KEY_plus},
            {.type = ACT_EVDEV, .evdev = KEY_K, .weight = 1.0, .swipe_keysym = XKB_KEY_parenleft},
            {.type = ACT_EVDEV, .evdev = KEY_L, .weight = 1.0, .swipe_keysym = XKB_KEY_parenright},
            {.type = ACT_EVDEV, .evdev = KEY_SEMICOLON, .weight = 1.0, .label = "ñ"},
            {.type = ACT_FIXED, .evdev = KEY_ENTER, .weight = 1.25, .label = "⏎", .accent = true},
        };
        const KeySpec r4[6] = {
            {.type = ACT_EVDEV, .evdev = KEY_B, .weight = 1.0, .swipe_keysym = XKB_KEY_semicolon},
            {.type = ACT_EVDEV, .evdev = KEY_N, .weight = 1.0, .swipe_keysym = XKB_KEY_ntilde},
            {.type = ACT_EVDEV, .evdev = KEY_M, .weight = 1.0, .swipe_keysym = XKB_KEY_question},
            {.type = ACT_EVDEV, .evdev = KEY_COMMA, .weight = 1.0, .swipe_keysym = XKB_KEY_semicolon},
            {.type = ACT_EVDEV, .evdev = KEY_DOT, .weight = 1.0, .swipe_keysym = XKB_KEY_colon},
            {.type = ACT_MOD, .mod_idx = MOD_SHIFT, .evdev = KEY_LEFTSHIFT, .weight = 1.25, .label = "⇧"},
        };
        const KeySpec r5[5] = {
            {.type = ACT_FIXED, .evdev = KEY_SPACE, .weight = 2.20, .label = "Espacio", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_LEFT,  .weight = 0.85, .label = "←", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_DOWN,  .weight = 0.85, .label = "↓", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_UP,    .weight = 0.85, .label = "↑", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_RIGHT, .weight = 0.85, .label = "→", .repeatable = true},
        };
        int row_idx = 0;
        if (ks->show_numbers) {
            add_spec_row(app, half, r1, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        }
        add_spec_row(app, half, r2, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, r3, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, r4, 6, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, r5, 5, pad, y + (row_idx++) * (row_h + gap), w, row_h, gap);
    } else {
        const KeySpec s1[6] = {
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_asciicircum, .weight = 1.0, .label = "^"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_ampersand,   .weight = 1.0, .label = "&"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_asterisk,    .weight = 1.0, .label = "*"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_parenleft,   .weight = 1.0, .label = "("},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_parenright,  .weight = 1.0, .label = ")"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_equal,       .weight = 1.0, .label = "="},
        };
        const KeySpec s2[6] = {
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_7,        .weight = 1.0, .label = "7"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_8,        .weight = 1.0, .label = "8"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_9,        .weight = 1.0, .label = "9"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_plus,     .weight = 1.0, .label = "+"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_minus,    .weight = 1.0, .label = "-"},
            {.type = ACT_FIXED,  .evdev = KEY_BACKSPACE,     .weight = 1.25, .label = "⌫", .repeatable = true},
        };
        const KeySpec s3[6] = {
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_4,        .weight = 1.0, .label = "4"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_5,        .weight = 1.0, .label = "5"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_6,        .weight = 1.0, .label = "6"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_asterisk, .weight = 1.0, .label = "*"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_slash,    .weight = 1.0, .label = "/"},
            {.type = ACT_FIXED,  .evdev = KEY_ENTER,         .weight = 1.25, .label = "⏎", .accent = true},
        };
        const KeySpec s4[6] = {
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_1,        .weight = 1.0, .label = "1"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_2,        .weight = 1.0, .label = "2"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_3,        .weight = 1.0, .label = "3"},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_period,   .weight = 1.0, .label = "."},
            {.type = ACT_KEYSYM, .keysym = XKB_KEY_0,        .weight = 1.0, .label = "0"},
            {.type = ACT_FIXED,  .evdev = KEY_PAGEDOWN,      .weight = 1.25, .label = "PgDn"},
        };
        const KeySpec s5[5] = {
            {.type = ACT_FIXED, .evdev = KEY_SPACE, .weight = 2.20, .label = "Espacio", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_LEFT,  .weight = 0.85, .label = "←", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_DOWN,  .weight = 0.85, .label = "↓", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_UP,    .weight = 0.85, .label = "↑", .repeatable = true},
            {.type = ACT_FIXED, .evdev = KEY_RIGHT, .weight = 0.85, .label = "→", .repeatable = true},
        };
        add_spec_row(app, half, s1, 6, pad, y + 0 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s2, 6, pad, y + 1 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s3, 6, pad, y + 2 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s4, 6, pad, y + 3 * (row_h + gap), w, row_h, gap);
        add_spec_row(app, half, s5, 5, pad, y + 4 * (row_h + gap), w, row_h, gap);
    }
}

static void compute_half_sizes(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;

    int hh = app->is_portrait ? 290 : 310;
    if (ks->show_numbers || ks->show_sym) hh += 60;
    if (ks->show_fn) hh += 38;
    if (ks->show_macros) hh += 36;
    hh = clamp_k(hh, 260, sh - 60);

    if (ks->combined) {
        ks->left.width = sw / 2;
        ks->right.width = sw - (sw / 2);
        ks->left.margin_side = 0;
        ks->right.margin_side = 0;
    } else {
        int hw = app->is_portrait ? clamp_k((sw - 40) / 2, 420, 560)
                                  : clamp_k((sw - 580) / 2, 520, 670);
        ks->left.width = hw;
        ks->right.width = hw;
        ks->left.margin_side = 10;
        ks->right.margin_side = 10;
    }
    ks->left.height = hh;
    ks->right.height = hh;
    ks->left.margin_bottom = clamp_k(ks->left.margin_bottom, 0, sh - hh - 40);
    ks->right.margin_bottom = clamp_k(ks->right.margin_bottom, 0, sh - hh - 40);

    if (ks->combined) {
        ks->right.margin_bottom = ks->left.margin_bottom;
    }
}

static void rebuild_all(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    compute_half_sizes(app);
    build_left_keys(app, &ks->left);
    build_right_keys(app, &ks->right);
    ks->left.surf.bg_dirty = true;
    ks->right.surf.bg_dirty = true;
}

bool keyboard_init(AppState *app) {
    struct KeyboardState *ks = calloc(1, sizeof(*ks));
    if (!ks) return false;
    app->kbd = ks;

    ks->left.is_right = false;
    ks->right.is_right = true;
    ks->left.margin_bottom = 10;
    ks->right.margin_bottom = 10;
    ks->show_fn = false;
    ks->show_numbers = true;
    ks->opacity = KBD_OPACITIES[0];
    ks->visible = false;

    compute_half_sizes(app);
    build_left_keys(app, &ks->left);
    build_right_keys(app, &ks->right);

    shm_surface_init_deferred(&ks->left.surf, app, ROLE_KBD_LEFT);
    shm_surface_init_deferred(&ks->right.surf, app, ROLE_KBD_RIGHT);
    shm_surface_init_deferred(&ks->dock_spacer, app, ROLE_DOCK_SPACER);
    return true;
}

void keyboard_destroy(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    for (int m = 0; m < MOD_COUNT; m++) {
        if (ks->mod_held[m] || ks->mod_oneshot[m]) {
            input_virt_send_key(app, MOD_EVDEV[m], false);
        }
    }
    shm_surface_destroy(&ks->dock_spacer);
    shm_surface_destroy(&ks->left.surf);
    shm_surface_destroy(&ks->right.surf);
    free(ks);
    app->kbd = NULL;
}

bool keyboard_is_visible(AppState *app) {
    return app->kbd && app->kbd->visible;
}

void keyboard_release_all(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    app_schedule_repeat(app, 0, false);
    for (int m = 0; m < MOD_COUNT; m++) {
        if (ks->mod_held[m] || ks->mod_oneshot[m]) {
            input_virt_send_key(app, MOD_EVDEV[m], false);
        }
        ks->mod_held[m] = false;
        ks->mod_oneshot[m] = false;
    }
    for (int i = 0; i < MAX_HALF_KEYS; i++) {
        ks->left.key_pressed[i] = false;
        ks->right.key_pressed[i] = false;
    }
    ks->left.dragging_y = false;
    ks->right.dragging_y = false;
}

void keyboard_render_dock_spacer(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks || !ks->dock_spacer.visible || !ks->dock_spacer.configured) return;
    shm_surface_set_input_rect(&ks->dock_spacer, 0, 0, 0, 0);
    int idx = -1;
    cairo_t *cr = shm_surface_begin_draw(&ks->dock_spacer, &idx, false);
    if (!cr) return;
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_destroy(cr);
    shm_surface_end_draw(&ks->dock_spacer, idx, 0, 0, 0, 0);
}

static void apply_dock_mode(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    if (ks->docked) {
        if (ks->left.margin_bottom > 0) ks->float_margin_bottom = ks->left.margin_bottom;
        ks->left.margin_bottom = 0;
        ks->right.margin_bottom = 0;
    } else {
        int mb = ks->float_margin_bottom > 0 ? ks->float_margin_bottom : 16;
        ks->left.margin_bottom = mb;
        ks->right.margin_bottom = mb;
    }

    uint32_t spacer_anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                             ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                             ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    if (ks->visible && ks->docked) {
        int sw = app->screen_w > 0 ? app->screen_w : 1200;
        ks->dock_spacer.layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
        ks->dock_spacer.exclusive_zone = ks->left.height;
        shm_surface_set_visible(&ks->dock_spacer, true, spacer_anchor,
                                sw, ks->left.height, 0, 0, 0, 0);
        shm_surface_set_exclusive_zone(&ks->dock_spacer, ks->left.height);
        shm_surface_set_input_rect(&ks->dock_spacer, 0, 0, 0, 0);
        keyboard_render_dock_spacer(app);
    } else {
        shm_surface_set_exclusive_zone(&ks->dock_spacer, -1);
        shm_surface_set_visible(&ks->dock_spacer, false, spacer_anchor,
                                1, 1, 0, 0, 0, 0);
    }

    if (ks->visible) {
        uint32_t al = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        uint32_t ar = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        shm_surface_update_layout(&ks->left.surf, al, ks->left.width, ks->left.height,
                                  0, 0, ks->left.margin_bottom, ks->left.margin_side);
        shm_surface_update_layout(&ks->right.surf, ar, ks->right.width, ks->right.height,
                                  0, ks->right.margin_side, ks->right.margin_bottom, 0);
    }
}

void keyboard_set_visible(AppState *app, bool visible) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    bool was_visible = ks->visible;
    ks->visible = visible;
    if (visible) {
        rebuild_all(app);
    } else {
        keyboard_release_all(app);
    }
    apply_dock_mode(app);

    uint32_t al = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    uint32_t ar = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    shm_surface_set_visible(&ks->left.surf, visible, al,
                            ks->left.width, ks->left.height,
                            0, 0, ks->left.margin_bottom, ks->left.margin_side);
    shm_surface_set_visible(&ks->right.surf, visible, ar,
                            ks->right.width, ks->right.height,
                            0, ks->right.margin_side, ks->right.margin_bottom, 0);
    if (visible) {
        if (was_visible) {
            /* Force re-stacking on top of any newly opened overlay alert/modal */
            shm_surface_raise(&ks->left.surf);
            shm_surface_raise(&ks->right.surf);
        }
        keyboard_render_half(app, false, -1);
        keyboard_render_half(app, true, -1);
    }
}

void keyboard_raise_if_visible(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks || !ks->visible) return;
    shm_surface_raise(&ks->left.surf);
    shm_surface_raise(&ks->right.surf);
}

bool keyboard_hit_screen_point(AppState *app, double px, double py, int margin) {
    struct KeyboardState *ks = app->kbd;
    if (!ks || !ks->visible) return false;
    int sw = app->screen_w > 0 ? app->screen_w : 1200;
    int sh = app->screen_h > 0 ? app->screen_h : 1920;

    if (ks->left.width > 0 && ks->left.height > 0) {
        double lx1 = (double)(ks->left.margin_side - margin);
        double lx2 = (double)(ks->left.margin_side + ks->left.width + margin);
        double ly1 = (double)(sh - ks->left.margin_bottom - ks->left.height - margin);
        double ly2 = (double)(sh - ks->left.margin_bottom + margin);
        if (px >= lx1 && px <= lx2 && py >= ly1 && py <= ly2) return true;
    }
    if (ks->right.width > 0 && ks->right.height > 0) {
        double rx1 = (double)(sw - ks->right.margin_side - ks->right.width - margin);
        double rx2 = (double)(sw - ks->right.margin_side + margin);
        double ry1 = (double)(sh - ks->right.margin_bottom - ks->right.height - margin);
        double ry2 = (double)(sh - ks->right.margin_bottom + margin);
        if (px >= rx1 && px <= rx2 && py >= ry1 && py <= ry2) return true;
    }
    return false;
}

void keyboard_reposition_for_screen(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    rebuild_all(app);
    if (ks->visible) {
        apply_dock_mode(app);
        keyboard_render_half(app, false, -1);
        keyboard_render_half(app, true, -1);
    }
}

void keyboard_refresh_layouts(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    rebuild_all(app);
    if (ks->visible) {
        keyboard_render_half(app, false, -1);
        keyboard_render_half(app, true, -1);
    }
}

static void draw_single_key(cairo_t *cr, struct KeyboardState *ks, const KbdKey *k,
                            bool pressed, double alpha) {
    bool mod_active = false;
    if (k->type == ACT_MOD) {
        mod_active = ks->mod_held[k->mod_idx] || ks->mod_oneshot[k->mod_idx] ||
                     (k->mod_idx == MOD_SHIFT && ks->caps_lock);
    } else if (k->type == ACT_FIXED && k->evdev == KEY_CAPSLOCK) {
        mod_active = ks->caps_lock;
    }

    draw_rounded_rect(cr, k->x, k->y, k->w, k->h, 8.0);
    if (pressed) {
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.98);
    } else if (mod_active) {
        cairo_set_source_rgba(cr, 0.14, 0.65, 0.92, 0.95);
    } else if (k->type == ACT_FIXED && k->evdev == KEY_ENTER) {
        cairo_set_source_rgba(cr, 0.02, 0.52, 0.78, alpha);
    } else if (k->type == ACT_UI && k->ui_id == UI_CLOSE) {
        cairo_set_source_rgba(cr, 0.65, 0.18, 0.24, 0.88);
    } else if (k->type == ACT_UI && k->accent) {
        cairo_set_source_rgba(cr, 0.10, 0.42, 0.62, 0.92);
    } else if (k->type == ACT_COMBO) {
        cairo_set_source_rgba(cr, 0.24, 0.22, 0.52, alpha);
    } else if (k->accent || k->is_mod_key) {
        cairo_set_source_rgba(cr, 0.12, 0.17, 0.27, alpha);
    } else if (k->type == ACT_UI && k->ui_id >= UI_CLIP_PIN_BASE) {
        cairo_set_source_rgba(cr, k->accent ? 0.85 : 0.20, k->accent ? 0.55 : 0.25, 0.15, 0.90);
    } else {
        cairo_set_source_rgba(cr, 0.16, 0.21, 0.30, alpha);
    }
    cairo_fill_preserve(cr);

    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, pressed ? 0.55 : 0.12);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    double tr = (pressed || mod_active) ? 0.04 : 0.95;
    double tg = (pressed || mod_active) ? 0.07 : 0.97;
    double tb = (pressed || mod_active) ? 0.12 : 1.00;
    if (!pressed && !mod_active && (k->is_mod_key || (k->type == ACT_FIXED && k->evdev >= KEY_F1 && k->evdev <= KEY_F12))) {
        tr = 0.45; tg = 0.85; tb = 0.99;
    }

    const char *font = (k->type == ACT_UI) ? "Sans Bold 9" :
                       (strlen(k->label) > 3 ? "Sans Bold 10" : "Sans Bold 12");

    if (k->type == ACT_UI && k->ui_id >= UI_CLIP_CARD_BASE && k->ui_id < UI_CLIP_PIN_BASE) {
        draw_pango_text(cr, k->label, "Sans 9", k->x + 6, k->y + 4, k->w - 62, k->h - 8,
                        tr, tg, tb, 1.0, PANGO_ALIGN_LEFT);
    } else {
        draw_pango_text(cr, k->label, font, k->x + 2, k->y + 1, k->w - 4, k->h - 2,
                        tr, tg, tb, 1.0, PANGO_ALIGN_CENTER);
    }

    if (k->sub_label[0] && k->type == ACT_EVDEV) {
        draw_pango_text(cr, k->sub_label, "Sans 8", k->x + 4, k->y + 2, k->w - 8, 14,
                        0.62, 0.72, 0.84, 0.85, PANGO_ALIGN_RIGHT);
    }
}

void keyboard_render_half(AppState *app, bool is_right, int dirty_key_idx) {
    struct KeyboardState *ks = app->kbd;
    if (!ks || !ks->visible) return;
    KbdHalf *half = is_right ? &ks->right : &ks->left;
    if (!half->surf.visible) return;

    shm_surface_ensure_bg_cache(&half->surf);

    if (half->surf.bg_dirty || dirty_key_idx < 0) {
        cairo_t *bg_cr = cairo_create(half->surf.bg_cache);
        cairo_save(bg_cr);
        cairo_set_operator(bg_cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(bg_cr, 0, 0, 0, 0);
        cairo_paint(bg_cr);
        cairo_restore(bg_cr);

        draw_rounded_rect(bg_cr, 1, 1, half->width - 2, half->height - 2, 16.0);
        cairo_set_source_rgba(bg_cr, 0.05, 0.08, 0.14, ks->opacity);
        cairo_fill_preserve(bg_cr);
        cairo_set_source_rgba(bg_cr, 0.22, 0.74, 0.97, 0.35);
        cairo_set_line_width(bg_cr, 1.2);
        cairo_stroke(bg_cr);

        for (int i = 0; i < half->key_count; i++) {
            draw_single_key(bg_cr, ks, &half->keys[i], false, ks->opacity);
        }
        if (is_right && ks->show_clip && app->clip && app->clip->count == 0) {
            draw_pango_text(bg_cr, "Portapapeles vacío.\nCopia texto en cualquier app.",
                            "Sans 10", 16, 90, half->width - 32, half->height - 110,
                            0.65, 0.73, 0.82, 0.85, PANGO_ALIGN_CENTER);
        }
        cairo_destroy(bg_cr);
        half->surf.bg_dirty = false;
    }

    int idx = 0;
    cairo_t *cr = shm_surface_begin_draw(&half->surf, &idx, true);
    if (!cr) return;

    for (int i = 0; i < half->key_count; i++) {
        if (half->key_pressed[i]) {
            draw_single_key(cr, ks, &half->keys[i], true, ks->opacity);
        }
    }
    cairo_destroy(cr);

    if (dirty_key_idx >= 0 && dirty_key_idx < half->key_count) {
        const KbdKey *k = &half->keys[dirty_key_idx];
        shm_surface_end_draw(&half->surf, idx,
                             (int)floor(k->x) - 2, (int)floor(k->y) - 2,
                             (int)ceil(k->w) + 4, (int)ceil(k->h) + 4);
    } else {
        shm_surface_end_draw(&half->surf, idx, 0, 0, 0, 0);
    }
}

static int hit_test_half(const KbdHalf *half, double x, double y) {
    /* Reverse order so nested pin/delete buttons inside clipboard cards win */
    for (int i = half->key_count - 1; i >= 0; i--) {
        const KbdKey *k = &half->keys[i];
        if (x >= k->x && x <= k->x + k->w && y >= k->y && y <= k->y + k->h) {
            return i;
        }
    }
    return -1;
}

static void mark_active_mods_used(AppState *app) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        TouchSlot *ts = &app->touches[i];
        if (!ts->active || ts->key_idx < 0) continue;
        if (ts->role != ROLE_KBD_LEFT && ts->role != ROLE_KBD_RIGHT) continue;
        KbdHalf *h = (ts->role == ROLE_KBD_RIGHT) ? &app->kbd->right : &app->kbd->left;
        if (ts->key_idx < h->key_count && h->keys[ts->key_idx].type == ACT_MOD) {
            ts->held_used = true;
        }
    }
}

static void consume_oneshot_mods(AppState *app) {
    struct KeyboardState *ks = app->kbd;
    bool changed = false;
    for (int m = 0; m < MOD_COUNT; m++) {
        if (ks->mod_oneshot[m]) {
            ks->mod_oneshot[m] = false;
            if (!ks->mod_held[m]) {
                input_virt_send_key(app, MOD_EVDEV[m], false);
            }
            changed = true;
        }
    }
    if (changed) {
        keyboard_refresh_layouts(app);
    }
}

static void handle_ui_click(AppState *app, KbdHalf *half, const KbdKey *k) {
    struct KeyboardState *ks = app->kbd;
    switch (k->ui_id) {
        case UI_LANG:
            input_virt_cycle_layout(app);
            keyboard_refresh_layouts(app);
            break;
        case UI_FN_TOGGLE:
            ks->show_fn = !ks->show_fn;
            keyboard_reposition_for_screen(app);
            break;
        case UI_NUM_TOGGLE:
            ks->show_numbers = !ks->show_numbers;
            keyboard_reposition_for_screen(app);
            break;
        case UI_MACRO_TOGGLE:
            ks->show_macros = !ks->show_macros;
            keyboard_reposition_for_screen(app);
            break;
        case UI_CLIP_TOGGLE:
            ks->show_clip = !ks->show_clip;
            if (ks->show_clip) ks->show_edit = false;
            keyboard_refresh_layouts(app);
            break;
        case UI_EDIT_TOGGLE:
            ks->show_edit = !ks->show_edit;
            if (ks->show_edit) ks->show_clip = false;
            keyboard_refresh_layouts(app);
            break;
        case UI_SYM_TOGGLE:
            ks->show_sym = !ks->show_sym;
            ks->show_clip = false;
            ks->show_edit = false;
            keyboard_reposition_for_screen(app);
            break;
        case UI_EDIT_SEL_MODE:
            ks->edit_select_mode = !ks->edit_select_mode;
            keyboard_refresh_layouts(app);
            break;
        case UI_EDIT_ALL:
            consume_oneshot_mods(app);
            input_virt_send_combo(app, KEY_LEFTCTRL, 0, KEY_A);
            break;
        case UI_EDIT_CUT:
        case UI_EDIT_COPY:
        case UI_EDIT_TERM_COPY: {
            consume_oneshot_mods(app);
            uint32_t m2 = (k->ui_id == UI_EDIT_TERM_COPY) ? KEY_LEFTSHIFT : 0;
            uint32_t key = (k->ui_id == UI_EDIT_CUT) ? KEY_X : KEY_C;
            input_virt_send_combo(app, KEY_LEFTCTRL, m2, key);
            ks->edit_select_mode = false;
            keyboard_refresh_layouts(app);
            break;
        }
        case UI_EDIT_PASTE:
        case UI_EDIT_TERM_PASTE: {
            consume_oneshot_mods(app);
            bool term = (k->ui_id == UI_EDIT_TERM_PASTE) ||
                        (app->clip && app->clip->terminal_paste_mode);
            input_virt_send_combo(app, KEY_LEFTCTRL, term ? KEY_LEFTSHIFT : 0, KEY_V);
            break;
        }
        case UI_EDIT_UNDO:
        case UI_EDIT_REDO:
            consume_oneshot_mods(app);
            input_virt_send_combo(app, KEY_LEFTCTRL, 0,
                                  k->ui_id == UI_EDIT_UNDO ? KEY_Z : KEY_Y);
            break;
        case UI_EDIT_UP:
        case UI_EDIT_DOWN:
        case UI_EDIT_LEFT:
        case UI_EDIT_RIGHT:
        case UI_EDIT_HOME:
        case UI_EDIT_END:
        case UI_EDIT_WORD_L:
        case UI_EDIT_WORD_R:
        case UI_EDIT_BS: {
            static const struct { UiButtonId id; uint32_t key; bool ctrl; bool allow_sel; } nav_map[] = {
                {UI_EDIT_UP,     KEY_UP,        false, true},
                {UI_EDIT_DOWN,   KEY_DOWN,      false, true},
                {UI_EDIT_LEFT,   KEY_LEFT,      false, true},
                {UI_EDIT_RIGHT,  KEY_RIGHT,     false, true},
                {UI_EDIT_HOME,   KEY_HOME,      false, true},
                {UI_EDIT_END,    KEY_END,       false, true},
                {UI_EDIT_WORD_L, KEY_LEFT,      true,  true},
                {UI_EDIT_WORD_R, KEY_RIGHT,     true,  true},
                {UI_EDIT_BS,     KEY_BACKSPACE, false, false},
            };
            consume_oneshot_mods(app);
            for (size_t i = 0; i < sizeof(nav_map) / sizeof(nav_map[0]); i++) {
                if (nav_map[i].id == k->ui_id) {
                    uint32_t m1 = nav_map[i].ctrl ? KEY_LEFTCTRL : 0;
                    uint32_t m2 = (nav_map[i].allow_sel && ks->edit_select_mode) ? KEY_LEFTSHIFT : 0;
                    input_virt_send_combo(app, m1, m2, nav_map[i].key);
                    break;
                }
            }
            break;
        }
        case UI_TRACKPAD_TOGGLE:
            trackpad_set_visible(app, !trackpad_is_visible(app));
            keyboard_refresh_layouts(app);
            break;
        case UI_DOCK_TOGGLE:
            ks->docked = !ks->docked;
            apply_dock_mode(app);
            keyboard_refresh_layouts(app);
            break;
        case UI_COMBINE_TOGGLE:
            ks->combined = !ks->combined;
            keyboard_reposition_for_screen(app);
            break;
        case UI_OPACITY:
            ks->opacity_idx = (ks->opacity_idx + 1) % 5;
            ks->opacity = KBD_OPACITIES[ks->opacity_idx];
            keyboard_refresh_layouts(app);
            break;
        case UI_CLOSE:
            keyboard_set_visible(app, false);
            break;
        case UI_CLIP_PASTE_MODE:
            if (app->clip) {
                app->clip->terminal_paste_mode = !app->clip->terminal_paste_mode;
                keyboard_refresh_layouts(app);
            }
            break;
        case UI_CLIP_CLEAR:
            if (app->clip) {
                /* Keep pinned entries */
                int keep = 0;
                for (int i = 0; i < app->clip->count; i++) {
                    if (app->clip->items[i].pinned) {
                        app->clip->items[keep++] = app->clip->items[i];
                    }
                }
                app->clip->count = keep;
                keyboard_refresh_layouts(app);
            }
            break;
        default:
            if (k->ui_id >= UI_CLIP_CARD_BASE && k->ui_id < UI_CLIP_PIN_BASE) {
                int idx = k->ui_id - UI_CLIP_CARD_BASE;
                clipboard_paste_entry(app, idx);
                ks->show_clip = false;
                keyboard_refresh_layouts(app);
            } else if (k->ui_id >= UI_CLIP_PIN_BASE && k->ui_id < UI_CLIP_DEL_BASE) {
                int idx = k->ui_id - UI_CLIP_PIN_BASE;
                clipboard_toggle_pin(app, idx);
                keyboard_refresh_layouts(app);
            } else if (k->ui_id >= UI_CLIP_DEL_BASE) {
                int idx = k->ui_id - UI_CLIP_DEL_BASE;
                clipboard_delete(app, idx);
                keyboard_refresh_layouts(app);
            }
            break;
    }
    (void)half;
}

void keyboard_on_touch_down(AppState *app, bool is_right, TouchSlot *slot) {
    struct KeyboardState *ks = app->kbd;
    if (!ks || !ks->visible) return;
    KbdHalf *half = is_right ? &ks->right : &ks->left;

    int kidx = hit_test_half(half, slot->start_x, slot->start_y);
    slot->key_idx = kidx;
    if (kidx < 0) return;

    KbdKey *k = &half->keys[kidx];
    half->key_pressed[kidx] = true;

    if (k->type == ACT_UI) {
        if (k->ui_id == UI_DRAG) {
            half->dragging_y = true;
            half->drag_anchor_y = slot->start_y;
        }
        keyboard_render_half(app, is_right, kidx);
        return;
    }

    if (k->type == ACT_MOD) {
        if (!ks->mod_held[k->mod_idx] && !ks->mod_oneshot[k->mod_idx]) {
            input_virt_send_key(app, MOD_EVDEV[k->mod_idx], true);
        }
        ks->mod_held[k->mod_idx] = true;
        keyboard_refresh_layouts(app);
        return;
    }

    mark_active_mods_used(app);

    if (k->type == ACT_EVDEV || k->type == ACT_FIXED) {
        if (k->type == ACT_FIXED && k->evdev == KEY_CAPSLOCK) {
            ks->caps_lock = !ks->caps_lock;
            input_virt_tap_key(app, KEY_CAPSLOCK);
            keyboard_refresh_layouts(app);
            return;
        }
        /* Instant key press on touch_down for zero perceived latency */
        input_virt_send_key(app, k->evdev, true);
        if (k->repeatable) {
            app_schedule_repeat(app, k->evdev, true);
        }
    } else if (k->type == ACT_KEYSYM) {
        input_virt_tap_keysym(app, k->keysym);
        consume_oneshot_mods(app);
    } else if (k->type == ACT_COMBO) {
        consume_oneshot_mods(app);
        input_virt_send_combo(app, k->mod1, k->mod2, k->evdev);
    }

    keyboard_render_half(app, is_right, kidx);
}

void keyboard_on_touch_motion(AppState *app, bool is_right, TouchSlot *slot, double x, double y) {
    struct KeyboardState *ks = app->kbd;
    if (!ks || !ks->visible) return;
    KbdHalf *half = is_right ? &ks->right : &ks->left;

    if (half->dragging_y && slot->key_idx >= 0 &&
        half->keys[slot->key_idx].ui_id == UI_DRAG) {
        if (ks->docked) return;
        int sh = app->screen_h > 0 ? app->screen_h : 1200;
        int dy = (int)round(half->drag_anchor_y - y);
        if (dy != 0) {
            half->margin_bottom = clamp_k(half->margin_bottom + dy, 8, sh - half->height - 40);
            uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                              (is_right ? ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT
                                        : ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
            shm_surface_update_layout(&half->surf, anchor, half->width, half->height,
                                      0, is_right ? half->margin_side : 0,
                                      half->margin_bottom, is_right ? 0 : half->margin_side);
        }
        return;
    }

    if (slot->key_idx >= 0) {
        const KbdKey *k = &half->keys[slot->key_idx];
        if (!slot->swiped_up && k->swipe_keysym != XKB_KEY_NoSymbol && (slot->start_y - y) > 28.0) {
            slot->swiped_up = true;
            /* Cancel normal key and emit secondary symbol */
            input_virt_send_key(app, k->evdev, false);
            input_virt_tap_keysym(app, k->swipe_keysym);
        } else if (k->type == ACT_FIXED && k->evdev == KEY_SPACE) {
            /* Gboard-style spacebar horizontal swipe moves cursor left/right */
            double dx = x - slot->last_x;
            if (!slot->swiped_up && fabs(x - slot->start_x) > 16.0) {
                slot->swiped_up = true;
                app_schedule_repeat(app, 0, false);
                input_virt_send_key(app, KEY_SPACE, false);
                slot->swipe_accum_x = 0.0;
            }
            if (slot->swiped_up) {
                slot->swipe_accum_x += dx;
                while (slot->swipe_accum_x >= 18.0) {
                    input_virt_tap_key(app, KEY_RIGHT);
                    slot->swipe_accum_x -= 18.0;
                }
                while (slot->swipe_accum_x <= -18.0) {
                    input_virt_tap_key(app, KEY_LEFT);
                    slot->swipe_accum_x += 18.0;
                }
            }
        }
    }
}

void keyboard_on_touch_up(AppState *app, bool is_right, TouchSlot *slot) {
    struct KeyboardState *ks = app->kbd;
    if (!ks) return;
    KbdHalf *half = is_right ? &ks->right : &ks->left;

    int kidx = slot->key_idx;
    if (kidx < 0 || kidx >= half->key_count) return;

    half->key_pressed[kidx] = false;
    KbdKey *k = &half->keys[kidx];

    if (k->type == ACT_UI) {
        if (k->ui_id == UI_DRAG) {
            half->dragging_y = false;
        } else {
            handle_ui_click(app, half, k);
        }
        keyboard_render_half(app, is_right, kidx);
        return;
    }

    if (k->type == ACT_MOD) {
        ks->mod_held[k->mod_idx] = false;
        if (!slot->held_used) {
            uint64_t now = now_ms();
            if (k->mod_idx == MOD_SHIFT && (now - ks->last_shift_tap_ms) < 320 && ks->mod_oneshot[MOD_SHIFT]) {
                /* Double tap Shift -> toggle Caps Lock */
                ks->mod_oneshot[MOD_SHIFT] = false;
                input_virt_send_key(app, KEY_LEFTSHIFT, false);
                ks->caps_lock = !ks->caps_lock;
                input_virt_tap_key(app, KEY_CAPSLOCK);
            } else {
                ks->mod_oneshot[k->mod_idx] = !ks->mod_oneshot[k->mod_idx];
                if (!ks->mod_oneshot[k->mod_idx]) {
                    input_virt_send_key(app, MOD_EVDEV[k->mod_idx], false);
                }
                if (k->mod_idx == MOD_SHIFT) ks->last_shift_tap_ms = now;
            }
        } else {
            input_virt_send_key(app, MOD_EVDEV[k->mod_idx], false);
        }
        keyboard_refresh_layouts(app);
        return;
    }

    if (k->type == ACT_EVDEV || k->type == ACT_FIXED) {
        if (k->repeatable && app->repeat_code == k->evdev) {
            app_schedule_repeat(app, 0, false);
        }
        if (!slot->swiped_up) {
            input_virt_send_key(app, k->evdev, false);
        }
        consume_oneshot_mods(app);
    }

    keyboard_render_half(app, is_right, kidx);
}
