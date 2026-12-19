#pragma once
#include "epnetwork.h"
#include "hal_display.h"
#include <lvgl.h>

lv_display_t *panel_display(hal_buffer_t *buffer, hal_buffer_t *second);
int allocate_waiting_panel(hal_display_t *drm, hal_buffer_t *buffer);
int show_waiting(hal_display_t *drm, hal_buffer_t *buffer);
int show_wifi_waiting(hal_display_t *drm, hal_buffer_t *buffer,
                      const epnetwork_status_t *status, const char *pair_code);
int hide_panel(hal_display_t *drm, hal_buffer_t *buffer, int layer);
