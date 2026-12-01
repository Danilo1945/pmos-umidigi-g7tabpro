#ifndef CLIPBOARD_H
#define CLIPBOARD_H

#include <stdbool.h>
#include <stddef.h>

#include "app.h"

#define CLIP_MAX_ITEMS 16
#define CLIP_MAX_LEN   4096

typedef struct {
    char text[CLIP_MAX_LEN];
    size_t len;
    bool pinned;
} ClipEntry;

struct ClipboardState {
    struct zwlr_data_control_device_v1 *dev;
    struct zwlr_data_control_source_v1 *active_src;
    struct zwlr_data_control_offer_v1 *pending_offer;
    bool offer_has_utf8;
    bool offer_has_plain;

    ClipEntry items[CLIP_MAX_ITEMS];
    int count;
    char active_send_text[CLIP_MAX_LEN];
    size_t active_send_len;
    bool terminal_paste_mode; /* false = Ctrl+V, true = Ctrl+Shift+V */
    bool has_live_selection;
    bool self_setting;
};

bool clipboard_init(AppState *app);
void clipboard_destroy(AppState *app);

void clipboard_toggle_pin(AppState *app, int idx);
void clipboard_delete(AppState *app, int idx);
void clipboard_paste_entry(AppState *app, int idx);

#endif
