# SPDX-License-Identifier: GPL-3.0-only
"""Laboratory checks for MXF pictures that Hot/Splice compares without decoding them.

    mxf_coded.py BUILD_DIRECTORY WORK GROUP BMX_BIN
Each group makes its own files with system FFmpeg 9.0.2 and BBC bmx 1.6. The expected result comes from this file's
own KLV and picture header walk and from system FFmpeg's decoder, never from Hot/Splice."""
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mxf_wide as wide
from mxf_wide import BMX, CLI, GROUP, WORK, analysed, ok, outside_pictures, picture_fix, refused, run, sound_fix, sound_values, wave
from mxf_reader import klvs, property_offset

PICTURE = bytes.fromhex("0d01030115")
INDEX = bytes.fromhex("0d0102010110")
PARTITION = bytes.fromhex("0d01020101")


def pictures(data):
    return [data[item.value:item.end] for item in klvs(data) if item.key[8:13] == PICTURE]


def index_entries(data):
    """Every stored index entry, as (display offset, key offset, flags, stream offset). Repeated segments have to agree."""
    entries = {}
    for item in klvs(data):
        if item.key[8:14] != INDEX:
            continue
        start = int.from_bytes(data[property_offset(data, item, 0x3F0C):][:8], "big")
        try:
            at = property_offset(data, item, 0x3F0A)
        except AssertionError:
            continue  # every picture has the same length, so there are no entries
        count, stride = struct.unpack_from(">II", data, at)
        for i in range(count):
            entry = struct.unpack_from(">bbBQ", data, at + 8 + i * stride)
            assert entries.setdefault(start + i, entry) == entry
    return [entries[i] for i in range(len(entries))]


def entry_place(data, unit):
    """Where the first stored copy of an index entry is in the file."""
    for item in klvs(data):
        if item.key[8:14] != INDEX:
            continue
        start = int.from_bytes(data[property_offset(data, item, 0x3F0C):][:8], "big")
        at = property_offset(data, item, 0x3F0A)
        count, stride = struct.unpack_from(">II", data, at)
        if start <= unit < start + count:
            return at + 8 + (unit - start) * stride
    raise AssertionError(unit)


def shown(path, first=None, count=None, rate=None):
    """The decoded pictures in display order, as system FFmpeg shows them."""
    seek = [] if first is None else ["-ss", f"{(first + .25) / rate:.6f}"]
    limit = [] if count is None else ["-frames:v", count]
    lines = ok("ffmpeg", "-nostdin", "-v", "error", "-xerror", *seek, "-i", path, "-map", "0:v", *limit, "-fps_mode", "passthrough",
               "-f", "framemd5", "-").decode().splitlines()
    return [line.split(",")[5].strip() for line in lines if line and line[0] != "#"]


def splice(before, fix, edits):
    made = list(before)
    for edit in edits:
        count = edit["end"] - edit["first"]
        made[edit["first"]:edit["end"]] = fix(edit["donor"])[edit["donor_first"]:][:count]
    return made


def check(name, master, edits, rate, seeks=(), checker=False, clock=False):
    """Run the edits through every route and compare the result with one built here from the inputs alone."""
    output, plan = WORK / f"{name}-output.mxf", WORK / f"{name}.plan.json"
    output.unlink(missing_ok=True)
    fixes = WORK / f"{name}-fixes.json"
    fixes.write_text(json.dumps([{**edit, "donor": str(edit["donor"])} for edit in edits]))
    single = len(edits) == 1
    if single:
        edit = edits[0]
        plan.write_bytes(ok(CLI, "plan", master, edit["donor"], edit["first"], edit["end"], edit["donor_first"]))
    else:
        plan.write_bytes(ok(CLI, "plan-many", master, fixes))
    preview = json.loads(ok(CLI, "--json", "--dry-run", "apply", plan, output))["result"]
    assert preview.get("levels_note_code") == "no_decoder", preview
    text = json.loads(ok(CLI, "--json", "apply", *(["--picture-check", "ffmpeg"] if checker else []), plan, output))["result"]
    assert text["verification"] == "coded-pictures" and text["decoded_frames"] == 0, text
    assert text.get("levels_note_code") == "no_decoder", text
    if checker:
        assert "picture_check" in text, text
    original, made = master.read_bytes(), output.read_bytes()
    read = lambda path: path.read_bytes()
    wanted = splice(pictures(original), lambda p: pictures(read(p)), edits)
    if clock:
        assert "keep the master's timecode" in text.get("picture_timecode", ""), text
        wanted = with_clocks_of(wanted, pictures(original), [i for edit in edits for i in range(edit["first"], edit["end"])])
    assert pictures(made) == wanted, name
    before, after = index_entries(original), index_entries(made)
    count = len(pictures(original))
    leads = splice([e[:3] for e in before[:count]], lambda p: [e[:3] for e in index_entries(read(p))], edits)
    assert [e[:3] for e in after[:count]] == leads and [e[:3] for e in after[count:]] == [e[:3] for e in before[count:]], name
    assert outside_pictures(master) == outside_pictures(output), name
    decoded = splice(shown(master), shown, edits)
    assert shown(output) == decoded, name
    for frame in seeks:
        assert shown(output, frame, 1, rate) == [decoded[frame]], (name, "seek", frame)
    a, b = analysed(master), analysed(output)
    assert len(a) == len(b) and [x[:2] for x in a] == [y[:2] for y in b] and sum(x != y for x, y in zip(a, b)) == 1, (name, a, b)
    ok(CLI, "verify", plan, output)
    if single:
        direct = WORK / f"{name}-direct.mxf"
        ok(CLI, "-i", master, "-patch", edits[0]["donor"], "-at", edits[0]["first"], direct) if not edits[0]["donor_first"] and \
            len(pictures(read(edits[0]["donor"]))) == edits[0]["end"] - edits[0]["first"] else direct.write_bytes(made)
        assert direct.read_bytes() == made
        direct.unlink()
    print("PASS", name, f"length {len(made) - len(original):+d}", flush=True)
    return plan, output


# XDCAM ---------------------------------------------------------------------------------------

# size, rate, pixel format, megabits, interlaced, raw2bmx input
XDCAM = {"1080i25": ("1920x1080", "25", "yuv422p", 50, True, "--mpeg2lg_422p_hl_1080i"),
         "1080i2997": ("1920x1080", "30000/1001", "yuv422p", 50, True, "--mpeg2lg_422p_hl_1080i"),
         "1080p23976": ("1920x1080", "24000/1001", "yuv422p", 50, False, "--mpeg2lg_422p_hl_1080p"),
         "720p5994": ("1280x720", "60000/1001", "yuv422p", 50, False, "--mpeg2lg_422p_hl_720p"),
         "1080i25-35": ("1440x1080", "25", "yuv420p", 35, True, "--mpeg2lg_mp_h14_1080i"),
         "1080p25-420": ("1920x1080", "25", "yuv420p", 35, False, "--mpeg2lg_mp_hl_1920_1080p")}


def seconds(rate):
    number, _, scale = rate.partition("/")
    return int(number) / int(scale or 1)


def mpeg(kind, frames, fix, group=13, between=2, closed=True, megabits=None, extra=(), tone=""):
    """Encoder arguments for one XDCAM style stream."""
    size, rate, pixel, usual, fields, _ = XDCAM[kind]
    bits = f"{megabits or usual}M"
    graph = (f"testsrc2=size={size}:rate={rate},noise=alls=5:allf=t" + (",negate" if fix else "") + tone +
             (",setfield=tff" if fields else "") + ",setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")
    flags = "+".join(["", *(["ildct", "ilme"] if fields else []), *(["cgop"] if closed else []), "bitexact"])
    return (["-f", "lavfi", "-i", graph],
            ["-frames:v", frames, "-threads:v", 1, "-c:v", "mpeg2video", "-pix_fmt", pixel, "-b:v", bits, "-minrate", bits, "-maxrate", bits,
             "-bufsize", 17825792, "-rc_init_occupancy", 13000000, "-g", group, "-bf", between, "-sc_threshold", 1000000000, "-flags", flags,
             *(["-field_order", "tt"] if fields else []), "-aspect", "16:9", "-qmin", 1, "-qmax", 28, "-non_linear_quant", 1,
             "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", *extra])


def xdcam(name, kind, frames, fix=False, muxer="ffmpeg", sound=(1, 1), wrap=(), change=None, wrapper="bmx", **options):
    path = WORK / f"{name}.mxf"
    if path.exists():
        return path
    rate, flag = XDCAM[kind][1], XDCAM[kind][5]
    source, encode = mpeg(kind, frames, fix, **options)
    waves = [wave(f"{name}-{i}.wav", channels, rate, frames, seed=i + 1 + 50 * fix) for i, channels in enumerate(sound)]
    if muxer == "ffmpeg":
        inputs = [part for path_of in waves for part in ("-i", path_of)]
        maps = [part for i in range(len(waves)) for part in ("-map", f"{i + 1}:a")]
        ok("ffmpeg", "-nostdin", "-v", "error", *source, *inputs, "-map", "0:v", *maps, *encode, "-c:a", "pcm_s24le",
           "-timecode", "01:00:00:00", *wrap, "-f", "mxf", path)
        return path
    raw = WORK / f"{name}.m2v"
    ok("ffmpeg", "-nostdin", "-v", "error", *source, *encode, "-f", "mpeg2video", raw)
    if change:
        raw.write_bytes(change(raw.read_bytes()))
    if wrapper == "ffmpeg":  # says nothing about the groups, so a fix can have others
        inputs = [part for path_of in waves for part in ("-i", path_of)]
        maps = [part for i in range(len(waves)) for part in ("-map", f"{i + 1}:a")]
        ok("ffmpeg", "-nostdin", "-v", "error", "-fflags", "+genpts", "-r", rate, "-f", "mpegvideo", "-i", raw, *inputs, "-map", "0:v", *maps, "-c:v", "copy",
           "-c:a", "pcm_s24le", "-timecode", "01:00:00:00", "-f", "mxf", path)
        raw.unlink()
        return path
    ok(BMX / "raw2bmx", "-t", "op1a", "-f", rate, "-y", "01:00:00:00", *wrap, "-o", path, flag, raw,
       *[part for path_of in waves for part in ("--wave", path_of)])
    raw.unlink()
    return path


def picture_headers(data):
    """(type, place in its group, starts a group, group is closed) for each stored picture."""
    found = []
    for value in pictures(data):
        head = value[:8192]
        group, picture = head.find(b"\0\0\1\xb8"), head.find(b"\0\0\1\0")
        word = int.from_bytes(head[picture + 4:picture + 8], "big")
        closed = group >= 0 and bool(head[group + 7] >> 6 & 1)
        found.append(("?IPB"[word >> 19 & 7], word >> 22, group >= 0, closed))
    return found


def xdcam_layouts():
    for number, (kind, muxer, wrap) in enumerate((
            ("1080i25", "ffmpeg", ()), ("1080i2997", "bmx", ("--part", "24")), ("1080p23976", "bmx", ()),
            ("720p5994", "ffmpeg", ()), ("1080i25-35", "bmx", ("--repeat-index",)), ("1080p25-420", "bmx", ("--kag-size-512", "--body-part")))):
        rate = seconds(XDCAM[kind][1])
        # At 59.94 fps the FFmpeg muxer drops the last pictures when there is sound.
        sound = () if kind == "720p5994" else (1, 1)
        name = f"xd-{kind}-{muxer}"
        master = xdcam(f"{name}-master", kind, 65, muxer=muxer, wrap=wrap, sound=sound)
        fix = xdcam(f"{name}-fix", kind, 39, True, muxer=muxer, wrap=wrap, sound=sound)
        starts = [i for i, header in enumerate(picture_headers(master.read_bytes())) if header[2]]
        assert starts == [0, 13, 26, 39, 52], starts
        report = json.loads(ok(CLI, "--json", "inspect", master)); report = report.get("result", report)
        assert report["cut_points"] == starts and report["longest_group_frames"] == 13 and "range_end_points" not in report, report
        assert report["picture"]["codec"] == "MPEG-2" and report["picture"]["bit_depth"] == 8, report["picture"]
        _, output = check(f"{name}-one", master, [picture_fix(fix, 13, 26, 0)], rate, (12, 13, 17, 26, 64), checker=number < 2)
        output.unlink()
        _, output = check(f"{name}-two", master, [picture_fix(fix, 52, 65, 26), picture_fix(fix, 0, 26, 0)], rate, (0, 14, 25, 26, 51, 52, 64))
        output.unlink()


def recording_mark(data):
    """Sony cameras add a recording mark to the first frame's package metadata set. The last byte of the set's key counts
    its items, so that frame's key differs from the key in every other frame."""
    items = list(klvs(bytes(data)))
    at = next(i for i, item in enumerate(items) if item.key[8:15] == bytes.fromhex("0d010301040102"))
    marks, space = items[at], items[at + 1]
    mark = bytes.fromhex("88001a060e2b34010101050301020a0200000009") + b"_RecStart"
    assert marks.key[15] == 1 and space.key[8:13] == bytes.fromhex("0301021001"), (marks, space)
    value = bytes(data[marks.value:marks.end]) + mark
    room = space.end - marks.start - 20 - len(value) - 20
    assert room >= 0
    zeros = room.to_bytes(3, "big") + bytes(room)
    data[marks.start:space.end] = marks.key[:15] + b"\x02\x83" + len(value).to_bytes(3, "big") + value + space.key + b"\x83" + zeros


def camera_marks():
    master = xdcam("xm-master", "1080i25", 65)
    fix = xdcam("xm-fix", "1080i25", 39, True)
    data = bytearray(master.read_bytes())
    recording_mark(data)
    assert len(data) == master.stat().st_size and data.count(b"_RecStart") == 1
    marked = WORK / "xm-marked.mxf"
    marked.write_bytes(data)
    for name, first in (("start", 0), ("later", 26)):
        _, output = check(f"xm-{name}", marked, [picture_fix(fix, first, first + 13, 0)], 25, (0, 12, 13, 26, 64), checker=True)
        assert output.read_bytes().count(b"_RecStart") == 1
        output.unlink()
    # Any other change in the layout is still damage: the second frame's set becomes another item.
    items = [item for item in klvs(bytes(data)) if item.key[8:15] == bytes.fromhex("0d010301040102")]
    data[items[1].start + 14] = 3
    wrong = WORK / "xm-wrong.mxf"
    wrong.write_bytes(data)
    print("PASS refused:", refused("differ in their elements", "plan", wrong, fix, 0, 13, 0), flush=True)


# A timecode in every picture ---------------------------------------------------------------------
#
# SMPTE 328M, as Premiere Pro, Media Encoder and Vegas write it. Every rule here is written from the standard and from
# those files. Nothing comes from Hot/Splice.

def clock_block(label, drop=False, kind=3):
    hours, minutes, seconds, frames = label
    bcd = lambda number: number // 10 << 4 | number % 10
    words = (drop << 14 | bcd(frames) << 8 | bcd(seconds), bcd(minutes) << 8 | bcd(hours), 0, 0)
    bits = 0
    for word in words:
        bits = bits << 17 | word << 1 | 1
    return bytes([0, 1, kind]) + (bits << 4).to_bytes(9, "big")


def clock_labels(start, base, drop=False):
    """Label after label from start. At more than 30 fps each one names two frames."""
    hours, minutes, seconds, frames = start
    while True:
        for _ in range(2 if base > 30 else 1):
            yield hours, minutes, seconds, frames
        frames += 1
        if frames == (base // 2 if base > 30 else base):
            seconds, frames = seconds + 1, 0
        if seconds == 60:
            minutes, seconds = minutes + 1, 0
            if drop and minutes % 10:
                frames = 2
        if minutes == 60:
            hours, minutes = (hours + 1) % 24, 0


def display_places(units):
    """Where each stored picture is shown, from the group starts and each picture's place in its group."""
    places, first = [], 0
    for i, unit in enumerate(units):
        head = unit[:8192]
        at = head.index(b"\0\0\1\0")
        first = i if b"\0\0\1\xb8" in head[:at] else first
        places.append(first + (head[at + 4] << 2 | head[at + 5] >> 6))
    assert sorted(places) == list(range(len(units))), places
    return places


def clock_place(unit):
    at = unit.index(b"\0\0\1\xb2\0\1\3")
    assert unit[at + 16:at + 20] == b"\0\0\1\1" and unit.count(b"\0\0\1\xb2\0\1") == 1
    return at + 4


def with_clocks_of(units, original, replaced):
    """The new pictures with the block that the original shows at the same time. Every other byte stays."""
    made = list(units)
    source = {place: unit for place, unit in zip(display_places(original), original)}
    places = display_places(units)
    for i in replaced:
        block = source[places[i]][clock_place(source[places[i]]):][:12]
        at = clock_place(units[i])
        made[i] = units[i][:at] + block + units[i][at + 12:]
    return made


def stream_pictures(raw):
    """Split a video stream in front of each picture's own headers."""
    marks, held = [], None
    at = raw.find(b"\0\0\1")
    while at >= 0:
        code = raw[at + 3]
        if code in (0xB3, 0xB8) and held is None:
            held = at
        if code == 0:
            marks.append(at if held is None else held)
            held = None
        at = raw.find(b"\0\0\1", at + 3)
    return [raw[a:b] for a, b in zip(marks, marks[1:] + [len(raw)])]


def stamp(block):
    """Put block(display place, place in its group) in front of each picture's rows. None leaves a picture alone."""
    def change(raw):
        units = stream_pictures(raw)
        places, made, first = display_places(units), [], 0
        for i, (unit, place) in enumerate(zip(units, places)):
            first = i if b"\0\0\1\xb8" in unit[:200] else first
            found = block(place, place - first)
            at = unit.index(b"\0\0\1\1")
            made.append(unit if found is None else unit[:at] + b"\0\0\1\xb2" + found + unit[at:])
        return b"".join(made)
    return change


def counting(start, base, drop=False, count=200):
    labels = clock_labels(start, base, drop)
    blocks = [clock_block(next(labels), drop) for _ in range(count)]
    return stamp(lambda place, _: blocks[place])


def restarting(base):
    labels = clock_labels((0, 0, 0, 0), base)
    blocks = [clock_block(next(labels)) for _ in range(40)]
    return stamp(lambda _, place: blocks[place])


def xdcam_clocks():
    fix_start = (10, 20, 30, 5)
    for name, kind, base, start, drop, fix_drop, options in (
            ("25", "1080i25", 25, (0, 0, 0, 0), False, False, {}), ("24", "1080p23976", 24, (1, 0, 0, 0), False, False, {}),
            ("drop", "1080i2997", 30, (0, 0, 59, 10), True, False, {}), ("nondrop", "1080i2997", 30, (0, 0, 59, 10), False, True, {}),
            ("ten", "1080i2997", 30, (0, 9, 59, 10), True, True, {}), ("midnight", "1080i25", 25, (23, 59, 59, 5), False, False, {}),
            ("pairs", "720p5994", 60, (0, 0, 59, 20), True, True, {})):
        rate, sound = seconds(XDCAM[kind][1]), () if kind == "720p5994" else (1, 1)
        master = xdcam(f"xt-{name}-master", kind, 65, muxer="bmx", sound=sound, change=counting(start, base, drop), **options)
        fix = xdcam(f"xt-{name}-fix", kind, 39, True, muxer="bmx", sound=sound, change=counting(fix_start, base, fix_drop), **options)
        _, output = check(f"xt-{name}-one", master, [picture_fix(fix, 13, 26, 13)], rate, (12, 13, 20, 26), checker=name == "drop", clock=True)
        output.unlink()
        _, output = check(f"xt-{name}-two", master, [picture_fix(fix, 26, 52, 0), picture_fix(fix, 0, 13, 26)], rate, (0, 25, 26, 51), clock=True)
        output.unlink()
    # The original clock again after a second repair of the finished file.
    master, fix = WORK / "xt-drop-master.mxf", WORK / "xt-drop-fix.mxf"
    _, once = check("xt-again-a", master, [picture_fix(fix, 13, 26, 0)], seconds(XDCAM["1080i2997"][1]), clock=True)
    _, twice = check("xt-again-b", once, [picture_fix(fix, 26, 39, 0)], seconds(XDCAM["1080i2997"][1]), clock=True)
    once.unlink(), twice.unlink()
    # Vegas starts its clock again in every group.
    master = xdcam("xt-vegas-master", "1080i25", 65, muxer="bmx", change=restarting(25))
    fix = xdcam("xt-vegas-fix", "1080i25", 26, True, muxer="bmx", change=counting(fix_start, 25))
    _, output = check("xt-vegas", master, [picture_fix(fix, 13, 39, 0)], 25, (13, 26, 38), clock=True)
    output.unlink()
    # Open groups: some pictures are stored after the one they are shown before.
    master = xdcam("xt-open-master", "1080i25", 61, muxer="bmx", closed=False, change=counting((0, 0, 0, 0), 25))
    starts = [i for i, header in enumerate(picture_headers(master.read_bytes())) if header[2]]
    fix = xdcam("xt-open-fix", "1080i25", 61 - starts[2], True, muxer="bmx", closed=False, change=counting(fix_start, 25))
    _, output = check("xt-open", master, [picture_fix(fix, starts[2], 61, 0)], 25, (starts[2] - 1, starts[2], starts[2] + 1, 60), clock=True)
    output.unlink()
    # New pictures in another stored order than the master's.
    master = xdcam("xt-order-master", "1080i25", 50, group=10, between=2, wrapper="ffmpeg", muxer="bmx", change=counting((0, 0, 0, 0), 25))
    fix = xdcam("xt-order-fix", "1080i25", 20, True, group=10, between=1, wrapper="ffmpeg", muxer="bmx", change=counting(fix_start, 25))
    assert display_places(pictures(master.read_bytes()))[10:30] != [10 + place for place in display_places(pictures(fix.read_bytes()))]
    _, output = check("xt-order", master, [picture_fix(fix, 10, 30, 0)], 25, (10, 12, 29), clock=True)
    output.unlink()


def xdcam_clock_refusals():
    output = WORK / "xc-output.mxf"
    plain = xdcam("xc-plain", "1080i25", 52, muxer="bmx")
    plain_fix = xdcam("xc-plain-fix", "1080i25", 13, True, muxer="bmx")
    good = counting((0, 0, 0, 0), 25)
    master = xdcam("xc-master", "1080i25", 52, muxer="bmx", change=good)
    fix = xdcam("xc-fix", "1080i25", 13, True, muxer="bmx", change=good)
    ok(CLI, "plan", master, fix, 13, 26, 0)

    def no(why, source=master, patch=fix):
        text = refused(why, "plan", source, patch, 13, 26, 0, output=output)
        looked = subprocess.run([str(part) for part in (CLI, "check-donor", source, patch, "--json")], capture_output=True, text=True)
        found = json.loads(looked.stdout.splitlines()[-1])
        # A fault in one place of the master leaves other places for the fix.
        assert why in found["message"] if looked.returncode else 13 not in found["result"]["usable_start_frames"], found
        print("PASS refused:", text[:230], flush=True)

    no("the fix's pictures have none", patch=plain_fix)
    no("the master's pictures have none", source=plain)
    labels = list(zip(range(60), clock_labels((0, 0, 0, 0), 25)))
    blocks = [clock_block(label) for _, label in labels]

    def bad(name, change, units=(20,)):
        """The change goes into the pictures shown at units, in the master, then in the fix."""
        made = lambda shift: stamp(lambda place, _: change(blocks[place]) if place + shift in units else blocks[place])
        no("their own timecode", source=xdcam(f"xc-{name}", "1080i25", 52, muxer="bmx", change=made(0)))
        no("their own timecode", patch=xdcam(f"xc-{name}-fix", "1080i25", 13, True, muxer="bmx", change=made(13)))

    def bit(at, mask=0x80):
        return lambda block: block[:at] + bytes([block[at] ^ mask]) + block[at + 1:]

    bad("second-code", lambda block: block[:2] + b"\4" + block[3:])
    bad("marker", bit(7, 0x40))
    bad("reserved", bit(11, 0x01))
    bad("user", bit(8, 0x01))
    bad("colour", bit(3))
    bad("field", bit(4))
    bad("group-flag", bit(5, 0x40))
    bad("drop-at-25", bit(3, 0x40))
    bad("digit", lambda block: block[:3] + b"\x0a" + block[4:])
    bad("frame-25", lambda block: block[:3] + b"\x25" + block[4:])
    bad("second-60", lambda block: block[:4] + b"\x60" + block[5:])
    bad("longer", lambda block: block + b"\5\1")
    bad("shorter", lambda block: block[:10])
    bad("two", lambda block: block + b"\0\0\1\xb2" + block)
    # One picture without a block.
    some = stamp(lambda place, _: None if place == 20 else blocks[place])
    no("Only some of the master's pictures", source=xdcam("xc-gap", "1080i25", 52, muxer="bmx", change=some))
    some = stamp(lambda place, _: None if place == 7 else blocks[place])
    no("the fix's pictures have none", patch=xdcam("xc-gap-fix", "1080i25", 13, True, muxer="bmx", change=some))
    # Clocks that don't count shown frames. The frame on each side of the range counts too.
    jumping = "doesn't count"
    for name, place, label in (("jump", 20, (0, 0, 1, 0)), ("before", 12, (0, 0, 0, 11)), ("after", 26, (0, 0, 1, 2)), ("back", 19, (0, 0, 0, 0))):
        change = stamp(lambda at, _, place=place, label=label: clock_block(label) if at == place else blocks[at])
        no(jumping, source=xdcam(f"xc-{name}", "1080i25", 52, muxer="bmx", change=change))
    def stored_order(raw):
        order = iter(blocks)
        return stamp(lambda *_: next(order))(raw)
    no(jumping, source=xdcam("xc-stored", "1080i25", 52, muxer="bmx", change=stored_order))
    # The skipped label of a drop-frame clock, and labels that don't come in pairs.
    skipped = stamp(lambda place, _: clock_block((0, 1, 0, (place + 10) % 30), True))
    wide_fix = xdcam("xc-2997-fix", "1080i2997", 13, True, muxer="bmx", change=counting((0, 0, 0, 0), 30))
    no("their own timecode", source=xdcam("xc-skipped", "1080i2997", 52, muxer="bmx", change=skipped), patch=wide_fix)
    single = clock_labels((0, 0, 0, 0), 30)
    ones = [clock_block(next(single)) for _ in range(60)]
    fast_fix = xdcam("xc-5994-fix", "720p5994", 13, True, muxer="bmx", sound=(), change=counting((0, 0, 0, 0), 60))
    no(jumping, source=xdcam("xc-singles", "720p5994", 52, muxer="bmx", sound=(), change=stamp(lambda place, _: ones[place])), patch=fast_fix)
    # A clock that starts again in every group needs its groups where they were.
    vegas = xdcam("xc-vegas", "1080i25", 50, muxer="bmx", group=10, wrapper="ffmpeg", change=restarting(25))
    five = xdcam("xc-five", "1080i25", 10, True, muxer="bmx", group=5, between=1, wrapper="ffmpeg", change=good)
    text = refused("starts again in every picture group", "plan", vegas, five, 10, 20, 0, output=output)
    print("PASS refused:", text[:230], flush=True)


def xdcam_clock_proof():
    """The byte check notices a wrong bit in each byte of the block and beside it, and another frame's clock."""
    master = xdcam("xp-master", "1080i2997", 39, muxer="bmx", change=counting((0, 0, 59, 10), 30, True))
    fix = xdcam("xp-fix", "1080i2997", 13, True, muxer="bmx", change=counting((10, 0, 0, 0), 30))
    plan, output, wrong = (WORK / name for name in ("xp.plan.json", "xp-output.mxf", "xp-wrong.mxf"))
    plan.write_bytes(ok(CLI, "plan", master, fix, 13, 26, 0))
    ok(CLI, "apply", plan, output)
    judge = lambda path: run(wide.CHECKS, "bytes", master, fix, path, 13, 26, 0).returncode
    assert judge(output) == 0
    good = output.read_bytes()
    items = picture_places(good)
    for unit in (13, 15, 25):
        start = items[unit].value + clock_place(good[items[unit].value:items[unit].end])
        for at in (start - 1, *range(start, start + 12), start + 12, start + 16):
            wrong.write_bytes(good[:at] + bytes([good[at] ^ 2]) + good[at + 1:])
            assert judge(wrong) != 0, (unit, at - start)
    def swapped(source_unit, source):
        """Picture 15 with the clock of another picture."""
        data, found = bytearray(good), picture_places(source)[source_unit]
        value = source[found.value:found.end]
        start = items[15].value + clock_place(good[items[15].value:items[15].end])
        data[start:start + 12] = value[clock_place(value):][:12]
        wrong.write_bytes(data)
        return judge(wrong)
    places = display_places(pictures(master.read_bytes()))
    assert swapped(places.index(display_places(pictures(good))[15]), master.read_bytes()) == 0
    assert swapped(places.index(display_places(pictures(good))[15]) + 1, master.read_bytes()) != 0
    assert swapped(2, fix.read_bytes()) != 0
    # Outside the fix, the clock is the master's like every other byte.
    start = items[30].value + clock_place(good[items[30].value:items[30].end])
    wrong.write_bytes(good[:start + 3] + bytes([good[start + 3] ^ 1]) + good[start + 4:])
    assert judge(wrong) != 0
    print("PASS the byte check notices every wrong clock byte", flush=True)


def shorter_groups():
    """A master with groups of sixteen frames and a fix with groups of four."""
    master = xdcam("xd-short-master", "1080i25", 64, group=16)
    fix = xdcam("xd-short-fix", "1080i25", 32, True, group=4)
    return master, fix


def xdcam_groups():
    rate = 25
    # An open group shows two pictures that need the group before it. Only the first group is closed.
    for muxer in ("ffmpeg", "bmx"):
        master, fix = xdcam(f"xo-{muxer}-master", "1080i25", 61, muxer=muxer, closed=False), xdcam(f"xo-{muxer}-fix", "1080i25", 49, True, muxer=muxer, closed=False)
        headers = picture_headers(master.read_bytes())
        starts = [i for i, header in enumerate(headers) if header[2]]
        assert [headers[i][3] for i in starts] == [True] + [False] * (len(starts) - 1), headers
        report = json.loads(ok(CLI, "--json", "inspect", master)); report = report.get("result", report)
        assert report["cut_points"] == starts and report["range_end_points"] == [61], report
        # A fix can start at an open group when it runs to the end.
        for number, first in ((1, starts[1]), (2, starts[-1])):
            part = xdcam(f"xo-{muxer}-part{number}", "1080i25", 61 - first, True, muxer=muxer, closed=False)
            _, output = check(f"xo-{muxer}-tail{number}", master, [picture_fix(part, first, 61, 0)], rate, (first - 1, first, first + 7, 60))
            output.unlink()
        made = WORK / "xo-refused.mxf"
        text = refused("The closest range that works is frames", "plan", master, fix, starts[1], starts[2], 0, output=made)
        assert f"frames {starts[1]} through 60" in text, text
        print("PASS refused:", text)
        text = refused("The fix can only be cut", "plan", master, fix, starts[-1], 61, starts[1], output=made) if starts[1] + 61 - starts[-1] <= 49 else ""
        print("PASS refused:", text)
    # Whole groups of another length. Every index entry has to follow the fix.
    master, fix = shorter_groups()
    _, output = check("xd-short", master, [picture_fix(fix, 16, 32, 0), picture_fix(fix, 48, 64, 12)], rate, (15, 16, 20, 21, 31, 32, 47, 48, 53))
    output.unlink()
    # Pictures without neighbors.
    master = xdcam("xi-master", "1080i25", 24, muxer="bmx", group=1, between=0, megabits=50)
    fix = xdcam("xi-fix", "1080i25", 8, True, muxer="bmx", group=1, between=0, megabits=50)
    report = json.loads(ok(CLI, "--json", "inspect", master)); report = report.get("result", report)
    assert report["every_frame_is_a_cut_point"], report
    _, output = check("xi", master, [picture_fix(fix, 5, 9, 2)], rate, (4, 5, 9))
    output.unlink()
    # Sound fixes leave the pictures and the index alone.
    master, _ = shorter_groups()
    mono = wave("xd-mono.wav", 1, "25", 4, seed=71)
    plan, output = wide.check_list("xd-sound", master, [sound_fix(mono, 10001, 3000, "1.1=1.1", (3, 1, 1)), sound_fix(mono, 0, 100, "2.1=1.1", (3, 1, 1))], full=False)
    output.unlink()


def altered(name, source, change):
    data = bytearray(source.read_bytes())
    change(data)
    path = WORK / f"{name}.mxf"
    path.write_bytes(data)
    return path


def picture_places(data):
    return [item for item in klvs(bytes(data)) if item.key[8:13] == PICTURE]


def header_place(data, unit, code):
    item = picture_places(data)[unit]
    at = bytes(data[item.value:item.value + 8192]).find(b"\0\0\1" + bytes([code]))
    assert at >= 0, (unit, code)
    return item.value + at + 4


def xdcam_refusals():
    master = xdcam("xr-master", "1080i25", 52, muxer="bmx")
    fix = xdcam("xr-fix", "1080i25", 13, True, muxer="bmx")
    output = WORK / "xr-output.mxf"

    def no(why, first=13, *, source=None, patch=None, route="plan"):
        last = first + 13
        text = refused(why, route, source or master, patch or fix, first, last, 0, output=output)
        print("PASS refused:", text[:230], flush=True)

    ok(CLI, "plan", master, fix, 13, 26, 0)
    no("The closest range that works is frames 0 through 25", 6)
    refused("no MPEG-2 decoder", "apply", "--full-decode", WORK / "xr.plan.json", output) if (WORK / "xr.plan.json").write_bytes(
        ok(CLI, "plan", master, fix, 13, 26, 0)) else None
    # The master's descriptor says that every group is alike. The new groups are shorter.
    no("same layout", patch=xdcam("xr-short", "1080i25", 13, True, muxer="bmx", group=4))
    # Settings that differ.
    for why, kind, options in (("8-bit", "1080i25-35", {}), ("50 Mb/s", "1080i25", {"megabits": 40}), ("progressive", "1080i25", {"plain": True})):
        if options.pop("plain", None):
            XDCAM["plain"] = (*XDCAM["1080i25"][:4], False, "--mpeg2lg_422p_hl_1080p")
            kind = "plain"
        other = xdcam(f"xr-other-{kind}-{options.get('megabits', '')}", kind, 13, True, muxer="bmx", **options)
        no("doesn't match the master", patch=other)

    # Another quantizer matrix is fine, because every group brings its own.
    flat = ",".join(["8"] + ["17"] * 63)
    _, output_kept = check("xr-matrix-out", master, [picture_fix(xdcam("xr-matrix", "1080i25", 13, True, muxer="bmx", extra=("-intra_matrix", flat)), 13, 26, 0)], 25, (12, 13, 25, 26, 27))
    output_kept.unlink()

    def change(at, value):
        return lambda data: data.__setitem__(at(data) if callable(at) else at, value)

    def flip(unit, code, byte, mask):
        def act(data):
            data[header_place(data, unit, code) + byte] ^= mask
        return act

    def lead(unit, byte, value):
        def act(data):
            data[entry_place(data, unit) + byte] = value & 255
        return act

    # Broken links between the index, the headers and the order.
    for why, act in (("damaged", lead(14, 0, 0)), ("damaged", lead(14, 1, 0)), ("damaged", lead(14, 2, 0x00)), ("damaged", flip(14, 0, 0, 0x01)),
                     ("damaged", flip(14, 0, 1, 0x08))):
        no(why, source=altered("xr-damaged", master, act))
    # A keyframe entry that points at the wrong picture is refused in the fix and outside the replaced range too.
    no("lists pictures that can't be shown", patch=altered("xr-damaged-fix", fix, lead(3, 2, 0xE2)))
    no("lists pictures that can't be shown", source=altered("xr-damaged", master, lead(41, 2, 0xE2)))
    bad = altered("xr-damaged", master, lead(41, 2, 0xE2))
    mono = wave("xr-mono.wav", 1, "25", 4, seed=71)
    text = refused("lists pictures that can't be shown", "-i", bad, "-audio", mono, "-map-a", "1.1=1.1", "-at-sample", 0, output, output=output)
    print("PASS refused:", text[:200])

    # Data inside the pictures that a replacement would lose or misplace.
    def signed(name, fixed, unit, payload):
        """The same pictures with a user data unit in front of one picture's rows."""
        def insert(raw):
            at = -1
            for _ in range(unit + 1):
                at = raw.index(b"\0\0\1\0", at + 1)
            at = raw.index(b"\0\0\1\1", at)
            return raw[:at] + b"\0\0\1\xb2" + payload + raw[at:]
        return xdcam(name, "1080i25", 13 if fixed else 52, fixed, muxer="bmx", change=insert)

    captions = b"GA94\x03\x41\xff\xfc\x80\x80\xff"
    no("captions", source=signed("xr-captions", False, 14, captions))
    no("captions", patch=signed("xr-fix-captions", True, 3, captions))
    # SMPTE 328M: a timecode in each picture, as in Premiere Pro's XDCAM files. The last kind is a block from Sony's disc cameras.
    for number, clock in enumerate(("000103191788884000200010", "0001041917888840002000100000")):
        no("their own timecode" if number else "Only some of the master's", source=signed(f"xr-clock-{number}", False, 14, bytes.fromhex(clock)))
        no("their own timecode" if number else "the master's pictures have none", patch=signed(f"xr-fix-clock-{number}", True, 3, bytes.fromhex(clock)))
    no("doesn't recognize", source=signed("xr-sony", False, 14, bytes.fromhex("00010900d9ff9999")))
    no("doesn't recognize", patch=signed("xr-unknown", True, 3, bytes.fromhex("0001")))
    no("different display settings", source=signed("xr-afd", False, 13, b"DTG1\x41\xf8"))
    for name, unit, payload in (("xr-kept", 30, captions), ("xr-note", 14, b"Made by an encoder 1.0")):
        _, output_kept = check(name, signed(f"{name}-master", False, unit, payload), [picture_fix(fix, 13, 26, 0)], 25)
        output_kept.unlink()
    # Two pictures in one stored unit, a missing slice row and a picture coded as separate fields.
    def twice(data):
        item = picture_places(data)[15]
        at = bytes(data[item.value:item.end]).find(b"\0\0\1\x30")
        data[item.value + at + 3] = 0
    no("damaged", source=altered("xr-twice", master, twice))
    def row(data):
        item = picture_places(data)[15]
        at = bytes(data[item.value:item.end]).find(b"\0\0\1\x44")
        data[item.value + at + 3] = 0x43
    no("damaged", source=altered("xr-row", master, row))
    def structure(data):
        item = picture_places(data)[15]
        at = next(i for i in range(8000) if data[item.value + i:item.value + i + 4] == b"\0\0\1\xb5" and data[item.value + i + 4] >> 4 == 8)
        data[item.value + at + 6] = data[item.value + at + 6] & ~3 | 1
    no("separate fields", source=altered("xr-fields", master, structure))
    # More data than the stated bit rate can carry.
    heavy = xdcam("xr-heavy", "1080i25", 13, True, muxer="bmx", megabits=50, extra=("-bufsize", 17825792 * 2, "-maxrate", "100M", "-minrate", "50M", "-b:v", "100M"))
    no("", patch=heavy)
    # Each section of this master starts with a whole group. Groups of another length would end that.
    def join(raw):
        lead = WORK / "xr-lead.m2v"
        source, encode = mpeg("1080i25", 7, False, group=7)
        ok("ffmpeg", "-nostdin", "-v", "error", *source, *encode, "-f", "mpeg2video", "-y", lead)
        return lead.read_bytes() + raw
    parted = xdcam("xr-part-master", "1080i25", 48, muxer="bmx", wrap=("--part", "8"), group=4, change=join, sound=())
    headers = picture_headers(parted.read_bytes())
    assert [i for i, h in enumerate(headers) if h[2]][:4] == [0, 7, 11, 15], headers
    text = refused("has no picture group there", "plan", parted, xdcam("xr-part-fix", "1080i25", 16, True, muxer="bmx", group=7, sound=()), 7, 23, 0)
    print("PASS refused:", text)
    _, output_kept = check("xr-part", parted, [picture_fix(xdcam("xr-part-fix4", "1080i25", 16, True, muxer="bmx", group=4, sound=()), 7, 23, 0)], 25, (6, 7, 15, 23))
    output_kept.unlink()


def forged_seeks():
    """Change every byte of the index entries around both cuts. The finished file check has to notice each one."""
    master, fix = shorter_groups()
    plan, output = check("xf", master, [picture_fix(fix, 16, 32, 0), picture_fix(fix, 48, 64, 12)], 25)
    good, bad, caught = output.read_bytes(), WORK / "xf-bad.mxf", 0
    places = [entry_place(good, unit) + byte for unit in (0, 15, 16, 17, 20, 21, 31, 32, 47, 48, 49, 53, 63) for byte in range(11)]
    places += [picture_places(good)[unit].value + at for unit in (3, 17, 21, 40) for at in (5, 40, 200, 3000)]
    rng = random.Random(5)
    for at in places:
        data = bytearray(good)
        data[at] ^= 1 << rng.randrange(8)
        bad.write_bytes(data)
        assert run(CLI, "verify", plan, bad).returncode > 0, at
        caught += 1
    print(f"PASS {caught} forged outputs refused")


# AVC-Intra -----------------------------------------------------------------------------------

# class, size, rate, interlaced, raw2bmx input
AVCI = {"100-1080i25": (100, "1920x1080", "25", True, "--avci100_1080i"), "100-1080i2997": (100, "1920x1080", "30000/1001", True, "--avci100_1080i"),
        "100-1080p23976": (100, "1920x1080", "24000/1001", False, "--avci100_1080p"), "100-720p50": (100, "1280x720", "50", False, "--avci100_720p"),
        "50-1080i25": (50, "1440x1080", "25", True, "--avci50_1080i"), "50-720p5994": (50, "960x720", "60000/1001", False, "--avci50_720p"),
        "200-1080i25": (200, "1920x1080", "25", True, "--avci200_1080i"), "200-1080p25": (200, "1920x1080", "25", False, "--avci200_1080p")}


def avci(name, kind, frames, fix=False, muxer="ffmpeg", sound=(1, 1), wrap=(), change=None):
    path = WORK / f"{name}.mxf"
    if path.exists():
        return path
    number, size, rate, fields, flag = AVCI[kind]
    raw = WORK / f"{name}.h264"
    graph = (f"testsrc2=size={size}:rate={rate},noise=alls=5:allf=t" + (",negate" if fix else "") + (",setfield=tff" if fields else "") +
             ",setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", graph, "-frames:v", frames, "-c:v", "libx264", "-avcintra-class", number,
       "-pix_fmt", "yuv420p10le" if number == 50 else "yuv422p10le", "-x264-params", "stitchable=1" + (":tff=1" if fields else ""), "-f", "h264", raw)
    if change:
        raw.write_bytes(change(raw.read_bytes()))
    waves = [wave(f"{name}-{i}.wav", channels, rate, frames, seed=i + 1 + 50 * fix) for i, channels in enumerate(sound)]
    if muxer == "ffmpeg":
        ok("ffmpeg", "-nostdin", "-v", "error", "-r", rate, "-i", raw, *[part for w in waves for part in ("-i", w)], "-map", "0:v",
           *[part for i in range(len(waves)) for part in ("-map", f"{i + 1}:a")], "-c:v", "copy", "-c:a", "pcm_s24le", "-timecode", "01:00:00:00", *wrap, "-f", "mxf", path)
    else:
        ok(BMX / "raw2bmx", "-t", "op1a", "-f", rate, "-y", "01:00:00:00", *wrap, "-o", path, flag, raw, *[part for w in waves for part in ("--wave", w)])
    raw.unlink()
    return path


def units(data):
    """(start, end) of every H.264 unit after its start code, without its padding."""
    places, at = [], data.find(b"\0\0\1")
    while at >= 0:
        after = data.find(b"\0\0\1", at + 3)
        end = after if after >= 0 else len(data)
        while end > at + 3 and not data[end - 1]:
            end -= 1
        places.append((at + 3, end))
        at = after
    return places


def sparse(name, source, keep=lambda picture: not picture):
    """Swap the SPS and PPS of some pictures for filler of the same length. raw2bmx writes them into every picture."""
    def act(data):
        for number, item in enumerate(picture_places(data)):
            body = bytes(data[item.value:item.end])
            for start, end in units(body):
                if body[start] & 31 in (7, 8) and not keep(number):
                    data[item.value + start:item.value + end] = b"\x0c" + b"\xff" * (end - start - 2) + b"\x80"
    return altered(name, source, act)


class Bits:
    def __init__(self, data):
        self.text, self.at = bin(int.from_bytes(b"\1" + data, "big"))[3:], 0

    def u(self, count):
        self.at += count
        return int(self.text[self.at - count:self.at] or "0", 2)

    def ue(self):
        zeros = self.text.index("1", self.at) - self.at
        self.at += zeros
        return self.u(zeros + 1) - 1


def ue(value):
    text = bin(value + 1)[2:]
    return "0" * (len(text) - 1) + text


def packed(text):
    """RBSP bits back to a unit's payload, with its emulation prevention."""
    text += "0" * (-len(text) % 8)
    raw, made, zeros = int(text, 2).to_bytes(len(text) // 8, "big"), bytearray(), 0
    for byte in raw:
        if zeros >= 2 and byte <= 3:
            made.append(3)
            zeros = 0
        made.append(byte)
        zeros = 0 if byte else zeros + 1
    return bytes(made)


def as_fields(raw):
    """Turn pairs of half height progressive I pictures into frames of two field pictures, the way cameras store
    AVC-Intra. Only headers change. The decoder reads the same coefficients in its field scan order."""
    made, picture, counter = bytearray(), -1, 0
    for start, end in units(raw):
        head, body = raw[start], raw[start + 1:end].replace(b"\0\0\3", b"\0\0")
        kind, bits = head & 31, Bits(body)
        if kind == 9:
            picture += 1
            made += b"\0\0\0\1\x09\x10"
        elif kind == 7 and picture % 2 == 0:
            assert bits.u(24) and bits.ue() == 0 and bits.ue() == 2 and bits.ue() == 2 and bits.ue() == 2 and bits.u(2) == 0
            counter = bits.ue() + 4
            assert bits.ue() == 2
            bits.ue(); bits.u(1); bits.ue(); bits.ue()
            assert bits.u(1) == 1 and bits.text[bits.at] == "1"
            made += b"\0\0\0\1" + bytes([head]) + packed(bits.text[:bits.at - 1] + "00" + bits.text[bits.at:])
        elif kind == 8 and picture % 2 == 0:
            made += b"\0\0\0\1" + raw[start:end]
        elif kind == 5:
            bottom = picture % 2
            text = ue(bits.ue()) + ue(bits.ue()) + ue(bits.ue())
            number = bits.u(counter)
            assert not number
            bits.ue()
            marks = bits.u(2)
            assert not marks
            text += "0" * counter + "1" + str(bottom) + ("0" if bottom else ue(picture // 2 & 1) + "00")
            made += b"\0\0\1" + bytes([0x61 if bottom else 0x65]) + packed(text + bits.text[bits.at:])
    return bytes(made)


def avci_fields(name, frames, fix=False):
    path = WORK / f"{name}.mxf"
    raw = WORK / f"{name}.h264"
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size=1920x540:rate=50,noise=alls=3:allf=t{',negate' if fix else ''}", "-frames:v", 2 * frames,
       "-c:v", "libx264", "-pix_fmt", "yuv422p10le", "-profile:v", "high422", "-g", 1, "-bf", 0, "-qp", 24 + 3 * fix, "-coder", 0, "-threads", 1,
       "-x264-params", "slices=10:no-8x8dct=1:aud=1:repeat-headers=1:cqm=flat:no-deblock=1:aq-mode=0:stitchable=1", "-bsf:v", "filter_units=remove_types=6", "-f", "h264", raw)
    raw.write_bytes(as_fields(raw.read_bytes()))
    ok(BMX / "raw2bmx", "-t", "op1a", "-f", "25", "-y", "01:00:00:00", "-o", path, "--avc_high_422_intra", raw)
    data = path.read_bytes()
    # bmx has no AVC-Intra input for pictures like these, so the file gets the class 100 label here.
    old = bytes.fromhex("040102020132")
    at, data = data.find(old), bytearray(data)
    while at >= 0:
        data[at + 6:at + 8] = b"\x31\x02"
        at = data.find(old, at + 1)
    path.write_bytes(data)
    raw.unlink()
    return path


def avci_layouts():
    for number, (kind, muxer, wrap) in enumerate((
            ("100-1080i25", "ffmpeg", ()), ("100-1080i2997", "bmx", ("--part", "5")), ("100-1080p23976", "bmx", ("--kag-size-512", "--body-part")),
            ("100-720p50", "bmx", ("--repeat-index",)), ("50-1080i25", "ffmpeg", ()), ("50-1080i25", "bmx", ()), ("50-720p5994", "bmx", ()),
            ("200-1080i25", "bmx", ()), ("200-1080p25", "bmx", ()))):
        name, rate = f"av-{kind}-{muxer}", seconds(AVCI[kind][2])
        master, fix = avci(f"{name}-master", kind, 15, muxer=muxer, wrap=wrap), avci(f"{name}-fix", kind, 7, True, muxer=muxer, wrap=wrap)
        report = json.loads(ok(CLI, "--json", "inspect", master)); report = report.get("result", report)
        assert report["every_frame_is_a_cut_point"] and report["picture"]["codec"] == f"AVC-Intra {AVCI[kind][0]}" and report["picture"]["bit_depth"] == 10, report
        _, output = check(f"{name}-one", master, [picture_fix(fix, 4, 8, 2)], rate, (3, 4, 7, 8), checker=number in (1, 4))
        output.unlink()
        _, output = check(f"{name}-two", master, [picture_fix(fix, 13, 15, 5), picture_fix(fix, 0, 1, 3), picture_fix(fix, 1, 3, 3)], rate, (0, 1, 2, 3, 12, 13, 14))
        output.unlink()
    mono = wave("av-mono.wav", 1, "25", 4, seed=71)
    _, output = wide.check_list("av-sound", WORK / "av-100-1080i25-ffmpeg-master.mxf", [sound_fix(mono, 10001, 3000, "1.1=1.1", (3, 1, 1)), sound_fix(mono, 0, 100, "2.1=1.1", (3, 1, 1))], full=False)
    output.unlink()


def avci_field_pairs():
    master, fix = avci_fields("af-master", 12), avci_fields("af-fix", 6, True)
    report = json.loads(ok(CLI, "--json", "inspect", master)); report = report.get("result", report)
    assert report["every_frame_is_a_cut_point"] and report["picture"]["scan"] == "Top field first", report
    _, output = check("af", master, [picture_fix(fix, 3, 7, 1), picture_fix(fix, 11, 12, 0)], 25, (2, 3, 6, 7, 11), checker=True)
    output.unlink()

    def swap(data):
        """Exchange the two fields' parity marks in every picture."""
        for item in picture_places(data):
            body = bytes(data[item.value:item.end])
            for start, end in units(body):
                if body[start] & 31 in (1, 5):
                    bits = Bits(body[start + 1:start + 20])
                    bits.ue(); bits.ue(); bits.ue(); bits.u(4)
                    assert bits.u(1) == 1
                    data[item.value + start + 1 + bits.at // 8] ^= 0x80 >> bits.at % 8

    def apart(data):
        """Leave the second field out of one picture."""
        item = picture_places(data)[4]
        body = bytes(data[item.value:item.end])
        for start, end in units(body):
            if body[start] & 31 == 1:
                data[item.value + start:item.value + end] = b"\x0c" + b"\xff" * (end - start - 2) + b"\x80"

    print("PASS refused:", refused("bottom field first", "plan", altered("af-swapped", master, swap), fix, 1, 2, 0))
    print("PASS refused:", refused("stored apart from its frame", "plan", altered("af-apart", master, apart), fix, 1, 2, 0))


def avci_display():
    master = avci("display-master", "100-1080p23976", 10)
    fix = avci("display-fix", "100-1080p23976", 5, True)

    def orientation(name, source, sample):
        def act(data):
            item = picture_places(data)[sample]
            body = bytes(data[item.value:item.end])
            message = bytes.fromhex("000001062f0310000980")
            assert body[-len(message):] == bytes(len(message)), "the test needs room in AVC-Intra padding"
            body = body[:-len(message)]
            at = next(start-3 for start, _ in units(body) if body[start] & 31 in (1, 5))
            data[item.value:item.end] = body[:at] + message + body[at:]
        return altered(name, source, act)

    oriented = orientation("ar-oriented-source", master, 3)
    match = orientation("ar-oriented-matching-fix", fix, 0)
    ok(CLI, "plan", oriented, match, 3, 5, 0)
    late = orientation("ar-oriented-late-fix", fix, 1)
    refused("different display settings", "plan", oriented, late, 3, 5, 0)
    print("PASS AVC-Intra display messages must agree on the corresponding picture")

def avci_refusals():
    master, fix = avci("ar-master", "100-1080i25", 10, muxer="bmx"), avci("ar-fix", "100-1080i25", 5, True, muxer="bmx")
    output = WORK / "ar-output.mxf"

    def no(why, first=3, *, source=None, patch=None, donor_first=0):
        text = refused(why, "plan", source or master, patch or fix, first, first + 2, donor_first, output=output)
        print("PASS refused:", text[:230], flush=True)

    # Every picture of the master brings its settings, and a player can start at any of them.
    no("Export the fix with AVC-Intra headers in every picture", patch=sparse("ar-fix-first", fix))
    # A master with settings in its first picture only. Its first picture needs a fix that has them.
    first_only, late = sparse("ar-sparse", master), sparse("ar-fix-late", fix)
    no("The master stores its decoder settings (SPS and PPS) with frame 0", 0, source=first_only, patch=late, donor_first=1)
    for name, edit in (("ar-sparse-a", picture_fix(late, 4, 7, 1)), ("ar-sparse-b", picture_fix(late, 0, 3, 0)), ("ar-sparse-c", picture_fix(fix, 8, 10, 1))):
        _, made = check(name, first_only, [edit], 25, (0, 3, 9))
        made.unlink()
    no("doesn't hold the decoder settings", source=sparse("ar-bare", master, lambda i: False))
    for why, kind in (("AVC-Intra 50", "50-1080i25"), ("progressive", "200-1080p25"), ("fps", "100-1080i2997")):
        no("doesn't match the master", patch=avci(f"ar-{kind}", kind, 5, True, muxer="bmx"))
    ordinary = WORK / "ar-long.h264"
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=1920x1080:rate=25", "-frames:v", 10, "-c:v", "libx264", "-pix_fmt", "yuv422p10le",
       "-profile:v", "high422", "-g", 5, "-bf", 0, "-x264-params", "aud=1:repeat-headers=1", "-f", "h264", ordinary)
    long = WORK / "ar-long.mxf"
    ok(BMX / "raw2bmx", "-t", "op1a", "-f", "25", "-o", long, "--avc_high_422", ordinary)
    no("H.264 in MXF needs to be AVC-Intra", source=long)
    def relabel(data):
        at = bytes(data).find(bytes.fromhex("0401020201"))
        while at >= 0:
            data[at + 5:at + 8] = b"\x32\x31\x04"
            at = bytes(data).find(bytes.fromhex("0401020201"), at + 1)
    no("", source=altered("ar-long-relabelled", long, relabel))

    def level(data):
        for item in picture_places(data):
            body = bytes(data[item.value:item.end])
            data[next(item.value + a for a, _ in units(body) if body[a] & 31 == 7) + 3] += 1
    no("level", patch=altered("ar-level", fix, level))
    def tools(data):
        """The same profile and level, with another entropy model named in the picture settings."""
        for item in picture_places(data):
            body = bytes(data[item.value:item.end])
            data[next(item.value + a for a, _ in units(body) if body[a] & 31 == 8) + 3] ^= 0x04
    no("settings", patch=altered("ar-tools", fix, tools))

    def unit_in(data, picture, kind, number=0):
        item = picture_places(data)[picture]
        body = bytes(data[item.value:item.end])
        return [(item.value + a, item.value + b) for a, b in units(body) if body[a] & 31 == kind][number]

    def drop(data):
        a, b = unit_in(data, 6, 5, 4)
        data[a:b] = b"\x0c" + b"\xff" * (b - a - 2) + b"\x80"
    no("damaged", source=altered("ar-slice", master, drop))
    no("damaged", patch=altered("ar-slice-fix", fix, lambda data: drop(data) if False else data.__setitem__(unit_in(data, 1, 5, 0)[0], 0x0C)))
    def other(data):
        a, _ = unit_in(data, 6, 7)
        data[a + 3] ^= 1
    no("settings change part way through", source=altered("ar-settings", master, other))
    def predicted(data):
        a, _ = unit_in(data, 6, 5, 1)
        data[a] = 0x61
    no("depend on each other", source=altered("ar-predicted", master, predicted))


# JPEG 2000 -----------------------------------------------------------------------------------

# size, rate, pixel format, encoder options, raw2bmx input
JP2K = {"422-10": ("1920x1080", "25", "yuv422p10le", (), "--j2c_cdci"), "422-10-lossless": ("1920x1080", "24000/1001", "yuv422p10le", ("-pred", 1), "--j2c_cdci"),
        "420-8": ("1280x720", "25", "yuv420p", (), "--j2c_cdci"), "444-12": ("1998x1080", "24", "yuv444p12le", ("-pred", 1), "--j2c_cdci"),
        "rgb-16": ("1920x1080", "24", "rgb48le", ("-pred", 1), "--j2c_rgba"), "one-tile": ("1280x720", "50", "yuv422p10le", ("-tile_width", 1280, "-tile_height", 720), "--j2c_cdci"),
        "422-8-uhd": ("3840x2160", "25", "yuv422p", (), "--j2c_cdci")}


def jp2k(name, kind, frames, fix=False, muxer="ffmpeg", sound=(1, 1), wrap=(), extra=()):
    path = WORK / f"{name}.mxf"
    if path.exists():
        return path
    size, rate, pixel, options, flag = JP2K[kind]
    source = ["-f", "lavfi", "-i", f"testsrc2=size={size}:rate={rate},noise=alls=3:allf=t" + (",negate" if fix else "") +
              ("" if pixel.startswith("rgb") else ",setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")]
    encode = ["-frames:v", frames, "-c:v", "jpeg2000", "-pix_fmt", pixel, "-format", "j2k", *options, *extra]
    waves = [wave(f"{name}-{i}.wav", channels, rate, frames, seed=i + 1 + 50 * fix) for i, channels in enumerate(sound)]
    if muxer == "ffmpeg":
        ok("ffmpeg", "-nostdin", "-v", "error", *source, *[part for w in waves for part in ("-i", w)], "-map", "0:v",
           *[part for i in range(len(waves)) for part in ("-map", f"{i + 1}:a")], *encode, "-c:a", "pcm_s24le", "-timecode", "01:00:00:00", *wrap, "-f", "mxf", path)
        return path
    folder = WORK / f"{name}-pictures"
    folder.mkdir()
    ok("ffmpeg", "-nostdin", "-v", "error", *source, *encode, "-f", "image2", folder / "%04d.j2c")
    ok(BMX / "raw2bmx", "-t", "op1a", "-f", rate, "-y", "01:00:00:00", *wrap, "-o", path, flag, folder / "%04d.j2c", *[part for w in waves for part in ("--wave", w)])
    for file in folder.iterdir():
        file.unlink()
    folder.rmdir()
    return path


def jp2k_layouts(part):
    for number, (kind, muxer, wrap) in list(enumerate((
            ("422-10", "ffmpeg", ()), ("422-10-lossless", "bmx", ("--part", "5")), ("420-8", "ffmpeg", ()), ("444-12", "bmx", ("--kag-size-512", "--body-part")),
            ("rgb-16", "bmx", ("--repeat-index",)), ("rgb-16", "ffmpeg", ()), ("one-tile", "bmx", ()), ("422-8-uhd", "bmx", ()))))[part::4]:
        name, rate = f"jp-{kind}-{muxer}", seconds(JP2K[kind][1])
        master, fix = jp2k(f"{name}-master", kind, 12, muxer=muxer, wrap=wrap), jp2k(f"{name}-fix", kind, 5, True, muxer=muxer, wrap=wrap)
        report = json.loads(ok(CLI, "--json", "inspect", master)); report = report.get("result", report)
        assert report["every_frame_is_a_cut_point"] and report["picture"]["codec"] == "JPEG 2000", report
        assert report["picture"]["chroma"] == ("RGB 4:4:4" if kind == "rgb-16" and muxer == "bmx" else {"4": "4:4:4", "2": "4:2:2", "0": "4:2:0"}[kind[2]] if kind[0] == "4" else report["picture"]["chroma"]), report
        _, output = check(f"{name}-one", master, [picture_fix(fix, 4, 7, 2)], rate, (3, 4, 6, 7), checker=number in (1, 4))
        output.unlink()
        _, output = check(f"{name}-two", master, [picture_fix(fix, 10, 12, 3), picture_fix(fix, 0, 1, 2), picture_fix(fix, 1, 3, 2)], rate, (0, 1, 2, 3, 9, 10, 11))
        output.unlink()
    if part:
        return
    mono = wave("jp-mono.wav", 1, "25", 4, seed=71)
    _, output = wide.check_list("jp-sound", WORK / "jp-422-10-ffmpeg-master.mxf", [sound_fix(mono, 10001, 3000, "1.1=1.1", (3, 1, 1)), sound_fix(mono, 0, 100, "2.1=1.1", (3, 1, 1))], full=False)
    output.unlink()


def off_the_grid():
    """A master whose fill doesn't follow the grid it states can't take pictures of another length. Every command says so."""
    master = jp2k("jg-master", "422-10", 12, muxer="bmx", wrap=("--kag-size-512",))
    fix = jp2k("jg-fix", "422-10", 5, True, muxer="bmx", wrap=("--kag-size-512",))
    def restate(data):
        for item in list(klvs(bytes(data))):
            if item.key[8:13] == PARTITION and item.key[13] in (2, 3, 4):
                struct.pack_into(">I", data, item.value + 4, 1024)
    wrong, output = altered("jg-wrong", master, restate), WORK / "jg-output.mxf"
    why = "needs replacement pictures with the same stored length"
    fixes = WORK / "jg-fixes.json"
    fixes.write_text(json.dumps([{**picture_fix(fix, at, at + 2, 2), "donor": str(fix)} for at in (4, 8)]))
    for command in (("check-donor", wrong, fix), ("plan", wrong, fix, 4, 7, 2), ("plan-many", wrong, fixes)):
        print("PASS refused", command[0], refused(why, *command, output=output)[:200], flush=True)
    # The same pictures again keep every length.
    ok(CLI, "plan", wrong, master, 4, 7, 4)


def jp2k_refusals():
    off_the_grid()
    master, fix = jp2k("jr-master", "420-8", 8), jp2k("jr-fix", "420-8", 4, True)
    output = WORK / "jr-output.mxf"

    def no(why, *, source=None, patch=None):
        text = refused(why, "plan", source or master, patch or fix, 3, 5, 0, output=output)
        print("PASS refused:", text[:230], flush=True)

    no("Set the JPEG 2000 compression to lossy", patch=jp2k("jr-lossless", "420-8", 4, True, extra=("-pred", 1)))
    no("doesn't match the master", patch=jp2k("jr-422", "422-10", 4, True))
    boxed = WORK / "jr-boxed.mxf"
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30000/1001", "-frames:v", 4, "-c:v", "jpeg2000", "-pix_fmt", "yuv420p", "-f", "mxf", boxed)
    no("export with -format j2k", source=boxed)

    def label(code):
        def act(data):
            at = bytes(data).find(bytes.fromhex("0401020203010100"))
            assert at > 0
            while at >= 0:
                data[at + 6:at + 8] = bytes(code)
                at = bytes(data).find(bytes.fromhex("0401020203010100"), at + 8)
        return act
    for why, code in (("IMF package", (5, 0x0F)), ("cinema package", (1, 3)), ("HTJ2K", (8, 1))):
        no(why, source=altered("jr-label", master, label(code)))

    def marker(data, unit, code, number=0):
        item, at = picture_places(data)[unit], -1
        for _ in range(number + 1):
            at = bytes(data[item.value:item.end]).find(bytes(code), at + 1)
            assert at >= 0
        return item.value + at

    def put(unit, code, byte, value, number=0):
        def act(data):
            data[marker(data, unit, code, number) + byte] = value
        return act

    def two_pictures(data):
        """The end of the picture, and then the start of another in the same stored unit."""
        item = picture_places(data)[6]
        first = item.value + bytes(data[item.value:item.end]).find(b"\xff\x90\x00\x0a")
        length = item.end - 2 - first
        assert length > 100000
        data[first + 4:first + 12] = data[first + 4:first + 6] + (60000).to_bytes(4, "big") + data[first + 10:first + 12]
        data[first + 60000:first + 60004] = b"\xff\xd9\xff\x4f"
    SOT, SIZ, COD = b"\xff\x90\x00\x0a", b"\xff\x51", b"\xff\x52"
    for why, act in (("HTJ2K", put(6, COD, 1, 0x50)), ("damaged", put(6, SOT, 5, 9)), ("damaged", put(6, SOT, 5, 2, 1)), ("damaged", put(6, SOT, 10, 1)), ("damaged", put(6, SOT, 8, 1)),
                     ("settings change part way through", put(6, COD, 5, 2)), ("damaged", put(6, SIZ, 7, 4)),
                     ("damaged", lambda data: data.__setitem__(picture_places(data)[6].end - 1, 0)), ("damaged", two_pictures)):
        no(why, source=altered("jr-damaged", master, act))
    no("damaged", patch=altered("jr-damaged-fix", fix, put(1, SOT, 8, 1)))
    entries = altered("jr-index", master, lambda data: data.__setitem__(entry_place(data, 6) + 2, 0x22))
    no("damaged", source=entries)


def forged(make):
    """Change single bytes all over a finished file. The full check has to notice each one."""
    master, first, _ = make()
    fix = WORK / DAMAGED_FIX
    count = len(pictures(fix.read_bytes()))
    plan, output = WORK / "ff.plan.json", WORK / "ff-output.mxf"
    plan.write_bytes(ok(CLI, "plan", master, fix, first, first + count, 0))
    ok(CLI, "apply", plan, output)
    good, bad, rng = output.read_bytes(), WORK / "ff-bad.mxf", random.Random(9)
    places = [rng.randrange(len(good)) for _ in range(30)]
    for item in picture_places(good)[first - 1:first + count + 1]:
        places += [item.value - 1, item.value, item.value + 5, rng.randrange(item.value, item.end), item.end - 1]
    others = [item for item in klvs(good) if item.key[12] != 0x15]
    places += [rng.randrange(item.value, max(item.value + 1, item.end)) for item in rng.sample(others, min(40, len(others)))]
    for at in places:
        data = bytearray(good)
        data[at] ^= 1 << rng.randrange(8)
        bad.write_bytes(data)
        assert run(CLI, "verify", plan, bad).returncode > 0, at
    print(f"PASS {len(places)} forged outputs refused")


def damaged(seed, count=70):
    """Damage the structure, index and picture headers of a master. A repair is refused, or its output still equals
    the independent result, with the index entries of the undamaged files."""
    rng = random.Random(seed)
    master, first, own_entries = DAMAGE[GROUP.rsplit("-", 1)[0]]()
    fix = WORK / DAMAGED_FIX
    original, count_accepted, reasons = master.read_bytes(), 0, set()
    new, sound_leads = pictures(fix.read_bytes()), [e[:3] for e in index_entries(original)]
    leads = sound_leads[:len(pictures(original))]
    leads[first:first + len(new)] = [e[:3] for e in index_entries(fix.read_bytes())][:len(new)] if own_entries else leads[first:first + len(new)]
    units = picture_places(original)
    others = [item for item in klvs(original) if item.key[12] != 0x15]
    index = [item for item in others if item.key[8:14] == INDEX]
    for number in range(count):
        data = bytearray(original)
        for _ in range(rng.choice((1, 1, 1, 2, 4))):
            kind = rng.random()
            if kind < .4:
                item = rng.choice(units)
                at = rng.randrange(item.value, min(item.end, item.value + 160))
            else:
                item = rng.choice(index if kind < .7 and index else others)
                at = rng.randrange(max(0, item.value - 20), max(item.value + 1, min(item.end, item.value + 600)))
            at = min(at, len(data) - 1)
            data[at] = rng.choice((0, 1, 0x7F, 0x80, 0xFF, data[at] ^ (1 << rng.randrange(8))))
        path, output = WORK / f"damaged-{number}.mxf", WORK / "damaged-output.mxf"
        path.write_bytes(data)
        result = run(CLI, "-i", path, "-patch", fix, "-at", first, output)
        assert result.returncode >= 0, (seed, number, result)
        run(CLI, "inspect", path)
        if result.returncode == 0:
            count_accepted += 1
            made = output.read_bytes()
            assert outside_pictures(path) == outside_pictures(output), (seed, number)
            expected = pictures(bytes(data))
            expected[first:first + len(new)] = new
            if GROUP.startswith("xdcam-clock"):
                expected = with_clocks_of(expected, pictures(bytes(data)), range(first, first + len(new)))
            assert pictures(made) == expected, (seed, number)
            # Bits 0x13 only tell P from B. Players find a starting point without them, so they're kept as stored. Where every
            # picture stands alone, only the bits that say so have to be right.
            plain = lambda entries: [(a, b, c & (0xEC if own_entries else 0xB0)) for a, b, c in entries]
            found, leads = plain(e[:3] for e in index_entries(made)[:len(leads)]), plain(leads)
            assert found == leads, (seed, number, [(i, a, b) for i, (a, b) in enumerate(zip(found, leads)) if a != b])
        else:
            reasons.add(result.stderr.decode().strip().splitlines()[-1][:110])
        output.unlink(missing_ok=True)
        path.unlink()
        assert not list(WORK.glob(".media-patch-*"))
    print(f"PASS {count} damaged masters, {count_accepted} accepted with the exact expected result, {len(reasons)} different refusals (seed {seed})")


def damaged_xdcam():
    global DAMAGED_FIX
    DAMAGED_FIX = xdcam("dm-fix", "1080i25", 16, True, group=16).name
    return xdcam("dm-master", "1080i25", 48, group=16), 16, True


def damaged_xdcam_clock():
    global DAMAGED_FIX
    DAMAGED_FIX = xdcam("dc-fix", "1080i2997", 16, True, group=16, muxer="bmx", change=counting((5, 0, 0, 0), 30)).name
    return xdcam("dc-master", "1080i2997", 48, group=16, muxer="bmx", change=counting((0, 0, 59, 10), 30, True)), 16, True


def damaged_avci():
    global DAMAGED_FIX
    DAMAGED_FIX = avci("da-fix", "50-1080i25", 5, True, muxer="bmx").name
    return avci("da-master", "50-1080i25", 12, muxer="bmx", wrap=("--part", "5")), 4, False


def damaged_avci_fields():
    global DAMAGED_FIX
    DAMAGED_FIX = avci_fields("db-fix", 4, True).name
    return avci_fields("db-master", 10), 4, False


def damaged_jp2k():
    global DAMAGED_FIX
    DAMAGED_FIX = jp2k("dj-fix", "one-tile", 4, True, muxer="bmx").name
    return jp2k("dj-master", "one-tile", 12, muxer="bmx", wrap=("--part", "5")), 4, False


# Findings that every coded format shares ------------------------------------------------------

def usable_starts(master, fix):
    """Where check-donor says that the whole fix fits, compared with a plan at every frame."""
    def report(*arguments):
        found = json.loads(ok(CLI, "--json", *arguments))
        return found.get("result", found)
    found, length = report("check-donor", master, fix), len(pictures(fix.read_bytes()))
    every = range(len(pictures(master.read_bytes())) - length + 1)
    works = [first for first in every if not run(CLI, "plan", master, fix, first, first + length, 0).returncode]
    everywhere = found.get("every_frame_is_a_cut_point", False)
    assert (list(every) if everywhere else found.get("usable_start_frames")) == works, (found, works)
    assert (found["earliest_start_frame"], found["latest_start_frame"]) == (works[0], works[-1]), found
    assert not everywhere or report("inspect", master).get("every_frame_is_a_cut_point"), ("inspect says otherwise", found)
    return "every frame" if everywhere else works


def placements():
    master = xdcam("xp-master", "1080i25", 61, closed=False)
    avc, wavelet = avci("xp-avci", "100-1080i25", 8), jp2k("xp-jp2k", "420-8", 8)
    for name, target, fix, starts in (
            ("one place", master, xdcam("xp-one", "1080i25", 12, True, closed=False), [49]),
            ("the whole movie", master, xdcam("xp-whole", "1080i25", 61, True, closed=False), [0]),
            # At the other frames the new pictures need more data than the master's bit rate can deliver. Frame 5 is so close
            # that FFmpeg 9.0 and 9.1 encode it on different sides.
            ("XDCAM I-frames", xdcam("xp-intra", "1080i25", 12, group=1, between=0), xdcam("xp-intra-fix", "1080i25", 4, True, group=1, between=0), [0, 1, 6, 7, 8]),
            ("AVC-Intra", avc, avci("xp-avci-fix", "100-1080i25", 3, True), "every frame"),
            ("a whole AVC-Intra movie", avc, avci("xp-avci-whole", "100-1080i25", 8, True), "every frame"),
            ("JPEG 2000", wavelet, jp2k("xp-jp2k-fix", "420-8", 3, True), "every frame")):
        found = usable_starts(target, fix)
        firm = [start for start in found if start != 5] if name == "XDCAM I-frames" else found
        assert firm == starts, (name, found)
        print("PASS check-donor", name, found, flush=True)
    # docs/MXF.md tells readers to take the end of a range from the second list.
    found = json.loads(ok(CLI, "--json", "inspect", master).splitlines()[-1])["result"]
    assert (found["cut_points"], found["range_end_points"], found["frames"]) == ([0, 13, 25, 37, 49], [61], 61), found
    refused("The closest range that works is frames 13 through 60", "plan", master, WORK / "xp-one.mxf", 13, 25, 0)


def endings(kind, mark):
    """The last picture may also say that the stream ends. That mark can't move into the middle of a new file."""
    count, half, output = 26, 13, WORK / "end-output.mxf"

    def put(name, source, change, unit=-1):
        def act(data):
            item = picture_places(data)[unit]
            body = change(bytes(data[item.value:item.end]).rstrip(b"\0"))
            assert len(body) <= item.end - item.value, "no padding left"
            data[item.value:item.end] = body.ljust(item.end - item.value, b"\0")
        return altered(name, source, act)

    def make(name, frames, fix=False, ends=True):
        # bmx keeps the MPEG-2 mark. It drops the AVC one, which goes into the padding of the finished picture.
        if kind == "xdcam":
            path = xdcam(name, "1080i25", frames, fix, muxer="bmx", change=lambda raw: raw + mark if ends else raw)
        else:
            path = avci(f"{name}-plain", "100-1080i25", frames, fix)
            path = put(name, path, lambda body: body + mark) if ends else path
        assert pictures(path.read_bytes())[-1].rstrip(b"\0").endswith(mark) == ends
        return path

    plain, plain_fix = make("end-plain", count, ends=False), make("end-plain-fix", half, True, ends=False)
    master, fix, longer = make("end-master", count), make("end-fix", half, True), make("end-longer", count, True)
    assert shown(master) == shown(plain)
    ok(CLI, "inspect", master)
    for name, target, edit in (("kept", master, picture_fix(plain_fix, 0, half, 0)), ("dropped", master, picture_fix(plain_fix, half, count, 0)),
                               ("added", plain, picture_fix(fix, half, count, 0)), ("swapped", master, picture_fix(fix, half, count, 0)),
                               ("unused", master, picture_fix(longer, 0, half, 0))):
        _, made = check(f"end-{name}", target, [edit], 25, (0, half - 1, half, count - 1))
        made.unlink()
    mono = wave("end-mono.wav", 1, "25", 4, seed=71)
    _, made = wide.check_list("end-sound", master, [sound_fix(mono, 1000, 3000, "1.1=1.1", (3, 1, 1)), sound_fix(mono, 0, 100, "2.1=1.1", (3, 1, 1))], full=False)
    direct = WORK / "end-direct.mxf"
    ok(CLI, "-i", master, "-audio", mono, "-map-a", "1.1=1.1", "-at-sample", 1000, direct)
    for path in (made, direct):
        assert pictures(path.read_bytes()) == pictures(master.read_bytes())
        path.unlink()
    print("PASS sound fixes keep the ending", flush=True)

    why, fixes = "also ends its video stream", WORK / "end-fixes.json"
    fixes.write_text(json.dumps([{**edit, "donor": str(edit["donor"])} for edit in (picture_fix(fix, 0, half, 0), picture_fix(plain_fix, half, count, 0))]))
    for route in (("plan", plain, fix, 0, half, 0), ("-i", plain, "-patch", fix, "-at", 0, output), ("plan-many", plain, fixes)):
        print("PASS refused:", refused(why, *route, output=output), flush=True)
    assert usable_starts(plain, fix) == [half]

    # Before the picture is whole, before another picture, twice, and in a picture that isn't the last.
    source = make("end-room", count, ends=False)
    last_row = b"\0\0\1\x44" if kind == "xdcam" else b"\0\0\1\x65"
    def split(body):
        at = body.rindex(last_row)
        return body[:at] + mark + (body[at:] if kind == "avci" else body[at:-len(mark)])
    wrong = [("inside the last picture", split, -1)]
    if kind == "avci":
        wrong += [("before a settings unit", lambda body: body + mark + b"\0\0\1\x09\x10", -1), ("in an earlier picture", lambda body: body + mark, 14)]
    else:
        wrong += [("before a user data unit", lambda body: body[:-12] + mark + b"\0\0\1\xb2abcd", -1), ("in an earlier picture", lambda body: body[:-4] + mark, 14)]
    sequence, stream = b"\0\0\1\x0a", b"\0\0\1\x0b"
    orders = {"avci": (stream + sequence, stream + stream, sequence + sequence, sequence + stream + sequence), "xdcam": (mark + mark,)}[kind]
    for marks in orders:
        path = put("end-order", source, lambda body: (body if kind == "avci" else body[:-len(marks)]) + marks)
        for route in (("plan", path, plain_fix, 0, half, 0), ("-i", plain, "-patch", path, "-at", 0, output)):
            print("PASS refused", marks.hex(), refused("goes on after the end", *route, output=output), flush=True)
    for name, change, unit in wrong:
        print("PASS refused", name, refused("Master rejected", "plan", put("end-wrong", source, change, unit), plain_fix, 0, half, 0, output=output), flush=True)


DAMAGE, DAMAGED_FIX = {"xdcam-clock-damaged": damaged_xdcam_clock, "jp2k-damaged": damaged_jp2k, "xdcam-damaged": damaged_xdcam, "avci-damaged": damaged_avci, "avci-fields-damaged": damaged_avci_fields}, ""


def warning_codes():
    """Exercise the desktop preview and receipt fields for each coded MXF format."""
    cases = (
        ('xdcam', xdcam('warning-xdcam-master', '1080i25', 26), xdcam('warning-xdcam-fix', '1080i25', 13, True), 0, 13),
        ('avci', avci('warning-avci-master', '100-1080i25', 6), avci('warning-avci-fix', '100-1080i25', 3, True), 1, 3),
        ('jp2k', jp2k('warning-jp2k-master', '420-8', 6), jp2k('warning-jp2k-fix', '420-8', 3, True), 1, 3),
    )
    for name, master, fix, first, end in cases:
        _, output = check('warning-' + name, master, [picture_fix(fix, first, end, 0)], 25)
        output.unlink()
        print('PASS warning code', name, flush=True)


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    {"warning": warning_codes, "xdcam": xdcam_layouts, "xdcam-groups": xdcam_groups, "xdcam-refusals": xdcam_refusals, "xdcam-forged": forged_seeks,
     "xdcam-clock": xdcam_clocks, "xdcam-clock-refusals": xdcam_clock_refusals, "xdcam-clock-proof": xdcam_clock_proof,
     "placements": placements, "xdcam-ending": lambda: endings("xdcam", b"\0\0\1\xb7"),
     "avci-ending": lambda: endings("avci", b"\0\0\1\x0a"), "avci-ending-stream": lambda: endings("avci", b"\0\0\1\x0a\0\0\1\x0b"),
     "avci": avci_layouts, "avci-display": avci_display, "avci-fields": avci_field_pairs, "avci-refusals": avci_refusals,
     **{f"jp2k-{part + 1}": lambda part=part: jp2k_layouts(part) for part in range(4)}, "jp2k-refusals": jp2k_refusals,
     "avci-forged": lambda: forged(damaged_avci), "avci-fields-forged": lambda: forged(damaged_avci_fields), "jp2k-forged": lambda: forged(damaged_jp2k),
     **{f"{kind}-{seed}": lambda seed=seed: damaged(seed) for kind in DAMAGE for seed in range(1, 5)}}[GROUP]()


if __name__ == "__main__":
    main()
