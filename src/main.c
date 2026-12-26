/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE

#include "tempd.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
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
}

static bool copy_path(char *path, size_t cap, const char *arg)
{
	size_t len = strlen(arg);

	if (len == 0 || len >= cap)
		return false;
	memcpy(path, arg, len + 1);
	return true;
}

static bool apply_opt(struct tempd_cfg *cfg, int opt, const char *arg)
{
	switch (opt) {
	case 's':
		return copy_path(cfg->sock_path, sizeof(cfg->sock_path), arg);
	case 'S':
		return copy_path(cfg->sys_root, sizeof(cfg->sys_root), arg);
	case 'P':
		return copy_path(cfg->proc_root, sizeof(cfg->proc_root), arg);
	case 'D':
		return copy_path(cfg->dbg_root, sizeof(cfg->dbg_root), arg);
	case 'o':
		cfg->oneshot = true;
		return true;
	case 'd':
	case 'v':
		cfg->verbose = true;
		return true;
	case 'q':
		cfg->verbose = false;
		return true;
	default:
		return false;
	}
}

static int parse_args(struct tempd_cfg *cfg, int argc, char **argv)
{
	int opt;

	cfg_defaults(cfg);
	while ((opt = getopt(argc, argv, "s:S:P:D:odvqh")) != -1) {
		if (opt == 'h') {
			fprintf(stderr, "Usage: %s [-s sock] "
				"[-S sys] [-P proc] [-D dbg] [-o] [-v|-d|-q]\n", argv[0]);
			return 1;
		}
		if (!apply_opt(cfg, opt, optarg)) {
			fprintf(stderr, "tempd: invalid option -%c\n", opt);
			return -1;
		}
	}
	return 0;
}

static int run_oneshot(const struct tempd_cfg *cfg)
{
	static const char req[] = "{\"cmd\":\"status\"}";
	char *buf = malloc(TEMPD_RESP_CAP);
	size_t n;

	if (!buf)
		return 1;
	n = ipc_dispatch_request(cfg, req, sizeof(req) - 1U, buf, TEMPD_RESP_CAP);
	if (n > 0U)
		(void)fwrite(buf, 1U, n, stdout);
	free(buf);
	return n > 0U ? 0 : 1;
}

static uint64_t mono_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * TEMPD_MS_PER_SEC +
	       (uint64_t)ts.tv_nsec / TEMPD_NS_PER_MS;
}

/* With no pending clients ppoll sleeps until a connection or stop signal. */
static int wait_for_io(const struct tempd_state *s, struct pollfd *fds,
		       const sigset_t *mask)
{
	uint64_t deadline = UINT64_MAX;
	struct timespec timeout;
	size_t i;

	fds[0].fd = s->sock_fd;
	fds[0].events = POLLIN;
	for (i = 0; i < TEMPD_MAX_CLIENTS; i++) {
		const struct ipc_client *c = &s->clients[i];

		fds[i + 1].fd = c->fd;
		fds[i + 1].events = c->sending ? POLLOUT : POLLIN;
		if (c->fd >= 0 && c->deadline_ms < deadline)
			deadline = c->deadline_ms;
	}
	if (deadline == UINT64_MAX)
		return ppoll(fds, 1, NULL, mask);

	uint64_t now = mono_ms();
	uint64_t ms = deadline > now ? deadline - now : 0;

	timeout.tv_sec = ms / TEMPD_MS_PER_SEC;
	timeout.tv_nsec = (ms % TEMPD_MS_PER_SEC) * TEMPD_NS_PER_MS;
	return ppoll(fds, 1 + TEMPD_MAX_CLIENTS, &timeout, mask);
}

static void dispatch_io(struct tempd_state *s, const struct pollfd *fds)
{
	uint64_t now = mono_ms();
	unsigned int i;

	ipc_expire_clients(s, now);
	for (i = 0; i < TEMPD_MAX_CLIENTS; i++) {
		if (s->clients[i].fd < 0 || !fds[i + 1].revents)
			continue;
		if (s->clients[i].sending)
			ipc_client_write(s, i);
		else
			ipc_client_read(s, i, now);
	}
	if (fds[0].revents & POLLIN)
		ipc_accept_client(s, mono_ms());
}

static int run_event_loop(struct tempd_state *s)
{
	sigset_t stop, original;

	sigemptyset(&stop);
	sigaddset(&stop, SIGTERM);
	sigaddset(&stop, SIGINT);
	if (sigprocmask(SIG_BLOCK, &stop, &original) != 0)
		return 1;
	while (!g_stop) {
		struct pollfd fds[1 + TEMPD_MAX_CLIENTS];

		if (wait_for_io(s, fds, &original) < 0) {
			if (errno == EINTR)
				continue;
			return 1;
		}
		dispatch_io(s, fds);
	}
	return 0;
}

int main(int argc, char **argv)
{
	static struct tempd_state state;
	int rc;

	state.sock_fd = -1;
	rc = parse_args(&state.cfg, argc, argv);
	if (rc != 0)
		return rc > 0 ? 0 : 1;
	setup_signals();
	if (state.cfg.oneshot)
		return run_oneshot(&state.cfg);
	openlog("tempd", LOG_PID, LOG_DAEMON);
	if (!ipc_init(&state)) {
		syslog(LOG_ERR, "failed to bind %s: %s",
		       state.cfg.sock_path, strerror(errno));
		fprintf(stderr, "tempd: failed to bind %s: %s\n",
			state.cfg.sock_path, strerror(errno));
		closelog();
		return 1;
	}
	syslog(LOG_INFO, "started on %s (verbose=%d, history=disabled)",
	       state.cfg.sock_path, state.cfg.verbose ? 1 : 0);
	rc = run_event_loop(&state);
	syslog(LOG_INFO, "stopping (rc=%d)", rc);
	ipc_close(&state);
	closelog();
	return rc;
}
