/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _XOPEN_SOURCE 700

#include "tempd.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_NAME_LIST    64U
#define MAX_DEV_PATHS    32U
#define HWMON_PREFIX_CNT 6U
#define LINE_BUF_CAP     512U

struct hwmon_spec {
	const char *prefix;
	const char *suffix;
	const char *pretty;
	enum sensor_kind kind;
	enum sensor_unit unit;
	bool calibrated;
	bool raw;
};

struct hwmon_dev_map {
	char chip[TEMPD_STR_MED];
	char dev_real[TEMPD_PATH_MAX];
	bool has_temp;
};

struct name_list {
	char items[MAX_NAME_LIST][TEMPD_STR_MED];
	size_t count;
};

static const struct hwmon_spec HWMON_SPECS[HWMON_PREFIX_CNT] = {
	{ "temp",  "_input", "Temp",    KIND_TEMP,  UNIT_MC,  true,  false },
	{ "in",    "_input", "Volt",    KIND_VOLT,  UNIT_MV,  true,  false },
	{ "curr",  "_input", "Current", KIND_CURR,  UNIT_MA,  true,  false },
	{ "power", "_input", "Power",   KIND_POWER, UNIT_UW,  true,  false },
	{ "fan",   "_input", "Fan",     KIND_FAN,   UNIT_RPM, true,  false },
	{ "pwm",   "",       "PWM",     KIND_PWM,   UNIT_RAW, false, true  }
};

static int cmp_names(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

static void trim_inplace(char *s)
{
	size_t len = strlen(s);
	size_t start = 0;

	while (len > 0 && isspace((unsigned char)s[len - 1U]))
		s[--len] = '\0';
	while (s[start] && isspace((unsigned char)s[start]))
		start++;
	if (start > 0)
		memmove(s, s + start, len - start + 1U);
}

static bool join_path(char *out, size_t cap, const char *a, const char *b)
{
	size_t alen = strlen(a);
	size_t blen = strlen(b);

	if (cap == 0U)
		return false;
	if (alen >= cap || blen >= cap - alen || alen + 1U + blen >= cap) {
		out[0] = '\0';
		return false;
	}
	memcpy(out, a, alen);
	out[alen] = '/';
	memcpy(out + alen + 1U, b, blen + 1U);
	return true;
}

static bool is_digits_only(const char *s)
{
	size_t i = 0;

	if (!s || !s[0])
		return false;
	for (i = 0; s[i]; i++) {
		if (!isdigit((unsigned char)s[i]))
			return false;
	}
	return true;
}

static bool norm_name_eq(const char *a, const char *b)
{
	size_t i = 0;

	while (a[i] && b[i]) {
		char ca = (a[i] == '-') ? '_' : (char)tolower((unsigned char)a[i]);
		char cb = (b[i] == '-') ? '_' : (char)tolower((unsigned char)b[i]);

		if (ca != cb)
			return false;
		i++;
	}
	return a[i] == '\0' && b[i] == '\0';
}

static ssize_t read_fd_all(int fd, char *buf, size_t cap)
{
	size_t total = 0;

	while (total < cap - 1U) {
		ssize_t n = read(fd, buf + total, cap - 1U - total);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return -1;
		if (n == 0)
			break;
		total += (size_t)n;
	}
	buf[total] = '\0';
	return (ssize_t)total;
}

ssize_t read_file_nofollow(const char *path, char *buf, size_t cap)
{
	struct stat st;
	ssize_t n;
	int fd;

	if (!path || !buf || cap < 2U)
		return -1;
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
		close(fd);
		return -1;
	}
	n = read_fd_all(fd, buf, cap);
	close(fd);
	return n;
}

static bool parse_i64_auto(const char *s, int64_t *out)
{
	char *end = NULL;
	long long v;

	if (!s || !s[0] || !out)
		return false;
	errno = 0;
	v = strtoll(s, &end, 0);
	if (errno != 0 || end == s)
		return false;
	*out = (int64_t)v;
	return true;
}

static bool parse_u64_dec(const char *s, uint64_t *out)
{
	char *end = NULL;
	unsigned long long v;

	if (!s || !s[0] || !out)
		return false;
	errno = 0;
	v = strtoull(s, &end, 10);
	if (errno != 0 || end == s)
		return false;
	*out = (uint64_t)v;
	return true;
}

static bool read_i32_file(const char *path, int32_t *out)
{
	char buf[TEMPD_STR_MED];
	int64_t v = 0;

	if (read_file_nofollow(path, buf, sizeof(buf)) <= 0)
		return false;
	trim_inplace(buf);
	if (!parse_i64_auto(buf, &v))
		return false;
	if (v < (int64_t)INT32_MIN + 1 || v > (int64_t)INT32_MAX)
		return false;
	*out = (int32_t)v;
	return true;
}

static bool read_u64_file(const char *path, uint64_t *out)
{
	char buf[TEMPD_STR_MED];

	if (read_file_nofollow(path, buf, sizeof(buf)) <= 0)
		return false;
	trim_inplace(buf);
	return parse_u64_dec(buf, out);
}

static void collect_dir_names(const char *dir_path, const char *prefix,
			      struct name_list *out)
{
	DIR *dir = opendir(dir_path);
	const struct dirent *de;
	size_t plen = prefix ? strlen(prefix) : 0;

	out->count = 0;
	if (!dir)
		return;
	while ((de = readdir(dir)) != NULL && out->count < MAX_NAME_LIST) {
		size_t dlen;

		if (de->d_name[0] == '.')
			continue;
		if (plen > 0 && strncmp(de->d_name, prefix, plen) != 0)
			continue;
		dlen = strlen(de->d_name);
		if (dlen >= TEMPD_STR_MED)
			continue;
		memcpy(out->items[out->count], de->d_name, dlen + 1U);
		out->count++;
	}
	closedir(dir);
	if (out->count > 1U)
		qsort(out->items, out->count, sizeof(out->items[0]), cmp_names);
}

static bool match_hwmon_entry(const char *fname, const struct hwmon_spec **spec_out,
			      char *idx_buf, size_t idx_cap)
{
	size_t i;

	for (i = 0; i < HWMON_PREFIX_CNT; i++) {
		const char *pfx = HWMON_SPECS[i].prefix;
		const char *sfx = HWMON_SPECS[i].suffix;
		size_t plen = strlen(pfx);
		size_t slen = strlen(sfx);
		size_t flen = strlen(fname);
		size_t nlen;

		if (strncmp(fname, pfx, plen) != 0 || flen <= plen + slen)
			continue;
		if (slen > 0 && strcmp(fname + flen - slen, sfx) != 0)
			continue;
		nlen = flen - plen - slen;
		if (nlen >= idx_cap)
			continue;
		memcpy(idx_buf, fname + plen, nlen);
		idx_buf[nlen] = '\0';
		if (!is_digits_only(idx_buf))
			continue;
		*spec_out = &HWMON_SPECS[i];
		return true;
	}
	return false;
}

static void init_sensor_label(struct sensor_meta *m, const struct hwmon_spec *sp,
			      const char *dir_path, const char *idx_str)
{
	char lpath[TEMPD_PATH_MAX];
	char buf[TEMPD_STR_MED];

	if (snprintf(lpath, sizeof(lpath), "%s/%s%s_label", dir_path, sp->prefix, idx_str) < (int)sizeof(lpath) &&
	    read_file_nofollow(lpath, buf, sizeof(buf)) > 0) {
		trim_inplace(buf);
		if (buf[0]) {
			snprintf(m->label, sizeof(m->label), "%s", buf);
			return;
		}
	}
	snprintf(m->label, sizeof(m->label), "%s %s", sp->pretty, idx_str);
}

static void add_hwmon_sensor(struct tempd_state *s, const char *hwmon_name,
			     const char *chip, const char *dir_path,
			     const char *fname, const struct hwmon_spec *sp,
			     const char *idx_str)
{
	struct sensor_meta *m;
	char pfx[TEMPD_STR_SHORT];

	if (s->sensor_count >= TEMPD_MAX_SENSORS)
		return;
	m = &s->sensors[s->sensor_count];
	memset(m, 0, sizeof(*m));
	snprintf(pfx, sizeof(pfx), "%s%s", sp->prefix, idx_str);
	snprintf(m->prefix, sizeof(m->prefix), "%s", pfx);
	snprintf(m->id, sizeof(m->id), "%s:%s", hwmon_name, pfx);
	snprintf(m->chip, sizeof(m->chip), "%s", chip);
	snprintf(m->dir_path, sizeof(m->dir_path), "%s", dir_path);
	join_path(m->source, sizeof(m->source), dir_path, fname);
	init_sensor_label(m, sp, dir_path, idx_str);
	m->group = GRP_HWMON;
	m->kind = sp->kind;
	m->unit = sp->unit;
	m->calibrated = sp->calibrated;
	m->raw = sp->raw;
	m->status = STAT_OK;
	s->sensor_count++;
}

static void scan_one_hwmon(struct tempd_state *s, const char *hwmon_dir,
			   const char *hwmon_name, struct hwmon_dev_map *map,
			   size_t *map_cnt)
{
	struct name_list files;
	char path[TEMPD_PATH_MAX];
	char chip[TEMPD_STR_MED];
	size_t i;

	snprintf(chip, sizeof(chip), "%s", hwmon_name);
	if (join_path(path, sizeof(path), hwmon_dir, "name") &&
	    read_file_nofollow(path, chip, sizeof(chip)) > 0)
		trim_inplace(chip);
	if (*map_cnt < MAX_DEV_PATHS) {
		struct hwmon_dev_map *dm = &map[*map_cnt];
		char dev_link[TEMPD_PATH_MAX];

		memset(dm, 0, sizeof(*dm));
		snprintf(dm->chip, sizeof(dm->chip), "%s", chip);
		if (join_path(dev_link, sizeof(dev_link), hwmon_dir, "device") &&
		    !realpath(dev_link, dm->dev_real))
			dm->dev_real[0] = '\0';
		(*map_cnt)++;
	}
	collect_dir_names(hwmon_dir, NULL, &files);
	for (i = 0; i < files.count; i++) {
		const struct hwmon_spec *sp = NULL;
		char idx_buf[TEMPD_STR_SHORT];

		if (!match_hwmon_entry(files.items[i], &sp, idx_buf, sizeof(idx_buf)))
			continue;
		add_hwmon_sensor(s, hwmon_name, chip, hwmon_dir, files.items[i], sp, idx_buf);
		if (sp->kind == KIND_TEMP && *map_cnt > 0U)
			map[*map_cnt - 1U].has_temp = true;
	}
}

static void scan_hwmon_root(struct tempd_state *s, struct hwmon_dev_map *map,
			    size_t *map_cnt)
{
	char root[TEMPD_PATH_MAX];
	struct name_list dirs;
	size_t i;

	if (snprintf(root, sizeof(root), "%s/class/hwmon", s->cfg.sys_root) >= (int)sizeof(root))
		return;
	collect_dir_names(root, "hwmon", &dirs);
	for (i = 0; i < dirs.count; i++) {
		char hdir[TEMPD_PATH_MAX];

		if (join_path(hdir, sizeof(hdir), root, dirs.items[i]))
			scan_one_hwmon(s, hdir, dirs.items[i], map, map_cnt);
	}
}

static bool zone_has_hwmon_subdir(const char *zdir)
{
	struct name_list sub;

	collect_dir_names(zdir, "hwmon", &sub);
	return sub.count > 0U;
}

static bool zone_is_dup(const char *zdir, const char *ztype,
			const struct hwmon_dev_map *map, size_t map_cnt)
{
	char dev_link[TEMPD_PATH_MAX];
	char dev_real[TEMPD_PATH_MAX];
	size_t i;

	if (zone_has_hwmon_subdir(zdir))
		return true;
	dev_real[0] = '\0';
	if (join_path(dev_link, sizeof(dev_link), zdir, "device") &&
	    !realpath(dev_link, dev_real))
		dev_real[0] = '\0';
	for (i = 0; i < map_cnt; i++) {
		if (!map[i].has_temp)
			continue;
		if (dev_real[0] && map[i].dev_real[0] &&
		    strcmp(dev_real, map[i].dev_real) == 0)
			return true;
		if (norm_name_eq(ztype, map[i].chip))
			return true;
	}
	return false;
}

static void apply_thermal_trip(struct sensor_meta *m, const char *tbuf,
			       int32_t temp)
{
	if (temp <= 0)
		return;
	if (strcmp(tbuf, "critical") == 0 && !m->limit_crit.present) {
		m->limit_crit.present = true;
		m->limit_crit.val = temp;
	} else if ((strcmp(tbuf, "hot") == 0 || strcmp(tbuf, "passive") == 0) &&
		   !m->limit_max.present) {
		m->limit_max.present = true;
		m->limit_max.val = temp;
	}
}

static void load_thermal_trips(struct sensor_meta *m, const char *zdir)
{
	uint32_t i;

	for (i = 0; i < TEMPD_MAX_TRIPS; i++) {
		char tpath[TEMPD_PATH_MAX];
		char vpath[TEMPD_PATH_MAX];
		char tbuf[TEMPD_STR_SHORT];
		int32_t temp = 0;

		if (snprintf(tpath, sizeof(tpath), "%s/trip_point_%u_type", zdir, i) >= (int)sizeof(tpath) ||
		    snprintf(vpath, sizeof(vpath), "%s/trip_point_%u_temp", zdir, i) >= (int)sizeof(vpath))
			break;
		if (read_file_nofollow(tpath, tbuf, sizeof(tbuf)) <= 0)
			break;
		trim_inplace(tbuf);
		if (read_i32_file(vpath, &temp))
			apply_thermal_trip(m, tbuf, temp);
	}
}

static void scan_thermal_root(struct tempd_state *s, const struct hwmon_dev_map *map,
			      size_t map_cnt)
{
	char root[TEMPD_PATH_MAX];
	struct name_list zones;
	size_t i;

	if (snprintf(root, sizeof(root), "%s/class/thermal", s->cfg.sys_root) >= (int)sizeof(root))
		return;
	collect_dir_names(root, "thermal_zone", &zones);
	for (i = 0; i < zones.count && s->sensor_count < TEMPD_MAX_SENSORS; i++) {
		char zdir[TEMPD_PATH_MAX];
		char path[TEMPD_PATH_MAX];
		char ztype[TEMPD_STR_MED];
		struct sensor_meta *m;

		if (!join_path(zdir, sizeof(zdir), root, zones.items[i]))
			continue;
		snprintf(ztype, sizeof(ztype), "%s", zones.items[i]);
		if (join_path(path, sizeof(path), zdir, "type") &&
		    read_file_nofollow(path, ztype, sizeof(ztype)) > 0)
			trim_inplace(ztype);
		if (zone_is_dup(zdir, ztype, map, map_cnt))
			continue;
		m = &s->sensors[s->sensor_count];
		memset(m, 0, sizeof(*m));
		snprintf(m->id, sizeof(m->id), "%s:temp", zones.items[i]);
		snprintf(m->chip, sizeof(m->chip), "%s", ztype);
		snprintf(m->label, sizeof(m->label), "%s", ztype);
		join_path(m->source, sizeof(m->source), zdir, "temp");
		m->group = GRP_THERMAL;
		m->kind = KIND_TEMP;
		m->unit = UNIT_MC;
		m->calibrated = true;
		m->raw = false;
		m->status = STAT_OK;
		load_thermal_trips(m, zdir);
		s->sensor_count++;
	}
}

static const char *skip_hws(const char *p)
{
	while (*p == ' ' || *p == '\t')
		p++;
	return p;
}

static bool parse_i32_auto(const char *s, int32_t *out)
{
	int64_t val = 0;

	if (!parse_i64_auto(s, &val))
		return false;
	if (val < (int64_t)INT32_MIN + 1 || val > (int64_t)INT32_MAX)
		return false;
	*out = (int32_t)val;
	return true;
}

static bool extract_kv_i32(const char *line, const char *key, int32_t *out)
{
	size_t klen = strlen(key);
	const char *p = skip_hws(line);

	if (strncmp(p, key, klen) != 0)
		return false;
	p += klen;
	if (*p != ':' && *p != '=')
		return false;
	p = skip_hws(p + 1);
	if (strncmp(p, "cur=", 4U) == 0)
		p += 4U;
	return parse_i32_auto(p, out);
}

static bool find_wifi_therm_in_buf(const char *buf, int32_t *val_out,
				   char *key_out, size_t key_cap)
{
	const char *p = buf;

	while (*p) {
		char line[LINE_BUF_CAP];
		size_t n = 0;

		while (p[n] && p[n] != '\n' && n + 1U < sizeof(line)) {
			line[n] = p[n];
			n++;
		}
		line[n] = '\0';
		if (extract_kv_i32(line, "therm", val_out)) {
			snprintf(key_out, key_cap, "%s", "therm");
			return true;
		}
		if (extract_kv_i32(line, "ther_cur", val_out)) {
			snprintf(key_out, key_cap, "%s", "ther_cur");
			return true;
		}
		p += n;
		if (*p == '\n')
			p++;
	}
	return false;
}

static void add_dbg_therm_sensor(struct tempd_state *s, const char *id,
				 const char *chip, const char *label,
				 const char *path, const char *key,
				 enum dbg_parse_mode mode)
{
	struct sensor_meta *m;

	if (s->sensor_count >= TEMPD_MAX_SENSORS)
		return;
	m = &s->sensors[s->sensor_count];
	memset(m, 0, sizeof(*m));
	snprintf(m->id, sizeof(m->id), "%s", id);
	snprintf(m->chip, sizeof(m->chip), "%s", chip);
	snprintf(m->label, sizeof(m->label), "%s", label);
	snprintf(m->source, sizeof(m->source), "%s", path);
	snprintf(m->dbg_key, sizeof(m->dbg_key), "%s", key);
	m->group = GRP_DEBUGFS;
	m->kind = KIND_RAW_THERM;
	m->unit = UNIT_RAW;
	m->dbg_mode = mode;
	m->calibrated = false;
	m->raw = true;
	m->status = STAT_OK;
	s->sensor_count++;
}

static bool try_add_wifi_dir(struct tempd_state *s, const char *dir_path,
			     const char *chip, const char *tag)
{
	static const char *const FILES[2] = { "stats", "cal" };
	char buf[TEMPD_FILE_BUF];
	size_t i;

	for (i = 0; i < 2U; i++) {
		char fpath[TEMPD_PATH_MAX];
		char key[TEMPD_STR_SHORT];
		char id[TEMPD_STR_MED];
		char label[TEMPD_STR_MED];
		int32_t dummy = 0;

		if (!join_path(fpath, sizeof(fpath), dir_path, FILES[i]))
			continue;
		if (read_file_nofollow(fpath, buf, sizeof(buf)) <= 0)
			continue;
		if (!find_wifi_therm_in_buf(buf, &dummy, key, sizeof(key)))
			continue;
		snprintf(id, sizeof(id), "%s:%s_therm", chip, tag);
		snprintf(label, sizeof(label), "%s %s raw therm", chip, tag);
		add_dbg_therm_sensor(s, id, chip, label, fpath, key, DBG_PARSE_THERM);
		return true;
	}
	return false;
}

static void scan_wifi_debugfs(struct tempd_state *s, const char *chip)
{
	char root[TEMPD_PATH_MAX];
	struct name_list phys;

	if (snprintf(root, sizeof(root), "%s/ieee80211", s->cfg.dbg_root) < (int)sizeof(root)) {
		size_t i;

		collect_dir_names(root, "phy", &phys);
		for (i = 0; i < phys.count; i++) {
			char cdir[TEMPD_PATH_MAX];

			if (snprintf(cdir, sizeof(cdir), "%s/%s/%s",
				     root, phys.items[i], chip) < (int)sizeof(cdir))
				(void)try_add_wifi_dir(s, cdir, chip, phys.items[i]);
		}
	}
	if (join_path(root, sizeof(root), s->cfg.dbg_root, chip))
		(void)try_add_wifi_dir(s, root, chip, "rf");
}

static bool has_sensor_id(const struct tempd_state *s, const char *id)
{
	uint32_t i;

	for (i = 0; i < s->sensor_count; i++) {
		if (strcmp(s->sensors[i].id, id) == 0)
			return true;
	}
	return false;
}

static void add_pon_therm_key(struct tempd_state *s, const char *p,
			      const char *fpath)
{
	char key[TEMPD_STR_SHORT];
	char id[TEMPD_STR_MED];
	size_t klen = 0;

	while ((isalnum((unsigned char)p[klen]) || p[klen] == '_') &&
	       klen + 1U < sizeof(key)) {
		key[klen] = p[klen];
		klen++;
	}
	key[klen] = '\0';
	snprintf(id, sizeof(id), "rtl9603d-pon:%s", key);
	if (!has_sensor_id(s, id))
		add_dbg_therm_sensor(s, id, "rtl9603d-pon", key, fpath,
				     key, DBG_PARSE_PON_THERM);
}

static void scan_pon_therm_file(struct tempd_state *s, const char *fpath)
{
	char buf[TEMPD_FILE_BUF];
	const char *p = buf;

	if (read_file_nofollow(fpath, buf, sizeof(buf)) <= 0)
		return;
	while (*p) {
		const char *eol = strchr(p, '\n');

		p = skip_hws(p);
		if (strncmp(p, "THERMAL_STS_", 12U) == 0)
			add_pon_therm_key(s, p, fpath);
		if (!eol)
			break;
		p = eol + 1;
	}
}

static void scan_pon_debugfs(struct tempd_state *s)
{
	static const char *const FILES[3] = { "status", "epon_status", "thermal" };
	char pdir[TEMPD_PATH_MAX];
	struct stat st;
	size_t i;

	memset(&s->pon, 0, sizeof(s->pon));
	if (!join_path(pdir, sizeof(pdir), s->cfg.dbg_root, "rtl9603d-pon"))
		return;
	if (stat(pdir, &st) != 0 || !S_ISDIR(st.st_mode))
		return;
	s->pon.present = true;
	for (i = 0; i < 3U; i++) {
		char fpath[TEMPD_PATH_MAX];

		if (join_path(fpath, sizeof(fpath), pdir, FILES[i]))
			scan_pon_therm_file(s, fpath);
	}
}

static void scan_debugfs_root(struct tempd_state *s)
{
	struct stat st;

	if (stat(s->cfg.dbg_root, &st) != 0 || !S_ISDIR(st.st_mode))
		return;
	scan_wifi_debugfs(s, "rtl8192fe");
	scan_wifi_debugfs(s, "rtl8812fe");
	scan_pon_debugfs(s);
}

void discover_all(struct tempd_state *s)
{
	struct hwmon_dev_map map[MAX_DEV_PATHS];
	size_t map_cnt = 0;
	uint32_t i;

	ring_state_free_all(s);
	s->sensor_count = 0;
	memset(s->sensors, 0, sizeof(s->sensors));
	scan_hwmon_root(s, map, &map_cnt);
	scan_thermal_root(s, map, map_cnt);
	scan_debugfs_root(s);
	(void)ring_state_alloc_ts(s, s->cfg.history_samples);
	for (i = 0; i < s->sensor_count; i++)
		(void)ring_init(&s->rings[i], s->cfg.history_samples);
}

static void read_opt_limit(const char *dir_path, const char *prefix,
			   const char *suffix, struct opt_i32 *out)
{
	char path[TEMPD_PATH_MAX];
	int32_t v = 0;

	out->present = false;
	out->val = 0;
	if (snprintf(path, sizeof(path), "%s/%s%s", dir_path, prefix, suffix) >= (int)sizeof(path))
		return;
	if (!read_i32_file(path, &v) || v == 0)
		return;
	out->present = true;
	out->val = v;
}

static bool read_alarm_flag(const char *dir_path, const char *prefix,
			    const char *suffix)
{
	char path[TEMPD_PATH_MAX];
	int32_t v = 0;

	if (snprintf(path, sizeof(path), "%s/%s%s", dir_path, prefix, suffix) >= (int)sizeof(path))
		return false;
	return read_i32_file(path, &v) && v != 0;
}

static void poll_hwmon_meta(struct sensor_meta *m)
{
	read_opt_limit(m->dir_path, m->prefix, "_min", &m->limit_min);
	read_opt_limit(m->dir_path, m->prefix, "_max", &m->limit_max);
	read_opt_limit(m->dir_path, m->prefix, "_crit", &m->limit_crit);
	read_opt_limit(m->dir_path, m->prefix, "_lcrit", &m->limit_lcrit);
	m->alarm_crit = read_alarm_flag(m->dir_path, m->prefix, "_alarm") ||
			read_alarm_flag(m->dir_path, m->prefix, "_crit_alarm") ||
			read_alarm_flag(m->dir_path, m->prefix, "_lcrit_alarm");
	m->alarm_warn = read_alarm_flag(m->dir_path, m->prefix, "_max_alarm") ||
			read_alarm_flag(m->dir_path, m->prefix, "_min_alarm");
}

static bool read_dbg_value(const struct sensor_meta *m, int32_t *out)
{
	char buf[TEMPD_FILE_BUF];
	const char *p = buf;

	if (read_file_nofollow(m->source, buf, sizeof(buf)) <= 0)
		return false;
	while (*p) {
		char line[LINE_BUF_CAP];
		size_t n = 0;

		while (p[n] && p[n] != '\n' && n + 1U < sizeof(line)) {
			line[n] = p[n];
			n++;
		}
		line[n] = '\0';
		if (extract_kv_i32(line, m->dbg_key, out))
			return true;
		p += n;
		if (*p == '\n')
			p++;
	}
	return false;
}

static bool is_crit_sensor(const struct sensor_meta *m)
{
	if (m->alarm_crit)
		return true;
	if (m->limit_crit.present && m->value >= m->limit_crit.val)
		return true;
	return m->limit_lcrit.present && m->value <= m->limit_lcrit.val;
}

static bool is_warn_sensor(const struct sensor_meta *m)
{
	if (m->alarm_warn)
		return true;
	if (m->limit_max.present && m->value >= m->limit_max.val)
		return true;
	return m->limit_min.present && m->value <= m->limit_min.val;
}

static enum sensor_status eval_sensor_status(const struct sensor_meta *m)
{
	if (!m->read_ok)
		return STAT_ERROR;
	if (is_crit_sensor(m))
		return STAT_CRIT;
	if (is_warn_sensor(m))
		return STAT_WARN;
	return STAT_OK;
}

static bool is_ddm_kind(enum sensor_kind k)
{
	return k == KIND_TEMP || k == KIND_VOLT || k == KIND_CURR || k == KIND_POWER;
}

static bool sensor_blocks_uninit(const struct sensor_meta *m)
{
	return !m->read_ok || m->value != 0 || m->limit_crit.present;
}

static bool is_hwmon_dir(const struct sensor_meta *m, const char *dir_path)
{
	return m->group == GRP_HWMON && strcmp(m->dir_path, dir_path) == 0;
}

static bool chip_is_uninit(const struct tempd_state *s, const char *dir_path)
{
	bool has_tv = false;
	uint32_t i;

	for (i = 0; i < s->sensor_count; i++) {
		const struct sensor_meta *m = &s->sensors[i];

		if (!is_hwmon_dir(m, dir_path))
			continue;
		if (m->kind == KIND_TEMP || m->kind == KIND_VOLT)
			has_tv = true;
		if (is_ddm_kind(m->kind) && sensor_blocks_uninit(m))
			return false;
	}
	return has_tv;
}

static void mark_one_chip_uninit(struct tempd_state *s, const char *dir_path)
{
	uint32_t i;

	if (!chip_is_uninit(s, dir_path))
		return;
	for (i = 0; i < s->sensor_count; i++) {
		struct sensor_meta *m = &s->sensors[i];

		if (is_hwmon_dir(m, dir_path) && is_ddm_kind(m->kind))
			m->status = STAT_UNINIT;
	}
}

static void mark_uninit_chips(struct tempd_state *s)
{
	uint32_t i;
	uint32_t j;

	for (i = 0; i < s->sensor_count; i++) {
		bool seen = false;

		if (s->sensors[i].group != GRP_HWMON)
			continue;
		for (j = 0; j < i; j++) {
			if (s->sensors[j].group == GRP_HWMON &&
			    strcmp(s->sensors[j].dir_path, s->sensors[i].dir_path) == 0) {
				seen = true;
				break;
			}
		}
		if (!seen)
			mark_one_chip_uninit(s, s->sensors[i].dir_path);
	}
}

static void parse_proc_stat(struct tempd_state *s)
{
	char path[TEMPD_PATH_MAX];
	char buf[TEMPD_FILE_BUF];
	uint64_t vals[8] = { 0 };
	uint64_t total = 0;
	uint64_t idle;
	const char *p;
	size_t i;

	if (!join_path(path, sizeof(path), s->cfg.proc_root, "stat"))
		return;
	if (read_file_nofollow(path, buf, sizeof(buf)) <= 0)
		return;
	if (strncmp(buf, "cpu ", 4U) != 0)
		return;
	p = buf + 4U;
	for (i = 0; i < 8U; i++) {
		char *end = NULL;

		while (*p == ' ' || *p == '\t')
			p++;
		if (!isdigit((unsigned char)*p))
			break;
		vals[i] = (uint64_t)strtoull(p, &end, 10);
		total += vals[i];
		p = end;
	}
	idle = vals[3] + vals[4];
	if (s->sys.cpu_have_prev)
		s->sys.cpu_pct = cpu_calc_pct(s->sys.prev_cpu_total,
					      s->sys.prev_cpu_idle, total, idle);
	s->sys.prev_cpu_total = total;
	s->sys.prev_cpu_idle = idle;
	s->sys.cpu_have_prev = true;
}

static void parse_proc_scalars(struct tempd_state *s)
{
	char path[TEMPD_PATH_MAX];
	char buf[TEMPD_STR_LONG];
	double up = 0.0;

	if (join_path(path, sizeof(path), s->cfg.proc_root, "uptime") &&
	    read_file_nofollow(path, buf, sizeof(buf)) > 0) {
		if (sscanf(buf, "%lf", &up) == 1 && up >= 0.0)
			s->sys.uptime_s = (uint64_t)up;
	}
	if (join_path(path, sizeof(path), s->cfg.proc_root, "loadavg") &&
	    read_file_nofollow(path, buf, sizeof(buf)) > 0) {
		double l0 = 0.0, l1 = 0.0, l2 = 0.0;

		if (sscanf(buf, "%lf %lf %lf", &l0, &l1, &l2) == 3) {
			s->sys.load[0] = l0;
			s->sys.load[1] = l1;
			s->sys.load[2] = l2;
		}
	}
}

static void parse_meminfo_line(struct sys_metrics *sys, const char *line)
{
	uint64_t val = 0;

	if (sscanf(line, "MemTotal: %llu", (unsigned long long *)&val) == 1)
		sys->mem_total_kb = val;
	else if (sscanf(line, "MemAvailable: %llu", (unsigned long long *)&val) == 1)
		sys->mem_avail_kb = val;
	else if (sscanf(line, "MemFree: %llu", (unsigned long long *)&val) == 1)
		sys->mem_free_kb = val;
	else if (sscanf(line, "Cached: %llu", (unsigned long long *)&val) == 1)
		sys->mem_cached_kb = val;
	else if (sscanf(line, "Buffers: %llu", (unsigned long long *)&val) == 1)
		sys->mem_buffers_kb = val;
}

static void parse_proc_meminfo(struct tempd_state *s)
{
	char path[TEMPD_PATH_MAX];
	char buf[TEMPD_FILE_BUF];
	const char *p = buf;

	if (!join_path(path, sizeof(path), s->cfg.proc_root, "meminfo"))
		return;
	if (read_file_nofollow(path, buf, sizeof(buf)) <= 0)
		return;
	while (*p) {
		char line[LINE_BUF_CAP];
		size_t n = 0;

		while (p[n] && p[n] != '\n' && n + 1U < sizeof(line)) {
			line[n] = p[n];
			n++;
		}
		line[n] = '\0';
		parse_meminfo_line(&s->sys, line);
		p += n;
		if (*p == '\n')
			p++;
	}
}

static void read_one_net_stat(const char *dir, const char *name, uint64_t *out)
{
	char path[TEMPD_PATH_MAX];

	*out = 0;
	if (snprintf(path, sizeof(path), "%s/statistics/%s", dir, name) < (int)sizeof(path))
		(void)read_u64_file(path, out);
}

static void poll_net_stats(struct tempd_state *s)
{
	char root[TEMPD_PATH_MAX];
	struct name_list ifaces;
	size_t i;

	s->net_count = 0;
	if (snprintf(root, sizeof(root), "%s/class/net", s->cfg.sys_root) >= (int)sizeof(root))
		return;
	collect_dir_names(root, NULL, &ifaces);
	for (i = 0; i < ifaces.count && s->net_count < TEMPD_MAX_NET; i++) {
		char idir[TEMPD_PATH_MAX];
		char cpath[TEMPD_PATH_MAX];
		int32_t carrier = 0;
		struct net_stat *ns;

		if (strcmp(ifaces.items[i], "lo") == 0)
			continue;
		if (!join_path(idir, sizeof(idir), root, ifaces.items[i]))
			continue;
		ns = &s->net[s->net_count];
		memset(ns, 0, sizeof(*ns));
		snprintf(ns->iface, sizeof(ns->iface), "%s", ifaces.items[i]);
		read_one_net_stat(idir, "rx_bytes", &ns->rx_bytes);
		read_one_net_stat(idir, "tx_bytes", &ns->tx_bytes);
		read_one_net_stat(idir, "rx_packets", &ns->rx_pkts);
		read_one_net_stat(idir, "tx_packets", &ns->tx_pkts);
		read_one_net_stat(idir, "rx_errors", &ns->rx_err);
		read_one_net_stat(idir, "tx_errors", &ns->tx_err);
		read_one_net_stat(idir, "rx_dropped", &ns->rx_drop);
		read_one_net_stat(idir, "tx_dropped", &ns->tx_drop);
		if (join_path(cpath, sizeof(cpath), idir, "carrier") &&
		    read_i32_file(cpath, &carrier))
			ns->carrier = carrier ? 1 : 0;
		s->net_count++;
	}
}

static bool find_tok_u64(const char *buf, const char *key, uint64_t *out)
{
	const char *pos = strstr(buf, key);

	if (!pos)
		return false;
	return parse_u64_dec(pos + strlen(key), out);
}

static void parse_tx_safety_line(const char *buf, struct pon_safety *ps)
{
	const char *line = strstr(buf, "tx_safety:");
	long long tmc = 0;
	long long bma = 0;

	if (!line)
		return;
	memset(ps, 0, sizeof(*ps));
	if (sscanf(line,
		   "tx_safety: tripped=%u reason=%63s trips=%u max_temp_c=%d max_bias_ma=%u pulse_timeout_ms=%u temp_ok=%u temp_mc=%lld bias_ok=%u bias_ma=%lld",
		   &ps->tripped, ps->reason, &ps->trips, &ps->max_temp_c,
		   &ps->max_bias_ma, &ps->pulse_timeout_ms, &ps->temp_ok,
		   &tmc, &ps->bias_ok, &bma) == 10) {
		ps->temp_mc = (int64_t)tmc;
		ps->bias_ma = (int64_t)bma;
		ps->valid = true;
	}
}

static void poll_tok_u64(const char *buf, const char *key, bool *has, uint64_t *out)
{
	uint64_t v = 0;

	if (!*has && find_tok_u64(buf, key, &v)) {
		*has = true;
		*out = v;
	}
}

static void poll_pon_file(struct pon_extra *pon, const char *fpath)
{
	char buf[TEMPD_FILE_BUF];

	if (read_file_nofollow(fpath, buf, sizeof(buf)) <= 0)
		return;
	if (!pon->safety.valid)
		parse_tx_safety_line(buf, &pon->safety);
	poll_tok_u64(buf, "fec_corr=", &pon->has_fec_corr, &pon->fec_corr);
	poll_tok_u64(buf, "fec_uncorr=", &pon->has_fec_uncorr, &pon->fec_uncorr);
	poll_tok_u64(buf, "crc8=", &pon->has_crc8, &pon->crc8);
	poll_tok_u64(buf, "pbo_cnt=", &pon->has_pbo_cnt, &pon->pbo_cnt);
}

static void poll_pon_debugfs(struct tempd_state *s)
{
	static const char *const FILES[3] = { "status", "epon_status", "pbo" };
	char pdir[TEMPD_PATH_MAX];
	size_t i;

	if (!s->pon.present)
		return;
	memset(&s->pon, 0, sizeof(s->pon));
	s->pon.present = true;
	if (!join_path(pdir, sizeof(pdir), s->cfg.dbg_root, "rtl9603d-pon"))
		return;
	for (i = 0; i < 3U; i++) {
		char fpath[TEMPD_PATH_MAX];

		if (join_path(fpath, sizeof(fpath), pdir, FILES[i]))
			poll_pon_file(&s->pon, fpath);
	}
}

void sample_all(struct tempd_state *s, uint32_t mono_s, uint32_t wall_s)
{
	uint32_t i;

	ring_push_tick_ts(s, mono_s, wall_s);
	for (i = 0; i < s->sensor_count; i++) {
		struct sensor_meta *m = &s->sensors[i];
		int32_t val = 0;
		bool ok;

		if (m->group == GRP_HWMON)
			poll_hwmon_meta(m);
		if (m->group == GRP_DEBUGFS)
			ok = read_dbg_value(m, &val);
		else
			ok = read_i32_file(m->source, &val);
		m->read_ok = ok;
		m->value = ok ? val : TEMPD_SAMPLE_MISS;
		m->status = eval_sensor_status(m);
		ring_push(&s->rings[i], m->value, mono_s, wall_s);
	}
	mark_uninit_chips(s);
	parse_proc_stat(s);
	parse_proc_scalars(s);
	parse_proc_meminfo(s);
	poll_net_stats(s);
	poll_pon_debugfs(s);
}
