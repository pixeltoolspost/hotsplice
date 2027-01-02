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
from concurrent.futures import ThreadPoolExecutor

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
    cases = [
        ("late-depth", unit.value + 0x21, b"\x58", "bit depth"),
        ("late-cid-same-size", unit.value + 0x28, struct.pack(">I", 1271), "bit depth"),
        ("late-cid", unit.value + 0x28, struct.pack(">I", 1273), "sample size differs"),
        ("late-scan", unit.value + 5, b"\x02", "scan"),
        ("late-end-marker", unit.end - 1, b"\x00", "end marker"),
        ("late-continuity", system.value + 6, b"\x79", "system item continuity count disagrees"),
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
                            ("descriptor-siting", change(other, siting, bytes([6 - other[siting]])),
                             "descriptor property 060e2b34010101000401050106000000 differs")):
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
        assert ok(CHECKS, layer, master, fix, output, 2, 4, 1).splitlines() == [b"accepted"]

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
                    rb"Format +'" + terms + rb"[\r\n]+Identity +Preserve the master movie identity[\r\n]+Support +Check the result"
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
        # The same fix file is changed by now, so a list takes its pictures from a fresh copy and one more file.
        donor, output = media / f"{name}-list-fix.mxf", media / f"{name}-list.mxf"
        encode(donor.name, 3, fix=True, **(prores if name == "prores" else {})).rename(donor)
        patch = coded_pictures(donor)
        (media / "fixes.json").write_text(json.dumps([
            {"kind": "picture", "donor": donor.name, "first": 0, "end": 1, "donor_first": 2},
            {"kind": "picture", "donor": donor.name, "first": 2, "end": 3, "donor_first": 0}]))
        refusal = run(*command, "--json", "plan-many", "--wait", master.name, "fixes.json", "list.mov")
        assert refusal.returncode and b"ending in .mxf" in refusal.stdout + refusal.stderr
        pending = json.loads(ok(*command, "--json", "plan-many", "--wait", master.name, "fixes.json", output.name))
        plan, plan_id = pending["native"]["result"], pending["plan_id"]
        assert plan["version"] == 4 and plan["container"] == "MXF" and len(plan["edits"]) == 2
        confirm([str(part) for part in (*command, "approve", plan_id)],
                rb"Format +'" + terms + rb"[\r\n]+Identity +Preserve the master movie identity[\r\n]+Support +Check the result"
                rb"[\s\S]*?Master frames 0 to 0, donor frames 2 to 2[\s\S]*?Master frames 2 to 2, donor frames 0 to 0"
                rb"[\s\S]*?Type (APPROVE [A-Z0-9]+) to approve")
        assert finish("apply", plan_id) == "succeeded" and finish("verify", plan_id) == "succeeded"
        assert coded_pictures(output) == [patch[2], before[1], patch[0]]
        print("PASS agent fix list", name, flush=True)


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
            deadline = time.monotonic() + 600  # a busy disk needs minutes for 4 GiB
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
ANY = "any start"
STAMP = 41  # the four BCD bytes of the user timecode in a 57-byte system item
DISAGREES = "The MXF holds two timecodes and they disagree. Use a zero-based frame."
UNREADABLE = "Hot/Splice can't read part of the MXF that may hold a second timecode. Use a zero-based frame."
AMBIGUOUS = "The MXF timecode is ambiguous. Use a zero-based frame."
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


def frames_only(why, master, donor, start, label):
    """Timecode can't place or label a frame in this master or fix. Inspection and frame numbers still work."""
    work = master.parent
    output, jobs = work / "refused.mxf", work / "jobs.json"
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
    assert start == ANY or seen.get("start_timecode") == start, seen
    assert seen["master_timecode_warning"] == why, seen
    assert "Warning: " + why in ok(CLI, "inspect", master).decode()
    output = work / "by-frame.mxf"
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
    plan = work / "by-frame.json"
    plan.write_bytes(ok(CLI, "plan", master, donor, 3, 4, 0))
    ok(CLI, "apply", plan, output)
    ok(CLI, "verify", plan, output)
    output.unlink()
    assert master.read_bytes() == before


def usable(master, donor, start, label, warning=None):
    """Timecode places frame 3 of this master or fix."""
    output = master.parent / "placed.mxf"
    assert json.loads(ok(CLI, "--json", "tc", master, label))["result"]["frame"] == 3
    seen = json.loads(ok(CLI, "--json", "inspect", master))["result"]
    assert seen["start_timecode"] == start and seen.get("master_timecode_warning") == warning, seen
    for target, source, first, taken, place in ((master, donor, 3, 0, ("--in", label)),
                                                (donor, master, 0, 3, ("--in", "0", "--source-in", label))):
        ok(CLI, "splice", "-i", target, "-patch", source, *place, "--duration", "1f", output)
        want = coded_pictures(target)
        want[first] = coded_pictures(source)[taken]
        assert coded_pictures(output) == want
        output.unlink()


def labels(start, base, drop):
    """The labels that follow a start label, counted one at a time."""
    h, m, s, f = (int(part) for part in start.replace(";", ":").split(":"))
    while True:
        yield h, m, s, f
        f += 1
        if f == base:
            s, f = s + 1, 0
            if s == 60:
                m, s = m + 1, 0
                if m == 60:
                    h, m = (h + 1) % 24, 0
                if drop and m % 10:
                    f = base // 15


def smpte(label, base, drop):
    """The four ST 12-1 bytes of a label: BCD digits, drop-frame flag and the mark of the second frame in a pair."""
    h, m, s, f = label
    second = base > 30 and f % 2
    f = f // 2 if base > 30 else f
    digits = [value // 10 * 16 + value % 10 for value in (f, s, m, h)]
    return bytes([digits[0] | (0x40 if drop else 0), digits[1] | (0x80 if second and base != 50 else 0),
                  digits[2], digits[3] | (0x80 if second and base == 50 else 0)])


def counted(label, base, drop):
    """The bytes Resolve writes instead: the plain frame number, whose tens digit has only two bits."""
    h, m, s, f = label
    digits = [value // 10 * 16 + value % 10 for value in (f, s, m, h)]
    return bytes([digits[0] & 0x3F | (0x40 if drop else 0), *digits[1:]])


FILL = bytes.fromhex("060e2b34010101020301021001000000")
SET = "04010201"


def system(item, value, kind="0205", version=1):
    """One system item: its last four key bytes, its value, and the registry bytes of its key."""
    key = bytes.fromhex("060e2b34" + kind) + bytes([1, version]) + bytes.fromhex("0d010301" + item)
    return key + b"\x83" + len(value).to_bytes(3, "big") + value


def rebuild(data, package):
    """Write every content package's system items again, keeping each picture where it is. package(n, pack, umid)
    returns the items before the picture and the items after it."""
    result, items = bytearray(data), list(klvs(data))
    n = 0
    for at, picture in enumerate(items):
        if picture.key[8:13] != bytes.fromhex("0d01030115"):
            continue
        first = max(i for i in range(at) if items[i].key.endswith(SYSTEM_PACK))
        end = at + 1
        while items[end].key[4:7] == FILL[4:7] and items[end].key[8:] == FILL[8:]:
            end += 1
        pack, umid = items[first], items[first + 1]
        assert pack.end - pack.value == 57 and umid.end - umid.value == 35
        written = package(n, bytearray(data[pack.value:pack.end]), data[umid.value:umid.end])
        for area, start, stop in zip(written, (pack.start, picture.end), (picture.start, items[end].start)):
            if area is None:
                continue
            area = b"".join(area)
            rest = stop - start - len(area)
            assert rest == 0 or rest >= 20, "no room for these items"
            result[start:stop] = area + (FILL + b"\x83" + (rest - 20).to_bytes(3, "big") + bytes(rest - 20) if rest else b"")
        n += 1
    assert n == 4 and len(result) == len(data)
    return bytes(result)


def clock_table(rate, start, label):
    """Each state a file's timecode can be in, on the master side and the fix side, with its outcome stated here.

    The rule: one valid programme clock; no system items, or one CP system metadata pack that may be followed by one
    package metadata set; each holds exactly what it advertises, alike in every package; every stamp names its frame."""
    base, drop = -(-int(rate.split("/")[0]) // int((rate + "/1").split("/")[1])), ";" in start
    high = base > 60
    matched, conflicting = (UNCHECKED, UNCHECKED) if high else (None, DISAGREES)
    codec = dict(codec="prores_ks", profile="3", pixel="yuv422p10le") if high else {}
    written = "01:00:00:00" if high else start
    original = encode("plain.mxf", 4, rate, written, **codec).read_bytes()
    donor = encode("fix.mxf", 4, rate, written, fix=True, **codec)
    packs = [k for k in klvs(original) if k.key.endswith(SYSTEM_PACK)]
    right = [bytes(original[k.value + 41:k.value + 45]) for k in packs]
    following = labels(start, base, drop)
    counted = [next(following) for _ in range(7)]
    text = lambda parts: ("%02d:%02d:%02d" + (";" if drop else ":") + ("%03d" if high else "%02d")) % parts
    assert (text(counted[0]), text(counted[3])) == (start, label)
    if high:
        wrong = [bytes([value[0], value[1] ^ 1]) + value[2:] for value in right]
    else:
        assert right == [smpte(value, base, drop) for value in counted[:4]], "FFmpeg and this encoder disagree"
        wrong = [smpte(value, base, drop) for value in counted[2:6]]
    contents = {"match": lambda n: b"\x81" + right[n] + bytes(12), "conflict": lambda n: b"\x81" + wrong[n] + bytes(12),
                "zero": lambda n: bytes(17), "other type": lambda n: b"\x82" + right[n] + bytes(12),
                "no type": lambda n: b"\0" + right[n] + bytes(12), "type only": lambda n: b"\x81" + bytes(16)}
    rows = []

    def add(name, why, data, begins=start):
        rows.append((name, why, data, begins))

    def layout(name, why, before, after=None):
        if after and high:
            return  # too little fill follows these ProRes pictures to hold another item
        after = after or (lambda n, pack, umid: None)
        add(name, why, rebuild(original, lambda n, pack, umid: (before(n, pack, umid), after(n, pack, umid))))

    # Stamps: advertised or not, by content, in every package or in one.
    where = {"every frame": range(4), "the first frame": (0,), "the last frame": (3,)}
    outcomes = {("user", True, "every"): dict(zip(contents, (matched, conflicting, UNREADABLE, UNREADABLE, UNREADABLE, conflicting))),
                ("user", False, "every"): dict(zip(contents, (UNREADABLE, UNREADABLE, None, UNREADABLE, UNREADABLE, UNREADABLE))),
                ("user", True, "one"): dict(zip(contents, (matched, conflicting, UNREADABLE, UNREADABLE, UNREADABLE, conflicting))),
                ("user", False, "one"): dict.fromkeys(contents, UNREADABLE),
                ("creation", True, "every"): dict(zip(contents, (matched, conflicting, UNREADABLE, UNREADABLE, UNREADABLE, conflicting))),
                ("creation", False, "every"): dict(zip(contents, (UNREADABLE, UNREADABLE, matched, UNREADABLE, UNREADABLE, UNREADABLE))),
                ("creation", True, "one"): dict(zip(contents, (UNREADABLE, UNREADABLE if high else DISAGREES, UNREADABLE, UNREADABLE,
                                                               UNREADABLE, UNREADABLE if high else DISAGREES))),
                ("creation", False, "one"): dict(zip(contents, (UNREADABLE, UNREADABLE, matched, UNREADABLE, UNREADABLE, UNREADABLE)))}
    for field, at, bit in (("user", 40, 0x10), ("creation", 23, 0x20)):
        for advertised in (True, False):
            for place, frames in where.items():
                for content, value in contents.items():
                    def before(n, pack, umid):
                        if n in frames:
                            pack[0] = pack[0] | bit if advertised else pack[0] & ~bit
                            pack[at:at + 17] = value(n)
                        return system("04010100", bytes(pack)), system(SET, umid, "0243")
                    layout(f"{field} stamp {'set' if advertised else 'clear'}, {content}, {place}",
                           outcomes[field, advertised, "every" if len(frames) == 4 else "one"][content], before)

    # The pack: its key, length and the other bits it advertises.
    def pack_as(item="04010100", size=57, kind="0205", version=1, bits=0, frames=range(4)):
        def before(n, pack, umid):
            pack[0] ^= bits
            value = (bytes(pack) + b"\0")[:size] if n in frames else bytes(pack)
            return system(item, value, kind, version), system(SET, umid, "0243")
        return before
    layout("pack version", matched, pack_as(version=2))
    for item in ("04010102", "04010200", "04020100", "14010100", "14020100"):
        layout("leading item " + item, UNREADABLE, pack_as(item))
    layout("leading set in place of the pack", UNREADABLE, pack_as(kind="0243"))
    for size in (0, 40, 45, 56, 58):
        layout(f"pack of {size} bytes", UNREADABLE, pack_as(size=size))
    for frames, place in (((0,), "first"), ((3,), "last")):
        layout(f"58 bytes in the {place} pack", UNREADABLE, pack_as(size=58, frames=frames))
    for bits, why in ((0x80, UNREADABLE), (0x01, UNREADABLE), (0x40, matched), (0x08, matched), (0x04, matched), (0x02, matched)):
        layout(f"pack bit {bits:#04x}", why, pack_as(bits=bits))

    # The rate the pack states (ST 326). It decides which bit of a stamp marks the second frame of a pair.
    codes = {"24000/1001": 3, "24": 2, "25": 4, "30000/1001": 7, "30": 6, "48": 8, "50": 10, "60000/1001": 13, "60": 12, "100": 22, "120": 24}
    assert all(original[k.value + 1] == codes[rate] for k in packs), "FFmpeg and this table disagree"

    def rated(code, frames=range(4), stamped=True, marks=None):
        def before(n, pack, umid):
            if n in frames:
                pack[1] = code
                if marks is not None and n in (1, 2):  # the marks a reader at the stated rate would take the other way
                    pack[41 + marks] |= 0x80
            if not stamped:
                pack[0] &= ~0x10
                pack[40:57] = bytes(17)
            return system("04010100", bytes(pack)), system(SET, umid, "0243")
        return before
    for code in sorted({*codes.values(), 1, 0x3F, codes[rate] | 0x40, codes[rate] | 0x80} - {codes[rate]}):
        layout(f"pack rate {code:#04x}", AMBIGUOUS, rated(code))
    another = codes["60" if base != 60 else "50"]
    for frames, place in (((0,), "first"), ((3,), "last")):
        layout(f"another rate in the {place} pack", AMBIGUOUS, rated(another, frames))
        layout(f"no rate in the {place} pack", matched if base <= 30 else AMBIGUOUS, rated(0, frames))
    layout("no rate", matched if base <= 30 else AMBIGUOUS, rated(0))
    layout("no rate and no stamps", None, rated(0, stamped=False))
    layout("another rate and no stamps", AMBIGUOUS, rated(another, stamped=False))
    if base in (50, 60):
        layout("marks that name other frames at the pack's rate", AMBIGUOUS, rated(another, marks=1 if base == 50 else 3))
        layout("marks that would name other frames without a rate", AMBIGUOUS, rated(0, marks=1 if base == 50 else 3))
        layout("the same marks at the right rate", matched, rated(codes[rate], marks=1 if base == 50 else 3))

    # The package metadata set.
    def with_set(make):
        return lambda n, pack, umid: (system("04010100", bytes(pack)), *make(umid))
    for name, why, make in (
            ("no package set", matched, lambda umid: ()),
            ("empty package set", matched, lambda umid: (system("04010200", b"", "0243"),)),
            ("empty set that counts one item", UNREADABLE, lambda umid: (system(SET, b"", "0243"),)),
            ("set that counts no items and holds one", UNREADABLE, lambda umid: (system("04010200", umid, "0243"),)),
            ("set that counts two items and holds one", UNREADABLE, lambda umid: (system("04010202", umid, "0243"),)),
            ("set of two items", UNREADABLE, lambda umid: (system("04010202", umid + umid, "0243"),)),
            ("set with another item", UNREADABLE, lambda umid: (system(SET, b"\x88" + umid[1:], "0243"),)),
            ("set with a short item", UNREADABLE, lambda umid: (system(SET, umid[:-1], "0243"),)),
            ("control set in its place", UNREADABLE, lambda umid: (system("04010401", umid, "0243"),)),
            ("another package's UMID", "system item source package UMID mismatch",
             lambda umid: (system(SET, umid[:-1] + bytes([umid[-1] ^ 1]), "0243"),))):
        layout(name, why, with_set(make))

    # Any further system item, anywhere in the package, with a clock that disagrees or with nothing at all.
    def clash(n, pack):
        pack = bytearray(pack)
        pack[40:57] = contents["conflict"](n)
        return bytes(pack)
    further = {"second CP pack": lambda n, pack: system("04010100", clash(n, pack), version=2),
               "CP pack of another kind": lambda n, pack: system("04010102", clash(n, pack)),
               "GC item": lambda n, pack: system("14010100", clash(n, pack)),
               "GC set": lambda n, pack: system("14020100", bytes(20), "0253"),
               "CP control set": lambda n, pack: system("04010400", b"", "0243")}
    for name, item in further.items():
        for place in range(3):
            def before(n, pack, umid):
                usual = [system("04010100", bytes(pack)), system(SET, umid, "0243")]
                return usual[:place] + [item(n, pack)] + usual[place:]
            # A conflict in a pack that leads and has the known key is seen before the rest is found unreadable.
            seen = name == "second CP pack" and place == 0 and not high
            layout(f"{name} {('before the pack', 'before the set', 'after the set')[place]}", DISAGREES if seen else UNREADABLE, before)
        layout(name + " after the picture", UNREADABLE, pack_as(), lambda n, pack, umid: (item(n, pack),))
    layout("exact pack behind another leading item", UNREADABLE,
           lambda n, pack, umid: (system("04010102", bytes(pack)), system("04010100", clash(n, pack))))
    layout("package set after the picture", UNREADABLE, lambda n, pack, umid: (system("04010100", bytes(pack)),),
           lambda n, pack, umid: (system(SET, umid, "0243"),))

    # The programme clock.
    items = list(klvs(original))
    clocks = [i for i, k in enumerate(items) if k.key.endswith(bytes.fromhex("01011400"))]
    assert len(clocks) == 2 and all(items[i - 2].key.endswith(bytes.fromhex("01013b00")) for i in clocks)

    def clock(tag, code, value, up=0):
        data = bytearray(original)
        for i in clocks:
            struct.pack_into(code, data, property_offset(original, items[i - up], tag), *value)
        assert bytes(data) != original
        return bytes(data)
    day = base * 86400 - (base // 15 * 1296 if drop else 0)
    for name, data in (("half the base", clock(0x1502, ">H", (base // 2,))), ("no base", clock(0x1502, ">H", (0,))),
                       ("another base", clock(0x1502, ">H", (base + 1,))), ("a drop-frame flag of 2", clock(0x1503, ">B", (2,))),
                       ("a start past midnight", clock(0x1501, ">Q", (day,))), ("a track origin", clock(0x4B02, ">Q", (1,), 2)),
                       ("a track at another rate", clock(0x4B01, ">II", (base + 1, 1), 2))):
        add("programme with " + name, AMBIGUOUS, data, None)
    # A second timecode track: the programme also lists the file package's own. Header fill gives up the room.
    package = entry(original, "01013600")
    space = next(k for k in items if k.start > package.start and k.key == FILL)
    listed = property_offset(original, package, 0x4403)
    count = struct.unpack_from(">I", original, listed)[0]
    end = listed + 8 + 16 * count
    other = property_offset(original, entry(original, "01013700"), 0x4403) + 8
    body = (original[package.value:listed - 2] + struct.pack(">HII", 8 + 16 * (count + 1), count + 1, 16) +
            original[listed + 8:end] + original[other:other + 16] + original[end:package.end])
    grown = package.key + b"\x82" + struct.pack(">H", len(body)) + body
    rest = space.end - package.start - len(grown) - (space.start - package.end) - 20
    two = (original[:package.start] + grown + original[package.end:space.start] + FILL + b"\x83" + rest.to_bytes(3, "big") +
           bytes(rest) + original[space.end:])
    assert len(two) == len(original)
    number = property_offset(two, list(klvs(two))[clocks[1] - 2], 0x4801)  # the shared track needs a number of its own
    add("programme with two timecode tracks", AMBIGUOUS, two[:number] + struct.pack(">I", 9) + two[number + 4:], None)
    # Drop-frame counts exist only at 1000/1001 rates. Without the flag there, the stamps' own flag disagrees.
    add("programme with the other drop-frame flag", DISAGREES if drop else AMBIGUOUS, clock(0x1503, ">B", (0 if drop else 1,)),
        ANY if drop else None)
    add("programme two frames later", conflicting, advance_programme(original, 2), text(counted[2]))
    longer = bytearray(advance_programme(original, 2))
    longer[packs[-1].start + 16:packs[-1].end] = b"\x82\0\x3a" + original[packs[-1].value:packs[-1].end] + b"\0"
    add("programme two frames later, one unreadable pack", UNREADABLE if high else DISAGREES, bytes(longer), text(counted[2]))

    def check(row):
        name, why, data, begins = row
        folder = WORK / f"row-{rows.index(row)}"
        folder.mkdir()
        master = folder / "master.mxf"
        master.write_bytes(data)
        try:
            if why is None:
                usable(master, donor, begins, label)
            elif why in (DISAGREES, UNREADABLE, UNCHECKED, AMBIGUOUS):
                frames_only(why, master, donor, begins, label)
            else:
                for command in (("inspect", master), ("tc", master, label)):
                    refused(why, *command, status=3)
            assert not list(folder.glob(".media-patch-*")), "a staging file was left behind"
        except Exception as error:  # report every row, then fail the group
            return f"FAIL {name}: expected {why or 'usable'}: {str(error) or repr(error)}"[:600]
        finally:
            for path in folder.iterdir():
                path.unlink()
        return None

    assert len({row[0] for row in rows}) == len(rows)
    with ThreadPoolExecutor(6) as pool:
        failed = [line for line in pool.map(check, rows) if line]
    print(*failed, sep="\n")
    print(f"{len(rows) - len(failed)} of {len(rows)} timecode states passed at {rate}")
    assert not failed


# Recorded from DaVinci Resolve 21.2.2 MXF OP1a exports: rate, programme start, and stamps by frame.
RESOLVE_STAMPS = (
    ("24000/1001", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001",
     24: "00010001", 25: "01010001", 47: "23010001", 48: "00020001", 71: "23020001"}),
    ("24000/1001", "10:00:00:07", {0: "07000010", 1: "08000010", 2: "09000010", 11: "18000010", 16: "23000010",
     17: "00010010", 18: "01010010", 23: "06010010", 40: "23010010", 41: "00020010", 42: "01020010", 64: "23020010",
     71: "06030010"}),
    ("24000/1001", "23:59:59:02", {0: "02595923", 1: "03595923", 2: "04595923", 11: "13595923", 21: "23595923",
     22: "00000024", 23: "01000024", 45: "23000024", 46: "00010024", 47: "01010024", 69: "23010024", 71: "01020024"}),
    ("24", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001", 24: "00010001",
     25: "01010001", 47: "23010001", 48: "00020001", 71: "23020001"}),
    ("24", "10:00:00:07", {0: "07000010", 1: "08000010", 2: "09000010", 11: "18000010", 16: "23000010", 17: "00010010",
     18: "01010010", 23: "06010010", 40: "23010010", 41: "00020010", 42: "01020010", 64: "23020010", 71: "06030010"}),
    ("24", "23:59:59:02", {0: "02595923", 1: "03595923", 2: "04595923", 11: "13595923", 21: "23595923", 22: "00000024",
     23: "01000024", 45: "23000024", 46: "00010024", 47: "01010024", 69: "23010024", 71: "01020024"}),
    ("25", "10:00:00:00", {0: "00000010", 1: "01000010", 2: "02000010", 11: "11000010", 23: "23000010", 24: "24000010",
     25: "00010010", 26: "01010010", 49: "24010010", 50: "00020010", 71: "21020010"}),
    ("25", "10:00:00:13", {0: "13000010", 1: "14000010", 2: "15000010", 11: "24000010", 12: "00010010", 13: "01010010",
     23: "11010010", 36: "24010010", 37: "00020010", 38: "01020010", 61: "24020010", 71: "09030010"}),
    ("25", "23:59:59:03", {0: "03595923", 1: "04595923", 2: "05595923", 11: "14595923", 21: "24595923", 22: "00000024",
     23: "01000024", 46: "24000024", 47: "00010024", 48: "01010024", 71: "24010024"}),
    ("30000/1001", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001",
     29: "29000001", 30: "00010001", 31: "01010001", 59: "29010001", 60: "00020001", 71: "11020001"}),
    ("30000/1001", "01:00:59:17", {0: "17590001", 1: "18590001", 2: "19590001", 11: "28590001", 12: "29590001",
     13: "00000101", 14: "01000101", 23: "10000101", 42: "29000101", 43: "00010101", 44: "01010101", 71: "28010101"}),
    ("30000/1001", "23:59:59:05", {0: "05595923", 1: "06595923", 2: "07595923", 11: "16595923", 23: "28595923",
     24: "29595923", 25: "00000024", 26: "01000024", 54: "29000024", 55: "00010024", 56: "01010024", 71: "16010024"}),
    ("30000/1001", "01:00:00;00", {0: "40000001", 1: "41000001", 2: "42000001", 11: "51000001", 23: "63000001",
     29: "69000001", 30: "40010001", 31: "41010001", 59: "69010001", 60: "40020001", 71: "51020001"}),
    ("30000/1001", "01:00:59;17", {0: "57590001", 1: "58590001", 2: "59590001", 11: "68590001", 12: "69590001",
     13: "42000101", 14: "43000101", 23: "52000101", 42: "41010101", 43: "42010101", 44: "43010101", 71: "40020101"}),
    ("30000/1001", "23:59:59;05", {0: "45595923", 1: "46595923", 2: "47595923", 11: "56595923", 23: "68595923",
     24: "69595923", 25: "40000024", 26: "41000024", 54: "69000024", 55: "40010024", 56: "41010024", 71: "56010024"}),
    ("48", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001", 39: "39000001",
     40: "00000001", 47: "07000001", 48: "00010001", 49: "01010001", 67: "19010001"}),
    ("48", "10:00:00:31", {0: "31000010", 1: "32000010", 2: "33000010", 8: "39000010", 9: "00000010", 11: "02000010",
     16: "07000010", 17: "00010010", 18: "01010010", 23: "06010010", 56: "39010010", 57: "00010010", 67: "02020010"}),
    ("48", "23:59:59:15", {0: "15595923", 1: "16595923", 2: "17595923", 11: "26595923", 23: "38595923", 24: "39595923",
     25: "00595923", 32: "07595923", 33: "00000024", 34: "01000024", 67: "34000024"}),
    ("50", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001", 39: "39000001",
     40: "00000001", 49: "09000001", 50: "00010001", 51: "01010001", 71: "21010001"}),
    ("50", "10:00:00:33", {0: "33000010", 1: "34000010", 2: "35000010", 6: "39000010", 7: "00000010", 11: "04000010",
     16: "09000010", 17: "00010010", 18: "01010010", 23: "06010010", 56: "39010010", 57: "00010010", 71: "04020010"}),
    ("50", "23:59:59:15", {0: "15595923", 1: "16595923", 2: "17595923", 11: "26595923", 23: "38595923", 24: "39595923",
     25: "00595923", 34: "09595923", 35: "00000024", 36: "01000024", 71: "36000024"}),
    ("60000/1001", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001",
     39: "39000001", 40: "00000001", 59: "19000001", 60: "00010001", 61: "01010001", 71: "11010001"}),
    ("60000/1001", "01:00:59:37", {0: "37590001", 1: "38590001", 2: "39590001", 3: "00590001", 11: "08590001",
     22: "19590001", 23: "00000101", 24: "01000101", 62: "39000101", 63: "00000101", 71: "08000101"}),
    ("60000/1001", "23:59:59:25", {0: "25595923", 1: "26595923", 2: "27595923", 11: "36595923", 14: "39595923",
     15: "00595923", 23: "08595923", 34: "19595923", 35: "00000024", 36: "01000024", 71: "36000024"}),
    ("60000/1001", "01:00:00;00", {0: "40000001", 1: "41000001", 2: "42000001", 11: "51000001", 23: "63000001",
     39: "79000001", 40: "40000001", 59: "59000001", 60: "40010001", 61: "41010001", 71: "51010001"}),
    ("60000/1001", "01:00:59;37", {0: "77590001", 1: "78590001", 2: "79590001", 3: "40590001", 11: "48590001",
     22: "59590001", 23: "44000101", 24: "45000101", 62: "43000101", 63: "44000101", 71: "52000101"}),
    ("60000/1001", "23:59:59;25", {0: "65595923", 1: "66595923", 2: "67595923", 11: "76595923", 14: "79595923",
     15: "40595923", 23: "48595923", 34: "59595923", 35: "40000024", 36: "41000024", 71: "76000024"}),
    ("60", "01:00:00:00", {0: "00000001", 1: "01000001", 2: "02000001", 11: "11000001", 23: "23000001", 39: "39000001",
     40: "00000001", 59: "19000001", 60: "00010001", 61: "01010001", 71: "11010001"}),
    ("60", "10:00:00:41", {0: "01000010", 1: "02000010", 2: "03000010", 11: "12000010", 18: "19000010", 19: "00010010",
     20: "01010010", 23: "04010010", 58: "39010010", 59: "00010010", 71: "12010010"}),
    ("60", "23:59:59:25", {0: "25595923", 1: "26595923", 2: "27595923", 11: "36595923", 14: "39595923", 15: "00595923",
     23: "08595923", 34: "19595923", 35: "00000024", 36: "01000024", 71: "36000024"}),
)


def stamped(data, stamps, start, bits=0x5C):
    """The same file with Resolve's pack bits, these user stamps and this programme start."""
    data, packs = bytearray(data), [k for k in klvs(data) if k.key.endswith(SYSTEM_PACK)]
    assert len(packs) == len(stamps)
    for pack, stamp in zip(packs, stamps):
        data[pack.value] = bits
        data[pack.value + 40:pack.value + 57] = b"\x81" + stamp + bytes(12)
    clocks = [k for k in klvs(bytes(data)) if k.key.endswith(bytes.fromhex("01011400"))]
    assert len(clocks) == 2
    for clock in clocks:
        struct.pack_into(">Q", data, property_offset(bytes(data), clock, 0x1501), start)
    return bytes(data)


def first_frame(label, base, drop):
    h, m, s, f = label
    minutes = 60 * h + m
    return (minutes * 60 + s) * base + f - (base // 15 * (minutes - minutes // 10) if drop else 0)


def clock_resolve():
    """Resolve's own stamps at each rate, NDF and DF, from a round, an odd and a midnight-crossing start."""
    for rate, start, recorded in RESOLVE_STAMPS:
        base, drop = -(-int(rate.split("/")[0]) // int((rate + "/1").split("/")[1])), ";" in start
        following = labels(start, base, drop)
        names = [next(following) for _ in range(120)]
        if (0, 0, 0, 0) in names:  # Resolve counts on to hour 24 instead of starting the day again
            night = names.index((0, 0, 0, 0))
            names[night:] = [(h + 24, m, s, f) for h, m, s, f in names[night:]]
        for frame, stamp in recorded.items():
            assert counted(names[frame], base, drop).hex() == stamp, (rate, start, frame)
        count = 24
        if start.startswith("23"):  # cross midnight halfway
            skip = night - count // 2
            names, start = names[skip:], ("%02d:%02d:%02d" + (";" if drop else ":") + "%02d") % names[skip]
        original = encode("resolve.mxf", count, rate, start).read_bytes()
        donor = encode("resolve-fix.mxf", 4, rate, start, fix=True)
        stamps = [counted(name, base, drop) for name in names[:count]]
        begins = first_frame(names[0], base, drop)
        text = lambda parts: ("%02d:%02d:%02d" + (";" if drop else ":") + "%02d") % parts
        master = write("resolve-master.mxf", stamped(original, stamps, begins))
        # Labels end at midnight. The frames after it are still placed by number.
        ends = "Master timecode does not cover every displayed frame. The output retains the existing coverage."
        ends = ends if start.startswith("23") else None
        usable(master, donor, start, text(names[3]), ends)

        def outcome(why, stamps, start=begins, bits=0x5C, rate_code=None):
            data = bytearray(stamped(original, stamps, start, bits))
            if rate_code is not None:
                for pack in (k for k in klvs(bytes(data)) if k.key.endswith(SYSTEM_PACK)):
                    data[pack.value + 1] = rate_code
            path = write("resolve-changed.mxf", data)
            frames_only(why, path, donor, ANY, text(names[3]))
        day = base * 86400 - (base // 15 * 1296 if drop else 0)
        for shift in (1, 2, 12, 40, base, day - 1, day - 40):
            outcome(DISAGREES, stamps, (begins + shift) % day)
        if start.startswith("23"):
            wrapped = [counted((h % 24, m, s, f), base, drop) for h, m, s, f in names[:count]]
            usable(write("resolve-wrapped.mxf", stamped(original, wrapped, begins)), donor, start, text(names[3]), ends)
            for at, hour in ((count // 2, 0x25), (count // 2, 0x23), (0, 0x24), (count // 2 - 1, 0x00)):
                other = [bytearray(stamp) for stamp in stamps]
                other[at][3] = hour
                outcome(DISAGREES, other)
            # A programme that starts the day itself has no hour 24.
            outcome(DISAGREES, [counted((24, *name[1:]), base, drop) for name in ((0, 0, 0, f) for f in range(count))], 0)
        for frame in (0, 11, count - 1):
            later = list(stamps)
            later[frame] = counted(names[(frame + 1) % count], base, drop)
            outcome(DISAGREES, later)
            for byte, bit in ((0, 0x40), *(((1, 0x80), (3, 0x80)) if base in (48, 50, 60) else ())):
                if (byte, base) in ((1, 50), (3, 48), (3, 60)):
                    continue  # a flag of another kind at this rate
                marked = [bytearray(stamp) for stamp in stamps]
                marked[frame][byte] ^= bit
                outcome(DISAGREES, marked)
        if base > 30:
            for half in (0, 1):  # half in Resolve's form, half in the standard one
                standard = [smpte(name, base, drop) for name in names[:count]]
                mixed = [(standard if (frame < 12) == half else stamps)[frame] for frame in range(count)]
                outcome(DISAGREES, mixed)
            outcome(AMBIGUOUS, stamps, rate_code=0)
        outcome(AMBIGUOUS, stamps, rate_code=0x3F)
        outcome(UNREADABLE, stamps, bits=0x4C)
        for path in WORK.glob("resolve*.mxf"):
            path.unlink()
        print("PASS Resolve timecode", rate, start, flush=True)


def clock_single():
    """One stamp above 30 fps can be one frame's in the standard form and another's in Resolve's. Then it names neither."""
    for rate, base, drop in (("48", 48, False), ("50", 50, False), ("60000/1001", 60, False), ("60000/1001", 60, True), ("60", 60, False)):
        text = lambda label: ("%02d:%02d:%02d" + (";" if drop else ":") + "%02d") % label
        donor = encode("single-fix.mxf", 4, rate, text((1, 0, 0, 0)), fix=True)
        for count in (1, 2):
            original = encode(f"single-{count}.mxf", count, rate, text((1, 0, 0, 0))).read_bytes()
            for frame in (0, 1, 2, 3, 38, base - 2, base - 1):
                names = [(1, 0, (frame + i) // base, (frame + i) % base) for i in range(count)]
                stamps, label = [smpte(name, base, drop) for name in names], text(names[0])
                # Resolve writes these bytes for the frame whose number is half of this one, and for the one 40 later.
                resolve = [n for n in range(base) if counted((1, 0, 0, n), base, drop) == stamps[0]]
                assert bool(set(resolve) - {frame}) == (frame % 2 == 0), (frame, resolve)
                master = write("single-master.mxf", stamped(original, stamps, first_frame(names[0], base, drop)))
                seen = json.loads(ok(CLI, "--json", "inspect", master))["result"]
                output = WORK / "single-out.mxf"
                cut = ("--duration", "1f", "--full-decode", output)
                if count == 1 and frame % 2 == 0:
                    assert seen.get("master_timecode_warning") == AMBIGUOUS, (rate, label, seen)
                    refused(AMBIGUOUS, "tc", master, label, status=3)
                    refused(AMBIGUOUS, "splice", "-i", master, "-patch", donor, "--in", label, *cut, status=3, output=output)
                    refused(AMBIGUOUS, "splice", "-i", donor, "-patch", master, "--in", "0", "--source-in", label, *cut,
                            status=3, output=output)
                else:
                    assert "master_timecode_warning" not in seen, (rate, count, label, seen)
                    assert json.loads(ok(CLI, "--json", "tc", master, label))["result"]["frame"] == 0
                ok(CLI, "splice", "-i", master, "-patch", donor, "--in", "0", *cut)
                assert coded_pictures(output) == coded_pictures(donor)[:1] + coded_pictures(master)[1:]
                output.unlink()
        for path in WORK.glob("single*.mxf"):
            path.unlink()
        print("PASS one-frame timecode", rate, "drop" if drop else "non-drop", flush=True)


def clock_readings():
    """Every start in a second against every start the programme can state there, in both forms and at three lengths.

    The expected outcome comes from listing all clocks whose stamps are these, in either form. Timecode is used only
    when every one of them is the programme's."""
    for rate, drop in (("48", False), ("50", False), ("60", False), ("60000/1001", True)):
        base = -(-int(rate.split("/")[0]) // int((rate + "/1").split("/")[1]))
        second = (0, 1, 0) if drop else (1, 0, 5)  # the first second of a drop-frame minute has no frames 0 to 3
        lowest, zero = (4 if drop else 0), first_frame((*second, 4 if drop else 0), base, drop)

        def name(number):  # frames counted from the first one of this second
            h, m, s = second
            number += lowest
            return h, m, s + number // base, number % base
        size = base - lowest
        for count in (1, 2, 11):
            original = encode("readings.mxf", count, rate, "01:00:00;00" if drop else "01:00:00:00").read_bytes()
            forms = {form: {at: tuple(form(name(at + i), base, drop) for i in range(count)) for at in range(size)}
                     for form in (smpte, counted)}
            jobs = []
            for form, starts in forms.items():
                for true, stamps in starts.items():
                    others = {at for table in forms.values() for at, value in table.items() if value == stamps}
                    for stated in range(size):
                        near = stated == true or (stated - true) in (1, -1, 2, 40, -40, true + lowest) or not (stated * 7 + true) % 11
                        if near:
                            good = others == {stated}
                            jobs.append((form is counted, true, stated, stamps, good))
            assert any(job[4] for job in jobs if job[0]) and (count > 1 or any(not job[4] and job[1] == job[2] for job in jobs if job[0]))

            def check(job):
                plain, true, stated, stamps, good = job
                path = WORK / f"readings-{int(plain)}-{true}-{stated}.mxf"
                path.write_bytes(stamped(original, stamps, zero + stated))
                try:
                    seen = json.loads(ok(CLI, "--json", "inspect", path))["result"]
                finally:
                    path.unlink()
                return None if ("master_timecode_warning" not in seen) == good else (rate, count, *job[:3], good)
            with ThreadPoolExecutor(6) as pool:
                wrong = [line for line in pool.map(check, jobs) if line]
            assert not wrong, (len(wrong), wrong[:8])
            (WORK / "readings.mxf").unlink()
            print(f"PASS {len(jobs)} readings of {count} stamps at {rate}", flush=True)


def clock_sound():
    """Sound placed by the Broadcast WAVE time reference also relies on the programme clock."""
    def without_type(data):
        data = bytearray(data)
        for item in klvs(bytes(data)):
            if item.key.endswith(SYSTEM_PACK):
                data[item.value + 40] = 0
        return bytes(data)

    def without_base(data):
        data = bytearray(data)
        for item in klvs(bytes(data)):
            if item.key.endswith(bytes.fromhex("01011400")):
                struct.pack_into(">H", data, property_offset(data, item, 0x1502), 0)
        return bytes(data)
    clean, output = encode("sound.mxf", 9, sound=True), WORK / "sound-out.mxf"
    bext = b"bext" + struct.pack("<I", 346) + bytes(338) + struct.pack("<Q", 3600 * 48000 + 1920)
    samples = bytes(range(1, 241)) * 8
    chunks = (b"WAVE" + bext + b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, 48000, 144000, 3, 24) +
              b"data" + struct.pack("<I", len(samples)) + samples)
    wave = write("fix.wav", b"RIFF" + struct.pack("<I", len(chunks)) + chunks)
    route = ("-audio", wave, "-map-a", "1.1=1.1")
    ok(CLI, "audio", "-i", clean, *route, "-at", "bext", output)
    placed = output.read_bytes()
    output.unlink()
    for why, damage in ((UNREADABLE, without_type), (AMBIGUOUS, without_base)):
        damaged = write("sound-damaged.mxf", damage(clean.read_bytes()))
        for at in ("bext", "01:00:00:01"):
            refused(why, "audio", "-i", damaged, *route, "-at", at, output, status=3, output=output)
        ok(CLI, "audio", "-i", damaged, *route, "-at", "1", output)
        assert output.read_bytes() == damage(placed)
        output.unlink()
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
        for mask in (1 << bit for bit in range(32) if (digits | drop | field) >> bit & 1):
            refused(DISAGREES, "tc", flipped(mask, stamps[-1:]), label, status=3)
        print("PASS timecode flags", rate, flush=True)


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
    "clock-coverage": clock_coverage, "clock-offset": clock_offset, "clock-flags": clock_flags, "clock-sound": clock_sound,
    "clock-resolve": clock_resolve, "clock-readings": clock_readings, "clock-single": clock_single,
    "clock-25": lambda: clock_table("25", "01:00:00:00", "01:00:00:03"),
    "clock-48": lambda: clock_table("48", "01:00:00:00", "01:00:00:03"),
    "clock-50": lambda: clock_table("50", "01:00:00:00", "01:00:00:03"),
    "clock-2997df": lambda: clock_table("30000/1001", "00:00:59;29", "00:01:00;04"),
    "clock-5994df": lambda: clock_table("60000/1001", "00:00:59;59", "00:01:00;06"),
    "clock-60": lambda: clock_table("60", "01:00:00:00", "01:00:00:03"),
    "clock-100": lambda: clock_table("100", "01:00:00:000", "01:00:00:003"),
    "clock-120": lambda: clock_table("120", "01:00:00:000", "01:00:00:003"),
    "fuzz-1": lambda: fuzz(1), "fuzz-2": lambda: fuzz(2), "fuzz-3": lambda: fuzz(3), "fuzz-4": lambda: fuzz(4),
}
if __name__ == "__main__":
    WORK.mkdir()
    GROUPS[GROUP]()
    print("PASS group", GROUP)
