/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include "tempd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

const char *kind_to_str(enum sensor_kind k)
{
	static const char *const MAP[] = {
		"temp", "volt", "curr", "power", "fan", "pwm", "raw_therm", "counter"
	};

	if ((unsigned int)k >= sizeof(MAP) / sizeof(MAP[0]))
		return "counter";
	return MAP[k];
}

const char *unit_to_str(enum sensor_unit u)
{
	static const char *const MAP[] = {
		"mC", "mV", "mA", "uW", "RPM", "raw", "count"
	};

	if ((unsigned int)u >= sizeof(MAP) / sizeof(MAP[0]))
		return "count";
	return MAP[u];
}

const char *status_to_str(enum sensor_status st)
{
	static const char *const MAP[] = {
		"ok", "warn", "crit", "uninit", "error", "unsupported"
	};

	if ((unsigned int)st >= sizeof(MAP) / sizeof(MAP[0]))
		return "error";
	return MAP[st];
}

const char *group_to_str(enum sensor_group g)
{
	static const char *const MAP[] = { "hwmon", "thermal", "debugfs" };

	if ((unsigned int)g >= sizeof(MAP) / sizeof(MAP[0]))
		return "hwmon";
	return MAP[g];
}

static void jbuf_init(struct jbuf *jb, char *buf, size_t cap)
{
	jb->buf = buf;
	jb->cap = cap;
	jb->len = 0;
	jb->truncated = false;
	if (cap > 0U)
		buf[0] = '\0';
}

static void jbuf_raw(struct jbuf *jb, const char *s, size_t n)
{
	if (jb->truncated || jb->cap == 0U)
		return;
	if (jb->len + n >= jb->cap) {
		jb->truncated = true;
		return;
	}
	memcpy(jb->buf + jb->len, s, n);
	jb->len += n;
	jb->buf[jb->len] = '\0';
}

static void jbuf_lit(struct jbuf *jb, const char *s)
{
	jbuf_raw(jb, s, strlen(s));
}

static void jbuf_fmt(struct jbuf *jb, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (jb->truncated || jb->len >= jb->cap)
		return;
	va_start(ap, fmt);
	n = vsnprintf(jb->buf + jb->len, jb->cap - jb->len, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= jb->cap - jb->len) {
		jb->truncated = true;
		return;
	}
	jb->len += (size_t)n;
}

static void jbuf_str(struct jbuf *jb, const char *s)
{
	const unsigned char *p = (const unsigned char *)(s ? s : "");

	jbuf_raw(jb, "\"", 1U);
	while (*p && !jb->truncated) {
		unsigned char c = *p++;

		if (c == '"' || c == '\\') {
			const char esc[2] = { '\\', (char)c };
			jbuf_raw(jb, esc, 2U);
		} else if (c == '\n') {
			jbuf_raw(jb, "\\n", 2U);
		} else if (c == '\r') {
			jbuf_raw(jb, "\\r", 2U);
		} else if (c == '\t') {
			jbuf_raw(jb, "\\t", 2U);
		} else if (c < 0x20U) {
			jbuf_fmt(jb, "\\u%04x", (unsigned int)c);
		} else {
			char ch = (char)c;
			jbuf_raw(jb, &ch, 1U);
		}
	}
	jbuf_raw(jb, "\"", 1U);
}

static void jbuf_opt_i32(struct jbuf *jb, const struct opt_i32 *v)
{
	if (v && v->present)
		jbuf_fmt(jb, "%d", v->val);
	else
		jbuf_lit(jb, "null");
}

static void jbuf_opt_u64(struct jbuf *jb, bool present, uint64_t v)
{
	if (present)
		jbuf_fmt(jb, "%llu", (unsigned long long)v);
	else
		jbuf_lit(jb, "null");
}

static void format_sensor_stats(struct jbuf *jb, const struct sensor_ring *r)
{
	int32_t mn = 0, mx = 0, avg = 0;
	uint32_t valid = 0;

	if (ring_stats(r, &mn, &mx, &avg, &valid)) {
		jbuf_fmt(jb, "\"min\":%d,\"max\":%d,\"avg\":%d,\"samples\":%u,",
			 mn, mx, avg, valid);
	} else {
		jbuf_fmt(jb, "\"min\":null,\"max\":null,\"avg\":null,\"samples\":%u,", valid);
	}
}

static void format_one_sensor(struct jbuf *jb, const struct sensor_meta *m,
			      const struct sensor_ring *r)
{
	jbuf_lit(jb, "{\"id\":");
	jbuf_str(jb, m->id);
	jbuf_lit(jb, ",\"group\":");
	jbuf_str(jb, group_to_str(m->group));
	jbuf_lit(jb, ",\"chip\":");
	jbuf_str(jb, m->chip);
	jbuf_lit(jb, ",\"label\":");
	jbuf_str(jb, m->label);
	jbuf_lit(jb, ",\"kind\":");
	jbuf_str(jb, kind_to_str(m->kind));
	jbuf_lit(jb, ",\"unit\":");
	jbuf_str(jb, unit_to_str(m->unit));
	jbuf_fmt(jb, ",\"calibrated\":%s,\"raw\":%s,\"value\":",
		 m->calibrated ? "true" : "false", m->raw ? "true" : "false");
	if (m->read_ok)
		jbuf_fmt(jb, "%d,", m->value);
	else
		jbuf_lit(jb, "null,");
	format_sensor_stats(jb, r);
	jbuf_lit(jb, "\"limit_min\":");
	jbuf_opt_i32(jb, &m->limit_min);
	jbuf_lit(jb, ",\"limit_max\":");
	jbuf_opt_i32(jb, &m->limit_max);
	jbuf_lit(jb, ",\"limit_crit\":");
	jbuf_opt_i32(jb, &m->limit_crit);
	jbuf_lit(jb, ",\"limit_lcrit\":");
	jbuf_opt_i32(jb, &m->limit_lcrit);
	jbuf_lit(jb, ",\"status\":");
	jbuf_str(jb, status_to_str(m->status));
	jbuf_lit(jb, ",\"source\":");
	jbuf_str(jb, m->source);
	jbuf_lit(jb, "}");
}

static void format_pon_safety(struct jbuf *jb, const struct pon_safety *ps)
{
	if (!ps->valid) {
		jbuf_lit(jb, "null");
		return;
	}
	jbuf_fmt(jb, "{\"tripped\":%u,\"reason\":", ps->tripped);
	jbuf_str(jb, ps->reason);
	jbuf_fmt(jb, ",\"trips\":%u,\"max_temp_c\":%d,\"max_bias_ma\":%u,"
		 "\"pulse_timeout_ms\":%u,\"temp_ok\":%u,\"temp_mc\":%lld,"
		 "\"bias_ok\":%u,\"bias_ma\":%lld}",
		 ps->trips, ps->max_temp_c, ps->max_bias_ma,
		 ps->pulse_timeout_ms, ps->temp_ok, (long long)ps->temp_mc,
		 ps->bias_ok, (long long)ps->bias_ma);
}

static void format_extra(struct jbuf *jb, const struct pon_extra *pon)
{
	jbuf_lit(jb, "\"extra\":{\"pon_safety\":");
	format_pon_safety(jb, &pon->safety);
	jbuf_lit(jb, ",\"pon\":");
	if (!pon->present) {
		jbuf_lit(jb, "null}");
		return;
	}
	jbuf_lit(jb, "{\"tx_safety\":");
	format_pon_safety(jb, &pon->safety);
	jbuf_lit(jb, ",\"fec_corr\":");
	jbuf_opt_u64(jb, pon->has_fec_corr, pon->fec_corr);
	jbuf_lit(jb, ",\"fec_uncorr\":");
	jbuf_opt_u64(jb, pon->has_fec_uncorr, pon->fec_uncorr);
	jbuf_lit(jb, ",\"crc8\":");
	jbuf_opt_u64(jb, pon->has_crc8, pon->crc8);
	jbuf_lit(jb, ",\"pbo_cnt\":");
	jbuf_opt_u64(jb, pon->has_pbo_cnt, pon->pbo_cnt);
	jbuf_lit(jb, "}}");
}

static void format_net_array(struct jbuf *jb, const struct tempd_state *s)
{
	uint32_t i;

	jbuf_lit(jb, "\"net\":[");
	for (i = 0; i < s->net_count; i++) {
		const struct net_stat *ns = &s->net[i];

		if (i > 0U)
			jbuf_lit(jb, ",");
		jbuf_lit(jb, "{\"iface\":");
		jbuf_str(jb, ns->iface);
		jbuf_fmt(jb, ",\"rx_bytes\":%llu,\"tx_bytes\":%llu,"
			 "\"rx_pkts\":%llu,\"tx_pkts\":%llu,"
			 "\"rx_err\":%llu,\"tx_err\":%llu,"
			 "\"rx_drop\":%llu,\"tx_drop\":%llu,\"carrier\":%d}",
			 (unsigned long long)ns->rx_bytes,
			 (unsigned long long)ns->tx_bytes,
			 (unsigned long long)ns->rx_pkts,
			 (unsigned long long)ns->tx_pkts,
			 (unsigned long long)ns->rx_err,
			 (unsigned long long)ns->tx_err,
			 (unsigned long long)ns->rx_drop,
			 (unsigned long long)ns->tx_drop, ns->carrier);
	}
	jbuf_lit(jb, "],");
}

static void format_status_fields(struct jbuf *jb, const struct tempd_state *s)
{
	uint32_t i;

	jbuf_fmt(jb, "\"schema\":%u,\"ts\":%u,\"interval_sec\":%u,"
		 "\"history_samples\":%u,\"ram_bytes\":%zu,\"uptime_s\":%llu,"
		 "\"load\":[%.2f,%.2f,%.2f],\"cpu_pct\":%.1f,"
		 "\"mem\":{\"total_kb\":%llu,\"avail_kb\":%llu,\"free_kb\":%llu,"
		 "\"cached_kb\":%llu,\"buffers_kb\":%llu},\"sensors\":[",
		 TEMPD_SCHEMA_VER, s->last_wall_s, s->cfg.interval_sec,
		 s->cfg.history_samples, ring_total_ram_bytes(s),
		 (unsigned long long)s->sys.uptime_s,
		 s->sys.load[0], s->sys.load[1], s->sys.load[2], s->sys.cpu_pct,
		 (unsigned long long)s->sys.mem_total_kb,
		 (unsigned long long)s->sys.mem_avail_kb,
		 (unsigned long long)s->sys.mem_free_kb,
		 (unsigned long long)s->sys.mem_cached_kb,
		 (unsigned long long)s->sys.mem_buffers_kb);
	for (i = 0; i < s->sensor_count; i++) {
		if (i > 0U)
			jbuf_lit(jb, ",");
		format_one_sensor(jb, &s->sensors[i], &s->rings[i]);
	}
	jbuf_lit(jb, "],");
	format_net_array(jb, s);
	format_extra(jb, &s->pon);
}

static void format_points(struct jbuf *jb, const struct tempd_state *s,
			  const struct sensor_ring *r, uint32_t limit)
{
	uint32_t total = ring_validate(r) ? r->hdr->count : 0U;
	uint32_t start = (limit < total) ? (total - limit) : 0U;
	uint32_t i;

	jbuf_lit(jb, "[");
	for (i = start; i < total; i++) {
		uint32_t ts = ring_get_tick_wall(s, total, i, s->cfg.interval_sec);
		int32_t v = ring_get_oldest(r, i);

		if (i > start)
			jbuf_lit(jb, ",");
		if (v == TEMPD_SAMPLE_MISS)
			jbuf_fmt(jb, "[%u,null]", ts);
		else
			jbuf_fmt(jb, "[%u,%d]", ts, v);
	}
	jbuf_lit(jb, "]");
}

static int find_sensor_idx(const struct tempd_state *s, const char *id)
{
	uint32_t i;

	for (i = 0; i < s->sensor_count; i++) {
		if (strcmp(s->sensors[i].id, id) == 0)
			return (int)i;
	}
	return -1;
}

static void format_history_json(struct jbuf *jb, const struct tempd_state *s,
				int idx, uint32_t limit)
{
	const struct sensor_meta *m = &s->sensors[idx];
	const struct sensor_ring *r = &s->rings[idx];
	int32_t mn = 0, mx = 0, avg = 0;
	uint32_t valid = 0;

	jbuf_fmt(jb, "{\"schema\":%u,\"id\":", TEMPD_SCHEMA_VER);
	jbuf_str(jb, m->id);
	jbuf_lit(jb, ",\"unit\":");
	jbuf_str(jb, unit_to_str(m->unit));
	jbuf_fmt(jb, ",\"interval_sec\":%u,", s->cfg.interval_sec);
	if (ring_stats(r, &mn, &mx, &avg, &valid))
		jbuf_fmt(jb, "\"min\":%d,\"max\":%d,\"avg\":%d,\"points\":", mn, mx, avg);
	else
		jbuf_lit(jb, "\"min\":null,\"max\":null,\"avg\":null,\"points\":");
	format_points(jb, s, r, limit);
	jbuf_lit(jb, "}\n");
}

static void format_export_json(struct jbuf *jb, const struct tempd_state *s)
{
	uint32_t i;

	jbuf_lit(jb, "{");
	format_status_fields(jb, s);
	jbuf_lit(jb, ",\"history\":{");
	for (i = 0; i < s->sensor_count; i++) {
		if (i > 0U)
			jbuf_lit(jb, ",");
		jbuf_str(jb, s->sensors[i].id);
		jbuf_lit(jb, ":");
		format_points(jb, s, &s->rings[i], s->cfg.history_samples);
	}
	jbuf_lit(jb, "}}\n");
}

static bool is_json_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static const char *skip_json_ws(const char *p, const char *end)
{
	while (p < end && is_json_ws(*p))
		p++;
	return p;
}

static const char *skip_json_str(const char *p, const char *end)
{
	if (p >= end || *p != '"')
		return NULL;
	p++;
	while (p < end) {
		if (*p == '\\') {
			p++;
			if (p >= end)
				return NULL;
		} else if (*p == '"') {
			return p + 1;
		}
		p++;
	}
	return NULL;
}

static const char *match_top_key(const char *p, const char *end,
				 const char *key, size_t klen)
{
	const char *after = skip_json_str(p, end);

	if (!after)
		return NULL;
	if ((size_t)(after - p) != klen + 2U || memcmp(p + 1, key, klen) != 0)
		return NULL;
	after = skip_json_ws(after, end);
	if (after >= end || *after != ':')
		return NULL;
	return skip_json_ws(after + 1, end);
}

static const char *find_json_key(const char *json, size_t len, const char *key)
{
	const char *p = json;
	const char *end = json + len;
	size_t klen = strlen(key);
	int depth = 0;

	while (p < end) {
		if (*p == '{' || *p == '[') {
			depth++;
			p++;
		} else if (*p == '}' || *p == ']') {
			depth--;
			p++;
		} else if (*p == '"') {
			const char *val = (depth == 1) ? match_top_key(p, end, key, klen) : NULL;

			if (val)
				return val;
			p = skip_json_str(p, end);
			if (!p)
				return NULL;
		} else {
			p++;
		}
	}
	return NULL;
}

static bool copy_json_str_char(const char **pp, const char *end, char *dst)
{
	const char *p = *pp;

	if (*p == '\\') {
		p++;
		if (p >= end)
			return false;
	}
	*dst = *p;
	*pp = p + 1;
	return true;
}

static bool decode_json_str_body(const char *p, const char *end,
				 char *out, size_t cap)
{
	size_t n = 0;

	while (p < end && *p != '"') {
		if (n + 1U >= cap || !copy_json_str_char(&p, end, &out[n++]))
			return false;
	}
	if (p >= end || *p != '"')
		return false;
	out[n] = '\0';
	return true;
}

static bool json_get_str(const char *json, size_t len, const char *key,
			 char *out, size_t cap)
{
	const char *p = find_json_key(json, len, key);
	const char *end = json + len;

	if (!p || p >= end || *p != '"' || cap < 2U)
		return false;
	return decode_json_str_body(p + 1, end, out, cap);
}

static bool json_get_i64(const char *json, size_t len, const char *key,
			 bool *found, int64_t *out)
{
	const char *p = find_json_key(json, len, key);
	char *endp = NULL;
	long long v;

	*found = false;
	if (!p)
		return true;
	*found = true;
	errno = 0;
	v = strtoll(p, &endp, 10);
	if (errno != 0 || endp == p)
		return false;
	*out = (int64_t)v;
	return true;
}

static size_t emit_err(char *out, size_t out_cap, const char *msg)
{
	struct jbuf jb;

	jbuf_init(&jb, out, out_cap);
	jbuf_lit(&jb, "{\"ok\":false,\"error\":");
	jbuf_str(&jb, msg);
	jbuf_lit(&jb, "}\n");
	return jb.truncated ? 0U : jb.len;
}

static size_t trim_json_span(const char *s, size_t len, size_t *start_out)
{
	size_t a = 0;
	size_t b = len;

	while (a < b && is_json_ws(s[a]))
		a++;
	while (b > a) {
		if (!is_json_ws(s[b - 1U]))
			break;
		b--;
	}
	*start_out = a;
	return b - a;
}

static bool looks_like_json_obj(const char *s, size_t len, char *clean, size_t cap)
{
	size_t a = 0;
	size_t span = trim_json_span(s, len, &a);

	if (span < 2U || span >= cap)
		return false;
	if (s[a] != '{' || s[a + span - 1U] != '}')
		return false;
	memcpy(clean, s + a, span);
	clean[span] = '\0';
	return true;
}

static size_t handle_history_cmd(const struct tempd_state *s, const char *json,
				 size_t jlen, char *out, size_t out_cap)
{
	char id[TEMPD_STR_MED];
	bool has_lim = false;
	int64_t lim = 0;
	uint32_t eff_lim;
	struct jbuf jb;
	int idx;

	if (!json_get_str(json, jlen, "id", id, sizeof(id)))
		return emit_err(out, out_cap, "missing id");
	idx = find_sensor_idx(s, id);
	if (idx < 0)
		return emit_err(out, out_cap, "sensor not found");
	if (!json_get_i64(json, jlen, "limit", &has_lim, &lim) || (has_lim && lim < 0))
		return emit_err(out, out_cap, "invalid limit");
	eff_lim = has_lim ? (uint32_t)(lim > (int64_t)s->cfg.history_samples ?
				       (int64_t)s->cfg.history_samples : lim)
			  : s->cfg.history_samples;
	jbuf_init(&jb, out, out_cap);
	format_history_json(&jb, s, idx, eff_lim);
	return jb.truncated ? emit_err(out, out_cap, "response overflow") : jb.len;
}

static size_t handle_status_cmd(const struct tempd_state *s, char *out, size_t out_cap)
{
	struct jbuf jb;

	jbuf_init(&jb, out, out_cap);
	jbuf_lit(&jb, "{");
	format_status_fields(&jb, s);
	jbuf_lit(&jb, "}\n");
	return jb.truncated ? emit_err(out, out_cap, "response overflow") : jb.len;
}

static size_t handle_export_cmd(const struct tempd_state *s, const char *json,
				size_t jlen, char *out, size_t out_cap)
{
	char fmt[TEMPD_STR_SHORT];
	struct jbuf jb;

	if (json_get_str(json, jlen, "fmt", fmt, sizeof(fmt)) &&
	    strcmp(fmt, "json") != 0)
		return emit_err(out, out_cap, "unsupported fmt");
	jbuf_init(&jb, out, out_cap);
	format_export_json(&jb, s);
	return jb.truncated ? emit_err(out, out_cap, "response overflow") : jb.len;
}

size_t ipc_dispatch_request(struct tempd_state *s, const char *req, size_t req_len,
			    char *out, size_t out_cap)
{
	char clean[TEMPD_REQ_CAP];
	char cmd[TEMPD_STR_SHORT];
	size_t clen;

	if (!looks_like_json_obj(req, req_len, clean, sizeof(clean)))
		return emit_err(out, out_cap, "malformed json");
	clen = strlen(clean);
	if (!json_get_str(clean, clen, "cmd", cmd, sizeof(cmd)))
		return emit_err(out, out_cap, "missing cmd");
	if (strcmp(cmd, "status") == 0)
		return handle_status_cmd(s, out, out_cap);
	if (strcmp(cmd, "history") == 0)
		return handle_history_cmd(s, clean, clen, out, out_cap);
	if (strcmp(cmd, "export") == 0)
		return handle_export_cmd(s, clean, clen, out, out_cap);
	if (strcmp(cmd, "reset_stats") == 0) {
		struct jbuf jb;

		ring_state_reset_all(s);
		jbuf_init(&jb, out, out_cap);
		jbuf_fmt(&jb, "{\"schema\":%u,\"ok\":true,\"reset\":true}\n", TEMPD_SCHEMA_VER);
		return jb.len;
	}
	return emit_err(out, out_cap, "unknown cmd");
}

static void set_nonblock_cloexec(int fd)
{
	int fl = fcntl(fd, F_GETFL, 0);

	if (fl >= 0)
		(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void client_reset(struct ipc_client *c)
{
	if (c->fd >= 0)
		close(c->fd);
	free(c->out);
	memset(c, 0, sizeof(*c));
	c->fd = -1;
}

bool ipc_init(struct tempd_state *s)
{
	struct sockaddr_un sa;
	size_t i;

	for (i = 0; i < TEMPD_MAX_CLIENTS; i++)
		s->clients[i].fd = -1;
	(void)unlink(s->cfg.sock_path);
	s->sock_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (s->sock_fd < 0)
		return false;
	set_nonblock_cloexec(s->sock_fd);
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", s->cfg.sock_path);
	if (bind(s->sock_fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
	    listen(s->sock_fd, TEMPD_LISTEN_BACKLOG) != 0) {
		close(s->sock_fd);
		s->sock_fd = -1;
		return false;
	}
	(void)chmod(s->cfg.sock_path, TEMPD_SOCK_MODE);
	return true;
}

void ipc_close(struct tempd_state *s)
{
	size_t i;

	for (i = 0; i < TEMPD_MAX_CLIENTS; i++)
		client_reset(&s->clients[i]);
	if (s->sock_fd >= 0) {
		close(s->sock_fd);
		s->sock_fd = -1;
	}
	(void)unlink(s->cfg.sock_path);
}

void ipc_accept_client(struct tempd_state *s, uint64_t now_ms)
{
	int fd = accept(s->sock_fd, NULL, NULL);
	size_t i;

	if (fd < 0)
		return;
	set_nonblock_cloexec(fd);
	for (i = 0; i < TEMPD_MAX_CLIENTS; i++) {
		if (s->clients[i].fd < 0) {
			s->clients[i].fd = fd;
			s->clients[i].req_len = 0;
			s->clients[i].sending = false;
			s->clients[i].deadline_ms = now_ms + TEMPD_CLIENT_TIMEOUT_MS;
			return;
		}
	}
	close(fd);
}

static size_t resp_cap_for_req(const char *req)
{
	return strstr(req, "\"export\"") ? TEMPD_EXPORT_CAP : TEMPD_RESP_CAP;
}

void ipc_client_write(struct tempd_state *s, int idx)
{
	struct ipc_client *c = &s->clients[idx];

	while (c->out_off < c->out_len) {
		ssize_t n = write(c->fd, c->out + c->out_off, c->out_len - c->out_off);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return;
		if (n <= 0) {
			client_reset(c);
			return;
		}
		c->out_off += (size_t)n;
	}
	client_reset(c);
}

static void prepare_client_reply(struct tempd_state *s, int idx)
{
	struct ipc_client *c = &s->clients[idx];
	const char *nl = memchr(c->req, '\n', c->req_len);
	size_t rlen = nl ? (size_t)(nl - c->req) : c->req_len;
	size_t cap = resp_cap_for_req(c->req);

	c->out = malloc(cap);
	if (!c->out) {
		client_reset(c);
		return;
	}
	c->out_len = ipc_dispatch_request(s, c->req, rlen, c->out, cap);
	c->out_off = 0;
	c->sending = true;
	ipc_client_write(s, idx);
}

void ipc_client_read(struct tempd_state *s, int idx, uint64_t now_ms)
{
	struct ipc_client *c = &s->clients[idx];
	ssize_t n;

	if (c->fd < 0 || c->sending)
		return;
	n = read(c->fd, c->req + c->req_len, TEMPD_REQ_CAP - 1U - c->req_len);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n <= 0) {
		client_reset(c);
		return;
	}
	c->req_len += (size_t)n;
	c->req[c->req_len] = '\0';
	c->deadline_ms = now_ms + TEMPD_CLIENT_TIMEOUT_MS;
	if (memchr(c->req, '\n', c->req_len) || c->req_len + 1U >= TEMPD_REQ_CAP)
		prepare_client_reply(s, idx);
}

void ipc_expire_clients(struct tempd_state *s, uint64_t now_ms)
{
	size_t i;

	for (i = 0; i < TEMPD_MAX_CLIENTS; i++) {
		if (s->clients[i].fd >= 0 && now_ms >= s->clients[i].deadline_ms)
			client_reset(&s->clients[i]);
	}
}
