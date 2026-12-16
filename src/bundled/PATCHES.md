# Changes to the bundled files

minimp3 and dr_flac are byte for byte what their upstreams released. stb_vorbis
carries libopenmpt's four changes (see README.md) and the two below, each marked
`// libtabby` in the file. The checked-in `stb_vorbis.c` has sha256
`1077b3209c64e397fe2745441892bf4b568da45c7a90caefadd13255729c8afd`; before these
patches it was libopenmpt 0.8.9's copy, sha256
`c09188ae9cde711950ab24031074cbf5ded592a3561d4792436a7d5566b6f305`, which is
stb_vorbis v1.22 (nothings/stb commit 5a0bb8b1c1b1ca3f4e2485f4114c1c8ea021b781)
plus libopenmpt's changes.

Both patches fix undefined behaviour that UBSan reports on damaged files. Valid
files decode as before: the decode hashes (`tests/decode/decode-hashes.txt`) and
the stream tests pass unchanged.

## stb_vorbis: `lookup1_values()` converts an overflowed power

Setup headers in a damaged file can give a codebook with a large `dim` and
`entries` of 2 or more. `pow(r + 1, dim)` then overflows to infinity, and the
`(int)` cast in front of the comparison converts a value that doesn't fit an
`int`, which is undefined in C (UBSan: "inf is outside the range of
representable values of type 'int'"). In practice the result depended on the CPU:
x86 gives INT_MIN, so the first test passed and `r` went up by one, while ARM
saturates to INT_MAX, so it didn't.

The three comparisons now compare the `double` from `floor(pow())` with
`entries` directly, with no cast. `entries` is at most 2^24, so a power that
doesn't fit an `int` is greater than it, and the existing checks give the
answer saturation would: the first test fails, and the last one returns -1,
which the caller turns into `VORBIS_invalid_setup` (the file is refused as
corrupt, as for every other bad setup header). For every value that fits an
`int` the comparisons give what they gave before.

```
@@ lookup1_values()
-   if ((int) floor(pow((float) r+1, dim)) <= entries)   // (int) cast for MinGW warning;
-      ++r;                                              // floor() to avoid _ftol() when non-CRT
+   // libtabby: ... (comment)
+   if (floor(pow((float) r+1, dim)) <= entries)         // floor() to avoid _ftol() when non-CRT
+      ++r;
    if (pow((float) r+1, dim) <= entries)
       return -1;
-   if ((int) floor(pow((float) r, dim)) > entries)
+   if (floor(pow((float) r, dim)) > entries)
       return -1;
```

## stb_vorbis: `vorbis_search_for_page_pushdata()` shifts a byte into the sign bit

When the push decoder looks for the next Ogg page (which the stream seek does),
it reads the page's CRC and granule position as `data[i+25] << 24` and
`data[i+9] << 24`. The byte promotes to `int`, so a value of 128 or more shifts
into the sign bit, which is undefined (UBSan: "left shift of 197 by 24 places
cannot be represented in type 'int'"). The two bytes are now cast to `uint32`
before the shift. Both results are stored in `uint32` fields, and the bits are
the same as before.

```
@@ vorbis_search_for_page_pushdata()
-               f->scan[n].goal_crc = data[i+22] + (data[i+23] << 8) + (data[i+24]<<16) + (data[i+25]<<24);
+               f->scan[n].goal_crc = data[i+22] + (data[i+23] << 8) + (data[i+24]<<16) + ((uint32)data[i+25]<<24); // libtabby: shift as unsigned
...
-                  f->scan[n].sample_loc = data[i+6] + (data[i+7] << 8) + (data[i+ 8]<<16) + (data[i+ 9]<<24);
+                  f->scan[n].sample_loc = data[i+6] + (data[i+7] << 8) + (data[i+ 8]<<16) + ((uint32)data[i+ 9]<<24); // libtabby: shift as unsigned
```

The same pattern is in `get_seek_page_info()` at `header[9] << 24`, used only by
the pull API's seek, which libtabby doesn't compile (`STB_VORBIS_NO_PULLDATA_API`),
so it's left as upstream has it.

## Checking

`diff` the file against libopenmpt 0.8.9's `include/stb_vorbis/stb_vorbis.c`: the
only differences are the hunks above.
