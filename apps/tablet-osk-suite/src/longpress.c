#include "longpress.h"
#include "bubble.h"
#include "input_virt.h"
#include "keyboard.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define LONGPRESS_MS        500
#define LONGPRESS_MOVE_TOL  45

#define TEST_BIT(arr, bit) (((arr)[(bit) / 8] >> ((bit) % 8)) & 1)

struct LongPressState {
    int ev_fd;
    int timer_fd;

    int32_t min_x;
    int32_t max_x;
    int32_t min_y;
    int32_t max_y;

    int cur_slot;
    int active_slots;
    bool slot_active[MAX_TOUCHES];

    bool tracking;
    bool need_init_pos;
    bool fired;
    bool pending_click;
    int32_t start_x;
    int32_t start_y;
    int32_t cur_x;
    int32_t cur_y;
};

static void arm_timer(int tfd, int ms) {
    if (tfd < 0) return;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    if (ms > 0) {
        its.it_value.tv_sec = ms / 1000;
        its.it_value.tv_nsec = (long)(ms % 1000) * 1000000L;
    }
    timerfd_settime(tfd, 0, &its, NULL);
}

static bool is_touchscreen_dev(int fd, struct LongPressState *lp) {
    uint8_t ev_bits[(EV_MAX + 7) / 8] = {0};
    uint8_t abs_bits[(ABS_MAX + 7) / 8] = {0};
    uint8_t prop_bits[(INPUT_PROP_MAX + 7) / 8] = {0};

    if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0) return false;
    if (!TEST_BIT(ev_bits, EV_ABS)) return false;

    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) < 0) return false;
    if (!TEST_BIT(abs_bits, ABS_MT_POSITION_X) || !TEST_BIT(abs_bits, ABS_MT_POSITION_Y)) {
        return false;
    }

    if (ioctl(fd, EVIOCGPROP(sizeof(prop_bits)), prop_bits) >= 0) {
        if (!TEST_BIT(prop_bits, INPUT_PROP_DIRECT)) {
            /* Prefer direct touchscreens over touchpads if available */
            return false;
        }
    }

    struct input_absinfo ax, ay;
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) < 0) return false;
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) < 0) return false;
    if (ax.maximum <= ax.minimum || ay.maximum <= ay.minimum) return false;

    lp->min_x = ax.minimum;
    lp->max_x = ax.maximum;
    lp->min_y = ay.minimum;
    lp->max_y = ay.maximum;
    return true;
}

static int find_touchscreen_fd(struct LongPressState *lp) {
    for (int i = 0; i < 16; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (is_touchscreen_dev(fd, lp)) {
            char name[128] = "unknown";
            ioctl(fd, EVIOCGNAME(sizeof(name)), name);
            fprintf(stderr, "[tablet-osk] Long-press touchscreen: %s (%s) [%d..%d x %d..%d]\n",
                    path, name, lp->min_x, lp->max_x, lp->min_y, lp->max_y);
            return fd;
        }
        close(fd);
    }
    return -1;
}

bool longpress_init(AppState *app) {
    struct LongPressState *lp = calloc(1, sizeof(*lp));
    if (!lp) return false;
    lp->ev_fd = -1;
    lp->timer_fd = -1;

    lp->ev_fd = find_touchscreen_fd(lp);
    if (lp->ev_fd < 0) {
        fprintf(stderr, "[tablet-osk] Aviso: no se encontro touchscreen evdev para long-press.\n");
        free(lp);
        return false;
    }

    lp->timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (lp->timer_fd < 0) {
        close(lp->ev_fd);
        free(lp);
        return false;
    }

    app->longpress = lp;
    return true;
}

void longpress_destroy(AppState *app) {
    struct LongPressState *lp = app->longpress;
    if (!lp) return;
    if (lp->timer_fd >= 0) close(lp->timer_fd);
    if (lp->ev_fd >= 0) close(lp->ev_fd);
    free(lp);
    app->longpress = NULL;
}

int longpress_get_ev_fd(AppState *app) {
    return (app && app->longpress) ? app->longpress->ev_fd : -1;
}

int longpress_get_timer_fd(AppState *app) {
    return (app && app->longpress) ? app->longpress->timer_fd : -1;
}

static void evdev_to_norm(AppState *app, struct LongPressState *lp,
                          int32_t raw_x, int32_t raw_y,
                          double *out_nx, double *out_ny) {
    double rx = (double)(raw_x - lp->min_x) / (double)(lp->max_x - lp->min_x);
    double ry = (double)(raw_y - lp->min_y) / (double)(lp->max_y - lp->min_y);
    if (rx < 0.0) rx = 0.0; else if (rx > 1.0) rx = 1.0;
    if (ry < 0.0) ry = 0.0; else if (ry > 1.0) ry = 1.0;

    double nx = rx, ny = ry;
    switch (app->output_transform) {
        case WL_OUTPUT_TRANSFORM_NORMAL:
            nx = 1.0 - rx;
            ny = 1.0 - ry;
            break;
        case WL_OUTPUT_TRANSFORM_90:
            nx = 1.0 - ry;
            ny = rx;
            break;
        case WL_OUTPUT_TRANSFORM_180:
            nx = rx;
            ny = ry;
            break;
        case WL_OUTPUT_TRANSFORM_270:
            nx = ry;
            ny = 1.0 - rx;
            break;
        default:
            break;
    }
    *out_nx = nx;
    *out_ny = ny;
}

static void emit_right_click(AppState *app, struct LongPressState *lp) {
    double nx = 0.0, ny = 0.0;
    evdev_to_norm(app, lp, lp->cur_x, lp->cur_y, &nx, &ny);

    uint32_t ax = (uint32_t)(nx * 10000.0);
    uint32_t ay = (uint32_t)(ny * 10000.0);
    fprintf(stderr, "[tablet-osk] Long-press (on release) -> BTN_RIGHT at (%.3f, %.3f) transform=%d\n",
            nx, ny, (int)app->output_transform);
    usleep(35000);
    input_virt_pointer_motion_abs(app, ax, ay, 10000, 10000);
    usleep(8000);
    input_virt_pointer_button(app, BTN_RIGHT, true);
    usleep(20000);
    input_virt_pointer_button(app, BTN_RIGHT, false);
}

static void cancel_tracking(struct LongPressState *lp) {
    if (lp->tracking) {
        lp->tracking = false;
        arm_timer(lp->timer_fd, 0);
    }
}

void longpress_on_evdev_ready(AppState *app) {
    struct LongPressState *lp = app->longpress;
    if (!lp || lp->ev_fd < 0) return;

    struct input_event evs[64];
    for (;;) {
        ssize_t n = read(lp->ev_fd, evs, sizeof(evs));
        if (n <= 0) break;
        int count = (int)(n / (ssize_t)sizeof(struct input_event));
        for (int i = 0; i < count; i++) {
            struct input_event *e = &evs[i];
            if (e->type == EV_ABS) {
                if (e->code == ABS_MT_SLOT) {
                    if (e->value >= 0 && e->value < MAX_TOUCHES) {
                        lp->cur_slot = e->value;
                    }
                } else if (e->code == ABS_MT_TRACKING_ID) {
                    int s = lp->cur_slot;
                    if (e->value >= 0) {
                        if (!lp->slot_active[s]) {
                            lp->slot_active[s] = true;
                            lp->active_slots++;
                        }
                        if (lp->active_slots == 1 && s == 0) {
                            lp->tracking = true;
                            lp->need_init_pos = true;
                            lp->fired = false;
                            lp->pending_click = false;
                            arm_timer(lp->timer_fd, LONGPRESS_MS);
                        } else {
                            cancel_tracking(lp);
                        }
                    } else {
                        if (lp->slot_active[s]) {
                            lp->slot_active[s] = false;
                            if (lp->active_slots > 0) lp->active_slots--;
                        }
                        if (lp->active_slots == 0) {
                            bool was_pending = lp->pending_click;
                            cancel_tracking(lp);
                            if (was_pending) {
                                lp->pending_click = false;
                                emit_right_click(app, lp);
                            } else if (now_ms() - app->last_own_touch_ms > 120) {
                                double nx = 0.0, ny = 0.0;
                                evdev_to_norm(app, lp, lp->cur_x, lp->cur_y, &nx, &ny);
                                int sw = app->screen_w > 0 ? app->screen_w : 1200;
                                int sh = app->screen_h > 0 ? app->screen_h : 1920;
                                double lx = nx * (double)sw;
                                double ly = ny * (double)sh;
                                if (bubble_hit_screen_point(app, lx, ly, 32)) {
                                    /* Una alerta/modal OVERLAY robó el toque sobre la burbuja: re-elevar encima */
                                    fprintf(stderr, "[tablet-osk] Burbuja tapada por alerta modal en (%.0f, %.0f): elevando encima.\n", lx, ly);
                                    bubble_raise(app, true);
                                    keyboard_raise_if_visible(app);
                                    wl_display_flush(app->display);
                                } else if (keyboard_hit_screen_point(app, lx, ly, 16)) {
                                    /* Una alerta/modal OVERLAY robó el toque sobre el teclado: re-elevar encima */
                                    fprintf(stderr, "[tablet-osk] Teclado tapado por alerta modal en (%.0f, %.0f): elevando encima.\n", lx, ly);
                                    bubble_raise(app, false);
                                    keyboard_raise_if_visible(app);
                                    wl_display_flush(app->display);
                                } else {
                                    /* Toque externo (ej. abrir alerta Wi-Fi/Polkit): re-elevar burbuja/teclado encima del modal (swap atómico sin parpadeo) */
                                    app_schedule_overlay_raise(app, 320);
                                }
                            }
                        }
                    }
                } else if (e->code == ABS_MT_POSITION_X && lp->cur_slot == 0) {
                    lp->cur_x = e->value;
                    if (lp->tracking && !lp->need_init_pos &&
                        abs(lp->cur_x - lp->start_x) > LONGPRESS_MOVE_TOL) {
                        cancel_tracking(lp);
                    }
                } else if (e->code == ABS_MT_POSITION_Y && lp->cur_slot == 0) {
                    lp->cur_y = e->value;
                    if (lp->tracking && !lp->need_init_pos &&
                        abs(lp->cur_y - lp->start_y) > LONGPRESS_MOVE_TOL) {
                        cancel_tracking(lp);
                    }
                }
            } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
                if (lp->tracking && lp->need_init_pos) {
                    lp->start_x = lp->cur_x;
                    lp->start_y = lp->cur_y;
                    lp->need_init_pos = false;
                }
            }
        }
    }
}

void longpress_on_timer_ready(AppState *app) {
    struct LongPressState *lp = app->longpress;
    if (!lp || lp->timer_fd < 0) return;

    uint64_t exp = 0;
    if (read(lp->timer_fd, &exp, sizeof(exp)) <= 0) return;
    if (!lp->tracking || lp->fired || lp->active_slots != 1) return;

    /* Do not fire if touch landed on tablet-osk-suite surfaces */
    if (now_ms() - app->last_own_touch_ms < (uint64_t)(LONGPRESS_MS + 250)) {
        lp->tracking = false;
        return;
    }

    lp->fired = true;
    lp->tracking = false;
    lp->pending_click = true;
    fprintf(stderr, "[tablet-osk] Long-press armed (suelta el dedo para menu)\n");
}
