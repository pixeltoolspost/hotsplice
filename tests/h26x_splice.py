# SPDX-License-Identifier: GPL-3.0-only
"""Replace whole H.264 or H.265 groups in MOV and MP4 masters and judge the result with independent decoders.

Hot/Splice never decodes these pictures, so nothing here trusts its own report. Every accepted output is
decoded in full by FFmpeg, and by Apple's decoder on a Mac, then compared with separate decodes of the
master and the fix. The refusal cases are files that would show a wrong picture if they were accepted.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from fractions import Fraction
import json
from pathlib import Path
import struct
import subprocess
import sys
import time

from dnx_mov import boxes, call, child, file_hash, video_chain

GROUP = 12
CLOSED = f"keyint={GROUP}:min-keyint={GROUP}:scenecut=0:open-gop=0"
HEVC = False
FAULTY = b"Lavf62.12.102"  # FFmpeg 8.1.2


def codec_name():
    return "H.265" if HEVC else "H.264"


def cli(binary, *args, refuses=None):
    text = call(binary, "--json", *args, refuses=refuses)
    return text if refuses else json.loads(text)["result"]


def encode(path, frames, *, fix=False, rate="24", params=CLOSED, encoder=None, options=(), size="320x180",
           pixel="yuv420p", sound=None, clock=None, faststart=False, muxer=(), start=0, filters="", extra_inputs=()):
    """Each picture carries its own number, so a shifted or repeated picture can't look right."""
    source = f"testsrc=size={size}:rate={rate}:decimals=3"
    chain = (f"trim=start_frame={start}:end_frame={start+frames},setpts=PTS-STARTPTS,"
             + ("negate," if fix else "") + "setsar=1" + filters)
    inputs = ["-f", "lavfi", "-i", source]
    tracks = ["-map", "0:v"]
    if sound:
        inputs += ["-f", "lavfi", "-i", "sine=f=443:r=48000"]
        tracks += ["-map", "1:a", "-c:a", sound, "-shortest"]
    if encoder is None and HEVC:
        coding = ["-c:v", "libx265", "-preset", "fast", "-x265-params", params + ":pools=2:frame-threads=1:log-level=none"]
        options = ["-tag:v", "hvc1", *options]
    elif encoder is None:
        coding = ["-c:v", "libx264", "-preset", "medium", "-threads", 2, "-x264-params", params]
    else:
        coding = ["-c:v", encoder, "-g", GROUP, "-b:v", "2M"]
    call("ffmpeg", "-n", "-nostdin", "-v", "error", *inputs, *extra_inputs, *tracks, "-vf", chain, "-pix_fmt", pixel, *coding,
         "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", *options,
         *(["-timecode", clock] if clock else ["-write_tmcd", 0]), *(["-movflags", "+faststart"] if faststart else []),
         *muxer, path)
    return path


def tracks(data):
    return [box for box in boxes(data, *child(data, (None, 0, 0, len(data)), b"moov")[2:]) if box[0] == b"trak"]


def lengths(data, track=None):
    """Where a media header keeps its duration, the duration of the stored samples, and one frame."""
    media = child(data, track or video_chain(data)[1], b"mdia")
    header = child(data, media, b"mdhd")[2]
    times = child(data, child(data, child(data, media, b"minf"), b"stbl"), b"stts")[2]
    assert not data[header], "a 64-bit media header"
    runs = [struct.unpack_from(">II", data, times + 8 + 8 * i) for i in range(struct.unpack_from(">I", data, times + 4)[0])]
    return header + 16, sum(count * ticks for count, ticks in runs), runs[0][1]


def shown(path, decoder="software"):
    """Every displayed picture in order, as its time and a hash of its decoded planes."""
    hardware = ["-hwaccel", "videotoolbox"] if decoder == "apple" else []
    rows = call("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-err_detect", "explode", *hardware, "-i", path,
                "-map", "0:v:0", "-fps_mode", "passthrough", "-f", "framemd5", "-")
    fields = [row.split(b",") for row in rows.splitlines() if row and not row.startswith(b"#")]
    return [(int(field[2]), field[5].strip()) for field in fields]


def packets(path, stream):
    result = json.loads(call("ffprobe", "-v", "error", "-select_streams", stream, "-show_packets", "-show_data_hash",
                             "sha256", "-of", "json", path))
    return [(p.get("pts"), p.get("dts"), p.get("duration"), p["flags"], p["data_hash"]) for p in result["packets"]]


def facts(path):
    """Everything FFprobe says about the file, without the values that a new picture must change."""
    result = json.loads(call("ffprobe", "-v", "error", "-show_streams", "-show_format", "-show_chapters", "-of", "json", path))
    result["format"].pop("filename")
    for item in [result["format"], *result["streams"]]:
        for key in ("size", "bit_rate", "max_bit_rate"):
            item.pop(key, None)
    return result


def check_output(master, fix, output, first, end, fix_first, decoders, corrected=False):
    for decoder in decoders:
        old, new, made = shown(master, decoder), shown(fix, decoder), shown(output, decoder)
        assert len(old) == len(made), (decoder, "picture count", len(old), len(made))
        assert [time for time, _ in old] == [time for time, _ in made], (decoder, "picture times")
        for index, (_, picture) in enumerate(made):
            inside = first <= index < end
            wanted = new[fix_first + index - first][1] if inside else old[index][1]
            assert picture == wanted, (decoder, "wrong picture", index)
            assert not inside or picture != old[index][1], (decoder, "the old picture is still there", index)
    before, after = facts(master), facts(output)
    if corrected:  # the master's edit list can be a tick short, and the new one never is
        pictures = [next(stream for stream in found["streams"] if stream["codec_type"] == "video") for found in (before, after)]
        assert pictures[1]["duration_ts"] == lengths(output.read_bytes())[1], "the corrected length"
        for key in ("duration", "duration_ts"):
            pictures[0][key] = pictures[1][key]
    assert before == after, "stream facts"
    kinds = [stream["codec_type"] for stream in facts(master)["streams"]]
    for index, kind in enumerate(kinds):
        if kind != "video":
            assert packets(master, index) == packets(output, index), ("retained track", index)
    # Starting anywhere must show the same pictures as playing through. A player trusts the keyframe table for this.
    old = shown(output)
    times = [(time, flags) for time, _, _, flags, _ in packets(output, "v:0")]
    order = sorted(time for time, _ in times)
    listed = [order.index(time) for time, flags in times if "K" in flags and first <= order.index(time) < end]
    inside = {place for start, stop in zip(listed, [*listed[1:], end]) for place in (start, (start + stop) // 2, stop - 1)}
    inside = set(sorted(inside)[::max(1, len(inside) // 9)])
    # Pictures stored after a keyframe and shown before it. FFmpeg jumps to the keyframe instead, in any encoder's own files too.
    leading, latest = {}, 0
    for time, flags in times:
        latest = order.index(time) if "K" in flags else latest
        if order.index(time) < latest:
            leading[order.index(time)] = latest
    rate = Fraction(facts(output)["streams"][kinds.index("video")]["r_frame_rate"])
    for join in {first, min(end, len(old) - 1)} | inside:
        rows = call("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-ss", f"{max(0, float(join / rate) - 0.0001):.6f}", "-i", output,
                    "-map", "0:v:0", "-frames:v", 3, "-fps_mode", "passthrough", "-f", "framemd5", "-")
        found = [row.rsplit(b",", 1)[1].strip() for row in rows.splitlines() if row and not row.startswith(b"#")]
        assert found in [[picture for _, picture in old[at:at + 3]] for at in {join, leading.get(join, join)}], ("seek", join)


def splice(binary, work, name, master, fix, first, end, fix_first=0, decoders=("software",), corrected=False):
    """Preview, plan, apply and verify, then check the finished file independently."""
    before = file_hash(master), file_hash(fix)
    plan = work / f"{name}.json"
    plan.write_bytes(call(binary, "plan", master, fix, first, end, fix_first))
    output = work / f"{name}-out{master.suffix}"
    preview = cli(binary, "--dry-run", "apply", plan, output)
    assert preview.get("levels_note_code") == "no_decoder", preview
    receipt = cli(binary, "apply", plan, output)
    # The product has no decoder for these pictures. It must never claim that it looked at a picture.
    assert receipt["decoded_frames"] == 0 and receipt["verification"] == "coded-pictures", receipt
    assert receipt.get("levels_note_code") == "no_decoder", receipt
    assert cli(binary, "verify", plan, output)["media_verified"]
    check_output(master, fix, output, first, end, fix_first, decoders, corrected)
    assert before == (file_hash(master), file_hash(fix)), "an input changed"
    return output


def refuse(binary, work, name, master, fix, first, end, fix_first, reason):
    text = call(binary, "--json", "plan", master, fix, first, end, fix_first, refuses=reason)
    assert not (work / f"{name}-out.mov").exists()
    return text


def mutate(source, path, change):
    data = bytearray(source.read_bytes())
    change(data)
    path.write_bytes(data)
    return path


def table(data, kind):
    return child(data, video_chain(data)[4], kind)


def sample_offsets(data):
    """Where each stored picture starts, read from the tables without help from the product."""
    sizes, chunks = table(data, b"stsz")[2], table(data, b"stsc")[2]
    kind = next(k for k, *_ in boxes(data, *video_chain(data)[4][2:]) if k in (b"stco", b"co64"))
    offsets, wide = table(data, kind)[2], kind == b"co64"
    count = struct.unpack_from(">I", data, sizes + 8)[0]
    total = struct.unpack_from(">I", data, offsets + 4)[0]
    runs = [struct.unpack_from(">III", data, chunks + 8 + 12 * i) for i in range(struct.unpack_from(">I", data, chunks + 4)[0])]
    found = []
    for i, (first, per_chunk, _) in enumerate(runs):
        last = runs[i + 1][0] if i + 1 < len(runs) else total + 1
        for chunk in range(first, last):
            at = struct.unpack_from(">Q" if wide else ">I", data, offsets + 8 + (8 if wide else 4) * (chunk - 1))[0]
            for _ in range(per_chunk):
                size = struct.unpack_from(">I", data, sizes + 12 + 4 * len(found))[0]
                found.append((at, size))
                at += size
    assert len(found) == count
    return found


def units(data, sample):
    at, size = sample
    end = at + size
    while at < end:
        length, = struct.unpack_from(">I", data, at)
        yield data[at + 4] >> 1 & 63 if HEVC else data[at + 4] & 31, at + 4, length
        at += 4 + length


def displayed_units(path):
    """Map displayed frame numbers to NAL types, independently of decode order."""
    data = path.read_bytes()
    samples = sample_offsets(data)
    packets = json.loads(call('ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_packets',
                              '-show_entries', 'packet=pts', '-of', 'json', path))['packets']
    assert len(packets) == len(samples)
    order = sorted(range(len(packets)), key=lambda i: int(packets[i]['pts']))
    assert len({int(packet['pts']) for packet in packets}) == len(packets)
    return [[kind for kind, _, _ in units(data, samples[i])] for i in order]


ENCODERS = {
    # Groups with pyramid B pictures, plain B pictures, none, and pictures that are all keyframes.
    "pyramid": {}, "plain-b": {"params": CLOSED + ":bframes=2:b-pyramid=none"}, "no-b": {"params": CLOSED + ":bframes=0"},
    "intra": {"params": "keyint=1:bframes=0"}, "slices": {"params": CLOSED + ":slices=4"}, "high422": {"pixel": "yuv422p10le"},
    "high10": {"pixel": "yuv420p10le"}, "high444": {"pixel": "yuv444p"},
}
HEVC_ENCODERS = {
    "pyramid": {}, "plain-b": {"params": CLOSED + ":bframes=2:b-pyramid=0"}, "no-b": {"params": CLOSED + ":bframes=0"},
    "intra": {"params": "keyint=1:bframes=0"}, "slices": {"params": CLOSED + ":slices=2"}, "hev1": {"options": ["-tag:v", "hev1"]},
    "leading": {"params": CLOSED + ":radl=2:bframes=3"}, "repeated": {"params": CLOSED + ":repeat-headers=1:hash=1:aud=1"},
    "main10": {"pixel": "yuv420p10le"}, "main12": {"pixel": "yuv420p12le"}, "main422": {"pixel": "yuv422p10le"},
    "main444": {"pixel": "yuv444p"},
}


def first_shown(path):
    """The first picture shown from each group, read from FFprobe's packets. Leading pictures come before their keyframe."""
    groups, times = [], []
    for time, _, _, flags, _ in packets(path, "v:0"):
        times.append(time)
        if "K" in flags:
            groups.append([])
        groups[-1].append(time)
    order = {time: index for index, time in enumerate(sorted(times))}
    return [order[min(group)] for group in groups]


def matrix(binary, work, decoders, pool):
    jobs = []
    for style, options in (HEVC_ENCODERS if HEVC else ENCODERS).items():
        for suffix in (".mov", ".mp4"):
            for rate in ("24", "30000/1001") if style == "pyramid" else ("24000/1001",):
                jobs.append((style, options, suffix, rate))

    def run(job):
        style, options, suffix, rate = job
        name = f"{style}-{rate.split('/')[0]}{suffix[1:]}"
        sound = "aac" if suffix == ".mp4" else "pcm_s24le"
        master = encode(work / f"{name}-m{suffix}", 60, rate=rate, sound=sound, clock="01:00:00:00" if suffix == ".mov" else None,
                        faststart=rate != "24", **options)
        whole = encode(work / f"{name}-f{suffix}", 24, fix=True, rate=rate, start=24, **options)
        longer = encode(work / f"{name}-g{suffix}", 60, fix=True, rate=rate, **options)
        # Apple's decoders take 4:2:0, with 10 bits only in H.265.
        used = decoders if options.get("pixel") in (None, "yuv420p10le" if HEVC else None) else decoders[:1]
        cuts = [0, 12, 24, 36, 48]
        if style == "leading":  # Some x265 builds ignore this option and write no leading pictures.
            cuts = first_shown(master)
            assert cuts in ([0, 12, 24, 36, 48], [0, 10, 22, 34, 46]) and cuts == first_shown(longer), cuts
            assert cli(binary, "inspect", master)["cut_points"] == cuts
        if cuts[2] == 24:
            splice(binary, work, name + "-middle", master, whole, 24, 48, decoders=used)
        else:  # The keyframe is picture 24, but the two pictures before it can't be shown without it.
            refuse(binary, work, name, master, whole, 24, 48, 0, "22 through 59")
            splice(binary, work, name + "-middle", master, longer, 22, 46, 22, decoders=used)
        splice(binary, work, name + "-start", master, longer, 0, cuts[1], decoders=used)
        splice(binary, work, name + "-end", master, longer, cuts[4], 60, cuts[4], decoders=used)
        splice(binary, work, name + "-all", master, longer, 0, 60, decoders=used)
        if style == "intra":
            splice(binary, work, name + "-one", master, longer, 31, 32, 31, decoders=used)
            if HEVC:
                splice(binary, work, name + "-moved", master, longer, 31, 32, 30, decoders=used)
            else:  # Neighboring keyframes need different numbers, and this encoder alternates between two.
                refuse(binary, work, name, master, longer, 31, 32, 30, "carry the same number")
        return 4
    return sum(pool.map(run, jobs))


def tail(binary, work, decoders):
    """A fix or a master can end part way through a group. The end of the file is still a clean cut."""
    master = encode(work / "tail-m.mp4", 55)
    fix = encode(work / "tail-f.mp4", 19, fix=True, start=36)
    splice(binary, work, "tail", master, fix, 36, 55, decoders=decoders)
    refuse(binary, work, "tail-short", master, fix, 24, 43, 0, "can only be cut")
    return 2


def uneven(binary, work, decoders):
    """Scene-cut keyframes make groups of different lengths. Only the outer edges need to line up."""
    master = encode(work / "uneven-m.mov", 60)
    fix = encode(work / "uneven-f.mov", 24, fix=True, options=["-force_key_frames", "expr:eq(n,0)+eq(n,5)+eq(n,17)"])
    splice(binary, work, "uneven", master, fix, 12, 36, decoders=decoders)
    return 1


def move_offsets(data, start, by):
    """Shift every stored chunk offset at or after start, in every track."""
    movie = child(data, (None, 0, 0, len(data)), b"moov")
    for track in (box for box in boxes(data, *movie[2:]) if box[0] == b"trak"):
        tables = child(data, child(data, child(data, track, b"mdia"), b"minf"), b"stbl")
        kind, _, body, _ = next(box for box in boxes(data, *tables[2:]) if box[0] in (b"stco", b"co64"))
        form, width = (">Q", 8) if kind == b"co64" else (">I", 4)
        for index in range(struct.unpack_from(">I", data, body + 4)[0]):
            at = body + 8 + width * index
            old, = struct.unpack_from(form, data, at)
            struct.pack_into(form, data, at, old + by if old >= start else old)


def layouts(binary, work, decoders):
    """Media split over two boxes, and a QuickTime movie from before the brand box."""
    count = 0
    for suffix in (".mov", ".mp4"):
        master = encode(work / f"plain{suffix}", 60, sound="aac" if suffix == ".mp4" else "pcm_s24le")
        fix = encode(work / f"fix{suffix}", 24, fix=True, start=24)

        def split(data):
            media = child(data, (None, 0, 0, len(data)), b"mdat")
            middle = next(at for at, _ in sample_offsets(data)[30:] if at in chunk_starts(data))
            move_offsets(data, middle, 8)
            struct.pack_into(">I", data, media[1], middle - media[1])
            data[middle:middle] = struct.pack(">I4s", media[3] - middle + 8, b"mdat")

        def unbranded(data):
            brand = child(data, (None, 0, 0, len(data)), b"ftyp")
            move_offsets(data, 0, brand[1] - brand[3])
            del data[brand[1]:brand[3]]

        cases = {"split": split} if suffix == ".mp4" else {"split": split, "unbranded": unbranded}
        for name, change in cases.items():
            old = mutate(master, work / f"{name}{suffix}", change)
            assert shown(old) == shown(master), "the test file shows other pictures"
            splice(binary, work, f"{name}-{suffix[1:]}", old, fix, 24, 48, decoders=decoders)
            new = mutate(fix, work / f"{name}-fix{suffix}", unbranded) if name == "unbranded" else fix
            splice(binary, work, f"{name}-{suffix[1:]}-fix", old, new, 24, 48, decoders=decoders)
            count += 2
    return count


def chunk_starts(data):
    kind, _, body, _ = next(box for box in boxes(data, *video_chain(data)[4][2:]) if box[0] in (b"stco", b"co64"))
    total = struct.unpack_from(">I", data, body + 4)[0]
    return set(struct.unpack_from(f">{total}{'Q' if kind == b'co64' else 'I'}", data, body + 8))


def apple(binary, work, decoders, whole):
    done = 0
    for suffix in (".mov", ".mp4"):
        for reorder in (0, 2):
            name = f"apple-{reorder}{suffix[1:]}"
            options = {"encoder": "h264_videotoolbox", "options": ["-bf", reorder, "-profile:v", "high", "-allow_sw", 1]}
            if HEVC:
                options = {"encoder": "hevc_videotoolbox", "options": ["-bf", reorder, "-tag:v", "hvc1", "-allow_sw", 1]}
            # This encoder can repeat a decode time. Use a uniform decode clock.
            options["options"] += ["-bsf:v", f"setts=pts=PTS:dts=N-{reorder}"]
            master = encode(work / f"{name}-m{suffix}", 60, **options)
            if whole:
                first, end = 0, 60
            else:
                report = cli(binary, "inspect", master)
                starts = report["cut_points"]
                ends = report.get("range_end_points", [*starts, 60])
                ranges = [(first, end) for first in starts[1:] for end in ends if end > first]
                if not ranges:
                    print(f"NOT EXERCISED apple-partial {name}: no clean interior start", flush=True)
                    continue
                first, end = ranges[0]
            # Encode just the requested run. A separate 60-frame fix can have no
            # matching donor end when the two files use different cut directions.
            fix = encode(work / f"{name}-f{suffix}", end-first, fix=True, **options)
            splice(binary, work, name, master, fix, first, end, decoders=decoders)
            print(f"PASS apple-{'whole' if whole else 'partial'} {name}", flush=True)
            done += 1
    return done


def apple_decoder_partial(binary, work, decoders):
    # Require a known partial repair even when a VideoToolbox encoder happens to
    # produce only a whole-file range. Both independent decoders check the joins.
    for suffix in (".mov", ".mp4"):
        master = encode(work / ("master" + suffix), 48, params=CLOSED + ":b-adapt=0")
        fix = encode(work / ("fix" + suffix), 12, params=CLOSED + ":b-adapt=0", fix=True, start=12)
        splice(binary, work, suffix[1:], master, fix, 12, 24, decoders=decoders)
    return 2


def whole_movie_refusal(binary, work):
    master = encode(work / "single-group.mov", 60, params="keyint=120:min-keyint=120:scenecut=0:open-gop=0")
    fix = encode(work / "fix.mov", 12, fix=True)
    report = cli(binary, "inspect", master)
    assert report["cut_points"] == [0], report
    refuse(binary, work, "single-group", master, fix, 12, 24, 0, "the whole movie")
    return 1


def cut_points(binary, work):
    master = encode(work / "cuts-m.mov", 60, clock="01:00:00:00")
    fix = encode(work / "cuts-f.mov", 60, fix=True)
    report = cli(binary, "inspect", master)
    assert report["cut_points"] == [0, 12, 24, 36, 48], report
    # One frame off at either end, at the master or in the fix, and the range that would work.
    for first, end, fix_first, hint in ((13, 24, 12, "12 through 23"), (12, 25, 12, "12 through 35"), (30, 42, 24, "24 through 47")):
        text = refuse(binary, work, "off", master, fix, first, end, fix_first, "can only be cut").decode()
        assert hint in text and "01:00:0" in text, text
    text = refuse(binary, work, "fix-off", master, fix, 12, 24, 5, "The fix can only be cut").decode()
    assert "0 through 11" in text, text
    call(binary, "splice", "-i", master, "-patch", encode(work / "cuts-s.mov", 7, fix=True), "-at", 12, work / "off-out.mov",
         refuses="12 through 23")
    donor = cli(binary, "check-donor", master, encode(work / "cuts-g.mov", 24, fix=True))
    assert donor["compatible"] and donor["usable_start_frames"] == [0, 12, 24, 36], donor
    call(binary, "splice", "-i", master, "-patch", fix, "-at", 0, "--full-decode", work / "decode-out.mov", refuses=f"no {codec_name()} decoder")
    return 7


def keyframe_tables(binary, work, decoders):
    """A player jumps to the pictures that the keyframe table lists. One that needs an earlier picture shows the wrong thing."""
    def second_entry(data):  # the reviewer's case: entry 13 becomes 14, away from both edges
        struct.pack_into(">I", data, table(data, b"stss")[2] + 12, 14)

    def extra_entry(data):  # the last entry moves to the picture after it
        at = table(data, b"stss")[2]
        count, = struct.unpack_from(">I", data, at + 4)
        last, = struct.unpack_from(">I", data, at + 4 + 4 * count)
        struct.pack_into(">I", data, at + 4 + 4 * count, last + 1)

    def no_table(data):  # without a table, every picture counts as a keyframe
        _, start, _, end = table(data, b"stss")
        for box in video_chain(data)[:5]:
            struct.pack_into(">I", data, box[1], struct.unpack_from(">I", data, box[1])[0] - (end - start))
        del data[start:end]

    count = 0
    for suffix in (".mov", ".mp4"):
        for style, params in {"b": CLOSED, "no-b": CLOSED + ":bframes=0"}.items():
            name = f"{style}-{suffix[1:]}"
            master = encode(work / f"{name}-m{suffix}", 60, params=params, sound="aac" if suffix == ".mp4" else "pcm_s24le")
            fix = encode(work / f"{name}-f{suffix}", 36, fix=True, params=params)
            splice(binary, work, name, master, fix, 12, 48, decoders=decoders)
            for fault, change in {"second": second_entry, "last": extra_entry, "none": no_table}.items():
                bad = mutate(fix, work / f"{name}-{fault}{suffix}", change)
                assert shown(bad) == shown(fix), "the fault shows only when a player jumps"
                refuse(binary, work, f"{name}-{fault}", master, bad, 12, 48, 0, "keyframe table")
                call(binary, "splice", "-i", master, "-patch", bad, "-at", 12, work / f"{name}-{fault}-out{suffix}", refuses="keyframe table")
                assert not (work / f"{name}-{fault}-out{suffix}").exists()
                count += 1
            # The master's own entries stay in the new movie wherever its pictures do.
            early, late, all_listed = (mutate(master, work / f"{name}-master-{fault}{suffix}", change) for fault, change in
                                       {"second": second_entry, "last": extra_entry, "none": no_table}.items())
            both = mutate(early, work / f"{name}-master-both{suffix}", extra_entry)
            for fault, bad, first, end, reason in (("before", early, 24, 60, "master's keyframe table"), ("after", late, 12, 36, "master's keyframe table"),
                                                   ("all", all_listed, 12, 48, "Every picture in the master is a keyframe")):
                assert shown(bad) == shown(master), "the fault shows only when a player jumps"
                refuse(binary, work, f"{name}-master-{fault}", bad, fix, first, end, 0, reason)
                count += 1
            for command in (("splice", "-i", late, "-patch", fix, "-at", 0), ("check-donor", both, fix)):
                made = work / f"{name}-kept-out{suffix}"
                call(binary, *command, *([made] if command[0] == "splice" else []), refuses="master's keyframe table")
                assert not made.exists()
            # A wrong entry on a picture that gets replaced goes away with it.
            splice(binary, work, f"{name}-replaced", early, fix, 0, 36, decoders=decoders)
            count += 3
        # With several fixes, only what none of them replaces is kept.
        for name, places, reason in (("some", ((24, 36), (48, 60)), "master's keyframe table"), ("both", ((0, 24), (36, 48)), None)):
            recipe, made = work / f"{name}{suffix}.json", work / f"{name}-out{suffix}"
            recipe.write_text(json.dumps([{"kind": "picture", "donor": str(fix), "first": first, "end": end, "donor_first": 0}
                                          for first, end in places]))
            cli(binary, "splice-many", early, recipe, made, refuses=reason)
            assert made.exists() == (not reason)
            count += 1
        # A sound fix keeps every picture, so it keeps every wrong entry too.
        if suffix == ".mov":
            wave, recipe = work / "wave.wav", work / "sounds.json"
            call("ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "sine=f=880:r=48000:d=0.5", "-c:a", "pcm_s24le", wave)
            recipe.write_text(json.dumps([{"kind": "audio", "donor": str(wave), "donor_first": 4, "samples": 1800, "map": "1.1=1.1", "at_sample": at}
                                          for at in (4500, 12000)]))
            for fault, bad in {"clean": master, "second": early, "last": late}.items():
                reason = None if fault == "clean" else "master's keyframe table"
                for way, command in {"audio": ("audio", "-i", bad, "-audio", wave, "-map-a", "1.1=1.1", "-at-sample", 24000),
                                     "sounds": ("splice-many", bad, recipe)}.items():
                    made = work / f"{fault}-{way}.mov"
                    cli(binary, *command, made, refuses=reason)
                    assert made.exists() == (not reason) and (reason or shown(made) == shown(master))
                    count += 1
        # Leaving a keyframe out of the table is safe. Players start from the one before.
        short = mutate(fix, work / f"short{suffix}", drop_second)
        splice(binary, work, f"short-{suffix[1:]}", master, short, 12, 48, decoders=decoders)
        # Open keyframes are valid seek entries. H.264 still cannot cut there.
        opened = CLOSED.replace("open-gop=0", "open-gop=1") + ":bframes=3"
        master, fix = (encode(work / f"open-{side}{suffix}", 60, fix=side == "f", params=opened) for side in "mf")
        assert sum("K" in packet[3] for packet in packets(fix, "v:0")) == 5
        points=cli(binary, "inspect", fix)["cut_points"]
        assert (points[0]==0 and len(points)>1) if HEVC else points==[0], points
        made = splice(binary, work, f"open-{suffix[1:]}", master, fix, 0, 60, decoders=decoders)
        assert [packet[3] for packet in packets(made, "v:0")] == [packet[3] for packet in packets(fix, "v:0")]
        count += 2
    # An hour with a cut every two seconds. Looking for a place must not read every picture again at each one.
    group = encode(work / "group.mp4", 60, rate="30", params="keyint=60:min-keyint=60:scenecut=0:open-gop=0:bframes=0", size="160x96")
    call("ffmpeg", "-v", "error", "-stream_loop", 1799, "-i", group, "-c", "copy", work / "hour.mp4")
    start = time.monotonic()
    found = cli(binary, "check-donor", work / "hour.mp4", group)
    assert len(found["usable_start_frames"]) == 1800 and time.monotonic() - start < 5, ("slow", time.monotonic() - start)
    return count + 1


def drop_second(data):
    """Takes the second entry out of the keyframe table."""
    _, start, body, end = table(data, b"stss")
    count, = struct.unpack_from(">I", data, body + 4)
    for box in [*video_chain(data)[:5], (None, start)]:
        struct.pack_into(">I", data, box[1], struct.unpack_from(">I", data, box[1])[0] - 4)
    struct.pack_into(">I", data, body + 4, count - 1)
    del data[body + 12:body + 16]


def refusals(binary, work, pool):
    """Every one of these can decode without an error and still show the wrong picture."""
    good = encode(work / "good-m.mov", 60, clock="01:00:00:00")
    fix = encode(work / "good-f.mov", 24, fix=True)
    good4, fix4 = encode(work / "good-m.mp4", 60), encode(work / "good-f.mp4", 24, fix=True)

    def file(name, **options):
        return lambda: encode(work / name, options.pop("frames", 24), fix="-f" in name, **options)

    def wrong_type(data):  # a keyframe that is only marked as one
        for kind, at, _ in units(data, sample_offsets(data)[12]):
            if kind in ((19, 20) if HEVC else (5,)):
                data[at] = data[at] & 0x81 | 1 << 1 if HEVC else data[at] & 0xE0 | 1

    def false_sync(data):  # the sync table lists a picture that depends on others
        at = table(data, b"stss")[2]
        struct.pack_into(">I", data, at + 12, 12)

    def one_frame_long(data):  # the media header declares a frame that isn't there
        at, stored, frame = lengths(data)
        struct.pack_into(">I", data, at, stored + frame)

    def swapped_times(data):  # two pictures trade display times
        at = table(data, b"ctts")[2]
        rows = struct.unpack_from(">I", data, at + 4)[0]
        values = [struct.unpack_from(">II", data, at + 8 + 8 * i) for i in range(rows)]
        i = next(i for i in range(2, rows - 1) if values[i][0] == values[i + 1][0] == 1 and values[i][1] != values[i + 1][1])
        struct.pack_into(">I", data, at + 12 + 8 * i, values[i + 1][1] + 512)
        struct.pack_into(">I", data, at + 20 + 8 * i, values[i][1] - 512)

    def other_header(data):  # one bit of the picture parameter set
        if HEVC:
            at, arrays = data.index(b"hvcC") + 4 + 23, data[data.index(b"hvcC") + 4 + 22]
            for _ in range(arrays):
                kind, count = data[at] & 63, struct.unpack_from(">H", data, at + 1)[0]
                at += 3
                for _ in range(count):
                    size, = struct.unpack_from(">H", data, at)
                    if kind == 34:
                        data[at + 2 + size - 1] ^= 64
                    at += 2 + size
            return
        config = data.index(b"avcC")
        size, = struct.unpack_from(">I", data, config - 4)
        data[config - 4 + size - 5] ^= 4

    cases = [
        ("open-m.mov", dict(frames=60, params=CLOSED.replace("open-gop=0", "open-gop=1") + ":bframes=3"), None, 12, 36, "can only be cut"),
        (None, "open-f.mov", dict(params=CLOSED.replace("open-gop=0", "open-gop=1") + ":bframes=3", frames=36), 12, 24, "The fix can only be cut"),
        (None, "refs-f.mov", dict(params=CLOSED + ":ref=1"), 12, 36, "doesn't match the master"),
        (None, "cavlc-f.mov", dict(params=CLOSED + ":cabac=0"), 12, 36, "doesn't match the master"),
        (None, "size-f.mov", dict(size="352x180"), 12, 36, "doesn't match the master"),
        (None, "rate-f.mov", dict(rate="25"), 12, 36, "doesn't match the master"),
        (None, "full-f.mov", dict(options=["-color_range", "pc"]), 12, 36, "doesn't match the master"),
        ("field-m.mov", dict(frames=60, params=CLOSED + ":tff=1", options=["-flags", "+ildct+ilme"]), None, 12, 36, "nterlaced"),
        ("hrd-m.mov", dict(frames=60, params=CLOSED + ":nal-hrd=vbr:vbv-maxrate=2000:vbv-bufsize=2000"), "hrd-f.mov", 12, 36, "buffer timing"),
        ("refresh-m.mov", dict(frames=60, params=CLOSED + ":intra-refresh=1"), "refresh-f.mov", 12, 36, "can only be cut"),
        ("fragment-m.mp4", dict(frames=60, muxer=["-movflags", "frag_keyframe+empty_moov"]), "mp4", 12, 36, "ragment"),
        ("late-m.mp4", dict(frames=60, options=["-tag:v", "avc3"]), "mp4", 12, 36, "avc3"),
        ("vfr-m.mp4", dict(frames=60, filters=",setpts='PTS+gt(N,30)*400'", options=["-fps_mode", "passthrough"]), "mp4", 12, 36, "varies"),
    ]
    if HEVC:
        skip = ("refs-f.mov", "open-m.mov", "open-f.mov", "refresh-m.mov", "cavlc-f.mov", "late-m.mp4", "field-m.mov", "hrd-m.mov")
        opened = CLOSED.replace("open-gop=0", "open-gop=1") + ":bframes=3"
        rate = ":hrd=1:vbv-maxrate=2000:vbv-bufsize=2000:bitrate=1000"
        cases = [case for case in cases if case[0] not in skip and case[1] not in skip] + [
            (None, "filter-f.mov", dict(params=CLOSED + ":sao=0"), 12, 36, "doesn't match the master"),
            ("field-m.mov", dict(frames=60, params=CLOSED + ":interlace=tff"), None, 12, 36, "nterlaced"),
            ("open-m.mov", dict(frames=60, params=opened), "open-f.mov", 12, 36, "This master can only be cut"),
            ("open-n.mov", dict(frames=60, params=CLOSED + ":bframes=3"), ("open-g.mov", opened, 13), 12, 36, "The fix can only be cut"),
            ("refresh-m.mov", dict(frames=60, params=CLOSED + ":intra-refresh=1:bframes=0"), "refresh-f.mov", 12, 36, "can only be cut"),
            ("hrd-m.mov", dict(frames=60, params=CLOSED + rate), "hrd-f.mov", 12, 36, "buffer timing"),
        ]

    def run(case):
        master_name, master_options, fix_name, first, end, reason = case
        if master_name is None:
            name, options = master_options, fix_name
            refuse(binary, work, name, good, file(name, **options)(), first, end, 0 if "open" not in name else 12, reason)
        else:
            start = fix_name[2] if isinstance(fix_name, tuple) else 0
            if start:
                other = encode(work / fix_name[0], 42, fix=True, params=fix_name[1])
            else:
                other = {"mp4": fix4, None: fix}.get(fix_name) or encode(work / fix_name, 24, fix=True, params=master_options["params"])
            refuse(binary, work, master_name, file(master_name, **dict(master_options))(), other, first, end, start, reason)
        return 1

    def damage(case):
        name, side, change, reason = case
        path = mutate(good if side == "m" else fix, work / f"{name}-{side}.mov", change)
        refuse(binary, work, name, *((path, fix) if side == "m" else (good, path)), 12, 36, 0, reason)
        return 1

    damaged = [
        ("not-idr", "m", wrong_type, ""), ("false-sync", "m", false_sync, ""), ("times", "m", swapped_times, ""),
        ("times", "f", swapped_times, ""), ("long", "m", one_frame_long, "differs from its declared duration"),
        ("long", "f", one_frame_long, "differs from its declared duration"), ("header", "f", other_header, "doesn't match the master"),
        ("header", "m", other_header, "doesn't match the master"),
    ]
    count = sum(pool.map(run, cases)) + sum(pool.map(damage, damaged))
    refuse(binary, work, "containers", good, fix4, 12, 36, 0, "MP4")
    refuse(binary, work, "containers", good4, fix, 12, 36, 0, "MP4")
    if HEVC:
        # The qualified CRA at source frame 12 may now begin the fix. Frame 13 above is still refused.
        opened_master = work / "open-n.mov"
        opened_fix = encode(work / "open-g-positive.mov", 36, fix=True, params=opened)
        splice(binary, work, "open-donor", opened_master, opened_fix, 12, 36, 12)
        count += 1
        # The encoder's notes can differ from the master's.
        splice(binary, work, "notes", good, encode(work / "notes-f.mov", 24, fix=True, params=CLOSED + ":crf=20:psy-rd=1:ref=1"), 12, 36)
    # The controls these cases were made from still work.
    splice(binary, work, "control", good, fix, 12, 36)
    splice(binary, work, "control4", good4, fix4, 12, 36)
    return count + 4


def replace(data, at, count, new=b""):
    """Replace bytes inside the movie index, which has to be the end of the file, and correct every size around them."""
    def grow(start, end):
        for kind, box, body, stop in boxes(data, start, end):
            if box <= at < stop:
                struct.pack_into(">I", data, box, stop - box + len(new) - count)
                if kind in (b"moov", b"trak", b"mdia", b"minf", b"stbl", b"udta", b"ilst", b"\xa9too"):
                    grow(body, stop)
                elif kind == b"meta":
                    grow(body + 4, stop)
    grow(0, len(data))
    data[at:at + count] = new


def resize_text(data, old, new):
    at = data.rindex(old)
    if data[at - 8:at - 4] == b"\xa9swr":
        struct.pack_into(">H", data, at - 4, len(new))
    replace(data, at, len(old), new)


def headers(data, kind=b"vide"):
    """Where a track keeps its movie length, edit length and media length, with the media length's clock."""
    track = next(t for t in tracks(data) if data[child(data, child(data, t, b"mdia"), b"hdlr")[2] + 8:][:4] == kind)
    media = child(data, child(data, track, b"mdia"), b"mdhd")[2]
    return child(data, track, b"tkhd")[2] + 20, child(data, child(data, track, b"edts"), b"elst")[2] + 8, media + 16, media + 12


def number(data, at, value=None):
    if value is not None:
        struct.pack_into(">I", data, at, value)
    return struct.unpack_from(">I", data, at)[0]


def writer(data):
    at = data.rindex(b"Lavf")
    return bytes(data[at:at + next(i for i, byte in enumerate(data[at:] + b"\0") if not (48 <= byte < 58 or byte in b"Lavf."))])


def picture_clock(data, rate, stored, frame):
    """FFmpeg 8.1.2 counts timecode on the picture's clock. 9.1 counts whole frames instead."""
    track = next(t for t in tracks(data) if data[child(data, child(data, t, b"mdia"), b"hdlr")[2] + 8:][:4] == b"tmcd")
    samples = child(data, child(data, child(data, track, b"mdia"), b"minf"), b"stbl")
    entry = child(data, samples, b"stsd")[2] + 8
    for at, value in ((headers(data, b"tmcd")[3], rate), (child(data, samples, b"stts")[2] + 12, stored), (entry + 24, rate), (entry + 28, frame)):
        number(data, at, value)


def like_812(path):
    """Give a file the headers that FFmpeg 8.1.2 writes for the same pictures. Its own files already have them."""
    data = bytearray(path.read_bytes())
    if writer(data) == FAULTY:
        assert number(data, headers(data)[2]) == sum(lengths(data)[1:]), "FFmpeg 8.1.2 wrote the right length here"
        return path
    movie = child(data, child(data, (None, 0, 0, len(data)), b"moov"), b"mvhd")[2]
    clock = number(data, movie + 12)
    _, edit, declared, rate = headers(data)
    _, stored, frame = lengths(data)
    up = lambda ticks: -(-ticks * clock // number(data, rate))
    number(data, edit, up(stored + frame) - up(frame))
    number(data, declared, stored + frame)
    if b"tmcd" in data:
        picture_clock(data, number(data, rate), stored, frame)
        number(data, headers(data, b"tmcd")[2], stored + frame)
    resize_text(data, writer(data), FAULTY)
    path.write_bytes(data)
    return path


def long_file(path, frames, clock_rate=1000, **options):
    """A file with FFmpeg 8.1.2's extra frame, on the movie clock that it uses unless told otherwise."""
    return like_812(encode(path, frames, params=long_shape(), muxer=["-movie_timescale", clock_rate], **options))


def long_shape():
    # The fault needs one B picture in the first run and room for two. x265 only does that in a short group.
    return (CLOSED.replace(f"={GROUP}", "=3") + ":bframes=2:b-pyramid=1:b-adapt=0" if HEVC else
            CLOSED + ":bframes=2:b-pyramid=normal:b-adapt=0")


def lose_last(data):
    """Drop the last stored picture from every table, and leave every declared length alone."""
    def rows(kind):
        body = table(data, kind)[2]
        return body, number(data, body + 4)

    sizes = table(data, b"stsz")[2]
    count = number(data, sizes + 8)
    number(data, sizes + 8, count - 1)
    replace(data, sizes + 8 + 4 * count, 4)
    for kind in (b"stts", b"ctts"):
        body, n = rows(kind)
        last = body + 8 * n
        if number(data, last) > 1:
            number(data, last, number(data, last) - 1)
        else:
            number(data, body + 4, n - 1)
            replace(data, last, 8)
    body, n = rows(b"stss")
    if number(data, body + 4 + 4 * n) == count:
        number(data, body + 4, n - 1)
        replace(data, body + 4 + 4 * n, 4)
    if any(box[0] == b"sdtp" for box in boxes(data, *video_chain(data)[4][2:])):
        replace(data, table(data, b"sdtp")[2] + 3 + count, 1)
    chunk = rows(b"stco")[1]
    body, n = rows(b"stsc")
    last = body + 8 + 12 * (n - 1)
    held = number(data, last + 4)
    if held == 1:
        if number(data, last) == chunk:
            number(data, body + 4, n - 1)
            replace(data, last, 12)
        number(data, table(data, b"stco")[2] + 4, chunk - 1)
        replace(data, table(data, b"stco")[2] + 4 + 4 * chunk, 4)
    elif number(data, last) == chunk:
        number(data, last + 4, held - 1)
    else:
        number(data, body + 4, n + 1)
        replace(data, last + 11, 1, data[last + 11:last + 12] + struct.pack(">III", chunk, held - 1, 1))


def long_header(binary, work, decoders, pool):
    """FFmpeg 8.1.2 can declare one frame more than it stores. Take exactly that, and refuse everything close to it."""
    shape = long_shape()
    checks, wrong = 0, "differs from its declared duration"

    def pair(kind, name, frames, **options):
        return long_file(work / f"{name}-m.{kind}", frames, **options), long_file(work / f"{name}-f.{kind}", 24, fix=True, **options)

    def same_headers(master, output):
        one, two = (path.read_bytes() for path in (master, output))
        for kind in (b"vide", b"tmcd") if b"tmcd" in one else (b"vide",):
            assert [number(one, at) for at in headers(one, kind)] == [number(two, at) for at in headers(two, kind)], kind
        assert lengths(two)[1] + lengths(two)[2] == number(two, lengths(two)[0]), "the header no longer matches the master"

    for kind in ("mov", "mp4"):
        # 60 frames keep the edit list whole at 24 fps. 59 at 29.97 leave it one tick short, as FFmpeg rounds it.
        for name, frames, options in (("even", 60, {}), ("short", 59, dict(rate="30000/1001", clock="01:00:00;00"))):
            master, fix = pair(kind, f"{name}-{kind}", frames, **options)
            data = master.read_bytes()
            shown_at, edit, _, _ = headers(data)
            assert number(data, edit) == number(data, shown_at) - (name == "short"), "the rounding this test needs"
            clean = encode(work / f"{name}-c.{kind}", 24, fix=True, params=shape, **options)
            clean_master = encode(work / f"{name}-n.{kind}", frames, params=shape, **options)
            assert cli(binary, "inspect", master)
            cli(binary, "check-donor", master, fix)
            for label, one, two in (("both", master, fix), ("master", master, clean), ("fix", clean_master, fix)):
                splice(binary, work, f"{name}-{label}-{kind}", one, two, 12, 36, decoders=decoders)
            same_headers(master, work / f"{name}-both-{kind}-out.{kind}")
            call(binary, "splice", "-i", work / f"{name}-both-{kind}-out.{kind}", "-patch", fix, "-at", 12, work / f"{name}-again.{kind}")
            jobs = work / f"{name}-{kind}.json"
            jobs.write_text(json.dumps([{"kind": "picture", "donor": str(fix), "first": first, "end": first + 12, "donor_first": 0}
                                        for first in (12, 36)]))
            output = work / f"{name}-many.{kind}"
            call(binary, "splice-many", master, jobs, output)
            same_headers(master, output)
            old, new, made = shown(master), shown(fix), shown(output)
            wanted = [new[i % 12][1] if 12 <= i < 24 or 36 <= i < 48 else picture for i, (_, picture) in enumerate(old)]
            assert [picture for _, picture in made] == wanted and [t for t, _ in made] == [t for t, _ in old]
            checks += 9

    master, fix = pair("mov", "sound", 59, rate="30000/1001", clock="01:00:00;00", sound="pcm_s16le")
    wave = work / "s.wav"
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "sine=f=900:r=48000:d=1", "-c:a", "pcm_s16le", wave)
    call(binary, "audio", "-i", master, "-audio", wave, "-map-a", "1.1=1.1", "-at-sample", 4800, "-samples", 9600, work / "sound-out.mov")
    assert shown(master) == shown(work / "sound-out.mov")
    same_headers(master, work / "sound-out.mov")
    jobs = work / "sounds.json"
    jobs.write_text(json.dumps([{"kind": "audio", "donor": str(wave), "donor_first": 0, "samples": 1800, "map": "1.1=1.1", "at_sample": at}
                                for at in (4500, 12000)]))
    call(binary, "splice-many", master, jobs, work / "sounds-out.mov")
    assert shown(master) == shown(work / "sounds-out.mov")

    def name_writer(value):
        return lambda data: resize_text(data, FAULTY, value)

    def media(change):
        def edit(data):  # both tracks, so only the picture's own length is left to refuse
            for kind in (b"vide", b"tmcd") if b"tmcd" in data else (b"vide",):
                number(data, headers(data, kind)[2], number(data, headers(data, kind)[2]) + change(lengths(data)[2]))
        return edit

    def header(index, by):
        return lambda data: number(data, headers(data)[index], number(data, headers(data)[index]) + by)

    def clock(data):
        at = headers(data, b"tmcd")[2]
        number(data, at, number(data, at) + 1)

    def tidy(data):
        """Write every length again except the media header's, to hide a lost picture."""
        movie = child(data, child(data, (None, 0, 0, len(data)), b"moov"), b"mvhd")[2]
        shown_at, edit, _, rate = headers(data)
        _, stored, frame = lengths(data)
        up = lambda value: -(-value * number(data, movie + 12) // number(data, rate))
        number(data, shown_at, up(stored))
        number(data, edit, up(stored + frame) - up(frame))

    def tidied(data):
        lose_last(data)
        tidy(data)

    def lost_from_right(data):  # the length was right before the picture was lost
        media(lambda frame: -frame)(data)
        lose_last(data)

    def trimmed(data):  # the control: the same pictures, with the length that FFmpeg 8.1.2 gives them
        tidied(data)
        media(lambda frame: -frame)(data)

    near = [
        ("no-name", name_writer(b"Lavf")), ("older", name_writer(b"Lavf62.12.101")), ("newer", name_writer(b"Lavf63.1.100")),
        ("two-frames", media(lambda frame: frame)), ("tick-more", media(lambda frame: 1)), ("tick-less", media(lambda frame: -1)),
        ("track-longer", header(0, 1)), ("track-shorter", header(0, -1)), ("edit-longer", header(1, 2)), ("edit-shorter", header(1, -1)),
        ("clock", clock), ("lost", lose_last), ("lost-right", lost_from_right), ("tidied", tidied),
    ]
    for kind in ("mov", "mp4"):
        # The last stored picture of 61 is also shown last, so losing it leaves no gap to notice.
        master, fix = pair(kind, f"near-{kind}", 61, clock="01:00:00:00")
        cli(binary, "check-donor", master, fix)
        cli(binary, "check-donor", mutate(master, work / f"trimmed-m.{kind}", trimmed), fix)
        plain = encode(work / f"plain-m.{kind}", 60, params=CLOSED + ":bframes=0")  # nothing here can cause the fault
        other = encode(work / f"other-m.{kind}", 60, params=CLOSED + (":bframes=4:b-pyramid=1" if HEVC else ":bframes=3:b-pyramid=normal:b-adapt=0"))
        good = encode(work / f"near-n.{kind}", 61, params=shape, clock="01:00:00:00")

        def refused(case):
            name, source, change, as_fix = case
            path = mutate(source, work / f"near-{name}-{'f' if as_fix else 'm'}.{kind}", change)
            args = (good, path) if as_fix else (path, fix)
            output = work / f"near-{name}-{as_fix}-out.{kind}"
            for command in (("splice", "-i", args[0], "-patch", args[1], "-at", 12, output), ("check-donor", *args), ("inspect", path)):
                result = subprocess.run([str(a) for a in (binary, *command)], capture_output=True, text=True, timeout=120)
                assert result.returncode and not output.exists(), (kind, name, command[0], "was accepted")
            return result.stderr

        def one_long(data):
            number(data, headers(data)[2], sum(lengths(data)[1:]))
            if writer(data) != FAULTY:
                resize_text(data, writer(data), FAULTY)

        cases = [(name, master, change, False) for name, change in near] + [(name, fix, change, True) for name, change in near]
        cases += [("no-reorder", plain, one_long, False), ("other-order", other, one_long, False), ("short-edit", plain, header(1, -1), False)]
        reasons = dict(zip([(case[0], case[3]) for case in cases], pool.map(refused, cases)))
        for name in ("no-name", "older", "newer", "two-frames", "tick-more", "tick-less", "no-reorder", "other-order", "tidied"):
            assert wrong in reasons[name, False], (kind, name, reasons[name, False])
        for name in ("lost", "lost-right"):  # the track header still counts the lost picture
            assert "track header duration differs" in reasons[name, False], (kind, name, reasons[name, False])
        checks += 3 * len(cases)

    # The same rule guards sound fixes.
    for name, change in near:
        path = mutate(work / "sound-m.mov", work / f"sound-{name}.mov", change)
        output = work / f"sound-{name}-out.mov"
        call(binary, "audio", "-i", path, "-audio", wave, "-map-a", "1.1=1.1", "-at-sample", 4800, "-samples", 9600, output, refuses="")
        assert not output.exists()
    return checks + 3 + len(near)


def opening(binary, work, decoders):
    """A repair of the first pictures can change the order that explains FFmpeg 8.1.2's extra frame."""
    checks = 0

    def all_lengths(path):
        data = path.read_bytes()
        return [[number(data, at) for at in headers(data, kind)] for kind in ((b"vide", b"tmcd") if b"tmcd" in data else (b"vide",))]

    def corrected(master, output):
        """The picture and timecode lengths are the true ones. Everything else is the master's."""
        wanted, stored = all_lengths(master), lengths(output.read_bytes())[1]
        for row in wanted:
            row[2] = stored
        wanted[0][1] = wanted[0][0]
        assert all_lengths(output) == wanted, (output.name, all_lengths(output), wanted)

    for kind in ("mov", "mp4"):
        for name, frames, options in (("even", 60, {}), ("short", 59, dict(rate="30000/1001", clock="01:00:00;00"))):
            master = long_file(work / f"{name}-m.{kind}", frames, **options)
            same = long_file(work / f"{name}-s.{kind}", 24, fix=True, **options)
            other = encode(work / f"{name}-o.{kind}", 24, fix=True, params=long_shape(),
                           options=["-force_key_frames", "expr:eq(n,1)"], muxer=["-movie_timescale", 1000], **options)
            clean = encode(work / f"{name}-n.{kind}", frames, params=long_shape(), muxer=["-movie_timescale", 1000], **options)
            data = bytearray(clean.read_bytes())  # FFmpeg 8.1.2 gets this one wrong too
            number(data, headers(data)[2], lengths(data)[1])
            number(data, headers(data)[1], number(data, headers(data)[0]))
            if b"tmcd" in data:
                number(data, headers(data, b"tmcd")[2], lengths(data)[1])
            clean.write_bytes(data)

            starts = cli(binary, "check-donor", master, other)["usable_start_frames"]
            assert starts[0] == 0 and len(starts) > 1, starts
            for start in starts:  # every place it offers has to work
                output = work / f"{name}-{start}.{kind}"
                call(binary, "splice", "-i", master, "-patch", other, "-at", start, output)
                assert start == 0 or all_lengths(output) == all_lengths(master), (kind, name, start)
            output = splice(binary, work, f"{name}-other-{kind}", master, other, 0, 24, decoders=decoders, corrected=True)
            corrected(master, output)
            assert all_lengths(splice(binary, work, f"{name}-same-{kind}", master, same, 0, 24, decoders=decoders)) == all_lengths(master)
            assert all_lengths(splice(binary, work, f"{name}-clean-{kind}", clean, same, 0, 24, decoders=decoders)) == all_lengths(clean)
            later = long_file(work / f"{name}-l.{kind}", 24, start=100, **options)  # a new file is a good master too
            again = splice(binary, work, f"{name}-again-{kind}", output, later, 0, 24, decoders=decoders)
            assert all_lengths(again) == all_lengths(output)

            second = 36 if frames == 60 else 24
            jobs = work / f"{name}-{kind}-jobs.json"
            jobs.write_text(json.dumps([{"kind": "picture", "donor": str(other), "first": first, "end": first + 24, "donor_first": 0}
                                        for first in (0, second)]))
            many_output = work / f"{name}-many.{kind}"
            call(binary, "splice-many", master, jobs, many_output)
            corrected(master, many_output)
            old, new, made = shown(master), shown(other), shown(many_output)
            wanted = [new[i][1] if i < 24 else new[i - second][1] if second <= i < second + 24 else picture for i, (_, picture) in enumerate(old)]
            assert [picture for _, picture in made] == wanted and [t for t, _ in made] == [t for t, _ in old]

            # Verification has to notice a corrected length that is wrong, or left as it was.
            plan, right = work / f"{name}-other-{kind}.json", output.read_bytes()
            changes = [(headers(right)[2], number(master.read_bytes(), headers(master.read_bytes())[2])),
                       (headers(right)[2], lengths(right)[1] + 1), (headers(right)[1], number(right, headers(right)[1]) - 1)]
            if b"tmcd" in right:
                changes.append((headers(right, b"tmcd")[2], lengths(right)[1] + lengths(right)[2]))
            for index, (at, value) in enumerate(changes):
                wrong = mutate(output, work / f"{name}-wrong-{index}.{kind}", lambda data: number(data, at, value))
                call(binary, "verify", plan, wrong, refuses="")
            checks += len(starts) + 6 + len(changes)

        # On a coarse movie clock, the edit list can end before the last picture although the track header doesn't.
        full = encode(work / f"full.{kind}", 61, fix=True, rate="60", params=long_shape(), muxer=["-movie_timescale", 1000])
        hidden = long_file(work / f"hidden.{kind}", 61, 30, rate="60")
        reached = long_file(work / f"reached.{kind}", 61, 30, rate="24")
        for path, pictures in ((hidden, 60), (reached, 61)):
            data = path.read_bytes()
            assert number(data, headers(data)[1]) == number(data, headers(data)[0]) - 1 and len(shown(path)) == pictures
        cli(binary, "inspect", reached)
        for command in (("inspect", hidden), ("check-donor", full, hidden), ("check-donor", hidden, full),
                        ("splice", "-i", full, "-patch", hidden, "-at", 0, work / f"no.{kind}"),
                        ("splice", "-i", hidden, "-patch", full, "-at", 0, work / f"no.{kind}")):
            call(binary, *command, refuses="can hide trailing frames")
            assert not (work / f"no.{kind}").exists()
        checks += 6
    return checks


def hints(binary, work, decoders):
    """A master with no dependency table can't say which new pictures nothing needs. Leaving that out is safe."""
    if not HEVC:  # x264 has no reordered groups without B pictures
        return 0
    group = "keyint={0}:min-keyint={0}:scenecut=0:open-gop=0:bframes=1:b-pyramid=0:b-adapt=0"
    master = encode(work / "hints-m.mp4", 36, params=group.format(2))
    fix = encode(work / "hints-f.mp4", 24, fix=True, params=group.format(3))
    assert b"sdtp" not in master.read_bytes() and b"sdtp" in fix.read_bytes()
    starts = cli(binary, "check-donor", master, fix)["usable_start_frames"]
    for start in (starts[0], starts[-1]):
        splice(binary, work, f"hints-{start}", master, fix, start, start + 24, decoders=decoders)
    return 2


def sound(binary, work):
    """PCM repairs leave the coded pictures alone, whatever their groups."""
    master = encode(work / "sound-m.mov", 60, sound="pcm_s24le", clock="01:00:00:00", params="keyint=250:open-gop=1")
    wave = work / "sound.wav"
    call("ffmpeg", "-n", "-v", "error", "-f", "lavfi", "-i", "sine=f=997:r=48000:d=0.5", "-c:a", "pcm_s24le", wave)
    output = work / "sound-out.mov"
    cli(binary, "audio", "-i", master, "-audio", wave, "-map-a", "1.1=1.1", "-at-sample", 24000, output)
    assert packets(master, "v:0") == packets(output, "v:0") and packets(master, "a:0") != packets(output, "a:0")
    assert facts(master) == facts(output)

    def pcm(path):
        return call("ffmpeg", "-v", "error", "-i", path, "-map", "0:a:0", "-c:a", "pcm_s24le", "-f", "s24le", "-")
    old, new, made = pcm(master), pcm(wave), pcm(output)
    assert made == old[:72000] + new + old[72000 + len(new):]
    return 1


def many(binary, work, decoders):
    master = encode(work / "many-m.mov", 72, sound="pcm_s24le")
    fix = encode(work / "many-f.mov", 72, fix=True)
    recipe = work / "many.json"
    edits = [{"kind": "picture", "donor": str(fix), "first": a, "end": b, "donor_first": a} for a, b in ((12, 24), (48, 72))]
    recipe.write_text(json.dumps(edits))
    output = work / "many-out.mov"
    cli(binary, "splice-many", master, recipe, output)
    for decoder in decoders:
        old, new, made = shown(master, decoder), shown(fix, decoder), shown(output, decoder)
        assert made == [new[i] if 12 <= i < 24 or i >= 48 else old[i] for i in range(72)]
    edits[0]["first"] = 13
    edits[0]["donor_first"] = 13
    recipe.write_text(json.dumps(edits))
    cli(binary, "splice-many", master, recipe, work / "many-off.mov", refuses="can only be cut")
    return 2


def guided(binary, answers, expected):
    """Answer the terminal guide one question at a time and return everything it showed."""
    import os
    import pty
    import select
    terminal, slave = pty.openpty()
    try:
        with subprocess.Popen([binary], stdin=slave, stdout=slave, stderr=slave) as guide:
            os.close(slave)
            seen, waiting, deadline = b"", list(answers), time.monotonic() + 30
            while True:
                assert select.select([terminal], [], [], deadline - time.monotonic())[0], seen
                try:
                    part = os.read(terminal, 4096)
                except OSError:
                    break  # Linux reports the end of a terminal as an error.
                if not part:
                    break
                seen += part
                if waiting and seen.endswith(b"\n> "):
                    os.write(terminal, waiting.pop(0).encode() + b"\n")
                    seen += b"[answered]"
            assert guide.wait(timeout=10) == expected and not waiting, (waiting, seen)
            return seen.decode("utf-8", "replace")
    finally:
        os.close(terminal)


def workflows(binary, work, decoders):
    """The guide and a batch reach the same result and the same refusals as one direct command."""
    checks = 0
    for kind in ("mov", "mp4"):
        master = encode(work / f"flow m.{kind}", 72, sound="pcm_s24le" if kind == "mov" else "aac")
        fix = encode(work / f"flow f.{kind}", 24, fix=True)
        jobs = work / f"flow-{kind}.json"
        outputs = [work / f"batch-{kind}-{index}.{kind}" for index in range(3)]
        starts = [24, 20, 48]
        jobs.write_text(json.dumps([{"master": str(master), "patch": str(fix), "at": str(at), "output": str(output)}
                                    for at, output in zip(starts, outputs)]))
        result = subprocess.run([binary, "batch", jobs], capture_output=True, text=True, timeout=120)
        assert result.returncode and "frames 12 through" in result.stdout + result.stderr, result
        made = [output.exists() for output in outputs]
        assert not made[1], "the job between two cut points is refused"
        for at, output in zip(starts, outputs):
            if output.exists():
                check_output(master, fix, output, at, at + 24, 0, decoders)
                checks += 1
        jobs.write_text(json.dumps([{"master": str(master), "patch": str(fix), "at": "48", "output": str(work / f"last.{kind}")}]))
        call(binary, "batch", "--dry-run", jobs)
        call(binary, "batch", "--full-decode", jobs, refuses="decoder")
        assert not (work / f"last.{kind}").exists()
        call(binary, "batch", jobs)
        check_output(master, fix, work / f"last.{kind}", 48, 72, 0, decoders)

        if sys.platform != "win32":
            text = guided(binary, [str(master), str(fix), "", "in 24 out 35", "", "", "yes"], 0)
            assert f"flow m-fixed.{kind}" in text and f"no {codec_name()} decoder" in text and "Picture check: not done." in text, text
            check_output(master, fix, work / f"flow m-fixed.{kind}", 24, 36, 0, decoders)
            text = guided(binary, [str(master), str(fix), "", "in 20 out 30", str(work / f"no.{kind}")], 1)
            assert "The closest range that works is frames 12 through 35." in text, text
            text = guided(binary, [str(master), str(fix), "", "24", str(work / f"no.{kind}"), "", "no"], 0)
            assert "Cancelled." in text and not (work / f"no.{kind}").exists(), text
            text = guided(binary, [str(master), str(fix), "", "in 24 out 35", str(work / f"checked.{kind}"), "ffmpeg", "yes"], 0)
            assert "Picture check: FFmpeg" in text and "not done" not in text, text
            check_output(master, fix, work / f"checked.{kind}", 24, 36, 0, decoders)
            checks += 4
        checks += 3
    return checks


def insert_units(source, path, new, sample=-1, before_picture=False):
    """Store more coded units with one picture, and move everything behind them."""
    data = bytearray(source.read_bytes())
    new = b"".join(struct.pack(">I", len(unit)) + unit for unit in new)
    (start, _), sizes = sample_offsets(data)[sample], table(data, b"stsz")[2]
    count = number(data, sizes + 8)
    entry = sizes + 12 + 4 * (sample % count)
    at = start if before_picture else start + number(data, entry)
    number(data, entry, number(data, entry) + len(new))
    for track in tracks(data):
        places = child(data, child(data, child(data, child(data, track, b"mdia"), b"minf"), b"stbl"), b"stco")[2]
        for i in range(number(data, places + 4)):
            offset = number(data, places + 8 + 4 * i)
            number(data, places + 8 + 4 * i, offset + (len(new) if offset >= at and offset != start else 0))
    media = next(box for box in boxes(data, 0, len(data)) if box[0] == b"mdat" and box[1] < at <= box[3])
    number(data, media[1], number(data, media[1]) + len(new))
    data[at:at] = new
    path.write_bytes(data)
    return path


def display_messages(binary, work, decoders):
    """A message seen at another keyframe cannot validate the picture being replaced."""
    suffix = ".mov" if HEVC else ".mp4"
    sources = [encode(work / (name + "-plain" + suffix), 36, fix=fix)
               for name, fix in (("master", False), ("fix", True))]

    def tag(source, name, kind, values):
        header = bytes.fromhex("4e01" if HEVC else "06")
        for i, payload in enumerate(values):
            unit = header + bytes((kind, len(payload))) + payload + b"\x80"
            source = insert_units(source, work / (f"{name}-{i}" + suffix), [unit],
                                  sample=i * GROUP, before_picture=True)
        return source

    pairs = (
        ("orientation", 47, bytes.fromhex("300009"), bytes.fromhex("100009")),
        ("light-level", 144, struct.pack(">HH", 1000, 400), struct.pack(">HH", 900, 300)),
        ("transfer", 147, b"\x10", b"\x12"),
        ("frame-packing", 45, b"\xe0" if HEVC else b"\xd0", b"\x58" if HEVC else b"\x54"),
        ("pan-and-scan", 2, b"\xe0", b"\x58"),
    )
    for name, kind, first, second in pairs:
        master = tag(sources[0], name + "-master", kind, [first, first, second])
        matching = tag(sources[1], name + "-matching", kind, [first, first, second])
        conflict = tag(sources[1], name + "-conflict", kind, [first, second, first])
        splice(binary, work, name + "-matched", master, matching, 0, 2 * GROUP, decoders=decoders)
        refuse(binary, work, name + "-refused", master, conflict, 0, 2 * GROUP, 0, "display settings")
        inherited = tag(sources[1], name + "-inherited", kind, [second, first, second])
        refuse(binary, work, name + "-inherited-refused", master, inherited, GROUP, 2 * GROUP, GROUP, "display settings")
    return 3 * len(pairs)


def put_display_messages(source, work, name, messages, sample, suffix=False):
    header = bytes.fromhex(("5001" if suffix else "4e01") if HEVC else "06")
    units = [header + bytes((kind, len(payload))) + payload + b"\x80" for kind, payload in messages]
    return insert_units(source, work / (name + source.suffix), units, sample, not suffix)


def rotations(path):
    """Read the decoder's display matrices and follow them across every displayed frame."""
    frames = json.loads(call("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_frames", "-of", "json", path))["frames"]
    current = None
    result = []
    for frame in frames:
        for item in frame.get("side_data_list", []):
            if "rotation" in item:
                current = item["rotation"], item["displaymatrix"]
        assert current is not None, frame
        result.append(current)
    return result


def display_offsets(binary, work, decoders, ext):
    source = encode(work / ("plain-master" + ext), 3 * GROUP)
    fix = encode(work / ("plain-fix" + ext), 3 * GROUP, fix=True)
    if HEVC:
        settings = [(144, struct.pack(">HH", 1000, 400)), (147, b"\x10")]
        other = [(144, struct.pack(">HH", 900, 300)), (147, b"\x12")]
    else:
        settings = [(47, bytes.fromhex("080009"))]
        other = [(47, bytes.fromhex("100009"))]
    prefix = put_display_messages(source, work, "prefix", settings, 0)
    entry = put_display_messages(prefix, work, "entry", settings, GROUP)
    master = put_display_messages(entry, work, "master", other, 2 * GROUP)
    matching = put_display_messages(fix, work, "matching", settings, 0)
    out = splice(binary, work, "offset", master, matching, GROUP, 2 * GROUP, decoders=decoders)
    if not HEVC:
        expected = rotations(master)
        angles = [angle for angle, _ in expected]
        assert angles == [90] * (2 * GROUP) + [-180] * GROUP, angles
        assert rotations(out) == expected
    return 1


def display_offset_refusals(binary, work):
    ext = ".mov" if HEVC else ".mp4"
    source = encode(work / ("plain-master" + ext), 3 * GROUP)
    fix = encode(work / ("plain-fix" + ext), 3 * GROUP, fix=True)
    orientation = (47, bytes.fromhex("300009"))
    light = (144, struct.pack(">HH", 1000, 400))
    transfer = (147, b"\x10")
    settings = [light, transfer] if HEVC else [orientation]

    def tag(source, name, messages, sample, suffix=False):
        return put_display_messages(source, work, name, messages, sample, suffix)

    prefix = tag(source, "prefix", settings, 0)
    entry = tag(prefix, "entry", settings, GROUP)
    master = tag(entry, "master", settings, 2 * GROUP)
    matching = tag(fix, "matching", settings, 0)
    cases = [
        ("missing", master, fix, GROUP, 2 * GROUP, 0),
        ("extra", master, tag(fix, "extra", settings + [(148, b"\x55" * 8)], 0), GROUP, 2 * GROUP, 0),
        ("no-exit-reset", entry, matching, GROUP, 2 * GROUP, 0),
        ("end-of-file", master, matching, GROUP, 3 * GROUP, 0),
        ("inherited", master, tag(fix, "inherited", settings, GROUP), GROUP, 2 * GROUP, 2 * GROUP),
    ]
    if HEVC:
        cases += [
            ("reordered", master, tag(fix, "reordered", settings[::-1], 0), GROUP, 2 * GROUP, 0),
            ("suffix", master, tag(fix, "suffix", settings, 0, True), GROUP, 2 * GROUP, 0),
        ]
    else:
        # All three boundaries repeat a cancelled message. Cancellation is not an explicit orientation.
        cancelled = [(47, b"\xc0")]
        cancel_master = tag(tag(tag(source, "cancel-prefix", cancelled, 0), "cancel-entry", cancelled, GROUP),
                            "cancel-exit", cancelled, 2 * GROUP)
        cases.append(("cancelled", cancel_master, tag(fix, "cancel-fix", cancelled, 0), GROUP, 2 * GROUP, 0))
    for name, old, new, first, end, at in cases:
        refuse(binary, work, name, old, new, first, end, at, "display settings")
    refuse(binary, work, "actionable", entry, matching, GROUP, 2 * GROUP, 0, "same start frame number")
    return len(cases) + 1


def switch_avc_picture_set(source, dest, first):
    """Add a duplicate of PPS 1 under ID 2 and switch slices to it at a closed group."""
    def change_id(unit, skip):
        raw = unit[1:].replace(b"\0\0\x03", b"\0\0")
        bits = "".join(f"{value:08b}" for value in raw)
        pos = 0
        for _ in range(skip):
            zeros = bits.index("1", pos) - pos
            pos += 2 * zeros + 1
        assert bits[pos:pos + 3] == "010"
        bits = bits[:pos] + "011" + bits[pos + 3:]
        raw = int(bits, 2).to_bytes(len(raw), "big")
        escaped = bytearray(unit[:1])
        zeros = 0
        for value in raw:
            if zeros == 2 and value <= 3:
                escaped.append(3)
                zeros = 0
            escaped.append(value)
            zeros = 0 if value else zeros + 1
        return bytes(escaped)

    data = bytearray(source.read_bytes())
    for sample in sample_offsets(data)[first:]:
        for kind, at, length in units(data, sample):
            if kind in (1, 5):
                unit = change_id(data[at:at + length], 2)
                assert len(unit) == length
                data[at:at + length] = unit
    config = data.index(b"avcC", table(data, b"stsd")[2]) + 4
    count = config + 8 + int.from_bytes(data[config + 6:config + 8], "big")
    assert data[count] == 1
    length = int.from_bytes(data[count + 1:count + 3], "big")
    new_pps = change_id(data[count + 3:count + 3 + length], 0)
    extra = len(new_pps).to_bytes(2, "big") + new_pps
    data[count] = 2
    entry_size = table(data, b"stsd")[2] + 8
    for pos in (config - 8, entry_size):
        number(data, pos, number(data, pos) + len(extra))
    replace(data, count + 1, 0, extra)
    dest.write_bytes(data)
    assert shown(dest) == shown(source)
    return dest


def display_picture_set_switch(binary, work):
    settings = [(47, bytes.fromhex("300009"))]
    params = CLOSED + ":sps-id=1"

    def tagged(name, fix):
        source = encode(work / f"{name}-plain.mp4", 4 * GROUP, params=params, fix=fix)
        for i in (0, 1, 3):
            source = put_display_messages(source, work, f"{name}-tag-{i}", settings, i * GROUP)
        return source

    master, donor = tagged("master", False), tagged("donor", True)
    master = switch_avc_picture_set(master, work / "master-switch.mp4", 2 * GROUP)
    trimmed = switch_avc_picture_set(donor, work / "trimmed-switch.mp4", GROUP)
    refuse(binary, work, "switch", master, trimmed, GROUP, 3 * GROUP, 0, "display settings")
    matching = switch_avc_picture_set(donor, work / "same-offset-switch.mp4", 2 * GROUP)
    cli(binary, "plan", master, matching, GROUP, 3 * GROUP, GROUP)
    return 2


def remove_slice(source, output, stored_index, middle=True):
    data = bytearray(source.read_bytes())
    sample = sample_offsets(data)[stored_index]
    slices = [(at, length) for kind, at, length in units(data, sample) if (kind < 32 if HEVC else kind in (1, 5))]
    assert len(slices) == 3, (stored_index, slices)
    at, length = slices[1 if middle else 2]
    filler = bytes.fromhex("4c01" if HEVC else "0c")
    data[at:at + length] = filler + b"\xff" * (length - len(filler) - 1) + b"\x80"
    output.write_bytes(data)
    return output


def missing_slice(binary, work, decoders, middle):
    ext = ".mov" if HEVC else ".mp4"
    params = CLOSED + ":slices=3"
    size = "320x384"
    master = encode(work / ("master" + ext), 3 * GROUP, params=params, size=size)
    fix = encode(work / ("fix" + ext), 3 * GROUP, fix=True, params=params, size=size)
    damaged = work / ("missing" + ext)
    remove_slice(fix, damaged, 0, middle)
    refuse(binary, work, "missing", master, damaged, GROUP, 2 * GROUP, 0, "appears to be missing slices")
    output = work / ("refused" + ext)
    call(binary, "splice", "-i", master, "-patch", damaged, "--in", GROUP, "--duration", GROUP, output,
         refuses="appears to be missing slices")
    assert not output.exists()
    splice(binary, work, "clean", master, fix, GROUP, 2 * GROUP, decoders=decoders)
    # The damaged first group of the fix is unused. A full donor decode may reject it, so compare
    # with the clean donor after proving that the compressed output contains the expected samples.
    out = work / ("unused-damage" + ext)
    cli(binary, "splice", "-i", master, "-patch", damaged, "--in", GROUP, "--duration", GROUP, "--source-in", GROUP, out)
    check_output(master, fix, out, GROUP, 2 * GROUP, GROUP, decoders)
    # Header inspection and the range check leave the master readable even if it has the same defect.
    assert cli(binary, "inspect", damaged)["cut_points"]
    cli(binary, "plan", damaged, master, GROUP, 2 * GROUP, GROUP)
    return 5


def slice_controls(binary, work, decoders):
    ext, size = ".mov", "320x384"
    master = encode(work / ("master" + ext), 3 * GROUP, size=size)
    plain = encode(work / ("plain-fix" + ext), 2 * GROUP, size=size, fix=True)
    # x265 uses a different PPS for single-slice pictures. Use two and three slices
    # for the switching case so every sample is decodable with one set of settings.
    fewer = encode(work / ("two-slice-fix" + ext), 2 * GROUP, params=CLOSED + ":slices=2", size=size, fix=True) if HEVC else plain
    more = encode(work / ("more-fix" + ext), GROUP, params=CLOSED + ":slices=3", size=size, fix=True, start=2 * GROUP)
    variable = work / ("variable" + ext)
    listing = work / "segments.txt"
    listing.write_text(f"file {fewer.name}\nfile {more.name}\n")
    call("ffmpeg", "-n", "-v", "error", "-f", "concat", "-auto_convert", 0, "-i", listing,
         "-c", "copy", "-write_tmcd", 0, variable)

    def counts(path):
        return [sum(kind <= 9 or 16 <= kind <= 21 if HEVC else kind in (1, 5) for kind in frame)
                for frame in displayed_units(path)]

    assert counts(plain) == [1] * (2 * GROUP)
    assert counts(variable) == [2 if HEVC else 1] * (2 * GROUP) + [3] * GROUP
    splice(binary, work, "single", master, plain, GROUP, 2 * GROUP, decoders=decoders)
    variable_master = encode(work / ("two-slice-master" + ext), 3 * GROUP, params=CLOSED + ":slices=2", size=size) if HEVC else master
    splice(binary, work, "changing", variable_master, variable, 0, 3 * GROUP, decoders=decoders)
    if HEVC:
        return 2
    limited = encode(work / ("limited" + ext), 3 * GROUP, params=CLOSED + ":slice-max-size=500", size=size, fix=True)
    assert len(set(counts(limited))) > 1
    splice(binary, work, "by-size", master, limited, GROUP, 2 * GROUP, decoders=decoders)
    interlaced = encode(work / ("fields" + ext), 3 * GROUP, params=CLOSED + ":interlaced=1:tff=1:slices=3",
                        options=("-flags", "+ilme+ildct"), size=size)
    cli(binary, "inspect", interlaced, refuses="Interlaced H.264")
    return 4


def hide_opening(source, path, hidden, frames):
    """Start the edit list later in a 24 fps file, so that players skip its first stored pictures."""
    data = bytearray(source.read_bytes())
    track, edit, _, clock = headers(data)
    movie = child(data, child(data, (None, 0, 0, len(data)), b"moov"), b"mvhd")[2]
    for at in (movie + 16, track, edit):
        number(data, at, frames * number(data, movie + 12) // 24)
    number(data, edit + 4, number(data, edit + 4) + hidden * number(data, clock) // 24)
    path.write_bytes(data)
    return path


def usable_starts(binary, master, fix, frames):
    """Where check-donor says that the whole fix fits. A plan at every frame has to agree."""
    found = cli(binary, "check-donor", master, fix)["usable_start_frames"]
    works = [first for first in range(cli(binary, "check-donor", master, fix)["master_frames"] - frames + 1)
             if not subprocess.run([str(a) for a in (binary, "plan", master, fix, first, first + frames, 0)], capture_output=True).returncode]
    assert found == works, (found, works)
    return found


def hidden_openings(binary, work, decoders):
    """A fix can store pictures that it doesn't show. check-donor has to count from the first one shown."""
    stream, checks = b"\x4a\x01" if HEVC else b"\x0b", 0
    plain, long_fix = encode(work / "master.mov", 48), encode(work / "long.mov", 36, fix=True)
    fix = hide_opening(insert_units(long_fix, work / "ended.mov", [stream]), work / "fix.mov", 12, 24)
    open_fix = hide_opening(long_fix, work / "open.mov", 12, 24)
    late = hide_opening(encode(work / "longer.mov", 60), work / "late.mov", 12, 48)
    pictures = lambda path: [picture for _, picture in shown(path)]
    assert pictures(fix) == pictures(long_fix)[12:] and pictures(late) == pictures(work / "longer.mov")[12:]
    for name, master in (("whole", plain), ("late", late)):
        for patch, places in ((fix, [24]), (open_fix, [0, 12, 24])):
            found = usable_starts(binary, master, patch, 24)
            assert found == places, (name, patch.name, found)
            for first in (0, 12, 24):
                output = work / f"{name}-{patch.stem}-{first}.mov"
                call(binary, "-i", master, "-patch", patch, "-at", first, output, refuses=None if first in places else "also ends its video stream")
                assert output.exists() == (first in places)
                if output.exists():
                    old = pictures(master)
                    assert pictures(output) == old[:first] + pictures(patch) + old[first + 24:], (name, patch.name, first)
                checks += 1
            checks += 1
    splice(binary, work, "checked", plain, fix, 24, 48, decoders=decoders)
    return checks + 1


def endings(binary, work, decoders):
    """The last stored picture may also say that the stream ends. That mark can't move into the middle of a new file."""
    sequence, stream = (b"\x48\x01", b"\x4a\x01") if HEVC else (b"\x0a", b"\x0b")
    checks, long_fix = 0, encode(work / "long.mov", 36, fix=True)
    for kind, mark in (("mov", [sequence]), ("mp4", [stream]), ("mov", [sequence, stream])):
        name = f"{kind}{len(mark)}"
        plain, plain_fix = encode(work / f"{name}-m.{kind}", 48), encode(work / f"{name}-f.{kind}", 24, fix=True)
        longer = encode(work / f"{name}-l.{kind}", 36, fix=True)
        master, fix, extra = (insert_units(path, path.with_stem(path.stem + "-end"), mark) for path in (plain, plain_fix, longer))
        assert shown(master) == shown(plain)
        cli(binary, "inspect", master)
        for case, target, donor, first, end in (("kept", master, plain_fix, 12, 36), ("dropped", master, plain_fix, 24, 48), ("added", plain, fix, 24, 48),
                                                ("swapped", master, fix, 24, 48), ("unused", master, extra, 12, 36)):
            splice(binary, work, f"{name}-{case}", target, donor, first, end, decoders=decoders)
        why = "also ends its video stream"
        refuse(binary, work, name, plain, fix, 12, 36, 0, why)
        output = work / f"{name}-no.{kind}"
        call(binary, "-i", plain, "-patch", fix, "-at", 12, output, refuses=why)
        fixes = work / f"{name}.json"
        fixes.write_text(json.dumps([{"kind": "picture", "donor": str(donor), "first": first, "end": first + 24, "donor_first": 0}
                                     for donor, first in ((fix, 0), (plain_fix, 24))]))
        call(binary, "plan-many", plain, fixes, refuses=why)
        assert not output.exists()
        found = cli(binary, "check-donor", plain, fix)
        assert found["usable_start_frames"] == [24] and "every_frame_is_a_cut_point" not in found, found
        checks += 11
    # Anywhere else the mark is wrong.
    note = b"\x4c\x01\xff\x80" if HEVC else b"\x0c\xff\x80"  # filler
    for name, options, why in (("early", dict(new=[sequence], sample=20), "ends before the last picture"), ("first", dict(new=[sequence], before_picture=True), "stream"),
                          ("followed", dict(new=[sequence, note]), "goes on after the end"), ("late", dict(new=[stream, note]), "goes on after the end"),
                          ("reversed", dict(new=[stream, sequence]), "goes on after the end"), ("twice", dict(new=[stream, stream]), "goes on after the end"),
                          ("again", dict(new=[sequence, sequence]), "goes on after the end"), ("third", dict(new=[sequence, stream, sequence]), "goes on after the end"),
                          ("long", dict(new=[sequence + b"\x80"]), "damaged")):
        call(binary, "plan", insert_units(plain, work / f"{name}.mov", **options), plain_fix, 12, 36, 0, refuses=why)
        output = work / f"{name}-no.mov"
        call(binary, "-i", plain, "-patch", insert_units(long_fix, work / f"{name}-fix.mov", **options), "-at", 12, output, refuses=why)
        assert not output.exists()
        checks += 2
    # A sound fix keeps every stored picture.
    master = insert_units(encode(work / "sound-plain.mov", 48, sound="pcm_s16le"), work / "sound.mov", [sequence])
    call("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "sine=f=880:r=48000", "-t", 0.1, "-ac", 1, "-c:a", "pcm_s16le", work / "tone.wav")
    call(binary, "-i", master, "-audio", work / "tone.wav", "-map-a", "1.1=1.1", "-at-sample", 4800, work / "sounded.mov")
    assert packets(master, "v:0") == packets(work / "sounded.mov", "v:0") and packets(master, "a:0") != packets(work / "sounded.mov", "a:0")
    return checks + 1


def partial(binary, work, decoders):
    # Fixed-spacing B pictures produce CRA pictures with leading pictures on both sides of POC wrap.
    settings = "keyint=24:min-keyint=24:scenecut=0:open-gop=1:b-adapt=0:bframes=4"
    count, open_joins = 0, 0
    for suffix in (".mov", ".mp4"):
        master = encode(work / ("partial-master" + suffix), 242, params=settings, faststart=True)
        report = cli(binary, "inspect", master)
        ins, outs = report["cut_points"], report["range_end_points"]
        original_units = displayed_units(master)
        assert len(ins) >= 8 and len(outs) >= 8 and ins[1] != outs[0], (ins, outs)
        cases = [(ins[1], outs[1]), (ins[6], outs[7])]
        edits = []
        expected = {decoder: shown(master, decoder) for decoder in decoders}
        for j, (first, end) in enumerate(cases):
            donor = encode(work / (f"partial-fix{j}" + suffix), end-first, params=settings, start=first, fix=True)
            output = splice(binary, work, f"partial-{j}-{suffix[1:]}", master, donor, first, end, decoders=decoders)
            if 21 in original_units[end]:
                assert 18 in displayed_units(output)[end], 'an open restart must become BLA'
                open_joins += 1
            assert cli(binary, "inspect", output)["frames"] == 242
            refuse(binary, work, "off-cut", master, donor, first+1, end+1, 0, "certain keyframes")
            edits.append({"kind": "picture", "donor": str(donor), "first": first, "end": end, "donor_first": 0})
            for decoder in decoders:
                fixed = shown(donor, decoder)
                expected[decoder][first:end] = [(expected[decoder][i][0], fixed[i-first][1]) for i in range(first, end)]
            count += 2
        recipe = work / ("partial-many" + suffix + ".json")
        recipe.write_text(json.dumps(edits))
        output = work / ("partial-many" + suffix)
        assert cli(binary, "splice-many", master, recipe, output)["media_verified"]
        for decoder in decoders:
            assert shown(output, decoder)==expected[decoder], decoder
        count += 1
    assert open_joins, 'the deterministic open-join control did not exercise a CRA restart'
    master = encode(work / 'closed-master.mov', 48)
    donor = encode(work / 'closed-fix.mov', 12, fix=True, start=12)
    original = displayed_units(master)
    assert 20 in original[24], 'the closed-join control needs an IDR restart'
    result = splice(binary, work, 'closed-join', master, donor, 12, 24, decoders=decoders)
    assert 18 not in displayed_units(result)[24], 'a closed restart must not become BLA'
    count += 1
    return count


def partial_order(binary, work):
    settings = "keyint=24:min-keyint=24:scenecut=0:open-gop=1:b-adapt=0:bframes=4:slices=3"
    reason = "picture order count"
    count = 0
    for suffix in (".mov", ".mp4"):
        master = encode(work / ("master" + suffix), 98, params=settings, size="320x384", faststart=True)
        donor = encode(work / ("fix" + suffix), 51, params=settings, size="320x384", fix=True)
        output = work / ("refused" + suffix)
        call(binary, "plan", master, donor, 21, 48, 24, refuses=reason)
        call(binary, "splice", "-i", master, "-patch", donor, "--in", 21, "--duration", 27, "--source-in", 24,
             output, refuses=reason)
        assert not output.exists()
        long = encode(work / ("long-fix" + suffix), 99, params=settings, size="320x384", fix=True)
        edits = work / ("order-edits" + suffix + ".json")
        edits.write_text(json.dumps([dict(kind="picture", donor=str(long), first=first, end=end, donor_first=72)
                                     for first, end in ((21, 48), (69, 96))]))
        call(binary, "plan-many", master, edits, refuses=reason)
        call(binary, "splice-many", master, edits, output, refuses=reason)
        assert not output.exists()
        # Bake safe BLA restarts into the inputs, so every boundary is now a whole-run cut.
        target = cli(binary, "splice", "-i", master, "-patch", long, "--in", 21, "--duration", 27, "--source-in", 72,
                     work / ("baked-master" + suffix))
        assert target["decoded_frames"] == 0
        baked_master = work / ("baked-master" + suffix)
        baked_fix = work / ("baked-fix" + suffix)
        cli(binary, "splice", "-i", master, "-patch", donor, "--in", 45, "--duration", 27, "--source-in", 24, baked_fix)
        assert 18 in displayed_units(baked_master)[48] and 18 in displayed_units(baked_fix)[45]
        assert shown(baked_master) and shown(baked_fix)
        call(binary, "plan", baked_master, baked_fix, 21, 48, 45, refuses=reason)
        call(binary, "splice", "-i", baked_master, "-patch", baked_fix, "--in", 21, "--duration", 27,
             "--source-in", 45, output, refuses=reason)
        assert not output.exists()
        count += 6
    return count


def partial_missing_slices(binary, work, decoders):
    settings = "keyint=24:min-keyint=24:scenecut=0:open-gop=1:b-adapt=0:bframes=4:slices=3"
    reason = "appears to be missing slices"
    count = 0
    for suffix in (".mov", ".mp4"):
        master = encode(work / ("master" + suffix), 98, params=settings, size="320x384", faststart=True)
        clean = encode(work / ("clean" + suffix), 99, params=settings, size="320x384", fix=True)
        report = cli(binary, "inspect", master)
        assert report["cut_points"] == [0, 21, 45, 69, 93], report
        assert report["range_end_points"] == [24, 48, 72, 96, 98], report
        assert cli(binary, "inspect", clean)["cut_points"] == report["cut_points"]
        short = encode(work / ("short" + suffix), 27, params=settings, size="320x384", fix=True)
        stored = packets(clean, "v:0")
        display = sorted(pts for pts, *_ in stored)
        by_display = {display.index(pts): i for i, (pts, *_) in enumerate(stored)}
        restart = by_display[72]
        assert restart == 69 and 21 in displayed_units(clean)[72]
        leading = next(i for i in range(restart + 1, len(stored)) if stored[i][0] < stored[restart][0])
        assert leading == restart + 1
        good = splice(binary, work, f"clean-{suffix[1:]}", master, clean, 21, 48, 72, decoders=decoders)
        assert 18 in displayed_units(good)[21], "the selected donor key must be relocated and retagged"

        def edit(path, first, end, source):
            return dict(kind="picture", donor=str(path), first=first, end=end, donor_first=source)

        def check_refused(*args):
            process = subprocess.run([binary, "--json", *map(str, args)], capture_output=True, timeout=60)
            assert process.returncode == 3 and reason.encode() in process.stdout, (
                args, process.returncode, process.stdout, process.stderr)

        clean_edits = [edit(clean, 21, 48, 72), edit(short, 69, 96, 0)]
        recipe = work / f"edits-{suffix[1:]}.json"
        recipe.write_text(json.dumps(clean_edits))
        clean_many = work / ("clean-many" + suffix)
        assert cli(binary, "splice-many", master, recipe, clean_many)["media_verified"]
        for decoder in decoders:
            old, new = shown(master, decoder), shown(clean, decoder)
            expected = [picture for _, picture in old]
            expected[21:48] = [picture for _, picture in new[72:99]]
            expected[69:96] = [picture for _, picture in shown(short, decoder)]
            assert shown(clean_many, decoder) == [(time, picture) for (time, _), picture in zip(old, expected)]
        count += 2

        for label, donor, damaged_index, start, included in (
            ("first-idr", short, 0, 0, True),
            ("relocated-cra", clean, restart, 72, True),
            ("interior", clean, by_display[79], 72, True),
            ("discarded-leading", clean, leading, 72, False),
            ("unused", clean, by_display[6], 72, False),
        ):
            damaged = remove_slice(donor, work / (label + suffix), damaged_index)
            # Prove the exact same damage is detected when selected by the ordinary path.
            check_refused("plan", donor, damaged, 0, len(sample_offsets(donor.read_bytes())), 0)
            output = work / (label + "-out" + suffix)
            direct = ("splice", "-i", master, "-patch", damaged, "--in", 21, "--duration", 27, "--source-in", start, output)
            recipe.write_text(json.dumps([edit(damaged, 21, 48, start), clean_edits[1]]))
            many = work / (label + "-many" + suffix)
            if included:
                check_refused("plan", master, damaged, 21, 48, start)
                check_refused(*direct)
                check_refused("plan-many", master, recipe)
                check_refused("splice-many", master, recipe, many)
                assert not output.exists() and not many.exists()
            else:
                assert cli(binary, *direct)["decoded_frames"] == 0
                assert cli(binary, "splice-many", master, recipe, many)["media_verified"]
                assert packets(output, "v:0") == packets(good, "v:0")
                assert packets(many, "v:0") == packets(clean_many, "v:0")
            count += 5 if included else 3
    return count


def apple_sync_groups(binary, work, decoders):
    # AVFoundation's own exporter writes a sync group. Its group entry for the retained
    # CRA must follow the change to BLA in the resulting sample as well as the keyframe table.
    def export(name, count, start=0, changed=False):
        source, output = (work / f"{name}-{part}.mov" for part in ("src", "export"))
        chain = f"trim=start_frame={start}:end_frame={start+count},setpts=PTS-STARTPTS"
        if changed:
            chain += ",negate"
        call("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=24",
             "-vf", chain, "-c:v", "prores_videotoolbox", source)
        call("/usr/bin/avconvert", "--source", source, "--output", output, "--preset", "PresetHEVCHighestQuality")
        return output

    master = export("master", 160)
    data = master.read_bytes()
    table = video_chain(data)[4]
    group = child(data, table, b"sgpd")
    assert data[group[2]+4:group[2]+8] == b"sync"
    report = cli(binary, "inspect", master)
    first = report["cut_points"][1]
    original = displayed_units(master)
    ends = [end for end in report["range_end_points"] if first < end < len(original) and
            any(kind in (20, 21) for kind in original[end])]
    assert ends, 'no usable retained join in the Apple export'
    count = 0
    for open_join, name in ((False, 'closed'), (True, 'open')):
        end = next((end for end in ends if (21 in original[end]) == open_join), None)
        if end is None:
            print(f'NOT EXERCISED: Apple export has no usable {name} join', flush=True)
            continue
        fix = export('fix-' + name, end-first, first, True)
        result = splice(binary, work, 'apple-sync-' + name, master, fix, first, end, decoders=decoders)
        made = result.read_bytes()
        group = child(made, video_chain(made)[4], b"sgpd")
        result_units = displayed_units(result)
        assert (18 in result_units[end]) == open_join, ('restart type', original[end], result_units[end])
        assert (18 in made[group[2]+16:group[3]]) == any(18 in sample for sample in result_units), 'sync group disagrees with BLA pictures'
        count += 1
    return count


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--only")
    parser.add_argument("--codec", choices=("h264", "h265"), default="h264")
    args = parser.parse_args()
    global HEVC
    HEVC = args.codec == "h265"
    args.work.mkdir(parents=True)
    decoders = ("software", "apple") if sys.platform == "darwin" else ("software",)
    binary = args.binary.resolve()
    failed = 0
    with ThreadPoolExecutor(6) as pool:
        groups = {
            "matrix": lambda work: matrix(binary, work, decoders, pool), "tail": lambda work: tail(binary, work, decoders),
            "uneven": lambda work: uneven(binary, work, decoders), "layouts": lambda work: layouts(binary, work, decoders), "cuts": lambda work: cut_points(binary, work),
            "keyframes": lambda work: keyframe_tables(binary, work, decoders),
            "refusals": lambda work: refusals(binary, work, pool), "sound": lambda work: sound(binary, work),
            "long": lambda work: long_header(binary, work, decoders, pool),
            "opening": lambda work: opening(binary, work, decoders),
            "hints": lambda work: hints(binary, work, decoders),
            "display": lambda work: display_messages(binary, work, decoders),
            "display-offsets": lambda work: display_offsets(binary, work, decoders, ".mp4"),
            "display-offset-refusals": lambda work: display_offset_refusals(binary, work),
            "missing-middle-slice": lambda work: missing_slice(binary, work, decoders, True),
            "missing-last-slice": lambda work: missing_slice(binary, work, decoders, False),
            "slice-controls": lambda work: slice_controls(binary, work, decoders),
            "endings": lambda work: endings(binary, work, decoders),
            "hidden": lambda work: hidden_openings(binary, work, decoders),
            "many": lambda work: many(binary, work, decoders), "workflows": lambda work: workflows(binary, work, decoders),
            "whole-movie-refusal": lambda work: whole_movie_refusal(binary, work),
        }
        if HEVC:
            groups["partial"] = lambda work: partial(binary, work, decoders)
            groups["partial-missing-slices"] = lambda work: partial_missing_slices(binary, work, decoders)
            groups["partial-order"] = lambda work: partial_order(binary, work)
            groups["display-offsets-mov"] = lambda work: display_offsets(binary, work, decoders, ".mov")
        else:
            groups["display-pps-switch"] = lambda work: display_picture_set_switch(binary, work)
        if sys.platform == "darwin":
            groups["apple-partial"] = lambda work: apple(binary, work, decoders, False)
            groups["apple-whole"] = lambda work: apple(binary, work, decoders, True)
            groups["apple-decoder-partial"] = lambda work: apple_decoder_partial(binary, work, decoders)
            if HEVC:
                groups["apple-sync"] = lambda work: apple_sync_groups(binary, work, decoders)
        selected = set(args.only.split(",")) if args.only else set(groups)
        if "apple" in selected and sys.platform == "darwin":
            selected.remove("apple")
            selected.update(("apple-partial", "apple-whole", "apple-decoder-partial"))
        unknown = selected - groups.keys()
        if unknown:
            parser.error(f"Unknown groups: {', '.join(sorted(unknown))}")
        for name, run in groups.items():
            if name not in selected:
                continue
            work = args.work / name
            work.mkdir()
            start = time.time()
            try:
                count = run(work)
                result = "PASS" if count else "NOT EXERCISED"
                print(f"{result} {name}: {count} checks, {time.time() - start:.1f}s", flush=True)
            except Exception as error:
                failed += 1
                print(f"FAIL {name}: {type(error).__name__} {str(error)[-1200:]}", flush=True)
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
