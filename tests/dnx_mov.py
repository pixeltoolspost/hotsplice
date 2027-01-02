# SPDX-License-Identifier: GPL-3.0-only
"""Exercise in-development DNx MOV ingest, copy, verification and refusal."""
import argparse
from fractions import Fraction
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time


MODES = (
    (1253, "36M", 8, 188416),
    (1237, "115M", 8, 606208),
    (1238, "175M", 8, 917504),
    (1235, "175M", 10, 917504),
    (1274, "dnxhr_lb", 8, 188416),
    (1273, "dnxhr_sq", 8, 606208),
    (1272, "dnxhr_hq", 8, 917504),
    (1271, "dnxhr_hqx", 10, 917504),
)
RATES = ("24", "24000/1001", "25", "30000/1001")


def call(*args, refuses=None):
    command = list(map(str, args))
    result = subprocess.run(command, capture_output=True, timeout=240)
    error = result.stderr.decode(errors="replace")
    if refuses is not None:
        assert 0 < result.returncode < 0xC0000000 and (refuses in error or refuses.encode() in result.stdout), (
            command, result.returncode, error, result.stdout)
    else:
        assert not result.returncode, (command, result.returncode, error)
    return result.stdout


def cli(binary, *args, refuses=None):
    return call(binary, "--verbose", *args, refuses=refuses)


def probe(path, stream="v:0", stored=False):
    return json.loads(call(
        "ffprobe", "-v", "error", "-ignore_editlist", int(stored), "-select_streams", stream,
        "-show_packets", "-show_streams", "-show_data_hash", "sha256", "-of", "json", path,
    ))


def native_hashes(path):
    return [row.rsplit(b",", 1)[1].strip() for row in
            call("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-err_detect", "explode",
                 "-threads", 2, "-i", path, "-map", "0:v:0", "-pix_fmt", "+", "-f", "framemd5", "-").splitlines() if not row.startswith(b"#")]


def encode(path, mode, rate, count, donor=False, sound=False, clock=None, *extra,
           raster="1920x1080", pixel=None, interlaced=False, sar="1"):
    cid, profile, depth, _ = mode
    pixel = pixel or ("yuv422p10le" if depth == 10 else "yuv422p")
    profile_args = ["-profile:v", profile] if cid >= 1270 else ["-b:v", profile]
    source_rate = 2*Fraction(rate) if interlaced else rate
    source = f"testsrc=size={raster}:rate={source_rate}:decimals=3"
    options = ["-map", "0:v:0"]
    sound_inputs = []
    if sound:
        sound_inputs = ["-f", "lavfi", "-i", "sine=f=440:r=48000:d=10",
                        "-f", "lavfi", "-i", "sine=f=880:r=48000:d=10"]
        options += ["-map", "1:a", "-map", "2:a", "-c:a", "pcm_s24le", "-shortest"]
    timing = ["-timecode", clock] if clock else ["-write_tmcd", "0"]
    video_filter = ("negate," if donor else "") + f"setsar={sar}"
    if interlaced:
        video_filter += ",tinterlace=mode=interleave_top,setfield=tff"
        extra = ("-flags", "+ildct", *extra)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-filter_threads", 2,
         "-f", "lavfi", "-i", source, *sound_inputs, *options,
         "-vf", video_filter, "-frames:v", count, "-c:v", "dnxhd", "-pix_fmt", pixel,
         "-threads:v", 2, *profile_args, "-movie_timescale", rate.split("/")[0],
         "-use_editlist", 0, *timing, *extra, path)


def boxes(data, start, end):
    while start < end:
        length, kind = struct.unpack_from(">I4s", data, start)
        header = 8
        if length == 1:
            length, = struct.unpack_from(">Q", data, start + 8)
            header = 16
        assert header <= length <= end - start, (kind, start, end, length)
        yield kind, start, start + header, start + length
        start += length


def child(data, parent, name):
    return next(box for box in boxes(data, *parent[2:]) if box[0] == name)


def video_chain(data):
    movie = child(data, (None, 0, 0, len(data)), b"moov")
    for track in boxes(data, *movie[2:]):
        if track[0] != b"trak":
            continue
        media = child(data, track, b"mdia")
        handler = child(data, media, b"hdlr")[2]
        if data[handler+8:handler+12] == b"vide":
            info = child(data, media, b"minf")
            table = child(data, info, b"stbl")
            return movie, track, media, info, table, child(data, table, b"stsd")
    raise AssertionError("missing video")


def entry(data):
    return video_chain(data)[-1][2] + 8


def entry_fields(data):
    start = entry(data)
    end = start + struct.unpack_from(">I", data, start)[0]
    assert data[end-4:end] == bytes(4)
    return {kind: head for kind, _, head, _ in boxes(data, start+86, end-4)}


def box(kind, data):
    return struct.pack(">I4s", len(data) + 8, kind) + data


def add_field(data, kind, payload):
    ext = box(kind, payload)
    start = entry(data)
    end = start + struct.unpack_from(">I", data, start)[0] - 4
    chain = video_chain(data)
    for offset in [node[1] for node in chain] + [start]:
        length, = struct.unpack_from(">I", data, offset)
        struct.pack_into(">I", data, offset, length + len(ext))
    data[end:end] = ext


def write_mutation(work, source, name, fun):
    path = work / f"{name}.mov"
    data = bytearray(source.read_bytes())
    fun(data)
    path.write_bytes(data)
    return path


def file_hash(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def lead_trim(data):
    movie, track, media, _, table, _ = video_chain(data)
    timing = child(data, table, b"stts")[2]
    count, samples, ticks = struct.unpack_from(">III", data, timing+4)
    assert count == 1 and samples > 1
    movie_header = child(data, movie, b"mvhd")[2]
    media_header = child(data, media, b"mdhd")[2]
    scale, = struct.unpack_from(">I", data, movie_header+12)
    media_scale, = struct.unpack_from(">I", data, media_header+12)
    duration = ((samples-1)*ticks*scale+media_scale-1)//media_scale
    edit = child(data, child(data, track, b"edts"), b"elst")[2]
    track_header = child(data, track, b"tkhd")[2]
    struct.pack_into(">I", data, movie_header+16, duration)
    struct.pack_into(">I", data, track_header+20, duration)
    struct.pack_into(">II", data, edit+8, duration, ticks)


def display_hashes(path):
    return [packet["data_hash"] for packet in probe(path)["packets"]
            if packet["pts"] >= 0 and "D" not in packet["flags"]]


def color_model(path):
    """Read the colour model from the transform flag of the first macroblock in every row."""
    found = set()
    with path.open("rb") as stream:
        for packet in probe(path, stored=True)["packets"]:
            stream.seek(int(packet["pos"]))
            unit = stream.read(int(packet["size"]))
            if not unit[0x2c] & 0x40:
                return None
            header, = struct.unpack_from(">I", unit)
            rows, = struct.unpack_from(">H", unit, 0x16c)
            for row in struct.unpack_from(f">{rows}I", unit, 0x170):
                found.add("YCbCr 4:4:4" if unit[header+row+1] & 0x10 else "RGB 4:4:4")
    assert len(found) == 1, (path, found)
    return found.pop()


def apply_and_check(binary, work, name, master, fix, first, end, fix_first, both=True):
    planned = cli(binary, "plan", master, fix, first, end, fix_first)
    plan = json.loads(planned)
    assert plan["version"] == 3 and plan["identity_policy"] == "preserve_master", plan
    assert plan["picture"]["sample_entry"] in ("AVdn", "AVdh"), plan
    plan_path = work / f"{name}.json"
    plan_path.write_bytes(planned)
    last = None
    master_packets = display_hashes(master)
    fix_packets = display_hashes(fix)
    expected = (master_packets[:first] + fix_packets[fix_first:fix_first+end-first] + master_packets[end:])
    assert expected != master_packets, name
    master_data = master.read_bytes()
    master_entry = entry(master_data)
    entry_size, = struct.unpack_from(">I", master_data, master_entry)
    for flag in ([], ["--full-decode"]) if both else ([],):
        last = work / f"{name}-{'full' if flag else 'seam'}.mov"
        cli(binary, "apply", *flag, plan_path, last)
        cli(binary, "verify", *flag, plan_path, last)
        assert display_hashes(last) == expected, name
        output_data = last.read_bytes()
        output_entry = entry(output_data)
        assert output_data[output_entry:output_entry+entry_size] == master_data[master_entry:master_entry+entry_size]
    master_native, fix_native = native_hashes(master), native_hashes(fix)
    expected_native = master_native[:first] + fix_native[fix_first:fix_first+end-first] + master_native[end:]
    assert native_hashes(last) == expected_native, name
    pixel = probe(master)["streams"][0]["pix_fmt"]
    picture = plan["picture"]
    assert picture.get("chroma") == color_model(master) == color_model(fix) == color_model(last), picture
    # FFmpeg names Resolve's RGB planes yuv444p, so color_model() above checks the model itself.
    planes = {None: ("yuv422p",), "RGB 4:4:4": ("gbrp", "yuv444p"), "YCbCr 4:4:4": ("yuv444p",)}[picture.get("chroma")]
    suffix = {8: "", 10: "10le", 12: "12le"}[picture["bit_depth"]]
    assert pixel in [plane + suffix for plane in planes], (pixel, picture)
    assert probe(fix)["streams"][0]["pix_fmt"] == probe(last)["streams"][0]["pix_fmt"] == pixel
    print("PASS", name, plan["picture"]["cid"], plan["picture"]["sample_bytes"],
          "both verification modes" if both else "default verification", flush=True)
    return plan_path, last


def mutation_tests(binary, work, master, fix, plan, output, guard_only):
    offsets = [int(p["pos"]) for p in probe(master, stored=True)["packets"]]
    last = offsets[-1]
    first = offsets[0]
    def put(offset, fmt, value):
        return lambda data: struct.pack_into(fmt, data, offset(data) if callable(offset) else offset, value)

    # Change the final coding-unit marker. FFmpeg still decodes identical pictures,
    # so this CLI inspect test must fail if the structural guard is removed.
    guard = write_mutation(work, master, "bad_end_marker", put(
        last + int(probe(master, stored=True)["packets"][-1]["size"]) - 4, ">I", 0))
    assert native_hashes(guard) == native_hashes(master)
    cli(binary, "inspect", guard, refuses="end marker")
    print("PASS marker guard on otherwise identical decodable essence", flush=True)
    if guard_only:
        return

    packets = [
        ("prefix", last+4, ">B", 2, "prefix or version"),
        ("parity", first+5, ">B", 0, "field parity"),
        ("interlaced", last+5, ">B", 2, "field parity"),
        ("mbaff", last+6, ">B", 0xa0, "MBAFF"),
        ("alpha", last+7, ">B", 0xa1, "alpha"),
        ("auxiliary", last+7, ">B", 0xa2, "auxiliary"),
        ("premultiplication", last+7, ">B", 0xa4, "premultiplication"),
        ("height", last+0x18, ">H", 1072, "coded raster"),
        ("width", last+0x1a, ">H", 1918, "coded raster"),
        ("depth", last+0x21, ">B", 0x58, "bit depth"),
        ("same_size_cid", last+0x28, ">I", 1271, "bit depth"),
        ("wrong_family", last+0x28, ">I", 1238, "CID"),
        ("subsampling", last+0x2c, ">B", 0xc0, "subsampling"),
        ("color_volume", last+0x2c, ">B", 0x82, "colour volume"),
        ("color_transform", last+0x2c, ">B", 0x81, "transform"),
        ("line_count", last+0x16c, ">H", 67, "line index"),
        ("line_offset", last+0x174, ">I", 0, "line offset"),
    ]
    for name, offset, fmt, value, message in packets:
        mutated = write_mutation(work, master, name, put(offset, fmt, value))
        cli(binary, "inspect", mutated, refuses=message)
        mutated.unlink()

    def change_size(data):
        size_table = child(data, video_chain(data)[-2], b"stsz")[2]
        fixed, = struct.unpack_from(">I", data, size_table+4)
        at = size_table+4 if fixed else size_table+12
        size, = struct.unpack_from(">I", data, at)
        struct.pack_into(">I", data, at, size-1)

    malformed_size = write_mutation(work, fix, "partial-unit", change_size)
    cli(binary, "inspect", malformed_size, refuses="sample size differs")

    def field(tag, offset=0):
        return lambda data: entry_fields(data)[tag] + offset

    metadata = [
        ("aclr-length", field(b"ACLR", -8), ">I", 7, "nested atom size"),
        ("aclr-version", field(b"ACLR", 4), ">I", 0x30303032, "ACLR"),
        ("aclr-reserved", field(b"ACLR", 12), ">I", 1, "ACLR"),
        ("adhr-cid", field(b"ADHR", 4), ">I", 1271, "compression ID"),
        ("adhr-depth", field(b"ADHR", 12), ">I", 3, "ADHR depth disagrees"),
        ("adhr-depth-code", field(b"ADHR", 12), ">I", 0, "Invalid DNx ADHR depth"),
        ("adhr-subsampling", field(b"ADHR", 8), ">I", 2, "subsampling"),
        ("adhr-transform", field(b"ADHR", 16), ">H", 1, "colour transform"),
        ("adhr-volume", field(b"ADHR", 18), ">H", 1, "colour volume"),
        ("adhr-alpha", field(b"ADHR", 20), ">H", 1, "alpha"),
        ("adhr-premultiplication", field(b"ADHR", 22), ">H", 1, "alpha"),
        ("zero-aspect", field(b"pasp"), ">I", 0, "pixel aspect"),
        ("tkhd-raster", lambda data: child(data, video_chain(data)[1], b"tkhd")[3]-8,
         ">I", 1280 << 16, "display raster"),
    ]
    for name, offset, fmt, value, message in metadata:
        mutated = write_mutation(work, master, name, put(offset, fmt, value))
        cli(binary, "inspect", mutated, refuses=message)
        mutated.unlink()

    for name, kind, payload, message in [
        ("duplicate-aclr", b"ACLR", b"ACLR0001" + struct.pack(">II", 1, 0), "duplicate atom ACLR"),
        ("unrecognized", b"junk", bytes(4), "unsupported atom junk"),
        ("mismatched-range", b"colr", b"nclx" + struct.pack(">HHHB", 1, 1, 1, 128), "range disagrees"),
        ("hdr-colr", b"colr", b"nclc" + struct.pack(">HHH", 9, 16, 9), "colour volume"),
        ("reserved-primaries", b"colr", b"nclc" + struct.pack(">HHH", 0, 1, 1), "primaries or transfer"),
        ("sd-matrix", b"colr", b"nclc" + struct.pack(">HHH", 1, 1, 6), "colour volume"),
        ("interlaced-fiel", b"fiel", bytes([2, 1]), "fiel must signal progressive"),
        ("scaled-aperture", b"clap", struct.pack(">8I", 1918, 1, 1080, 1, 0, 1, 0, 1), "clean aperture"),
        ("gamma", b"gama", bytes(4), "gama extension"),
        ("rowb", b"rowb", bytes(4), "rowb extension"),
        ("clli", b"clli", bytes(3), "clli extension"),
        ("mdcv", b"mdcv", bytes(23), "mdcv extension"),
    ]:
        if kind in (b"colr", b"fiel") and kind in entry_fields(master.read_bytes()):
            # Turn the existing same-size extension into a valid alternate or use the
            # field-less fixture. Duplicate atoms are covered independently above.
            assert kind == b"fiel" and len(payload) == 2, (name, kind)
            mutate = lambda data: data.__setitem__(slice(field(kind)(data), field(kind)(data)+2), payload)
        else:
            mutate = lambda data: add_field(data, kind, payload)
        mutated = write_mutation(work, master, name, mutate)
        cli(binary, "inspect", mutated, refuses=message)
        mutated.unlink()

    def change_compressor(data):
        start = entry(data)
        data[start+51] ^= 1
    different = write_mutation(work, fix, "different-raw-entry", change_compressor)
    cli(binary, "plan", master, different, 1, 2, 0, refuses="Your master: ")

    def replace_first_packet(data):
        packets = probe(output, stored=True)["packets"]
        start, size = int(packets[0]["pos"]), int(packets[0]["size"])
        with fix.open("rb") as stream:
            stream.seek(int(probe(fix, stored=True)["packets"][0]["pos"]))
            data[start:start+size] = stream.read(size)

    changed = write_mutation(work, output, "wrong-decodable-output", replace_first_packet)
    assert native_hashes(changed) != native_hashes(output)
    for flags in ([], ["--full-decode"]):
        cli(binary, "verify", *flags, plan, changed, refuses="compressed DNx bytes differ")
    print("PASS independent VC-3 header, MOV metadata and changed-output mutations", flush=True)



def agent_roundtrip(binary, work, master, fix):
    agent = Path(__file__).resolve().parents[1] / "agent"
    sys.path.insert(0, str(agent / "tests"))
    from agent_mcp_terminal import confirm

    workspace = work / "agent-media"
    workspace.mkdir()
    shutil.copyfile(master, workspace / "master.mov")
    shutil.copyfile(fix, workspace / "fix.mov")
    command = [sys.executable, "-B", agent / "hotsplice_agent.py", "--root", workspace,
               "--state", work / "agent-state", "--hotsplice", binary]

    def terminal(job):
        deadline = time.monotonic()+30
        while time.monotonic() < deadline:
            state = json.loads(call(*command, "--json", "job-status", job["job_id"]))
            if state["state"] in ("succeeded", "failed", "cancelled"):
                return state
            time.sleep(0.1)
        raise AssertionError(job)

    outputs = ("agent-output.mov", "agent-stale.mov")
    for output in outputs:
        pending = json.loads(call(*command, "--json", "plan", "--wait", "master.mov", "fix.mov", 1, 2, 0,
                                  output, "--full-decode"))
        plan_id = pending["plan_id"]
        plan = pending["native"]["result"]
        assert plan["version"] == 3 and plan["picture"]["cid"] == 1272
        assert plan["identity_policy"] == "preserve_master"
        call(*command, "apply", plan_id, refuses="Approve this plan")
        assert not (workspace / output).exists()
        confirm(list(map(str, [*command, "approve", plan_id])),
                rb"Format +[^\r\n]*DNxHR HQ[^\r\n]*1272[^\r\n]*[\r\n]+Identity +Preserve the master movie identity[\s\S]*?Type (APPROVE [A-Z0-9]+) to approve")
        stale = output == outputs[1]
        if stale:
            packet = probe(workspace / "fix.mov", stored=True)["packets"][0]
            with master.open("rb") as stream:
                stream.seek(int(probe(master, stored=True)["packets"][0]["pos"]))
                replacement = stream.read(int(packet["size"]))
            with (workspace / "fix.mov").open("r+b") as stream:
                stream.seek(int(packet["pos"]))
                stream.write(replacement)
        job = terminal(json.loads(call(*command, "--json", "apply", plan_id)))
        if stale:
            assert job["state"] == "failed" and not (workspace / output).exists(), job
        else:
            assert job["state"] == "succeeded", job
            assert display_hashes(workspace / output) == display_hashes(master)[:1]+display_hashes(fix)+display_hashes(master)[2:]
            verified = terminal(json.loads(call(*command, "--json", "verify", plan_id)))
            assert verified["state"] == "succeeded", verified
    print("PASS agent plan, terminal review, candidate publication, verification and stale approval", flush=True)

def deepen(path):
    """Mark a generated 10-bit HQX or 444 movie as 12-bit.

    CIDs 1270 and 1271 share one entropy syntax at both depths. The depth code
    selects the inverse transform and output precision, so this is valid 12-bit
    essence with a different picture level.
    """
    packets = probe(path, stored=True)["packets"]
    data = bytearray(path.read_bytes())
    for packet in packets:
        at = int(packet["pos"])+0x21
        assert data[at] == 0x58
        data[at] = 0x78
    struct.pack_into(">I", data, entry_fields(data)[b"ADHR"]+12, 3)
    path.write_bytes(data)


def encode_hd444(path, rate, count, donor=False):
    """Write CID 1256. Its weights, tables and unit size match 1080p CID 1270."""
    source = path.with_suffix(".source.mov")
    encode(source, (1270, "dnxhr_444", 10, 0), rate, count, donor, pixel="gbrp10le")
    data = source.read_bytes()
    raw = path.with_suffix(".dnxhd")
    with raw.open("wb") as stream:
        for packet in probe(source, stored=True)["packets"]:
            unit = bytearray(data[int(packet["pos"]):int(packet["pos"])+int(packet["size"])])
            assert len(unit) == 1835008 and unit[4] == 3
            unit[4] = 2  # Resolve's CID 1256 units carry header version 2.
            struct.pack_into(">I", unit, 0x28, 1256)
            stream.write(unit)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-xerror", "-f", "dnxhd", "-framerate", rate, "-i", raw,
         "-map", "0:v:0", "-c:v", "copy", "-tag:v", "AVdn", "-color_range", "pc",
         "-movie_timescale", rate.split("/")[0], "-use_editlist", 0, "-write_tmcd", 0, path)
    source.unlink()
    raw.unlink()


def color_models(binary, work):
    """Pair RGB and YCbCr 4:4:4 files whose MOV labels match, so only the macroblocks tell them apart."""
    def edit(path, change):
        data = bytearray(path.read_bytes())
        change(data, [int(packet["pos"]) for packet in probe(path, stored=True)["packets"]])
        path.write_bytes(data)

    def flip(data, unit, row):
        header, = struct.unpack_from(">I", data, unit)
        offset, = struct.unpack_from(">I", data, unit+0x170+4*row)
        data[unit+header+offset+1] ^= 0x10

    def like_resolve(data, units):
        for unit in units:
            assert data[unit+0x2c] == 0xc0
            data[unit+0x2c] = 0xc1
        struct.pack_into(">H", data, entry_fields(data)[b"ADHR"]+16, 1)

    for depth in (10, 12):
        mode = (1270, "dnxhr_444", depth, 0)
        clips = {}
        for model, pixel in (("RGB", "gbrp10le"), ("YCbCr", "yuv444p10le")):
            for role, count in (("master", 4), ("fix", 2)):
                path = clips[model, role] = work / f"model-{depth}-{model}-{role}.mov"
                encode(path, mode, "24", count, role == "fix", False, None, "-color_range", "pc", pixel=pixel)
                if model == "RGB":
                    edit(path, like_resolve)
                if depth == 12:
                    deepen(path)
                assert color_model(path) == f"{model} 4:4:4"
        entries = set()
        for path in clips.values():
            data = path.read_bytes()
            entries.add(data[entry(data):entry(data)+struct.unpack_from(">I", data, entry(data))[0]])
        assert len(entries) == 1, "the MOV labels must not give the color model away"
        for model, other in (("RGB", "YCbCr"), ("YCbCr", "RGB")):
            master, fix, wrong = clips[model, "master"], clips[model, "fix"], clips[other, "fix"]
            plan, output = apply_and_check(binary, work, f"model-{depth}-{model}", master, fix, 1, 2, 0)
            reason = f"Your fix: {other} 4:4:4."
            refused = work / "refused.mov"
            reply = json.loads(call(binary, "--json", "check-donor", master, wrong, refuses=reason))["result"]
            assert reply["reason_code"] == "picture_metadata_mismatch" and not reply["compatible"], reply
            assert f"Your master: {model} 4:4:4." in reply["reason"] and f"Export {model} 4:4:4 pictures." in reply["reason"], reply
            cli(binary, "plan", master, wrong, 1, 2, 0, refuses=reason)
            cli(binary, "splice", "-i", master, "-patch", wrong, "-at", 1, refused, refuses=reason)
            manifest = work / "models.json"
            manifest.write_text(json.dumps([
                {"kind": "picture", "donor": str(path), "first": first, "end": first+1, "donor_first": 0}
                for path, first in ((fix, 0), (wrong, 2))]), encoding="utf-8")
            cli(binary, "plan-many", master, manifest, refuses=reason)
            cli(binary, "splice-many", master, manifest, refused, refuses=reason)
            # A swapped picture is also refused in a finished file.
            packet = probe(output, stored=True)["packets"][1]
            source = probe(wrong, stored=True)["packets"][0]
            at, size, start = int(packet["pos"]), int(packet["size"]), int(source["pos"])
            swapped = write_mutation(work, output, f"model-{depth}-{model}-swapped", lambda data:
                data.__setitem__(slice(at, at+size), wrong.read_bytes()[start:start+size]))
            cli(binary, "verify", plan, swapped, refuses="mix RGB and YCbCr")
            # The parser reads the first row of every picture. The verifier reads all of them, in the
            # master as well as in the fix, so a lone odd row is found there.
            late = work / f"model-{depth}-{model}-late.mov"
            shutil.copyfile(master, late)
            edit(late, lambda data, units: flip(data, units[3], 0))
            cli(binary, "inspect", late, refuses="mix RGB and YCbCr")
            for role, at_row in (("master", 67), ("fix", 1)):
                pair = {"master": master, "fix": fix}
                odd = pair[role] = work / f"model-{depth}-{model}-odd-{role}.mov"
                shutil.copyfile(clips[model, role], odd)
                edit(odd, lambda data, units: flip(data, units[0], at_row))
                odd_plan = work / f"odd-{role}-{depth}-{model}.json"
                odd_plan.write_bytes(cli(binary, "plan", pair["master"], pair["fix"], 1, 2, 0))
                cli(binary, "apply", odd_plan, refused, refuses=f"row {at_row}. The pictures must all be RGB")
            assert not refused.exists() and not list(work.glob(".media-patch-*"))
        # Resolve labels P3 with colour volume 3 in ADHR and a colr tag, on RGB as well.
        def wide_label(data, units):
            struct.pack_into(">H", data, entry_fields(data)[b"ADHR"]+18, 3)
            add_field(data, b"colr", b"nclc" + struct.pack(">HHH", 12, 17, 1))
        wide = [work / f"model-{depth}-p3-{role}.mov" for role in ("master", "fix")]
        for role, path in zip(("master", "fix"), wide):
            shutil.copyfile(clips["RGB", role], path)
            edit(path, wide_label)
        apply_and_check(binary, work, f"model-{depth}-p3", *wide, 1, 2, 0)
        plain = work / f"model-{depth}-plain.mov"
        shutil.copyfile(clips["YCbCr", "fix"], plain)
        def plain_header(data, units):
            for unit in units:
                data[unit+0x2c] = 0xc0
        edit(plain, plain_header)
        cli(binary, "inspect", plain, refuses="disagrees with its picture header")
        print("PASS RGB and YCbCr 4:4:4 mismatches", depth, flush=True)
        for path in work.glob("*model*"):
            path.unlink()


def audio_roundtrip(binary, work):
    """Prove PCM fixes on DNx masters against an independently patched copy of the master."""
    cases = (
        ("hr-hq", (1272, "dnxhr_hq", 8, 0), "24", 2000, {}),
        ("hd-fields", (1242, "120M", 8, 0), "25", 1920, {"interlaced": True}),
        ("hd-hqx", (1235, "175M", 10, 0), "24", 2000, {}),
        ("hr-rgb", (1270, "dnxhr_444", 10, 0), "24", 2000, {"pixel": "gbrp10le"}),
        ("hr-uhd", (1271, "dnxhr_hqx", 10, 0), "24", 2000, {"raster": "3840x2160"}),
    )
    def words(count, seed):
        return b"".join(((index*7919+channel*1301+seed) % 8000001 - 4000000).to_bytes(3, "little", signed=True)
                        for index in range(count) for channel in range(2))
    for name, mode, rate, step, options in cases:
        frames, first, length, donor_first = 6, 3001, 4500, 77
        picture, master, fix = (work / f"audio-{name}{suffix}" for suffix in ("-picture.mov", "-master.mov", "-fix.wav"))
        encode(picture, mode, rate, frames, **options)
        original, patch = words(frames*step, 11), words(donor_first+length+50, 4242)
        for raw, sound in ((master.with_suffix(".raw"), original), (fix.with_suffix(".raw"), patch)):
            raw.write_bytes(sound)
        call("ffmpeg", "-n", "-nostdin", "-v", "error", "-i", picture, "-f", "s24le", "-ar", 48000, "-ac", 2,
             "-i", master.with_suffix(".raw"), "-map", "0:v", "-map", "1:a", "-c", "copy", "-c:a", "pcm_s24le",
             "-movie_timescale", rate, "-use_editlist", 0, "-timecode", "01:00:00:00", master)
        call("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "s24le", "-ar", 48000, "-ac", 2,
             "-i", fix.with_suffix(".raw"), "-c:a", "pcm_s24le", fix)

        # Build the whole expected movie without Hot/Splice. Picture, timecode, metadata
        # and layout bytes all come from the master.
        expected = bytearray(master.read_bytes())
        sample, stored = 0, bytearray()
        for packet in probe(master, "a:0", stored=True)["packets"]:
            at, size = int(packet["pos"]), int(packet["size"])
            stored += expected[at:at+size]
            for index in range(size//6):
                if first <= sample+index < first+length:
                    source = (donor_first+sample+index-first)*6
                    expected[at+index*6:at+index*6+6] = patch[source:source+6]
            sample += size//6
        assert bytes(stored) == original and expected != master.read_bytes(), name
        before = file_hash(master), file_hash(fix)
        arguments = ("-i", master, "-audio", fix, "-at-sample", first, "-from-sample", donor_first, "-samples", length)
        for flags in ((), ("--full-decode",)):
            output = work / f"audio-{name}{'-full' if flags else ''}.mov"
            receipt = json.loads(cli(binary, "--json", *arguments, *flags, output))["result"]
            assert "picture_repair_support" not in receipt and receipt["mov_metadata_verified"], receipt
            assert output.read_bytes() == expected, name
            assert native_hashes(output) == native_hashes(master), name
        assert (file_hash(master), file_hash(fix)) == before
        preview = work / "audio-preview.mov"
        assert b"Check the new file" in cli(binary, *arguments, "--dry-run", preview) and not preview.exists()

        damaged = master.with_name(f"audio-{name}-damaged.mov")
        data = bytearray(master.read_bytes())
        packet = probe(master, stored=True)["packets"][2]
        start = int(packet["pos"])
        body = start + struct.unpack_from(">I", data, start)[0]
        data[body:body+3000] = bytes(3000)
        damaged.write_bytes(data)
        refused = work / f"audio-{name}-refused.mov"
        cli(binary, "-i", damaged, *arguments[2:], "--full-decode", refused, refuses="FFmpeg")
        assert not refused.exists() and not list(work.glob(".media-patch-stage-*"))
        data = bytearray(master.read_bytes())
        struct.pack_into(">I", data, start+int(packet["size"])-4, 0)
        damaged.write_bytes(data)
        cli(binary, "-i", damaged, *arguments[2:], refused, refuses="end marker")
        assert not refused.exists()
        for path in work.glob(f"audio-{name}*"):
            path.unlink()
        print("PASS byte-exact PCM fix on DNx master", name, flush=True)


def pcm_rounding(binary, work):
    """Resolve rounds 29.97 PCM up one movie tick past the picture. One tick is allowed, two are not."""
    mode = (1272, "dnxhr_hq", 8, 0)
    pictures = [work / f"rounding-{role}-picture.mov" for role in ("master", "fix")]
    for index, path in enumerate(pictures):
        encode(path, mode, "30000/1001", 4, donor=bool(index))
    # Four frames last 6406.4 samples. The 6407th sample ends after tick 4004.
    raw, master = work / "rounding.raw", work / "rounding-source.mov"
    raw.write_bytes(bytes((index*7) & 255 for index in range(6407*6)))
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-i", pictures[0], "-f", "s24le", "-ar", 48000, "-ac", 2,
         "-i", raw, "-map", "0:v", "-map", "1:a", "-c", "copy", "-c:a", "pcm_s24le",
         "-movie_timescale", 30000, "-use_editlist", 0, "-timecode", "01:00:00:00", master)
    def durations(data):
        movie = child(data, (None, 0, 0, len(data)), b"moov")
        tracks = [child(data, track, b"tkhd")[2]+20 for track in boxes(data, *movie[2:]) if track[0] == b"trak"]
        return child(data, movie, b"mvhd")[2]+16, tracks[1]
    data = master.read_bytes()
    assert [struct.unpack_from(">I", data, at)[0] for at in durations(data)] == [4005, 4005]
    def ends(movie, sound):
        return lambda data: [struct.pack_into(">I", data, at, value) for at, value in zip(durations(data), (movie, sound))]
    rounded = write_mutation(work, master, "rounding-master", ends(4004, 4005))
    _, output = apply_and_check(binary, work, "rounding", rounded, pictures[1], 1, 3, 0)
    assert [p["data_hash"] for p in probe(output, "a:0", stored=True)["packets"]] == [
        p["data_hash"] for p in probe(rounded, "a:0", stored=True)["packets"]]
    late = write_mutation(work, master, "rounding-late", ends(4004, 4006))
    cli(binary, "inspect", late, refuses="sound track runs past the end")
    print("PASS PCM ending one tick after the movie", flush=True)


def dependency_table(binary, work):
    """QuickTime writes sdtp. One independent value for every picture is kept, a varying table is refused."""
    mode = (1272, "dnxhr_hq", 8, 0)
    source, fix = work / "dependency-source.mov", work / "dependency-fix.mov"
    encode(source, mode, "24", 4)
    encode(fix, mode, "24", 2, donor=True)
    def table(*values):
        def add(data):
            chain, extra = video_chain(data)[:5], box(b"sdtp", bytes(4) + bytes(values))
            end = chain[-1][3]
            for node in chain:
                struct.pack_into(">I", data, node[1], node[3]-node[1]+len(extra))
            data[end:end] = extra
        return add
    master = write_mutation(work, source, "dependency-master", table(4, 4, 4, 4))
    _, output = apply_and_check(binary, work, "dependency", master, fix, 1, 3, 0)
    data = output.read_bytes()
    start, end = child(data, video_chain(data)[4], b"sdtp")[2:]
    assert data[start:end] == bytes(4) + bytes([4]*4)
    for label, values in (("varied", (4, 4, 4, 8)), ("dependent", (0x14,)*4), ("short", (4, 4, 4))):
        cli(binary, "inspect", write_mutation(work, source, f"dependency-{label}", table(*values)),
            refuses="dependency table")
    print("PASS picture dependency table", flush=True)


def expanded_matrix(binary, work, edge_rasters=False, part=(0, 1)):
    hfr = ("50", "60000/1001")
    hd_rates = RATES + hfr
    hr_rates = hd_rates + ("30", "48000/1001", "48", "60")
    modes = []

    def add(raster, cid, depth, rates, profiles, **options):
        modes.extend((raster, (cid, profile, depth, 0), rate, options)
                     for rate, profile in zip(rates, profiles))

    for cid, depth, bitrates in (
        (1253, 8, ("75M", "90M")), (1237, 8, ("240M", "290M")),
        (1238, 8, ("365M", "440M")), (1235, 10, ("365M", "440M")),
    ):
        add("1920x1080", cid, depth, hfr, bitrates)
    for cid, depth, bitrates in (
        (1250, 10, ("90M", "90M", "90M", "90M", "180M", "220M")),
        (1251, 8, ("90M", "90M", "90M", "110M", "180M", "220M")),
        (1252, 8, ("60M", "60M", "60M", "75M", "120M", "145M")),
    ):
        add("1280x720", cid, depth, hd_rates, bitrates)
    for cid, depth, bitrates in (
        (1241, 10, ("185M", "220M")), (1242, 8, ("120M", "145M")), (1243, 8, ("185M", "220M")),
    ):
        add("1920x1080", cid, depth, ("25", "30000/1001"), bitrates, interlaced=True)

    add("1920x1080", 1256, 10, hd_rates, (None,)*len(hd_rates))

    rasters = ("1280x720", "1920x1080", "2048x1080", "3840x2160", "4096x2160")
    if edge_rasters:
        modes.clear()
        rasters = ("720x480", "720x486", "720x576", "7680x4320", "8192x4320")
    for raster in rasters:
        for cid, profile, depth, _ in MODES[4:] + ((1270, "dnxhr_444", 10, 0),):
            rates = tuple(rate for rate in hr_rates if rate not in RATES) if raster == "1920x1080" and cid != 1270 else hr_rates
            opts = {"pixel": "gbrp10le"} if cid == 1270 else {}
            add(raster, cid, depth, rates, (profile,)*len(rates), **opts)
            if depth == 10:
                add(raster, cid, 12, hr_rates, (profile,)*len(hr_rates), **opts)

    # Interleave so each independent part gets a similar mix of rasters.
    selected = modes[part[0]::part[1]]
    print(f"RUN {len(selected)} of {len(modes)} matrix cases", flush=True)
    for raster, mode, rate, options in selected:
        cid, _, depth, _ = mode
        name = f"{cid}-{raster}-{rate.replace('/', '_')}" + ("-12bit" if depth == 12 else "")
        master, fix = work / f"{name}-master.mov", work / f"{name}-fix.mov"
        for path, count, donor in ((master, 3, False), (fix, 1, True)):
            if cid == 1256:
                encode_hd444(path, rate, count, donor)
                continue
            encode(path, (cid, mode[1], min(depth, 10), 0), rate, count, donor, raster=raster, **options)
            if depth == 12:
                deepen(path)
        actual = json.loads(cli(binary, "--json", "inspect", master))["result"]["picture"]
        assert (actual["cid"], actual["bit_depth"]) == (cid, depth), actual
        assert (actual["width"], actual["height"]) == tuple(map(int, raster.split("x"))), actual
        assert Fraction(actual["rate_numerator"], actual["rate_denominator"]) == Fraction(rate), actual
        if options.get("interlaced"):
            assert actual["scan"] == "Top field first", actual
            for path in (master, fix):
                frames = json.loads(call("ffprobe", "-v", "error", "-select_streams", "v:0",
                    "-show_frames", "-of", "json", path))["frames"]
                assert frames and all(f["interlaced_frame"] and f["top_field_first"] for f in frames)
        if cid in (1256, 1270):
            assert actual["chroma"] == "RGB 4:4:4" and actual["color_range"] == "full", actual

        apply_and_check(binary, work, name, master, fix, 1, 2, 0)
        # The highest row index lies beyond the old fixed 640-byte header.
        if name in ("1272-4096x2160-24", "1272-8192x4320-24", "1272-720x486-24"):
            packets = probe(fix)["packets"]
            at = int(packets[0]["pos"])
            rows = (actual["height"]+15)//16
            for label, offset, value, reason in (
                ("wrong-prefix", 0, 0x280 if rows > 68 else 0x284, "prefix or version"),
                ("last-row-outside-sample", 0x170+(rows-1)*4, int(packets[0]["size"]), "line offset"),
                ("wrong-row-count", 0x16c, 0xffffffff, "line index"),
            ):
                mutated = write_mutation(work, fix, f"{name}-{label}", lambda data:
                    struct.pack_into(">I", data, at + offset, value))
                cli(binary, "inspect", mutated, refuses=reason)
        if name in ("1271-1920x1080-24-12bit", "1270-1920x1080-24-12bit"):
            for label, code in (("10-bit", 2), ("8-bit", 1)):
                bad = write_mutation(work, fix, f"{name}-mislabeled-{label}", lambda data:
                    struct.pack_into(">I", data, entry_fields(data)[b"ADHR"]+12, code))
                cli(binary, "inspect", bad, refuses="ADHR depth disagrees")
            shallow = work / f"{name}-shallow-fix.mov"
            encode(shallow, (cid, mode[1], 10, 0), rate, 1, True, raster=raster, **options)
            cli(binary, "plan", master, shallow, 1, 2, 0, refuses="depth")
        if name == "1256-1920x1080-24":
            bad = write_mutation(work, fix, "hd444-volume", lambda data:
                struct.pack_into(">B", data, int(probe(fix)["packets"][0]["pos"])+0x2c, 0xc3))
            cli(binary, "inspect", bad, refuses="colour volume")
            bad = write_mutation(work, fix, "hd444-version", lambda data:
                struct.pack_into(">B", data, int(probe(fix)["packets"][0]["pos"])+4, 1))
            cli(binary, "inspect", bad, refuses="prefix or version")
            bad = write_mutation(work, fix, "hd444-12bit", lambda data:
                struct.pack_into(">B", data, int(probe(fix)["packets"][0]["pos"])+0x21, 0x78))
            cli(binary, "inspect", bad, refuses="bit depth")
        if name == "1270-1920x1080-24":
            invalid = write_mutation(work, fix, "rgb-video-range", lambda data:
                struct.pack_into(">I", data, entry_fields(data)[b"ACLR"]+8, 1))
            cli(binary, "inspect", invalid, refuses="RGB requires full range")
        if name == "1243-1920x1080-25":
            positive = write_mutation(work, fix, "top-coded-top-displayed", lambda data:
                add_field(data, b"fiel", bytes([2, 1])))
            positive_master = write_mutation(work, master, "top-coded-top-displayed-master", lambda data:
                add_field(data, b"fiel", bytes([2, 1])))
            apply_and_check(binary, work, "explicit-top-field-order", positive_master, positive, 1, 2, 0)
            invalid = write_mutation(work, fix, "top-coded-bottom-displayed", lambda data:
                add_field(data, b"fiel", bytes([2, 9])))
            cli(binary, "inspect", invalid, refuses="top-coded, top-displayed")
            packet = probe(fix)["packets"][0]
            field_size = int(packet["size"])//2
            second = int(packet["pos"])+field_size
            for label, offset, value, reason in (
                ("second-field-cid", 0x28, 1242, "field compression ID"),
                ("second-field-marker", field_size-4, 0, "end marker"),
            ):
                mutated = write_mutation(work, fix, label, lambda data:
                    struct.pack_into(">I", data, second+offset, value))
                cli(binary, "inspect", mutated, refuses=reason)
        # Keep the full matrix to a few gigabytes of scratch space.
        for path in work.glob(f"{name}-*.mov"):
            path.unlink()


def hqx12_roundtrip(binary, work, source):
    # FATE's original fixture has 12-bit essence, a 10-bit ADHR and a rowb box.
    assert file_hash(source) == "8126766c535b24b49c0502757f9f19c862a19534217889be1feba3c65317d84f"
    info = probe(source)
    packet, = info["packets"]
    assert info["streams"][0]["pix_fmt"] == "yuv422p12le"
    start, size = int(packet["pos"]), int(packet["size"])
    unit = source.read_bytes()[start:start+size]
    assert unit[0x21] == 0x78

    master_raw, fix_raw = work / "hqx12-master.dnxhd", work / "hqx12-fix.dnxhd"
    master_raw.write_bytes(unit * 3)
    # Change a legal first macroblock quantizer bit in each row. The original
    # 12-bit syntax and coefficients stay intact. Require a different decoded
    # frame to exercise the native-plane oracle on this one-frame public seed.
    fix_unit = bytearray(unit)
    for row in range(68):
        pos, = struct.unpack_from(">I", unit, 0x170+4*row)
        fix_unit[0x280+pos+1] ^= 0x20
    fix_raw.write_bytes(fix_unit)

    master, fix = work / "hqx12-master.mov", work / "hqx12-fix.mov"
    for raw, mov in ((master_raw, master), (fix_raw, fix)):
        call("ffmpeg", "-n", "-nostdin", "-v", "error", "-xerror", "-f", "dnxhd", "-framerate", "24",
             "-i", raw, "-map", "0:v:0", "-c:v", "copy", "-tag:v", "AVdh", "-color_range", "tv",
             "-movie_timescale", 24, "-use_editlist", 0, "-write_tmcd", 0, mov)
        actual = probe(mov)["streams"][0]
        assert actual["pix_fmt"] == "yuv422p12le", actual
    assert native_hashes(master)[0] == native_hashes(source)[0]
    assert native_hashes(fix)[0] != native_hashes(master)[0]
    apply_and_check(binary, work, "hqx12", master, fix, 1, 2, 0)
    bad = write_mutation(work, fix, "mislabeled-hqx12", lambda data:
        struct.pack_into(">I", data, entry_fields(data)[b"ADHR"]+12, 2))
    cli(binary, "inspect", bad, refuses="ADHR depth disagrees")


def resolve_roundtrip(binary, work, fixtures):
    """Repair retained Resolve exports whose 12-bit label covers 8-bit pictures."""
    for name, cid in (("dnxhr-hq", 1272), ("dnxhr-sq", 1273)):
        source = fixtures / name / "input.mov"
        before = file_hash(source)
        inspected = json.loads(cli(binary, "--json", "inspect", source))["result"]["picture"]
        assert (inspected["cid"], inspected["bit_depth"], inspected["container_bit_depth"]) == (cid, 8, 12), inspected
        note = b"The MOV labels the picture 12-bit. Its pictures are 8-bit."
        assert note in cli(binary, "describe", source)
        # Two genuine Resolve files stand in for a master and donor. Different source
        # frames make the replacement visible, including at the head and tail.
        donor = work / f"{name}-donor.mov"
        shutil.copyfile(source, donor)
        for label, first, end, patch in (("middle", 10, 14, 30), ("head", 0, 2, 40), ("tail", 53, 56, 5)):
            _, output = apply_and_check(binary, work, f"resolve-{name}-{label}", source, donor, first, end, patch)
            after = json.loads(cli(binary, "--json", "inspect", output))["result"]["picture"]
            assert after == inspected, after
        preview = cli(binary, "-i", source, "-patch", donor, "--in", "10", "--dur", "3f", "--source-in", "head+30f",
                      "--dry-run", work / "resolve-preview.mov")
        assert note in preview, preview

        # Correctly labeled 8-bit media has a different sample entry.
        plain = work / f"{name}-plain-fix.mov"
        encode(plain, (cid, name.replace("dnxhr-", "dnxhr_"), 8, 0), "24", 1, True)
        cli(binary, "plan", source, plain, 10, 11, 0, refuses="Your fix: no color tag")
        tagged = work / f"{name}-tagged-fix.mov"
        shutil.copyfile(plain, tagged)
        label_pictures(tagged, fields=[(b"colr", b"nclc" + struct.pack(">HHH", 1, 1, 1))])
        cli(binary, "plan", source, tagged, 10, 11, 0, refuses="Your master: ")

        packets = probe(source, stored=True)["packets"]
        def compressor(text):
            return lambda data: data.__setitem__(slice(entry(data)+50, entry(data)+82), bytes([len(text)])+text.ljust(31, b"\0"))
        late = int(packets[-1]["pos"])
        for label, fun, reason in (
            ("other-name", compressor(b"Avid DNxHR LB 12-bit"), "ADHR depth disagrees"),
            ("no-name", compressor(b""), "ADHR depth disagrees"),
            ("adhr-10", lambda data: struct.pack_into(">I", data, entry_fields(data)[b"ADHR"]+12, 2), "ADHR depth disagrees"),
            ("adhr-8", lambda data: struct.pack_into(">I", data, entry_fields(data)[b"ADHR"]+12, 1), "compressor name bit depth"),
            ("late-12-bit-unit", lambda data: struct.pack_into(">B", data, late+0x21, 0x78), "bit depth"),
            ("late-10-bit-unit", lambda data: struct.pack_into(">B", data, late+0x21, 0x58), "bit depth"),
        ):
            bad = write_mutation(work, source, f"{name}-{label}", fun)
            cli(binary, "inspect", bad, refuses=reason)
            bad.unlink()
        assert file_hash(source) == before
        print("PASS Resolve 8-bit pictures under a 12-bit label", name, flush=True)


def genuine_hqx12(binary, work, source):
    """Repair FATE's QuickTime-authored file as delivered: 12-bit pictures, a 10-bit label, rowb,
    sdtp, a poster flag and self-contained alias references."""
    assert file_hash(source) == "8126766c535b24b49c0502757f9f19c862a19534217889be1feba3c65317d84f"
    picture = json.loads(cli(binary, "--json", "inspect", source))["result"]["picture"]
    assert (picture["cid"], picture["bit_depth"], picture["container_bit_depth"]) == (1271, 12, 10), picture
    assert b"The MOV labels the picture 10-bit. Its pictures are 12-bit." in cli(binary, "describe", source)
    unit = int(probe(source)["packets"][0]["pos"])
    def requantize(data):
        for row in range(68):
            data[unit+0x280+struct.unpack_from(">I", data, unit+0x170+4*row)[0]+1] ^= 0x20
    fix = write_mutation(work, source, "genuine-hqx12-fix", requantize)
    _, output = apply_and_check(binary, work, "genuine-hqx12", source, fix, 0, 1, 0)
    assert json.loads(cli(binary, "--json", "inspect", output))["result"]["picture"] == picture
    def table(name):
        return lambda data: child(data, video_chain(data)[-2], name)[2]
    def reference(data):
        return child(data, child(data, video_chain(data)[-3], b"dinf"), b"dref")[2]
    def clock_entry(data):
        return data.rfind(b"tmcd")-4
    def clock_value(data):
        return struct.unpack_from(">I", data, data.rfind(b"stco")+12)[0]
    for label, mutate, reason in (
        ("counter-flag", lambda data: struct.pack_into(">I", data, clock_entry(data)+20, 8), "timecode description"),
        ("short-entry-padding", lambda data: struct.pack_into(">B", data, clock_entry(data)+33, 1), "timecode description"),
        ("negative-start", lambda data: struct.pack_into(">I", data, clock_value(data), 0xffffffff), "midnight"),
        ("10-bit-unit", lambda data: struct.pack_into(">B", data, unit+0x21, 0x58), None),
        ("8-bit-label", lambda data: struct.pack_into(">I", data, entry_fields(data)[b"ADHR"]+12, 1), "ADHR depth disagrees"),
        ("other-name", lambda data: data.__setitem__(entry(data)+51, ord("X")), "ADHR depth disagrees"),
        ("zero-rowb", lambda data: struct.pack_into(">I", data, entry_fields(data)[b"rowb"], 0), "rowb extension"),
        ("dependent-sample", lambda data: struct.pack_into(">B", data, table(b"sdtp")(data)+4, 0x10), "dependency table"),
        ("external-alias", lambda data: struct.pack_into(">I", data, reference(data)+16, 0), "data reference"),
    ):
        bad = write_mutation(work, source, f"genuine-hqx12-{label}", mutate)
        if label == "10-bit-unit":
            # Both labels then say 10-bit, so this is consistent media. It still can't join a 12-bit master.
            assert json.loads(cli(binary, "--json", "inspect", bad))["result"]["picture"]["bit_depth"] == 10
            cli(binary, "plan", source, bad, 0, 1, 0, refuses="depth")
        else:
            cli(binary, "inspect", bad, refuses=reason)
    print("PASS genuine 12-bit HQX as delivered", flush=True)


def resolve_720p100(binary, work, source, name):
    before = file_hash(source)
    picture = json.loads(cli(binary, "--json", "inspect", source))["result"]["picture"]
    assert (picture["cid"], picture["width"], picture["height"], picture["bit_depth"]) == (1258, 960, 720, 8), picture
    assert (picture["pixel_aspect_numerator"], picture["pixel_aspect_denominator"]) == (4, 3), picture
    packets = probe(source, stored=True)["packets"]
    first = next(i for i, packet in enumerate(packets) if packet["data_hash"] != packets[1]["data_hash"])
    fix = work / f"{name}-fix.mov"
    shutil.copyfile(source, fix)
    plan, output = apply_and_check(binary, work, name, source, fix, 1, 2, first)

    def apertures(data):
        return child(data, video_chain(data)[1], b"tapt")

    def track_dimensions(data):
        return child(data, video_chain(data)[1], b"tkhd")[3] - 8

    original, repaired = source.read_bytes(), output.read_bytes()
    old_aperture, new_aperture = apertures(original), apertures(repaired)
    assert original[old_aperture[1]:old_aperture[3]] == repaired[new_aperture[1]:new_aperture[3]]
    old_dims, new_dims = track_dimensions(original), track_dimensions(repaired)
    assert original[old_dims:old_dims + 8] == repaired[new_dims:new_dims + 8]
    streams = [probe(path)["streams"][0] for path in (source, output)]
    for key in ("width", "height", "sample_aspect_ratio", "display_aspect_ratio"):
        assert streams[0][key] == streams[1][key], (key, streams)

    fields = entry_fields(original)
    for label, offset, fmt, value, reason in (
        ("sample-entry", entry(original) + 32, ">H", 1279, "720p 100 sample entry"),
        ("ares", fields[b"ARES"] + 12, ">I", 1707, "ARES version, raster, fields"),
        ("pasp-h", fields[b"pasp"], ">I", 1, "720p 100 pixel aspect"),
        ("pasp-v", fields[b"pasp"] + 4, ">I", 4, "720p 100 pixel aspect"),
        ("tkhd", old_dims, ">I", 1281 << 16, "720p 100 track size"),
        ("clean-aperture", child(original, old_aperture, b"clef")[2] + 4, ">I", 1706 << 16, "720p 100 track apertures"),
        ("production-aperture", child(original, old_aperture, b"prof")[2] + 4, ">I", 1706 << 16, "720p 100 track apertures"),
        ("encoded-aperture", child(original, old_aperture, b"enof")[2] + 4, ">I", 1281 << 16, "720p 100 track apertures"),
        ("coding-unit", int(packets[1]["pos"]) + 0x1a, ">H", 1280, "720p 100 coding-unit raster"),
    ):
        bad = write_mutation(work, source, f"{name}-{label}",
                             lambda data: struct.pack_into(fmt, data, offset, value))
        cli(binary, "inspect", bad, refuses=reason)
        cli(binary, "plan", source, bad, 1, 2, first, refuses=reason)
        print("PASS refused changed", label, flush=True)

    packet = probe(output, stored=True)["packets"][1]
    position, size = int(packet["pos"]), int(packet["size"])
    old_position = int(packets[1]["pos"])
    wrong = write_mutation(work, output, f"{name}-wrong",
                           lambda data: data.__setitem__(slice(position, position + size),
                                                        original[old_position:old_position + size]))
    wrong_label = write_mutation(work, output, f"{name}-wrong-label",
                                 lambda data: struct.pack_into(">I", data, track_dimensions(data), 1281 << 16))
    for flags in ([], ["--full-decode"]):
        cli(binary, "verify", *flags, plan, wrong, refuses="compressed DNx bytes differ")
        cli(binary, "verify", *flags, plan, wrong_label, refuses="720p 100 track size")
    assert file_hash(source) == file_hash(fix) == before
    print("PASS 720p 100 track labels and output tamper checks", flush=True)


def resolve_exports(binary, work, exports, part=(0, 1)):
    """Repair every retained Resolve export as delivered, with another of its own frames as the fix."""
    labels = {1270: 12, 1271: 12, 1272: 12, 1273: 12, 1274: 12}
    count = 0
    for source in sorted(exports.rglob("DNx*.mov"))[part[0]::part[1]]:
        name = f"{source.parent.name}-{source.stem}"
        if "DNxHD720p100" in source.name:
            resolve_720p100(binary, work, source, name)
            count += 1
            continue
        if any(word in source.name for word in ("DNxHD1080p100", "DNxHD1080i100", "DNxHDTR")):
            cli(binary, "inspect", source, refuses="narrower picture")
            print("PASS thin-raster refusal", name, flush=True)
            continue
        before = file_hash(source)
        picture = json.loads(cli(binary, "--json", "inspect", source))["result"]["picture"]
        expected = labels.get(picture["cid"], picture["bit_depth"])
        assert picture.get("container_bit_depth", picture["bit_depth"]) == expected, picture
        if "1080i" in source.name:
            assert picture["scan"] == "Top field first", picture
        pictures = display_hashes(source)
        # Pick two different pictures, since a high-rate export can repeat frames.
        first = next(at for at in reversed(range(len(pictures)-1))
                     if pictures[at] != pictures[1] and pictures[at+1] != pictures[2])
        fix = work / f"{name}-fix.mov"
        shutil.copyfile(source, fix)
        plan, output = apply_and_check(binary, work, name, source, fix, 1, 3, first)
        assert json.loads(cli(binary, "--json", "inspect", output))["result"]["picture"] == picture
        packets = probe(output, stored=True)["packets"]
        def swap(data):
            other = next(packet for packet in packets if packet["data_hash"] != packets[1]["data_hash"])
            a, b, size = int(packets[1]["pos"]), int(other["pos"]), int(packets[1]["size"])
            data[a:a+size] = data[b:b+size]
        wrong = write_mutation(work, output, f"{name}-wrong", swap)
        for flags in ([], ["--full-decode"]):
            cli(binary, "verify", *flags, plan, wrong, refuses="compressed DNx bytes differ")
        assert file_hash(source) == before
        for path in work.glob(f"{name}*"):
            path.unlink()
        count += 1
    assert count, "no Resolve exports found"
    print("PASS", count, "Resolve exports as delivered", flush=True)


def label_pictures(path, volume=0, adhr=None, fields=()):
    """Set the VC-3 colour volume in every coding unit, repeat it in ADHR and add sample-entry fields."""
    packets = probe(path, stored=True)["packets"]
    data = bytearray(path.read_bytes())
    for packet in packets:
        data[int(packet["pos"])+0x2c] |= volume << 1
    struct.pack_into(">H", data, entry_fields(data)[b"ADHR"]+18, volume if adhr is None else adhr)
    for kind, payload in fields:
        add_field(data, kind, payload)
    path.write_bytes(data)


def delivery_matrix(binary, work, part):
    modes = {
        "LB": ((1274, "dnxhr_lb", 8, 0), {}), "SQ": ((1273, "dnxhr_sq", 8, 0), {}),
        "HQ": ((1272, "dnxhr_hq", 8, 0), {}), "HQX": ((1271, "dnxhr_hqx", 10, 0), {}),
        "HQX12": ((1271, "dnxhr_hqx", 12, 0), {}), "RGB": ((1270, "dnxhr_444", 10, 0), {"pixel": "gbrp10le"}),
        "444": ((1270, "dnxhr_444", 10, 0), {"pixel": "yuv444p10le"}),
        "444-12": ((1270, "dnxhr_444", 12, 0), {"pixel": "yuv444p10le"}),
    }
    rasters = ("2048x858", "1998x1080", "4096x1716", "3996x2160", "3840x1600", "1080x1920", "2160x3840", "1080x1080",
               "1440x1080", "1920x800", "2048x1152", "2048x1556", "1828x1332", "2880x1620", "3200x1800", "3424x2202",
               "5120x2880", "6144x3456", "960x540", "4096x3112", "1920x1200", "8192x4096", "720x540", "1920x839",
               "256x120", "4320x7680")
    names = list(modes)
    cases = []
    for index, raster in enumerate(rasters):
        for step in (0, 3):
            cases.append((raster, names[(index+step) % len(names)], "24", {}))
    for index, rate in enumerate(("15", "72", "100", "120000/1001", "120")):
        cases += [(raster, names[(index*2+step) % len(names)], rate, {})
                  for step, raster in enumerate(("1920x1080", "3840x2160"))]
    cases += [("1920x1080", kind, "24", {}) for kind in ("444", "444-12")]
    for raster, sar in (("720x576", "16/15"), ("720x576", "64/45"), ("720x486", "9/10"), ("720x480", "32/27"),
                        ("1440x1080", "4/3"), ("1828x1332", "2/1")):
        cases += [(raster, kind, "25", {"sar": sar}) for kind in ("HQ", "HQX")]
    hdr = [(b"mdcv", bytes(range(1, 25))), (b"clli", struct.pack(">HH", 1000, 400))]
    pq, hlg, gamma = ((b"colr", b"nclc" + struct.pack(">HHH", 9, transfer, 9)) for transfer in (16, 18, 2))
    p3 = (b"colr", b"nclc" + struct.pack(">HHH", 12, 17, 1))
    for kind, color in (("HQ", dict(volume=1, fields=[pq])), ("HQX", dict(volume=1, fields=[pq]+hdr)),
                        ("HQX12", dict(volume=1, fields=[hlg])), ("444", dict(volume=1, fields=[pq]+hdr)),
                        ("444-12", dict(volume=1, fields=[hlg])), ("SQ", dict(fields=[p3], adhr=3)),
                        ("HQX", dict(volume=1, fields=[(b"gama", struct.pack(">I", 0x26666)), gamma]))):
        cases.append(("1920x1080", kind, "24", {"color": color}))

    for index, (raster, kind, rate, extra) in list(enumerate(cases))[part[0]::part[1]]:
        (cid, profile, depth, _), options = modes[kind]
        name = f"delivery-{index}-{kind}-{raster}-{rate.replace('/', '_')}"
        master, fix = work / f"{name}-master.mov", work / f"{name}-fix.mov"
        color = extra.get("color")
        for path, count, donor in ((master, 4, False), (fix, 2, True)):
            encode(path, (cid, profile, min(depth, 10), 0), rate, count, donor, raster=raster,
                   sar=extra.get("sar", "1"), **options)
            if depth == 12:
                deepen(path)
            if color:
                label_pictures(path, **color)
        picture = json.loads(cli(binary, "--json", "inspect", master))["result"]["picture"]
        assert (picture["cid"], picture["bit_depth"]) == (cid, depth), picture
        assert f"{picture['width']}x{picture['height']}" == raster, picture
        assert Fraction(picture["rate_numerator"], picture["rate_denominator"]) == Fraction(rate), picture
        if "sar" in extra:
            assert Fraction(picture["pixel_aspect_numerator"], picture["pixel_aspect_denominator"]) == Fraction(extra["sar"])
        _, output = apply_and_check(binary, work, name, master, fix, 1, 3, 0)
        if "sar" in extra:
            square = work / f"{name}-square.mov"
            encode(square, (cid, profile, depth, 0), rate, 1, True, raster=raster, **options)
            cli(binary, "plan", master, square, 1, 2, 0, refuses="Your master: ")
            width = int(raster.split("x")[0])
            def display(value):
                def change(data):
                    struct.pack_into(">I", data, child(data, video_chain(data)[1], b"tkhd")[3]-8, value)
                return change
            # FFmpeg writes the coded width. The scaled width is valid too, but master and fix must agree.
            scaled = round(width*Fraction(extra["sar"]))
            other = write_mutation(work, fix, f"{name}-scaled-width", display(scaled << 16))
            cli(binary, "inspect", other)
            cli(binary, "plan", master, other, 1, 2, 0, refuses="Match the master's pixel aspect ratio")
            wrong = write_mutation(work, fix, f"{name}-wrong-width", display((scaled+3) << 16))
            cli(binary, "inspect", wrong, refuses="display raster")
        if color:
            data = output.read_bytes()
            for box_kind, payload in color["fields"]:
                at = entry_fields(data)[box_kind]
                assert data[at:at+len(payload)] == payload, box_kind
            packets = probe(fix, stored=True)["packets"]
            mutations = [
                ("other-label", lambda data: struct.pack_into(">H", data, entry_fields(data)[b"colr"]+6, 1), None),
                ("no-matrix", lambda data: struct.pack_into(">H", data, entry_fields(data)[b"colr"]+8, 5), "colour volume"),
                ("adhr-volume", lambda data: struct.pack_into(">H", data, entry_fields(data)[b"ADHR"]+18, 2), "colour volume"),
                ("late-volume", lambda data: data.__setitem__(int(packets[-1]["pos"])+0x2c, data[int(packets[-1]["pos"])+0x2c] ^ 2),
                 "colour volume"),
            ]
            for box_kind, payload in color["fields"]:
                if box_kind in (b"mdcv", b"clli", b"gama"):
                    mutations.append((f"other-{box_kind.decode()}", lambda data, box_kind=box_kind:
                        struct.pack_into(">B", data, entry_fields(data)[box_kind]+1, 77), None))
            for label, mutate, reason in mutations:
                bad = write_mutation(work, fix, f"{name}-{label}", mutate)
                if reason:
                    cli(binary, "inspect", bad, refuses=reason)
                else:
                    cli(binary, "plan", master, bad, 1, 2, 0, refuses="Your master: ")
        for path in work.glob(f"{name}*"):
            path.unlink()
    if not part[0]:
        for label, mode, options, field, reason in (
            ("hd-wide-pixels", (1251, "220M", 8, 0), {"raster": "1280x720"}, (b"pasp", struct.pack(">II", 4, 3)),
             "DNxHD pixel aspect"),
            ("rgb-color-tag", modes["RGB"][0], {"pixel": "gbrp10le"}, p3, "no colr override"),
        ):
            path = work / f"delivery-{label}.mov"
            encode(path, mode, "50", 1, **options)
            data = bytearray(path.read_bytes())
            present = entry_fields(data).get(field[0])
            if present:
                data[present:present+len(field[1])] = field[1]
            else:
                add_field(data, *field)
            path.write_bytes(data)
            cli(binary, "inspect", path, refuses=reason)
    unlabeled = work / f"delivery-{part[0]}-unlabeled.mov"
    encode(unlabeled, modes["HQX"][0], "24", 1)
    label_pictures(unlabeled, volume=1)
    cli(binary, "inspect", unlabeled, refuses="colour volume")
    print("PASS delivery rasters, rates, pixel aspects and color labels", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--resolve-fixtures", type=Path)
    parser.add_argument("--hqx12-fate", type=Path, help="Run the standalone genuine 12-bit HQX round trip")
    parser.add_argument("--guard-only", action="store_true")
    parser.add_argument("--expanded-only", action="store_true")
    parser.add_argument("--edge-rasters-only", action="store_true")
    parser.add_argument("--part", default="0/1", help="Run part I of N of the raster matrix, such as 0/3")
    parser.add_argument("--skip-expanded", action="store_true", help="Leave the raster matrix to separate parts")
    parser.add_argument("--audio-only", action="store_true", help="Run only the PCM fixes on DNx masters")
    parser.add_argument("--color-models-only", action="store_true", help="Run only the RGB and YCbCr 4:4:4 mismatches")
    parser.add_argument("--resolve-only", action="store_true", help="Run only the retained Resolve round trips")
    parser.add_argument("--fate-refusals", type=Path, help="Directory of FFmpeg FATE dnxhd samples that must be refused")
    parser.add_argument("--resolve-exports", type=Path, help="Directory of Resolve DNx exports to repair as delivered")
    parser.add_argument("--delivery-only", action="store_true", help="Run delivery rasters, high rates, pixel aspects and color labels")
    parser.add_argument("--agent", action="store_true", help="Exercise POSIX terminal approval with Python 3.11 or newer")
    args = parser.parse_args()
    binary, work = args.binary.resolve(), args.work.resolve()
    part = tuple(map(int, args.part.split("/")))
    assert len(part) == 2 and 0 <= part[0] < part[1], args.part
    assert part == (0, 1) or args.expanded_only or args.edge_rasters_only or args.delivery_only \
        or args.resolve_exports, "--part needs a matrix or --resolve-exports option"
    work.mkdir()
    hq = MODES[6]
    if args.hqx12_fate:
        hqx12_roundtrip(binary, work, args.hqx12_fate.resolve())
        return
    if args.expanded_only or args.edge_rasters_only:
        expanded_matrix(binary, work, args.edge_rasters_only, part)
        return

    if args.audio_only:
        audio_roundtrip(binary, work)
        pcm_rounding(binary, work)
        dependency_table(binary, work)
        return
    if args.color_models_only:
        color_models(binary, work)
        return
    if args.resolve_only:
        resolve_roundtrip(binary, work, args.resolve_fixtures.resolve())
        return
    if args.fate_refusals:
        genuine_hqx12(binary, work, args.fate_refusals.resolve() / "dnxhr_cid1271_12bit.mov")
        for name, reason in (("dnxhd100_cid1260.mov", "narrower picture"),
                             ("dnxhr444_cid1270.mov", "Missing or invalid DNx ACLR")):
            cli(binary, "inspect", args.fate_refusals.resolve() / name, refuses=reason)
            print("PASS FATE refusal", name, flush=True)
        return

    if args.resolve_exports:
        resolve_exports(binary, work, args.resolve_exports.resolve(), part)
        return
    if args.delivery_only:
        delivery_matrix(binary, work, part)
        return

    if args.guard_only:
        master = work / "guard-source.mov"
        encode(master, hq, "24", 2)
        mutation_tests(binary, work, master, None, None, None, True)
        return

    color_models(binary, work)
    for mode in MODES:
        for rate in RATES:
            cid, profile, _, size = mode
            if cid < 1270:
                bitrates = {1253: ("36M", "36M", "36M", "45M"), 1237: ("115M", "115M", "120M", "145M"),
                            1238: ("175M", "175M", "185M", "220M"), 1235: ("175M", "175M", "185M", "175M")}
                profile = bitrates[cid][RATES.index(rate)]
            name = f"{cid}-{rate.replace('/', '_')}"
            master, fix = work / f"{name}-master.mov", work / f"{name}-fix.mov"
            encode(master, (cid, profile, mode[2], size), rate, 4)
            encode(fix, (cid, profile, mode[2], size), rate, 1, True)
            inspected = json.loads(cli(binary, "--json", "inspect", master))["result"]
            assert "picture_repair_support" not in inspected, inspected
            picture = inspected["picture"]
            assert (picture["cid"], picture["sample_bytes"]) == (cid, size), picture
            apply_and_check(binary, work, name, master, fix, 1, 2, 0)
            if cid == 1272 and rate == "24":
                hq_master, hq_fix = master, fix
            if cid == 1271 and rate == "24":
                same_size_fix = fix

    cli(binary, "describe", hq_master, "--expect-codec", "DNxHR HQ")
    cli(binary, "describe", hq_master, "--expect-codec", "DNxHR HQX", refuses="The movie uses DNxHR HQ")
    cli(binary, "plan", hq_master, same_size_fix, 1, 2, 0, refuses="Set the codec to DNxHR HQ")
    mismatch = json.loads(call(binary, "--verbose", "--json", "check-donor", hq_master, same_size_fix,
                               refuses="Set the codec to DNxHR HQ"))["result"]
    assert mismatch["reason_code"] == "picture_bitstream_mismatch"
    cli(binary, "plan", hq_master, work / "1272-25-fix.mov", 1, 2, 0, refuses="Set the frame rate to")

    # Exercise explicit full-range nclx and an exact mismatch against video range.
    def full_range(data):
        struct.pack_into(">I", data, entry_fields(data)[b"ACLR"]+8, 2)
        add_field(data, b"colr", b"nclx" + struct.pack(">HHHB", 1, 1, 1, 128))

    alternate_clock = work / "equal-period-different-timescale.mov"
    encode(alternate_clock, hq, "24", 1, True, False, None, "-video_track_timescale", "48000")
    assert probe(alternate_clock)["streams"][0]["time_base"] != probe(hq_master)["streams"][0]["time_base"]
    apply_and_check(binary, work, "rational-period-equality", hq_master, alternate_clock, 1, 2, 0)

    full_master = write_mutation(work, hq_master, "full-range-master", full_range)
    full_fix = write_mutation(work, hq_fix, "full-range-fix", full_range)
    apply_and_check(binary, work, "full-range-nclx", full_master, full_fix, 1, 2, 0)
    cli(binary, "plan", hq_master, full_fix, 1, 2, 0, refuses="Turn off color tags")

    # Matching but malformed master/donor metadata must still fail on ingest.
    hd_master, hd_fix = work / "1238-24-master.mov", work / "1238-24-fix.mov"
    for name, atom, offset, value, reason in [
        ("scan", b"APRG", 8, 2, "APRG"), ("version", b"APRG", 4, 0, "APRG"),
        ("width", b"ARES", 12, 1918, "ARES"), ("height", b"ARES", 16, 540, "ARES"),
        ("fields", b"ARES", 20, 2, "ARES"), ("format", b"ARES", 28, 4, "ARES"),
        ("reserved", b"ARES", 32, 1, "ARES"), ("cid", b"ARES", 8, 1235, "compression ID"),
    ]:
        def mutate(data):
            struct.pack_into(">I", data, entry_fields(data)[atom]+offset, value)
        changed_master = write_mutation(work, hd_master, f"hd-master-{name}", mutate)
        changed_fix = write_mutation(work, hd_fix, f"hd-fix-{name}", mutate)
        cli(binary, "plan", changed_master, changed_fix, 1, 2, 0, refuses=reason)
    print("PASS DNxHD description checks plus same-size CID and exact-rate mismatches", flush=True)

    unsupported_rate = work / "unsupported-rate.mov"
    encode(unsupported_rate, hq, "90", 1)
    cli(binary, "inspect", unsupported_rate, refuses="Unsupported DNx frame rate")
    hd_source, hd_raw, hd_fast = (work / name for name in ("hd-24.mov", "hd-24.dnxhd", "unsupported-dnxhd-48.mov"))
    encode(hd_source, (1238, "175M", 8, 0), "24", 2)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-i", hd_source, "-c:v", "copy", "-f", "dnxhd", hd_raw)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "dnxhd", "-framerate", 48, "-i", hd_raw, "-c:v", "copy",
         "-tag:v", "AVdn", "-color_range", "tv", "-movie_timescale", 48, "-use_editlist", 0, hd_fast)
    cli(binary, "inspect", hd_fast, refuses="Unsupported DNx frame rate")
    for cid, raster, bitrate, rate, flags in (
        (1258, "960x720", "42M", "24", ()), (1259, "1440x1080", "84M", "25", ()),
        (1244, "1440x1080", "120M", "25", ("-flags", "+ildct")),
    ):
        thin = work / f"unsupported-thin-{cid}.mov"
        encode(thin, (cid, bitrate, 8, 0), rate, 2, False, False, None, *flags, raster=raster)
        packet = probe(thin, stored=True)["packets"][0]
        stored = struct.unpack_from(">I", thin.read_bytes(), int(packet["pos"])+0x28)[0]
        assert stored == cid or (cid == 1244 and stored == 1260), (cid, stored)
        cli(binary, "inspect", thin, refuses="narrower picture")
    interlaced = work / "unsupported-interlaced.mov"
    encode(interlaced, (1243, "220M", 8, 0), "30000/1001", 2, False, False, None,
           "-vf", "setfield=tff", "-flags", "+ildct")
    second = probe(interlaced)["packets"][0]
    invalid = write_mutation(work, interlaced, "invalid-field-parity", lambda data:
        struct.pack_into(">B", data, int(second["pos"]) + int(second["size"])//2 + 5, 2))
    cli(binary, "inspect", invalid, refuses="scan or field parity")
    invalid = write_mutation(work, interlaced, "generic-progressive-label", lambda data:
        struct.pack_into(">I", data, entry_fields(data)[b"APRG"]+8, 1))
    cli(binary, "inspect", invalid, refuses="ARES version, raster, fields")
    def entry_raster(width, height):
        return lambda data: struct.pack_into(">HH", data, entry(data)+32, width, height)
    for width, height, reason in ((1919, 1080, "Unsupported DNx picture size"), (8192, 8192, "Unsupported DNx picture size"),
                                  (240, 1080, "Unsupported DNx picture size"), (1918, 1080, "display raster")):
        invalid = write_mutation(work, hq_fix, f"entry-{width}x{height}", entry_raster(width, height))
        cli(binary, "inspect", invalid, refuses=reason)
    print("PASS unsupported rates, thin, odd and oversized rasters and inconsistent field signaling", flush=True)

    long_master = work / "long-2997-df-master.mov"
    donor = work / "multi-frame-donor.mov"
    rate, clock = "30000/1001", "01:00:59;28"
    encode(long_master, hq, rate, 246, False, True, clock)
    encode(donor, hq, rate, 5, True)
    before = {path: file_hash(path) for path in (long_master, donor)}
    p, output = apply_and_check(binary, work, "offset-drop-clock", long_master, donor, 2, 5, 1)
    for track in ("a:0", "a:1", "d:0"):
        source, actual = probe(long_master, track), probe(output, track)
        for key in ("codec_tag_string", "time_base", "duration_ts"):
            assert source["streams"][0][key] == actual["streams"][0][key]
        assert [(p["pts"], p["duration"], p["data_hash"]) for p in source["packets"]] == [
            (p["pts"], p["duration"], p["data_hash"]) for p in actual["packets"]]
    assert {path: file_hash(path) for path in before} == before
    cli(binary, "apply", p, output, refuses="already exists")
    edited_plan = work / "edited-identity-policy.json"
    edited_plan.write_bytes(p.read_bytes().replace(b"preserve_master", b"new_identity"))
    stale_target = work / "must-not-publish-edited-plan.mov"
    cli(binary, "apply", edited_plan, stale_target, refuses="stale, edited or noncanonical plan")
    assert not stale_target.exists()
    # The editor preview must retain both the resolved range and the DNx write policy.
    marked = ("-i", long_master, "-patch", donor, "--in", "df:1010002", "--dur", "3f",
              "--source-in", "head+1f")
    marked_output = work / "marked-dnx.mov"
    preview = json.loads(cli(binary, "--json", *marked, "--dry-run", marked_output))["result"]
    assert (preview["first_frame"], preview["end_frame_exclusive"], preview["donor_first_frame"]) == (2, 5, 1)
    assert (preview["first_timecode"], preview["last_timecode"]) == ("01:01:00;02", "01:01:00;04")
    assert "Record frame 2 (01:01:00;02) through frame 4 (01:01:00;04)" in preview["resolved_edit"]
    assert "Source frame 1 through frame 3" in preview["resolved_edit"]
    assert preview["picture"]["cid"] == 1272 and preview["identity_policy"] == "preserve_master"
    human = cli(binary, *marked, "--dry-run", marked_output)
    assert b"Record frame 2 (01:01:00;02)" in human and b"Source frame 1 through frame 3" in human
    assert b"DNxHR HQ, 8-bit QuickTime MOV, CID 1272. Preserve master identity." in human
    advice = b"Check the new file in your own editing and QC tools before delivery."
    assert "picture_repair_support" not in preview and preview["picture_repair_advice"] == advice.decode()
    assert advice in human
    for operation in ("inspect", "describe"):
        described = json.loads(call(binary, "--json", operation, long_master))["result"]
        assert "picture_repair_support" not in described and described["picture_repair_advice"] == advice.decode()
        summary = call(binary, operation, long_master)
        assert b"DNxHR HQ in MOV" in summary and advice in summary
    cli(binary, "describe", long_master, "--expect-rate", "29.97DF")
    assert cli(binary, "plan", long_master, donor, "--in", "df:1010002", "--dur", "3f",
               "--source-in", "head+1f") == p.read_bytes()
    cli(binary, "describe", long_master, "--expect-rate", "29.97NDF", refuses="matching linked")
    cli(binary, "describe", long_master, "--expect-rate", "24", refuses="exact picture rate")
    cli(binary, "punch-in", "-i", long_master, "-audio", donor, "-at", "head+1f", marked_output,
        refuses="A DNx MOV is unqualified as a PCM donor")
    assert not marked_output.exists()
    applied = subprocess.run([str(binary), "--json", *map(str, marked), str(marked_output)],
                             capture_output=True, check=True, timeout=240)
    echoes = [json.loads(line) for line in applied.stderr.splitlines()]
    assert [event["summary"] for event in echoes if event["event"] == "resolved_edit"] == [preview["resolved_edit"]]
    assert file_hash(marked_output) == file_hash(output)
    assert {path: file_hash(path) for path in before} == before
    print("PASS DNx editor marks, drop-frame rate and timecode, preview policy and exact output", flush=True)

    direct = work / "direct-dnx.mov"
    cli(binary, "-i", long_master, "-patch", donor, "-at", "01:01:00;02", direct)
    assert display_hashes(direct) == display_hashes(long_master)[:2]+display_hashes(donor)+display_hashes(long_master)[7:]
    batch_out = work / "batch-dnx.mov"
    batch = work / "batch-dnx.json"
    batch.write_text(json.dumps([{"master": str(hq_master), "patch": str(hq_fix), "at": "1",
                                  "output": str(batch_out)}]), encoding="utf-8")
    cli(binary, "batch", "--full-decode", batch)
    assert display_hashes(batch_out) == display_hashes(hq_master)[:1]+display_hashes(hq_fix)+display_hashes(hq_master)[2:]
    apply_and_check(binary, work, "start", hq_master, hq_fix, 0, 1, 0)
    p, output = apply_and_check(binary, work, "tail", hq_master, hq_fix, 3, 4, 0)
    whole = work / "whole-donor.mov"
    encode(whole, hq, "24", 4, True)
    apply_and_check(binary, work, "whole", hq_master, whole, 0, 4, 0)
    mutation_tests(binary, work, hq_master, hq_fix, p, output, False)

    # The trimmed-away master frame must survive unchanged. The trimmed-away donor
    # frame must be checked on input but excluded from the output copy map.
    trim_master_source, trim_fix_source = work / "trim-master-source.mov", work / "trim-fix-source.mov"
    encode(trim_master_source, hq, "24", 4, False, False, None, "-use_editlist", "1")
    encode(trim_fix_source, hq, "24", 3, True, False, None, "-use_editlist", "1")
    trimmed_master = write_mutation(work, trim_master_source, "trimmed-master", lead_trim)
    trimmed_fix = write_mutation(work, trim_fix_source, "trimmed-fix", lead_trim)
    _, trimmed_output = apply_and_check(binary, work, "leading-trim", trimmed_master, trimmed_fix, 0, 2, 0)
    def stored_packets(path):
        return probe(path, stored=True)["packets"]
    stored_master, stored_donor = stored_packets(trimmed_master), stored_packets(trimmed_fix)
    assert [p["data_hash"] for p in stored_packets(trimmed_output)] == [
        p["data_hash"] for p in stored_master[:1]+stored_donor[1:]+stored_master[3:]]
    for role, source in (("master", trimmed_master), ("donor", trimmed_fix)):
        hidden_at = int(stored_packets(source)[0]["pos"])
        hidden = write_mutation(work, source, "hidden-"+role,
                                lambda data: struct.pack_into(">I", data, hidden_at+0x174, 0))
        pair = (hidden, trimmed_fix) if role == "master" else (trimmed_master, hidden)
        cli(binary, "plan", *pair, 0, 1, 0, refuses="line offset")
    print("PASS hidden master and donor mutation guards", flush=True)

    # Corrupt entropy without altering the qualified header or end marker.
    fix_packet = probe(hq_fix, stored=True)["packets"][0]
    def damage_entropy(data):
        start = int(fix_packet["pos"]) + 0x280
        data[start:start+3000] = bytes(3000)
    damaged = write_mutation(work, hq_fix, "bad-entropy", damage_entropy)
    unpublished = work / "must-not-publish.mov"
    for command in (("plan", hq_master, damaged, 1, 2, 0), ("splice", "-i", hq_master, "-patch", damaged, "-at", 1, unpublished)):
        failed = json.loads(call(binary, "--json", *command, refuses="can't decode frame 0 of the fix"))
        assert failed["status"] == 3, failed
        assert not unpublished.exists() and not list(work.glob(".media-patch-stage-*"))
    # The same damage in a master picture is a reason to replace it.
    torn_at = int(probe(hq_master, stored=True)["packets"][1]["pos"]) + 0x280
    def tear(data):
        data[torn_at:torn_at+3000] = bytes(3000)
    torn = write_mutation(work, hq_master, "torn-master", tear)
    cli(binary, "splice", "-i", torn, "-patch", hq_fix, "--in", 1, "--duration", "1f", unpublished)
    unpublished.unlink()
    print("PASS a damaged fix is refused and a damaged master picture can be replaced", flush=True)

    audio_roundtrip(binary, work)
    pcm_rounding(binary, work)
    dependency_table(binary, work)

    if args.agent:
        agent_roundtrip(binary, work, hq_master, hq_fix)

    if not args.skip_expanded:
        expanded_matrix(binary, work)

    if args.resolve_fixtures:
        resolve_roundtrip(binary, work, args.resolve_fixtures)


if __name__ == "__main__":
    main()
