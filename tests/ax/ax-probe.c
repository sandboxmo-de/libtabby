/* Black-box probe for an AX voice renderer: calls only the public API and
 * prints facts (table bytes, ramp values, select rules, decoded frames, and
 * hashes of a few fixed scenarios). Builds against either the reference
 * object (ax_* names) or a candidate (tabby_ax_* names, with -DTABBY).
 *
 *   cc -O2 -I<include dir> -o ax-probe ax-probe.c <renderer .o or .a>
 *   ./ax-probe table > table.bin      4096 bytes, big-endian, like dsp_coef.bin
 *   ./ax-probe facts                  text, one fact per line
 *
 * zlib licence; written from the public header only. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef TABBY
#include "tabby-ax.h"
#define P(x) tabby_ax_##x
#define S(x) struct tabby_ax_##x
#define M(x) TABBY_AX_##x
#else
#include "ax-voice.h"
#define P(x) ax_##x
#define S(x) struct ax_##x
#define M(x) AXV_##x
#endif

/* FNV-1a 64 over bytes */
static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
	const uint8_t *b = p;
	while (n--) {
		h ^= *b++;
		h *= 0x100000001b3ull;
	}
	return h;
}
#define FNV0 0xcbf29ce484222325ull

static uint64_t hash_i32(uint64_t h, const int32_t *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++) {
		uint8_t b[4] = { (uint8_t)v[i], (uint8_t)(v[i] >> 8), (uint8_t)(v[i] >> 16), (uint8_t)(v[i] >> 24) };
		h = fnv(h, b, 4);
	}
	return h;
}

static uint64_t hash_i16(uint64_t h, const int16_t *v, size_t n)
{
	size_t i;
	for (i = 0; i < n; i++) {
		uint8_t b[2] = { (uint8_t)v[i], (uint8_t)((uint16_t)v[i] >> 8) };
		h = fnv(h, b, 2);
	}
	return h;
}

/* scalar fields go in as little-endian bytes, so the hashes are the same
 * on big-endian hosts */
static uint64_t hash_u32(uint64_t h, uint32_t v)
{
	uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	return fnv(h, b, 4);
}

static uint64_t hash_u16(uint64_t h, uint16_t v)
{
	uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
	return fnv(h, b, 2);
}

static uint8_t *mem;
#define MEMSZ (1u << 16)

static void ramp_fact(uint16_t from, uint16_t to)
{
	/* Reads a ramp back exactly: an aux return of 0x8000 added into an
	 * empty surround row gives (0x8000 * r) >> 15 = r, and the output
	 * stage keeps that row in st.surround[0]. The first frame only sets
	 * the bus's last volume to from. */
	S(output_state) st;
	S(mix_bufs) b;
	S(aux_return) aux[3];
	static int32_t src[96];
	int16_t out[192];
	int i;

	P(output_init)(&st);
	memset(aux, 0, sizeof(aux));
	for (i = 0; i < 96; i++)
		src[i] = 0x8000;
	/* first frame sets last_aux[0] = from with a zero input row */
	P(mix_bufs_clear)(&b);
	{
		static int32_t zero[96];
		aux[0].rows[2] = zero;
		aux[0].volume = from;
		P(output_mix)(&st, &b, aux, NULL, 0x8000, M(MODE_STEREO), out);
	}
	P(mix_bufs_clear)(&b);
	aux[0].rows[2] = src; /* surround row: lands in st.surround[0] */
	aux[0].volume = to;
	P(output_mix)(&st, &b, aux, NULL, 0x8000, M(MODE_STEREO), out);
	printf("ramp %04x->%04x:", from, to);
	for (i = 0; i < 96; i++)
		printf(" %u", (unsigned)st.surround[0][i]);
	printf("\n");
}

static void select_fact(int type, uint32_t ratio)
{
	uint16_t s = 0xeeee, c = 0xeeee;
	P(src_select_for_type)(type, ratio, &s, &c);
	printf("select type %d ratio %#x: src_select %u coef_select %#x\n", type, ratio, s, c);
}

static void adpcm_fact(const uint8_t f[8], const int16_t coefs[16], int16_t y1, int16_t y2)
{
	int16_t out[14];
	int i;
	P(adpcm_decode_frame)(f, coefs, &y1, &y2, out);
	printf("adpcm %02x%02x%02x%02x%02x%02x%02x%02x:", f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
	for (i = 0; i < 14; i++)
		printf(" %d", out[i]);
	printf(" | yn1 %d yn2 %d\n", y1, y2);
}

/* A fixed voice scenario rendered for n frames; prints a hash of every
 * row, the output and the voice struct after each frame. */
static void scenario(const char *name, S(voice) v, const int16_t *coefs, int frames, int parts)
{
	S(render_ctx) ctx;
	S(mix_bufs) b;
	S(output_state) st;
	int16_t out[192];
	uint64_t h = FNV0;
	int f, k;

	P(render_ctx_init)(&ctx, mem);
	ctx.mem1_mask = MEMSZ - 1;
	ctx.mem2_mask = MEMSZ - 1;
	ctx.src_coefs = coefs;
	P(output_init)(&st);
	for (f = 0; f < frames; f++) {
		P(mix_bufs_clear)(&b);
		if (parts == 1)
			P(voice_render)(&v, &ctx, &b);
		else
			for (k = 0; k < parts; k++)
				P(voice_render_part)(&v, &ctx, &b, k * (96 / parts), 96 / parts);
		h = hash_i32(h, &b.row[0][0], 12 * 96);
		P(output_mix)(&st, &b, NULL, NULL, 0x8000, M(MODE_STEREO), out);
		h = hash_i16(h, out, 192);
		h = hash_u16(h, v.state);
		h = hash_u32(h, v.addr.cur_addr);
		h = hash_u16(h, v.adpcm.pred_scale);
		h = hash_u16(h, (uint16_t)v.adpcm.yn1);
		h = hash_u16(h, (uint16_t)v.adpcm.yn2);
		h = hash_u16(h, v.src.cur_addr_frac);
		h = hash_i16(h, v.src.last_samples, 4);
		h = hash_u16(h, v.ve.cur_volume);
	}
	printf("scenario %s: state %u cur_addr %#x pred_scale %#x yn1 %d yn2 %d frac %#x last %d %d %d %d hash %016llx\n",
		name, v.state, v.addr.cur_addr, v.adpcm.pred_scale, v.adpcm.yn1, v.adpcm.yn2,
		v.src.cur_addr_frac, v.src.last_samples[0], v.src.last_samples[1],
		v.src.last_samples[2], v.src.last_samples[3], (unsigned long long)h);
}

static void fill_mem(void)
{
	uint32_t x = 12345;
	uint32_t i;
	mem = calloc(1, 0x10000000u + MEMSZ);
	for (i = 0; i < MEMSZ; i++) {
		x = x * 1103515245u + 12345u;
		mem[i] = (uint8_t)(x >> 16);
		x = x * 1103515245u + 12345u;
		mem[0x10000000u + i] = (uint8_t)(x >> 16);
	}
	/* quiet ADPCM frames at 0x1000..0x1fff: headers with small scale */
	for (i = 0x1000; i < 0x2000; i += 8)
		mem[i] = (uint8_t)(((i >> 3) & 7) << 4 | ((i >> 6) & 3));
}

static S(voice) base_voice(void)
{
	S(voice) v;
	int i;
	memset(&v, 0, sizeof(v));
	v.state = M(STATE_RUN);
	v.mixer_ctrl = M(MIX_L) | M(MIX_R) | M(MIX_S);
	v.mix.l.vol = v.mix.r.vol = 0x8000;
	v.mix.s.vol = 0x4000;
	v.ve.cur_volume = 0x8000;
	v.src.ratio = 0x10000;
	for (i = 0; i < 16; i++)
		v.adpcm.coefs[i] = (int16_t)((i & 1) ? -1024 - 100 * i : 2048 + 150 * i);
	return v;
}

int main(int argc, char **argv)
{
	int i;

	if (argc > 1 && !strcmp(argv[1], "table")) {
		for (i = 0; i < M(SRC_COEFS); i++) {
			uint16_t w = (uint16_t)P(src_coefs_default)[i];
			putchar(w >> 8);
			putchar(w & 0xff);
		}
		return 0;
	}
	if (argc < 2 || strcmp(argv[1], "facts")) {
		fprintf(stderr, "usage: %s table|facts\n", argv[0]);
		return 2;
	}

	fill_mem();

	ramp_fact(0x8000, 0x8000);
	ramp_fact(0x8000, 0);
	ramp_fact(0, 0x8000);
	ramp_fact(0x8000, 0xffff);
	ramp_fact(0x1234, 0x0007);

	select_fact(5, 0x15555);
	select_fact(5, 0x15556);
	select_fact(5, 0x10000);
	select_fact(5, 0x10001);
	select_fact(0, 0x10000);
	select_fact(1, 0x10000);
	select_fact(99, 0x10000);

	{
		static const int16_t c[16] = { 2048, -1024, 3000, -1500, 0, 0, 4096, -2048,
			-32768, -32768, 32767, 32767, 1, -1, 100, 200 };
		static const uint8_t f1[8] = { 0x02, 0x17, 0x8f, 0x00, 0x7f, 0x80, 0xa5, 0x5a };
		static const uint8_t f2[8] = { 0x4c, 0x77, 0x77, 0x77, 0x77, 0x88, 0x88, 0x88 };
		static const uint8_t f3[8] = { 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
		static const uint8_t f4[8] = { 0xf1, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde };
		adpcm_fact(f1, c, 0, 0);
		adpcm_fact(f2, c, 1000, -1000);
		adpcm_fact(f3, c, -32768, -32768);
		adpcm_fact(f4, c, 32767, -32768);
	}

	{
		S(voice) v;

		/* ADPCM one-shot, polyphase with the default table, ratio 1.5 */
		v = base_voice();
		v.addr.format = M(FORMAT_ADPCM);
		v.addr.loop_addr = 0x2000 + 2;
		v.addr.cur_addr = 0x2000 + 2;
		v.addr.end_addr = 0x2000 + 16 * 40 - 1;
		v.adpcm.pred_scale = mem[0x1000];
		v.src.ratio = 0x18000;
		v.src_select = M(SRC_POLYPHASE);
		v.coef_select = 1;
		scenario("adpcm-oneshot-poly", v, P(src_coefs_default), 12, 1);

		/* ADPCM looping, linear, ratio 0.7, loop context */
		v = base_voice();
		v.addr.format = M(FORMAT_ADPCM);
		v.addr.loop_flag = 1;
		v.addr.loop_addr = 0x2000 + 16 * 3 + 5;
		v.addr.cur_addr = 0x2000 + 2;
		v.addr.end_addr = 0x2000 + 16 * 9 + 10;
		v.adpcm.pred_scale = mem[0x1000];
		v.adpcm_loop.pred_scale = 0x1ff;
		v.adpcm_loop.yn1 = 300;
		v.adpcm_loop.yn2 = -300;
		v.src.ratio = 0xb333;
		v.src_select = M(SRC_LINEAR);
		scenario("adpcm-loop-linear", v, P(src_coefs_default), 20, 1);

		/* the two special end alignments */
		v = base_voice();
		v.addr.format = M(FORMAT_ADPCM);
		v.addr.loop_flag = 1;
		v.addr.loop_addr = 0x2000 + 2;
		v.addr.cur_addr = 0x2000 + 2;
		v.addr.end_addr = 0x2000 + 16 * 5;
		v.adpcm.pred_scale = mem[0x1000];
		v.src_select = M(SRC_NONE);
		scenario("adpcm-end-aligned-0", v, NULL, 6, 1);
		v.addr.end_addr = 0x2000 + 16 * 5 + 1;
		v.addr.cur_addr = 0x2000 + 2;
		scenario("adpcm-end-aligned-1", v, NULL, 6, 1);

		/* PCM16 stream in MEM2, ramps, envelope, low-pass and biquad */
		v = base_voice();
		v.addr.format = M(FORMAT_PCM16);
		v.addr.loop_flag = 1;
		v.type = M(TYPE_STREAM);
		v.addr.loop_addr = (0x10000000u + 0x400) / 2;
		v.addr.cur_addr = (0x10000000u + 0x400) / 2;
		v.addr.end_addr = (0x10000000u + 0x400) / 2 + 777;
		v.src.ratio = 0x2345;
		v.src_select = M(SRC_LINEAR);
		v.mixer_ctrl = M(MIX_DELTA) | M(MIX_DELTA_S) | M(MIX_AL) | M(MIX_DELTA_C);
		v.mix.l.delta = 0xfff0;
		v.mix.r.delta = 0x0010;
		v.mix.aux_c_l.vol = 0x7000;
		v.mix.aux_c_l.delta = 3;
		v.ve.cur_delta = -50;
		v.lpf.on = 1;
		v.lpf.a0 = 0x3000;
		v.lpf.b0 = 0x4fff;
		v.biquad.on = 1;
		v.biquad.b0 = 0x0800;
		v.biquad.b1 = 0x1000;
		v.biquad.b2 = 0x0800;
		v.biquad.a1 = 0x5000;
		v.biquad.a2 = -0x2000;
		scenario("pcm16-stream-filters", v, P(src_coefs_default), 30, 1);

		/* PCM8, no SRC, per-millisecond parts */
		v = base_voice();
		v.addr.format = M(FORMAT_PCM8);
		v.addr.loop_addr = 0x300;
		v.addr.cur_addr = 0x300;
		v.addr.end_addr = 0x300 + 250;
		v.src_select = M(SRC_NONE);
		scenario("pcm8-none-parts", v, NULL, 5, 3);

		/* PCM8 none with tiny parts (count < 4 keeps the history shifting) */
		v = base_voice();
		v.addr.format = M(FORMAT_PCM8);
		v.addr.loop_flag = 1;
		v.addr.loop_addr = 0x300;
		v.addr.cur_addr = 0x300;
		v.addr.end_addr = 0x300 + 50;
		v.src_select = 7;
		scenario("pcm8-none-count3", v, NULL, 3, 32);

		/* polyphase without a table falls back to linear */
		v = base_voice();
		v.addr.format = M(FORMAT_PCM16);
		v.addr.loop_flag = 1;
		v.addr.loop_addr = 0x800;
		v.addr.cur_addr = 0x800;
		v.addr.end_addr = 0x800 + 3000;
		v.src.ratio = 0x1c000;
		v.src_select = M(SRC_POLYPHASE);
		v.coef_select = 6; /* masked to 2 */
		scenario("pcm16-poly-default-cs6", v, P(src_coefs_default), 10, 1);
		scenario("pcm16-poly-null", v, NULL, 10, 1);
	}
	return 0;
}
