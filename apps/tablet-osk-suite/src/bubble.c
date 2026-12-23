#include "bubble.h"
#include "gamepad.h"
#include "keyboard.h"
#include "trackpad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define TAB_THICK 18
#define TAB_LEN   60
#define PEEK_SIZE 60
#define MENU_SIZE 240
#define EDGE_PAD  10

static int clampi(int v, int lo, int hi) {
    if (hi < lo) return lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

static void compute_geometry(AppState *app, BubbleMode mode,
                             int *out_x, int *out_y, int *out_w, int *out_h) {
    struct BubbleState *bs = app->bubble;
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;

    if (mode == BUBBLE_HIDDEN_TAB) {
        if (bs->edge == EDGE_LEFT) {
            *out_w = TAB_THICK; *out_h = TAB_LEN;
            *out_x = 0;
            *out_y = clampi(bs->dock_y - TAB_LEN / 2, 36, sh - TAB_LEN - 12);
        } else if (bs->edge == EDGE_RIGHT) {
            *out_w = TAB_THICK; *out_h = TAB_LEN;
            *out_x = sw - TAB_THICK;
            *out_y = clampi(bs->dock_y - TAB_LEN / 2, 36, sh - TAB_LEN - 12);
        } else if (bs->edge == EDGE_TOP) {
            *out_w = TAB_LEN; *out_h = TAB_THICK;
            *out_x = clampi(bs->dock_x - TAB_LEN / 2, 12, sw - TAB_LEN - 12);
            *out_y = 0;
        } else {
            *out_w = TAB_LEN; *out_h = TAB_THICK;
            *out_x = clampi(bs->dock_x - TAB_LEN / 2, 12, sw - TAB_LEN - 12);
            *out_y = sh - TAB_THICK;
        }
    } else if (mode == BUBBLE_PEEK) {
        *out_w = PEEK_SIZE; *out_h = PEEK_SIZE;
        if (bs->dragging) {
            *out_x = clampi(bs->pos_x, 0, sw - PEEK_SIZE);
            *out_y = clampi(bs->pos_y, 0, sh - PEEK_SIZE);
        } else if (bs->edge == EDGE_LEFT) {
            *out_x = EDGE_PAD;
            *out_y = clampi(bs->dock_y - PEEK_SIZE / 2, 36, sh - PEEK_SIZE - 12);
        } else if (bs->edge == EDGE_RIGHT) {
            *out_x = sw - PEEK_SIZE - EDGE_PAD;
            *out_y = clampi(bs->dock_y - PEEK_SIZE / 2, 36, sh - PEEK_SIZE - 12);
        } else if (bs->edge == EDGE_TOP) {
            *out_x = clampi(bs->dock_x - PEEK_SIZE / 2, 12, sw - PEEK_SIZE - 12);
            *out_y = 38;
        } else {
            *out_x = clampi(bs->dock_x - PEEK_SIZE / 2, 12, sw - PEEK_SIZE - 12);
            *out_y = sh - PEEK_SIZE - EDGE_PAD;
        }
    } else {
        *out_w = MENU_SIZE; *out_h = MENU_SIZE;
        int cx = bs->dock_x;
        int cy = bs->dock_y;
        if (bs->edge == EDGE_LEFT) cx = EDGE_PAD + PEEK_SIZE / 2 + 65;
        else if (bs->edge == EDGE_RIGHT) cx = sw - EDGE_PAD - PEEK_SIZE / 2 - 65;
        else if (bs->edge == EDGE_TOP) cy = 38 + PEEK_SIZE / 2 + 65;
        else cy = sh - EDGE_PAD - PEEK_SIZE / 2 - 65;

        *out_x = clampi(cx - MENU_SIZE / 2, 8, sw - MENU_SIZE - 8);
        *out_y = clampi(cy - MENU_SIZE / 2, 32, sh - MENU_SIZE - 8);
    }
}

static void apply_bubble_layout(AppState *app) {
    struct BubbleState *bs = app->bubble;
    int x, y, w, h;
    compute_geometry(app, bs->mode, &x, &y, &w, &h);
    bs->pos_x = x;
    bs->pos_y = y;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    if (bs->mode == BUBBLE_MENU_OPEN) {
        shm_surface_set_input_circle(&bs->surf, MENU_SIZE / 2, MENU_SIZE / 2, 114);
    } else {
        shm_surface_clear_input_region(&bs->surf);
    }
    shm_surface_update_layout(&bs->surf, anchor, w, h, y, 0, 0, x);
}

bool bubble_init(AppState *app) {
    struct BubbleState *bs = calloc(1, sizeof(*bs));
    if (!bs) return false;
    app->bubble = bs;

    bs->mode = BUBBLE_HIDDEN_TAB;
    bs->edge = EDGE_RIGHT;
    bs->dock_x = (app->screen_w > 0 ? app->screen_w : 1920) - 40;
    bs->dock_y = (app->screen_h > 0 ? app->screen_h : 1200) / 2;
    bs->hover_sector = -1;

    int x, y, w, h;
    compute_geometry(app, bs->mode, &x, &y, &w, &h);
    bs->pos_x = x;
    bs->pos_y = y;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    if (!shm_surface_init(&bs->surf, app, ROLE_BUBBLE, anchor, w, h, y, 0, 0, x)) {
        return false;
    }
    bubble_render(app);
    return true;
}

void bubble_destroy(AppState *app) {
    if (!app->bubble) return;
    shm_surface_destroy(&app->bubble->surf);
    free(app->bubble);
    app->bubble = NULL;
}

void bubble_collapse_to_tab(AppState *app) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return;
    bs->mode = BUBBLE_HIDDEN_TAB;
    bs->dragging = false;
    bs->hover_sector = -1;
    app_cancel_bubble_hide(app);
    apply_bubble_layout(app);
    bubble_render(app);
}

void bubble_reposition_for_screen(AppState *app) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return;
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;
    bs->dock_x = clampi(bs->dock_x, 30, sw - 30);
    bs->dock_y = clampi(bs->dock_y, 50, sh - 30);
    apply_bubble_layout(app);
    bubble_render(app);
}

bool bubble_hit_screen_point(AppState *app, double px, double py, int margin) {
    struct BubbleState *bs = app->bubble;
    if (!bs || !bs->surf.visible) return false;
    int w = bs->surf.width > 0 ? bs->surf.width : PEEK_SIZE;
    int h = bs->surf.height > 0 ? bs->surf.height : PEEK_SIZE;
    return (px >= (double)(bs->pos_x - margin) &&
            px <= (double)(bs->pos_x + w + margin) &&
            py >= (double)(bs->pos_y - margin) &&
            py <= (double)(bs->pos_y + h + margin));
}

bool bubble_is_interacting(AppState *app) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return false;
    return bs->dragging || bs->mode == BUBBLE_MENU_OPEN;
}

void bubble_raise(AppState *app, bool open_menu) {
    struct BubbleState *bs = app->bubble;
    if (!bs || !bs->surf.visible) return;
    if (bs->dragging) return;
    if (open_menu) {
        app_cancel_bubble_hide(app);
        bs->mode = BUBBLE_MENU_OPEN;
        bs->hover_sector = -1;
        int x, y, w, h;
        compute_geometry(app, bs->mode, &x, &y, &w, &h);
        bs->pos_x = x;
        bs->pos_y = y;
        bs->surf.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        bs->surf.width = w;
        bs->surf.height = h;
        bs->surf.margin_top = y;
        bs->surf.margin_right = 0;
        bs->surf.margin_bottom = 0;
        bs->surf.margin_left = x;
    }
    shm_surface_raise(&bs->surf);
    if (bs->mode == BUBBLE_MENU_OPEN) {
        shm_surface_set_input_circle(&bs->surf, MENU_SIZE / 2, MENU_SIZE / 2, 114);
    } else {
        shm_surface_clear_input_region(&bs->surf);
    }
    if (bs->surf.wl_surface) {
        wl_surface_commit(bs->surf.wl_surface);
    }
}

static void draw_sector(cairo_t *cr, double cx, double cy, double r_in, double r_out,
                        double a1_deg, double a2_deg,
                        double r, double g, double b, double a,
                        bool highlighted) {
    const double deg = M_PI / 180.0;
    double a1 = a1_deg * deg;
    double a2 = a2_deg * deg;
    double mult = highlighted ? 1.25 : 1.0;

    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r_out, a1, a2);
    cairo_arc_negative(cr, cx, cy, r_in, a2, a1);
    cairo_close_path(cr);

    cairo_set_source_rgba(cr, fmin(1.0, r * mult), fmin(1.0, g * mult), fmin(1.0, b * mult), a);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.05, 0.08, 0.14, 0.92);
    cairo_set_line_width(cr, 2.5);
    cairo_stroke(cr);
    cairo_new_path(cr);
}

void bubble_render(AppState *app) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return;
    int idx = 0;
    cairo_t *cr = shm_surface_begin_draw(&bs->surf, &idx, false);
    if (!cr) return;

    int w = bs->surf.width;
    int h = bs->surf.height;

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    if (bs->mode == BUBBLE_HIDDEN_TAB) {
        /* Slim discreet translucent edge handle */
        draw_rounded_rect(cr, 1, 1, w - 2, h - 2, 7);
        cairo_set_source_rgba(cr, 0.07, 0.11, 0.19, 0.58);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.55);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);

        /* Inner grip pill */
        cairo_set_source_rgba(cr, 0.35, 0.82, 0.99, 0.80);
        if (w < h) {
            draw_rounded_rect(cr, w * 0.5 - 2.0, h * 0.28, 4.0, h * 0.44, 2.0);
        } else {
            draw_rounded_rect(cr, w * 0.28, h * 0.5 - 2.0, w * 0.44, 4.0, 2.0);
        }
        cairo_fill(cr);
    } else if (bs->mode == BUBBLE_PEEK) {
        draw_rounded_rect(cr, 2, 2, w - 4, h - 4, 16);
        cairo_set_source_rgba(cr, 0.07, 0.11, 0.19, 0.94);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.90);
        cairo_set_line_width(cr, 2.2);
        cairo_stroke(cr);

        draw_pango_text(cr, "⌨ 🖱", "Sans Bold 12", 0, 6, w, 26,
                        0.35, 0.82, 0.99, 1.0, PANGO_ALIGN_CENTER);
        draw_pango_text(cr, "MENÚ", "Sans Bold 9", 0, 32, w, 20,
                        0.88, 0.93, 0.98, 0.92, PANGO_ALIGN_CENTER);
    } else {
        double cx = w * 0.5;
        double cy = h * 0.5;

        /* Outer ring shadow */
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, 112, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0.05, 0.08, 0.14, 0.88);
        cairo_fill(cr);
        cairo_new_path(cr);

        /* 5 radial sectors (72 deg each, starting at -126 deg so sector 0 is centered at top -90 deg) */
        const double r_s[5] = {0.02, 0.08, 0.48, 0.20, 0.05};
        const double g_s[5] = {0.52, 0.62, 0.24, 0.26, 0.58};
        const double b_s[5] = {0.78, 0.34, 0.78, 0.35, 0.53};
        for (int i = 0; i < 5; i++) {
            double a1 = -126.0 + i * 72.0;
            double a2 = a1 + 72.0;
            draw_sector(cr, cx, cy, 36, 108, a1, a2, r_s[i], g_s[i], b_s[i], 0.95, bs->hover_sector == i);
        }

        const char *lbls[5] = {
            "⌨\nTeclado",
            "🎮\nJuego",
            "⚡\nAmbos",
            app->squeekboard_off ? "Squeek:\nOFF" : "Squeek:\nON",
            "🖱\nRatón"
        };
        for (int i = 0; i < 5; i++) {
            double mid = (-90.0 + i * 72.0) * (M_PI / 180.0);
            double lx = cx + 73.0 * cos(mid);
            double ly = cy + 73.0 * sin(mid);
            draw_pango_text(cr, lbls[i], (i == 3) ? "Sans Bold 8" : "Sans Bold 9",
                            lx - 34, ly - 18, 68, 36, 1, 1, 1, 1, PANGO_ALIGN_CENTER);
        }

        /* Center close button */
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, 33, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0.07, 0.11, 0.19, 0.98);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.95);
        cairo_set_line_width(cr, 2.5);
        cairo_stroke(cr);
        cairo_new_path(cr);

        draw_pango_text(cr, "✕", "Sans Bold 14", cx - 24, cy - 16, 48, 32,
                        0.35, 0.82, 0.99, 1.0, PANGO_ALIGN_CENTER);
    }

    cairo_destroy(cr);
    shm_surface_end_draw(&bs->surf, idx, 0, 0, 0, 0);
}

static int radial_hit_test(double x, double y) {
    double dx = x - (MENU_SIZE * 0.5);
    double dy = y - (MENU_SIZE * 0.5);
    double dist = hypot(dx, dy);
    if (dist <= 35.0) return 5;  /* center close */
    if (dist > 114.0) return -1;
    double ang = atan2(dy, dx) * (180.0 / M_PI);
    double rel = fmod(ang + 126.0 + 360.0, 360.0);
    int sec = (int)(rel / 72.0);
    if (sec < 0) sec = 0;
    if (sec > 4) sec = 4;
    return sec;
}

static void snap_to_nearest_edge(AppState *app) {
    struct BubbleState *bs = app->bubble;
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;

    int cx = bs->pos_x + PEEK_SIZE / 2;
    int cy = bs->pos_y + PEEK_SIZE / 2;
    bs->dock_x = cx;
    bs->dock_y = cy;

    int dl = cx;
    int dr = sw - cx;
    int dt = cy;
    int db = sh - cy;
    int m = dl;
    bs->edge = EDGE_LEFT;
    if (dr < m) { m = dr; bs->edge = EDGE_RIGHT; }
    if (dt < m) { m = dt; bs->edge = EDGE_TOP; }
    if (db < m) { bs->edge = EDGE_BOTTOM; }
}

void bubble_on_touch_down(AppState *app, TouchSlot *slot) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return;
    app_cancel_bubble_hide(app);

    if (bs->mode == BUBBLE_MENU_OPEN) {
        bs->hover_sector = radial_hit_test(slot->start_x, slot->start_y);
        bubble_render(app);
        return;
    }

    bs->dragging = false;
    bs->moved_far = false;
    bs->drag_anchor_x = slot->start_x;
    bs->drag_anchor_y = slot->start_y;
}

void bubble_on_touch_motion(AppState *app, TouchSlot *slot, double x, double y) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return;

    if (bs->mode == BUBBLE_MENU_OPEN) {
        int sec = radial_hit_test(x, y);
        if (sec != bs->hover_sector) {
            bs->hover_sector = sec;
            bubble_render(app);
        }
        return;
    }

    double dx = x - bs->drag_anchor_x;
    double dy = y - bs->drag_anchor_y;
    if (!bs->moved_far && hypot(dx, dy) > 8.0) {
        bs->moved_far = true;
        bs->dragging = true;
        if (bs->mode == BUBBLE_HIDDEN_TAB) {
            bs->mode = BUBBLE_PEEK;
            /* Keep anchor centered inside peek bubble */
            bs->drag_anchor_x = PEEK_SIZE * 0.5;
            bs->drag_anchor_y = PEEK_SIZE * 0.5;
            bs->pos_x = clampi(bs->pos_x + (int)dx - PEEK_SIZE / 2, 0, app->screen_w - PEEK_SIZE);
            bs->pos_y = clampi(bs->pos_y + (int)dy - PEEK_SIZE / 2, 0, app->screen_h - PEEK_SIZE);
            apply_bubble_layout(app);
            bubble_render(app);
            return;
        }
    }

    if (bs->dragging) {
        int sw = app->screen_w > 0 ? app->screen_w : 1920;
        int sh = app->screen_h > 0 ? app->screen_h : 1200;
        bs->pos_x = clampi(bs->pos_x + (int)round(dx), 0, sw - PEEK_SIZE);
        bs->pos_y = clampi(bs->pos_y + (int)round(dy), 0, sh - PEEK_SIZE);
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        shm_surface_update_layout(&bs->surf, anchor, PEEK_SIZE, PEEK_SIZE,
                                  bs->pos_y, 0, 0, bs->pos_x);
        bubble_render(app);
    }
}

void bubble_on_touch_up(AppState *app, TouchSlot *slot) {
    struct BubbleState *bs = app->bubble;
    if (!bs) return;

    if (bs->mode == BUBBLE_MENU_OPEN) {
        int sec = radial_hit_test(slot->last_x, slot->last_y);
        bs->hover_sector = -1;
        if (sec == 0) {
            keyboard_set_visible(app, !keyboard_is_visible(app));
            bubble_collapse_to_tab(app);
        } else if (sec == 1) {
            gamepad_set_visible(app, !gamepad_is_visible(app));
            bubble_collapse_to_tab(app);
        } else if (sec == 4) {
            trackpad_set_visible(app, !trackpad_is_visible(app));
            bubble_collapse_to_tab(app);
        } else if (sec == 2) {
            bool both_open = keyboard_is_visible(app) && trackpad_is_visible(app);
            keyboard_set_visible(app, !both_open);
            trackpad_set_visible(app, !both_open);
            bubble_collapse_to_tab(app);
        } else if (sec == 3) {
            app_toggle_squeekboard(app);
            bubble_render(app);
        } else {
            bubble_collapse_to_tab(app);
        }
        return;
    }

    if (bs->moved_far) {
        bs->dragging = false;
        bs->moved_far = false;
        snap_to_nearest_edge(app);
        bs->mode = BUBBLE_PEEK;
        apply_bubble_layout(app);
        bubble_render(app);
        app_schedule_bubble_hide(app, 1400);
        return;
    }

    /* Quick tap */
    if (bs->mode == BUBBLE_HIDDEN_TAB) {
        bs->mode = BUBBLE_PEEK;
        apply_bubble_layout(app);
        bubble_render(app);
        app_schedule_bubble_hide(app, 3200);
    } else if (bs->mode == BUBBLE_PEEK) {
        bs->mode = BUBBLE_MENU_OPEN;
        apply_bubble_layout(app);
        bubble_render(app);
    }
}
