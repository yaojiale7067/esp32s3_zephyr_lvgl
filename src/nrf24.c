/*
 * nRF24L01+ 被动嗅探（只收不发）
 *
 * 从 legacy/src/nrf24.cpp 移植：寄存器表、跳频、RPD 采样、包环形缓冲
 * 全部保持原有逻辑，只把传输层换成 Zephyr：
 *   Arduino SPI.transfer  → spi_write_read_dt
 *   digitalWrite(CSN)     → gpio_pin_set_dt（手动保持，和 TFT 同一套做法）
 *   xTaskCreate           → k_thread_create
 *   portMUX                → k_spinlock / k_mutex
 *
 * 硬件：CE=GPIO14, CSN=GPIO15, SCK=16, MISO=17, MOSI=18（FSPI 引脚复用）
 * 注意：nRF 与 CC1101 共用这组引脚，业务层保证同时只跑一个。
 */

#include "nrf24.h"

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define REG_CONFIG      0x00
#define REG_EN_AA       0x01
#define REG_EN_RXADDR   0x02
#define REG_SETUP_AW    0x03
#define REG_RF_CH       0x05
#define REG_RF_SETUP    0x06
#define REG_STATUS      0x07
#define REG_RPD         0x09
#define REG_RX_ADDR_P0  0x0A
#define REG_RX_PW_P0    0x11

#define CMD_R_REGISTER   0x00
#define CMD_W_REGISTER   0x20
#define CMD_R_RX_PAYLOAD 0x61
#define CMD_FLUSH_RX     0xE2
#define CMD_FLUSH_TX     0xE1

#define STATUS_RX_DR     0x40
#define STATUS_RX_P_NO   0x0E

static const uint8_t kRateSetup[3] = { 0x06, 0x0E, 0x26 };
static const char *  kRateName[3]  = { "1M", "2M", "250K" };

static const struct gpio_dt_spec s_ce = GPIO_DT_SPEC_GET(DT_NODELABEL(nrf24), ce_gpios);
static const struct gpio_dt_spec s_csn = GPIO_DT_SPEC_GET(DT_NODELABEL(nrf24), csn_gpios);
static const struct gpio_dt_spec s_sck = GPIO_DT_SPEC_GET(DT_NODELABEL(nrf24), sck_gpios);
static const struct gpio_dt_spec s_miso = GPIO_DT_SPEC_GET(DT_NODELABEL(nrf24), miso_gpios);
static const struct gpio_dt_spec s_mosi = GPIO_DT_SPEC_GET(DT_NODELABEL(nrf24), mosi_gpios);

static struct k_spinlock s_lock;
static struct k_mutex s_bus_lock;      /* 保护软件 SPI 总线（init 与采样互斥） */
static nrf_stats_t s_stats;
static struct k_thread s_thread;
static K_THREAD_STACK_DEFINE(s_stack, 4096);

static volatile bool s_active;
static volatile bool s_start_req;      /* UI 只置这个标志，真正的初始化在后台线程做 */
static volatile int  s_start_ch;
static bool s_hw_ok;
static int  s_fixed_ch = -1;

static volatile uint8_t  s_min_ch = NRF_CH_MIN;
static volatile uint8_t  s_max_ch = NRF_CH_MAX;
static volatile uint16_t s_dwell_ms = NRF_DWELL_MS;
static volatile uint8_t  s_rate_mode = NRF_RATE_ALL;

static uint8_t  s_act[NRF_CH_NUM];
static uint8_t  s_act_live[NRF_CH_NUM];
static uint32_t s_pass_seq;

/* ---------------- 底层 SPI ---------------- */

/* CSN 低有效（DT 里是 ACTIVE_HIGH，所以 0 = 物理低 = 选中） */
static void cs_low(void)  { gpio_pin_set_dt(&s_csn, 0); }
static void cs_high(void) { gpio_pin_set_dt(&s_csn, 1); }

/* 软件 SPI（模式 0，MSB first）：nRF24 在 1MHz 级别完全够用。
 * 调用方必须持有 s_bus_lock。 */
static uint8_t nrf_xfer_locked(uint8_t out)
{
	uint8_t in = 0;

	for (int i = 7; i >= 0; i--) {
		gpio_pin_set_dt(&s_mosi, (out >> i) & 1);
		k_busy_wait(1);
		gpio_pin_set_dt(&s_sck, 1);
		k_busy_wait(1);
		in = (uint8_t)((in << 1) | (gpio_pin_get_dt(&s_miso) & 1));
		gpio_pin_set_dt(&s_sck, 0);
		k_busy_wait(1);
	}
	return in;
}

static uint8_t nrf_read_reg(uint8_t reg)
{
	k_mutex_lock(&s_bus_lock, K_FOREVER);
	cs_low();
	nrf_xfer_locked(CMD_R_REGISTER | (reg & 0x1F));
	uint8_t v = nrf_xfer_locked(0xFF);
	cs_high();
	k_mutex_unlock(&s_bus_lock);
	return v;
}

static void nrf_write_reg(uint8_t reg, uint8_t val)
{
	k_mutex_lock(&s_bus_lock, K_FOREVER);
	cs_low();
	nrf_xfer_locked(CMD_W_REGISTER | (reg & 0x1F));
	nrf_xfer_locked(val);
	cs_high();
	k_mutex_unlock(&s_bus_lock);
}

static void nrf_write_multi(uint8_t reg, const uint8_t * buf, uint8_t len)
{
	k_mutex_lock(&s_bus_lock, K_FOREVER);
	cs_low();
	nrf_xfer_locked(CMD_W_REGISTER | (reg & 0x1F));
	for (uint8_t i = 0; i < len; i++) {
		nrf_xfer_locked(buf[i]);
	}
	cs_high();
	k_mutex_unlock(&s_bus_lock);
}

static void nrf_cmd(uint8_t cmd)
{
	k_mutex_lock(&s_bus_lock, K_FOREVER);
	cs_low();
	nrf_xfer_locked(cmd);
	cs_high();
	k_mutex_unlock(&s_bus_lock);
}

/* ---------------- 配置 ---------------- */

const char * nrf_rate_name(uint8_t rate)
{
	return kRateName[rate > 2 ? 2 : rate];
}

bool nrf_set_range(uint8_t min_ch, uint8_t max_ch)
{
	if (min_ch > max_ch || max_ch > NRF_CH_MAX) {
		return false;
	}
	s_min_ch = min_ch;
	s_max_ch = max_ch;

	k_spinlock_key_t key = k_spin_lock(&s_lock);
	s_stats.min_ch = min_ch;
	s_stats.max_ch = max_ch;
	k_spin_unlock(&s_lock, key);
	return true;
}

bool nrf_set_dwell(uint16_t ms)
{
	if (ms < 5 || ms > 2000) {
		return false;
	}
	s_dwell_ms = ms;

	k_spinlock_key_t key = k_spin_lock(&s_lock);
	s_stats.dwell_ms = ms;
	k_spin_unlock(&s_lock, key);
	return true;
}

void nrf_set_rate_mode(uint8_t mode)
{
	if (mode > NRF_RATE_ALL) {
		mode = NRF_RATE_ALL;
	}
	s_rate_mode = mode;

	k_spinlock_key_t key = k_spin_lock(&s_lock);
	s_stats.rate_mode = mode;
	k_spin_unlock(&s_lock, key);
}

void nrf_get_config(uint8_t * min_ch, uint8_t * max_ch, uint16_t * dwell_ms,
		    uint8_t * rate_mode)
{
	if (min_ch)    *min_ch = s_min_ch;
	if (max_ch)    *max_ch = s_max_ch;
	if (dwell_ms)  *dwell_ms = s_dwell_ms;
	if (rate_mode) *rate_mode = s_rate_mode;
}

void nrf_get_spectrum(uint8_t * out, uint8_t * live, uint32_t * pass_seq, uint8_t * cur_ch)
{
	k_spinlock_key_t key = k_spin_lock(&s_lock);

	if (out)      memcpy(out, s_act, NRF_CH_NUM);
	if (live)     memcpy(live, s_act_live, NRF_CH_NUM);
	if (pass_seq) *pass_seq = s_pass_seq;
	if (cur_ch)   *cur_ch = s_stats.channel;

	k_spin_unlock(&s_lock, key);
}

void nrf_get_stats(nrf_stats_t * out)
{
	if (out == NULL) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&s_lock);
	memcpy(out, &s_stats, sizeof(*out));
	k_spin_unlock(&s_lock, key);
}

void nrf_clear_stats(void)
{
	k_spinlock_key_t key = k_spin_lock(&s_lock);

	s_stats.packets = 0;
	s_stats.pkt_count = 0;
	memset(s_act, 0, sizeof(s_act));
	memset(s_act_live, 0, sizeof(s_act_live));
	s_pass_seq++;

	k_spin_unlock(&s_lock, key);
}

/* ---------------- 初始化 ---------------- */

bool nrf_sniffer_available(void)
{
	return s_hw_ok;
}

bool nrf_sniffer_active(void)
{
	return s_active;
}

bool nrf_sniffer_init(void)
{
	if (s_hw_ok) {
		return true;
	}
	if (!gpio_is_ready_dt(&s_ce) || !gpio_is_ready_dt(&s_csn) ||
	    !gpio_is_ready_dt(&s_sck) || !gpio_is_ready_dt(&s_miso) ||
	    !gpio_is_ready_dt(&s_mosi)) {
		printk("nrf: bus or gpio not ready\n");
		return false;
	}

	gpio_pin_configure_dt(&s_ce, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&s_csn, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&s_sck, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&s_mosi, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&s_miso, GPIO_INPUT);

	k_msleep(20);

	/* 上电默认状态：先关使能再配置 */
	nrf_write_reg(REG_CONFIG, 0x08);            /* PWR_UP=0, CRC 2byte */
	k_msleep(5);

	nrf_write_reg(REG_EN_AA, 0x00);             /* 关闭自动应答：纯监听 */
	nrf_write_reg(REG_EN_RXADDR, 0x01);         /* 只开 pipe0 */
	nrf_write_reg(REG_SETUP_AW, 0x03);          /* 5 字节地址 */
	nrf_write_reg(REG_RX_PW_P0, NRF_PKT_MAX);   /* 固定 32 字节载荷 */
	nrf_write_reg(REG_RF_SETUP, kRateSetup[0]);

	static const uint8_t addr[5] = { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 };
	nrf_write_multi(REG_RX_ADDR_P0, addr, 5);

	nrf_write_reg(REG_RF_CH, 40);
	nrf_write_reg(REG_STATUS, 0x70);            /* 清中断标志 */
	nrf_cmd(CMD_FLUSH_RX);
	nrf_cmd(CMD_FLUSH_TX);

	/* 读回来验证：CONFIG/EN_RXADDR 不对说明没有模块 */
	uint8_t cfg = nrf_read_reg(REG_CONFIG);
	uint8_t aw = nrf_read_reg(REG_SETUP_AW);

	s_hw_ok = (aw & 0x03) == 0x03;
	printk("nrf: init cfg=0x%02X aw=0x%02X -> %s\n", cfg, aw,
	       s_hw_ok ? "ok" : "NOT FOUND");

	if (s_hw_ok) {
		k_spinlock_key_t key = k_spin_lock(&s_lock);
		s_stats.available = true;
		s_stats.min_ch = s_min_ch;
		s_stats.max_ch = s_max_ch;
		s_stats.dwell_ms = s_dwell_ms;
		s_stats.rate_mode = s_rate_mode;
		k_spin_unlock(&s_lock, key);
	}
	return s_hw_ok;
}

/* ---------------- 采样任务 ---------------- */

/* RPD 只有一位（> -64dBm 置 1），按 1ms 打点统计命中率，
 * 再把命中率映射到 0..255，和 Arduino 版的"活动度"语义一致。 */
static uint8_t sample_channel(uint8_t ch, uint16_t dwell_ms, uint32_t * pkt_seen)
{
	nrf_write_reg(REG_RF_CH, ch);
	nrf_write_reg(REG_CONFIG, 0x0F);            /* PWR_UP=1, PRIM_RX=1, CRC on */
	gpio_pin_set_dt(&s_ce, 1);
	k_busy_wait(200);                            /* 模式切换稳定 */

	uint32_t hits = 0;
	uint32_t samples = 0;

	for (uint16_t t = 0; t < dwell_ms; t++) {
		uint8_t rpd = nrf_read_reg(REG_RPD) & 0x01;
		uint8_t st = nrf_read_reg(REG_STATUS);

		hits += rpd;
		samples++;

		if (st & STATUS_RX_DR) {
			/* 收到一包：读长度 + 载荷 */
			k_mutex_lock(&s_bus_lock, K_FOREVER);
			cs_low();
			nrf_xfer_locked(CMD_R_RX_PAYLOAD);
			uint8_t len = nrf_xfer_locked(0xFF);
			if (len > NRF_PKT_MAX) {
				len = NRF_PKT_MAX;
			}
			uint8_t buf[NRF_PKT_MAX];
			for (uint8_t i = 0; i < NRF_PKT_MAX; i++) {
				uint8_t b = nrf_xfer_locked(0xFF);
				if (i < len) {
					buf[i] = b;
				}
			}
			cs_high();
			k_mutex_unlock(&s_bus_lock);

			k_spinlock_key_t key = k_spin_lock(&s_lock);
			nrf_pkt_t * p = &s_stats.pkts[0];
			memmove(&s_stats.pkts[1], &s_stats.pkts[0],
				sizeof(nrf_pkt_t) * (NRF_KEEP_LAST - 1));
			p->seq = s_stats.next_seq++;
			p->ch = ch;
			p->rate = s_stats.rate_idx;
			p->len = len;
			memcpy(p->data, buf, len);
			if (s_stats.pkt_count < NRF_KEEP_LAST) {
				s_stats.pkt_count++;
			}
			s_stats.packets++;
			s_stats.version++;
			k_spin_unlock(&s_lock, key);

			nrf_write_reg(REG_STATUS, STATUS_RX_DR);
			nrf_cmd(CMD_FLUSH_RX);
			(*pkt_seen)++;
		}

		k_msleep(1);
	}

	gpio_pin_set_dt(&s_ce, 0);

	uint32_t pct = samples ? (hits * 255U) / samples : 0;

	/* 峰值保持 + 1/8 衰减：新值高于残留就顶上，否则慢慢落 */
	k_spinlock_key_t key = k_spin_lock(&s_lock);
	uint8_t prev = s_act[ch];
	uint8_t decayed = prev > 6 ? (uint8_t)(prev - prev / 8) : 0;
	uint8_t val = (uint8_t)(pct > decayed ? pct : decayed);

	s_act[ch] = val;
	s_act_live[ch] = val;
	k_spin_unlock(&s_lock, key);

	return val;
}

static void nrf_thread(void * a, void * b, void * c)
{
	ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);

	uint8_t rate_cycle = 0;

	while (1) {
		/* UI 点了 Scan：在这里做初始化，不阻塞界面线程 */
		if (s_start_req) {
			s_start_req = false;

			if (nrf_sniffer_init()) {
				s_fixed_ch = s_start_ch;
				s_active = true;

				k_spinlock_key_t k = k_spin_lock(&s_lock);
				s_stats.active = true;
				k_spin_unlock(&s_lock, k);
				printk("nrf: sniff started (%s)\n",
				       s_fixed_ch < 0 ? "hop" : "fixed");
			} else {
				printk("nrf: init failed, not starting\n");
			}
		}

		if (!s_active) {
			k_msleep(50);
			continue;
		}

		uint8_t lo = s_min_ch;
		uint8_t hi = s_max_ch;
		uint16_t dwell = s_dwell_ms;
		uint8_t mode = s_rate_mode;

		uint8_t rate = (mode == NRF_RATE_ALL) ? rate_cycle : mode;

		k_spinlock_key_t key = k_spin_lock(&s_lock);
		s_stats.rate_idx = rate;
		s_stats.hopping = (s_fixed_ch < 0);
		k_spin_unlock(&s_lock, key);

		nrf_write_reg(REG_RF_SETUP, kRateSetup[rate]);

		if (s_fixed_ch >= 0) {
			sample_channel((uint8_t)s_fixed_ch, dwell, &(uint32_t){ 0 });
			continue;
		}

		for (uint8_t ch = lo; ch <= hi && s_active; ch++) {
			uint32_t seen = 0;

			key = k_spin_lock(&s_lock);
			s_stats.channel = ch;
			k_spin_unlock(&s_lock, key);

			sample_channel(ch, dwell, &seen);

			/* 每 8 个信道看一次是否被要求停止，保证响应及时 */
			if ((ch - lo) % 8 == 7) {
				k_msleep(0);
			}
		}

		/* 一轮结束：live 清零，seq+1 */
		key = k_spin_lock(&s_lock);
		memset(s_act_live, 0, sizeof(s_act_live));
		s_pass_seq++;
		k_spin_unlock(&s_lock, key);

		if (mode == NRF_RATE_ALL) {
			rate_cycle = (uint8_t)((rate_cycle + 1) % 3);
		}
	}
}

void nrf_sniffer_start(int fixed_ch)
{
	/* 不在调用者线程（LVGL）里做硬件初始化：置个请求，后台线程执行。
	 * 之前这里同步 init 会做多次 k_msleep + 寄存器读写，直接把界面卡住。 */
	s_start_ch = fixed_ch;
	s_start_req = true;
	printk("nrf: start requested (%s)\n", fixed_ch < 0 ? "hop" : "fixed");
}

void nrf_sniffer_stop(void)
{
	s_active = false;
	gpio_pin_set_dt(&s_ce, 0);
	nrf_write_reg(REG_CONFIG, 0x08);            /* 退回待机 */

	k_spinlock_key_t key = k_spin_lock(&s_lock);
	s_stats.active = false;
	k_spin_unlock(&s_lock, key);
}

/* 诊断：写一个已知值再读回，看总线是否真的通。
 * 读回恒等于某个值 = MOSI 没到或 MISO 没接；读回正确 = 总线好，初始化逻辑有问题。 */
void nrf_diag(void)
{
	printk("nrf diag: ce=%d csn=%d sck=%d miso=%d mosi=%d\n",
	       gpio_is_ready_dt(&s_ce), gpio_is_ready_dt(&s_csn),
	       gpio_is_ready_dt(&s_sck), gpio_is_ready_dt(&s_miso),
	       gpio_is_ready_dt(&s_mosi));

	cs_high();
	k_msleep(5);
	printk("nrf diag: CSN raw high -> %d\n",
	       gpio_pin_get_raw(s_csn.port, s_csn.pin));

	cs_low();
	k_msleep(1);
	printk("nrf diag: CSN raw low  -> %d (should be 0)\n",
	       gpio_pin_get_raw(s_csn.port, s_csn.pin));

	uint8_t before = nrf_read_reg(REG_CONFIG);
	printk("nrf diag: CONFIG before=0x%02X\n", before);

	nrf_write_reg(REG_RF_CH, 99);
	uint8_t ch = nrf_read_reg(REG_RF_CH);
	printk("nrf diag: RF_CH write 99 -> read %u\n", ch);

	nrf_write_reg(REG_RX_PW_P0, 17);
	uint8_t pw = nrf_read_reg(REG_RX_PW_P0);
	printk("nrf diag: RX_PW_P0 write 17 -> read %u\n", pw);

	uint8_t st = nrf_read_reg(REG_STATUS);
	printk("nrf diag: STATUS=0x%02X (nRF 的 STATUS 高 4 位是固定 pattern 0x0E)\n", st);
}

/* 首次调用时创建任务。Zephyr 不允许 GNU constructor（没开 STATIC_INIT_GNU），
 * 所以改成上电后由业务层调用一次。 */
static bool s_task_started;

void nrf_task_start(void)
{
	if (s_task_started) {
		return;
	}
	s_task_started = true;
	k_mutex_init(&s_bus_lock);

	k_thread_create(&s_thread, s_stack, K_THREAD_STACK_SIZEOF(s_stack),
			nrf_thread, NULL, NULL, NULL,
			K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&s_thread, "nrf");
}
