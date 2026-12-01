#ifndef LONGPRESS_H
#define LONGPRESS_H

#include "app.h"

bool longpress_init(AppState *app);
void longpress_destroy(AppState *app);

int longpress_get_ev_fd(AppState *app);
int longpress_get_timer_fd(AppState *app);

void longpress_on_evdev_ready(AppState *app);
void longpress_on_timer_ready(AppState *app);

#endif
