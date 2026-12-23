#ifndef TABLET_OSK_APP_H
#define TABLET_OSK_APP_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "wlr-data-control-unstable-v1-client-protocol.h"

#define MAX_TOUCHES 16
#define MAX_LAYOUTS 8

typedef enum {
    ROLE_NONE = 0,
    ROLE_BUBBLE,
    ROLE_TRACKPAD,
    ROLE_KBD_LEFT,
    ROLE_KBD_RIGHT,
    ROLE_GAMEPAD,
    ROLE_DOCK_SPACER
} SurfaceRole;

typedef struct {
    bool active;
    int32_t id;
    SurfaceRole role;
    double start_x;
    double start_y;
    double last_x;
    double last_y;
    uint64_t down_ms;
    int key_idx;        /* key index in keyboard half, or -1 */
    bool swiped_up;     /* secondary symbol triggered */
    bool held_used;     /* used as modifier chord */
    double swipe_accum_x; /* horizontal gesture accumulator (e.g. spacebar cursor) */
} TouchSlot;

typedef struct AppState AppState;

uint64_t now_ms(void);
void app_schedule_repeat(AppState *app, uint32_t evdev_code, bool active);
void app_schedule_bubble_hide(AppState *app, int delay_ms);
void app_cancel_bubble_hide(AppState *app);
void app_schedule_overlay_raise(AppState *app, int delay_ms);
void app_toggle_squeekboard(AppState *app);
void app_request_render(AppState *app, SurfaceRole role);
void app_on_surface_configured(AppState *app, SurfaceRole role);

struct AppState {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_touch *touch;
    struct wl_pointer *pointer;
    struct wl_output *output;

    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;
    struct zwlr_virtual_pointer_manager_v1 *vptr_mgr;
    struct zwlr_data_control_manager_v1 *data_ctrl_mgr;

    /* Screen logical dimensions */
    int mode_w;
    int mode_h;
    int32_t output_transform;
    int32_t output_scale;
    int screen_w;
    int screen_h;
    bool is_portrait;

    /* Pointer fallback (mouse testing on desktop) */
    SurfaceRole ptr_focus_role;
    double ptr_x;
    double ptr_y;
    bool ptr_down;

    TouchSlot touches[MAX_TOUCHES];

    int repeat_tfd;
    uint32_t repeat_code;
    bool repeat_active;

    int bubble_tfd;
    int raise_tfd;
    int raise_stage;
    uint64_t last_raise_ms;
    uint64_t last_own_touch_ms;
    bool running;
    bool squeekboard_off;

    /* Sub-modules opaque pointers */
    struct InputVirt *input;
    struct ClipboardState *clip;
    struct BubbleState *bubble;
    struct TrackpadState *trackpad;
    struct KeyboardState *kbd;
    struct GamepadState *gamepad;
    struct LongPressState *longpress;
};

#endif
