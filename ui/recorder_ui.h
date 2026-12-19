#pragma once
#include "lvgl.h"
#include <stdbool.h>
void recorder_ui_open(lv_obj_t *screen);
void recorder_ui_close(void);
bool recorder_ui_button(int id);

void recorder_ui_external_cancel(void); /* tab hidden or another conversation started */

/* Called by the persistent face timer, on the LVGL thread. */
void recorder_ui_wake_tick(void);
bool recorder_ui_wake_armed(void);
void recorder_ui_wake_disarm(void);
