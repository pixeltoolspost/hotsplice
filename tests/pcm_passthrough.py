# SPDX-License-Identifier: GPL-3.0-only
"""Raw packet proof for picture-only fixes with common 24-bit PCM deliveries."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys

binary, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:4])
work.mkdir()
source = fixtures / "master.mov"
donor = fixtures / "donor.mov"


def run(*args):
    result = subprocess.run(args, capture_output=True, timeout=120)
    assert result.returncode == 0, (args, result.stdout, result.stderr)
    return result.stdout


def packets(path, stream):
    result = run("ffprobe", "-v", "error", "-select_streams", stream, "-show_packets",
                 "-show_data_hash", "sha256", "-show_entries", "packet=pts,dts,duration,flags,data_hash",
                 "-of", "json", path)
    return json.loads(result)["packets"]


def audio_layout(path):
    result = run("ffprobe", "-v", "error", "-select_streams", "a", "-show_streams",
                 "-show_entries", "stream=codec_name,codec_tag_string,sample_rate,channels,channel_layout,time_base",
                 "-of", "json", path)
    return json.loads(result)["streams"]


cases = [
    ("mono", 1, 1, 48000, "le", ["-ac", "1"]),
    ("split-mono", 2, 1, 48000, "le", ["-filter:a:0", "pan=mono|c0=c0", "-filter:a:1", "pan=mono|c0=c1"]),
    ("two-stereo", 2, 2, 48000, "le", ["-filter:a:1", "pan=stereo|c0=c1|c1=c0"]),
    ("surround-7.1", 1, 8, 48000, "le", ["-filter:a", "pan=7.1|c0=c0|c1=c1|c2=c0|c3=c1|c4=c0|c5=c1|c6=c0|c7=c1"]),
    ("stereo-96k", 1, 2, 96000, "le", ["-ar", "96000"]),
    ("stereo-big-endian", 1, 2, 48000, "be", []),
]
donor_packets = packets(donor, "v:0")
for name, tracks, channels, rate, endian, options in cases:
    master = work / f"{name}.mov"
    run("ffmpeg", "-nostdin", "-v", "error", "-i", source, "-map", "0:v:0",
        *(["-map", "0:a:0"] * tracks), "-c:v", "copy", "-c:a", f"pcm_s24{endian}",
        *options, "-movflags", "+write_colr", "-movie_timescale", "24000", "-use_editlist", "0", master)
    initial = hashlib.sha256(master.read_bytes()).digest()
    layout = audio_layout(master)
    assert len(layout) == tracks and all(s["channels"] == channels and int(s["sample_rate"]) == rate for s in layout), layout
    assert all(s["codec_name"] == f"pcm_s24{endian}" for s in layout), layout
    original = [packets(master, f"a:{index}") for index in range(tracks)]
    if tracks > 1:
        assert original[0] != original[1], name
    pictures = packets(master, "v:0")
    expected = [packet["data_hash"] for packet in pictures[:72] + donor_packets + pictures[72 + len(donor_packets):]]
    plan = work / f"{name}.json"
    plan.write_bytes(run(binary, "plan", master, donor, "72", str(72 + len(donor_packets)), "0"))
    for mode, options in (("seam", []), ("full", ["--full-decode"])):
        output = work / f"{name}-{mode}.mov"
        run(binary, "-i", master, "-patch", donor, "-at", "72", *options, output)
        run(binary, "verify", *options, plan, output)
        assert audio_layout(output) == layout, (name, mode)
        assert [packets(output, f"a:{index}") for index in range(tracks)] == original, (name, mode)
        assert [packet["data_hash"] for packet in packets(output, "v:0")] == expected, (name, mode)
    assert hashlib.sha256(master.read_bytes()).digest() == initial, name
    print(f"PASS {name} in both verification modes with identical audio packets, timing and layout", flush=True)
