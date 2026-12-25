/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef TEMPD_H
#define TEMPD_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define TEMPD_SCHEMA_VER         1U
#define TEMPD_RING_MAGIC         0x544D5044U /* "TMPD" */
#define TEMPD_RING_VERSION       1U
#define TEMPD_SAMPLE_MISS        INT32_MIN

#define TEMPD_MAX_SENSORS        64U
#define TEMPD_MAX_SAMPLES        4096U
#define TEMPD_DEF_SAMPLES        720U
#define TEMPD_MIN_INTERVAL_S     1U
#define TEMPD_DEF_INTERVAL_S     5U
#define TEMPD_MAX_INTERVAL_S     3600U
#define TEMPD_MAX_NET            32U
#define TEMPD_MAX_CLIENTS        8U
#define TEMPD_MAX_CHIPS          32U
#define TEMPD_MAX_TRIPS          16U

#define TEMPD_REQ_CAP            2048U
#define TEMPD_RESP_CAP           262144U
#define TEMPD_EXPORT_CAP         1048576U
#define TEMPD_CLIENT_TIMEOUT_MS  3000U
#define TEMPD_POLL_SLICE_MS      1000
#define TEMPD_LISTEN_BACKLOG     8
#define TEMPD_SOCK_MODE          0660U
#define TEMPD_MS_PER_SEC         1000ULL
#define TEMPD_NS_PER_MS          1000000ULL

#define TEMPD_STR_SHORT          32U
#define TEMPD_STR_MED            64U
#define TEMPD_STR_LONG           192U
#define TEMPD_PATH_MAX           256U
#define TEMPD_SOCK_PATH_MAX      108U
#define TEMPD_FILE_BUF           4096U

#define TEMPD_DEF_SOCK           "/var/run/tempd.sock"
#define TEMPD_DEF_SYS_ROOT       "/sys"
#define TEMPD_DEF_PROC_ROOT      "/proc"
#define TEMPD_DEF_DBG_ROOT       "/sys/kernel/debug"

#define TEMPD_CRC32_INIT         0xFFFFFFFFU
#define TEMPD_CRC32_POLY         0xEDB88320U
#define TEMPD_CRC32_BITS         8U

enum sensor_group {
	GRP_HWMON = 0,
	GRP_THERMAL,
	GRP_DEBUGFS
};

enum sensor_kind {
	KIND_TEMP = 0,
	KIND_VOLT,
	KIND_CURR,
	KIND_POWER,
	KIND_FAN,
	KIND_PWM,
	KIND_RAW_THERM,
	KIND_COUNTER
};

enum sensor_unit {
	UNIT_MC = 0,
	UNIT_MV,
	UNIT_MA,
	UNIT_UW,
	UNIT_RPM,
	UNIT_RAW,
	UNIT_COUNT
};

enum sensor_status {
	STAT_OK = 0,
	STAT_WARN,
	STAT_CRIT,
	STAT_UNINIT,
	STAT_ERROR,
	STAT_UNSUPPORTED
};

enum dbg_parse_mode {
	DBG_PARSE_NONE = 0,
	DBG_PARSE_THERM,
	DBG_PARSE_PON_THERM
};

struct tempd_cfg {
	char sock_path[TEMPD_SOCK_PATH_MAX];
	char sys_root[TEMPD_PATH_MAX];
	char proc_root[TEMPD_PATH_MAX];
	char dbg_root[TEMPD_PATH_MAX];
	uint32_t interval_sec;
	uint32_t history_samples;
	bool oneshot;
	bool verbose;
};

struct __attribute__((packed)) ring_hdr {
	uint32_t magic;
	uint32_t version;
	uint32_t capacity;
	uint32_t head;
	uint32_t count;
	uint32_t valid_count;
	uint32_t last_mono_s;
	uint32_t last_wall_s;
	int64_t sum;
	int32_t min_val;
	int32_t max_val;
	uint32_t crc32;
};

struct sensor_ring {
	struct ring_hdr *hdr;
	int32_t *samples;
	size_t alloc_bytes;
	bool corrupt;
};

struct opt_i32 {
	bool present;
	int32_t val;
};

struct sensor_meta {
	char id[TEMPD_STR_MED];
	char chip[TEMPD_STR_MED];
	char label[TEMPD_STR_MED];
	char source[TEMPD_PATH_MAX];
	char dbg_key[TEMPD_STR_SHORT];
	char dir_path[TEMPD_PATH_MAX];
	char prefix[TEMPD_STR_SHORT];
	enum sensor_group group;
	enum sensor_kind kind;
	enum sensor_unit unit;
	enum dbg_parse_mode dbg_mode;
	bool calibrated;
	bool raw;
	bool read_ok;
	bool alarm_crit;
	bool alarm_warn;
	int32_t value;
	struct opt_i32 limit_min;
	struct opt_i32 limit_max;
	struct opt_i32 limit_crit;
	struct opt_i32 limit_lcrit;
	enum sensor_status status;
};

struct net_stat {
	char iface[TEMPD_STR_SHORT];
	uint64_t rx_bytes;
	uint64_t tx_bytes;
	uint64_t rx_pkts;
	uint64_t tx_pkts;
	uint64_t rx_err;
	uint64_t tx_err;
	uint64_t rx_drop;
	uint64_t tx_drop;
	int carrier;
};

struct pon_safety {
	bool valid;
	uint32_t tripped;
	char reason[TEMPD_STR_MED];
	uint32_t trips;
	int32_t max_temp_c;
	uint32_t max_bias_ma;
	uint32_t pulse_timeout_ms;
	uint32_t temp_ok;
	int64_t temp_mc;
	uint32_t bias_ok;
	int64_t bias_ma;
};

struct pon_extra {
	bool present;
	struct pon_safety safety;
	bool has_fec_corr;
	bool has_fec_uncorr;
	bool has_crc8;
	bool has_pbo_cnt;
	uint64_t fec_corr;
	uint64_t fec_uncorr;
	uint64_t crc8;
	uint64_t pbo_cnt;
};

struct sys_metrics {
	uint64_t uptime_s;
	double load[3];
	double cpu_pct;
	bool cpu_have_prev;
	uint64_t prev_cpu_total;
	uint64_t prev_cpu_idle;
	uint64_t mem_total_kb;
	uint64_t mem_avail_kb;
	uint64_t mem_free_kb;
	uint64_t mem_cached_kb;
	uint64_t mem_buffers_kb;
};

struct ipc_client {
	int fd;
	char req[TEMPD_REQ_CAP];
	size_t req_len;
	char *out;
	size_t out_len;
	size_t out_off;
	bool sending;
	uint64_t deadline_ms;
};

struct tempd_state {
	struct tempd_cfg cfg;
	int sock_fd;
	uint32_t sensor_count;
	struct sensor_meta sensors[TEMPD_MAX_SENSORS];
	struct sensor_ring rings[TEMPD_MAX_SENSORS];
	uint32_t *wall_ts;
	uint32_t *mono_ts;
	uint32_t ts_cap;
	uint32_t ts_head;
	uint32_t ts_count;
	uint32_t last_wall_s;
	uint32_t last_mono_s;
	uint32_t net_count;
	struct net_stat net[TEMPD_MAX_NET];
	struct sys_metrics sys;
	struct pon_extra pon;
	struct ipc_client clients[TEMPD_MAX_CLIENTS];
};

struct jbuf {
	char *buf;
	size_t cap;
	size_t len;
	bool truncated;
};

/* ring.c */
uint64_t tempd_mono_ms(void);
uint32_t tempd_wall_s(void);
uint32_t tempd_crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t tempd_crc32_fin(uint32_t crc);
size_t ring_bytes_for_cap(uint32_t cap);
bool ring_init(struct sensor_ring *r, uint32_t cap);
void ring_free(struct sensor_ring *r);
void ring_reset(struct sensor_ring *r);
bool ring_validate(const struct sensor_ring *r);
void ring_push(struct sensor_ring *r, int32_t val, uint32_t mono_s, uint32_t wall_s);
int32_t ring_get_oldest(const struct sensor_ring *r, uint32_t idx);
bool ring_stats(const struct sensor_ring *r, int32_t *min_out, int32_t *max_out,
		int32_t *avg_out, uint32_t *valid_out);
bool ring_state_alloc_ts(struct tempd_state *s, uint32_t cap);
void ring_state_free_all(struct tempd_state *s);
void ring_state_reset_all(struct tempd_state *s);
void ring_push_tick_ts(struct tempd_state *s, uint32_t mono_s, uint32_t wall_s);
uint32_t ring_get_tick_wall(const struct tempd_state *s, uint32_t count,
			    uint32_t idx, uint32_t interval_sec);
size_t ring_total_ram_bytes(const struct tempd_state *s);
double cpu_calc_pct(uint64_t prev_total, uint64_t prev_idle,
		    uint64_t cur_total, uint64_t cur_idle);

/* discover.c */
ssize_t read_file_nofollow(const char *path, char *buf, size_t cap);
void discover_all(struct tempd_state *s);
void sample_all(struct tempd_state *s, uint32_t mono_s, uint32_t wall_s);

/* ipc.c */
const char *kind_to_str(enum sensor_kind k);
const char *unit_to_str(enum sensor_unit u);
const char *status_to_str(enum sensor_status st);
const char *group_to_str(enum sensor_group g);
bool ipc_init(struct tempd_state *s);
void ipc_close(struct tempd_state *s);
void ipc_accept_client(struct tempd_state *s, uint64_t now_ms);
void ipc_client_read(struct tempd_state *s, int idx, uint64_t now_ms);
void ipc_client_write(struct tempd_state *s, int idx);
void ipc_expire_clients(struct tempd_state *s, uint64_t now_ms);
size_t ipc_dispatch_request(struct tempd_state *s, const char *req, size_t req_len,
			    char *out, size_t out_cap);

#endif
