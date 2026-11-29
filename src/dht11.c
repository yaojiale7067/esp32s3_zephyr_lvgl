/*
 * DHT11 单总线读取（自己实现，不用外部库）
 *
 * 时序（DHT11 手册）：
 *   主机拉低 ≥18ms → 释放 → 从机拉低 80us → 拉高 80us →
 *   40 位数据：每 bit 先低 50us，随后高 26~28us 表示 0、高 70us 表示 1
 *
 * 注意：整个过程不能关中断，用 k_busy_wait 做超时，任何一个等待都有上限，
 * 避免总线异常时把任务卡死（Arduino 版就是因为库里的 expectPulse 死等，
 * 在射频中断负载下触发了看门狗）。
 */

#include "dht11.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(dht11, LOG_LEVEL_INF);

/* 超时上限（微秒） */
#define DHT_START_LOW_US   20000
#define DHT_WAIT_RESP_US   120
#define DHT_BIT_LOW_US     90
#define DHT_BIT_HIGH_US    100
#define DHT_ONE_THRESH_US  45

static int wait_level(const struct gpio_dt_spec * pin, int level, int timeout_us)
{
	int waited = 0;

	while (gpio_pin_get_dt(pin) != level) {
		if (waited >= timeout_us) {
			return -ETIMEDOUT;
		}
		k_busy_wait(1);
		waited++;
	}
	return 0;
}

int dht11_read(const struct gpio_dt_spec * pin, int16_t * temp_c10, uint16_t * rh10)
{
	uint8_t data[5] = { 0 };
	int rc;
	const char * stage = "init";

	if (!gpio_is_ready_dt(pin)) {
		printk("dht11: pin not ready\n");
		return -ENODEV;
	}

	/* 起始信号：拉低 20ms。
	 * 注意引脚是 ACTIVE_HIGH，GPIO_OUTPUT_ACTIVE 是“输出高”，
	 * 要拉低必须用 GPIO_OUTPUT_INACTIVE。 */
	rc = gpio_pin_configure_dt(pin, GPIO_OUTPUT_INACTIVE);
	if (rc < 0) {
		return rc;
	}
	k_busy_wait(DHT_START_LOW_US);

	/* 释放总线：切成带上拉的输入，靠外部/内部上拉拉高 */
	rc = gpio_pin_configure(pin->port, pin->pin, GPIO_INPUT | GPIO_PULL_UP);
	if (rc < 0) {
		return rc;
	}
	k_busy_wait(30);                      /* 释放后留 30us 给传感器响应 */

	/* 从机响应：低 80us → 高 80us */
	stage = "resp_low";
	if (wait_level(pin, 0, DHT_WAIT_RESP_US) < 0) {
		goto fail;
	}
	stage = "resp_high";
	if (wait_level(pin, 1, DHT_WAIT_RESP_US) < 0) {
		goto fail;
	}
	stage = "resp_low2";
	if (wait_level(pin, 0, DHT_WAIT_RESP_US) < 0) {
		goto fail;
	}

	/* 40 位 */
	for (int i = 0; i < 40; i++) {
		stage = "bit_low";
		if (wait_level(pin, 1, DHT_BIT_LOW_US) < 0) {
			printk("dht11: bit %d low stuck\n", i);
			return -EIO;
		}

		int high_us = 0;
		while (gpio_pin_get_dt(pin) == 1) {
			if (high_us >= DHT_BIT_HIGH_US) {
				printk("dht11: bit %d high stuck\n", i);
				return -EIO;
			}
			k_busy_wait(1);
			high_us++;
		}

		data[i / 8] <<= 1;
		if (high_us > DHT_ONE_THRESH_US) {
			data[i / 8] |= 1;
		}
	}

	uint8_t sum = (uint8_t)(data[0] + data[1] + data[2] + data[3]);
	if (sum != data[4]) {
		printk("dht11: bad checksum %02X %02X %02X %02X %02X (calc %02X)\n",
		       data[0], data[1], data[2], data[3], data[4], sum);
		return -EBADMSG;
	}

	/* DHT11：data[0]=湿度整数, data[1]=湿度小数, data[2]=温度整数, data[3]=温度小数 */
	*rh10 = (uint16_t)(data[0] * 10 + data[1]);
	*temp_c10 = (int16_t)(data[2] * 10 + (data[3] & 0x7F));
	if (data[3] & 0x80) {
		*temp_c10 = -*temp_c10;
	}
	return 0;

fail:
	printk("dht11: timeout at %s\n", stage);
	return -EIO;
}
