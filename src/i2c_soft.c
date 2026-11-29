/*
 * 软件 I2C（GPIO 位翻转）—— 触摸专用
 *
 * 为什么不用 Zephyr 的 i2c_esp32：
 *   这块板上硬件 I2C 无论怎么配（i2c0/i2c1、两种引脚顺序、开关复位、
 *   开漏+上拉）都返回 EFAULT（ACK error），而同一块屏在 Arduino 的
 *   Wire 下工作正常。触摸每秒只读几十次，位翻转的 CPU 开销可以忽略，
 *   用软件时序直接绕开驱动层。
 *
 * 时序按 100kHz 标准模式：半周期约 5us，用 k_busy_wait 保证精度。
 */

#include "i2c_soft.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(i2c_soft, LOG_LEVEL_INF);

#define HALF_PERIOD_US 5

static inline void sda_low(const struct gpio_dt_spec * sda)
{
	gpio_pin_set_dt(sda, 0);        /* ACTIVE_HIGH 引脚：0 = 低 */
}

static inline void sda_release(const struct gpio_dt_spec * sda)
{
	gpio_pin_set_dt(sda, 1);
}

static inline void scl_low(const struct gpio_dt_spec * scl)
{
	gpio_pin_set_dt(scl, 0);
}

static inline void scl_release(const struct gpio_dt_spec * scl)
{
	gpio_pin_set_dt(scl, 1);
	k_busy_wait(HALF_PERIOD_US);
}

static void i2c_start(const struct gpio_dt_spec * sda, const struct gpio_dt_spec * scl)
{
	sda_release(sda);
	scl_release(scl);
	sda_low(sda);                   /* SDA 下降沿，SCL 高 */
	k_busy_wait(HALF_PERIOD_US);
	scl_low(scl);
	k_busy_wait(HALF_PERIOD_US);
}

static void i2c_stop(const struct gpio_dt_spec * sda, const struct gpio_dt_spec * scl)
{
	sda_low(sda);
	k_busy_wait(HALF_PERIOD_US);
	scl_release(scl);
	k_busy_wait(HALF_PERIOD_US);
	sda_release(sda);               /* SDA 上升沿，SCL 高 */
	k_busy_wait(HALF_PERIOD_US);
}

static int i2c_write_byte(const struct gpio_dt_spec * sda, const struct gpio_dt_spec * scl,
			  uint8_t byte)
{
	for (int i = 7; i >= 0; i--) {
		if (byte & (1 << i)) {
			sda_release(sda);
		} else {
			sda_low(sda);
		}
		k_busy_wait(HALF_PERIOD_US);
		scl_release(scl);
		scl_low(scl);
	}

	/* 第 9 个时钟：释放 SDA，读应答 */
	sda_release(sda);
	k_busy_wait(HALF_PERIOD_US);
	scl_release(scl);

	int ack = gpio_pin_get_dt(sda) == 0 ? 0 : -EIO;   /* 低电平 = ACK */

	scl_low(scl);
	k_busy_wait(HALF_PERIOD_US);
	return ack;
}

static uint8_t i2c_read_byte(const struct gpio_dt_spec * sda, const struct gpio_dt_spec * scl,
			     bool ack)
{
	uint8_t byte = 0;

	sda_release(sda);               /* 让从机驱动 SDA */
	for (int i = 7; i >= 0; i--) {
		k_busy_wait(HALF_PERIOD_US);
		scl_release(scl);
		if (gpio_pin_get_dt(sda)) {
			byte |= (uint8_t)(1 << i);
		}
		scl_low(scl);
	}

	/* 主机的应答位：ack=true 表示还要继续读 */
	if (ack) {
		sda_low(sda);
	} else {
		sda_release(sda);
	}
	k_busy_wait(HALF_PERIOD_US);
	scl_release(scl);
	scl_low(scl);
	sda_release(sda);
	k_busy_wait(HALF_PERIOD_US);

	return byte;
}

int i2c_soft_init(const struct i2c_soft_bus * bus)
{
	if (!gpio_is_ready_dt(&bus->sda) || !gpio_is_ready_dt(&bus->scl)) {
		return -ENODEV;
	}

	/* 关键：必须同时打开 INPUT。只配成输出时 gpio_get() 读到的是输出锁存器，
	 * 不是线上电平——之前“收到 ACK 但数据全是 0”就是这个原因。
	 * 开漏 + 上拉 + 输入 = 标准 I2C 引脚形态。 */
	gpio_pin_configure(bus->sda.port, bus->sda.pin,
			   GPIO_INPUT | GPIO_OUTPUT | GPIO_OPEN_DRAIN | GPIO_PULL_UP);
	gpio_pin_configure(bus->scl.port, bus->scl.pin,
			   GPIO_INPUT | GPIO_OUTPUT | GPIO_OPEN_DRAIN | GPIO_PULL_UP);

	sda_release(&bus->sda);
	scl_release(&bus->scl);
	k_busy_wait(50);

	/* 两条线都应为高；如果哪条是低，说明被外部拉住 */
	int sda_lv = gpio_pin_get_raw(bus->sda.port, bus->sda.pin);
	int scl_lv = gpio_pin_get_raw(bus->scl.port, bus->scl.pin);

	printk("i2c_soft: lines idle SDA=%d SCL=%d (both should be 1)\n", sda_lv, scl_lv);
	return (sda_lv && scl_lv) ? 0 : -EIO;
}

int i2c_soft_read_regs(const struct i2c_soft_bus * bus, uint8_t addr, uint8_t reg,
		       uint8_t * buf, size_t len)
{
	i2c_start(&bus->sda, &bus->scl);
	if (i2c_write_byte(&bus->sda, &bus->scl, (uint8_t)(addr << 1)) != 0) {
		i2c_stop(&bus->sda, &bus->scl);
		return -EIO;
	}
	if (i2c_write_byte(&bus->sda, &bus->scl, reg) != 0) {
		i2c_stop(&bus->sda, &bus->scl);
		return -EIO;
	}

	i2c_start(&bus->sda, &bus->scl);
	if (i2c_write_byte(&bus->sda, &bus->scl, (uint8_t)((addr << 1) | 1)) != 0) {
		i2c_stop(&bus->sda, &bus->scl);
		return -EIO;
	}

	for (size_t i = 0; i < len; i++) {
		buf[i] = i2c_read_byte(&bus->sda, &bus->scl, i + 1 < len);
	}
	i2c_stop(&bus->sda, &bus->scl);
	return 0;
}
