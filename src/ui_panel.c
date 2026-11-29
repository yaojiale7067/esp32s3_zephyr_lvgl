/*
 * 主界面 + 详情页
 *
 * 视觉全部走 legacy 的 ui_kit（直接编译 legacy/lib/lvgl/src/ui_test/ui_kit.c），
 * 和 Arduino 版是同一套规范：
 *   底色 0x1A1A1A、卡片 0x262626、描边 0x592E96、
 *   标题条 40px、行高 35、行距 4、内容宽 312、右侧 6px 滚动条槽。
 *
 * 已实现：温湿度(DHT11)、文件管理(SD)、继电器(GPIO41)。
 * 其余行按 Arduino 版的顺序排好，点进去暂时显示“尚未移植”。
 */

#include "ui_panel.h"
#include "dht11.h"
#include "sd_card.h"
#include "screen_dht.h"
#include "screen_file.h"
#include "screen_relay.h"
#include "screen_nrf.h"

#include <lvgl.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "ui_kit.h"

#define TITLEBAR_H  40
#define MENU_X      UIK_PAD
#define MENU_Y0     (TITLEBAR_H + UIK_PANEL_GAP)      /* 44 */
#define MENU_H      183
#define MENU_W      (UIK_W - 2 * MENU_X)              /* 312 */
#define MENU_ROW_W  (MENU_W - 6)                      /* 306：给滚动条让位 */

enum page_id {
	PAGE_DHT = 0,
	PAGE_FILES,
	PAGE_SERIAL,
	PAGE_WIFI,
	PAGE_BLE,
	PAGE_RELAY,
	PAGE_LED,
	PAGE_RFMON,
	PAGE_NRF,
	PAGE_CC,
};

static lv_obj_t * g_menu_scr;
static lv_obj_t * g_detail_scr;
static lv_obj_t * g_detail_title;
static lv_obj_t * g_touch_label;
static lv_timer_t * g_dht_timer;
static uint32_t g_press_count;

static const struct gpio_dt_spec relay_gpio =
	GPIO_DT_SPEC_GET(DT_NODELABEL(relay), gpios);
static const struct gpio_dt_spec dht_gpio =
	GPIO_DT_SPEC_GET(DT_NODELABEL(dht11), gpios);

static bool relay_on;

/* DHT 后台读取（不占用 LVGL 线程） */
static int16_t g_dht_t10;
static uint16_t g_dht_rh10;
static bool g_dht_valid;
static bool g_dht_running;
static struct k_work_delayable g_dht_work;
static lv_obj_t * g_dht_temp;
static lv_obj_t * g_dht_hum;

uint32_t ui_panel_press_count(void)
{
	return g_press_count;
}

/* ---------- 温湿度页 ---------- */

static void dht_work_cb(struct k_work * work)
{
	if (!g_dht_running) {
		return;
	}

	int16_t t10 = 0;
	uint16_t rh10 = 0;

	if (dht11_read(&dht_gpio, &t10, &rh10) == 0) {
		g_dht_t10 = t10;
		g_dht_rh10 = rh10;
		g_dht_valid = true;
		/* 温湿度屏是照搬 ui_dht11.c 的独立 screen，直接喂数值 */
		screen_dht_set_values(t10, rh10, true);
	}
	k_work_reschedule(&g_dht_work, K_MSEC(2000));
	ARG_UNUSED(work);
}

static void dht_timer_cb(lv_timer_t * t)
{
	char buf[24];

	if (!g_dht_valid) {
		return;                     /* 保留占位文本，等第一次有效数据 */
	}

	lv_snprintf(buf, sizeof(buf), "%d.%d", g_dht_t10 / 10, g_dht_t10 % 10);
	const char * cur = lv_label_get_text(g_dht_temp);
	if (cur == NULL || strcmp(cur, buf) != 0) {
		lv_label_set_text(g_dht_temp, buf);
	}

	lv_snprintf(buf, sizeof(buf), "%u.%u", g_dht_rh10 / 10, g_dht_rh10 % 10);
	cur = lv_label_get_text(g_dht_hum);
	if (cur == NULL || strcmp(cur, buf) != 0) {
		lv_label_set_text(g_dht_hum, buf);
	}
	ARG_UNUSED(t);
}

static void dht_page_build(lv_obj_t * scr)
{
	lv_obj_t * card = uik_panel(scr, UIK_LEFT, UIK_CONTENT_Y,
				    UIK_CONTENT_W, 150);
	lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

	/* 温度：大号数字 + 单位 */
	g_dht_temp = uik_label(card, "--.-", 12, 10, UIK_C_TEXT,
			       UIK_FONT_NUM, LV_TEXT_ALIGN_LEFT);
	uik_label(card, "C", 200, 26, UIK_C_TEXT_DIM,
		  UIK_FONT_BIG, LV_TEXT_ALIGN_LEFT);
	uik_label(card, "温度", 12, 62, UIK_ACCENT_TEMP,
		  UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);

	g_dht_hum = uik_label(card, "--.-", 12, 82, UIK_C_TEXT,
			      UIK_FONT_BIG, LV_TEXT_ALIGN_LEFT);
	uik_label(card, "%%", 130, 86, UIK_C_TEXT_DIM,
		  UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);
	uik_label(card, "湿度", 12, 112, UIK_ACCENT_HUM,
		  UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);

	g_dht_running = true;
	k_work_init_delayable(&g_dht_work, dht_work_cb);
	k_work_reschedule(&g_dht_work, K_NO_WAIT);

	if (g_dht_timer != NULL) {
		lv_timer_del(g_dht_timer);
	}
	g_dht_timer = lv_timer_create(dht_timer_cb, 300, NULL);
}

/* ---------- 文件页 ---------- */

static void file_entry_cb(const char * name, bool is_dir, void * user)
{
	lv_obj_t * list = (lv_obj_t *)user;
	lv_obj_t * row = lv_obj_create(list);

	uik_list_row(row);
	lv_obj_set_height(row, 28);

	lv_obj_t * lbl = lv_label_create(row);
	lv_obj_set_style_text_font(lbl, UIK_FONT_BODY, 0);
	lv_obj_set_style_text_color(lbl,
		lv_color_hex(is_dir ? UIK_ACCENT_FILE : UIK_C_TEXT), 0);
	lv_label_set_text(lbl, name);
	lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
	lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
}

static void files_page_build(lv_obj_t * scr)
{
	int rc = sd_card_init();

	if (rc != 0) {
		uik_label(scr, rc == -ENODEV ? "未检测到 SD 卡" : "挂载失败",
			  UIK_LEFT + 8, UIK_CONTENT_Y + 8, UIK_C_TEXT_DIM,
			  UIK_FONT_BODY, LV_TEXT_ALIGN_LEFT);
		return;
	}

	lv_obj_t * list = lv_obj_create(scr);
	lv_obj_remove_style_all(list);
	lv_obj_set_size(list, UIK_CONTENT_W, UIK_STATUS_Y - UIK_CONTENT_Y - 4);
	lv_obj_align(list, LV_ALIGN_TOP_LEFT, UIK_LEFT, UIK_CONTENT_Y);
	lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list, 3, 0);
	lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
	lv_obj_set_scroll_dir(list, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

	int n = sd_card_list(file_entry_cb, list, 12);

	if (n <= 0) {
		uik_label(scr, n == 0 ? "（空目录）" : "读目录失败",
			  UIK_LEFT + 8, UIK_CONTENT_Y + 8, UIK_C_TEXT_DIM,
			  UIK_FONT_BODY, LV_TEXT_ALIGN_LEFT);
	}
}

/* ---------- 继电器页 ---------- */

static void relay_refresh(void)
{
	char buf[32];

	lv_snprintf(buf, sizeof(buf), "状态  %s", relay_on ? "开" : "关");

	lv_obj_t * lbl = lv_obj_get_child(g_detail_scr, 1);
	if (lbl != NULL) {
		lv_label_set_text(lbl, buf);
	}
}

static void relay_btn_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	relay_on = !relay_on;
	gpio_pin_set_dt(&relay_gpio, relay_on ? 1 : 0);
	printk("relay: %s\n", relay_on ? "on" : "off");
	relay_refresh();
}

static void relay_page_build(lv_obj_t * scr)
{
	relay_refresh();

	lv_obj_t * btn = uik_btn(scr, "切换", UIK_LEFT, UIK_CONTENT_Y + 40,
				 UIK_CONTENT_W, 44,
				 relay_on ? UIK_C_SUCCESS : UIK_C_PRIMARY);
	uik_btn_states(btn, relay_on ? UIK_C_SUCCESS : UIK_C_PRIMARY);
	lv_obj_add_event_cb(btn, relay_btn_cb, LV_EVENT_ALL, NULL);
}

/* ---------- 页面切换 ---------- */

static void back_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	g_dht_running = false;
	if (g_dht_timer != NULL) {
		lv_timer_del(g_dht_timer);
		g_dht_timer = NULL;
	}
	lv_scr_load(g_menu_scr);
}

static void open_page(enum page_id id, const char * title)
{
	/* 温湿度屏：照搬 ui_dht11.c 的独立 screen，不在这里重建 */
	if (id == PAGE_DHT) {
		lv_obj_t * dscr = screen_dht_create(back_cb);
		g_detail_scr = NULL;

		g_dht_running = true;
		k_work_init_delayable(&g_dht_work, dht_work_cb);
		k_work_reschedule(&g_dht_work, K_NO_WAIT);

		if (g_dht_valid) {
			screen_dht_set_values(g_dht_t10, g_dht_rh10, true);
		}
		uik_screen_load(dscr);
		return;
	}

	/* 文件管理屏：照搬 ui_file.c 的独立 screen */
	if (id == PAGE_FILES) {
		lv_obj_t * fscr = screen_file_create(back_cb);
		g_detail_scr = NULL;
		uik_screen_load(fscr);
		return;
	}

	/* 继电器屏：照搬 ui_relay.c 的独立 screen */
	if (id == PAGE_RELAY) {
		lv_obj_t * rscr = screen_relay_create(back_cb);
		g_detail_scr = NULL;
		uik_screen_load(rscr);
		return;
	}

	/* nRF24 屏：按 ui_nrf.c 布局 */
	if (id == PAGE_NRF) {
		lv_obj_t * nscr = screen_nrf_create(back_cb);
		g_detail_scr = NULL;
		uik_screen_load(nscr);
		return;
	}

	/* 其余页暂时沿用简单容器，等对应 screen 照搬过来再替换 */
	if (g_detail_scr != NULL) {
		lv_obj_del(g_detail_scr);
		g_detail_scr = NULL;
	}

	lv_obj_t * scr = uik_screen_init();
	g_detail_scr = scr;

	uik_topbar(scr, title, NULL, back_cb, NULL, NULL, NULL);
	g_detail_title = NULL;

	switch (id) {
	case PAGE_FILES:  files_page_build(scr);  break;
	case PAGE_RELAY:  relay_page_build(scr);  break;

	default:
		uik_label(scr, "尚未移植", UIK_LEFT + 8, UIK_CONTENT_Y + 8,
			  UIK_C_TEXT_DIM, UIK_FONT_BODY, LV_TEXT_ALIGN_LEFT);
		printk("ui: page %d not ported yet\n", (int)id);
		break;
	}

	uik_screen_load(scr);
}

/* ---------- 菜单 ---------- */

static void row_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	enum page_id id = (enum page_id)(uintptr_t)lv_event_get_user_data(e);

	switch (id) {
	case PAGE_DHT:    open_page(id, "温湿度");   break;
	case PAGE_FILES:  open_page(id, "文件管理"); break;
	case PAGE_SERIAL: open_page(id, "串口工具"); break;
	case PAGE_WIFI:   open_page(id, "WiFi");     break;
	case PAGE_BLE:    open_page(id, "蓝牙");     break;
	case PAGE_RELAY:  open_page(id, "继电器");   break;
	case PAGE_LED:    open_page(id, "灯带");     break;
	case PAGE_RFMON:  open_page(id, "RF Monitor"); break;
	case PAGE_NRF:    open_page(id, "nRF24");    break;
	case PAGE_CC:     open_page(id, "CC1101");   break;
	}
}

static void menu_row(lv_obj_t * parent, const char * symbol, const char * title,
		     uint32_t accent, enum page_id id)
{
	uik_menu_row_icon(parent, 0, 0, MENU_ROW_W, UIK_ROW_H,
			  symbol, title, accent, UIK_C_SURFACE,
			  row_cb, (void *)(uintptr_t)id, NULL);
}

/* ---------- 触摸坐标（右上角，调试用） ---------- */

void ui_panel_set_touch(uint16_t x, uint16_t y, bool pressed)
{
	char buf[20];

	if (g_touch_label == NULL) {
		return;
	}

	if (pressed) {
		lv_snprintf(buf, sizeof(buf), "%u,%u", x, y);
	} else {
		lv_snprintf(buf, sizeof(buf), "");
	}

	const char * cur = lv_label_get_text(g_touch_label);
	if (cur != NULL && strcmp(cur, buf) == 0) {
		return;
	}
	lv_label_set_text(g_touch_label, buf);
}

lv_obj_t * ui_panel_create(void)
{
	if (gpio_is_ready_dt(&relay_gpio)) {
		gpio_pin_configure_dt(&relay_gpio, GPIO_OUTPUT_INACTIVE);
	}

	lv_obj_t * scr = uik_screen_init();
	g_menu_scr = scr;

	/* 标题条：左 "ESP32-S3" 20pt，右版本号 10pt */
	lv_obj_t * bar = lv_obj_create(scr);
	lv_obj_remove_style_all(bar);
	lv_obj_set_size(bar, UIK_W, TITLEBAR_H);
	lv_obj_align(bar, LV_ALIGN_TOP_LEFT, 0, 0);
	lv_obj_set_style_bg_color(bar, lv_color_hex(UIK_C_BG), 0);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
	lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

	lv_obj_t * title = lv_label_create(bar);
	lv_label_set_text(title, "ESP32-S3");
	lv_obj_set_style_text_font(title, UIK_FONT_BIG, 0);
	lv_obj_set_style_text_color(title, lv_color_hex(UIK_C_TEXT), 0);
	lv_obj_align(title, LV_ALIGN_LEFT_MID, UIK_PAD, 0);
	lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

	g_touch_label = lv_label_create(bar);
	lv_label_set_text(g_touch_label, "");
	lv_obj_set_style_text_font(g_touch_label, UIK_FONT_HINT, 0);
	lv_obj_set_style_text_color(g_touch_label, lv_color_hex(UIK_C_TEXT_FAINT), 0);
	lv_obj_align(g_touch_label, LV_ALIGN_RIGHT_MID, -UIK_PAD, 0);
	lv_obj_clear_flag(g_touch_label, LV_OBJ_FLAG_CLICKABLE);

	uik_separator(scr, 0, TITLEBAR_H, UIK_W);

	/* 可滚动菜单容器 */
	lv_obj_t * menu = lv_obj_create(scr);
	lv_obj_remove_style_all(menu);
	lv_obj_set_size(menu, MENU_W, MENU_H);
	lv_obj_align(menu, LV_ALIGN_TOP_LEFT, MENU_X, MENU_Y0);
	lv_obj_set_style_bg_color(menu, lv_color_hex(UIK_C_BG), 0);
	lv_obj_set_style_bg_opa(menu, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_row(menu, UIK_PANEL_GAP, 0);
	lv_obj_set_style_pad_right(menu, 6, 0);
	lv_obj_set_flex_flow(menu, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(menu, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(menu, LV_SCROLLBAR_MODE_AUTO);
	lv_obj_set_style_width(menu, 4, LV_PART_SCROLLBAR);
	lv_obj_set_style_bg_color(menu, lv_color_hex(UIK_C_NEUTRAL_HI), LV_PART_SCROLLBAR);
	lv_obj_set_style_bg_opa(menu, LV_OPA_COVER, LV_PART_SCROLLBAR);
	lv_obj_set_style_radius(menu, 2, LV_PART_SCROLLBAR);

	/* 只保留已实现的功能入口：串口工具/WiFi/蓝牙/CC1101 的屏都删掉了，
	 * 对应的串口命令（ls/cat/nrf/relay…）在 shell 里可用。 */
	menu_row(menu, LV_SYMBOL_TINT,      "Temp / RH",     UIK_ACCENT_TEMP,  PAGE_DHT);
	menu_row(menu, LV_SYMBOL_DIRECTORY, "File Manager",  UIK_ACCENT_FILE,  PAGE_FILES);
	menu_row(menu, LV_SYMBOL_POWER,     "Relay / Device",UIK_ACCENT_CHIP,  PAGE_RELAY);
	menu_row(menu, LV_SYMBOL_USB,       "nRF24 Sniffer", UIK_ACCENT_NRF,   PAGE_NRF);

	uik_screen_load(scr);
	return scr;
}
