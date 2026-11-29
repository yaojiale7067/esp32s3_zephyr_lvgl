#ifndef SCREEN_DHT_H
#define SCREEN_DHT_H

#include <lvgl.h>
#include <stdbool.h>
#include <stdint.h>

lv_obj_t * screen_dht_create(lv_event_cb_t back_cb);
void screen_dht_set_values(int16_t t10, uint16_t rh10, bool valid);
void screen_dht_set_chip(int16_t c10, bool valid);
lv_obj_t * screen_dht_obj(void);

#endif
