#include "gamepad.h"
#include "input_virt.h"

#include <errno.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define GP_CFG_DIR  "/root/.config/tablet-osk-suite"
#define GP_CFG_PATH "/root/.config/tablet-osk-suite/gamepad_profiles.ini"

static const double GP_OPACITIES[3] = {0.42, 0.68, 0.90};

static double clampd(double v, double lo, double hi) {
    if (hi < lo) return lo;
    return v < lo ? lo : (v > hi ? hi : v);
}

static void add_w(GpProfile *p, GpWidgetType type, GpActionType act,
                  uint32_t code, double x, double y, double size,
                  uint8_t color_id, const char *label) {
    if (p->count >= GP_MAX_WIDGETS) return;
    GpWidget *w = &p->widgets[p->count++];
    memset(w, 0, sizeof(*w));
    w->active = true;
    w->type = type;
    w->action = act;
    w->code = code;
    w->x = x;
    w->y = y;
    w->size = size;
    w->color_id = color_id;
    snprintf(w->label, sizeof(w->label), "%s", label);
}

static void build_default_profiles(struct GamepadState *gp, int sw, int sh) {
    if (sw <= 0) sw = 1920;
    if (sh <= 0) sh = 1200;

    /* Profile 0: RetroArch (uinput Xbox + F1 Menu) */
    GpProfile *ra = &gp->profiles[0];
    memset(ra, 0, sizeof(*ra));
    snprintf(ra->name, sizeof(ra->name), "RetroArch");
    add_w(ra, GP_STICK,  GP_ACT_STICK_UINPUT, 0,          90,        sh - 340, 210, 1, "L-Stick");
    add_w(ra, GP_DPAD,   GP_ACT_DPAD_HAT,     0,         330,        sh - 230, 155, 0, "D-Pad");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_TL2,    30,        54,        86, 0, "L2");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_TL,    130,        54,        86, 0, "L1");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_TR,   sw - 216,    54,        86, 0, "R1");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_TR2,  sw - 116,    54,        86, 0, "R2");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_NORTH,sw - 230, sh - 350,     86, 1, "X");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_WEST, sw - 315, sh - 265,     86, 3, "Y");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_SOUTH,sw - 145, sh - 265,     86, 2, "A");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_EAST, sw - 230, sh - 180,     86, 4, "B");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_SELECT, sw / 2 - 140, sh - 92, 74, 0, "Select");
    add_w(ra, GP_BUTTON, GP_ACT_KEY,          KEY_F1,     sw / 2 - 37,  sh - 92, 74, 1, "RA F1");
    add_w(ra, GP_BUTTON, GP_ACT_UINPUT_BTN,   BTN_START,  sw / 2 + 66,  sh - 92, 74, 0, "Start");

    /* Profile 1: Accion / WASD + Mira Raton */
    GpProfile *fps = &gp->profiles[1];
    memset(fps, 0, sizeof(*fps));
    snprintf(fps->name, sizeof(fps->name), "Accion/WASD");
    add_w(fps, GP_STICK,    GP_ACT_STICK_WASD, 0,          90,       sh - 340, 210, 1, "WASD");
    add_w(fps, GP_LOOK_PAD, GP_ACT_LOOK_PAD,   0,       sw - 480,    150,      240, 4, "Mira");
    add_w(fps, GP_BUTTON,   GP_ACT_KEY,        KEY_LEFTSHIFT, 70,    sh - 455,  82, 0, "Shift");
    fps->widgets[fps->count - 1].is_toggle = true;
    add_w(fps, GP_BUTTON,   GP_ACT_KEY,        KEY_ESC,    30,       54,        74, 0, "Esc");
    add_w(fps, GP_BUTTON,   GP_ACT_KEY,        KEY_SPACE, sw - 150,  sh - 200,  94, 1, "Saltar");
    add_w(fps, GP_BUTTON,   GP_ACT_MOUSE_BTN,  BTN_LEFT,  sw - 275,  sh - 245,  88, 2, "Atacar");
    add_w(fps, GP_BUTTON,   GP_ACT_MOUSE_BTN,  BTN_RIGHT, sw - 165,  sh - 325,  82, 3, "Usar");
    add_w(fps, GP_BUTTON,   GP_ACT_KEY,        KEY_E,     sw - 280,  sh - 135,  78, 0, "E");

    /* Profile 2: Teclado Pad (Flechas + Z/X/C/V) */
    GpProfile *kp = &gp->profiles[2];
    memset(kp, 0, sizeof(*kp));
    snprintf(kp->name, sizeof(kp->name), "Teclado Pad");
    add_w(kp, GP_STICK,  GP_ACT_STICK_ARROWS, 0,         90,       sh - 340, 210, 1, "Flechas");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_ESC,   30,      54,       74,  0, "Esc");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_TAB,   116,     54,       74,  0, "Tab");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_Z,     sw - 230, sh - 180, 86, 2, "Z");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_X,     sw - 145, sh - 265, 86, 4, "X");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_C,     sw - 315, sh - 265, 86, 3, "C");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_V,     sw - 230, sh - 350, 86, 1, "V");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_ENTER, sw / 2 + 20, sh - 92, 76, 1, "Enter");
    add_w(kp, GP_BUTTON, GP_ACT_KEY, KEY_SPACE, sw / 2 - 96, sh - 92, 76, 0, "Esp");
}

static void mkdir_p(const char *path) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

bool gamepad_save_profiles(const struct GamepadState *gp, const char *path) {
    if (!gp || !path) return false;
    if (strcmp(path, GP_CFG_PATH) == 0) mkdir_p(GP_CFG_DIR);
    FILE *f = fopen(path, "w");
    if (!f) return false;

    fprintf(f, "current_profile=%d\n", gp->current_profile);
    fprintf(f, "opacity_idx=%d\n", gp->opacity_idx);
    for (int pi = 0; pi < GP_MAX_PROFILES; pi++) {
        const GpProfile *p = &gp->profiles[pi];
        fprintf(f, "[profile:%d]\n", pi);
        fprintf(f, "name=%s\n", p->name);
        for (int wi = 0; wi < p->count; wi++) {
            const GpWidget *w = &p->widgets[wi];
            if (!w->active) continue;
            fprintf(f, "w=%d,%d,%u,%.1f,%.1f,%.1f,%d,%u,%s\n",
                    (int)w->type, (int)w->action, w->code,
                    w->x, w->y, w->size, w->is_toggle ? 1 : 0,
                    (unsigned)w->color_id, w->label);
        }
    }
    fclose(f);
    return true;
}

bool gamepad_load_profiles(struct GamepadState *gp, const char *path) {
    if (!gp || !path) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[256];
    int pi = -1;
    bool loaded_any = false;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "current_profile=", 16) == 0) {
            int cp = atoi(line + 16);
            if (cp >= 0 && cp < GP_MAX_PROFILES) gp->current_profile = cp;
        } else if (strncmp(line, "opacity_idx=", 12) == 0) {
            int oi = atoi(line + 12);
            if (oi >= 0 && oi < 3) {
                gp->opacity_idx = oi;
                gp->opacity = GP_OPACITIES[oi];
            }
        } else if (strncmp(line, "[profile:", 9) == 0) {
            pi = atoi(line + 9);
            if (pi >= 0 && pi < GP_MAX_PROFILES) {
                gp->profiles[pi].count = 0;
                loaded_any = true;
            } else {
                pi = -1;
            }
        } else if (pi >= 0 && strncmp(line, "name=", 5) == 0) {
            snprintf(gp->profiles[pi].name, sizeof(gp->profiles[pi].name), "%.23s", line + 5);
        } else if (pi >= 0 && strncmp(line, "w=", 2) == 0) {
            int tp = 0, act = 0, tog = 0;
            unsigned code = 0, col = 0;
            double x = 0, y = 0, sz = 72;
            char lbl[20] = {0};
            if (sscanf(line + 2, "%d,%d,%u,%lf,%lf,%lf,%d,%u,%19[^\n]",
                       &tp, &act, &code, &x, &y, &sz, &tog, &col, lbl) >= 8) {
                if (!lbl[0]) snprintf(lbl, sizeof(lbl), "Btn");
                add_w(&gp->profiles[pi], (GpWidgetType)tp, (GpActionType)act,
                      (uint32_t)code, x, y, sz, (uint8_t)col, lbl);
                gp->profiles[pi].widgets[gp->profiles[pi].count - 1].is_toggle = (tog != 0);
            }
        }
    }
    fclose(f);
    return loaded_any;
}

void gamepad_stick_to_dirs(double nx, double ny, double deadzone,
                           bool *up, bool *down, bool *left, bool *right) {
    *up = (ny < -deadzone);
    *down = (ny > deadzone);
    *left = (nx < -deadzone);
    *right = (nx > deadzone);
}

static void pill_rect(AppState *app, GpRect *r) {
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    r->w = 344;
    r->h = 34;
    r->x = (sw - r->w) / 2;
    r->y = 8;
}

static void update_input_region(AppState *app) {
    struct GamepadState *gp = app->gamepad;
    if (!gp || !gp->visible) return;

    if (gp->edit_mode) {
        shm_surface_clear_input_region(&gp->surf);
        return;
    }

    GpRect rects[GP_MAX_WIDGETS + 2];
    int n = 0;
    pill_rect(app, &rects[n++]);

    GpProfile *p = &gp->profiles[gp->current_profile];
    for (int i = 0; i < p->count && n < GP_MAX_WIDGETS + 2; i++) {
        const GpWidget *w = &p->widgets[i];
        if (!w->active) continue;
        rects[n].x = (int)floor(w->x) - 4;
        rects[n].y = (int)floor(w->y) - 4;
        rects[n].w = (int)ceil(w->size) + 8;
        rects[n].h = (int)ceil(w->size) + 8;
        n++;
    }
    shm_surface_set_input_rects(&gp->surf, rects, n);
}

bool gamepad_init(AppState *app) {
    struct GamepadState *gp = calloc(1, sizeof(*gp));
    if (!gp) return false;
    app->gamepad = gp;

    gp->opacity_idx = 1;
    gp->opacity = GP_OPACITIES[1];
    gp->selected_idx = -1;

    build_default_profiles(gp, app->screen_w, app->screen_h);
    gamepad_load_profiles(gp, GP_CFG_PATH);

    shm_surface_init_deferred(&gp->surf, app, ROLE_GAMEPAD);
    return true;
}

void gamepad_destroy(AppState *app) {
    if (!app->gamepad) return;
    gamepad_release_all(app);
    input_virt_gamepad_destroy(app);
    shm_surface_destroy(&app->gamepad->surf);
    free(app->gamepad);
    app->gamepad = NULL;
}

bool gamepad_is_visible(AppState *app) {
    return app->gamepad && app->gamepad->visible;
}

static bool profile_needs_uinput(const GpProfile *p) {
    for (int i = 0; i < p->count; i++) {
        if (!p->widgets[i].active) continue;
        if (p->widgets[i].action == GP_ACT_UINPUT_BTN ||
            p->widgets[i].action == GP_ACT_STICK_UINPUT ||
            p->widgets[i].action == GP_ACT_DPAD_HAT) {
            return true;
        }
    }
    return false;
}

void gamepad_set_visible(AppState *app, bool visible) {
    struct GamepadState *gp = app->gamepad;
    if (!gp) return;
    if (!visible) {
        gamepad_release_all(app);
        gp->edit_mode = false;
        gp->selected_idx = -1;
    } else if (profile_needs_uinput(&gp->profiles[gp->current_profile])) {
        input_virt_gamepad_init(app);
    }

    gp->visible = visible;
    gp->surf.bg_dirty = true;

    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;
    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    shm_surface_set_visible(&gp->surf, visible, anchor, sw, sh, 0, 0, 0, 0);
    if (visible) {
        update_input_region(app);
        gamepad_render(app, -1);
    }
}

void gamepad_reposition_for_screen(AppState *app) {
    struct GamepadState *gp = app->gamepad;
    if (!gp) return;
    int sw = app->screen_w > 0 ? app->screen_w : 1920;
    int sh = app->screen_h > 0 ? app->screen_h : 1200;

    for (int pi = 0; pi < GP_MAX_PROFILES; pi++) {
        GpProfile *p = &gp->profiles[pi];
        for (int wi = 0; wi < p->count; wi++) {
            GpWidget *w = &p->widgets[wi];
            w->x = clampd(w->x, 8.0, (double)sw - w->size - 8.0);
            w->y = clampd(w->y, 44.0, (double)sh - w->size - 8.0);
        }
    }
    gp->surf.bg_dirty = true;
    if (gp->visible) {
        uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                          ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        shm_surface_update_layout(&gp->surf, anchor, sw, sh, 0, 0, 0, 0);
        update_input_region(app);
        gamepad_render(app, -1);
    }
}

static void color_for_id(uint8_t id, double *r, double *g, double *b) {
    switch (id) {
        case 1: *r = 0.05; *g = 0.50; *b = 0.78; break; /* sky */
        case 2: *r = 0.78; *g = 0.16; *b = 0.28; break; /* rose */
        case 3: *r = 0.08; *g = 0.62; *b = 0.44; break; /* emerald */
        case 4: *r = 0.82; *g = 0.54; *b = 0.10; break; /* amber */
        default: *r = 0.14; *g = 0.19; *b = 0.29; break;
    }
}

static void draw_widget(cairo_t *cr, const struct GamepadState *gp,
                        const GpWidget *w, bool selected) {
    double alpha = gp->opacity;
    double cx = w->x + w->size * 0.5;
    double cy = w->y + w->size * 0.5;
    double rad = w->size * 0.5 - 3.0;
    double cr_r, cr_g, cr_b;
    color_for_id(w->color_id, &cr_r, &cr_g, &cr_b);

    cairo_new_path(cr);
    if (w->type == GP_STICK) {
        cairo_arc(cr, cx, cy, rad, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0.05, 0.09, 0.16, alpha * 0.88);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, selected ? 0.95 : alpha);
        cairo_set_line_width(cr, selected ? 3.0 : 2.0);
        cairo_stroke(cr);
        cairo_new_path(cr);

        /* Inner thumb knob */
        double kr = rad * 0.42;
        cairo_arc(cr, cx + w->knob_dx, cy + w->knob_dy, kr, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, fmin(1.0, alpha + 0.20));
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.75);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
        cairo_new_path(cr);

        draw_pango_text(cr, w->label, "Sans Bold 9",
                        cx + w->knob_dx - kr, cy + w->knob_dy - 12, kr * 2, 24,
                        0.04, 0.07, 0.12, 1.0, PANGO_ALIGN_CENTER);
    } else if (w->type == GP_DPAD) {
        draw_rounded_rect(cr, w->x + 2, w->y + 2, w->size - 4, w->size - 4, 18.0);
        cairo_set_source_rgba(cr, 0.06, 0.10, 0.18, alpha * 0.85);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.8, 0.9, 1.0, selected ? 0.95 : alpha * 0.55);
        cairo_set_line_width(cr, selected ? 3.0 : 1.5);
        cairo_stroke(cr);
        cairo_new_path(cr);

        double arm = w->size * 0.30;
        const char *arrows[4] = {"↑", "↓", "←", "→"};
        double ax[4] = {cx - arm * 0.5, cx - arm * 0.5, w->x + 6, w->x + w->size - arm - 6};
        double ay[4] = {w->y + 6, w->y + w->size - arm - 6, cy - arm * 0.5, cy - arm * 0.5};
        int bits[4] = {1, 2, 4, 8};
        for (int i = 0; i < 4; i++) {
            bool on = (w->dir_mask & bits[i]) != 0;
            draw_rounded_rect(cr, ax[i], ay[i], arm, arm, 8.0);
            cairo_set_source_rgba(cr, on ? 0.22 : 0.16, on ? 0.74 : 0.22, on ? 0.97 : 0.33,
                                  on ? 0.95 : alpha);
            cairo_fill(cr);
            draw_pango_text(cr, arrows[i], "Sans Bold 11", ax[i], ay[i], arm, arm,
                            on ? 0.04 : 0.95, on ? 0.07 : 0.97, on ? 0.12 : 1.0, 1.0,
                            PANGO_ALIGN_CENTER);
        }
    } else if (w->type == GP_LOOK_PAD) {
        draw_rounded_rect(cr, w->x + 2, w->y + 2, w->size - 4, w->size - 4, 18.0);
        cairo_set_source_rgba(cr, 0.85, 0.55, 0.12, gp->edit_mode ? 0.25 : 0.08);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.95, 0.70, 0.20, selected ? 0.95 : (gp->edit_mode ? 0.80 : 0.35));
        cairo_set_line_width(cr, selected ? 3.0 : 1.5);
        cairo_stroke(cr);
        cairo_new_path(cr);
        draw_pango_text(cr, w->label, "Sans Bold 10", w->x + 6, cy - 12, w->size - 12, 24,
                        0.98, 0.85, 0.45, gp->edit_mode ? 0.95 : 0.55, PANGO_ALIGN_CENTER);
    } else {
        bool active = w->pressed || w->toggled_on;
        cairo_arc(cr, cx, cy, rad, 0, 2 * M_PI);
        if (active) {
            cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.95);
        } else {
            cairo_set_source_rgba(cr, cr_r, cr_g, cr_b, alpha);
        }
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, selected ? 1.0 : 0.85, selected ? 0.82 : 0.95,
                              selected ? 0.20 : 1.0, selected ? 0.98 : 0.65);
        cairo_set_line_width(cr, selected ? 3.0 : 1.8);
        cairo_stroke(cr);
        cairo_new_path(cr);

        const char *font = strlen(w->label) > 3 ? "Sans Bold 9" : "Sans Bold 12";
        draw_pango_text(cr, w->label, font, w->x + 4, cy - 13, w->size - 8, 26,
                        active ? 0.04 : 1.0, active ? 0.07 : 1.0, active ? 0.12 : 1.0,
                        1.0, PANGO_ALIGN_CENTER);
    }
}

typedef struct {
    const char *label;
    GpActionType action;
    uint32_t code;
    uint8_t color;
} MapPreset;

static const MapPreset MAP_PRESETS[] = {
    {"A",       GP_ACT_UINPUT_BTN,   BTN_SOUTH,     2},
    {"B",       GP_ACT_UINPUT_BTN,   BTN_EAST,      4},
    {"X",       GP_ACT_UINPUT_BTN,   BTN_NORTH,     1},
    {"Y",       GP_ACT_UINPUT_BTN,   BTN_WEST,      3},
    {"L1",      GP_ACT_UINPUT_BTN,   BTN_TL,        0},
    {"R1",      GP_ACT_UINPUT_BTN,   BTN_TR,        0},
    {"L2",      GP_ACT_UINPUT_BTN,   BTN_TL2,       0},
    {"R2",      GP_ACT_UINPUT_BTN,   BTN_TR2,       0},
    {"Select",  GP_ACT_UINPUT_BTN,   BTN_SELECT,    0},
    {"Start",   GP_ACT_UINPUT_BTN,   BTN_START,     0},
    {"RA F1",   GP_ACT_KEY,          KEY_F1,        1},
    {"L-Stick", GP_ACT_STICK_UINPUT, 0,             1},
    {"WASD",    GP_ACT_STICK_WASD,   0,             1},
    {"Flechas", GP_ACT_STICK_ARROWS, 0,             1},
    {"D-Pad",   GP_ACT_DPAD_HAT,     0,             0},
    {"Saltar",  GP_ACT_KEY,          KEY_SPACE,     1},
    {"Shift",   GP_ACT_KEY,          KEY_LEFTSHIFT, 0},
    {"Ctrl",    GP_ACT_KEY,          KEY_LEFTCTRL,  0},
    {"E",       GP_ACT_KEY,          KEY_E,         0},
    {"Esc",     GP_ACT_KEY,          KEY_ESC,       0},
    {"Enter",   GP_ACT_KEY,          KEY_ENTER,     1},
    {"Z",       GP_ACT_KEY,          KEY_Z,         2},
    {"X",       GP_ACT_KEY,          KEY_X,         4},
    {"Atacar",  GP_ACT_MOUSE_BTN,    BTN_LEFT,      2},
    {"Usar",    GP_ACT_MOUSE_BTN,    BTN_RIGHT,     3},
    {"Mira",    GP_ACT_LOOK_PAD,     0,             4},
};
static const int NUM_MAP_PRESETS = (int)(sizeof(MAP_PRESETS) / sizeof(MAP_PRESETS[0]));

static void draw_editor_ui(cairo_t *cr, AppState *app) {
    struct GamepadState *gp = app->gamepad;
    int sw = gp->surf.width;
    int sh = gp->surf.height;

    /* Editor top toolbar */
    double tw = fmin(sw - 20.0, 560.0), th = 40.0;
    double tx = (sw - tw) * 0.5, ty = 50.0;
    draw_rounded_rect(cr, tx, ty, tw, th, 14.0);
    cairo_set_source_rgba(cr, 0.06, 0.09, 0.16, 0.94);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.95, 0.72, 0.16, 0.80);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);
    cairo_new_path(cr);

    const char *t_lbls[6] = {"+ Botón", "+ Stick", "+ D-Pad", "+ Mira", "Guardar", "✓ Listo"};
    double bw = (tw - 34.0) / 6.0;
    for (int i = 0; i < 6; i++) {
        double bx = tx + 6 + i * (bw + 4.4);
        draw_rounded_rect(cr, bx, ty + 5, bw, th - 10, 8.0);
        if (i == 5) cairo_set_source_rgba(cr, 0.10, 0.72, 0.45, 0.95);
        else if (i == 4) cairo_set_source_rgba(cr, 0.06, 0.52, 0.78, 0.92);
        else cairo_set_source_rgba(cr, 0.16, 0.22, 0.34, 0.92);
        cairo_fill(cr);
        draw_pango_text(cr, t_lbls[i], "Sans Bold 9", bx, ty + 5, bw, th - 10,
                        i == 5 ? 0.04 : 0.96, i == 5 ? 0.08 : 0.98, i == 5 ? 0.08 : 1.0,
                        1.0, PANGO_ALIGN_CENTER);
    }

    /* Bottom mapper popover if a widget is selected */
    GpProfile *p = &gp->profiles[gp->current_profile];
    if (gp->selected_idx >= 0 && gp->selected_idx < p->count) {
        const GpWidget *sel = &p->widgets[gp->selected_idx];
        double pw = fmin(sw - 24.0, 920.0), ph = 152.0;
        double px = (sw - pw) * 0.5, py = sh - ph - 12.0;
        draw_rounded_rect(cr, px, py, pw, ph, 16.0);
        cairo_set_source_rgba(cr, 0.06, 0.09, 0.16, 0.96);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.85);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
        cairo_new_path(cr);

        char hdr[64];
        snprintf(hdr, sizeof(hdr), "Control: %s (%s)", sel->label,
                 sel->is_toggle ? "Toggle" : "Normal");
        draw_pango_text(cr, hdr, "Sans Bold 10", px + 14, py + 8, 260, 26,
                        0.45, 0.85, 0.99, 1.0, PANGO_ALIGN_LEFT);

        const char *acts[5] = {"Tam -", "Tam +", sel->is_toggle ? "Toggle: ON" : "Hold", "🗑", "✕"};
        double ax = px + pw - 360.0;
        double aw[5] = {62, 62, 92, 54, 54};
        for (int i = 0; i < 5; i++) {
            draw_rounded_rect(cr, ax, py + 7, aw[i], 28, 7.0);
            cairo_set_source_rgba(cr, i == 3 ? 0.65 : 0.16, i == 3 ? 0.18 : 0.23,
                                  i == 3 ? 0.24 : 0.34, 0.92);
            cairo_fill(cr);
            draw_pango_text(cr, acts[i], "Sans Bold 9", ax, py + 7, aw[i], 28,
                            1, 1, 1, 1, PANGO_ALIGN_CENTER);
            ax += aw[i] + 6.0;
        }

        /* 13 columns x 2 rows of mapping presets */
        int cols = 13;
        double mw = (pw - 24.0 - (cols - 1) * 4.0) / cols;
        double mh = 42.0;
        for (int i = 0; i < NUM_MAP_PRESETS; i++) {
            int r = i / cols;
            int c = i % cols;
            double mx = px + 12.0 + c * (mw + 4.0);
            double my = py + 44.0 + r * (mh + 6.0);
            bool cur = (sel->action == MAP_PRESETS[i].action && sel->code == MAP_PRESETS[i].code);
            draw_rounded_rect(cr, mx, my, mw, mh, 7.0);
            cairo_set_source_rgba(cr, cur ? 0.22 : 0.14, cur ? 0.74 : 0.19,
                                  cur ? 0.97 : 0.29, 0.95);
            cairo_fill(cr);
            draw_pango_text(cr, MAP_PRESETS[i].label, "Sans Bold 8", mx, my, mw, mh,
                            cur ? 0.04 : 0.95, cur ? 0.07 : 0.97, cur ? 0.12 : 1.0,
                            1.0, PANGO_ALIGN_CENTER);
        }
    }
}

static void draw_top_pill(cairo_t *cr, AppState *app) {
    struct GamepadState *gp = app->gamepad;
    GpRect pr;
    pill_rect(app, &pr);

    draw_rounded_rect(cr, pr.x, pr.y, pr.w, pr.h, 17.0);
    cairo_set_source_rgba(cr, 0.06, 0.09, 0.16, 0.90);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.75);
    cairo_set_line_width(cr, 1.3);
    cairo_stroke(cr);
    cairo_new_path(cr);

    const char *pname = gp->profiles[gp->current_profile].name;
    char p_lbl[32];
    snprintf(p_lbl, sizeof(p_lbl), "🎮 %s", pname);
    draw_rounded_rect(cr, pr.x + 5, pr.y + 4, 128, 26, 12.0);
    cairo_set_source_rgba(cr, 0.10, 0.34, 0.54, 0.90);
    cairo_fill(cr);
    draw_pango_text(cr, p_lbl, "Sans Bold 9", pr.x + 5, pr.y + 4, 128, 26,
                    0.95, 0.98, 1.0, 1.0, PANGO_ALIGN_CENTER);

    draw_rounded_rect(cr, pr.x + 138, pr.y + 4, 86, 26, 12.0);
    cairo_set_source_rgba(cr, gp->edit_mode ? 0.92 : 0.16, gp->edit_mode ? 0.62 : 0.22,
                          gp->edit_mode ? 0.12 : 0.33, 0.95);
    cairo_fill(cr);
    draw_pango_text(cr, gp->edit_mode ? "✓ Listo" : "⚙ Editar", "Sans Bold 9",
                    pr.x + 138, pr.y + 4, 86, 26,
                    gp->edit_mode ? 0.04 : 0.95, gp->edit_mode ? 0.07 : 0.97,
                    gp->edit_mode ? 0.12 : 1.0, 1.0, PANGO_ALIGN_CENTER);

    char op[12];
    snprintf(op, sizeof(op), "%d%%", (int)round(gp->opacity * 100.0));
    draw_rounded_rect(cr, pr.x + 229, pr.y + 4, 58, 26, 12.0);
    cairo_set_source_rgba(cr, 0.16, 0.22, 0.33, 0.90);
    cairo_fill(cr);
    draw_pango_text(cr, op, "Sans Bold 9", pr.x + 229, pr.y + 4, 58, 26,
                    0.90, 0.94, 0.98, 1.0, PANGO_ALIGN_CENTER);

    draw_rounded_rect(cr, pr.x + 292, pr.y + 4, 46, 26, 12.0);
    cairo_set_source_rgba(cr, 0.65, 0.18, 0.24, 0.90);
    cairo_fill(cr);
    draw_pango_text(cr, "✕", "Sans Bold 10", pr.x + 292, pr.y + 4, 46, 26,
                    1, 1, 1, 1, PANGO_ALIGN_CENTER);
}

void gamepad_render(AppState *app, int dirty_widget_idx) {
    struct GamepadState *gp = app->gamepad;
    if (!gp || !gp->visible || !gp->surf.visible) return;
    GpProfile *p = &gp->profiles[gp->current_profile];

    shm_surface_ensure_bg_cache(&gp->surf);

    if (gp->surf.bg_dirty || dirty_widget_idx < 0 || gp->edit_mode) {
        cairo_t *bg = cairo_create(gp->surf.bg_cache);
        cairo_save(bg);
        cairo_set_operator(bg, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(bg, 0, 0, 0, gp->edit_mode ? 0.22 : 0.0);
        cairo_paint(bg);
        cairo_restore(bg);

        draw_top_pill(bg, app);
        if (!gp->edit_mode) {
            /* Cache static inactive widgets; interactive ones redraw cleanly */
            for (int i = 0; i < p->count; i++) {
                if (!p->widgets[i].active) continue;
                if (p->widgets[i].type != GP_STICK && p->widgets[i].type != GP_DPAD &&
                    !p->widgets[i].pressed && !p->widgets[i].toggled_on) {
                    draw_widget(bg, gp, &p->widgets[i], false);
                }
            }
        }
        cairo_destroy(bg);
        gp->surf.bg_dirty = false;
    }

    int idx = 0;
    cairo_t *cr = shm_surface_begin_draw(&gp->surf, &idx, true);
    if (!cr) return;

    if (gp->edit_mode) {
        for (int i = 0; i < p->count; i++) {
            if (p->widgets[i].active) {
                draw_widget(cr, gp, &p->widgets[i], i == gp->selected_idx);
            }
        }
        draw_editor_ui(cr, app);
        cairo_destroy(cr);
        shm_surface_end_draw(&gp->surf, idx, 0, 0, 0, 0);
        return;
    }

    for (int i = 0; i < p->count; i++) {
        const GpWidget *w = &p->widgets[i];
        if (!w->active) continue;
        if (w->type == GP_STICK || w->type == GP_DPAD || w->pressed || w->toggled_on) {
            draw_widget(cr, gp, w, false);
        }
    }
    cairo_destroy(cr);

    if (dirty_widget_idx >= 0 && dirty_widget_idx < p->count) {
        const GpWidget *w = &p->widgets[dirty_widget_idx];
        shm_surface_end_draw(&gp->surf, idx,
                             (int)floor(w->x) - 4, (int)floor(w->y) - 4,
                             (int)ceil(w->size) + 8, (int)ceil(w->size) + 8);
    } else {
        shm_surface_end_draw(&gp->surf, idx, 0, 0, 0, 0);
    }
}

static void ref_key(AppState *app, uint32_t code, bool down) {
    struct GamepadState *gp = app->gamepad;
    if (code >= 256 || code == 0) return;
    if (down) {
        if (gp->key_refcount[code] == 0) input_virt_send_key(app, code, true);
        gp->key_refcount[code]++;
    } else if (gp->key_refcount[code] > 0) {
        gp->key_refcount[code]--;
        if (gp->key_refcount[code] == 0) input_virt_send_key(app, code, false);
    }
}

static void apply_dir_mask(AppState *app, GpWidget *w, int new_mask,
                           uint32_t k_up, uint32_t k_down, uint32_t k_left, uint32_t k_right) {
    int old = w->dir_mask;
    if (old == new_mask) return;
    w->dir_mask = new_mask;
    if ((old & 1) != (new_mask & 1)) ref_key(app, k_up, (new_mask & 1) != 0);
    if ((old & 2) != (new_mask & 2)) ref_key(app, k_down, (new_mask & 2) != 0);
    if ((old & 4) != (new_mask & 4)) ref_key(app, k_left, (new_mask & 4) != 0);
    if ((old & 8) != (new_mask & 8)) ref_key(app, k_right, (new_mask & 8) != 0);
}

void gamepad_release_all(AppState *app) {
    struct GamepadState *gp = app->gamepad;
    if (!gp) return;
    for (int c = 0; c < 256; c++) {
        if (gp->key_refcount[c] > 0) {
            gp->key_refcount[c] = 0;
            input_virt_send_key(app, (uint32_t)c, false);
        }
    }
    GpProfile *p = &gp->profiles[gp->current_profile];
    for (int i = 0; i < p->count; i++) {
        GpWidget *w = &p->widgets[i];
        w->pressed = false;
        w->toggled_on = false;
        w->knob_dx = 0;
        w->knob_dy = 0;
        w->dir_mask = 0;
        if (w->action == GP_ACT_UINPUT_BTN) {
            input_virt_gamepad_btn(app, (uint16_t)w->code, false);
        } else if (w->action == GP_ACT_MOUSE_BTN) {
            input_virt_pointer_button(app, w->code, false);
        }
    }
    input_virt_gamepad_axis(app, 0, 0, 0, 0);
    input_virt_gamepad_hat(app, 0, 0);
}

static void update_stick_or_dpad(AppState *app, GpWidget *w, double x, double y) {
    double cx = w->x + w->size * 0.5;
    double cy = w->y + w->size * 0.5;
    double max_r = w->size * 0.34;
    double dx = x - cx;
    double dy = y - cy;
    double dist = hypot(dx, dy);
    if (dist > max_r && max_r > 1.0) {
        dx = (dx / dist) * max_r;
        dy = (dy / dist) * max_r;
    }
    double nx = max_r > 1.0 ? dx / max_r : 0.0;
    double ny = max_r > 1.0 ? dy / max_r : 0.0;

    if (w->type == GP_STICK) {
        w->knob_dx = dx;
        w->knob_dy = dy;
    }

    bool u = false, d = false, l = false, r = false;
    gamepad_stick_to_dirs(nx, ny, w->type == GP_STICK ? 0.25 : 0.22, &u, &d, &l, &r);
    int mask = (u ? 1 : 0) | (d ? 2 : 0) | (l ? 4 : 0) | (r ? 8 : 0);

    if (w->action == GP_ACT_STICK_UINPUT) {
        if (hypot(nx, ny) < 0.14) { nx = 0; ny = 0; }
        input_virt_gamepad_axis(app, (int32_t)(nx * 32767.0), (int32_t)(ny * 32767.0), 0, 0);
    } else if (w->action == GP_ACT_STICK_WASD) {
        apply_dir_mask(app, w, mask, KEY_W, KEY_S, KEY_A, KEY_D);
    } else if (w->action == GP_ACT_STICK_ARROWS || w->action == GP_ACT_DPAD_ARROWS) {
        apply_dir_mask(app, w, mask, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT);
    } else if (w->action == GP_ACT_DPAD_HAT) {
        if (w->dir_mask != mask) {
            w->dir_mask = mask;
            int hx = (r ? 1 : 0) - (l ? 1 : 0);
            int hy = (d ? 1 : 0) - (u ? 1 : 0);
            input_virt_gamepad_hat(app, hx, hy);
        }
    }
}

static void handle_pill_tap(AppState *app, double x, double y) {
    struct GamepadState *gp = app->gamepad;
    GpRect pr;
    pill_rect(app, &pr);
    if (x < pr.x + 135) {
        gamepad_release_all(app);
        gp->current_profile = (gp->current_profile + 1) % GP_MAX_PROFILES;
        if (profile_needs_uinput(&gp->profiles[gp->current_profile])) {
            input_virt_gamepad_init(app);
        }
        gp->surf.bg_dirty = true;
        update_input_region(app);
        gamepad_render(app, -1);
    } else if (x < pr.x + 226) {
        gamepad_release_all(app);
        gp->edit_mode = !gp->edit_mode;
        gp->selected_idx = -1;
        gp->surf.bg_dirty = true;
        update_input_region(app);
        gamepad_render(app, -1);
    } else if (x < pr.x + 289) {
        gp->opacity_idx = (gp->opacity_idx + 1) % 3;
        gp->opacity = GP_OPACITIES[gp->opacity_idx];
        gp->surf.bg_dirty = true;
        gamepad_render(app, -1);
    } else {
        gamepad_set_visible(app, false);
    }
    (void)y;
}

static bool handle_editor_click(AppState *app, double x, double y) {
    struct GamepadState *gp = app->gamepad;
    int sw = gp->surf.width, sh = gp->surf.height;
    GpProfile *p = &gp->profiles[gp->current_profile];

    /* Top toolbar */
    double tw = fmin(sw - 20.0, 560.0), th = 40.0;
    double tx = (sw - tw) * 0.5, ty = 50.0;
    if (x >= tx && x <= tx + tw && y >= ty && y <= ty + th) {
        double bw = (tw - 34.0) / 6.0;
        int col = (int)((x - tx - 6.0) / (bw + 4.4));
        if (col < 0) col = 0;
        if (col > 5) col = 5;
        if (col == 0) add_w(p, GP_BUTTON, GP_ACT_KEY, KEY_SPACE, sw * 0.5 - 40, sh * 0.5 - 40, 80, 1, "Nuevo");
        else if (col == 1) add_w(p, GP_STICK, GP_ACT_STICK_UINPUT, 0, sw * 0.5 - 95, sh * 0.5 - 95, 190, 1, "Stick");
        else if (col == 2) add_w(p, GP_DPAD, GP_ACT_DPAD_HAT, 0, sw * 0.5 - 75, sh * 0.5 - 75, 150, 0, "D-Pad");
        else if (col == 3) add_w(p, GP_LOOK_PAD, GP_ACT_LOOK_PAD, 0, sw * 0.5 - 100, sh * 0.5 - 100, 200, 4, "Mira");
        else if (col == 4) {
            gamepad_save_profiles(gp, GP_CFG_PATH);
        } else if (col == 5) {
            gamepad_save_profiles(gp, GP_CFG_PATH);
            gp->edit_mode = false;
            gp->selected_idx = -1;
            update_input_region(app);
        }
        if (col <= 3 && p->count > 0) gp->selected_idx = p->count - 1;
        gp->surf.bg_dirty = true;
        gamepad_render(app, -1);
        return true;
    }

    /* Bottom mapper popover */
    if (gp->selected_idx >= 0 && gp->selected_idx < p->count) {
        GpWidget *sel = &p->widgets[gp->selected_idx];
        double pw = fmin(sw - 24.0, 920.0), ph = 152.0;
        double px = (sw - pw) * 0.5, py = sh - ph - 12.0;
        if (x >= px && x <= px + pw && y >= py && y <= py + ph) {
            if (y < py + 38.0) {
                double ax = px + pw - 360.0;
                double aw[5] = {62, 62, 92, 54, 54};
                for (int i = 0; i < 5; i++) {
                    if (x >= ax && x <= ax + aw[i]) {
                        if (i == 0) sel->size = clampd(sel->size - 12, 48, 280);
                        else if (i == 1) sel->size = clampd(sel->size + 12, 48, 280);
                        else if (i == 2) sel->is_toggle = !sel->is_toggle;
                        else if (i == 3) {
                            if (gp->selected_idx < p->count - 1) {
                                memmove(&p->widgets[gp->selected_idx], &p->widgets[gp->selected_idx + 1],
                                        (size_t)(p->count - 1 - gp->selected_idx) * sizeof(GpWidget));
                            }
                            p->count--;
                            gp->selected_idx = -1;
                        } else if (i == 4) {
                            gp->selected_idx = -1;
                        }
                        gp->surf.bg_dirty = true;
                        gamepad_render(app, -1);
                        return true;
                    }
                    ax += aw[i] + 6.0;
                }
                return true;
            }
            int cols = 13;
            double mw = (pw - 24.0 - (cols - 1) * 4.0) / cols;
            double mh = 42.0;
            int r = (int)((y - (py + 44.0)) / (mh + 6.0));
            int c = (int)((x - (px + 12.0)) / (mw + 4.0));
            int idx = r * cols + c;
            if (r >= 0 && r < 2 && c >= 0 && c < cols && idx >= 0 && idx < NUM_MAP_PRESETS) {
                sel->action = MAP_PRESETS[idx].action;
                sel->code = MAP_PRESETS[idx].code;
                sel->color_id = MAP_PRESETS[idx].color;
                snprintf(sel->label, sizeof(sel->label), "%s", MAP_PRESETS[idx].label);
                if (profile_needs_uinput(p)) input_virt_gamepad_init(app);
                gp->surf.bg_dirty = true;
                gamepad_render(app, -1);
            }
            return true;
        }
    }
    return false;
}

void gamepad_on_touch_down(AppState *app, TouchSlot *slot) {
    struct GamepadState *gp = app->gamepad;
    if (!gp || !gp->visible) return;
    double x = slot->start_x, y = slot->start_y;
    slot->key_idx = -1;

    GpRect pr;
    pill_rect(app, &pr);
    if (x >= pr.x && x <= pr.x + pr.w && y >= pr.y && y <= pr.y + pr.h) {
        slot->key_idx = -2; /* pill */
        return;
    }

    if (gp->edit_mode && handle_editor_click(app, x, y)) {
        slot->key_idx = -3;
        return;
    }

    GpProfile *p = &gp->profiles[gp->current_profile];
    for (int i = p->count - 1; i >= 0; i--) {
        GpWidget *w = &p->widgets[i];
        if (!w->active) continue;
        if (x >= w->x && x <= w->x + w->size && y >= w->y && y <= w->y + w->size) {
            slot->key_idx = i;
            if (gp->edit_mode) {
                gp->selected_idx = i;
                gp->dragging_widget = true;
                gp->drag_moved = false;
                gp->drag_off_x = x - w->x;
                gp->drag_off_y = y - w->y;
                gamepad_render(app, -1);
                return;
            }
            w->pressed = true;
            if (w->type == GP_STICK || w->type == GP_DPAD) {
                update_stick_or_dpad(app, w, x, y);
            } else if (w->type == GP_BUTTON) {
                if (w->is_toggle) {
                    w->toggled_on = !w->toggled_on;
                    bool on = w->toggled_on;
                    if (w->action == GP_ACT_KEY) ref_key(app, w->code, on);
                    else if (w->action == GP_ACT_UINPUT_BTN) input_virt_gamepad_btn(app, (uint16_t)w->code, on);
                    else if (w->action == GP_ACT_MOUSE_BTN) input_virt_pointer_button(app, w->code, on);
                } else {
                    if (w->action == GP_ACT_KEY) ref_key(app, w->code, true);
                    else if (w->action == GP_ACT_UINPUT_BTN) input_virt_gamepad_btn(app, (uint16_t)w->code, true);
                    else if (w->action == GP_ACT_MOUSE_BTN) input_virt_pointer_button(app, w->code, true);
                }
            }
            gamepad_render(app, i);
            return;
        }
    }
}

void gamepad_on_touch_motion(AppState *app, TouchSlot *slot, double x, double y) {
    struct GamepadState *gp = app->gamepad;
    if (!gp || !gp->visible || slot->key_idx < 0) return;
    GpProfile *p = &gp->profiles[gp->current_profile];
    if (slot->key_idx >= p->count) return;
    GpWidget *w = &p->widgets[slot->key_idx];

    if (gp->edit_mode && gp->dragging_widget && gp->selected_idx == slot->key_idx) {
        if (hypot(x - slot->start_x, y - slot->start_y) > 5.0) gp->drag_moved = true;
        w->x = clampd(x - gp->drag_off_x, 4.0, (double)gp->surf.width - w->size - 4.0);
        w->y = clampd(y - gp->drag_off_y, 44.0, (double)gp->surf.height - w->size - 4.0);
        gamepad_render(app, -1);
        return;
    }

    if (w->type == GP_STICK || w->type == GP_DPAD) {
        update_stick_or_dpad(app, w, x, y);
        gamepad_render(app, slot->key_idx);
    } else if (w->type == GP_LOOK_PAD) {
        double dx = (x - slot->last_x) * 1.8;
        double dy = (y - slot->last_y) * 1.8;
        input_virt_pointer_motion(app, dx, dy);
    }
}

void gamepad_on_touch_up(AppState *app, TouchSlot *slot) {
    struct GamepadState *gp = app->gamepad;
    if (!gp || !gp->visible) return;

    if (slot->key_idx == -2) {
        handle_pill_tap(app, slot->last_x, slot->last_y);
        return;
    }
    if (slot->key_idx < 0) return;

    GpProfile *p = &gp->profiles[gp->current_profile];
    if (slot->key_idx >= p->count) return;
    GpWidget *w = &p->widgets[slot->key_idx];

    if (gp->edit_mode) {
        gp->dragging_widget = false;
        return;
    }

    w->pressed = false;
    if (w->type == GP_STICK || w->type == GP_DPAD) {
        w->knob_dx = 0;
        w->knob_dy = 0;
        if (w->action == GP_ACT_STICK_UINPUT) {
            input_virt_gamepad_axis(app, 0, 0, 0, 0);
        } else if (w->action == GP_ACT_STICK_WASD) {
            apply_dir_mask(app, w, 0, KEY_W, KEY_S, KEY_A, KEY_D);
        } else if (w->action == GP_ACT_STICK_ARROWS || w->action == GP_ACT_DPAD_ARROWS) {
            apply_dir_mask(app, w, 0, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT);
        } else if (w->action == GP_ACT_DPAD_HAT) {
            w->dir_mask = 0;
            input_virt_gamepad_hat(app, 0, 0);
        }
    } else if (w->type == GP_BUTTON && !w->is_toggle) {
        if (w->action == GP_ACT_KEY) ref_key(app, w->code, false);
        else if (w->action == GP_ACT_UINPUT_BTN) input_virt_gamepad_btn(app, (uint16_t)w->code, false);
        else if (w->action == GP_ACT_MOUSE_BTN) input_virt_pointer_button(app, w->code, false);
    }
    gamepad_render(app, slot->key_idx);
}
