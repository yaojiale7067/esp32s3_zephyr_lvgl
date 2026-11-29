#ifndef SCREEN_NRF_H
#define SCREEN_NRF_H

#include <lvgl.h>

lv_obj_t * screen_nrf_create(lv_event_cb_t back_cb);
lv_obj_t * screen_nrf_obj(void);
void screen_nrf_destroy(void);

#endif
