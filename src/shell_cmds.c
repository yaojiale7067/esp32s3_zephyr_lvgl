/*
 * 串口 shell 命令
 *
 * 提供：
 *   panel relay on|off|toggle   继电器 GPIO41
 *   panel dht                   读一次 DHT11
 *   panel stats                 触摸/点按计数
 *   panel ui                    界面信息
 *
 * 有了这些，调硬件不用再改代码刷固件。
 */

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/reboot.h>

#include "dht11.h"
#include "ft6336.h"
#include "nrf24.h"
#include "sd_card.h"
#include "ui_panel.h"

static const struct gpio_dt_spec relay_gpio =
	GPIO_DT_SPEC_GET(DT_NODELABEL(relay), gpios);
static const struct gpio_dt_spec dht_gpio =
	GPIO_DT_SPEC_GET(DT_NODELABEL(dht11), gpios);

static bool shell_relay_on;

static int cmd_relay(const struct shell * sh, size_t argc, char ** argv)
{
	if (!gpio_is_ready_dt(&relay_gpio)) {
		shell_error(sh, "relay gpio not ready");
		return -ENODEV;
	}

	gpio_pin_configure_dt(&relay_gpio, GPIO_OUTPUT_INACTIVE);

	if (argc >= 2) {
		if (strcmp(argv[1], "on") == 0) {
			shell_relay_on = true;
		} else if (strcmp(argv[1], "off") == 0) {
			shell_relay_on = false;
		} else if (strcmp(argv[1], "toggle") == 0) {
			shell_relay_on = !shell_relay_on;
		} else {
			shell_error(sh, "usage: panel relay on|off|toggle");
			return -EINVAL;
		}
	} else {
		shell_relay_on = !shell_relay_on;
	}

	gpio_pin_set_dt(&relay_gpio, shell_relay_on ? 1 : 0);
	shell_print(sh, "relay = %s", shell_relay_on ? "ON" : "OFF");
	return 0;
}

static int cmd_dht(const struct shell * sh, size_t argc, char ** argv)
{
	int16_t t10 = 0;
	uint16_t rh10 = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int rc = dht11_read(&dht_gpio, &t10, &rh10);
	if (rc != 0) {
		shell_error(sh, "dht11 read failed: %d", rc);
		return rc;
	}

	shell_print(sh, "dht11: %d.%d C, %u.%u %% RH",
		    t10 / 10, t10 % 10, rh10 / 10, rh10 % 10);
	return 0;
}

static int cmd_stats(const struct shell * sh, size_t argc, char ** argv)
{
	uint16_t x = 0, y = 0;
	bool down = ft6336_get_last(&x, &y);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "touch_down=%u lvgl_press=%u last=(%u,%u) %s",
		    ft6336_down_count(), ui_panel_press_count(), x, y,
		    down ? "pressed" : "released");
	return 0;
}

static int cmd_ui(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "ui: main stack %d bytes, lvgl ver %d.%d.%d",
		    CONFIG_MAIN_STACK_SIZE,
		    LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
	return 0;
}

static void ls_cb(const char * name, bool is_dir, void * user)
{
	const struct shell * sh = (const struct shell *)user;

	shell_print(sh, "  %s %s", is_dir ? "[D]" : "   ", name);
}

static int cmd_sd(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	uint32_t sectors = 0;
	int rc = sd_card_sectors(&sectors);

	shell_print(sh, "disk: rc=%d sectors=%u (~%u MB), mounted=%s",
		    rc, sectors, (unsigned)(sectors / 2048U),
		    sd_card_ready() ? "yes" : "no");

	rc = sd_card_init();
	shell_print(sh, "mount: rc=%d %s", rc, rc == 0 ? "ok" : "failed");
	return 0;
}

static int cmd_ls(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (sd_card_init() != 0) {
		shell_error(sh, "SD 未挂载");
		return -ENODEV;
	}

	shell_print(sh, "%s:", "/SD");
	int n = sd_card_list(ls_cb, (void *)sh, 32);

	shell_print(sh, "(%d entries)", n);
	return 0;
}

static int cmd_sdfmt(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "格式化 SD 卡为 FAT32（会清空数据）...");
	int rc = sd_card_format();

	if (rc == 0) {
		shell_print(sh, "完成，已挂载 /SD");
	} else {
		shell_error(sh, "失败: %d", rc);
	}
	return rc;
}

static int cmd_mbr(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	int rc = sd_card_read_mbr();
	if (rc != 0) {
		shell_error(sh, "read sector0 failed: %d", rc);
	}
	return rc;
}

static int cmd_nrf(const struct shell * sh, size_t argc, char ** argv)
{
	if (argc < 2) {
		shell_print(sh, "usage: panel nrf sniff [ch] | stop | status | spec | clear");
		return 0;
	}

	if (strcmp(argv[1], "sniff") == 0) {
		int ch = -1;

		if (argc >= 3) {
			ch = atoi(argv[2]);
			if (ch < 0 || ch > 125) {
				shell_error(sh, "channel 0..125");
				return -EINVAL;
			}
		}
		if (!nrf_sniffer_init()) {
			shell_error(sh, "nRF24 not found (SCK16/MISO17/MOSI18/CSN15/CE14)");
			return -ENODEV;
		}
		nrf_sniffer_start(ch);
		shell_print(sh, "sniffing on %s", ch < 0 ? "hop" : "fixed");
		return 0;
	}

	if (strcmp(argv[1], "stop") == 0) {
		nrf_sniffer_stop();
		shell_print(sh, "stopped");
		return 0;
	}

	if (strcmp(argv[1], "clear") == 0) {
		nrf_clear_stats();
		shell_print(sh, "cleared");
		return 0;
	}

	if (strcmp(argv[1], "spec") == 0) {
		uint8_t act[NRF_CH_NUM];
		uint8_t live[NRF_CH_NUM];
		uint32_t seq = 0;
		uint8_t cur = 0;

		nrf_get_spectrum(act, live, &seq, &cur);

		for (int base = 0; base < NRF_CH_NUM; base += 42) {
			char line[64];
			int n = 0;

			line[n++] = '0' + (base / 42);
			line[n++] = ':';
			line[n++] = ' ';
			for (int i = base; i < base + 42 && i < NRF_CH_NUM; i++) {
				uint8_t v = act[i];
				line[n++] = (v > 180) ? '#' : (v > 90) ? '+' : (v > 30) ? '.' : ' ';
			}
			line[n] = 0;
			shell_print(sh, "%s", line);
		}
		shell_print(sh, "pass=%u cur_ch=%u", seq, cur);
		return 0;
	}

	if (strcmp(argv[1], "status") == 0) {
		nrf_stats_t st;

		nrf_get_stats(&st);
		shell_print(sh, "%s %s ch=%u rate=%s pkts=%u dwell=%ums window=%u..%u",
			    st.available ? (st.active ? "LIVE" : "idle") : "NO MODULE",
			    st.hopping ? "hop" : "fixed",
			    st.channel, nrf_rate_name(st.rate_idx), st.packets,
			    st.dwell_ms, st.min_ch, st.max_ch);

		for (int i = 0; i < st.pkt_count; i++) {
			const nrf_pkt_t * p = &st.pkts[i];
			char hex[3 * 9 + 1];
			int n = 0;

			for (int b = 0; b < 8 && b < p->len; b++) {
				static const char * d = "0123456789ABCDEF";
				hex[n++] = d[p->data[b] >> 4];
				hex[n++] = d[p->data[b] & 0x0F];
				hex[n++] = ' ';
			}
			hex[n] = 0;
			shell_print(sh, "  #%u ch%u len%u %s", p->seq, p->ch, p->len, hex);
		}
		return 0;
	}

	if (strcmp(argv[1], "diag") == 0) {
		nrf_diag();
		return 0;
	}

	if (strcmp(argv[1], "ch") == 0 && argc >= 3) {
		int ch = atoi(argv[2]);
		if (ch < 0 || ch > 125) {
			shell_error(sh, "channel 0..125");
			return -EINVAL;
		}
		nrf_sniffer_start(ch);
		return 0;
	}

	shell_error(sh, "unknown subcommand");
	return -EINVAL;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_panel,
	SHELL_CMD_ARG(relay, NULL, "on|off|toggle", cmd_relay, 1, 1),
	SHELL_CMD(dht, NULL, "read DHT11 once", cmd_dht),
	SHELL_CMD(stats, NULL, "touch counters", cmd_stats),
	SHELL_CMD(ui, NULL, "ui info", cmd_ui),
	SHELL_CMD(sd, NULL, "SD card status", cmd_sd),
	SHELL_CMD(ls, NULL, "list SD root", cmd_ls),
	SHELL_CMD(sdfmt, NULL, "format SD as FAT32 (erases data)", cmd_sdfmt),
	SHELL_CMD(mbr, NULL, "dump SD sector 0 / partition table", cmd_mbr),
	SHELL_CMD(nrf, NULL, "nRF24: sniff|stop|status|spec|clear", cmd_nrf),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(panel, &sub_panel, "Panel hardware commands", NULL);

/* ============================================================================
 * 以下是 Arduino 版的原始串口命令，语法保持一致（不带 panel 前缀）
 *   dht11 status | ls [path] | cat <file> | stat <file> | rm <file>
 *   relay on|off|status | nrf start|sniff [ch]|stop|status|spectrum|range|dwell
 *   reboot | date
 * ==========================================================================*/

static int cmd_dht11_status(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	return cmd_dht(sh, argc, argv);
}

static int cmd_ls_flat(const struct shell * sh, size_t argc, char ** argv)
{
	const char * dir = (argc >= 2) ? argv[1] : NULL;

	if (sd_card_init() != 0) {
		shell_error(sh, "SD not mounted");
		return -ENODEV;
	}

	shell_print(sh, "/SD:%s%s", (dir != NULL && dir[0]) ? "/" : "",
		    (dir != NULL) ? dir : "");
	int n = sd_card_list_dir(dir, ls_cb, (void *)sh, 32);

	shell_print(sh, "(%d entries)", n);
	return 0;
}

static int cmd_cat_flat(const struct shell * sh, size_t argc, char ** argv)
{
	char buf[512];
	size_t len = 0;

	if (argc < 2) {
		shell_error(sh, "usage: cat <file>");
		return -EINVAL;
	}
	if (sd_card_init() != 0) {
		shell_error(sh, "SD not mounted");
		return -ENODEV;
	}

	int rc = sd_card_read_text(argv[1], buf, sizeof(buf), &len);

	if (rc != 0) {
		shell_error(sh, "read failed: %d", rc);
		return rc;
	}
	shell_print(sh, "---- %s (%u bytes) ----", argv[1], (unsigned)len);
	shell_print(sh, "%s", buf);
	shell_print(sh, "---- end ----");
	return 0;
}

static int cmd_stat_flat(const struct shell * sh, size_t argc, char ** argv)
{
	struct fs_dirent ent;
	char path[128];

	if (argc < 2) {
		shell_error(sh, "usage: stat <file>");
		return -EINVAL;
	}
	if (sd_card_init() != 0) {
		shell_error(sh, "SD not mounted");
		return -ENODEV;
	}

	snprintk(path, sizeof(path), "%s/%s", sd_card_root(), argv[1]);
	int rc = fs_stat(path, &ent);

	if (rc != 0) {
		shell_error(sh, "stat failed: %d", rc);
		return rc;
	}

	shell_print(sh, "%s: %s, %u bytes", argv[1],
		    ent.type == FS_DIR_ENTRY_DIR ? "dir" : "file", (unsigned)ent.size);
	return 0;
}

static int cmd_rm_flat(const struct shell * sh, size_t argc, char ** argv)
{
	if (argc < 2) {
		shell_error(sh, "usage: rm <file>");
		return -EINVAL;
	}
	if (sd_card_init() != 0) {
		shell_error(sh, "SD not mounted");
		return -ENODEV;
	}

	int rc = sd_card_delete(argv[1]);

	if (rc != 0) {
		shell_error(sh, "rm failed: %d", rc);
		return rc;
	}
	shell_print(sh, "removed %s", argv[1]);
	return 0;
}

static int cmd_relay_flat(const struct shell * sh, size_t argc, char ** argv)
{
	if (argc < 2) {
		shell_print(sh, "usage: relay on|off|status");
		return 0;
	}

	if (strcmp(argv[1], "status") == 0) {
		shell_print(sh, "relay %s", shell_relay_on ? "on" : "off");
		return 0;
	}
	return cmd_relay(sh, argc, argv);
}

static int cmd_nrf_flat(const struct shell * sh, size_t argc, char ** argv)
{
	if (argc < 2) {
		shell_print(sh, "usage: nrf start|sniff [ch]|stop|status|spectrum|range a b|dwell ms");
		return 0;
	}

	const char * sub = argv[1];

	if (strcmp(sub, "start") == 0 || strcmp(sub, "sniff") == 0) {
		int ch = (argc >= 3) ? atoi(argv[2]) : -1;

		if (!nrf_sniffer_init()) {
			shell_error(sh, "nRF24 not found");
			return -ENODEV;
		}
		nrf_sniffer_start(ch);
		shell_print(sh, "nrf sniffer started (%s)", ch < 0 ? "hop" : "fixed");
		return 0;
	}
	if (strcmp(sub, "stop") == 0) {
		nrf_sniffer_stop();
		shell_print(sh, "nrf stopped");
		return 0;
	}
	if (strcmp(sub, "status") == 0) {
		char sub_argv[2][8] = { { 0 }, { 0 } };

		strcpy(sub_argv[0], "nrf");
		strcpy(sub_argv[1], "status");
		char * av[2] = { sub_argv[0], sub_argv[1] };

		return cmd_nrf(sh, 2, av);
	}
	if (strcmp(sub, "spectrum") == 0 || strcmp(sub, "spec") == 0) {
		char a0[4] = "nrf";
		char a1[8] = "spec";
		char * av[2] = { a0, a1 };

		return cmd_nrf(sh, 2, av);
	}
	if (strcmp(sub, "range") == 0 && argc >= 4) {
		int lo = atoi(argv[2]);
		int hi = atoi(argv[3]);

		if (!nrf_set_range((uint8_t)lo, (uint8_t)hi)) {
			shell_error(sh, "bad range");
			return -EINVAL;
		}
		shell_print(sh, "nrf range %d..%d", lo, hi);
		return 0;
	}
	if (strcmp(sub, "dwell") == 0 && argc >= 3) {
		int ms = atoi(argv[2]);

		if (!nrf_set_dwell((uint16_t)ms)) {
			shell_error(sh, "dwell 5..2000 ms");
			return -EINVAL;
		}
		shell_print(sh, "nrf dwell %d ms", ms);
		return 0;
	}

	shell_error(sh, "unknown nrf subcommand");
	return -EINVAL;
}

static int cmd_reboot_flat(const struct shell * sh, size_t argc, char ** argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "rebooting...");
	k_msleep(50);
	sys_reboot(SYS_REBOOT_COLD);
	return 0;
}

static int cmd_date_flat(const struct shell * sh, size_t argc, char ** argv)
{
	uint32_t up = k_uptime_get_32();

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "uptime %u.%03u s", up / 1000U, up % 1000U);
	return 0;
}

SHELL_CMD_REGISTER(dht11, NULL, "dht11 status", cmd_dht11_status);
SHELL_CMD_REGISTER(ls, NULL, "list SD dir: ls [path]", cmd_ls_flat);
SHELL_CMD_REGISTER(cat, NULL, "cat <file>", cmd_cat_flat);
SHELL_CMD_REGISTER(stat, NULL, "stat <file>", cmd_stat_flat);
SHELL_CMD_REGISTER(rm, NULL, "rm <file>", cmd_rm_flat);
SHELL_CMD_REGISTER(relay, NULL, "relay on|off|status", cmd_relay_flat);
SHELL_CMD_REGISTER(nrf, NULL, "nrf start|sniff [ch]|stop|status|spectrum|range|dwell",
		   cmd_nrf_flat);
SHELL_CMD_REGISTER(reboot, NULL, "reboot the device", cmd_reboot_flat);
SHELL_CMD_REGISTER(date, NULL, "uptime", cmd_date_flat);
