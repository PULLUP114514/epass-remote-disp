#pragma once

#include "hal_display.h"

typedef struct cast_controls cast_controls_t;
typedef enum { CAST_CONTINUE, CAST_DISCONNECT, CAST_EXIT, CAST_CONFIGURE, CAST_REFRESH_CODE } cast_action_t;

cast_controls_t *cast_controls_create(hal_display_t *drm, int hid_fd);
cast_action_t cast_controls_update(cast_controls_t *controls, bool video, bool session_changed,
                                   uint32_t now);
void cast_controls_destroy(cast_controls_t *controls);
