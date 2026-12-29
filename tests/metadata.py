# SPDX-License-Identifier: GPL-3.0-only
"""Exercise metadata and display geometry through plan, apply and verify."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import zlib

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

def meta(key, value, full=False):
    handler = atom(b"hdlr", bytes(8) + b"mdta" + bytes(13))
    keys = atom(b"keys", struct.pack(">II", 0, 1) + atom(b"mdta", key))
    ilst = atom(b"ilst", atom(bytes([0, 0, 0, 1]),
                             atom(b"data", struct.pack(">II", 1, 0) + value)))
    return atom(b"meta", (bytes(4) if full else b"") + handler + keys + ilst)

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
    additions.update({key: val for key, val in edits.items() if key in additions})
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
                result += meta(b"com.apple.quicktime.title", b"QC master", full=True)
            return atom(kind, result)
        if kind == b"udta" and master:
            extra = (udta_text(b"\xa9cmt", b"Master comment", extended=True)
                     + udta_text(b"\xa9cmt", b"Second entry")
                     + meta(b"com.apple.quicktime.artist", b"Color Department") + cover())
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
                    ext += meta(b"com.apple.quicktime.description", b"Sample description note")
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
            result += meta(b"com.apple.quicktime.copyright", b"QC Fixture")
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

master = work / "hdr-master.mov"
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
    assert result.returncode and b"incompatible ProRes" in result.stderr and field in result.stderr, result.stderr
    denied = work / f"rejected-{field.decode()}.mov"
    files = set(work.iterdir())
    splice = run(binary, "--json", "splice", "-i", master, "-patch", changed, "-at", 72, denied)
    assert splice.returncode == 3 and field.decode() in json.loads(splice.stdout)["message"], splice
    assert set(work.iterdir()) == files
    print(f"PASS donor mismatch names {field.decode()}")

for kind in (b"unsafe_udta", b"unsafe_meta"):
    path = work / f"{kind.decode()}.mov"
    decorated(master_src, path, {kind: b""}, master=True)
    result = run(binary, "inspect", path)
    assert result.returncode and (b"elst" if kind == b"unsafe_udta" else b"iloc") in result.stderr, result.stderr
print("PASS unsupported timing and external-data structures refused inside metadata")

output = (work / "hdr-output.mov").read_bytes()
for label, original, replacement in (
    ("colour", b"colrnclx\x00\x09\x00\x10\x00\x09\x00", b"colrnclx\x00\x09\x00\x10\x00\x09\x80"),
    ("metadata", b"QC master", b"QC Master"),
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
