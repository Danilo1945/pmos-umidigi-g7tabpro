#include "virt_kbd.h"

#include "virtual-keyboard-unstable-v1-client-protocol.h"

#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL));
}

static bool upload_keymap(struct zwp_virtual_keyboard_v1 *vkbd, struct xkb_keymap *keymap) {
    if (!vkbd || !keymap) return false;
    char *str = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!str) return false;

    size_t size = strlen(str) + 1;
    int fd = memfd_create("tablet-gestures-keymap", MFD_CLOEXEC);
    if (fd < 0) {
        char path[] = "/dev/shm/tablet-gest-km-XXXXXX";
        fd = mkstemp(path);
        if (fd >= 0) unlink(path);
    }
    if (fd < 0) {
        free(str);
        return false;
    }

    size_t written = 0;
    while (written < size) {
        ssize_t n = write(fd, str + written, size - written);
        if (n <= 0) {
            close(fd);
            free(str);
            return false;
        }
        written += (size_t)n;
    }
    free(str);

    if (lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return false;
    }

    zwp_virtual_keyboard_v1_keymap(vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)size);
    close(fd);
    return true;
}

bool virt_kbd_init(VirtKbd *vk,
                   struct zwp_virtual_keyboard_manager_v1 *mgr,
                   struct wl_seat *seat) {
    memset(vk, 0, sizeof(*vk));
    if (!mgr || !seat) return false;

    vk->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!vk->xkb_ctx) return false;

    struct xkb_rule_names names = {
        .rules = "evdev",
        .model = "pc105",
        .layout = "us",
        .variant = "",
        .options = "",
    };
    vk->keymap = xkb_keymap_new_from_names(vk->xkb_ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!vk->keymap) return false;

    vk->xkb_state = xkb_state_new(vk->keymap);
    if (!vk->xkb_state) return false;

    vk->vkbd = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(mgr, seat);
    if (!vk->vkbd) return false;

    if (!upload_keymap(vk->vkbd, vk->keymap)) return false;
    return true;
}

void virt_kbd_destroy(VirtKbd *vk) {
    if (!vk) return;
    if (vk->vkbd) zwp_virtual_keyboard_v1_destroy(vk->vkbd);
    if (vk->xkb_state) xkb_state_unref(vk->xkb_state);
    if (vk->keymap) xkb_keymap_unref(vk->keymap);
    if (vk->xkb_ctx) xkb_context_unref(vk->xkb_ctx);
    memset(vk, 0, sizeof(*vk));
}

static void sync_mods(VirtKbd *vk) {
    xkb_mod_mask_t dep = xkb_state_serialize_mods(vk->xkb_state, XKB_STATE_MODS_DEPRESSED);
    xkb_mod_mask_t lat = xkb_state_serialize_mods(vk->xkb_state, XKB_STATE_MODS_LATCHED);
    xkb_mod_mask_t lck = xkb_state_serialize_mods(vk->xkb_state, XKB_STATE_MODS_LOCKED);
    xkb_layout_index_t grp = xkb_state_serialize_layout(vk->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    zwp_virtual_keyboard_v1_modifiers(vk->vkbd, dep, lat, lck, grp);
}

static void send_key(VirtKbd *vk, struct wl_display *dpy, uint32_t code, bool pressed) {
    if (!vk || !vk->vkbd) return;
    uint32_t t = now_ms();
    uint32_t st = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    zwp_virtual_keyboard_v1_key(vk->vkbd, t, code, st);

    if (vk->xkb_state) {
        enum xkb_state_component comp = xkb_state_update_key(
            vk->xkb_state, (xkb_keycode_t)(code + 8),
            pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
        if (comp & (XKB_STATE_MODS_DEPRESSED | XKB_STATE_MODS_LATCHED |
                    XKB_STATE_MODS_LOCKED | XKB_STATE_LAYOUT_EFFECTIVE)) {
            sync_mods(vk);
        }
    }
    if (dpy) wl_display_flush(dpy);
}

void virt_kbd_send_back(VirtKbd *vk, struct wl_display *dpy) {
    send_key(vk, dpy, KEY_LEFTALT, true);
    usleep(4000);
    send_key(vk, dpy, KEY_LEFT, true);
    usleep(4000);
    send_key(vk, dpy, KEY_LEFT, false);
    usleep(4000);
    send_key(vk, dpy, KEY_LEFTALT, false);
}

void virt_kbd_send_esc(VirtKbd *vk, struct wl_display *dpy) {
    send_key(vk, dpy, KEY_ESC, true);
    usleep(4000);
    send_key(vk, dpy, KEY_ESC, false);
}
