#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT licence. The full text is in LICENSE.
#
# Makes the MP3 and Vorbis test vectors for tests/decode/decode-test.c, and
# with --stream the longer ones for tests/stream/stream-test.c.
#
# usage: gen-decode-vectors.py tests/decode/decode-vectors.h
#        gen-decode-vectors.py --stream tests/stream/stream-vectors.h
#
# Needs `lame` and `ffmpeg` on PATH. The input is a sine made here; the test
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


def main():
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
