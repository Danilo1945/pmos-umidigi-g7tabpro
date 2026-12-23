#include "app.h"
#include "bubble.h"
#include "clipboard.h"
#include "gamepad.h"
#include "input_virt.h"
#include "keyboard.h"
#include "longpress.h"
#include "trackpad.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void update_logical_screen_size(AppState *app) {
    if (app->mode_w <= 0 || app->mode_h <= 0) return;
    int scale = app->output_scale > 0 ? app->output_scale : 1;
    bool odd_rot = (app->output_transform == WL_OUTPUT_TRANSFORM_90 ||
                    app->output_transform == WL_OUTPUT_TRANSFORM_270 ||
                    app->output_transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
                    app->output_transform == WL_OUTPUT_TRANSFORM_FLIPPED_270);
    int w = (odd_rot ? app->mode_h : app->mode_w) / scale;
    int h = (odd_rot ? app->mode_w : app->mode_h) / scale;
    if (w != app->screen_w || h != app->screen_h) {
        app->screen_w = w;
        app->screen_h = h;
        app->is_portrait = (h > w);
        if (app->bubble) bubble_reposition_for_screen(app);
        if (app->trackpad) trackpad_reposition_for_screen(app);
        if (app->kbd) keyboard_reposition_for_screen(app);
        if (app->gamepad) gamepad_reposition_for_screen(app);
    }
}

/* ---- wl_output ---- */
static void out_geometry(void *data, struct wl_output *out,
                         int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t subpixel, const char *make, const char *model,
                         int32_t transform) {
    AppState *app = data;
    app->output_transform = transform;
    update_logical_screen_size(app);
}

static void out_mode(void *data, struct wl_output *out,
                     uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    AppState *app = data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        app->mode_w = w;
        app->mode_h = h;
        update_logical_screen_size(app);
    }
}

static void out_done(void *data, struct wl_output *out) {
    update_logical_screen_size((AppState *)data);
}

static void out_scale(void *data, struct wl_output *out, int32_t factor) {
    AppState *app = data;
    app->output_scale = factor > 0 ? factor : 1;
    update_logical_screen_size(app);
}

static void out_name(void *d, struct wl_output *o, const char *n) { (void)d; (void)o; (void)n; }
static void out_desc(void *d, struct wl_output *o, const char *s) { (void)d; (void)o; (void)s; }

static const struct wl_output_listener output_listener = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_desc,
};

/* ---- Touch routing ---- */
static TouchSlot *alloc_slot(AppState *app, int32_t id) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (app->touches[i].active && app->touches[i].id == id) {
            memset(&app->touches[i], 0, sizeof(TouchSlot));
            app->touches[i].active = true;
            app->touches[i].id = id;
            app->touches[i].key_idx = -1;
            return &app->touches[i];
        }
    }
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (!app->touches[i].active) {
            memset(&app->touches[i], 0, sizeof(TouchSlot));
            app->touches[i].active = true;
            app->touches[i].id = id;
            app->touches[i].key_idx = -1;
            return &app->touches[i];
        }
    }
    /* Evict slot 0 if somehow saturated */
    memset(&app->touches[0], 0, sizeof(TouchSlot));
    app->touches[0].active = true;
    app->touches[0].id = id;
    app->touches[0].key_idx = -1;
    return &app->touches[0];
}

static TouchSlot *find_slot(AppState *app, int32_t id) {
    for (int i = 0; i < MAX_TOUCHES; i++) {
        if (app->touches[i].active && app->touches[i].id == id) {
            return &app->touches[i];
        }
    }
    return NULL;
}

static SurfaceRole role_for_surface(struct wl_surface *ws) {
    if (!ws) return ROLE_NONE;
    ShmSurface *ss = wl_surface_get_user_data(ws);
    return ss ? ss->role : ROLE_NONE;
}

static void touch_down(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
                       struct wl_surface *surface, int32_t id, wl_fixed_t fx, wl_fixed_t fy) {
    AppState *app = data;
    SurfaceRole role = role_for_surface(surface);
    if (role == ROLE_NONE) return;
    app->last_own_touch_ms = now_ms();

    TouchSlot *slot = alloc_slot(app, id);
    if (!slot) return;
    double x = wl_fixed_to_double(fx);
    double y = wl_fixed_to_double(fy);
    slot->role = role;
    slot->start_x = slot->last_x = x;
    slot->start_y = slot->last_y = y;
    slot->down_ms = now_ms();

    switch (role) {
        case ROLE_BUBBLE:    bubble_on_touch_down(app, slot); break;
        case ROLE_TRACKPAD:  trackpad_on_touch_down(app, slot); break;
        case ROLE_KBD_LEFT:  keyboard_on_touch_down(app, false, slot); break;
        case ROLE_KBD_RIGHT: keyboard_on_touch_down(app, true, slot); break;
        case ROLE_GAMEPAD:   gamepad_on_touch_down(app, slot); break;
        default: break;
    }
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
                         int32_t id, wl_fixed_t fx, wl_fixed_t fy) {
    AppState *app = data;
    TouchSlot *slot = find_slot(app, id);
    if (!slot) return;
    double x = wl_fixed_to_double(fx);
    double y = wl_fixed_to_double(fy);

    switch (slot->role) {
        case ROLE_BUBBLE:    bubble_on_touch_motion(app, slot, x, y); break;
        case ROLE_TRACKPAD:  trackpad_on_touch_motion(app, slot, x, y); break;
        case ROLE_KBD_LEFT:  keyboard_on_touch_motion(app, false, slot, x, y); break;
        case ROLE_KBD_RIGHT: keyboard_on_touch_motion(app, true, slot, x, y); break;
        case ROLE_GAMEPAD:   gamepad_on_touch_motion(app, slot, x, y); break;
        default: break;
    }
    slot->last_x = x;
    slot->last_y = y;
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
    AppState *app = data;
    TouchSlot *slot = find_slot(app, id);
    if (!slot) return;

    switch (slot->role) {
        case ROLE_BUBBLE:    bubble_on_touch_up(app, slot); break;
        case ROLE_TRACKPAD:  trackpad_on_touch_up(app, slot); break;
        case ROLE_KBD_LEFT:  keyboard_on_touch_up(app, false, slot); break;
        case ROLE_KBD_RIGHT: keyboard_on_touch_up(app, true, slot); break;
        case ROLE_GAMEPAD:   gamepad_on_touch_up(app, slot); break;
        default: break;
    }
    slot->active = false;
}

static void touch_frame(void *d, struct wl_touch *t) { (void)d; (void)t; }
static void touch_cancel(void *data, struct wl_touch *t) {
    (void)t;
    AppState *app = data;
    app_schedule_repeat(app, 0, false);
    if (app->kbd) keyboard_release_all(app);
    if (app->gamepad && gamepad_is_visible(app)) gamepad_release_all(app);
    for (int i = 0; i < MAX_TOUCHES; i++) {
        app->touches[i].active = false;
    }
}

static const struct wl_touch_listener touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
};

/* ---- Pointer fallback (allows testing with mouse too) ---- */
static void ptr_enter(void *data, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surface, wl_fixed_t fx, wl_fixed_t fy) {
    AppState *app = data;
    app->ptr_focus_role = role_for_surface(surface);
    app->ptr_x = wl_fixed_to_double(fx);
    app->ptr_y = wl_fixed_to_double(fy);
}

static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surface) {
    AppState *app = data;
    if (app->ptr_down) {
        TouchSlot *s = find_slot(app, 999);
        if (s) {
            switch (s->role) {
                case ROLE_BUBBLE:    bubble_on_touch_up(app, s); break;
                case ROLE_TRACKPAD:  trackpad_on_touch_up(app, s); break;
                case ROLE_KBD_LEFT:  keyboard_on_touch_up(app, false, s); break;
                case ROLE_KBD_RIGHT: keyboard_on_touch_up(app, true, s); break;
                case ROLE_GAMEPAD:   gamepad_on_touch_up(app, s); break;
                default: break;
            }
            s->active = false;
        }
        app->ptr_down = false;
    }
    app->ptr_focus_role = ROLE_NONE;
}

static void ptr_motion(void *data, struct wl_pointer *p, uint32_t time,
                       wl_fixed_t fx, wl_fixed_t fy) {
    AppState *app = data;
    app->ptr_x = wl_fixed_to_double(fx);
    app->ptr_y = wl_fixed_to_double(fy);
    if (!app->ptr_down) return;
    TouchSlot *s = find_slot(app, 999);
    if (!s) return;
    switch (s->role) {
        case ROLE_BUBBLE:    bubble_on_touch_motion(app, s, app->ptr_x, app->ptr_y); break;
        case ROLE_TRACKPAD:  trackpad_on_touch_motion(app, s, app->ptr_x, app->ptr_y); break;
        case ROLE_KBD_LEFT:  keyboard_on_touch_motion(app, false, s, app->ptr_x, app->ptr_y); break;
        case ROLE_KBD_RIGHT: keyboard_on_touch_motion(app, true, s, app->ptr_x, app->ptr_y); break;
        case ROLE_GAMEPAD:   gamepad_on_touch_motion(app, s, app->ptr_x, app->ptr_y); break;
        default: break;
    }
    s->last_x = app->ptr_x;
    s->last_y = app->ptr_y;
}

static void ptr_button(void *data, struct wl_pointer *p, uint32_t serial,
                       uint32_t time, uint32_t button, uint32_t state) {
    AppState *app = data;
    if (button != 0x110 /* BTN_LEFT */) return;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (app->ptr_focus_role == ROLE_NONE) return;
        TouchSlot *s = alloc_slot(app, 999);
        if (!s) return;
        app->ptr_down = true;
        s->role = app->ptr_focus_role;
        s->start_x = s->last_x = app->ptr_x;
        s->start_y = s->last_y = app->ptr_y;
        s->down_ms = now_ms();
        switch (s->role) {
            case ROLE_BUBBLE:    bubble_on_touch_down(app, s); break;
            case ROLE_TRACKPAD:  trackpad_on_touch_down(app, s); break;
            case ROLE_KBD_LEFT:  keyboard_on_touch_down(app, false, s); break;
            case ROLE_KBD_RIGHT: keyboard_on_touch_down(app, true, s); break;
            case ROLE_GAMEPAD:   gamepad_on_touch_down(app, s); break;
            default: break;
        }
    } else if (app->ptr_down) {
        app->ptr_down = false;
        TouchSlot *s = find_slot(app, 999);
        if (!s) return;
        switch (s->role) {
            case ROLE_BUBBLE:    bubble_on_touch_up(app, s); break;
            case ROLE_TRACKPAD:  trackpad_on_touch_up(app, s); break;
            case ROLE_KBD_LEFT:  keyboard_on_touch_up(app, false, s); break;
            case ROLE_KBD_RIGHT: keyboard_on_touch_up(app, true, s); break;
            case ROLE_GAMEPAD:   gamepad_on_touch_up(app, s); break;
            default: break;
        }
        s->active = false;
    }
}

static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t; (void)a; (void)v;
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }

static const struct wl_pointer_listener pointer_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
};

/* ---- wl_seat ---- */
static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    AppState *app = data;
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app->touch) {
        app->touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(app->touch, &touch_listener, app);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->pointer) {
        app->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app->pointer, &pointer_listener, app);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_caps,
    .name = seat_name,
};

/* ---- wl_registry ---- */
static void reg_global(void *data, struct wl_registry *reg,
                       uint32_t name, const char *iface, uint32_t ver) {
    AppState *app = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        app->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7);
        wl_seat_add_listener(app->seat, &seat_listener, app);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !app->output) {
        app->output = wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4);
        wl_output_add_listener(app->output, &output_listener, app);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        app->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 3 ? ver : 3);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        app->vkbd_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    } else if (strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
        app->vptr_mgr = wl_registry_bind(reg, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
    } else if (strcmp(iface, zwlr_data_control_manager_v1_interface.name) == 0) {
        app->data_ctrl_mgr = wl_registry_bind(reg, name, &zwlr_data_control_manager_v1_interface, ver < 2 ? ver : 2);
    }
}

static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }

static const struct wl_registry_listener registry_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

/* ---- Timers & External actions ---- */
void app_schedule_repeat(AppState *app, uint32_t evdev_code, bool active) {
    struct itimerspec its = {0};
    if (active && evdev_code > 0) {
        app->repeat_code = evdev_code;
        app->repeat_active = true;
        its.it_value.tv_nsec = 280 * 1000000L;
        its.it_interval.tv_nsec = 38 * 1000000L;
    } else {
        app->repeat_code = 0;
        app->repeat_active = false;
    }
    timerfd_settime(app->repeat_tfd, 0, &its, NULL);
}

void app_schedule_bubble_hide(AppState *app, int delay_ms) {
    struct itimerspec its = {0};
    if (delay_ms > 0) {
        its.it_value.tv_sec = delay_ms / 1000;
        its.it_value.tv_nsec = (long)(delay_ms % 1000) * 1000000L;
    }
    timerfd_settime(app->bubble_tfd, 0, &its, NULL);
}

void app_cancel_bubble_hide(AppState *app) {
    struct itimerspec its = {0};
    timerfd_settime(app->bubble_tfd, 0, &its, NULL);
}

void app_schedule_overlay_raise(AppState *app, int delay_ms) {
    if (!app || app->raise_tfd < 0) return;
    struct itimerspec its = {0};
    if (delay_ms > 0) {
        app->raise_stage = 1;
        its.it_value.tv_sec = delay_ms / 1000;
        its.it_value.tv_nsec = (long)(delay_ms % 1000) * 1000000L;
    } else {
        app->raise_stage = 0;
    }
    timerfd_settime(app->raise_tfd, 0, &its, NULL);
}

static void sync_squeekboard_status(AppState *app) {
    FILE *fp = popen("gsettings get org.gnome.desktop.a11y.applications screen-keyboard-enabled 2>/dev/null", "r");
    if (fp) {
        char buf[64] = {0};
        if (fgets(buf, sizeof(buf), fp)) {
            app->squeekboard_off = (strstr(buf, "false") != NULL);
        }
        pclose(fp);
    }
}

void app_toggle_squeekboard(AppState *app) {
    app->squeekboard_off = !app->squeekboard_off;
    const char *cmd = app->squeekboard_off
        ? "gsettings set org.gnome.desktop.a11y.applications screen-keyboard-enabled false >/dev/null 2>&1 &"
        : "gsettings set org.gnome.desktop.a11y.applications screen-keyboard-enabled true >/dev/null 2>&1 &";
    if (system(cmd) < 0) {}
}

void app_request_render(AppState *app, SurfaceRole role) {
    if (role == ROLE_KBD_RIGHT && app->kbd && app->kbd->visible) {
        keyboard_refresh_layouts(app);
    }
}

void app_on_surface_configured(AppState *app, SurfaceRole role) {
    switch (role) {
        case ROLE_BUBBLE:    bubble_render(app); break;
        case ROLE_TRACKPAD:  trackpad_render(app); break;
        case ROLE_KBD_LEFT:  keyboard_render_half(app, false, -1); break;
        case ROLE_KBD_RIGHT: keyboard_render_half(app, true, -1); break;
        case ROLE_GAMEPAD:   gamepad_render(app, -1); break;
        case ROLE_DOCK_SPACER: keyboard_render_dock_spacer(app); break;
        default: break;
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    /* Single-instance lock + PID file */
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp/runtime-root";
    char lock_path[256], pid_path[256];
    snprintf(lock_path, sizeof(lock_path), "%s/tablet_osk.lock", rt);
    snprintf(pid_path, sizeof(pid_path), "%s/tablet_osk.pid", rt);
    int lock_fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lock_fd >= 0) {
        if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            fprintf(stderr, "[tablet-osk-suite] Ya hay otra instancia ejecutandose.\n");
            close(lock_fd);
            return 0;
        }
        FILE *pf = fopen(pid_path, "w");
        if (pf) {
            fprintf(pf, "%d\n", (int)getpid());
            fclose(pf);
        }
    }

    AppState app;
    memset(&app, 0, sizeof(app));
    app.output_scale = 1;
    app.screen_w = 1920;
    app.screen_h = 1200;
    app.running = true;

    app.display = wl_display_connect(NULL);
    if (!app.display) {
        fprintf(stderr, "[tablet-osk-suite] No se pudo conectar a Wayland display\n");
        return 1;
    }

    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &registry_listener, &app);
    wl_display_roundtrip(app.display);
    wl_display_roundtrip(app.display);

    if (!app.compositor || !app.shm || !app.layer_shell || !app.vkbd_mgr) {
        fprintf(stderr, "[tablet-osk-suite] Faltan protocolos Wayland requeridos (layer_shell/virtual_keyboard)\n");
        return 1;
    }

    app.repeat_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.bubble_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.raise_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGUSR1);
    sigaddset(&mask, SIGUSR2);
    sigaddset(&mask, SIGHUP);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    signal(SIGPIPE, SIG_IGN);
    int sig_fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    sync_squeekboard_status(&app);
    input_virt_init(&app);
    clipboard_init(&app);
    bubble_init(&app);
    trackpad_init(&app);
    keyboard_init(&app);
    gamepad_init(&app);
    longpress_init(&app);

    wl_display_flush(app.display);

    int wl_fd = wl_display_get_fd(app.display);
    int lp_ev_fd = longpress_get_ev_fd(&app);
    int lp_tfd = longpress_get_timer_fd(&app);
    struct pollfd pfds[7] = {
        {.fd = wl_fd,          .events = POLLIN},
        {.fd = app.repeat_tfd, .events = POLLIN},
        {.fd = app.bubble_tfd, .events = POLLIN},
        {.fd = sig_fd,         .events = POLLIN},
        {.fd = app.raise_tfd,  .events = POLLIN},
        {.fd = lp_ev_fd,       .events = POLLIN},
        {.fd = lp_tfd,         .events = POLLIN},
    };
    nfds_t nfds = (lp_ev_fd >= 0 && lp_tfd >= 0) ? 7 : 5;

    while (app.running) {
        while (wl_display_prepare_read(app.display) != 0) {
            wl_display_dispatch_pending(app.display);
        }
        wl_display_flush(app.display);

        int ret = poll(pfds, nfds, -1);
        if (ret < 0) {
            wl_display_cancel_read(app.display);
            if (errno == EINTR) continue;
            break;
        }

        if (pfds[0].revents & POLLIN) {
            wl_display_read_events(app.display);
            wl_display_dispatch_pending(app.display);
        } else {
            wl_display_cancel_read(app.display);
        }

        if (pfds[0].revents & (POLLERR | POLLHUP)) {
            break;
        }

        if (pfds[1].revents & POLLIN) {
            uint64_t exp = 0;
            if (read(app.repeat_tfd, &exp, sizeof(exp)) > 0 && app.repeat_active && app.repeat_code) {
                input_virt_tap_key(&app, app.repeat_code);
            }
        }

        if (pfds[2].revents & POLLIN) {
            uint64_t exp = 0;
            if (read(app.bubble_tfd, &exp, sizeof(exp)) > 0) {
                bubble_collapse_to_tab(&app);
            }
        }

        if (pfds[3].revents & POLLIN) {
            struct signalfd_siginfo si;
            if (read(sig_fd, &si, sizeof(si)) > 0) {
                if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT) {
                    app.running = false;
                } else if (si.ssi_signo == SIGUSR1) {
                    keyboard_set_visible(&app, !keyboard_is_visible(&app));
                } else if (si.ssi_signo == SIGUSR2) {
                    trackpad_set_visible(&app, !trackpad_is_visible(&app));
                } else if (si.ssi_signo == SIGHUP) {
                    gamepad_set_visible(&app, !gamepad_is_visible(&app));
                }
            }
        }

        if (pfds[4].revents & POLLIN) {
            uint64_t exp = 0;
            if (read(app.raise_tfd, &exp, sizeof(exp)) > 0) {
                bool any_touch = false;
                for (int i = 0; i < MAX_TOUCHES; i++) {
                    if (app.touches[i].active) { any_touch = true; break; }
                }
                uint64_t tnow = now_ms();
                if (!any_touch && !bubble_is_interacting(&app) && (tnow - app.last_raise_ms >= 250)) {
                    app.last_raise_ms = tnow;
                    bubble_raise(&app, false);
                    keyboard_raise_if_visible(&app);
                }
                if (app.raise_stage == 1) {
                    app.raise_stage = 2;
                    struct itimerspec its = {0};
                    its.it_value.tv_nsec = 550 * 1000000L;
                    timerfd_settime(app.raise_tfd, 0, &its, NULL);
                } else {
                    app.raise_stage = 0;
                }
            }
        }

        if (nfds == 7) {
            if (pfds[5].revents & POLLIN) {
                longpress_on_evdev_ready(&app);
            }
            if (pfds[6].revents & POLLIN) {
                longpress_on_timer_ready(&app);
            }
        }
    }

    longpress_destroy(&app);
    gamepad_destroy(&app);
    keyboard_destroy(&app);
    trackpad_destroy(&app);
    bubble_destroy(&app);
    clipboard_destroy(&app);
    input_virt_destroy(&app);
    if (app.touch) wl_touch_destroy(app.touch);
    if (app.pointer) wl_pointer_destroy(app.pointer);
    if (app.seat) wl_seat_destroy(app.seat);
    if (app.output) wl_output_destroy(app.output);
    if (app.data_ctrl_mgr) zwlr_data_control_manager_v1_destroy(app.data_ctrl_mgr);
    if (app.vptr_mgr) zwlr_virtual_pointer_manager_v1_destroy(app.vptr_mgr);
    if (app.vkbd_mgr) zwp_virtual_keyboard_manager_v1_destroy(app.vkbd_mgr);
    if (app.layer_shell) zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.shm) wl_shm_destroy(app.shm);
    if (app.compositor) wl_compositor_destroy(app.compositor);
    if (app.registry) wl_registry_destroy(app.registry);
    wl_display_disconnect(app.display);

    close(app.repeat_tfd);
    close(app.bubble_tfd);
    close(app.raise_tfd);
    close(sig_fd);
    unlink(pid_path);
    if (lock_fd >= 0) close(lock_fd);
    return 0;
}
