/*
 * ESP32-S3 面板 —— Zephyr 入口
 *
 * 这一版只做三件事，目的是一条链路跑通：
 *   1. 让 Zephyr 的 ili9xxx 驱动把 ILI9341 点起来
 *   2. 让 LVGL 把界面画上去（flush 走 display_write）
 *   3. FT6336 通过 input 子系统 → lvgl-pointer-input 提供触摸
 *
 * 其它外设（SD / DHT11 / 继电器 / WS2812 / BLE / WiFi / nRF24 / CC1101）
 * 的移植方案见 PORTING.md。
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <lvgl.h>

#include "ft6336.h"
#include "nrf24.h"
#include "sd_card.h"
#include "ui_panel.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* 触摸走软件 I2C（见 i2c_soft.c），硬件 i2c0 已在 overlay 里关闭。
 * 这里不再做硬件总线扫描：总线一旦启用，它和软 I2C 抢同样的 GPIO1/2，
 * 每次传输都会等满 500ms 超时，112 个地址能把启动卡住 56 秒。 */

int main(void)
{
	const struct device * display = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));

	if (!device_is_ready(display)) {
		LOG_ERR("display not ready");
		return -1;
	}

	struct display_capabilities caps;
	display_get_capabilities(display, &caps);
	LOG_INF("display %ux%u fmt=0x%X", caps.x_resolution, caps.y_resolution,
		caps.current_pixel_format);


	/* Zephyr 的显示驱动上电默认关屏，必须先解除 blanking */
	display_blanking_off(display);

	/* 自检带已完成使命（确认 SPI/窗口/背光/颜色顺序），默认关闭。
	 * 需要再验硬件时改成 1 即可：上绿下蓝两条横带。 */
#define PANEL_SELFTEST 0
#if PANEL_SELFTEST
	static uint16_t line[320];
	struct display_buffer_descriptor desc = {
		.buf_size = sizeof(line), .width = 320, .height = 1, .pitch = 320,
	};

	LOG_INF("band TOP = GREEN (0x07E0), band BOTTOM = BLUE (0x001F)");

	for (int i = 0; i < 320; i++) line[i] = 0x07E0;      /* green */
	for (int y = 0; y < 120; y++) {
		display_write(display, 0, y, &desc, line);
	}
	for (int i = 0; i < 320; i++) line[i] = 0x001F;      /* blue */
	for (int y = 120; y < 240; y++) {
		display_write(display, 0, y, &desc, line);
	}
	k_msleep(1500);
	LOG_INF("panel self-test done, creating UI");
#endif

	ui_panel_create();

	/* 确认 LVGL 真的拿到指针输入设备：Zephyr 的 lvgl-pointer-input
	 * 由 overlay 里的节点创建，没有它触摸事件不会变成点按。 */
	int indev_count = 0;
	lv_indev_t * indev = NULL;
	while ((indev = lv_indev_get_next(indev)) != NULL) {
		indev_count++;
	}
	printk("main: lvgl indev count = %d\n", indev_count);

	LOG_INF("UI created, lvgl disp %dx%d, entering loop",
		lv_disp_get_hor_res(NULL), lv_disp_get_ver_res(NULL));

	/* 开机探一次 SD：卡在不在、能不能挂载，日志里一目了然 */
	{
		int rc = sd_card_init();
		printk("sd: init rc=%d (%s)\n", rc,
		       rc == 0 ? "mounted" : (rc == -ENODEV ? "no card" : "failed"));
	}

	/* nRF24 采样线程（不初始化硬件，等用户启动嗅探时再探测） */
	nrf_task_start();

	uint32_t tick = 0;

	while (1) {
		/* LVGL 的主循环：Zephyr 侧不做渲染线程，
		 * 由应用线程按 10ms 节拍喂，和 Arduino 版的 LVGL_Task 等价。 */
		lv_task_handler();

		/* 每 50ms 把触摸坐标刷到右上角，方便不用串口验证 */
		if (++tick % 5 == 0) {
			uint16_t tx = 0, ty = 0;
			bool down = ft6336_get_last(&tx, &ty);
			ui_panel_set_touch(tx, ty, down);
		}

		/* 触摸/点按计数不再周期性打印（需要时用 shell 的 panel stats 查） */

		k_sleep(K_MSEC(10));
	}

	return 0;
}
