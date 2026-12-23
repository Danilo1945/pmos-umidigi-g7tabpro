/*
 * tablet-rotate-suggest: Botón flotante de sugerencia de rotación estilo Android/Xiaomi.
 *
 * Lee el acelerómetro del SCP Sensor Hub (/dev/hf_manager, sensor_type=1) a 4 Hz
 * únicamente cuando la pantalla DSI-1 está encendida. Cuando la orientación física
 * difiere de la orientación actual de Wayland (vertical 180° vs horizontal 90°),
 * muestra una burbuja circular oscura en la esquina inferior izquierda durante 5 s.
 * Al tocarla aplica la rotación vía wlr-randr; si no se toca, desaparece sola.
 */

#include <cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BTN_SIZE         64
#define MARGIN_LEFT      24
#define MARGIN_BOTTOM    36
#define SHOW_DURATION_MS 5000
#define FADE_OUT_MS      320
#define ANIM_IN_MS       280
#define ACCEL_DELAY_NS   250000000LL /* 250 ms = 4 Hz */
#define HF_CMD_SIZE      52
#define HF_EVENT_SIZE    38

enum orient_kind {
    ORIENT_UNKNOWN = 0,
    ORIENT_PORTRAIT = 1,   /* DSI-1 transform 180 */
    ORIENT_LANDSCAPE = 2,  /* DSI-1 transform 90 */
};

typedef struct __attribute__((packed)) {
    int64_t timestamp;
    uint8_t sensor_type;
    uint8_t accurancy;
    uint8_t action;
    uint8_t padding;
    int32_t word[6];
    uint16_t extra;
} hf_event_t;

static volatile sig_atomic_t g_running = 1;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_touch *touch;
    struct wl_output *output;
    struct zwlr_layer_shell_v1 *layer_shell;

    /* Overlay surface */
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool visible;
    bool configured;
    uint32_t width;
    uint32_t height;

    /* SHM buffer */
    struct wl_buffer *buffer;
    void *shm_data;
    size_t shm_size;

    /* Orientation state */
    enum orient_kind current_screen_orient;
    enum orient_kind phys_orient;
    enum orient_kind candidate_orient;
    int candidate_count;
    enum orient_kind suggested_orient;
    enum orient_kind dismissed_orient;
    int64_t show_start_ms;
    bool swap_axes;

    /* Sensor state */
    int hf_fd;
    bool accel_enabled;
    bool screen_on;
    int64_t last_dpms_check_ms;
    double smooth_x;
    double smooth_y;
    double smooth_z;
    bool smooth_init;

    /* Pointer tracking */
    bool pointer_inside;
} app_t;

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

/* --- SHM helpers --- */

static int create_shm_file(size_t size) {
    char name[64];
    snprintf(name, sizeof(name), "/tablet-rot-shm-%d-%ld", getpid(), (long)now_ms());
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    shm_unlink(name);
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void destroy_shm_buffer(app_t *app) {
    if (app->buffer) {
        wl_buffer_destroy(app->buffer);
        app->buffer = NULL;
    }
    if (app->shm_data && app->shm_data != MAP_FAILED) {
        munmap(app->shm_data, app->shm_size);
        app->shm_data = NULL;
        app->shm_size = 0;
    }
}

static bool ensure_shm_buffer(app_t *app, uint32_t w, uint32_t h) {
    size_t stride = (size_t)w * 4;
    size_t size = stride * (size_t)h;
    if (app->buffer && app->shm_size == size) return true;
    destroy_shm_buffer(app);
    int fd = create_shm_file(size);
    if (fd < 0) return false;
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)size);
    app->buffer = wl_shm_pool_create_buffer(pool, 0, (int32_t)w, (int32_t)h,
                                            (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    app->shm_data = data;
    app->shm_size = size;
    return app->buffer != NULL;
}

/* --- Drawing (Xiaomi / Android style dark circular rotation button) --- */

static void draw_button(app_t *app, int64_t t_ms) {
    if (!app->visible || !app->configured || !app->surface) return;
    uint32_t w = app->width ? app->width : BTN_SIZE;
    uint32_t h = app->height ? app->height : BTN_SIZE;
    if (!ensure_shm_buffer(app, w, h)) return;

    int64_t elapsed = t_ms - app->show_start_ms;
    double alpha = 1.0;
    if (elapsed < 140) {
        alpha = (double)elapsed / 140.0;
    } else if (elapsed > SHOW_DURATION_MS - FADE_OUT_MS) {
        double rem = (double)(SHOW_DURATION_MS - elapsed) / (double)FADE_OUT_MS;
        alpha = rem > 0.0 ? rem : 0.0;
    }

    double rot_angle = 0.0;
    if (elapsed < ANIM_IN_MS) {
        double p = (double)elapsed / (double)ANIM_IN_MS;
        /* Ease-out cubic */
        double e = 1.0 - pow(1.0 - p, 3.0);
        rot_angle = (-M_PI / 2.0) * (1.0 - e);
    }

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        (unsigned char *)app->shm_data, CAIRO_FORMAT_ARGB32,
        (int)w, (int)h, (int)w * 4);
    cairo_t *cr = cairo_create(cs);

    /* Clear transparent */
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    double cx = w * 0.5;
    double cy = h * 0.5;
    double r = (w < h ? w : h) * 0.5 - 2.0;

    /* Dark circular background */
    cairo_arc(cr, cx, cy, r, 0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, 0.08, 0.08, 0.09, 0.88 * alpha);
    cairo_fill_preserve(cr);

    /* Subtle rim */
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16 * alpha);
    cairo_set_line_width(cr, 1.4);
    cairo_stroke(cr);

    /* White Android/Xiaomi style 2-arrow rectangular loop icon */
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, rot_angle);

    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.96 * alpha);
    cairo_set_line_width(cr, 2.8);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    double bw = 9.0;  /* half-width of rectangle */
    double bh = 12.5; /* half-height of rectangle */
    double ah = 4.2;  /* arrowhead size */

    /* Top-left -> Top-right arrow */
    cairo_move_to(cr, -bw, bh * 0.35);
    cairo_line_to(cr, -bw, -bh);
    cairo_line_to(cr, bw * 0.65, -bh);
    cairo_stroke(cr);

    /* Top arrowhead pointing right */
    cairo_move_to(cr, bw * 0.65 - ah, -bh - ah * 0.85);
    cairo_line_to(cr, bw * 0.65 + 0.8, -bh);
    cairo_line_to(cr, bw * 0.65 - ah, -bh + ah * 0.85);
    cairo_stroke(cr);

    /* Bottom-right -> Bottom-left arrow */
    cairo_move_to(cr, bw, -bh * 0.35);
    cairo_line_to(cr, bw, bh);
    cairo_line_to(cr, -bw * 0.65, bh);
    cairo_stroke(cr);

    /* Bottom arrowhead pointing left */
    cairo_move_to(cr, -bw * 0.65 + ah, bh - ah * 0.85);
    cairo_line_to(cr, -bw * 0.65 - 0.8, bh);
    cairo_line_to(cr, -bw * 0.65 + ah, bh + ah * 0.85);
    cairo_stroke(cr);

    cairo_restore(cr);

    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    wl_surface_attach(app->surface, app->buffer, 0, 0);
    wl_surface_damage_buffer(app->surface, 0, 0, (int32_t)w, (int32_t)h);
    wl_surface_commit(app->surface);
    wl_display_flush(app->display);
}

/* --- Layer surface show/hide --- */

static void hide_button(app_t *app) {
    if (!app->visible) return;
    app->visible = false;
    app->configured = false;
    app->pointer_inside = false;
    if (app->layer_surface) {
        zwlr_layer_surface_v1_destroy(app->layer_surface);
        app->layer_surface = NULL;
    }
    if (app->surface) {
        wl_surface_destroy(app->surface);
        app->surface = NULL;
    }
    wl_display_flush(app->display);
}

static void layer_surface_configure(void *data,
                                    struct zwlr_layer_surface_v1 *ls,
                                    uint32_t serial, uint32_t w, uint32_t h) {
    app_t *app = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    app->width = w ? w : BTN_SIZE;
    app->height = h ? h : BTN_SIZE;
    app->configured = true;
    draw_button(app, now_ms());
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    app_t *app = data;
    (void)ls;
    hide_button(app);
}

static const struct zwlr_layer_surface_v1_listener g_layer_listener = {
    .configure = layer_surface_configure,
    .closed = layer_surface_closed,
};

static void show_button(app_t *app, enum orient_kind target) {
    if (!app->compositor || !app->layer_shell || !app->shm) return;
    if (app->visible) hide_button(app);

    app->suggested_orient = target;
    app->show_start_ms = now_ms();
    app->visible = true;
    app->configured = false;
    app->width = BTN_SIZE;
    app->height = BTN_SIZE;

    app->surface = wl_compositor_create_surface(app->compositor);
    app->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        app->layer_shell, app->surface, app->output,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "rotate-suggest");
    zwlr_layer_surface_v1_set_size(app->layer_surface, BTN_SIZE, BTN_SIZE);
    zwlr_layer_surface_v1_set_anchor(
        app->layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    zwlr_layer_surface_v1_set_margin(app->layer_surface, 0, 0, MARGIN_BOTTOM, MARGIN_LEFT);
    zwlr_layer_surface_v1_set_exclusive_zone(app->layer_surface, 0);
    zwlr_layer_surface_v1_set_keyboard_interactivity(app->layer_surface, 0);
    zwlr_layer_surface_v1_add_listener(app->layer_surface, &g_layer_listener, app);
    wl_surface_commit(app->surface);
    wl_display_flush(app->display);
}

/* --- Apply rotation on click/tap --- */

static void apply_suggested_rotation(app_t *app) {
    enum orient_kind target = app->suggested_orient;
    hide_button(app);
    if (target != ORIENT_PORTRAIT && target != ORIENT_LANDSCAPE) return;

    const char *tf = (target == ORIENT_LANDSCAPE) ? "90" : "180";
    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "wlr-randr --output DSI-1 --transform %s >/dev/null 2>&1 &", tf);
    int rc = system(cmd);
    (void)rc;
    app->dismissed_orient = ORIENT_UNKNOWN;
    fprintf(stderr, "[rotate-suggest] Aplicando rotación -> DSI-1 transform %s\n", tf);
}

/* --- Wayland input & output listeners --- */

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    app_t *app = data;
    (void)p; (void)serial; (void)sx; (void)sy;
    app->pointer_inside = (surface && surface == app->surface);
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface) {
    app_t *app = data;
    (void)p; (void)serial; (void)surface;
    app->pointer_inside = false;
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time,
                           wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)p; (void)time; (void)sx; (void)sy;
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
                           uint32_t time, uint32_t button, uint32_t state) {
    app_t *app = data;
    (void)p; (void)serial; (void)time; (void)button;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && app->visible && app->pointer_inside) {
        apply_suggested_rotation(app);
    }
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time,
                         uint32_t axis, wl_fixed_t value) {
    (void)data; (void)p; (void)time; (void)axis; (void)value;
}

static void pointer_frame(void *data, struct wl_pointer *p) { (void)data; (void)p; }
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t s) { (void)data; (void)p; (void)s; }
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)data; (void)p; (void)t; (void)a; }
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t a, int32_t d) { (void)data; (void)p; (void)a; (void)d; }

static const struct wl_pointer_listener g_pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

static void touch_down(void *data, struct wl_touch *t, uint32_t serial,
                       uint32_t time, struct wl_surface *surface,
                       int32_t id, wl_fixed_t x, wl_fixed_t y) {
    app_t *app = data;
    (void)t; (void)serial; (void)time; (void)id; (void)x; (void)y;
    if (app->visible && surface && surface == app->surface) {
        apply_suggested_rotation(app);
    }
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
    (void)data; (void)t; (void)serial; (void)time; (void)id;
}
static void touch_motion(void *data, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)data; (void)t; (void)time; (void)id; (void)x; (void)y;
}
static void touch_frame(void *data, struct wl_touch *t) { (void)data; (void)t; }
static void touch_cancel(void *data, struct wl_touch *t) { (void)data; (void)t; }

static const struct wl_touch_listener g_touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    app_t *app = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->pointer) {
        app->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app->pointer, &g_pointer_listener, app);
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app->touch) {
        app->touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(app->touch, &g_touch_listener, app);
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener g_seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

static void output_geometry(void *data, struct wl_output *output,
                            int32_t x, int32_t y, int32_t pw, int32_t ph,
                            int32_t subpixel, const char *make, const char *model,
                            int32_t transform) {
    app_t *app = data;
    (void)output; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model;
    enum orient_kind prev = app->current_screen_orient;
    if (transform == WL_OUTPUT_TRANSFORM_90 || transform == WL_OUTPUT_TRANSFORM_270) {
        app->current_screen_orient = ORIENT_LANDSCAPE;
    } else {
        app->current_screen_orient = ORIENT_PORTRAIT;
    }
    if (prev != app->current_screen_orient) {
        /* Al cambiar la pantalla, ocultar sugerencia y resetear descartados */
        if (app->visible) hide_button(app);
        app->dismissed_orient = ORIENT_UNKNOWN;
    }
}

static void output_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)f; (void)w; (void)h; (void)r;
}
static void output_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void output_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }

static const struct wl_output_listener g_output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
};

static void registry_global(void *data, struct wl_registry *reg,
                            uint32_t name, const char *iface, uint32_t ver) {
    app_t *app = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        app->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0 && !app->seat) {
        app->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(app->seat, &g_seat_listener, app);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !app->output) {
        app->output = wl_registry_bind(reg, name, &wl_output_interface, ver < 2 ? ver : 2);
        wl_output_add_listener(app->output, &g_output_listener, app);
    }
}

static void registry_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener g_registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* --- SCP /dev/hf_manager accelerometer --- */

static bool is_dsi_screen_on(void) {
    FILE *f = fopen("/sys/class/drm/card0/card0-DSI-1/dpms", "r");
    if (!f) return true;
    char buf[32] = {0};
    bool on = true;
    if (fgets(buf, sizeof(buf), f)) {
        if (strncmp(buf, "Off", 3) == 0) on = false;
    }
    fclose(f);
    return on;
}

static void hf_set_accel(app_t *app, bool enable) {
    if (app->hf_fd < 0 || app->accel_enabled == enable) return;
    uint8_t cmd[HF_CMD_SIZE];
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = 1; /* SENSOR_TYPE_ACCELEROMETER */
    cmd[1] = enable ? 1 : 0;
    if (enable) {
        int64_t delay = ACCEL_DELAY_NS;
        int64_t latency = 0;
        memcpy(cmd + 8, &delay, 8);
        memcpy(cmd + 16, &latency, 8);
    }
    ssize_t r = write(app->hf_fd, cmd, sizeof(cmd));
    if (r >= 0) {
        app->accel_enabled = enable;
        if (!enable) app->smooth_init = false;
    }
}

static void process_accel_sample(app_t *app, int32_t ax, int32_t ay, int32_t az) {
    if (!app->smooth_init) {
        app->smooth_x = ax;
        app->smooth_y = ay;
        app->smooth_z = az;
        app->smooth_init = true;
    } else {
        /* Filtro pasa-bajas suave para eliminar vibraciones */
        app->smooth_x = app->smooth_x * 0.55 + ax * 0.45;
        app->smooth_y = app->smooth_y * 0.55 + ay * 0.45;
        app->smooth_z = app->smooth_z * 0.55 + az * 0.45;
    }

    /* Ignorar si la tablet está prácticamente plana boca arriba/abajo */
    if (fabs(app->smooth_z) > 8200.0) {
        app->candidate_count = 0;
        return;
    }

    double vx = fabs(app->smooth_x);
    double vy = fabs(app->smooth_y);
    if (app->swap_axes) {
        double tmp = vx;
        vx = vy;
        vy = tmp;
    }

    enum orient_kind detected = ORIENT_UNKNOWN;
    if (vy > vx + 2600.0 && vy > 4500.0) {
        detected = ORIENT_PORTRAIT;
    } else if (vx > vy + 2600.0 && vx > 4500.0) {
        detected = ORIENT_LANDSCAPE;
    } else {
        return;
    }

    if (detected == app->candidate_orient) {
        if (app->candidate_count < 10) app->candidate_count++;
    } else {
        app->candidate_orient = detected;
        app->candidate_count = 1;
    }

    if (app->candidate_count < 2) return;
    app->phys_orient = detected;

    if (app->current_screen_orient == ORIENT_UNKNOWN) return;

    if (app->phys_orient == app->current_screen_orient) {
        /* Volvió a la orientación actual de pantalla: ocultar y permitir futura sugerencia */
        if (app->visible) hide_button(app);
        app->dismissed_orient = ORIENT_UNKNOWN;
        return;
    }

    /* Orientación física distinta a la pantalla actual */
    if (!app->visible && app->dismissed_orient != app->phys_orient) {
        show_button(app, app->phys_orient);
    }
}

static void drain_hf_events(app_t *app) {
    if (app->hf_fd < 0) return;
    uint8_t buf[HF_EVENT_SIZE * 32];
    for (;;) {
        ssize_t n = read(app->hf_fd, buf, sizeof(buf));
        if (n <= 0) break;
        size_t count = (size_t)n / HF_EVENT_SIZE;
        for (size_t i = 0; i < count; i++) {
            hf_event_t ev;
            memcpy(&ev, buf + i * HF_EVENT_SIZE, sizeof(ev));
            if (ev.sensor_type == 1) {
                process_accel_sample(app, ev.word[0], ev.word[1], ev.word[2]);
            }
        }
    }
}

int main(void) {
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGCHLD, SIG_IGN);

    app_t app;
    memset(&app, 0, sizeof(app));
    app.hf_fd = -1;
    app.screen_on = true;
    app.swap_axes = (getenv("ROTATE_SWAP_AXES") && strcmp(getenv("ROTATE_SWAP_AXES"), "1") == 0);

    app.display = wl_display_connect(NULL);
    if (!app.display) {
        fprintf(stderr, "[rotate-suggest] No se pudo conectar a Wayland.\n");
        return 1;
    }

    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &g_registry_listener, &app);
    wl_display_roundtrip(app.display);
    wl_display_roundtrip(app.display);

    if (!app.compositor || !app.shm || !app.layer_shell) {
        fprintf(stderr, "[rotate-suggest] Faltan interfaces Wayland (layer-shell/shm/compositor).\n");
        return 1;
    }

    app.hf_fd = open("/dev/hf_manager", O_RDWR | O_NONBLOCK);
    if (app.hf_fd < 0) {
        fprintf(stderr, "[rotate-suggest] Aviso: /dev/hf_manager no disponible (%s).\n", strerror(errno));
    } else {
        app.screen_on = is_dsi_screen_on();
        if (app.screen_on) hf_set_accel(&app, true);
    }

    fprintf(stderr, "[rotate-suggest] Iniciado (screen_orient=%d, hf_fd=%d, swap_axes=%d)\n",
            (int)app.current_screen_orient, app.hf_fd, (int)app.swap_axes);

    int wl_fd = wl_display_get_fd(app.display);

    while (g_running) {
        while (wl_display_prepare_read(app.display) != 0) {
            wl_display_dispatch_pending(app.display);
        }
        wl_display_flush(app.display);

        struct pollfd pfds[2];
        int nfds = 1;
        pfds[0].fd = wl_fd;
        pfds[0].events = POLLIN;
        if (app.hf_fd >= 0 && app.accel_enabled) {
            pfds[1].fd = app.hf_fd;
            pfds[1].events = POLLIN;
            nfds = 2;
        }

        int timeout_ms = 500;
        if (app.visible) {
            int64_t elapsed = now_ms() - app.show_start_ms;
            if (elapsed < ANIM_IN_MS || elapsed > SHOW_DURATION_MS - FADE_OUT_MS) {
                timeout_ms = 16; /* ~60 fps durante animación de entrada y fade-out */
            } else {
                timeout_ms = 100;
            }
        }

        int pr = poll(pfds, (nfds_t)nfds, timeout_ms);
        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            wl_display_read_events(app.display);
            wl_display_dispatch_pending(app.display);
        } else {
            wl_display_cancel_read(app.display);
            wl_display_dispatch_pending(app.display);
        }

        if (pr > 0 && nfds == 2 && (pfds[1].revents & POLLIN)) {
            drain_hf_events(&app);
        }

        int64_t t = now_ms();

        /* Comprobar DPMS cada 1.2s para apagar acelerómetro con pantalla apagada */
        if (app.hf_fd >= 0 && (t - app.last_dpms_check_ms) >= 1200) {
            app.last_dpms_check_ms = t;
            bool on = is_dsi_screen_on();
            if (on != app.screen_on) {
                app.screen_on = on;
                hf_set_accel(&app, on);
                if (!on && app.visible) hide_button(&app);
            }
        }

        /* Animación y auto-ocultado tras SHOW_DURATION_MS */
        if (app.visible) {
            int64_t elapsed = t - app.show_start_ms;
            if (elapsed >= SHOW_DURATION_MS) {
                app.dismissed_orient = app.suggested_orient;
                hide_button(&app);
            } else if (elapsed < ANIM_IN_MS + 32 || elapsed >= SHOW_DURATION_MS - FADE_OUT_MS) {
                draw_button(&app, t);
            }
        }
    }

    hide_button(&app);
    hf_set_accel(&app, false);
    if (app.hf_fd >= 0) close(app.hf_fd);
    destroy_shm_buffer(&app);
    if (app.display) wl_display_disconnect(app.display);
    return 0;
}
