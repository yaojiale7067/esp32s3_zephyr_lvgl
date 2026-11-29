/*
 * 温湿度屏 —— 逐行照搬 legacy/lib/lvgl/src/ui_test/screens/ui_dht11.c
 *
 * 几何、间距、字号、"数值+单位同一 flex 行"、"色条 + 小标题 + 40pt 数字"
 * 全部与原版一致，只把数据来源换成 Zephyr 侧的 dht11 驱动。
 *
 *  0..37    顶栏 [← Back]  Temperature / Humidity
 *  38..148  两张数据卡片 154x110（琥珀 / 青）
 *  152..208 片内温度卡片 312x56（暖红）
 *  212..239 状态条
 */

#include <lvgl.h>
#include <string.h>

#include "ui_kit.h"
#include "screen_dht.h"

#define GAP      UIK_PANEL_GAP
#define MARGIN   UIK_LEFT
#define CW       UIK_CONTENT_W

#define ROW1_Y   UIK_CONTENT_Y                  /* 38  */
#define ROW1_H   110
#define CARD_W   ((CW - GAP) / 2)               /* 154 */
#define CARD_LX  MARGIN
#define CARD_RX  (MARGIN + CARD_W + GAP)        /* 162 */

#define ROW2_Y   (ROW1_Y + ROW1_H + GAP)        /* 152 */
#define ROW2_H   (UIK_STATUS_Y - ROW2_Y - GAP)  /* 56  */
#define ROW2_X   MARGIN
#define ROW2_W   CW

#define CARD_CW  (CARD_W - 10)                  /* 144 */
#define CHIP_CW  (ROW2_W - 10)                  /* 302 */

static lv_obj_t * s_scr;
static lv_obj_t * s_temp;
static lv_obj_t * s_hum;
static lv_obj_t * s_chip;
static lv_event_cb_t s_back_cb;

/* 一张数据卡片：色条 + 小标题 + "大号数值 + 单位"（flex 行，整体居中） */
static lv_obj_t * make_data_card(lv_obj_t * parent, int x, int y, int w, int h,
				 const char * caption, uint32_t accent,
				 const char * unit_text)
{
	lv_obj_t * card = uik_panel(parent, x, y, w, h);

	uik_accent_bar(card, 0, 0, CARD_CW, accent);

	lv_obj_t * cap = uik_label(card, caption, 0, 0, UIK_C_TEXT_DIM,
				   UIK_FONT_HINT, LV_TEXT_ALIGN_CENTER);
	lv_obj_set_width(cap, LV_PCT(100));
	lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, 7);

	lv_obj_t * row = lv_obj_create(card);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END,
			      LV_FLEX_ALIGN_END);
	lv_obj_set_style_pad_all(row, 0, 0);
	lv_obj_set_style_pad_column(row, 3, 0);
	lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(row, LV_ALIGN_CENTER, 0, 9);

	lv_obj_t * num = lv_label_create(row);
	lv_label_set_text(num, "--");
	lv_obj_set_style_text_font(num, UIK_FONT_NUM, 0);
	lv_obj_set_style_text_color(num, lv_color_hex(UIK_C_TEXT), 0);
	lv_obj_clear_flag(num, LV_OBJ_FLAG_CLICKABLE);

	if (unit_text != NULL) {
		lv_obj_t * u = lv_label_create(row);
		lv_label_set_text(u, unit_text);
		lv_obj_set_style_text_font(u, UIK_FONT_BODY, 0);
		lv_obj_set_style_text_color(u, lv_color_hex(UIK_C_TEXT_DIM), 0);
		lv_obj_clear_flag(u, LV_OBJ_FLAG_CLICKABLE);
		/* 基线补偿：montserrat_40 base_line=8，montserrat_12 base_line=3，
		 * 两个框底对齐后小字基线低 5px，补 5px 下内边距。 */
		lv_obj_set_style_pad_bottom(u, 5, 0);
	}

	return num;
}

static void back_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED && s_back_cb != NULL) {
		s_back_cb(e);
	}
}

lv_obj_t * screen_dht_create(lv_event_cb_t back)
{
	s_back_cb = back;
	s_scr = uik_screen_init();

	uik_topbar(s_scr, "Temperature / Humidity", NULL, back_cb, NULL, NULL, NULL);

	s_temp = make_data_card(s_scr, CARD_LX, ROW1_Y, CARD_W, ROW1_H,
				"TEMPERATURE", UIK_ACCENT_TEMP, "\xC2\xB0" "C");
	s_hum = make_data_card(s_scr, CARD_RX, ROW1_Y, CARD_W, ROW1_H,
			       "HUMIDITY", UIK_ACCENT_HUM, "%RH");

	/* 片内温度卡片：Zephyr 侧还没接内部温度传感器，先占位显示 "--.- °C" */
	lv_obj_t * chip = uik_panel(s_scr, ROW2_X, ROW2_Y, ROW2_W, ROW2_H);
	uik_accent_bar(chip, 0, 0, CHIP_CW, UIK_ACCENT_CHIP);

	lv_obj_t * chip_title = uik_label(chip, "CHIP TEMP", 0, 0, UIK_C_TEXT_DIM,
					  UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);
	lv_obj_align(chip_title, LV_ALIGN_LEFT_MID, 2, 3);

	s_chip = uik_label(chip, "--.- \xC2\xB0" "C", 0, 0, UIK_C_TEXT,
			   UIK_FONT_BIG, LV_TEXT_ALIGN_RIGHT);
	lv_obj_align(s_chip, LV_ALIGN_RIGHT_MID, -2, 3);

	lv_obj_t * status = uik_status_bar(s_scr);
	lv_label_set_text(status,
			  "DHT11 on GPIO7  " LV_SYMBOL_BULLET "  refresh every 2 s");

	return s_scr;
}

void screen_dht_set_values(int16_t t10, uint16_t rh10, bool valid)
{
	if (s_temp == NULL || s_hum == NULL || !valid) {
		return;
	}

	char buf[16];

	lv_snprintf(buf, sizeof(buf), "%d.%d", t10 / 10, t10 % 10);
	const char * cur = lv_label_get_text(s_temp);
	if (cur == NULL || strcmp(cur, buf) != 0) {
		lv_label_set_text(s_temp, buf);
	}

	lv_snprintf(buf, sizeof(buf), "%u.%u", rh10 / 10, rh10 % 10);
	cur = lv_label_get_text(s_hum);
	if (cur == NULL || strcmp(cur, buf) != 0) {
		lv_label_set_text(s_hum, buf);
	}
}

void screen_dht_set_chip(int16_t c10, bool valid)
{
	char buf[16];

	if (s_chip == NULL || !valid) {
		return;
	}

	lv_snprintf(buf, sizeof(buf), "%d.%d \xC2\xB0" "C", c10 / 10, c10 % 10);
	const char * cur = lv_label_get_text(s_chip);
	if (cur == NULL || strcmp(cur, buf) != 0) {
		lv_label_set_text(s_chip, buf);
	}
}

lv_obj_t * screen_dht_obj(void)
{
	return s_scr;
}

