#include "shm_render.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void buffer_release(void *data, struct wl_buffer *wl_buffer) {
    ShmBuffer *buf = data;
    buf->busy = false;
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static int create_shm_fd(size_t size) {
    int fd = memfd_create("tablet-osk-shm", MFD_CLOEXEC);
    if (fd < 0) {
        char path[] = "/dev/shm/tablet-osk-XXXXXX";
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

static void destroy_buf(ShmBuffer *b) {
    if (b->wl_buf) wl_buffer_destroy(b->wl_buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static bool alloc_buf(struct wl_shm *shm, ShmBuffer *b, int w, int h) {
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
    wl_buffer_add_listener(b->wl_buf, &buffer_listener, b);
    return true;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
    ShmSurface *s = data;
    if (!s || ls != s->layer_surface) return;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    s->cfg_w = (int)w;
    s->cfg_h = (int)h;
    s->configured = true;
    s->awaiting_configure = false;
    s->dirty = true;
    if (s->visible && s->app) {
        app_on_surface_configured(s->app, s->role);
    }
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    ShmSurface *s = data;
    if (!s || ls != s->layer_surface) return;
    s->visible = false;
    s->configured = false;
    s->awaiting_configure = false;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static bool create_layer_surface(ShmSurface *s) {
    if (s->layer_surface || s->wl_surface) return true;
    s->wl_surface = wl_compositor_create_surface(s->app->compositor);
    if (!s->wl_surface) return false;
    wl_surface_set_user_data(s->wl_surface, s);

    uint32_t layer = s->layer ? s->layer : ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
    s->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        s->app->layer_shell, s->wl_surface, s->app->output,
        layer, "tablet-osk-suite");
    if (!s->layer_surface) {
        wl_surface_destroy(s->wl_surface);
        s->wl_surface = NULL;
        return false;
    }

    zwlr_layer_surface_v1_add_listener(s->layer_surface, &layer_listener, s);
    zwlr_layer_surface_v1_set_anchor(s->layer_surface, s->anchor);
    zwlr_layer_surface_v1_set_size(s->layer_surface, (uint32_t)s->width, (uint32_t)s->height);
    zwlr_layer_surface_v1_set_margin(s->layer_surface, s->margin_top, s->margin_right,
                                     s->margin_bottom, s->margin_left);
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer_surface, s->exclusive_zone);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        s->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    s->configured = false;
    s->awaiting_configure = true;
    wl_surface_commit(s->wl_surface);
    return true;
}

static void destroy_layer_surface(ShmSurface *s) {
    /* Release buffer busy flags since compositor surface is destroyed */
    s->bufs[0].busy = false;
    s->bufs[1].busy = false;
    if (s->layer_surface) {
        zwlr_layer_surface_v1_destroy(s->layer_surface);
        s->layer_surface = NULL;
    }
    if (s->wl_surface) {
        wl_surface_destroy(s->wl_surface);
        s->wl_surface = NULL;
    }
    s->configured = false;
    s->awaiting_configure = false;
}

bool shm_surface_init(ShmSurface *s, AppState *app, SurfaceRole role,
                      uint32_t anchor, int width, int height,
                      int margin_top, int margin_right,
                      int margin_bottom, int margin_left) {
    memset(s, 0, sizeof(*s));
    s->app = app;
    s->role = role;
    s->anchor = anchor;
    s->width = width;
    s->height = height;
    s->margin_top = margin_top;
    s->margin_right = margin_right;
    s->margin_bottom = margin_bottom;
    s->margin_left = margin_left;
    s->exclusive_zone = -1;
    s->bg_dirty = true;
    s->dirty = true;
    s->visible = true;

    if (!create_layer_surface(s)) return false;
    wl_display_roundtrip(app->display);
    return true;
}

void shm_surface_init_deferred(ShmSurface *s, AppState *app, SurfaceRole role) {
    memset(s, 0, sizeof(*s));
    s->app = app;
    s->role = role;
    s->exclusive_zone = -1;
    s->bg_dirty = true;
    s->dirty = true;
    s->visible = false;
}

void shm_surface_destroy(ShmSurface *s) {
    if (s->bg_cache) {
        cairo_surface_destroy(s->bg_cache);
        s->bg_cache = NULL;
    }
    destroy_buf(&s->bufs[0]);
    destroy_buf(&s->bufs[1]);
    destroy_layer_surface(s);
    memset(s, 0, sizeof(*s));
}

void shm_surface_update_layout(ShmSurface *s, uint32_t anchor,
                               int width, int height,
                               int mt, int mr, int mb, int ml) {
    bool size_changed = (s->width != width || s->height != height);
    s->anchor = anchor;
    s->margin_top = mt;
    s->margin_right = mr;
    s->margin_bottom = mb;
    s->margin_left = ml;
    if (size_changed) {
        s->width = width;
        s->height = height;
        s->bg_dirty = true;
    }
    if (!s->layer_surface || !s->wl_surface) return;

    zwlr_layer_surface_v1_set_anchor(s->layer_surface, anchor);
    zwlr_layer_surface_v1_set_size(s->layer_surface, (uint32_t)width, (uint32_t)height);
    zwlr_layer_surface_v1_set_margin(s->layer_surface, mt, mr, mb, ml);
    if (size_changed) {
        s->awaiting_configure = true;
    }
    s->dirty = true;
    wl_surface_commit(s->wl_surface);
}

void shm_surface_set_exclusive_zone(ShmSurface *s, int zone) {
    if (!s) return;
    s->exclusive_zone = zone;
    if (s->layer_surface) {
        zwlr_layer_surface_v1_set_exclusive_zone(s->layer_surface, zone);
        wl_surface_commit(s->wl_surface);
    }
}

void shm_surface_set_layer(ShmSurface *s, uint32_t layer) {
    if (!s) return;
    s->layer = layer;
    if (s->layer_surface) {
        zwlr_layer_surface_v1_set_layer(s->layer_surface, layer);
        wl_surface_commit(s->wl_surface);
    }
}

void shm_surface_raise(ShmSurface *s) {
    if (!s || !s->visible || !s->app || !s->app->display) return;
    if (s->width <= 0 || s->height <= 0) return;

    struct wl_surface *old_wl = s->wl_surface;
    struct zwlr_layer_surface_v1 *old_ls = s->layer_surface;

    s->wl_surface = NULL;
    s->layer_surface = NULL;
    s->configured = false;
    s->awaiting_configure = false;

    if (!create_layer_surface(s)) {
        s->wl_surface = old_wl;
        s->layer_surface = old_ls;
        s->configured = (old_wl != NULL && old_ls != NULL);
        return;
    }

    /* Roundtrip recibe layer_configure y deja encolado attach+commit del buffer
     * nuevo en la nueva superficie ANTES de destruir la vieja: swap atómico sin parpadeo. */
    wl_display_roundtrip(s->app->display);

    if (old_ls) zwlr_layer_surface_v1_destroy(old_ls);
    if (old_wl) wl_surface_destroy(old_wl);
}

void shm_surface_set_visible(ShmSurface *s, bool visible,
                             uint32_t anchor, int width, int height,
                             int mt, int mr, int mb, int ml) {
    s->anchor = anchor;
    s->margin_top = mt;
    s->margin_right = mr;
    s->margin_bottom = mb;
    s->margin_left = ml;
    if (s->width != width || s->height != height) {
        s->width = width;
        s->height = height;
        s->bg_dirty = true;
    }

    if (!visible) {
        s->visible = false;
        destroy_layer_surface(s);
        return;
    }

    s->visible = true;
    if (!s->layer_surface) {
        create_layer_surface(s);
    } else {
        shm_surface_clear_input_region(s);
        shm_surface_update_layout(s, anchor, width, height, mt, mr, mb, ml);
    }
}

void shm_surface_set_input_rect(ShmSurface *s, int x, int y, int w, int h) {
    if (!s->wl_surface) return;
    struct wl_region *reg = wl_compositor_create_region(s->app->compositor);
    wl_region_add(reg, x, y, w, h);
    wl_surface_set_input_region(s->wl_surface, reg);
    wl_region_destroy(reg);
}

void shm_surface_set_input_rects(ShmSurface *s, const GpRect *rects, int count) {
    if (!s->wl_surface) return;
    struct wl_region *reg = wl_compositor_create_region(s->app->compositor);
    for (int i = 0; i < count; i++) {
        if (rects[i].w > 0 && rects[i].h > 0) {
            wl_region_add(reg, rects[i].x, rects[i].y, rects[i].w, rects[i].h);
        }
    }
    wl_surface_set_input_region(s->wl_surface, reg);
    wl_region_destroy(reg);
}

void shm_surface_set_input_circle(ShmSurface *s, int cx, int cy, int r) {
    if (!s->wl_surface) return;
    struct wl_region *reg = wl_compositor_create_region(s->app->compositor);
    /* Approximate circle with horizontal strips (4px step) for fast hit-testing */
    for (int dy = -r; dy < r; dy += 4) {
        int h = (dy + 4 <= r) ? 4 : (r - dy);
        double d = (double)dy + 2.0;
        double span = (double)r * (double)r - d * d;
        if (span > 0.0) {
            int hw = (int)__builtin_sqrt(span);
            wl_region_add(reg, cx - hw, cy + dy, hw * 2, h);
        }
    }
    wl_surface_set_input_region(s->wl_surface, reg);
    wl_region_destroy(reg);
}

void shm_surface_clear_input_region(ShmSurface *s) {
    if (!s->wl_surface) return;
    wl_surface_set_input_region(s->wl_surface, NULL);
}

void shm_surface_ensure_bg_cache(ShmSurface *s) {
    if (s->bg_cache &&
        (cairo_image_surface_get_width(s->bg_cache) != s->width ||
         cairo_image_surface_get_height(s->bg_cache) != s->height)) {
        cairo_surface_destroy(s->bg_cache);
        s->bg_cache = NULL;
        s->bg_dirty = true;
    }
    if (!s->bg_cache && s->width > 0 && s->height > 0) {
        s->bg_cache = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, s->width, s->height);
        s->bg_dirty = true;
    }
}

cairo_t *shm_surface_begin_draw(ShmSurface *s, int *out_idx, bool from_cache) {
    if (!s->visible || !s->configured || s->awaiting_configure ||
        !s->wl_surface || s->width <= 0 || s->height <= 0) return NULL;
    int idx = (!s->bufs[0].busy) ? 0 : (!s->bufs[1].busy ? 1 : 0);
    ShmBuffer *b = &s->bufs[idx];
    if (b->width != s->width || b->height != s->height || !b->wl_buf) {
        if (!alloc_buf(s->app->shm, b, s->width, s->height)) return NULL;
    }

    if (from_cache && s->bg_cache && !s->bg_dirty &&
        cairo_image_surface_get_width(s->bg_cache) == b->width &&
        cairo_image_surface_get_height(s->bg_cache) == b->height) {
        cairo_surface_flush(s->bg_cache);
        memcpy(b->data, cairo_image_surface_get_data(s->bg_cache), b->size);
    }

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        (unsigned char *)b->data, CAIRO_FORMAT_ARGB32, b->width, b->height, b->stride);
    cairo_t *cr = cairo_create(cs);
    cairo_surface_destroy(cs);
    *out_idx = idx;
    return cr;
}

void shm_surface_end_draw(ShmSurface *s, int idx, int dx, int dy, int dw, int dh) {
    if (!s->wl_surface) return;
    ShmBuffer *b = &s->bufs[idx];
    b->busy = true;
    wl_surface_attach(s->wl_surface, b->wl_buf, 0, 0);
    if (dw <= 0 || dh <= 0) {
        wl_surface_damage_buffer(s->wl_surface, 0, 0, b->width, b->height);
    } else {
        wl_surface_damage_buffer(s->wl_surface, dx, dy, dw, dh);
    }
    wl_surface_commit(s->wl_surface);
    s->dirty = false;
}

void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    const double deg = 3.14159265358979323846 / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * deg, 0 * deg);
    cairo_arc(cr, x + w - r, y + h - r, r, 0 * deg, 90 * deg);
    cairo_arc(cr, x + r, y + h - r, r, 90 * deg, 180 * deg);
    cairo_arc(cr, x + r, y + r, r, 180 * deg, 270 * deg);
    cairo_close_path(cr);
}

void draw_pango_text(cairo_t *cr, const char *text, const char *font_desc,
                     double x, double y, double w, double h,
                     double r, double g, double b, double a,
                     PangoAlignment align) {
    if (!text || !*text) return;
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_from_string(font_desc);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);

    pango_layout_set_text(layout, text, -1);
    pango_layout_set_alignment(layout, align);
    pango_layout_set_width(layout, (int)(w * PANGO_SCALE));
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double ty = y + (h - th) * 0.5;

    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, x, ty);
    pango_cairo_show_layout(cr, layout);
    cairo_new_path(cr);
    g_object_unref(layout);
}
