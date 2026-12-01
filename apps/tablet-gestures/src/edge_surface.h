#ifndef EDGE_SURFACE_H
#define EDGE_SURFACE_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#define EDGE_VISUAL_WIDTH 76
#define EDGE_HIT_WIDTH    22
#define EDGE_TRIGGER_PX   60.0
#define EDGE_ESC_PX       380.0

typedef enum {
    EDGE_LEFT = 0,
    EDGE_RIGHT = 1,
    EDGE_BOTTOM = 2,
} EdgeSide;

typedef struct {
    struct wl_buffer *wl_buf;
    void *data;
    size_t size;
    int width;
    int height;
    int stride;
    bool busy;
} ShmBuf;

struct AppCtx;

typedef struct {
    struct AppCtx *ctx;
    EdgeSide side;

    struct wl_surface *wl_surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    int cfg_w;
    int cfg_h;
    bool configured;

    ShmBuf bufs[2];
    int cur_buf;
    bool cleared_once;

    /* Gesture state */
    bool active;
    int32_t touch_id;
    double start_x;
    double start_y;
    double cur_x;
    double cur_y;
    double progress;
    bool armed;
    bool is_esc;
    bool cancelled;
    int bottom_mode; /* 0=undecided, 1=up(home), 2=right(next), 3=left(prev) */

    /* Fade-out animation */
    double fade_alpha;
    uint64_t fade_last_ms;
    bool dirty;
} EdgeSurface;

bool edge_surface_init(EdgeSurface *s, struct AppCtx *ctx, EdgeSide side);
void edge_surface_destroy(EdgeSurface *s);

void edge_surface_on_down(EdgeSurface *s, int32_t id, double x, double y);
void edge_surface_on_motion(EdgeSurface *s, int32_t id, double x, double y);
/* Returns: 0 = nothing, 1 = back (Alt+Left), 2 = esc */
int  edge_surface_on_up(EdgeSurface *s, int32_t id);
void edge_surface_on_cancel(EdgeSurface *s);

bool edge_surface_tick(EdgeSurface *s, uint64_t now_ms);
void edge_surface_render(EdgeSurface *s);

#endif
