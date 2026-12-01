#ifndef GAMEPAD_H
#define GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>
#include "app.h"
#include "shm_render.h"

#define GP_MAX_WIDGETS  24
#define GP_MAX_PROFILES 3

typedef enum {
    GP_BUTTON = 0,
    GP_STICK,
    GP_DPAD,
    GP_LOOK_PAD
} GpWidgetType;

typedef enum {
    GP_ACT_UINPUT_BTN = 0,
    GP_ACT_KEY,
    GP_ACT_MOUSE_BTN,
    GP_ACT_STICK_UINPUT,
    GP_ACT_STICK_WASD,
    GP_ACT_STICK_ARROWS,
    GP_ACT_DPAD_HAT,
    GP_ACT_DPAD_ARROWS,
    GP_ACT_LOOK_PAD
} GpActionType;

typedef struct {
    bool active;
    GpWidgetType type;
    GpActionType action;
    uint32_t code;       /* evdev key/btn or uinput btn */
    double x, y;         /* top-left in screen coords */
    double size;         /* width & height */
    bool is_toggle;
    bool toggled_on;
    bool pressed;
    uint8_t color_id;    /* 0=neutral, 1=sky, 2=rose, 3=emerald, 4=amber */
    char label[20];

    /* Runtime state for stick / dpad */
    double knob_dx;
    double knob_dy;
    int dir_mask;        /* bitmask: 1=up, 2=down, 4=left, 8=right */
} GpWidget;

typedef struct {
    char name[24];
    GpWidget widgets[GP_MAX_WIDGETS];
    int count;
} GpProfile;

struct GamepadState {
    ShmSurface surf;
    bool visible;
    bool edit_mode;
    int selected_idx;

    GpProfile profiles[GP_MAX_PROFILES];
    int current_profile;

    double opacity;
    int opacity_idx;

    bool dragging_widget;
    double drag_off_x;
    double drag_off_y;
    bool drag_moved;

    uint16_t key_refcount[256];
    uint16_t btn_refcount[32];
};

bool gamepad_init(AppState *app);
void gamepad_destroy(AppState *app);
void gamepad_set_visible(AppState *app, bool visible);
bool gamepad_is_visible(AppState *app);
void gamepad_render(AppState *app, int dirty_widget_idx);
void gamepad_reposition_for_screen(AppState *app);

void gamepad_on_touch_down(AppState *app, TouchSlot *slot);
void gamepad_on_touch_motion(AppState *app, TouchSlot *slot, double x, double y);
void gamepad_on_touch_up(AppState *app, TouchSlot *slot);
void gamepad_release_all(AppState *app);

/* Testable helpers */
void gamepad_stick_to_dirs(double nx, double ny, double deadzone,
                           bool *up, bool *down, bool *left, bool *right);
bool gamepad_save_profiles(const struct GamepadState *gp, const char *path);
bool gamepad_load_profiles(struct GamepadState *gp, const char *path);

#endif
