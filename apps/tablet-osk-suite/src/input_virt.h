#ifndef INPUT_VIRT_H
#define INPUT_VIRT_H

#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#include "app.h"

typedef struct {
    char layout[32];
    char variant[32];
    char short_label[8];
} LayoutEntry;

struct InputVirt {
    struct zwp_virtual_keyboard_v1 *vkbd;
    struct zwlr_virtual_pointer_v1 *vptr;

    struct xkb_context *xkb_ctx;
    struct xkb_keymap *keymap;
    struct xkb_state *xkb_state;

    LayoutEntry layouts[MAX_LAYOUTS];
    int layout_count;
    int current_layout;

    int uinput_gp_fd;
    bool uinput_gp_ready;
    char uinput_ev_path[64];
};

bool input_virt_init(AppState *app);
void input_virt_destroy(AppState *app);

void input_virt_sync_system_layouts(AppState *app);
bool input_virt_set_layout(AppState *app, int idx);
void input_virt_cycle_layout(AppState *app);
const char *input_virt_current_short(AppState *app);

void input_virt_resolve_label(AppState *app, uint32_t evdev_code,
                              bool shift, bool altgr,
                              char *out, size_t cap);

void input_virt_send_key(AppState *app, uint32_t evdev_code, bool pressed);
void input_virt_tap_key(AppState *app, uint32_t evdev_code);
void input_virt_send_combo(AppState *app, uint32_t mod1, uint32_t mod2, uint32_t key);
void input_virt_tap_keysym(AppState *app, xkb_keysym_t sym);

void input_virt_pointer_motion(AppState *app, double dx, double dy);
void input_virt_pointer_motion_abs(AppState *app, uint32_t x, uint32_t y, uint32_t x_ext, uint32_t y_ext);
void input_virt_pointer_button(AppState *app, uint32_t linux_btn, bool pressed);
void input_virt_pointer_axis(AppState *app, double dx, double dy);

bool input_virt_gamepad_init(AppState *app);
void input_virt_gamepad_destroy(AppState *app);
void input_virt_gamepad_axis(AppState *app, int32_t lx, int32_t ly, int32_t rx, int32_t ry);
void input_virt_gamepad_hat(AppState *app, int32_t hx, int32_t hy);
void input_virt_gamepad_btn(AppState *app, uint16_t linux_btn, bool pressed);

#endif
