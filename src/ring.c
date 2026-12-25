/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include "tempd.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

_Static_assert(sizeof(struct ring_hdr) == 52U, "ring_hdr must stay compact (52 B)");

uint64_t tempd_mono_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * TEMPD_MS_PER_SEC +
	       (uint64_t)ts.tv_nsec / TEMPD_NS_PER_MS;
}

uint32_t tempd_wall_s(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
		return 0;
	return (uint32_t)ts.tv_sec;
}

uint32_t tempd_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		uint32_t bit;

		crc ^= data[i];
		for (bit = 0; bit < TEMPD_CRC32_BITS; bit++) {
			uint32_t mask = -(crc & 1U);

			crc = (crc >> 1U) ^ (TEMPD_CRC32_POLY & mask);
		}
	}
	return crc;
}

uint32_t tempd_crc32_fin(uint32_t crc)
{
	return crc ^ TEMPD_CRC32_INIT;
}

static uint32_t ring_compute_crc(const struct sensor_ring *r)
{
	uint32_t crc = TEMPD_CRC32_INIT;
	size_t hdr_bytes = offsetof(struct ring_hdr, crc32);
	size_t payload_bytes = (size_t)r->hdr->capacity * sizeof(int32_t);

	crc = tempd_crc32_update(crc, (const uint8_t *)r->hdr, hdr_bytes);
	crc = tempd_crc32_update(crc, (const uint8_t *)r->samples, payload_bytes);
	return tempd_crc32_fin(crc);
}

static bool ring_hdr_bounds_ok(const struct ring_hdr *h)
{
	if (h->magic != TEMPD_RING_MAGIC || h->version != TEMPD_RING_VERSION)
		return false;
	if (h->capacity == 0 || h->capacity > TEMPD_MAX_SAMPLES)
		return false;
	if (h->head >= h->capacity || h->count > h->capacity)
		return false;
	if (h->valid_count > h->count)
		return false;
	return true;
}

size_t ring_bytes_for_cap(uint32_t cap)
{
	if (cap == 0 || cap > TEMPD_MAX_SAMPLES)
		return 0;
	return sizeof(struct ring_hdr) + (size_t)cap * sizeof(int32_t);
}

void ring_reset(struct sensor_ring *r)
{
	uint32_t cap;
	uint32_t i;

	if (!r || !r->hdr || !r->samples)
		return;
	cap = r->hdr->capacity;
	if (cap == 0 || cap > TEMPD_MAX_SAMPLES)
		return;
	memset(r->hdr, 0, sizeof(*r->hdr));
	r->hdr->magic = TEMPD_RING_MAGIC;
	r->hdr->version = TEMPD_RING_VERSION;
	r->hdr->capacity = cap;
	r->hdr->min_val = INT32_MAX;
	r->hdr->max_val = INT32_MIN;
	for (i = 0; i < cap; i++)
		r->samples[i] = TEMPD_SAMPLE_MISS;
	r->hdr->crc32 = ring_compute_crc(r);
	r->corrupt = false;
}

bool ring_init(struct sensor_ring *r, uint32_t cap)
{
	size_t bytes = ring_bytes_for_cap(cap);
	uint8_t *mem;

	if (!r || bytes == 0)
		return false;
	mem = calloc(1U, bytes);
	if (!mem)
		return false;
	r->hdr = (struct ring_hdr *)mem;
	r->samples = (int32_t *)(mem + sizeof(struct ring_hdr));
	r->alloc_bytes = bytes;
	r->hdr->capacity = cap;
	ring_reset(r);
	return true;
}

void ring_free(struct sensor_ring *r)
{
	if (!r)
		return;
	free(r->hdr);
	r->hdr = NULL;
	r->samples = NULL;
	r->alloc_bytes = 0;
	r->corrupt = false;
}

bool ring_validate(const struct sensor_ring *r)
{
	if (!r || !r->hdr || !r->samples)
		return false;
	if (!ring_hdr_bounds_ok(r->hdr))
		return false;
	if (r->alloc_bytes < ring_bytes_for_cap(r->hdr->capacity))
		return false;
	return ring_compute_crc(r) == r->hdr->crc32;
}

static void ring_recompute_minmax(struct sensor_ring *r)
{
	struct ring_hdr *h = r->hdr;
	int32_t mn = INT32_MAX;
	int32_t mx = INT32_MIN;
	uint32_t i;

	for (i = 0; i < h->count; i++) {
		int32_t v = ring_get_oldest(r, i);

		if (v == TEMPD_SAMPLE_MISS)
			continue;
		if (v < mn)
			mn = v;
		if (v > mx)
			mx = v;
	}
	h->min_val = mn;
	h->max_val = mx;
}

static void ring_evict_slot(struct sensor_ring *r, int32_t old_val, bool *need_rescan)
{
	struct ring_hdr *h = r->hdr;

	if (old_val == TEMPD_SAMPLE_MISS)
		return;
	h->sum -= (int64_t)old_val;
	if (h->valid_count > 0)
		h->valid_count--;
	if (old_val == h->min_val || old_val == h->max_val)
		*need_rescan = true;
}

void ring_push(struct sensor_ring *r, int32_t val, uint32_t mono_s, uint32_t wall_s)
{
	struct ring_hdr *h;
	bool need_rescan = false;

	if (!ring_validate(r)) {
		if (r)
			r->corrupt = true;
		return;
	}
	h = r->hdr;
	if (h->count == h->capacity)
		ring_evict_slot(r, r->samples[h->head], &need_rescan);
	else
		h->count++;
	r->samples[h->head] = val;
	h->head = (h->head + 1U) % h->capacity;
	h->last_mono_s = mono_s;
	h->last_wall_s = wall_s;
	if (val != TEMPD_SAMPLE_MISS) {
		h->sum += (int64_t)val;
		h->valid_count++;
		if (val < h->min_val)
			h->min_val = val;
		if (val > h->max_val)
			h->max_val = val;
	}
	if (need_rescan)
		ring_recompute_minmax(r);
	h->crc32 = ring_compute_crc(r);
}

int32_t ring_get_oldest(const struct sensor_ring *r, uint32_t idx)
{
	const struct ring_hdr *h;
	uint32_t start;

	if (!r || !r->hdr || !r->samples || idx >= r->hdr->count)
		return TEMPD_SAMPLE_MISS;
	h = r->hdr;
	start = (h->head + h->capacity - h->count) % h->capacity;
	return r->samples[(start + idx) % h->capacity];
}

bool ring_stats(const struct sensor_ring *r, int32_t *min_out, int32_t *max_out,
		int32_t *avg_out, uint32_t *valid_out)
{
	const struct ring_hdr *h;

	if (!ring_validate(r))
		return false;
	h = r->hdr;
	if (valid_out)
		*valid_out = h->valid_count;
	if (h->valid_count == 0)
		return false;
	if (min_out)
		*min_out = h->min_val;
	if (max_out)
		*max_out = h->max_val;
	if (avg_out)
		*avg_out = (int32_t)(h->sum / (int64_t)h->valid_count);
	return true;
}

bool ring_state_alloc_ts(struct tempd_state *s, uint32_t cap)
{
	if (!s || cap == 0 || cap > TEMPD_MAX_SAMPLES)
		return false;
	free(s->wall_ts);
	free(s->mono_ts);
	s->wall_ts = calloc(cap, sizeof(uint32_t));
	s->mono_ts = calloc(cap, sizeof(uint32_t));
	if (!s->wall_ts || !s->mono_ts) {
		free(s->wall_ts);
		free(s->mono_ts);
		s->wall_ts = NULL;
		s->mono_ts = NULL;
		s->ts_cap = 0;
		return false;
	}
	s->ts_cap = cap;
	s->ts_head = 0;
	s->ts_count = 0;
	return true;
}

void ring_state_free_all(struct tempd_state *s)
{
	uint32_t i;

	if (!s)
		return;
	for (i = 0; i < TEMPD_MAX_SENSORS; i++)
		ring_free(&s->rings[i]);
	free(s->wall_ts);
	free(s->mono_ts);
	s->wall_ts = NULL;
	s->mono_ts = NULL;
	s->ts_cap = 0;
	s->ts_head = 0;
	s->ts_count = 0;
}

void ring_state_reset_all(struct tempd_state *s)
{
	uint32_t i;

	if (!s)
		return;
	for (i = 0; i < s->sensor_count; i++)
		ring_reset(&s->rings[i]);
	s->ts_head = 0;
	s->ts_count = 0;
}

void ring_push_tick_ts(struct tempd_state *s, uint32_t mono_s, uint32_t wall_s)
{
	if (!s || !s->wall_ts || !s->mono_ts || s->ts_cap == 0)
		return;
	s->wall_ts[s->ts_head] = wall_s;
	s->mono_ts[s->ts_head] = mono_s;
	s->ts_head = (s->ts_head + 1U) % s->ts_cap;
	if (s->ts_count < s->ts_cap)
		s->ts_count++;
	s->last_mono_s = mono_s;
	s->last_wall_s = wall_s;
}

uint32_t ring_get_tick_wall(const struct tempd_state *s, uint32_t count,
			    uint32_t idx, uint32_t interval_sec)
{
	if (!s || idx >= count)
		return 0;
	if (s->wall_ts && s->ts_cap > 0 && s->ts_count >= count) {
		uint32_t start = (s->ts_head + s->ts_cap - count) % s->ts_cap;

		return s->wall_ts[(start + idx) % s->ts_cap];
	}
	return s->last_wall_s - (count - 1U - idx) * interval_sec;
}

size_t ring_total_ram_bytes(const struct tempd_state *s)
{
	size_t total = 0;
	uint32_t i;

	if (!s)
		return 0;
	for (i = 0; i < s->sensor_count; i++)
		total += s->rings[i].alloc_bytes;
	total += (size_t)s->ts_cap * sizeof(uint32_t) * 2U;
	return total;
}

double cpu_calc_pct(uint64_t prev_total, uint64_t prev_idle,
		    uint64_t cur_total, uint64_t cur_idle)
{
	uint64_t d_total = cur_total - prev_total;
	uint64_t d_idle = cur_idle - prev_idle;
	double pct;

	if (d_total == 0 || d_idle > d_total)
		return 0.0;
	pct = ((double)(d_total - d_idle) * 100.0) / (double)d_total;
	if (pct < 0.0)
		return 0.0;
	if (pct > 100.0)
		return 100.0;
	return pct;
}
