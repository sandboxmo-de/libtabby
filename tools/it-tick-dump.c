/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules player's tick dump (TESTPLAN-players 8), its MIDI log and
 * render hashes. A test tool: it reads the player's internal state.
 *
 *   it-tick-dump [--chunk N] [--ticks N] [--frames N] [--middle] [--jump FRAME:MODE:ORDER:ROW]
 *                [--dump FILE] [--midi-log FILE] [--hash] [--rate HZ] [--format s16|float]
 *                [--interp N] [--loops N] [--no-ignore-back] [--no-ramping] [--tracker-compat] [--note-slides]
 *                [--mute FRAME:CHANNEL:0|1]... [--solo FRAME:CHANNEL]...
 *                [--voice-limit N | --voice-limit FRAME:N]... [--host-mute]
 *                [--key FRAME:CHANNEL:SAMPLE:INSTRUMENT:NOTE:VOLUME:EFFECT:PARAM]...
 *                [--key-up FRAME:CHANNEL:NOTE]... [--stop FRAME] [--stop-drops-tails]
 *                [--tick-dump-ticks N] [--start-lines FILE] IN
 *
 * Renders at 44100 Hz stereo, seed 1, with ignore_backward_jumps on, to the
 * song's end (or, with --dump, for --ticks ticks, 3000 by default). --hash
 * prints "sha256 of the 16-bit data:frames". An option's value can also follow an =.
 *
 * --mute and --solo turn on the tracker_mute option, unless --host-mute is there,
 * and act between two render calls at that frame. --solo is the tracker's solo key:
 * it solos the channel, or undoes it when the channel is soloed.
 *
 * --key plays a note as the tracker does for a key (TABBY_NOTE_TRACKER_KEY): -1 for no
 * sample, no instrument or the default volume, 0 for the channel's last sample or
 * instrument, and a letter or . for the effect. --key-up releases it. --stop stops the
 * song and leaves the player idle; --stop-drops-tails has it drop the voices' last
 * values, which the player lets decay. --start-lines writes the 64 channels' lines as
 * they are right after create. When the song ends, the next event comes at once.
 * --tick-dump-ticks is --ticks, and ends the run then without --dump too. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/edit.h"
#include "tabby/player.h"
#include "tabby/song.h"
#include "tabby/asset.h"
#include "player/player-internal.h"
#include "player/it/it.h"
#include "sha256.h"

struct run {
	FILE *dump;
	long ticks, limit;
	int limited;          /* the limit ends the run whether or not there's a dump */
	int stop;
	/* tick start frames, for the MIDI log */
	uint64_t *starts;
	size_t nstarts, room;
	uint64_t total;       /* frames delivered before the current call */
	uint64_t call_base;
	long cleanup;         /* messages still to come that a seek left behind */
	/* log lines of events, each before the message numbered at of the next call */
	struct { long at; char text[96]; } lines[256];
	int nlines, line;
	long pending, next_tick;  /* messages that waited for the call, which count for the tick to come */
};

/* What happens between render calls */
struct change {
	int kind;             /* 'm', 's', 'l', 'k', 'u' or 't' (stop) */
	long frame;
	int a, b;
	int sample, instrument, volume, effect, param;
	const char *text;     /* a key's, after the frame */
	int done;
};

static int cell_note(int n)
{
	return n;
}

/* The ids of the keys down, per channel and note */
static uint32_t held[IT_CHANNELS][256];

/* An IT file has no code for note slides, so a test file has Y and Z where it wants them up and
 * down */
static int note_slides(tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	tabby_edit *e;
	uint32_t n;
	int32_t k;

	if (tabby_edit_begin(&e, q) != TABBY_SONG_OK)
		return -1;
	for (n = 0; n < slots; n++) {
		const int32_t rows = tabby_song_pattern_rows(q, n);
		struct tabby_song_cell *c = rows > 0 ? tabby_edit_pattern(e, n, 0, TABBY_FORM_SOURCE) : NULL;

		for (k = 0; c && k < 64 * rows; k++) {
			if (c[k].type[1] == TABBY_CMD_IT_Z - 1)
				c[k].type[1] = TABBY_CMD_IT_NOTE_SLIDE_UP;
			else if (c[k].type[1] == TABBY_CMD_IT_Z)
				c[k].type[1] = TABBY_CMD_IT_NOTE_SLIDE_DOWN;
		}
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static int press(tabby_player *p, const struct change *ch)
{
	struct tabby_note n;
	uint32_t id = 0;

	memset(&n, 0, sizeof(n));
	n.size = sizeof(n);
	n.flags = TABBY_NOTE_TRACKER_KEY;
	if (ch->sample <= 0 && ch->instrument <= 0 && (!ch->sample || !ch->instrument))
		n.flags |= TABBY_NOTE_LAST_NUMBER;
	n.channel = ch->a;
	n.sample = ch->sample > 0 ? (uint32_t)ch->sample : 0;
	n.cell.instrument = (uint16_t)(ch->instrument > 0 ? ch->instrument : 0);
	n.cell.note = (uint16_t)(ch->b <= 120 ? ch->b : ch->b == IT_NOTE_OFF ? TABBY_NOTE_OFF
		: ch->b == IT_NOTE_CUT ? TABBY_NOTE_CUT : TABBY_NOTE_FADE);
	if (ch->volume >= 0) {
		n.cell.type[0] = TABBY_CMD_IT_VOLUME;
		n.cell.param[0] = (uint8_t)ch->volume;
	}
	if (ch->effect) {
		n.cell.type[1] = TABBY_CMD_IT_LETTER(ch->effect);
		n.cell.param[1] = (uint8_t)ch->param;
	}
	if (tabby_player_note_on(p, &n, &id) != TABBY_PLAYER_OK)
		return -1;
	held[ch->a][ch->b & 255] = id;
	return 0;
}

/* The dump prints each left/right pair in the reference's field order,
 * whose "left" is output channel 1 */
static void print_voice(FILE *f, const struct it_player *ip, int i)
{
	const struct it_voice *v = &ip->v[i];
	char fl[26];
	int k;

	for (k = 0; k < 25; k++)
		fl[k] = (v->flags >> k) & 1 ? IT_FLAG_LETTERS[k] : '.';
	fl[25] = 0;
	fprintf(f, "v %d own %d flags %s note %d pnote %d pins %d ins %u smp %u pos %016llx inc %016llx plen %u loop %u %u",
		i, v->owner, fl, v->note, v->pnote, v->pins, v->ins, v->smp, (unsigned long long)v->pos,
		(unsigned long long)v->inc, v->plen, v->loop_start, v->loop_end);
	fprintf(f, " freq %d ptarget %d c5 %u vol %d cvol %d ivol %d pan %d span %u vswing %d pswing %d fade %d",
		v->freq, v->ptarget, v->c5, v->vol, v->cvol, v->ivol, v->pan, v->span, v->vswing, v->pswing, v->fade);
	fprintf(f, " env %d %d %d fvol %d fpan %d calc %d tgt %d %d cur %d %d step %d %d rampn %d",
		v->env[0], v->env[1], v->env[2], v->fvol, v->fpan, v->calc, v->tgt[1], v->tgt[0], v->cur[1], v->cur[0],
		v->step[1], v->step[0], v->rampn);
	fprintf(f, " cut %d res %d nna %d vib %d %d %d %d trem %d %d %d %d %d pbr %d %d %d %d %d avib %d %d",
		v->cutoff, v->reso, v->nna, v->vib_type, v->vib_speed, v->vib_depth, v->vib_pos, v->trem_type,
		v->trem_speed, v->trem_depth, v->trem_pos, v->trem_delta, v->pbr_type, v->pbr_speed, v->pbr_depth,
		v->pbr_pos, v->pbr_delta, v->avib_depth, v->avib_pos);
	fprintf(f, " cnt %d %d %d %d %d %d %u %d %d", v->delay, v->cut, v->retrig, v->tremor, v->pl_count, v->pl_row,
		v->ns_count, v->ns_speed, v->ns_step);
	fprintf(f, " mem %d %d %d %d %d %x %d %d %d %d %d %d %d %d", v->m_vslide, v->m_d, v->m_ef, v->m_g, v->m_i,
		v->m_offset, v->m_j, v->m_n, v->m_p, v->m_q, v->m_s, v->m_t, v->m_w, v->macro);
	{
		const char *vn = v->r_vt ? tabby_itr_volume_name(v->r_vt) : ".";
		const char *fn = v->r_ft ? tabby_itr_effect_name(v->r_ft) : ".";

		fprintf(f, " rows %d %d %s %d %s %d", cell_note(v->r_note), v->r_ins, vn ? vn : "?", v->r_vp,
			fn ? fn : "?", v->r_fp);
	}
	fprintf(f, " lastins %d macro %d cmd %s tail %d %d\n", v->lastins, v->macro,
		v->rowcmd == IT_CMD_ARPEGGIO ? "J" : v->rowcmd == IT_CMD_TREMOR ? "I" : "-", v->tail[1], v->tail[0]);
}

static void hook(void *user, const struct it_player *ip, int ended)
{
	struct run *r = (struct run *)user;
	FILE *f = r->dump;
	int i;

	if (r->nstarts == r->room) {
		r->room = r->room ? r->room * 2 : 1024;
		r->starts = realloc(r->starts, r->room * sizeof(*r->starts));
		if (!r->starts)
			exit(1);
	}
	r->starts[r->nstarts++] = r->call_base + ip->en.midi.frame;
	if (f && r->ticks < r->limit) {
		fprintf(f, "tick %ld order %u row %u tir %d speed %u tempo %u gvol %d pgvol %d remain %u extra %u "
			"repeats %d len %u first %d\n", r->ticks, ip->cur_order, ip->cur_row,
			(int32_t)(ip->en.t.speed - ip->en.t.remain), ip->en.t.speed, ip->en.tempo, ip->en.gvol, ip->en.pgvol, ip->en.t.remain,
			ip->en.t.extra, ip->repeats, ended ? 0 : ip->en.t.tick_len, ip->en.t.first);
		for (i = 0; i < IT_CHANNELS; i++)
			print_voice(f, ip, i);
		/* in voice order, which a voice limit takes the list out of */
		for (i = IT_CHANNELS; i < IT_VOICES; i++) {
			int k;

			for (k = 0; k < ip->nmix && ip->mixlist[k] != i; k++)
				;
			if (k < ip->nmix)
				print_voice(f, ip, i);
		}
		fprintf(f, "mix %d", ip->nmix);
		for (i = 0; i < ip->nmix; i++)
			fprintf(f, " %d", ip->mixlist[i]);
		fprintf(f, "\nrng %08x\n", ip->en.rng);
		if (ended)
			fprintf(f, "end\n");
	}
	r->ticks++;
	if ((f || r->limited) && r->ticks >= r->limit)
		r->stop = 1;
}

static void *read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	void *d;
	long n;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	d = malloc(n > 0 ? (size_t)n : 1);
	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
		fclose(f);
		free(d);
		return NULL;
	}
	fclose(f);
	*size = (size_t)n;
	return d;
}

static long tick_of(const struct run *r, uint64_t frame)
{
	size_t lo = 0, hi = r->nstarts;

	/* the last tick that starts at or before frame */
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;

		if (r->starts[mid] <= frame)
			lo = mid + 1;
		else
			hi = mid;
	}
	return (long)lo - 1;
}

static void drain(tabby_event_ring *ring, struct run *r, FILE *log, uint64_t call_base)
{
	struct tabby_event ev;
	uint8_t msg[64];
	size_t len = 0;
	long count = 0;

	while (tabby_event_ring_pop(ring, &ev)) {
		size_t n, b;

		if (ev.type != TABBY_EVENT_SONG_MIDI)
			continue;
		n = (ev.asset >> 24) & 15;
		for (b = 0; b < n && len < sizeof(msg); b++)
			msg[len++] = (uint8_t)(b < 4 ? ev.id >> (8 * b) : ev.asset >> (8 * (b - 4)));
		if (ev.asset & 0x80000000u)
			continue;
		for (; log && r->line < r->nlines && r->lines[r->line].at <= count; r->line++)
			fputs(r->lines[r->line].text, log);
		count++;
		if (log) {
			if (r->cleanup > 0)
				fprintf(log, "post");
			else
				fprintf(log, "midi %ld", count <= r->pending ? r->next_tick : tick_of(r, call_base + ev.detail));
			for (b = 0; b < len; b++)
				fprintf(log, " %02X", msg[b]);
			fprintf(log, "\n");
		}
		if (r->cleanup > 0)
			r->cleanup--;
		len = 0;
	}
	for (; log && r->line < r->nlines; r->line++)
		fputs(r->lines[r->line].text, log);
	r->line = r->nlines = 0;
}

/* The messages waiting for the next render call: a length byte before each */
static long count_pending(const struct it_player *ip)
{
	long n = 0;
	size_t i = 0;

	while (i < ip->en.midi.pending_len) {
		i += 1 + (size_t)ip->midi_pending[i];
		n++;
	}
	return n;
}

/* The line an event has in the dump and the log */
static void describe(char *out, size_t size, const struct change *ch, uint64_t frames)
{
	char text[64];
	size_t i;

	switch (ch->kind) {
	case 'm':
		snprintf(text, sizeof(text), "mute %d %d", ch->a, ch->b);
		break;
	case 's':
		snprintf(text, sizeof(text), "solo %d", ch->a);
		break;
	case 'k':
		snprintf(text, sizeof(text), "key %s", ch->text);
		for (i = 0; text[i]; i++)
			if (text[i] == ':')
				text[i] = ' ';
		break;
	case 'u':
		snprintf(text, sizeof(text), "keyup %d %d", ch->a, ch->b);
		break;
	case 't':
		snprintf(text, sizeof(text), "stop");
		break;
	default:
		snprintf(text, sizeof(text), "limit %d", ch->a);
		break;
	}
	snprintf(out, size, "%s frame %llu\n", text, (unsigned long long)frames);
}

int main(int argc, char **argv)
{
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	struct run r;
	struct sha256 sh;
	tabby_player *p;
	tabby_event_ring *ring = NULL;
	struct it_player *ip;
	const char *in = NULL, *dump = NULL, *midi = NULL, *start = NULL;
	long chunk = 512, jump_frame = -1;
	int at_end = 0, middle = 0, hash = 0, jump_mode = 0, jump_order = 0, jump_row = 0, fmt = TABBY_PLAYER_S16;
	int interp = TABBY_INTERP_LINEAR, loops = 0, ignore_back = 1;
	unsigned rate = 44100;
	uint64_t frames = 0, end = UINT64_MAX;
	FILE *log = NULL;
	void *data, *buf;
	size_t size;
	char line[96];
	struct change *changes;
	char **args;
	int i, k, e, nchanges = 0, nargs = 1, ramping = 1, host_mute = 0, compat = 0, limit = 0, muting = 0,
		drop_tails = 0, slides = 0;

	memset(&r, 0, sizeof(r));
	r.limit = 3000;
	changes = calloc((size_t)argc + 1, sizeof(*changes));
	args = calloc(2 * (size_t)argc + 1, sizeof(*args));
	if (!changes || !args)
		return 1;
	for (i = 1; i < argc; i++) {
		char *eq = !strncmp(argv[i], "--", 2) ? strchr(argv[i], '=') : NULL;

		args[nargs++] = argv[i];
		if (eq) {
			*eq = 0;
			args[nargs++] = eq + 1;
		}
	}
	argc = nargs;
	argv = args;
	for (i = 1; i < argc; i++) {
		struct change *ch = &changes[nchanges];

		if (!strcmp(argv[i], "--chunk") && i + 1 < argc)
			chunk = atol(argv[++i]);
		else if (!strcmp(argv[i], "--ticks") && i + 1 < argc)
			r.limit = atol(argv[++i]);
		else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
			end = strtoull(argv[++i], NULL, 10);
		else if (!strcmp(argv[i], "--tick-dump-ticks") && i + 1 < argc) {
			r.limit = atol(argv[++i]);
			r.limited = 1;
		} else if (!strcmp(argv[i], "--middle"))
			middle = 1;
		else if (!strcmp(argv[i], "--hash"))
			hash = 1;
		else if (!strcmp(argv[i], "--dump") && i + 1 < argc)
			dump = argv[++i];
		else if (!strcmp(argv[i], "--midi-log") && i + 1 < argc)
			midi = argv[++i];
		else if (!strcmp(argv[i], "--rate") && i + 1 < argc)
			rate = (unsigned)atol(argv[++i]);
		else if (!strcmp(argv[i], "--interp") && i + 1 < argc)
			interp = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--loops") && i + 1 < argc)
			loops = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--no-ignore-back"))
			ignore_back = 0;
		else if (!strcmp(argv[i], "--no-ramping"))
			ramping = 0;
		else if (!strcmp(argv[i], "--host-mute"))
			host_mute = 1;
		else if (!strcmp(argv[i], "--tracker-compat"))
			compat = 1;
		else if (!strcmp(argv[i], "--note-slides"))
			slides = 1;
		else if (!strcmp(argv[i], "--mute") && i + 1 < argc) {
			if (sscanf(argv[++i], "%ld:%d:%d", &ch->frame, &ch->a, &ch->b) != 3)
				return 2;
			ch->kind = 'm';
			nchanges++;
			muting = 1;
		} else if (!strcmp(argv[i], "--solo") && i + 1 < argc) {
			if (sscanf(argv[++i], "%ld:%d", &ch->frame, &ch->a) != 2)
				return 2;
			ch->kind = 's';
			nchanges++;
			muting = 1;
		} else if (!strcmp(argv[i], "--key") && i + 1 < argc) {
			char fx;

			if (sscanf(argv[++i], "%ld:%d:%d:%d:%d:%d:%c:%i", &ch->frame, &ch->a, &ch->sample, &ch->instrument, &ch->b,
			    &ch->volume, &fx, &ch->param) != 8 || ch->a < 0 || ch->a >= IT_CHANNELS || ch->b < 0 || ch->b > 255)
				return 2;
			ch->effect = fx == '.' ? 0 : fx;
			ch->text = strchr(argv[i], ':') + 1;
			ch->kind = 'k';
			nchanges++;
		} else if (!strcmp(argv[i], "--stop-drops-tails")) {
			drop_tails = 1;
		} else if (!strcmp(argv[i], "--start-lines") && i + 1 < argc) {
			start = argv[++i];
		} else if (!strcmp(argv[i], "--stop") && i + 1 < argc) {
			ch->frame = atol(argv[++i]);
			ch->kind = 't';
			nchanges++;
		} else if (!strcmp(argv[i], "--key-up") && i + 1 < argc) {
			if (sscanf(argv[++i], "%ld:%d:%d", &ch->frame, &ch->a, &ch->b) != 3 || ch->a < 0 || ch->a >= IT_CHANNELS
			    || ch->b < 0 || ch->b > 255)
				return 2;
			ch->kind = 'u';
			nchanges++;
		} else if (!strcmp(argv[i], "--voice-limit") && i + 1 < argc) {
			i++;
			if (sscanf(argv[i], "%ld:%d", &ch->frame, &ch->a) == 2) {
				ch->kind = 'l';
				nchanges++;
			} else {
				limit = atoi(argv[i]);
			}
		} else if (!strcmp(argv[i], "--format") && i + 1 < argc) {
			i++;
			fmt = !strcmp(argv[i], "float") ? TABBY_PLAYER_FLOAT : TABBY_PLAYER_S16;
		} else if (!strcmp(argv[i], "--jump") && i + 1 < argc) {
			char mode[16];

			if (sscanf(argv[++i], "%ld:%15[a-z]:%d:%d", &jump_frame, mode, &jump_order, &jump_row) != 4)
				return 2;
			jump_mode = !strcmp(mode, "keep") ? TABBY_SEEK_KEEP : !strcmp(mode, "cut") ? TABBY_SEEK_CUT
				: !strcmp(mode, "reset") ? TABBY_SEEK_RESET : TABBY_SEEK_PLAYTHROUGH;
		} else
			in = argv[i];
	}
	if (!in || chunk < 1) {
		fprintf(stderr, "usage: it-tick-dump [options] IN\n");
		return 2;
	}
	data = read_file(in, &size);
	if (!data)
		return 1;
	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_IT;
	so.untagged_mod = 1;
	e = tabby_song_import(data, size, &so, &song);
	free(data);
	if (e != TABBY_SONG_OK) {
		fprintf(stderr, "import error %d\n", e);
		return 1;
	}
	if (slides && note_slides(song.sequence) != TABBY_SONG_OK) {
		fprintf(stderr, "the edit was refused\n");
		return 1;
	}
	if (midi && tabby_event_ring_create(&ring, 65536, NULL) != 0)
		return 1;
	tabby_player_options_default(&po);
	po.ruleset = TABBY_SONG_RULES_IT;
	po.rate = rate;
	po.seed = 1;
	po.loops = loops;
	po.interpolation = interp;
	po.ignore_backward_jumps = ignore_back;
	po.events = ring;
	po.midi_events = ring != NULL;
	po.ramping = ramping;
	po.tracker_mute = muting && !host_mute;
	po.voice_limit = limit;
	po.tracker_compat = compat;
	e = tabby_player_create(&p, song.sequence, &po);
	tabby_song_release(&song);
	if (e != TABBY_PLAYER_OK) {
		fprintf(stderr, "player error %d\n", e);
		return 1;
	}
	ip = tabby_player_it_of(p);
	if (dump) {
		r.dump = fopen(dump, "w");
		if (!r.dump)
			return 1;
	}
	if (midi) {
		log = fopen(midi, "w");
		if (!log)
			return 1;
	}
	if (start) {
		FILE *f = fopen(start, "w");

		if (!f)
			return 1;
		for (i = 0; i < IT_CHANNELS; i++)
			print_voice(f, ip, i);
		fclose(f);
	}
	ip->hook = hook;
	ip->hook_user = &r;
	if (middle) {
		int count;

		tabby_player_orders(p, &count);
		tabby_player_seek(p, count / 2, 0, TABBY_SEEK_PLAYTHROUGH);
	}
	buf = malloc((size_t)chunk * 2 * 4);
	sha256_init(&sh);
	while (!r.stop && frames < end) {
		long want = chunk;
		size_t got;
		struct change *due = NULL;

		/* past the end, the next one comes at the end */
		if (at_end)
			for (i = 0; i < nchanges; i++)
				if (!changes[i].done && (!due || changes[i].frame < due->frame))
					due = &changes[i];
		if (due) {
			due->frame = (long)frames;
			due = NULL;
			at_end = 0;
		}
		for (i = 0; i < nchanges; i++) {
			struct change *ch = &changes[i];

			if (ch->done || (uint64_t)ch->frame != frames)
				continue;
			ch->done = 1;
			describe(line, sizeof(line), ch, frames);
			if (r.dump)
				fputs(line, r.dump);
			if (log && r.nlines < (int)(sizeof(r.lines) / sizeof(r.lines[0]))) {
				r.lines[r.nlines].at = count_pending(ip);
				strcpy(r.lines[r.nlines++].text, line);
			}
			if (ch->kind == 'm') {
				tabby_player_mute(p, ch->a, ch->b);
			} else if (ch->kind == 's') {
				tabby_player_solo(p, ch->a, ch->a >= 0 && ch->a < 64 && ip->mutes != ~((uint64_t)1 << ch->a));
			} else if (ch->kind == 't') {
				for (k = 0; drop_tails && k < IT_VOICES; k++)
					ip->v[k].tail[0] = ip->v[k].tail[1] = 0;
				tabby_player_stop(p);
			} else if (ch->kind == 'k' || ch->kind == 'u') {
				if (ch->kind == 'k') {
					if (press(p, ch) < 0)
						return 2;
				} else if (held[ch->a][ch->b]) {
					tabby_player_note_off(p, held[ch->a][ch->b], TABBY_NOTE_RELEASE);
					held[ch->a][ch->b] = 0;
				}
				if (r.dump)
					print_voice(r.dump, ip, ch->a);
			} else {
				po.voice_limit = ch->a;
				if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK)
					return 2;
			}
		}
		if (jump_frame >= 0 && (uint64_t)jump_frame > frames && (uint64_t)jump_frame - frames < (uint64_t)want)
			want = (long)((uint64_t)jump_frame - frames);
		if (jump_frame >= 0 && ((uint64_t)jump_frame == frames || at_end)) {
			const char *name = jump_mode == TABBY_SEEK_KEEP ? "keep" : jump_mode == TABBY_SEEK_CUT ? "cut"
				: jump_mode == TABBY_SEEK_RESET ? "reset" : "play";

			for (k = 0; k < 2; k++) {
				FILE *f = k ? log : r.dump;

				if (f)
					fprintf(f, "seek %s %d %d frame %llu\n", name, jump_order, jump_row,
						(unsigned long long)frames);
			}
			tabby_player_seek(p, jump_order, jump_row, jump_mode);
			r.cleanup = count_pending(ip);
			jump_frame = -1;
			at_end = 0;
			want = chunk;
		}
		for (i = 0; i < nchanges; i++)
			if (!changes[i].done && (uint64_t)changes[i].frame > frames
			    && (uint64_t)changes[i].frame - frames < (uint64_t)want)
				want = (long)((uint64_t)changes[i].frame - frames);
		if (end - frames < (uint64_t)want)
			want = (long)(end - frames);
		r.call_base = frames;
		r.pending = count_pending(ip);
		r.next_tick = (long)r.nstarts;
		got = tabby_player_render(p, buf, (size_t)want, fmt);
		if (ring)
			drain(ring, &r, log, frames);
		if (got)
			sha256_update(&sh, buf, got * 2 * (fmt == TABBY_PLAYER_S16 ? 2 : 4));
		frames += got;
		if (got < (size_t)want) {
			/* what's asked for past the end comes at the end */
			for (i = 0; i < nchanges && changes[i].done; i++)
				;
			if (jump_frame < 0 && i == nchanges)
				break;
			at_end = 1;
		}
	}
	if (hash) {
		char hex[65];

		sha256_hex(&sh, hex);
		printf("%s:%llu\n", hex, (unsigned long long)frames);
	}
	if (r.dump)
		fclose(r.dump);
	if (log)
		fclose(log);
	free(buf);
	free(changes);
	free(args);
	free(r.starts);
	tabby_player_destroy(p);
	tabby_event_ring_destroy(ring);
	return 0;
}
