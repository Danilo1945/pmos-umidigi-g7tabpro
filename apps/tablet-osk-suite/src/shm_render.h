#ifndef SHM_RENDER_H
#define SHM_RENDER_H

#include <cairo.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#include "app.h"

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width;
    int height;
    int stride;
    bool busy;
} ShmBuffer;

typedef struct {
    AppState *app;
    SurfaceRole role;
    struct wl_surface *wl_surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    ShmBuffer bufs[2];
    int width;
    int height;
    int cfg_w;
    int cfg_h;
    bool configured;
    bool awaiting_configure;
    bool visible;
    bool dirty;

    uint32_t anchor;
    int margin_top;
    int margin_right;
    int margin_bottom;
    int margin_left;
    int exclusive_zone;
    uint32_t layer;

    cairo_surface_t *bg_cache;
    bool bg_dirty;
} ShmSurface;

bool shm_surface_init(ShmSurface *s, AppState *app, SurfaceRole role,
                      uint32_t anchor, int width, int height,
                      int margin_top, int margin_right,
                      int margin_bottom, int margin_left);
void shm_surface_init_deferred(ShmSurface *s, AppState *app, SurfaceRole role);
void shm_surface_destroy(ShmSurface *s);
void shm_surface_set_visible(ShmSurface *s, bool visible,
                             uint32_t anchor, int width, int height,
                             int mt, int mr, int mb, int ml);
void shm_surface_update_layout(ShmSurface *s, uint32_t anchor,
                               int width, int height,
                               int mt, int mr, int mb, int ml);
void shm_surface_set_exclusive_zone(ShmSurface *s, int zone);
void shm_surface_set_layer(ShmSurface *s, uint32_t layer);
void shm_surface_raise(ShmSurface *s);
typedef struct {
    int x;
    int y;
    int w;
    int h;
} GpRect;

void shm_surface_set_input_rect(ShmSurface *s, int x, int y, int w, int h);
void shm_surface_set_input_rects(ShmSurface *s, const GpRect *rects, int count);
void shm_surface_set_input_circle(ShmSurface *s, int cx, int cy, int r);
void shm_surface_clear_input_region(ShmSurface *s);

/* Drawing helpers */
cairo_t *shm_surface_begin_draw(ShmSurface *s, int *out_idx, bool from_cache);
void shm_surface_end_draw(ShmSurface *s, int idx, int dx, int dy, int dw, int dh);
void shm_surface_ensure_bg_cache(ShmSurface *s);

void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r);
void draw_pango_text(cairo_t *cr, const char *text, const char *font_desc,
                     double x, double y, double w, double h,
                     double r, double g, double b, double a,
                     PangoAlignment align);

#endif
