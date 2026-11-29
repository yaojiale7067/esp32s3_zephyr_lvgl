#ifndef FT6336_H
#define FT6336_H

#include <stdbool.h>
#include <stdint.h>

/* 最近一次触摸状态（供界面显示用）。返回 true 表示当前有手指按下。 */
bool ft6336_get_last(uint16_t * x, uint16_t * y);

/* 累计按下次数（和 LVGL 收到的点按次数对比，验证链路是否通） */
uint32_t ft6336_down_count(void);

#endif
