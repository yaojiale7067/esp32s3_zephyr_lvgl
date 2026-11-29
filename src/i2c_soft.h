#ifndef I2C_SOFT_H
#define I2C_SOFT_H

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

struct i2c_soft_bus {
	struct gpio_dt_spec sda;
	struct gpio_dt_spec scl;
};

int i2c_soft_init(const struct i2c_soft_bus * bus);
int i2c_soft_read_regs(const struct i2c_soft_bus * bus, uint8_t addr, uint8_t reg,
		       uint8_t * buf, size_t len);

#endif
