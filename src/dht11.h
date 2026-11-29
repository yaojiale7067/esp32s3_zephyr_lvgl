#ifndef DHT11_H
#define DHT11_H

#include <zephyr/drivers/gpio.h>
#include <stdint.h>

/* 读一次温湿度。成功返回 0，并通过参数给出：
 *   temp_c10  温度 ×10（例如 273 表示 27.3℃）
 *   rh10      湿度 ×10（例如 400 表示 40.0%）
 */
int dht11_read(const struct gpio_dt_spec * pin, int16_t * temp_c10, uint16_t * rh10);

#endif
