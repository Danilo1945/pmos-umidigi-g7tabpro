#include "input_virt.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static void make_short_label(const char *layout, char *out, size_t cap) {
    if (!layout || !*layout) {
        snprintf(out, cap, "US");
        return;
    }
    if (strcmp(layout, "latam") == 0) {
        snprintf(out, cap, "LA");
        return;
    }
    size_t i = 0;
    for (; i < 2 && layout[i] && i + 1 < cap; i++) {
        out[i] = (char)toupper((unsigned char)layout[i]);
    }
    out[i] = '\0';
}

static void add_layout(struct InputVirt *iv, const char *layout, const char *variant) {
    if (iv->layout_count >= MAX_LAYOUTS) return;
    for (int i = 0; i < iv->layout_count; i++) {
        if (strcmp(iv->layouts[i].layout, layout) == 0 &&
            strcmp(iv->layouts[i].variant, variant ? variant : "") == 0) {
            return;
        }
    }
    LayoutEntry *e = &iv->layouts[iv->layout_count++];
    snprintf(e->layout, sizeof(e->layout), "%s", layout);
    snprintf(e->variant, sizeof(e->variant), "%s", variant ? variant : "");
    make_short_label(layout, e->short_label, sizeof(e->short_label));
}

void input_virt_sync_system_layouts(AppState *app) {
    struct InputVirt *iv = app->input;
    if (!iv) return;

    char prev_layout[32] = {0};
    if (iv->layout_count > 0 && iv->current_layout < iv->layout_count) {
        snprintf(prev_layout, sizeof(prev_layout), "%s",
                 iv->layouts[iv->current_layout].layout);
    }

    iv->layout_count = 0;
    FILE *fp = popen("gsettings get org.gnome.desktop.input-sources sources 2>/dev/null", "r");
    if (fp) {
        char buf[512] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
            /* Parse tuples like ('xkb', 'es') or ('xkb', 'es+deadtilde') */
            const char *p = buf;
            while ((p = strstr(p, "'xkb'")) != NULL) {
                const char *q1 = strchr(p + 5, '\'');
                if (!q1) break;
                q1++;
                const char *q2 = strchr(q1, '\'');
                if (!q2) break;
                char item[64] = {0};
                size_t len = (size_t)(q2 - q1);
                if (len > 0 && len < sizeof(item)) {
                    memcpy(item, q1, len);
                    char *plus = strchr(item, '+');
                    if (plus) {
                        *plus = '\0';
                        add_layout(iv, item, plus + 1);
                    } else {
                        add_layout(iv, item, "");
                    }
                }
                p = q2 + 1;
            }
        }
        pclose(fp);
    }

    /* Always guarantee es + us are available */
    if (iv->layout_count == 0) {
        add_layout(iv, "es", "");
        add_layout(iv, "us", "");
    } else {
        add_layout(iv, "es", "");
        add_layout(iv, "us", "");
    }

    int target = 0;
    if (prev_layout[0]) {
        for (int i = 0; i < iv->layout_count; i++) {
            if (strcmp(iv->layouts[i].layout, prev_layout) == 0) {
                target = i;
                break;
            }
        }
    }
    input_virt_set_layout(app, target);
}

static bool upload_keymap_to_vkbd(struct zwp_virtual_keyboard_v1 *vkbd,
                                  struct xkb_keymap *keymap) {
    if (!vkbd || !keymap) return false;
    char *str = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!str) return false;
    size_t size = strlen(str) + 1;

    int fd = memfd_create("tablet-osk-keymap", MFD_CLOEXEC);
    if (fd < 0) {
        char path[] = "/dev/shm/tablet-osk-km-XXXXXX";
        fd = mkstemp(path);
        if (fd >= 0) unlink(path);
    }
    if (fd < 0) {
        free(str);
        return false;
    }
    size_t off = 0;
    while (off < size) {
        ssize_t w = write(fd, str + off, size - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    free(str);
    if (off != size) {
        close(fd);
        return false;
    }
    lseek(fd, 0, SEEK_SET);
    zwp_virtual_keyboard_v1_keymap(vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                   fd, (uint32_t)size);
    close(fd);
    return true;
}

bool input_virt_set_layout(AppState *app, int idx) {
    struct InputVirt *iv = app->input;
    if (!iv || idx < 0 || idx >= iv->layout_count) return false;

    struct xkb_rule_names names = {
        .rules = "evdev",
        .model = "pc105",
        .layout = iv->layouts[idx].layout,
        .variant = iv->layouts[idx].variant[0] ? iv->layouts[idx].variant : NULL,
        .options = NULL,
    };

    struct xkb_keymap *km = xkb_keymap_new_from_names(
        iv->xkb_ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!km) {
        /* Fallback to us if custom variant failed */
        names.layout = "us";
        names.variant = NULL;
        km = xkb_keymap_new_from_names(iv->xkb_ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!km) return false;
    }

    struct xkb_state *st = xkb_state_new(km);
    if (!st) {
        xkb_keymap_unref(km);
        return false;
    }

    if (iv->xkb_state) xkb_state_unref(iv->xkb_state);
    if (iv->keymap) xkb_keymap_unref(iv->keymap);
    iv->keymap = km;
    iv->xkb_state = st;
    iv->current_layout = idx;

    upload_keymap_to_vkbd(iv->vkbd, iv->keymap);
    if (app->display) wl_display_flush(app->display);
    return true;
}

void input_virt_cycle_layout(AppState *app) {
    struct InputVirt *iv = app->input;
    if (!iv || iv->layout_count <= 1) return;
    int next = (iv->current_layout + 1) % iv->layout_count;
    input_virt_set_layout(app, next);
}

const char *input_virt_current_short(AppState *app) {
    struct InputVirt *iv = app->input;
    if (!iv || iv->layout_count == 0) return "ES";
    return iv->layouts[iv->current_layout].short_label;
}

void input_virt_resolve_label(AppState *app, uint32_t evdev_code,
                              bool shift, bool altgr,
                              char *out, size_t cap) {
    struct InputVirt *iv = app->input;
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!iv || !iv->keymap) return;

    xkb_keycode_t kc = (xkb_keycode_t)(evdev_code + 8);
    xkb_level_index_t level = 0;
    if (altgr && shift) level = 3;
    else if (altgr) level = 2;
    else if (shift) level = 1;

    xkb_level_index_t nlevels = xkb_keymap_num_levels_for_key(iv->keymap, kc, 0);
    if (level >= nlevels) level = (shift && nlevels > 1) ? 1 : 0;

    const xkb_keysym_t *syms = NULL;
    int nsyms = xkb_keymap_key_get_syms_by_level(iv->keymap, kc, 0, level, &syms);
    if (nsyms <= 0 || !syms) return;

    xkb_keysym_t sym = syms[0];
    switch (sym) {
        case XKB_KEY_dead_acute:      snprintf(out, cap, "´"); return;
        case XKB_KEY_dead_grave:      snprintf(out, cap, "`"); return;
        case XKB_KEY_dead_diaeresis:  snprintf(out, cap, "¨"); return;
        case XKB_KEY_dead_circumflex: snprintf(out, cap, "^"); return;
        case XKB_KEY_dead_tilde:      snprintf(out, cap, "~"); return;
        default: break;
    }

    int len = xkb_keysym_to_utf8(sym, out, cap);
    if (len <= 0 || (unsigned char)out[0] < 0x20) {
        out[0] = '\0';
    }
}

bool input_virt_init(AppState *app) {
    struct InputVirt *iv = calloc(1, sizeof(*iv));
    if (!iv) return false;
    iv->uinput_gp_fd = -1;
    app->input = iv;

    iv->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!iv->xkb_ctx) return false;

    if (app->vkbd_mgr && app->seat) {
        iv->vkbd = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
            app->vkbd_mgr, app->seat);
    }
    if (app->vptr_mgr && app->seat) {
        iv->vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
            app->vptr_mgr, app->seat);
    }

    input_virt_sync_system_layouts(app);
    return true;
}

void input_virt_destroy(AppState *app) {
    struct InputVirt *iv = app->input;
    if (!iv) return;
    input_virt_gamepad_destroy(app);
    if (iv->vkbd) zwp_virtual_keyboard_v1_destroy(iv->vkbd);
    if (iv->vptr) zwlr_virtual_pointer_v1_destroy(iv->vptr);
    if (iv->xkb_state) xkb_state_unref(iv->xkb_state);
    if (iv->keymap) xkb_keymap_unref(iv->keymap);
    if (iv->xkb_ctx) xkb_context_unref(iv->xkb_ctx);
    free(iv);
    app->input = NULL;
}

static void sync_vkbd_mods(struct InputVirt *iv) {
    if (!iv->vkbd || !iv->xkb_state) return;
    xkb_mod_mask_t depressed = xkb_state_serialize_mods(iv->xkb_state, XKB_STATE_MODS_DEPRESSED);
    xkb_mod_mask_t latched = xkb_state_serialize_mods(iv->xkb_state, XKB_STATE_MODS_LATCHED);
    xkb_mod_mask_t locked = xkb_state_serialize_mods(iv->xkb_state, XKB_STATE_MODS_LOCKED);
    xkb_layout_index_t group = xkb_state_serialize_layout(iv->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
    zwp_virtual_keyboard_v1_modifiers(iv->vkbd, depressed, latched, locked, group);
}

void input_virt_send_key(AppState *app, uint32_t evdev_code, bool pressed) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->vkbd || evdev_code == 0) return;

    uint32_t t = (uint32_t)now_ms();
    uint32_t wl_state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    zwp_virtual_keyboard_v1_key(iv->vkbd, t, evdev_code, wl_state);

    if (iv->xkb_state) {
        enum xkb_state_component comp = xkb_state_update_key(
            iv->xkb_state, (xkb_keycode_t)(evdev_code + 8),
            pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
        if (comp & (XKB_STATE_MODS_DEPRESSED | XKB_STATE_MODS_LATCHED |
                    XKB_STATE_MODS_LOCKED | XKB_STATE_LAYOUT_EFFECTIVE)) {
            sync_vkbd_mods(iv);
        }
    }
    if (app->display) wl_display_flush(app->display);
}

void input_virt_tap_key(AppState *app, uint32_t evdev_code) {
    input_virt_send_key(app, evdev_code, true);
    input_virt_send_key(app, evdev_code, false);
}

void input_virt_send_combo(AppState *app, uint32_t mod1, uint32_t mod2, uint32_t key) {
    bool live = (app && app->display && app->input && app->input->vkbd);
    if (mod1) input_virt_send_key(app, mod1, true);
    if (mod2) input_virt_send_key(app, mod2, true);
    if (live && (mod1 || mod2)) usleep(4000);
    if (key) {
        input_virt_send_key(app, key, true);
        if (live) usleep(4000);
        input_virt_send_key(app, key, false);
    }
    if (live && (mod1 || mod2)) usleep(4000);
    if (mod2) input_virt_send_key(app, mod2, false);
    if (mod1) input_virt_send_key(app, mod1, false);
}

void input_virt_tap_keysym(AppState *app, xkb_keysym_t target) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->keymap || target == XKB_KEY_NoSymbol) return;

    xkb_keycode_t min_kc = xkb_keymap_min_keycode(iv->keymap);
    xkb_keycode_t max_kc = xkb_keymap_max_keycode(iv->keymap);
    for (xkb_keycode_t kc = min_kc; kc <= max_kc; kc++) {
        if (kc < 8) continue;
        xkb_level_index_t nlevels = xkb_keymap_num_levels_for_key(iv->keymap, kc, 0);
        for (xkb_level_index_t lvl = 0; lvl < nlevels && lvl < 4; lvl++) {
            const xkb_keysym_t *syms = NULL;
            int nsyms = xkb_keymap_key_get_syms_by_level(iv->keymap, kc, 0, lvl, &syms);
            for (int i = 0; i < nsyms; i++) {
                if (syms[i] == target) {
                    uint32_t evdev = (uint32_t)(kc - 8);
                    bool need_shift = (lvl == 1 || lvl == 3);
                    bool need_altgr = (lvl == 2 || lvl == 3);
                    if (need_shift) input_virt_send_key(app, KEY_LEFTSHIFT, true);
                    if (need_altgr) input_virt_send_key(app, KEY_RIGHTALT, true);
                    input_virt_tap_key(app, evdev);
                    if (need_altgr) input_virt_send_key(app, KEY_RIGHTALT, false);
                    if (need_shift) input_virt_send_key(app, KEY_LEFTSHIFT, false);
                    return;
                }
            }
        }
    }
}

void input_virt_pointer_motion(AppState *app, double dx, double dy) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->vptr) return;
    uint32_t t = (uint32_t)now_ms();
    zwlr_virtual_pointer_v1_motion(iv->vptr, t, wl_fixed_from_double(dx), wl_fixed_from_double(dy));
    zwlr_virtual_pointer_v1_frame(iv->vptr);
    wl_display_flush(app->display);
}

void input_virt_pointer_motion_abs(AppState *app, uint32_t x, uint32_t y, uint32_t x_ext, uint32_t y_ext) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->vptr) return;
    uint32_t t = (uint32_t)now_ms();
    zwlr_virtual_pointer_v1_motion_absolute(iv->vptr, t, x, y, x_ext, y_ext);
    zwlr_virtual_pointer_v1_frame(iv->vptr);
    wl_display_flush(app->display);
}

void input_virt_pointer_button(AppState *app, uint32_t linux_btn, bool pressed) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->vptr) return;
    uint32_t t = (uint32_t)now_ms();
    zwlr_virtual_pointer_v1_button(
        iv->vptr, t, linux_btn,
        pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(iv->vptr);
    wl_display_flush(app->display);
}

void input_virt_pointer_axis(AppState *app, double dx, double dy) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->vptr) return;
    uint32_t t = (uint32_t)now_ms();
    zwlr_virtual_pointer_v1_axis_source(iv->vptr, WL_POINTER_AXIS_SOURCE_FINGER);
    if (dy != 0.0) {
        zwlr_virtual_pointer_v1_axis(iv->vptr, t, WL_POINTER_AXIS_VERTICAL_SCROLL,
                                     wl_fixed_from_double(dy));
    }
    if (dx != 0.0) {
        zwlr_virtual_pointer_v1_axis(iv->vptr, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL,
                                     wl_fixed_from_double(dx));
    }
    zwlr_virtual_pointer_v1_frame(iv->vptr);
    wl_display_flush(app->display);
}

static void uinput_emit(int fd, uint16_t type, uint16_t code, int32_t val) {
    struct input_event ie;
    memset(&ie, 0, sizeof(ie));
    ie.type = type;
    ie.code = code;
    ie.value = val;
    if (write(fd, &ie, sizeof(ie)) < 0) {}
}

static void setup_uinput_abs(int fd, uint16_t code, int32_t min_v, int32_t max_v,
                             int32_t fuzz, int32_t flat) {
    ioctl(fd, UI_SET_ABSBIT, code);
    struct uinput_abs_setup abs_setup;
    memset(&abs_setup, 0, sizeof(abs_setup));
    abs_setup.code = code;
    abs_setup.absinfo.minimum = min_v;
    abs_setup.absinfo.maximum = max_v;
    abs_setup.absinfo.fuzz = fuzz;
    abs_setup.absinfo.flat = flat;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);
}

static void ensure_uinput_dev_node(struct InputVirt *iv) {
    iv->uinput_ev_path[0] = '\0';
    DIR *d = opendir("/sys/class/input");
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        char name_p[256], dev_p[256], name_buf[128] = {0}, dev_buf[64] = {0};
        snprintf(name_p, sizeof(name_p), "/sys/class/input/%s/device/name", ent->d_name);
        FILE *fn = fopen(name_p, "r");
        if (!fn) continue;
        if (!fgets(name_buf, sizeof(name_buf), fn)) { fclose(fn); continue; }
        fclose(fn);
        if (strncmp(name_buf, "Tablet Virtual Xbox 360 Pad", 27) != 0) continue;

        snprintf(dev_p, sizeof(dev_p), "/sys/class/input/%s/dev", ent->d_name);
        FILE *fd = fopen(dev_p, "r");
        if (!fd) continue;
        if (!fgets(dev_buf, sizeof(dev_buf), fd)) { fclose(fd); continue; }
        fclose(fd);

        unsigned maj = 0, minv = 0;
        if (sscanf(dev_buf, "%u:%u", &maj, &minv) == 2) {
            snprintf(iv->uinput_ev_path, sizeof(iv->uinput_ev_path),
                     "/dev/input/%s", ent->d_name);
            mkdir("/dev/input", 0755);
            unlink(iv->uinput_ev_path);
            if (mknod(iv->uinput_ev_path, S_IFCHR | 0666, makedev(maj, minv)) == 0) {
                chmod(iv->uinput_ev_path, 0666);
            }
            char cmd[192];
            snprintf(cmd, sizeof(cmd),
                     "udevadm trigger --action=add --sysname-match=%s >/dev/null 2>&1 &",
                     ent->d_name);
            if (system(cmd) < 0) {}
        }
        break;
    }
    closedir(d);
}

bool input_virt_gamepad_init(AppState *app) {
    struct InputVirt *iv = app->input;
    if (!iv) return false;
    if (iv->uinput_gp_ready && iv->uinput_gp_fd >= 0) return true;

    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);

    const uint16_t btns[] = {
        BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
        BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
        BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR
    };
    for (size_t i = 0; i < sizeof(btns) / sizeof(btns[0]); i++) {
        ioctl(fd, UI_SET_KEYBIT, btns[i]);
    }

    setup_uinput_abs(fd, ABS_X, -32768, 32767, 16, 128);
    setup_uinput_abs(fd, ABS_Y, -32768, 32767, 16, 128);
    setup_uinput_abs(fd, ABS_RX, -32768, 32767, 16, 128);
    setup_uinput_abs(fd, ABS_RY, -32768, 32767, 16, 128);
    setup_uinput_abs(fd, ABS_HAT0X, -1, 1, 0, 0);
    setup_uinput_abs(fd, ABS_HAT0Y, -1, 1, 0, 0);

    struct uinput_setup usetup;
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = 0x1209;
    usetup.id.product = 0x0001;
    usetup.id.version = 0x0110;
    snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "Tablet Virtual Xbox 360 Pad");

    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return false;
    }

    iv->uinput_gp_fd = fd;
    iv->uinput_gp_ready = true;
    ensure_uinput_dev_node(iv);
    return true;
}

void input_virt_gamepad_destroy(AppState *app) {
    struct InputVirt *iv = app->input;
    if (!iv || iv->uinput_gp_fd < 0) return;
    ioctl(iv->uinput_gp_fd, UI_DEV_DESTROY);
    close(iv->uinput_gp_fd);
    if (iv->uinput_ev_path[0]) {
        unlink(iv->uinput_ev_path);
        iv->uinput_ev_path[0] = '\0';
    }
    iv->uinput_gp_fd = -1;
    iv->uinput_gp_ready = false;
}

void input_virt_gamepad_axis(AppState *app, int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->uinput_gp_ready || iv->uinput_gp_fd < 0) return;
    uinput_emit(iv->uinput_gp_fd, EV_ABS, ABS_X, lx);
    uinput_emit(iv->uinput_gp_fd, EV_ABS, ABS_Y, ly);
    uinput_emit(iv->uinput_gp_fd, EV_ABS, ABS_RX, rx);
    uinput_emit(iv->uinput_gp_fd, EV_ABS, ABS_RY, ry);
    uinput_emit(iv->uinput_gp_fd, EV_SYN, SYN_REPORT, 0);
}

void input_virt_gamepad_hat(AppState *app, int32_t hx, int32_t hy) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->uinput_gp_ready || iv->uinput_gp_fd < 0) return;
    uinput_emit(iv->uinput_gp_fd, EV_ABS, ABS_HAT0X, hx);
    uinput_emit(iv->uinput_gp_fd, EV_ABS, ABS_HAT0Y, hy);
    uinput_emit(iv->uinput_gp_fd, EV_SYN, SYN_REPORT, 0);
}

void input_virt_gamepad_btn(AppState *app, uint16_t linux_btn, bool pressed) {
    struct InputVirt *iv = app->input;
    if (!iv || !iv->uinput_gp_ready || iv->uinput_gp_fd < 0) return;
    uinput_emit(iv->uinput_gp_fd, EV_KEY, linux_btn, pressed ? 1 : 0);
    uinput_emit(iv->uinput_gp_fd, EV_SYN, SYN_REPORT, 0);
}
