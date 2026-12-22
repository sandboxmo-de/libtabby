# Changes to the bundled files

minimp3 and dr_flac are byte for byte what their upstreams released. stb_vorbis
carries libopenmpt's four changes (see README.md) and the ones below, each marked
`// libtabby` in the file. The checked-in `stb_vorbis.c` has sha256
`a83b9b2a8b7ef1691f019426cbb3e2c1122d4c5a0dab0a5530315c25e329f370`; before these
patches it was libopenmpt 0.8.9's copy, sha256
`c09188ae9cde711950ab24031074cbf5ded592a3561d4792436a7d5566b6f305`, which is
stb_vorbis v1.22 (nothings/stb commit 5a0bb8b1c1b1ca3f4e2485f4114c1c8ea021b781)
plus libopenmpt's changes.

There are four kinds. One adds floor type 0, which stb_vorbis doesn't have. One
makes pi the same on every platform. Some fix undefined behavior that UBSan reports on damaged
files, and don't change what valid files decode to. The others fix valid files
that decoded to the wrong samples: residue type 0, vector books with the
sequence flag, sparse books of lookup type 2, and blocks of 64 and 128. Files
that use none of these decode to the same samples as upstream.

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

## stb_vorbis: floor type 0

Encoders before the middle of 2001 wrote floor type 0, where a block's spectral
envelope is the response of a filter given by line spectral pair (LSP)
coefficients. The code follows section 6 of the Vorbis I specification.

- Setup reads the floor's header and refuses the stream
  (`VORBIS_invalid_setup`) if the header is cut short, if the order, the rate or
  the bark map size is 0, or if a book doesn't exist or has no vectors.
- `floor0_init_map()` works out the bark map for each block size at setup. The
  map never decreases, so it's kept as runs: where each run of equal values
  ends, and 2 cos(omega) for it. A block has at most as many runs as it has
  spectrum lines, whatever map size the header gives.
- `floor0_decode()` reads a channel's amplitude and coefficients. The channel is
  unused in the packet if the amplitude is 0 or the packet ends inside the
  floor. Amplitudes can have up to 63 bits. A book number past the list is
  `VORBIS_invalid_stream`.
- `floor0_curve()`, called from `do_floor()` after the residue, multiplies the
  spectrum by the curve. It works in double precision, where the products can't
  overflow even at order 255, and takes 16 runs at a time so the compiler can
  use vector instructions. The exponent is limited, since damaged coefficients
  can make the formula divide by 0.

The bark map, and a coefficient array for each channel, come from
`setup_malloc()`, so they count toward the setup memory. Decoding a packet
allocates nothing for floor 0. `floor_config` is cleared after it's allocated so
that `vorbis_deinit()` can free the maps after a failed open.

libvorbis computes the curve in single precision, so its output differs a
little: by up to 3.4 steps of a 16-bit sample over 239 files, mostly under 1.
With the products in single precision here too, the most was 1.75.

## stb_vorbis: `M_PI` is a double

stb_vorbis defines `M_PI` itself when `math.h` doesn't, which is the case with
`-std=c99` on newlib, mingw and glibc. Its value was a `float` constant, so the
inverse MDCT's factors and the window came out a little different there than on
macOS, whose `math.h` has a double. Up to 0.3% of a file's 16-bit samples were
off by one step. The constant is now a double with the same digits, and the
tables are the same on macOS, mingw and glibc. Floor 0's cosines use it too.
`tests/decode/vorbis-tables-test.c` checks the tables with this value on every
platform.

```
-  #define M_PI  3.14159265358979323846264f  // from CRC
+  #define M_PI  3.14159265358979323846264  // from CRC; libtabby: a double, as in math.h
```

## stb_vorbis: smaller undefined-behavior fixes

- `codebook_decode_scalar_raw()` makes the mask for a codeword with
  `1U << length`. A book can have 31-bit codewords, and `1 << 31` doesn't fit
  an `int`.
- `get_window()` doubles `len` with a multiplication. After a last block that a
  damaged granule position cut short, `len` is negative, and shifting a negative
  value left is undefined. The function returns NULL for it either way.
- Setup refuses a book whose expanded vectors would take more than an `int`'s
  worth of bytes (`VORBIS_outofmem`), since the sizes passed to `setup_malloc()`
  are `int`.

## stb_vorbis: residue type 0 decodes every partition

`residue_decode()` passed `codebook_decode_step()` a length of `n-offset-k`,
where `n` is the partition's size and `offset` is counted from the start of the
block. From the second partition on, the length was too small or negative, and
some or all of a vector's values were left out. It now passes the book's
dimensions: `step` is `n / dimensions`, so a whole vector always fits.
libvorbis encoders from 2001 wrote residue type 0, with floor 0 and with floor 1.

```
@@ residue_decode()
-         if (!codebook_decode_step(f, book, target+offset+k, n-offset-k, step))
+         if (!codebook_decode_step(f, book, target+offset+k, book->dimensions, step))
```

## stb_vorbis: vector books are expanded per vector

Setup turns every vector book into a table of finished vectors
(`c->multiplicands`). Two cases came out wrong:

- With the sequence flag (`sequence_p`), each value adds the one before it in
  the same vector (Vorbis I specification, section 3.2.1). The running sum went
  on from one entry to the next, and the decode functions then summed the values
  a second time. The sum now starts at 0 for each entry, and the flag is cleared
  once the table holds the sums.
- A sparse book is looked up by its sorted index. Lookup type 1 stored its
  vectors in that order and type 2 stored them by entry number, so sparse type 2
  books gave other entries' vectors. Sparse books of both types now go through
  the same loop.

Encoders set the sequence flag on the books of floor 0.

## stb_vorbis: `inverse_mdct()` for blocks of 64 and 128

Step 3 of the transform runs `ld-3` iterations. The function does iterations 0
and 1 on their own and the last three together, which is one iteration too many
for a block of 128 and two too many for 64. Iteration 0 is now skipped when
`ld` is 6, and iteration 1 when it's 6 or 7.

## Checking

`diff` the file against libopenmpt 0.8.9's `include/stb_vorbis/stb_vorbis.c`: the
only differences are the hunks above.
