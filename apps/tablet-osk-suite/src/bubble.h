#ifndef BUBBLE_H
#define BUBBLE_H

#include <stdbool.h>
#include "app.h"
#include "shm_render.h"

typedef enum {
    BUBBLE_HIDDEN_TAB = 0,
    BUBBLE_PEEK,
    BUBBLE_MENU_OPEN
} BubbleMode;

typedef enum {
    EDGE_RIGHT = 0,
    EDGE_LEFT,
    EDGE_TOP,
    EDGE_BOTTOM
} DockEdge;

struct BubbleState {
    ShmSurface surf;
    BubbleMode mode;
    DockEdge edge;

    /* Current surface position (top-left in screen coords) */
    int pos_x;
    int pos_y;

    /* Remembered center coordinate along docked edge */
    int dock_x;
    int dock_y;

    bool dragging;
    bool moved_far;
    double drag_anchor_x;
    double drag_anchor_y;
    int hover_sector; /* -1 none, 0 top, 1 right, 2 bottom, 3 left, 4 center */
};

bool bubble_init(AppState *app);
void bubble_destroy(AppState *app);
void bubble_render(AppState *app);
void bubble_collapse_to_tab(AppState *app);
void bubble_reposition_for_screen(AppState *app);
bool bubble_hit_screen_point(AppState *app, double px, double py, int margin);
bool bubble_is_interacting(AppState *app);
void bubble_raise(AppState *app, bool open_menu);

void bubble_on_touch_down(AppState *app, TouchSlot *slot);
void bubble_on_touch_motion(AppState *app, TouchSlot *slot, double x, double y);
void bubble_on_touch_up(AppState *app, TouchSlot *slot);

#endif
