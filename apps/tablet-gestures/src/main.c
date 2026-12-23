#include "edge_surface.h"
#include "virt_kbd.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

struct AppGlobals {
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wl_output *output;
};

typedef struct AppCtx {
    struct AppGlobals g;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct wl_touch *touch;
    struct wl_pointer *pointer;
    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;

    VirtKbd vkbd;
    EdgeSurface left;
    EdgeSurface right;
    EdgeSurface bottom;

    EdgeSurface *active_touch_edge;
    EdgeSurface *active_ptr_edge;
    bool ptr_pressed;
    double ptr_x;
    double ptr_y;
} AppCtx;

static volatile sig_atomic_t g_running = 1;

struct AppGlobals *app_get_globals(struct AppCtx *ctx) {
    return &ctx->g;
}

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void dispatch_action(AppCtx *app, int action) {
    if (action == 1) {
        fprintf(stderr, "[tablet-gestures] Gesto -> Atras (Alt+Left)\n");
        virt_kbd_send_back(&app->vkbd, app->g.display);
    } else if (action == 2) {
        fprintf(stderr, "[tablet-gestures] Gesto largo -> Esc\n");
        virt_kbd_send_esc(&app->vkbd, app->g.display);
    } else if (action == 3) {
        fprintf(stderr, "[tablet-gestures] Borde inferior -> Overview (Super)\n");
        virt_kbd_send_super(&app->vkbd, app->g.display);
    } else if (action == 4) {
        fprintf(stderr, "[tablet-gestures] Borde inferior -> Siguiente app (Alt+Tab)\n");
        virt_kbd_send_switch_app(&app->vkbd, app->g.display, false);
    } else if (action == 5) {
        fprintf(stderr, "[tablet-gestures] Borde inferior -> App anterior (Alt+Shift+Tab)\n");
        virt_kbd_send_switch_app(&app->vkbd, app->g.display, true);
    }
}

/* --- wl_touch --- */
static void touch_down(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
                       struct wl_surface *surface, int32_t id,
                       wl_fixed_t x, wl_fixed_t y) {
    AppCtx *app = data;
    if (!surface) return;
    EdgeSurface *es = wl_surface_get_user_data(surface);
    if (es != &app->left && es != &app->right && es != &app->bottom) return;
    if (app->active_touch_edge) return;

    app->active_touch_edge = es;
    edge_surface_on_down(es, id, wl_fixed_to_double(x), wl_fixed_to_double(y));
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
                     int32_t id) {
    AppCtx *app = data;
    EdgeSurface *es = app->active_touch_edge;
    if (!es || es->touch_id != id) return;

    int act = edge_surface_on_up(es, id);
    app->active_touch_edge = NULL;
    dispatch_action(app, act);
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
                         int32_t id, wl_fixed_t x, wl_fixed_t y) {
    AppCtx *app = data;
    EdgeSurface *es = app->active_touch_edge;
    if (!es || es->touch_id != id) return;

    edge_surface_on_motion(es, id, wl_fixed_to_double(x), wl_fixed_to_double(y));
}

static void touch_frame(void *data, struct wl_touch *t) {
    (void)data;
    (void)t;
}

static void touch_cancel(void *data, struct wl_touch *t) {
    AppCtx *app = data;
    if (app->active_touch_edge) {
        edge_surface_on_cancel(app->active_touch_edge);
        app->active_touch_edge = NULL;
    }
}

static void touch_shape(void *data, struct wl_touch *t, int32_t id,
                        wl_fixed_t major, wl_fixed_t minor) {
    (void)data; (void)t; (void)id; (void)major; (void)minor;
}

static void touch_orientation(void *data, struct wl_touch *t, int32_t id,
                              wl_fixed_t orientation) {
    (void)data; (void)t; (void)id; (void)orientation;
}

static const struct wl_touch_listener touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
    .shape = touch_shape,
    .orientation = touch_orientation,
};

/* --- wl_pointer (mouse fallback for testing) --- */
static void ptr_enter(void *data, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    AppCtx *app = data;
    if (!app->ptr_pressed) {
        EdgeSurface *es = surface ? wl_surface_get_user_data(surface) : NULL;
        app->active_ptr_edge = (es == &app->left || es == &app->right || es == &app->bottom) ? es : NULL;
    }
    app->ptr_x = wl_fixed_to_double(sx);
    app->ptr_y = wl_fixed_to_double(sy);
}

static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surface) {
    AppCtx *app = data;
    if (!app->ptr_pressed) {
        app->active_ptr_edge = NULL;
    }
}

static void ptr_motion(void *data, struct wl_pointer *p, uint32_t time,
                       wl_fixed_t sx, wl_fixed_t sy) {
    AppCtx *app = data;
    app->ptr_x = wl_fixed_to_double(sx);
    app->ptr_y = wl_fixed_to_double(sy);
    if (app->ptr_pressed && app->active_ptr_edge) {
        edge_surface_on_motion(app->active_ptr_edge, 999, app->ptr_x, app->ptr_y);
    }
}

static void ptr_button(void *data, struct wl_pointer *p, uint32_t serial,
                       uint32_t time, uint32_t button, uint32_t state) {
    AppCtx *app = data;
    if (button != BTN_LEFT) return;

    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (app->active_ptr_edge) {
            app->ptr_pressed = true;
            edge_surface_on_down(app->active_ptr_edge, 999, app->ptr_x, app->ptr_y);
        }
    } else {
        if (app->ptr_pressed && app->active_ptr_edge) {
            int act = edge_surface_on_up(app->active_ptr_edge, 999);
            dispatch_action(app, act);
        }
        app->ptr_pressed = false;
    }
}

static void ptr_axis(void *data, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static void ptr_frame(void *data, struct wl_pointer *p) {}
static void ptr_axis_source(void *data, struct wl_pointer *p, uint32_t s) {}
static void ptr_axis_stop(void *data, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void ptr_axis_discrete(void *data, struct wl_pointer *p, uint32_t a, int32_t d) {}

static const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_source,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
};

/* --- wl_seat --- */
static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    AppCtx *app = data;
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app->touch) {
        app->touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(app->touch, &touch_listener, app);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && app->touch) {
        wl_touch_destroy(app->touch);
        app->touch = NULL;
    }

    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->pointer) {
        app->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app->pointer, &ptr_listener, app);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && app->pointer) {
        wl_pointer_destroy(app->pointer);
        app->pointer = NULL;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_caps,
    .name = seat_name,
};

/* --- wl_registry --- */
static void reg_global(void *data, struct wl_registry *reg, uint32_t id,
                       const char *iface, uint32_t ver) {
    AppCtx *app = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t v = ver < 4 ? ver : 4;
        app->g.compositor = wl_registry_bind(reg, id, &wl_compositor_interface, v);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        app->g.shm = wl_registry_bind(reg, id, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        uint32_t v = ver < 7 ? ver : 7;
        app->seat = wl_registry_bind(reg, id, &wl_seat_interface, v);
        wl_seat_add_listener(app->seat, &seat_listener, app);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !app->g.output) {
        app->g.output = wl_registry_bind(reg, id, &wl_output_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        uint32_t v = ver < 4 ? ver : 4;
        app->g.layer_shell = wl_registry_bind(reg, id, &zwlr_layer_shell_v1_interface, v);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        app->vkbd_mgr = wl_registry_bind(reg, id, &zwp_virtual_keyboard_manager_v1_interface, 1);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t id) {
    (void)data; (void)reg; (void)id;
}

static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static int acquire_pid_lock(const char *pid_path) {
    int fd = open(pid_path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) return -1;
    struct flock fl = {
        .l_type = F_WRLCK,
        .l_whence = SEEK_SET,
        .l_start = 0,
        .l_len = 0,
    };
    if (fcntl(fd, F_SETLK, &fl) < 0) {
        close(fd);
        return -1;
    }
    if (ftruncate(fd, 0) == 0) {
        char buf[32];
        int n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
        if (n > 0) {
            ssize_t wr = write(fd, buf, (size_t)n);
            (void)wr;
        }
    }
    return fd;
}

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp/runtime-root";
    char pid_path[256];
    snprintf(pid_path, sizeof(pid_path), "%s/tablet_gestures.pid", rt);
    int lock_fd = acquire_pid_lock(pid_path);
    if (lock_fd < 0) {
        fprintf(stderr, "[tablet-gestures] Ya hay otra instancia ejecutandose.\n");
        return 0;
    }

    AppCtx app;
    memset(&app, 0, sizeof(app));

    app.g.display = wl_display_connect(NULL);
    if (!app.g.display) {
        fprintf(stderr, "[tablet-gestures] No se pudo conectar al display Wayland.\n");
        close(lock_fd);
        return 1;
    }

    app.registry = wl_display_get_registry(app.g.display);
    wl_registry_add_listener(app.registry, &reg_listener, &app);
    wl_display_roundtrip(app.g.display);
    wl_display_roundtrip(app.g.display);

    if (!app.g.compositor || !app.g.shm || !app.g.layer_shell ||
        !app.seat || !app.vkbd_mgr) {
        fprintf(stderr, "[tablet-gestures] Faltan interfaces Wayland requeridas.\n");
        return 1;
    }

    if (!virt_kbd_init(&app.vkbd, app.vkbd_mgr, app.seat)) {
        fprintf(stderr, "[tablet-gestures] Error inicializando teclado virtual.\n");
        return 1;
    }

    if (!edge_surface_init(&app.left, &app, EDGE_LEFT) ||
        !edge_surface_init(&app.right, &app, EDGE_RIGHT) ||
        !edge_surface_init(&app.bottom, &app, EDGE_BOTTOM)) {
        fprintf(stderr, "[tablet-gestures] Error creando superficies de borde.\n");
        return 1;
    }

    fprintf(stderr, "[tablet-gestures] Iniciado (izq/der: %dpx hit, %.0fpx back; inferior: arriba=Overview, izq/der=Alt+Tab).\n",
            EDGE_HIT_WIDTH, EDGE_TRIGGER_PX);

    int wl_fd = wl_display_get_fd(app.g.display);
    while (g_running) {
        while (wl_display_prepare_read(app.g.display) != 0) {
            if (wl_display_dispatch_pending(app.g.display) < 0) {
                g_running = 0;
                break;
            }
        }
        if (!g_running) break;

        if (wl_display_flush(app.g.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(app.g.display);
            break;
        }

        uint64_t now = monotonic_ms();
        bool animating = edge_surface_tick(&app.left, now) |
                         edge_surface_tick(&app.right, now) |
                         edge_surface_tick(&app.bottom, now);

        if (app.left.dirty) edge_surface_render(&app.left);
        if (app.right.dirty) edge_surface_render(&app.right);
        if (app.bottom.dirty) edge_surface_render(&app.bottom);
        if (wl_display_flush(app.g.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(app.g.display);
            break;
        }

        struct pollfd pfd = { .fd = wl_fd, .events = POLLIN };
        int timeout = animating ? 16 : -1;
        int ret = poll(&pfd, 1, timeout);
        if (ret < 0) {
            wl_display_cancel_read(app.g.display);
            if (errno == EINTR) continue;
            break;
        }
        if (ret > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(app.g.display) < 0) break;
            if (wl_display_dispatch_pending(app.g.display) < 0) break;
        } else {
            wl_display_cancel_read(app.g.display);
        }
        if (pfd.revents & (POLLERR | POLLHUP)) {
            break;
        }
        if (wl_display_get_error(app.g.display) != 0) {
            break;
        }
    }

    edge_surface_destroy(&app.left);
    edge_surface_destroy(&app.right);
    edge_surface_destroy(&app.bottom);
    virt_kbd_destroy(&app.vkbd);
    if (app.touch) wl_touch_destroy(app.touch);
    if (app.pointer) wl_pointer_destroy(app.pointer);
    if (app.seat) wl_seat_destroy(app.seat);
    if (app.vkbd_mgr) zwp_virtual_keyboard_manager_v1_destroy(app.vkbd_mgr);
    if (app.g.layer_shell) zwlr_layer_shell_v1_destroy(app.g.layer_shell);
    if (app.g.output) wl_output_destroy(app.g.output);
    if (app.g.shm) wl_shm_destroy(app.g.shm);
    if (app.g.compositor) wl_compositor_destroy(app.g.compositor);
    if (app.registry) wl_registry_destroy(app.registry);
    wl_display_disconnect(app.g.display);

    unlink(pid_path);
    close(lock_fd);
    return 0;
}
