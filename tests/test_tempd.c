/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _XOPEN_SOURCE 700

#include "tempd.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static char g_tmpdir[64];
static uint32_t g_rng = 0xC0FFEE42U;

static uint32_t xorshift32(void)
{
	uint32_t x = g_rng;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	g_rng = x;
	return x;
}

static void mk_dir(const char *rel)
{
	char path[TEMPD_PATH_MAX * 2];
	char *p;

	snprintf(path, sizeof(path), "%s/%s", g_tmpdir, rel);
	for (p = path + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)mkdir(path, 0755);
			*p = '/';
		}
	}
	assert(mkdir(path, 0755) == 0 || errno == EEXIST);
}

static void wr_file(const char *rel, const char *content)
{
	char path[TEMPD_PATH_MAX * 2];
	int fd;
	size_t len = strlen(content);

	snprintf(path, sizeof(path), "%s/%s", g_tmpdir, rel);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	assert(fd >= 0);
	assert((size_t)write(fd, content, len) == len);
	close(fd);
}

static void mk_link(const char *target_rel, const char *link_rel)
{
	char target[TEMPD_PATH_MAX * 2];
	char linkp[TEMPD_PATH_MAX * 2];

	snprintf(target, sizeof(target), "%s/%s", g_tmpdir, target_rel);
	snprintf(linkp, sizeof(linkp), "%s/%s", g_tmpdir, link_rel);
	(void)unlink(linkp);
	assert(symlink(target, linkp) == 0);
}

static void build_mock_tree(void)
{
	mk_dir("devices/soc_thermal");
	mk_dir("sys/class/hwmon/hwmon0");
	mk_link("devices/soc_thermal", "sys/class/hwmon/hwmon0/device");
	wr_file("sys/class/hwmon/hwmon0/name", "cpu_thermal\n");
	wr_file("sys/class/hwmon/hwmon0/temp1_input", "60000\n");
	wr_file("sys/class/hwmon/hwmon0/temp1_label", "SoC Die\n");
	wr_file("sys/class/hwmon/hwmon0/temp1_crit", "105000\n");

	/* Initialized gn25l95 with laser OFF (curr=0, power=0, temp1_crit=0 -> null!) */
	mk_dir("sys/class/hwmon/hwmon1");
	wr_file("sys/class/hwmon/hwmon1/name", "gn25l95\n");
	wr_file("sys/class/hwmon/hwmon1/temp1_input", "45000\n");
	wr_file("sys/class/hwmon/hwmon1/temp1_crit", "0\n");
	wr_file("sys/class/hwmon/hwmon1/in0_input", "3300\n");
	wr_file("sys/class/hwmon/hwmon1/curr1_input", "0\n");
	wr_file("sys/class/hwmon/hwmon1/power1_input", "0\n");

	/* Uninitialized all-zero DDM sharing same chip name as hwmon1 */
	mk_dir("sys/class/hwmon/hwmon2");
	wr_file("sys/class/hwmon/hwmon2/name", "gn25l95\n");
	wr_file("sys/class/hwmon/hwmon2/temp1_input", "0\n");
	wr_file("sys/class/hwmon/hwmon2/temp1_crit", "0\n");
	wr_file("sys/class/hwmon/hwmon2/in0_input", "0\n");
	wr_file("sys/class/hwmon/hwmon2/curr1_input", "0\n");
	wr_file("sys/class/hwmon/hwmon2/power1_input", "0\n");

	/* Fan + PWM + alarms + symlink attack leaf */
	mk_dir("sys/class/hwmon/hwmon3");
	wr_file("sys/class/hwmon/hwmon3/name", "fan_ctrl\n");
	wr_file("sys/class/hwmon/hwmon3/fan1_input", "1800\n");
	wr_file("sys/class/hwmon/hwmon3/pwm1", "128\n");
	wr_file("sys/class/hwmon/hwmon3/pwm1_enable", "1\n");
	wr_file("sys/class/hwmon/hwmon3/temp1_input", "70000\n");
	wr_file("sys/class/hwmon/hwmon3/temp1_max_alarm", "1\n");
	wr_file("sys/class/hwmon/hwmon3/temp2_input", "95000\n");
	wr_file("sys/class/hwmon/hwmon3/temp2_crit_alarm", "1\n");
	wr_file("secret_file", "42000\n");
	mk_link("secret_file", "sys/class/hwmon/hwmon3/temp3_input");

	/* thermal_zone0 dup by name (cpu-thermal == cpu_thermal) */
	mk_dir("sys/class/thermal/thermal_zone0");
	wr_file("sys/class/thermal/thermal_zone0/type", "cpu-thermal\n");
	wr_file("sys/class/thermal/thermal_zone0/temp", "60500\n");

	/* thermal_zone1 non-dup with critical trip point */
	mk_dir("sys/class/thermal/thermal_zone1");
	wr_file("sys/class/thermal/thermal_zone1/type", "board_aux\n");
	wr_file("sys/class/thermal/thermal_zone1/temp", "41000\n");
	wr_file("sys/class/thermal/thermal_zone1/trip_point_0_type", "critical\n");
	wr_file("sys/class/thermal/thermal_zone1/trip_point_0_temp", "95000\n");

	/* thermal_zone2 dup by device symlink */
	mk_dir("sys/class/thermal/thermal_zone2");
	mk_link("devices/soc_thermal", "sys/class/thermal/thermal_zone2/device");
	wr_file("sys/class/thermal/thermal_zone2/type", "alias_soc\n");
	wr_file("sys/class/thermal/thermal_zone2/temp", "60100\n");

	/* debugfs wifi + pon */
	mk_dir("debug/ieee80211/phy0/rtl8192fe");
	wr_file("debug/ieee80211/phy0/rtl8192fe/cal",
		"rfe: 3 ther: 29 xcap: 30\nther_cur: 31\n");
	mk_dir("debug/ieee80211/phy1/rtl8812fe");
	wr_file("debug/ieee80211/phy1/rtl8812fe/stats",
		"started: 1\ntherm: 27\n");
	mk_dir("debug/rtl9603d-pon");
	wr_file("debug/rtl9603d-pon/status",
		"THERMAL_STS_0: 0x1a\n"
		"tx_safety: tripped=0 reason=none trips=0 max_temp_c=85 max_bias_ma=80 pulse_timeout_ms=500 temp_ok=1 temp_mc=45000 bias_ok=1 bias_ma=0\n");
	wr_file("debug/rtl9603d-pon/epon_status",
		"cnt_032e80 disc=2 fec_corr=12 fec_uncorr=3 crc8=4\npbo_cnt=7\n");

	/* procfs */
	mk_dir("proc");
	wr_file("proc/stat", "cpu  100 10 50 800 40 0 0 0\n");
	wr_file("proc/loadavg", "0.10 0.20 0.30 1/80 123\n");
	wr_file("proc/uptime", "123.45 456.78\n");
	wr_file("proc/meminfo",
		"MemTotal:       115632 kB\n"
		"MemFree:         43480 kB\n"
		"MemAvailable:    55468 kB\n"
		"Buffers:           512 kB\n"
		"Cached:          22196 kB\n");

	/* net */
	mk_dir("sys/class/net/lo/statistics");
	mk_dir("sys/class/net/pon0/statistics");
	wr_file("sys/class/net/pon0/statistics/rx_bytes", "1024\n");
	wr_file("sys/class/net/pon0/statistics/tx_bytes", "2048\n");
	wr_file("sys/class/net/pon0/statistics/rx_packets", "10\n");
	wr_file("sys/class/net/pon0/statistics/tx_packets", "20\n");
	wr_file("sys/class/net/pon0/statistics/rx_errors", "1\n");
	wr_file("sys/class/net/pon0/statistics/tx_errors", "0\n");
	wr_file("sys/class/net/pon0/statistics/rx_dropped", "2\n");
	wr_file("sys/class/net/pon0/statistics/tx_dropped", "3\n");
	wr_file("sys/class/net/pon0/carrier", "1\n");
}

static void init_test_state(struct tempd_state *s, uint32_t samples, const char *dbg_sub)
{
	memset(s, 0, sizeof(*s));
	s->sock_fd = -1;
	snprintf(s->cfg.sock_path, sizeof(s->cfg.sock_path), "%s/tempd.sock", g_tmpdir);
	snprintf(s->cfg.sys_root, sizeof(s->cfg.sys_root), "%s/sys", g_tmpdir);
	snprintf(s->cfg.proc_root, sizeof(s->cfg.proc_root), "%s/proc", g_tmpdir);
	snprintf(s->cfg.dbg_root, sizeof(s->cfg.dbg_root), "%s/%s", g_tmpdir, dbg_sub);
	s->cfg.interval_sec = 5;
	s->cfg.history_samples = samples;
}

static const struct sensor_meta *find_sensor(const struct tempd_state *s, const char *id)
{
	uint32_t i;

	for (i = 0; i < s->sensor_count; i++) {
		if (strcmp(s->sensors[i].id, id) == 0)
			return &s->sensors[i];
	}
	return NULL;
}

static void test_discovery_and_sampling(void)
{
	struct tempd_state s;
	const struct sensor_meta *m;
	char buf[TEMPD_RESP_CAP];
	size_t n;

	init_test_state(&s, 720, "debug");
	discover_all(&s);
	sample_all(&s, 100, 1700000000);

	/* cpu-thermal and alias_soc thermal_zones must be deduplicated */
	assert(find_sensor(&s, "thermal_zone0:temp") == NULL);
	assert(find_sensor(&s, "thermal_zone2:temp") == NULL);
	m = find_sensor(&s, "thermal_zone1:temp");
	assert(m && m->value == 41000 && m->limit_crit.present && m->limit_crit.val == 95000);

	m = find_sensor(&s, "hwmon0:temp1");
	assert(m && m->value == 60000 && strcmp(m->label, "SoC Die") == 0);
	assert(m->limit_crit.present && m->limit_crit.val == 105000 && m->status == STAT_OK);

	/* Initialized gn25l95: temp1_crit=0 -> null, laser-off curr=0/power=0 -> ok */
	m = find_sensor(&s, "hwmon1:temp1");
	assert(m && m->value == 45000 && !m->limit_crit.present && m->status == STAT_OK);
	m = find_sensor(&s, "hwmon1:curr1");
	assert(m && m->value == 0 && m->status == STAT_OK);

	/* Uninitialized all-zero DDM */
	m = find_sensor(&s, "hwmon2:temp1");
	assert(m && m->status == STAT_UNINIT && !m->limit_crit.present);
	m = find_sensor(&s, "hwmon2:in0");
	assert(m && m->status == STAT_UNINIT);

	/* Alarms & pwm1_enable ignored & O_NOFOLLOW symlink blocked */
	assert(find_sensor(&s, "hwmon3:pwm1") != NULL);
	assert(find_sensor(&s, "hwmon3:pwm1_enable") == NULL);
	m = find_sensor(&s, "hwmon3:temp1");
	assert(m && m->status == STAT_WARN);
	m = find_sensor(&s, "hwmon3:temp2");
	assert(m && m->status == STAT_CRIT);
	m = find_sensor(&s, "hwmon3:temp3");
	assert(m && !m->read_ok && m->status == STAT_ERROR);

	/* Debugfs raw therm + PON */
	m = find_sensor(&s, "rtl8192fe:phy0_therm");
	assert(m && m->kind == KIND_RAW_THERM && !m->calibrated && m->raw && m->value == 31);
	m = find_sensor(&s, "rtl8812fe:phy1_therm");
	assert(m && m->kind == KIND_RAW_THERM && !m->calibrated && m->raw && m->value == 27);
	m = find_sensor(&s, "rtl9603d-pon:THERMAL_STS_0");
	assert(m && m->value == 0x1a && m->kind == KIND_RAW_THERM);
	assert(s.pon.present && s.pon.safety.valid && s.pon.fec_corr == 12);
	assert(s.pon.fec_uncorr == 3 && s.pon.crc8 == 4 && s.pon.pbo_cnt == 7);

	/* Net + proc */
	assert(s.net_count == 1 && strcmp(s.net[0].iface, "pon0") == 0);
	assert(s.net[0].rx_bytes == 1024 && s.net[0].carrier == 1);
	assert(s.sys.uptime_s == 123 && s.sys.mem_total_kb == 115632);

	/* JSON contract checks */
	n = ipc_dispatch_request(&s, "{\"cmd\":\"status\"}", 16, buf, sizeof(buf));
	assert(n > 0 && buf[n - 1] == '\n');
	assert(strstr(buf, "\"schema\":1") != NULL);
	assert(strstr(buf, "\"limit_crit\":null") != NULL);
	assert(strstr(buf, "\"status\":\"uninit\"") != NULL);
	assert(strstr(buf, "\"pon_safety\":{") != NULL);
	assert(strstr(buf, "\"fec_corr\":12") != NULL);
	assert(strstr(buf, "\"pbo_cnt\":7") != NULL);

	/* Compact ring size check (~2.9 KB/sensor at 720 samples) */
	assert(ring_bytes_for_cap(720) == 2932U);

	/* History with gap (INT32_MIN -> null) */
	wr_file("sys/class/hwmon/hwmon0/temp1_input", "bad\n");
	sample_all(&s, 105, 1700000005);
	{
		static const char hist_req[] =
			"{\"cmd\":\"history\",\"id\":\"hwmon0:temp1\",\"limit\":10}";
		n = ipc_dispatch_request(&s, hist_req, sizeof(hist_req) - 1U,
					 buf, sizeof(buf));
	}
	assert(n > 0 && strstr(buf, "[1700000000,60000],[1700000005,null]") != NULL);
	wr_file("sys/class/hwmon/hwmon0/temp1_input", "60000\n");

	/* Export & reset_stats */
	{
		static const char exp_req[] = "{\"cmd\":\"export\",\"fmt\":\"json\"}";
		static const char rst_req[] = "{\"cmd\":\"reset_stats\"}";
		n = ipc_dispatch_request(&s, exp_req, sizeof(exp_req) - 1U, buf, sizeof(buf));
		assert(n > 0 && strstr(buf, "\"history\":{") != NULL);
		n = ipc_dispatch_request(&s, rst_req, sizeof(rst_req) - 1U, buf, sizeof(buf));
		assert(n > 0 && strstr(buf, "\"reset\":true") != NULL);
	}
	assert(s.rings[0].hdr->valid_count == 0);

	/* Nested/escaped cmd keys must not hijack top-level cmd */
	{
		const char *trick = "{\"meta\":{\"cmd\":\"export\"},\"id\":\"\\\"cmd\\\":\\\"bad\\\"\",\"cmd\":\"reset_stats\"}";
		n = ipc_dispatch_request(&s, trick, strlen(trick), buf, sizeof(buf));
		assert(n > 0 && strstr(buf, "\"reset\":true") != NULL);
	}

	ring_state_free_all(&s);
	init_test_state(&s, 64, "no_such_debugfs");
	discover_all(&s);
	sample_all(&s, 1, 1700000100);
	assert(!s.pon.present);
	assert(find_sensor(&s, "rtl8192fe:phy0_therm") == NULL);
	n = ipc_dispatch_request(&s, "{\"cmd\":\"status\"}", 16, buf, sizeof(buf));
	assert(n > 0 && strstr(buf, "\"pon_safety\":null") != NULL);
	ring_state_free_all(&s);
}

static void test_wraparound_cpu(void)
{
	uint64_t pt = UINT64_MAX - 99ULL;
	uint64_t pi = UINT64_MAX - 49ULL;
	uint64_t ct = 100ULL; /* delta = 200 */
	uint64_t ci = 50ULL;  /* delta = 100 -> 50% busy */
	double pct = cpu_calc_pct(pt, pi, ct, ci);

	assert(pct > 49.9 && pct < 50.1);
	assert(cpu_calc_pct(100, 50, 100, 50) == 0.0);
	assert(cpu_calc_pct(100, 10, 110, 99) == 0.0);
}

static void test_ring_corrupt_and_fuzz(void)
{
	struct sensor_ring r;
	int32_t model[16];
	int32_t mn, mx, avg;
	uint32_t valid;
	uint32_t count = 0;
	uint32_t head = 0;
	uint32_t i;

	memset(&r, 0, sizeof(r));
	assert(ring_init(&r, 16));
	assert(ring_validate(&r));
	assert(r.hdr->magic == 0x544D5044U);
	assert(r.hdr->version == 1U);

	/* Corrupt magic, version, count, head, payload, crc */
	r.hdr->magic ^= 1U;
	assert(!ring_validate(&r));
	r.hdr->magic ^= 1U;
	r.hdr->version = 2U;
	assert(!ring_validate(&r));
	r.hdr->version = 1U;
	r.hdr->count = 99U;
	assert(!ring_validate(&r));
	r.hdr->count = 0U;
	r.hdr->head = 16U;
	assert(!ring_validate(&r));
	r.hdr->head = 0U;
	r.samples[0] = 12345;
	assert(!ring_validate(&r));
	ring_reset(&r);
	assert(ring_validate(&r));

	/* 100k ring fuzz vs reference model */
	for (i = 0; i < 16; i++)
		model[i] = TEMPD_SAMPLE_MISS;
	for (i = 0; i < 100000U; i++) {
		uint32_t rnd = xorshift32();
		int32_t val = (rnd % 7U == 0U) ? TEMPD_SAMPLE_MISS
					       : (int32_t)(rnd % 200000U) - 50000;
		int64_t sum = 0;
		int32_t rmin = INT32_MAX, rmax = INT32_MIN;
		uint32_t rcnt = 0, j;

		ring_push(&r, val, i, 1700000000U + i);
		model[head] = val;
		head = (head + 1U) % 16U;
		if (count < 16U)
			count++;
		for (j = 0; j < count; j++) {
			uint32_t pos = (head + 16U - count + j) % 16U;
			if (model[pos] == TEMPD_SAMPLE_MISS)
				continue;
			sum += model[pos];
			rcnt++;
			if (model[pos] < rmin)
				rmin = model[pos];
			if (model[pos] > rmax)
				rmax = model[pos];
		}
		assert(ring_validate(&r));
		if (rcnt > 0U) {
			assert(ring_stats(&r, &mn, &mx, &avg, &valid));
			assert(valid == rcnt && mn == rmin && mx == rmax);
			assert(avg == (int32_t)(sum / (int64_t)rcnt));
		} else {
			assert(!ring_stats(&r, &mn, &mx, &avg, &valid));
			assert(valid == 0U);
		}
	}
	ring_free(&r);
}

static void test_ipc_fuzz_100k(void)
{
	static const char *const SEEDS[] = {
		"", "{}", "[]", "garbage", "{\"cmd\":", "{\"cmd\":\"status\"}",
		"{\"cmd\":\"history\"}", "{\"cmd\":\"history\",\"id\":\"nope\"}",
		"{\"cmd\":\"history\",\"id\":\"hwmon0:temp1\",\"limit\":-5}",
		"{\"cmd\":\"history\",\"id\":\"hwmon0:temp1\",\"limit\":99999}",
		"{\"cmd\":\"export\",\"fmt\":\"csv\"}",
		"{\"cmd\":\"export\",\"fmt\":\"json\"}",
		"{\"cmd\":\"unknown\"}", "{\"id\":\"\\\"cmd\\\"\",\"cmd\":\"status\"}"
	};
	struct tempd_state s;
	char out[TEMPD_RESP_CAP];
	char req[TEMPD_REQ_CAP + 64];
	uint32_t i;

	init_test_state(&s, 32, "debug");
	discover_all(&s);
	sample_all(&s, 1, 1700000000);
	for (i = 0; i < 105000U; i++) {
		size_t rlen;
		size_t n;

		if (i < sizeof(SEEDS) / sizeof(SEEDS[0])) {
			rlen = strlen(SEEDS[i]);
			memcpy(req, SEEDS[i], rlen);
		} else {
			size_t k;

			rlen = (size_t)(xorshift32() % 180U);
			for (k = 0; k < rlen; k++)
				req[k] = (char)(32U + (xorshift32() % 95U));
			if (rlen >= 2U && (i & 3U) == 0U) {
				req[0] = '{';
				req[rlen - 1U] = '}';
			}
		}
		n = ipc_dispatch_request(&s, req, rlen, out, sizeof(out));
		assert(n > 1U && n < sizeof(out));
		assert(out[0] == '{' && out[n - 1U] == '\n' && out[n - 2U] == '}');
		assert(memchr(out, '\n', n - 1U) == NULL);
	}
	ring_state_free_all(&s);
}

static void test_live_socket_ipc(void)
{
	struct tempd_state s;
	struct sockaddr_un sa;
	char buf[TEMPD_RESP_CAP];
	int cfd;
	ssize_t n;

	init_test_state(&s, 32, "debug");
	discover_all(&s);
	sample_all(&s, 10, 1700000010);
	assert(ipc_init(&s));

	cfd = socket(AF_UNIX, SOCK_STREAM, 0);
	assert(cfd >= 0);
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", s.cfg.sock_path);
	assert(connect(cfd, (struct sockaddr *)&sa, sizeof(sa)) == 0);
	assert(write(cfd, "{\"cmd\":\"status\"}\n", 17) == 17);

	ipc_accept_client(&s, tempd_mono_ms());
	ipc_client_read(&s, 0, tempd_mono_ms());

	n = read(cfd, buf, sizeof(buf) - 1U);
	assert(n > 0);
	buf[n] = '\0';
	assert(buf[0] == '{' && buf[n - 1] == '\n');
	assert(strstr(buf, "\"hwmon0:temp1\"") != NULL);
	close(cfd);
	ipc_close(&s);
	ring_state_free_all(&s);
}

static void test_caps(void)
{
	uint32_t i;

	mk_dir("cap_sys/class/hwmon/hwmon0");
	wr_file("cap_sys/class/hwmon/hwmon0/name", "many\n");
	for (i = 0; i < 80U; i++) {
		char rel[TEMPD_PATH_MAX];
		snprintf(rel, sizeof(rel), "cap_sys/class/hwmon/hwmon0/temp%u_input", i);
		wr_file(rel, "40000\n");
	}
	{
		struct tempd_state s;

		memset(&s, 0, sizeof(s));
		snprintf(s.cfg.sys_root, sizeof(s.cfg.sys_root), "%s/cap_sys", g_tmpdir);
		snprintf(s.cfg.proc_root, sizeof(s.cfg.proc_root), "%s/proc", g_tmpdir);
		snprintf(s.cfg.dbg_root, sizeof(s.cfg.dbg_root), "%s/none", g_tmpdir);
		s.cfg.interval_sec = 5;
		s.cfg.history_samples = TEMPD_MAX_SAMPLES;
		discover_all(&s);
		assert(s.sensor_count == TEMPD_MAX_SENSORS);
		ring_state_free_all(&s);
	}
}

static void cleanup_dir(const char *path)
{
	char cmd[TEMPD_PATH_MAX * 2];

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
	(void)system(cmd);
}

int main(void)
{
	char tmpl[] = "/tmp/tempd_test_XXXXXX";
	char *d = mkdtemp(tmpl);

	assert(d != NULL);
	snprintf(g_tmpdir, sizeof(g_tmpdir), "%s", d);
	build_mock_tree();
	test_discovery_and_sampling();
	test_wraparound_cpu();
	test_ring_corrupt_and_fuzz();
	test_ipc_fuzz_100k();
	test_live_socket_ipc();
	test_caps();
	cleanup_dir(g_tmpdir);
	puts("test_tempd: ALL PASS (discovery, dedup, uninit-DDM, raw-RF, PON, wraparound, corrupt-ring, 100k ring fuzz, 105k IPC fuzz, live-sock, caps)");
	return 0;
}
