# SPDX-License-Identifier: GPL-3.0-only
"""Laboratory checks for the development-only MXF picture replacement (HOTSPLICE_MXF_WRITE=ON).

Run one group per process, each with its own work directory:
    mxf_write.py BUILD_DIRECTORY WORK GROUP
Needs system FFmpeg 9.0.2. The trace and fault groups run on macOS. Fixtures are generated, so a pass
is laboratory evidence and says nothing about files from an editing system."""
import hashlib
import json
import os
from pathlib import Path
import random
import signal
import sqlite3
import struct
import subprocess
import sys
import time

from mxf_reader import klvs, property_offset

BUILD, WORK, GROUP = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), sys.argv[3]
CLI, CHECKS, TESTS = BUILD / "hotsplice", BUILD / "mxf_checks", Path(__file__).resolve().parent
PICTURE = bytes.fromhex("15010c00")


def run(*args, env=None, timeout=240):
    result = subprocess.run([str(a) for a in args], capture_output=True, timeout=timeout,
                            env={**os.environ, **(env or {})})
    text = (result.stdout + result.stderr).decode(errors="replace")
    assert "Sanitizer" not in text and "runtime error:" not in text, text[-3000:]
    assert result.returncode >= 0, (args, result.returncode, text[-2000:])
    return result


def ok(*args, **options):
    result = run(*args, **options)
    assert result.returncode == 0, (args, result.returncode, (result.stdout + result.stderr).decode()[-2000:])
    return result.stdout


def refused(why, *args, status=None, output=None, **options):
    # Plain output reduces every failure to exit 1. JSON mode returns the specific status.
    result = run(CLI, "--json" if status else "--verbose", *args, **options)
    text = (result.stdout + result.stderr).decode()
    assert result.returncode > 0 and why in text, (why, args, result.returncode, text[-1500:])
    assert status is None or result.returncode == status, (args, result.returncode, text[-500:])
    assert output is None or not output.exists(), "a refused repair left an output"
    clean()


def clean():
    assert not list(WORK.glob(".media-patch-*")), "a staging file was left behind"


def encode(name, frames, rate="25", timecode="01:00:00:00", fix=False, profile="dnxhr_hq", pixel="yuv422p",
           codec="dnxhd", sound=False, atom=False, seed=0):
    path = WORK / name
    picture = (f"testsrc2=size=1920x1080:rate={rate}," + (f"negate,hue=h={40 + seed}," if fix else "") +
               "setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")
    ok("ffmpeg", "-nostdin", "-n", "-v", "error", "-f", "lavfi", "-i", picture,
       *(["-f", "lavfi", "-i", "sine=frequency=1000:sample_rate=48000", "-c:a", "pcm_s24le", "-shortest"] if sound else []),
       "-frames:v", frames, "-threads:v", 6, "-c:v", codec, "-profile:v", profile, "-pix_fmt", pixel,
       "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-color_range", "tv",
       "-chroma_sample_location", "left", "-timecode", timecode, "-f", "mxf_opatom" if atom else "mxf", path)
    return path


def pictures(data):
    return [item for item in klvs(data) if item.key[12:16] == PICTURE]


def coded_pictures(path):
    data = path.read_bytes()
    return [data[item.value:item.end] for item in klvs(data) if item.key[8:13] == bytes.fromhex("0d01030115")]


def expected_bytes(master, fix, first, end, fix_first):
    """Independent expected result: the master's bytes with whole picture values exchanged."""
    result, source = bytearray(master.read_bytes()), fix.read_bytes()
    targets, sources = pictures(bytes(result)), pictures(source)
    for i in range(first, end):
        a, b = targets[i], sources[fix_first + i - first]
        assert a.end - a.value == b.end - b.value
        result[a.value:a.end] = source[b.value:b.end]
    return bytes(result)


def probe(path):
    return json.loads(ok("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_packets", "-show_data_hash", "sha256",
                         "-show_entries", "packet=pts,dts,duration,pos,size,flags,data_hash:format_tags:stream_tags",
                         "-of", "json", path))


def decoded(path):
    lines = ok("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path, "-map", "0:v:0", "-f", "framehash",
               "-hash", "sha256", "-").decode().splitlines()
    return [line.split(",")[-1].strip() for line in lines if not line.startswith("#")]


def repair(name, master, fix, first, end, fix_first, full=False):
    plan, output = WORK / f"{name}.json", WORK / f"{name}.mxf"
    before = [hashlib.sha256(p.read_bytes()).digest() for p in (master, fix)]
    plan.write_bytes(ok(CLI, "plan", master, fix, first, end, fix_first))
    flags = ["--full-decode"] if full else []
    receipt = json.loads(ok(CLI, "--json", "apply", *flags, plan, output))["result"]
    assert receipt["mxf_retained_bytes_verified"] and receipt["picture_repair_support"] == "beta"
    total = len(pictures(master.read_bytes()))
    window = total if full else min(total, end + 1) - max(0, first - 1)
    assert receipt["decoded_frames"] == window, receipt
    ok(CLI, "verify", *flags, plan, output)
    assert output.read_bytes() == expected_bytes(master, fix, first, end, fix_first), name
    a, b, c = probe(master), probe(fix), probe(output)
    want = [dict(p) for p in a["packets"]]
    for i in range(first, end):
        want[i]["data_hash"] = b["packets"][fix_first + i - first]["data_hash"]
    assert c["packets"] == want and a["format"] == c["format"], name
    x, y = decoded(master), decoded(fix)
    assert decoded(output) == x[:first] + y[fix_first:fix_first + end - first] + x[end:], name
    assert [hashlib.sha256(p.read_bytes()).digest() for p in (master, fix)] == before
    clean()
    print("PASS", name, "complete binary, packet and decoded comparison", flush=True)
    return plan, output


def positive(rate, timecode, label):
    master, fix = encode("master.mxf", 9, rate, timecode), encode("fix.mxf", 9, rate, "10:00:00" + timecode[8:9] + "02", fix=True)
    for index, (name, r) in enumerate({"first": (0, 1, 0), "middle-offset": (3, 6, 2), "last": (8, 9, 0),
                                       "whole": (0, 9, 0)}.items()):
        _, output = repair(name, master, fix, *r, full=bool(index % 2))
        if name == "first":
            repair("disjoint", output, fix, 5, 7, 7, full=True)
    single = encode("single.mxf", 1, rate, timecode, fix=True, seed=30)
    output = WORK / "by-label.mxf"
    preview = json.loads(ok(CLI, "--json", "splice", "-i", master, "-patch", single, "-at", label[0], "--dry-run", output))["result"]
    assert preview["first_frame"] == label[1] and preview["first_timecode"] == label[0] and not output.exists()
    receipt = json.loads(ok(CLI, "--json", "splice", "-i", master, "-patch", single, "-at", label[0], output))["result"]
    assert receipt["first_frame"] == label[1]
    assert output.read_bytes() == expected_bytes(master, single, label[1], label[1] + 1, 0)
    print("PASS placement by timecode", label, flush=True)


def write(name, data):
    path = WORK / name
    path.unlink(missing_ok=True)
    path.write_bytes(data)
    return path


def change(data, at, replacement):
    assert data[at:at + len(replacement)] != replacement, "mutation changes nothing"
    return data[:at] + replacement + data[at + len(replacement):]


def entry(data, tail, last=False):
    found = [item for item in klvs(data) if item.key.endswith(bytes.fromhex(tail))]
    return found[-1 if last else 0]


def negatives():
    master, fix, output = encode("master.mxf", 6), encode("fix.mxf", 2, fix=True), WORK / "out.mxf"
    good, other = master.read_bytes(), fix.read_bytes()
    donors = [("hqx-same-size", dict(profile="dnxhr_hqx", pixel="yuv422p10le"), "Set the codec to"),
              ("sq", dict(profile="dnxhr_sq"), "Set the codec to"),
              ("prores", dict(codec="prores_ks", profile="3", pixel="yuv422p10le"), "Set the codec to"),
              ("24fps", dict(rate="24"), "Set the frame rate to"),
              ("atom", dict(atom=True), "labels its clip-wrapped picture")]
    for name, options, why in donors:
        path = encode(name + ".mxf", 2, fix=True, **options)
        if name == "hqx-same-size":
            a, b = pictures(other)[0], pictures(path.read_bytes())[0]
            assert a.end - a.value == b.end - b.value, "the wrong-CID control must have the same stored size"
        refused(why, "splice", "-i", master, "-patch", path, "-at", 1, output, output=output)
        if name != "24fps":
            refused(why, "plan", path, path.with_name("fix.mxf"), 0, 1, 0)
        path.unlink()
        print("PASS refused", name, flush=True)
    drop = encode("drop.mxf", 6, "30000/1001", "00:00:59;25")
    # As in MOV, placement by frame keeps the master clock whatever the fix's own clock says.
    ndf = encode("ndf.mxf", 2, "30000/1001", "00:00:59:25", fix=True)
    ok(CLI, "splice", "-i", drop, "-patch", ndf, "-at", 0, output)
    assert output.read_bytes() == expected_bytes(drop, ndf, 0, 2, 0)
    output.unlink()
    refused("skipped", "splice", "-i", drop, "-patch", encode("df-fix.mxf", 1, "30000/1001", "00:00:00;00", fix=True),
            "-at", "00:01:00;00", output, output=output)

    unit = pictures(good)[-1]
    system = [i for i in klvs(good) if i.key.endswith(bytes.fromhex("04010100")) and i.end - i.value == 57][-1]
    material_clip, descriptor = entry(good, "01011100"), entry(good, "01012800")
    track, sequence = [i for i in klvs(good) if i.key.endswith(bytes.fromhex("01013b00"))][1], entry(good, "01010f00")
    index, footer = entry(good, "01100100"), [i for i in klvs(good) if i.key[8:14] == bytes.fromhex("0d0102010104")][0]
    header = next(klvs(good))
    drop_data = drop.read_bytes()
    drop_system = [i for i in klvs(drop_data) if i.key.endswith(bytes.fromhex("04010100")) and i.end - i.value == 57][-1]
    refused("system item timecode disagrees", "plan", write("bad.mxf", change(drop_data, drop_system.value + 41, bytes([drop_data[drop_system.value + 41] ^ 0x40]))),
            WORK / "df-fix.mxf", 0, 1, 0)
    cases = [
        ("late-depth", unit.value + 0x21, b"\x58", "bit depth"),
        ("late-cid-same-size", unit.value + 0x28, struct.pack(">I", 1271), "bit depth"),
        ("late-cid", unit.value + 0x28, struct.pack(">I", 1273), "sample size differs"),
        ("late-scan", unit.value + 5, b"\x02", "scan"),
        ("late-end-marker", unit.end - 1, b"\x00", "end marker"),
        ("late-clock", system.value + 41, b"\x79", "system item timecode disagrees"),
        ("track-origin", property_offset(good, track, 0x4b02) + 7, b"\x01", "nonzero track origin"),
        ("clip-start", property_offset(good, material_clip, 0x1201) + 7, b"\x01", "partway into its source clip"),
        ("sequence-duration", property_offset(good, sequence, 0x0202) + 7, b"\x05", "duration/type mismatch"),
        ("index-stride", property_offset(good, index, 0x3f05) + 3, b"\x01", "constant index byte count"),
        ("index-delta", property_offset(good, index, 0x3f09) + 8 + 11, b"\x01", "index delta disagrees"),
        ("open-partition", header.start + 14, b"\x01", "open or incomplete"),
        ("partition-version", header.value + 3, b"\x07", "partition version"),
        ("footer-backlink", footer.value + 23, b"\x01", "partition offsets"),
        ("body-offset", header.value + 59, b"\x01", "BodyOffset disagrees"),
        ("essence-key", unit.start + 15, b"\x01", "differ in their elements"),
    ]
    for name, at, replacement, why in cases:
        path = write("bad.mxf", change(good, at, replacement))
        refused(why, "splice", "-i", path, "-patch", fix, "-at", 1, output, output=output)
        print("PASS refused master", name, flush=True)
    unit = pictures(other)[-1]
    siting = property_offset(other, entry(other, "01012800"), 0x3303)
    for name, data, why in (("late-depth", change(other, unit.value + 0x21, b"\x58"), "bit depth"),
                            ("descriptor-siting", change(other, siting, bytes([6 - other[siting]])), "descriptors differ")):
        refused(why, "splice", "-i", master, "-patch", write("bad.mxf", data), "-at", 1, output, output=output)
        print("PASS refused fix", name, flush=True)
    for name, data in (("truncated", good[:-1]), ("no-rip", good[:entry(good, "01110100").start]),
                       ("half", good[:len(good) // 2]), ("run-in", b"\0" * 32 + good), ("trailing", good + b"\0" * 20)):
        path = write("bad.mxf", data)
        result = run(CLI, "splice", "-i", path, "-patch", fix, "-at", 1, output)
        assert result.returncode > 0 and not output.exists(), name
        print("PASS refused layout", name, flush=True)

    refused("runs past the end", "splice", "-i", master, "-patch", fix, "-at", 5, output, output=output)
    refused("does not cover this label", "splice", "-i", master, "-patch", fix, "-at", "02:00:00:00", output, output=output)
    refused("Enter the first frame", "splice", "-i", master, "-patch", fix, output, output=output)
    refused("alias", "splice", "-i", master, "-patch", master, "-at", 0, output, output=output)
    refused("half-open", "plan", master, fix, 2, 2, 0)
    refused("half-open", "plan", master, fix, 0, 2, 1)
    refused("half-open", "plan", master, fix, 0, 1, 2**63 - 1)
    refused("already exists", "splice", "-i", master, "-patch", fix, "-at", 1, master)
    assert master.read_bytes() == good
    refused("no supported linear PCM track", "audio", "-i", master, "-audio", fix, "-at", 0, "-map-a", "1.1=1.1", output, output=output)

    plan = write("plan.json", ok(CLI, "plan", master, fix, 1, 3, 0))
    text = plan.read_bytes()
    for name, data in (("range", text.replace(b'"first":1', b'"first":0')), ("space", text.replace(b":", b": ", 1)),
                       ("support", text.replace(b'"picture_repair_support":"beta"', b'"picture_repair_support":"qualified"')), ("container", text.replace(b'"MXF OP1a"', b'"QuickTime MOV"'))):
        assert data != text
        refused("half-open" if name == "range" else "plan", "apply", write("edited.json", data), output, output=output)
        print("PASS refused edited plan", name, flush=True)
    refused("Unsupported plan format", "apply", write("edited.json", text.replace(b'"version":5', b'"version":6')), output, output=output)
    unit = pictures(good)[0]
    write("master.mxf", change(good, unit.value + 200000, bytes([good[unit.value + 200000] ^ 1])))
    refused("stale", "apply", plan, output, output=output)
    print("PASS refused stale approval", flush=True)


def forged():
    """Each layer must catch damage alone, so consistent changes go to master and output together."""
    master, fix = encode("master.mxf", 7), encode("fix.mxf", 4, fix=True)
    plan, output = repair("base", master, fix, 2, 4, 1)
    good, source = output.read_bytes(), fix.read_bytes()
    units, fixes = pictures(good), pictures(source)

    def swap(data, a, b):
        result = bytearray(data)
        result[a.value:a.end], result[b.value:b.end] = data[b.value:b.end], data[a.value:a.end]
        return bytes(result)

    late = units[-1]
    original = pictures(master.read_bytes())
    shifted = bytearray(master.read_bytes())
    for i in range(2, 4):
        shifted[original[i + 1].value:original[i + 1].end] = source[fixes[i - 1].value:fixes[i - 1].end]
    wrong_offset = expected_bytes(master, fix, 2, 4, 0)
    identification = entry(good, "01013000")
    system = [i for i in klvs(good) if i.key.endswith(bytes.fromhex("04010100")) and i.end - i.value == 57][-1]
    cases = {"late untouched picture": change(good, late.value + 300000, bytes([good[late.value + 300000] ^ 1])),
             "swapped fixes": swap(good, units[2], units[3]), "swapped retained pictures": swap(good, units[0], units[5]),
             "cut shifted one frame": bytes(shifted), "wrong fix in-point": wrong_offset,
             "unrepaired master": master.read_bytes(),
             "unrelated tag": change(good, property_offset(good, identification, 0x3c01) + 1, b"Z"),
             "system clock": change(good, system.value + 41, b"\x01"),
             "fill": change(good, next(i for i in klvs(good) if i.key[8:14] == bytes.fromhex("030102100100") and i.end > i.value).value, b"\x01"),
             "truncated": good[:-1], "extra bytes": good + b"\0"}
    for name, data in cases.items():
        bad = write("forged.mxf", data)
        refused("", "verify", plan, bad, status=5)
        bytes_only = run(CHECKS, "bytes", master, fix, bad, 2, 4, 1)
        assert bytes_only.returncode == 1, (name, bytes_only.stdout)
        if "picture" in name or "fix" in name or "frame" in name or "master" in name:
            picture_only = run(CHECKS, "decode", master, fix, bad, 2, 4, 1)
            assert picture_only.returncode == 1 and b"picture bytes differ" in picture_only.stdout, (name, picture_only.stdout)
        print("PASS caught", name, "-", bytes_only.stdout.decode().strip(), flush=True)
    for layer in ("bytes", "decode"):
        assert ok(CHECKS, layer, master, fix, output, 2, 4, 1) == b"accepted\n"

    rip = entry(good, "01110100")
    parts = [i for i in klvs(good) if i.key[8:13] == bytes.fromhex("0d01020101") and i.key[13] in (2, 3, 4)]
    index, descriptor = entry(good, "01100100"), entry(good, "01012800")
    tracks = [i for i in klvs(good) if i.key.endswith(bytes.fromhex("01013b00"))]
    stream_delta = property_offset(good, index, 0x3f09) + 8 + 8
    system_delta = units[0].start - next(i for i in klvs(good) if i.key.endswith(bytes.fromhex("04010100")) and i.end - i.value == 57).start
    assert struct.unpack_from(">I", good, stream_delta)[0] == system_delta
    tables = [("slice offset into another element", stream_delta, struct.pack(">I", 0), "does not reach the picture"),
              ("index stride", property_offset(good, index, 0x3f05) + 1, b"\x00", "misses an edit unit"),
              ("index duration", property_offset(good, index, 0x3f0d) + 7, b"\x03", "covers too few pictures"),
              ("index start", property_offset(good, index, 0x3f0c) + 7, b"\x01", "gap or overlap"),
              ("index stream", property_offset(good, index, 0x3f07) + 3, b"\x09", "index is missing"),
              ("RIP offset", rip.value + 4 + 12 + 7, bytes([good[rip.value + 23] ^ 1]), ""),
              ("RIP stream", rip.value + 3, b"\x07", "partition pointer"),
              ("footer backlink", parts[-1].value + 23, b"\x01", "partition pointer"),
              ("header footer pointer", parts[0].value + 31, bytes([good[parts[0].value + 31] ^ 1]), "partition pointer"),
              ("track origin", property_offset(good, tracks[1], 0x4b02) + 7, b"\x01", "moves the media"),
              ("clip start", property_offset(good, entry(good, "01011100"), 0x1201) + 7, b"\x01", "clip start"),
              ("clip duration", property_offset(good, entry(good, "01011100"), 0x0202) + 7, b"\x06", "moves the media")]
    for name, at, replacement, why in tables:
        a = write("forged-master.mxf", change(master.read_bytes(), at, replacement))
        b = write("forged.mxf", change(good, at, replacement))
        result = run(CHECKS, "bytes", a, fix, b, 2, 4, 1)
        assert result.returncode == 1 and why.encode() in result.stdout, (name, result.stdout)
        print("PASS caught consistent", name, "-", result.stdout.decode().strip(), flush=True)


def traced(args, trace, fault=None, expect=0):
    trace.unlink(missing_ok=True)
    env = {"DYLD_INSERT_LIBRARIES": str(WORK / "trace.dylib"), "MXF_TRACE": str(trace)}
    if fault:
        env["MXF_FAULT"] = fault
    result = run(*args, env=env)
    assert (result.returncode == 0) == (expect == 0), (args, fault, result.returncode, result.stderr[-800:])
    return result, [(line.split()[0], *map(int, line.split()[1:])) for line in trace.read_text().splitlines()]


def fresh_forward_write(events, output, inputs):
    """Raise unless the output was created empty and written once from start to end."""
    info = output.stat()
    ids = {path.stat().st_ino for path in inputs}
    assert not [e for e in events if e[0] in ("clone", "copyfile", "truncate")], "whole-file copy, clone or truncate call"
    for op, inode, _, _, _, flags in events:
        if op == "open" and inode in ids:
            assert flags & os.O_ACCMODE == os.O_RDONLY, "an input was opened for writing"
        assert inode not in ids or op in ("open", "lseek"), "an input was modified"
    mine = [e for e in events if e[1] == info.st_ino]
    created = [e for e in mine if e[0] == "open" and e[5] & os.O_CREAT]
    assert len(created) == 1 and created[0][5] & os.O_EXCL and created[0][4] == 0, "the output was not created empty"
    end = 0
    for op, _, at, count, size, _ in mine:
        assert op in ("open", "write", "lseek"), f"forbidden {op} on the output"
        if op == "write":
            assert at == size == end, "a write did not start at the end of the file"
            end += count
    assert end == info.st_size, "writes do not cover the output exactly once"
    return sum(e[0] == "write" for e in mine)


def trace():
    ok("cc", "-dynamiclib", "-O1", "-Wall", "-Wextra", "-Werror", "-o", WORK / "trace.dylib", TESTS / "mxf_trace.c")
    ok("cc", "-O1", "-Wall", "-Wextra", "-o", WORK / "mutant", TESTS / "mxf_patch_mutant.c")
    master, fix, log = encode("master.mxf", 6), encode("fix.mxf", 2, fix=True), WORK / "trace.log"
    want = expected_bytes(master, fix, 2, 4, 0)
    plan = write("plan.json", ok(CLI, "plan", master, fix, 2, 4, 0))
    batch = write("batch.json", json.dumps([{"master": str(master), "patch": str(fix), "at": "2", "output": str(WORK / "batch.mxf")}]).encode())
    for name, args in (("splice", ("splice", "-i", master, "-patch", fix, "-at", 2)), ("apply", ("apply", plan)), ("batch", ("batch", batch))):
        output = WORK / f"{name}.mxf"
        _, events = traced([CLI, *args, *([] if name == "batch" else [output])], log)
        writes = fresh_forward_write(events, output, (master, fix))
        assert output.read_bytes() == want
        print(f"PASS {name}: new empty file, {writes} forward writes, inputs read-only", flush=True)
    prores = dict(codec="prores_ks", profile="3", pixel="yuv422p10le", sound=True)
    varied, varied_fix = encode("varied.mxf", 6, **prores), encode("varied-fix.mxf", 2, fix=True, **prores)
    sizes = [[len(item) for item in coded_pictures(path)] for path in (varied, varied_fix)]
    assert sizes[0][2:4] != sizes[1], "the replacement pictures must change every later offset"
    patch = WORK / "patch.wav"
    ok("ffmpeg", "-nostdin", "-n", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=333:sample_rate=48000:duration=1", "-c:a", "pcm_s24le", patch)
    for name, args, donor in (("variable-size", ("splice", "-i", varied, "-patch", varied_fix, "-at", 2), varied_fix),
                              ("sound", ("audio", "-i", varied, "-audio", patch, "-map-a", "1.1=1.1", "-at-sample", 777, "-samples", 5000), patch)):
        output = WORK / f"{name}.mxf"
        _, events = traced([CLI, *args, output], log)
        writes = fresh_forward_write(events, output, (varied, donor))
        want_pictures = coded_pictures(varied)
        if name == "variable-size":
            want_pictures[2:4] = coded_pictures(varied_fix)
        assert coded_pictures(output) == want_pictures
        print(f"PASS {name}: new empty file, {writes} forward writes, inputs read-only", flush=True)
    a, b = pictures(master.read_bytes()), pictures(fix.read_bytes())
    one = encode("one.mxf", 1, fix=True)
    single = pictures(one.read_bytes())[0]
    for method in ("copy", "clone"):
        output = WORK / f"mutant-{method}.mxf"
        _, events = traced([WORK / "mutant", master, one, output, method, a[2].value, single.value, single.end - single.value], log)
        assert output.read_bytes() == expected_bytes(master, one, 2, 3, 0), "the mutant must produce the right bytes"
        try:
            fresh_forward_write(events, output, (master, one))
        except AssertionError as error:
            print(f"PASS trace rejects {method}-then-patch with a correct result: {error}", flush=True)
        else:
            raise SystemExit(f"trace accepted the forbidden {method} method")

    size = master.stat().st_size
    late = pictures(master.read_bytes())[-1]
    faults = [("corrupt retained picture", f"corrupt:{late.value + 400000}", 5), ("corrupt fix", f"corrupt:{a[2].value + 400000}", 5),
              ("corrupt footer", f"corrupt:{size - 30}", 5), ("corrupt header", "corrupt:2000", 5),
              ("disk full", f"enospc:{size // 2}", None), ("zero-byte write", f"zero:{size // 2}", None)]
    for name, fault, status in faults:
        output = WORK / "faulted.mxf"
        result, _ = traced([CLI, "--json", "splice", "-i", master, "-patch", fix, "-at", 2, output], log, fault, expect=1)
        assert not output.exists() and (status is None or result.returncode == status), (name, result.returncode, result.stderr)
        clean()
        print("PASS", name, "exit", result.returncode, "no output", flush=True)
    output = WORK / "short.mxf"
    _, events = traced([CLI, "splice", "-i", master, "-patch", fix, "-at", 2, output], log, "short")
    fresh_forward_write(events, output, (master, fix))
    assert output.read_bytes() == want
    print("PASS short writes", flush=True)


def fuzz(seed, count=70):
    """Random and targeted damage must be refused or produce exactly the requested result."""
    rng = random.Random(seed)
    master, fix = encode("master.mxf", 3), encode("fix.mxf", 1, fix=True)
    repair("control", master, fix, 1, 2, 0)
    good, source = master.read_bytes(), fix.read_bytes()
    small = {name: [(k.start, k.end) for k in klvs(data) if k.end - k.value < 5000] for name, data in (("master", good), ("fix", source))}
    tally = {}
    for index in range(count):
        side = "master" if index % 2 else "fix"
        data = bytearray(good if side == "master" else source)
        for _ in range(rng.choice((1, 1, 2, 4))):
            start, end = rng.choice(small[side]) if rng.random() < .8 else (0, len(data))
            at = rng.randrange(start, end)
            data[at] = rng.choice((0, 255, data[at] ^ 1 << rng.randrange(8), rng.randrange(256)))
        if rng.random() < .08:
            del data[rng.randrange(len(data)):]
        bad, output = write("damaged.mxf", bytes(data)), WORK / "fuzz-out.mxf"
        pair = (bad, fix) if side == "master" else (master, bad)
        result = run(CLI, "splice", "-i", pair[0], "-patch", pair[1], "-at", 1, output)
        assert result.returncode < 64, result.stderr
        if result.returncode == 0:
            assert output.read_bytes() == expected_bytes(*pair, 1, 2, 0)
            output.unlink()
        assert not output.exists()
        key = side + (" accepted" if result.returncode == 0 else " refused")
        tally[key] = tally.get(key, 0) + 1
        clean()
    assert any("accepted" in key for key in tally), "no damaged input reached a write"
    print("PASS", count, "damaged inputs", tally, flush=True)


def agent():
    """Plan, terminal approval, apply, verify and a stale fix through the agent workflow."""
    sys.path.insert(0, str(TESTS.parent / "agent" / "tests"))
    from agent_mcp_terminal import confirm
    media, tool = WORK / "media", TESTS.parent / "agent" / "hotsplice_agent.py"
    media.mkdir()
    prores = dict(codec="prores_ks", profile="3", pixel="yuv422p10le")
    for name, options in (("dnx", {}), ("prores", prores)):
        for role in ("master", "fix"):
            encode(f"{role}.mxf", 3, fix=role == "fix", **options).rename(media / f"{name}-{role}.mxf")
    command = [sys.executable, "-B", tool, "--root", media, "--state", WORK / "state", "--hotsplice", CLI]

    def finish(*args):
        job, deadline = json.loads(ok(*command, "--json", *args)), time.monotonic() + 30
        while time.monotonic() < deadline:
            state = json.loads(ok(*command, "--json", "job-status", job["job_id"]))
            if state["state"] in ("succeeded", "failed", "cancelled"):
                return state["state"]
            time.sleep(.1)
        raise AssertionError(job)

    for name, terms in (("dnx", rb"DNxHR HQ', MXF OP1a, CID 1272, 8-bit"), ("prores", rb"ProRes 422 HQ', MXF OP1a")):
        master, fix = media / f"{name}-master.mxf", media / f"{name}-fix.mxf"
        before, patch = coded_pictures(master), coded_pictures(fix)
        for stale in (False, True):
            output = media / f"{name}-{stale}.mxf"
            pending = json.loads(ok(*command, "--json", "plan", "--wait", master.name, fix.name, 1, 2, 0, output.name))
            plan, plan_id = pending["native"]["result"], pending["plan_id"]
            assert plan["version"] == 5 and plan["picture_repair_support"] == "beta"
            early = run(*command, "apply", plan_id)
            assert early.returncode and b"Approve this plan" in early.stdout + early.stderr and not output.exists()
            confirm([str(part) for part in (*command, "approve", plan_id)],
                    rb"Format +'" + terms + rb"[\r\n]+Identity +Preserve the master movie identity[\r\n]+Support +Beta\."
                    rb"[\s\S]*?Type (APPROVE [A-Z0-9]+) to approve")
            if stale:
                with fix.open("r+b") as stream:
                    stream.seek(fix.read_bytes().index(patch[0]) + 90000)
                    byte = stream.read(1)
                    stream.seek(-1, 1)
                    stream.write(bytes([byte[0] ^ 1]))
                assert finish("apply", plan_id) == "failed" and not output.exists()
                continue
            assert finish("apply", plan_id) == "succeeded" and finish("verify", plan_id) == "succeeded"
            assert coded_pictures(output) == [before[0], patch[0], before[2]]
        print("PASS agent plan, terminal approval, apply, verify and stale refusal", name, flush=True)


def long():
    """Past 4 GiB, with progress and cancellation."""
    frames = 4800
    master, fix = encode("long.mxf", frames), encode("fix.mxf", 2, fix=True)
    size, output = master.stat().st_size, WORK / "long-out.mxf"
    assert size > 2**32, size
    # Every edit unit has the same stored length, so this is the picture spanning the 4 GiB mark.
    place = 2**32 // (size // frames)
    started = time.monotonic()
    receipt = json.loads(ok(CLI, "--json", "splice", "-i", master, "-patch", fix, "-at", place, output))["result"]
    print(f"{size} bytes, frame {place} of {frames}, repair {time.monotonic() - started:.1f} s, decoded {receipt['decoded_frames']}", flush=True)
    # Exact spans: everything outside the two pictures comes from the master, and they come from the fix.
    spans = json.loads(ok("ffprobe", "-v", "error", "-show_packets", "-show_entries", "packet=pos,size", "-of", "json", master))["packets"]
    source = fix.read_bytes()
    with master.open("rb") as a, output.open("rb") as b:
        def same(count):
            while count:
                part = min(count, 8 << 20)
                assert (block := a.read(part)) == b.read(part) and len(block) == part, a.tell()
                count -= part
        at = 0
        for index, item in enumerate(pictures(source)):
            a.seek(int(spans[place + index]["pos"]))
            head = a.read(25)
            start = a.tell() - 25 + 17 + (head[16] & 127)
            a.seek(at)
            same(start - at)
            length = int(spans[place + index]["size"])
            assert length == item.end - item.value and b.read(length) == source[item.value:item.end]
            at = start + length
            a.seek(at)
        same(size - at)
        assert not a.read(1) and not b.read(1)
    assert output.stat().st_size == size
    print("PASS exact comparison past 4 GiB", flush=True)
    output.unlink()
    for phase in (1, 2, 3):
        log = WORK / f"cancel-{phase}.jsonl"
        with log.open("wb") as err, subprocess.Popen([str(a) for a in (CLI, "--json", "--progress", "splice", "-i", master, "-patch", fix,
                                                      "-at", place, output)], stdout=subprocess.DEVNULL, stderr=err) as child:
            deadline = time.monotonic() + 60
            while f'"phase":{phase},' not in log.read_text() or f'"phase":{phase},"job_index":0,"job_count":1,"percent"' not in log.read_text():
                assert child.poll() is None and time.monotonic() < deadline, log.read_text()[-400:]
                time.sleep(.01)
            started = time.monotonic()
            child.send_signal(signal.SIGINT)
            code = child.wait(timeout=10)
        assert code == 6 and not output.exists(), (phase, code)
        clean()
        print(f"PASS cancelled phase {phase} in {time.monotonic() - started:.3f} s, nothing left behind", flush=True)


SYSTEM_PACK = bytes.fromhex("04010100")
STAMP = 41  # the four BCD bytes of the user timecode in a 57-byte system item
DISAGREES = "The MXF holds two timecodes and they disagree. Use a zero-based frame."
UNREADABLE = "Hot/Splice can't read part of the MXF that may hold a second timecode. Use a zero-based frame."
UNCHECKED = "Hot/Splice can't check the MXF timecode at this frame rate. Use a zero-based frame."


def advance_programme(data, frames):
    """Start both programme clocks later. The clock in the system items keeps the original start."""
    result = bytearray(data)
    clocks = [k for k in klvs(data) if k.key.endswith(bytes.fromhex("01011400"))]
    assert len(clocks) == 2
    for clock in clocks:
        at = property_offset(data, clock, 0x1501)
        struct.pack_into(">Q", result, at, struct.unpack_from(">Q", data, at)[0] + frames)
    return bytes(result)


def resize_system_items(data, size):
    """Declare every 57-byte system item as 56 or 58 bytes. Its length field absorbs the byte, so nothing moves."""
    result = bytearray(data)
    items = [k for k in klvs(data) if k.key.endswith(SYSTEM_PACK)]
    assert items and all(k.value == k.start + 20 and k.end - k.value == 57 for k in items)
    for k in items:
        length = {56: b"\x84\0\0\0\x38", 58: b"\x82\0\x3a"}[size]
        result[k.start + 16:k.end] = length + (data[k.value:k.end] + b"\0")[:size]
    assert len(result) == len(data)
    return bytes(result)


def frames_only(why, master, donor, start, label):
    """Timecode can't place or label a frame in this master or fix. Inspection and frame numbers still work."""
    output, jobs = WORK / "refused.mxf", WORK / "jobs.json"
    before = master.read_bytes()
    refused(why, "tc", master, label, status=3)
    refused(why, "tc", master, "tc:" + label.replace(":", "").replace(";", ""), status=3)
    refused(why, "tc", master, "head+3f", status=3)
    cut = ("--duration", "1f", "--full-decode", output)
    refused(why, "splice", "-i", master, "-patch", donor, "--in", label, *cut, status=3, output=output)
    refused(why, "splice", "-i", donor, "-patch", master, "--in", "0", "--source-in", label, *cut, status=3, output=output)
    jobs.write_text(json.dumps([{"master": str(master), "patch": str(donor), "at": label, "output": str(output)}]))
    refused(why, "batch", jobs, status=3, output=output)

    seen = json.loads(ok(CLI, "--json", "inspect", master))["result"]
    assert seen["start_timecode"] == start and seen["master_timecode_warning"] == why, seen
    assert "Warning: " + why in ok(CLI, "inspect", master).decode()
    output = WORK / "by-frame.mxf"
    cut = ("--duration", "1f", "--full-decode")
    preview = json.loads(ok(CLI, "--json", "splice", "-i", master, "-patch", donor, "--in", "3", *cut, "--dry-run", output))["result"]
    assert preview["master_timecode_warning"] == why and "first_timecode" not in preview and not output.exists(), preview
    for target, source, first, taken in ((master, donor, 3, 0), (donor, master, 0, 3)):
        receipt = json.loads(ok(CLI, "--json", "splice", "-i", target, "-patch", source, "--in", first,
                                "--source-in", taken, *cut, output))["result"]
        assert receipt["first_frame"] == first and (target == donor or "first_timecode" not in receipt), receipt
        want = coded_pictures(target)
        want[first] = coded_pictures(source)[taken]
        assert coded_pictures(output) == want
        if pictures(before):  # DNx, whose pictures all have one size
            assert output.read_bytes() == expected_bytes(target, source, first, first + 1, taken)
        output.unlink()
    plan = WORK / "by-frame.json"
    plan.write_bytes(ok(CLI, "plan", master, donor, 3, 4, 0))
    ok(CLI, "apply", plan, output)
    ok(CLI, "verify", plan, output)
    output.unlink()
    assert master.read_bytes() == before


def clock_conflict():
    for rate, start, label, moved in (("50", "01:00:00:00", "01:00:00:03", "01:00:00:02"),
                                      ("48", "01:00:00:00", "01:00:00:03", "01:00:00:02"),
                                      ("48000/1001", "01:00:00:00", "01:00:00:03", "01:00:00:02"),
                                      ("60", "01:00:00:00", "01:00:00:03", "01:00:00:02"),
                                      ("60000/1001", "00:00:59;59", "00:01:00;06", "00:01:00;05")):
        name = rate.replace("/", "-")
        master = encode(f"{name}.mxf", 4, rate, start)
        donor = encode(f"{name}-fix.mxf", 4, rate, start, fix=True)
        assert json.loads(ok(CLI, "--json", "tc", master, label))["result"]["frame"] == 3
        original = master.read_bytes()
        frames_only(DISAGREES, write(f"{name}-conflict.mxf", advance_programme(original, 2)), donor, moved, label)
        assert master.read_bytes() == original

        # Flip only the high-rate field mark in the last system item.
        system = entry(original, "04010100", last=True)
        at = system.value + (44 if rate == "50" else 42)
        refused(DISAGREES, "tc", write(f"{name}-field.mxf", change(original, at, bytes([original[at] ^ 0x80]))), label, status=3)
        print("PASS high-rate timecode", rate, flush=True)

    # Up to 30 fps a disagreement still refuses the whole file, as in 0.10.0.
    original = encode("25.mxf", 4).read_bytes()
    conflict = write("25-conflict.mxf", advance_programme(original, 2))
    for command in (("inspect", conflict), ("tc", conflict, "01:00:00:03"), ("plan", conflict, WORK / "25.mxf", 3, 4, 0)):
        refused("system item timecode disagrees with the programme", *command, status=3)


def clock_unreadable():
    """A system item or stamp that can't be read may hide a conflict, so it is not the same as no second clock."""
    for rate in ("25", "50"):
        start, label = "01:00:00:00", "01:00:00:03"
        original = encode(f"{rate}.mxf", 4, rate).read_bytes()
        donor = encode(f"{rate}-fix.mxf", 4, rate, fix=True)
        conflict = advance_programme(original, 2)
        for size in (56, 58):
            frames_only(UNREADABLE, write(f"{rate}-{size}.mxf", resize_system_items(conflict, size)), donor,
                        "01:00:00:02", label)
        frames_only(UNREADABLE, write(f"{rate}-matching.mxf", resize_system_items(original, 58)), donor, start, label)
        # One damaged item is enough, wherever it is.
        last, whole = entry(original, "04010100", last=True), resize_system_items(original, 58)
        one = write(f"{rate}-one.mxf", original[:last.start] + whole[last.start:last.end] + original[last.end:])
        refused(UNREADABLE, "tc", one, label, status=3)
        # A date stamp of another type (ST 309) in place of the timecode.
        typed = bytearray(conflict)
        for item in klvs(conflict):
            if item.key.endswith(SYSTEM_PACK):
                typed[item.value + 40] = 0x82
        frames_only(UNREADABLE, write(f"{rate}-type.mxf", typed), donor, "01:00:00:02", label)
        # The generic container's own kind of system item, which Hot/Splice doesn't read.
        generic = bytearray(conflict)
        for item in klvs(conflict):
            if item.key[8:13] == bytes.fromhex("0d01030104"):
                generic[item.start + 12] = 0x14
        frames_only(UNREADABLE, write(f"{rate}-generic.mxf", generic), donor, "01:00:00:02", label)
        # No stamp at all hides nothing.
        bare = bytearray(original)
        remove_system_timestamps(bare)
        assert json.loads(ok(CLI, "--json", "tc", write(f"{rate}-bare.mxf", bare), label))["result"]["frame"] == 3
        print("PASS unreadable system items", rate, flush=True)

    # Sound placed by the Broadcast WAVE time reference also relies on the programme clock.
    clean = encode("sound.mxf", 9, sound=True)
    damaged, output = write("sound-58.mxf", resize_system_items(clean.read_bytes(), 58)), WORK / "sound-out.mxf"
    bext = b"bext" + struct.pack("<I", 346) + bytes(338) + struct.pack("<Q", 3600 * 48000 + 1920)
    samples = bytes(range(1, 241)) * 8
    chunks = (b"WAVE" + bext + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 144000, 3, 24) +
              b"data" + struct.pack("<I", len(samples)) + samples)
    wave = write("fix.wav", b"RIFF" + struct.pack("<I", len(chunks)) + chunks)
    route = ("-audio", wave, "-map-a", "1.1=1.1")
    ok(CLI, "audio", "-i", clean, *route, "-at", "bext", output)
    placed = output.read_bytes()
    output.unlink()
    for at in ("bext", "01:00:00:01"):
        refused(UNREADABLE, "audio", "-i", damaged, *route, "-at", at, output, status=3, output=output)
    ok(CLI, "audio", "-i", damaged, *route, "-at", "1", output)
    assert output.read_bytes() == resize_system_items(placed, 58)
    print("PASS sound placement", flush=True)


def clock_flags():
    """Only the digits, the drop-frame flag and the high-rate field mark name a frame. Other flags may be set."""
    digits, drop = 0x3F7F7F3F, 0x40000000
    for rate, start, label, field in (("50", "01:00:00:00", "01:00:00:03", 0x80), ("25", "01:00:00:00", "01:00:00:03", 0),
                                      ("48", "01:00:00:00", "01:00:00:03", 0x800000),
                                      ("60000/1001", "00:00:59;59", "00:01:00;06", 0x800000),
                                      ("30000/1001", "00:00:59;29", "00:01:00;04", 0)):
        name = rate.replace("/", "-")
        original = encode(f"{name}.mxf", 4, rate, start).read_bytes()
        stamps = [k.value + STAMP for k in klvs(original) if k.key.endswith(SYSTEM_PACK)]

        def flipped(mask, places):
            data = bytearray(original)
            for at in places:
                struct.pack_into(">I", data, at, struct.unpack_from(">I", data, at)[0] ^ mask)
            return write(f"{name}-flags.mxf", data)

        other = 0xFFFFFFFF & ~(digits | drop | field)
        for mask in (*(1 << bit for bit in range(32) if other >> bit & 1), other):
            assert json.loads(ok(CLI, "--json", "tc", flipped(mask, stamps), label))["result"]["frame"] == 3, hex(mask)
        why = DISAGREES if rate in ("50", "48", "60000/1001") else "system item timecode disagrees with the programme"
        for mask in (1 << bit for bit in range(32) if (digits | drop | field) >> bit & 1):
            refused(why, "tc", flipped(mask, stamps[-1:]), label, status=3)
        print("PASS timecode flags", rate, flush=True)


def clock_high_rate():
    for rate, start, label in (("100", "01:00:00:000", "01:00:00:003"), ("120", "01:00:00:000", "01:00:00:003"),
                               ("120000/1001", "00:00:59;118", "00:01:00;009")):
        name = rate.replace("/", "-")
        codec = dict(codec="prores_ks", profile="3", pixel="yuv422p10le")
        written = "00:00:59;118" if ";" in start else "01:00:00:00"
        master = encode(f"{name}.mxf", 4, rate, written, **codec)
        frames_only(UNCHECKED, master, encode(f"{name}-fix.mxf", 4, rate, written, fix=True, **codec), start, label)
        # Without stamps there is nothing to contradict the programme clock.
        bare = bytearray(master.read_bytes())
        remove_system_timestamps(bare)
        assert json.loads(ok(CLI, "--json", "tc", write(f"{name}-bare.mxf", bare), label))["result"]["frame"] == 3
        print("PASS frame numbers at", rate, flush=True)


def remove_system_timestamps(data):
    for item in klvs(data):
        if item.key.endswith(bytes.fromhex("04010100")) and item.end - item.value == 57:
            assert data[item.value + 40] == 0x81
            data[item.value] &= ~0x10
            data[item.value + 40:item.end] = bytes(17)


def clock_coverage():
    for rate, start, covered, uncovered in (("25", "01:00:00:00", "01:00:00:01", "01:00:00:03"),
                                              ("30000/1001", "00:00:59;29", "00:01:00;02", "00:01:00;04")):
        name = rate.replace("/", "-")
        master = encode(f"{name}.mxf", 4, rate, start)
        donor = encode(f"{name}-fix.mxf", 4, rate, start, fix=True)
        data = bytearray(master.read_bytes())
        items = list(klvs(data))
        for index, item in enumerate(items):
            if item.key.endswith(bytes.fromhex("01011400")):
                seq = items[index - 1]
                assert seq.key.endswith(bytes.fromhex("01010f00"))
                for segment in (seq, item):
                    struct.pack_into(">Q", data, property_offset(data, segment, 0x0202), 2)
        stamped = write(f"{name}-short-with-stamps.mxf", data)
        remove_system_timestamps(data)
        short = write(f"{name}-short.mxf", data)
        output = WORK / "refused.mxf"
        why = "linked timecode does not cover this label"
        assert json.loads(ok(CLI, "--json", "tc", short, covered))["result"]["frame"] == 1
        refused(why, "splice", "-i", short, "-patch", donor, "--in", uncovered, "--duration", "1f",
                "--full-decode", output, output=output)
        refused(why, "tc", short, uncovered)
        refused(why, "tc", stamped, uncovered)
        refused(why, "splice", "-i", donor, "-patch", short, "--in", start, "--duration", "1f",
                "--source-in", uncovered, output, output=output)
        refused("slate offset moves this label outside the linked timecode",
                "tc", short, covered, "--slate-offset", 1)
        ok(CLI, "splice", "-i", short, "-patch", donor, "--in", "3", "--duration", "1f", output)
        assert output.read_bytes() == expected_bytes(short, donor, 3, 4, 0)
        assert short.read_bytes() == data
        output.unlink()
        print("PASS bounded timecode", rate, flush=True)


def clock_offset():
    original = encode("unmodified.mxf", 4)
    data = bytearray(original.read_bytes())

    def field(tag, value):
        return struct.pack(">HH", tag, len(value)) + value

    def klv(key, value):
        assert len(value) < 128
        return key + bytes([len(value)]) + value

    def references(*ids):
        return struct.pack(">II", len(ids), 16) + b"".join(ids)

    items = list(klvs(data))
    material = entry(data, "01013600")
    content = entry(data, "01011800")
    file_package = entry(data, "01013700")
    file_picture = entry(data, "01011100", last=True)
    tape_id, tape_umid = b"\xfd" * 16, b"\xfd" * 32
    source_clock = property_offset(data, file_package, 0x4403) + 8
    tape = klv(file_package.key, field(0x3C0A, tape_id) + field(0x4401, tape_umid) +
               field(0x4403, references(data[source_clock:source_clock + 16])))
    # Start one frame into a two-frame tape clock. Only the first displayed picture has a label.
    clock = entry(data, "01011400", last=True)
    seq = items[items.index(clock) - 1]
    assert seq.key.endswith(bytes.fromhex("01010f00"))
    for component in (seq, clock):
        struct.pack_into(">Q", data, property_offset(data, component, 0x0202), 2)
    clip = property_offset(data, file_picture, 0x1101)
    data[clip:clip + 32] = tape_umid
    struct.pack_into(">I", data, property_offset(data, file_picture, 0x1102), 1)
    struct.pack_into(">Q", data, property_offset(data, file_picture, 0x1201), 1)
    remove_system_timestamps(data)

    # Add the tape package in header fill and move the programme to its picture track alone.
    material_tracks = property_offset(data, material, 0x4403)
    material_body = data[material.value:material_tracks - 4] + field(
        0x4403, references(data[material_tracks + 24:material_tracks + 40]))
    packages = property_offset(data, content, 0x1901)
    content_body = (data[content.value:packages - 4] +
                    field(0x1901, references(data[packages + 8:packages + 24],
                                             data[packages + 24:packages + 40], tape_id)) +
                    data[packages + 40:content.end])
    area = klv(content.key, content_body) + klv(material.key, material_body)
    fill = next(item for item in items if item.start > material.start and item.key == items[1].key)
    assert content.end == material.start and fill.end - fill.start >= len(tape) + 17
    replacement = area + data[material.end:fill.start] + tape
    replacement += klv(fill.key, bytes(fill.end - content.start - len(replacement) - 17))
    assert len(replacement) == fill.end - content.start
    data[content.start:fill.end] = replacement

    master = write("tape-offset.mxf", data)
    assert json.loads(ok(CLI, "--json", "tc", master, "01:00:00:01"))["result"]["frame"] == 0
    refused("linked timecode does not cover this label", "tc", master, "01:00:00:02")


GROUPS = {
    "24": lambda: positive("24", "01:00:00:00", ("01:00:00:03", 3)),
    "23976": lambda: positive("24000/1001", "09:59:59:20", ("10:00:00:00", 4)),
    "25-midnight": lambda: positive("25", "23:59:59:20", ("23:59:59:23", 3)),
    "2997df": lambda: positive("30000/1001", "00:00:59;25", ("00:01:00;02", 5)),
    "2997ndf": lambda: positive("30000/1001", "00:00:59:25", ("00:01:00:00", 5)),
    "negatives": negatives, "forged": forged, "trace": trace, "long": long, "agent": agent,
    "clock-conflict": clock_conflict, "clock-coverage": clock_coverage, "clock-offset": clock_offset,
    "clock-unreadable": clock_unreadable, "clock-flags": clock_flags, "clock-high-rate": clock_high_rate,
    "fuzz-1": lambda: fuzz(1), "fuzz-2": lambda: fuzz(2), "fuzz-3": lambda: fuzz(3), "fuzz-4": lambda: fuzz(4),
}
if __name__ == "__main__":
    WORK.mkdir()
    GROUPS[GROUP]()
    print("PASS group", GROUP)
