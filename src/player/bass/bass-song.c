/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS preset's view of a song (struct bass_song): allocation, and the
 * conversion of IT and S3M songs from song_t into BASS's command set. MO3
 * files fill a bass_song in their loader (fmt/mo3.c) instead, since most of
 * what BASS reads from them never reaches song_t. */

#include "headers.h"
#include "engine-alloc.h"
#include "player/sndfile.h"
#include "player/bass.h"
#include "bits.h"

#include <math.h>

struct bass_song *bass_song_alloc(int npatterns, int ninstruments, int nsamples)
{
	struct bass_song *bs = engine_calloc(1, sizeof(*bs), ENGINE_MEM_SONG);
	int i;

	if (!bs)
		return NULL;
	bs->npatterns = npatterns;
	bs->ninstruments = ninstruments;
	bs->nsamples = nsamples;
	bs->rows = engine_calloc(npatterns ? npatterns : 1, sizeof(*bs->rows), ENGINE_MEM_SONG);
	bs->patterns = engine_calloc(npatterns ? npatterns : 1, sizeof(*bs->patterns), ENGINE_MEM_SONG);
	bs->instruments = engine_calloc(ninstruments + 1, sizeof(*bs->instruments), ENGINE_MEM_SONG);
	bs->samples = engine_calloc(nsamples + 1, sizeof(*bs->samples), ENGINE_MEM_SONG);
	if (!bs->rows || !bs->patterns || !bs->instruments || !bs->samples) {
		bass_song_free(bs);
		return NULL;
	}
	bs->separation = 128;
	for (i = 0; i < 16; i++)
		bs->sfx_macro[i] = 0xFF;
	bs->sfx_macro[0] = 0;
	for (i = 0; i < 128; i++)
		bs->zxx_macro[i][0] = 0xFF;
	/* IT's defaults: Z80..Z8F set the resonance in steps of 8 */
	for (i = 0; i < 16; i++) {
		bs->zxx_macro[i][0] = 1;
		bs->zxx_macro[i][1] = i * 8;
	}
	return bs;
}

void bass_song_free(struct bass_song *bs)
{
	int i;

	if (!bs)
		return;
	if (bs->patterns)
		for (i = 0; i < bs->npatterns; i++)
			engine_free(bs->patterns[i], ENGINE_MEM_SONG);
	engine_free(bs->patterns, ENGINE_MEM_SONG);
	engine_free(bs->tracks, ENGINE_MEM_SONG);
	engine_free(bs->track_start, ENGINE_MEM_SONG);
	engine_free(bs->track_of, ENGINE_MEM_SONG);
	engine_free(bs->rows, ENGINE_MEM_SONG);
	engine_free(bs->instruments, ENGINE_MEM_SONG);
	engine_free(bs->samples, ENGINE_MEM_SONG);
	engine_free(bs, ENGINE_MEM_SONG);
}

int bass_song_alloc_pattern(struct bass_song *bs, int pattern, int rows, int channels)
{
	if (pattern < 0 || pattern >= bs->npatterns || rows <= 0 || channels <= 0)
		return 0;
	engine_free(bs->patterns[pattern], ENGINE_MEM_SONG);
	bs->patterns[pattern] = engine_calloc((size_t)rows * channels, sizeof(struct bass_cell), ENGINE_MEM_SONG);
	if (!bs->patterns[pattern])
		return -1;
	bs->rows[pattern] = rows;
	return 0;
}

int bass_song_alloc_tracks(struct bass_song *bs, size_t bytes, int ntracks)
{
	const size_t cells = (size_t)(bs->npatterns ? bs->npatterns : 1) * (size_t)(bs->channels ? bs->channels : 1);
	size_t i;

	bs->source = BASS_PAT_MO3;
	bs->ntracks = ntracks;
	bs->tracks = engine_alloc(bytes ? bytes : 1, ENGINE_MEM_SONG);
	bs->track_start = engine_calloc((size_t)ntracks + 1, sizeof(*bs->track_start), ENGINE_MEM_SONG);
	bs->track_of = engine_alloc(cells * sizeof(*bs->track_of), ENGINE_MEM_SONG);
	if (!bs->tracks || !bs->track_start || !bs->track_of)
		return -1;
	for (i = 0; i < cells; i++)
		bs->track_of[i] = 0xFFFF;
	return 0;
}

void bass_cell_add_mo3(struct bass_cell *c, const uint8_t cmd[2])
{
	switch (cmd[0]) {
	case 0x01:
		if (cmd[1] < 120)
			c->note = cmd[1] + 1;
		else if (cmd[1] == 0xFE)
			c->note = BASS_NOTE_CUT;
		else if (cmd[1] == 0xFF || cmd[1] == 0xFD)
			c->note = BASS_NOTE_OFF;
		break;
	case 0x02:
		c->instr = cmd[1] + 1;
		break;
	default:
		if (cmd[0] && c->ncmd < BASS_CELL_CMDS) {
			c->cmd[c->ncmd][0] = cmd[0];
			c->cmd[c->ncmd][1] = cmd[1];
			c->ncmd++;
		}
		break;
	}
}

/* An MO3 track is a run of entries, each a byte (commands in the low
 * nibble, rows it lasts in the high one) and two bytes per command. A 0
 * byte or the end of the data ends the track; a command cut short by the
 * end reads as nothing. */
static void mo3_track_cell(const uint8_t *t, size_t len, int row, struct bass_cell *out)
{
	size_t pos = 0;
	int r = 0, k;

	while (pos < len) {
		const uint8_t b = t[pos++];
		const int n = b & 15, rep = b >> 4;
		if (!b)
			return;
		if (row < r + rep) {
			for (k = 0; k < n; k++) {
				uint8_t cmd[2] = {0, 0};
				if (len - pos >= 2) {
					cmd[0] = t[pos];
					cmd[1] = t[pos + 1];
					pos += 2;
				} else {
					pos = len;
				}
				bass_cell_add_mo3(out, cmd);
			}
			return;
		}
		pos = (len - pos >= 2 * (size_t)n) ? pos + 2 * (size_t)n : len;
		r += rep;
	}
}

static void csf_cell(const struct bass_song *bs, int pattern, int row, int c, struct bass_cell *out);

void bass_song_cell(const struct bass_song *bs, int pattern, int row, int channel, struct bass_cell *out)
{
	memset(out, 0, sizeof(*out));
	if (pattern < 0 || pattern >= bs->npatterns || row < 0 || row >= bs->rows[pattern]
	    || channel < 0 || channel >= bs->channels)
		return;
	switch (bs->source) {
	case BASS_PAT_CELLS:
		if (bs->patterns[pattern])
			*out = bs->patterns[pattern][(size_t)row * bs->channels + channel];
		break;
	case BASS_PAT_MO3: {
		const uint16_t t = bs->track_of[(size_t)pattern * bs->channels + channel];
		if (t < bs->ntracks)
			mo3_track_cell(bs->tracks + bs->track_start[t], bs->track_start[t + 1] - bs->track_start[t],
				row, out);
		break;
	}
	case BASS_PAT_CSF:
		csf_cell(bs, pattern, row, channel, out);
		break;
	}
}

/* ------------------------------------------------------------------------ */
/* IT and S3M from song_t */

/* The IT mixing volume as a level of the gain law: 1/20-octave steps above
 * MV 52, one step per MV below it. 200/31 in single precision. */
int bass_mixing_level(int mv)
{
	if (mv < 52)
		return mv - 52;
	return (int)(log((double)(mv - 51)) * (double)6.4516129f);
}

static void cell_add(struct bass_cell *c, int cmd, int param)
{
	if (c->ncmd < BASS_CELL_CMDS) {
		c->cmd[c->ncmd][0] = cmd;
		c->cmd[c->ncmd][1] = param;
		c->ncmd++;
	}
}

/* Impulse Tracker's volume column g speeds */
static const uint8_t it_vc_porta[10] = {0x00, 0x01, 0x04, 0x08, 0x10, 0x20, 0x40, 0x60, 0x80, 0xFF};

static void convert_it_cell(const song_note_t *n, struct bass_cell *c, int s3m)
{
	int v = n->volparam;

	memset(c, 0, sizeof(*c));
	if (n->note >= NOTE_FIRST && n->note <= NOTE_LAST)
		c->note = n->note - NOTE_FIRST + 1;
	else if (n->note == NOTE_CUT)
		c->note = BASS_NOTE_CUT;
	else if (n->note == NOTE_OFF || n->note == NOTE_FADE)
		c->note = BASS_NOTE_OFF;
	c->instr = n->instrument;

	switch (n->voleffect) {
	case VOLFX_VOLUME: cell_add(c, BC_VOLUME, MIN(v, 64)); break;
	case VOLFX_PANNING: cell_add(c, BC_PAN, MIN(v * 4, 255)); break;
	case VOLFX_FINEVOLUP: cell_add(c, BC_VCSLIDE, MIN(v, 9)); break;
	case VOLFX_FINEVOLDOWN: cell_add(c, BC_VCSLIDE, 10 + MIN(v, 9)); break;
	case VOLFX_VOLSLIDEUP: cell_add(c, BC_VCSLIDE, 20 + MIN(v, 9)); break;
	case VOLFX_VOLSLIDEDOWN: cell_add(c, BC_VCSLIDE, 30 + MIN(v, 9)); break;
	case VOLFX_PORTADOWN: cell_add(c, BC_VCPORTADOWN, v); break;
	case VOLFX_PORTAUP: cell_add(c, BC_VCPORTAUP, v); break;
	case VOLFX_TONEPORTAMENTO: cell_add(c, BC_TONEPORTA, it_vc_porta[MIN(v, 9)]); break;
	case VOLFX_VIBRATODEPTH: cell_add(c, BC_VIBRATO, MIN(v, 9)); break;
	default: break;
	}

	v = n->param;
	switch (n->effect) {
	case FX_ARPEGGIO: cell_add(c, BC_ARPEGGIO, v); break;
	case FX_PORTAMENTOUP: cell_add(c, BC_PORTAUPIT, v); break;
	case FX_PORTAMENTODOWN: cell_add(c, BC_PORTADOWNIT, v); break;
	case FX_TONEPORTAMENTO: cell_add(c, BC_TONEPORTA, v); break;
	case FX_VIBRATO: cell_add(c, BC_VIBRATO, v); break;
	case FX_TONEPORTAVOL: cell_add(c, BC_TONEPORTA, 0); cell_add(c, BC_VOLSLIDE, v); break;
	case FX_VIBRATOVOL: cell_add(c, BC_VIBRATO, 0); cell_add(c, BC_VOLSLIDE, v); break;
	case FX_TREMOLO: cell_add(c, BC_TREMOLO, v); break;
	case FX_PANNING: cell_add(c, BC_PAN, s3m ? MIN(v * 2, 255) : v); break;
	case FX_OFFSET: cell_add(c, BC_OFFSET, v); break;
	case FX_VOLUMESLIDE: cell_add(c, BC_VOLSLIDE, v); break;
	case FX_POSITIONJUMP: cell_add(c, BC_JUMP, v); break;
	case FX_PATTERNBREAK: cell_add(c, BC_BREAK, v); break;
	case FX_RETRIG: cell_add(c, BC_RETRIG, v); break;
	case FX_SPEED: cell_add(c, BC_SPEED, v); break;
	case FX_TEMPO: cell_add(c, BC_TEMPO, v); break;
	case FX_TREMOR: cell_add(c, BC_TREMOR, v); break;
	case FX_SPECIAL: cell_add(c, BC_SPECIAL, v); break;
	case FX_CHANNELVOLUME: if (v <= 64) cell_add(c, BC_CHANVOL, v); break;
	case FX_CHANNELVOLSLIDE: cell_add(c, BC_CHANVOLSLIDE, v); break;
	case FX_GLOBALVOLUME: cell_add(c, BC_GLOBALVOL, v); break;
	case FX_GLOBALVOLSLIDE: cell_add(c, BC_GLOBALSLIDE, v); break;
	case FX_FINEVIBRATO: cell_add(c, BC_FINEVIBRATO, v); break;
	case FX_PANBRELLO: cell_add(c, BC_PANBRELLO, v); break;
	case FX_PANNINGSLIDE: cell_add(c, BC_PANSLIDE, v); break;
	case FX_MIDI: cell_add(c, BC_MIDI, v); break;
	default: break;
	}
}

static void convert_envelope(const song_envelope_t *src, struct bass_env *dst, uint32_t flags,
	uint32_t on, uint32_t loop, uint32_t sus, uint32_t carry, int mul)
{
	int i;

	dst->flags = ((flags & on) ? BASS_ENV_ON : 0) | ((flags & loop) ? BASS_ENV_LOOP : 0)
		| ((flags & sus) ? BASS_ENV_SUSTAIN : 0) | ((flags & carry) ? BASS_ENV_CARRY : 0);
	dst->nodes = (uint8_t)CLAMP(src->nodes, 1, 25);
	dst->loop_start = src->loop_start;
	dst->loop_end = src->loop_end;
	dst->sus_start = src->sustain_start;
	dst->sus_end = src->sustain_end;
	for (i = 0; i < dst->nodes; i++) {
		dst->x[i] = (uint16_t)src->ticks[i];
		dst->y[i] = (int16_t)(src->values[i] * mul);
	}
}

/* The link-time finetune of an IT sample with linear slides: C5speed as
 * 1/128 semitones from 8363 Hz, offset by 11 semitones, rounded with a
 * cut-over at 0.45. The constants are 1536/ln 2 and 1/8363 in single
 * precision. */
int32_t bass_it_finetune(uint32_t c5speed)
{
	double y = (double)2215.9794921875f * log((double)c5speed * (double)0.00011957431706832722f) - 1408.0;
	return (int32_t)((y >= 0) ? (y + 0.55) : (y - 0.55));
}

int32_t bass_it_finetune_1x(uint32_t c5speed)
{
	double y = 2215.979582805273 * log((double)c5speed * 0.00011957431543704412) - 1408.0;
	return (int32_t)((y >= 0) ? (y + 0.55) : (y - 0.55));
}

static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }

/* A macro's text after its first chars, read as a hexadecimal number the
 * way strtol does: leading blanks, a sign, an optional 0x, then digits up
 * to the first character that isn't one (none reads 0). */
static long macro_number(const char *t, size_t n)
{
	size_t i = 0;
	long v = 0;
	int neg = 0;

	while (i < n && (t[i] == ' ' || (t[i] >= '\t' && t[i] <= '\r')))
		i++;
	if (i < n && (t[i] == '+' || t[i] == '-'))
		neg = t[i++] == '-';
	if (i + 2 < n && t[i] == '0' && (t[i + 1] == 'x' || t[i + 1] == 'X') && isxdigit((unsigned char)t[i + 2]))
		i += 2;
	for (; i < n && isxdigit((unsigned char)t[i]); i++)
		v = v * 16 + (isdigit((unsigned char)t[i]) ? t[i] - '0' : (tolower((unsigned char)t[i]) - 'a' + 10));
	return neg ? -v : v;
}

/* the length of a macro's text in its 32-byte slot */
static size_t macro_len(const char *t)
{
	size_t n = 0;
	while (n < 32 && t[n])
		n++;
	return n;
}

/* The IT embedded MIDI configuration: only the filter macros. An SFx slot
 * starting F0F0 takes the number after it (0 cutoff, 1 resonance, anything
 * else nothing); a Zxx slot counts when it reads F0F000, F0F001 or F0F002
 * followed by a value 0..7F. Other entries keep their defaults. */
static void it_midi_config(struct bass_song *bs, const uint8_t *cfg)
{
	int i;

	for (i = 0; i < 16; i++) {
		const char *t = (const char *)cfg + 32 * (9 + i);
		const size_t n = macro_len(t);
		long v;
		if (n < 4 || memcmp(t, "F0F0", 4))
			continue;
		v = macro_number(t + 4, n - 4);
		bs->sfx_macro[i] = (v == 0 || v == 1) ? (uint8_t)v : 0xFF;
	}
	for (i = 0; i < 128; i++) {
		const char *t = (const char *)cfg + 32 * (25 + i);
		const size_t n = macro_len(t);
		long v;
		if (n <= 6 || memcmp(t, "F0F00", 5) || t[5] < '0' || t[5] > '2')
			continue;
		v = macro_number(t + 6, n - 6);
		if (v < 0 || v > 0x7F)
			continue;
		bs->zxx_macro[i][0] = t[5] - '0';
		bs->zxx_macro[i][1] = (t[5] == '2') ? ((v >> 4) == 1) : (uint8_t)v;
	}
}

/* IT: header fields song_t doesn't keep, read from the file itself. Returns
 * 0 when the data isn't an IT file. */
static int it_header(struct bass_song *bs, const uint8_t *data, size_t size, int *old_instruments)
{
	uint16_t flags, cmwt;
	int i;

	if (size < 0xC0 || memcmp(data, "IMPM", 4) != 0)
		return 0;
	cmwt = rd16(data + 0x2A);
	flags = rd16(data + 0x2C);
	bs->flags = BASS_FMT_IT | BASS_FMT_NOTXM;
	if (flags & 0x08) bs->flags |= BASS_FMT_LINEAR;
	if (flags & 0x04) bs->flags |= BASS_FMT_INSTRUMENTS;
	if (!(flags & 0x20)) bs->flags |= BASS_FMT_GXXSHARES;
	if (!(flags & 0x10)) bs->flags |= BASS_FMT_ITNEW;
	if (flags & 0x1000) bs->flags |= BASS_FMT_EXTFILTER;
	bs->global_volume = data[0x30];
	bs->separation = data[0x34];
	bs->level = bass_mixing_level(MIN(data[0x31], 128));
	bs->speed = data[0x32];
	bs->tempo = data[0x33];
	for (i = 0; i < 64; i++) {
		uint8_t p = data[0x40 + i];
		uint8_t v = data[0x80 + i];
		if ((p & 0x7F) == 100)
			bs->chn_pan[i] = 0; /* marked below */
		else
			bs->chn_pan[i] = (uint8_t)MIN((p & 0x7F) * 4, 255);
		bs->chn_vol[i] = MIN(v, 64);
	}
	*old_instruments = cmwt < 0x200;

	/* After the offset tables: an edit history count (read whatever the
	 * flags say), the MIDI configuration when Special bit 3 is set, then
	 * chunks. A DMO plugin (an FXnn chunk holding an OMXD plugin) turns on
	 * the plugin and ModPlug flags, which change the gain law. */
	{
		const uint16_t ordnum = rd16(data + 0x20), insnum = rd16(data + 0x22);
		const uint16_t smpnum = rd16(data + 0x24), patnum = rd16(data + 0x26);
		const uint16_t special = rd16(data + 0x2E);
		size_t pos = 0xC0 + ordnum + 4 * ((size_t)insnum + smpnum + patnum);
		if (pos + 2 <= size) {
			pos += 2 + 8 * (size_t)rd16(data + pos);
			if (special & 8) {
				if (pos + 4896 <= size)
					it_midi_config(bs, data + pos);
				pos += 4896;
			}
			while (pos + 8 <= size) {
				const uint8_t *id = data + pos;
				const uint32_t len = rd16(data + pos + 4) | ((uint32_t)rd16(data + pos + 6) << 16);
				if (id[0] == 'F' && id[1] == 'X' && len >= 4 && pos + 12 <= size
				    && !memcmp(data + pos + 8, "OMXD", 4)) {
					bs->flags |= BASS_FMT_PLUGINS | BASS_FMT_MODPLUG;
				} else if (memcmp(id, "CHFX", 4) && memcmp(id, "CNAM", 4) && memcmp(id, "PNAM", 4)
					   && !(id[0] == 'F' && id[1] == 'X')) {
					break;
				}
				pos += 8 + (size_t)len;
			}
		}
	}
	return 1;
}

/* 1.x S3M: a PCM channel that only holds volumes isn't used, and its cells
 * land on output channel 0, the first used channel. Only the volume is
 * written, cell after cell in the order the packed row has them (by
 * channel), so the last volume on the row wins, the first used channel's
 * own included. */
static void s3m_1x_volumes(const song_note_t *row, const uint8_t *used, const uint8_t *chnset, int first,
	song_note_t *out)
{
	int c;

	for (c = 0; c < 32; c++) {
		const song_note_t *n = row + c;
		if (chnset[c] >= 16 || (used[c] && c != first))
			continue;
		if (n->voleffect == VOLFX_VOLUME) {
			out->voleffect = n->voleffect;
			out->volparam = n->volparam;
		}
	}
}

/* IT and S3M: a cell of song_t's pattern as BASS holds it */
static void csf_cell(const struct bass_song *bs, int pattern, int row, int c, struct bass_cell *out)
{
	const song_note_t *pd = bs->csf->patterns[pattern];
	song_note_t n;

	if (!pd || !bs->chn_used[c])
		return;
	n = pd[(size_t)row * MAX_CHANNELS + c];
	if (bs->chn_drop[c]) {
		n.note = 0;
		n.instrument = 0;
		n.voleffect = 0;
	}
	if (bs->chn_drop_fx[c])
		n.effect = 0;
	if (c == bs->s3m_1x_first)
		s3m_1x_volumes(pd + (size_t)row * MAX_CHANNELS, bs->chn_used, bs->s3m_chnset, c, &n);
	convert_it_cell(&n, out, bs->s3m);
}

/* S3M: the channel pans. */
static int s3m_header(struct bass_song *bs, const uint8_t *data, size_t size, const uint8_t *chnset)
{
	uint16_t ordnum, insnum, patnum, flags, cwt;
	int i, stereo, have_table;
	size_t ptab;

	if (size < 0x60 || memcmp(data + 44, "SCRM", 4) != 0)
		return 0;
	ordnum = rd16(data + 0x20);
	insnum = rd16(data + 0x22);
	patnum = rd16(data + 0x24);
	flags = rd16(data + 0x26);
	cwt = rd16(data + 0x28);
	bs->flags = BASS_FMT_S3M | BASS_FMT_NOTXM;
	if ((flags & 0x40) || cwt == 0x1300) bs->flags |= BASS_FMT_FASTSLIDES;
	if (flags & 0x10) bs->flags |= BASS_FMT_AMIGALIMITS;
	bs->global_volume = data[0x30];
	bs->speed = data[0x31];
	bs->tempo = data[0x32];
	stereo = data[0x33] & 0x80;
	have_table = data[0x35] == 0xFC;
	ptab = 0x60 + ordnum + 2 * (size_t)insnum + 2 * (size_t)patnum;
	bs->level = 0;
	for (i = 0; i < 32; i++) {
		const uint8_t setting = chnset[i];
		if (have_table && ptab + i < size && (data[ptab + i] & 0x20))
			bs->chn_pan[i] = (data[ptab + i] & 15) * 17;
		else if (!stereo)
			bs->chn_pan[i] = 128;
		else
			bs->chn_pan[i] = ((setting & 0x7F) < 8) ? 51 : 204;
		bs->chn_vol[i] = 64;
	}
	return 1;
}

static int smp_mul_pan(const song_sample_t *s)
{
	return (s->flags & CHN_PANNING) ? (int)MIN(s->panning, 255) : -1;
}


/* ------------------------------------------------------------------------ */
/* XM and MOD, read from the file: song_t keeps neither their finetunes and
 * relative notes nor their effects as BASS sees them. Sample data still
 * comes from song_t, whose loaders number the samples the same way. */

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

/* an XM or MOD effect (0..35) as BASS's command */
static void xm_effect(struct bass_cell *c, int fx, int param, int mod)
{
	static const uint8_t map[36] = {
		BC_ARPEGGIO, BC_PORTAUP, BC_PORTADOWN, BC_TONEPORTA, BC_VIBRATO, BC_TONEPORTAVOL,
		BC_VIBRATOVOL, BC_TREMOLO, BC_PAN, BC_OFFSET, BC_XMVOLSLIDE, BC_JUMP, BC_VOLUME,
		BC_BREAK, BC_XMEXTRA, BC_XMSPEED, BC_GLOBALVOL, BC_XMGLOBALSLIDE, 0, 0,
		BC_KEYOFF, BC_ENVPOS, 0, 0, 0, BC_XMPANSLIDE, 0, BC_XMRETRIG, 0, BC_XMTREMOR,
		0, 0, 0, 0, 0, 0,
	};
	if (fx < 0 || fx >= 36 || (mod && fx >= 16))
		return;
	if (fx == 0 && !param)
		return;
	if (fx == 33) { /* X1x, X2x */
		if ((param >> 4) == 1)
			cell_add(c, BC_XFINEUP, param & 15);
		else if ((param >> 4) == 2)
			cell_add(c, BC_XFINEDOWN, param & 15);
		return;
	}
	if (map[fx])
		cell_add(c, map[fx], param);
}

static void xm_volume(struct bass_cell *c, int v)
{
	const int x = v & 15;
	if (v >= 0x10 && v <= 0x50) cell_add(c, BC_VOLUME, v - 0x10);
	else if (v >= 0x60 && v < 0x70) cell_add(c, BC_XMVCSLIDE, x);
	else if (v >= 0x70 && v < 0x80) cell_add(c, BC_XMVCSLIDE, x << 4);
	else if (v >= 0x80 && v < 0x90) cell_add(c, BC_XMVCFINE, x);
	else if (v >= 0x90 && v < 0xA0) cell_add(c, BC_XMVCFINE, x << 4);
	else if (v >= 0xA0 && v < 0xB0) cell_add(c, BC_XMVCVIBSPEED, x);
	else if (v >= 0xB0 && v < 0xC0) cell_add(c, BC_XMVCVIBDEPTH, x);
	else if (v >= 0xC0 && v < 0xD0) cell_add(c, BC_PAN, x * 16);
	else if (v >= 0xD0 && v < 0xE0) cell_add(c, BC_XMVCPANSLIDE, x);
	else if (v >= 0xE0 && v < 0xF0) cell_add(c, BC_XMVCPANSLIDE, x << 4);
	else if (v >= 0xF0) cell_add(c, BC_TONEPORTA, x << 4);
}

static void xm_envelope(const uint8_t *pts, int npts, int sus, int ls, int le, int type, struct bass_env *e)
{
	int i;
	e->flags = ((type & 1) ? BASS_ENV_ON : 0) | ((type & 2) ? BASS_ENV_SUSTAIN : 0) | ((type & 4) ? BASS_ENV_LOOP : 0);
	e->nodes = (uint8_t)((npts < 2) ? 1 : MIN(npts, 12));
	e->sus_start = e->sus_end = sus;
	e->loop_start = ls;
	e->loop_end = le;
	for (i = 0; i < 12; i++) {
		e->x[i] = rd16(pts + 4 * i);
		e->y[i] = (int16_t)rd16(pts + 4 * i + 2);
	}
}

static struct bass_song *bass_song_xm(song_t *csf, const uint8_t *d, size_t size)
{
	struct bass_song *bs;
	uint32_t hsz;
	int songlen, restart, chans, npat, nins, flags, i, p, abssmp = 1;
	size_t pos;

	if (size < 80)
		return NULL;
	hsz = rd32(d + 60);
	songlen = rd16(d + 64);
	restart = rd16(d + 66);
	chans = rd16(d + 68);
	npat = rd16(d + 70);
	nins = rd16(d + 72);
	flags = rd16(d + 74);
	if (chans < 1 || npat > 256 || nins > 255 || 60 + (size_t)hsz > size)
		return NULL;
	bs = bass_song_alloc(npat + 1, nins, csf_get_num_samples(csf));
	if (!bs)
		return NULL;
	bs->flags = (flags & 1) ? BASS_FMT_LINEAR : 0;
	if (!memcmp(d + 38, "FastTracker v 2.00  ", 20) || chans > 32)
		bs->flags |= BASS_FMT_MODPLUG;
	bs->speed = rd16(d + 76);
	bs->tempo = rd16(d + 78);
	bs->global_volume = 64;
	bs->channels = MIN(chans, 64);
	bs->nch = chans;
	if (!songlen && npat)
		songlen = 1;
	bs->norders = MIN(songlen, 256);
	for (i = 0; i < bs->norders; i++) {
		int o = d[80 + i];
		bs->orders[i] = (o < npat) ? o : npat; /* one extra, empty pattern */
	}
	bs->restart = (restart < songlen) ? restart : 0;
	for (i = 0; i < 64; i++) {
		bs->chn_pan[i] = 128;
		bs->chn_vol[i] = 64;
	}
	if (bass_song_alloc_pattern(bs, npat, 64, bs->channels) < 0)
		goto fail;

	pos = 60 + hsz;
	for (p = 0; p < npat; p++) {
		uint32_t phl;
		int rows, psize, r = 0, c = 0;
		size_t q, end;
		if (pos + 9 > size)
			goto fail;
		phl = rd32(d + pos);
		rows = rd16(d + pos + 5);
		psize = rd16(d + pos + 7);
		if (!rows)
			rows = 64;
		if (bass_song_alloc_pattern(bs, p, rows, bs->channels) < 0)
			goto fail;
		q = pos + phl;
		end = MIN(q + psize, size);
		while (q < end && r < rows) {
			int note = 0, ins = 0, vol = 0, fx = 0, param = 0;
			uint8_t b = d[q++];
			if (b & 0x80) {
				if ((b & 1) && q < end) note = d[q++];
				if ((b & 2) && q < end) ins = d[q++];
				if ((b & 4) && q < end) vol = d[q++];
				if ((b & 8) && q < end) fx = d[q++];
				if ((b & 16) && q < end) param = d[q++];
			} else {
				note = b;
				if (q + 4 <= end) {
					ins = d[q]; vol = d[q + 1]; fx = d[q + 2]; param = d[q + 3];
				}
				q += 4;
			}
			if (c < bs->channels) {
				struct bass_cell *cell = bs->patterns[p] + r * bs->channels + c;
				if (note >= 1 && note <= 96)
					cell->note = note; /* note - 1 is BASS's note, stored + 1 */
				else if (note == 97)
					cell->note = BASS_NOTE_OFF;
				cell->instr = ins;
				xm_volume(cell, vol);
				xm_effect(cell, fx, param, 0);
			}
			if (++c >= chans) {
				c = 0;
				r++;
			}
		}
		pos += phl + psize;
	}

	for (i = 1; i <= nins; i++) {
		struct bass_instrument *bi = &bs->instruments[i];
		uint32_t isz;
		int nsmp, k, n;
		size_t smp_hdr, data_len = 0;
		if (pos + 29 > size)
			break;
		isz = rd32(d + pos);
		nsmp = rd16(d + pos + 27);
		for (n = 0; n < 120; n++)
			bi->note[n] = n;
		bi->global_volume = 128;
		bi->pan = -1;
		if (nsmp && pos + 241 <= size) {
			const uint8_t *h = d + pos + 33;
			for (n = 0; n < 96; n++)
				bi->sample[n] = (h[n] < nsmp) ? abssmp + h[n] : 0;
			xm_envelope(h + 96, h[192], h[194], h[195], h[196], h[200], &bi->env[0]);
			xm_envelope(h + 144, h[193], h[197], h[198], h[199], h[201], &bi->env[1]);
			bi->vib_type = h[202];
			bi->vib_sweep = h[203];
			bi->vib_depth = h[204];
			bi->vib_rate = h[205];
			bi->fadeout = rd16(h + 206);
			/* ModPlug's extension: byte 247 exactly 1 is "mute computer" */
			if (isz >= 248 && pos + 248 <= size)
				bi->mute = d[pos + 247] == 1;
		}
		smp_hdr = pos + isz;
		for (k = 0; k < nsmp; k++) {
			const uint8_t *sh = d + smp_hdr + 40 * k;
			const int sn = abssmp + k;
			if (smp_hdr + 40 * (k + 1) > size)
				break;
			data_len += rd32(sh);
			if (sn <= bs->nsamples) {
				struct bass_sample_info *si = &bs->samples[sn];
				si->volume = MIN(sh[12], 64);
				si->tune = ((uint8_t)sh[13] & 0xF8) ^ 0x80;
				si->pan = sh[15];
				si->relnote = (int8_t)sh[16];
				si->global_volume = 64;
			}
		}
		pos = smp_hdr + 40 * (size_t)nsmp + data_len;
		abssmp += nsmp;
	}
	return bs;
fail:
	bass_song_free(bs);
	return NULL;
}

static const char *const mod_tags4[] = {"M.K.", "M!K!", "M&K!", "FLT4", "NSMS", "N.T.", NULL};

static int mod_channels(const uint8_t *tag)
{
	int i;
	for (i = 0; mod_tags4[i]; i++)
		if (!memcmp(tag, mod_tags4[i], 4))
			return 4;
	if (tag[0] == 'M' && tag[2] == 'K' && tag[1] >= 0x20 && tag[1] <= 0x2F && tag[3] >= 0x20 && tag[3] <= 0x2F)
		return 4;
	if (!memcmp(tag, "CD81", 4)) return 8;
	if (!memcmp(tag, "CD61", 4)) return 6;
	if (!memcmp(tag, "TDZ", 3) && tag[3] >= '1' && tag[3] <= '9') return tag[3] - '0';
	if (!memcmp(tag + 1, "CHN", 3) && tag[0] >= '1' && tag[0] <= '9') return tag[0] - '0';
	if (!memcmp(tag + 2, "CH", 2) && tag[0] >= '0' && tag[0] <= '3' && tag[1] >= '0' && tag[1] <= '9')
		return (tag[0] - '0') * 10 + tag[1] - '0';
	return 0;
}

static struct bass_song *bass_song_mod(song_t *csf, const uint8_t *d, size_t size)
{
	struct bass_song *bs;
	const int chans = mod_channels(d + 1080);
	int songlen, npat = 0, i, p, r, c;

	if (!chans)
		return NULL;
	songlen = d[950];
	if (songlen < 1 || songlen > 128)
		return NULL;
	for (i = 0; i < 128; i++)
		npat = MAX(npat, d[952 + i] + 1);
	bs = bass_song_alloc(npat, 0, 31);
	if (!bs)
		return NULL;
	bs->flags = BASS_FMT_MOD | BASS_FMT_NOTXM;
	bs->speed = 6;
	bs->tempo = 125;
	bs->global_volume = 64;
	bs->channels = MIN(chans, 64);
	bs->nch = chans;
	bs->norders = songlen;
	for (i = 0; i < songlen; i++)
		bs->orders[i] = d[952 + i];
	bs->restart = (d[951] < 127 && d[951] < songlen) ? d[951] : 0;
	for (i = 0; i < 64; i++) {
		bs->chn_pan[i] = ((i & 3) == 0 || (i & 3) == 3) ? 64 : 192;
		bs->chn_vol[i] = 64;
	}
	for (i = 1; i <= 31; i++) {
		const uint8_t *sh = d + 20 + 30 * (i - 1);
		struct bass_sample_info *si = &bs->samples[i];
		si->tune = (((sh[24] & 15) ^ 8) & 15) * 16;
		si->volume = sh[25];
		si->pan = -1;
		si->global_volume = 64;
	}
	for (p = 0; p < npat; p++) {
		const size_t base = 1084 + (size_t)p * 64 * 4 * chans;
		if (base + 64 * 4 * (size_t)chans > size)
			break;
		if (bass_song_alloc_pattern(bs, p, 64, bs->channels) < 0)
			goto fail;
		for (r = 0; r < 64; r++) {
			for (c = 0; c < bs->channels; c++) {
				const uint8_t *e = d + base + 4 * ((size_t)r * chans + c);
				struct bass_cell *cell = bs->patterns[p] + r * bs->channels + c;
				const int period = ((e[0] & 15) << 8) | e[1];
				cell->instr = (e[0] & 0xF0) | (e[2] >> 4);
				if (period)
					cell->note = (int)(12.0 * log2(6848.0 / period) + 0.5) + 1;
				xm_effect(cell, e[2] & 15, e[3], 1);
			}
		}
	}
	(void)csf;
	return bs;
fail:
	bass_song_free(bs);
	return NULL;
}

struct bass_song *bass_song_from_csf(song_t *csf, const void *data, size_t size, uint32_t behaviour)
{
	const uint8_t *d = data;
	struct bass_song *bs;
	int npat, nins, nsmp, i, p, r, c;
	int is_it = 0, is_s3m = 0, old_ins = 0, s3m_1x, first_used = -1;
	uint8_t used[MAX_CHANNELS] = {0};
	uint8_t s3m_chnset[32] = {0};

	if (d && size >= 17 && !memcmp(d, "Extended Module: ", 17))
		return bass_song_xm(csf, d, size);
	if (d && size >= 1084 && mod_channels(d + 1080))
		return bass_song_mod(csf, d, size);

	npat = csf_get_num_patterns(csf);
	nsmp = csf_get_num_samples(csf);
	nins = csf_get_num_instruments(csf);
	bs = bass_song_alloc(npat, nins, nsmp);
	if (!bs)
		return NULL;

	if (d && size >= 4 && !memcmp(d, "IMPM", 4)) {
		is_it = it_header(bs, d, size, &old_ins);
	} else if (d && size >= 0x60 && !memcmp(d + 44, "SCRM", 4)) {
		memcpy(s3m_chnset, d + 0x40, 32);
		is_s3m = s3m_header(bs, d, size, s3m_chnset);
	}
	if (!is_it && !is_s3m) {
		bass_song_free(bs);
		return NULL;
	}

	/* channels in use: an instrument or an effect anywhere in a stored
	 * pattern (IT); for S3M, a note or instrument on a PCM channel or an
	 * effect on any channel that isn't disabled (255). 1.x ignores
	 * channels set to 16 or more (AdLib and muted ones) altogether. */
	s3m_1x = is_s3m && (behaviour & BASS_B_S3M_1X);
	for (p = 0; p < npat; p++) {
		const song_note_t *pd = csf->patterns[p];
		if (!pd)
			continue;
		for (r = 0; r < csf->pattern_size[p]; r++) {
			for (c = 0; c < MAX_CHANNELS; c++) {
				const song_note_t *n = pd + r * MAX_CHANNELS + c;
				if (is_it) {
					if (n->instrument || n->effect)
						used[c] = 1;
				} else if (c < 32) {
					if ((n->note || n->instrument) && s3m_chnset[c] < 16)
						used[c] = 1;
					if (n->effect && (s3m_1x ? s3m_chnset[c] < 16 : s3m_chnset[c] != 255))
						used[c] = 1;
				}
			}
		}
	}
	bs->nch = 0;
	bs->channels = 0;
	for (c = 0; c < MAX_CHANNELS; c++) {
		if (used[c]) {
			if (first_used < 0)
				first_used = c;
			bs->nch++;
			bs->channels = c + 1;
		}
	}
	if (!bs->channels)
		bs->channels = 1;

	for (c = 0; c < 64; c++) {
		if (is_it && (csf->channels[c].flags & CHN_SURROUND))
			bs->chn_pan[c] = BASS_PAN_SURROUND;
	}

	/* orders: trailing entries that aren't patterns are dropped */
	for (i = 0; i < 256 && i < MAX_ORDERS; i++)
		bs->orders[i] = csf->orderlist[i];
	bs->norders = 0;
	for (i = 0; i < 256 && i < MAX_ORDERS; i++)
		if (csf->orderlist[i] < npat || (csf->orderlist[i] < 200 && csf->orderlist[i] < MAX_PATTERNS && csf->patterns[csf->orderlist[i]]))
			bs->norders = i + 1;
	if (is_s3m && !bs->norders && npat) {
		bs->orders[0] = 0;
		bs->norders = 1;
	}
	bs->restart = 0;

	/* The cells stay in song_t and are converted as the player reads
	 * them; what the conversion needs from the file is kept here. */
	bs->source = BASS_PAT_CSF;
	bs->csf = csf;
	bs->s3m = is_s3m;
	bs->s3m_1x_first = s3m_1x ? first_used : -1;
	memcpy(bs->s3m_chnset, s3m_chnset, sizeof(bs->s3m_chnset));
	for (c = 0; c < 64 && c < MAX_CHANNELS; c++) {
		bs->chn_used[c] = used[c];
		bs->chn_drop[c] = (is_it && (csf->channels[c].flags & CHN_MUTE)) || (is_s3m && c < 32 && s3m_chnset[c] >= 16);
		bs->chn_drop_fx[c] = s3m_1x && c < 32 && s3m_chnset[c] >= 16;
	}
	for (p = 0; p < npat; p++)
		if (csf->patterns[p] && csf->pattern_size[p])
			bs->rows[p] = (uint16_t)csf->pattern_size[p];

	for (i = 1; i <= nsmp; i++) {
		const song_sample_t *s = &csf->samples[i];
		struct bass_sample_info *si = &bs->samples[i];
		if (is_it && (bs->flags & BASS_FMT_LINEAR))
			si->tune = (uint32_t)bass_it_finetune(s->c5speed ? s->c5speed : 8363);
		else
			si->tune = s->c5speed;
		si->relnote = 0;
		si->volume = MIN(s->volume / 4, 64);
		si->pan = is_it ? smp_mul_pan(s) : -1;
		si->global_volume = is_it ? MIN(s->global_volume, 64) : 64;
		si->vib_type = s->vib_type;
		si->vib_sweep = s->vib_rate;
		si->vib_depth = s->vib_depth;
		si->vib_rate = s->vib_speed;
	}

	for (i = 1; i <= nins; i++) {
		const song_instrument_t *ins = csf->instruments[i];
		struct bass_instrument *bi = &bs->instruments[i];
		int n;
		if (!ins)
			continue;
		for (n = 0; n < 120; n++) {
			int note = ins->note_map[n];
			bi->note[n] = (note >= NOTE_FIRST && note <= NOTE_LAST) ? note - NOTE_FIRST : n;
			bi->sample[n] = (ins->sample_map[n] <= nsmp) ? ins->sample_map[n] : 0;
		}
		convert_envelope(&ins->vol_env, &bi->env[0], ins->flags, ENV_VOLUME, ENV_VOLLOOP,
			ENV_VOLSUSTAIN, ENV_VOLCARRY, 1);
		convert_envelope(&ins->pan_env, &bi->env[1], ins->flags, ENV_PANNING, ENV_PANLOOP,
			ENV_PANSUSTAIN, ENV_PANCARRY, 1);
		convert_envelope(&ins->pitch_env, &bi->env[2], ins->flags, ENV_PITCH, ENV_PITCHLOOP,
			ENV_PITCHSUSTAIN, ENV_PITCHCARRY, 32);
		if (ins->flags & ENV_FILTER)
			bi->env[2].flags |= BASS_ENV_FILTER;
		/* new instruments: fadeout x 32, which song_t holds; old ones
		 * are x 32 in BASS too, where Schism keeps x 64 */
		bi->fadeout = old_ins ? ins->fadeout / 2 : ins->fadeout;
		bi->global_volume = MIN(ins->global_volume, 128);
		bi->pan = (ins->flags & ENV_SETPANNING) ? (int16_t)MIN(ins->panning, 255) : -1;
		bi->nna = ins->nna;
		bi->dct = ins->dct;
		bi->dca = ins->dca;
		bi->pps = (int8_t)ins->pitch_pan_separation;
		bi->ppc = ins->pitch_pan_center; /* 0..119, C-5 = 60, as the file has it */
		bi->vol_swing = MIN(ins->vol_swing, 100);
		bi->pan_swing = (uint16_t)(ins->pan_swing * 4);
		bi->cutoff = ins->ifc;
		bi->resonance = ins->ifr;
	}

	return bs;
}
