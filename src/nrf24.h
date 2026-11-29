#ifndef NRF24_H
#define NRF24_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* nRF24L01+ 的 RF_CH 是 7 位寄存器，合法 0..125 → 2400..2525MHz */
#define NRF_CH_MIN        0
#define NRF_CH_MAX        125
#define NRF_DWELL_MS      200
#define NRF_KEEP_LAST     8
#define NRF_PKT_MAX       32

#define NRF_RATE_1M       0
#define NRF_RATE_2M       1
#define NRF_RATE_250K     2
#define NRF_RATE_ALL      3

#define NRF_CH_NUM        126

typedef struct {
	uint32_t seq;
	uint8_t ch;
	uint8_t rate;
	uint8_t len;
	uint8_t data[NRF_PKT_MAX];
} nrf_pkt_t;

typedef struct {
	bool     available;
	bool     active;
	uint8_t  channel;
	uint8_t  rate_idx;
	uint8_t  rate_mode;
	uint8_t  min_ch;
	uint8_t  max_ch;
	uint16_t dwell_ms;
	bool     hopping;
	uint32_t packets;
	uint32_t next_seq;
	uint32_t version;
	uint8_t  pkt_count;
	nrf_pkt_t pkts[NRF_KEEP_LAST];
} nrf_stats_t;

bool nrf_sniffer_init(void);
void nrf_diag(void);                        /* 写读回诊断 */
void nrf_task_start(void);                  /* 上电调用一次，创建采样线程 */
bool nrf_sniffer_available(void);
void nrf_sniffer_start(int fixed_ch);       /* fixed_ch < 0 = 在窗口内跳频 */
void nrf_sniffer_stop(void);
bool nrf_sniffer_active(void);
void nrf_get_stats(nrf_stats_t * out);
void nrf_clear_stats(void);

bool nrf_set_range(uint8_t min_ch, uint8_t max_ch);
bool nrf_set_dwell(uint16_t ms);
void nrf_set_rate_mode(uint8_t mode);
const char * nrf_rate_name(uint8_t rate);
void nrf_get_config(uint8_t * min_ch, uint8_t * max_ch, uint16_t * dwell_ms,
		    uint8_t * rate_mode);

void nrf_get_spectrum(uint8_t * out, uint8_t * live, uint32_t * pass_seq, uint8_t * cur_ch);

#ifdef __cplusplus
}
#endif

#endif
