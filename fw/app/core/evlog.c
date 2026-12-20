#include "evlog.h"
#include "../../common/crc.h"
#include "../../common/flash.h"
#include "../../common/hal.h"
#include "../../common/layout.h"
#include <string.h>

#define EV_MAGIC 0x31474C45u   /* 'ELG1' */
#define HDR 32

static int head_pg = -1;       /* physical page index of the head page, -1 = none valid */
static uint32_t head_base, next_seq;
static struct ev_counters base_cnt, cnt;

static uint32_t pg_addr(int pg) { return LOG_BASE + (uint32_t)pg * PAGE_SIZE; }

static int hdr_valid(int pg, uint32_t *base, struct ev_counters *c)
{
	const uint8_t *h = hal_flash_ptr(pg_addr(pg));
	if (rd32(h) != EV_MAGIC || crc32_update(0, h + 4, 24) != rd32(h + 28)) return 0;
	if (base) *base = rd32(h + 4);
	if (c) { c->boots = rd32(h + 8); c->runs[0] = rd32(h + 12); c->runs[1] = rd32(h + 16);
		 c->timeouts[0] = rd32(h + 20); c->timeouts[1] = rd32(h + 24); }
	return 1;
}

static uint16_t rec_check(const uint8_t *r, uint32_t seq)
{
	uint8_t b[16];
	memcpy(b, r, 4);
	memcpy(b + 4, r + 8, 8);
	wr32(b + 12, seq);
	return crc16_ccitt(0xFFFF, b, 16);
}

static int rec_get(int pg, uint32_t base, int idx, struct ev_rec *out)
{
	const uint8_t *r = hal_flash_ptr(pg_addr(pg) + HDR + (uint32_t)idx * 16u);
	uint32_t seq = base + (uint32_t)idx;
	if (rd16(r + 6) != 0x0000 || rd16(r + 4) != rec_check(r, seq)) return 0;
	out->time_s = rd32(r); out->seq = seq; out->type = r[8]; out->side = r[9]; out->a = rd16(r + 10); out->b = rd32(r + 12);
	return 1;
}

static void count(struct ev_counters *c, const struct ev_rec *r)
{
	if (r->type == EV_BOOT) c->boots++;
	if (r->type == EV_MOVE_START && r->side < 2) c->runs[r->side]++;
	if (r->type == EV_MOVE_END && r->side < 2 && r->a == 1 /* END_TIMER */) c->timeouts[r->side]++;
}

void ev_init(void)
{
	head_pg = -1;
	for (int pg = 0; pg < (int)LOG_PAGES; pg++) {
		uint32_t b;
		if (hdr_valid(pg, &b, 0) && (head_pg < 0 || b > head_base)) { head_pg = pg; head_base = b; }
	}
	memset(&base_cnt, 0, sizeof base_cnt);
	if (head_pg < 0) { next_seq = 1; cnt = base_cnt; return; }
	hdr_valid(head_pg, 0, &base_cnt);
	cnt = base_cnt;
	int used = 0;
	for (int i = 0; i < EV_PER_PAGE; i++) {
		struct ev_rec r;
		if (!fl_is_blank(pg_addr(head_pg) + HDR + (uint32_t)i * 16u, 16)) used = i + 1;
		if (rec_get(head_pg, head_base, i, &r)) count(&cnt, &r);
	}
	next_seq = head_base + (uint32_t)used;
}

uint32_t ev_head(void) { return next_seq; }
const struct ev_counters *ev_counts(void) { return &cnt; }

uint32_t ev_oldest(void)
{
	uint32_t o = next_seq;
	for (int pg = 0; pg < (int)LOG_PAGES; pg++) {
		uint32_t b;
		if (hdr_valid(pg, &b, 0) && b < o) o = b;
	}
	return o;
}

static int start_page(int pg, uint32_t base)
{
	uint8_t h[HDR];
	int rc = fl_erase_page(pg_addr(pg));
	if (rc != FL_OK) return rc;
	wr32(h + 4, base);
	wr32(h + 8, cnt.boots); wr32(h + 12, cnt.runs[0]); wr32(h + 16, cnt.runs[1]);
	wr32(h + 20, cnt.timeouts[0]); wr32(h + 24, cnt.timeouts[1]);
	wr32(h + 28, crc32_update(0, h + 4, 24));
	wr32(h, EV_MAGIC);
	rc = fl_program(pg_addr(pg) + 4, h + 4, HDR - 4);
	if (rc == FL_OK) rc = fl_program(pg_addr(pg), h, 4);
	if (rc != FL_OK) return rc;
	head_pg = pg; head_base = base; base_cnt = cnt;
	return FL_OK;
}

int ev_append(struct ev_rec *r)
{
	if (head_pg < 0) {
		int rc = start_page(0, next_seq);
		if (rc != FL_OK) return rc;
	} else if (next_seq - head_base >= EV_PER_PAGE) {
		int rc = start_page((head_pg + 1) % (int)LOG_PAGES, head_base + EV_PER_PAGE);
		if (rc != FL_OK) return rc;
		if (next_seq < head_base) next_seq = head_base;
	}
	r->seq = next_seq++;
	uint32_t a = pg_addr(head_pg) + HDR + (r->seq - head_base) * 16u;
	uint8_t b[16];
	wr32(b, r->time_s); b[8] = r->type; b[9] = r->side; wr16(b + 10, r->a); wr32(b + 12, r->b);
	wr16(b + 4, rec_check(b, r->seq));
	wr16(b + 6, 0x0000);
	int rc = fl_program(a, b, 6);
	if (rc == FL_OK) rc = fl_program(a + 8, b + 8, 8);
	if (rc == FL_OK) rc = fl_program(a + 6, b + 6, 2);   /* commit */
	if (rc == FL_OK) count(&cnt, r);
	return rc;
}

/* find the page holding seq */
static int page_of(uint32_t seq, uint32_t *base)
{
	for (int pg = 0; pg < (int)LOG_PAGES; pg++) {
		uint32_t b;
		if (hdr_valid(pg, &b, 0) && seq >= b && seq < b + EV_PER_PAGE) { *base = b; return pg; }
	}
	return -1;
}

int ev_read(uint32_t from, int max, struct ev_rec *out)
{
	uint32_t o = ev_oldest();
	if (from < o) from = o;
	int n = 0;
	while (n < max && from < next_seq) {
		uint32_t b;
		int pg = page_of(from, &b);
		if (pg < 0) { from++; continue; }
		for (; n < max && from < b + EV_PER_PAGE && from < next_seq; from++)
			if (rec_get(pg, b, (int)(from - b), &out[n])) n++;
	}
	return n;
}

int ev_last(uint8_t type, struct ev_rec *out)
{
	for (uint32_t s = next_seq; s-- > ev_oldest();) {
		uint32_t b;
		int pg = page_of(s, &b);
		if (pg >= 0 && rec_get(pg, b, (int)(s - b), out) && out->type == type) return 1;
	}
	return 0;
}

void ev_wire(const struct ev_rec *r, uint8_t o[16])
{
	wr32(o, r->time_s); wr32(o + 4, r->seq); o[8] = r->type; o[9] = r->side; wr16(o + 10, r->a); wr32(o + 12, r->b);
}
