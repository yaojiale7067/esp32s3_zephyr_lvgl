/*
 * SD 卡挂载（FAT，SPI 模式）
 *
 * 硬件：SD_CS = GPIO4，和 TFT 共用 SPI2；卡片走 Zephyr 的
 * sdhc-spi-slot + sdmmc-disk + FAT（ELM FatFs）。
 */

#include "sd_card.h"

#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/disk_access.h>

#include "ff.h"          /* FATFS 类型来自 fatfs 模块 */

#include <lvgl.h>        /* 只为 lv_snprintf，省一套格式化 */
#include <stdio.h>
#include <string.h>

#define DISK_NAME "SD"
#define MOUNT_POINT "/SD:"

/* FF_MULTI_PARTITION 打开后 elm FAT 需要这张“卷 → 物理盘/分区”映射表。
 * pt=0 表示自动在 MBR 里搜索第一个 FAT 分区（和 Arduino SD 库一致）。 */
#if defined(FF_MULTI_PARTITION) && FF_MULTI_PARTITION
PARTITION VolToPart[] = {
	{ 0, 0 },
};
#endif

static FATFS fat_fs;
static struct fs_mount_t mount = {
	.type = FS_FATFS,
	.fs_data = &fat_fs,
	.mnt_point = MOUNT_POINT,
};

static bool mounted;

int sd_card_init(void)
{
	if (mounted) {
		return 0;
	}

	static const char * disk = DISK_NAME;
	uint32_t sector_count = 0;
	int rc;

	/* 先显式触发一次卡初始化（sdhc-spi 在第一次访问时才识别卡） */
	rc = disk_access_ioctl(disk, DISK_IOCTL_CTRL_INIT, NULL);
	if (rc != 0) {
		printk("sd: card init failed (%d)\n", rc);
		return -ENODEV;
	}

	rc = disk_access_ioctl(disk, DISK_IOCTL_GET_SECTOR_COUNT, &sector_count);
	if (rc != 0 || sector_count == 0) {
		printk("sd: no card (rc=%d sectors=%u)\n", rc, sector_count);
		return -ENODEV;
	}

	printk("sd: card %u sectors ≈ %u MB\n",
	       sector_count, (unsigned)(sector_count / 2048U));

	rc = fs_mount(&mount);
	if (rc != 0) {
		printk("sd: mount failed (%d) — 卡需要 FAT32 格式\n", rc);
		return rc;
	}

	mounted = true;
	printk("sd: mounted at %s\n", MOUNT_POINT);
	return 0;
}

int sd_card_sectors(uint32_t * out)
{
	if (out == NULL) {
		return -EINVAL;
	}
	return disk_access_ioctl(DISK_NAME, DISK_IOCTL_GET_SECTOR_COUNT, out);
}

int sd_card_read_mbr(void)
{
	static uint8_t buf[512];

	int rc = disk_access_read(DISK_NAME, buf, 0, 1);
	if (rc != 0) {
		printk("sd: read sector0 failed %d\n", rc);
		return rc;
	}

	printk("sd: sector0 %02X %02X %02X %02X ... sig %02X%02X\n",
	       buf[0], buf[1], buf[2], buf[3], buf[510], buf[511]);

	/* 有 0x55AA 说明是 MBR，四个分区表项在 446 起，每项 16 字节 */
	if (buf[510] == 0x55 && buf[511] == 0xAA) {
		for (int i = 0; i < 4; i++) {
			const uint8_t * e = &buf[446 + i * 16];
			uint32_t start = (uint32_t)e[8] | ((uint32_t)e[9] << 8) |
					 ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
			uint32_t count = (uint32_t)e[12] | ((uint32_t)e[13] << 8) |
					 ((uint32_t)e[14] << 16) | ((uint32_t)e[15] << 24);

			if (e[4] != 0) {
				printk("sd: part%d type=0x%02X start=%u sectors=%u\n",
				       i, e[4], start, count);
			}
		}
	} else {
		printk("sd: no MBR signature — 可能是超级软盘布局\n");
	}
	return 0;
}

int sd_card_format(void){
	/* 破坏性操作：只由 shell 命令显式调用，不在启动流程里做 */
	int rc = fs_mkfs(FS_FATFS, (uintptr_t)DISK_NAME, NULL, 0);

	printk("sd: mkfs rc=%d\n", rc);
	if (rc == 0) {
		mounted = false;
		rc = sd_card_init();
	}
	return rc;
}

bool sd_card_ready(void)
{
	return mounted;
}

int sd_card_list_dir(const char * dir, sd_entry_cb cb, void * user, int max_entries)
{
	if (!mounted) {
		return -ENODEV;
	}

	char path[128];

	if (dir == NULL || dir[0] == 0) {
		lv_snprintf(path, sizeof(path), "%s", MOUNT_POINT);
	} else {
		lv_snprintf(path, sizeof(path), "%s/%s", MOUNT_POINT, dir);
	}

	struct fs_dir_t dirp;
	fs_dir_t_init(&dirp);

	int rc = fs_opendir(&dirp, path);
	if (rc != 0) {
		return rc;
	}

	int count = 0;
	struct fs_dirent entry;

	while (count < max_entries && fs_readdir(&dirp, &entry) == 0 &&
	       entry.name[0] != 0) {
		cb(entry.name, entry.type == FS_DIR_ENTRY_DIR, user);
		count++;
	}

	fs_closedir(&dirp);
	return count;
}

int sd_card_list(sd_entry_cb cb, void * user, int max_entries)
{
	return sd_card_list_dir(NULL, cb, user, max_entries);
}

int sd_card_mount_default(void)
{
	return sd_card_init();
}

const char * sd_card_root(void)
{
	return MOUNT_POINT;
}

int sd_card_delete(const char * name)
{
	char path[96];

	lv_snprintf(path, sizeof(path), "%s/%s", MOUNT_POINT, name);
	return fs_unlink(path);
}

int sd_card_create(const char * name)
{
	char path[96];
	struct fs_file_t file;
	fs_file_t_init(&file);

	lv_snprintf(path, sizeof(path), "%s/%s", MOUNT_POINT, name);

	int rc = fs_open(&file, path, FS_O_CREATE | FS_O_RDWR);
	if (rc == 0) {
		fs_close(&file);
	}
	return rc;
}

int sd_card_read_text(const char * name, char * buf, size_t len, size_t * out_len)
{
	char path[96];
	struct fs_file_t file;
	fs_file_t_init(&file);

	lv_snprintf(path, sizeof(path), "%s/%s", MOUNT_POINT, name);

	int rc = fs_open(&file, path, FS_O_READ);
	if (rc != 0) {
		return rc;
	}

	ssize_t n = fs_read(&file, buf, len - 1);
	fs_close(&file);

	if (n < 0) {
		return (int)n;
	}
	buf[n] = '\0';
	if (out_len != NULL) {
		*out_len = (size_t)n;
	}
	return 0;
}
