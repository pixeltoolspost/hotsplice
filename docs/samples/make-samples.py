# SPDX-License-Identifier: GPL-3.0-only
"""Make the practice files used by docs/FIRST-FIX.md. Needs FFmpeg and Pillow.

python3 docs/samples/make-samples.py NEW_FOLDER
"""
import json
import math
import struct
import subprocess
import sys
import wave
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

W, H, FPS, FRAMES, RATE = 1280, 720, 24, 240, 48000
out = Path(sys.argv[1])
out.mkdir()
big, mid, small = (ImageFont.load_default(size) for size in (64, 40, 26))


def frame(index, name="Jonh Rivera", offline=True):
    """Draw one picture. The master has a typo at 96-119 and an offline shot at 144-155."""
    if offline and 144 <= index < 156:
        image = Image.new("RGB", (W, H), (150, 30, 34))
        draw = ImageDraw.Draw(image)
        draw.text((W / 2, H / 2), "MEDIA OFFLINE", font=big, fill=(225, 225, 225), anchor="mm")
    else:
        back, front = ((44, 62, 80), (120, 150, 170)) if index < 144 else ((70, 58, 48), (190, 150, 110))
        image = Image.new("RGB", (W, H), back)
        draw = ImageDraw.Draw(image)
        x = 160 + index * 4
        draw.ellipse((x - 70, 210, x + 70, 350), fill=front)
        draw.rectangle((0, 470, W, 474), fill=front)
        if 96 <= index < 120:
            draw.rectangle((90, 510, 620, 640), fill=(24, 28, 34))
            draw.text((115, 525), name, font=mid, fill=(225, 225, 225))
            draw.text((115, 585), "Colorist", font=small, fill=(170, 180, 190))
    draw.text((W - 40, 40), f"01:00:{index // FPS:02}:{index % FPS:02}", font=mid, fill=(225, 225, 225), anchor="ra")
    return image.tobytes()


def movie(path, frames, profile, sound=None):
    """Write ProRes at video levels with Rec.709 tags."""
    first = f"01:00:{frames[0][0] // FPS:02}:{frames[0][0] % FPS:02}"
    command = ["ffmpeg", "-n", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-"]
    if sound:
        command += ["-i", str(sound), "-c:a", "pcm_s24le"]
    command += ["-vf", "scale=out_color_matrix=bt709:out_range=tv,setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709",
                "-c:v", "prores_ks", "-profile:v", str(profile), "-bits_per_mb", "200", "-pix_fmt", "yuv422p10le", "-color_primaries", "bt709",
                "-color_trc", "bt709", "-colorspace", "bt709", "-movflags", "+write_colr", "-timecode", first,
                "-movie_timescale", "24000", "-use_editlist", "0", str(path)]
    subprocess.run(command, input=b"".join(frame(*item) for item in frames), check=True)


def sound(path, start, count, channels, buzz):
    """Write a soft tone. The master has a buzz on channel 1 for the fourth second."""
    data = bytearray()
    for n in range(start, start + count):
        tone = 0.12 * math.sin(2 * math.pi * 220 * n / RATE)
        bad = 0.2 * math.copysign(1, math.sin(2 * math.pi * 97 * n / RATE)) if buzz and 3 * RATE <= n < 4 * RATE else 0
        for channel in range(channels):
            value = tone + (bad if channel == 0 else 0)
            data += struct.pack("<i", int(value * 8388607))[:3]
    with wave.open(str(path), "wb") as file:
        file.setnchannels(channels)
        file.setsampwidth(3)
        file.setframerate(RATE)
        file.writeframes(bytes(data))


sound(out / "mix.wav", 0, FRAMES * RATE // FPS, 2, True)
movie(out / "master.mov", [(n,) for n in range(FRAMES)], 2, out / "mix.wav")
(out / "mix.wav").unlink()
title = [(n, "John Rivera") for n in range(96, 120)]
movie(out / "title.mov", title, 2)
movie(out / "title-wrong.mov", title, 1)
movie(out / "shot.mov", [(n, "", False) for n in range(144, 156)], 2)
sound(out / "dialogue.wav", 3 * RATE, RATE, 1, False)
fixes = [
    {"kind": "picture", "donor": "title.mov", "first": "01:00:04:00", "end": "01:00:05:00", "donor_first": 0},
    {"kind": "picture", "donor": "shot.mov", "first": "01:00:06:00", "end": "01:00:06:12", "donor_first": 0},
    {"kind": "audio", "donor": "dialogue.wav", "at": "01:00:03:00", "donor_first": 0, "samples": 48000, "map": "1.1=1.1"},
]
(out / "fixes.json").write_text("[\n" + ",\n".join("  " + json.dumps(fix) for fix in fixes) + "\n]\n", encoding="utf-8")
