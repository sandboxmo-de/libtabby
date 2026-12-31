/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits: changing a song while it plays.
 *
 * An edit is a transaction on a sequence and what it's bound to:
 *
 *   tabby_edit *e;
 *   tabby_edit_begin(&e, song.sequence);
 *   cells = tabby_edit_pattern(e, 3, 0, TABBY_FORM_SOURCE);
 *   if (cells)
 *           cells[row * 64 + channel].note = TABBY_NOTE_FIRST + 60;
 *   err = tabby_edit_apply(e, lock, unlock, mixer);
 *
 * Staging and prepare do all the work, outside the lock and while players
 * render. Commit swaps the result in, for the song and for every player on
 * it, and never allocates or fails. Until then every read through
 * tabby/song.h, and every player, has the song as it was. The song identity
 * stays, so saved states still load.
 *
 * Threads: render may run on an audio thread. Every other call belongs to
 * one control thread. The host's lock is held around render, and around
 * tabby_edit_commit() and tabby_song_bank_let_go(); staging, prepare and end
 * don't need it, but a host can hold it around those too. Players on
 * different threads may render at the same time even on the same song, and
 * a commit has to exclude them all.
 *
 * While an edit is open, creating a player on its assets,
 * tabby_player_rebind() and tabby_player_set_options() give the busy error. A
 * player with a max_rate takes new options then too, other than new flags.
 * Binding the assets, and destroying a player on them, have to wait until
 * the edit has ended. */

#ifndef TABBY_EDIT_H_
#define TABBY_EDIT_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/song.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tabby_edit tabby_edit;

/* Opens an edit. TABBY_SONG_ERR_ARGUMENT for a sequence that isn't bound to
 * an instrument set and a bank, TABBY_SONG_ERR_BUSY when an edit is already
 * open on one of the three, TABBY_SONG_ERR_NOMEM. */
int tabby_edit_begin(tabby_edit **out, tabby_song_sequence *q);

/* Checks what's staged and builds everything the commit needs, for the song
 * and its players. Returns the first staging error, TABBY_SONG_ERR_ARGUMENT
 * for a staged value out of range, or TABBY_SONG_ERR_NOMEM; the song and the
 * players are as they were, and after the last one prepare can be called
 * again. After it succeeds nothing more can be staged. */
int tabby_edit_prepare(tabby_edit *e);

/* Makes the edit heard, under the lock that render holds. Only
 * TABBY_SONG_ERR_BUSY, when the edit isn't prepared or was committed. */
int tabby_edit_commit(tabby_edit *e);

/* Closes the edit, committed or not, and frees what's no longer used */
void tabby_edit_end(tabby_edit *e);

/* prepare, lock, commit, unlock, end. The edit is gone whatever it returns;
 * after an error the song is unchanged. lock and unlock may be NULL when
 * nothing renders on another thread. */
int tabby_edit_apply(tabby_edit *e, void (*lock)(void *), void (*unlock)(void *), void *user);

/* Staging. A staging error sticks: prepare returns the first one, so a whole
 * operation can be staged and checked once. After prepare, staging gives
 * NULL or TABBY_SONG_ERR_BUSY and changes nothing. */

/* A pattern to write: a grid of rows x 64 cells, row by row, valid until
 * prepare. It holds the cells the pattern has now, with new rows empty;
 * staging the same pattern again returns the same grid. rows is 1..65535,
 * or 0 for the count it has (64 for a new pattern). Pattern numbers go to
 * 239, or 255 in XM and MOD songs and in MTM songs imported under a BASS rule
 * set, or to the last one an MO3 file had.
 *
 * With TABBY_FORM_IT a source-form pattern is converted as the IT rules read
 * it. With rows 0 it gets the rows they play, which can be more than
 * tabby_song_pattern_rows() gave: a 669 pattern has at least 32. Asking for fewer
 * rows cuts the pattern. The other direction, and staging a pattern twice with a
 * different form or row count, are the argument error. The notes above
 * TABBY_NOTE_LAST that an MO3 can have (see song.h) aren't in the IT form, so the
 * conversion leaves them out, and nothing reports it. To get a pattern back into the
 * song's own form, remove it first (see tabby_edit_pattern_remove()).
 *
 * A source-form pattern holds what the format can: at most 64 rows of 8
 * channels in a 669 song, of 32 in an MTM or ULT and of 4 in an STM, 200 rows
 * of 8 channels in an OKT, 1023 rows of 17 channels in a FAR, 256 rows of
 * 32 channels in an MDL and 255 rows of 32 channels in a PSM16. More is the
 * argument error. A 669 pattern's speed isn't in a cell: a pattern the file
 * had keeps the one it had, and a new one starts at the song's initial speed.
 * In the IT form the speed is an A.
 *
 * Players read the new cells the next time they read a row. A row that's
 * playing keeps what it read; a pattern delay's repeat reads the new cells
 * under the IT rules and keeps the row under BASS. When the playing pattern
 * gets shorter than the row it's on, play goes on to the next order.
 *
 * XM and MOD songs store their song length and pattern count
 * (raw_song_length and raw_pattern_count in the settings). An edit of the
 * order list sets the first. The second grows to cover the patterns an edit
 * adds and never goes down, so removing a pattern leaves it as it is. IT and
 * S3M songs store a pattern count too, which an edit leaves alone: under the
 * BASS rules it's the larger of that and the highest pattern there is, and
 * an order that names an absent pattern below it plays 64 blank rows.
 *
 * A pattern staged with just the cells it has stays as the file has it. That matters in an IT,
 * where the BASS rules count a channel with an instrument or effect byte that no cell shows. */
struct tabby_song_cell *tabby_edit_pattern(tabby_edit *e, uint32_t pattern, uint32_t rows, int form);
/* Makes a pattern absent. It can be staged again later in the same edit, in either
 * form: the grid then starts empty, with the rows asked for (64 for 0), and the edit
 * changes the pattern as a whole, without it ever being absent for a player.
 *
 * That's how a program undoes a conversion to the IT form. It keeps the grid and
 * tabby_song_pattern_rows() from before the conversion, which can make the pattern
 * longer. To go back it removes the pattern, stages it with that row count and
 * TABBY_FORM_SOURCE, and fills in the grid it kept. The song then has the same cells and
 * plays as before under every rule set. A 669 pattern stored with 0 rows goes back with
 * 32, which play the same. An MO3 pattern with more than four commands in a cell can't
 * come back whole, since a grid keeps the first four. */
int tabby_edit_pattern_remove(tabby_edit *e, uint32_t pattern);

/* What tabby_edit_it_cell() did */
enum {
	TABBY_CELL_SAME = 0,       /* written; BASS plays it as it would the IT cell */
	TABBY_CELL_DIFFERS = 1,    /* written; BASS plays something else, or nothing */
	TABBY_CELL_NO_SOURCE = 2   /* not written: the format has no such cell */
};

/* Writes an IT cell, as TABBY_FORM_IT has them, into a pattern that's staged in
 * the song's own form: the source cell that the IT rules read as this one. A
 * tracker that shows IT commands can change a cell this way without
 * converting the pattern, which can change how its other cells play under
 * BASS. In a pattern staged in the IT form, and in an IT song, it stores the
 * cell as it is, and gives TABBY_CELL_SAME but for the channels below.
 *
 * Parts that already read as the cell's are kept as they're stored, and count as
 * TABBY_CELL_SAME. An MO3's note above TABBY_NOTE_LAST reads as no note, so it stays
 * until the cell gets another one, even when the cell written is empty. BASS still
 * plays it, so that gives TABBY_CELL_DIFFERS. To delete such a note, clear it in the
 * grid. An S3M's TABBY_CMD_S3M_VOLUME reads as volume 64 and stays in the same way, with
 * the same result, until the cell gets another volume. TABBY_CELL_DIFFERS is for a command the format has and BASS doesn't play, or
 * plays in its own way, such as XM's M. It's never given for a song BASS doesn't load.
 * After TABBY_CELL_NO_SOURCE the program can end the edit and stage the pattern in the
 * IT form in a new one.
 *
 * In an S3M or MTM, any cell with something in it also gives TABBY_CELL_DIFFERS
 * on a channel that stays off under the BASS rules, in both forms: one the file
 * has off but has cells on, one off that an edit has muted, or an S3M's from the
 * 33rd on. tabby_edit_channel() below has more on such channels.
 *
 * In 669 and STM patterns, and in short ones of an MTM, a command can change
 * what other cells read as. A cell that would do that has no source either.
 * A parameter without an effect is dropped where the format can't keep it.
 *
 * A negative result is an error, for a pattern that isn't staged, a place outside it, a
 * cell that isn't valid in the IT form, or no memory. The grid is as it was after
 * one, and after TABBY_CELL_NO_SOURCE. No result keeps the edit from being
 * prepared. */
int tabby_edit_it_cell(tabby_edit *e, uint32_t pattern, uint32_t row, uint32_t channel,
	const struct tabby_song_cell *it);

/* What an order list change does to the playing position */
enum {
	TABBY_KEEP_ORDER_NUMBER = 0,  /* players stay on their order number */
	TABBY_FOLLOW_MUSIC = 1        /* they move with the music: the lists are matched by their
	                                 common start and end */
};

/* Replaces the order list with 0..256 entries, copied by the call */
int tabby_edit_orders(tabby_edit *e, const uint8_t *orders, uint32_t count, int form, int position);

/* XM, MOD, 669 and some MO3 songs have a restart order, which the IT rules play
 * as a jump they add to the last pattern. This stages that jump into the song
 * itself, with a copy of the pattern and its order when the pattern is used
 * more than once, and sets the restart order to 0. Nothing is staged when the
 * IT rules add no jump. It has to come before anything else in the edit.
 *
 * The pattern stays in the song's own form if that can have the jump where the IT
 * rules put it, and otherwise it's staged in the IT form, which can change how its
 * other cells play under BASS. The result says which; a negative one is an error.
 * tabby_edit_pattern() in the same edit takes either form for that pattern: asked for
 * the IT form, it converts it with the jump in it.
 *
 * In its own form the song plays under BASS as before, up to its end, with three
 * exceptions. It can be quieter when the jump needs a new channel, because all of them
 * have an effect on that row: BASS plays a song with more channels at a lower level. A
 * pattern loop that ends on the jump's row may not be repeated. And when BASS plays
 * orders after the one where the song ends for the IT rules, the jump comes before
 * them.
 *
 * From there BASS doesn't always go on as it did from the restart order. It can start
 * on another row when the last row also has a pattern delay or a pattern loop, and in
 * an XM when a loop jumped back anywhere in the last pattern, or when the last row has
 * a Dxx to a row above 0 to the left of the jump. */
enum {
	TABBY_RESTART_OWN_FORM = 0,   /* the song's own form, or nothing staged */
	TABBY_RESTART_IT_FORM = 1     /* the pattern is staged in the IT form */
};
int tabby_edit_restart_rewrite(tabby_edit *e);

/* A sample's record to change, valid until prepare. A number past the bank's count, up
 * to 65535, adds samples, with default ones in between. length, data and the 16-bit and
 * stereo flags belong to the next call and are ignored, and so are the stored forms
 * (raw_volume, raw_pan, the mo3_* fields and the rest an importer fills in), which
 * prepare brings along. The exception is raw_volume in a MOD or MTM. All bytes from 64 to 255
 * are the same default volume there, but BASS plays them differently, so a changed one from
 * that range is taken along with volume 256. Loops are fitted to the waveform as an import does
 * it.
 *
 * For the tuning, change c5speed, or tuning with the fields of that form: relative_note and
 * finetune, or mod_finetune and mod_alt. The other form follows. A copy of a sample should have
 * them all, as a copy of the whole record does, since the C5 speed alone doesn't always say what
 * BASS plays.
 *
 * The form an MO3 stores a tuning in, TABBY_TUNING_MO3 with mo3_word and mo3_transpose, goes along
 * with such a copy to any number of the song. What the word means depends on the MO3, so where it
 * doesn't give the record's C5 speed, or in a song of another format, the C5 speed counts and
 * tuning becomes TABBY_TUNING_HZ. The BASS rules can then play another pitch.
 *
 * The default volume and pan can be anything an import gives, in a song of any format: 0 to
 * 4080 for the volume, and 0 to 508 or UINT32_MAX for the pan.
 *
 * Voices follow a loop at once, and the global volume and vibrato at the next tick. The
 * default volume and pan and the tuning count from the next note. */
struct tabby_song_sample *tabby_edit_sample(tabby_edit *e, uint32_t n);

/* A sample's new waveform: frames frames of zeros to write over, interleaved, signed and
 * in native byte order, valid until prepare. frames 0 takes the waveform away; the call
 * then returns a pointer that isn't for writing. NULL is an error. Asking again for the
 * same sample starts over.
 *
 * A voice on the sample carries on at the same frame of the new data, with the loop the
 * record has then, or stops when it's past the end and has no loop. With
 * TABBY_DATA_STOP_VOICES they all stop. Under the BASS rules a voice stops as at a note cut.
 * Under the IT rules it's silent at once, and the channel has no note, instrument or sample
 * until a cell brings a number, also when its note had already ended. A sample with
 * TABBY_SAMPLE_ADLIB plays its registers and has no waveform. */
enum { TABBY_DATA_16BIT = 0x1, TABBY_DATA_STEREO = 0x2, TABBY_DATA_STOP_VOICES = 0x4 };
void *tabby_edit_sample_data(tabby_edit *e, uint32_t n, uint32_t frames, uint32_t flags);

/* The same with points the host keeps, in the form borrow in tabby/song.h asks for, 16-bit
 * ones aligned and at least one frame. The last of the two calls for a sample counts.
 *
 * The commit reads them, and prepare doesn't, so they can still change until then. From the
 * commit on they have to stay as they are, as long as an import's do. That can be the memory
 * the sample has now, changed in place after tabby_song_bank_let_go(), and two samples can
 * trade theirs in one edit. If prepare fails, or the edit ends without a commit, the song
 * goes on with what it had: points that haven't been let go have to be unchanged then.
 *
 * Returns an error code, TABBY_SONG_ERR_BUSY after prepare. */
int tabby_edit_sample_borrow(tabby_edit *e, uint32_t n, const void *points, uint32_t frames, uint32_t flags);

/* Moves samples: from[i] is the number of the one that goes into slot i + 1, or 0 for an
 * empty slot, and count is the bank's new count. Inserting, deleting, swapping, and
 * copying are all this one call. A number given twice makes a copy; one left out is gone.
 *
 * With fix_references, the instruments' sample maps, and the cells of a song in sample
 * mode, get the new numbers: 0 for a sample that's gone, and the lowest for one that's
 * copied. A number past the old count stays. Prepare refuses a number a cell can't hold
 * (past 255), and a move while another sequence or instrument set is bound to the bank,
 * since only this sequence's references are known.
 *
 * Voices follow their sample to its new number, and stop when it's gone. The call comes
 * once in an edit, before any other that uses sample numbers, which then takes the new
 * ones. In a sample-mode song that includes patterns, with fix_references.
 *
 * Under BASS 1.8's rules a move can be heard after a key off in an IT with instruments: 1.8 can take
 * sample 1, or one of the next instrument's, for the playing one, whatever has that number. */
int tabby_edit_map_samples(tabby_edit *e, const uint32_t *from, uint32_t count, int fix_references);

/* An instrument's record to change, valid until prepare. A number the set has no
 * instrument at, up to 65535, makes one with the defaults. The stored forms (xm_*,
 * layout, name_blank and the raw envelopes) belong to the importers and are ignored.
 * An envelope that changes can have 32 nodes, at ticks 0 to 65535 in any order. Its values go
 * up to 64, but an old IT file can have higher ones, so an edit takes them too. The fadeout goes
 * up to 64 * 65535, for the same reason.
 *
 * The node numbers of the loop and the sustain are taken as they are, as a file can have them:
 * past the last node, or with the end before the start. A program that takes nodes out moves
 * them itself where it wants them on a node. A slot past the nodes that one of the four names
 * is taken too, with a tick from 0 to 65535. The others keep what the file has while the envelope
 * and its switches stay the same, and are 0 once those change. Under the BASS rules they can be
 * heard in an XM's volume envelope, when a key off ends a hold that began in another instrument.
 *
 * filled can be what a file gives: 0 to 2 with 2 nodes, or else 0. Set it to 0 to make the nodes
 * that a file lacked real ones for the BASS rules. When the envelope changes and filled is left
 * as it was, it becomes 0. To put in a record from elsewhere with the same filled as the old one,
 * take the old one out first with tabby_edit_instrument_remove() in the same edit.
 *
 * Voices follow the envelopes at the next tick, each at the tick it has reached, and
 * the global volume, fadeout, default pan, cutoff, and resonance with them. A pan or filter
 * setting replaces what effects had set, and only when it was itself changed;
 * tabby_edit_instrument_origin() has other ways. The pitch-pan separation and center count from
 * the next note with TABBY_COMPAT_IT_PITCH_PAN_SEPARATION, and from the next tick without it. The
 * rest counts from the next note, and the duplicate check from the next check. */
struct tabby_song_instrument *tabby_edit_instrument(tabby_edit *e, uint32_t n);

/* How the instrument at n comes to have its record, for the notes that play it under the IT rules.
 * A note takes some values from the instrument when it starts, and effects can change them:
 * whether each envelope is on, the instrument's volume, the pan, the cutoff, and the resonance.
 *
 * TABBY_INSTRUMENT_CHANGED passes on those of them that the edit changed. It's what an edit without
 * this call does. TABBY_INSTRUMENT_IN_PLACE is for a value the user set in the instrument itself:
 * its notes get all of these values from the record again, whichever one was edited, and even
 * when the record is as it was. TABBY_INSTRUMENT_FROM_ELSEWHERE is for a record that another
 * instrument or a file had, and for drawn envelopes: the notes keep what they have of their own. An
 * envelope that was off for a note then stays where it is, and one that was on goes on.
 *
 * What's read on every tick follows in all three, and the BASS rules make no difference between
 * them. The number has to have an instrument, after a move or staged in this edit. */
enum { TABBY_INSTRUMENT_CHANGED = 0, TABBY_INSTRUMENT_IN_PLACE = 1, TABBY_INSTRUMENT_FROM_ELSEWHERE = 2 };
int tabby_edit_instrument_origin(tabby_edit *e, uint32_t n, int origin);

/* Takes an instrument out, and leaves its number empty. Its voices stop, as they do for a sample. */
int tabby_edit_instrument_remove(tabby_edit *e, uint32_t n);

/* Moves instruments, as tabby_edit_map_samples does samples: the same rules hold for from,
 * count, copies, the order of calls and other sequences on the instrument set. With
 * fix_references the cells of a song in instrument mode get the new numbers. */
int tabby_edit_map_instruments(tabby_edit *e, const uint32_t *from, uint32_t count, int fix_references);

/* The song's own values to change, valid until prepare: the settings, channel 0..63, the
 * macros (TABBY_SONG_MACROS slots of 32 bytes), and the message, which the call copies.
 *
 * Of the settings an edit takes the title, flags, compat, speed, tempo, global_volume (0..510),
 * mixing_volume, pan_separation, restart, and the highlights, and of a channel pan, volume, flags,
 * and mute_edited. Files can have a speed or tempo of 0, so an edit takes that too. The rest is
 * ignored: the raw fields are the file's header, which prepare brings along for what changed.
 * Where several raw values stand for the one that's asked for, a changed one in the record is
 * taken if it's among them, so an import's record sets everything back. The BASS
 * rules play from it, so what a format's header has no field for, such as an XM's global volume or a
 * MOD's speed, only reaches the IT rules. The message is UTF-8 without NULs, and CR LF and
 * CR become LF.
 *
 * On a playing song the initial speed, tempo and global volume count from the next reset
 * seek or stop; tabby_player_set_live() has the running ones. The mixing volume and pan
 * separation count from the next tick. The effect flags, the compatibility flags and the
 * macros count from the next row. With other pitch slides, sounding notes slide the new way
 * under the IT rules, and stop under BASS. Going to instruments or to samples stops every
 * note. A channel takes an edited volume, pan or muted flag at once, whatever effects had
 * set, and with the tracker_mute option the flag acts as tabby_player_mute(). The mono flag
 * is for players made later.
 *
 * Under the BASS rules an S3M or MTM plays the channels its file declares, and those that edits
 * add: a cell in an edited pattern on a channel the file has off, and has no cells on, turns the
 * channel on until the last such cell goes away. The import's muted flag doesn't count for that,
 * but one that an edit has set does. The edit also sets the channel's mute_edited. An undo that
 * writes back the whole channel as it was, mute_edited included, takes that back too.
 *
 * A saved state has the running speed, tempo and global volume, and each channel's volume,
 * pan and muted flag, as they were when it was saved. The other settings and the macros are
 * the song's, so all of an edit's count from the load, also ones that were still waiting for
 * a row. */
struct tabby_song_settings *tabby_edit_settings(tabby_edit *e);
struct tabby_song_channel *tabby_edit_channel(tabby_edit *e, int channel);
uint8_t *tabby_edit_macros(tabby_edit *e);
int tabby_edit_message(tabby_edit *e, const char *utf8, size_t length);

/* Sets the song identity saved states are matched on, for a new song or a
 * copy that goes its own way */
int tabby_edit_identity(tabby_edit *e, uint64_t identity);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_EDIT_H_ */
