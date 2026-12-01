#ifndef VIRT_KBD_H
#define VIRT_KBD_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

struct zwp_virtual_keyboard_manager_v1;
struct zwp_virtual_keyboard_v1;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

typedef struct {
    struct zwp_virtual_keyboard_v1 *vkbd;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *keymap;
    struct xkb_state *xkb_state;
    int uinput_fd;
} VirtKbd;

bool virt_kbd_init(VirtKbd *vk,
                   struct zwp_virtual_keyboard_manager_v1 *mgr,
                   struct wl_seat *seat);
void virt_kbd_destroy(VirtKbd *vk);

void virt_kbd_send_back(VirtKbd *vk, struct wl_display *dpy);
void virt_kbd_send_esc(VirtKbd *vk, struct wl_display *dpy);
void virt_kbd_send_super(VirtKbd *vk, struct wl_display *dpy);
void virt_kbd_send_switch_app(VirtKbd *vk, struct wl_display *dpy, bool reverse);

#endif
