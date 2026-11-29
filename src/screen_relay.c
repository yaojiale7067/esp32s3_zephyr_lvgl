/*
 * 继电器屏 —— 逐行照搬 legacy/lib/lvgl/src/ui_test/screens/ui_relay.c
 *
 *   0..37     顶栏 [← Back] Relay Control
 *   38..154   状态卡片：琥珀条 + "RELAY • GPIO 41" + 40pt 大字 + 96x48 大开关
 *   158..208  信息卡片：接线与串口命令
 *   212..239  状态条
 *
 * 只把业务层换成 Zephyr 的 gpio 调用；开关配色、几何、字号全部原样。
 */

#include <lvgl.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/printk.h>

#include "ui_kit.h"
#include "screen_relay.h"

#define RL_CARD_Y   UIK_CONTENT_Y                              /* 38  */
#define RL_CARD_H   116                                        /* 116 */
#define RL_INFO_Y   (RL_CARD_Y + RL_CARD_H + UIK_PANEL_GAP)    /* 158 */
#define RL_INFO_H   (UIK_STATUS_Y - RL_INFO_Y - UIK_PANEL_GAP) /* 50  */
#define RL_CARD_CW  (UIK_CONTENT_W - 10)                       /* 302 */

#define RL_SW_W     96
#define RL_SW_H     48

static const struct gpio_dt_spec relay_gpio =
	GPIO_DT_SPEC_GET(DT_NODELABEL(relay), gpios);

static lv_obj_t * s_scr;
static lv_obj_t * s_sw;
static lv_obj_t * s_state_lbl;
static lv_obj_t * s_status;
static lv_event_cb_t s_back_cb;
static bool s_on;

static void relay_apply_state(bool on)
{
	if (s_sw != NULL) {
		if (on) {
			lv_obj_add_state(s_sw, LV_STATE_CHECKED);
		} else {
			lv_obj_clear_state(s_sw, LV_STATE_CHECKED);
		}
	}
	if (s_state_lbl != NULL) {
		lv_label_set_text(s_state_lbl, on ? "ON" : "OFF");
		lv_obj_set_style_text_color(s_state_lbl,
			lv_color_hex(on ? UIK_C_OK_TEXT : UIK_C_TEXT_DIM), 0);
	}
}

static void back_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED && s_back_cb != NULL) {
		s_back_cb(e);
	}
}

static void switch_value_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
		return;
	}

	lv_obj_t * sw = lv_event_get_target(e);
	s_on = lv_obj_has_state(sw, LV_STATE_CHECKED);

	gpio_pin_set_dt(&relay_gpio, s_on ? 1 : 0);
	printk("relay: %s\n", s_on ? "on" : "off");

	relay_apply_state(s_on);

	if (s_status != NULL) {
		lv_label_set_text(s_status,
			s_on ? "Relay ON  " LV_SYMBOL_BULLET "  GPIO41 = active"
			     : "Relay OFF  " LV_SYMBOL_BULLET "  GPIO41 = idle");
		lv_obj_set_style_text_color(s_status,
			lv_color_hex(s_on ? UIK_C_OK_TEXT : UIK_C_TEXT_DIM), 0);
	}
}

lv_obj_t * screen_relay_create(lv_event_cb_t back)
{
	s_back_cb = back;

	if (gpio_is_ready_dt(&relay_gpio)) {
		gpio_pin_configure_dt(&relay_gpio, GPIO_OUTPUT_INACTIVE);
		s_on = gpio_pin_get_dt(&relay_gpio) > 0;
	}

	s_scr = uik_screen_init();
	uik_topbar(s_scr, "Relay Control", NULL, back_cb, NULL, NULL, NULL);

	/* 状态卡片 */
	lv_obj_t * card = uik_panel(s_scr, UIK_LEFT, RL_CARD_Y, UIK_CONTENT_W, RL_CARD_H);
	uik_accent_bar(card, 0, 0, RL_CARD_CW, UIK_ACCENT_TEMP);

	lv_obj_t * title = uik_label(card, "RELAY " LV_SYMBOL_BULLET " GPIO 41",
				     0, 0, UIK_C_TEXT_DIM, UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);
	lv_obj_align(title, LV_ALIGN_TOP_LEFT, 2, 8);

	s_state_lbl = uik_label(card, "OFF", 0, 0, UIK_C_TEXT_DIM,
				UIK_FONT_NUM, LV_TEXT_ALIGN_LEFT);
	lv_obj_align(s_state_lbl, LV_ALIGN_LEFT_MID, 26, 14);

	s_sw = lv_switch_create(card);
	lv_obj_set_size(s_sw, RL_SW_W, RL_SW_H);
	lv_obj_align(s_sw, LV_ALIGN_RIGHT_MID, -22, 14);
	lv_obj_add_event_cb(s_sw, switch_value_cb, LV_EVENT_VALUE_CHANGED, NULL);

	lv_obj_set_style_bg_color(s_sw, lv_color_hex(UIK_C_NEUTRAL), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(s_sw, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(s_sw, lv_color_hex(UIK_C_SUCCESS),
				  LV_PART_INDICATOR | LV_STATE_CHECKED);
	lv_obj_set_style_bg_opa(s_sw, LV_OPA_COVER,
				LV_PART_INDICATOR | LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(s_sw, lv_color_hex(UIK_C_TEXT), LV_PART_KNOB);
	lv_obj_set_style_bg_opa(s_sw, LV_OPA_COVER, LV_PART_KNOB);
	lv_obj_set_style_shadow_width(s_sw, 0, LV_PART_KNOB);

	/* 信息卡片 */
	lv_obj_t * info = uik_panel(s_scr, UIK_LEFT, RL_INFO_Y, UIK_CONTENT_W, RL_INFO_H);
	lv_obj_t * l1 = uik_label(info, "Wiring: IN -> GPIO41", 0, 0,
				  UIK_C_TEXT_DIM, UIK_FONT_BODY, LV_TEXT_ALIGN_LEFT);
	lv_obj_align(l1, LV_ALIGN_TOP_LEFT, 2, 4);

	lv_obj_t * l2 = uik_label(info, "Serial: panel relay on | off | toggle", 0, 0,
				  UIK_C_TEXT_FAINT, UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);
	lv_obj_align(l2, LV_ALIGN_TOP_LEFT, 2, 22);

	s_status = uik_status_bar(s_scr);
	lv_label_set_text(s_status, "Relay output on GPIO 41");
	lv_obj_set_style_text_color(s_status, lv_color_hex(UIK_C_TEXT_DIM), 0);

	relay_apply_state(s_on);
	return s_scr;
}

lv_obj_t * screen_relay_obj(void)
{
	return s_scr;
}
