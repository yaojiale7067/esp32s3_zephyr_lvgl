#ifndef UI_PANEL_H
#define UI_PANEL_H

#include <lvgl.h>

#include <stdbool.h>
#include <stdint.h>

/* 面板主界面：与 Arduino 版 ui_Screen1 同一个视觉（顶栏 + 菜单行），
 * 后续按 PORTING.md 逐个补齐。 */
lv_obj_t * ui_panel_create(void);

/* 右上角触摸指示：显示当前坐标，没有按下时显示 "touch" */
void ui_panel_set_touch(uint16_t x, uint16_t y, bool pressed);

/* LVGL 层累计收到的点按次数（验证触摸→界面这条链路） */
uint32_t ui_panel_press_count(void);

#endif
