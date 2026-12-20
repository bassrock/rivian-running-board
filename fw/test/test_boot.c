/* Host tests: slot trailers, boot decision, DFU protocol, OTA power-cut sweep. */
#include "t.h"
#include "client.h"
#include "imgutil.h"
#include "../boot/bootcore.h"
#include "../common/slots.h"
#include "../common/flash.h"
#include "../common/hal.h"
#include <stdlib.h>

uint32_t hal_ms(void) { return fsim.ms; }
void hal_wdt_feed(void) { fsim.wdt_feeds++; }
int hal_flash_guard(void) { return 1; }

static uint8_t out[16384];
static size_t out_n;
static uint32_t now;
static int pulses;
static void p_send(const uint8_t *w, size_t n) { if (out_n + n <= sizeof out) { memcpy(out + out_n, w, n); out_n += n; } }
static size_t p_entropy(uint8_t o[16]) { wr32(o, now); wr32(o + 4, (uint32_t)rand()); return 8; }
static void p_pulse(void) { pulses++; }
static const struct bootcore_plat plat = { p_send, p_entropy, p_pulse };

static struct client cl;
static void to_dev(const uint8_t *b, size_t n) { bc_rx(b, n, now); }
static int pump(void) { int g = cl_from_dev(&cl, out, out_n); out_n = 0; return g; }
static uint8_t seq;

static int req(uint8_t type, const uint8_t *p, size_t n)
{
	cl_send(&cl, type, ++seq, p, n, 1);
	now += 10;
	if (!pump()) return 0;
	return cl.r_tag_ok && cl.r_seq == seq;
}

static void boot_session(void)
{
	fl_floor = SLOT_A_BASE;
	bc_init(&plat, now, RR_SOFT, 0x000100, 0xB007);
	cl_init(&cl, TKEY, to_dev);
	uint8_t cn[8] = { 1, 2, 3, 4, 5, 6, 7, (uint8_t)rand() };
	cl_send(&cl, T_HELLO, ++seq, cn, 8, 0);
	CHECK(pump());
	CHECK_EQ(cl.r_type, 0x81);
	CHECK_EQ(cl.r_payload[10], 1);      /* mode bootloader */
	cl_hello_sent(&cl, cn);
	CHECK(req(T_AUTH, NULL, 0));
}

static uint32_t pagecrc(const uint8_t *img, uint32_t size, int page)
{
	uint8_t b[1024];
	memset(b, 0xFF, sizeof b);
	uint32_t off = (uint32_t)page * 1024u;
	if (off < size) memcpy(b, img + off, size - off < 1024 ? size - off : 1024);
	return crc32_update(0, b, 1024);
}

struct ota_opts { int drop_frag; int corrupt_page; int stop_after_pages; int bad_tag; };
static int pages_sent;

/* Full client OTA flow against the bootloader. Returns FINISH status, or -1..-n on protocol trouble. */
static int ota(const uint8_t *img, uint32_t size, int want_target, const struct ota_opts *o)
{
	struct ota_opts none = { -1, -1, -1, 0 };
	if (!o) o = &none;
	if (!req(T_DFU_INFO, NULL, 0) || cl.r_type != 0xA0) return -1;
	int target = cl.r_payload[0];
	if (want_target >= 0 && target != want_target) return -2;
	int npages = (int)((size + 1023) / 1024);
	uint32_t have[50];
	for (int first = 0; first < npages; first += 32) {
		uint8_t p[3]; int cnt = npages - first > 32 ? 32 : npages - first;
		wr16(p, (uint16_t)first); p[2] = (uint8_t)cnt;
		if (!req(T_PAGE_CRCS, p, 3) || cl.r_type != 0xA1 || cl.r_payload[2] != cnt) return -3;
		for (int i = 0; i < cnt; i++) have[first + i] = rd32(cl.r_payload + 3 + 4 * i);
	}
	pages_sent = 0;
	for (int pg = 0; pg < npages; pg++) {
		uint32_t c = pagecrc(img, size, pg);
		if (have[pg] == c) continue;
		if (o->stop_after_pages >= 0 && pages_sent >= o->stop_after_pages) return -10;
		uint8_t page[1024];
		memset(page, 0xFF, sizeof page);
		memcpy(page, img + pg * 1024, size - (uint32_t)pg * 1024 < 1024 ? size - (uint32_t)pg * 1024 : 1024);
		uint8_t sendmask = 0xFF;
		for (int round = 0; round < 4; round++) {
			for (int f = 0; f < 8; f++) {
				if (!(sendmask & (1 << f))) continue;
				if (round == 0 && pg == 1 && f == o->drop_frag) continue;   /* lost on the air */
				uint8_t d[131];
				wr16(d, (uint16_t)pg); d[2] = (uint8_t)f;
				memcpy(d + 3, page + f * 128, 128);
				if (round == 0 && pg == o->corrupt_page && f == 3) d[50] ^= 1;
				cl_send(&cl, T_DATA, ++seq, d, 131, 1);
				now += 2;
				CHECK(!pump());
			}
			uint8_t pe[6]; wr16(pe, (uint16_t)pg); wr32(pe + 2, c);
			if (!req(T_PAGE_END, pe, 6) || cl.r_type != 0xA3) return -4;
			uint8_t st = cl.r_payload[2];
			if (st == 0) break;
			if (st == 1) { sendmask = cl.r_payload[3]; continue; }
			if (st == 2) { sendmask = 0xFF; continue; }
			return -5;
		}
		pages_sent++;
	}
	uint8_t fin[36];
	wr32(fin, size);
	image_tag(img, size, fin + 4);
	if (o->bad_tag) fin[10] ^= 0x80;
	if (!req(T_FINISH, fin, 36) || cl.r_type != 0xA4) return -6;
	return cl.r_payload[0];
}

static uint8_t imgA[51200], imgB[51200], img2[51200];

static void test_boot_decision(void)
{
	fsim_reset();
	fl_floor = SLOT_A_BASE;
	make_prov(TKEY, 1);
	CHECK_EQ(boot_decide(0), -1);              /* empty: DFU */
	CHECK_EQ(dfu_target(), 0);                 /* keep = B by rule, target A */
	uint32_t sa = make_image(imgA, 0, 30000, 0x010000, 1);
	install_direct(0, imgA, sa, 1, 1);
	struct slot_info si;
	slot_read(0, &si);
	CHECK(si.valid && si.vectors && si.confirmed && si.tries_left == 3 && !si.bad && si.seq == 1);
	CHECK_EQ(si.version, 0x010000);
	CHECK_EQ(boot_decide(0), 0);
	CHECK_EQ(boot_decide(1), -1);              /* crash loop with no other slot: DFU */
	CHECK_EQ(dfu_target(), 1);
	/* unconfirmed newer B: 3 tries, then marked bad, A runs again */
	uint32_t sb = make_image(imgB, 1, 40000, 0x010100, 2);
	install_direct(1, imgB, sb, 2, 0);
	CHECK_EQ(dfu_target(), 1);                 /* keep the confirmed A even though B is newer */
	for (int i = 0; i < 3; i++) {
		CHECK_EQ(boot_decide(0), 1);
		slot_read(1, &si);
		CHECK_EQ(si.tries_left, 2 - i);
	}
	CHECK_EQ(boot_decide(0), 0);
	slot_read(1, &si);
	CHECK(si.bad && si.valid && !slot_bootable(&si));
	CHECK_EQ(boot_decide(0), 0);
	/* confirmed B with higher seq wins; crash loop picks A */
	install_direct(1, imgB, sb, 2, 1);
	CHECK_EQ(boot_decide(0), 1);
	CHECK_EQ(boot_decide(1), 0);
	CHECK_EQ(dfu_target(), 0);
	/* corruption: one flipped bit in B's image makes it invalid */
	fsim_ptr(SLOT_B_BASE + 1000)[0] ^= 4;
	slot_read(1, &si);
	CHECK(si.rec && !si.valid);
	CHECK_EQ(boot_decide(0), 0);
	fsim_ptr(SLOT_B_BASE + 1000)[0] ^= 4;
	/* torn magic is no record */
	wr16(fsim_ptr(slot_trailer(1)), 0x4E49);
	fsim_ptr(slot_trailer(1))[2] = 0x13;
	slot_read(1, &si);
	CHECK(!si.rec && !si.valid);
	install_direct(1, imgB, sb, 2, 1);
	/* insane vectors */
	wr32(fsim_ptr(SLOT_B_BASE), 0x20005000);   /* SP above the handoff block */
	install_direct(1, (uint8_t *)fsim_ptr(SLOT_B_BASE), sb, 2, 1);
	slot_read(1, &si);
	CHECK(si.valid && !si.vectors);
	CHECK_EQ(boot_decide(0), 0);
	/* image built for slot A copied into slot B */
	install_direct(1, imgA, sa, 3, 1);
	slot_read(1, &si);
	CHECK(si.valid && !si.vectors);
	/* flags: a partly programmed confirm does not count; partly programmed bad does */
	install_direct(1, imgB, sb, 3, 0);
	wr16(fsim_ptr(slot_trailer(1) + TR_CONFIRM), 0x00F0);
	slot_read(1, &si); CHECK(!si.confirmed);
	wr16(fsim_ptr(slot_trailer(1) + TR_BAD), 0xFFF7);
	slot_read(1, &si); CHECK(si.bad);
	uint8_t info[20];
	slot_read(1, &si); slot_info_put(&si, info);
	CHECK(info[0] == 1 && info[3] == 1 && rd32(info + 4) == 3 && rd32(info + 16) == sb);
}

static void test_dfu_protocol(void)
{
	fsim_reset();
	make_prov(TKEY, 1);
	now = 1000;
	uint32_t sa = make_image(imgA, 0, 20000, 0x010000, 5);
	install_direct(0, imgA, sa, 1, 1);
	boot_session();
	/* FW_INFO in the bootloader */
	CHECK(req(T_FW_INFO, NULL, 0));
	CHECK_EQ(cl.r_type, 0x90); CHECK_EQ(cl.r_len, 50);
	CHECK_EQ(cl.r_payload[0], 0xFF);
	CHECK_EQ(cl.r_payload[5], 1);              /* slot A valid */
	CHECK_EQ(cl.r_payload[45], RR_SOFT);
	/* DFU_INFO */
	CHECK(req(T_DFU_INFO, NULL, 0));
	CHECK_EQ(cl.r_payload[0], 1);
	CHECK_EQ(rd32(cl.r_payload + 1), SLOT_B_BASE);
	CHECK_EQ(rd32(cl.r_payload + 5), 51200);
	CHECK_EQ(rd16(cl.r_payload + 9), 1024);
	/* app requests are unsupported here */
	CHECK(req(T_STATUS, NULL, 0)); CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_UNSUPPORTED);
	CHECK(req(T_CONFIRM, NULL, 0)); CHECK_EQ(cl.r_payload[1], E_UNSUPPORTED);
	/* argument checks */
	uint8_t p[8] = { 49, 0, 2 };
	CHECK(req(T_PAGE_CRCS, p, 3)); CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_BAD_ARG);
	p[0] = 0; p[2] = 33;
	CHECK(req(T_PAGE_CRCS, p, 3)); CHECK_EQ(cl.r_payload[1], E_BAD_ARG);
	p[2] = 0;
	CHECK(req(T_PAGE_CRCS, p, 3)); CHECK_EQ(cl.r_payload[1], E_BAD_ARG);
	CHECK(req(T_PAGE_END, p, 5)); CHECK_EQ(cl.r_payload[1], E_BAD_ARG);
	/* PAGE_END with nothing buffered: missing 0xFF */
	wr16(p, 3); wr32(p + 2, 0x12345678);
	CHECK(req(T_PAGE_END, p, 6)); CHECK_EQ(cl.r_type, 0xA3); CHECK_EQ(cl.r_payload[2], 1); CHECK_EQ(cl.r_payload[3], 0xFF);
	/* lost fragment -> status 1 with the bitmap; corrupted page -> status 2 */
	uint32_t sb = make_image(imgB, 1, 33000, 0x010100, 6);
	struct ota_opts o = { 5, 2, -1, 0 };
	CHECK_EQ(ota(imgB, sb, 1, &o), 0);
	struct slot_info si; slot_read(1, &si);
	CHECK(si.valid && si.vectors && !si.confirmed && si.tries_left == 3 && si.seq == 2);
	CHECK(!memcmp(fsim_ptr(SLOT_B_BASE), imgB, sb));
	/* repeating PAGE_END for a page already written: ok, nothing written */
	long progs = fsim.programs;
	wr16(p, 0); wr32(p + 2, pagecrc(imgB, sb, 0));
	CHECK(req(T_PAGE_END, p, 6)); CHECK_EQ(cl.r_payload[2], 0); CHECK_EQ(fsim.programs, progs);
	/* BOOT */
	CHECK(req(T_BOOT, NULL, 0)); CHECK_EQ(cl.r_type, 0xA5);
	CHECK_EQ(bc_poll(now), BC_BOOT);
	CHECK_EQ(boot_decide(0), 1);
	/* wrong tag, wrong slot, insane vectors, size mismatch */
	boot_session();
	CHECK(req(T_DFU_INFO, NULL, 0)); CHECK_EQ(cl.r_payload[0], 1);   /* A confirmed is kept; B unconfirmed is replaced */
	struct ota_opts bt = { -1, -1, -1, 1 };
	uint32_t s2 = make_image(img2, 1, 25000, 0x010200, 7);
	CHECK_EQ(ota(img2, s2, 1, &bt), 1);
	slot_read(1, &si); CHECK(!si.rec);        /* trailer was erased before the first page */
	CHECK_EQ(boot_decide(0), 0);
	boot_session();
	s2 = make_image(img2, 0, 25000, 0x010200, 8);        /* built for A */
	CHECK_EQ(ota(img2, s2, 1, NULL), 2);
	boot_session();
	s2 = make_image(img2, 1, 25000, 0x010200, 9);
	wr32(img2 + 4, 0x08000101);                          /* reset vector into the bootloader */
	CHECK_EQ(ota(img2, s2, 1, NULL), 3);
	boot_session();
	s2 = make_image(img2, 1, 25000, 0x010200, 10);
	wr32(img2 + DESC_OFFSET + 16, 24000);                /* descriptor size != FINISH size */
	CHECK_EQ(ota(img2, s2, 1, NULL), 2);
	/* truncated transfer: FINISH with a size beyond what was sent fails the tag */
	boot_session();
	s2 = make_image(img2, 1, 25000, 0x010200, 11);
	CHECK_EQ(ota(img2, 20000, 1, NULL), 2);
	/* resume: stop after 5 pages, new session (as after a reset), PAGE_CRCS skips them */
	boot_session();
	s2 = make_image(img2, 1, 30000, 0x010300, 12);
	struct ota_opts st = { -1, -1, 5, 0 };
	CHECK_EQ(ota(img2, s2, 1, &st), -10);
	boot_session();
	CHECK_EQ(ota(img2, s2, 1, NULL), 0);
	CHECK_EQ(pages_sent, 30 - 5);
	CHECK_EQ(boot_decide(0), 1);
	/* BOOT with no bootable slot -> ERR(STATE) */
	fsim_reset(); make_prov(TKEY, 1);
	boot_session();
	CHECK(req(T_BOOT, NULL, 0)); CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_STATE);
	CHECK(req(T_REBOOT, NULL, 0)); CHECK_EQ(cl.r_payload[1], E_STATE);
	/* idle timeout after 5 minutes without a valid frame; session idle pulses BLE */
	int p0 = pulses;
	CHECK_EQ(bc_poll(now + 59000), BC_NONE);
	CHECK_EQ(pulses, p0);
	CHECK_EQ(bc_poll(now + 60001), BC_NONE);
	CHECK_EQ(pulses, p0 + 1);
	CHECK_EQ(bc_poll(now + DFU_IDLE_MS - 20), BC_NONE);
	CHECK_EQ(bc_poll(now + DFU_IDLE_MS + 1), BC_TIMEOUT);
	/* no provisioning page: nobody authenticates */
	fsim_reset();
	bc_init(&plat, now, RR_SOFT, 1, 1);
	cl_init(&cl, TKEY, to_dev);
	uint8_t cn[8] = { 0 };
	cl_send(&cl, T_HELLO, 1, cn, 8, 0); CHECK(pump()); cl_hello_sent(&cl, cn);
	cl_send(&cl, T_AUTH, 2, NULL, 0, 1); CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_zero_tag);
}

/* Power cut at flash operations of an OTA; after each: a bootable slot remains, and resuming completes.
 * stride 1 = every operation; otherwise every erase plus every stride-th program. */
static uint8_t oplog[300000];
static void sweep(int b_has_old, uint32_t size, int stride)
{
	static jmp_buf jb;
	uint32_t sa = make_image(imgA, 0, 21000, 0x010000, 21);
	uint32_t sbo = make_image(img2, 1, size + 1500 > 51200 ? 51200 : size + 1500, 0x00FF00, 22);
	uint32_t sb = make_image(imgB, 1, size, 0x010100, 23);
	long total = 0, base_ops = 0;
	int cuts = 0, fails = 0;
	for (long k = 0;; k++) {
		if (k && k > total) break;
		if (k && stride > 1 && oplog[base_ops + k] != 'E' && k % stride) continue;
		fsim_reset();
		make_prov(TKEY, 1);
		if (b_has_old) { install_direct(1, img2, sbo, 1, 1); install_direct(0, imgA, sa, 2, 1); }
		else install_direct(0, imgA, sa, 1, 1);
		volatile int status = 99;
		fsim.oplog = k ? NULL : oplog;
		fsim.oplog_cap = sizeof oplog;
		fsim.cut_jmp = &jb;
		base_ops = fsim.ops;
		fsim.cut_at = k ? base_ops + k : 0;
		if (!setjmp(jb)) {
			boot_session();
			status = ota(imgB, sb, 1, NULL);
		}
		fsim.cut_jmp = NULL;
		fsim.oplog = NULL;
		if (!k) { total = fsim.ops - base_ops; CHECK_EQ(status, 0); continue; }
		CHECK(fsim.cut_happened);
		cuts++;
		/* reboot after the cut */
		int s = boot_decide(0);
		struct slot_info si, sib;
		if (s < 0) { fails++; printf("cut %ld: no bootable slot\n", k); continue; }
		slot_read(s, &si);
		if (s == 0) CHECK(si.version == 0x010000);
		else CHECK(si.version == 0x010100 && !memcmp(fsim_ptr(SLOT_B_BASE), imgB, sb));
		/* the old B never boots once its first page was touched (trailer erased first) */
		slot_read(1, &sib);
		if (sib.valid) CHECK(sib.version == 0x010100 || !memcmp(fsim_ptr(SLOT_B_BASE), img2, sbo));
		/* resume and finish (A stays the confirmed "keep" slot, so the target is B again) */
		boot_session();
		CHECK_EQ(ota(imgB, sb, 1, NULL), 0);
		slot_read(1, &sib);
		CHECK(sib.valid && sib.vectors && sib.version == 0x010100);
	}
	CHECK(cuts > 20);
	CHECK_EQ(fails, 0);
	printf("OTA power-cut sweep (%u B image, B %s, %s): %ld flash ops, %d cuts, %d without a bootable slot\n",
	       size, b_has_old ? "had an older image" : "empty", stride == 1 ? "every op" : "every erase + sampled programs",
	       total, cuts, fails);
}

/* Power cuts while the bootloader burns try flags: an unconfirmed image never gets more than 3 boots. */
static void sweep_tries(void)
{
	static jmp_buf jb;
	uint32_t sa = make_image(imgA, 0, 21000, 0x010000, 31);
	uint32_t sb = make_image(imgB, 1, 24000, 0x010100, 32);
	for (int cut_boot = 0; cut_boot < 5; cut_boot++) {
		fsim_reset(); make_prov(TKEY, 1);
		fl_floor = SLOT_A_BASE;
		install_direct(0, imgA, sa, 1, 1);
		install_direct(1, imgB, sb, 2, 0);
		int b_boots = 0;
		for (int boot = 0; boot < 8; boot++) {
			volatile int s = -9;
			fsim.cut_jmp = &jb;
			fsim.cut_at = boot == cut_boot ? fsim.ops + 1 : 0;
			if (!setjmp(jb)) s = boot_decide(0);
			fsim.cut_jmp = NULL;
			if (s == 1) b_boots++;
			if (s != -9) CHECK(s == 0 || s == 1);
		}
		CHECK(b_boots <= 3);
		CHECK_EQ(boot_decide(0), 0);
	}
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	srand(7);
	test_boot_decision();
	test_dfu_protocol();
	sweep(0, 2600, 1);
	sweep(1, 2600, 1);
	sweep(1, 24600, 61);
	sweep_tries();
	T_END("test_boot");
}
