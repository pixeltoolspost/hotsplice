# SPDX-License-Identifier: GPL-3.0-only
"""Repair HDR10 ProRes and DNxHR MOVs. FFmpeg writes the HDR10 tags and reads them back independently."""
import json
from pathlib import Path
import struct
import subprocess
import sys

sys.dont_write_bytecode = True
from dnx_mov import box, boxes, call, child, cli, display_hashes, file_hash, label_pictures, probe, video_chain, write_mutation

DISPLAY = "G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,50)"
MDCV = struct.pack(">8H2I", 13250, 34500, 7500, 3000, 34000, 16000, 15635, 16450, 10000000, 50)
CLLI = struct.pack(">2H", 1000, 400)
COLR = b"nclc" + struct.pack(">3H", 9, 16, 9)
CASES = {
    "prores-hq": ("prores_ks", "3", "yuv422p10le", "24"),
    "prores-4444": ("prores_ks", "4", "yuv444p10le", "24000/1001"),
    "dnxhr-hqx": ("dnxhd", "dnxhr_hqx", "yuv422p10le", "24"),
    "dnxhr-444": ("dnxhd", "dnxhr_444", "yuv444p10le", "25"),
}


def extensions(data):
    """HDR and color atoms in the picture's sample entry, by a separate parser."""
    start = video_chain(data)[-1][2] + 8
    end = start + struct.unpack_from(">I", data, start)[0]
    found, at = {}, start+86
    while at+8 <= end:
        size, kind = struct.unpack_from(">I4s", data, at)
        if size < 8:
            break
        found[kind] = (at+8, at+size)
        at += size
    return found


def hdr_source(path, rate, frames, donor):
    picture = "smptehdbars" if donor else "testsrc2"
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"{picture}=s=1920x1080:r={rate}",
         "-frames:v", frames, "-vf", "setparams=color_primaries=bt2020:color_trc=smpte2084:colorspace=bt2020nc"
         + (",noise=alls=3:allf=t:all_seed=9" if donor else ""),
         "-c:v", "libx265", "-pix_fmt", "yuv420p10le", "-x265-params",
         f"log-level=none:hdr10=1:master-display={DISPLAY}:max-cll=1000,400", path)


def encode(work, name, case, frames, donor=False):
    codec, profile, pixels, rate = case
    source, path = work / f"{name}-source.mov", work / f"{name}.mov"
    hdr_source(source, rate, frames, donor)
    call("ffmpeg", "-n", "-nostdin", "-v", "error", "-i", source, "-f", "lavfi", "-i", "sine=f=440:r=48000:d=2",
         "-map", "0:v", "-map", "1:a", "-shortest", "-c:v", codec, "-profile:v", profile, "-pix_fmt", pixels,
         "-c:a", "pcm_s24le", "-ac", 2, "-movflags", "+write_colr", "-timecode", "01:00:00:00",
         "-movie_timescale", rate.split("/")[0], "-use_editlist", 0, path)
    if codec == "dnxhd":
        # FFmpeg tags the MOV Rec.2020 but leaves the coding units Rec.709. Resolve writes both.
        label_pictures(path, volume=1)
    data = path.read_bytes()
    found = {kind: data[slice(*span)] for kind, span in extensions(data).items()}
    assert (found[b"colr"][:10], found[b"mdcv"], found[b"clli"]) == (COLR, MDCV, CLLI), found
    return path


def side_data(path):
    stream = json.loads(call("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_streams", "-of", "json", path))["streams"][0]
    return {key: stream.get(key) for key in ("color_primaries", "color_transfer", "color_space", "color_range",
                                             "side_data_list")}


def set_bytes(kind, offset, value):
    def change(data):
        at = extensions(data)[kind][0] + offset
        data[at:at+len(value)] = value
    return change


def drop(kind):
    # A renamed "free" box would be refused as an unknown field, so rebuild without the atom.
    def change(data):
        start, end = extensions(data)[kind]
        chain = [node[1] for node in video_chain(data)] + [video_chain(data)[-1][2]+8]
        for at in chain:
            struct.pack_into(">I", data, at, struct.unpack_from(">I", data, at)[0] - (end-start+8))
        del data[start-8:end]
    return change


def add(kind, payload):
    def change(data):
        extra = box(kind, payload)
        at = extensions(data)[b"colr"][0] - 8
        for node in [node[1] for node in video_chain(data)] + [video_chain(data)[-1][2]+8]:
            struct.pack_into(">I", data, node, struct.unpack_from(">I", data, node)[0] + len(extra))
        data[at:at] = extra
    return change


def repair(binary, work, name, case):
    master, fix = encode(work, f"{name}-master", case, 8), encode(work, f"{name}-fix", case, 3, True)
    before = file_hash(master), file_hash(fix)
    described = json.loads(cli(binary, "--json", "describe", master))["result"]
    picture = described["picture"]
    assert described["has_hdr_signaling"] and (picture["max_content_light_level"],
            picture["max_frame_average_light_level"]) == (1000, 400), described
    assert picture["mastering_display"] == "P3-D65, 1000 nits maximum, 0.005 nits minimum", picture
    note = b"MaxCLL 1000 and MaxFALL 400 describe the old picture."
    assert note in cli(binary, "check-donor", master, fix)
    preview = work / f"{name}-preview.mov"
    for start in (3, 0):
        assert note in cli(binary, "splice", "--dry-run", "-i", master, "-patch", fix, "-at", start, preview)
    assert not preview.exists()

    expected = display_hashes(master)[:3] + display_hashes(fix) + display_hashes(master)[6:]
    plan, output = work / f"{name}.json", None
    plan.write_bytes(cli(binary, "plan", master, fix, 3, 6, 0))
    def native(path):
        return [line.rsplit(b",", 1)[1] for line in call("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path,
                "-map", "0:v:0", "-pix_fmt", "+", "-f", "framemd5", "-").splitlines() if not line.startswith(b"#")]
    for flags in ([], ["--full-decode"]):
        output = work / f"{name}-output{len(flags)}.mov"
        cli(binary, "apply", *flags, plan, output)
        cli(binary, "verify", *flags, plan, output)
        assert display_hashes(output) == expected
        assert side_data(output) == side_data(master) and len(side_data(output)["side_data_list"]) == 2
        data, original = output.read_bytes(), master.read_bytes()
        entries = [content[slice(*video_chain(content)[-1][2:])] for content in (data, original)]
        assert entries[0] == entries[1], name
        for stream in ("a:0", "d:0"):
            assert [p["data_hash"] for p in probe(output, stream)["packets"]] == [
                p["data_hash"] for p in probe(master, stream)["packets"]], stream
    pictures = native(master), native(fix)
    assert native(output) == pictures[0][:3] + pictures[1] + pictures[0][6:], name

    # Each mismatch is refused by plan and check-donor, in words that name the setting.
    mismatches = {
        "primaries": (set_bytes(b"colr", 4, b"\0\x0c"), "Set the color primaries to Rec.2020"),
        "transfer": (set_bytes(b"colr", 6, b"\0\x12"), "Set the transfer function to PQ"),
        "peak": (set_bytes(b"mdcv", 16, struct.pack(">I", 40000000)), "Set the HDR mastering display setting to"),
        "display-gamut": (set_bytes(b"mdcv", 0, struct.pack(">6H", 8500, 39850, 6550, 2300, 35400, 14600)),
                          "Your master: HDR mastering display setting (P3-D65"),
        "max-cll": (set_bytes(b"clli", 0, struct.pack(">H", 999)), "Your master: HDR content light level setting (MaxCLL 1000 and MaxFALL 400)"),
        "max-fall": (set_bytes(b"clli", 2, struct.pack(">H", 399)), "Your master: HDR content light level setting (MaxCLL 1000 and MaxFALL 400)"),
        "no-mastering": (drop(b"mdcv"), "Your fix: no HDR mastering display setting"),
        "no-light-level": (drop(b"clli"), "Your fix: no HDR content light level setting"),
        "no-color": (drop(b"colr"), "no color tag" if case[0] == "prores_ks" else "colour volume"),
    }
    for label, (mutate, reason) in mismatches.items():
        wrong = write_mutation(work, fix, f"{name}-{label}", mutate)
        cli(binary, "plan", master, wrong, 3, 6, 0, refuses=reason)
        checked = json.loads(call(binary, "--json", "check-donor", master, wrong, refuses=reason[:20]))
        assert checked["result"]["compatible"] is False and reason in checked["result"]["reason"], checked
        denied = work / f"{name}-denied.mov"
        cli(binary, "splice", "-i", master, "-patch", wrong, "-at", 3, denied, refuses=reason)
        assert not denied.exists()
    extra = write_mutation(work, master, f"{name}-sdr-master", drop(b"clli"))
    cli(binary, "plan", extra, fix, 3, 6, 0, refuses="Turn off the HDR content light level setting")
    unknown = write_mutation(work, master, f"{name}-unmeasured", set_bytes(b"clli", 0, bytes(4)))
    assert b"describe the old picture" not in cli(binary, "describe", unknown)
    dolby = write_mutation(work, master, f"{name}-dolby", add(b"dvvC", bytes([1, 0]) + bytes(22)))
    cli(binary, "inspect", dolby, refuses="dvvC")

    # Verification refuses an output whose HDR values changed after it was written.
    for label, mutate in {key: mismatches[key][0] for key in ("primaries", "peak", "max-cll", "max-fall")}.items():
        changed = write_mutation(work, output, f"{name}-altered-{label}", mutate)
        for flags in ([], ["--full-decode"]):
            assert subprocess.run([binary, "verify", *flags, plan, changed], capture_output=True).returncode, label
    assert (file_hash(master), file_hash(fix)) == before
    print("PASS HDR10", name, flush=True)


def main():
    binary, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    work.mkdir()
    for name, case in CASES.items():
        if not sys.argv[3:] or name in sys.argv[3:]:
            repair(binary, work, name, case)


if __name__ == "__main__":
    main()
