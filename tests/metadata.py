# SPDX-License-Identifier: GPL-3.0-only
"""Exercise metadata and display geometry through plan, apply and verify."""
import contextlib
import io
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import zlib
import wave

from qc_matrix import case, saved
# Replace tests/ on the path. Its platform.py would hide the standard module that the agent needs.
sys.path[0] = str(Path(__file__).resolve().parents[1] / "agent")
from workflow import show_metadata

binary, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:4])
work.mkdir()

def run(*args):
    command = list(map(str, args))
    if args[0] == binary:
        command.insert(1, "--verbose")
    return subprocess.run(command, capture_output=True, timeout=180)

def check(*args):
    result = run(*args)
    assert result.returncode == 0, (args, result.stderr.decode())
    return result.stdout

def atom(kind, payload, extended=False):
    if extended:
        return struct.pack(">I4sQ", 1, kind, 16 + len(payload)) + payload
    return struct.pack(">I4s", 8 + len(payload), kind) + payload

def boxes(data):
    pos = 0
    while pos < len(data):
        length, kind = struct.unpack_from(">I4s", data, pos)
        header = 8
        if length == 1:
            length, = struct.unpack_from(">Q", data, pos + 8)
            header = 16
        assert header <= length <= len(data) - pos, (kind, pos, length)
        end = pos + length
        yield kind, data[pos+header:end], data[pos:end]
        pos = end

def meta_items(items, full=False):
    handler = atom(b"hdlr", bytes(8) + b"mdta" + bytes(13))
    keys = atom(b"keys", struct.pack(">II", 0, len(items)) +
                b"".join(atom(b"mdta", key) for key, _, _ in items))
    ilst = atom(b"ilst", b"".join(atom(struct.pack(">I", index),
                atom(b"data", struct.pack(">II", encoding, 0) + value))
                for index, (_, encoding, value) in enumerate(items, 1)))
    return atom(b"meta", (bytes(4) if full else b"") + handler + keys + ilst)


def meta(key, value, full=False):
    return meta_items([(key, 1, value)], full)

def udta_text(code, text, extended=False):
    return atom(code, struct.pack(">HH", len(text), 0) + text, extended)

def cover():
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind+body))
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", 1, 1, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(bytes([0, 80, 120, 160]))) + chunk(b"IEND", b""))
    handler = atom(b"hdlr", bytes(8) + b"mdir" + bytes(13))
    return atom(b"meta", bytes(4) + handler + atom(b"ilst", atom(
        b"covr", atom(b"data", struct.pack(">II", 14, 0) + png))))

track_path = {b"moov", b"trak", b"mdia", b"minf", b"stbl"}

def decorated(source, target, edits=None, master=False, legacy=False):
    edits = edits or {}
    reel = b"Camera A - reel 195"
    additions = {
        b"colr": None if legacy else b"nclx" + struct.pack(">3HB", 9, 16, 9, 0),
        b"pasp": struct.pack(">II", 4, 3),
        b"clap": struct.pack(">8I", 1888, 1, 1062, 1, 0, 1, 0, 1),
        b"mdcv": struct.pack(">8H2I", 8500, 39850, 6550, 2300, 35400, 14600,
                             15635, 16450, 10000000, 50),
        b"clli": struct.pack(">2H", 1000, 400),
    }
    if legacy:
        additions[b"gama"] = struct.pack(">I", round(2.2 * 65536))
    additions.update({key: val for key, val in edits.items() if key in additions or key == b"dvvC"})
    aperture = atom(b"tapt", b"".join(atom(tag, struct.pack(">III", 0, *dims))
                  for tag, dims in [(b"clef", (int(1888 * 4 / 3 * 65536), 1062 << 16)),
                                    (b"prof", (2560 << 16, 1080 << 16)),
                                    (b"enof", (1920 << 16, 1080 << 16))]))

    def rewrite(kind, payload, raw, video=False):
        if kind == b"trak":
            video = any(k == b"mdia" and any(t == b"hdlr" and h[8:12] == b"vide"
                        for t, h, _ in boxes(p)) for k, p, _ in boxes(payload))
        if kind in track_path:
            result = b"".join(rewrite(k, p, r, video) for k, p, r in boxes(payload))
            if kind == b"trak" and video:
                result += aperture
                if master:
                    result += atom(b"udta", atom(b"tnam", b"\x55\xc4QC picture"))
                    result += meta(b"com.apple.quicktime.description", b"Track delivery note")
            if kind == b"mdia" and video and master:
                result += atom(b"udta", atom(b"pLab", bytes([0, 17, 255, 9])))
            if kind == b"moov" and master:
                result += meta_items([
                    (b"com.apple.quicktime.title", 1, b"QC master"),
                    (b"com.apple.quicktime.make", 1, b"Camera Maker A"),
                    (b"com.apple.quicktime.model", 1, "Modèle A".encode()),
                    (b"com.apple.proapps.scene", 1, b"Scene 17"),
                    (b"com.apple.proapps.take", 21, bytes([3])),
                    (b"com.apple.quicktime.camera.identifier", 1, b"A\x1b[2J"),
                    (b"log_gamut", 1, b"Production Log"),
                    (b"dolby_vision_profile", 1, b"Descriptive QC tag"),
                ], full=True)
            return atom(kind, result)
        if kind == b"udta" and master:
            extra = (udta_text(b"\xa9cmt", b"Master comment", extended=True)
                     + udta_text(b"\xa9cmt", b"Second entry")
                     + meta(b"com.apple.quicktime.artist", b"Color Department") + cover()
                     + udta_text(b"vndr", b"Vendor A")
                     + atom(b"CNOP", b"synthetic opaque vendor payload\0\xff"))
            if b"unsafe_udta" in edits:
                extra += atom(b"elst", bytes(20))
            return atom(kind, payload + extra)
        if kind == b"stsd":
            entry, = boxes(payload[8:])
            codec, body, _ = entry
            if codec == b"apch":
                ext = b"".join(raw for k, _, raw in boxes(body[78:]) if k not in additions)
                ext += b"".join(atom(k, p) for k, p in additions.items() if p is not None)
                if master:
                    ext += atom(b"udta", udta_text(b"\xa9cmt", b"Video description note"))
                    ext += meta_items([
                    (b"com.apple.quicktime.description", 1, b"Sample description note"),
                    (b"com.apple.quicktime.camera.lens_model", 1, b"Lens 32 mm"),
                    (b"com.apple.proapps.reel", 1, b"Reel A07"),
                ])
                return atom(kind, payload[:8] + atom(codec, body[:78] + ext))
            if codec == b"tmcd" and master:
                return atom(kind, payload[:8] + atom(codec, body +
                            atom(b"name", struct.pack(">HH", len(reel), 0) + reel)))
            if codec == b"in24" and master:
                # The PCM is already left/right. Exercise two equivalent chan representations.
                layout = (struct.pack(">4I", 0, 0, 0, 2) +
                          struct.pack(">10I", 1, 0, 0, 0, 0, 2, 0, 0, 0, 0)
                          if legacy else struct.pack(">4I", 0, 1 << 16, 3, 0))
                extensions = b"".join(atom(k, layout) if k == b"chan" else r
                                      for k, _, r in boxes(body[44:]))
                return atom(kind, payload[:8] + atom(codec, body[:44] + extensions))
        if kind == b"tkhd" and video:
            width = edits.get(b"tkhd", 2560)
            return atom(kind, payload[:76] + struct.pack(">II", width << 16, 1080 << 16))
        return raw

    original = source.read_bytes()
    result = b"".join(rewrite(k, p, r) for k, p, r in boxes(original))
    if master:
        if b"unsafe_meta" in edits:
            result += atom(b"meta", atom(b"iloc", bytes(8)))
        else:
            result += meta_items([
                (b"com.apple.quicktime.copyright", 1, b"QC Fixture"),
                (b"com.apple.quicktime.make", 1, b"Camera Maker A"),
                (b"com.apple.quicktime.model", 1, b"Second model tag"),
            ])
    target.write_bytes(result)

def tree(data, path=()):
    result = []
    for kind, payload, raw in boxes(data):
        if kind in track_path:
            result.append([kind.decode(), tree(payload, path + (kind,))])
        elif kind in (b"co64", b"stco"):
            result.append(["chunk offsets", struct.unpack_from(">I", payload, 4)[0]])
        elif kind == b"stsz" and b"vide" in path:
            result.append(["video sample sizes", payload[:12].hex()])
        elif kind not in (b"mdat", b"wide", b"free"):
            result.append([kind.hex(), raw.hex()])
    return result

def manifest(data):
    root = []
    for kind, payload, raw in boxes(data):
        if kind == b"moov":
            tracks = []
            for k, p, r in boxes(payload):
                if k == b"trak":
                    video = any(t == b"hdlr" and h[8:12] == b"vide"
                                for md, body, _ in boxes(p) if md == b"mdia"
                                for t, h, _ in boxes(body))
                    tracks.append(["trak", tree(p, (b"vide",) if video else ())])
                else:
                    tracks.append([k.hex(), r.hex()])
            root.append(["moov", tracks])
        elif kind not in (b"mdat", b"free", b"wide"):
            root.append([kind.hex(), raw.hex()])
    return root

def probe(movie):
    return json.loads(check("ffprobe", "-v", "error", "-show_format", "-show_streams",
                            "-of", "json", movie))

def normalized_probe(receipt):
    data = json.loads(json.dumps(receipt))
    for field in ("filename", "size", "bit_rate"):
        data["format"].pop(field, None)
    def remove_recomputed_bitrate(node):
        if isinstance(node, dict):
            if node.get("codec_tag_string") == "apch":
                node.pop("bit_rate", None)
            for value in node.values():
                remove_recomputed_bitrate(value)
        elif isinstance(node, list):
            for item in node:
                remove_recomputed_bitrate(item)
    remove_recomputed_bitrate(data)
    return data

master_src, donor_src = fixtures / "master.mov", fixtures / "donor.mov"
raw_attrs = ({"com.pixeltools.qc": bytes([0, 255, 65, 10]), "com.pixeltools.empty": b""}
             if sys.platform == "darwin" else {})
for label, legacy in (("hdr", False), ("legacy", True)):
    master, donor, output = (work / f"{label}-{leaf}.mov" for leaf in ("master", "donor", "output"))
    decorated(master_src, master, master=True, legacy=legacy)
    decorated(donor_src, donor, legacy=legacy)
    for key, value in raw_attrs.items():
        check("xattr", "-wx", key, value.hex(), master)
    p = work / f"{label}.json"
    try:
        p.write_bytes(check(binary, "plan", master, donor, 72, 96, 0))
        for command in ("apply", "verify"):
            receipt = json.loads(check(binary, "--json", command, p, output))
            assert receipt["result"]["mov_metadata_verified"] is True, receipt
    except AssertionError as exc:
        raise AssertionError(f"{label} CLI rejected matching metadata or dropped an attribute: {exc}") from exc
    before, after = probe(master), probe(output)
    for side, receipt in (("before", before), ("after", after)):
        (work / f"{label}-{side}-ffprobe.json").write_text(json.dumps(receipt, indent=2))
    assert normalized_probe(before) == normalized_probe(after), (before, after)
    for side, movie in (("before", master), ("after", output)):
        (work / f"{label}-{side}-atoms.json").write_text(json.dumps(manifest(movie.read_bytes()), indent=2))
    assert manifest(master.read_bytes()) == manifest(output.read_bytes())
    if raw_attrs:
        assert check("xattr", master).splitlines() == check("xattr", output).splitlines()
    for key, value in raw_attrs.items():
        assert bytes.fromhex(check("xattr", "-px", key, output).decode()) == value
    assert before["format"]["tags"], before
    assert any(s.get("disposition", {}).get("attached_pic") == 1 for s in before["streams"])
    assert atom(b"name", struct.pack(">HH", 19, 0) + b"Camera A - reel 195") in output.read_bytes()
    print(f"PASS {label} raw atoms, ffprobe streams/format, and reel metadata")

def metadata_preview(movie):
    return json.loads(check(binary, "--json", "describe", movie))["result"]["master_metadata"]


master = work / "hdr-master.mov"
donor = work / "hdr-donor.mov"
view = metadata_preview(master)
for key, expected in {
    "camera_make": ["Camera Maker A"],
    "lens": ["Lens 32 mm"],
    "scene": ["Scene 17"],
    "take": ["3"],
    "reel": ["Reel A07"],
    "vendor": ["Vendor A"],
    "timecode_reel": ["Camera A - reel 195"],
    "log_gamut": ["Production Log"],
    "dolby_vision": ["Descriptive QC tag"],
    "camera_identifier": ["present (non-displayable text)"],
}.items():
    assert view[key] == expected, (key, view)
assert set(view["camera_model"]) == {"Modèle A", "Second model tag"}, view
assert view == metadata_preview(work / "hdr-output.mov")
assert view["color"]["color_range"] == "video", view
assert view["color"]["mov_color_primaries"] == 9 and view["color"]["mov_color_transfer"] == 16, view
assert view["color"]["mov_color_matrix"] == 9, view
assert view["color"]["mastering_display"]["maximum_luminance"] == 10000000, view
assert view["color"]["content_light"] == {"max_cll": 1000, "max_fall": 400}, view
assert view["color"]["icc_profile"] == "not present"
plain = check(binary,"describe",master)
assert b"Lens 32 mm" in plain and b"\x1b[2J" not in plain,plain
absent = metadata_preview(donor)
assert absent["camera_make"] == absent["lens"] == absent["timecode_reel"] == "not present", absent
assert view == json.loads(check(binary,"--json","apply","--dry-run",work/"hdr.json",
                               work/"preview-only.mov"))["result"]["master_metadata"]
assert not (work/"preview-only.mov").exists()
print("PASS camera, reel, HDR, missing and non-displayable metadata in describe and preview")


def raw_data(text):
    """Return a line that shows JSON, an escaped path or an internal field name."""
    text = text.replace(str(work), "FOLDER")
    return next((line for line in text.splitlines() if re.search(r'[{}"\[\]]|\\/|\b[a-z]+_[a-z_0-9]+\b', line)), None)


def metadata_block(text):
    lines = text.decode().splitlines()
    first = lines.index("Master metadata")
    last = next(i for i in range(lines.index("Master color")+1, len(lines)+1)
                if i == len(lines) or not lines[i].startswith("  "))
    return lines[first:last]


def agent_block(movie):
    shown = io.StringIO()
    with contextlib.redirect_stdout(shown):
        show_metadata(json.loads(check(binary, "--json", "describe", movie))["result"])
    return shown.getvalue().splitlines()


assert raw_data(json.dumps(view)) and raw_data('  camera_make  Camera') and raw_data(r'Output \/Volumes\/a.mov')
shown = check(binary,"--dry-run","apply",work/"hdr.json",work/"preview-only.mov")
for label, text in (("describe", plain), ("preview", shown), ("untagged describe", check(binary,"describe",donor))):
    assert raw_data(text.decode()) is None, (label, raw_data(text.decode()))
assert metadata_block(plain) == metadata_block(shown) == agent_block(master), (metadata_block(plain), agent_block(master))
assert metadata_block(check(binary,"describe",donor)) == agent_block(donor)
for line in ("  Camera make: Camera Maker A", "  Lens: Lens 32 mm", "  Start timecode: 01:00:00:00",
             "  Not present: Color space", "  MOV primaries: BT.2020 (9)", "  MOV transfer: PQ (16)",
             "  Mastering display: red 0.708 0.292, green 0.17 0.797, blue 0.131 0.046, white 0.3127 0.329, 0.005 to 1000 cd/m²",
             "  Content light: MaxCLL 1000 cd/m², MaxFALL 400 cd/m²", "  Not present: ICC profile, Gamma"):
    assert line in metadata_block(plain), (line, metadata_block(plain))
assert f"Output {work/'preview-only.mov'}" in shown.decode().splitlines(), shown
print("PASS plain metadata text in describe, preview and the agent review")

wave_path = work/"metadata-donor.wav"
with wave.open(str(wave_path),"wb") as audio:
    audio.setparams((1,3,48000,512,"NONE","not compressed"))
    audio.writeframes(bytes([1,2,3])*512)
rgb_profile = Path(sys.argv[4]) if len(sys.argv)>4 else None
matrix = []
for label, source, patch, pictures in (
    ("mixed", master, donor, True),
    ("pcm", master, donor, False),
    ("icc-mixed", work/"icc-master.mov", work/"icc-donor.mov", True),
    ("ricc-mixed", work/"ricc-master.mov", work/"ricc-donor.mov", True),
):
    if label in ("icc-mixed", "ricc-mixed"):
        if rgb_profile is None:
            continue
        profile = rgb_profile.read_bytes()
        profile_type = b"prof" if label == "icc-mixed" else b"rICC"
        for target, template, is_master in ((source, master_src, True), (patch, donor_src, False)):
            decorated(template, target, {b"colr": profile_type+profile, b"mdcv": None, b"clli": None}, master=is_master)
        icc = metadata_preview(source)["color"]
        assert icc["icc_profile"] == {"type":profile_type.decode(),"profile_bytes":len(profile)}, icc
        assert icc["color_range"] == icc["mov_color_primaries"] == "not present", icc
        profile_text = metadata_block(check(binary, "describe", source))
        assert f"  ICC profile: embedded, {len(profile)} bytes" in profile_text and profile_text == agent_block(source)
    edits = [
        dict(kind="audio",donor=str(wave_path),at_sample=200,donor_first=12,samples=50,map="1.1=1.1"),
        dict(kind="audio",donor=str(wave_path),at_sample=400,donor_first=12,samples=70,map="1.2=1.1"),
    ]
    if pictures:
        edits.append(dict(kind="picture",donor=str(patch),first=72,end=76,donor_first=0))
    manifest_path, plan_path, final = (work/(label+ext) for ext in ("-fixes.json","-plan.json",".mov"))
    manifest_path.write_text(json.dumps(edits))
    plan_path.write_bytes(check(binary,"plan-many",source,manifest_path))
    preview = json.loads(check(binary,"--json","apply","--dry-run",plan_path,final))["result"]
    assert preview["master_metadata"] == metadata_preview(source) and not final.exists(),preview
    check(binary,"apply","--full-decode",plan_path,final)
    check(binary,"verify","--full-decode",plan_path,final)
    assert manifest(source.read_bytes()) == manifest(final.read_bytes())
    assert metadata_preview(source) == metadata_preview(final)
    initial, picture_edits, audio_edits = saved(plan_path)
    matrix.append(case(label,initial,final,picture_edits,audio_edits,native_export=True))
    print(f"PASS all metadata retained byte-for-byte through {label} output")
(work/"metadata-matrix.json").write_text(json.dumps(matrix,indent=2))

for field, value in {
    b"colr": b"nclx" + struct.pack(">3HB", 9, 16, 9, 128),
    b"pasp": struct.pack(">II", 1, 1),
    b"clap": struct.pack(">8I", 1880, 1, 1062, 1, 0, 1, 0, 1),
    b"mdcv": struct.pack(">8H2I", 8500, 39850, 6550, 2300, 35400, 14600, 15635, 16450, 9000000, 50),
    b"clli": struct.pack(">2H", 1000, 401),
    b"tkhd": 2544,
}.items():
    changed = work / f"mismatch-{field.decode()}.mov"
    decorated(donor_src, changed, {field: value})
    result = run(binary, "plan", master, changed, 72, 96, 0)
    # Color and HDR mismatches name the export setting. The rest name the QuickTime field.
    plain = {b"colr": "data range", b"mdcv": "mastering display", b"clli": "content light level", b"pasp": "pixel aspect", b"clap": "clean aperture", b"tkhd": "shown at"}.get(field)
    named = plain or field.decode()
    assert result.returncode and named.encode() in result.stderr, result.stderr
    assert plain or b"Your master: " in result.stderr, result.stderr
    denied = work / f"rejected-{field.decode()}.mov"
    files = set(work.iterdir())
    splice = run(binary, "--json", "splice", "-i", master, "-patch", changed, "-at", 72, denied)
    assert splice.returncode == 3 and named in json.loads(splice.stdout)["message"], splice
    assert set(work.iterdir()) == files
    if field == b"colr":
        assert b"Your fix: full data range" in splice.stdout
        checked = run(binary,"--json","check-donor",master,changed)
        assert b"Your fix: full data range" in checked.stdout
    print(f"PASS donor mismatch names {field.decode()}")

matrix_mismatch = work/"mismatch-color-matrix.mov"
decorated(donor_src,matrix_mismatch,{b"colr": b"nclx"+struct.pack(">3HB",9,16,1,0)})
reply = run(binary,"--json","check-donor",master,matrix_mismatch)
assert reply.returncode==3 and b"Set the color matrix to Rec.2020" in reply.stdout,reply
if rgb_profile is not None:
    reply = run(binary,"--json","check-donor",work/"icc-master.mov",work/"ricc-donor.mov")
    assert reply.returncode==3 and b"embedded ICC color profile differs" in reply.stdout,reply
print("PASS differing color matrix and ICC declarations refused")

for kind in (b"unsafe_udta", b"unsafe_meta"):
    path = work / f"{kind.decode()}.mov"
    decorated(master_src, path, {kind: b""}, master=True)
    result = run(binary, "inspect", path)
    assert result.returncode and (b"elst" if kind == b"unsafe_udta" else b"iloc") in result.stderr, result.stderr
print("PASS unsupported timing and external-data structures refused inside metadata")
dynamic = work/"unsupported-dolby-configuration.mov"
decorated(master_src,dynamic,{b"dvvC":bytes(24)},master=True)
refused = run(binary,"--json","describe",dynamic)
assert refused.returncode==3 and b"dvvC" in refused.stdout,refused
print("PASS unsupported Dolby codec configuration refused before repair")


output = (work / "hdr-output.mov").read_bytes()
for label, original, replacement in (
    ("colour", b"colrnclx\x00\x09\x00\x10\x00\x09\x00", b"colrnclx\x00\x09\x00\x10\x00\x09\x80"),
    ("metadata", b"QC master", b"QC Master"),
    ("camera", b"Lens 32 mm", b"Lens 35 mm"),
    ("clock", b"Camera A - reel 195", b"Camera B - reel 195"),
):
    assert len(original) == len(replacement) and output.count(original) == 1, label
    changed = work / f"altered-output-{label}.mov"
    changed.write_bytes(output.replace(original, replacement))
    for options in ((), ("--full-decode",)):
        reply = run(binary, "--json", "verify", *options, work / "hdr.json", changed)
        receipt = json.loads(reply.stdout)
        assert reply.returncode == 5 and "Output QuickTime metadata differs" in receipt["message"], receipt
    print(f"PASS independent verification refuses altered output {label}")

if raw_attrs:
    modified = work / "hdr-output.mov"
    check("xattr", "-wx", "com.pixeltools.qc", "01", modified)
    for options in ((), ("--full-decode",)):
        result = run(binary, "verify", *options, work / "hdr.json", modified)
        assert result.returncode and b"com.pixeltools.qc" in result.stderr, result.stderr
    check("xattr", "-wx", "com.pixeltools.qc", raw_attrs["com.pixeltools.qc"].hex(), modified)
    for options in ((), ("--full-decode",)):
        check(binary, "verify", *options, work / "hdr.json", modified)
    print("PASS extended attribute corruption and restoration checked in both verification modes")
