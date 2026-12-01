#include "../src/app.h"
#include "../src/clipboard.h"
#include "../src/gamepad.h"
#include "../src/input_virt.h"

#include <assert.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stubs needed by input_virt.c / clipboard.c when linking unit test */
uint64_t now_ms(void) { return 1000; }
void app_request_render(AppState *app, SurfaceRole role) { (void)app; (void)role; }
void app_schedule_repeat(AppState *app, uint32_t c, bool a) { (void)app; (void)c; (void)a; }
void app_schedule_bubble_hide(AppState *app, int d) { (void)app; (void)d; }
void app_cancel_bubble_hide(AppState *app) { (void)app; }
void app_toggle_squeekboard(AppState *app) { (void)app; }
void app_on_surface_configured(AppState *app, SurfaceRole r) { (void)app; (void)r; }

static void test_xkb_dynamic_layouts(void) {
    AppState app;
    memset(&app, 0, sizeof(app));
    struct InputVirt iv;
    memset(&iv, 0, sizeof(iv));
    app.input = &iv;
    iv.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    assert(iv.xkb_ctx != NULL);

    /* Configure ES, US, LATAM, FR */
    iv.layout_count = 4;
    snprintf(iv.layouts[0].layout, 32, "es");
    snprintf(iv.layouts[1].layout, 32, "us");
    snprintf(iv.layouts[2].layout, 32, "latam");
    snprintf(iv.layouts[3].layout, 32, "fr");

    char lbl[32];

    /* 1. Spanish ('es') -> KEY_SEMICOLON must be ñ / Ñ */
    assert(input_virt_set_layout(&app, 0));
    input_virt_resolve_label(&app, KEY_SEMICOLON, false, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, "ñ") == 0);
    input_virt_resolve_label(&app, KEY_SEMICOLON, true, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, "Ñ") == 0);
    input_virt_resolve_label(&app, KEY_APOSTROPHE, false, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, "´") == 0);

    /* 2. English ('us') -> KEY_SEMICOLON must be ; / : and KEY_2 Shift -> @ */
    assert(input_virt_set_layout(&app, 1));
    input_virt_resolve_label(&app, KEY_SEMICOLON, false, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, ";") == 0);
    input_virt_resolve_label(&app, KEY_SEMICOLON, true, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, ":") == 0);
    input_virt_resolve_label(&app, KEY_2, true, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, "@") == 0);

    /* 3. LATAM ('latam') -> KEY_SEMICOLON is ñ and KEY_Q AltGr is @ */
    assert(input_virt_set_layout(&app, 2));
    input_virt_resolve_label(&app, KEY_SEMICOLON, false, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, "ñ") == 0);

    /* 4. French AZERTY ('fr') -> KEY_Q must be 'a' */
    assert(input_virt_set_layout(&app, 3));
    input_virt_resolve_label(&app, KEY_Q, false, false, lbl, sizeof(lbl));
    assert(strcmp(lbl, "a") == 0);

    if (iv.xkb_state) xkb_state_unref(iv.xkb_state);
    if (iv.keymap) xkb_keymap_unref(iv.keymap);
    xkb_context_unref(iv.xkb_ctx);
    printf("[PASS] test_xkb_dynamic_layouts (es/us/latam/fr)\n");
}

static void test_clipboard_ring_and_pin(void) {
    AppState app;
    memset(&app, 0, sizeof(app));
    struct ClipboardState cs;
    memset(&cs, 0, sizeof(cs));
    app.clip = &cs;

    for (int i = 0; i < CLIP_MAX_ITEMS; i++) {
        snprintf(cs.items[i].text, CLIP_MAX_LEN, "entry_%d", i);
        cs.items[i].len = strlen(cs.items[i].text);
        cs.items[i].pinned = (i == CLIP_MAX_ITEMS - 1);
    }
    cs.count = CLIP_MAX_ITEMS;

    clipboard_toggle_pin(&app, 0);
    assert(cs.items[0].pinned == true);

    clipboard_delete(&app, 1);
    assert(cs.count == CLIP_MAX_ITEMS - 1);
    assert(strcmp(cs.items[1].text, "entry_2") == 0);

    printf("[PASS] test_clipboard_ring_and_pin\n");
}

static void test_gamepad_stick_and_profiles(void) {
    bool u = false, d = false, l = false, r = false;
    /* Deadzone center */
    gamepad_stick_to_dirs(0.10, -0.15, 0.25, &u, &d, &l, &r);
    assert(!u && !d && !l && !r);
    /* Up-Right diagonal (W+D) */
    gamepad_stick_to_dirs(0.75, -0.80, 0.25, &u, &d, &l, &r);
    assert(u && !d && !l && r);
    /* Down-Left diagonal (S+A) */
    gamepad_stick_to_dirs(-0.60, 0.65, 0.25, &u, &d, &l, &r);
    assert(!u && d && l && !r);

    struct GamepadState gp1, gp2;
    memset(&gp1, 0, sizeof(gp1));
    memset(&gp2, 0, sizeof(gp2));
    gp1.current_profile = 1;
    gp1.opacity_idx = 2;
    snprintf(gp1.profiles[0].name, 24, "RetroArch");
    gp1.profiles[0].count = 2;
    gp1.profiles[0].widgets[0] = (GpWidget){
        .active = true, .type = GP_STICK, .action = GP_ACT_STICK_UINPUT,
        .x = 120.5, .y = 650.0, .size = 200.0, .color_id = 1, .label = "L-Stick"
    };
    gp1.profiles[0].widgets[1] = (GpWidget){
        .active = true, .type = GP_BUTTON, .action = GP_ACT_KEY,
        .code = KEY_F1, .x = 900.0, .y = 1050.0, .size = 74.0, .is_toggle = true,
        .color_id = 2, .label = "RA F1"
    };
    assert(gamepad_save_profiles(&gp1, "/tmp/test_gp_profiles.ini"));
    assert(gamepad_load_profiles(&gp2, "/tmp/test_gp_profiles.ini"));
    assert(gp2.current_profile == 1);
    assert(gp2.opacity_idx == 2);
    assert(gp2.profiles[0].count == 2);
    assert(strcmp(gp2.profiles[0].widgets[1].label, "RA F1") == 0);
    assert(gp2.profiles[0].widgets[1].code == KEY_F1);
    assert(gp2.profiles[0].widgets[1].is_toggle == true);
    printf("[PASS] test_gamepad_stick_and_profiles\n");
}

int main(void) {
    test_xkb_dynamic_layouts();
    test_clipboard_ring_and_pin();
    test_gamepad_stick_and_profiles();
    return 0;
}
