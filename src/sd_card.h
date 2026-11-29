#ifndef SD_CARD_H
#define SD_CARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*sd_entry_cb)(const char * name, bool is_dir, void * user);

int sd_card_init(void);
bool sd_card_ready(void);

/* 读扇区数（0 表示没识别到卡）*/
int sd_card_sectors(uint32_t * out);

/* 格式化并重新挂载（会清空卡内数据，只由 shell 显式调用） */
int sd_card_format(void);

/* 打印扇区 0 的引导/MBR 信息（诊断用） */
int sd_card_read_mbr(void);

/* 文件操作（name 相对挂载点） */
const char * sd_card_root(void);
int sd_card_delete(const char * name);
int sd_card_create(const char * name);
int sd_card_read_text(const char * name, char * buf, size_t len, size_t * out_len);

/* 列出挂载点下的条目，最多 max_entries 个 */
int sd_card_list(sd_entry_cb cb, void * user, int max_entries);

/* 列出子目录（dir 为相对挂载点的路径，NULL/"" = 根） */
int sd_card_list_dir(const char * dir, sd_entry_cb cb, void * user, int max_entries);

#endif
