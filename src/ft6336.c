/*
 * FT6336 电容触摸 → Zephyr input 子系统
 *
 * 传输层用软件 I2C（见 i2c_soft.c）：
 *   这块板上 Zephyr 的 i2c_esp32 无论怎么配都返回 ACK error，而同一块屏
 *   在 Arduino 的 Wire 下工作正常，所以直接位翻转，不依赖硬件 I2C。
 *
 * 寄存器与 Arduino 版一致：
 *   0x02 TD_STATUS  手指个数（低 4 位）
 *   0x03..0x06      触点 0 的 X/Y（各 12 bit，高 4 位在 [0x03]/[0x05]）
 *   0xA8            器件 ID，正常为 0x11
 */

#define DT_DRV_COMPAT custom_ft6336

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "i2c_soft.h"

LOG_MODULE_REGISTER(ft6336, CONFIG_INPUT_LOG_LEVEL);

#define FT6336_REG_TD_STATUS 0x02
#define FT6336_REG_TOUCH1    0x03
#define FT6336_REG_ID        0xA8
#define FT6336_ID_EXPECTED   0x11
#define FT6336_I2C_ADDR      0x38

/* 触摸事件日志：默认关闭，排查时改 1 */
#define TOUCH_DEBUG          0

struct ft6336_config {
	struct i2c_soft_bus bus;
	struct gpio_dt_spec rst_gpio;
	uint8_t addr;
	bool swap_xy;
	bool invert_x;
	bool invert_y;
	uint16_t panel_w;
	uint16_t panel_h;
};

/* 原始触摸坐标 → 屏幕坐标。
 * 面板 320x240 横屏（MADCTL 带 MV），触摸控制器报的是 240x320 竖屏，
 * 所以要先交换 x/y，再按需要反向。 */
static void ft6336_map(const struct ft6336_config * cfg,
		       uint16_t raw_x, uint16_t raw_y, uint16_t * out_x, uint16_t * out_y)
{
	uint16_t x = cfg->swap_xy ? raw_y : raw_x;
	uint16_t y = cfg->swap_xy ? raw_x : raw_y;

	if (cfg->invert_x) {
		x = (uint16_t)(cfg->panel_w - 1 - x);
	}
	if (cfg->invert_y) {
		y = (uint16_t)(cfg->panel_h - 1 - y);
	}

	/* 越界截断，避免把怪值传给 LVGL */
	if (x >= cfg->panel_w)  x = cfg->panel_w - 1;
	if (y >= cfg->panel_h)  y = cfg->panel_h - 1;

	*out_x = x;
	*out_y = y;
}

struct ft6336_data {
	const struct device *dev;
	struct k_work_delayable poll;
	bool pressed;
	uint16_t fails;
	int64_t last_log_ms;
	uint16_t last_x;
	uint16_t last_y;
	int64_t press_ts;
};

static struct ft6336_data * g_data;

static uint32_t g_down_count;

uint32_t ft6336_down_count(void)
{
	return g_down_count;
}

/* 给界面层用：读出最近一次坐标 */
bool ft6336_get_last(uint16_t * x, uint16_t * y)
{
	if (g_data == NULL) {
		return false;
	}
	*x = g_data->last_x;
	*y = g_data->last_y;
	return g_data->pressed;
}

static inline const struct ft6336_config * cfg_of(const struct device * dev)
{
	return dev->config;
}

static int ft6336_read_touch(const struct device * dev, uint16_t * x, uint16_t * y, bool * pressed)
{
	const struct ft6336_config * cfg = cfg_of(dev);
	uint8_t fingers = 0;
	uint8_t buf[4];

	int rc = i2c_soft_read_regs(&cfg->bus, cfg->addr, FT6336_REG_TD_STATUS, &fingers, 1);
	if (rc < 0) return rc;

	fingers &= 0x0F;
	if (fingers == 0 || fingers > 2) {
		*pressed = false;
		return 0;
	}

	rc = i2c_soft_read_regs(&cfg->bus, cfg->addr, FT6336_REG_TOUCH1, buf, sizeof(buf));
	if (rc < 0) return rc;

	uint16_t raw_x = ((uint16_t)(buf[0] & 0x0F) << 8) | buf[1];
	uint16_t raw_y = ((uint16_t)(buf[2] & 0x0F) << 8) | buf[3];

	ft6336_map(cfg, raw_x, raw_y, x, y);
	*pressed = true;
	return 0;
}

static void ft6336_work(struct k_work * work)
{
	struct k_work_delayable * dwork = k_work_delayable_from_work(work);
	struct ft6336_data * data = CONTAINER_OF(dwork, struct ft6336_data, poll);
	const struct device * dev = data->dev;

	uint16_t x = 0, y = 0;
	bool pressed = false;

	int rc = ft6336_read_touch(dev, &x, &y, &pressed);
	if (rc == 0) {
		if (data->fails > 0) {
			LOG_INF("FT6336 back online after %u failed reads", data->fails);
			data->fails = 0;
		}

		data->last_x = x;
		data->last_y = y;

		/* 最短按压保持：手指按得比 LVGL 的读取周期还快时，
		 * 抬起事件会先到，LVGL 就完全看不到这次点击。
		 * 这里强制保持 40ms，快速点击也能被识别。 */
		if (!pressed && data->pressed) {
			int64_t held = k_uptime_get() - data->press_ts;

			if (held < 40) {
				k_work_reschedule(&data->poll, K_MSEC(5));
				return;
			}
		}

		if (pressed != data->pressed) {
			data->pressed = pressed;
			if (pressed) {
				g_down_count++;
				data->press_ts = k_uptime_get();
				/* 按下这一帧必须带上坐标，否则 LVGL 会先用旧位置 */
				input_report_abs(dev, INPUT_ABS_X, x, false, K_NO_WAIT);
				input_report_abs(dev, INPUT_ABS_Y, y, false, K_NO_WAIT);
			}
#if TOUCH_DEBUG
			printk("ft6336: touch %s x=%u y=%u\n", pressed ? "down" : "up", x, y);
#endif
			input_report_key(dev, INPUT_BTN_TOUCH, pressed ? 1 : 0, true, K_NO_WAIT);
		} else if (pressed) {
			input_report_abs(dev, INPUT_ABS_X, x, false, K_NO_WAIT);
			input_report_abs(dev, INPUT_ABS_Y, y, true, K_NO_WAIT);
		}

		/* 5ms 轮询：比 LVGL 的读取周期更密 */
		k_work_reschedule(&data->poll, K_MSEC(5));
		return;
	}

	data->fails++;
	int64_t now = k_uptime_get();
	if (now - data->last_log_ms >= 2000) {
		data->last_log_ms = now;
		LOG_WRN("FT6336 read failed (%d) at %lldms, total %u", rc, now, data->fails);
	}
	k_work_reschedule(&data->poll, K_MSEC(200));
}

static int ft6336_init(const struct device * dev)
{
	const struct ft6336_config * cfg = cfg_of(dev);
	struct ft6336_data * data = dev->data;
	data->dev = dev;
	data->pressed = false;
	g_data = data;

	if (i2c_soft_init(&cfg->bus) != 0) {
		LOG_ERR("soft i2c init failed");
		return -ENODEV;
	}

	if (cfg->rst_gpio.port != NULL && gpio_is_ready_dt(&cfg->rst_gpio)) {
		/* 与 Arduino 版相同的时序：高 20ms → 低 20ms → 高，等 500ms */
		gpio_pin_configure_dt(&cfg->rst_gpio, GPIO_OUTPUT_INACTIVE);
		k_msleep(20);
		gpio_pin_set_dt(&cfg->rst_gpio, 1);
		k_msleep(20);
		gpio_pin_set_dt(&cfg->rst_gpio, 0);
		k_msleep(500);
	}

	uint8_t id = 0;
	int rc = i2c_soft_read_regs(&cfg->bus, cfg->addr, FT6336_REG_ID, &id, 1);
	/* 用 printk 而不是 LOG_*：CONFIG_INPUT_LOG_LEVEL 是 ERR，
	 * 探针成功时走 LOG_INF 会被静默掉，看起来像“驱动没跑”。 */
	printk("ft6336: probe rc=%d id=0x%02X (expect 0x%02X)\n",
	       rc, id, FT6336_ID_EXPECTED);

	k_work_init_delayable(&data->poll, ft6336_work);
	k_work_reschedule(&data->poll, K_MSEC(200));
	return 0;
}

#define FT6336_INIT(n)                                                    \
	static struct ft6336_data ft6336_data_##n;                        \
	static const struct ft6336_config ft6336_config_##n = {           \
		.bus = {                                                  \
			.sda = GPIO_DT_SPEC_INST_GET(n, sda_gpios),       \
			.scl = GPIO_DT_SPEC_INST_GET(n, scl_gpios),       \
		},                                                        \
		.rst_gpio = GPIO_DT_SPEC_INST_GET_OR(n, rst_gpios, { 0 }),\
		.addr = FT6336_I2C_ADDR,                                  \
		.swap_xy = DT_INST_PROP_OR(n, swap_xy, 0),                \
		.invert_x = DT_INST_PROP_OR(n, invert_x, 0),              \
		.invert_y = DT_INST_PROP_OR(n, invert_y, 0),              \
		.panel_w = DT_INST_PROP_OR(n, panel_width, 320),          \
		.panel_h = DT_INST_PROP_OR(n, panel_height, 240),         \
	};                                                                \
	DEVICE_DT_INST_DEFINE(n, ft6336_init, NULL,                       \
			      &ft6336_data_##n, &ft6336_config_##n,       \
			      POST_KERNEL, CONFIG_INPUT_INIT_PRIORITY,    \
			      NULL);

DT_INST_FOREACH_STATUS_OKAY(FT6336_INIT)
