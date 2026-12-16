/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The FLAC reader for tabby_decode and the streams, using the bundled
 * dr_flac. */

/* The audio comes from dr_flac (src/bundled/dr_flac, public domain or
 * MIT-0), built into this object with its names static. It's used through
 * its callback interface: the read, seek and tell callbacks hand out bytes
 * of the reader's source by offset, so the same code runs on memory and on
 * a caller's io window. The Ogg container, the file functions and the
 * assertions are compiled out, and dr_flac's own malloc is replaced by one
 * that fails, so this object has no reference to the libc heap. Everything
 * dr_flac allocates comes from the context's allocator, through three
 * callbacks that put the block's size in front of it, since the allocator's
 * free() wants the size back.
 *
 * Samples are read as 32-bit integers, which dr_flac gives left-justified
 * (a 16-bit file's samples are shifted up by 16). From there the conversion
 * is the one the WAV reader applies to wide PCM: the 16-bit output is the
 * top 16 bits, shifted and not rounded, and the float output is the 32-bit
 * value divided by 2^31, which is exact for anything up to 24 bits.
 *
 * Both the probe and the readers open dr_flac the same way. STREAMINFO
 * gives the length; a file that leaves it at 0 has an unknown length, and
 * its stream ends where the data does. A file with fewer frames than
 * STREAMINFO says is marked truncated. dr_flac checks every frame's CRCs,
 * and a read that comes up short ends the stream. */

#include <string.h>

#include "decode-internal.h"

static void *tdf_no_heap(size_t size)
{
	(void)size;
	return NULL;
}

static void *tdf_no_realloc(void *p, size_t size)
{
	(void)p;
	(void)size;
	return NULL;
}

static void tdf_no_free(void *p)
{
	(void)p;
}

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_SIMD
#define DR_FLAC_NO_PICTURE_METADATA_MALLOC
#define DRFLAC_API static
#define DRFLAC_ASSERT(expression) ((void)0)
#define DRFLAC_MALLOC(sz) tdf_no_heap(sz)
#define DRFLAC_REALLOC(p, sz) tdf_no_realloc((p), (sz))
#define DRFLAC_FREE(p) tdf_no_free(p)

#include "../bundled/dr_flac/dr_flac.h"

/* the frames one decode() call makes */
#define TDF_BLOCK 4096

/* the bytes before every block dr_flac allocates; enough for any alignment */
#define TDF_HEADER 16

struct tdf_state {
	drflac *f;
	struct tabby_dec_src *src;
	const struct tabby_dec_ctx *c;
	uint64_t pos;                 /* where dr_flac's byte position is in the source */
	uint64_t cur;                 /* the next frame decode() makes */
	int32_t *buf;                 /* TDF_BLOCK frames */
	size_t buf_bytes;
	int nomem;                    /* an allocation failed */
	drflac_allocation_callbacks cb;
};

/* ------------------------------------------------------------------------ */
/* dr_flac's callbacks */

static void *tdf_malloc(size_t size, void *user)
{
	struct tdf_state *t = user;
	uint8_t *p;

	if (size > SIZE_MAX - TDF_HEADER) {
		t->nomem = 1;
		return NULL;
	}
	p = tabby_dec_alloc(t->c, size + TDF_HEADER);
	if (!p) {
		t->nomem = 1;
		return NULL;
	}
	memcpy(p, &size, sizeof(size));
	return p + TDF_HEADER;
}

static void tdf_free(void *ptr, void *user)
{
	struct tdf_state *t = user;
	uint8_t *p = ptr;
	size_t size;

	if (!p)
		return;
	p -= TDF_HEADER;
	memcpy(&size, p, sizeof(size));
	tabby_dec_free(t->c, p, size + TDF_HEADER);
}

static void *tdf_realloc(void *ptr, size_t size, void *user)
{
	uint8_t *n;
	size_t old;

	if (!ptr)
		return tdf_malloc(size, user);
	memcpy(&old, (uint8_t *)ptr - TDF_HEADER, sizeof(old));
	n = tdf_malloc(size, user);
	if (!n)
		return NULL;
	memcpy(n, ptr, old < size ? old : size);
	tdf_free(ptr, user);
	return n;
}

static size_t tdf_read(void *user, void *out, size_t want)
{
	struct tdf_state *t = user;
	size_t got;
	const uint8_t *p = tabby_dec_src_get(t->src, t->pos, want, &got);

	if (got)
		memcpy(out, p, got);
	t->pos += got;
	return got;
}

static drflac_bool32 tdf_seek(void *user, int offset, drflac_seek_origin origin)
{
	struct tdf_state *t = user;
	uint64_t to;

	if (offset < 0)
		return DRFLAC_FALSE;
	to = (origin == DRFLAC_SEEK_CUR ? t->pos : 0) + (uint64_t)offset;
	if (to > t->src->size)
		return DRFLAC_FALSE;
	t->pos = to;
	return DRFLAC_TRUE;
}

static drflac_bool32 tdf_tell(void *user, drflac_int64 *cursor)
{
	struct tdf_state *t = user;

	*cursor = (drflac_int64)t->pos;
	return DRFLAC_TRUE;
}

/* ------------------------------------------------------------------------ */
/* the reader */

static void tdf_state_free(struct tdf_state *t, const struct tabby_dec_ctx *c)
{
	if (t->f)
		drflac_close(t->f);
	tabby_dec_free(c, t->buf, t->buf_bytes);
	tabby_dec_free(c, t, sizeof(*t));
}

static int tdf_decode_op(struct tabby_dec_reader *r, struct tabby_dec_out *o)
{
	struct tdf_state *t = r->state;
	uint32_t n = TDF_BLOCK;
	uint64_t got;

	if (r->frames_exact) {
		const uint64_t left = r->frames > t->cur ? r->frames - t->cur : 0;

		if (left < n)
			n = (uint32_t)left;
	}
	if (!n) {
		r->done = 1;
		return TABBY_DECODE_OK;
	}
	if (o) {
		const int e = tabby_dec_out_reserve(o, o->frames + n, 0);

		if (e != TABBY_DECODE_OK)
			return e;
	}

	got = drflac_read_pcm_frames_s32(t->f, n, t->buf);
	if (t->nomem || r->src.nomem)
		return TABBY_DECODE_ERR_NOMEM;
	if (o && got)
		tabby_dec_out_put_s32(o, t->buf, (uint32_t)got);
	t->cur += got;
	if (got < n) {
		r->done = 1;
		if (r->frames_exact)
			r->truncated = 1;
	} else if (r->frames_exact && t->cur >= r->frames) {
		r->done = 1;
	}
	return TABBY_DECODE_OK;
}

/* dr_flac seeks to the exact frame, from its seek table if the file has
 * one and otherwise by binary search on the frame headers. If it can't,
 * the stream goes back to the start and the stream layer decodes on. */
static int tdf_seek_op(struct tabby_dec_reader *r, uint64_t target, uint64_t *at)
{
	struct tdf_state *t = r->state;

	if (r->frames_exact && target >= r->frames) {
		t->cur = r->frames;
		r->done = 1;
		*at = r->frames;
		return TABBY_DECODE_OK;
	}
	r->done = 0;
	if (target && drflac_seek_to_pcm_frame(t->f, target)) {
		t->cur = target;
		*at = target;
		return TABBY_DECODE_OK;
	}
	if (t->nomem || r->src.nomem)
		return TABBY_DECODE_ERR_NOMEM;
	*at = 0;
	t->cur = 0;
	if (!drflac_seek_to_pcm_frame(t->f, 0))
		return TABBY_DECODE_ERR_CORRUPT;
	return TABBY_DECODE_OK;
}

static void tdf_close(struct tabby_dec_reader *r)
{
	if (!r->state)
		return;
	tdf_state_free(r->state, &r->c);
	r->state = NULL;
}

static const struct tabby_dec_ops tdf_ops = { tdf_decode_op, tdf_seek_op, tdf_close, NULL };

int tabby_dec_flac_open(struct tabby_dec_reader *r)
{
	struct tdf_state *t;
	uint64_t total;
	int e;

	t = tabby_dec_alloc(&r->c, sizeof(*t));
	if (!t)
		return TABBY_DECODE_ERR_NOMEM;
	memset(t, 0, sizeof(*t));
	t->src = &r->src;
	t->c = &r->c;
	t->cb.pUserData = t;
	t->cb.onMalloc = tdf_malloc;
	t->cb.onRealloc = tdf_realloc;
	t->cb.onFree = tdf_free;

	t->f = drflac_open(tdf_read, tdf_seek, tdf_tell, t, &t->cb);
	if (!t->f) {
		e = (t->nomem || r->src.nomem) ? TABBY_DECODE_ERR_NOMEM : TABBY_DECODE_ERR_CORRUPT;
		goto fail;
	}
	if (t->f->channels < 1 || t->f->channels > TABBY_DECODE_MAX_CHANNELS || t->f->sampleRate == 0) {
		e = TABBY_DECODE_ERR_CORRUPT;
		goto fail;
	}
	total = t->f->totalPCMFrameCount;
	if (total > r->c.max_frames) {
		e = TABBY_DECODE_ERR_TOO_LONG;
		goto fail;
	}

	t->buf_bytes = (size_t)TDF_BLOCK * t->f->channels * sizeof(int32_t);
	t->buf = tabby_dec_alloc(&r->c, t->buf_bytes);
	if (!t->buf) {
		e = TABBY_DECODE_ERR_NOMEM;
		goto fail;
	}

	r->state = t;
	r->ops = &tdf_ops;
	r->codec = TABBY_DECODE_CODEC_FLAC;
	r->channels = t->f->channels;
	r->rate = t->f->sampleRate;
	r->frames = total;
	r->frames_exact = total != 0;
	r->limit = total ? total : UINT64_MAX;
	r->block = TDF_BLOCK;
	/* A block of TDF_BLOCK frames, stored verbatim at the widest sample,
	 * from up to two FLAC frames, plus dr_flac's read cache */
	r->audio_off = t->f->firstFLACFramePosInBytes;
	r->lookahead = (uint64_t)TDF_BLOCK * t->f->channels * 4 * 2 + 2 * DR_FLAC_BUFFER_SIZE;
	return TABBY_DECODE_OK;

fail:
	tdf_state_free(t, &r->c);
	return e;
}

/* A reader of its own on src, for the probe and the whole-file decode */
static int tdf_open_local(struct tabby_dec_reader *r, struct tabby_dec_src *src)
{
	memset(r, 0, sizeof(*r));
	r->c = *src->c;
	r->src = *src;
	r->src.c = &r->c;
	return tabby_dec_flac_open(r);
}

int tabby_dec_flac_probe(struct tabby_dec_src *src, struct tabby_decode_info *info)
{
	struct tabby_dec_reader r;
	int e = tdf_open_local(&r, src);

	if (e != TABBY_DECODE_OK)
		return e;
	info->codec = r.codec;
	info->channels = r.channels;
	info->rate = r.rate;
	info->frames = (uint32_t)r.frames;
	info->frames_exact = r.frames_exact;
	r.ops->close(&r);
	return TABBY_DECODE_OK;
}

int tabby_dec_flac_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm)
{
	struct tabby_dec_reader r;
	struct tabby_dec_out o;
	int e = tdf_open_local(&r, src);

	if (e != TABBY_DECODE_OK)
		return e;
	tabby_dec_out_init(&o, &r.c, r.channels);
	if (r.frames_exact) {
		/* STREAMINFO's count isn't trusted for the size of the first
		 * allocation: a damaged file could ask for gigabytes. The buffer
		 * grows if the file really is that long. */
		uint64_t first = src->size + 4096;

		if (first > r.frames)
			first = r.frames;
		e = tabby_dec_out_reserve(&o, (uint32_t)first, 1);
	}
	while (e == TABBY_DECODE_OK && !r.done)
		e = r.ops->decode(&r, &o);
	r.ops->close(&r);
	if (e != TABBY_DECODE_OK) {
		tabby_dec_out_release(&o);
		return e;
	}
	e = tabby_dec_out_finish(&o, pcm);
	if (e != TABBY_DECODE_OK)
		return e;
	pcm->codec = r.codec;
	pcm->rate = r.rate;
	pcm->truncated = r.truncated || r.src.short_read;
	return TABBY_DECODE_OK;
}
