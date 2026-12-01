#include "clipboard.h"
#include "input_virt.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void push_clip_history(struct ClipboardState *cs, const char *txt, size_t len) {
    if (!txt || len == 0) return;
    /* Ignore whitespace-only duplicates */
    bool non_ws = false;
    for (size_t i = 0; i < len; i++) {
        if (txt[i] != ' ' && txt[i] != '\n' && txt[i] != '\r' && txt[i] != '\t') {
            non_ws = true;
            break;
        }
    }
    if (!non_ws) return;

    /* Move existing matching entry to top (or keep pinned) */
    for (int i = 0; i < cs->count; i++) {
        if (cs->items[i].len == len && memcmp(cs->items[i].text, txt, len) == 0) {
            ClipEntry tmp = cs->items[i];
            memmove(&cs->items[1], &cs->items[0], (size_t)i * sizeof(ClipEntry));
            cs->items[0] = tmp;
            return;
        }
    }

    /* Evict oldest unpinned entry if full */
    if (cs->count >= CLIP_MAX_ITEMS) {
        int evict = cs->count - 1;
        while (evict > 0 && cs->items[evict].pinned) evict--;
        if (evict < cs->count - 1) {
            memmove(&cs->items[evict], &cs->items[evict + 1],
                    (size_t)(cs->count - 1 - evict) * sizeof(ClipEntry));
        }
        cs->count--;
    }

    memmove(&cs->items[1], &cs->items[0], (size_t)cs->count * sizeof(ClipEntry));
    size_t cpy = len < CLIP_MAX_LEN - 1 ? len : CLIP_MAX_LEN - 1;
    memcpy(cs->items[0].text, txt, cpy);
    cs->items[0].text[cpy] = '\0';
    cs->items[0].len = cpy;
    cs->items[0].pinned = false;
    cs->count++;
}

static void offer_handle(void *data, struct zwlr_data_control_offer_v1 *offer,
                         const char *mime_type) {
    struct ClipboardState *cs = data;
    if (strcmp(mime_type, "text/plain;charset=utf-8") == 0) cs->offer_has_utf8 = true;
    else if (strcmp(mime_type, "text/plain") == 0) cs->offer_has_plain = true;
}

static const struct zwlr_data_control_offer_v1_listener offer_listener = {
    .offer = offer_handle,
};

static void dev_data_offer(void *data, struct zwlr_data_control_device_v1 *dev,
                           struct zwlr_data_control_offer_v1 *id) {
    AppState *app = data;
    struct ClipboardState *cs = app ? app->clip : NULL;
    (void)dev;
    if (!cs) {
        if (id) zwlr_data_control_offer_v1_destroy(id);
        return;
    }
    if (cs->pending_offer && cs->pending_offer != id) {
        zwlr_data_control_offer_v1_destroy(cs->pending_offer);
    }
    cs->pending_offer = id;
    cs->offer_has_utf8 = false;
    cs->offer_has_plain = false;
    if (id) {
        zwlr_data_control_offer_v1_add_listener(id, &offer_listener, cs);
    }
}

static const struct zwlr_data_control_source_v1_listener src_listener;

static void clipboard_publish_text(AppState *app, const char *txt, size_t len) {
    struct ClipboardState *cs = app ? app->clip : NULL;
    if (!cs || !txt || len == 0) return;

    size_t cpy = len < CLIP_MAX_LEN - 1 ? len : CLIP_MAX_LEN - 1;
    memcpy(cs->active_send_text, txt, cpy);
    cs->active_send_text[cpy] = '\0';
    cs->active_send_len = cpy;

    if (app->data_ctrl_mgr && cs->dev) {
        if (cs->active_src) {
            zwlr_data_control_source_v1_destroy(cs->active_src);
            cs->active_src = NULL;
        }
        cs->self_setting = true;
        cs->active_src = zwlr_data_control_manager_v1_create_data_source(app->data_ctrl_mgr);
        zwlr_data_control_source_v1_add_listener(cs->active_src, &src_listener, cs);
        zwlr_data_control_source_v1_offer(cs->active_src, "text/plain;charset=utf-8");
        zwlr_data_control_source_v1_offer(cs->active_src, "text/plain");
        zwlr_data_control_device_v1_set_selection(cs->dev, cs->active_src);
        wl_display_flush(app->display);
    }
}

static void dev_selection(void *data, struct zwlr_data_control_device_v1 *dev,
                          struct zwlr_data_control_offer_v1 *id) {
    AppState *app = data;
    struct ClipboardState *cs = app ? app->clip : NULL;
    (void)dev;
    if (!cs) {
        if (id) zwlr_data_control_offer_v1_destroy(id);
        return;
    }
    if (!id) {
        if (cs->pending_offer) {
            zwlr_data_control_offer_v1_destroy(cs->pending_offer);
            cs->pending_offer = NULL;
        }
        /* Persist last copied text in Wayland if the source window exited */
        if (!cs->active_src && cs->has_live_selection && cs->count > 0 && cs->items[0].len > 0) {
            cs->has_live_selection = false;
            clipboard_publish_text(app, cs->items[0].text, cs->items[0].len);
        }
        return;
    }

    if (cs->self_setting) {
        cs->self_setting = false;
        zwlr_data_control_offer_v1_destroy(id);
        if (cs->pending_offer == id) cs->pending_offer = NULL;
        return;
    }

    if (!cs->offer_has_utf8 && !cs->offer_has_plain) {
        zwlr_data_control_offer_v1_destroy(id);
        if (cs->pending_offer == id) cs->pending_offer = NULL;
        return;
    }

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0) {
        zwlr_data_control_offer_v1_destroy(id);
        if (cs->pending_offer == id) cs->pending_offer = NULL;
        return;
    }

    const char *mime = cs->offer_has_utf8 ? "text/plain;charset=utf-8" : "text/plain";
    zwlr_data_control_offer_v1_receive(id, mime, pfd[1]);
    close(pfd[1]);
    /* Flush receive request without re-entrant wl_display_roundtrip inside callback */
    wl_display_flush(app->display);

    char buf[CLIP_MAX_LEN];
    size_t total = 0;
    struct pollfd p = {.fd = pfd[0], .events = POLLIN};
    while (total < sizeof(buf) - 1) {
        int pr = poll(&p, 1, 35);
        if (pr <= 0) break;
        ssize_t r = read(pfd[0], buf + total, sizeof(buf) - 1 - total);
        if (r > 0) {
            total += (size_t)r;
        } else if (r == 0) {
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            break;
        }
    }
    close(pfd[0]);
    buf[total] = '\0';

    if (total > 0) {
        push_clip_history(cs, buf, total);
        cs->has_live_selection = true;
        app_request_render(app, ROLE_KBD_RIGHT);
    }

    zwlr_data_control_offer_v1_destroy(id);
    if (cs->pending_offer == id) cs->pending_offer = NULL;
}

static void dev_finished(void *data, struct zwlr_data_control_device_v1 *dev) {
    (void)data;
    (void)dev;
}

static void dev_primary_selection(void *data, struct zwlr_data_control_device_v1 *dev,
                                  struct zwlr_data_control_offer_v1 *id) {
    struct ClipboardState *cs = ((AppState *)data)->clip;
    if (id) {
        zwlr_data_control_offer_v1_destroy(id);
        if (cs->pending_offer == id) cs->pending_offer = NULL;
    }
}

static const struct zwlr_data_control_device_v1_listener dev_listener = {
    .data_offer = dev_data_offer,
    .selection = dev_selection,
    .finished = dev_finished,
    .primary_selection = dev_primary_selection,
};

static void src_send(void *data, struct zwlr_data_control_source_v1 *src,
                     const char *mime_type, int32_t fd) {
    struct ClipboardState *cs = data;
    (void)src;
    if (strcmp(mime_type, "text/plain;charset=utf-8") == 0 ||
        strcmp(mime_type, "text/plain") == 0) {
        size_t off = 0;
        while (off < cs->active_send_len) {
            ssize_t w = write(fd, cs->active_send_text + off, cs->active_send_len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
    }
    close(fd);
}

static void src_cancelled(void *data, struct zwlr_data_control_source_v1 *src) {
    struct ClipboardState *cs = data;
    if (cs->active_src == src) cs->active_src = NULL;
    zwlr_data_control_source_v1_destroy(src);
}

static const struct zwlr_data_control_source_v1_listener src_listener = {
    .send = src_send,
    .cancelled = src_cancelled,
};

bool clipboard_init(AppState *app) {
    struct ClipboardState *cs = calloc(1, sizeof(*cs));
    if (!cs) return false;
    app->clip = cs;

    if (app->data_ctrl_mgr && app->seat) {
        cs->dev = zwlr_data_control_manager_v1_get_data_device(
            app->data_ctrl_mgr, app->seat);
        if (cs->dev) {
            zwlr_data_control_device_v1_add_listener(cs->dev, &dev_listener, app);
        }
    }
    return true;
}

void clipboard_destroy(AppState *app) {
    struct ClipboardState *cs = app->clip;
    if (!cs) return;
    if (cs->active_src) zwlr_data_control_source_v1_destroy(cs->active_src);
    if (cs->pending_offer) zwlr_data_control_offer_v1_destroy(cs->pending_offer);
    if (cs->dev) zwlr_data_control_device_v1_destroy(cs->dev);
    free(cs);
    app->clip = NULL;
}

void clipboard_toggle_pin(AppState *app, int idx) {
    struct ClipboardState *cs = app->clip;
    if (!cs || idx < 0 || idx >= cs->count) return;
    cs->items[idx].pinned = !cs->items[idx].pinned;
}

void clipboard_delete(AppState *app, int idx) {
    struct ClipboardState *cs = app->clip;
    if (!cs || idx < 0 || idx >= cs->count) return;
    if (idx < cs->count - 1) {
        memmove(&cs->items[idx], &cs->items[idx + 1],
                (size_t)(cs->count - 1 - idx) * sizeof(ClipEntry));
    }
    cs->count--;
}

void clipboard_paste_entry(AppState *app, int idx) {
    struct ClipboardState *cs = app->clip;
    if (!cs || idx < 0 || idx >= cs->count) return;

    clipboard_publish_text(app, cs->items[idx].text, cs->items[idx].len);

    if (cs->terminal_paste_mode) {
        input_virt_send_combo(app, KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_V);
    } else {
        input_virt_send_combo(app, KEY_LEFTCTRL, 0, KEY_V);
    }
}
