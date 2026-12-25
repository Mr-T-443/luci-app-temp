/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include "tempd.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void setup_signals(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	(void)sigaction(SIGTERM, &sa, NULL);
	(void)sigaction(SIGINT, &sa, NULL);
	(void)signal(SIGPIPE, SIG_IGN);
}

static void cfg_defaults(struct tempd_cfg *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	snprintf(cfg->sock_path, sizeof(cfg->sock_path), "%s", TEMPD_DEF_SOCK);
	snprintf(cfg->sys_root, sizeof(cfg->sys_root), "%s", TEMPD_DEF_SYS_ROOT);
	snprintf(cfg->proc_root, sizeof(cfg->proc_root), "%s", TEMPD_DEF_PROC_ROOT);
	snprintf(cfg->dbg_root, sizeof(cfg->dbg_root), "%s", TEMPD_DEF_DBG_ROOT);
	cfg->interval_sec = TEMPD_DEF_INTERVAL_S;
	cfg->history_samples = TEMPD_DEF_SAMPLES;
}

static bool parse_u32_clamped(const char *s, uint32_t lo, uint32_t hi,
			      uint32_t *out)
{
	char *end = NULL;
	unsigned long v;

	errno = 0;
	v = strtoul(s, &end, 10);
	if (errno != 0 || end == s || *end != '\0')
		return false;
	if (v < lo)
		v = lo;
	if (v > hi)
		v = hi;
	*out = (uint32_t)v;
	return true;
}

static bool apply_opt(struct tempd_cfg *cfg, int opt, const char *arg)
{
	switch (opt) {
	case 's':
		snprintf(cfg->sock_path, sizeof(cfg->sock_path), "%s", arg);
		return cfg->sock_path[0] != '\0';
	case 'i':
		return parse_u32_clamped(arg, TEMPD_MIN_INTERVAL_S,
					 TEMPD_MAX_INTERVAL_S, &cfg->interval_sec);
	case 'H':
		return parse_u32_clamped(arg, 1U, TEMPD_MAX_SAMPLES,
					 &cfg->history_samples);
	case 'S':
		snprintf(cfg->sys_root, sizeof(cfg->sys_root), "%s", arg);
		return true;
	case 'P':
		snprintf(cfg->proc_root, sizeof(cfg->proc_root), "%s", arg);
		return true;
	case 'D':
		snprintf(cfg->dbg_root, sizeof(cfg->dbg_root), "%s", arg);
		return true;
	case 'o':
		cfg->oneshot = true;
		return true;
	case 'd':
		cfg->verbose = true;
		return true;
	default:
		return false;
	}
}

static int parse_args(struct tempd_cfg *cfg, int argc, char **argv)
{
	int opt;

	cfg_defaults(cfg);
	while ((opt = getopt(argc, argv, "s:i:H:S:P:D:odh")) != -1) {
		if (opt == 'h') {
			fprintf(stderr, "Usage: %s [-s sock] [-i sec] [-H samples] "
				"[-S sys] [-P proc] [-D dbg] [-o] [-d]\n", argv[0]);
			return 1;
		}
		if (!apply_opt(cfg, opt, optarg)) {
			fprintf(stderr, "tempd: invalid option -%c\n", opt);
			return -1;
		}
	}
	return 0;
}

static int run_oneshot(struct tempd_state *s)
{
	char *buf = malloc(TEMPD_RESP_CAP);
	size_t n;

	if (!buf)
		return 1;
	n = ipc_dispatch_request(s, "{\"cmd\":\"status\"}", 16U, buf, TEMPD_RESP_CAP);
	if (n > 0U)
		(void)fwrite(buf, 1U, n, stdout);
	free(buf);
	return n > 0U ? 0 : 1;
}

static int build_pollfds(const struct tempd_state *s, struct pollfd *pfds,
			 int *idx_map, uint64_t now_ms, uint64_t next_ms)
{
	int nfds = 0;
	int timeout_ms = TEMPD_POLL_SLICE_MS;
	uint64_t delta;
	size_t i;

	delta = (next_ms > now_ms) ? (next_ms - now_ms) : 0ULL;
	if (delta < (uint64_t)timeout_ms)
		timeout_ms = (int)delta;
	pfds[nfds].fd = s->sock_fd;
	pfds[nfds].events = POLLIN;
	idx_map[nfds] = -1;
	nfds++;
	for (i = 0; i < TEMPD_MAX_CLIENTS; i++) {
		if (s->clients[i].fd < 0)
			continue;
		pfds[nfds].fd = s->clients[i].fd;
		pfds[nfds].events = s->clients[i].sending ? POLLOUT : POLLIN;
		idx_map[nfds] = (int)i;
		nfds++;
	}
	(void)nfds;
	return timeout_ms;
}

static void dispatch_pollfds(struct tempd_state *s, const struct pollfd *pfds,
			     const int *idx_map, int nfds, uint64_t now_ms)
{
	int i;

	for (i = 0; i < nfds; i++) {
		if (pfds[i].revents == 0)
			continue;
		if (idx_map[i] < 0)
			ipc_accept_client(s, now_ms);
		else if (s->clients[idx_map[i]].sending)
			ipc_client_write(s, idx_map[i]);
		else
			ipc_client_read(s, idx_map[i], now_ms);
	}
}

static int run_event_loop(struct tempd_state *s)
{
	uint64_t interval_ms = (uint64_t)s->cfg.interval_sec * TEMPD_MS_PER_SEC;
	uint64_t next_ms = tempd_mono_ms() + interval_ms;

	while (!g_stop) {
		struct pollfd pfds[1 + TEMPD_MAX_CLIENTS];
		int idx_map[1 + TEMPD_MAX_CLIENTS];
		uint64_t now_ms = tempd_mono_ms();
		int nfds = 1;
		int timeout_ms;
		size_t i;

		timeout_ms = build_pollfds(s, pfds, idx_map, now_ms, next_ms);
		for (i = 0; i < TEMPD_MAX_CLIENTS; i++) {
			if (s->clients[i].fd >= 0)
				nfds++;
		}
		if (poll(pfds, (nfds_t)nfds, timeout_ms) < 0 && errno != EINTR)
			return 1;
		now_ms = tempd_mono_ms();
		dispatch_pollfds(s, pfds, idx_map, nfds, now_ms);
		ipc_expire_clients(s, now_ms);
		if (now_ms >= next_ms) {
			sample_all(s, (uint32_t)(now_ms / TEMPD_MS_PER_SEC), tempd_wall_s());
			next_ms = now_ms + interval_ms;
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	static struct tempd_state state;
	uint64_t now_ms;
	int rc;

	state.sock_fd = -1;
	rc = parse_args(&state.cfg, argc, argv);
	if (rc != 0)
		return rc > 0 ? 0 : 1;
	setup_signals();
	discover_all(&state);
	now_ms = tempd_mono_ms();
	sample_all(&state, (uint32_t)(now_ms / TEMPD_MS_PER_SEC), tempd_wall_s());
	if (state.cfg.oneshot) {
		rc = run_oneshot(&state);
		ring_state_free_all(&state);
		return rc;
	}
	if (!ipc_init(&state)) {
		fprintf(stderr, "tempd: failed to bind %s: %s\n",
			state.cfg.sock_path, strerror(errno));
		ring_state_free_all(&state);
		return 1;
	}
	if (state.cfg.verbose)
		fprintf(stderr, "tempd: %u sensors, sock=%s, interval=%us, history=%u\n",
			state.sensor_count, state.cfg.sock_path,
			state.cfg.interval_sec, state.cfg.history_samples);
	rc = run_event_loop(&state);
	ipc_close(&state);
	ring_state_free_all(&state);
	return rc;
}
