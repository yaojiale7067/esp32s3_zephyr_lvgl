/*
 * 极简 ILI9341 display 驱动（本项目专用）
 *
 * 为什么不用 Zephyr 自带的 display_ili9xxx：
 *   3.7.0 里 ilitek,ili9341.yaml 的 include 形式让 edtlib 直接丢掉整个 binding
 *   （"missing 'description'"），属性进不了 devicetree，驱动编译不过。
 *   这个驱动只做我们真正需要的事：初始化、设窗口、推 RGB565，
 *   引脚和时序全部沿用 Arduino 版已经验证过的值。
 */

#define DT_DRV_COMPAT custom_ili9341_panel

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ili9341_panel, CONFIG_DISPLAY_LOG_LEVEL);

/* ILI9341 命令 */
#define CMD_SWRESET 0x01
#define CMD_SLPOUT  0x11
#define CMD_DISPON  0x29
#define CMD_CASET   0x2A
#define CMD_PASET   0x2B
#define CMD_RAMWR   0x2C
#define CMD_MADCTL  0x36
#define CMD_COLMOD  0x3A

struct ili9341_config {
	struct spi_dt_spec spi;
	struct gpio_dt_spec dc;
	struct gpio_dt_spec rst;
	struct gpio_dt_spec bl;
	struct gpio_dt_spec cs;
	uint16_t width;
	uint16_t height;
	uint8_t madctl;
	bool swap_gb;
};

/* 面板把 RGB565 的绿/蓝字段颠倒了，这里做补偿：
 *   期望 -> 实际发送
 *   R5    -> R5   （bit15..11）
 *   G6    -> B5 填进 bit10..6
 *   B5    -> G6 填进 bit5..0
 * 用 512 像素的临时缓冲分段转换，避免整屏 malloc。 */
#define GB_CHUNK_PX 512

static void gb_swap_chunk(const uint16_t * src, uint16_t * dst, size_t px)
{
	for (size_t i = 0; i < px; i++) {
		uint16_t c = src[i];
		uint16_t r = (c >> 11) & 0x1F;
		uint16_t g = (c >> 5) & 0x3F;
		uint16_t b = c & 0x1F;

		/* 蓝色放进 6 位字段（复制低位补精度），绿色放进 5 位字段 */
		uint16_t b6 = (uint16_t)((b << 1) | (b >> 4)) & 0x3F;
		uint16_t g5 = (uint16_t)(g >> 1) & 0x1F;

		dst[i] = (uint16_t)((r << 11) | (b6 << 5) | g5);
	}
}

struct ili9341_data {
	uint8_t orientation;
};

static inline const struct ili9341_config * cfg_of(const struct device * dev)
{
	return dev->config;
}

static inline void cs_low(const struct device * dev)
{
	gpio_pin_set_dt(&cfg_of(dev)->cs, 1);   /* ACTIVE_LOW → 物理低 */
}

static inline void cs_high(const struct device * dev)
{
	gpio_pin_set_dt(&cfg_of(dev)->cs, 0);
}

/* 回读芯片 ID（RDDID = 0x04）。正常应返回 00 93 41。
 * 用来区分三类故障：
 *   00 93 41 → SPI/DC/CS 都对，问题在显示配置
 *   00 00 00 → MOSI 没到，或命令没被接受
 *   FF FF FF → MISO 悬空/没接
 */
static void panel_probe_id(const struct device * dev, const char * tag)
{
	const struct ili9341_config * cfg = cfg_of(dev);
	uint8_t cmd = 0x04;
	uint8_t tx[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
	uint8_t rx[4] = { 0 };
	struct spi_buf t = { .buf = tx, .len = sizeof(tx) };
	struct spi_buf r = { .buf = rx, .len = sizeof(rx) };
	struct spi_buf_set ts = { .buffers = &t, .count = 1 };
	struct spi_buf_set rs = { .buffers = &r, .count = 1 };

	cs_low(dev);
	gpio_pin_set_dt(&cfg->dc, 0);
	struct spi_buf c = { .buf = &cmd, .len = 1 };
	struct spi_buf_set cs_set = { .buffers = &c, .count = 1 };
	spi_write_dt(&cfg->spi, &cs_set);
	gpio_pin_set_dt(&cfg->dc, 1);
	spi_transceive_dt(&cfg->spi, &ts, &rs);
	cs_high(dev);

	LOG_WRN("%s RDDID = %02X %02X %02X %02X (expect 00 93 41)",
		tag, rx[0], rx[1], rx[2], rx[3]);
}

static void panel_cmd(const struct device * dev, uint8_t cmd, const uint8_t * data, size_t len)
{
	const struct ili9341_config * cfg = cfg_of(dev);
	struct spi_buf tx = { .buf = (void *)&cmd, .len = 1 };
	struct spi_buf_set tx_set = { .buffers = &tx, .count = 1 };
	static int logged;

	gpio_pin_set_dt(&cfg->dc, 0);
	int rc = spi_write_dt(&cfg->spi, &tx_set);
	if (rc < 0 && logged < 5) {
		logged++;
		LOG_ERR("SPI cmd 0x%02X failed: %d", cmd, rc);
	}

	if (len > 0) {
		struct spi_buf db = { .buf = (void *)data, .len = len };
		struct spi_buf_set ds = { .buffers = &db, .count = 1 };
		gpio_pin_set_dt(&cfg->dc, 1);
		rc = spi_write_dt(&cfg->spi, &ds);
		if (rc < 0 && logged < 5) {
			logged++;
			LOG_ERR("SPI data for 0x%02X failed: %d", cmd, rc);
		}
	}
}

/* 不带 CS 控制的窗口设置：调用者负责已拉低 CS */
static void panel_set_window(const struct device * dev, uint16_t x0, uint16_t y0,
			     uint16_t x1, uint16_t y1)
{
	uint8_t c[4];

	c[0] = x0 >> 8; c[1] = x0 & 0xFF; c[2] = x1 >> 8; c[3] = x1 & 0xFF;
	panel_cmd(dev, CMD_CASET, c, 4);
	c[0] = y0 >> 8; c[1] = y0 & 0xFF; c[2] = y1 >> 8; c[3] = y1 & 0xFF;
	panel_cmd(dev, CMD_PASET, c, 4);
	panel_cmd(dev, CMD_RAMWR, NULL, 0);
}

static int ili9341_write(const struct device * dev, const uint16_t x, const uint16_t y,
			 const struct display_buffer_descriptor * desc, const void * buf)
{
	const struct ili9341_config * cfg = cfg_of(dev);

	if (desc->width == 0 || desc->height == 0) {
		return 0;
	}

	/* 整个“设窗口 + 发像素”必须在一段 CS 低电平内完成 */
	cs_low(dev);

	panel_set_window(dev, x, y, x + desc->width - 1, y + desc->height - 1);

	gpio_pin_set_dt(&cfg->dc, 1);

	int rc = 0;

	if (cfg->swap_gb) {
		static uint16_t scratch[GB_CHUNK_PX];
		const uint16_t * src = buf;
		size_t left = desc->buf_size / 2;

		while (left > 0) {
			size_t n = (left > GB_CHUNK_PX) ? GB_CHUNK_PX : left;

			gb_swap_chunk(src, scratch, n);

			struct spi_buf chunk = { .buf = scratch, .len = n * 2 };
			struct spi_buf_set chunk_set = { .buffers = &chunk, .count = 1 };
			rc = spi_write_dt(&cfg->spi, &chunk_set);
			if (rc < 0) {
				break;
			}
			src += n;
			left -= n;
		}
	} else {
		struct spi_buf tx = { .buf = (void *)buf, .len = desc->buf_size };
		struct spi_buf_set tx_set = { .buffers = &tx, .count = 1 };
		rc = spi_write_dt(&cfg->spi, &tx_set);
	}

	cs_high(dev);
	return rc;
}

static int ili9341_read(const struct device * dev, const uint16_t x, const uint16_t y,
			const struct display_buffer_descriptor * desc, void * buf)
{
	ARG_UNUSED(dev); ARG_UNUSED(x); ARG_UNUSED(y); ARG_UNUSED(desc); ARG_UNUSED(buf);
	return -ENOTSUP;
}

static void * ili9341_get_framebuffer(const struct device * dev)
{
	ARG_UNUSED(dev);
	return NULL;
}

static int ili9341_blanking_on(const struct device * dev)
{
	const struct ili9341_config * cfg = cfg_of(dev);

	/* 0x28 = DISPOFF；顺手把背光也关掉，省电且不会看到残影 */
	cs_low(dev);
	panel_cmd(dev, 0x28, NULL, 0);
	cs_high(dev);
	gpio_pin_set_dt(&cfg->bl, 0);
	return 0;
}

static int ili9341_blanking_off(const struct device * dev)
{
	const struct ili9341_config * cfg = cfg_of(dev);

	cs_low(dev);
	panel_cmd(dev, CMD_DISPON, NULL, 0);
	cs_high(dev);
	gpio_pin_set_dt(&cfg->bl, 1);
	return 0;
}

static int ili9341_set_brightness(const struct device * dev, const uint8_t brightness)
{
	ARG_UNUSED(dev); ARG_UNUSED(brightness);
	return -ENOTSUP;
}

static int ili9341_set_contrast(const struct device * dev, const uint8_t contrast)
{
	ARG_UNUSED(dev); ARG_UNUSED(contrast);
	return -ENOTSUP;
}

static void ili9341_get_capabilities(const struct device * dev,
				     struct display_capabilities * caps)
{
	const struct ili9341_config * cfg = cfg_of(dev);

	memset(caps, 0, sizeof(*caps));
	caps->x_resolution = cfg->width;
	caps->y_resolution = cfg->height;
	caps->supported_pixel_formats = PIXEL_FORMAT_RGB_565;
	caps->current_pixel_format = PIXEL_FORMAT_RGB_565;
	caps->current_orientation = DISPLAY_ORIENTATION_NORMAL;
}

static int ili9341_set_pixel_format(const struct device * dev,
				    const enum display_pixel_format fmt)
{
	ARG_UNUSED(dev);
	return (fmt == PIXEL_FORMAT_RGB_565) ? 0 : -ENOTSUP;
}

static int ili9341_set_orientation(const struct device * dev,
				   const enum display_orientation orientation)
{
	ARG_UNUSED(dev); ARG_UNUSED(orientation);
	return 0;
}

static const struct display_driver_api ili9341_api = {
	.blanking_on = ili9341_blanking_on,
	.blanking_off = ili9341_blanking_off,
	.write = ili9341_write,
	.read = ili9341_read,
	.get_framebuffer = ili9341_get_framebuffer,
	.set_brightness = ili9341_set_brightness,
	.set_contrast = ili9341_set_contrast,
	.get_capabilities = ili9341_get_capabilities,
	.set_pixel_format = ili9341_set_pixel_format,
	.set_orientation = ili9341_set_orientation,
};

static int ili9341_init(const struct device * dev)
{
	const struct ili9341_config * cfg = cfg_of(dev);

	if (!spi_is_ready_dt(&cfg->spi)) {
		LOG_ERR("SPI bus not ready");
		return -ENODEV;
	}
	if (!gpio_is_ready_dt(&cfg->dc) || !gpio_is_ready_dt(&cfg->rst) ||
	    !gpio_is_ready_dt(&cfg->bl) || !gpio_is_ready_dt(&cfg->cs)) {
		LOG_ERR("GPIO not ready");
		return -ENODEV;
	}

	gpio_pin_configure_dt(&cfg->dc, GPIO_OUTPUT_INACTIVE);

	/* CS 默认拉高（释放），只在传输命令序列时手动拉低 */
	gpio_pin_configure_dt(&cfg->cs, GPIO_OUTPUT_INACTIVE);

	/* 背光先关，等初始化完再点，避免上电闪一下白屏 */
	gpio_pin_configure_dt(&cfg->bl, GPIO_OUTPUT_INACTIVE);

	/* 硬复位 */
	gpio_pin_configure_dt(&cfg->rst, GPIO_OUTPUT_ACTIVE);
	k_msleep(10);
	gpio_pin_set_dt(&cfg->rst, 0);
	k_msleep(120);

	panel_cmd(dev, CMD_SWRESET, NULL, 0);
	k_msleep(120);

	/* 复位后先回读 ID，确认 SPI 链路真的通 */
	panel_probe_id(dev, "after SWRESET");

	/* 整段初始化都保持在 CS 低电平内（ILI9341 允许，且避免参数被当成新命令） */
	cs_low(dev);

	/* 以下序列逐条照抄 legacy/lib/TFT_eSPI/TFT_Drivers/ILI9341_Init.h。
	 * 之前这里是我凭记忆手写的一组值（C0=0x23、C5=0x3E/0x28、B6 给了 4 个
	 * 参数而它只接受 2 个……），VCOM/VRH 明显偏离，会把面板偏置推歪，
	 * 表现就是满屏细灰线。现在改成官方表，一字节不差。 */
	static const uint8_t cf[] = { 0x00, 0xC1, 0x30 };
	static const uint8_t ed[] = { 0x64, 0x03, 0x12, 0x81 };
	static const uint8_t e8[] = { 0x85, 0x00, 0x78 };
	static const uint8_t cb[] = { 0x39, 0x2C, 0x00, 0x34, 0x02 };
	static const uint8_t f7[] = { 0x20 };
	static const uint8_t ea[] = { 0x00, 0x00 };
	static const uint8_t c0[] = { 0x13 };          /* Power control 1: VRH  */
	static const uint8_t c1[] = { 0x13 };          /* Power control 2: SAP/BT */
	static const uint8_t c5[] = { 0x22, 0x35 };    /* VCOM control          */
	static const uint8_t c7[] = { 0xBD };
	static const uint8_t b6[] = { 0x08, 0x82 };    /* 只有 2 个参数         */
	static const uint8_t colmod[] = { 0x55 };       /* 16 bit / pixel */
	static const uint8_t f6[] = { 0x01, 0x30 };    /* 只有 2 个参数         */
	static const uint8_t b1[] = { 0x00, 0x1B };
	static const uint8_t f2[] = { 0x00 };
	static const uint8_t gamma_curve[] = { 0x01 };
	static const uint8_t e0[] = { 0x0F, 0x35, 0x31, 0x0B, 0x0E, 0x06, 0x49, 0xA7,
				      0x33, 0x07, 0x0F, 0x03, 0x0C, 0x0A, 0x00 };
	static const uint8_t e1[] = { 0x00, 0x0A, 0x0F, 0x04, 0x11, 0x08, 0x36, 0x58,
				      0x4D, 0x07, 0x10, 0x0C, 0x32, 0x34, 0x0F };
	const uint8_t madctl = cfg->madctl;

	panel_cmd(dev, 0xCF, cf, sizeof(cf));
	panel_cmd(dev, 0xED, ed, sizeof(ed));
	panel_cmd(dev, 0xE8, e8, sizeof(e8));
	panel_cmd(dev, 0xCB, cb, sizeof(cb));
	panel_cmd(dev, 0xF7, f7, sizeof(f7));
	panel_cmd(dev, 0xEA, ea, sizeof(ea));
	panel_cmd(dev, 0xC0, c0, sizeof(c0));
	panel_cmd(dev, 0xC1, c1, sizeof(c1));
	panel_cmd(dev, 0xC5, c5, sizeof(c5));
	panel_cmd(dev, 0xC7, c7, sizeof(c7));
	panel_cmd(dev, 0x21, NULL, 0);                 /* 显示反转 ON */
	panel_cmd(dev, CMD_MADCTL, &madctl, 1);
	panel_cmd(dev, 0xB6, b6, sizeof(b6));
	panel_cmd(dev, CMD_COLMOD, colmod, sizeof(colmod));
	panel_cmd(dev, 0xF6, f6, sizeof(f6));
	panel_cmd(dev, 0xB1, b1, sizeof(b1));
	panel_cmd(dev, 0xF2, f2, sizeof(f2));
	panel_cmd(dev, 0x26, gamma_curve, sizeof(gamma_curve));
	panel_cmd(dev, 0xE0, e0, sizeof(e0));
	panel_cmd(dev, 0xE1, e1, sizeof(e1));

	panel_cmd(dev, CMD_SLPOUT, NULL, 0);
	cs_high(dev);
	k_msleep(120);

	cs_low(dev);
	panel_cmd(dev, CMD_DISPON, NULL, 0);
	cs_high(dev);
	k_msleep(20);

	/* 初始化完成才点背光 */
	gpio_pin_set_dt(&cfg->bl, 1);

	LOG_INF("ILI9341 ready %ux%u madctl=0x%02X (backlight on)", cfg->width, cfg->height, cfg->madctl);
	return 0;
}

#define ILI9341_INIT(n)                                                    \
	static struct ili9341_data ili9341_data_##n;                       \
	static const struct ili9341_config ili9341_config_##n = {          \
		.spi = SPI_DT_SPEC_INST_GET(n, SPI_OP_MODE_MASTER |        \
					     SPI_WORD_SET(8) |             \
					     SPI_TRANSFER_MSB, 0),         \
		.dc = GPIO_DT_SPEC_INST_GET(n, cmd_data_gpios),            \
		.rst = GPIO_DT_SPEC_INST_GET(n, reset_gpios),              \
		.bl = GPIO_DT_SPEC_INST_GET(n, backlight_gpios),           \
		.cs = GPIO_DT_SPEC_INST_GET(n, panel_cs_gpios),            \
		.width = DT_INST_PROP(n, width),                           \
		.height = DT_INST_PROP(n, height),                         \
		.madctl = DT_INST_PROP(n, madctl),                         \
		.swap_gb = DT_INST_PROP_OR(n, swap_gb, 0),                 \
	};                                                                 \
	DEVICE_DT_INST_DEFINE(n, ili9341_init, NULL,                       \
			      &ili9341_data_##n, &ili9341_config_##n,       \
			      POST_KERNEL, CONFIG_DISPLAY_INIT_PRIORITY,    \
			      &ili9341_api);

DT_INST_FOREACH_STATUS_OKAY(ILI9341_INIT)
