/*
 * 文件管理屏 —— 逐行照搬 legacy/lib/lvgl/src/ui_test/screens/ui_file.c
 *
 *   0..37     顶栏：[← Back]   File Manager   [⟳]
 *   40..66    工具栏：[Normal][Copy][Delete]  [＋ New]   四等分
 *   70..85    路径行：Path: /SD:
 *   88..176   文件列表
 *   180..208  操作行：[⬆ Send]            [✎ Edit]     各 154 宽
 *   212..239  状态提示
 *
 * 只把业务层换成 Zephyr 侧的 sd_card：
 *   点文件 = 选中；Send = 把内容打到串口；Delete 模式下点文件 = 删除；
 *   New = 新建 new.txt；Edit 暂未实现（保留按钮与样式）。
 */

#include <lvgl.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "ui_kit.h"
#include "sd_card.h"
#include "screen_file.h"

#define GAP          UIK_PANEL_GAP
#define MARGIN       UIK_LEFT
#define CW           UIK_CONTENT_W

#define F_BAR_Y    (UIK_CONTENT_Y + 2)           /* 40 */
#define F_BAR_H    26
#define F_MODE_W   ((CW - 3 * GAP) / 4)          /* 75 */
#define F_PATH_Y   70
#define F_LIST_Y   88
#define F_LIST_H   88
#define F_ACT_H    28
#define F_ACT_Y    (UIK_STATUS_Y - GAP - F_ACT_H)  /* 180 */
#define F_BTN_W    ((CW - GAP) / 2)              /* 154 */

#define LIST_MAX   24

static lv_obj_t * s_scr;
static lv_obj_t * s_list;
static lv_obj_t * s_path;
static lv_obj_t * s_status;
static lv_obj_t * s_send;
static lv_obj_t * s_edit;
static lv_obj_t * s_mode_normal;
static lv_obj_t * s_mode_copy;
static lv_obj_t * s_mode_delete;
static lv_event_cb_t s_back_cb;

static char s_selected[64];
static int s_mode;      /* 0 normal / 1 copy / 2 delete */

/* 当前目录（相对挂载点，"" = 根）。点目录进入，点 ".." 返回上一级。 */
static char s_cwd[96];

/* 每行一个独立的名字副本：sd_card_list 传进来的指针是复用的栈缓冲，
 * 直接当 user_data 会让所有行都指向同一个名字。 */
static char s_names[LIST_MAX][48];
static bool s_is_dir[LIST_MAX];
static int s_name_count;

/* ---------- 样式小工具（与原文件一致） ---------- */

static lv_obj_t * make_mode_btn(lv_obj_t * parent, int x, const char * text)
{
	lv_obj_t * b = lv_btn_create(parent);

	lv_obj_set_size(b, F_MODE_W, F_BAR_H);
	lv_obj_align(b, LV_ALIGN_TOP_LEFT, x, F_BAR_Y);
	lv_obj_set_style_radius(b, UIK_RADIUS, 0);
	lv_obj_set_style_pad_all(b, 0, 0);
	uik_btn_states(b, UIK_C_SURFACE);

	lv_obj_t * l = lv_label_create(b);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_font(l, UIK_FONT_BODY, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(UIK_C_TEXT_DIM), 0);
	lv_obj_center(l);
	return b;
}

static lv_obj_t * make_action_btn(lv_obj_t * parent, int x, const char * text,
				  lv_event_cb_t cb)
{
	lv_obj_t * b = lv_btn_create(parent);

	lv_obj_set_size(b, F_BTN_W, F_ACT_H);
	lv_obj_align(b, LV_ALIGN_TOP_LEFT, x, F_ACT_Y);
	lv_obj_set_style_radius(b, UIK_RADIUS, 0);
	lv_obj_set_style_pad_all(b, 0, 0);
	uik_btn_states(b, UIK_C_NEUTRAL);

	lv_obj_t * l = lv_label_create(b);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_font(l, UIK_FONT_TITLE, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(UIK_C_TEXT), 0);
	lv_obj_center(l);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
	return b;
}

static void set_status(const char * text, uint32_t color)
{
	lv_label_set_text(s_status, text);
	lv_obj_set_style_text_color(s_status, lv_color_hex(color), 0);
}

/* ---------- 列表 ---------- */

/* 当前目录 + 名字 → 相对挂载点的路径 */
static void make_rel(const char * name, char * out, size_t len)
{
	if (s_cwd[0] == 0) {
		lv_snprintf(out, len, "%s", name);
	} else {
		lv_snprintf(out, len, "%s/%s", s_cwd, name);
	}
}

static void refresh_list(void);

/* 进入子目录 / 返回上一级 */
static void enter_dir(const char * name)
{
	char next[96];

	if (strcmp(name, "..") == 0) {
		char * slash = strrchr(s_cwd, '/');

		if (slash != NULL) {
			*slash = 0;
		} else {
			s_cwd[0] = 0;
		}
	} else {
		if (s_cwd[0] == 0) {
			lv_snprintf(next, sizeof(next), "%s", name);
		} else {
			lv_snprintf(next, sizeof(next), "%s/%s", s_cwd, name);
		}
		lv_snprintf(s_cwd, sizeof(s_cwd), "%s", next);
	}

	s_selected[0] = 0;
	refresh_list();
}

static void item_cb(lv_event_t * e)
{
	printk("file: item event %d\n", (int)lv_event_get_code(e));
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	int idx = (int)(uintptr_t)lv_event_get_user_data(e);
	const char * name = s_names[idx];
	bool is_dir = s_is_dir[idx];
	char msg[80];

	if (strcmp(name, "..") == 0) {
		enter_dir("..");
		return;
	}

	/* 点目录：进入（任何模式下都优先导航，否则无法浏览） */
	if (is_dir && s_mode != 2) {
		enter_dir(name);
		return;
	}

	if (s_mode == 2) {
		char rel[128];

		make_rel(name, rel, sizeof(rel));
		int rc = sd_card_delete(rel);

		lv_snprintf(msg, sizeof(msg), rc == 0 ? "Deleted: %s" : "Delete failed: %s", name);
		set_status(msg, rc == 0 ? UIK_C_OK_TEXT : UIK_C_ERR_TEXT);
		refresh_list();
		return;
	}

	if (s_mode == 1) {
		set_status("Copy 模式尚未移植", UIK_C_WARN_TEXT);
		return;
	}

	lv_snprintf(s_selected, sizeof(s_selected), "%s", name);
	lv_snprintf(msg, sizeof(msg), "Selected: %s", name);
	set_status(msg, UIK_C_TEXT_DIM);
}

static void add_item(const char * name, bool is_dir, void * user)
{
	ARG_UNUSED(user);

	if (s_name_count >= LIST_MAX) {
		return;
	}

	int idx = s_name_count++;
	char * slot = s_names[idx];

	lv_snprintf(slot, 48, "%s", name);
	s_is_dir[idx] = is_dir;

	lv_obj_t * btn = lv_list_add_btn(s_list,
					 is_dir ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_FILE, slot);
	uik_list_row(btn);

	lv_obj_add_event_cb(btn, item_cb, LV_EVENT_ALL, (void *)(uintptr_t)idx);

	if (is_dir) {
		lv_obj_t * lbl = lv_obj_get_child(btn, 1);
		if (lbl != NULL) {
			lv_obj_set_style_text_color(lbl, lv_color_hex(UIK_ACCENT_FILE), 0);
		}
	}
}

static void refresh_list(void)
{
	lv_obj_clean(s_list);
	s_name_count = 0;

	/* 非根目录先插一行 ".." */
	if (s_cwd[0] != 0) {
		add_item("..", true, NULL);
	}

	int n = sd_card_list_dir(s_cwd[0] ? s_cwd : NULL, add_item, NULL,
				 LIST_MAX - s_name_count);
	char path[110];

	if (s_cwd[0] == 0) {
		lv_snprintf(path, sizeof(path), "Path: /SD:");
	} else {
		lv_snprintf(path, sizeof(path), "Path: /SD:/%s", s_cwd);
	}
	lv_label_set_text(s_path, path);

	char msg[48];
	lv_snprintf(msg, sizeof(msg), "%d items", n);
	set_status(msg, UIK_C_TEXT_DIM);
}

/* ---------- 动作 ---------- */

static void back_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED && s_back_cb != NULL) {
		s_back_cb(e);
	}
}

static void refresh_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		refresh_list();
	}
}

static void mode_common(int mode, lv_obj_t * b, uint32_t col)
{
	s_mode = mode;
	uik_btn_states(s_mode_normal, UIK_C_SURFACE);
	uik_btn_states(s_mode_copy, UIK_C_SURFACE);
	uik_btn_states(s_mode_delete, UIK_C_SURFACE);
	uik_btn_states(b, col);
}

static void mode_normal_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		mode_common(0, s_mode_normal, UIK_C_NEUTRAL);
	}
}

static void mode_copy_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		mode_common(1, s_mode_copy, UIK_C_SUCCESS);
	}
}

static void mode_delete_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		mode_common(2, s_mode_delete, UIK_C_DANGER);
	}
}

static void newfile_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	int rc = sd_card_create("new.txt");

	set_status(rc == 0 ? "Created new.txt" : "Create failed",
		   rc == 0 ? UIK_C_OK_TEXT : UIK_C_ERR_TEXT);
	refresh_list();
}

static void send_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
		return;
	}

	if (s_selected[0] == 0) {
		set_status("先选一个文件", UIK_C_WARN_TEXT);
		return;
	}

	char buf[256];
	size_t n = 0;
	char rel[128];

	make_rel(s_selected, rel, sizeof(rel));
	int rc = sd_card_read_text(rel, buf, sizeof(buf), &n);

	if (rc != 0) {
		set_status("读取失败", UIK_C_ERR_TEXT);
		return;
	}

	printk("===== %s (%u bytes) =====\n%s\n===== end =====\n",
	       s_selected, (unsigned)n, buf);

	char msg[64];
	lv_snprintf(msg, sizeof(msg), "Sent %u bytes to serial", (unsigned)n);
	set_status(msg, UIK_C_OK_TEXT);
}

static void edit_cb(lv_event_t * e)
{
	if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
		set_status("编辑器尚未移植", UIK_C_WARN_TEXT);
	}
}

/* ---------- 构建 ---------- */

lv_obj_t * screen_file_create(lv_event_cb_t back)
{
	s_back_cb = back;
	s_mode = 0;
	s_selected[0] = 0;

	s_scr = uik_screen_init();

	uik_topbar(s_scr, "File Manager", LV_SYMBOL_REFRESH, back_cb, refresh_cb,
		   NULL, NULL);

	/* 工具栏四个等分按钮 */
	int x = MARGIN;

	s_mode_normal = make_mode_btn(s_scr, x, "Normal");
	lv_obj_add_event_cb(s_mode_normal, mode_normal_cb, LV_EVENT_CLICKED, NULL);

	x += F_MODE_W + GAP;
	s_mode_copy = make_mode_btn(s_scr, x, "Copy");
	lv_obj_add_event_cb(s_mode_copy, mode_copy_cb, LV_EVENT_CLICKED, NULL);

	x += F_MODE_W + GAP;
	s_mode_delete = make_mode_btn(s_scr, x, "Delete");
	lv_obj_add_event_cb(s_mode_delete, mode_delete_cb, LV_EVENT_CLICKED, NULL);

	x += F_MODE_W + GAP;
	lv_obj_t * newb = uik_btn(s_scr, LV_SYMBOL_PLUS " New", x, F_BAR_Y,
				  F_MODE_W, F_BAR_H, UIK_C_SUCCESS);
	lv_obj_add_event_cb(newb, newfile_cb, LV_EVENT_CLICKED, NULL);

	/* 路径行 */
	s_path = uik_label(s_scr, "Path: /SD:", MARGIN, F_PATH_Y, UIK_C_TEXT_DIM,
			   UIK_FONT_BODY, LV_TEXT_ALIGN_LEFT);
	lv_label_set_long_mode(s_path, LV_LABEL_LONG_DOT);
	lv_obj_set_width(s_path, CW);

	/* 列表容器：原版是 lv_list，样式统一交给 uik_list() */
	s_list = lv_list_create(s_scr);
	lv_obj_set_size(s_list, CW, F_LIST_H);
	lv_obj_align(s_list, LV_ALIGN_TOP_LEFT, MARGIN, F_LIST_Y);
	uik_list(s_list);
	lv_obj_set_style_border_width(s_list, 1, 0);
	lv_obj_set_style_border_color(s_list, lv_color_hex(UIK_C_BORDER), 0);
	lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

	/* 状态条 */
	s_status = uik_status_bar(s_scr);

	/* 底部动作行 */
	int bx = MARGIN;

	s_send = make_action_btn(s_scr, bx, LV_SYMBOL_UPLOAD " Send", send_cb);
	bx += F_BTN_W + GAP;
	s_edit = make_action_btn(s_scr, bx, LV_SYMBOL_EDIT " Edit", edit_cb);

	uik_btn_states(s_mode_normal, UIK_C_NEUTRAL);

	if (sd_card_ready()) {
		refresh_list();
	} else {
		set_status("SD 未挂载", UIK_C_ERR_TEXT);
	}

	return s_scr;
}

lv_obj_t * screen_file_obj(void)
{
	return s_scr;
}
