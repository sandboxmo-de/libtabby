#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT licence. The full text is in LICENSE.
#
# Makes the MP3 and Vorbis test vectors for tests/decode/decode-test.c.
#
# usage: gen-decode-vectors.py tests/decode/decode-vectors.h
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


def sine(path, channels, frames):
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(RATE)
        data = bytearray()
        for i in range(frames):
            for c in range(channels):
                v = 0.5 * 32767 * math.sin(2 * math.pi * FREQ * (c + 1) * i / RATE)
                data += struct.pack("<h", int(round(v)))
        w.writeframes(bytes(data))


def c_array(name, data):
    lines = ["static const unsigned char %s[%d] = {" % (name, len(data))]
    for i in range(0, len(data), 16):
        lines.append("\t" + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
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
