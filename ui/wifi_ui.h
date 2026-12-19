#pragma once
#include "lvgl.h"
#include <stdbool.h>
void wifi_ui_open(lv_obj_t *screen);
void wifi_ui_close(void);
bool wifi_ui_button(int id);
