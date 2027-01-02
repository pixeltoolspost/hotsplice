# SPDX-License-Identifier: GPL-3.0-only
"""CineForm as GoPro's own encoder writes it, in the QuickTime layouts of Resolve and Adobe.

    cineform_sdk.py HOTSPLICE WORK ENCODER [GROUP]
ENCODER is tests/cineform_sdk_encode.cpp linked with https://github.com/gopro/cineform-sdk. Resolve, Adobe and GoPro
applications use the same encoder. The movie layouts below copy the boxes of files from those applications. The
expected result comes from FFmpeg hashes and this file's own packets, never from Hot/Splice."""
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import wave

from dnx_mov import call, cli, display_hashes, native_hashes, probe

BINARY, WORK, ENCODER = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(sys.argv[3]).resolve()
FRAMES, FIX_FRAMES, FIRST, COUNT, DONOR_FIRST = 8, 5, 3, 2, 1
UNITY = struct.pack(">9I", 65536, 0, 0, 0, 65536, 0, 0, 0, 0x40000000)
RAW = {"v210": ("v210", "yuv422p10le"), "rg48": ("rawvideo", "rgb48le"), "b64a": ("rawvideo", "rgba64be")}


ALPHA = struct.pack(">I4sI", 12, b"almo", 0x102)  # Resolve states how it multiplied the picture by its alpha


def packets(form, size, quality=4, flags=0, fix=False, frames=None):
    """GoPro encoder output. The noise level changes per frame, so the encoder changes its quantizers too."""
    frames = frames or (FIX_FRAMES if fix else FRAMES)
    codec, pixel = RAW[form]
    graph = f"testsrc2=s={size}:r=24,noise=alls=40:allf=t:all_seed={7 if fix else 3}" + (",negate" if fix else "")
    raw = subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", graph, "-frames:v", str(frames),
                          "-c:v", codec, "-pix_fmt", pixel, "-f", "rawvideo", "-"], capture_output=True, check=True).stdout
    if form == "b64a":  # alpha first
        words = memoryview(raw).cast("H")
        moved = bytearray(len(raw))
        target = memoryview(moved).cast("H")
        for channel in range(4):
            target[(channel + 1) % 4::4] = words[channel::4]
        raw = bytes(moved)
    width, height = size.split("x")
    coded = subprocess.run([ENCODER, form, width, height, str(quality), str(flags)], input=raw,
                           capture_output=True, check=True).stdout
    result, at = [], 0
    while at < len(coded):
        length, = struct.unpack_from(">I", coded, at)
        result.append(coded[at + 4:at + 4 + length])
        at += 4 + length
    assert len(result) == frames
    return result


def box(kind, *parts):
    data = b"".join(parts)
    return struct.pack(">I4s", len(data) + 8, kind.encode("latin1")) + data


def full(kind, *parts):
    return box(kind, bytes(4), *parts)


def movie(name, coded, size, form, app="resolve", rate=(24000, 1001), sound=True, clock=3600 * 24, nclc=(1, 1, 1),
          padding=1, timecode=None, chapter=0, stray=False, alpha=b""):
    """app selects the boxes that Resolve ("resolve") or Adobe ("adobe") put around the pictures."""
    resolve = app == "resolve"
    width, height = map(int, size.split("x"))
    scale, delta = rate
    ticks = len(coded) * delta
    samples = ticks * 48000 // scale
    pcm = random.Random(name).randbytes(samples * 4)
    media, offsets = bytearray(), []
    start = 16 if resolve else 32 + 8 + 12 + 8  # wide + mdat header, or ftyp, wide, skip and mdat header
    for packet in coded:
        offsets.append(start + len(media))
        media += packet
    sound_at = start + len(media)
    media += pcm if sound else b""
    clock_at = start + len(media) + 8 if resolve else start + len(media)  # Resolve gives it a second mdat
    stamp = struct.pack(">I", clock)

    leftover = random.Random(str(padding)).randbytes(31)
    label = (b"CineForm YUV 10-bit" if form == "v210" else b"CineForm RGB 16-bit") if resolve else b"GoPro CineForm"
    text = bytes([len(label)]) + label + (leftover if resolve else bytes(31))[:31 - len(label)]
    entry = (bytes(6) + b"\0\1" + (bytes(12) if resolve else b"\0\1\0\1appl" + struct.pack(">I", 0)) +
             (bytes(4) if resolve else struct.pack(">I", 0x3FF)) + struct.pack(">HHIIIH", width, height, 72 << 16, 72 << 16, 0, resolve) +
             text + struct.pack(">Hh", 32 if form == "b64a" else 24, -1) + alpha + box("colr", b"nclc", struct.pack(">3H", *nclc)) +
             box("fiel", b"\1\0") + box("pasp", struct.pack(">II", 1, 1) if resolve else struct.pack(">II", width, width)) + bytes(4))
    ids = {"vide": 1, "tmcd": 2, "soun": 3}

    def track(kind, media_scale, length, description, sizes, at, extra=()):
        shown = (width << 16, height << 16) if kind == "vide" or (resolve and kind == "tmcd") else (0, 0)
        header = box("tkhd", struct.pack(">6I", 15 if resolve or kind == "vide" else 3, 0, 0, ids[kind], 0, ticks), bytes(8),
                     struct.pack(">4H", 0, 0, 256 if kind == "soun" else 0, 0), UNITY, struct.pack(">II", *shown))
        reference = b"" if kind != "vide" else box("tref", box("tmcd", struct.pack(">I", 2)),
                                                    b"" if resolve else box("chap", struct.pack(">I", chapter)))
        load = b"" if resolve or kind != "vide" else box("load", struct.pack(">4I", 0, 0, 0, 0x100))
        medium = {"vide": full("vmhd", struct.pack(">4H", 64, 0x8000, 0x8000, 0x8000)), "soun": full("smhd", bytes(4)),
                  "tmcd": box("gmhd", full("gmin", struct.pack(">6H", 64, 0x8000, 0x8000, 0x8000, 0, 0)),
                              box("tmcd", full("tcmi", struct.pack(">6H", 0, 0, 0, 12, 0, 0), b"\xff" * 6, b"\6System")))}[kind]
        handler = lambda *names: full("hdlr", *names, bytes(12), b"\5Alias")
        count, per_chunk, step = (samples, samples, 1) if kind == "soun" else (len(sizes), 1, length // len(sizes))
        same = kind != "vide"
        table = box("stbl", full("stsd", struct.pack(">I", 1), description),
                    full("stts", struct.pack(">3I", 1, count, step)), full("stsc", struct.pack(">4I", 1, 1, per_chunk, 1)),
                    full("stsz", struct.pack(">II", sizes[0] if same else 0, count), b"" if same else struct.pack(f">{count}I", *sizes)),
                    full("stco", struct.pack(f">I{len(at)}I", len(at), *at)), *extra)
        return box("trak", header, load, box("edts", full("elst", struct.pack(">4I", 1, ticks, 0, 65536))), reference,
                   box("mdia", full("mdhd", struct.pack(">5I", 0, 0, media_scale, length, 0)), handler(b"mhlr", kind.encode()),
                       box("minf", medium, handler(b"dhlr", b"alis"),
                           box("dinf", full("dref", struct.pack(">I", 1), box("alis", b"\0\0\0\1"))), table)))

    flags = pack = None
    if timecode:
        flags, *pack = timecode
    elif resolve:
        flags, *pack = 0, scale, delta
    else:  # Adobe rounds 24000/1001 to 2997/125.
        flags, *pack = 0, 2997, 125
    counter = bytes(6) + b"\0\1" + struct.pack(">4I", 0, flags, *pack) + bytes([24, 0]) + (box("name", b"\0\1\0\0\0") if resolve else b"")
    pcm_entry = (bytes(6) + b"\0\1" + struct.pack(">HHI", 1, 0, 0 if resolve else 0x20202020) + struct.pack(">HHhHI", 2, 16, -1, 0, 48000 << 16) +
                 struct.pack(">4I", 1, 2, 4, 2) + full("chan", struct.pack(">3I", 0x650002, 0, 0), b"" if resolve else bytes(40)))
    sdtp = (full("sdtp", bytes(len(coded))),)
    tracks = [track("vide", scale, ticks, box("CFHD", entry), list(map(len, coded)), offsets, sdtp)]
    if sound:
        tracks.append(track("soun", 48000, samples, box("sowt", pcm_entry), [1], [sound_at]))
    tracks.append(track("tmcd", scale, ticks, box("tmcd", counter), [4], [clock_at + (4 if stray else 0)]))
    moov = box("moov", full("mvhd", struct.pack(">4I", 0, 0, scale, ticks), struct.pack(">IH", 65536, 256), bytes(10), UNITY, bytes(24),
                            struct.pack(">I", 4)), *tracks)
    path = WORK / (name + ".mov")
    if resolve:
        path.write_bytes(box("wide") + box("mdat", bytes(media)) + box("mdat", stamp) + moov)
    else:
        path.write_bytes(box("ftyp", b"qt  \x20\5\3\0qt  ", bytes(12)) + box("wide") + box("skip", bytes(4)) + box("mdat", bytes(media), stamp) + moov)
    return path


def description(path):
    data = path.read_bytes()
    at = data.index(b"CFHD", data.index(b"stsd")) - 4
    return data[at:at + struct.unpack_from(">I", data, at)[0]]


def stored(path, stream):
    return [(packet["pts"], packet["data_hash"]) for packet in probe(path, stream)["packets"]]


def sound(path):
    return call("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:a:0", "-c", "copy", "-f", "s16le", "-")


def repair_sound(name, master, fix, expected, native):
    """New PCM on the right channel: alone, then in a list with the picture fix."""
    first, count, donor_first = 1000, 3000, 50
    words = random.Random(name + "-fix").randbytes((donor_first + count + 20) * 2)
    patch, output, fixes = WORK / (name + "-fix.wav"), WORK / (name + "-sound.mov"), WORK / (name + "-fixes.json")
    with wave.open(str(patch), "wb") as file:
        file.setparams((1, 2, 48000, 0, "NONE", ""))
        file.writeframes(words)
    # The whole expected movie, built from the master and the words above.
    made, sample = bytearray(master.read_bytes()), 0
    for packet in probe(master, "a:0", stored=True)["packets"]:
        for index in range(int(packet["size"]) // 4):
            if first <= sample + index < first + count:
                at, source = int(packet["pos"]) + index * 4 + 2, (donor_first + sample + index - first) * 2
                made[at:at + 2] = words[source:source + 2]
        sample += int(packet["size"]) // 4
    assert sample > first + count and made != master.read_bytes(), name
    for flags in ((), ("--full-decode",)):
        cli(BINARY, "-i", master, "-audio", patch, "-map-a", "1.2=1.1", "-at-sample", first, "-from-sample", donor_first,
            "-samples", count, *flags, output)
        assert output.read_bytes() == made, name
        repaired = sound(output)  # what the list has to give too
        assert native_hashes(output) == native_hashes(master) and repaired != sound(master), name
        output.unlink()
    fixes.write_text(json.dumps([
        {"kind": "picture", "donor": str(fix), "first": FIRST, "end": FIRST + COUNT, "donor_first": DONOR_FIRST},
        {"kind": "audio", "donor": str(patch), "at_sample": first, "donor_first": donor_first, "samples": count, "map": "1.2=1.1"},
    ]), encoding="utf-8")
    cli(BINARY, "splice-many", "--accept-levels", "--full-decode", master, fixes, output)
    assert display_hashes(output) == expected and native_hashes(output) == native, name
    assert sound(output) == repaired and stored(output, "d:0") == stored(master, "d:0"), name
    assert description(output) == description(master), name
    for path in (output, patch, fixes):
        path.unlink()


def repair(name, form, size, app="resolve", quality=4, **options):
    # Encode the master in one run and the fix in another, as an editor does.
    master = movie(name, packets(form, size, quality), size, form, app, **options)
    fix = movie(name + "-fix", packets(form, size, quality, fix=True), size, form, app, padding=2, **{**options, "clock": 0, "sound": False})
    before, patch = display_hashes(master), display_hashes(fix)
    expected = before[:FIRST] + patch[DONOR_FIRST:DONOR_FIRST + COUNT] + before[FIRST + COUNT:]
    native = native_hashes(master)[:FIRST] + native_hashes(fix)[DONOR_FIRST:DONOR_FIRST + COUNT] + native_hashes(master)[FIRST + COUNT:]
    assert len(set(expected)) == FRAMES and expected != before
    clock = options.get("clock", 3600 * 24)
    for place, flags in ((FIRST, ()), (f"{clock // 86400:02}:00:00:{FIRST:02}", ("--full-decode",))):
        output = WORK / (name + "-output.mov")
        cli(BINARY, "splice", "-i", master, "-patch", fix, "--in", place, "--duration", f"{COUNT}f",
            "--source-in", DONOR_FIRST, "--accept-levels", *flags, output)
        assert display_hashes(output) == expected and native_hashes(output) == native, name
        assert description(output) == description(master), name
        for stream in ("a:0", "d:0"):
            assert stored(output, stream) == stored(master, stream), (name, stream)
        assert stored(master, "d:0") and (stored(master, "a:0") or not options.get("sound", True))
        output.unlink()
    if options.get("sound", True):
        repair_sound(name, master, fix, expected, native)
    print("PASS", name, probe(master)["streams"][0]["pix_fmt"], flush=True)
    master.unlink()
    fix.unlink()


def writers():
    for form in RAW:
        for app in ("resolve", "adobe"):
            repair(f"{app}-{form}", form, "960x544", app)
    repair("resolve-alpha", "b64a", "960x544", alpha=ALPHA)


def sizes():
    # Rows are padded to eight. RGB needs whole blocks of eight columns, 4:2:2 of sixteen.
    for form, size in (("v210", "720x486"), ("v210", "2048x858"), ("rg48", "1000x540"), ("b64a", "1928x1080"), ("v210", "1920x1080")):
        repair(f"{form}-{size}", form, size)
    for form, size in (("v210", "1000x540"), ("rg48", "1998x540")):
        path = movie("narrow", packets(form, size, frames=2), size, form)
        cli(BINARY, "inspect", path, refuses="Use a width that is a multiple of 16")
    repair("wide-gamut", "v210", "960x544", nclc=(9, 16, 9))
    repair("gamma-24", "rg48", "960x544", nclc=(1, 2, 1))
    print("PASS refused widths that split a block", flush=True)


def qualities():
    for form in RAW:
        for quality in (1, 2, 3, 5, 6):
            repair(f"{form}-quality-{quality}", form, "640x368", quality=quality, sound=False)


def tag_at(packet, tag, value=None, after=0):
    """Position of a tag's value, walking tags from the header."""
    at = 8 + 4 * struct.unpack_from(">H", packet, 6)[0]
    while at < len(packet):
        found, number = struct.unpack_from(">hH", packet, at)
        if found == tag and at >= after and value in (None, number):
            return at + 2
        at += 4
        if found == -0x4002:
            at += 4 * number
        elif -found & 0xFF00 == 0x2000:
            at += 4 * ((-found & 0xFF) << 16 | number)
    raise AssertionError(tag)


def changed(packet, tag, value, after=0):
    packet = bytearray(packet)
    struct.pack_into(">H", packet, tag_at(packet, tag, after=after), value)
    return bytes(packet)


def curve(packet, value):
    """The packet with a display curve in its metadata, in the space its encoder left free."""
    packet = bytearray(packet)
    at = packet.index(b"FREE")
    room = packet[at + 4] | packet[at + 5] << 8
    packet[at:at + 12] = b"ECRV\4\0\0L" + struct.pack("<I", value)
    packet[at + 12:at + 20] = b"FREE" + struct.pack("<HBB", room - 12, 0, 0)
    return bytes(packet)


def refusals():
    size, form = "640x368", "v210"
    good, patch = packets(form, size), packets(form, size, fix=True)
    make = lambda name, coded, **options: movie(name, coded, size, options.pop("form", form), sound=False, **options)
    master, fix = make("good", good), make("good-fix", patch, clock=0)
    output = WORK / "refused.mov"
    cli(BINARY, "splice", "-i", master, "-patch", fix, "--in", 1, "--duration", "2f", "--accept-levels", output)
    output.unlink()

    subband, level = -0x2000, -0x2100
    first_level = tag_at(good[-1], 46)
    whole = -(-struct.unpack_from(">h", good[-1], tag_at(good[-1], -83) + 2)[0])
    last = good[-1]
    broken = {
        "interlaced": (packets(form, size, flags=1, frames=2)[-1], "progressive"),
        "interlace flag": (changed(last, -63, 1), "progressive"),
        "protected": (changed(last, -64, 1), "protected"),
        "margin": (changed(last, 31, 1), "margins"),
        "first band number": (changed(last, 48, 2), "Unsupported CineForm tag value"),
        "zero quantizer": (changed(last, 53, 0), "quantization"),
        "precision": (changed(last, 70, 12), "precision"),
        "coded width": (changed(last, 20, 656), "coded width"),
        "display height": (changed(last, -85, 360), "display height"),
        "sample size": (changed(last, whole, 100), "sample size"),
        "lowpass size": (changed(last, subband, 40), "block size differs"),
        "level size": (changed(last, struct.unpack_from(">h", last, first_level + 2)[0], 400), "block size differs"),
        "trailer": (last[:-1] + b"\1", "trailer"),
        "extra bytes": (last + bytes(4), "sample size"),
        "missing trailer": (last[:-4], "block size runs past"),
        "FFmpeg's header order": (last[:tag_at(last, -71) - 2] + last[tag_at(last, -71) + 2:], "tag or segment order"),
    }
    for name, (packet, why) in broken.items():
        path = make("broken", good[:-1] + [packet])
        cli(BINARY, "inspect", path, refuses=why)
        cli(BINARY, "splice", "-i", master, "-patch", path, "--in", 1, "--duration", "2f", output, refuses=why)
        assert not output.exists()
        print("PASS refused", name, flush=True)

    curved = make("curved", [curve(packet, 1) for packet in good])
    same = make("curved-fix", [curve(packet, 1) for packet in patch], clock=0)
    cli(BINARY, "splice", "-i", curved, "-patch", same, "--in", 1, "--duration", "2f", "--accept-levels", output)
    output.unlink()
    mismatches = {
        "another curve": (curved, make("other", [curve(packet, 2) for packet in patch], clock=0), "color settings stored inside"),
        "no curve": (curved, fix, "color settings stored inside"),
        "another quality": (master, make("other-quality", packets(form, size, 5, fix=True), clock=0), "quality differs"),
        "another writer's entry": (master, make("other-app", patch, app="adobe"), ""),
        "another alpha mode": (make("alpha", good, alpha=ALPHA), make("alpha-fix", patch, alpha=ALPHA[:-1] + b"\0", clock=0), ""),
        "no alpha mode": (make("alpha-master", good, alpha=ALPHA), fix, ""),
        "another color tag": (master, make("other-color", patch, nclc=(9, 16, 9), clock=0), "Your fix: color primaries Rec.2020"),
    }
    for name, (left, right, why) in mismatches.items():
        text = cli(BINARY, "splice", "-i", left, "-patch", right, "--in", 1, "--duration", "2f", "--accept-levels", output,
                   refuses=why or "")
        assert not output.exists(), name
        print("PASS refused", name, "" if why else str(text)[-160:].replace("\\n", " "), flush=True)
    cli(BINARY, "inspect", make("mixed", [curve(good[0], 1), *good[1:]]), refuses="change between stored frames")

    for name, options, why in (
        ("an unknown alpha mode", {"alpha": ALPHA[:-1] + b"\3"}, "alpha mode"),
        ("a long alpha mode", {"alpha": b"\0\0\0\x10" + ALPHA[4:] + bytes(4)}, "alpha mode"),
        ("a sample outside the media", {"stray": True}, "mdat"),
        ("a chapter track", {"app": "adobe", "chapter": 9}, "chap"),
        ("a clock at another rate", {"app": "adobe", "timecode": (0, 2500, 125)}, "timecode"),
    ):
        cli(BINARY, "inspect", make("layout", good, **options), refuses=why)
        print("PASS refused", name, flush=True)


if __name__ == "__main__":
    WORK.mkdir(parents=True, exist_ok=True)
    for group in sys.argv[4:] or ("writers", "sizes", "qualities", "refusals"):
        {"writers": writers, "sizes": sizes, "qualities": qualities, "refusals": refusals}[group]()
