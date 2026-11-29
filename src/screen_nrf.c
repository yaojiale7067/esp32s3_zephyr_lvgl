/*
 * nRF24 屏 —— 按 legacy/screens/ui_nrf.c 的布局移植
 *
 *   0..37     顶栏 [← Back] nRF24  [▶ Scan]
 *   38..82    统计卡片：PKTS | CH | RATE | HW 四列（各 75 宽）
 *   84..104   标题 + [Pkts][Spec] 模式切换
 *   106..206  内容区：抓包列表 或 312x100 频谱画布（瀑布）
 *   208..239  状态条
 *
 * 画布缓冲 62KB（312x100 RGB565），DRAM 紧张时拿不到就自动退回列表模式。
 */

#include <lvgl.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "ui_kit.h"
#include "nrf24.h"
#include "screen_nrf.h"

#define NRF_CARD_Y   UIK_CONTENT_Y                          /* 38  */
#define NRF_CARD_H   44
#define NRF_HDR_Y    (NRF_CARD_Y + NRF_CARD_H + 2)          /* 84  */
#define NRF_HDR_H    20
#define NRF_LIST_Y   (NRF_HDR_Y + NRF_HDR_H + 2)            /* 106 */
#define NRF_LIST_H   100
#define NRF_COL_W    75
#define NRF_SPEC_W   312
#define NRF_SPEC_H   100

#define ROWS_MAX     8

static lv_obj_t * s_scr;
static lv_obj_t * s_val[4];
static lv_obj_t * s_list;
static lv_obj_t * s_canvas;
static lv_obj_t * s_status;
static lv_obj_t * s_btn_pkts;
static lv_obj_t * s_btn_spec;
static lv_obj_t * s_run_btn;
static lv_obj_t * s_run_lbl;

static lv_color_t * s_cbuf;
static bool s_spec_mode;
static bool s_running;
static lv_event_cb_t s_back_cb;
static lv_timer_t * s_timer;

static uint32_t s_last_version = 0xFFFFFFFFu;

/* 活动度 → 颜色：黑 → 蓝 → 青 → 绿 → 黄 → 红 */
static lv_color_t act_color(uint8_t v)
{
	if (v < 32)  return lv_color_hex(0x101820);
	if (v < 80)  return lv_color_hex(0x1E3A8A);
	if (v < 130) return lv_color_hex(0x0E7490);
	if (v < 180) return lv_color_hex(0x15803D);
	if (v < 225) return lv_color_hex(0xCA8A04);
	return lv_color_hex(0xDC2626);
}

/* 频谱瀑布：整块上移一行，底行画最新一轮 */
static void spec_push_row(const uint8_t * act)
{
	if (s_cbuf == NULL) {
		return;
	}

	memmove(s_cbuf, s_cbuf + NRF_SPEC_W,
		(size_t)NRF_SPEC_W * (NRF_SPEC_H - 1) * sizeof(lv_color_t));

	lv_color_t * row = s_cbuf + (size_t)NRF_SPEC_W * (NRF_SPEC_H - 1);

	for (int x = 0; x < NRF_SPEC_W; x++) {
		/* 312 像素 / 126 信道 ≈ 2.48，按比例取信道 */
		int ch = (x * NRF_CH_NUM) / NRF_SPEC_W;

		if (ch >= NRF_CH_NUM) {
			ch = NRF_CH_NUM - 1;
		}
		row[x] = act_color(act[ch]);
	}
	lv_obj_invalidate(s_canvas);
}

static void fill_canvas_bg(void)
{
	if (s_cbuf == NULL) {
		return;
	}
	for (size_t i = 0; i < (size_t)NRF_SPEC_W * NRF_SPEC_H; i++) {
		s_cbuf[i] = lv_color_hex(0x101820);
	}
	lv_obj_invalidate(s_canvas);
}

static void set_label(lv_obj_t * lbl, const char * text)
{
	const char * cur;

	if (lbl == NULL) {
		return;
	}
	cur = lv_label_get_text(lbl);
	if (cur != NULL && strcmp(cur, text) == 0) {
		return;
	}
	lv_label_set_text(lbl, text);
}

static void refresh_packets(const nrf_stats_t * st)
{
	char buf[64];

	lv_obj_clean(s_list);

	if (st->pkt_count == 0) {
		lv_obj_t * btn = lv_list_add_btn(s_list, LV_SYMBOL_EYE_OPEN,
						 st->available ? "waiting for packets..."
							       : "nRF24 not detected");
		uik_list_row(btn);
		return;
	}

	for (int i = 0; i < st->pkt_count; i++) {
		const nrf_pkt_t * p = &st->pkts[i];
		char hex[3 * 8 + 1];
		int n = 0;

		for (int b = 0; b < 8 && b < p->len; b++) {
			static const char * d = "0123456789ABCDEF";
			hex[n++] = d[p->data[b] >> 4];
			hex[n++] = d[p->data[b] & 0x0F];
			hex[n++] = ' ';
		}
		hex[n] = 0;
		lv_snprintf(buf, sizeof(buf), "ch%u %s", p->ch, hex);

		lv_obj_t * btn = lv_list_add_btn(s_list, NULL, buf);
		uik_list_row(btn);
	}
}

static void timer_cb(lv_timer_t * t)
{
	nrf_stats_t st;
	uint8_t act[NRF_CH_NUM];
	char buf[16];

	nrf_get_stats(&st);

	lv_snprintf(buf, sizeof(buf), "%u", st.packets);
	set_label(s_val[0], buf);

	lv_snprintf(buf, sizeof(buf), "%u", st.channel);
	set_label(s_val[1], buf);

	set_label(s_val[2], nrf_rate_name(st.rate_idx));
	set_label(s_val[3], st.available ? "OK" : "--");

	if (s_run_btn != NULL) {
		bool run = st.active;

		if (run != s_running) {
			s_running = run;
			lv_label_set_text(s_run_lbl, run ? LV_SYMBOL_PAUSE " Stop"
							 : LV_SYMBOL_PLAY " Scan");
			uik_btn_states(s_run_btn, run ? UIK_C_DANGER : UIK_C_PRIMARY);
		}
	}

	if (s_spec_mode && s_cbuf != NULL) {
		uint32_t live_seq = 0;
		uint8_t cur = 0;

		nrf_get_spectrum(act, NULL, &live_seq, &cur);
		if (live_seq != s_last_version) {
			s_last_version = live_seq;
			spec_push_row(act);
		}
	} else if (st.version != s_last_version) {
		s_last_version = st.version;
		refresh_packets(&st);
	}

	ARG_UNUSED(t);
}

static void back_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED && s_back_cb != NULL) {
		s_back_cb(e);
	}
}

static void run_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	if (s_running) {
		nrf_sniffer_stop();
		lv_label_set_text(s_status, "stopped " LV_SYMBOL_BULLET " RX only");
	} else {
		if (!nrf_sniffer_init()) {
			lv_label_set_text(s_status, "nRF24 not detected");
			return;
		}
		nrf_sniffer_start(-1);
		lv_label_set_text(s_status, "scanning " LV_SYMBOL_BULLET " RX only");
	}
}

static void set_mode(bool spec)
{
	s_spec_mode = spec;

	if (spec && s_cbuf == NULL) {
		lv_label_set_text(s_status, "no memory for spectrum");
		return;
	}

	if (spec) {
		lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
		lv_obj_clear_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);
		uik_btn_states(s_btn_spec, UIK_C_PRIMARY);
		uik_btn_states(s_btn_pkts, UIK_C_NEUTRAL);
		s_last_version = 0xFFFFFFFFu;
	} else {
		lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);
		lv_obj_clear_flag(s_list, LV_OBJ_FLAG_HIDDEN);
		uik_btn_states(s_btn_pkts, UIK_C_PRIMARY);
		uik_btn_states(s_btn_spec, UIK_C_NEUTRAL);
		s_last_version = 0xFFFFFFFFu;
	}
}

static void mode_pkts_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		set_mode(false);
	}
}

static void mode_spec_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		set_mode(true);
	}
}

lv_obj_t * screen_nrf_create(lv_event_cb_t back)
{
	s_back_cb = back;
	s_running = nrf_sniffer_active();

	s_scr = uik_screen_init();

	uik_topbar(s_scr, "nRF24", LV_SYMBOL_PLAY " Scan", back_cb, run_cb,
		   NULL, &s_run_btn);
	if (s_run_btn != NULL) {
		s_run_lbl = lv_obj_get_child(s_run_btn, 0);
		uik_btn_states(s_run_btn, UIK_C_PRIMARY);
	}

	/* 统计卡片：四列 */
	lv_obj_t * card = uik_panel(s_scr, UIK_LEFT, NRF_CARD_Y, UIK_CONTENT_W, NRF_CARD_H);
	static const char * cap[4] = { "PKTS", "CH", "RATE", "HW" };

	for (int i = 0; i < 4; i++) {
		int x = i * NRF_COL_W;

		s_val[i] = uik_label(card, "-", x, 1, UIK_C_TEXT, UIK_FONT_BIG,
				     LV_TEXT_ALIGN_CENTER);
		lv_obj_set_width(s_val[i], NRF_COL_W);
		lv_obj_align(s_val[i], LV_ALIGN_TOP_LEFT, x, 1);

		lv_obj_t * c = uik_label(card, cap[i], x, 25, UIK_C_TEXT_DIM,
					 UIK_FONT_HINT, LV_TEXT_ALIGN_CENTER);
		lv_obj_set_width(c, NRF_COL_W);
		lv_obj_align(c, LV_ALIGN_TOP_LEFT, x, 25);

		if (i > 0) {
			uik_separator(card, x, 6, 1);
		}
	}

	/* 标题 + 模式切换 */
	lv_obj_t * hdr = uik_label(s_scr, "nRF24L01+ sniffer", UIK_LEFT, NRF_HDR_Y + 4,
				   UIK_C_TEXT_DIM, UIK_FONT_HINT, LV_TEXT_ALIGN_LEFT);
	lv_obj_set_width(hdr, 140);
	lv_label_set_long_mode(hdr, LV_LABEL_LONG_DOT);

	s_btn_pkts = uik_btn(s_scr, "Pkts", UIK_LEFT + 144, NRF_HDR_Y, 74, NRF_HDR_H,
			     UIK_C_NEUTRAL);
	lv_obj_add_event_cb(s_btn_pkts, mode_pkts_cb, LV_EVENT_CLICKED, NULL);

	s_btn_spec = uik_btn(s_scr, "Spec", UIK_LEFT + 222, NRF_HDR_Y, 82, NRF_HDR_H,
			     UIK_C_NEUTRAL);
	lv_obj_add_event_cb(s_btn_spec, mode_spec_cb, LV_EVENT_CLICKED, NULL);

	/* 抓包列表 */
	s_list = lv_list_create(s_scr);
	lv_obj_set_size(s_list, UIK_CONTENT_W, NRF_LIST_H);
	lv_obj_align(s_list, LV_ALIGN_TOP_LEFT, UIK_LEFT, NRF_LIST_Y);
	uik_list(s_list);
	lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

	/* 频谱画布（拿不到内存就只用列表） */
	s_cbuf = k_malloc((size_t)NRF_SPEC_W * NRF_SPEC_H * sizeof(lv_color_t));
	if (s_cbuf != NULL) {
		s_canvas = lv_canvas_create(s_scr);
		lv_canvas_set_buffer(s_canvas, s_cbuf, NRF_SPEC_W, NRF_SPEC_H,
				     LV_IMG_CF_TRUE_COLOR);
		lv_obj_align(s_canvas, LV_ALIGN_TOP_LEFT, UIK_LEFT, NRF_LIST_Y);
		lv_obj_clear_flag(s_canvas, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_HIDDEN);
		fill_canvas_bg();
	}

	s_status = uik_status_bar(s_scr);
	lv_label_set_text(s_status, nrf_sniffer_available()
				   ? "RX only " LV_SYMBOL_BULLET " tap Scan"
				   : "nRF24 not detected");

	set_mode(false);
	s_timer = lv_timer_create(timer_cb, 250, NULL);

	return s_scr;
}

lv_obj_t * screen_nrf_obj(void)
{
	return s_scr;
}

void screen_nrf_destroy(void)
{
	if (s_timer != NULL) {
		lv_timer_del(s_timer);
		s_timer = NULL;
	}
	if (s_scr != NULL) {
		lv_obj_del(s_scr);
		s_scr = NULL;
	}
}
