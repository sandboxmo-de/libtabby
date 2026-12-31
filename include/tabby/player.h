/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Players: render a song model's sequence under a player rule set.
 *
 * A player reads a sequence, the instrument set it's bound to and the bank
 * that set is bound to, and never writes to any of them, so any number of
 * players can share them. Everything a player needs is allocated in
 * tabby_player_create(), and without a max_rate also in tabby_player_set_options()
 * for a new rate; render, seek, position, mute and solo never allocate.
 *
 * Threads: render may run on an audio thread, and with a max_rate so may
 * tabby_player_set_options(), as it says there; every other call belongs to one
 * control thread. A host that mixes on an audio thread makes the calls on a
 * player, and tabby_edit_commit(), under the lock its callback holds.
 * Creating a player doesn't need the lock, and different players may render on
 * different threads even when they share assets. */

#ifndef TABBY_PLAYER_H_
#define TABBY_PLAYER_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/asset.h"
#include "tabby/song.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes; the values match tabby/song.h's */
enum {
	TABBY_PLAYER_OK = 0,
	TABBY_PLAYER_ERR_ARGUMENT = -1,    /* NULL pointer, bad option, or a mode the rule set lacks */
	TABBY_PLAYER_ERR_NOMEM = -2,
	TABBY_PLAYER_ERR_UNSUPPORTED = -4, /* a call this build or rule set doesn't have yet */
	TABBY_PLAYER_ERR_RULESET = -5,     /* the rule set isn't in this build */
	TABBY_PLAYER_ERR_CONTENT = -6,     /* the rule set can't play this content */
	TABBY_PLAYER_ERR_POSITION = -7,    /* a seek target outside the song */
	TABBY_PLAYER_ERR_STATE = -8,       /* a saved state that's damaged or doesn't fit this player */
	TABBY_PLAYER_ERR_BUSY = -9,        /* an edit (tabby/edit.h) is open on the song */
	/* not an error: a play-through seek whose row playing from the start
	 * never reaches, so the player started there as the reset mode does */
	TABBY_PLAYER_SEEK_UNREACHED = 1,
};

/* Output formats. Channels are interleaved, left first. */
enum {
	TABBY_PLAYER_S16 = 0,      /* int16_t, native byte order */
	TABBY_PLAYER_FLOAT,        /* float, full scale +-1.0 */
	TABBY_PLAYER_S32_ADD,      /* adds into the caller's int32_t at 16-bit scale, wrapping */
	TABBY_PLAYER_S32,          /* int32_t, full scale 2^31 */
};

/* Seek modes */
enum {
	TABBY_SEEK_RESET = 0,      /* the song's initial state, voices cut */
	TABBY_SEEK_KEEP,           /* song state and voices kept, the tick's remainder dropped */
	TABBY_SEEK_CUT,            /* song state kept, voices cut */
	TABBY_SEEK_PLAYTHROUGH,    /* the state playing from the start to the row gives; needs
	                              the playthrough option at create */
};

/* IT rules: interpolation */
enum {
	TABBY_INTERP_NEAREST = 0,
	TABBY_INTERP_LINEAR,
	TABBY_INTERP_CUBIC,
	TABBY_INTERP_POLYPHASE,
	TABBY_INTERP_GAUSSIAN,     /* the PlayStation's */
};

/* playthrough's default: on for the IT rules, off for BASS */
#define TABBY_PLAYTHROUGH_DEFAULT (-1)

struct tabby_player_options {
	size_t size;               /* sizeof(struct tabby_player_options) */
	int ruleset;               /* TABBY_SONG_RULES_*; DEFAULT means the sequence's import rule set */
	uint32_t flags;            /* the rule set's behavior flags; 0 means its own preset */
	unsigned rate;             /* Hz, 4000..192000 */
	int channels;              /* 2, or 1 for the rule set's mono mix */
	uint32_t seed;             /* the random generator's seed */
	int loops;                 /* further wraps at the end of the song: -1 for ever, 0 to stop */
	int amplify;               /* BASS: 0..100 */
	const struct tabby_song_allocator *allocator; /* NULL: malloc and free */
	int playthrough;           /* reserve the play-through seek's memory at create: 1, 0, or
	                              TABBY_PLAYTHROUGH_DEFAULT */
	tabby_event_ring *events;  /* where render posts TABBY_EVENT_SONG_* events, or NULL */
	int row_events;            /* post a row event at every row start too */
	/* IT rules only; the BASS rule sets ignore them */
	int interpolation;         /* TABBY_INTERP_* */
	int ramping;               /* volume ramps */
	int surround;              /* surround voices play with the right side inverted */
	int ignore_backward_jumps; /* position jumps to an earlier order are skipped */
	int seek_declick;          /* a short fade from the last frame after a seek */
	unsigned seek_mix_ms;      /* milliseconds a play-through seek mixes before its target */
	int midi_events;           /* post the song's MIDI messages (TABBY_EVENT_SONG_MIDI) */
	int tracker_mute;          /* mute and solo work as in Schism's tracker; see
	                              tabby_player_mute() */
	int voice_limit;           /* how many voices are heard at once, 4..256, or 0 for no limit.
	                              The loudest are kept, about as Schism does playing live */
	int tracker_compat;        /* for a front end that has to match a tracker exactly: songs from
	                              that tracker's old versions play as it plays them today. Eleven
	                              of the song's compatibility flags count as set, and a few of the
	                              tracker's own rules apply in every song, such as for pitch slides
	                              at their limits, random panbrello and retriggers. */
	unsigned max_rate;         /* the highest rate the player will be set to later, up to 192000.
	                              Create reserves what that rate needs, so a new rate allocates
	                              and frees nothing, and tabby_player_set_options() can be called
	                              from a render thread. 0 reserves nothing. */
};

/* rate 48000, 2 channels, seed 1, loops 0, amplify 50, playthrough
 * TABBY_PLAYTHROUGH_DEFAULT, linear interpolation, ramping, surround and
 * the seek declick on, seek_mix_ms 1000, the rest 0 */
void tabby_player_options_default(struct tabby_player_options *opt);

typedef struct tabby_player tabby_player;

/* Makes a player for a sequence that's bound to its instrument set and bank.
 * The player takes a reference on the sequence. It may build the bank's edge
 * records for its rule set; that's the only change it makes to an asset. On
 * any error *out is NULL and nothing is left allocated. */
int tabby_player_create(tabby_player **out, tabby_song_sequence *sequence,
	const struct tabby_player_options *opt);
void tabby_player_destroy(tabby_player *p);
/* The rule set in use, TABBY_SONG_RULES_IT, _BASS20 or _BASS18: what was asked
 * for, or the sequence's import rule set for DEFAULT. 0 for NULL. */
int tabby_player_ruleset(const tabby_player *p);

/* Changes the flags a rule set lets change while playing, the amplify level,
 * the loop count, the rate, the event ring and the voice limit, between render calls.
 * The rule set, the channel count, the seed, the allocator, max_rate, tracker_mute and
 * tracker_compat need a new player. On an error nothing changes.
 *
 * Under the BASS rules a new rate allocates, unless the player was created with a
 * max_rate. With one, a rate above it is the argument error, and the call never
 * allocates or frees, so a render thread can make it between two render calls, under the
 * lock that render holds, whether or not an edit is open. It can change everything there
 * that this call changes at all, apart from flags: those are for the control thread,
 * with no edit open. Without a max_rate the whole call is.
 *
 * A new rate counts from the next frame. Under the BASS rules the rest of the current
 * tick lasts as long as it would have, and notes keep their pitch. Under the IT rules the
 * tick keeps the frames it had left, and notes get their steps for the new rate at the
 * next tick. */
int tabby_player_set_options(tabby_player *p, const struct tabby_player_options *opt);

/* Writes up to frames frames and returns how many it wrote: all of them, or
 * fewer when the song ends, and 0 after that. */
size_t tabby_player_render(tabby_player *p, void *out, size_t frames, int format);

/* Moves to a row of an order. TABBY_PLAYER_ERR_POSITION for a target outside
 * the song, TABBY_PLAYER_ERR_ARGUMENT for a mode the rule set doesn't have
 * (or play-through on a player created without it); either way nothing
 * changes. A play-through seek to a row that playing from the start never
 * reaches (the song ends, comes back to a row it has played, or a limit of
 * 2^18 ticks for BASS and 2^22 rows for the IT rules runs out) starts there
 * as the reset mode does and returns TABBY_PLAYER_SEEK_UNREACHED. So does one
 * past a row at speed 0, which under the IT rules lasts 2^32 ticks. Every mode
 * keeps the loop count.
 *
 * TABBY_SEEK_CUT also takes an order that is the end marker or lies past the list, whatever the
 * row. The song then goes on as it does after its end, with the speed, tempo, global volume,
 * and channel state it has. Under the IT rules that's from its first order, whatever the restart
 * position, since they have that as a jump on the song's last row, which isn't played here. Under
 * the BASS rules it's from the restart position where the format has one. restarts counts it
 * as it does the end of the list, and a song with no repeat left ends. Under the IT rules that's
 * a song that comes back to a row it has played since the last seek to an order. A skip marker (+++) goes on to the next order. The error is then
 * for a list with nothing to play.
 *
 * Under the BASS rules the random numbers go on from where they were after a reset
 * seek, as in BASS, so a song with random effects can sound different the second time.
 * Under the IT rules a reset seek starts them again from the seed. */
int tabby_player_seek(tabby_player *p, int order, int row, int mode);

/* Transport, for a tracker. Every call here is made under the lock render
 * holds, and none allocates. Any seek goes back to playing the song.
 *
 * Stop cuts every voice as the cut seek does, puts the running speed, tempo,
 * global volume and channel settings back to the song's initial ones, and
 * leaves the player idle: render fills every call, ticks run and voices sound,
 * and no rows are read. The position stays on the last row played. */
int tabby_player_stop(tabby_player *p);

/* Plays one row of a pattern for the row's own length, starting with the next
 * frame, and then goes idle with its voices still sounding. It keeps the
 * voices and channel state it finds. Speed, tempo and volume commands act;
 * jumps, breaks, pattern loops and pattern delays don't. */
int tabby_player_play_row(tabby_player *p, int pattern, int row);

/* Plays one pattern over and over from a row, whether or not an order uses it.
 * mode is TABBY_SEEK_RESET, _KEEP or _CUT. loops is how many more times it
 * repeats, -1 for ever, apart from the player's own loops option. A Bxx starts
 * the pattern again, a Cxx starts it again at its row. Each restart posts a
 * wrap event, and after the last pass the player ends. Positions and row events
 * have order -1. A pattern the song doesn't have plays as 64 empty rows. The
 * position error is for a pattern number the song's format doesn't allow, or a
 * row the pattern doesn't have. */
int tabby_player_loop_pattern(tabby_player *p, int pattern, int row, int mode, int loops);

/* Plays an order next, once, when the current pattern ends or breaks; -1 takes
 * it back. A Bxx that comes first wins and drops it, and so does a seek or a
 * stop. While a pattern loops, or with the order locked, a Bxx picks no order,
 * so the one set here is used. It ends a pattern loop. */
int tabby_player_set_next_order(tabby_player *p, int order);

/* While it's on, every order change starts the current order again, a Bxx
 * included, and the song doesn't wrap or end. A next order set by hand is used
 * and then locked, a seek moves the lock to its target, and stop clears it. */
int tabby_player_lock_order(tabby_player *p, int on);

/* Changes a running value until a command in the song or a reset changes it:
 * speed 1..255, tempo 31..255, or global volume 0..128 on IT's scale. */
enum { TABBY_LIVE_SPEED = 0, TABBY_LIVE_TEMPO, TABBY_LIVE_GLOBAL_VOLUME };
int tabby_player_set_live(tabby_player *p, int what, int value);

/* ------------------------------------------------------------------------ */
/* Playing single notes */

#define TABBY_LANE_AUTO (-1)

/* When a note starts: with the next frame, or in step with the song */
enum { TABBY_NOTE_NEXT_FRAME = 0, TABBY_NOTE_NEXT_TICK };
/* How a note ends: the rule set's note off, its note cut, or the instrument's
 * fadeout (the cut when it has none) */
enum { TABBY_NOTE_RELEASE = 0, TABBY_NOTE_STOP, TABBY_NOTE_FADE_OUT };

/* A note's flags. TRACKER_KEY makes a recorded note the one Schism plays for a key
 * pressed on a channel, which isn't quite the cell it writes: see
 * tabby_player_note_on(). With it, a note that names neither an instrument nor a
 * sample plays nothing, or with LAST_NUMBER the channel's last one, as typing a note
 * in Schism's pattern editor does. The BASS rule sets and previews ignore both, and
 * LAST_NUMBER does nothing by itself. */
enum { TABBY_NOTE_TRACKER_KEY = 0x1, TABBY_NOTE_LAST_NUMBER = 0x2 };

/* A note is a pattern cell played now: the note map, new note action,
 * duplicate check and default volume and pan come from the code that plays a row.
 * Commands on the whole song (speed, tempo, global volume, jumps, breaks,
 * pattern loops and delays) do nothing. Clear the struct, set size, and fill in
 * what's needed:
 *
 *   an instrument, or a sample in a sample-mode song   cell.instrument
 *   a sample in either mode                            sample
 *   an instrument with a chosen sample                 both
 *   a volume                                           TABBY_CMD_IT_VOLUME in slot 0
 *   an effect                                          slot 1 */
struct tabby_note {
	size_t size;               /* sizeof(struct tabby_note) */
	int channel;               /* recorded: the song channel 0..63; preview: a lane, or TABBY_LANE_AUTO */
	int start;                 /* TABBY_NOTE_NEXT_FRAME or _NEXT_TICK */
	struct tabby_song_cell cell;  /* in the IT form, whatever the song's format */
	uint32_t sample;           /* 0: as the cell says; otherwise this sample */
	/* previews only, NULL for a recorded note */
	tabby_song_instruments *instruments;  /* NULL: the followed song's */
	tabby_song_bank *bank;     /* NULL: the instrument set's, or the song's */
	uint32_t flags;            /* TABBY_NOTE_TRACKER_KEY, TABBY_NOTE_LAST_NUMBER */
};

/* Records a note onto a song channel: it plays there as a cell would, with the
 * channel's volume, pan, effect memory and mute, and the channel's old note gets
 * its new note action. The cell's row lasts the song's speed; the next cell in the
 * song on that channel that isn't empty takes the channel back. A note that waits
 * for the next tick plays in place of that tick's own cell, and a newer one
 * replaces it. After the song has ended, a note leaves the player idle.
 *
 * *id names the note until it stops, wherever a new note action moves it; it's
 * 0 when there's nothing to play. Under the IT rules a sample number past the song's
 * count, up to 235, is an empty slot: it plays silence, with id 0, in place of the
 * channel's old note. TABBY_PLAYER_ERR_ARGUMENT for a channel, note, instrument,
 * sample or command that isn't valid.
 *
 * With TABBY_NOTE_TRACKER_KEY, under the IT rules, the note is written straight into
 * the channel's voice and heard from the next tick, whatever start says. The channel
 * goes to full volume, center or the sound's own pan, and the filter the instrument
 * sets or none; an instrument with a chosen sample plays the one it maps; slot 0
 * counts only as a set volume; and the effect acts as on a row's later ticks, until the
 * song's next row. All of that stays on the channel for the song's next notes, and
 * after a sample alone, or a note that names nothing, in an instrument-mode song, the
 * song's cells there without an instrument number play no note. The note can also be a note off, cut or fade, or
 * none. Releasing it acts on whatever the channel plays by then, unless another note
 * has been recorded there.
 *
 * Both calls are made under the lock render holds and never allocate. */
int tabby_player_note_on(tabby_player *p, const struct tabby_note *n, uint32_t *id);
/* Ends a note as TABBY_NOTE_* says; id 0 ends every recorded one. An id that
 * doesn't sound any more is fine. A note released before it has started is
 * released right after it does. */
int tabby_player_note_off(tabby_player *p, uint32_t id, int how);

struct tabby_player_position {
	int order, row;            /* of the last frame delivered; order -1 while a pattern loops or a
	                              row plays alone */
	uint64_t frames;           /* delivered since create or the last seek */
	int tick;                  /* the tick within the row (IT rules; 0 for BASS) */
	uint64_t section_offset;   /* IT rules: frames from the start of the song section a
	                              play-through seek replayed to its target; 0 for BASS */
	uint32_t restarts;         /* how often playback has started over, see below */
};
/* *restarts goes up by one when the song has come to the end of its order list, by itself or
 * with a jump there, and goes on from its first order. It also does each time a pattern that
 * loops starts again. The new number comes with the first row of the new pass. Jumps to an
 * order of the list, pattern loops, and a restart position further into the song don't change it,
 * nor does anything while the order is locked. A last repeat that ends the song starts nothing
 * over, so it doesn't count. An F00 that starts an XM or MTM again under the BASS rules counts
 * like the end of the list.
 *
 * It's 0 for a new player, after TABBY_SEEK_RESET and a stop, and when a pattern starts to
 * loop. Going to another order keeps it, and a saved state has it. */
void tabby_player_position(const tabby_player *p, struct tabby_player_position *pos);

/* ------------------------------------------------------------------------ */
/* Live state (what a tracker shows). The three calls below are made under the
 * lock render holds and never allocate. */

/* Where a player's rows come from. A row played alone counts as idle. */
enum {
	TABBY_PLAYER_SONG = 0,     /* the order list */
	TABBY_PLAYER_PATTERN,      /* one pattern, over and over */
	TABBY_PLAYER_IDLE,         /* nothing; voices can still sound */
	TABBY_PLAYER_ENDED,        /* the song is over, and render returns 0 */
};

struct tabby_player_snapshot {
	size_t size;               /* sizeof(struct tabby_player_snapshot), set by the caller */
	int mode;                  /* TABBY_PLAYER_SONG, ... */
	/* the row of the last frame delivered; order -1 when no order plays it, and
	 * tick the tick within the row */
	int order, pattern, row, tick;
	int speed, tempo;          /* the running values */
	int global_volume;         /* 0..128 */
	uint64_t frames, section_offset;  /* as in struct tabby_player_position */
	int voices;                /* sounding now */
	int peak_voices;           /* the most at a tick since the last seek or stop */
	int next_order;            /* set by hand and not used yet, or -1 */
	int order_locked;
};

/* Voice flags */
#define TABBY_VOICE_SURROUND 0x01u
#define TABBY_VOICE_MUTED    0x02u  /* by the host or by the song */
#define TABBY_VOICE_RELEASED 0x04u
#define TABBY_VOICE_FADING   0x08u
#define TABBY_VOICE_FILTER   0x10u  /* the resonant filter is on */
#define TABBY_VOICE_UNHEARD  0x20u  /* past voice_limit when the last frame was mixed */

/* A voice, in the same units under every rule set */
struct tabby_player_voice {
	int channel;               /* the pattern channel, or a preview's lane */
	int background;            /* 1 once a new note action has moved it off the channel */
	uint32_t sample, instrument;  /* 0 none */
	/* what the numbers are in, NULL for none; good until the next call that can
	 * let go of them */
	const tabby_song_bank *bank;
	const tabby_song_instruments *instruments;
	int note;                  /* 1..120, as the cell has it; 120 for any of an MO3's higher notes */
	uint32_t id;               /* from a note call, or 0 */
	uint32_t position;         /* sample frame */
	int32_t step;              /* 16.16 sample frames per output frame, negative going backward */
	int volume;                /* the note's, 0..64 */
	int final_volume;          /* with the envelope, the fade and every other volume but the
	                              song's mixing volume: 0..65535 */
	int channel_volume;        /* 0..64 */
	int fade;                  /* what the fadeout has left of the note: 65535 before it starts, to 0 */
	int pan, final_pan;        /* 0..256, 128 center; final with the envelope and the rest */
	uint32_t flags;            /* TABBY_VOICE_* */
	int cutoff, resonance;     /* 0..127 */
	int envelope[3];           /* ticks into the volume, pan and pitch envelopes, or -1: where the
	                              tick being heard took its value, so a note's first tick is 0.
	                              Schism's own counters are already at the next tick's */
	int level;                 /* 0..65535: the loudest point of about the next 256 frames, at
	                              the final volume; 0 for a muted voice */
};

/* Copies the state as the last render call left it. Returns how many voices
 * sound, and fills in up to max_voices of them, channels first; voices may be
 * NULL with max_voices 0. TABBY_PLAYER_ERR_ARGUMENT otherwise. A channel's level
 * is the largest of its voices'. */
int tabby_player_snapshot(const tabby_player *p, struct tabby_player_snapshot *s,
	struct tabby_player_voice *voices, int max_voices);

/* The samples or instruments whose notes have started since the bits were
 * cleared: bit n - 1 (of byte (n - 1) / 8, from the lowest) for number n.
 * Recorded notes count. A play-through seek counts the notes that sound where
 * it lands. Bytes past the last number are 0. clear forgets them all; bits may
 * be NULL with bytes 0 to do only that. */
enum { TABBY_PLAYED_SAMPLES = 0, TABBY_PLAYED_INSTRUMENTS };
int tabby_player_played(tabby_player *p, int what, uint8_t *bits, size_t bytes, int clear);

/* 1 once the song has ended and its last frame has been delivered */
int tabby_player_ended(const tabby_player *p);

/* The frames the song plays from its start until it first loops or ends,
 * at the player's current rate; 0 when the rule set has no definition, or
 * once an edit has changed the way the song goes. UINT64_MAX stands for more
 * than fits, which only rows at speed 0 can come to. */
uint64_t tabby_player_duration(const tabby_player *p);

/* Saves the play state into buf when it has room and returns the state's
 * size in bytes; with buf NULL or too small it only returns the size. 0
 * when the rule set has no saved states. */
size_t tabby_player_save_state(const tabby_player *p, void *buf, size_t size);
/* Loads a state saved by a player for the same song (or an edited copy of
 * it). The options stay the player's own, apart from the rate, which becomes
 * the one the state was saved at; tabby_player_set_options() changes it back.
 * Mute and solo come from the state, so a player with tracker_mute takes only states
 * from one with it, and one without it only the others. The same goes for
 * tracker_compat, since it can change what a voice's pitch means. A voice whose sample or instrument an
 * edit removed stops. TABBY_PLAYER_ERR_STATE when the state doesn't fit; on
 * any error nothing changes. */
int tabby_player_load_state(tabby_player *p, const void *buf, size_t size);

/* The order list as the rule set plays it. The pointer is good until the
 * next edit's commit. */
const uint8_t *tabby_player_orders(const tabby_player *p, int *count);

/* Bytes the player holds through its allocator */
size_t tabby_player_bytes(const tabby_player *p);

/* Mute and solo act on the 64 pattern channels and take effect at the next
 * render call. A muted channel keeps running and is mixed as before; only
 * its voices' output, background voices included, is left out. While any
 * channel is soloed, every channel that isn't is muted. They're player
 * state; the song's own channel settings stay as they are.
 *
 * With the tracker_mute option each channel has one mute setting, which starts as
 * the song's, so a channel the song mutes can be unmuted, and every kind of seek
 * keeps it. The channel's voices go silent at the next tick and keep moving. A note
 * that starts on a muted channel replaces the old one without its new note action,
 * so unmuting brings back only what's still playing. Soloing a channel unmutes it
 * and mutes the other 63; only one is soloed at a time. Undoing that puts every
 * channel back to its remembered setting: the song's, or unmuted if the channel
 * has been unmuted since. A channel muted by hand is therefore heard again. */
int tabby_player_mute(tabby_player *p, int channel, int on);
int tabby_player_solo(tabby_player *p, int channel, int on);

/* Derives the player's instrument and sample records again from the
 * sequence's current bindings, after tabby_song_sequence_bind(). Notes that
 * start after it resolve into the new records; voices already playing keep
 * what they resolved until the next rebind.
 *
 * The same number is the same instrument (or sample, in sample mode) before and
 * after it. In an IT, a number alone on a note from before the rebind lets its
 * sample play on and gives it the new record's volume, and a note without a number
 * plays the new record of the channel's number. When the new records don't have
 * the number, a cell with it leaves the old note alone in instrument mode; in
 * sample mode a note ends it, and a number alone doesn't.
 *
 * The sequence must be bound to an instrument set and a bank
 * (TABBY_PLAYER_ERR_ARGUMENT otherwise). On any error the player keeps what it
 * had. */
int tabby_player_rebind(tabby_player *p);

#ifdef __cplusplus
}
#endif

#endif
