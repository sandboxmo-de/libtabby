# Changelog

libtabby is still at 0.x, so any release can break a host's source or change its behavior. Each
section says what did, and what a host has to do about it. The ABI isn't stable either: build
the host against the headers of the libtabby it links.

## 0.3.0 (2027-01-01)

### Breaking changes

- The slots after an envelope's last node are 0 once an edit has changed the envelope or its switches, apart
  from those that a loop or sustain names. 0.2.0 kept what the file had there while the node count stayed the same.

### Playback under the BASS rules

- `restarts` in the player's position no longer counts one too many in an XM or MTM, or an MO3 made from one,
  whose first row has an F00.
- XM, and MO3s made from XMs: an edit no longer starts a sounding note's volume or pan envelope again when the
  note runs another instrument's envelope and its own instrument has one that's on but has no nodes.
- S3M: the volume bytes 65 to 124 and 193 to 212 play as the commands of an IT's volume column, and 125 to
  127 and 213 to 254 do nothing. 0.2.0 set the volume to 64 for all of them. A cell still has such a byte
  as `TABBY_CMD_S3M_VOLUME`, and the IT rules and the IT form still have volume 64.
  `tabby_edit_it_cell()` gives `TABBY_CELL_DIFFERS` when it keeps one.
- S3M, and IT in sample mode: a number past the last sample leaves the channel's volume and pan alone.
- IT: Mxx acts once in a row that SEx repeats, not on every repeat, nor at the second tick 0 that S6x makes.
- S3M, on 1.8: any volume byte of a channel that has nothing else in the song plays on the first channel
  that does, and takes the place of that channel's own, also when it does nothing. In 0.2.0 only the
  bytes from 0 to 64 did, and the undefined ones set the volume to 64.
- S3M, and IT without linear slides: a C5 speed is a signed number. A note whose period comes out as 0 or
  negative sounds for one tick, where 0.2.0 played nothing, and a slide to one with a period of 0 leaves the
  pitch alone. On 2.x, an IT with linear slides takes a C5 speed of 0x80000000 or more like one of 0.
- IT with old effects: a second key off with a number, whose note a Qxy starts again, makes the note one of
  that instrument, with its envelopes. The fade rate stays. When such a key off stops the note
  beside a Qxy, the Qxy counts that tick.
- MOD and MTM: a note that slides past the top pitch fades out on 2.x, and an E9x after it plays the
  sample again for one tick.
- XM: after an E9x or Rxy whose note is above the range, the next one plays C-0, unless the cell has a note.
- MO3s made from S3Ms, on 1.8: past the end of a channel's track, a Vxx or Wxx leaves the volume of a tremolo or
  tremor alone, as it already did in those made from ITs.
- XM: a key off, or a note above the range, stays the channel's unused note until the next note that isn't a
  slide, and an E9x or Rxy above the range leaves the sounding note alone while there is one.
- XM envelopes: they start at their first point, whatever tick the file gives it. A key off works on the volume
  envelope only, and ends a hold at the sustain point on the envelope's next step. A restart lands on the first
  point at once. Lxx does nothing while no volume envelope is on.
- XM: a note that runs an envelope on in another instrument's points keeps the number of the old envelope's last
  point, and its level stays within 0 to 64. Point values above 64 count as 64. So do those of an IT, where a
  value below the range counts as 64 too.
- IT: only chunks of the nine DirectX effects give a song the level with plugins, and that level is lower on
  1.8. Instruments in the old layout have their note actions and duplicate checks as BASS reads them. A filter
  envelope with fewer than two points stays at its highest value.
- IT, on 2.x: a filter envelope that runs on in another instrument's points can leave its range. With a
  resonance, that makes noise and then silence.
- A number whose instrument has no sample is remembered, but the channel keeps the instrument it had.

### Rebinding under the BASS rules

- After `tabby_player_rebind()`, a note in instrument mode whose envelope has carry goes on with the envelope when
  the note before had the same number. In 0.2.0 the envelope started again, so the note could jump in volume,
  pan, or pitch.
- After a rebind, a note without a number plays the new instrument of the channel's number, with its envelopes. In
  0.2.0 it took the new sample and the old instrument's envelopes.
- After two rebinds, a channel whose note had ended before the first one still has its instrument. In 0.2.0 a later
  note without a number played the sample without the instrument's envelopes and volume.
- On 1.8, a key off without a number, before a slide to note with Gxx sharing its memory, takes the sample from
  the next instrument for a note from before a rebind too, as it does without one. In 0.2.0 it took none, and the
  slide could start its sample again where it should have gone on.

### Known issues

- Under the IT rules, a note that's held through a rebind to another instrument set and then an edit that moves the
  instruments keeps its old number. It takes `tabby_player_rebind()`, `tabby_edit_map_instruments()` with
  `fix_references`, and a channel whose last note is from before both. A later note without a number on that
  channel then plays another instrument, the number alone starts the sample again, and a note with the number
  starts an envelope with carry again. After that note the channel is right. 0.2.0 does the same.
- Under the BASS rules, in S3M and IT, a T00 brings back the tempo that its channel set last. It should do nothing
  then. You hear it when another channel has changed the tempo in between. 0.2.0 does the same.
- Under the BASS rules, a slide to a note that starts on its target can make a later slide on that channel jump where
  it should glide. 0.2.0 does the same.
- Under the BASS rules, a few rarer cells don't play as on BASS yet, in 0.2.0 too: in an XM, notes far outside the
  range beside a slide, and an E5x beside a number before the channel's first note or beside one that doesn't exist;
  glissando in XM, IT, and S3M near the middle between two notes; and a tremolo's volume in a MOD when a slide starts
  another sample.

## 0.2.0 (2026-12-31)

### Breaking changes

- `struct tabby_player_position` has a new field at its end, `restarts`, so programs have to be built
  again with the new header.
- An edited envelope keeps the loop and sustain it's given, also past the last node or with the end before
  the start. 0.1.0 fitted them to the nodes whenever one of the numbers or the node count changed. A
  program that takes nodes out has to move them itself.
- `filled` in an envelope counts in an edit: a changed one is refused above 2, or above 0 without exactly
  two nodes, where 0.1.0 ignored it.
- `tabby_player_seek()` with `TABBY_SEEK_CUT` goes on from the start of the song for an order that is the
  end marker or past the list, where 0.1.0 returned `TABBY_PLAYER_ERR_POSITION`. Under the BASS rules it
  also goes on from a skip marker to the next order.

### New

- `restarts` in the player's position says how often the song has gone on from its first order after its
  end, or how often a looped pattern has started again. It works under every rule set, and saved states
  have it.

### Edits take what an import gives

- Envelope loops and sustains past the last node, with the tick of the slot they name, so an instrument
  that's copied to another slot sounds the same there.
- An envelope's `filled`. At 0 the nodes that a file lacked are real ones for the BASS rules, which they
  weren't while the rest of the envelope stayed as it was.

### Playback under the BASS rules

- IT: an edit that leaves an instrument's envelopes as they are, such as adding another instrument, no
  longer changes how a sounding note's envelopes run. A note can run one with the on, sustain, and loop
  switches of the instrument it had before. On 2.x that takes a number beside a Gxx without a note, and on
  both builds a Gxx after a key off whose note a Qxy starts again.
- On 1.8, a new player on an MO3 made from an S3M or MTM that an edit gave linear slides tunes edited C5 speeds
  as 1.8 does. In 0.1.0 a few of them were up to a cent off, and only right in a player that was there for the edit.
- An edit of an instrument in an MO3 made from an IT leaves its envelopes with fewer than two nodes as short
  as they are.
- On 1.8, an edited channel of an MO3 pattern ends at its last filled cell, as in an MO3 that has these
  cells from the start. In 0.1.0 it kept the end it had in the file.
- XM, MOD, and MTM: at speed 1, 1xx, 2xx, 5xx, 7xy, and Axy no longer remember their value unless the row
  repeats, and neither does an XM's Pxy.
- MOD and MTM: slides, glissando, and E9x on a channel with nothing to play have changed. In a MOD,
  E9x beside or after a number decides which sample a later slide to note starts, and a note
  without a sample ends the slide.
- XM: a number beside a key off leaves the count of Rxy alone. In an MO3 made from an XM, 1.8 plays
  the empty rows past the end of a channel's track without the volume column's vibrato.
- S3M: on a row that SEx repeats, Qxy plays the sample again at the start of each repeat, also with a
  y of 0 and after a note cut.

### Known issues

- Under the BASS rules, `restarts` can be one too high in an XM or MTM, or an MO3 made from one, whose
  first row has an F00. Playback isn't affected.
- Under the BASS rules, in an MO3 made from an XM, an edit of any instrument can start a sounding note's
  volume or pan envelope again, so that the note drops out. It takes an instrument whose envelope is on
  but has no nodes, brought in by a note without a number while another instrument's envelope runs. 0.1.0
  does the same.

## 0.1.0 (2026-12-30)

### Breaking changes

- `struct tabby_song_settings` has a new field, `raw_pan_separation`, after `raw_mixing_volume`.
  `struct tabby_song_sample` has `ownership`, and `struct tabby_song_options` has `borrow`,
  `borrow_user`, and `borrow_changed`. Rebuild everything that uses these structs. Options that
  start from `tabby_song_options_default()` need no change.
- The song code needs samebits 1.0.0 or later. Before, only the players did, so a CMake build with
  `TABBY_SONG` on and `TABBY_PLAYER` off has a new dependency.
- `tabby_song_import()` takes four more formats (see below). A host that decides what to do by the
  import's error, or has a table of `TABBY_SONG_FORMAT_*`, gets values it hasn't seen.
- A sample's `volume` can be up to 4080. Hosts that show or scale it can't assume 1020.
- Edits take values they refused before (see "Edits take what an import gives"). A host that relied
  on the error to check its user's input has to check for itself.
- Under the IT rules, a note whose sample or instrument an edit takes away is silent at once, and
  its channel has no note, instrument, or sample until a cell brings a number. Before, a later
  note without a number still played with the old ones.
- Under the IT rules, an instrument's pitch-pan separation and center count from the next note in
  songs with `TABBY_COMPAT_IT_PITCH_PAN_SEPARATION`. Before, a changed separation was heard at the
  next tick in these songs too.
- A seek past a row at speed 0 starts at its target and returns `TABBY_PLAYER_SEEK_UNREACHED` under the
  IT rules, and a duration can be `UINT64_MAX`.

### New

- Importers for Farandole Composer (FAR), Digitrakker (MDL), and Epic MegaGames' PSM and PSM16. They play
  under the IT rules, and all of them can be edited.
- Songs can borrow sample points that the host keeps: `borrow` in the import options,
  `tabby_edit_sample_borrow()`, and `tabby_song_bank_ownership()`. `tabby_song_bank_let_go()` takes
  them back, for changing them in place or freeing them.
- `TABBY_CHECK_BORROWED` makes a debug build that finds lent points a host changed too early.
- `tabby_edit_instrument_origin()` says whether an instrument was edited in place or its record
  comes from another instrument or a file. Under the IT rules, sounding notes then take all of
  the instrument's values again, or keep their own. Without the call, they take the ones that changed,
  as before.

### Edits take what an import gives

- Sample volumes up to 4080, sample pans up to 508 and `UINT32_MAX`, envelope values up to 255, fadeouts
  up to 64 * 65535, global volumes up to 510, and any speed, tempo, mixing volume, and pan separation.
- A copy of a sample's whole record keeps its pitch in any slot. For that, `mod_alt` counts with
  `mod_finetune`, and `mo3_word` and `mo3_transpose` with `TABBY_TUNING_MO3`. A host that copies single
  fields should copy these too.
- In a MOD or MTM, a changed `raw_volume` from 64 to 255 is taken along with volume 256.
- The settings' raw fields are taken where they mean the value that's asked for, so an import's
  settings can be put back exactly.
- A pattern staged with the cells it has stays as the file has it.

### Playback under the BASS rules

These follow the original library more closely, also in MO3s made from the same formats. The IT rules
play as before.

- XM and MOD: notes outside the range BASS plays are left out or act as a key off, and an XM's notes
  and slides below its lowest pitch play as BASS plays them.
- XM and MOD: an instrument number alone before a channel's first note sets the volume to 0, and an
  XM's also centers the pan. In an XM, a note whose number names no sample is what a later retrigger or
  delay plays, and a slide to note still takes it as its target.
- XM: glissando, the top of an arpeggio, a slide to note beside one in the volume column, and the
  volume of Rxy have changed. Hxy has one memory for the whole song.
- XM, MOD, and MTM: the random vibrato and tremolo waveforms (E43, E47, E73, and E77) are picked again on
  every tick. They use the player's random numbers, which go on after a reset seek.
- MTM: a 9xx beside a note with a missing sample moves the sound that's still playing.
- S3M: Vxx and Wxy act in their channel's turn and share one memory, a slide to note keeps the volume
  that a tremolo or tremor holds, and note cuts beside a slide and repeated SDx have changed.
- In a MOD, `tabby_edit_it_cell()` answers 0 for the notes above BASS's highest one, and those cells play
  the same in both forms.

### Fixed

- Sending an unchanged pattern, loop, or setting again could change what the BASS rules play.
- A MOD's or MTM's sample could change its pitch under the BASS rules when it moved to another slot.
- Under the BASS rules, an edited sample in an XM whose C5 speed is more than eight octaves from 8363 Hz
  played at the wrong pitch.
- Creating a player for a song with a row at speed 0 practically never returned.
- A player's state saved while a note louder than 1020 played was refused when it was loaded.
- Under BASS 1.8's rules, a key off or a cut with a Qxy on a note held through
  `tabby_player_rebind()` could read past the old song's instruments, and what the next slide
  played depended on what it found there.
- An XM envelope whose loop ends on the second of two nodes at the same tick could get a different value
  there from one kind of processor to another.
- Under the BASS rules, a very high pitch envelope in an MO3 together with a sample's auto-vibrato could
  take a period past what an int holds.
- Pitches and levels that the importers and edits work out no longer depend on the C library's
  math functions.
