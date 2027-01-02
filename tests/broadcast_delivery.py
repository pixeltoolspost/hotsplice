# SPDX-License-Identifier: GPL-3.0-only
"""End-to-end MOV/WAVE ST 337 and delivery checksum controls, using FFmpeg."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys

cli, work = (Path(arg).resolve() for arg in sys.argv[1:3])
work.mkdir()


def run(*args, ok=True):
    result = subprocess.run(tuple(map(str, args)), capture_output=True, timeout=60)
    assert (result.returncode == 0) == ok, (args, result.stdout, result.stderr)
    return result


def media(name, width, order, channels, frames, words=(), start=0, subframe=False, picture=None):
    raw = work / f"{name}.raw"
    data = bytearray(frames * width * channels)
    for i, word in enumerate(words):
        slot = (start + i) * channels if subframe else start * channels + i
        data[slot * width:(slot + 1) * width] = word.to_bytes(width, "little")
    raw.write_bytes(data)
    fmt = f"s{width * 8}le"
    path = work / (f"{name}.mov" if picture else f"{name}.wav")
    args = ["-i", picture] if picture else []
    maps = ["-map", "0:v", "-map", "1:a", "-c:v", "copy"] if picture else []
    run("ffmpeg", "-nostdin", "-v", "error", *args, "-f", fmt, "-ar", 48000, "-ac", channels,
        "-i", raw, *maps, "-c:a", f"pcm_s{width * 8}{order}", path)
    return path


def audio(master, donor, output, at, mapping, *switches, ok=True):
    result = run(cli, "--json", "-i", master, "-audio", donor, "-at-sample", at, "-samples", 10,
                 "-map-a", mapping, *switches, output, ok=ok)
    assert output.exists() == (ok and "--dry-run" not in switches)
    assert not list(work.glob(".media-patch-*"))
    return json.loads(result.stdout)


def checksum(receipt, output):
    expected = hashlib.md5(output.read_bytes(), usedforsecurity=False).hexdigest()
    assert receipt["output_md5"] == expected
    print(output.name, expected, flush=True)


picture = work / "picture.mov"
run("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "color=s=64x32:r=25:d=4",
    "-threads:v", 1, "-c:v", "prores", picture)

# A stereo 20-bit Dolby E preamble in big-endian 24-bit MOV, across a scanner block edge.
# Only the second channel is routed, and the edit starts inside the hypothetical payload.
start = 1024 * 1024 // 6 - 4
frames = start + 1920
stereo = media("coded20", 3, "be", 2, frames, (0x6f8720, 0x54e1f0, 0x3c00, 3648 * 20 << 4),
               start, picture=picture)
clean = media("pcm24", 3, "le", 1, 4800)
for switches in ((), ("--dry-run",), ("--fade", 3)):
    reply = audio(stereo, clean, work / "refused.mov", start + 10, "1.2=1.1", *switches, ok=False)
    assert "Master Dolby E" in reply["message"], reply

# Neighboring mono tracks carry one 20-bit stream. The second may end early.
def split_carrier(name, shorter, swapped=False, valid=True):
    pa = media(f"{name}-pa", 3, "le", 1, 192000, (0x6f8720, 0x3c00), 19)
    pb = media(f"{name}-pb", 3, "le", 1, 192000 - shorter, (0x54e1f0, 3648 * 20 << 4 if valid else 0), 19)
    left, right = (pb, pa) if swapped else (pa, pb)
    output = work / f"{name}.mov"
    run("ffmpeg", "-nostdin", "-v", "error", "-i", picture, "-i", left, "-i", right,
        "-map", "0:v", "-map", "1:a", "-map", "2:a", "-c", "copy", "-movie_timescale", 48000, output)
    return output


clean_master = media("clean-mov24", 3, "le", 1, 192000, picture=picture)
for shorter, swapped in ((0, False), (1, False), (1920, False), (0, True), (1, True)):
    split = split_carrier(f"split-{shorter}-{swapped}", shorter, swapped)
    for channel in (1, 2):
        reply = audio(split, clean, work / "refused-split.mov", 19, f"{channel}.1=1.1", ok=False)
        assert "Master Dolby E" in reply["message"], reply
    reply = audio(clean_master, split, work / "refused-split-donor.mov", 19, "1.1=2.1", ok=False)
    assert "Donor Dolby E" in reply["message"], reply

split_pcm = split_carrier("split-pcm", 1, swapped=True, valid=False)
output = work / "split-pcm-fixed.mov"
checksum(audio(split_pcm, clean, output, 19, "2.1=1.1")["result"], output)

# A donor with a single-channel 16-bit preamble must also be refused.
master = media("pcm16", 2, "le", 1, 192000, picture=picture)
carrier = media("coded16", 2, "le", 1, 4800, (0xf872, 0x4e1f, 0x1c, 65000), 19, subframe=True)
reply = audio(master, carrier, work / "refused-donor.mov", 90, "1.1=1.1", "-from-sample", 25, ok=False)
assert "Donor Dolby E" in reply["message"], reply

# A Pa/Pb coincidence without valid Pc and Pd is ordinary PCM for this guard.
coincidence = media("coincidence", 2, "le", 1, 4800, (0xf872, 0x4e1f, 0x60, 0), 2, subframe=True)
preview = audio(master, coincidence, work / "preview.mov", 90, "1.1=1.1", "--dry-run")["result"]
assert "output_md5" not in preview
output = work / "audio.mov"
checksum(audio(master, coincidence, output, 90, "1.1=1.1")["result"], output)
print("PASS MOV and WAVE carrier controls, preview, fade refusal and independent MD5")
