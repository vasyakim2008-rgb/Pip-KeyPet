#pragma once
#include "lvgl.h"
#include <stdbool.h>
void recorder_ui_open(lv_obj_t *screen);
void recorder_ui_close(void);
bool recorder_ui_button(int id);
