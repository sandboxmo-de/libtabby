#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT licence. The full text is in LICENSE.
#
# Makes the MP3 and Vorbis test vectors for tests/decode/decode-test.c, with
# --stream the longer ones for tests/stream/stream-test.c, and with --flac the
# FLAC ones for both.
#
# usage: gen-decode-vectors.py tests/decode/decode-vectors.h
#        gen-decode-vectors.py --stream tests/stream/stream-vectors.h
#        gen-decode-vectors.py --flac tests/decode/flac-vectors.h
#
# Needs `lame` and `ffmpeg` on PATH, and `flac` for --flac. The input is a sine made here; the test
# makes the same sine to check the decoded MP3 lines up with it. Encoder
# output can change between versions, so rerunning this with other encoders
# gives other bytes. The pass/fail cases only depend on the properties below,
# but tests/decode/decode-hashes.txt holds the decoded output of these exact
# bytes, so new vectors need a new hash file.

import math
import os
import struct
import subprocess
import sys
import tempfile
import wave

RATE = 22050
FREQ = 441.0


def sine(path, channels, frames, rate=RATE):
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        data = bytearray()
        for i in range(frames):
            for c in range(channels):
                v = 0.5 * 32767 * math.sin(2 * math.pi * FREQ * (c + 1) * i / rate)
                data += struct.pack("<h", int(round(v)))
        w.writeframes(bytes(data))


def noisy(path, frames, rate):
    """A stereo sine at quarter scale with an LCG's noise on top, so the
    Vorbis packets come out longer than 255 bytes."""
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        data = bytearray()
        x = 12345
        for i in range(frames):
            for c in range(2):
                x = (x * 1103515245 + 12345) & 0x7FFFFFFF
                v = 0.25 * 32767 * math.sin(2 * math.pi * FREQ * (c + 1) * i / rate)
                data += struct.pack("<h", int(v + ((x >> 8) % 4096 - 2048)))
        w.writeframes(bytes(data))


def ogg_crc(data):
    """The Ogg page checksum (RFC 3533): CRC-32, polynomial 0x04C11DB7,
    initial value 0, no reflection, no final XOR."""
    crc = 0
    for b in data:
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) if crc & 0x80000000 else crc << 1
            crc &= 0xFFFFFFFF
    return crc


def ogg_pages(data):
    pages = []
    p = 0
    while p + 27 <= len(data):
        assert data[p:p + 4] == b"OggS"
        n = data[p + 26]
        segs = list(data[p + 27:p + 27 + n])
        body = data[p + 27 + n:p + 27 + n + sum(segs)]
        flags = data[p + 5]
        granule, serial = struct.unpack("<qI", data[p + 6:p + 18])
        pages.append([flags, granule, serial, segs, body])
        p += 27 + n + sum(segs)
    return pages


def ogg_page(flags, granule, serial, seq, segs, body):
    head = b"OggS" + bytes([0, flags]) + struct.pack("<qIII", granule, serial, seq, 0) + bytes([len(segs)] + segs)
    page = bytearray(head + body)
    struct.pack_into("<I", page, 22, ogg_crc(page))
    return bytes(page)


def split_first_packets(data):
    """Splits every audio page whose first packet is new and 255 bytes or
    longer after that packet's first segment. The first half has no packet
    ending on it (granule -1); the second starts with the rest of that
    packet, flagged as continued, and keeps the page's granule."""
    out = bytearray()
    seq = 0
    for i, (flags, granule, serial, segs, body) in enumerate(ogg_pages(data)):
        if i >= 2 and not (flags & 1) and len(segs) > 1 and segs[0] == 255:
            out += ogg_page(flags & ~4, -1, serial, seq, [255], body[:255])
            out += ogg_page((flags & 4) | 1, granule, serial, seq + 1, segs[1:], body[255:])
            seq += 2
        else:
            out += ogg_page(flags, granule, serial, seq, segs, body)
            seq += 1
    return bytes(out)


def stream_vectors(out):
    with tempfile.TemporaryDirectory() as tmp:
        m8 = os.path.join(tmp, "m8.wav")
        s22 = os.path.join(tmp, "s22.wav")
        s22short = os.path.join(tmp, "s22short.wav")
        n11 = os.path.join(tmp, "n11.wav")
        n24 = os.path.join(tmp, "n24.wav")
        sine(m8, 1, 64000, 8000)
        sine(s22, 2, 33075, RATE)
        sine(s22short, 2, 22050, RATE)
        noisy(n11, 6615, 11025)
        noisy(n24, 48000, 24000)
        ogg = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-i"]
        files = [
            # 8 kbps MPEG-2.5 mono at 8000 Hz: 111 frames of 72 bytes, so
            # the bit reservoir reaches back several frames
            ("tsv_mp3_8k", "mp3", ["lame", "--quiet", "-b", "8", "-m", "m", m8], None),
            # 24 kbps joint stereo at 22050 Hz with the Info frame and LAME tag
            ("tsv_mp3_stereo", "mp3", ["lame", "--quiet", "-b", "24", s22], None),
            # 8 kbps mono MPEG-2 at 24000 Hz from the noisy signal: 24-byte
            # frames with 11 bytes of main data, so the bit reservoir can
            # reach back 47 frames
            ("tsv_mp3_lowrate", "mp3", ["lame", "--quiet", "-b", "8", "-m", "m", "--resample", "24", n24], None),
            # the same without the tag (-t), so nothing is trimmed
            ("tsv_mp3_notag", "mp3", ["lame", "--quiet", "-t", "-b", "24", s22short], None),
            # Vorbis with a page every 200 ms
            ("tsv_vorbis_pages", "ogg", ogg + [s22, "-c:a", "vorbis", "-strict", "-2",
                                               "-page_duration", "200000"], None),
            # noisy Vorbis, its pages split so that most start inside a packet
            ("tsv_vorbis_split", "ogg", ogg + [n11, "-c:a", "vorbis", "-strict", "-2",
                                               "-page_duration", "100000"], split_first_packets),
        ]
        arrays = []
        for name, ext, cmd, post in files:
            dst = os.path.join(tmp, name + "." + ext)
            subprocess.run(cmd + [dst], check=True)
            with open(dst, "rb") as f:
                data = f.read()
            if post:
                data = post(data)
            arrays.append(c_array(name, data))

    with open(out, "w") as f:
        f.write("/* SPDX-License-Identifier: MIT\n"
                " * Copyright (c) 2026 Sandbox Mode\n"
                " *\n"
                " * Part of libtabby, under the MIT licence. The full text is in LICENSE.\n"
                " */\n\n"
                "/* Longer MP3 and Vorbis vectors for tests/stream/stream-test.c, made by\n"
                " * tools/gen-decode-vectors.py --stream with LAME and FFmpeg from %g Hz\n"
                " * sines (and %g Hz on the right channel): tsv_mp3_8k is 64000 mono\n"
                " * frames at 8000 Hz, tsv_mp3_stereo and tsv_vorbis_pages 33075 stereo\n"
                " * frames at %d Hz, tsv_mp3_notag 22050 of them, tsv_mp3_lowrate\n"
                " * 48000 frames at 24000 Hz with noise added, mono, and tsv_vorbis_split\n"
                " * 6615 stereo frames at 11025 Hz with noise added. */\n\n"
                % (FREQ, 2 * FREQ, RATE))
        f.write("\n\n".join(arrays) + "\n")


def c_array(name, data):
    lines = ["static const unsigned char %s[%d] = {" % (name, len(data))]
    for i in range(0, len(data), 16):
        lines.append("\t" + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# FLAC vectors. FLAC is lossless, so the decoded samples must equal the ones
# that went in. The header holds the FNV-1a hashes of what the library has to
# produce from them (the top 16 bits of each sample left-justified to 32 bits,
# and the sample over 2^31 as a float), worked out here from the source
# samples; the test checks them, and checks the noise vectors against the
# same generator written in C. All the generators use integers only, apart
# from the sines, whose values are rounded here and never recomputed.

FLAC_FNV_BASIS = 0xCBF29CE484222325
FLAC_FNV_PRIME = 0x100000001B3


def fnv(h, data):
    for b in data:
        h = ((h ^ b) * FLAC_FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


class Lcg:
    def __init__(self, seed):
        self.x = seed

    def next(self):
        self.x = (self.x * 1103515245 + 12345) & 0x7FFFFFFF
        return self.x >> 8


def flac_source(kind, channels, bits, rate, frames, seed):
    """The samples, as a list of frames of integers in [-2^(bits-1), 2^(bits-1))."""
    lo, hi = -(1 << (bits - 1)), (1 << (bits - 1)) - 1
    rng = Lcg(seed)
    out = []
    for i in range(frames):
        row = []
        for c in range(channels):
            if kind == "noise":
                v = rng.next() % (1 << bits) - (1 << (bits - 1))
            elif kind == "wasted":
                v = (rng.next() % 4096 - 2048) << (bits - 12 - 4) << 4 if bits > 16 else (rng.next() % 4096 - 2048) << 4
            elif kind == "sine32":
                a = 0.9 * hi * math.sin(2 * math.pi * 441.0 * (c + 1) * i / rate)
                v = int(round(a)) + (rng.next() % 512 - 256)
                if c == 1:
                    # a right channel close to minus the left, so the side
                    # channel needs 33 bits
                    v = max(lo, min(hi, -row[0] + (rng.next() % 512 - 256)))
            else:
                amp = 0.5 * hi
                noise = rng.next() % 17 - 8
                v = int(round(amp * math.sin(2 * math.pi * FREQ * (c + 1) * i / rate))) + noise
            row.append(max(lo, min(hi, v)))
        out.append(row)
    if kind == "sine32":
        # the edges of the range
        out[0] = [lo] + [hi] * (channels - 1)
        if frames > 1:
            out[1] = [hi] + [lo] * (channels - 1)
    return out


def flac_hashes(rows, bits):
    h16 = h32 = FLAC_FNV_BASIS
    for row in rows:
        for v in row:
            left = v << (32 - bits)          # left-justified in 32 bits
            top16 = (left >> 16) & 0xFFFF
            h16 = fnv(h16, struct.pack("<H", top16))
            h32 = fnv(h32, struct.pack("<f", left / 2147483648.0))
    return h16, h32


# name, kind, channels, bits, rate, frames, seed, flac options, STREAMINFO length cleared
FLAC_VECTORS = [
    # 16-bit stereo sine with a seek table of six points
    ("tdf_sine16_st", "sine", 2, 16, 22050, 6000, 1, ["-5", "-b", "2048", "--seekpoint=6x"], False),
    # incompressible 16-bit noise, so the frames are verbatim, no seek table
    ("tdf_noise16_mono", "noise", 1, 16, 44100, 4000, 2, ["-b", "1152", "--no-seektable"], False),
    # 24-bit stereo, a seek table and a padding block to skip
    ("tdf_sine24_st", "sine", 2, 24, 48000, 5000, 3, ["-b", "1024", "--seekpoint=4x", "-P", "300"], False),
    # 32-bit stereo with a side channel that needs 33 bits, full-scale edges first
    ("tdf_sine32_st", "sine32", 2, 32, 8000, 3000, 4, ["-m", "-b", "1000", "--no-seektable"], False),
    # 8-bit noise
    ("tdf_noise8_mono", "noise", 1, 8, 11025, 4000, 5, ["-b", "512", "--no-seektable"], False),
    # 12-bit stereo, a depth that is not a whole number of bytes, from the
    # small encoder in this script (flac takes only 8, 16, 24 and 32)
    ("tdf_sine12_st", "sine", 2, 12, 32000, 2000, 6, ["verbatim", "576"], False),
    # three channels, which FLAC codes independently
    ("tdf_sine16_3ch", "sine", 3, 16, 24000, 4000, 7, ["-b", "1000", "--no-seektable"], False),
    # a file whose STREAMINFO leaves the length at 0, as a streamed encode does
    ("tdf_unknown_len", "sine", 2, 16, 16000, 4000, 8, ["-b", "1000", "--no-seektable"], True),
    # samples whose low 4 bits are always 0 (wasted bits)
    ("tdf_wasted_mono", "wasted", 1, 16, 22050, 4000, 9, ["-b", "1152", "--no-seektable"], False),
]


def crc8(data):
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def crc16(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def utf8_number(n):
    """FLAC's UTF-8 style frame number (up to 31 bits)."""
    if n < 0x80:
        return bytes([n])
    for extra, lead in ((1, 0xC0), (2, 0xE0), (3, 0xF0), (4, 0xF8), (5, 0xFC)):
        if n < (1 << (6 * extra + 6 - extra)):
            out = [lead | (n >> (6 * extra))]
            for k in range(extra - 1, -1, -1):
                out.append(0x80 | ((n >> (6 * k)) & 0x3F))
            return bytes(out)
    raise ValueError(n)


def flac_verbatim(rows, channels, bits, rate, block):
    """A FLAC file of verbatim subframes, for the bit depths the flac
    encoder won't take from raw input (4 to 32 are legal). Channels are
    coded independently; the MD5 field is left 0, which means not set."""
    total = len(rows)
    # 16 + 16 bits of block sizes, 24 + 24 of frame sizes (0 = unknown), then
    # 20 bits rate, 3 bits channels - 1, 5 bits bps - 1, 36 bits total, 128 MD5
    packed = (rate << 44) | ((channels - 1) << 41) | ((bits - 1) << 36) | total
    info = struct.pack(">HH", block, block) + bytes(6) + packed.to_bytes(8, "big") + bytes(16)
    out = bytearray(b"fLaC" + bytes([0x80, 0, 0, 34]) + info)
    for n, start in enumerate(range(0, total, block)):
        part = rows[start:start + block]
        size = len(part)
        # byte 2 is block size code 7 (16 bits follow) and sample rate code 0
        head = bytes([0xFF, 0xF8, 0x70, (channels - 1) << 4]) + utf8_number(n) + struct.pack(">H", size - 1)
        frame = bytearray(head + bytes([crc8(head)]))
        acc = 0
        nbits = 0
        body = bytearray()
        for c in range(channels):
            acc = (acc << 8) | 0x02       # subframe header: 0, 000001 verbatim, no wasted bits
            nbits += 8
            for row in part:
                acc = (acc << bits) | (row[c] & ((1 << bits) - 1))
                nbits += bits
                while nbits >= 8:
                    nbits -= 8
                    body.append((acc >> nbits) & 0xFF)
                acc &= (1 << nbits) - 1
            if nbits:
                body.append((acc << (8 - nbits)) & 0xFF)
                acc = 0
                nbits = 0
        frame += body
        frame += struct.pack(">H", crc16(frame))
        out += frame
    return out


def flac_encode(tmp, name, rows, channels, bits, rate, opts):
    if opts and opts[0] == "verbatim":
        return flac_verbatim(rows, channels, bits, rate, int(opts[1]))
    raw = os.path.join(tmp, name + ".raw")
    dst = os.path.join(tmp, name + ".flac")
    width = (bits + 7) // 8
    data = bytearray()
    for row in rows:
        for v in row:
            data += (v & ((1 << (8 * width)) - 1)).to_bytes(width, "little")
    with open(raw, "wb") as f:
        f.write(data)
    if "-P" not in opts:
        opts = opts + ["--no-padding"]
    cmd = ["flac", "--silent", "--force", "--force-raw-format", "--endian=little", "--sign=signed",
           "--channels=%d" % channels, "--bps=%d" % bits, "--sample-rate=%d" % rate] + opts + \
          ["-o", dst, raw]
    subprocess.run(cmd, check=True)
    with open(dst, "rb") as f:
        return bytearray(f.read())


def clear_flac_length(data):
    """Zeroes the 36-bit sample count in STREAMINFO (its bytes 13 to 17, the
    low nibble of the first one and all of the rest)."""
    assert data[:4] == b"fLaC" and data[4] & 0x7F == 0
    body = 8
    data[body + 13] &= 0xF0
    data[body + 14:body + 18] = bytes(4)


def flac_vectors(out):
    arrays = []
    table = []
    with tempfile.TemporaryDirectory() as tmp:
        for name, kind, channels, bits, rate, frames, seed, opts, unknown in FLAC_VECTORS:
            rows = flac_source(kind, channels, bits, rate, frames, seed)
            data = flac_encode(tmp, name, rows, channels, bits, rate, opts)
            if unknown:
                clear_flac_length(data)
            h16, h32 = flac_hashes(rows, bits)
            arrays.append(c_array(name, bytes(data)))
            table.append("\t{ \"%s\", '%s', %s, sizeof(%s), %d, %d, %d, %d, %d, %s, UINT64_C(0x%016x), UINT64_C(0x%016x) },"
                         % (name[4:], kind[0], name, name, channels, bits, rate, frames, seed,
                            "0" if unknown else "1", h16, h32))

    with open(out, "w") as f:
        f.write("/* SPDX-License-Identifier: MIT\n"
                " * Copyright (c) 2026 Sandbox Mode\n"
                " *\n"
                " * Part of libtabby, under the MIT licence. The full text is in LICENSE.\n"
                " */\n\n"
                "/* FLAC test vectors for tests/decode/decode-test.c and\n"
                " * tests/stream/stream-test.c, made by tools/gen-decode-vectors.py --flac\n"
                " * with the flac encoder from sines and seeded noise. The table says what\n"
                " * each file holds and the FNV-1a hashes of the samples the library has to\n"
                " * give back (see the generator). The noise and wasted-bits files can be\n"
                " * regenerated in C from `seed` (kind 'n' and 'w'). */\n\n")
        f.write("\n\n".join(arrays) + "\n\n")
        f.write("static const struct tdf_vector {\n"
                "\tconst char *name;\n"
                "\tchar kind;           /* 'n' noise, 'w' wasted bits, 's' sines */\n"
                "\tconst unsigned char *data;\n"
                "\tsize_t size;\n"
                "\tint channels, bits;\n"
                "\tuint32_t rate, frames, seed;\n"
                "\tint length_known;   /* 0 if STREAMINFO's sample count was cleared */\n"
                "\tuint64_t hash_s16, hash_f32;\n"
                "} tdf_vectors[] = {\n" + "\n".join(table) + "\n};\n")


def main():
    if sys.argv[1] == "--flac":
        flac_vectors(sys.argv[2])
        return
    if sys.argv[1] == "--stream":
        stream_vectors(sys.argv[2])
        return
    out = sys.argv[1]
    with tempfile.TemporaryDirectory() as tmp:
        mono = os.path.join(tmp, "mono.wav")
        stereo = os.path.join(tmp, "stereo.wav")
        sine(mono, 1, 5000)
        sine(stereo, 2, 3000)
        files = {
            # CBR 64 kbps mono, MPEG-2 layer III with an Info frame and LAME tag
            "tdv_cbr_mono": ["lame", "--quiet", "-b", "64", "-m", "m", mono],
            # VBR joint stereo, Xing frame and LAME tag
            "tdv_vbr_stereo": ["lame", "--quiet", "-V", "5", stereo],
            # FFmpeg's own Vorbis encoder, stereo
            "tdv_vorbis_stereo": ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
                                  "-i", stereo, "-c:a", "vorbis", "-strict", "-2"],
        }
        arrays = []
        for name, cmd in files.items():
            dst = os.path.join(tmp, name + (".ogg" if "vorbis" in name else ".mp3"))
            subprocess.run(cmd + [dst], check=True)
            with open(dst, "rb") as f:
                arrays.append(c_array(name, f.read()))

    with open(out, "w") as f:
        f.write("/* SPDX-License-Identifier: MIT\n"
                " * Copyright (c) 2026 Sandbox Mode\n"
                " *\n"
                " * Part of libtabby, under the MIT licence. The full text is in LICENSE.\n"
                " */\n\n"
                "/* MP3 and Vorbis test vectors for tests/decode/decode-test.c. */\n\n")
        f.write("/* Made by tools/gen-decode-vectors.py with LAME and FFmpeg from a\n"
                " * %g Hz sine (and %g Hz on the right channel) at half scale, %d Hz:\n"
                " * 5000 mono frames for tdv_cbr_mono, 3000 stereo frames for the others. */\n\n"
                % (FREQ, 2 * FREQ, RATE))
        f.write("\n\n".join(arrays) + "\n")


main()
