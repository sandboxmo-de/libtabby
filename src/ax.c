/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Wii AX voice renderer. Behaviour follows SPEC-ax; section numbers in the comments refer to it.
 *
 * Every sum that the DSP lets overflow is done in unsigned 32-bit arithmetic and converted back
 * with wrap32(), and every right shift of a signed value goes through asr32() or asr64(), so
 * nothing depends on signed overflow or on how the compiler shifts negative numbers. */

#include <string.h>

#include "tabby/ax.h"

#define FRAME TABBY_AX_FRAME_SAMPLES

/* x mod 2^32 as a signed value, without implementation-defined conversions. */
static int32_t wrap32(uint32_t x)
{
	if (x <= 0x7fffffffu)
		return (int32_t)x;
	return (int32_t)(x - 0x80000000u) - 0x7fffffff - 1;
}

/* Arithmetic right shifts that round toward minus infinity. */
static int32_t asr32(int32_t x, int n)
{
	return x < 0 ? ~(~x >> n) : x >> n;
}

static int64_t asr64(int64_t x, int n)
{
	return x < 0 ? ~(~x >> n) : x >> n;
}

static int32_t sat16(int64_t x)
{
	if (x < -32768)
		return -32768;
	if (x > 32767)
		return 32767;
	return (int32_t)x;
}

static int32_t sat15(int32_t x)
{
	if (x < -32767)
		return -32767;
	if (x > 32767)
		return 32767;
	return x;
}

/* One ADPCM sample from a nibble, with the history and pred/scale given (5.3). */
static int32_t adpcm_sample(int nibble, unsigned ps, const int16_t *coefs, int32_t yn1, int32_t yn2)
{
	int32_t n = nibble >= 8 ? nibble - 16 : nibble;
	int32_t scale = (int32_t)1 << (ps & 0xf);
	unsigned pair = (ps >> 4) & 7;
	int32_t c1 = coefs[2 * pair];
	int32_t c2 = coefs[2 * pair + 1];
	/* Each product fits in 32 bits; the sum can wrap when the history holds -32768. */
	int32_t p = wrap32(0x400u + (uint32_t)(c1 * yn1) + (uint32_t)(c2 * yn2));

	return sat15(scale * n + asr32(p, 11));
}

/* ---- Sample reader (5) ---- */

/* The per-sample helpers below are asked to inline. Each is called with a format or SRC mode
 * that is a constant at the call site, so inlining folds the format switch away and keeps the
 * reader's position and history in registers across the loop. */
#if defined(__GNUC__) || defined(__clang__)
#define ALWAYS_INLINE static inline __attribute__((always_inline))
#else
#define ALWAYS_INLINE static inline
#endif

struct reader {
	struct tabby_ax_voice *v;
	const uint8_t *mem_base;
	uint32_t mem1_mask, mem2_mask;
	uint32_t start, end, cur;
	int32_t yn1, yn2;
	unsigned ps;
	int stopped;
	int16_t coefs[16];
};

ALWAYS_INLINE uint8_t mem_byte(const struct reader *rd, uint32_t a)
{
	if (a & 0x10000000u)
		return rd->mem_base[(size_t)0x10000000u + (a & rd->mem2_mask)];
	return rd->mem_base[a & rd->mem1_mask];
}

static void reader_init(struct reader *rd, struct tabby_ax_voice *v,
                        const struct tabby_ax_render_ctx *ctx)
{
	rd->v = v;
	rd->mem_base = ctx->mem_base;
	rd->mem1_mask = ctx->mem1_mask;
	rd->mem2_mask = ctx->mem2_mask;
	rd->start = v->addr.loop_addr & 0x3fffffffu;
	rd->end = v->addr.end_addr & 0x3fffffffu;
	rd->cur = v->addr.cur_addr & 0xbfffffffu;
	rd->yn1 = v->adpcm.yn1;
	rd->yn2 = v->adpcm.yn2;
	rd->ps = v->adpcm.pred_scale & 0x7fu;
	rd->stopped = 0;
	memcpy(rd->coefs, v->adpcm.coefs, sizeof(rd->coefs));
}

/* The end event (5.4): an exact match only, so a voice already past it never loops. Kept out
 * of line, since it runs once per loop or end of the sample. */
static void reader_end(struct reader *rd)
{
	struct tabby_ax_voice *v = rd->v;

	rd->cur = rd->start;
	if (v->addr.loop_flag != 0) {
		rd->ps = v->adpcm_loop.pred_scale & 0x7fu;
		if (v->type != TABBY_AX_TYPE_STREAM) {
			rd->yn1 = v->adpcm_loop.yn1;
			rd->yn2 = v->adpcm_loop.yn2;
		}
	} else {
		v->state = TABBY_AX_STATE_STOP;
		rd->stopped = 1;
	}
}

ALWAYS_INLINE int32_t reader_read(struct reader *rd, uint16_t format)
{
	uint32_t step = 2;
	int32_t s = 0;

	if (rd->stopped)
		return 0;

	switch (format) {
	case TABBY_AX_FORMAT_ADPCM: {
		uint8_t b = mem_byte(rd, rd->cur >> 1);
		int nibble = (rd->cur & 1) ? (b & 0xf) : (b >> 4);

		s = adpcm_sample(nibble, rd->ps, rd->coefs, rd->yn1, rd->yn2);
		rd->yn2 = rd->yn1;
		rd->yn1 = s;
		rd->cur++;
		/* Two end alignments loop without an end event; otherwise the start of a new
		 * frame loads its header byte (all 8 bits) and skips it. */
		if ((rd->end & 0xf) == 0 && rd->cur == rd->end) {
			rd->cur = rd->start + 1;
		} else if ((rd->end & 0xf) == 1 && rd->cur == rd->end - 1) {
			rd->cur = rd->start;
		} else if ((rd->cur & 0xf) == 0) {
			rd->ps = mem_byte(rd, (rd->cur & ~(uint32_t)0xf) >> 1);
			rd->cur += 2;
			step = 4;
		}
		break;
	}
	case TABBY_AX_FORMAT_PCM16: {
		uint32_t a = rd->cur * 2;
		uint16_t w = (uint16_t)(mem_byte(rd, a) << 8 | mem_byte(rd, a + 1));

		s = w >= 0x8000 ? (int32_t)w - 0x10000 : (int32_t)w;
		rd->yn2 = rd->yn1;
		rd->yn1 = s;
		rd->cur++;
		break;
	}
	case TABBY_AX_FORMAT_PCM8: {
		uint8_t b = mem_byte(rd, rd->cur);

		s = b >= 0x80 ? ((int32_t)b - 0x100) * 256 : (int32_t)b * 256;
		rd->yn2 = rd->yn1;
		rd->yn1 = s;
		rd->cur++;
		break;
	}
	default:
		rd->cur++;
		break;
	}

	if (rd->cur == rd->end + step - 1)
		reader_end(rd);
	rd->cur &= 0xbfffffffu;
	return s;
}

/* ---- Rate conversion (6) ---- */

#define SRC_MODE_POLYPHASE 0
#define SRC_MODE_LINEAR    1
#define SRC_MODE_NONE      2

/* One block of output for a given format and SRC mode. Both are constants at every call, so
 * each call becomes its own loop with the reader state in locals. */
ALWAYS_INLINE void resample_block(struct reader *rdp, uint16_t format, int mode,
                                  const int16_t *set, uint32_t ratio, int32_t w[4],
                                  uint32_t *posp, int32_t *out, int count)
{
	struct reader rd = *rdp;
	int32_t w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3];
	uint32_t pos = *posp;
	int i;

	for (i = 0; i < count; i++) {
		if (mode == SRC_MODE_NONE) {
			int32_t s = reader_read(&rd, format);

			w0 = w1;
			w1 = w2;
			w2 = w3;
			w3 = s;
			out[i] = s;
			continue;
		}
		pos += ratio;
		while (pos >= 0x10000u) {
			int32_t s = reader_read(&rd, format);

			w0 = w1;
			w1 = w2;
			w2 = w3;
			w3 = s;
			pos -= 0x10000u;
		}
		if (mode == SRC_MODE_POLYPHASE) {
			const int16_t *c = set + 4 * (pos >> 9);
			int64_t sum = (int64_t)w0 * c[0] + (int64_t)w1 * c[1]
			            + (int64_t)w2 * c[2] + (int64_t)w3 * c[3];

			out[i] = sat16(asr64(sum, 15));
		} else {
			/* Linear interpolation between the two oldest samples of the window. */
			if (pos == 0)
				out[i] = w0;
			else
				out[i] = (int32_t)asr64((int64_t)w0 * (int64_t)(0x10000u - pos)
				                        + (int64_t)w1 * (int64_t)pos, 16);
		}
	}
	w[0] = w0;
	w[1] = w1;
	w[2] = w2;
	w[3] = w3;
	*posp = pos;
	*rdp = rd;
}

ALWAYS_INLINE void resample_mode(struct reader *rd, uint16_t format, int mode,
                                 const int16_t *set, uint32_t ratio, int32_t w[4],
                                 uint32_t *pos, int32_t *out, int count)
{
	switch (format) {
	case TABBY_AX_FORMAT_ADPCM:
		resample_block(rd, TABBY_AX_FORMAT_ADPCM, mode, set, ratio, w, pos, out, count);
		break;
	case TABBY_AX_FORMAT_PCM16:
		resample_block(rd, TABBY_AX_FORMAT_PCM16, mode, set, ratio, w, pos, out, count);
		break;
	case TABBY_AX_FORMAT_PCM8:
		resample_block(rd, TABBY_AX_FORMAT_PCM8, mode, set, ratio, w, pos, out, count);
		break;
	default:
		resample_block(rd, 0xffffu, mode, set, ratio, w, pos, out, count);
		break;
	}
}

static void resample(struct tabby_ax_voice *v, const struct tabby_ax_render_ctx *ctx,
                     struct reader *rd, uint16_t format, int32_t *out, int count)
{
	int32_t w[4];
	uint32_t pos = v->src.cur_addr_frac;
	uint32_t ratio = v->src.ratio;
	int j;

	for (j = 0; j < 4; j++)
		w[j] = v->src.last_samples[j];

	if (v->src_select == TABBY_AX_SRC_POLYPHASE && ctx->src_coefs != NULL)
		resample_mode(rd, format, SRC_MODE_POLYPHASE,
		              ctx->src_coefs + 512 * (v->coef_select & 3), ratio, w, &pos, out, count);
	else if (v->src_select == TABBY_AX_SRC_POLYPHASE || v->src_select == TABBY_AX_SRC_LINEAR)
		resample_mode(rd, format, SRC_MODE_LINEAR, NULL, ratio, w, &pos, out, count);
	else
		resample_mode(rd, format, SRC_MODE_NONE, NULL, ratio, w, &pos, out, count);

	for (j = 0; j < 4; j++)
		v->src.last_samples[j] = (int16_t)w[j];
	v->src.cur_addr_frac = (uint16_t)(pos & 0xffffu);
}

/* ---- Envelope and filters (7) ---- */

static void envelope(struct tabby_ax_voice *v, int32_t *x, int count)
{
	uint16_t vol = v->ve.cur_volume;
	uint16_t delta = (uint16_t)v->ve.cur_delta;
	int i;

	for (i = 0; i < count; i++) {
		x[i] = sat16(asr64((int64_t)x[i] * vol, 15));
		vol = (uint16_t)(vol + delta);
	}
	v->ve.cur_volume = vol;
}

static void lowpass(struct tabby_ax_voice *v, int32_t *x, int count)
{
	int64_t a0 = v->lpf.a0, b0 = v->lpf.b0;
	int32_t y = v->lpf.yn1;
	int i;

	for (i = 0; i < count; i++) {
		uint32_t sum = (uint32_t)(a0 * x[i]) + (uint32_t)(b0 * y);

		y = sat16(asr32(wrap32(sum), 15));
		x[i] = y;
	}
	v->lpf.yn1 = (int16_t)y;
}

static void biquad(struct tabby_ax_voice *v, int32_t *x, int count)
{
	int64_t b0 = v->biquad.b0, b1 = v->biquad.b1, b2 = v->biquad.b2;
	int64_t a1 = v->biquad.a1, a2 = v->biquad.a2;
	int32_t xn1 = v->biquad.xn1, xn2 = v->biquad.xn2;
	int32_t yn1 = v->biquad.yn1, yn2 = v->biquad.yn2;
	int i;

	for (i = 0; i < count; i++) {
		/* The coefficients are 2.14, hence the factor 4. Rounding is half to even. */
		int64_t t = 4 * (b0 * x[i] + b1 * xn1 + b2 * xn2 + a1 * yn1 + a2 * yn2);
		int64_t r = ((uint64_t)t & 0x10000u) ? 0x8000 : 0x7fff;
		int32_t y = sat16(asr64(t + r, 16));

		xn2 = xn1;
		yn2 = yn1;
		xn1 = x[i];
		yn1 = y;
		x[i] = y;
	}
	v->biquad.xn1 = (int16_t)xn1;
	v->biquad.xn2 = (int16_t)xn2;
	v->biquad.yn1 = (int16_t)yn1;
	v->biquad.yn2 = (int16_t)yn2;
}

/* ---- Mixing (8) ---- */

static void mix_row(int32_t *row, const int32_t *x, int count, struct tabby_ax_level *lv,
                    int ramp, int16_t *dpop)
{
	uint16_t vol = lv->vol;
	uint16_t d = ramp ? lv->delta : 0;
	int32_t s = 0;
	int i;

	for (i = 0; i < count; i++) {
		s = sat16(asr64((int64_t)x[i] * vol, 15));
		row[i] = wrap32((uint32_t)row[i] + (uint32_t)s);
		vol = (uint16_t)(vol + d);
	}
	*dpop = (int16_t)s;
	lv->vol = vol;
}

static void mix_voice(struct tabby_ax_voice *v, struct tabby_ax_mix_bufs *bufs,
                      const int32_t *x, int offset, int count)
{
	/* Levels and dpop slots in row order (main, A, B, C; each L, R, S). */
	struct tabby_ax_level *const lv[TABBY_AX_ROWS] = {
		&v->mix.l, &v->mix.r, &v->mix.s,
		&v->mix.aux_a_l, &v->mix.aux_a_r, &v->mix.aux_a_s,
		&v->mix.aux_b_l, &v->mix.aux_b_r, &v->mix.aux_b_s,
		&v->mix.aux_c_l, &v->mix.aux_c_r, &v->mix.aux_c_s,
	};
	int16_t *const dp[TABBY_AX_ROWS] = {
		&v->dpop.l, &v->dpop.r, &v->dpop.s,
		&v->dpop.aux_a_l, &v->dpop.aux_a_r, &v->dpop.aux_a_s,
		&v->dpop.aux_b_l, &v->dpop.aux_b_r, &v->dpop.aux_b_s,
		&v->dpop.aux_c_l, &v->dpop.aux_c_r, &v->dpop.aux_c_s,
	};
	/* Each bus uses the same five bits (L, R, DELTA, S, DELTA_S), at these positions. */
	static const unsigned shift[4] = { 0, 16, 21, 26 };
	int bus;

	for (bus = 0; bus < 4; bus++) {
		unsigned bits = (unsigned)(v->mixer_ctrl >> shift[bus]) & 0x1fu;
		int r0 = 3 * bus;

		if (bits & 0x05u)
			mix_row(bufs->row[r0] + offset, x, count, lv[r0], (bits & 0x04u) != 0, dp[r0]);
		if (bits & 0x06u)
			mix_row(bufs->row[r0 + 1] + offset, x, count, lv[r0 + 1], (bits & 0x04u) != 0,
			        dp[r0 + 1]);
		if (bits & 0x18u)
			mix_row(bufs->row[r0 + 2] + offset, x, count, lv[r0 + 2], (bits & 0x10u) != 0,
			        dp[r0 + 2]);
	}
}

/* ---- Rendering a voice (4) ---- */

void tabby_ax_voice_render_part(struct tabby_ax_voice *v, const struct tabby_ax_render_ctx *ctx,
                                struct tabby_ax_mix_bufs *bufs, int offset, int count)
{
	struct reader rd;
	int32_t x[FRAME];

	if (v->state != TABBY_AX_STATE_RUN)
		return;
	if (count <= 0 || offset < 0 || count > FRAME - offset)
		return;

	reader_init(&rd, v, ctx);
	resample(v, ctx, &rd, v->addr.format, x, count);
	v->addr.cur_addr = rd.cur;
	v->adpcm.yn1 = (int16_t)rd.yn1;
	v->adpcm.yn2 = (int16_t)rd.yn2;
	v->adpcm.pred_scale = (uint16_t)rd.ps;

	envelope(v, x, count);
	if (v->lpf.on != 0)
		lowpass(v, x, count);
	if (v->biquad.on != 0)
		biquad(v, x, count);
	mix_voice(v, bufs, x, offset, count);
}

void tabby_ax_voice_render(struct tabby_ax_voice *v, const struct tabby_ax_render_ctx *ctx,
                           struct tabby_ax_mix_bufs *bufs)
{
	tabby_ax_voice_render_part(v, ctx, bufs, 0, FRAME);
}

/* ---- Rows (8.4) ---- */

void tabby_ax_mix_bufs_clear(struct tabby_ax_mix_bufs *bufs)
{
	memset(bufs, 0, sizeof(*bufs));
}

void tabby_ax_mix_bufs_setup(struct tabby_ax_mix_bufs *bufs,
                             const struct tabby_ax_row_init init[TABBY_AX_ROWS])
{
	int r, i;

	tabby_ax_mix_bufs_clear(bufs);
	if (init == NULL)
		return;
	for (r = 0; r < TABBY_AX_ROWS; r++) {
		if (init[r].value == 0)
			continue;
		for (i = 0; i < FRAME; i++)
			bufs->row[r][i] = wrap32((uint32_t)init[r].value + (uint32_t)(i * init[r].delta));
	}
}

/* ---- Output stage (9) ---- */

void tabby_ax_output_init(struct tabby_ax_output_state *st)
{
	memset(st, 0, sizeof(*st));
	st->last_master = 0x8000;
	st->last_aux[0] = st->last_aux[1] = st->last_aux[2] = 0x8000;
}

void tabby_ax_aux_rows(struct tabby_ax_mix_bufs *bufs, int bus, int mode, int32_t *rows[4])
{
	rows[0] = rows[1] = rows[2] = rows[3] = NULL;
	if (bus < 0 || bus > 2 || (mode == TABBY_AX_MODE_DPL2 && bus == 2))
		return;
	rows[0] = bufs->row[TABBY_AX_ROW_AUX_A_L + 3 * bus];
	rows[1] = bufs->row[TABBY_AX_ROW_AUX_A_R + 3 * bus];
	rows[2] = bufs->row[TABBY_AX_ROW_AUX_A_S + 3 * bus];
	if (mode == TABBY_AX_MODE_DPL2)
		rows[3] = bufs->row[bus == 0 ? TABBY_AX_ROW_AUX_C_R : TABBY_AX_ROW_AUX_C_S];
}

/* A 96-step volume ramp from a to b, accumulated in binary32 (9.4). Every operation has to
 * round to single precision; an integer or double ramp gives different values. */
static void volume_ramp(uint16_t a, uint16_t b, uint16_t g[FRAME])
{
	float step = (float)((int32_t)b - (int32_t)a) / 96.0f;
	float f = (float)a;
	int i;

	for (i = 0; i < FRAME; i++) {
		f = f + step;
		g[i] = (uint16_t)(int32_t)f;
	}
}

static void add_scaled(int32_t *dst, const int32_t *src, const uint16_t g[FRAME])
{
	int i;

	for (i = 0; i < FRAME; i++) {
		int32_t s = wrap32((uint32_t)asr64((int64_t)src[i] * g[i], 15));

		dst[i] = wrap32((uint32_t)dst[i] + (uint32_t)s);
	}
}

static int over_threshold(int32_t x, uint16_t threshold)
{
	/* -2^31 counts as not over, as its absolute value stays negative in the reference. */
	if (x == INT32_MIN)
		return 0;
	return (x < 0 ? -x : x) > (int32_t)threshold;
}

static void compressor(struct tabby_ax_output_state *st, const struct tabby_ax_compressor *comp,
                       int32_t *l, int32_t *r)
{
	const uint16_t *ramp = NULL;
	unsigned pos = st->compressor_pos;
	int triggered = 0;
	int i;

	for (i = 0; i < FRAME; i++) {
		if (over_threshold(l[i], comp->threshold) || over_threshold(r[i], comp->threshold)) {
			triggered = 1;
			break;
		}
	}
	if (triggered) {
		/* The attack ramp depends on how far the release had got. */
		ramp = comp->table + (size_t)pos * FRAME;
		pos = comp->release_frames;
	} else if (pos > 0) {
		pos--;
		ramp = comp->table + (size_t)(11 + pos) * FRAME;
	}
	st->compressor_pos = (uint16_t)pos;
	if (ramp == NULL)
		return;
	for (i = 0; i < FRAME; i++) {
		l[i] = wrap32((uint32_t)asr64((int64_t)l[i] * ramp[i], 15));
		r[i] = wrap32((uint32_t)asr64((int64_t)r[i] * ramp[i], 15));
	}
}

void tabby_ax_output_mix(struct tabby_ax_output_state *st, struct tabby_ax_mix_bufs *bufs,
                         const struct tabby_ax_aux_return *aux,
                         const struct tabby_ax_compressor *comp, uint16_t master_volume,
                         int mode, int16_t out[2 * TABBY_AX_FRAME_SAMPLES])
{
	int32_t *l = bufs->row[TABBY_AX_ROW_MAIN_L];
	int32_t *r = bufs->row[TABBY_AX_ROW_MAIN_R];
	int32_t *s = bufs->row[TABBY_AX_ROW_MAIN_S];
	int32_t *cl = bufs->row[TABBY_AX_ROW_AUX_C_L];
	int dpl2 = mode == TABBY_AX_MODE_DPL2;
	uint16_t g[FRAME];
	int i, bus;

	/* Fold in the surround rows the previous frame left behind. */
	for (i = 0; i < FRAME; i++) {
		uint32_t s0 = (uint32_t)st->surround[0][i];

		if (mode == TABBY_AX_MODE_SURROUND) {
			l[i] = wrap32((uint32_t)l[i] - s0);
			r[i] = wrap32((uint32_t)r[i] - s0);
		} else if (dpl2) {
			l[i] = wrap32((uint32_t)l[i] + s0);
			r[i] = wrap32((uint32_t)r[i] - (uint32_t)st->surround[1][i]);
		} else {
			l[i] = wrap32((uint32_t)l[i] + s0);
			r[i] = wrap32((uint32_t)r[i] + s0);
		}
	}

	if (aux != NULL) {
		for (bus = 0; bus < 3; bus++) {
			const struct tabby_ax_aux_return *a = &aux[bus];

			if (dpl2 && bus == 2)
				continue;
			if (!a->rows[0] && !a->rows[1] && !a->rows[2] && !a->rows[3])
				continue;
			volume_ramp(st->last_aux[bus], a->volume, g);
			st->last_aux[bus] = a->volume;
			if (a->rows[0])
				add_scaled(l, a->rows[0], g);
			if (a->rows[1])
				add_scaled(r, a->rows[1], g);
			if (a->rows[2])
				add_scaled(s, a->rows[2], g);
			if (dpl2 && a->rows[3])
				add_scaled(cl, a->rows[3], g);
		}
	}

	if (comp != NULL && comp->table != NULL)
		compressor(st, comp, l, r);

	memcpy(st->surround[0], s, sizeof(st->surround[0]));
	if (dpl2)
		memcpy(st->surround[1], cl, sizeof(st->surround[1]));

	volume_ramp(st->last_master, master_volume, g);
	st->last_master = master_volume;
	for (i = 0; i < FRAME; i++) {
		l[i] = sat16(asr64((int64_t)l[i] * g[i], 15));
		r[i] = sat16(asr64((int64_t)r[i] * g[i], 15));
		out[2 * i] = (int16_t)l[i];
		out[2 * i + 1] = (int16_t)r[i];
	}
}

/* ---- Helpers (10.2, 11) ---- */

void tabby_ax_src_coefs_from_be(int16_t out[TABBY_AX_SRC_COEFS],
                                const uint8_t be[2 * TABBY_AX_SRC_COEFS])
{
	int i;

	for (i = 0; i < TABBY_AX_SRC_COEFS; i++) {
		int32_t w = (int32_t)be[2 * i] << 8 | be[2 * i + 1];

		out[i] = (int16_t)(w >= 0x8000 ? w - 0x10000 : w);
	}
}

void tabby_ax_render_ctx_init(struct tabby_ax_render_ctx *ctx, const uint8_t *mem_base)
{
	ctx->mem_base = mem_base;
	ctx->mem1_mask = TABBY_AX_MEM1_MASK;
	ctx->mem2_mask = TABBY_AX_MEM2_MASK;
	ctx->src_coefs = tabby_ax_src_coefs_default;
}

void tabby_ax_src_select_for_type(enum tabby_ax_src_type type, uint32_t ratio,
                                  uint16_t *src_select, uint16_t *coef_select)
{
	int t = (int)type;

	if (t == TABBY_AX_SRC_TYPE_4TAP_AUTO) {
		if ((uint64_t)ratio * 3 > (uint64_t)4 * 0x10000)
			t = TABBY_AX_SRC_TYPE_4TAP_8K;
		else if (ratio > 0x10000u)
			t = TABBY_AX_SRC_TYPE_4TAP_12K;
		else
			t = TABBY_AX_SRC_TYPE_4TAP_16K;
	}
	switch (t) {
	case TABBY_AX_SRC_TYPE_NONE:
		*src_select = TABBY_AX_SRC_NONE;
		break;
	case TABBY_AX_SRC_TYPE_LINEAR:
		*src_select = TABBY_AX_SRC_LINEAR;
		break;
	case TABBY_AX_SRC_TYPE_4TAP_8K:
		*src_select = TABBY_AX_SRC_POLYPHASE;
		*coef_select = 0;
		break;
	case TABBY_AX_SRC_TYPE_4TAP_12K:
		*src_select = TABBY_AX_SRC_POLYPHASE;
		*coef_select = 1;
		break;
	default:
		*src_select = TABBY_AX_SRC_POLYPHASE;
		*coef_select = 2;
		break;
	}
}

void tabby_ax_adpcm_decode_frame(const uint8_t frame[8], const int16_t coefs[16],
                                 int16_t *yn1, int16_t *yn2, int16_t out[14])
{
	unsigned ps = frame[0];
	int32_t y1 = *yn1, y2 = *yn2;
	int i;

	for (i = 0; i < 14; i++) {
		uint8_t b = frame[1 + i / 2];
		int nibble = (i & 1) ? (b & 0xf) : (b >> 4);
		int32_t s = adpcm_sample(nibble, ps, coefs, y1, y2);

		y2 = y1;
		y1 = s;
		out[i] = (int16_t)s;
	}
	*yn1 = (int16_t)y1;
	*yn2 = (int16_t)y2;
}
