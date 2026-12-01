#include "edge_surface.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <cairo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* Forward-declare minimal AppCtx fields we need via accessor or header */
struct AppGlobals {
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wl_output *output;
};

extern struct AppGlobals *app_get_globals(struct AppCtx *ctx);

static void buf_release(void *data, struct wl_buffer *wl_buffer) {
    ShmBuf *b = data;
    b->busy = false;
}

static const struct wl_buffer_listener buf_listener = {
    .release = buf_release,
};

static int create_shm_fd(size_t size) {
    int fd = memfd_create("tablet-gestures-shm", MFD_CLOEXEC);
    if (fd < 0) {
        char path[] = "/dev/shm/tablet-gest-XXXXXX";
        fd = mkstemp(path);
        if (fd >= 0) unlink(path);
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void destroy_buf(ShmBuf *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static bool ensure_buf(struct wl_shm *shm, ShmBuf *b, int w, int h) {
    if (b->wl_buf && b->width == w && b->height == h) return true;
    destroy_buf(b);
    if (w <= 0 || h <= 0) return false;

    int stride = w * 4;
    size_t size = (size_t)stride * (size_t)h;
    int fd = create_shm_fd(size);
    if (fd < 0) return false;

    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return false;
    }

    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    b->wl_buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    b->data = data;
    b->size = size;
    b->width = w;
    b->height = h;
    b->stride = stride;
    b->busy = false;
    wl_buffer_add_listener(b->wl_buf, &buf_listener, b);
    return true;
}

static void update_input_region(EdgeSurface *s) {
    struct AppGlobals *g = app_get_globals(s->ctx);
    if (!g->compositor || !s->wl_surface || s->cfg_w <= 0 || s->cfg_h <= 0) return;

    struct wl_region *reg = wl_compositor_create_region(g->compositor);
    if (!reg) return;

    int hit_w = EDGE_HIT_WIDTH;
    if (hit_w > s->cfg_w) hit_w = s->cfg_w;

    if (s->side == EDGE_LEFT) {
        wl_region_add(reg, 0, 0, hit_w, s->cfg_h);
    } else if (s->side == EDGE_RIGHT) {
        wl_region_add(reg, s->cfg_w - hit_w, 0, hit_w, s->cfg_h);
    } else {
        int hit_h = 42;
        if (hit_h > s->cfg_h) hit_h = s->cfg_h;
        wl_region_add(reg, 0, s->cfg_h - hit_h, s->cfg_w, hit_h);
    }
    wl_surface_set_input_region(s->wl_surface, reg);
    wl_region_destroy(reg);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
    EdgeSurface *s = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    s->cfg_w = (int)w;
    s->cfg_h = (int)h;
    s->configured = true;
    s->cleared_once = false;
    s->dirty = true;
    update_input_region(s);
    edge_surface_render(s);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    EdgeSurface *s = data;
    s->configured = false;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

bool edge_surface_init(EdgeSurface *s, struct AppCtx *ctx, EdgeSide side) {
    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->side = side;
    s->touch_id = -1;

    struct AppGlobals *g = app_get_globals(ctx);
    if (!g->compositor || !g->layer_shell) return false;

    s->wl_surface = wl_compositor_create_surface(g->compositor);
    if (!s->wl_surface) return false;
    wl_surface_set_user_data(s->wl_surface, s);

    const char *ns = (s->side == EDGE_LEFT) ? "tablet-gesture-left"
                   : (s->side == EDGE_RIGHT) ? "tablet-gesture-right"
                                             : "tablet-gesture-bottom";
    s->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        g->layer_shell, s->wl_surface, g->output,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP, ns);
    if (!s->layer_surface) {
        wl_surface_destroy(s->wl_surface);
        s->wl_surface = NULL;
        return false;
    }

    if (s->side == EDGE_BOTTOM) {
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        zwlr_layer_surface_v1_add_listener(s->layer_surface, &layer_listener, s);
        zwlr_layer_surface_v1_set_anchor(s->layer_surface, anchor);
        zwlr_layer_surface_v1_set_size(s->layer_surface, 0, EDGE_VISUAL_WIDTH);
        zwlr_layer_surface_v1_set_margin(s->layer_surface, 0, 80, 0, 80);
    } else {
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                          (s->side == EDGE_LEFT ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
                                                : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_add_listener(s->layer_surface, &layer_listener, s);
        zwlr_layer_surface_v1_set_anchor(s->layer_surface, anchor);
        zwlr_layer_surface_v1_set_size(s->layer_surface, EDGE_VISUAL_WIDTH, 0);
        /* Leave top bar (80px) and bottom gesture/dock area (64px) free */
        zwlr_layer_surface_v1_set_margin(s->layer_surface, 80, 0, 64, 0);
    }
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        s->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    wl_surface_commit(s->wl_surface);
    wl_display_roundtrip(g->display);
    return true;
}

void edge_surface_destroy(EdgeSurface *s) {
    if (!s) return;
    destroy_buf(&s->bufs[0]);
    destroy_buf(&s->bufs[1]);
    if (s->layer_surface) zwlr_layer_surface_v1_destroy(s->layer_surface);
    if (s->wl_surface) wl_surface_destroy(s->wl_surface);
    memset(s, 0, sizeof(*s));
}

void edge_surface_on_down(EdgeSurface *s, int32_t id, double x, double y) {
    s->active = true;
    s->touch_id = id;
    s->start_x = x;
    s->start_y = y;
    s->cur_x = x;
    s->cur_y = y;
    s->progress = 0.0;
    s->armed = false;
    s->is_esc = false;
    s->cancelled = false;
    s->bottom_mode = 0;
    s->fade_alpha = 1.0;
    s->dirty = true;
}

void edge_surface_on_motion(EdgeSurface *s, int32_t id, double x, double y) {
    if (!s->active || s->touch_id != id || s->cancelled) return;

    s->cur_x = x;
    s->cur_y = y;

    if (s->side == EDGE_BOTTOM) {
        double dy = s->start_y - y;
        double dx = x - s->start_x;
        if (dy < 0.0) dy = 0.0;

        if (s->bottom_mode == 0) {
            if (dy >= 22.0 && dy >= fabs(dx) * 1.05) {
                s->bottom_mode = 1;
            } else if (fabs(dx) >= 24.0 && fabs(dx) > dy * 1.05) {
                s->bottom_mode = (dx > 0.0) ? 2 : 3;
            }
        }

        if (s->bottom_mode == 1) {
            s->progress = dy / 55.0;
            if (s->progress > 1.0) s->progress = 1.0;
            s->armed = (dy >= 55.0);
        } else if (s->bottom_mode == 2 || s->bottom_mode == 3) {
            double adx = fabs(dx);
            s->progress = adx / 55.0;
            if (s->progress > 1.0) s->progress = 1.0;
            s->armed = (adx >= 55.0);
        } else {
            s->progress = fmax(dy / 55.0, fabs(dx) / 55.0);
            if (s->progress > 0.4) s->progress = 0.4;
            s->armed = false;
        }
        s->is_esc = false;
        s->fade_alpha = 1.0;
        s->dirty = true;
        return;
    }

    double dx = (s->side == EDGE_LEFT) ? (x - s->start_x) : (s->start_x - x);
    double dy = fabs(y - s->start_y);

    /* If user drags strongly vertically right at the start, cancel gesture */
    if (!s->armed && dx < 20.0 && dy > 48.0) {
        s->cancelled = true;
        s->progress = 0.0;
        s->fade_alpha = 0.0;
        s->dirty = true;
        return;
    }

    if (dx < 0.0) dx = 0.0;
    s->progress = dx / EDGE_TRIGGER_PX;
    if (s->progress > 1.0) s->progress = 1.0;

    s->armed = (dx >= EDGE_TRIGGER_PX);
    s->is_esc = (dx >= EDGE_ESC_PX);
    s->fade_alpha = 1.0;
    s->dirty = true;
}

int edge_surface_on_up(EdgeSurface *s, int32_t id) {
    if (!s->active || s->touch_id != id) return 0;

    int action = 0;
    if (!s->cancelled && s->armed) {
        if (s->side == EDGE_BOTTOM) {
            if (s->bottom_mode == 1) action = 3;
            else if (s->bottom_mode == 2) action = 4;
            else if (s->bottom_mode == 3) action = 5;
        } else {
            action = s->is_esc ? 2 : 1;
        }
    }

    s->active = false;
    s->touch_id = -1;
    if (s->progress > 0.05) {
        s->fade_alpha = 1.0;
        s->fade_last_ms = 0;
    } else {
        s->fade_alpha = 0.0;
    }
    s->dirty = true;
    return action;
}

void edge_surface_on_cancel(EdgeSurface *s) {
    s->active = false;
    s->touch_id = -1;
    s->cancelled = true;
    s->progress = 0.0;
    s->armed = false;
    s->is_esc = false;
    s->fade_alpha = 0.0;
    s->dirty = true;
}

bool edge_surface_tick(EdgeSurface *s, uint64_t now_ms) {
    if (s->active || s->fade_alpha <= 0.0) return false;

    if (s->fade_last_ms == 0) {
        s->fade_last_ms = now_ms;
        return true;
    }

    uint64_t dt = now_ms - s->fade_last_ms;
    if (dt >= 16) {
        s->fade_last_ms = now_ms;
        s->fade_alpha -= (double)dt / 150.0;
        if (s->fade_alpha <= 0.0) {
            s->fade_alpha = 0.0;
            s->progress = 0.0;
            s->armed = false;
            s->is_esc = false;
        }
        s->dirty = true;
    }
    return (s->fade_alpha > 0.0);
}

static void draw_pill(cairo_t *cr, EdgeSurface *s) {
    double alpha = s->fade_alpha;
    if (alpha <= 0.01 || s->progress <= 0.01) return;

    double w = (double)s->cfg_w;
    double h = (double)s->cfg_h;
    double reach = 42.0 * s->progress;

    if (s->side == EDGE_BOTTOM) {
        double cx = s->cur_x;
        if (cx < 70.0) cx = 70.0;
        if (cx > w - 70.0) cx = w - 70.0;
        double half_w = 72.0 - 12.0 * s->progress;

        cairo_new_path(cr);
        cairo_move_to(cr, cx - half_w, h);
        cairo_curve_to(cr,
                       cx - half_w * 0.48, h,
                       cx - half_w * 0.36, h - reach,
                       cx, h - reach);
        cairo_curve_to(cr,
                       cx + half_w * 0.36, h - reach,
                       cx + half_w * 0.48, h,
                       cx + half_w, h);
        cairo_close_path(cr);

        if (s->armed && (s->bottom_mode == 2 || s->bottom_mode == 3)) {
            cairo_set_source_rgba(cr, 0.18, 0.68, 0.56, 0.92 * alpha);
        } else if (s->armed) {
            cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.90 * alpha);
        } else {
            cairo_set_source_rgba(cr, 0.10, 0.12, 0.15, 0.72 * alpha);
        }
        cairo_fill(cr);

        if (reach >= 14.0) {
            double iy = h - reach * 0.46;
            double sz = 7.0 * (0.6 + 0.4 * s->progress);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (s->armed ? 0.98 : 0.75) * alpha);
            cairo_set_line_width(cr, 2.6);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            if (s->bottom_mode == 2) {
                /* Right arrow -> Next app */
                cairo_move_to(cr, cx - sz * 0.5, iy - sz);
                cairo_line_to(cr, cx + sz * 0.5, iy);
                cairo_line_to(cr, cx - sz * 0.5, iy + sz);
            } else if (s->bottom_mode == 3) {
                /* Left arrow -> Prev app */
                cairo_move_to(cr, cx + sz * 0.5, iy - sz);
                cairo_line_to(cr, cx - sz * 0.5, iy);
                cairo_line_to(cr, cx + sz * 0.5, iy + sz);
            } else {
                /* Up arrow -> Home / Overview */
                cairo_move_to(cr, cx - sz, iy + sz * 0.4);
                cairo_line_to(cr, cx, iy - sz * 0.5);
                cairo_line_to(cr, cx + sz, iy + sz * 0.4);
            }
            cairo_stroke(cr);
        }
        return;
    }

    double cy = s->cur_y;
    if (cy < 70.0) cy = 70.0;
    if (cy > h - 70.0) cy = h - 70.0;

    double half_h = 68.0 - 12.0 * s->progress;

    cairo_new_path(cr);
    if (s->side == EDGE_LEFT) {
        cairo_move_to(cr, 0.0, cy - half_h);
        cairo_curve_to(cr,
                       0.0, cy - half_h * 0.48,
                       reach, cy - half_h * 0.36,
                       reach, cy);
        cairo_curve_to(cr,
                       reach, cy + half_h * 0.36,
                       0.0, cy + half_h * 0.48,
                       0.0, cy + half_h);
        cairo_close_path(cr);
    } else {
        cairo_move_to(cr, w, cy - half_h);
        cairo_curve_to(cr,
                       w, cy - half_h * 0.48,
                       w - reach, cy - half_h * 0.36,
                       w - reach, cy);
        cairo_curve_to(cr,
                       w - reach, cy + half_h * 0.36,
                       w, cy + half_h * 0.48,
                       w, cy + half_h);
        cairo_close_path(cr);
    }

    if (s->is_esc) {
        cairo_set_source_rgba(cr, 0.88, 0.35, 0.24, 0.90 * alpha);
    } else if (s->armed) {
        cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.90 * alpha);
    } else {
        cairo_set_source_rgba(cr, 0.10, 0.12, 0.15, 0.72 * alpha);
    }
    cairo_fill(cr);

    /* Icon inside pill when visible enough */
    if (reach >= 16.0) {
        double ix = (s->side == EDGE_LEFT) ? (reach * 0.48) : (w - reach * 0.48);
        double sz = 7.0 * (0.6 + 0.4 * s->progress);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (s->armed ? 0.98 : 0.75) * alpha);
        cairo_set_line_width(cr, 2.6);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

        if (s->is_esc) {
            /* Draw X for Esc */
            cairo_move_to(cr, ix - sz * 0.75, cy - sz * 0.75);
            cairo_line_to(cr, ix + sz * 0.75, cy + sz * 0.75);
            cairo_move_to(cr, ix + sz * 0.75, cy - sz * 0.75);
            cairo_line_to(cr, ix - sz * 0.75, cy + sz * 0.75);
        } else if (s->side == EDGE_LEFT) {
            /* Draw < arrow */
            cairo_move_to(cr, ix + sz * 0.5, cy - sz);
            cairo_line_to(cr, ix - sz * 0.5, cy);
            cairo_line_to(cr, ix + sz * 0.5, cy + sz);
        } else {
            /* Draw < arrow (or > pointing inward; < is universal back) */
            cairo_move_to(cr, ix + sz * 0.5, cy - sz);
            cairo_line_to(cr, ix - sz * 0.5, cy);
            cairo_line_to(cr, ix + sz * 0.5, cy + sz);
        }
        cairo_stroke(cr);
    }
}

void edge_surface_render(EdgeSurface *s) {
    if (!s->configured || !s->wl_surface || s->cfg_w <= 0 || s->cfg_h <= 0) return;

    bool has_visual = (s->active || s->fade_alpha > 0.01) && (s->progress > 0.01);
    if (!has_visual && s->cleared_once) {
        s->dirty = false;
        return;
    }

    struct AppGlobals *g = app_get_globals(s->ctx);
    ShmBuf *b = &s->bufs[s->cur_buf];
    if (b->busy) b = &s->bufs[1 - s->cur_buf];
    if (b->busy) return;

    if (!ensure_buf(g->shm, b, s->cfg_w, s->cfg_h)) return;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        (unsigned char *)b->data, CAIRO_FORMAT_ARGB32, b->width, b->height, b->stride);
    cairo_t *cr = cairo_create(cs);

    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (has_visual) {
        draw_pill(cr, s);
        s->cleared_once = false;
    } else {
        s->cleared_once = true;
    }

    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    b->busy = true;
    wl_surface_attach(s->wl_surface, b->wl_buf, 0, 0);
    wl_surface_damage_buffer(s->wl_surface, 0, 0, b->width, b->height);
    wl_surface_commit(s->wl_surface);
    s->cur_buf = 1 - s->cur_buf;
    s->dirty = false;
}
