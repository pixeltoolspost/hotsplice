# SPDX-License-Identifier: GPL-3.0-only
"""Generate native broadcast fixtures and verify outputs through two decoders."""
from fractions import Fraction
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import sys
from matrix import TIMING

mode, root = sys.argv[1], Path(sys.argv[2]).resolve()
CASES = (
    ("23976-uhd-proxy", "24000/1001", "3840x2160", 0, False, False, 2, 1),
    ("25-dci2k-lt", "25", "2048x1080", 1, False, False, 2, 1),
    ("2997-ndf-dci4k-standard", "30000/1001", "4096x2160", 2, False, False, 2, 1),
    ("2997-df-hq-6ch-2tracks", "30000/1001", "1920x1080", 3, True, False, 6, 2),
    ("2997-df-interlaced", "30000/1001", "1920x1080", 3, True, True, 2, 1),
    ("50-4444-alpha", "50", "1920x1080", 4, False, False, 2, 1),
    ("5994-ndf-xq-alpha", "60000/1001", "1920x1080", 5, False, False, 2, 1),
    ("5994-df-4444-opaque", "60000/1001", "1920x1080", 4, True, False, 2, 1),
    ("25-xq-opaque", "25", "1920x1080", 5, False, False, 2, 1),
)


def run(*args, expected=0):
    result = subprocess.run(list(map(str, args)), capture_output=True, timeout=120)
    assert result.returncode == expected, (args, result.returncode, result.stderr.decode(errors="replace"))
    return result.stdout


def probe(path, *extra):
    return json.loads(run("ffprobe", "-v", "error", *extra, "-of", "json", path))


def make(path, case, donor):
    name, rate, raster, profile, df, fields, channels, tracks = case
    fps = Fraction(rate)
    video_rate = fps * (2 if fields else 1)
    frames = 5 if donor else 10
    samples = frames * 48000 / fps
    assert int(samples) == samples
    filters = []
    if fields:
        filters.append("tinterlace=interleave_top")
    filters.append(f"trim=end_frame={frames}")
    if donor:
        filters.append("hflip")
    alpha = name.endswith("alpha")
    pixel = "yuva444p10le" if alpha else "yuv444p10le" if profile >= 4 else "yuv422p10le"
    if alpha:
        filters.append("format=yuva444p10le")
        filters.append("geq=lum='p(X,Y)':cb='p(X,Y)':cr='p(X,Y)':a=" + ("256" if donor else "768"))
    ffmpeg = ["ffmpeg", "-n", "-nostdin", "-v", "error", "-filter_threads", "2",
              "-f", "lavfi", "-i", f"testsrc2=s={raster}:r={video_rate}"]
    for track in range(tracks):
        count = channels if track == 0 else 2
        tones = "|".join(f"0.05*sin(2*PI*{300+31*c+123*track}*t)" for c in range(count))
        layout = "5.1" if count == 6 else "stereo"
        ffmpeg += ["-f", "lavfi", "-i",
                   f"aevalsrc={tones}:s=48000:c={layout},atrim=end_sample={int(samples)}"]
    ffmpeg += ["-map", "0:v:0"]
    for track in range(tracks):
        ffmpeg += ["-map", f"{track+1}:a:0"]
    ffmpeg += ["-vf", ",".join(filters), "-c:v", "prores_ks", "-profile:v", profile,
               "-pix_fmt", pixel, "-threads:v", "2", "-color_primaries", "bt709", "-color_trc", "bt709",
               "-colorspace", "bt709", "-movflags", "+write_colr", "-c:a", "pcm_s24le",
               "-movie_timescale", "120000", "-use_editlist", "0",
               "-timecode", "01:00:59;28" if df and not donor else
               "02:00:00;00" if df else "02:00:00:00" if donor else "01:00:00:00"]
    if fields:
        ffmpeg += ["-flags:v", "+ildct", "-field_order", "tt"]
    run(*ffmpeg, path)


def hashes(path, pixel):
    result = run("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-threads", "2", "-i", path,
                 "-map", "0:v:0", "-an", "-pix_fmt", pixel, "-threads:v", "2", "-f", "framehash", "-")
    return [line.rsplit(b",", 1)[1].strip() for line in result.splitlines() if not line.startswith(b"#")]


def essence(path, selector):
    return run("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path, "-map", selector,
               "-c", "copy", "-f", "hash", "-")

def packet_hashes(path):
    data = probe(path, "-select_streams", "v:0", "-show_packets", "-show_data_hash", "sha256",
                 "-show_entries", "packet=data_hash")
    return [packet["data_hash"] for packet in data["packets"]]


def leading_trim(path):
    data = bytearray(path.read_bytes())

    def box(parent, wanted):
        pos, end = parent
        while pos < end:
            size, kind = struct.unpack_from(">I4s", data, pos)
            assert 8 <= size <= end-pos, (size, kind)
            if kind == wanted:
                return pos+8, pos+size
            pos += size
        raise AssertionError(wanted)

    movie = box((0, len(data)), b"moov")
    track = box(movie, b"trak")
    media = box(track, b"mdia")
    timing, _ = box(box(box(media, b"minf"), b"stbl"), b"stts")
    count, samples, ticks = struct.unpack_from(">III", data, timing+4)
    assert count == 1 and samples > 1
    head, _ = box(movie, b"mvhd")
    scale, = struct.unpack_from(">I", data, head+12)
    mdhd, _ = box(media, b"mdhd")
    media_scale, = struct.unpack_from(">I", data, mdhd+12)
    duration = ((samples-1)*ticks*scale+media_scale-1)//media_scale
    edit, _ = box(box(track, b"edts"), b"elst")
    tkhd, _ = box(track, b"tkhd")
    struct.pack_into(">I", data, head+16, duration)
    struct.pack_into(">I", data, tkhd+20, duration)
    struct.pack_into(">II", data, edit+8, duration, ticks)
    path.write_bytes(data)


def extend_timing_headers(path):
    data = path.read_bytes()

    def boxes(start, end):
        while start<end:
            size, kind=struct.unpack_from(">I4s", data, start)
            assert 8<=size<=end-start
            yield kind,start+8,start+size
            start+=size

    def rewrite(kind,start,end):
        payload=data[start:end]
        if kind in (b"moov", b"trak", b"mdia"):
            payload=b"".join(rewrite(*box) for box in boxes(start,end))
        elif kind in (b"mvhd", b"mdhd", b"tkhd"):
            flags, created, modified=struct.unpack_from(">III", payload)
            assert flags>>24 == 0
            duration_at=20 if kind==b"tkhd" else 16
            duration,=struct.unpack_from(">I", payload, duration_at)
            payload=(struct.pack(">IQQ", flags|0x01000000, created, modified)+payload[12:duration_at]+
                     struct.pack(">Q", duration)+payload[duration_at+4:])
        return struct.pack(">I4s",len(payload)+8,kind)+payload

    top=list(boxes(0,len(data)))
    assert top[-1][0]==b"moov"
    _,start,end=top[-1]
    path.write_bytes(data[:start-8]+rewrite(b"moov",start,end))


def timing_fixture(path, case, donor, start):
    rate = Fraction(case.rate) * (2 if case.bottom_field_first else 1)
    frames = (1 if donor else case.frames) + case.trim
    filters = []
    if case.bottom_field_first:
        filters.append("tinterlace=interleave_bottom")
    if donor:
        filters.append("hflip")
    filters += [f"trim=end_frame={frames}", f"setsar={case.pixel_aspect}"]
    args = ["ffmpeg", "-n", "-nostdin", "-v", "error", "-filter_threads", "2", "-f", "lavfi",
            "-i", f"testsrc2=s={case.raster}:r={rate}"]
    if not donor and case.tracks != "none":
        samples = int(Fraction(frames * 48000, 1) / Fraction(case.rate) + Fraction(1, 2))
        args += ["-f", "lavfi", "-i", f"aevalsrc=0.05*sin(2*PI*300*t)|0.05*sin(2*PI*331*t):s=48000,atrim=end_sample={samples}"]
        if case.tracks == "aac-captions":
            captions = path.parent / "captions.srt"
            captions.write_text("1\n00:00:00,030 --> 00:00:00,200\nCaption proof\n", encoding="utf-8")
            args += ["-i", captions, "-map", "2:s:0", "-c:s", "mov_text"]
        if case.tracks == "c608":
            captions = path.parent / "captions.scc"
            captions.write_text("Scenarist_SCC V1.0\n\n00:00:00:01\t9420 4849 942f\n\n00:00:00:06\t942c\n",
                                encoding="ascii")
            args += ["-f", "scc", "-i", captions, "-map", "2:s:0", "-c:s", "copy"]
        args += ["-map", "1:a:0", "-c:a", "aac" if case.tracks == "aac-captions" else "pcm_s24le"]
    args += ["-map", "0:v:0", "-vf", ",".join(filters), "-c:v", "prores_ks", "-profile:v", "0",
             "-pix_fmt", "yuv422p10le", "-threads:v", "2", "-movie_timescale", "1000",
             "-use_editlist", "1" if case.trim or (case.tracks in ("aac-captions", "c608") and not donor) else "0"]
    if case.bottom_field_first:
        args += ["-flags:v", "+ildct", "-field_order", "bb"]
    if not donor and case.timecode:
        args += ["-timecode", start]
    run(*args, path)
    if case.trim:
        leading_trim(path)
    if case.extended_headers:
        extend_timing_headers(path)


def timing_variants(case):
    if not case.timecode:
        return (("numeric", None, "0" if case.trim else "1", None),)
    fps = int(Fraction(case.rate) + Fraction(1, 2))
    digits = 3 if fps >= 100 else 2
    if case.drop:
        skipped = fps // 15
        return tuple((f"minute-{minute}", f"00:{minute-1:02}:59;{fps-2:0{digits}}",
                      f"00:{minute:02}:00;{0 if minute==10 else skipped:0{digits}}",
                      None if minute == 10 else f"00:{minute:02}:00;{0:0{digits}}")
                     for minute in (1, 9, 10))
    return (("clock", f"01:00:00:{fps-2:0{digits}}", f"01:00:01:{0:0{digits}}", None),) if fps>1 else (
        ("clock", "01:00:00:00", "01:00:02:00", None),)


def timing_cases(selected):
    assert set(selected).issubset(TIMING), selected
    return ((name, case) for name, case in TIMING.items() if not selected or name in selected)


def timing_check(binary, output_dir, cases, expected=None):
    output_dir.mkdir()
    results = {}
    for name, case in cases:
        for variant, _, position, skipped in timing_variants(case):
            label = f"{name}-{variant}"
            master = root / name / f"{variant}.mov"
            donor = root / name / "donor.mov"
            output = output_dir / f"{label}.mov"
            frame = 2 if case.timecode else int(position)
            if skipped:
                refusal = subprocess.run([binary, "-i", master, "-patch", donor, "-at", skipped, output],
                                         capture_output=True, timeout=120)
                assert refusal.returncode==2 and position.encode() in refusal.stderr, refusal.stderr
                assert not output.exists()
            if case.timecode:
                resolved=json.loads(run(binary, "--json", "timecode", master, position))["result"]
                assert resolved["frame"]==frame and resolved["timecode"]==position, (label,resolved)
            run(binary, "-i", master, "-patch", donor, "-at", position, "--full-decode", output)
            plan = output.with_suffix(".json")
            plan.write_bytes(run(binary, "plan", master, donor, frame, frame+1, 0))
            run(binary, "verify", "--full-decode", plan, output)
            digest = sha256()
            with output.open("rb") as stream:
                for block in iter(lambda: stream.read(1024 * 1024), b""):
                    digest.update(block)
            results[label] = digest.hexdigest()
            if expected is None:
                streams = [probe(path,"-select_streams","v:0","-show_streams")["streams"][0]
                           for path in (master, donor, output)]
                assert all(Fraction(stream["r_frame_rate"]) == Fraction(case.rate) and
                           f'{stream["width"]}x{stream["height"]}' == case.raster and
                           Fraction(stream.get("sample_aspect_ratio","1:1").replace(":","/")) == Fraction(case.pixel_aspect)
                           for stream in streams), label
                if case.trim:
                    def raw_packets(path):
                        return [packet["data_hash"] for packet in probe(path, "-ignore_editlist", "1",
                                "-select_streams", "v:0", "-show_packets", "-show_data_hash", "sha256",
                                "-show_entries", "packet=data_hash")["packets"]]
                    original=raw_packets(master)
                    assert len(original)==case.frames+1 and len(raw_packets(donor))==2, label
                    assert raw_packets(output)==original[:frame+1]+raw_packets(donor)[1:]+original[frame+2:], label
                else:
                    original = packet_hashes(master)
                    assert len(original)==case.frames and len(packet_hashes(donor))==1, label
                    assert packet_hashes(output)==original[:frame]+packet_hashes(donor)+original[frame+1:], label
                source_frames, patch_frames, output_frames = (hashes(path, "yuv422p10le")
                                                              for path in (master, donor, output))
                assert output_frames == source_frames[:frame]+patch_frames+source_frames[frame+1:], label
                selectors = {"none":(), "pcm":("a:0",), "aac-captions":("a:0", "s:0"),
                             "c608":("a:0", "s:0")}[case.tracks]
                if case.timecode:
                    selectors += ("d:0",)
                for selector in selectors:
                    def track_packets(path):
                        return probe(path, "-select_streams", selector, "-show_packets", "-show_data_hash", "sha256",
                                     "-show_entries", "packet=pts,dts,duration,flags,data_hash")["packets"]
                    assert track_packets(master) == track_packets(output), (label, selector)
            else:
                assert results[label] == expected[label], label
            print(f"PASS {label} {case.rate} {case.raster} frame {frame}, {case.frames} total", flush=True)
    if expected is None:
        (output_dir / "sha256.json").write_text(json.dumps(results, indent=2)+"\n", encoding="utf-8")


if mode == "timing-generate":
    root.mkdir(exist_ok=True)
    for name, case in timing_cases(sys.argv[3:]):
        folder = root / name
        folder.mkdir()
        timing_fixture(folder / "donor.mov", case, True, None)
        for variant, start, _, _ in timing_variants(case):
            timing_fixture(folder / f"{variant}.mov", case, False, start)
        print(f"MADE {name}", flush=True)
elif mode == "timing-qualify":
    timing_check(Path(sys.argv[3]), Path(sys.argv[4]), timing_cases(sys.argv[5:]))
elif mode == "timing-native":
    expected = json.loads(Path(sys.argv[5]).read_text(encoding="utf-8"))
    timing_check(Path(sys.argv[3]), Path(sys.argv[4]), timing_cases(sys.argv[6:]), expected)
elif mode in ("generate","resume"):
    root.mkdir(exist_ok=mode=="resume")
    for case in CASES:
        folder = root / case[0]
        folder.mkdir(exist_ok=mode=="resume")
        for name,donor in (("master.mov",False),("patch.mov",True)):
            path=folder / name
            if mode!="resume" or not path.exists():
                make(path,case,donor)
        print(f"MADE {case[0]}", flush=True)
elif mode in ("qualify","native"):
    binary, outputs = map(Path, sys.argv[3:5])
    references=Path(sys.argv[5]) if mode=="native" else None
    selected=set(sys.argv[6:] if references else sys.argv[5:])
    assert selected.issubset(case[0] for case in CASES)
    outputs.mkdir()
    for name, rate, raster, profile, drop, fields, channels, tracks in CASES:
        if selected and name not in selected:
            continue
        master, patch = (root / name / item for item in ("master.mov", "patch.mov"))
        output = outputs / f"{name}.mov"
        pos = ("01:01:00;02" if rate == "30000/1001" else "01:00:59;30") if drop else "01:00:00:02"
        process = subprocess.run([binary, "--verbose", "-i", master, "-patch", patch, "-at", pos, "--full-decode", output],
                                 capture_output=True, timeout=120)
        assert process.returncode == 0, (name, process.stderr.decode(errors="replace"))
        assert b"decoded_frames=10" in process.stderr
        plan = outputs / f"{name}.json"
        plan.write_bytes(run(binary, "plan", master, patch, 2, 7, 0))
        run(binary, "verify", "--full-decode", plan, output)
        if references:
            assert output.read_bytes()==(references / output.name).read_bytes(), name
            print(f"PASS {name} native full decode and byte-identical reference",flush=True)
            continue
        v_stream = probe(master, "-select_streams", "v:0", "-show_streams")["streams"][0]
        pixel = v_stream["pix_fmt"]
        m, d, o = (hashes(path, pixel) for path in (master, patch, output))
        assert len(m) == len(o) == 10 and len(d) == 5 and o == m[:2] + d + m[7:], name
        packets = packet_hashes(master)
        assert packet_hashes(output) == packets[:2] + packet_hashes(patch) + packets[7:], name
        master_probe, output_probe = (probe(path,"-show_streams","-show_format") for path in (master,output))
        master_streams, output_streams = master_probe["streams"], output_probe["streams"]
        assert master_probe["format"].get("tags")==output_probe["format"].get("tags"), name
        assert len(master_streams) == len(output_streams) == tracks + 2
        for a, b in zip(master_streams, output_streams):
            for key in ("codec_name", "codec_tag_string", "pix_fmt", "width", "height", "field_order",
                        "time_base", "duration_ts", "start_pts", "avg_frame_rate", "sample_aspect_ratio",
                        "color_space", "color_transfer", "color_primaries",
                        "channels", "channel_layout", "sample_rate", "tags"):
                assert a.get(key) == b.get(key), (name, key, a.get(key), b.get(key))
        for i in range(tracks):
            assert essence(master, f"0:a:{i}") == essence(output, f"0:a:{i}"), (name, i)
        assert essence(master, "0:d:0") == essence(output, "0:d:0"), name
        print(f"PASS {name} {pixel} {v_stream.get('field_order')} independently decoded, PCM and timecode exact",
              flush=True)
        if tracks>1:
            for stream,channel in (("a:0",5),("a:1",1)):
                packets=probe(output,"-select_streams",stream,"-show_packets","-show_entries","packet=pos")
                changed=bytearray(output.read_bytes())
                changed[int(packets["packets"][0]["pos"])+channel*3]^=1
                damaged=outputs / f"changed-{stream[-1]}.mov"
                with damaged.open("xb") as handle:
                    handle.write(changed)
                bad=subprocess.run([binary,"verify","--full-decode",plan,damaged],
                                   capture_output=True,timeout=120)
                assert bad.returncode and f"PCM differs at sample 0, channel {channel}".encode() in bad.stderr
            print("PASS 5.1 sixth-channel and second PCM track corruption refused",flush=True)
else:
    raise AssertionError(mode)
