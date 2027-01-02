# SPDX-License-Identifier: GPL-3.0-only
"""Qualify the in-development FFmpeg CineForm MOV layout and its refusal paths."""
import argparse
from fractions import Fraction
import json
from pathlib import Path
import struct
import subprocess
import sys
import time

from dnx_mov import boxes, call, child, cli, display_hashes, entry, file_hash
from dnx_mov import lead_trim, native_hashes, probe, video_chain, write_mutation
from multi_fix import mixed_case


def encode(path, frames, *, donor=False, keep_tracks=False, pixel="yuv422p10le",
           quality=0, rate="24", colour=True, edits=False, raster="1920x1080", clock=None):
    inputs = ["-f", "lavfi", "-i", "testsrc2=s=" + raster + ":r=" + rate]
    options = ["-map", "0:v"]
    if keep_tracks:
        inputs += ["-f", "lavfi", "-i", "sine=f=443:r=48000"]
        options += ["-map", "1:a", "-af", f"atrim=end_sample={frames*2000}",
                    "-c:a", "pcm_s24le"]
        clock = clock or "01:00:00:00"
    if clock:
        options += ["-timecode", clock]
    video_filter = ("negate," if donor else "") + f"setsar=1,trim=end_frame={frames}"
    if pixel == "gbrap12le":
        alpha = "mod(2*X+Y,4096)" if donor else "mod(X+Y,4096)"
        video_filter += f",format=gbrap12le,geq=r='r(X,Y)':g='g(X,Y)':b='b(X,Y)':a='{alpha}'"
    if colour:
        primaries, transfer, matrix = {
            True: ("bt709", "bt709", "bt709"),
            "ntsc": ("smpte170m", "smpte170m", "smpte170m"),
            "pal": ("bt470bg", "smpte170m", "bt470bg"),
            "pal-gamma": ("bt470bg", "bt470bg", "bt470bg"),
        }[colour]
        video_filter += f",setparams=color_primaries={primaries}:color_trc={transfer}:colorspace={matrix}"
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-filter_threads", 2, *inputs, *options,
         "-vf", video_filter, "-field_order", "progressive",
         "-c:v", "cfhd", "-quality", quality, "-pix_fmt", pixel, "-threads:v", 2,
         "-movie_timescale", "24000" if rate == "24" else "120000", "-use_editlist", int(edits),
         *(["-movflags", "+write_colr"] if colour else []), path)


def sample_entry(data):
    at = entry(data)
    size, = struct.unpack_from(">I", data, at)
    return data[at:at+size]


def retained_packets(path, stream):
    return [(packet["pts"], packet.get("duration"), packet["data_hash"])
            for packet in probe(path, stream)["packets"]]


def splice(binary, work, name, master, fix, first, count, donor_first, retained=(), pixel="yuv422p10le"):
    plan = cli(binary, "plan", master, fix, first, first+count, donor_first)
    facts = json.loads(plan)
    assert facts["version"] == 3 and facts["identity_policy"] == "preserve_master"
    picture = facts["picture"]
    rgb = pixel != "yuv422p10le"
    alpha = pixel == "gbrap12le"
    assert (picture["sample_entry"], picture["bit_depth"], picture["chroma"], picture["alpha"]) == (
        "CFHD", 12 if rgb else 10, "4:4:4" if rgb else "4:2:2", alpha)
    if rgb:
        assert picture["pixel_format"] == ("RGBA" if alpha else "RGB")
    path = work / (name + ".json")
    path.write_bytes(plan)
    master_hashes, fix_hashes = display_hashes(master), display_hashes(fix)
    expected = master_hashes[:first] + fix_hashes[donor_first:donor_first+count] + master_hashes[first+count:]
    assert expected != master_hashes
    native, donor_native = native_hashes(master), native_hashes(fix)
    expected_native = native[:first] + donor_native[donor_first:donor_first+count] + native[first+count:]
    output = None
    for mode in ("seam", "full"):
        flags = ["--full-decode"] if mode == "full" else []
        output = work / f"{name}-{mode}.mov"
        cli(binary, "apply", *flags, path, output)
        cli(binary, "verify", *flags, path, output)
        assert display_hashes(output) == expected
        assert native_hashes(output) == expected_native
        assert probe(output)["streams"][0]["pix_fmt"] == pixel
        assert sample_entry(output.read_bytes()) == sample_entry(master.read_bytes())
        for stream in retained:
            packets = retained_packets(master, stream)
            assert packets and retained_packets(output, stream) == packets
    print("PASS", name, "packet bytes, native planes and sample entry in both modes", flush=True)
    return path, output


def patch(offset, fmt, value):
    return lambda data: struct.pack_into(fmt, data, offset, value)


def trailer_control(binary, work, master):
    packet = probe(master, stored=True)["packets"][-1]
    end = int(packet["pos"]) + int(packet["size"])
    changed = write_mutation(work, master, "wrong-group-trailer", patch(end-2, ">H", 1))
    assert native_hashes(changed) == native_hashes(master)
    cli(binary, "inspect", changed, refuses="Invalid CineForm trailer.")
    print("PASS group trailer guard with identical FFmpeg decode", flush=True)


def negatives(binary, work, master, fix, plan, output, trimmed):
    packets = probe(master, stored=True)["packets"]
    last = int(packets[-1]["pos"])
    entry_at = entry(master.read_bytes())
    desc = sample_entry(master.read_bytes())
    fields = {kind: entry_at+at for kind, _, at, _ in boxes(desc, 86, len(desc))}
    # First luma band's codebook-18 escape in place of its first run.
    first_luma_entropy = last+80+4+32+2*240*135+4+44+40
    assert struct.unpack_from(">H", master.read_bytes(), first_luma_entropy - 12)[0] == 53
    cases = [
        ("unknown-quantizer", first_luma_entropy - 10, ">H", 0, "subband quantization"),
        ("short-band", first_luma_entropy, ">I", 0x3114ba3 << 6, "coefficient count"),
        ("sample-type", last+2, ">H", 10, "sample type"),
        ("index-length", last+8, ">I", 4, "Truncated CineForm"),
        ("transform", last+22, ">H", 2, "transform"),
        ("multi-frame", last+26, ">H", 2, "GOP"),
        ("stereo-chunk", last+28, ">H", 0x6000, "tag or segment order"),
        ("rgb-tag", last+34, ">H", 3, "pixel format"),
        ("rgba-tag", last+34, ">H", 4, "pixel format"),
        ("coded-width", last+54, ">H", 1280, "coded width"),
        ("cropped-height", last+62, ">H", 1072, "display height"),
        ("precision", last+70, ">H", 12, "precision"),
        ("scan", last+78, ">H", 0, "scan"),
        ("two-pictures", entry_at+48, ">H", 2, "sample entry header"),
        ("beyond-8k", entry_at+32, ">H", 8208, "Unsupported CineForm raster"),
        ("unknown-extension", fields[b"colr"]-4, ">4s", b"glbl", "unsupported atom glbl"),
        ("colour-type", fields[b"colr"], ">4s", b"nclx", "colour declaration"),
        ("interlaced-fiel", fields[b"fiel"], ">H", 0x0201, "progressive scan"),
        ("nonsquare", fields[b"pasp"]+4, ">I", 2, "pixel aspect"),
    ]
    for name, at, fmt, value, why in cases:
        changed = write_mutation(work, master, name, patch(at, fmt, value))
        cli(binary, "inspect", changed, refuses=why)
        changed.unlink()
    # First stored donor sample is skipped by the edit. It is still validated.
    hidden = int(probe(trimmed, stored=True)["packets"][0]["pos"])
    hidden_bad = write_mutation(work, trimmed, "invalid-hidden", patch(hidden+26, ">H", 2))
    cli(binary, "plan", master, hidden_bad, 1, 2, 0, refuses="GOP")
    cli(binary, "plan", hidden_bad, fix, 1, 2, 0, refuses="GOP")

    for name, options, why in (
        ("film3", {"quality": 1}, "quality differs"),
        ("high", {"quality": 8}, "quality differs"),
        ("rgb", {"pixel": "gbrp12le", "colour": False}, "Your fix: 12-bit, RGB 4:4:4"),
        ("rgba", {"pixel": "gbrap12le", "colour": False}, "Your fix: 12-bit, RGB 4:4:4"),
        ("25fps", {"rate": "25"}, "Set the frame rate to"),
        ("24.5fps", {"rate": "49/2"}, "Set the frame rate to"),
        ("other-raster", {"raster": "1024x768"}, "Set the resolution to"),
        ("486-422", {"raster": "720x486"}, "4:2:2 lowpass alignment"),
        ("different-colour", {"colour": False}, "Your fix: no color tag"),
    ):
        changed = work / (name + ".mov")
        encode(changed, 2, **options)
        cli(binary, "plan", master, changed, 1, 2, 0, refuses=why)

    stale = work / "stale.json"
    stale.write_bytes(plan.read_bytes().replace(b'"preserve_master"', b'"change_identity"'))
    destination = work / "stale.mov"
    cli(binary, "apply", stale, destination, refuses="noncanonical plan")
    assert not destination.exists()
    previous = file_hash(output)
    cli(binary, "apply", plan, output, refuses="exists")
    assert file_hash(output) == previous
    # Alter an ignored frame counter so structure, lengths and native picture still match.
    at = int(probe(output, stored=True)["packets"][2]["pos"])
    wrong = write_mutation(work, output, "wrong-output", patch(at+66, ">H", 65535))
    assert native_hashes(wrong) == native_hashes(output)
    for flags in ((), ("--full-decode",)):
        cli(binary, "verify", *flags, plan, wrong, refuses="compressed CineForm bytes differ")
    print("PASS CineForm refusals, hidden samples, stale approval, and wrong output", flush=True)



def agent_roundtrip(binary, work, master, fix, encoding=rb"4:2:2[^\r\n]*10-bit"):
    agent = Path(__file__).resolve().parents[1] / "agent"
    sys.path.insert(0, str(agent / "tests"))
    from agent_mcp_terminal import confirm

    state = work.with_name(work.name + "-agent-state")
    command = [sys.executable, "-B", agent / "hotsplice_agent.py", "--root", work,
               "--state", state, "--hotsplice", binary]
    output = work / "agent.mov"
    pending = json.loads(call(*command, "--json", "plan", "--wait", master.name, fix.name,
                              1, 2, 0, output.name, "--full-decode"))
    plan = pending["plan_id"]
    assert pending["native"]["result"]["picture"]["sample_entry"] == "CFHD"
    call(*command, "apply", plan, refuses="Approve this plan")
    assert not output.exists()
    confirm(list(map(str, [*command, "approve", plan])),
            rb"Format +[^\r\n]*CineForm[^\r\n]*" + encoding + rb"[\r\n]+Identity +"
            rb"Preserve the master movie identity[\s\S]*?Type (APPROVE [A-Z0-9]+) to approve")
    for action in ("apply", "verify"):
        job = json.loads(call(*command, "--json", action, plan))["job_id"]
        deadline = time.monotonic()+45
        status = None
        while time.monotonic() < deadline:
            status = json.loads(call(*command, "--json", "job-status", job))
            if status["state"] in ("succeeded", "failed", "cancelled"):
                break
            time.sleep(0.1)
        assert status and status["state"] == "succeeded", status
    expected = display_hashes(master)
    expected[1] = display_hashes(fix)[0]
    assert display_hashes(output) == expected
    print("PASS CineForm terminal approval, new-file publication and verification", flush=True)


RASTERS = ("1280x720", "1920x1080", "2048x1080", "3840x2160", "4096x2160")
RATES = ("24000/1001", "24", "25", "30000/1001", "30", "48000/1001", "48",
         "50", "60000/1001", "60", "100", "120000/1001", "120")
PIXELS = ("yuv422p10le", "gbrp12le", "gbrap12le")


def matrix(binary, work, agent):
    # Cross raster with rate, rotate native formats, and cover every quality/format pair.
    cases = [(raster, rate, PIXELS[(r + t) % len(PIXELS)], (r * 5 + t) % 13)
             for r, raster in enumerate(RASTERS) for t, rate in enumerate(RATES)]
    cases += [(RASTERS[0], "24", pixel, quality) for pixel in PIXELS for quality in range(13)]
    cases += [(raster, rate, pixel, quality)
              for raster, rate, quality in (("720x480", "30000/1001", 0), ("720x486", "30000/1001", 5),
                                            ("720x576", "25", 12), ("7680x4320", "24000/1001", 0),
                                            ("8192x4320", "24", 8))
              for pixel in PIXELS if raster != "720x486" or pixel != PIXELS[0]]
    cases.append(("720x576", "25", PIXELS[0], 11))
    for index, (raster, rate, pixel, quality) in enumerate(dict.fromkeys(cases)):
        name = f"{raster}-{rate.replace('/', '_')}-{pixel}-q{quality}"
        folder = work / name
        folder.mkdir()
        master, donor = folder / "master.mov", folder / "donor.mov"
        color = pixel == PIXELS[0] and index % 2 == 0
        if raster in ("720x480", "720x486") and pixel == PIXELS[0]:
            color = "ntsc"
        elif raster == "720x576" and pixel == PIXELS[0]:
            color = "pal" if quality == 12 else "pal-gamma"
        clock = {"30000/1001": "01:00:00;00", "60000/1001": "01:00:00;00",
                 "120000/1001": "01:00:00;000"}.get(rate)
        options = dict(raster=raster, rate=rate, pixel=pixel, quality=quality, colour=color)
        encode(master, 3, clock=clock, **options)
        encode(donor, 1, donor=True, **options)
        picture = json.loads(cli(binary, "--json", "describe", master))["result"]["picture"]
        assert (picture["width"], picture["height"]) == tuple(map(int, raster.split("x")))
        assert Fraction(picture["rate_numerator"], picture["rate_denominator"]) == Fraction(rate)
        if clock:
            resolved = json.loads(cli(binary, "--json", "timecode", master, clock))["result"]
            assert resolved["frame"] == 0 and resolved["timecode"] == clock
        before = file_hash(master), file_hash(donor)
        splice(binary, folder, name, master, donor, 1, 1, 0,
               retained=("d:0",) if clock else (), pixel=pixel)
        assert (file_hash(master), file_hash(donor)) == before
        for path in (master, donor, folder / f"{name}-seam.mov", folder / f"{name}-full.mov"):
            path.unlink()

    if agent:
        for pixel, pattern in ((PIXELS[1], rb"RGB[^\r\n]*12-bit"),
                               (PIXELS[2], rb"RGBA[^\r\n]*12-bit")):
            folder = work / f"approval-{pixel}"
            folder.mkdir()
            master, donor = folder / "master.mov", folder / "donor.mov"
            encode(master, 4, pixel=pixel, colour=False, keep_tracks=True)
            encode(donor, 1, donor=True, pixel=pixel, colour=False)
            splice(binary, folder, pixel, master, donor, 1, 1, 0, retained=("a:0", "d:0"), pixel=pixel)
            agent_roundtrip(binary, folder, master, donor, pattern)


def words(count, channels, seed):
    """Distinct 24-bit words."""
    return b"".join(((index*7919 + channel*1301 + seed) % 8000001 - 4000000).to_bytes(3, "little", signed=True)
                    for index in range(count) for channel in range(channels))


def with_sound(path, frames, donor=False, channels=(2,), rate="24", clock="01:00:00:00", **options):
    """A CineForm MOV with timecode and one PCM track for each entry in channels."""
    picture = path.with_suffix(".picture.mov")
    encode(picture, frames, donor=donor, rate=rate, **options)
    count = int(frames * 48000 / Fraction(rate)) + 64
    inputs, maps, raws = [], [], []
    for index, width in enumerate(channels):
        raw = path.with_suffix(f".{index}.raw")
        raw.write_bytes(words(count, width, 11 + 100*index + 4242*donor))
        inputs += ["-f", "s24le", "-ar", 48000, "-ac", width, "-i", raw]
        maps += ["-map", f"{index+1}:a"]
        raws.append(raw)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-i", picture, *inputs, "-map", "0:v", *maps, "-c", "copy",
         "-c:a", "pcm_s24le", "-movie_timescale", rate.split("/")[0], "-use_editlist", 0, "-timecode", clock, path)
    for spare in (picture, *raws):
        spare.unlink()


def replaced(master, patch, track, channel, width, first, length, donor_first):
    """The whole expected movie, built without Hot/Splice: the master with one channel of one PCM track changed."""
    expected, sample = bytearray(master.read_bytes()), 0
    for packet in probe(master, f"a:{track}", stored=True)["packets"]:
        at, size = int(packet["pos"]), int(packet["size"])
        for index in range(size // (3*width)):
            if first <= sample+index < first+length:
                source, target = (donor_first+sample+index-first)*3, at+(index*width+channel)*3
                expected[target:target+3] = patch[source:source+3]
        sample += size // (3*width)
    assert sample > first+length and expected != master.read_bytes()
    return bytes(expected)


SOUND_CASES = (
    ("yuv", {}), ("rgb", {"pixel": "gbrp12le", "colour": False}), ("rgba", {"pixel": "gbrap12le", "colour": False}),
    ("yuv-untagged", {"colour": False}), ("yuv-df", {"rate": "30000/1001", "clock": "01:00:00;00"}),
    ("rgba-2398", {"pixel": "gbrap12le", "colour": False, "rate": "24000/1001"}), ("rgb-50", {"pixel": "gbrp12le", "colour": False, "rate": "50"}),
    ("yuv-uhd", {"raster": "3840x2160"}), ("rgba-uhd", {"pixel": "gbrap12le", "colour": False, "raster": "3840x2160"}),
    ("yuv-sd", {"raster": "720x576", "rate": "25", "colour": "pal"}),
)


def sound_fixes(binary, work, part=(0, 1)):
    """PCM fixes on CineForm masters: one at a time, then two in a list with two picture fixes."""
    work.mkdir()
    fix, sound = work / "fix.wav", words(9000, 1, 4242)
    raw = work / "fix.raw"
    raw.write_bytes(sound)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "s24le", "-ar", 48000, "-ac", 1, "-i", raw, "-c:a", "pcm_s24le", fix)
    for name, options in SOUND_CASES[part[0]::part[1]]:
        master = work / f"{name}-master.mov"
        with_sound(master, 8, channels=(2, 1), **options)
        before, native = (file_hash(master), file_hash(fix)), native_hashes(master)
        # A channel of a stereo track, then the track beside it. Both decode modes give the same file.
        for part, track, channel, width, first, length, donor_first in (("left", 0, 0, 2, 1501, 2300, 77), ("stem", 1, 0, 1, 0, 1700, 3)):
            expected = replaced(master, sound, track, channel, width, first, length, donor_first)
            arguments = ("-i", master, "-audio", fix, "-map-a", f"{track+1}.{channel+1}=1.1", "-at-sample", first,
                         "-from-sample", donor_first, "-samples", length)
            preview = work / "preview.mov"
            assert b"Check the new file" in cli(binary, *arguments, "--dry-run", preview) and not preview.exists()
            for flags in ((), ("--full-decode",)):
                output = work / f"{name}-{part}{'-full' if flags else ''}.mov"
                receipt = json.loads(cli(binary, "--json", *arguments, *flags, output))["result"]
                assert receipt["mov_metadata_verified"] and receipt["picture_repair_support"] == "beta", receipt
                assert receipt["decoded_frames"] == (8 if flags else 0), receipt
                assert output.read_bytes() == expected, (name, part)
                assert native_hashes(output) == native, (name, part)
                output.unlink()
        assert (file_hash(master), file_hash(fix)) == before

        # A fade at a frame: only the chosen samples of the chosen channel may move.
        output = work / f"{name}-fade.mov"
        place = options.get("clock", "01:00:00:00")[:-2] + "03"
        cli(binary, "-i", master, "-audio", fix, "-map-a", "1.2=1.1", "-at", place, "-from-sample", 5, "-samples", 900, "--fade", 240, output)
        start = round(3 * 48000 / Fraction(options.get("rate", "24")))
        expected, made = replaced(master, sound, 0, 1, 2, start, 900, 5), output.read_bytes()
        old, sample = master.read_bytes(), 0
        assert len(made) == len(old) and native_hashes(output) == native
        value = lambda data, at: int.from_bytes(data[at:at+3], "little", signed=True)
        checked = bytearray(made)
        for packet in probe(master, "a:0", stored=True)["packets"]:
            for index in range(int(packet["size"]) // 6):
                at = int(packet["pos"]) + index*6 + 3
                if start <= sample+index < start+240 or start+660 <= sample+index < start+900:
                    low, high = sorted((value(old, at), value(expected, at)))
                    assert low <= value(made, at) <= high, (name, sample+index)
                    checked[at:at+3] = expected[at:at+3]
            sample += int(packet["size"]) // 6
        assert checked == expected and made != expected, (name, "fade")

        # A picture without its end marker stops a sound fix, and nothing is left behind.
        packet, refused = probe(master, stored=True)["packets"][2], work / f"{name}-refused.mov"
        damaged = write_mutation(work, master, f"{name}-damaged", patch(int(packet["pos"]) + int(packet["size"]) - 2, ">H", 1))
        cli(binary, "-i", damaged, *arguments[2:], refused, refuses="Invalid CineForm trailer.")
        assert not refused.exists() and not list(work.glob(".media-patch-*"))
        for spare in (output, damaged):
            spare.unlink()

        donors = [work / f"{name}-{part}.mov" for part in ("a", "b")]
        for donor in donors:
            with_sound(donor, 8, True, **options)
        one = work / f"{name}-stereo.mov"
        with_sound(one, 8, **options)
        mixed_case(binary, work, f"mixed-{name}", one, donors, fix)
        for spare in (master, one, *donors):
            spare.unlink()
        print("PASS byte-exact PCM fixes, a fade, and a picture and sound list on a CineForm master", name, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--guard-only", action="store_true")
    parser.add_argument("--matrix", action="store_true")
    parser.add_argument("--sound", action="store_true", help="Run only the PCM fixes")
    parser.add_argument("--part", default="0/1", help="For --sound: which share of the cases, such as 0/4")
    parser.add_argument("--agent", action="store_true", help="Exercise POSIX terminal approval")
    args = parser.parse_args()
    work = args.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    if args.matrix:
        matrix(args.binary, work, args.agent)
        return
    if args.sound:
        sound_fixes(args.binary, work / "sound", tuple(map(int, args.part.split("/"))))
        return
    master, fix = work / "master.mov", work / "fix.mov"
    if args.guard_only:
        trailer_control(args.binary, work, master)
        return
    encode(master, 7, keep_tracks=True)
    encode(fix, 3, donor=True)
    scanned = subprocess.run([args.binary, "--json", "--progress", "describe", master],
                             capture_output=True, text=True, check=True, timeout=60)
    progress = [json.loads(line) for line in scanned.stderr.splitlines()]
    assert any(event.get("phase") == 1 and event.get("percent") == 100 for event in progress), progress
    print("PASS detailed progress reaches the end of the CineForm input scan", flush=True)
    original = file_hash(master), file_hash(fix)
    sizes = [int(p["size"]) for path in (master, fix) for p in probe(path)["packets"]]
    assert len(set(sizes)) > 1
    described = json.loads(cli(args.binary, "--json", "describe", master, "--expect-codec", "CineForm"))
    assert described["result"]["picture_repair_support"] == "beta", described
    cli(args.binary, "check-donor", master, fix)
    plan, output = splice(args.binary, work, "middle", master, fix, 2, 2, 1, retained=("a:0", "d:0"))
    splice(args.binary, work, "start", master, fix, 0, 1, 0, retained=("a:0", "d:0"))
    splice(args.binary, work, "tail", master, fix, 6, 1, 1, retained=("a:0", "d:0"))

    plain, trim_source = work / "plain.mov", work / "trim-source.mov"
    encode(plain, 3, colour=False)
    encode(trim_source, 4, donor=True, colour=False, edits=True)
    trimmed = write_mutation(work, trim_source, "trimmed", lead_trim)
    splice(args.binary, work, "whole-trimmed", plain, trimmed, 0, 3, 0)
    _, trimmed_output = splice(args.binary, work, "trimmed-master", trimmed, plain, 1, 1, 0)
    def stored(path):
        return [packet["data_hash"] for packet in probe(path, stored=True)["packets"]]
    expected = stored(trimmed)
    expected[2] = stored(plain)[0]
    assert stored(trimmed_output) == expected

    one = work / "one.mov"
    encode(one, 1, donor=True)
    direct = work / "direct.mov"
    cli(args.binary, "-i", master, "-patch", one, "-at", "01:00:00:04", "--dry-run", direct)
    assert not direct.exists()
    cli(args.binary, "-i", master, "-patch", one, "-at", "01:00:00:04", direct)
    expected = display_hashes(master)
    expected[4] = display_hashes(one)[0]
    assert display_hashes(direct) == expected
    print("PASS direct timecode and one-frame donor with matching quantizers", flush=True)

    trailer_control(args.binary, work, master)
    negatives(args.binary, work, master, fix, plan, output, trimmed)
    sound_fixes(args.binary, work / "sound", (0, 4))  # --sound runs every case
    if args.agent:
        agent_roundtrip(args.binary, work, master, fix)
    assert original == (file_hash(master), file_hash(fix))
    print("PASS unchanged inputs and variable packet sizes", sizes, flush=True)


if __name__ == "__main__":
    main()
