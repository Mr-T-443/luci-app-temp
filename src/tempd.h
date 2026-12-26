/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef TEMPD_H
#define TEMPD_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define TEMPD_SCHEMA_VER         1U
#define TEMPD_MAX_SENSORS        64U
#define TEMPD_MAX_NET            32U
#define TEMPD_MAX_CLIENTS        8U
#define TEMPD_MAX_TRIPS          16U

#define TEMPD_REQ_CAP            2048U
#define TEMPD_RESP_CAP           262144U
#define TEMPD_CLIENT_TIMEOUT_MS  3000U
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

struct tempd_cfg {
	char sock_path[TEMPD_SOCK_PATH_MAX];
	char sys_root[TEMPD_PATH_MAX];
	char proc_root[TEMPD_PATH_MAX];
	char dbg_root[TEMPD_PATH_MAX];
	bool oneshot;
	bool verbose;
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
	char dir_path[TEMPD_PATH_MAX];
	char prefix[TEMPD_STR_SHORT];
	enum sensor_group group;
	enum sensor_kind kind;
	enum sensor_unit unit;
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
	struct ipc_client clients[TEMPD_MAX_CLIENTS];
};

/* One status request owns this object until its JSON is formatted. */
struct tempd_snapshot {
	const struct tempd_cfg *cfg;
	uint32_t sensor_count;
	struct sensor_meta sensors[TEMPD_MAX_SENSORS];
	uint32_t net_count;
	struct net_stat net[TEMPD_MAX_NET];
	struct sys_metrics sys;
	struct pon_extra pon;
};

/* discover.c */
void read_snapshot(struct tempd_snapshot *s, const struct tempd_cfg *cfg);

/* ipc.c
 * AF_UNIX SOCK_STREAM, one LF-terminated JSON line each way, then close.
 * Request: {"cmd":"status"} only (literal strings, optional space/tab/CR
 * between tokens or around the object, at most TEMPD_REQ_CAP bytes with LF).
 * Only the first line is processed. Incomplete lines time out without a reply.
 * Success: {schema:1,ts,uptime_s,load:[1m,5m,15m],cpu_pct,mem,sensors,net,extra}
 * ts is Unix seconds. cpu_pct uses two /proc/stat reads within this request
 * 50 ms apart and is null without a valid delta. mem contains total_kb,
 * avail_kb,free_kb,cached_kb,buffers_kb. Unavailable system counters are zero.
 * sensors[]: id,group,chip,label,kind,unit,calibrated,raw,value,limit_min,
 * limit_max,limit_crit,limit_lcrit,status,source. Missing readings/limits
 * are null. net[]: iface,rx_bytes,tx_bytes,rx_pkts,tx_pkts,rx_err,tx_err,
 * rx_drop,tx_drop,carrier. extra contains nullable pon_safety and pon.
 * pon contains tx_safety (same as pon_safety),fec_corr,fec_uncorr,crc8,pbo_cnt.
 * Safety fields: tripped,reason,trips,max_temp_c,max_bias_ma,pulse_timeout_ms,
 * temp_ok,temp_mc,bias_ok,bias_ma.
 * All other requests (including legacy history, export and reset_stats),
 * malformed input and oversized lines: {"ok":false,"error":"unsupported request"}
 * Internal errors use the same envelope with "out of memory" or "response overflow".
 */
bool ipc_init(struct tempd_state *s);
void ipc_close(struct tempd_state *s);
void ipc_accept_client(struct tempd_state *s, uint64_t now_ms);
void ipc_client_read(struct tempd_state *s, int idx, uint64_t now_ms);
void ipc_client_write(struct tempd_state *s, int idx);
void ipc_expire_clients(struct tempd_state *s, uint64_t now_ms);
size_t ipc_dispatch_request(const struct tempd_cfg *cfg, const char *req, size_t req_len,
			    char *out, size_t out_cap);

#endif
