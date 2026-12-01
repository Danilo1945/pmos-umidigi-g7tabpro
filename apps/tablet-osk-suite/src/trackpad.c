#include "trackpad.h"
#include "bubble.h"
#include "input_virt.h"
#include "keyboard.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define TP_TOP_BAR 36
#define TP_BTN_BAR 50
#define TP_MIN_W   280
#define TP_MIN_H   210
#define TP_MAX_W   760
#define TP_MAX_H   540

static const double TP_OPACITIES[3] = {0.92, 0.78, 0.62};

static int clamp_tp(int v, int lo, int hi) {
    if (hi < lo) return lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

bool trackpad_init(AppState *app) {
    struct TrackpadState *tp = calloc(1, sizeof(*tp));
    if (!tp) return false;
    app->trackpad = tp;

    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;

    tp->width = app->is_portrait ? 420 : 460;
    tp->height = app->is_portrait ? 300 : 330;
    tp->pos_x = (sw - tp->width) / 2;
    tp->pos_y = clamp_tp((sh - tp->height) / 2 - 40, 36, sh - tp->height - 20);
    tp->opacity = TP_OPACITIES[0];
    tp->visible = false;

    shm_surface_init_deferred(&tp->surf, app, ROLE_TRACKPAD);
    return true;
}

void trackpad_destroy(AppState *app) {
    if (!app->trackpad) return;
    if (app->trackpad->drag_lock || app->trackpad->double_tap_drag) {
        input_virt_pointer_button(app, BTN_LEFT, false);
    }
    shm_surface_destroy(&app->trackpad->surf);
    free(app->trackpad);
    app->trackpad = NULL;
}

bool trackpad_is_visible(AppState *app) {
    return app->trackpad && app->trackpad->visible;
}

void trackpad_set_visible(AppState *app, bool visible) {
    struct TrackpadState *tp = app->trackpad;
    if (!tp) return;
    bool was_visible = tp->visible;
    if (!visible && (tp->drag_lock || tp->double_tap_drag)) {
        tp->drag_lock = false;
        tp->double_tap_drag = false;
        input_virt_pointer_button(app, BTN_LEFT, false);
    }
    if (visible && !was_visible && app->bubble) {
        struct BubbleState *bs = app->bubble;
        int sw = app->screen_w > 0 ? app->screen_w : 1920;
        int sh = app->screen_h > 0 ? app->screen_h : 1200;
        if (bs->edge == EDGE_RIGHT) {
            tp->pos_x = sw - tp->width - 28;
            tp->pos_y = clamp_tp(bs->dock_y - tp->height / 2, 36, sh - tp->height - 16);
        } else if (bs->edge == EDGE_LEFT) {
            tp->pos_x = 28;
            tp->pos_y = clamp_tp(bs->dock_y - tp->height / 2, 36, sh - tp->height - 16);
        } else if (bs->edge == EDGE_TOP) {
            tp->pos_x = clamp_tp(bs->dock_x - tp->width / 2, 12, sw - tp->width - 12);
            tp->pos_y = 44;
        } else {
            tp->pos_x = clamp_tp(bs->dock_x - tp->width / 2, 12, sw - tp->width - 12);
            tp->pos_y = sh - tp->height - 28;
        }
    }
    tp->visible = visible;
    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    shm_surface_set_visible(&tp->surf, visible, anchor,
                            tp->width, tp->height, tp->pos_y, 0, 0, tp->pos_x);
    if (visible) trackpad_render(app);
}

void trackpad_reposition_for_screen(AppState *app) {
    struct TrackpadState *tp = app->trackpad;
    if (!tp) return;
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;
    tp->width = clamp_tp(tp->width, TP_MIN_W, sw - 20);
    tp->height = clamp_tp(tp->height, TP_MIN_H, sh - 60);
    tp->pos_x = clamp_tp(tp->pos_x, 8, sw - tp->width - 8);
    tp->pos_y = clamp_tp(tp->pos_y, 34, sh - tp->height - 8);
    if (tp->visible) {
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        shm_surface_update_layout(&tp->surf, anchor, tp->width, tp->height,
                                  tp->pos_y, 0, 0, tp->pos_x);
        trackpad_render(app);
    }
}

void trackpad_render(AppState *app) {
    struct TrackpadState *tp = app->trackpad;
    if (!tp || !tp->visible) return;
    int idx = 0;
    cairo_t *cr = shm_surface_begin_draw(&tp->surf, &idx, false);
    if (!cr) return;

    int w = tp->width;
    int h = tp->height;
    double alpha = tp->opacity;

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    /* Outer panel */
    draw_rounded_rect(cr, 1, 1, w - 2, h - 2, 16);
    cairo_set_source_rgba(cr, 0.06, 0.09, 0.16, alpha);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.55);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    /* Top bar */
    draw_rounded_rect(cr, 2, 2, w - 4, TP_TOP_BAR, 14);
    cairo_set_source_rgba(cr, 0.11, 0.16, 0.25, alpha);
    cairo_fill(cr);

    draw_pango_text(cr, "≡ Trackpad Virtual", "Sans Bold 10",
                    12, 2, w - 220, TP_TOP_BAR,
                    0.45, 0.85, 0.99, 1.0, PANGO_ALIGN_LEFT);

    /* Top bar buttons: [+ Teclado], [Opacidad], [✕] */
    double kbd_x = w - 196;
    draw_rounded_rect(cr, kbd_x, 6, 90, 26, 7);
    cairo_set_source_rgba(cr, tp->active_btn == 5 ? 0.22 : 0.09,
                          tp->active_btn == 5 ? 0.74 : 0.34,
                          tp->active_btn == 5 ? 0.97 : 0.52, 0.85);
    cairo_fill(cr);
    draw_pango_text(cr, "+ Teclado", "Sans Bold 9", kbd_x, 6, 90, 26,
                    0.95, 0.98, 1.0, 1.0, PANGO_ALIGN_CENTER);

    double op_x = w - 100;
    draw_rounded_rect(cr, op_x, 6, 56, 26, 7);
    cairo_set_source_rgba(cr, 0.18, 0.24, 0.34, 0.90);
    cairo_fill(cr);
    char op_buf[16];
    snprintf(op_buf, sizeof(op_buf), "%d%%", (int)round(tp->opacity * 100.0));
    draw_pango_text(cr, op_buf, "Sans Bold 9", op_x, 6, 56, 26,
                    0.85, 0.90, 0.96, 1.0, PANGO_ALIGN_CENTER);

    double cls_x = w - 38;
    draw_rounded_rect(cr, cls_x, 6, 30, 26, 7);
    cairo_set_source_rgba(cr, 0.65, 0.18, 0.24, 0.85);
    cairo_fill(cr);
    draw_pango_text(cr, "✕", "Sans Bold 10", cls_x, 6, 30, 26,
                    1, 1, 1, 1, PANGO_ALIGN_CENTER);

    /* Touchpad surface area */
    int pad_y = TP_TOP_BAR + 6;
    int pad_h = h - TP_TOP_BAR - TP_BTN_BAR - 12;
    draw_rounded_rect(cr, 8, pad_y, w - 16, pad_h, 12);
    cairo_set_source_rgba(cr, 0.03, 0.05, 0.10, alpha * 0.88);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    draw_pango_text(cr, "1 dedo: mover / tap clic\n2 dedos: clic der / scroll",
                    "Sans 9", 16, pad_y, w - 32, pad_h,
                    0.55, 0.63, 0.74, 0.55, PANGO_ALIGN_CENTER);

    /* Resize grip triangle bottom-right of touch surface */
    cairo_set_source_rgba(cr, 0.35, 0.82, 0.99, 0.65);
    cairo_move_to(cr, w - 12, pad_y + pad_h - 16);
    cairo_line_to(cr, w - 12, pad_y + pad_h - 4);
    cairo_line_to(cr, w - 24, pad_y + pad_h - 4);
    cairo_close_path(cr);
    cairo_fill(cr);

    /* Bottom physical buttons */
    int by = h - TP_BTN_BAR + 2;
    int bh = TP_BTN_BAR - 8;
    double bw = (w - 28.0) / 4.0;
    const char *lbls[4] = {"Izq", "Medio", tp->drag_lock ? "Drag ON" : "Drag", "Der"};
    for (int i = 0; i < 4; i++) {
        double bx = 8 + i * (bw + 4.0);
        int btn_id = i + 1;
        bool active = (tp->active_btn == btn_id) || (i == 2 && tp->drag_lock);
        draw_rounded_rect(cr, bx, by, bw, bh, 9);
        if (i == 2 && tp->drag_lock) {
            cairo_set_source_rgba(cr, 0.92, 0.62, 0.12, 0.95);
        } else if (active) {
            cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.95);
        } else {
            cairo_set_source_rgba(cr, 0.14, 0.19, 0.29, alpha);
        }
        cairo_fill(cr);
        draw_pango_text(cr, lbls[i], "Sans Bold 10", bx, by, bw, bh,
                        active ? 0.04 : 0.90,
                        active ? 0.07 : 0.94,
                        active ? 0.12 : 0.98, 1.0, PANGO_ALIGN_CENTER);
    }

    cairo_destroy(cr);
    shm_surface_end_draw(&tp->surf, idx, 0, 0, 0, 0);
}

static int count_tp_surface_touches(AppState *app) {
    int c = 0;
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (app->touches[i].active && app->touches[i].role == ROLE_TRACKPAD &&
            app->touches[i].key_idx == 100) {
            c++;
        }
    }
    return c;
}

void trackpad_on_touch_down(AppState *app, TouchSlot *slot) {
    struct TrackpadState *tp = app->trackpad;
    if (!tp || !tp->visible) return;
    double x = slot->start_x, y = slot->start_y;
    int w = tp->width, h = tp->height;

    slot->key_idx = 0;

    /* Top bar hit test */
    if (y <= TP_TOP_BAR + 4) {
        if (x >= w - 38) {
            trackpad_set_visible(app, false);
            return;
        }
        if (x >= w - 100 && x < w - 40) {
            tp->opacity_idx = (tp->opacity_idx + 1) % 3;
            tp->opacity = TP_OPACITIES[tp->opacity_idx];
            trackpad_render(app);
            return;
        }
        if (x >= w - 196 && x < w - 104) {
            keyboard_set_visible(app, !keyboard_is_visible(app));
            return;
        }
        tp->dragging_window = true;
        tp->win_anchor_x = x;
        tp->win_anchor_y = y;
        slot->key_idx = 200;
        return;
    }

    /* Bottom buttons hit test */
    if (y >= h - TP_BTN_BAR) {
        double bw = (w - 28.0) / 4.0;
        int col = (int)((x - 8.0) / (bw + 4.0));
        col = clamp_tp(col, 0, 3);
        tp->active_btn = col + 1;
        slot->key_idx = 300 + col;
        if (col == 0) input_virt_pointer_button(app, BTN_LEFT, true);
        else if (col == 1) input_virt_pointer_button(app, BTN_MIDDLE, true);
        else if (col == 3) input_virt_pointer_button(app, BTN_RIGHT, true);
        else if (col == 2) {
            tp->drag_lock = !tp->drag_lock;
            input_virt_pointer_button(app, BTN_LEFT, tp->drag_lock);
        }
        trackpad_render(app);
        return;
    }

    /* Resize grip bottom-right of touchpad surface */
    int pad_bottom = h - TP_BTN_BAR - 6;
    if (x >= w - 36 && y >= pad_bottom - 32) {
        tp->resizing_window = true;
        tp->win_anchor_x = x;
        tp->win_anchor_y = y;
        slot->key_idx = 201;
        return;
    }

    /* Touchpad surface area */
    slot->key_idx = 100;
    int nf = count_tp_surface_touches(app);
    if (nf == 1) {
        tp->tp_moved = false;
        tp->tp_scroll_accum_x = 0;
        tp->tp_scroll_accum_y = 0;
        uint64_t dt = slot->down_ms - tp->last_tap_ms;
        if (dt > 0 && dt < 260 && !tp->drag_lock) {
            tp->double_tap_drag = true;
            input_virt_pointer_button(app, BTN_LEFT, true);
        }
    }
    tp->tp_finger_count = nf;
}

void trackpad_on_touch_motion(AppState *app, TouchSlot *slot, double x, double y) {
    struct TrackpadState *tp = app->trackpad;
    if (!tp || !tp->visible) return;

    if (slot->key_idx == 200 && tp->dragging_window) {
        int sw = app->screen_w > 0 ? app->screen_w : 1920;
        int sh = app->screen_h > 0 ? app->screen_h : 1200;
        tp->pos_x = clamp_tp(tp->pos_x + (int)round(x - tp->win_anchor_x), 4, sw - tp->width - 4);
        tp->pos_y = clamp_tp(tp->pos_y + (int)round(y - tp->win_anchor_y), 32, sh - tp->height - 4);
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        shm_surface_update_layout(&tp->surf, anchor, tp->width, tp->height,
                                  tp->pos_y, 0, 0, tp->pos_x);
        return;
    }

    if (slot->key_idx == 201 && tp->resizing_window) {
        int sw = app->screen_w > 0 ? app->screen_w : 1920;
        int sh = app->screen_h > 0 ? app->screen_h : 1200;
        int dx = (int)round(x - tp->win_anchor_x);
        int dy = (int)round(y - tp->win_anchor_y);
        tp->win_anchor_x = x;
        tp->win_anchor_y = y;
        tp->width = clamp_tp(tp->width + dx, TP_MIN_W, clamp_tp(sw - tp->pos_x - 8, TP_MIN_W, TP_MAX_W));
        tp->height = clamp_tp(tp->height + dy, TP_MIN_H, clamp_tp(sh - tp->pos_y - 8, TP_MIN_H, TP_MAX_H));
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        shm_surface_update_layout(&tp->surf, anchor, tp->width, tp->height,
                                  tp->pos_y, 0, 0, tp->pos_x);
        trackpad_render(app);
        return;
    }

    if (slot->key_idx == 100) {
        double dx = x - slot->last_x;
        double dy = y - slot->last_y;
        double dist_from_start = hypot(x - slot->start_x, y - slot->start_y);
        if (dist_from_start > 8.0) tp->tp_moved = true;

        int nf = count_tp_surface_touches(app);
        if (nf >= 2) {
            /* 2-finger smooth scroll (only process from primary slot to avoid 2x speed) */
            for (int i = 0; i < MAX_TOUCHES; i++) {
                if (app->touches[i].active && app->touches[i].role == ROLE_TRACKPAD &&
                    app->touches[i].key_idx == 100) {
                    if (&app->touches[i] == slot) {
                        input_virt_pointer_axis(app, -dx * 0.75, -dy * 0.75);
                    }
                    break;
                }
            }
        } else {
            double speed = hypot(dx, dy);
            double gain = 1.35 + fmin(2.6, speed * 0.085);
            input_virt_pointer_motion(app, dx * gain, dy * gain);
        }
    }
}

void trackpad_on_touch_up(AppState *app, TouchSlot *slot) {
    struct TrackpadState *tp = app->trackpad;
    if (!tp) return;

    if (slot->key_idx == 200) {
        tp->dragging_window = false;
        return;
    }
    if (slot->key_idx == 201) {
        tp->resizing_window = false;
        return;
    }
    if (slot->key_idx >= 300 && slot->key_idx <= 303) {
        int col = slot->key_idx - 300;
        if (col == 0 && !tp->drag_lock) input_virt_pointer_button(app, BTN_LEFT, false);
        else if (col == 1) input_virt_pointer_button(app, BTN_MIDDLE, false);
        else if (col == 3) input_virt_pointer_button(app, BTN_RIGHT, false);
        tp->active_btn = 0;
        trackpad_render(app);
        return;
    }

    if (slot->key_idx == 100) {
        uint64_t dt = now_ms() - slot->down_ms;
        if (tp->double_tap_drag) {
            tp->double_tap_drag = false;
            input_virt_pointer_button(app, BTN_LEFT, false);
        } else if (!tp->tp_moved && dt < 220) {
            if (tp->tp_finger_count >= 2) {
                input_virt_pointer_button(app, BTN_RIGHT, true);
                input_virt_pointer_button(app, BTN_RIGHT, false);
                tp->tp_finger_count = 0;
            } else {
                if (tp->drag_lock) {
                    tp->drag_lock = false;
                    input_virt_pointer_button(app, BTN_LEFT, false);
                    trackpad_render(app);
                } else {
                    input_virt_pointer_button(app, BTN_LEFT, true);
                    input_virt_pointer_button(app, BTN_LEFT, false);
                    tp->last_tap_ms = now_ms();
                }
            }
        }
    }
}
