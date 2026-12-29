# Changelog

libtabby is still at 0.x, so any release can break a host's source or change its behavior. Each
section says what did, and what a host has to do about it. The ABI isn't stable either: build
the host against the headers of the libtabby it links.

## Unreleased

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

### Fixed

- Sending an unchanged pattern, loop, or setting again could change what the BASS rules play.
- A MOD's or MTM's sample could change its pitch under the BASS rules when it moved to another slot.
- Creating a player for a song with a row at speed 0 practically never returned.
- A player's state saved while a note louder than 1020 played was refused when it was loaded.
- Pitches and levels that the importers and edits work out no longer depend on the C library's
  math functions.
