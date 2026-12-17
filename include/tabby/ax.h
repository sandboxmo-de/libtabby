/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Wii AX voice renderer: the DSP half of AX, for a host that runs the CPU half itself.
 *
 * The output rate is 32 kHz and work happens in frames of 96 samples. Once per frame the host
 * copies each voice's parameter block into a struct tabby_ax_voice, calls the render function,
 * and copies back what the DSP writes. Voices add into twelve 32-bit rows (main, aux A, B and C,
 * each with left, right and surround), the host runs its aux effects on the aux rows, and
 * tabby_ax_output_mix folds it all into 96 interleaved 16-bit stereo samples.
 *
 * Nothing here allocates or keeps global state. The caller owns every struct, and two calls can
 * run on different threads as long as they don't share a voice, a set of rows or an output
 * state. Field names follow the SDK's parameter block (AXPB) where one exists. */
#ifndef TABBY_AX_H
#define TABBY_AX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TABBY_AX_SAMPLE_RATE   32000
#define TABBY_AX_FRAME_SAMPLES 96

/* addr.format */
#define TABBY_AX_FORMAT_ADPCM 0x00
#define TABBY_AX_FORMAT_PCM16 0x0a
#define TABBY_AX_FORMAT_PCM8  0x19

/* src_select; any other value renders without rate conversion, like SRC_NONE */
#define TABBY_AX_SRC_POLYPHASE 0
#define TABBY_AX_SRC_LINEAR    1
#define TABBY_AX_SRC_NONE      2

/* The SDK's source types, the input to tabby_ax_src_select_for_type. */
enum tabby_ax_src_type {
	TABBY_AX_SRC_TYPE_NONE,
	TABBY_AX_SRC_TYPE_LINEAR,
	TABBY_AX_SRC_TYPE_4TAP_8K,
	TABBY_AX_SRC_TYPE_4TAP_12K,
	TABBY_AX_SRC_TYPE_4TAP_16K,
	TABBY_AX_SRC_TYPE_4TAP_AUTO
};

/* state */
#define TABBY_AX_STATE_STOP 0
#define TABBY_AX_STATE_RUN  1

/* type */
#define TABBY_AX_TYPE_NORMAL 0
#define TABBY_AX_TYPE_STREAM 1

/* mixer_ctrl. A DELTA bit turns on both the L and R rows of its bus and ramps them; a
 * DELTA_S bit does the same for the bus's surround row. */
#define TABBY_AX_MIX_L        0x00000001u
#define TABBY_AX_MIX_R        0x00000002u
#define TABBY_AX_MIX_DELTA    0x00000004u
#define TABBY_AX_MIX_S        0x00000008u
#define TABBY_AX_MIX_DELTA_S  0x00000010u
#define TABBY_AX_MIX_AL       0x00010000u
#define TABBY_AX_MIX_AR       0x00020000u
#define TABBY_AX_MIX_DELTA_A  0x00040000u
#define TABBY_AX_MIX_AS       0x00080000u
#define TABBY_AX_MIX_DELTA_AS 0x00100000u
#define TABBY_AX_MIX_BL       0x00200000u
#define TABBY_AX_MIX_BR       0x00400000u
#define TABBY_AX_MIX_DELTA_B  0x00800000u
#define TABBY_AX_MIX_BS       0x01000000u
#define TABBY_AX_MIX_DELTA_BS 0x02000000u
#define TABBY_AX_MIX_CL       0x04000000u
#define TABBY_AX_MIX_CR       0x08000000u
#define TABBY_AX_MIX_DELTA_C  0x10000000u
#define TABBY_AX_MIX_CS       0x20000000u
#define TABBY_AX_MIX_DELTA_CS 0x40000000u

/* Default memory masks: 32 MB of MEM1 and 64 MB of MEM2. */
#define TABBY_AX_MEM1_MASK 0x01ffffffu
#define TABBY_AX_MEM2_MASK 0x03ffffffu

/* Entries in a polyphase coefficient table: 4 sets of 128 phases of 4 taps. */
#define TABBY_AX_SRC_COEFS 2048

/* Row indices into struct tabby_ax_mix_bufs. */
enum tabby_ax_row {
	TABBY_AX_ROW_MAIN_L,
	TABBY_AX_ROW_MAIN_R,
	TABBY_AX_ROW_MAIN_S,
	TABBY_AX_ROW_AUX_A_L,
	TABBY_AX_ROW_AUX_A_R,
	TABBY_AX_ROW_AUX_A_S,
	TABBY_AX_ROW_AUX_B_L,
	TABBY_AX_ROW_AUX_B_R,
	TABBY_AX_ROW_AUX_B_S,
	TABBY_AX_ROW_AUX_C_L,
	TABBY_AX_ROW_AUX_C_R,
	TABBY_AX_ROW_AUX_C_S,
	TABBY_AX_ROWS
};

/* Output modes, as AXSetMode takes them. In DPL2 mode the aux C rows carry the right surround
 * channels instead of a third bus. */
enum tabby_ax_mode {
	TABBY_AX_MODE_STEREO,
	TABBY_AX_MODE_SURROUND,
	TABBY_AX_MODE_DPL2
};

struct tabby_ax_level {
	uint16_t vol;   /* 0x8000 is unity */
	uint16_t delta; /* added per sample while the row ramps; wraps, so it acts as signed */
};

/* AXPBMIX order. */
struct tabby_ax_voice_mix {
	struct tabby_ax_level l, r;
	struct tabby_ax_level aux_a_l, aux_a_r;
	struct tabby_ax_level aux_b_l, aux_b_r;
	struct tabby_ax_level aux_c_l, aux_c_r;
	struct tabby_ax_level s, aux_a_s, aux_b_s, aux_c_s;
};

/* AXPBDPOP order: the last sample each enabled row received. */
struct tabby_ax_voice_dpop {
	int16_t l, aux_a_l, aux_b_l, aux_c_l;
	int16_t r, aux_a_r, aux_b_r, aux_c_r;
	int16_t s, aux_a_s, aux_b_s, aux_c_s;
};

/* One voice. The comment on each field says who writes it. Addresses count samples for PCM
 * and nibbles for ADPCM, from physical address 0. */
struct tabby_ax_voice {
	uint16_t src_select;               /* host */
	uint16_t coef_select;              /* host */
	uint32_t mixer_ctrl;               /* host */
	uint16_t type;                     /* host */
	struct tabby_ax_voice_mix mix;     /* host; the renderer writes back ramped vol values */
	struct {
		uint16_t loop_flag;        /* host */
		uint16_t format;           /* host */
		uint32_t loop_addr;        /* host */
		uint32_t end_addr;         /* host; the last sample played */
		uint32_t cur_addr;         /* both */
	} addr;
	struct {
		int16_t coefs[16];         /* host; 8 predictor pairs */
		uint16_t gain;             /* host; never read */
		uint16_t pred_scale;       /* both */
		int16_t yn1, yn2;          /* both */
	} adpcm;
	struct {
		uint32_t ratio;            /* host; 16.16 input samples per output sample */
		uint16_t cur_addr_frac;    /* both */
		int16_t last_samples[4];   /* both; oldest first */
	} src;
	struct {
		uint16_t pred_scale;       /* host */
		int16_t yn1, yn2;          /* host */
	} adpcm_loop;
	struct {
		uint16_t on;               /* host */
		int16_t yn1;               /* both */
		uint16_t a0, b0;           /* host */
	} lpf;
	struct {
		uint16_t on;               /* host */
		int16_t xn1, xn2, yn1, yn2;        /* both */
		int16_t b0, b1, b2, a1, a2;        /* host; 2.14 fixed point */
	} biquad;
	uint16_t state;                    /* both */
	struct {
		uint16_t cur_volume;       /* both */
		int16_t cur_delta;         /* host */
	} ve;
	struct tabby_ax_voice_dpop dpop;   /* renderer */
};

/* Where sample memory is and how addresses map into it. With the default masks the host maps
 * 32 MB at mem_base and 64 MB at mem_base + 0x10000000. Smaller masks make reads wrap inside a
 * smaller mapping. A null src_coefs makes polyphase voices resample linearly. */
struct tabby_ax_render_ctx {
	const uint8_t *mem_base;
	uint32_t mem1_mask;
	uint32_t mem2_mask;
	const int16_t *src_coefs;
};

struct tabby_ax_mix_bufs {
	int32_t row[TABBY_AX_ROWS][TABBY_AX_FRAME_SAMPLES];
};

/* Starting value and per-sample step for one row (the SDK's depop setup). */
struct tabby_ax_row_init {
	int32_t value;
	int16_t delta;
};

struct tabby_ax_output_state {
	uint16_t last_master;
	uint16_t last_aux[3];
	uint16_t compressor_pos;
	int32_t surround[2][TABBY_AX_FRAME_SAMPLES];
};

/* What an aux bus returns: up to four rows (L, R, S, and in DPL2 mode the right surround) and
 * the bus's return volume. */
struct tabby_ax_aux_return {
	const int32_t *rows[4];
	uint16_t volume;
};

/* The compressor's gain ramps, 96 per frame: 11 attack ramps, then the release ramps. The
 * table needs (11 + release_frames) * 96 entries for the largest release_frames used. */
struct tabby_ax_compressor {
	const uint16_t *table;
	uint16_t threshold;
	uint16_t release_frames;
};

/* Built-in polyphase table, a Kaiser-windowed sinc low-pass of our own (not the DSP's). */
extern const int16_t tabby_ax_src_coefs_default[TABBY_AX_SRC_COEFS];

/* Converts a 4096-byte big-endian coefficient file, such as a dump of the DSP's table, into
 * out. The host reads the file; point ctx.src_coefs at out afterwards. */
void tabby_ax_src_coefs_from_be(int16_t out[TABBY_AX_SRC_COEFS], const uint8_t be[2 * TABBY_AX_SRC_COEFS]);

/* Default masks and the built-in table. */
void tabby_ax_render_ctx_init(struct tabby_ax_render_ctx *ctx, const uint8_t *mem_base);

/* Turns an SDK source type into src_select and coef_select. NONE and LINEAR leave
 * *coef_select alone. Types outside the enum are treated as 4TAP_16K. */
void tabby_ax_src_select_for_type(enum tabby_ax_src_type type, uint32_t ratio,
                                  uint16_t *src_select, uint16_t *coef_select);

void tabby_ax_mix_bufs_clear(struct tabby_ax_mix_bufs *bufs);
/* init may be null, which clears. A row whose init value is 0 is cleared. */
void tabby_ax_mix_bufs_setup(struct tabby_ax_mix_bufs *bufs,
                             const struct tabby_ax_row_init init[TABBY_AX_ROWS]);

/* Renders a whole frame: the same as tabby_ax_voice_render_part(v, ctx, bufs, 0, 96). */
void tabby_ax_voice_render(struct tabby_ax_voice *v, const struct tabby_ax_render_ctx *ctx,
                           struct tabby_ax_mix_bufs *bufs);

/* Renders count samples into the rows from sample offset on. Does nothing unless the voice is
 * running and 0 <= offset, 0 < count, offset + count <= 96. Everything carried between calls
 * lives in the voice, so a host can split a frame (for example into three 32-sample parts) and
 * change parameters in between. */
void tabby_ax_voice_render_part(struct tabby_ax_voice *v, const struct tabby_ax_render_ctx *ctx,
                                struct tabby_ax_mix_bufs *bufs, int offset, int count);

/* Decodes one 8-byte DSP-ADPCM frame (header byte, then 14 nibbles high first) into out,
 * updating the history in *yn1 and *yn2. */
void tabby_ax_adpcm_decode_frame(const uint8_t frame[8], const int16_t coefs[16],
                                 int16_t *yn1, int16_t *yn2, int16_t out[14]);

void tabby_ax_output_init(struct tabby_ax_output_state *st);

/* The rows an aux callback for bus 0, 1 or 2 (A, B, C) works on, as pointers into bufs. Unused
 * entries are null; bus C has none in DPL2 mode. */
void tabby_ax_aux_rows(struct tabby_ax_mix_bufs *bufs, int bus, int mode, int32_t *rows[4]);

/* Finishes a frame: surround fold, aux returns, compressor, master volume, then 192 s16 samples
 * (left first) into out. aux is null or an array of three buses; comp may be null. Changes the
 * main rows (and aux C L in DPL2 mode) in bufs. */
void tabby_ax_output_mix(struct tabby_ax_output_state *st, struct tabby_ax_mix_bufs *bufs,
                         const struct tabby_ax_aux_return *aux,
                         const struct tabby_ax_compressor *comp, uint16_t master_volume,
                         int mode, int16_t out[2 * TABBY_AX_FRAME_SAMPLES]);

#ifdef __cplusplus
}
#endif

#endif
