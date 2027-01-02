# SPDX-License-Identifier: GPL-3.0-only
"""Laboratory checks for MXF layouts beyond the first fixed DNxHR HQ profile (HOTSPLICE_MXF_WRITE=ON).

    mxf_wide.py BUILD_DIRECTORY WORK GROUP [BMX_BIN]
Each group makes its own files with system FFmpeg 9.0.2 and, where named, BBC bmx 1.6 raw2bmx. The expected
result comes from system FFmpeg packet hashes and from this file's own KLV walk, never from Hot/Splice.
Fixtures are generated, so a pass is laboratory evidence and says nothing about files from an editing system."""
import contextlib
import hashlib
import itertools
import json
import os
from pathlib import Path
import random
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import threading
import time
import types
from concurrent.futures import ThreadPoolExecutor
from xml.etree import ElementTree

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mxf_reader import klvs, property_offset
if os.name != "nt":
    import pty  # only the terminal checks use it

BUILD, WORK, GROUP = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), sys.argv[3]
BMX = Path(sys.argv[4]) if len(sys.argv) > 4 else None
CLI, CHECKS = BUILD / "hotsplice", BUILD / "mxf_checks"
MASTER, FIX, FIRST, DONOR_FIRST, COUNT = 24, 8, 9, 2, 5
RATES = {"24": 24, "25": 25, "30": 30, "50": 50, "60": 60, "24000/1001": 24, "30000/1001": 30, "60000/1001": 60}


def run(*args, timeout=600):
    result = subprocess.run([str(a) for a in args], capture_output=True, timeout=timeout)
    text = (result.stdout + result.stderr).decode(errors="replace")
    assert "Sanitizer" not in text and "runtime error:" not in text, text[-3000:]
    assert result.returncode >= 0, (args, result.returncode, text[-2000:])
    if os.name == "nt":
        assert result.returncode < 0xC0000000, (args, hex(result.returncode), text[-2000:])
    return result


def ok(*args, **options):
    result = run(*args, **options)
    assert result.returncode == 0, (args, result.returncode, (result.stdout + result.stderr).decode()[-1800:])
    return result.stdout


def refused(why, *args, output=None):
    result = run(CLI, "--verbose", *args)
    text = (result.stdout + result.stderr).decode().replace("\r\n", "\n")  # Windows ends its lines with both
    assert result.returncode > 0 and why in text, (why, args, result.returncode, text[-1500:])
    assert output is None or not output.exists()
    assert not list(WORK.glob(".media-patch-*")), "a staging file was left behind"
    return text.strip().splitlines()[-1]


# Encoded pictures and sound ------------------------------------------------------------------

DNX = {"1235": ("220M", "yuv422p10le"), "1237": ("145M", "yuv422p"), "1238": ("220M", "yuv422p"), "1253": ("45M", "yuv422p"),
       "1241": ("220M", "yuv422p10le"), "1242": ("145M", "yuv422p"), "1243": ("220M", "yuv422p"),
       "1250": ("90M", "yuv422p10le"), "1251": ("90M", "yuv422p"), "1252": ("60M", "yuv422p"),
       # Thin rasters: 960x720, 1440x1080 and 1440x1080 in fields.
       "1258": ("60M", "yuv422p"), "1259": ("84M", "yuv422p"), "1244": ("120M", "yuv422p")}
FIELDS = ("1241", "1242", "1243", "1244")
HR = {"lb": "yuv422p", "sq": "yuv422p", "hq": "yuv422p", "hqx": "yuv422p10le", "444": "gbrp10le", "444a": "yuv444p10le"}
PRORES = {"proxy": 0, "lt": 1, "422": 2, "hq": 3, "4444": 4, "4444_xq": 5}


def picture_options(codec, profile, rate):
    fields = codec == "dnxhd" and profile in FIELDS
    if codec == "dnxhd":
        megabits, pixel = DNX[profile]
        nominal = RATES[rate]
        table = {"1235": {24: 175, 25: 185, 30: 220, 50: 365, 60: 440}, "1238": {24: 175, 25: 185, 30: 220, 50: 365, 60: 440},
                 "1237": {24: 115, 25: 120, 30: 145, 50: 240, 60: 290}, "1253": {24: 36, 25: 36, 30: 45, 50: 75, 60: 90},
                 "1241": {25: 185, 30: 220}, "1242": {25: 120, 30: 145}, "1243": {25: 185, 30: 220},
                 "1250": {24: 90, 25: 90, 30: 110, 50: 180, 60: 220}, "1251": {24: 90, 25: 90, 30: 110, 50: 180, 60: 220},
                 "1252": {24: 60, 25: 60, 30: 75, 50: 120, 60: 145},
                 "1258": {24: 42, 25: 42, 30: 60, 50: 75, 60: 115}, "1259": {24: 63, 25: 84, 30: 100, 50: 110},
                 "1244": {25: 120, 30: 145}}[profile]
        return ["-c:v", "dnxhd", "-b:v", f"{table[nominal]}M", "-pix_fmt", pixel,
                *(["-flags", "+ildct", "-field_order", "tt"] if fields else [])], fields
    if codec == "dnxhr":
        return ["-c:v", "dnxhd", "-profile:v", f"dnxhr_{profile.removesuffix('a')}", "-pix_fmt", HR[profile]], False
    fields = profile.endswith("i")
    profile = profile.removesuffix("i")
    return ["-c:v", "prores_ks", "-profile:v", PRORES[profile], "-pix_fmt", "yuva444p10le" if profile.startswith("4444") else "yuv422p10le",
            *(["-flags", "+ildct", "-field_order", "tt"] if fields else [])], fields


def size_of(codec, profile):
    return {"1250": "1280x720", "1251": "1280x720", "1252": "1280x720", "1258": "960x720",
            "1259": "1440x1080", "1244": "1440x1080"}.get(profile, "1920x1080")


def picture_input(codec, profile, rate, fix, size=None):
    options, fields = picture_options(codec, profile, rate)
    graph = (f"testsrc2=size={size or size_of(codec, profile)}:rate={rate},noise=alls=6:allf=t" + (",negate" if fix else "") +
             (",setfield=tff" if fields else "") +
             ",setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")
    return ["-f", "lavfi", "-i", graph], ["-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", *options]


def raw(codec, profile, rate, fix, size=None):
    path = WORK / f"raw-{codec}-{profile}-{rate.replace('/', '_')}-{size or 'std'}-{'fix' if fix else 'master'}.bin"
    if not path.exists():
        source, options = picture_input(codec, profile, rate, fix, size)
        ok("ffmpeg", "-nostdin", "-v", "error", *source, "-frames:v", FIX if fix else MASTER, "-threads:v", 4, *options,
           "-f", "rawvideo", path)
    return path


def wave(name, channels, rate, frames, bits=24, seed=1):
    path = WORK / name
    if not path.exists():
        number, _, scale = rate.partition("/")
        samples = -(-frames * int(scale or 1) * 48000 // int(number))
        width = channels * bits // 8
        noise = random.Random(seed).randbytes(samples * width)
        path.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(noise)) + b"WAVEfmt " +
                         struct.pack("<IHHIIHH", 16, 1, channels, 48000, 48000 * width, width, bits) +
                         b"data" + struct.pack("<I", len(noise)) + noise)
    return path


def bmx(name, codec, profile, rate="25", sound=(), extra=(), timecode="01:00:00:00", data=(), kind="op1a", size=None):
    result = []
    flag = f"--vc3{'_720p' if size_of(codec, profile).endswith('x720') else '_1080i' if profile in FIELDS else '_1080p'}_{profile}" \
        if codec == "dnxhd" else "--vc3" if codec == "dnxhr" else f"--rdd36_{'422_' if profile.removesuffix('i') in ('proxy', 'lt', 'hq') else ''}{profile.removesuffix('i')}"
    if kind == "avid":
        # raw2bmx repeats package identifiers in files made within the same moment. Keep one clip's sound at a time.
        for stem in WORK.glob("*_a[0-9]*.mxf"):
            stem.unlink()
    for fix in (False, True):
        frames = FIX if fix else MASTER
        path = WORK / f"{name}-{'fix' if fix else 'master'}.mxf"
        tracks = [*(["--frame-layout", "separatefield"] if profile.endswith("i") else []), flag, raw(codec, profile, rate, fix, size)]
        for i, channels in enumerate(sound):
            tracks += ["--wave", wave(f"{'fix' if fix else 'master'}-{i}-{channels}-{rate.replace('/', '_')}.wav", channels, rate, frames, seed=i + 1 + 50 * fix)]
        for kind_of, length in data:
            content = WORK / f"{kind_of}-{length}-{fix}.bin"
            # One empty ST 436 packet per frame: a zero line count and padding.
            content.write_bytes(bytes(length) * frames)
            tracks += [f"--{kind_of}-const", length, f"--{kind_of}", content]
        ok(BMX / "raw2bmx", "-t", kind, "-f", rate, "-y", timecode, "--dur", frames, *extra,
           "-o", path.with_suffix("") if kind == "avid" else path, *tracks)
        if kind == "avid":
            made = sorted(WORK.glob(path.stem + "_v*.mxf"))
            made[0].rename(path)
            for stem in WORK.glob(f"{name}-fix_a*.mxf"):
                stem.unlink()
        result.append(path)
    return result


def ffmpeg(name, codec, profile, rate="25", sound=(), extra=(), timecode="01:00:00:00", muxer="mxf", size=None):
    result = []
    suffix = "mov" if muxer == "mov" else "mxf"
    for fix in (False, True):
        frames = FIX if fix else MASTER
        path = WORK / f"{name}-{'fix' if fix else 'master'}.{suffix}"
        source, options = picture_input(codec, profile, rate, fix, size)
        inputs, maps = list(source), ["-map", "0:v"]
        for i, channels in enumerate(sound):
            inputs += ["-i", wave(f"{'fix' if fix else 'master'}-{i}-{channels}-{rate.replace('/', '_')}.wav", channels, rate, frames, seed=i + 1 + 50 * fix)]
            maps += ["-map", f"{i + 1}:a"]
        ok("ffmpeg", "-nostdin", "-v", "error", *inputs, *maps, "-frames:v", frames, "-threads:v", 4, *options, "-c:a", "pcm_s24le",
           "-timecode", timecode, *extra, "-f", muxer, path)
        result.append(path)
    return result


# Independent expectations --------------------------------------------------------------------

def packets(path):
    """Every packet of every stream as system FFmpeg demuxes it: stream -> [(pts, size, hash)]."""
    streams = {}
    for line in ok("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0", "-c", "copy", "-f", "framemd5", "-").decode().splitlines():
        if not line or line[0] == "#":
            continue
        stream, dts, pts, duration, size, digest = [part.strip() for part in line.split(",")[:6]]
        streams.setdefault(int(stream), []).append((pts, duration, size, digest))
    return streams


def picture_stream(path):
    probe = json.loads(ok("ffprobe", "-v", "error", "-show_streams", "-of", "json", path))["streams"]
    return [s["index"] for s in probe if s["codec_type"] == "video"][0]


def analysed(path):
    """BBC mxf2raw reads the finished file through its own parser and index: [(kind, duration, essence MD5)]."""
    root = ElementTree.fromstring(ok(BMX / "mxf2raw", "--info", "--info-format", "xml", "--track-chksum", "md5",
                                     "--check-end", "--check-complete", path))
    found = []
    for track in root.iter():
        if track.tag.rpartition("}")[2] != "track":
            continue
        text = {child.tag.rpartition("}")[2]: (child.text or "").strip() for child in track.iter()}
        digest = [value for key, value in text.items() if "hecksum" in key]
        found.append((text.get("essence_kind", text.get("essence_type", "")), text.get("duration", ""), digest))
    assert found and all(item[2] for item in found), (path, found[:2])
    return found


def outside_pictures(path):
    """All bytes that are neither picture values, fill, partition packs, index segments nor the random index pack."""
    data = path.read_bytes()
    kept = []
    for item in klvs(data):
        key = item.key
        structure = key[4:7] in (b"\x02\x05\x01", b"\x02\x53\x01") and key[8:13] == b"\x0d\x01\x02\x01\x01" and key[13] != 5
        if key[12] == 0x15 and key[8:12] in (b"\x0d\x01\x03\x01", b"\x0e\x04\x03\x01") or structure or key[8:14] == bytes.fromhex("030102100100"):
            continue
        kept.append((key, data[item.value:item.end]))
    return kept


def repair(name, master, fix, first=FIRST, donor_first=DONOR_FIRST, count=COUNT, full=True):
    output = WORK / f"{name}-output.mxf"
    plan = WORK / f"{name}.plan.json"
    plan.write_bytes(ok(CLI, "plan", master, fix, first, first + count, donor_first))
    ok(CLI, "apply", *(["--full-decode"] if full else []), plan, output)
    before, patch, after = packets(master), packets(fix), packets(output)
    video, video_fix = picture_stream(master), picture_stream(fix)
    assert before.keys() == after.keys(), name
    for stream, items in before.items():
        expected = list(items)
        if stream == video:
            for i in range(count):
                expected[first + i] = expected[first + i][:2] + patch[video_fix][donor_first + i][2:]
        assert expected == after[stream], (name, stream, [i for i, (a, b) in enumerate(zip(expected, after[stream])) if a != b][:4])
    assert outside_pictures(master) == outside_pictures(output), name
    if BMX and "nobmx" not in name:
        a, b = analysed(master), analysed(output)
        changed = [i for i, (x, y) in enumerate(zip(a, b)) if x != y]
        assert len(a) == len(b) and [x[:2] for x in a] == [y[:2] for y in b] and len(changed) == 1, (name, a, b)
    ok(CLI, "verify", plan, output)
    report = json.loads(ok(CLI, "--json", "inspect", output)); report = report.get("result", report)
    master_size, output_size = master.stat().st_size, output.stat().st_size
    print("PASS", name, report["mxf"]["declared_profile"], report["mxf"]["index_mode"], f"partitions {report['mxf']['partitions']}",
          f"sound {report['mxf']['sound_tracks']} data {report['mxf']['retained_data_tracks']}",
          "same length" if master_size == output_size else f"length {output_size - master_size:+d}", flush=True)
    output.unlink()
    return report


def attempt(name, make, *args, **options):
    try:
        master, fix = make(name, *args, **options)
        repair(name, master, fix)
        master.unlink()
        fix.unlink()
        return True
    except Exception as error:  # report every layout, then fail the group
        print("FAIL", name, str(error)[-900:], flush=True)
        return False


LAYOUTS = {
    "bmx-dnxhd": [(f"b-{cid}-{rate.replace('/', '_')}", bmx, "dnxhd", cid, rate, sound, extra) for cid, rate, sound, extra in (
        ("1235", "24", (1, 1), ()), ("1237", "30000/1001", (2,), ()), ("1238", "25", (1,) * 8, ("--kag-size-512",)),
        ("1253", "24000/1001", (1,), ()), ("1241", "25", (1, 1), ()), ("1242", "30000/1001", (1, 1), ("--kag-size-512",)),
        ("1243", "25", (2,), ()), ("1250", "60000/1001", (1, 1), ()), ("1251", "50", (1,), ()), ("1252", "24", (), ()),
        ("1258", "50", (1, 1), ()), ("1258", "60000/1001", (1,), ("--kag-size-512",)), ("1259", "25", (1, 1), ("--part", "5", "--repeat-index")),
        ("1259", "24000/1001", (), ()), ("1244", "25", (1, 1), ("--kag-size-512",)), ("1244", "30000/1001", (1,), ()))],
    "bmx-prores": [(f"b-{p}-{rate.replace('/', '_')}{'-kag' if extra else ''}", bmx, "prores", p, rate, sound, extra) for p, rate, sound, extra in (
        ("proxy", "24", (1,), ()), ("lt", "25", (1, 1), ("--kag-size-512",)), ("422", "30000/1001", (1, 1), ()),
        ("hq", "24000/1001", (1,) * 8, ("--kag-size-512",)), ("hqi", "25", (1, 1), ()),
        ("4444", "24", (1, 1), ()), ("4444_xq", "24", (2,), ("--kag-size-512",)))],
    "bmx-layouts": [(f"b-{name}", bmx, codec, profile, rate, sound, extra, "01:00:00:00", data) for name, codec, profile, rate, sound, extra, data in (
        ("hd-parts", "dnxhd", "1237", "25", (1, 1), ("--part", "5", "--repeat-index"), ()),
        ("prores-parts", "prores", "hq", "25", (1, 1), ("--part", "5", "--repeat-index"), ()),
        ("prores-parts-kag", "prores", "hq", "25", (1, 1), ("--part", "5", "--kag-size-512", "--body-part"), ()),
        ("min-part", "dnxhd", "1238", "24", (1,), ("--min-part",), ()),
        ("prores-min-part", "prores", "422", "24", (1,), ("--min-part", "--kag-size-512"), ()),
        ("index-follows", "dnxhd", "1238", "24", (1,), ("--index-follows",), ()),
        ("head-fill", "prores", "hq", "24", (1,), ("--head-fill", "65536"), ()),
        ("aes3", "dnxhd", "1238", "25", (1, 1), ("--aes-3",), ()),
        ("anc", "dnxhd", "1237", "25", (1, 1), (), (("anc", 512),)),
        ("prores-vbi", "prores", "hq", "25", (1, 1), ("--kag-size-512",), (("vbi", 1024),)))],
    "ffmpeg": [(f"f-{codec}-{p}-{rate.replace('/', '_')}", ffmpeg, codec, p, rate, sound) for codec, p, rate, sound in (
        ("dnxhd", "1237", "25", (1, 1)), ("dnxhd", "1243", "25", (2,)), ("dnxhd", "1250", "50", (1,)), ("dnxhr", "lb", "24", (1,)),
        ("dnxhr", "sq", "30000/1001", (1, 1)), ("dnxhr", "hq", "24", (2,)), ("dnxhr", "hqx", "24000/1001", (1,)),
        ("dnxhr", "444", "24", (1,)), ("dnxhr", "444a", "24", (1,)), ("dnxhr", "444a", "30000/1001", (1, 1)),
        ("dnxhd", "1258", "50", (1,)), ("dnxhd", "1259", "25", (1, 1)), ("dnxhd", "1244", "25", (2,)), ("prores", "hq", "25", (1, 1)), ("prores", "422", "30000/1001", (2,)),
        ("prores", "4444", "24", (1,)))],
}


# Sound --------------------------------------------------------------------------------------

def sound_values(data):
    """Spans of every sound element, by element key in programme order."""
    spans = {}
    for item in klvs(data):
        if item.key[8:13] == bytes.fromhex("0d01030116"):
            spans.setdefault(item.key, []).append((item.value, item.end))
    return list(spans.values())


def wave_data(path):
    data = path.read_bytes()
    at = 12
    while data[at:at + 4] != b"data":
        at += 8 + struct.unpack("<I", data[at + 4:at + 8])[0]
    return data[at + 8:at + 8 + struct.unpack("<I", data[at + 4:at + 8])[0]]


def patched(master, width, channels, track, routes, start, donor, donor_channels, count, fade=0, track_samples=None):
    """The master's bytes with samples exchanged one word at a time."""
    data = bytearray(master.read_bytes())
    spans = sound_values(bytes(data))[track]
    total = sum(b - a for a, b in spans) // (width * channels)
    position = 0
    fade_in, fade_out = (fade if start else 0), (fade if start + count < total else 0)
    for a, b in spans:
        length = (b - a) // (width * channels)
        for sample in range(max(position, start), min(position + length, start + count)):
            for to, source in routes:
                at = a + ((sample - position) * channels + to) * width
                i = sample - start
                new = donor[(i * donor_channels + source) * width:][:width]
                left, right = i, start + count - 1 - sample
                if left < fade_in or right < fade_out:
                    weight, divisor = (left, fade_in - 1) if left < fade_in else (right, fade_out - 1)
                    old = int.from_bytes(data[at:at + width], "little", signed=True)
                    value = old * (divisor - weight) + int.from_bytes(new, "little", signed=True) * weight
                    quotient, rest = divmod(value, divisor)
                    if 2 * rest > divisor or 2 * rest == divisor and quotient % 2:
                        quotient += 1
                    new = quotient.to_bytes(width, "little", signed=True)
                data[at:at + width] = new
        position += length
    return bytes(data)


def sound():
    donor = wave("donor-mono.wav", 1, "25", 3, seed=901)
    pair = wave("donor-pair.wav", 2, "25", 3, seed=902)
    mono, both = wave_data(donor), wave_data(pair)
    cases = [("s-bmx-8mono", bmx, ("dnxhd", "1238", "25", (1,) * 8, ("--kag-size-512",)), 1, 2),
             ("s-bmx-stereo-2997", bmx, ("prores", "hq", "30000/1001", (2, 2), ("--track-map", "stereo")), 2, 1),
             ("s-ffmpeg-stereo", ffmpeg, ("dnxhr", "hq", "30000/1001", (2, 1)), 2, 0),
             ("s-aes3-parts", bmx, ("prores", "422", "25", (1, 1), ("--aes-3", "--part", "5")), 1, 1),
             ("s-ffmpeg-interlaced", ffmpeg, ("dnxhd", "1242", "25", (2,)), 2, 0)]
    for name, make, args, channels, track in cases:
        master, fix = make(name, *args)
        output = WORK / f"{name}-output.mxf"
        probes = [(["-at-sample", 10001], 10001, 0), (["-at-sample", 0], 0, 0), (["-at-sample", 20000, "--fade", 480], 20000, 480)]
        for options, start, fade in probes:
            count = len(mono) // 3
            if channels == 1:
                source, routes, donor_channels, mapping = mono, [(0, 0)], 1, f"{track + 1}.1=1.1"
                patch = donor
            else:
                source, routes, donor_channels, mapping = both, [(1, 0)], 2, f"{track + 1}.2=1.1"
                patch = pair
            preview = run(CLI, "audio", "-i", master, "-audio", patch, "-map-a", mapping, *options, "--dry-run", output)
            assert preview.returncode == 0 and not output.exists(), preview.stderr
            ok(CLI, "audio", "-i", master, "-audio", patch, "-map-a", mapping, *options, output)
            assert output.read_bytes() == patched(master, 3, channels, track, routes, start, source, donor_channels, count, fade), (name, options)
            if BMX:
                a, b = analysed(master), analysed(output)
                assert sum(x != y for x, y in zip(a, b)) == 1 and len(a) == len(b), (name, a, b)
            output.unlink()
        # An MXF donor supplies sound to the same master, placed on a picture.
        ok(CLI, "audio", "-i", master, "-audio", fix, "-map-a", f"{track + 1}.1=1.1", "-at", 7, "-samples", 3000, output)
        number, _, scale = args[2].partition("/")
        start = (7 * int(scale or 1) * 48000 * 2 + int(number)) // (2 * int(number))
        words = b"".join(fix.read_bytes()[a:b] for a, b in sound_values(fix.read_bytes())[0])
        first_channels = 1 if name in ("s-bmx-8mono", "s-aes3-parts") else 2
        assert output.read_bytes() == patched(master, 3, channels, track, [(0, 0)], start, words, first_channels, 3000), name
        output.unlink()
        print("PASS", name, flush=True)
        master.unlink()
        fix.unlink()
    print(f"{len(cases)} of {len(cases)} layouts passed in sound")


# Real files ----------------------------------------------------------------------------------

def real():
    samples = Path(os.environ["HOTSPLICE_REAL_MXF"])
    for name, source, ranges, sounds in (
            ("real-premiere", "DNxHD_from_Adobe_Premiere_Pro_CC.mxf", ((10, 50, 20), (0, 60, 125 - 60), (124, 0, 1)), [(1, 2)]),
            ("real-compressor", "compressor_prores4444_3840x2160_25p_2f.mxf", ((0, 1, 1), (1, 0, 1)), [(5, 1)])):
        master, fix, output = WORK / f"{name}.mxf", WORK / f"{name}-fix.mxf", WORK / f"{name}-sound.mxf"
        shutil.copyfile(samples / source, master)
        shutil.copyfile(samples / source, fix)
        for first, donor_first, count in ranges:
            repair(name, master, fix, first, donor_first, count)
        track, channels = sounds[0]
        width = 2 if channels == 2 else 3
        patch = wave(f"{name}.wav", channels, "25", 1, bits=8 * width, seed=77)
        ok(CLI, "audio", "-i", master, "-audio", patch, "-map-a", f"{track}.1-{channels}=1.1-{channels}", "-at-sample", 500, "-samples", 900, output)
        assert output.read_bytes() == patched(master, width, channels, track - 1, [(c, c) for c in range(channels)], 500, wave_data(patch), channels, 900)
        print("PASS", name, "sound", flush=True)


def resolve(folder):
    """DaVinci Resolve exports: NAME-master.mxf of 48 frames with a matching NAME-fix.mxf of 8."""
    passed = []
    for source in sorted((Path(os.environ["HOTSPLICE_RESOLVE_MXF"]) / folder).glob("*-master.mxf")):
        name = f"{folder.replace('/', '-')}-{source.name.removesuffix('-master.mxf')}"
        passed.append(attempt(name, lambda name: exported(name, source)))
        if not passed[-1]:
            continue
        report = json.loads(ok(CLI, "--json", "inspect", source))["result"]
        tracks = [track for track in report["tracks"] if track["kind"] == "pcm"]
        assert report["mxf"].get("linked_sound_files", 0) == len(list(source.parent.glob(f"{source.stem}_A*.mxf"))), name
        if tracks:
            channels, bits, output = tracks[0]["channels"], tracks[0]["bits_per_sample"], WORK / f"{name}-sound.mxf"
            patch = wave(f"{name}.wav", channels, "25", 1, bits=bits, seed=91)
            ok(CLI, "audio", "-i", source, "-audio", patch, "-map-a", f"1.1-{channels}=1.1-{channels}", "-at-sample", 5000, "-samples", 900, output)
            assert output.read_bytes() == patched(source, bits // 8, channels, 0, [(c, c) for c in range(channels)], 5000, wave_data(patch), channels, 900)
            output.unlink()
            print("PASS", name, "sound", bits, "bit,", channels, "channels", flush=True)
    print(f"{sum(passed)} of {len(passed)} Resolve pairs passed in {folder}")
    assert passed and all(passed)


def exported(name, source):
    master, fix = WORK / f"{name}-master.mxf", WORK / f"{name}-fix.mxf"
    shutil.copyfile(source, master)
    shutil.copyfile(source.with_name(source.name.replace("-master.", "-fix.")), fix)
    for stem in source.parent.glob(f"{source.stem}_A*.mxf"):
        shutil.copyfile(stem, WORK / f"{master.stem}{stem.stem.removeprefix(source.stem)}.mxf")
    return master, fix


# Other routes -------------------------------------------------------------------------------

def guided(replies, output):
    tty, child_tty = pty.openpty()
    child = subprocess.Popen([str(CLI)], stdin=child_tty, stdout=child_tty, stderr=child_tty)
    os.close(child_tty)
    transcript, deadline, confirmed = bytearray(), time.monotonic() + 60, False
    try:
        os.write(tty, ("\n".join(map(str, [*replies, output])) + "\n").encode())
        while time.monotonic() < deadline:
            if not select.select([tty], [], [], 1)[0]:
                continue
            try:
                part = os.read(tty, 4096)
            except OSError:
                break
            if not part:
                break
            transcript.extend(part)
            if not confirmed and b"Type yes to confirm." in transcript:
                os.write(tty, b"yes\n")
                confirmed = True
        assert child.wait(timeout=5) == 0 and confirmed, bytes(transcript)
    finally:
        os.close(tty)
        child.kill()
        child.wait()


def commands():
    """Every other route to a repair gives the same bytes as the plan route."""
    for name, codec, profile in (("c-hd", "dnxhd", "1238"), ("c-prores", "prores", "hq")):
        master, fix = bmx(name, codec, profile, "25", (1, 1), ("--kag-size-512",))
        other = bmx(f"{name}-24", codec, profile, "24", (1, 1), ("--kag-size-512",))[1]
        reply = lambda *args: json.loads(ok(CLI, "--json", *args))["result"]
        assert reply("check-donor", master, fix)["compatible"]
        result = json.loads(run(CLI, "--json", "check-donor", master, other).stdout)
        assert result["result"]["compatible"] is False and result["result"]["render_settings"], result
        assert reply("timecode", master, "01:00:00:10", "--slate-offset", -2)["frame"] == 8
        ok(CLI, "describe", master, "--expect-rate", "25", "--expect-raster", "FHD")
        wanted, plan = WORK / f"{name}-wanted.mxf", WORK / f"{name}.json"
        plan.write_bytes(ok(CLI, "plan", master, fix, FIRST, FIRST + COUNT, DONOR_FIRST))
        ok(CLI, "apply", plan, wanted)
        expected, output = wanted.read_bytes(), WORK / f"{name}-output.mxf"
        marks = ("--in", FIRST, "--dur", f"{COUNT}f", "--source-in", DONOR_FIRST)
        ok(CLI, "apply", "--dry-run", plan, output)
        ok(CLI, "overwrite", "-i", master, "-patch", fix, *marks, "--dry-run", output)
        assert not output.exists()
        ok(CLI, "overwrite", "-i", master, "-patch", fix, *marks, output)
        assert output.read_bytes() == expected
        output.unlink()
        if os.name == "nt":
            print("NOT EXERCISED: guided terminal route needs a POSIX pseudo-terminal", name, flush=True)
        else:
            guided([master, fix, "", f"in {FIRST} dur {COUNT}f source-in {DONOR_FIRST}"], output)
            assert output.read_bytes() == expected
            output.unlink()
        # The whole fix by timecode, through the shorthand, batch and guided routes.
        ok(CLI, "-i", master, "-patch", fix, "-at", "01:00:00:03", output)
        expected = output.read_bytes()
        assert expected != wanted.read_bytes()
        output.unlink()
        jobs, second = WORK / f"{name}-jobs.json", WORK / f"{name}-second.mxf"
        jobs.write_text(json.dumps([{"master": str(master), "patch": str(fix), "at": at, "output": str(path)}
                                    for at, path in (("01:00:00:03", output), ("3", second))]))
        ok(CLI, "batch", jobs)
        assert output.read_bytes() == second.read_bytes() == expected
        jobs.write_text(json.dumps([{"master": str(master), "patch": str(path), "at": "3", "output": str(WORK / f"{name}-{i}.mxf")}
                                    for i, path in enumerate((fix, other))]))
        assert run(CLI, "batch", jobs).returncode > 0
        assert not (WORK / f"{name}-1.mxf").exists()
        patch = wave(f"{name}.wav", 1, "25", 2, seed=55)
        output.unlink()
        sound = ("-map-a", "2.1=1.1", "-at", "01:00:00:05")
        ok(CLI, "audio", "-i", master, "-audio", patch, *sound, "--dry-run", output)
        assert not output.exists()
        ok(CLI, "audio", "-i", master, "-audio", patch, *sound, output)
        assert output.read_bytes() == patched(master, 3, 1, 1, [(0, 0)], 5 * 1920, wave_data(patch), 1, 2 * 1920)
        routes = "donor check, timecode, dry run, marks, batch and sound"
        if os.name != "nt":
            routes += ", guided"
        print("PASS", routes, name, flush=True)


# OP-Atom -------------------------------------------------------------------------------------

def atom():
    passed = [attempt(f"a-{cid}-{rate.replace('/', '_')}-{len(sound)}", bmx, "dnxhd", cid, rate, sound, (), "01:00:00:00", (), "avid")
              for cid, rate, sound in (("1235", "24", ()), ("1237", "25", ()), ("1238", "30000/1001", ()), ("1243", "25", ()), ("1250", "60000/1001", ()),
                                       ("1235", "24000/1001", (1,)), ("1237", "25", (1,) * 8), ("1238", "30000/1001", (1, 1)), ("1243", "25", (1, 1)),
                                       ("1250", "60000/1001", (1, 1)), ("1258", "50", (1,)), ("1259", "25", (1, 1)), ("1244", "25", (1,)))]
    master, fix = ffmpeg("a-mislabelled", "dnxhr", "hq", "24", muxer="mxf_opatom")
    refused("labels its clip-wrapped picture", "-i", master, "-patch", fix, "-at", 3, WORK / "none.mxf", output=WORK / "none.mxf")
    print(f"{sum(passed)} of {len(passed)} layouts passed in atom, one mislabelled writer refused")
    assert all(passed)
    atom_clock()
    atom_padding()


def atom_clock():
    """OP-Atom keeps its timecode in the header alone. A clock that breaks the rule leaves frame numbers working."""
    master, fix = bmx("a-clock", "dnxhd", "1237", "25", (), (), "01:00:00:00", (), "avid")
    good, output = master.read_bytes(), WORK / "a-clock-output.mxf"
    numeric = ("--duration", "1f", output)
    ok(CLI, "splice", "-i", master, "-patch", fix, "--in", 3, *numeric)
    repaired = output.read_bytes()
    output.unlink()
    ok(CLI, "splice", "-i", fix, "-patch", master, "--in", 0, "--source-in", 3, *numeric)
    taken = output.read_bytes()
    output.unlink()
    items = list(klvs(good))
    clocks = [i for i, item in enumerate(items) if item.key.endswith(bytes.fromhex("01011400"))]
    assert clocks and property_offset(good, items[clocks[0]], 0x1502)
    essence = max(items, key=lambda item: item.end - item.value)
    space = items[items.index(essence) - 1]

    def clock(tag, code, value):
        def change(data):
            data = bytearray(data)
            for i in clocks:
                struct.pack_into(code, data, property_offset(good, items[i], tag), value)
            return bytes(data)
        return change

    ambiguous = "The MXF timecode is ambiguous. Use a zero-based frame."
    rows = [("as written", None, lambda data: data), ("half the base", ambiguous, clock(0x1502, ">H", 12)),
            ("no base", ambiguous, clock(0x1502, ">H", 0)), ("another base", ambiguous, clock(0x1502, ">H", 30)),
            ("drop-frame flag at 25 fps", ambiguous, clock(0x1503, ">B", 1)), ("a start past midnight", ambiguous, clock(0x1501, ">Q", 25 * 86400))]
    # A clip is one item for every frame, so nothing beside it could label them. The file is refused, as in 0.10.0.
    def stamped(data):
        pack = bytes.fromhex("060e2b34020501010d0103010401010083000039") + bytes([0x58]) + bytes(56)
        length = space.value - space.start - 17
        assert space.key[4:7] == b"\x01\x01\x01" and length
        return (data[:space.start + 17] + (space.end - space.value - len(pack)).to_bytes(length, "big") +
                data[space.value:space.end - len(pack)] + pack + data[space.end:])
    master.write_bytes(stamped(good))
    refused("clip wrapping needs a single picture KLV", "tc", master, "01:00:00:03")
    print("PASS refused a system item beside a clip", flush=True)
    for name, why, change in rows:
        master.write_bytes(change(good))
        label = ("--in", "01:00:00:03")
        if why is None:
            assert json.loads(ok(CLI, "--json", "tc", master, label[1]))["result"]["frame"] == 3
            ok(CLI, "splice", "-i", master, "-patch", fix, *label, *numeric)
            assert output.read_bytes() == repaired
            output.unlink()
            ok(CLI, "splice", "-i", fix, "-patch", master, "--in", 0, "--source-in", label[1], *numeric)
            assert output.read_bytes() == taken
            output.unlink()
        else:
            refused(why, "tc", master, label[1])
            refused(why, "splice", "-i", master, "-patch", fix, *label, *numeric, output=output)
            refused(why, "splice", "-i", fix, "-patch", master, "--in", 0, "--source-in", label[1], *numeric, output=output)
            assert json.loads(ok(CLI, "--json", "inspect", master))["result"]["master_timecode_warning"] == why
        ok(CLI, "splice", "-i", master, "-patch", fix, "--in", 3, *numeric)
        assert output.read_bytes() == change(repaired), name
        output.unlink()
        ok(CLI, "splice", "-i", fix, "-patch", master, "--in", 0, "--source-in", 3, *numeric)
        assert output.read_bytes() == taken, name
        output.unlink()
        print("PASS OP-Atom clock", name, flush=True)


def padded(data, count, padding):
    """The file as Media Composer closes it: zeros after the last picture, and one more index entry where they start."""
    items = list(klvs(data))
    essence = max(items, key=lambda item: item.end - item.value)
    step = (essence.end - essence.value) // count
    pieces, moved, at = [], {}, 0
    for item in items:
        raw = data[item.start:item.end]
        if item is essence:
            width = item.value - item.start - 17
            raw = raw[:17] + (len(raw) - 17 - width + len(padding)).to_bytes(width, "big") + raw[17 + width:] + padding
        elif item.key[4:6] == b"\x02\x53" and item.key[8:14] == bytes.fromhex("0d0102010110"):
            entries = b"".join(b"\0\0\x80" + struct.pack(">Q", i * step) for i in range(count + 1))
            fields, pos = {}, item.value
            while pos < item.end:
                tag, length = struct.unpack_from(">HH", data, pos)
                fields[tag] = data[pos + 4:pos + 4 + length]
                pos += 4 + length
            fields |= {0x3F05: bytes(4), 0x3F0D: struct.pack(">Q", count + 1),
                       0x3F0A: struct.pack(">II", count + 1, 11) + entries}
            value = b"".join(struct.pack(">HH", tag, len(field)) + field for tag, field in fields.items())
            grown, raw = len(raw), item.key + b"\x83" + len(value).to_bytes(3, "big") + value
            grown = len(raw) - grown
        moved[item.start] = at
        pieces.append(bytearray(raw))
        at += len(raw)
    for item, piece in zip(items, pieces):
        head = item.value - item.start
        if item.key[4:6] == b"\x02\x05" and item.key[8:13] == bytes.fromhex("0d01020101") and item.key[13] in (2, 3, 4):
            for field in (8, 16, 24):
                old, = struct.unpack_from(">Q", piece, head + field)
                struct.pack_into(">Q", piece, head + field, moved[old])
            index, = struct.unpack_from(">Q", piece, head + 40)
            if index:
                struct.pack_into(">Q", piece, head + 40, index + grown)
        elif item.key[8:14] == bytes.fromhex("0d0102010111"):
            for pos in range(head, len(piece) - 4, 12):
                old, = struct.unpack_from(">Q", piece, pos + 4)
                struct.pack_into(">Q", piece, pos + 4, moved[old])
    return b"".join(pieces), moved[essence.start] + essence.value - essence.start, step


def atom_padding():
    """Zeros that Media Composer leaves after the last picture are neither a picture nor damage."""
    master, fix = bmx("a-padding", "dnxhd", "1237", "25", (), (), "01:00:00:00", (), "avid")
    good, output = master.read_bytes(), WORK / "a-padding-output.mxf"
    donor = fix.read_bytes()
    source = max(klvs(donor), key=lambda item: item.end - item.value).value
    for name, padding in (("one byte", bytes(1)), ("Media Composer's 24576 bytes", bytes(24576))):
        data, pictures, step = padded(good, MASTER, padding)
        master.write_bytes(data)
        expected = bytearray(data)
        expected[pictures + FIRST * step:pictures + (FIRST + COUNT) * step] = \
            donor[source + DONOR_FIRST * step:source + (DONOR_FIRST + COUNT) * step]
        ok(CLI, "splice", "-i", master, "-patch", fix, "--in", FIRST, "--duration", f"{COUNT}f", "--source-in", DONOR_FIRST,
           "--full-decode", output)
        assert output.read_bytes() == expected, name
        output.unlink()
        print("PASS OP-Atom padding", name, flush=True)
    for name, padding in (("data after the last picture", bytes(24575) + b"\1"), ("more padding than Avid writes", bytes(1024 * 1024 + 1))):
        master.write_bytes(padded(good, MASTER, padding)[0])
        refused("picture duration disagrees", "inspect", master)
        print("PASS refused", name, flush=True)


def package_ids(path):
    """The programme package of one Atom file: the UMID of its material package set."""
    data = path.read_bytes()
    for item in klvs(data):
        if item.key[4:7] == b"\x02\x53\x01" and item.key[13:15] == b"\x01\x36":
            at = data.index(bytes.fromhex("44010020"), item.value, item.end)
            return data[at + 4:at + 36]
    raise AssertionError(path)


def linked():
    """Sound that an OP-Atom picture keeps in separate files: every file must be there, match and stay unchanged."""
    master, fix = bmx("l-base", "dnxhd", "1237", "25", (1, 1), (), "01:00:00:00", (), "avid")
    output, plan = WORK / "l-output.mxf", WORK / "l.json"
    stems = sorted(WORK.glob("l-base-master_a*.mxf"))
    assert len(stems) == 2
    original = [stem.read_bytes() for stem in stems]
    repair_args = ("-i", master, "-patch", fix, "-at", 9)

    def pair(why, name, *args):
        print("PASS refused", name + ":", refused(why, *(args or repair_args), output, output=output), flush=True)

    def restore():
        for stem, data in zip(stems, original):
            stem.unlink(missing_ok=True)
            stem.write_bytes(data)

    # The plan names both files with their hashes. A repaired picture works with the same sound, and can be repaired again.
    plan.write_bytes(ok(CLI, "plan", master, fix, 9, 14, 2))
    files = json.loads(plan.read_bytes())["linked_files"]
    assert [(f["name"], f["bytes"], f["sha256"]) for f in files] == \
        [(stem.name, len(data), hashlib.sha256(data).hexdigest()) for stem, data in zip(stems, original)], files
    ok(CLI, "apply", plan, output)
    good = output.read_bytes()
    again = WORK / "l-again.mxf"
    ok(CLI, "-i", output, "-patch", fix, "-at", 0, again)
    again.unlink()
    assert [stem.read_bytes() for stem in stems] == original
    output.unlink()
    print("PASS linked files are listed, unchanged and usable twice", flush=True)

    stems[1].unlink()
    pair("missing", "a missing sound file")
    pair("", "a plan whose sound file is gone", "apply", plan)
    stems[1].symlink_to(WORK / "elsewhere.mxf")
    pair("missing", "a dangling link")
    stems[1].unlink()
    (WORK / "elsewhere.bin").write_bytes(original[1])
    stems[1].symlink_to(WORK / "elsewhere.bin")
    pair("missing", "a symbolic link")
    restore()
    copy = WORK / "a-copy.mxf"
    copy.write_bytes(original[0])
    pair("Two files", "a duplicate sound file")
    copy.unlink()
    for name, data in (("a cut sound file", original[1][:len(original[1]) * 2 // 3]), ("an unfinished sound file", original[1][:-20]),
                       ("trailing bytes", original[1] + b"\0" * 64)):
        stems[1].write_bytes(data)
        pair("l-base-master_a2.mxf is damaged", name)
    programme = package_ids(master)
    assert original[1].count(programme) and package_ids(stems[0]) == programme
    stems[1].write_bytes(original[1].replace(programme, programme[:-1] + bytes([programme[-1] ^ 1])))
    pair("does not match", "sound from another programme")
    restore()
    # One changed sample after planning.
    data = bytearray(original[0])
    essence = max(klvs(bytes(data)), key=lambda item: item.end - item.value)
    data[essence.value + 500] ^= 1
    stems[0].write_bytes(data)
    pair("", "sound changed after planning", "apply", plan)
    restore()
    # The sound files of a longer clip under this clip's names.
    pair("", "sound repair without sound in the picture file", "audio", "-i", master, "-audio", wave("l.wav", 1, "25", 2), "-map-a", "1.1=1.1", "-at-sample", 0)
    pair("", "sound repair of a linked sound file", "audio", "-i", stems[0], "-audio", wave("l.wav", 1, "25", 2), "-map-a", "1.1=1.1", "-at-sample", 0)
    pair("", "a sound file as the master", "-i", stems[0], "-patch", fix, "-at", 0)

    # Damaged sound files: refused, or the picture result is the same and the sound file is still not touched.
    rng, accepted = random.Random(5), 0
    items = [item for item in klvs(original[0]) if item.end - item.value != essence.end - essence.value]
    for _ in range(120):
        data = bytearray(original[0])
        item = rng.choice(items)
        data[rng.randrange(max(0, item.value - 20), max(item.value + 1, min(item.end, item.value + 600)))] ^= 1 << rng.randrange(8)
        stems[0].write_bytes(data)
        if run(CLI, *repair_args, output).returncode == 0:
            accepted += 1
            assert stems[0].read_bytes() == data
            if accepted == 1:
                first = output.read_bytes()
            assert output.read_bytes() == first
        output.unlink(missing_ok=True)
        assert not list(WORK.glob(".media-patch-*"))
    restore()
    print(f"PASS 120 damaged sound files, {accepted} accepted with the same picture result", flush=True)

    # Forged results: one bit anywhere, including the references to the sound files.
    ok(CLI, "apply", plan, output)
    assert output.read_bytes() == good
    bad, data = WORK / "l-bad.mxf", output.read_bytes()
    items = list(klvs(data))
    places = [data.index(package_ids(master)) + 5]
    places += [at.start() + 4 + rng.randrange(32) for at in re.finditer(bytes.fromhex("11010020"), data)]
    places += [rng.randrange(item.value - 16, item.end) for item in items for _ in range(3) if item.end > item.value]
    picture = max(items, key=lambda item: item.end - item.value)
    places += [rng.randrange(picture.value, picture.end) for _ in range(30)]

    def caught(number, at, bit):
        forged_data, path = bytearray(data), WORK / f"l-bad-{number}.mxf"
        forged_data[at] ^= 1 << bit
        path.write_bytes(forged_data)
        assert run(CLI, "verify", plan, path).returncode > 0 and run(CHECKS, "bytes", master, fix, path, 9, 14, 2).returncode > 0, at
        path.unlink()
    with ThreadPoolExecutor(6) as pool:
        list(pool.map(caught, range(len(places)), places, [rng.randrange(8) for _ in places]))
    for forged_data in (data[:-1], data + b"\0", master.read_bytes()):
        bad.write_bytes(forged_data)
        assert run(CLI, "verify", plan, bad).returncode > 0 and run(CHECKS, "bytes", master, fix, bad, 9, 14, 2).returncode > 0
    assert run(CHECKS, "bytes", master, fix, output, 9, 14, 2).returncode == 0
    assert run(CHECKS, "decode", master, fix, output, 9, 14, 2).returncode == 0
    print(f"PASS {len(places) + 3} forged OP-Atom outputs refused by the full check and by the byte check alone", flush=True)


def held(path, access, sharing):
    """Another Windows program that has a file open, and what it lets others do with it meanwhile."""
    import ctypes
    from ctypes import wintypes
    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.CreateFileW.restype, api.CreateFileW.argtypes = wintypes.HANDLE, [wintypes.LPCWSTR, *[wintypes.DWORD] * 2, ctypes.c_void_p, *[wintypes.DWORD] * 2, wintypes.HANDLE]
    api.CloseHandle.argtypes = [wintypes.HANDLE]
    handle = api.CreateFileW(str(path), access, sharing, None, 3, 0, None)
    assert handle != wintypes.HANDLE(-1).value, ctypes.WinError(ctypes.get_last_error())
    return contextlib.closing(types.SimpleNamespace(close=lambda: api.CloseHandle(handle)))


@contextlib.contextmanager
def locked_start(path):
    """Another Windows program that has locked the first bytes of a file."""
    import msvcrt
    with path.open("r+b") as file:
        msvcrt.locking(file.fileno(), msvcrt.LK_NBLCK, 4096)
        try:
            yield
        finally:
            file.seek(0)
            msvcrt.locking(file.fileno(), msvcrt.LK_UNLCK, 4096)


def busy():
    """Other programs use the folder of an OP-Atom master. They can't stop a repair, and a repair doesn't get in their way."""
    master, fix = bmx("b-base", "dnxhd", "1237", "25", (1, 1), (), "01:00:00:00", (), "avid")
    plan, data, problems = WORK / "b.json", fix.read_bytes(), []
    plan.write_bytes(ok(CLI, "plan", master, fix, 9, 14, 2))
    stem = sorted(WORK.glob("b-base-master_a*.mxf"))[1]
    other = WORK / "b-export.mxf"
    other.write_bytes(data)

    def attempt(name, why, *args, output=None):
        """Every case runs, so that one report shows them all."""
        result = run(CLI, *args)
        text = (result.stdout + result.stderr).decode().strip()
        good = why in text and result.returncode > 0 if why else result.returncode == 0
        print("PASS" if good else "FAIL", name + ":", (text.splitlines() or ["done"])[-1][:260] if why or not good else "done", flush=True)
        problems.extend([] if good else [name])

    if os.name == "nt":
        read, everything, share_all = 0x80000000, 0xC0010000, 7
        with held(other, read, 0):
            attempt("an unrelated export that nobody else may open", None, "plan", master, fix, 9, 14, 2)
        with held(other, everything, share_all):  # as another Hot/Splice holds the movie that it has just finished
            attempt("a movie that another repair has just finished", None, "plan", master, fix, 9, 14, 2)
        with locked_start(other):
            attempt("an unrelated file with locked bytes", None, "plan", master, fix, 9, 14, 2)
        for name, path in (("sound file", stem), ("master", master), ("fix", fix)):
            with held(path, read, 0):
                attempt(f"a {name} in use", f"{path.name} (in use by" if path == stem else f"{path.name} is in use by another program", "plan", master, fix, 9, 14, 2)
        with locked_start(stem):
            attempt("a sound file with locked bytes", f"{stem.name} (in use by another program)", "plan", master, fix, 9, 14, 2)
        with held(fix, read, 0):
            attempt("a check-donor with the fix in use", f"{fix.name} is in use by another program", "check-donor", master, fix)
        attempt("the same files once they are free", None, "plan", master, fix, 9, 14, 2)

    # The needed sound may be any file that can't be read, so all of them are named. Order in the folder doesn't matter.
    others = [WORK / f"{name}-export.mxf" for name in ("000", "zzz", *(f"b-more-{i:02}" for i in range(20)))]
    for path in others:
        path.write_bytes(data)
    if os.name == "nt":
        def unreadable(paths):
            stack = contextlib.ExitStack()
            for path in paths:
                stack.enter_context(held(path, read, 0))
            return stack
        user, why = {}, "(in use by another program)"
    else:
        @contextlib.contextmanager
        def unreadable(paths):
            for path in paths:
                path.chmod(0)
            try:
                yield
            finally:
                for path in paths:
                    path.chmod(0o644)
        user, why = {"user": 65534} if os.geteuid() == 0 else {}, "(couldn't be opened)"  # root can read everything

    def unread(name, paths, *named):
        with unreadable(paths):
            result = subprocess.run([str(a) for a in (CLI, "plan", master, fix, 9, 14, 2)], capture_output=True, **user)
        text = (result.stdout + result.stderr).decode(errors="replace").strip()
        good = result.returncode == 0 if not named else result.returncode > 0 and all(part in text for part in named)
        print("PASS" if good else "FAIL", name + ":", text.splitlines()[-1][:700] if named or not good else "done", flush=True)
        problems.extend([] if good else [name])
    unread("nothing unreadable", [])
    unread("unreadable files of other clips", others)
    unread("a sound file and two others unreadable", [others[0], stem, others[1]], *(f"{path.name} {why}" for path in (others[0], stem, others[1])))
    unread("both sound files and many others unreadable", [*others, *sorted(WORK.glob("b-base-master_a*.mxf"))],
           *(f"{path.name} {why}" for path in sorted(WORK.glob("b-base-master_a*.mxf"))), " more")
    for path in others:
        path.unlink()

    # Files come and go beside the master while it is read. Nobody may be kept from deleting or renaming one.
    stop, blocked, changed = threading.Event(), [], [0] * 6

    def churn(worker):
        for count in itertools.count():
            if stop.is_set():
                return
            path = WORK / f"b-{worker}-{count}.mxf"
            path.write_bytes(data[:300000])
            time.sleep(.001 * (count % 4))
            for step in (lambda: path.replace(moved), lambda: moved.unlink()):
                moved = path.with_name("m" + path.name)
                for _ in range(200):
                    try:
                        step()
                        break
                    except PermissionError as error:
                        blocked.append(str(error))
                        time.sleep(.005)
            changed[worker] += 1

    for name, commands in (("nobody else", 0), ("repairs in the same folder", 60)):
        stop.clear()
        blocked.clear()
        changed[:] = [0] * 6
        with ThreadPoolExecutor(6) as writers, ThreadPoolExecutor(3) as readers:
            jobs = [writers.submit(churn, i) for i in range(6)]
            try:
                results = list(readers.map(lambda _: run(CLI, "plan", master, fix, 9, 14, 2), range(commands)))
                time.sleep(0 if commands else 3)
            finally:
                stop.set()
            for job in jobs:
                job.result()
        failed = [(r.stdout + r.stderr).decode().strip().splitlines()[-1][:200] for r in results if r.returncode]
        good = not blocked and not failed
        print("PASS" if good else "FAIL", f"files changing beside {name}: {sum(changed)} moved and deleted, {len(blocked)} blocked, "
              f"{len(failed)} of {commands} commands failed", *sorted(set(failed))[:2], *blocked[:1], flush=True)
        problems.extend([] if good else ["files changing beside " + name])
    assert not problems, problems


def folder_link(link, folder):
    """A folder under a second name. Windows lets anyone make a junction, but not a symbolic link."""
    if os.name == "nt":
        import _winapi
        _winapi.CreateJunction(str(folder), str(link))
    else:
        link.symlink_to(folder, target_is_directory=True)


@contextlib.contextmanager
def paused(process):
    """Hold a running program still."""
    if os.name == "nt":
        import ctypes
        api, handle = ctypes.WinDLL("ntdll"), ctypes.c_void_p(int(process._handle))
        assert api.NtSuspendProcess(handle) == 0
        try:
            yield
        finally:
            assert api.NtResumeProcess(handle) == 0
        return
    process.send_signal(signal.SIGSTOP)
    deadline = time.monotonic() + 30
    while not subprocess.run(["ps", "-o", "state=", "-p", str(process.pid)], capture_output=True).stdout.strip().startswith((b"T", b"Z")):
        assert time.monotonic() < deadline
        time.sleep(.005)
    try:
        yield
    finally:
        process.send_signal(signal.SIGCONT)


def moved():
    """A folder is moved or replaced during a repair. The new file must not appear beside other files than the ones that were checked."""
    problems = []
    master, fix = bmx("v-atom", "dnxhd", "1237", "25", (1, 1), (), "01:00:00:00", (), "avid")
    stems = sorted(WORK.glob("v-atom-master_a*.mxf"))
    assert len(stems) == 2
    whole = bmx("v-op1a", "dnxhd", "1237", "25", (1,))[0]
    sound = wave("v-fix.wav", 1, "25", 4, seed=81)
    mov_master, mov_fix = ffmpeg("v-mov", "prores", "hq", sound=(2,), muxer="mov")

    def changed_stem(folder):
        with (folder / stems[1].name).open("r+b") as file:
            file.seek(60000)
            file.write(b"changed")

    def attempt(command, role, how, *, after=None, back=False, mxf=False):
        """Run one command and swap one of its folders after it has started to write."""
        name = f"{command}: {role} folder {how}" + (", then put back" if back else f", {after.__name__.replace('_', ' ')}" if after else ", same contents")
        for _ in range(40):
            place = WORK / "v"
            shutil.rmtree(place, ignore_errors=True)
            if command == "audio":
                readers = ([whole], sound)
            elif command == "splice-many" and not mxf:
                readers = ([mov_master], mov_fix)
            else:
                readers = ([master, *stems], fix)
            contents = {"master": readers[0], "fix": [readers[1]], "output": []}
            folders = {each: place / each for each in contents}

            def fill(folder, files):
                folder.mkdir(parents=True)
                for file in files:
                    shutil.copyfile(file, folder / file.name)

            for each, files in contents.items():
                linked_folder = how == "link pointed elsewhere" and each == role
                fill(place / f"{each}-real" if linked_folder else folders[each], files)
                if linked_folder:
                    folder_link(folders[each], place / f"{each}-real")
            a, b, output = folders["master"] / contents["master"][0].name, folders["fix"] / contents["fix"][0].name, folders["output"] / ("new.mov" if command == "splice-many" and not mxf else "new.mxf")
            recipe = place / "recipe.json"
            if command == "apply":
                recipe.write_bytes(ok(CLI, "plan", a, b, 9, 14, 2))
                args = ("apply", recipe, output)
            elif command == "splice-many":
                recipe.write_text(json.dumps([
                    {"kind": "picture", "donor": str(b), "first": first,
                     "end": end, "donor_first": source}
                    for first, end, source in [(3, 5, 0), (9, 12, 2)]
                ]))
                args = ("splice-many", a, recipe, output)
            else:
                args = ("audio", "-i", a, "-audio", b, "-map-a", "1.1=1.1", "-at-sample", 1000, output)
            process = subprocess.Popen([str(x) for x in (CLI, *args)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            deadline = time.monotonic() + 60
            while process.poll() is None and not any(entry.name.startswith(".media-patch-") for entry in os.scandir(folders["output"])):
                if time.monotonic() >= deadline:
                    process.kill()
                    process.communicate(timeout=10)
                    raise AssertionError((name, "timed out waiting for staging"))
            blocked = False
            if process.poll() is None:
                with paused(process):
                    late = output.exists()
                    if not late:
                        folder, old = folders[role], place / f"{role}-old"
                        if how == "link pointed elsewhere":
                            folder.rmdir() if os.name == "nt" else folder.unlink()
                            fill(place / f"{role}-new", contents[role])
                            if after:
                                after(place / f"{role}-new")
                            folder_link(folder, place / f"{role}-{'real' if back else 'new'}")
                        else:
                            try:
                                folder.rename(old)
                            except PermissionError:
                                blocked = True  # Windows protects the folder of an open file
                            if back and not blocked:
                                old.rename(folder)
                            elif not blocked:
                                fill(folder, contents[role])
                                if after:
                                    after(folder)
            else:
                late = True
            text = b"".join(process.communicate(timeout=120)).decode(errors="replace").strip()
            if not late:
                break
        else:
            raise AssertionError((name, "every repair finished before it could be stopped"))
        written = [path for path in place.rglob(output.name)]
        left = [path for path in place.rglob(".media-patch-*")]
        if blocked or back:
            good = process.returncode == 0 and written and not left
        else:
            good = process.returncode > 0 and "moved or replaced" in text and "layout" not in text and not written and not left
        print("PASS" if good else "FAIL", name + ":", "the system refused the move" if blocked else "", f"exit {process.returncode},",
              "a new file," if written else "no new file,", (text.splitlines() or [""])[0][:230], flush=True)
        problems.extend([] if good else [name])

    def missing_stem(folder):
        (folder / stems[1].name).unlink()

    for how in ("replaced", "link pointed elsewhere"):
        for after in (changed_stem, missing_stem):
            attempt("apply", "master", how, after=after)
            attempt("splice-many", "master", how, after=after, mxf=True)
        for command in ("apply", "splice-many", "audio"):
            attempt(command, "fix", how)
            attempt(command, "output", how)
            attempt(command, "master", how, back=True)
        attempt("audio", "master", how)
        attempt("splice-many", "master", how)
        attempt("splice-many", "master", how, mxf=True)
    shutil.rmtree(WORK / "v")
    assert not problems, problems


# Refusals ------------------------------------------------------------------------------------

def clear_transform(source, target, chosen=lambda unit, row: True):
    """Clear the color transform flag of the first macroblock in each chosen row of a DNxHR 444 file."""
    data, at, unit = bytearray(source.read_bytes()), 0, 0
    while (at := data.find(bytes.fromhex("0301"), at)) >= 0:
        start, at = at - 4, at + 2
        if start < 0 or data[start + 0x28:start + 0x2c] != struct.pack(">I", 1270):
            continue
        header, = struct.unpack_from(">I", data, start)
        rows, = struct.unpack_from(">H", data, start + 0x16c)
        for row, offset in enumerate(struct.unpack_from(f">{rows}I", data, start + 0x170)):
            if chosen(unit, row):
                assert data[start + header + offset + 1] & 0x10
                data[start + header + offset + 1] ^= 0x10
        unit += 1
    assert unit
    target.write_bytes(data)
    return target


def relabelled(source, target, width, chosen=lambda unit: True):
    """Write another width into the header of the chosen DNxHD pictures."""
    data = bytearray(source.read_bytes())
    essence = [item for item in klvs(bytes(data)) if item.key[12] == 0x15]
    for unit, item in enumerate(essence):
        assert data[item.value:item.value + 5] == bytes.fromhex("0000028001") or data[item.value:item.value + 5] == bytes.fromhex("0000028002")
        if chosen(unit):
            struct.pack_into(">H", data, item.value + 0x1A, width)
    assert essence
    target.write_bytes(data)
    return target


def display_width_labels():
    """Adobe Media Encoder labels a 960 x 720 picture 1280 wide. The compression ID says what is stored."""
    for cid, rate, shown in (("1258", "60000/1001", 1280), ("1259", "25", 1920)):
        plain, plain_fix = bmx("r-label", "dnxhd", cid, rate, (1,))
        master, fix = (relabelled(path, WORK / f"r-{shown}-{path.name}", shown) for path in (plain, plain_fix))
        assert packets(master) != packets(plain)
        repair(f"r-label-{shown}", master, fix)
        print("PASS refused a fix with the other label", cid, refused("", "plan", master, plain_fix, 3, 4, 0), flush=True)
        for name, change in (("another width", (shown - 16, lambda unit: True)), ("a mixture", (shown - shown // 4, lambda unit: unit == 5))):
            wrong = relabelled(master, WORK / "r-wrong.mxf", *change)
            print("PASS refused", name, cid, refused("MXF", "plan", wrong, fix, 3, 4, 0), flush=True)


def field_rows(source, target, rows, chosen=lambda unit, field: True, places=(0x18, 0x1D)):
    """Write another number of rows into the headers of the chosen interlaced DNxHD fields."""
    data = bytearray(source.read_bytes())
    essence = [item for item in klvs(bytes(data)) if item.key[12] == 0x15]
    for unit, item in enumerate(essence):
        for field in (0, 1):
            at = item.value + field * (item.end - item.value) // 2
            assert data[at:at + 4] == bytes.fromhex("00000280") and data[at + 5] == 2 + field
            for place in places if chosen(unit, field) else ():
                assert struct.unpack_from(">H", data, at + place)[0] == 540
                struct.pack_into(">H", data, at + place, rows)
    assert essence
    target.write_bytes(data)
    return target


def without_grid(source, target, chosen=lambda n: True):
    """Write an alignment grid (KAG) of zero, meaning not stated, into the chosen partitions."""
    data = bytearray(source.read_bytes())
    partitions = [k for k in klvs(bytes(data)) if k.key[:13] == bytes.fromhex("060e2b34020501010d01020101") and k.key[13] in (2, 3, 4)]
    assert len(partitions) > 1
    for n, item in enumerate(partitions):
        if chosen(n):
            struct.pack_into(">I", data, item.value + 4, 0)
    target.write_bytes(data)
    return target


def no_grid():
    """Omneon servers and others leave the grid at zero. ST 377-1 allows it, and says readers must not depend on the value."""
    for codec, profile, extra in (("prores", "422", ("--kag-size-512",)), ("prores", "hq", ("--part", "5")), ("dnxhd", "1235", ("--kag-size-512",))):
        plain, fix = bmx("r-grid", codec, profile, "25", (1, 1), extra)
        none, none_fix = (without_grid(path, WORK / f"r-zero-{path.name}") for path in (plain, fix))
        repair(f"r-grid-both-{profile}", none, none_fix)
        repair(f"r-grid-master-{profile}", none, fix)
        repair(f"r-grid-fix-{profile}", plain, none_fix)
        for part in (0, 1):
            repair(f"r-grid-only-{part}-{profile}", without_grid(plain, WORK / "r-one.mxf", lambda n: n == part), fix)


def footer_label():
    """Premiere Pro CS5 writes one container label with another registry version in the footer. That byte names no container."""
    master, fix = bmx("r-container", "prores", "422", "25", (1,))
    data = bytearray(master.read_bytes())
    footer = [k for k in klvs(bytes(data)) if k.key[:14] == bytes.fromhex("060e2b34020501010d0102010104")][-1]
    count, = struct.unpack_from(">I", data, footer.value + 80)
    places = [footer.value + 88 + 16 * i for i in range(count)]
    for at in places:
        data[at + 7] ^= 3
    changed = WORK / "r-footer.mxf"
    changed.write_bytes(data)
    repair("r-footer-label", changed, fix)
    data[places[0] + 14] ^= 0x40
    wrong = WORK / "r-wrong.mxf"
    wrong.write_bytes(data)
    print("PASS refused another container in the footer", refused("labels disagree", "plan", wrong, fix, 3, 4, 0), flush=True)


def empty_index_entries():
    """Sony cameras write an empty list of index entries beside a constant picture size, with the size an entry would have."""
    master, fix = bmx("r-entries", "dnxhd", "1235", "25", (1,), ("--kag-size-512",))
    for size in (0, 11, 15):
        data = bytearray(master.read_bytes())
        segments = [k for k in klvs(bytes(data)) if k.key[:15] == bytes.fromhex("060e2b34025301010d010201011001")]
        assert segments
        for item in segments[::-1]:
            space = next(k for k in klvs(bytes(data)) if k.start == item.end)
            assert space.key[8:13] == bytes.fromhex("0301021001") and space.end - space.start >= 60
            value = data[item.value:item.end] + struct.pack(">HHII", 0x3F0A, 8, 0, size)
            rest = space.end - item.start - 20 - len(value) - 20
            data[item.start:space.end] = (item.key + b"\x83" + len(value).to_bytes(3, "big") + value +
                                          space.key + b"\x83" + rest.to_bytes(3, "big") + bytes(rest))
        changed = WORK / f"r-entries-{size}.mxf"
        changed.write_bytes(data)
        assert len(data) == master.stat().st_size
        repair(f"r-empty-entries-{size}", changed, fix)


def frame_height_labels():
    """An Avid MXF writer from the BBC labels each field of a 1080i picture 1080 rows high. The compression ID says it has 540."""
    for cid, rate in (("1242", "25"), ("1241", "30000/1001"), ("1244", "25")):
        plain, plain_fix = bmx("r-rows", "dnxhd", cid, rate, (1,))
        master, fix = (field_rows(path, WORK / f"r-1080-{path.name}", 1080) for path in (plain, plain_fix))
        assert packets(master) != packets(plain)
        repair(f"r-rows-{cid}", master, fix)
        print("PASS refused a fix with the other label", cid, refused("", "plan", master, plain_fix, 3, 4, 0), flush=True)
        for name, change in (("another height", (1088,)), ("one field", (1080, lambda unit, field: field)),
                             ("one picture", (1080, lambda unit, field: unit == 5)), ("one of two places", (1080, lambda *_: True, (0x18,)))):
            wrong = field_rows(plain, WORK / "r-wrong.mxf", *change)
            print("PASS refused", name, cid, refused("MXF", "plan", wrong, plain_fix, 3, 4, 0), flush=True)
    plain, plain_fix = bmx("r-whole", "dnxhd", "1237", "25", (1,))
    data = bytearray(plain.read_bytes())
    for item in [item for item in klvs(bytes(data)) if item.key[12] == 0x15]:
        struct.pack_into(">H", data, item.value + 0x18, 540)
    wrong = WORK / "r-wrong.mxf"
    wrong.write_bytes(data)
    print("PASS refused half the rows in a progressive picture", refused("MXF", "plan", wrong, plain_fix, 3, 4, 0), flush=True)


def codec_messages():
    """A codec Hot/Splice doesn't support is named as the reason, even in a file whose structure also breaks a rule."""
    good, fix = bmx("r-codec", "dnxhd", "1237", "25", (1,))
    original = good.read_bytes()
    at = original.index(bytes.fromhex("0401020271")) - 8
    dnx, path = original[at:at + 16], WORK / "r-codec.mxf"
    pack = next(iter(klvs(original)))
    broken = lambda data: data[:pack.value + 8] + b"\1" + data[pack.value + 9:]  # the partition gives another place as its own
    damaged, other = "damaged, unfinished or inconsistent. Export it again.", "This MXF is not supported. The picture is not DNxHD, DNxHR, ProRes, XDCAM MPEG-2, D-10/IMX, AVC-Intra or JPEG 2000."
    standard = "This MXF is not supported. This MPEG-2 profile can't be repaired."
    d10_mismatch = "D-10 picture coding and element key disagree."
    for name, coding, change, why in (
            ("D-10 coding on a DNx element", "060e2b34040101010401020201020101", bytes, d10_mismatch),
            ("D-10 coding in a broken file", "060e2b34040101010401020201020101", broken, damaged),
            ("unqualified MPEG-2 label", "060e2b34040101010401020201020107", bytes, standard),
            ("unqualified MPEG-2 label in a broken file", "060e2b34040101010401020201020107", broken, standard),
            ("MPEG-4", "060e2b34040101030401020201200000", bytes, other),
            ("MPEG-4 in a broken file", "060e2b34040101030401020201200000", broken, other),
            ("Avid's ProRes label in a broken file", "060e2b34040101010e04020102110400", broken, "This MXF is not supported. Avid's own form of ProRes MXF"),
            ("Avid's ProRes label", "060e2b34040101010e04020102110400", bytes, "This MXF is not supported. Avid's own form of ProRes MXF"),
            ("DNxHD in a broken file", dnx.hex(), broken, damaged)):
        path.write_bytes(change(original.replace(dnx, bytes.fromhex(coding))))
        # Inspect still lists the parts of a sound file in another codec.
        for command in (("plan", path, fix, 3, 4, 0), *([("inspect", path)] if change is broken else [])):
            text = refused(why, *command)
            assert ("damaged" in text) == (why in (damaged, d10_mismatch)), text
            print("PASS refused", command[0], name, text, flush=True)


def refusals():
    display_width_labels()
    frame_height_labels()
    no_grid()
    footer_label()
    empty_index_entries()
    codec_messages()
    output = WORK / "refused.mxf"
    master, fix = bmx("r-base", "prores", "hq", "25", (1, 1), ("--kag-size-512",))
    hd, hd_fix = bmx("r-hd", "dnxhd", "1238", "25", (1, 1))
    def pair(why, a, b, *extra):
        print("PASS refused:", refused(why, "-i", a, "-patch", b, *(extra or ("-at", 3)), output, output=output), flush=True)
    pair("Set the codec to", hd, bmx("r-cid", "dnxhd", "1237", "25", (1, 1))[1])
    pair("Set the codec to", master, bmx("r-lt", "prores", "lt", "25", (1, 1), ("--kag-size-512",))[1])
    pair("Set the frame rate to", master, bmx("r-24", "prores", "hq", "24", (1, 1), ("--kag-size-512",))[1])
    pair("Set the codec to", master, hd_fix)
    movie = WORK / "fix.mov"
    ok("ffmpeg", "-nostdin", "-v", "error", "-i", fix, "-map", "0:v", "-c", "copy", movie)
    pair("Set the file format to MXF OP1a", master, movie)
    pair("Set the file format to QuickTime MOV", movie, fix, "-at", 0)
    pair("descriptor property", hd, ffmpeg("r-writer", "dnxhd", "1238", "25", (1, 1))[1])
    pair("runs past the end", master, fix, "-at", 20)
    pair("", ffmpeg("r-rgb", "dnxhr", "444", "24")[0], ffmpeg("r-act", "dnxhr", "444a", "24")[1])
    # RGB and YCbCr 4:4:4 can carry the same labels. Only the macroblock flags differ.
    ycc, ycc_fix = ffmpeg("r-ycc", "dnxhr", "444a", "24")
    rgb, rgb_fix = (clear_transform(path, WORK / f"r-as-{path.name}") for path in (ycc, ycc_fix))
    repair("r-rgb-model", rgb, rgb_fix)
    pair("Your master: YCbCr 4:4:4.\nYour fix: RGB 4:4:4.", ycc, rgb_fix)
    pair("Your master: RGB 4:4:4.\nYour fix: YCbCr 4:4:4.", rgb, ycc_fix)
    pair("disagrees with its descriptor or the first picture", clear_transform(ycc, WORK / "r-mixed.mxf", lambda unit, row: unit == 5), ycc_fix)
    pair("row 30. The pictures must all be RGB", ycc, clear_transform(ycc_fix, WORK / "r-odd.mxf", lambda unit, row: row == 30))
    pair("", bmx("r-full", "dnxhd", "1253", "25")[0], bmx("r-thin", "dnxhd", "1259", "25")[1])
    pair("", WORK / "r-thin-master.mxf", bmx("r-tall", "dnxhd", "1237", "25")[1])
    # This CID 1259 thin raster is proven only in MXF. It stays refused in QuickTime.
    source, options = picture_input("dnxhd", "1259", "25", False)
    ok("ffmpeg", "-nostdin", "-v", "error", *source, "-frames:v", MASTER, *options, WORK / "m-thin.mov")
    shutil.copyfile(WORK / "m-thin.mov", WORK / "m-thin-fix.mov")
    pair("narrower picture", WORK / "m-thin.mov", WORK / "m-thin-fix.mov", "-at", 0)
    # ProRes under an OP-Atom label: no known writer makes one.
    relabelled = []
    for path in (master, fix):
        data = bytearray(path.read_bytes())
        for item in klvs(bytes(data)):
            if item.key[8:13] == bytes.fromhex("0d01020101") and item.key[13] in (2, 3, 4) and item.key[5] == 5:
                pattern = bytes(data[item.value + 64:item.value + 80])
                data = data.replace(pattern, pattern[:12] + bytes.fromhex("10000000"))
                break
        relabelled.append(WORK / f"atom-{path.name}")
        relabelled[-1].write_bytes(data)
    pair("", *relabelled)
    # A stored peak envelope would be wrong after a sound repair. A picture repair keeps it.
    peaked = [enveloped(path) for path in (master, fix)]
    donor = wave("r-peak.wav", 1, "25", 2)
    print("PASS refused:", refused("peak level envelope", "audio", "-i", peaked[0], "-audio", donor, "-map-a", "1.1=1.1", "-at-sample", 0, output, output=output))
    repair("r-peak-nobmx", *peaked)
    single, single_fix = bmx("r-single", "dnxhd", "1238", "25", (1,), ("--single-pass",))
    pair("open or incomplete partition", single, single_fix)
    data = master.read_bytes()
    for name, damaged, why in (("cut", data[:len(data) * 2 // 3], ""), ("tail", data + b"\0" * 64, ""), ("nofoot", data[:-20], "")):
        path = WORK / f"{name}.mxf"
        path.write_bytes(damaged)
        pair(why, path, fix)
    refused("", "audio", "-i", master, "-audio", wave("r16.wav", 1, "25", 2, bits=16), "-map-a", "1.1=1.1", "-at-sample", 0, output, output=output)
    refused("", "audio", "-i", master, "-audio", wave("r.wav", 1, "25", 2), "-map-a", "3.1=1.1", "-at-sample", 0, output, output=output)
    refused("", "audio", "-i", master, "-audio", wave("r.wav", 1, "25", 2), "-map-a", "1.1=1.1", "-at-sample", 45000, output, output=output)
    print("PASS refusals")


# Fix lists -----------------------------------------------------------------------------------

PICTURE = bytes.fromhex("0d01030115")


def picture_values(path):
    """Every stored picture, in order. A clip of equal pictures is cut into its frames."""
    data = path.read_bytes()
    values = [data[item.value:item.end] for item in klvs(data) if item.key[8:13] == PICTURE or item.key[8:13] == bytes.fromhex("0e04030115")]
    if len(values) > 1:
        return values
    count = int(json.loads(ok("ffprobe", "-v", "error", "-select_streams", "v", "-show_streams", "-of", "json", path))["streams"][0]["duration_ts"])
    assert len(values[0]) % count == 0
    step = len(values[0]) // count
    return [values[0][i * step:][:step] for i in range(count)]


def check_list(name, master, edits, full=True):
    """Run a fix list through every route and compare the result with one built here from the files alone."""
    fixes, plan, output = WORK / f"{name}-fixes.json", WORK / f"{name}-many.json", WORK / f"{name}-output.mxf"
    before, pictures = packets(master), picture_values(master)
    expected = list(pictures)
    sounded = WORK / f"{name}-sounded.mxf"
    shutil.copyfile(master, sounded)
    for edit in edits:
        if edit["kind"] == "picture":
            source, length = picture_values(edit["donor"]), edit["end"] - edit["first"]
            expected[edit["first"]:edit["end"]] = source[edit["donor_first"]:][:length]
            continue
        target, source = edit["map"].split("=")
        (track, channel), (_, donor_channel) = ([int(n) - 1 for n in end.split(".")] for end in (target, source))
        width, channels, donor_channels = edit["layout"]
        words = wave_data(edit["donor"])[edit["donor_first"] * width * donor_channels:]
        sounded.write_bytes(patched(sounded, width, channels, track, [(channel, donor_channel)], edit["at_sample"], words, donor_channels, edit["samples"]))
    fixes.write_text(json.dumps([{key: str(value) if key == "donor" else value for key, value in edit.items() if key != "layout"} for edit in edits]))
    preview = json.loads(ok(CLI, "--json", "splice-many", "--dry-run", master, fixes, output))["result"]
    assert not output.exists() and preview["dry_run"]
    ok(CLI, "splice-many", *(["--full-decode"] if full else []), master, fixes, output)
    made = output.read_bytes()
    assert preview["output_bytes"] == len(made)
    assert picture_values(output) == expected, name
    spans = lambda path: [[path.read_bytes()[a:b] for a, b in track] for track in sound_values(path.read_bytes())]
    assert spans(output) == spans(sounded), name
    strip = lambda path: [item for item in outside_pictures(path) if item[0][8:13] != bytes.fromhex("0d01030116")]
    assert strip(output) == strip(master), name
    after = packets(output)
    video, sounds = picture_stream(master), packets(sounded)
    assert before.keys() == after.keys()
    for stream in before:
        if stream != video:
            assert after[stream] == sounds[stream], (name, stream)
    assert [p[:2] for p in after[video]] == [p[:2] for p in before[video]]
    if BMX:
        a, b = analysed(master), analysed(output)
        assert [x[:2] for x in a] == [y[:2] for y in b], (name, a, b)
    output.unlink()
    plan.write_bytes(ok(CLI, "plan-many", master, fixes))
    ok(CLI, "apply", plan, output)
    assert output.read_bytes() == made
    result = json.loads(ok(CLI, "--json", "verify", plan, output))["result"]
    assert result["mxf_retained_bytes_verified"] and result["media_verified"] and "mov_metadata_verified" not in result, result
    sounded.unlink()
    print("PASS", name, f"{len(edits)} fixes", f"length {len(made) - master.stat().st_size:+d}", flush=True)
    return plan, output


def picture_fix(donor, first, end, donor_first):
    return {"kind": "picture", "donor": donor, "first": first, "end": end, "donor_first": donor_first}


def sound_fix(donor, at, samples, mapping, layout, donor_first=0):
    return {"kind": "audio", "donor": donor, "at_sample": at, "donor_first": donor_first, "samples": samples, "map": mapping, "layout": layout}


def many():
    mono, pair = wave("m-mono.wav", 1, "25", 4, seed=71), wave("m-pair.wav", 2, "25", 4, seed=72)
    caught = 0
    for name, make, args, width in (
            ("m-prores-kag", bmx, ("prores", "hq", "25", (1, 1), ("--part", "5", "--kag-size-512", "--body-part"), "01:00:00:00", (("anc", 512),)), 1),
            ("m-hd", bmx, ("dnxhd", "1237", "30000/1001", (1, 1), ("--part", "5", "--repeat-index")), 1),
            ("m-ffmpeg", ffmpeg, ("prores", "422", "25", (2, 2)), 2)):
        master, fix = make(name, *args)
        # The master's own pictures in another order: sizes trade places, so the total can stay the same while everything between moves.
        twin = WORK / f"{name}-twin.mxf"
        shutil.copyfile(master, twin)
        plan, output = check_list(name, master, [
            picture_fix(fix, 9, 12, 2), picture_fix(fix, 0, 2, 0), picture_fix(fix, 12, 13, 6), picture_fix(twin, 23, 24, 3),
            # Two that touch, one on another track and channel over the same time, all across several stored sound items.
            sound_fix(mono, 10001, 3000, "1.1=1.1", (3, width, 1)), sound_fix(mono, 13001, 500, "1.1=1.1", (3, width, 1), 9),
            sound_fix(pair, 11000, 5000, f"2.{width}=1.2", (3, width, 2), 100), sound_fix(mono, 0, 1, "2.1=1.1", (3, width, 1))])
        good = output.read_bytes()
        items = list(klvs(good))
        rng, bad = random.Random(17), WORK / f"{name}-bad.mxf"
        chosen = [item for item in items if item.key[8:13] in (PICTURE, bytes.fromhex("0d01030116"))]
        places = [rng.randrange(item.value, item.end) for item in rng.sample(chosen, 24)]
        places += [rng.randrange(item.value - 20, item.end) for item in rng.sample(items[1:], 24) if item.end > item.value]
        for at in places:
            data = bytearray(good)
            data[at] ^= 1 << rng.randrange(8)
            bad.write_bytes(data)
            assert run(CLI, "verify", plan, bad).returncode > 0, (name, at)
            caught += 1
        for path in (output, bad):
            path.unlink()
        _, output = check_list(f"{name}-trade", master, [picture_fix(twin, 4, 5, 15), picture_fix(twin, 15, 16, 4)])
        assert output.stat().st_size == master.stat().st_size
        output.unlink()
        # Every picture stays where it was, and only the sound after the last one moves.
        _, output = check_list(f"{name}-tail", master, [picture_fix(fix, 23, 24, 6), sound_fix(mono, 0, 9, "1.1=1.1", (3, width, 1))])
        output.unlink()
        last = sum(b - a for a, b in sound_values(master.read_bytes())[1]) // (3 * width)
        _, output = check_list(f"{name}-sound", master, [sound_fix(mono, 0, 7680, "1.1=1.1", (3, width, 1)), sound_fix(mono, last - 6080, 6080, "2.1=1.1", (3, width, 1))])
        assert output.stat().st_size == master.stat().st_size
        output.unlink()
    print(f"PASS {caught} forged fix-list outputs refused")
    # Sound beside an OP-Atom picture stays as it is and has to be there.
    master, fix = bmx("m-atom", "dnxhd", "1237", "25", (1, 1), (), "01:00:00:00", (), "avid")
    stems = sorted(WORK.glob("m-atom-master_a*.mxf"))
    kept = [stem.read_bytes() for stem in stems]
    plan, output = check_list("m-atom", master, [picture_fix(fix, 3, 5, 0), picture_fix(fix, 20, 24, 4)])
    files = json.loads(plan.read_bytes())["linked_files"]
    assert [(f["name"], f["sha256"]) for f in files] == [(stem.name, hashlib.sha256(data).hexdigest()) for stem, data in zip(stems, kept)], files
    output.unlink()
    assert [stem.read_bytes() for stem in stems] == kept
    changed = bytearray(kept[1])
    changed[-5000] ^= 1
    stems[1].write_bytes(changed)
    refused("", "apply", plan, output, output=output)
    stems[1].unlink()
    refused("missing", "plan-many", master, WORK / "m-atom-fixes.json", output=output)
    print("PASS linked sound is listed, checked and unchanged")
    fixes = WORK / "m-refused.json"
    master, fix = WORK / "m-prores-kag-master.mxf", WORK / "m-prores-kag-fix.mxf"

    def listed(why, *edits):
        fixes.write_text(json.dumps([{key: str(value) if key == "donor" else value for key, value in edit.items() if key != "layout"} for edit in edits]))
        print("PASS refused:", refused(why, "splice-many", master, fixes, output, output=output), flush=True)

    listed("Picture fixes overlap", picture_fix(fix, 3, 5, 0), picture_fix(fix, 4, 6, 0))
    listed("Audio fixes overlap", sound_fix(mono, 0, 100, "1.1=1.1", None), sound_fix(mono, 99, 5, "1.1=1.1", None))
    listed("Fix 2", picture_fix(fix, 3, 5, 0), picture_fix(WORK / "m-hd-fix.mxf", 6, 7, 0))
    listed("Fix 2", picture_fix(fix, 3, 5, 0), picture_fix(fix, 20, 25, 0))
    listed("Fix 1", sound_fix(mono, 46079, 2, "1.1=1.1", None), picture_fix(fix, 3, 5, 0))
    master = enveloped(master)
    listed("peak level envelope", picture_fix(enveloped(fix), 3, 5, 0), sound_fix(mono, 0, 100, "1.1=1.1", None))


def enveloped(path):
    """A copy that claims to store a peak envelope. A sound repair would make a real one wrong. A picture repair keeps it."""
    data = bytearray(path.read_bytes())
    for item in klvs(bytes(data)):
        if item.key[8:14] == bytes.fromhex("0d0102010105"):  # the primer
            at = data.index(bytes.fromhex("3d09"), item.value, item.end)
            data[at:at + 18] = bytes.fromhex("3d29060e2b34010101080402030105000000")
        if item.key[4:7] == b"\x02\x53\x01" and item.key[14] == 0x48:
            at = data.index(bytes.fromhex("3d090004"), item.value, item.end)
            data[at:at + 2] = bytes.fromhex("3d29")
    target = WORK / f"peak-{path.name}"
    target.write_bytes(data)
    return target


# Forged outputs ------------------------------------------------------------------------------

def forged():
    caught = 0
    for name, make, args in (("x-prores", bmx, ("prores", "hq", "25", (1, 1), ("--part", "5", "--kag-size-512", "--body-part"), "01:00:00:00", (("anc", 512),))),
                             ("x-hd", bmx, ("dnxhd", "1237", "25", (1, 1), ("--part", "5", "--repeat-index")))):
        master, fix = make(name, *args)
        output, plan, bad = WORK / f"{name}-good.mxf", WORK / f"{name}.json", WORK / f"{name}-bad.mxf"
        plan.write_bytes(ok(CLI, "plan", master, fix, 9, 14, 2))
        ok(CLI, "apply", plan, output)
        good = output.read_bytes()
        items = list(klvs(good))
        find = lambda test: [item for item in items if test(item.key)]
        pictures = find(lambda k: k[8:13] == bytes.fromhex("0d01030115"))
        sounds, ancillary = find(lambda k: k[8:13] == bytes.fromhex("0d01030116")), find(lambda k: k[8:13] == bytes.fromhex("0d01030117"))
        packs = find(lambda k: k[8:13] == bytes.fromhex("0d01020101") and k[13] in (2, 3, 4) and k[5] == 5)
        index, rip = find(lambda k: k[8:14] == bytes.fromhex("0d0102010110")), find(lambda k: k[8:14] == bytes.fromhex("0d0102010111"))
        fills = find(lambda k: k[8:12] == bytes.fromhex("03010210"))
        def flip(at):
            return lambda d: d.__setitem__(at, d[at] ^ 1)
        faults = {"kept picture": flip(pictures[2].value + 5000), "replaced picture": flip(pictures[10].value + 5000),
                  "sound": flip(sounds[5].value + 9), "partition this": flip(packs[2].value + 15), "partition previous": flip(packs[2].value + 23),
                  "partition footer": flip(packs[1].value + 31), "body offset": flip(packs[-2].value + 59), "body sid": flip(packs[2].value + 63),
                  "index entry": flip(index[-1].end - 9), "rip": flip(rip[0].value + 11), "rip sid": flip(rip[0].value + 3),
                  "metadata": flip(items[8].value + 40), "fill": flip(fills[len(fills) // 2].end - 1), "picture key": flip(pictures[4].value - 6)}
        if ancillary:
            faults["ancillary"] = flip(ancillary[3].value + 7)
        def swap(d):
            a, b = pictures[3], pictures[4]
            if a.end - a.value == b.end - b.value:
                d[a.value:a.end], d[b.value:b.end] = d[b.value:b.end], d[a.value:a.end]
            else:
                d[a.value + 99] ^= 1
        faults["swapped pictures"] = swap
        faults["old picture kept"] = lambda d: d.__setitem__(slice(pictures[9].value + 200, pictures[9].value + 300), master.read_bytes()[1000000:1000100])
        faults["cut"] = lambda d: d.__delitem__(slice(len(d) - 1, len(d)))
        faults["grown"] = lambda d: d.extend(b"\0")
        for fault, change in faults.items():
            data = bytearray(good)
            change(data)
            bad.write_bytes(data)
            assert bytes(data) != good, fault
            result = run(CLI, "verify", plan, bad)
            alone = run(CHECKS, "bytes", master, fix, bad, 9, 14, 2)
            assert result.returncode > 0 and alone.returncode > 0, (name, fault, result.returncode, alone.returncode)
            caught += 1
        assert run(CHECKS, "bytes", master, fix, output, 9, 14, 2).returncode == 0
        assert run(CHECKS, "decode", master, fix, output, 9, 14, 2).returncode == 0
        print("PASS", name, flush=True)
    print(f"{caught} forged outputs refused by the full check and by the byte check alone")


def damaged(seed, count=60):
    """Damage structure in the inputs. A repair is refused, or its output still equals the independent result."""
    rng = random.Random(seed)
    layouts = [("d-prores", ("prores", "hq", "25", (1, 1), ("--part", "5", "--kag-size-512", "--body-part"))),
               ("d-hd", ("dnxhd", "1237", "25", (1, 1), ("--repeat-index",)))]
    name, args = layouts[seed % 2]
    master, fix = bmx(name, *args)
    original = master.read_bytes()
    items = [item for item in klvs(original) if item.key[12] != 0x15]
    accepted = 0
    for number in range(count):
        data = bytearray(original)
        for _ in range(rng.choice((1, 1, 1, 2, 4))):
            item = rng.choice(items)
            header = rng.random() < .3
            at = rng.randrange(item.value - 20, item.value) if header and item.value >= 20 else rng.randrange(item.value, max(item.value + 1, min(item.end, item.value + 600)))
            at = min(at, len(data) - 1)
            data[at] = rng.choice((0, 1, 0x7F, 0x80, 0xFF, data[at] ^ (1 << rng.randrange(8))))
        path = WORK / f"{name}-{number}.mxf"
        path.write_bytes(data)
        output = WORK / "damaged-output.mxf"
        result = run(CLI, "-i", path, "-patch", fix, "-at", 9, output)
        run(CLI, "inspect", path)
        if result.returncode == 0:
            accepted += 1
            before, after = klvs(bytes(data)), klvs(output.read_bytes())
            assert outside_pictures(path) == outside_pictures(output), number
            a = [data[i.value:i.end] for i in before if i.key[12] == 0x15 and i.key[8:12] == b"\x0d\x01\x03\x01"]
            b_data = output.read_bytes()
            b = [b_data[i.value:i.end] for i in after if i.key[12] == 0x15 and i.key[8:12] == b"\x0d\x01\x03\x01"]
            f_data = fix.read_bytes()
            f = [f_data[i.value:i.end] for i in klvs(f_data) if i.key[12] == 0x15 and i.key[8:12] == b"\x0d\x01\x03\x01"]
            a[9:9 + len(f)] = f
            assert [bytes(x) for x in a] == b, (seed, number)
        output.unlink(missing_ok=True)
        path.unlink()
        assert not list(WORK.glob(".media-patch-*"))
    print(f"{count} damaged masters, {accepted} accepted with the exact expected result (seed {seed})")


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    if GROUP.startswith("damaged-"):
        return damaged(int(GROUP.rpartition("-")[2]))
    if GROUP.startswith("resolve:"):
        return resolve(GROUP.partition(":")[2])
    if GROUP in LAYOUTS:
        results = [attempt(*layout) for layout in LAYOUTS[GROUP]]
        print(f"{sum(results)} of {len(results)} layouts passed in {GROUP}")
        sys.exit(0 if all(results) else 1)
    {"sound": sound, "real": real, "atom": atom, "linked": linked, "busy": busy, "moved": moved, "refusals": refusals, "forged": forged, "many": many, "commands": commands}[GROUP]()


if __name__ == "__main__":
    main()
