/*
 * ELM FAT 配置覆盖
 *
 * Zephyr 生成的 zephyr_fatfs_config.h 来自 Kconfig，但它把
 * FF_MULTI_PARTITION 固定为 0 —— 也就是“卷从 LBA0 开始”。
 * 实际 SD 卡是 PC 格式化的：LBA0 是 MBR，真正的 FAT32 引导扇区
 * 在分区起点（我们这张卡是 LBA16）。打开多分区支持后 elm FAT
 * 会自己读 MBR 找分区，和 Arduino 的 SD 库行为一致。
 *
 * 做法：先包含生成的那份（保留 Kconfig 里的 LFN/MAX_SS 等设置），
 * 再把 FF_MULTI_PARTITION 改成 1。
 */

#ifndef APP_FATFS_CONFIG_H
#define APP_FATFS_CONFIG_H

#include "zephyr_fatfs_config.h"

#undef FF_MULTI_PARTITION
#define FF_MULTI_PARTITION 1

#endif
