# SPDX-License-Identifier: GPL-3.0-only
"""Regression controls for default MOV edits and destination publication."""
import json
import os
from pathlib import Path
import shlex
import struct
import subprocess
import sys

binary, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:4])
assert sys.argv[4:] in ([], ["--native-only"])
native_only = "--native-only" in sys.argv[4:]
work.mkdir()

def run(*args, **kwargs):
    command = list(map(str, args))
    if args[0] == binary:
        command.insert(1, "--verbose")
    return subprocess.run(command, capture_output=True, timeout=120, **kwargs)

def check(*args, **kwargs):
    result = run(*args, **kwargs)
    assert result.returncode == 0, (args, result.stderr.decode())
    return result.stdout

def boxes(data, first=0, end=None):
    end = len(data) if end is None else end
    while first < end:
        size, tag = struct.unpack_from(">I4s", data, first)
        header = 8
        if size == 1:
            size, = struct.unpack_from(">Q", data, first + 8)
            header = 16
        assert header <= size <= end - first, (first, size, tag)
        yield tag, first, first + header, first + size
        first += size

def children(data, box):
    return boxes(data, box[2], box[3])

def edits(data):
    moov = next(box for box in boxes(data) if box[0] == b"moov")
    return [data[s:e] for track in children(data, moov) if track[0] == b"trak"
            for kind, s, _, e in children(data, track) if kind == b"edts"]

def atom(kind, data):
    return struct.pack(">I4s", len(data) + 8, kind) + data

def map_moov(data, transform_track):
    moov = next(box for box in boxes(data) if box[0] == b"moov")
    assert moov[3] == len(data)
    children_bytes = [
        transform_track(data, box) if box[0] == b"trak" else data[box[1]:box[3]]
        for box in children(data, moov)]
    return data[:moov[1]] + atom(b"moov", b"".join(children_bytes))

def version_one(data, track):
    result = []
    for kind, first, payload, end in children(data, track):
        if kind == b"edts":
            edit, = boxes(data, payload, end)
            version, count, duration, start, rate = struct.unpack_from(">IIIiI", data, edit[2])
            assert (version, count, start, rate) == (0, 1, 0, 65536)
            entry = struct.pack(">IIQqI", 1 << 24, count, duration, start, rate)
            result.append(atom(b"edts", atom(b"elst", entry)))
        else:
            result.append(data[first:end])
    return atom(b"trak", b"".join(result))

def remux(target, extra=(), source="master.mov"):
    check("ffmpeg", "-nostdin", "-v", "error", "-i", fixtures / source,
          "-map", "0:v", "-map", "0:a", "-c", "copy", "-timecode", "01:00:00:00",
          *extra, target)

def plan(master, donor=None):
    return check(binary, "plan", master, donor or fixtures / "donor.mov", 72, 96, 0)

def hashes(movie):
    output = check("ffmpeg", "-nostdin", "-v", "error", "-i", movie, "-map", "0:v",
                   "-pix_fmt", "yuv422p10le", "-f", "framehash", "-")
    return [line.rsplit(b",", 1)[-1].strip() for line in output.splitlines()
            if line and not line.startswith(b"#")]

def packet_timing(movie):
    output = check("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_packets",
                   "-show_entries", "packet=pts,dts,duration", "-of", "json", movie)
    return json.loads(output)["packets"]

failures = []
def test(label, action):
    try:
        action()
    except AssertionError as exc:
        failures.append(label)
        print("FAIL", label, str(exc))
    else:
        print("PASS", label)

def default_edits():
    expected = hashes(fixtures / "master.mov")
    expected[72:96] = hashes(fixtures / "donor.mov")
    donor = work / "default-donor.mov"
    remux(donor, source="donor.mov")
    for name, extra in (("default", ()), ("faststart", ("-movflags", "+faststart"))):
        source, output = work / f"{name}.mov", work / f"{name}-out.mov"
        remux(source, extra)
        original = source.read_bytes()
        assert len(edits(original)) == 3
        p = work / f"{name}.json"
        p.write_bytes(plan(source, donor))
        check(binary, "apply", p, output)
        check(binary, "verify", p, output)
        top_level=[atom[0] for atom in boxes(output.read_bytes())]
        assert (top_level.index(b"moov")<top_level.index(b"mdat")) == (name=="faststart")
        assert edits(output.read_bytes()) == edits(original)
        assert packet_timing(source) == packet_timing(output)
        assert hashes(output) == expected
    source = work / "default.mov"
    original = source.read_bytes()
    source_v1, output_v1 = work / "edits-v1.mov", work / "edits-v1-out.mov"
    v1 = map_moov(original, version_one)
    source_v1.write_bytes(v1)
    v1_plan = work / "edits-v1.json"
    v1_plan.write_bytes(plan(source_v1, donor))
    check(binary, "apply", v1_plan, output_v1)
    assert edits(output_v1.read_bytes()) == edits(v1)
    assert packet_timing(source_v1) == packet_timing(output_v1)
    assert hashes(output_v1) == expected
    edit = original.index(b"elst") + 4
    for label, offset, value in (("flags", 0, 1), ("count", 4, 2),
                                 ("duration", 8, 1), ("media-time", 12, 1),
                                 ("empty-edit", 12, 0xffffffff), ("rate", 16, 2 << 16)):
        corrupt = work / f"nonidentity-{label}.mov"
        data = bytearray(original)
        struct.pack_into(">I", data, edit + offset, value)
        corrupt.write_bytes(data)
        result = run(binary, "inspect", corrupt)
        assert result.returncode and b"edit list" in result.stderr, result.stderr

def padding():
    original = (fixtures / "master.mov").read_bytes()
    padded = work / "padding.mov"
    with padded.open("wb") as out:
        out.write(original)
        out.write(struct.pack(">I4s", 20, b"free") + b"padding-data")
        out.write(struct.pack(">I4sQ", 1, b"wide", 48) + bytes(32))
        out.write(struct.pack(">I4s", 0, b"free") + b"padding to EOF")
    p = work / "padding.json"
    p.write_bytes(plan(padded))
    output = work / "padding-out.mov"
    check(binary, "apply", p, output)
    check(binary, "verify", p, output)
    overrun = work / "padding-overrun.mov"
    overrun.write_bytes(original + struct.pack(">I4sQ", 1, b"wide", 256))
    result = run(binary, "inspect", overrun)
    assert result.returncode and b"invalid top-level atom extent" in result.stderr

def descriptions():
    for source, target in (("master.mov", "square-master.mov"), ("donor.mov", "square-donor.mov")):
        data = bytearray((fixtures / source).read_bytes())
        square = data.rindex(b"pasp") + 4
        assert data[square:square+8] == struct.pack(">II", 1, 1)
        struct.pack_into(">II", data, square, 4, 4)
        (work / target).write_bytes(data)
    square_master = work / "square-master.mov"
    p = work / "square.json"
    p.write_bytes(plan(square_master, work / "square-donor.mov"))
    output = work / "square-out.mov"
    check(binary, "apply", p, output)
    assert packet_timing(square_master) == packet_timing(output)
    assert struct.pack(">4sII", b"pasp", 4, 4) in output.read_bytes()
    original = square_master.read_bytes()
    for tag, replacement, expected in (
        (b"pasp", struct.pack(">II", 4, 0), b"invalid pasp pixel aspect"),
        (b"fiel", bytes([2, 1]), b"ProRes field order or chroma differs"),
        (b"colr", b"prof", b"unsupported color atom"),
    ):
        corrupt = work / f"description-{tag.decode()}.mov"
        offset = original.rindex(tag) + 4
        corrupt.write_bytes(original[:offset] + replacement + original[offset+len(replacement):])
        result = run(binary, "inspect", corrupt)
        assert result.returncode and expected in result.stderr, result.stderr

def udta_terminator():
    data = bytearray((fixtures / "master.mov").read_bytes())
    moov = next(box for box in boxes(data) if box[0] == b"moov")
    udta = next(box for box in children(data, moov) if box[0] == b"udta")
    assert moov[3] == udta[3] == len(data)
    for _, start, _, finish in (moov, udta):
        struct.pack_into(">I", data, start, finish - start + 4)
    data.extend(bytes(4))
    source, output = work / "terminated.mov", work / "terminated-out.mov"
    source.write_bytes(data)
    p = work / "terminated.json"
    p.write_bytes(plan(source))
    check(binary, "apply", p, output)
    assert output.read_bytes().endswith(bytes(4))
    check(binary, "verify", p, output)

p = work / "milestone.json"
p.write_bytes(plan(fixtures / "master.mov"))
shim = work / "faults.dylib"
if not native_only:
    flags = shlex.split(check("pkg-config", "--cflags", "--libs", "libavcodec", "libavutil").decode())
    check("cc", "-Wall", "-Wextra", "-dynamiclib", Path(__file__).with_name("faults.c"), "-o", shim, *flags)

def mode():
    for mask, expected in ((0o022, 0o644), (0o027, 0o640), (0o077, 0o600)):
        output = work / f"mode-{mask:03o}.mov"
        check(binary, "apply", p, output, umask=mask)
        assert output.stat().st_mode & 0o777 == expected, oct(output.stat().st_mode)

def fault(name, expected, succeeds=False, fallback=False):
    output = work / f"{name}.mov"
    env = dict(os.environ, DYLD_INSERT_LIBRARIES=str(shim), PATCH_TEST_FAULT=name)
    result = run(binary, "apply", p, output, env=env)
    assert (result.returncode == 0) == succeeds and expected in result.stderr, (
        result.returncode, result.stderr)
    assert output.exists() == succeeds
    assert (b"test: fsync candidate" in result.stderr) == fallback, result.stderr
    if name in ("rename-unsupported", "no-space"):
        assert b"test: candidate write" not in result.stderr
    assert not list(work.glob(".media-patch-*.tmp"))
    assert not list(work.glob(".media-patch-stage-*"))
    assert not list(work.glob(".media-patch-probe-*"))

test("default and faststart identity edits, version 1, independent frame/timing map and refusals", default_edits)
test("nonempty, extended and EOF-sized top-level padding, bounded extents", padding)
test("square pasp variant and field order, color atom and aspect ratio refusals", descriptions)
test("four-zero-byte udta terminator preserved", udta_terminator)
if os.name != "nt":
    test("published mode honors three umasks", mode)
else:
    print("NOT RUN: POSIX output modes cannot be checked on Windows.")
if native_only:
    print("NOT RUN: filesystem fault injection requires the macOS shared-test build.")
else:
    test("full filesystem flush attempted, fallback for unsupported", lambda: fault(
        "fullsync-unsupported", b"test: fullsync candidate", succeeds=True, fallback=True))
    test("full filesystem flush falls back on EOPNOTSUPP", lambda: fault(
        "fullsync-eopnotsupp", b"test: fullsync candidate", succeeds=True, fallback=True))
    test("full filesystem flush error refuses publication", lambda: fault(
        "fullsync-error", b"flush verified media", fallback=False))
    test("unsupported rename refuses before copy", lambda: fault("rename-unsupported", b"Choose an APFS destination"))
    test("insufficient free space refuses before copy", lambda: fault("no-space", b"No space left on device"))
assert not failures, failures
