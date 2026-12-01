#include "virt_kbd.h"

#include "virtual-keyboard-unstable-v1-client-protocol.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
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

static int create_uinput_kbd(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    for (uint16_t k = 1; k <= 88; k++) {
        ioctl(fd, UI_SET_KEYBIT, k);
    }
    const uint16_t extra_keys[] = {
        KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_LEFTMETA, KEY_RIGHTALT, KEY_RIGHTCTRL
    };
    for (size_t i = 0; i < sizeof(extra_keys) / sizeof(extra_keys[0]); i++) {
        ioctl(fd, UI_SET_KEYBIT, extra_keys[i]);
    }

    struct uinput_setup usetup;
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor  = 0x1209;
    usetup.id.product = 0x0002;
    snprintf(usetup.name, sizeof(usetup.name), "Tablet Gestures Virtual Kbd");

    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }

    /* Wait for /dev/input/eventN node and trigger udev add so phoc/libinput opens it */
    usleep(180000);
    DIR *d = opendir("/sys/class/input");
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strncmp(ent->d_name, "event", 5) != 0) continue;
            char np[256];
            snprintf(np, sizeof(np), "/sys/class/input/%.64s/device/name", ent->d_name);
            FILE *fp = fopen(np, "r");
            if (!fp) continue;
            char nm[128] = {0};
            if (fgets(nm, sizeof(nm), fp) && strstr(nm, "Tablet Gestures Virtual Kbd")) {
                char devp[256];
                snprintf(devp, sizeof(devp), "/sys/class/input/%.64s/dev", ent->d_name);
                FILE *df = fopen(devp, "r");
                if (df) {
                    unsigned int maj = 0, mino = 0;
                    if (fscanf(df, "%u:%u", &maj, &mino) == 2) {
                        char node[128];
                        snprintf(node, sizeof(node), "/dev/input/%.64s", ent->d_name);
                        if (access(node, F_OK) != 0) {
                            mknod(node, S_IFCHR | 0666, makedev(maj, mino));
                        }
                        chmod(node, 0666);
                    }
                    fclose(df);
                }
                char cmd[192];
                snprintf(cmd, sizeof(cmd),
                         "udevadm trigger --action=add --sysname-match=%.64s >/dev/null 2>&1",
                         ent->d_name);
                int rc = system(cmd);
                (void)rc;
                fclose(fp);
                break;
            }
            fclose(fp);
        }
        closedir(d);
    }
    return fd;
}

static void uinput_key(int fd, uint16_t code, int32_t val) {
    if (fd < 0) return;
    struct input_event ie;
    memset(&ie, 0, sizeof(ie));
    ie.type = EV_KEY;
    ie.code = code;
    ie.value = val;
    ssize_t r1 = write(fd, &ie, sizeof(ie));
    (void)r1;

    memset(&ie, 0, sizeof(ie));
    ie.type = EV_SYN;
    ie.code = SYN_REPORT;
    ie.value = 0;
    ssize_t r2 = write(fd, &ie, sizeof(ie));
    (void)r2;
}

bool virt_kbd_init(VirtKbd *vk,
                   struct zwp_virtual_keyboard_manager_v1 *mgr,
                   struct wl_seat *seat) {
    memset(vk, 0, sizeof(*vk));
    vk->uinput_fd = -1;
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
    vk->uinput_fd = create_uinput_kbd();
    if (vk->uinput_fd >= 0) {
        fprintf(stderr, "[tablet-gestures] Teclado uinput listo para atajos del compositor.\n");
    }
    return true;
}

void virt_kbd_destroy(VirtKbd *vk) {
    if (!vk) return;
    if (vk->uinput_fd >= 0) {
        ioctl(vk->uinput_fd, UI_DEV_DESTROY);
        close(vk->uinput_fd);
    }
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

void virt_kbd_send_super(VirtKbd *vk, struct wl_display *dpy) {
    if (vk && vk->uinput_fd >= 0) {
        uinput_key(vk->uinput_fd, KEY_LEFTMETA, 1);
        usleep(20000);
        uinput_key(vk->uinput_fd, KEY_LEFTMETA, 0);
        return;
    }
    send_key(vk, dpy, KEY_LEFTMETA, true);
    usleep(6000);
    send_key(vk, dpy, KEY_LEFTMETA, false);
}

void virt_kbd_send_switch_app(VirtKbd *vk, struct wl_display *dpy, bool reverse) {
    if (vk && vk->uinput_fd >= 0) {
        uinput_key(vk->uinput_fd, KEY_LEFTALT, 1);
        if (reverse) {
            usleep(10000);
            uinput_key(vk->uinput_fd, KEY_LEFTSHIFT, 1);
        }
        usleep(25000);
        uinput_key(vk->uinput_fd, KEY_TAB, 1);
        usleep(25000);
        uinput_key(vk->uinput_fd, KEY_TAB, 0);
        usleep(25000);
        if (reverse) {
            uinput_key(vk->uinput_fd, KEY_LEFTSHIFT, 0);
            usleep(10000);
        }
        uinput_key(vk->uinput_fd, KEY_LEFTALT, 0);
        return;
    }
    send_key(vk, dpy, KEY_LEFTALT, true);
    if (reverse) {
        usleep(10000);
        send_key(vk, dpy, KEY_LEFTSHIFT, true);
    }
    usleep(25000);
    send_key(vk, dpy, KEY_TAB, true);
    usleep(25000);
    send_key(vk, dpy, KEY_TAB, false);
    usleep(25000);
    if (reverse) {
        send_key(vk, dpy, KEY_LEFTSHIFT, false);
        usleep(10000);
    }
    send_key(vk, dpy, KEY_LEFTALT, false);
}
