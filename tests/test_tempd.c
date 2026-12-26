/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _XOPEN_SOURCE 700

#include "tempd.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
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

static struct tempd_cfg config(void)
{
	struct tempd_cfg cfg = { 0 };

	snprintf(cfg.sock_path, sizeof(cfg.sock_path), "%s/tempd.sock", g_tmpdir);
	snprintf(cfg.sys_root, sizeof(cfg.sys_root), "%s/sys", g_tmpdir);
	snprintf(cfg.proc_root, sizeof(cfg.proc_root), "%s/proc", g_tmpdir);
	snprintf(cfg.dbg_root, sizeof(cfg.dbg_root), "%s/debug", g_tmpdir);
	return cfg;
}

static const struct sensor_meta *find_sensor(const struct tempd_snapshot *s, const char *id)
{
	uint32_t i;

	for (i = 0; i < s->sensor_count; i++) {
		if (strcmp(s->sensors[i].id, id) == 0)
			return &s->sensors[i];
	}
	return NULL;
}

static void test_discovery(void)
{
	struct tempd_snapshot s;
	const struct sensor_meta *m;
	struct tempd_cfg cfg = config();

	read_snapshot(&s, &cfg);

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

	assert(s.sys.cpu_pct < 0); /* Static counters have no delta. */
	snprintf(cfg.dbg_root, sizeof(cfg.dbg_root), "%s/absent", g_tmpdir);
	read_snapshot(&s, &cfg);
	assert(!s.pon.present && !s.pon.safety.valid && !s.pon.fec_corr);
	assert(!find_sensor(&s, "rtl8192fe:phy0_therm"));
}

static const char status[] = "{\"cmd\":\"status\"}";
static const char refusal[] = "{\"ok\":false,\"error\":\"unsupported request\"}\n";

static void check_snapshot(const char *buf)
{
	static const char *const removed[] = {
		"history", "history_samples", "interval_sec", "ram_bytes", "points",
		"min", "max", "avg", "samples", "crc32", "reset"
	};

	assert(strstr(buf, "{\"schema\":1,\"ts\":") == buf);
	assert(strchr(buf, '\n') == buf + strlen(buf) - 1);
	for (size_t i = 0; i < sizeof(removed) / sizeof(removed[0]); i++) {
		char key[64];

		snprintf(key, sizeof(key), "\"%s\":", removed[i]);
		assert(!strstr(buf, key));
	}
}

static void test_status(void)
{
	struct tempd_cfg cfg = config();
	char buf[TEMPD_RESP_CAP];
	const char padded[] = " \t { \"cmd\" : \"status\" }\r";
	size_t n = ipc_dispatch_request(&cfg, padded, sizeof(padded) - 1, buf, sizeof(buf));

	assert(n > 0 && n == strlen(buf));
	check_snapshot(buf);
	assert(strstr(buf, "\"uptime_s\":123,\"load\":[0.10,0.20,0.30],\"cpu_pct\":null"));
	assert(strstr(buf, "\"mem\":{\"total_kb\":115632,\"avail_kb\":55468,\"free_kb\":43480,"
			   "\"cached_kb\":22196,\"buffers_kb\":512}"));
	assert(strstr(buf, "\"id\":\"hwmon0:temp1\",\"group\":\"hwmon\",\"chip\":\"cpu_thermal\","
			   "\"label\":\"SoC Die\",\"kind\":\"temp\",\"unit\":\"mC\",\"calibrated\":true,"
			   "\"raw\":false,\"value\":60000,\"limit_min\":null,\"limit_max\":null,"
			   "\"limit_crit\":105000,\"limit_lcrit\":null,\"status\":\"ok\""));
	assert(strstr(buf, "\"unit\":\"raw\",\"calibrated\":false,\"raw\":true,\"value\":31"));
	assert(strstr(buf, "\"status\":\"uninit\"") && strstr(buf, "\"value\":null"));
	assert(strstr(buf, "\"net\":[{\"iface\":\"pon0\",\"rx_bytes\":1024,\"tx_bytes\":2048"));
	assert(strstr(buf, "\"pon_safety\":{"));
	assert(strstr(buf, "\"fec_corr\":12,\"fec_uncorr\":3,\"crc8\":4,\"pbo_cnt\":7"));

	n = ipc_dispatch_request(&cfg, status, strlen(status), buf, 64);
	assert(n == strlen(buf) && !strcmp(buf, "{\"ok\":false,\"error\":\"response overflow\"}\n"));
	assert(!ipc_dispatch_request(&cfg, "", 0, buf, 1));
}

static void expect_refusal(const struct tempd_cfg *cfg, const char *req, size_t len)
{
	char out[128];
	size_t n = ipc_dispatch_request(cfg, req, len, out, sizeof(out));

	assert(n == sizeof(refusal) - 1 && !memcmp(out, refusal, sizeof(refusal)));
}

static void test_invalid_requests(void)
{
	static const char *const invalid[] = {
		"", "{}", "[]", "garbage", "{\"cmd\":", "{\"cmd\":1}", "{\"cmd\":\"status\"",
		"{\"cmd\":\"history\"}", "{\"cmd\":\"history\",\"id\":\"hwmon0:temp1\",\"limit\":5}",
		"{\"cmd\":\"export\",\"fmt\":\"json\"}", "{\"cmd\":\"reset_stats\"}",
		"{\"cmd\":\"status\",}", "{\"cmd\":\"status\"}{}", "{\"cmd\":\"sta\\tus\"}",
		"{\"meta\":{\"cmd\":\"status\"}}", "{\"cmd\":\"status\",\"cmd\":\"history\"}",
		"{\"cmd\":\"status\",\"extra\":null}", "{\"id\":\"\\\"cmd\\\":\\\"status\\\"\"}"
	};
	struct tempd_cfg cfg = config();
	char req[TEMPD_REQ_CAP + 64];

	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
		expect_refusal(&cfg, invalid[i], strlen(invalid[i]));
	expect_refusal(&cfg, status, sizeof(status)); /* includes NUL */
	memset(req, ' ', sizeof(req));
	memcpy(req, status, strlen(status));
	expect_refusal(&cfg, req, TEMPD_REQ_CAP);

	for (size_t i = 0; i < 105000; i++) {
		size_t len = xorshift32() % sizeof(req);

		if (i % 2) {
			len = strlen(status);
			memcpy(req, status, len);
			req[xorshift32() % len] ^= (char)(1 + xorshift32() % 255);
		} else {
			for (size_t j = 0; j < len; j++)
				req[j] = (char)xorshift32();
		}
		expect_refusal(&cfg, req, len);
	}
}

static void test_caps(void)
{
	struct tempd_snapshot s;
	struct tempd_cfg cfg = config();

	mk_dir("cap_sys/class/hwmon/hwmon0");
	for (unsigned int i = 0; i < 80; i++) {
		char rel[TEMPD_PATH_MAX];

		snprintf(rel, sizeof(rel), "cap_sys/class/hwmon/hwmon0/temp%u_input", i);
		wr_file(rel, "40000\n");
	}
	snprintf(cfg.sys_root, sizeof(cfg.sys_root), "%s/cap_sys", g_tmpdir);
	snprintf(cfg.dbg_root, sizeof(cfg.dbg_root), "%s/absent", g_tmpdir);
	read_snapshot(&s, &cfg);
	assert(s.sensor_count == TEMPD_MAX_SENSORS);
}

/* Fail the daemon on any writable open, including short-lived files outside
 * the fixture tree. The parent alone can write mock kernel data. */
static void forbid_file_writes(void)
{
#define DENY_CALL(nr) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1), \
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL)
#define CHECK_OPEN(nr, arg) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 3), \
	BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[arg])), \
	BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND, 0, 1), \
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL)
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
#ifdef SYS_creat
		DENY_CALL(SYS_creat),
#endif
#ifdef SYS_openat2
		DENY_CALL(SYS_openat2),
#endif
		DENY_CALL(SYS_truncate),
		DENY_CALL(SYS_ftruncate),
#ifdef SYS_open
		CHECK_OPEN(SYS_open, 1),
#endif
		CHECK_OPEN(SYS_openat, 2),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
	};
	struct sock_fprog prog = { .len = sizeof(filter) / sizeof(filter[0]), .filter = filter };

	assert(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
	assert(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) == 0);
#undef CHECK_OPEN
#undef DENY_CALL
}

static int connect_server(const char *path)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	assert(fd >= 0);
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
	for (unsigned int i = 0; i < 200; i++) {
		if (!connect(fd, (struct sockaddr *)&sa, sizeof(sa)))
			return fd;
		assert(errno == ENOENT || errno == ECONNREFUSED);
		poll(NULL, 0, 10);
	}
	assert(0 && "daemon did not start");
	return -1;
}

static void send_text(int fd, const char *text)
{
	assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
}

static void read_reply(int fd, char *buf)
{
	size_t used = 0;
	struct pollfd pfd = { .fd = fd, .events = POLLIN };

	for (;;) {
		assert(poll(&pfd, 1, 4000) == 1);
		ssize_t n = read(fd, buf + used, TEMPD_RESP_CAP - 1 - used);

		assert(n >= 0);
		if (!n)
			break;
		used += (size_t)n;
		assert(used < TEMPD_RESP_CAP - 1);
	}
	buf[used] = '\0';
	assert(used && buf[used - 1] == '\n');
	close(fd);
}

static void request_status(const char *path, char *buf)
{
	int fd = connect_server(path);

	send_text(fd, status);
	send_text(fd, "\n");
	read_reply(fd, buf);
	check_snapshot(buf);
}

static void test_live_daemon(void)
{
	struct tempd_cfg cfg = config();
	char buf[TEMPD_RESP_CAP];
	char path[TEMPD_PATH_MAX];
	struct pollfd watch = { .fd = inotify_init1(IN_CLOEXEC), .events = POLLIN };
	int result, fd, partial;
	pid_t pid;

	snprintf(path, sizeof(path), "%s/proc/stat", g_tmpdir);
	assert(watch.fd >= 0 && inotify_add_watch(watch.fd, path, IN_CLOSE_NOWRITE) >= 0);
	pid = fork();
	assert(pid >= 0);
	if (!pid) {
		assert(!prctl(PR_SET_PDEATHSIG, SIGKILL));
		forbid_file_writes();
		execl("./tempd", "tempd", "-s", cfg.sock_path, "-S", cfg.sys_root,
		      "-P", cfg.proc_root, "-D", cfg.dbg_root, (char *)NULL);
		_exit(127);
	}

	partial = connect_server(cfg.sock_path);
	send_text(partial, "{\"cmd\":");
	fd = connect_server(cfg.sock_path);
	send_text(fd, "{\"cmd\":\"history\",\"id\":\"hwmon0:temp1\",\"limit\":100}\n");
	read_reply(fd, buf);
	assert(!strcmp(buf, refusal));
	assert(poll(&watch, 1, 100) == 0); /* No startup, partial or rejected reads. */

	send_text(partial, "\"status\"}\r\n");
	assert(poll(&watch, 1, 2000) == 1);
	wr_file("proc/stat", "cpu  120 10 50 860 40 0 0 0\n");
	read_reply(partial, buf);
	check_snapshot(buf);
	assert(strstr(buf, "\"cpu_pct\":25.0") && strstr(buf, "\"value\":60000"));
	close(watch.fd);

	wr_file("sys/class/hwmon/hwmon0/temp1_input", "77777\n");
	wr_file("sys/class/hwmon/hwmon0/temp1_max", "75000\n");
	wr_file("sys/class/hwmon/hwmon0/temp4_input", "12345\n");
	wr_file("sys/class/hwmon/hwmon0/temp4_label", "A\"B\\C\nD\n");
	wr_file("sys/class/net/pon0/statistics/rx_bytes", "9001\n");
	wr_file("proc/loadavg", "nan inf -inf\n");
	wr_file("proc/meminfo", "");
	request_status(cfg.sock_path, buf);
	assert(!strstr(buf, "\"value\":60000") && !strstr(buf, "\"total_kb\":115632"));
	assert(strstr(buf, "\"value\":77777,\"limit_min\":null,\"limit_max\":75000"));
	assert(strstr(buf, "\"limit_crit\":105000,\"limit_lcrit\":null,\"status\":\"warn\""));
	assert(strstr(buf, "\"id\":\"hwmon0:temp4\"") && strstr(buf, "A\\\"B\\\\C\\nD"));
	assert(strstr(buf, "\"rx_bytes\":9001") && strstr(buf, "\"cpu_pct\":null"));
	assert(strstr(buf, "\"load\":[0.00,0.00,0.00]"));

	wr_file("sys/class/hwmon/hwmon0/temp1_input", "bad\n");
	snprintf(path, sizeof(path), "%s/sys/class/hwmon/hwmon0/temp4_input", g_tmpdir);
	assert(!unlink(path));
	request_status(cfg.sock_path, buf);
	assert(!strstr(buf, "\"value\":77777") && !strstr(buf, "hwmon0:temp4"));
	assert(strstr(buf, "\"value\":null,\"limit_min\":null,\"limit_max\":75000,"
			   "\"limit_crit\":105000,\"limit_lcrit\":null,\"status\":\"error\""));

	fd = connect_server(cfg.sock_path);
	memset(buf, ' ', TEMPD_REQ_CAP);
	memcpy(buf, status, strlen(status));
	assert(write(fd, buf, TEMPD_REQ_CAP) == TEMPD_REQ_CAP);
	read_reply(fd, buf);
	assert(!strcmp(buf, refusal));

	assert(!kill(pid, SIGTERM));
	assert(waitpid(pid, &result, 0) == pid && WIFEXITED(result) && !WEXITSTATUS(result));
	assert(access(cfg.sock_path, F_OK) < 0 && errno == ENOENT);
}

static int cleanup(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	(void)st;
	(void)type;
	(void)ftw;
	return remove(path);
}

int main(void)
{
	strcpy(g_tmpdir, "/tmp/tempd_test_XXXXXX");
	assert(mkdtemp(g_tmpdir));
	build_mock_tree();
	test_discovery();
	test_status();
	test_invalid_requests();
	test_caps();
	test_live_daemon();
	assert(nftw(g_tmpdir, cleanup, 16, FTW_DEPTH | FTW_PHYS) == 0);
	puts("test_tempd: PASS (live discovery, JSON, 105k IPC fuzz, AF_UNIX, no retention or writable opens)");
	return 0;
}
