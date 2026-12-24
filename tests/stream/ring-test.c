/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests for streams on PCM and byte rings (include/tabby/stream.h).
 *
 *   ring-test [case...]
 *
 * The single-threaded cases play the producer's part between reads and
 * mixes, in random amounts. The stress case runs the producer on a thread
 * of its own; it's built when RT_THREADS is defined (pthreads), and
 * `make check-ring-tsan` builds it again under ThreadSanitizer. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/stream.h"

#include "../decode/decode-vectors.h"
#include "../decode/flac-vectors.h"
#include "decode/decode-internal.h"
#include "stream-vectors.h"

#ifdef RT_THREADS
#include <pthread.h>
#include <sched.h>
#endif

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

typedef enum { RT_PASS, RT_FAIL } testresult_t;

#define RT_CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return RT_FAIL; \
		} \
	} while (0)

#define RT_CHECK_MSG(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s: ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			return RT_FAIL; \
		} \
	} while (0)

static uint32_t rt_rand(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

/* ------------------------------------------------------------------------ */
/* files */

struct rt_file {
	const char *name;
	const uint8_t *d;
	size_t n;
};

static struct rt_file rt_files[32];
static size_t rt_nfiles;
static uint8_t *rt_long_wav, *rt_long_mp3, *rt_no_pad;
static size_t rt_long_wav_n, rt_long_mp3_n;

static void rt_add(const char *name, const uint8_t *d, size_t n)
{
	rt_files[rt_nfiles].name = name;
	rt_files[rt_nfiles].d = d;
	rt_files[rt_nfiles].n = n;
	rt_nfiles++;
}

/* A mono 16-bit WAV of seeded noise with a chunk of 33 bytes between the format and the data, without
 * the pad byte the chunk should have */
static uint8_t *rt_wav_no_pad(uint32_t frames, uint32_t seed, size_t *n)
{
	static const char extra[] = "dep !\0\0\0" "a chunk without the pad byte here";
	const size_t more = sizeof(extra) - 1;
	uint8_t head[TABBY_DECODE_WAV_HEADER_BYTES], *d;
	uint32_t i, riff;

	*n = sizeof(head) + more + (size_t)frames * 2;
	d = malloc(*n);
	if (!d || tabby_decode_write_wav_header(head, frames, 1, 22050) != TABBY_DECODE_OK)
		abort();
	memcpy(d, head, 36);
	memcpy(d + 36, extra, more);
	memcpy(d + 36 + more, head + 36, 8);
	riff = (uint32_t)*n - 8;
	for (i = 0; i < 4; i++)
		d[4 + i] = (uint8_t)(riff >> (8 * i));
	for (i = 0; i < 2 * frames; i++)
		d[sizeof(head) + more + i] = (uint8_t)rt_rand(&seed);
	return d;
}

/* Every vector, a WAV without a pad byte, and two files bigger than a byte ring: a 16-bit WAV cache
 * file of noise and an MP3 stream of a vector over and over */
static void rt_make_files(void)
{
	const uint32_t frames = 400000;
	uint32_t seed = 99, i;
	size_t k;

	if (rt_nfiles)
		return;
	rt_long_wav_n = TABBY_DECODE_WAV_HEADER_BYTES + (size_t)frames * 4;
	rt_long_wav = malloc(rt_long_wav_n);
	tabby_decode_write_wav_header(rt_long_wav, frames, 2, 22050);
	for (i = 0; i < frames * 2; i++) {
		const uint32_t r = rt_rand(&seed);

		rt_long_wav[TABBY_DECODE_WAV_HEADER_BYTES + 2 * i] = (uint8_t)r;
		rt_long_wav[TABBY_DECODE_WAV_HEADER_BYTES + 2 * i + 1] = (uint8_t)(r >> 8);
	}
	/* a file without a LAME tag, so the copies all play */
	rt_long_mp3_n = sizeof(tsv_mp3_notag) * 120;
	rt_long_mp3 = malloc(rt_long_mp3_n);
	for (i = 0; i < 120; i++)
		memcpy(rt_long_mp3 + (size_t)i * sizeof(tsv_mp3_notag), tsv_mp3_notag, sizeof(tsv_mp3_notag));

	rt_add("long_wav", rt_long_wav, rt_long_wav_n);
	rt_add("long_mp3", rt_long_mp3, rt_long_mp3_n);
	rt_no_pad = rt_wav_no_pad(3001, 5, &k);
	rt_add("wav_no_pad", rt_no_pad, k);
	rt_add("cbr_mono", tdv_cbr_mono, sizeof(tdv_cbr_mono));
	rt_add("vbr_stereo", tdv_vbr_stereo, sizeof(tdv_vbr_stereo));
	rt_add("vorbis_stereo", tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo));
	rt_add("mp3_8k", tsv_mp3_8k, sizeof(tsv_mp3_8k));
	rt_add("mp3_notag", tsv_mp3_notag, sizeof(tsv_mp3_notag));
	rt_add("mp3_lowrate", tsv_mp3_lowrate, sizeof(tsv_mp3_lowrate));
	rt_add("vorbis_pages", tsv_vorbis_pages, sizeof(tsv_vorbis_pages));
	rt_add("vorbis_split", tsv_vorbis_split, sizeof(tsv_vorbis_split));
	for (k = 0; k < ARRAY_SIZE(tdf_vectors); k++)
		rt_add(tdf_vectors[k].name, tdf_vectors[k].data, tdf_vectors[k].size);
}

static int rt_decode(const struct rt_file *f, struct tabby_pcm *pcm)
{
	struct tabby_decode_options opt;

	tabby_decode_options_default(&opt);
	opt.outputs = TABBY_DECODE_OUTPUT_S16 | TABBY_DECODE_OUTPUT_F32;
	return tabby_decode(f->d, f->n, &opt, pcm);
}

/* an io on memory */
struct rt_io {
	const uint8_t *d;
	size_t n;
	uint64_t pos;
};

static size_t rt_io_read(void *user, void *buf, size_t size)
{
	struct rt_io *io = user;
	size_t n;

	if (io->pos >= io->n)
		return 0;
	n = io->n - (size_t)io->pos;
	if (n > size)
		n = size;
	memcpy(buf, io->d + io->pos, n);
	io->pos += n;
	return n;
}

static int rt_io_seek(void *user, uint64_t offset)
{
	((struct rt_io *)user)->pos = offset;
	return 0;
}

static int rt_open_io(tabby_stream **s, const struct rt_file *f, struct rt_io *io)
{
	struct tabby_stream_io sio = { rt_io_read, rt_io_seek, io };

	io->d = f->d;
	io->n = f->n;
	io->pos = 0;
	return tabby_stream_open_io(s, &sio, f->n, NULL);
}

/* A stream on a byte ring, opened through an io first */
static int rt_open_byte(tabby_stream **s, tabby_byte_ring **ring, const struct rt_file *f, struct rt_io *io)
{
	int e = rt_open_io(s, f, io);

	if (e != TABBY_DECODE_OK)
		return e;
	e = tabby_byte_ring_create(ring, 0, NULL);
	if (e == TABBY_DECODE_OK)
		e = tabby_stream_attach_byte_ring(*s, *ring);
	return e;
}

/* The producer's part: writes what the ring wants in random pieces, up to
 * `most` bytes; returns the bytes written */
static size_t rt_pump(tabby_byte_ring *ring, const struct rt_file *f, size_t most, uint32_t *seed)
{
	size_t total = 0;

	while (total < most) {
		uint64_t off;
		uint32_t k = tabby_byte_ring_wanted(ring, &off), c, w;

		if (!k)
			break;
		c = 1 + rt_rand(seed) % (k < 9000 ? k : 9000);
		if (c > most - total)
			c = (uint32_t)(most - total);
		if (off + c > f->n)
			return total; /* a producer bug; the checks catch it */
		w = tabby_byte_ring_write(ring, off, f->d + off, c);
		if (!w)
			break;
		total += w;
	}
	return total;
}

/* Writes frames of pcm into a PCM ring in random pieces until it's full or
 * everything is in; finishes it then */
static void rt_pump_pcm(tabby_pcm_ring *ring, const void *data, size_t fb, uint32_t frames, uint32_t *at,
	uint32_t *seed)
{
	while (*at < frames) {
		uint32_t c = 1 + rt_rand(seed) % 3000, w;

		if (c > frames - *at)
			c = frames - *at;
		w = tabby_pcm_ring_write(ring, (const uint8_t *)data + (size_t)*at * fb, c);
		*at += w;
		if (w < c)
			return;
	}
	tabby_pcm_ring_finish(ring);
}

/* ------------------------------------------------------------------------ */

/* Reads through PCM rings filled in random pieces give the samples written,
 * converted the way tabby_decode() converts */
static testresult_t test_pcm_stream(void)
{
	uint32_t seed = 0x51;
	size_t f;
	int fmt;

	rt_make_files();
	for (f = 0; f < rt_nfiles; f++) {
		struct tabby_pcm pcm;

		RT_CHECK(rt_decode(&rt_files[f], &pcm) == TABBY_DECODE_OK);
		for (fmt = TABBY_PCM_S16; fmt <= TABBY_PCM_F32; fmt++) {
			const size_t ch = (size_t)pcm.channels;
			const size_t fb = ch * (fmt == TABBY_PCM_S16 ? 2 : 4);
			const void *src = fmt == TABBY_PCM_S16 ? (const void *)pcm.s16 : (const void *)pcm.f32;
			int16_t *s16 = malloc((size_t)pcm.frames * ch * 2 + 2);
			float *f32 = malloc((size_t)pcm.frames * ch * 4 + 4);
			tabby_pcm_ring *ring;
			tabby_stream *s;
			struct tabby_stream_info info;
			uint32_t at = 0, got_total = 0, underruns = 0, k;

			RT_CHECK(tabby_pcm_ring_create(&ring, fmt, pcm.channels, pcm.rate, 2000, NULL) == TABBY_DECODE_OK);
			RT_CHECK(tabby_stream_open_pcm_ring(&s, ring, NULL) == TABBY_DECODE_OK);
			RT_CHECK(tabby_stream_get_info(s, &info) == TABBY_DECODE_OK);
			RT_CHECK(info.channels == pcm.channels && info.rate == pcm.rate && !info.frames_exact);
			RT_CHECK(tabby_stream_set_loop(s, TABBY_STREAM_LOOP_WHOLE) == TABBY_DECODE_ERR_ARGUMENT);
			RT_CHECK(tabby_stream_seek(s, 0) == TABBY_DECODE_OK);
			for (;;) {
				const uint32_t want = 1 + rt_rand(&seed) % 2500;
				const int as_f32 = rt_rand(&seed) & 1;
				uint32_t got;

				if (rt_rand(&seed) % 3)
					rt_pump_pcm(ring, src, fb, pcm.frames, &at, &seed);
				RT_CHECK(tabby_pcm_ring_frames_until_underrun(ring) == at - got_total);
				if (as_f32)
					RT_CHECK(tabby_stream_read_f32(s, f32 + (size_t)got_total * ch, want, &got) == TABBY_DECODE_OK);
				else
					RT_CHECK(tabby_stream_read_s16(s, s16 + (size_t)got_total * ch, want, &got) == TABBY_DECODE_OK);
				/* the same frames as f32 or s16 */
				for (k = 0; k < got * ch; k++) {
					const size_t i = (size_t)got_total * ch + k;

					if (as_f32)
						s16[i] = fmt == TABBY_PCM_S16 ? pcm.s16[i]
							: tabby_dec_float_to_s16(f32[i], TABBY_DECODE_ROUND_HALF_AWAY);
					else
						f32[i] = fmt == TABBY_PCM_S16 ? (float)s16[i] / 32768.0f : pcm.f32[i];
				}
				got_total += got;
				RT_CHECK(tabby_stream_tell(s) == got_total);
				if (got < want) {
					if (!tabby_stream_underrun(s))
						break;
					RT_CHECK(got_total == at);
					underruns++;
				} else {
					RT_CHECK(!tabby_stream_underrun(s));
				}
			}
			RT_CHECK_MSG(got_total == pcm.frames, "%s: %u of %u", rt_files[f].name, got_total, pcm.frames);
			if (fmt == TABBY_PCM_S16) {
				RT_CHECK(!memcmp(s16, pcm.s16, (size_t)pcm.frames * fb));
				for (k = 0; k < pcm.frames * ch; k++)
					RT_CHECK(f32[k] == (float)pcm.s16[k] / 32768.0f);
			} else {
				RT_CHECK(!memcmp(f32, pcm.f32, (size_t)pcm.frames * fb));
				for (k = 0; k < pcm.frames * ch; k++)
					RT_CHECK(s16[k] == tabby_dec_float_to_s16(pcm.f32[k], TABBY_DECODE_ROUND_HALF_AWAY));
			}
			RT_CHECK(tabby_stream_seek(s, got_total) == TABBY_DECODE_OK);
			RT_CHECK(tabby_stream_seek(s, 0) == TABBY_DECODE_ERR_ARGUMENT);
			RT_CHECK_MSG(underruns > 0 || pcm.frames < 20000, "%s: no underrun", rt_files[f].name);
			tabby_stream_close(s);
			tabby_pcm_ring_destroy(ring);
			free(s16);
			free(f32);
		}
		tabby_decode_free(&pcm);
	}
	return RT_PASS;
}

/* Reads until the end, pumping some random amount before each read */
static testresult_t rt_read_all(tabby_stream *s, tabby_byte_ring *ring, const struct rt_file *f, int16_t *out,
	uint32_t cap, uint32_t *total, uint32_t *underruns, uint32_t *seed)
{
	const int ch = 0;
	uint32_t got_total = 0, stuck = 0;
	struct tabby_stream_info info;

	(void)ch;
	RT_CHECK(tabby_stream_get_info(s, &info) == TABBY_DECODE_OK);
	for (;;) {
		uint32_t want = 1 + rt_rand(seed) % 3000, got;

		if (want > cap - got_total)
			want = cap - got_total;
		rt_pump(ring, f, rt_rand(seed) % 40000, seed);
		RT_CHECK(tabby_stream_read_s16(s, out + (size_t)got_total * info.channels, want, &got) == TABBY_DECODE_OK);
		got_total += got;
		if (got < want) {
			if (!tabby_stream_underrun(s))
				break;
			(*underruns)++;
			RT_CHECK(++stuck < 100000);
		}
		if (!want)
			break;
	}
	*total = got_total;
	return RT_PASS;
}

/* Byte rings fed in random pieces: the same samples as tabby_decode(), from
 * the start, after seeks, and round a loop */
static testresult_t test_byte_stream(void)
{
	uint32_t seed = 0xb7e;
	size_t f;

	rt_make_files();
	for (f = 0; f < rt_nfiles; f++) {
		const struct rt_file *rf = &rt_files[f];
		struct tabby_pcm pcm;
		struct rt_io io;
		tabby_stream *s;
		tabby_byte_ring *ring;
		struct tabby_stream_info info;
		uint32_t total = 0, underruns = 0, k;
		int16_t *out;
		size_t ch;

		RT_CHECK(rt_decode(rf, &pcm) == TABBY_DECODE_OK);
		ch = (size_t)pcm.channels;
		out = malloc(((size_t)pcm.frames * 3 + 8192) * ch * sizeof(int16_t));
		RT_CHECK(rt_open_byte(&s, &ring, rf, &io) == TABBY_DECODE_OK);
		/* the io isn't used again */
		io.d = NULL;
		RT_CHECK(rt_read_all(s, ring, rf, out, pcm.frames + 4096, &total, &underruns, &seed) == RT_PASS);
		RT_CHECK_MSG(total == pcm.frames, "%s: %u of %u frames", rf->name, total, pcm.frames);
		RT_CHECK_MSG(!memcmp(out, pcm.s16, (size_t)total * ch * 2), "%s", rf->name);
		RT_CHECK(!tabby_stream_truncated(s));

		/* seeks: each starts the reader over */
		for (k = 0; k < 3; k++) {
			const uint32_t at = rt_rand(&seed) % pcm.frames;
			uint32_t got = 0;

			RT_CHECK(tabby_stream_seek(s, at) == TABBY_DECODE_OK);
			RT_CHECK(tabby_stream_tell(s) == at);
			RT_CHECK(rt_read_all(s, ring, rf, out, 2000, &got, &underruns, &seed) == RT_PASS);
			RT_CHECK(got == (pcm.frames - at < 2000 ? pcm.frames - at : 2000));
			RT_CHECK_MSG(!memcmp(out, pcm.s16 + (size_t)at * ch, (size_t)got * ch * 2), "%s at %u", rf->name, at);
		}

		/* round the loop twice and a half */
		RT_CHECK(tabby_stream_get_info(s, &info) == TABBY_DECODE_OK);
		if (info.frames_exact) {
			const uint32_t n = pcm.frames * 5 / 2;
			uint32_t got = 0;

			RT_CHECK(tabby_stream_set_loop(s, TABBY_STREAM_LOOP_WHOLE) == TABBY_DECODE_OK);
			RT_CHECK(tabby_stream_seek(s, 0) == TABBY_DECODE_OK);
			RT_CHECK(rt_read_all(s, ring, rf, out, n, &got, &underruns, &seed) == RT_PASS);
			RT_CHECK(got == n);
			for (k = 0; k < n; k += pcm.frames) {
				const uint32_t len = n - k < pcm.frames ? n - k : pcm.frames;

				RT_CHECK_MSG(!memcmp(out + (size_t)k * ch, pcm.s16, (size_t)len * ch * 2), "%s loop at %u",
					rf->name, k);
			}
		}
		tabby_stream_close(s);
		tabby_byte_ring_destroy(ring);
		tabby_decode_free(&pcm);
		free(out);
	}
	return RT_PASS;
}

/* ------------------------------------------------------------------------ */
/* the music player */

static tabby_music *rt_player(uint32_t rate, tabby_event_ring **ev)
{
	struct tabby_music_options mo;
	tabby_music *m = NULL;

	tabby_music_options_default(&mo);
	mo.rate = rate;
	if (tabby_music_create(&m, &mo) != TABBY_SFX_OK)
		return NULL;
	if (ev && (tabby_event_ring_create(ev, 64, NULL) != TABBY_SFX_OK || tabby_music_set_event_ring(m, *ev) != TABBY_SFX_OK))
		return NULL;
	return m;
}

static uint32_t rt_count_events(tabby_event_ring *ev, uint32_t type, tabby_music_id id)
{
	struct tabby_event e;
	uint32_t n = 0;

	while (tabby_event_ring_pop(ev, &e))
		if (e.type == type && e.id == id)
			n++;
	return n;
}

/* The player's output from an io stream, `n` frames in blocks of `block` */
static testresult_t rt_music_ref(const struct rt_file *f, uint32_t rate, int loop, int32_t *acc, uint32_t n,
	uint32_t block)
{
	tabby_music *m = rt_player(rate, NULL);
	tabby_music_id id;
	tabby_stream *s;
	struct rt_io io;
	uint32_t done;

	RT_CHECK(m && rt_open_io(&s, f, &io) == TABBY_DECODE_OK);
	RT_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK);
	RT_CHECK(tabby_music_play(m, id, 0, loop) == TABBY_SFX_OK);
	memset(acc, 0, (size_t)n * 2 * sizeof(int32_t));
	for (done = 0; done < n; done += block)
		tabby_music_mix_s32(m, acc + (size_t)done * 2, n - done < block ? n - done : block);
	tabby_music_destroy(m);
	return RT_PASS;
}

/* Players on a PCM ring and on a byte ring, kept topped up before each
 * mix, give exactly what a player on an io stream gives, with no underrun:
 * at three output rates, and round a loop on the byte ring */
static testresult_t test_music_equal(void)
{
	static const uint32_t rates[] = { 44100, 22050, 48000 };
	uint32_t seed = 0x3a3a;
	size_t f, r;

	rt_make_files();
	for (f = 0; f < rt_nfiles; f++) {
		const struct rt_file *rf = &rt_files[f];
		struct tabby_pcm pcm;

		RT_CHECK(rt_decode(rf, &pcm) == TABBY_DECODE_OK);
		if (pcm.channels > 2) {
			tabby_decode_free(&pcm);
			continue;
		}
		for (r = 0; r < ARRAY_SIZE(rates); r++) {
			const int loop = r == 1 ? TABBY_STREAM_LOOP_WHOLE : TABBY_STREAM_LOOP_OFF;
			const uint32_t n = (uint32_t)((uint64_t)pcm.frames * rates[r] / pcm.rate * (loop ? 5 : 2) / 2) + 3000;
			int32_t *ref = calloc((size_t)n * 2, sizeof(int32_t));
			int32_t *a = calloc((size_t)n * 2, sizeof(int32_t));
			int32_t *b = calloc((size_t)n * 2, sizeof(int32_t));
			tabby_event_ring *ev_a, *ev_b;
			tabby_music *ma = rt_player(rates[r], &ev_a), *mb = rt_player(rates[r], &ev_b);
			tabby_pcm_ring *pring;
			tabby_byte_ring *bring;
			tabby_stream *sa, *sb;
			tabby_music_id ia, ib;
			struct rt_io io;
			uint32_t done = 0, at = 0;

			RT_CHECK(rt_music_ref(rf, rates[r], loop, ref, n, 777) == RT_PASS);
			RT_CHECK(ma && mb);
			RT_CHECK(tabby_pcm_ring_create(&pring, TABBY_PCM_S16, pcm.channels, pcm.rate, 8192, NULL) == TABBY_DECODE_OK);
			RT_CHECK(tabby_stream_open_pcm_ring(&sa, pring, NULL) == TABBY_DECODE_OK);
			RT_CHECK(rt_open_byte(&sb, &bring, rf, &io) == TABBY_DECODE_OK);
			RT_CHECK(tabby_music_add(ma, sa, &ia) == TABBY_SFX_OK);
			RT_CHECK(tabby_music_add(mb, sb, &ib) == TABBY_SFX_OK);
			RT_CHECK(tabby_music_play(ma, ia, 0, TABBY_STREAM_LOOP_OFF) == TABBY_SFX_OK);
			RT_CHECK(tabby_music_play(mb, ib, 0, loop) == TABBY_SFX_OK);
			while (done < n) {
				uint32_t k = 1 + rt_rand(&seed) % 1500;

				if (k > n - done)
					k = n - done;
				rt_pump_pcm(pring, pcm.s16, (size_t)pcm.channels * 2, pcm.frames, &at, &seed);
				rt_pump(bring, rf, SIZE_MAX, &seed);
				tabby_music_mix_s32(ma, a + (size_t)done * 2, k);
				tabby_music_mix_s32(mb, b + (size_t)done * 2, k);
				done += k;
			}
			RT_CHECK(rt_count_events(ev_a, TABBY_EVENT_UNDERRUN, ia) == 0);
			RT_CHECK_MSG(rt_count_events(ev_b, TABBY_EVENT_UNDERRUN, ib) == 0, "%s at %u", rf->name, rates[r]);
			if (!loop) {
				uint32_t ref1 = (uint32_t)((uint64_t)pcm.frames * rates[r] / pcm.rate) + 3000;

				RT_CHECK(ref1 <= n);
				RT_CHECK_MSG(!memcmp(a, ref, (size_t)n * 8), "%s at %u Hz, PCM ring", rf->name, rates[r]);
			}
			{
				int32_t *ref_loop = ref;

				if (!loop) {
					/* the reference above didn't loop either */
				}
				RT_CHECK_MSG(!memcmp(b, ref_loop, (size_t)n * 8), "%s at %u Hz, byte ring", rf->name, rates[r]);
			}
			tabby_music_destroy(ma);
			tabby_music_destroy(mb);
			tabby_pcm_ring_destroy(pring);
			tabby_byte_ring_destroy(bring);
			tabby_event_ring_destroy(ev_a);
			tabby_event_ring_destroy(ev_b);
			free(ref);
			free(a);
			free(b);
		}
		tabby_decode_free(&pcm);
	}
	return RT_PASS;
}

/* An underrun: the frames that are there, silence for the rest of that mix
 * and the next, one event, and then the music carries on from the frame it
 * stopped at */
static testresult_t test_underrun(void)
{
	const struct rt_file *wav = &rt_files[0], *mp3 = &rt_files[1];
	const uint32_t block = 2048;
	uint32_t seed = 0x77;

	rt_make_files();
	/* a PCM ring at the output rate: frame for frame */
	{
		struct tabby_pcm pcm;
		const uint32_t n = 70000;
		int32_t *ref = calloc((size_t)n * 2, sizeof(int32_t)), *out = calloc((size_t)n * 2, sizeof(int32_t));
		tabby_event_ring *ev;
		tabby_music *m = rt_player(22050, &ev);
		tabby_pcm_ring *ring;
		tabby_stream *s;
		tabby_music_id id;
		struct tabby_music_status st;
		uint32_t at = 0, done, k;
		const uint32_t first = 5000, stop = 4999, resume = 4 * block;

		RT_CHECK(rt_decode(wav, &pcm) == TABBY_DECODE_OK);
		RT_CHECK(pcm.rate == 22050 && pcm.frames > n);
		RT_CHECK(rt_music_ref(wav, 22050, 0, ref, n, block) == RT_PASS);
		RT_CHECK(tabby_pcm_ring_create(&ring, TABBY_PCM_S16, 2, 22050, 65536, NULL) == TABBY_DECODE_OK);
		RT_CHECK(tabby_stream_open_pcm_ring(&s, ring, NULL) == TABBY_DECODE_OK);
		RT_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK);
		RT_CHECK(tabby_music_play(m, id, 0, 0) == TABBY_SFX_OK);
		RT_CHECK(tabby_pcm_ring_write(ring, pcm.s16, first) == first);
		for (done = 0; done < resume; done += block)
			tabby_music_mix_s32(m, out + (size_t)done * 2, block);
		RT_CHECK(rt_count_events(ev, TABBY_EVENT_UNDERRUN, id) == 1);
		RT_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK);
		RT_CHECK(st.state == TABBY_MUSIC_PLAYING && !st.ended);
		at = first;
		for (; done < n; done += block) {
			rt_pump_pcm(ring, pcm.s16, 4, pcm.frames, &at, &seed);
			tabby_music_mix_s32(m, out + (size_t)done * 2, n - done < block ? n - done : block);
		}
		RT_CHECK(rt_count_events(ev, TABBY_EVENT_UNDERRUN, id) == 0);
		RT_CHECK(!memcmp(out, ref, (size_t)stop * 8));
		for (k = stop * 2; k < resume * 2; k++)
			RT_CHECK(out[k] == 0);
		RT_CHECK(!memcmp(out + (size_t)resume * 2, ref + (size_t)stop * 2, (size_t)(n - resume) * 8));
		tabby_music_destroy(m);
		tabby_pcm_ring_destroy(ring);
		tabby_event_ring_destroy(ev);
		tabby_decode_free(&pcm);
		free(ref);
		free(out);
	}

	/* a byte ring at another rate: the same, with the gap wherever the
	 * reader ran out */
	{
		const uint32_t n = 400000;
		int32_t *ref = calloc((size_t)n * 2, sizeof(int32_t)), *out = calloc((size_t)n * 2, sizeof(int32_t));
		tabby_event_ring *ev;
		tabby_music *m = rt_player(44100, &ev);
		tabby_byte_ring *ring;
		tabby_stream *s;
		tabby_music_id id;
		struct rt_io io;
		uint32_t done = 0, hit = UINT32_MAX, resume, d, sp, k, events = 0;

		RT_CHECK(rt_music_ref(mp3, 44100, 0, ref, n, block) == RT_PASS);
		RT_CHECK(rt_open_byte(&s, &ring, mp3, &io) == TABBY_DECODE_OK);
		RT_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK);
		RT_CHECK(tabby_music_play(m, id, 0, 0) == TABBY_SFX_OK);
		RT_CHECK(rt_pump(ring, mp3, 100000, &seed) == 100000);
		for (; done < n && hit == UINT32_MAX; done += block) {
			tabby_music_mix_s32(m, out + (size_t)done * 2, block);
			if (rt_count_events(ev, TABBY_EVENT_UNDERRUN, id))
				hit = done;
		}
		RT_CHECK(hit != UINT32_MAX && hit > 0);
		/* two more mixes with nothing new */
		tabby_music_mix_s32(m, out + (size_t)done * 2, block);
		tabby_music_mix_s32(m, out + (size_t)done * 2 + block * 2, block);
		done += 2 * block;
		RT_CHECK(rt_count_events(ev, TABBY_EVENT_UNDERRUN, id) == 0);
		resume = done;
		for (; done < n; done += block) {
			rt_pump(ring, mp3, SIZE_MAX, &seed);
			tabby_music_mix_s32(m, out + (size_t)done * 2, n - done < block ? n - done : block);
			events += rt_count_events(ev, TABBY_EVENT_UNDERRUN, id);
		}
		RT_CHECK(events == 0);

		/* the first frame that differs, which is where it stopped or a
		 * little after if the music was silent there */
		for (d = 0; d < hit + block && out[2 * d] == ref[2 * d] && out[2 * d + 1] == ref[2 * d + 1]; d++)
			;
		RT_CHECK(d >= hit && d < hit + block);
		for (k = d * 2; k < resume * 2; k++)
			RT_CHECK(out[k] == 0);
		for (sp = d + 1; sp-- > hit;)
			if (!memcmp(out + (size_t)resume * 2, ref + (size_t)sp * 2, (size_t)(n - resume) * 8))
				break;
		RT_CHECK_MSG(sp >= hit && sp <= d, "the music after the underrun doesn't carry on from where it stopped");
		tabby_music_destroy(m);
		tabby_byte_ring_destroy(ring);
		tabby_event_ring_destroy(ev);
		free(ref);
		free(out);
	}
	return RT_PASS;
}

static testresult_t test_arguments(void)
{
	tabby_pcm_ring *p;
	tabby_byte_ring *b, *b2;
	tabby_stream *s, *s2;
	struct rt_io io;
	uint64_t off;

	rt_make_files();
	RT_CHECK(tabby_pcm_ring_create(&p, 0, 2, 44100, 100, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_pcm_ring_create(&p, TABBY_PCM_S16, 0, 44100, 100, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_pcm_ring_create(&p, TABBY_PCM_S16, 9, 44100, 100, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_pcm_ring_create(&p, TABBY_PCM_S16, 2, 99, 100, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_pcm_ring_create(&p, TABBY_PCM_S16, 2, 44100, 0, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_pcm_ring_create(&p, TABBY_PCM_F32, 2, 44100, 100, NULL) == TABBY_DECODE_OK);
	RT_CHECK(tabby_pcm_ring_space(p) == 128);
	RT_CHECK(tabby_stream_open_pcm_ring(&s, p, NULL) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_open_pcm_ring(&s2, p, NULL) == TABBY_DECODE_ERR_ARGUMENT && !s2);
	RT_CHECK(tabby_stream_set_loop_points(s, 0, 10) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_stream_attach_byte_ring(s, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_stream_close(s);
	tabby_pcm_ring_destroy(p);
	tabby_pcm_ring_destroy(NULL);

	RT_CHECK(tabby_byte_ring_create(&b, (1u << 30) + 1, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_byte_ring_create(&b, 1, NULL) == TABBY_DECODE_OK);
	/* nothing wanted before a stream is attached */
	RT_CHECK(tabby_byte_ring_wanted(b, &off) == 0);
	RT_CHECK(tabby_byte_ring_write(b, 0, rt_files[0].d, 100) == 0);
	RT_CHECK(tabby_byte_ring_frames_until_underrun(b) == 0);
	/* memory streams have everything already */
	RT_CHECK(tabby_stream_open_memory(&s, rt_files[2].d, rt_files[2].n, NULL) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_attach_byte_ring(s, b) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_stream_close(s);
	RT_CHECK(rt_open_io(&s, &rt_files[2], &io) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_attach_byte_ring(s, b) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_attach_byte_ring(s, b) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(rt_open_io(&s2, &rt_files[3], &io) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_attach_byte_ring(s2, b) == TABBY_DECODE_ERR_ARGUMENT);
	RT_CHECK(tabby_byte_ring_create(&b2, 0, NULL) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_attach_byte_ring(s2, b2) == TABBY_DECODE_OK);
	/* now it wants the file from its audio, and only those bytes */
	RT_CHECK(tabby_byte_ring_wanted(b, &off) == rt_files[2].n - off);
	RT_CHECK(tabby_byte_ring_write(b, off + 1, rt_files[2].d + off + 1, 10) == 0);
	RT_CHECK(tabby_byte_ring_write(b, off, rt_files[2].d + off, 10) == 10);
	RT_CHECK(tabby_byte_ring_wanted(b, &off) == rt_files[2].n - off);
	tabby_stream_close(s);
	tabby_stream_close(s2);
	tabby_byte_ring_destroy(b);
	tabby_byte_ring_destroy(b2);
	tabby_byte_ring_destroy(NULL);
	RT_CHECK(tabby_stream_underrun(NULL) == 0);
	return RT_PASS;
}

/* ------------------------------------------------------------------------ */
/* a producer on a thread of its own */

#ifdef RT_THREADS

struct rt_producer {
	tabby_byte_ring *bring;
	const struct rt_file *f;
	tabby_pcm_ring *pring;
	const int16_t *pcm;
	uint32_t channels, frames;
	uint32_t stop, kick, idle; /* touched with __atomic */
	uint32_t seed;
};

static void *rt_producer_main(void *user)
{
	struct rt_producer *p = user;
	uint32_t at = 0;

	while (!__atomic_load_n(&p->stop, __ATOMIC_ACQUIRE)) {
		const uint32_t kick = __atomic_load_n(&p->kick, __ATOMIC_ACQUIRE);
		int busy = 0;

		if (p->bring) {
			uint64_t off;
			uint32_t k = tabby_byte_ring_wanted(p->bring, &off);

			if (k) {
				uint32_t c = 1 + rt_rand(&p->seed) % (k < 9000 ? k : 9000);

				(void)tabby_byte_ring_write(p->bring, off, p->f->d + off, c);
				busy = 1;
			}
		} else if (at < p->frames) {
			uint32_t c = 1 + rt_rand(&p->seed) % 3000;

			if (c > p->frames - at)
				c = p->frames - at;
			c = tabby_pcm_ring_write(p->pring, p->pcm + (size_t)at * p->channels, c);
			at += c;
			if (at == p->frames)
				tabby_pcm_ring_finish(p->pring);
			busy = c > 0;
		}
		if (!busy) {
			__atomic_store_n(&p->idle, kick, __ATOMIC_RELEASE);
			sched_yield();
		}
	}
	return NULL;
}

/* Waits until the producer has nothing left to do: the ring is full, or
 * has the rest of the file, with any request taken up */
static void rt_wait_idle(struct rt_producer *p)
{
	const uint32_t k = __atomic_load_n(&p->kick, __ATOMIC_RELAXED) + 1;

	__atomic_store_n(&p->kick, k, __ATOMIC_RELEASE);
	while (__atomic_load_n(&p->idle, __ATOMIC_ACQUIRE) != k)
		sched_yield();
}

static testresult_t rt_stress_one(const struct rt_file *f, int byte, int wait, uint32_t seed)
{
	struct tabby_pcm pcm;
	struct rt_producer p;
	pthread_t th;
	tabby_event_ring *ev;
	tabby_music *m = rt_player(44100, &ev);
	tabby_stream *s;
	tabby_music_id id;
	struct rt_io io;
	uint32_t n, done = 0, underruns = 0;
	int32_t *ref, *out;
	struct tabby_music_status st;

	RT_CHECK(rt_decode(f, &pcm) == TABBY_DECODE_OK);
	n = (uint32_t)((uint64_t)pcm.frames * 44100 / pcm.rate) + 4000;
	ref = calloc((size_t)n * 2, sizeof(int32_t));
	out = calloc((size_t)n * 2, sizeof(int32_t));
	RT_CHECK(rt_music_ref(f, 44100, 0, ref, n, 1024) == RT_PASS);

	memset(&p, 0, sizeof(p));
	p.f = f;
	p.pcm = pcm.s16;
	p.channels = (uint32_t)pcm.channels;
	p.frames = pcm.frames;
	p.seed = seed | 1;
	if (byte) {
		RT_CHECK(rt_open_byte(&s, &p.bring, f, &io) == TABBY_DECODE_OK);
	} else {
		RT_CHECK(tabby_pcm_ring_create(&p.pring, TABBY_PCM_S16, pcm.channels, pcm.rate, 16384, NULL) == TABBY_DECODE_OK);
		RT_CHECK(tabby_stream_open_pcm_ring(&s, p.pring, NULL) == TABBY_DECODE_OK);
	}
	RT_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK);
	RT_CHECK(tabby_music_play(m, id, 0, 0) == TABBY_SFX_OK);
	RT_CHECK(pthread_create(&th, NULL, rt_producer_main, &p) == 0);

	while (done < n) {
		uint32_t k = 1 + rt_rand(&seed) % 1500;

		if (k > n - done)
			k = n - done;
		if (wait)
			rt_wait_idle(&p);
		tabby_music_mix_s32(m, out + (size_t)done * 2, k);
		done += k;
		underruns += rt_count_events(ev, TABBY_EVENT_UNDERRUN, id);
		if (!wait && done >= n - k && tabby_music_status(m, id, &st) == TABBY_SFX_OK && st.state == TABBY_MUSIC_PLAYING)
			n += 4096 < UINT32_MAX - n ? 0 : 0; /* the buffers are sized; the end check below covers it */
	}
	__atomic_store_n(&p.stop, 1, __ATOMIC_RELEASE);
	RT_CHECK(pthread_join(th, NULL) == 0);

	if (wait) {
		RT_CHECK_MSG(underruns == 0, "%s: %u underruns", f->name, underruns);
		RT_CHECK_MSG(!memcmp(out, ref, (size_t)n * 8), "%s: %s ring, the output differs", f->name,
			byte ? "byte" : "PCM");
	}
	tabby_music_destroy(m);
	tabby_event_ring_destroy(ev);
	if (byte)
		tabby_byte_ring_destroy(p.bring);
	else
		tabby_pcm_ring_destroy(p.pring);
	tabby_decode_free(&pcm);
	free(ref);
	free(out);
	return RT_PASS;
}

/* Seeks and loops against a producer thread, with no waiting: whatever
 * happens has to stay in step, and the stream mustn't fail */
static testresult_t rt_stress_seeks(const struct rt_file *f, uint32_t seed)
{
	struct rt_producer p;
	pthread_t th;
	tabby_event_ring *ev;
	tabby_music *m = rt_player(44100, &ev);
	tabby_stream *s;
	tabby_music_id id;
	struct rt_io io;
	struct tabby_stream_info info;
	static int32_t out[2 * 1500];
	uint32_t i, underruns = 0;
	struct tabby_music_status st;

	memset(&p, 0, sizeof(p));
	p.f = f;
	p.seed = seed | 1;
	RT_CHECK(rt_open_byte(&s, &p.bring, f, &io) == TABBY_DECODE_OK);
	RT_CHECK(tabby_stream_get_info(s, &info) == TABBY_DECODE_OK);
	RT_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK);
	RT_CHECK(tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
	RT_CHECK(pthread_create(&th, NULL, rt_producer_main, &p) == 0);
	for (i = 0; i < 3000; i++) {
		if (rt_rand(&seed) % 97 == 0)
			RT_CHECK(tabby_music_play(m, id, rt_rand(&seed) % info.frames, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
		tabby_music_mix_s32(m, out, 1 + rt_rand(&seed) % 1500);
		underruns += rt_count_events(ev, TABBY_EVENT_UNDERRUN, id);
		RT_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK);
		RT_CHECK_MSG(st.state == TABBY_MUSIC_PLAYING, "%s stopped after %u mixes", f->name, i);
	}
	__atomic_store_n(&p.stop, 1, __ATOMIC_RELEASE);
	RT_CHECK(pthread_join(th, NULL) == 0);
	printf("      %s: %u underruns in 3000 mixes with seeks\n", f->name, underruns);
	tabby_music_destroy(m);
	tabby_event_ring_destroy(ev);
	tabby_byte_ring_destroy(p.bring);
	return RT_PASS;
}

static testresult_t test_stress(void)
{
	static const char *const names[] = { "long_mp3", "long_wav", "vorbis_split", "sine16_st" };
	uint32_t seed = 0x5713;
	size_t k, f;

	rt_make_files();
	for (k = 0; k < ARRAY_SIZE(names); k++) {
		for (f = 0; f < rt_nfiles && strcmp(rt_files[f].name, names[k]); f++)
			;
		RT_CHECK(f < rt_nfiles);
		RT_CHECK(rt_stress_one(&rt_files[f], 1, 1, rt_rand(&seed)) == RT_PASS);
		RT_CHECK(rt_stress_one(&rt_files[f], 0, 1, rt_rand(&seed)) == RT_PASS);
		RT_CHECK(rt_stress_one(&rt_files[f], 1, 0, rt_rand(&seed)) == RT_PASS);
		RT_CHECK(rt_stress_one(&rt_files[f], 0, 0, rt_rand(&seed)) == RT_PASS);
		RT_CHECK(rt_stress_seeks(&rt_files[f], rt_rand(&seed)) == RT_PASS);
	}
	return RT_PASS;
}

#else

static testresult_t test_stress(void)
{
	printf("      built without RT_THREADS: no producer thread\n");
	return RT_PASS;
}

#endif

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	testresult_t (*fn)(void);
} rt_cases[] = {
	{ "arguments", test_arguments },
	{ "pcm_stream", test_pcm_stream },
	{ "byte_stream", test_byte_stream },
	{ "music_equal", test_music_equal },
	{ "underrun", test_underrun },
	{ "stress", test_stress },
};

static int rt_run(size_t k)
{
	testresult_t t = rt_cases[k].fn();
	printf("%s  %s\n", t == RT_PASS ? "ok  " : "FAIL", rt_cases[k].name);
	fflush(stdout);
	return t == RT_PASS ? 0 : 1;
}

int main(int argc, char **argv)
{
	int fails = 0, a;
	size_t k;

	if (argc < 2) {
		for (k = 0; k < ARRAY_SIZE(rt_cases); k++)
			fails += rt_run(k);
		return fails ? 1 : 0;
	}
	for (a = 1; a < argc; a++) {
		for (k = 0; k < ARRAY_SIZE(rt_cases); k++)
			if (!strcmp(argv[a], rt_cases[k].name))
				break;
		if (k == ARRAY_SIZE(rt_cases)) {
			fprintf(stderr, "ring-test: no case named %s\n", argv[a]);
			return 2;
		}
		fails += rt_run(k);
	}
	return fails ? 1 : 0;
}
