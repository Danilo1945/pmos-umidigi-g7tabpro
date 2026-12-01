#ifndef TRACKPAD_H
#define TRACKPAD_H

#include <stdbool.h>
#include "app.h"
#include "shm_render.h"

struct TrackpadState {
    ShmSurface surf;
    bool visible;
    int pos_x;
    int pos_y;
    int width;
    int height;

    double opacity;
    int opacity_idx;

    bool dragging_window;
    bool resizing_window;
    double win_anchor_x;
    double win_anchor_y;

    bool drag_lock;
    bool double_tap_drag;
    uint64_t last_tap_ms;

    int active_btn; /* 0=none, 1=left, 2=mid, 3=right, 4=drag_lock, 5=+kbd, 6=opacity, 7=close */
    int tp_finger_count;
    bool tp_moved;
    double tp_scroll_accum_x;
    double tp_scroll_accum_y;
};

bool trackpad_init(AppState *app);
void trackpad_destroy(AppState *app);
void trackpad_set_visible(AppState *app, bool visible);
bool trackpad_is_visible(AppState *app);
void trackpad_render(AppState *app);
void trackpad_reposition_for_screen(AppState *app);

void trackpad_on_touch_down(AppState *app, TouchSlot *slot);
void trackpad_on_touch_motion(AppState *app, TouchSlot *slot, double x, double y);
void trackpad_on_touch_up(AppState *app, TouchSlot *slot);

#endif
