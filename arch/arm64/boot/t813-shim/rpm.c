/*
 * The RPM, the processor that owns the memory's and the buses' clocks, asked over its shared-memory channel ("rpm_requests")
 * for what Linux's clock-gcc-8976.c asks first of all: the memory at its fastest (vote_bimc(INT_MAX)). The boot loader leaves
 * it at a low speed. The channel's layout and the SMEM lookup below are from unixnu-daisy-ios16's daisy_input.c (MSM8953).
 */
typedef uint64_t vm_offset_t;
typedef _Bool bool;
#define true 1
#define false 0
#define SMEM_PA		0x86300000UL
#define SMEM_SIZE	0x00100000u
#define RPM_MSG_RAM_PA   0x00060000u
#define RPM_MSG_RAM_SIZE 0x00008000u

#define SMEM_PTABLE_OFF  (SMEM_SIZE - 0x1000u)
#define SMEM_PTABLE_ENT  48u
#define SMEM_PART_HDR    32u
#define SMEM_PRIV_ENT    16u
#define SMEM_PRIV_CANARY 0xa5a5u

#define SMD_ST_CLOSED   0u
#define SMD_ST_OPENING  1u
#define SMD_ST_OPENED   2u

static inline uint32_t
smem_rd32(vm_offset_t smem, uint32_t off)
{
	if ((off & 3u) || off > SMEM_SIZE - 4u) { return 0; }
	return *(volatile uint32_t *)(smem + off);
}

static bool
smem_global_get(vm_offset_t smem, vm_offset_t rpm_ram, uint32_t item, vm_offset_t *va, uint32_t *sz)
{
	if (item >= 512) { return false; }
	uint32_t e = 0xD0u + item * 16u;
	uint32_t alloc = *(volatile uint32_t *)(smem + e);
	uint32_t o     = *(volatile uint32_t *)(smem + e + 4u);
	uint32_t s     = *(volatile uint32_t *)(smem + e + 8u);
	uint32_t aux   = *(volatile uint32_t *)(smem + e + 12u) & ~3u;
	if (!alloc || !s) { return false; }
	if (aux == 0u) {
		if (!o || o > SMEM_SIZE || s > SMEM_SIZE - o) { return false; }
		*va = smem + o;
	} else if (rpm_ram && aux >= RPM_MSG_RAM_PA && aux < RPM_MSG_RAM_PA + RPM_MSG_RAM_SIZE) {
		uint32_t ro = (aux - RPM_MSG_RAM_PA) + o;
		if (ro > RPM_MSG_RAM_SIZE || s > RPM_MSG_RAM_SIZE - ro) { return false; }
		*va = rpm_ram + ro;
	} else {
		return false;
	}
	*sz = s;
	return true;
}

static bool
smem_part_find(vm_offset_t smem, uint32_t host, uint32_t *po, uint32_t *ps)
{
	if (smem_rd32(smem, SMEM_PTABLE_OFF) != 0x434f5424u ||
	    smem_rd32(smem, SMEM_PTABLE_OFF + 4u) != 1u) {
		return false;
	}
	uint32_t n = smem_rd32(smem, SMEM_PTABLE_OFF + 8u);
	if (n > 64u) { return false; }
	for (uint32_t i = 0; i < n; i++) {
		uint32_t e = SMEM_PTABLE_OFF + 32u + i * SMEM_PTABLE_ENT;
		uint32_t o = smem_rd32(smem, e);
		uint32_t s = smem_rd32(smem, e + 4u);
		uint32_t h = smem_rd32(smem, e + 12u);
		uint32_t h0 = h & 0xffffu, h1 = h >> 16;
		bool match = (host == 0xfffeu) ? (h0 == 0xfffeu && h1 == 0xfffeu)
		    : ((h0 == 0u && h1 == host) || (h1 == 0u && h0 == host));
		if (!o || !s || !match) { continue; }
		if (o > SMEM_SIZE || s > SMEM_SIZE - o) { continue; }
		if (smem_rd32(smem, o) != 0x54525024u || smem_rd32(smem, o + 8u) != s) { continue; }
		*po = o;
		*ps = s;
		return true;
	}
	return false;
}

static bool
smem_part_get(vm_offset_t smem, uint32_t po, uint32_t ps, uint32_t item, vm_offset_t *va, uint32_t *sz)
{
	uint32_t used = smem_rd32(smem, po + 12u);
	if (used > ps) { return false; }
	uint32_t e = po + SMEM_PART_HDR, end = po + used;
	for (int n = 0; e + SMEM_PRIV_ENT <= end && n < 1024; n++) {
		uint32_t w0 = smem_rd32(smem, e);
		uint32_t s  = smem_rd32(smem, e + 4u);
		uint32_t w2 = smem_rd32(smem, e + 8u);
		uint32_t pad_hdr = w2 >> 16, pad_data = w2 & 0xffffu;
		if ((w0 & 0xffffu) != SMEM_PRIV_CANARY || s > ps || pad_data > s) { return false; }
		uint32_t d = e + SMEM_PRIV_ENT + pad_hdr;
		if ((w0 >> 16) == item) {
			if (d > SMEM_SIZE || s > SMEM_SIZE - d) { return false; }
			*va = smem + d;
			*sz = s - pad_data;
			return true;
		}
		e = d + s;
	}
	return false;
}

static bool
smem_any_get(vm_offset_t smem, vm_offset_t rpm_ram, uint32_t po, uint32_t ps, uint32_t item,
    vm_offset_t *va, uint32_t *sz)
{
	if (po && smem_part_get(smem, po, ps, item, va, sz)) { return true; }
	return smem_global_get(smem, rpm_ram, item, va, sz);
}

/* Helpers supporting both byte-access (info=40B) and word-access (info=88B, RPM MSG RAM) */
static inline uint32_t smd_rd_state(vm_offset_t info, bool word, bool rx)
{
	vm_offset_t base = info + (rx ? (word ? 44u : 20u) : 0u);
	return *(volatile uint32_t *)(base + 0u);
}

static inline void smd_wr_state(vm_offset_t info, bool word, uint32_t v)
{
	*(volatile uint32_t *)(info + 0u) = v;
}

/* flag index: 0=fDSR, 1=fCTS, 2=fCD, 3=fRI, 4=fHEAD, 5=fTAIL, 6=fSTATE, 7=fBLOCK */
static inline void smd_wr_flag(vm_offset_t info, bool word, uint32_t idx, uint32_t v)
{
	if (word) {
		*(volatile uint32_t *)(info + 4u + idx * 4u) = v;
	} else {
		*(volatile uint8_t *)(info + 4u + idx) = (uint8_t)v;
	}
}

static inline uint32_t smd_rd_tail(vm_offset_t info, bool word, bool rx)
{
	vm_offset_t base = info + (rx ? (word ? 44u : 20u) : 0u);
	return *(volatile uint32_t *)(base + (word ? 36u : 12u));
}

static inline void smd_wr_tail(vm_offset_t info, bool word, bool rx, uint32_t v)
{
	vm_offset_t base = info + (rx ? (word ? 44u : 20u) : 0u);
	*(volatile uint32_t *)(base + (word ? 36u : 12u)) = v;
}

static inline uint32_t smd_rd_head(vm_offset_t info, bool word, bool rx)
{
	vm_offset_t base = info + (rx ? (word ? 44u : 20u) : 0u);
	return *(volatile uint32_t *)(base + (word ? 40u : 16u));
}

static inline void smd_wr_head(vm_offset_t info, bool word, uint32_t v)
{
	*(volatile uint32_t *)(info + (word ? 40u : 16u)) = v;
}

static void
rpm_fifo_write(vm_offset_t fifo, uint32_t half, uint32_t *head, const uint8_t *src, uint32_t len)
{
	uint32_t h = *head;
	if (((h | len) & 3u) == 0u) {
		for (uint32_t i = 0; i < len; i += 4u) {
			uint32_t w;
			memcpy(&w, src + i, 4u);
			*(volatile uint32_t *)(fifo + h) = w;
			h = (h + 4u) & (half - 1u);
		}
	} else {
		for (uint32_t i = 0; i < len; i++) {
			*(volatile uint8_t *)(fifo + h) = src[i];
			h = (h + 1u) & (half - 1u);
		}
	}
	*head = h;
}

static void
rpm_fifo_read(vm_offset_t fifo, uint32_t half, uint32_t *tail, uint8_t *dst, uint32_t len)
{
	uint32_t t = *tail;
	if (((t | len) & 3u) == 0u) {
		for (uint32_t i = 0; i < len; i += 4u) {
			uint32_t w = *(volatile uint32_t *)(fifo + half + t);
			if (dst) { memcpy(dst + i, &w, 4u); }
			t = (t + 4u) & (half - 1u);
		}
	} else {
		for (uint32_t i = 0; i < len; i++) {
			uint8_t b = *(volatile uint8_t *)(fifo + half + t);
			if (dst) { dst[i] = b; }
			t = (t + 1u) & (half - 1u);
		}
	}
	*tail = t;
}

#define RPM_CLK_MISC	0x306b6c63u
#define RPM_CLK_BUS	0x316b6c63u
#define RPM_CLK_MEM	0x326b6c63u
#define RPM_KEY_KHZ	0x007a484bu
#define RPM_KEY_ENABLE	0x62616e45u
static vm_offset_t rpm_info, rpm_fifo;
static uint32_t rpm_half, rpm_id;
static bool rpm_word;
static void rpm_ring(void) { __asm__ volatile("dsb sy"); w32(0x0b011008, 1); }

static bool rpm_open(void)
{
	uint32_t po[3] = { 0 }, ps[3] = { 0 }, isz = 0, fsz = 0, tsz;
	int np = 1;
	static const uint32_t tbl[2][3] = { { 13, 14, 338 }, { 266, 138, 202 } };

	if (smem_part_find(SMEM_PA, 6, &po[np], &ps[np])) np++;
	if (smem_part_find(SMEM_PA, 0xfffe, &po[np], &ps[np])) np++;
	for (int p = 0; p < np && !rpm_info; p++) for (int t = 0; t < 2 && !rpm_info; t++) {
		vm_offset_t tva = 0;
		if (!smem_any_get(SMEM_PA, RPM_MSG_RAM_PA, po[p], ps[p], tbl[t][0], &tva, &tsz)) continue;
		for (uint32_t i = 0; i < 64 && (i + 1) * 32 <= tsz; i++) {
			static const char want[] = "rpm_requests";
			bool same = true;
			for (unsigned j = 0; j < sizeof(want); j++) if (*(volatile char *)(tva + i * 32 + j) != want[j]) { same = false; break; }
			if (!same) continue;
			uint32_t cid = r32(tva + i * 32 + 20);
			vm_offset_t iva = 0, fva = 0;
			if (!smem_any_get(SMEM_PA, RPM_MSG_RAM_PA, po[p], ps[p], tbl[t][1] + cid, &iva, &isz) ||
			    !smem_any_get(SMEM_PA, RPM_MSG_RAM_PA, po[p], ps[p], tbl[t][2] + cid, &fva, &fsz)) continue;
			rpm_info = iva; rpm_fifo = fva; rpm_half = fsz / 2; rpm_word = isz >= 88;
			break;
		}
	}
	say("rpm: channel at ", rpm_info); say("rpm: fifo at ", rpm_fifo); say("rpm: sizes ", (uint64_t)isz << 32 | fsz);
	if (!rpm_info || rpm_half < 0x80 || (rpm_half & (rpm_half - 1))) { rpm_info = 0; return false; }
	say("rpm: state ours, its ", (uint64_t)smd_rd_state(rpm_info, rpm_word, 0) << 32 | smd_rd_state(rpm_info, rpm_word, 1));
	if (smd_rd_state(rpm_info, rpm_word, 0) != SMD_ST_OPENED) {
		smd_wr_tail(rpm_info, rpm_word, 0, 0); smd_wr_head(rpm_info, rpm_word, 0);
		for (uint32_t i = 0; i < 3; i++) smd_wr_flag(rpm_info, rpm_word, i, 1);
		for (uint32_t st = SMD_ST_OPENING; st <= SMD_ST_OPENED; st++) {
			smd_wr_flag(rpm_info, rpm_word, 6, 1); smd_wr_state(rpm_info, rpm_word, st); rpm_ring();
			for (int w = 0; w < 200 && smd_rd_state(rpm_info, rpm_word, 1) < st; w++) delay_us(1000);
		}
		say("rpm: opened: ours, its ", (uint64_t)smd_rd_state(rpm_info, rpm_word, 0) << 32 | smd_rd_state(rpm_info, rpm_word, 1));
	}
	return smd_rd_state(rpm_info, rpm_word, 1) == SMD_ST_OPENED;
}

/* One request: resource TYPE/ID, KEY = VALUE, for the active set (0) or the sleeping one (1). The answer's words are said if odd. */
static bool rpm_ask(uint32_t set, uint32_t type, uint32_t id, uint32_t key, uint32_t value)
{
	uint32_t buf[15] = { 8 + 20 + 12, 0, 0, 0, 0, 0x00716572, 20 + 12, ++rpm_id, set, type, id, 12, key, 4, value };
	uint32_t head = smd_rd_head(rpm_info, rpm_word, 0), in[16];

	rpm_fifo_write(rpm_fifo, rpm_half, &head, (const uint8_t *)buf, sizeof(buf));
	__asm__ volatile("dsb sy");
	smd_wr_head(rpm_info, rpm_word, head); smd_wr_flag(rpm_info, rpm_word, 4, 1); rpm_ring();
	for (int w = 0; w < 2000; w++, delay_us(50)) {
		uint32_t rh = smd_rd_head(rpm_info, rpm_word, 1), rt = smd_rd_tail(rpm_info, rpm_word, 1);
		uint32_t have = (rh - rt) & (rpm_half - 1);
		if (have < 20) continue;
		rpm_fifo_read(rpm_fifo, rpm_half, &rt, (uint8_t *)in, 20);
		uint32_t len = in[0];
		if (len > have - 20) continue;
		rpm_fifo_read(rpm_fifo, rpm_half, &rt, len <= sizeof(in) ? (uint8_t *)in : 0, len);
		smd_wr_tail(rpm_info, rpm_word, 1, rt); smd_wr_flag(rpm_info, rpm_word, 5, 1); rpm_ring();
		if (len <= 24) return true;			/* "req", its length, our message's number: taken */
		say("rpm: refused: type, id ", (uint64_t)type << 32 | id); say("rpm:   answer ", (uint64_t)in[5] << 32 | in[6]); say("rpm:   ", (uint64_t)in[7] << 32 | in[8]);
		return false;
	}
	say("rpm: no answer: type, id ", (uint64_t)type << 32 | id);
	return false;
}

/* What a clock of the GCC's debug mux runs at, in Hz by the SoC's own counter (clock-gcc-8976.c: measure) */
static uint32_t gcc_count(uint32_t ticks)
{
	w32(0x01874004, ticks); while (r32(0x01874008) >> 25 & 1) ;
	w32(0x01874004, 1u << 20 | ticks);
	for (int i = 0; i < 100000 && !(r32(0x01874008) >> 25 & 1); i++) delay_us(1);
	uint32_t v = r32(0x01874008) & 0x1ffffff;
	w32(0x01874004, ticks);
	return v;
}
static uint64_t gcc_measure(uint32_t sel)
{
	w32(0x01874000, (r32(0x01874000) & ~0x1ffffu) | sel); w32(0x01874000, r32(0x01874000) | 1u << 16);
	w32(0x01830034, r32(0x01830034) | 1);			/* XO / 4, the counter's own time */
	delay_us(10);
	uint32_t s = gcc_count(0x1000), f = gcc_count(0x10000);
	w32(0x01830034, r32(0x01830034) & ~1u);
	return s == f ? 0 : ((uint64_t)f * 10 + 15) * 4800000 / (0x10000 * 10 + 35);
}
#ifndef NOC_KHZ
#define NOC_KHZ 400000		/* the SysMM NoC, which the GPU and the display reach memory over: 185 MHz from the boot loader, 466 at most */
#endif
static int rpm_both(uint32_t type, uint32_t id, uint32_t khz)
{
	return rpm_ask(0, type, id, RPM_KEY_KHZ, khz) + rpm_ask(1, type, id, RPM_KEY_KHZ, khz);
}
static void rpm_show(const char *what)
{
	note(what);
	say("rpm:   BIMC kHz ", gcc_measure(0x154) / 1000); say("rpm:   SysMM NoC kHz ", gcc_measure(1) / 1000);
	say("rpm:   SNOC kHz ", gcc_measure(0) / 1000); say("rpm:   PCNOC kHz ", gcc_measure(8) / 1000);
}
/* VDD_CX (PM8950 S2) and VDD_MX (S6) at a level, not a voltage (msm8976-regulator.dtsi: qcom,use-voltage-level; 384 = turbo) */
static int rpm_rails(uint32_t level)
{
	uint8_t v = 0, ok = 0;

	spmi_read(1, 0x1441, &v); say("rpm: VDD_CX step before ", v); spmi_read(1, 0x2341, &v); say("rpm: VDD_MX step before ", v);
	for (uint32_t set = 0; set < 2; set++) for (uint32_t id = 2; id <= 6; id += 4) {
		ok += rpm_ask(set, 0x61706d73, id, 0x6c766c76, level);
		ok += rpm_ask(set, 0x61706d73, id, 0x6e657773, 1);
	}
	delay_us(5000);
	spmi_read(1, 0x1441, &v); say("rpm: VDD_CX step now ", v); if (!spmi_read(1, 0x2341, &v)) s6_raw = (s6_raw & ~0xffu) | v; say("rpm: VDD_MX step now ", v);
	return ok;
}
static void rpm_fast(void)
{
	int ok;

	rpm_show("rpm: as the boot loader left the buses");
	if (!rpm_open()) { note("rpm: no channel"); return; }
	say("rpm: rails taken, of 8: ", (uint32_t)rpm_rails(384));
	/* what is there now asked for first, so that nothing falls when the RPM starts to go by what is asked */
	ok = rpm_both(RPM_CLK_MEM, 0, 931200) + rpm_both(RPM_CLK_BUS, 0, 100000) + rpm_both(RPM_CLK_BUS, 1, 200000) + rpm_both(RPM_CLK_BUS, 2, 200000);
	ok += rpm_ask(0, RPM_CLK_MISC, 2, RPM_KEY_ENABLE, 1) + rpm_ask(1, RPM_CLK_MISC, 2, RPM_KEY_ENABLE, 1);
	ok += rpm_both(RPM_CLK_BUS, 1, 266667) + rpm_both(RPM_CLK_BUS, 2, NOC_KHZ);
	say("rpm: requests taken, of 14: ", (uint32_t)ok);
	for (int i = 0; i < 4; i++) { delay_us(100000); rpm_show("rpm: now"); }
}

/* what the memory's clock and the SysMM NoC's do to each other */
static void rpm_sweep(void)
{
	static const uint32_t mem[] = { 465600, 600000, 800000, 931200, 2147483 }, noc[] = { 320000, 400000, 2147483 };

	if (!rpm_open()) return;
	rpm_both(RPM_CLK_MEM, 0, 931200); rpm_both(RPM_CLK_BUS, 0, 100000); rpm_both(RPM_CLK_BUS, 1, 200000); rpm_both(RPM_CLK_BUS, 2, 200000);
	rpm_ask(0, RPM_CLK_MISC, 2, RPM_KEY_ENABLE, 1); rpm_ask(1, RPM_CLK_MISC, 2, RPM_KEY_ENABLE, 1);
	for (unsigned m = 0; m < 5; m++) for (unsigned n = 0; n < 3; n++) {
		rpm_both(RPM_CLK_MEM, 0, mem[m]); rpm_both(RPM_CLK_BUS, 2, noc[n]);
		delay_us(50000);
		say("sweep: asked memory ", mem[m]); say("sweep:   asked NoC ", noc[n]);
		for (int i = 0; i < 3; i++) { delay_us(30000); say("sweep:     memory is ", gcc_measure(0x154) / 1000); say("sweep:     NoC is ", gcc_measure(1) / 1000); say("sweep:     bimc_gfx is ", gcc_measure(0x2d) / 1000); }
	}
}
