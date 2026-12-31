# SPDX-License-Identifier: GPL-3.0-only
"""Check real ProRes inputs and exact replacement packets with an independent probe."""
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

binary, resolve, one_frame, synthetic_master, videotoolbox, cross_donor, large, work = (
    Path(arg).resolve() for arg in sys.argv[1:])
work.mkdir()


def run(*args):
    result = subprocess.run([str(arg) for arg in args], capture_output=True, timeout=120)
    assert result.returncode == 0, (args, result.returncode, result.stderr.decode(errors="replace"))
    return result.stdout


def packet_hashes(path, selector):
    listing = run("ffprobe", "-v", "error", "-select_streams", selector, "-show_packets",
                  "-show_data_hash", "sha256", "-show_entries", "packet=data_hash", "-of", "json", path)
    return [packet["data_hash"] for packet in json.loads(listing)["packets"]]


def frame_hashes(path):
    listing = run("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:v:0",
                  "-c:v", "rawvideo", "-threads:v", "1", "-f", "framehash", "-")
    return [line.rsplit(b",", 1)[-1].strip() for line in listing.splitlines() if not line.startswith(b"#")]


def check_splice(master, donor, first, count, workfile):
    plan = workfile.with_suffix(".json")
    plan.write_bytes(run(binary, "plan", master, donor, first, first + count, 0))
    run(binary, "apply", "--full-decode", plan, workfile)
    run(binary, "verify", "--full-decode", plan, workfile)
    original = packet_hashes(master, "v:0")
    patch = packet_hashes(donor, "v:0")
    actual = packet_hashes(workfile, "v:0")
    assert actual == original[:first] + patch[:count] + original[first + count:]
    original = frame_hashes(master)
    patch = frame_hashes(donor)
    assert frame_hashes(workfile) == original[:first] + patch[:count] + original[first + count:]
    for stream in ("a:0", "d:0"):
        assert packet_hashes(workfile, stream) == packet_hashes(master, stream), stream


master = resolve / "hq-24/input.mov"
donor = resolve / "hq-24-donor/input.mov"
checks = {folder.name: folder / "input.mov" for folder in resolve.iterdir()
          if (folder / "input.mov").is_file() and not folder.name.startswith("dnxhr")}
assert len(checks) == 10, checks
checks.update({"one-frame": one_frame, "videotoolbox": videotoolbox, "8k": large})
for name, fixture in sorted(checks.items()):
    expected = len(packet_hashes(fixture, "v:0"))
    before = hashlib.sha256(fixture.read_bytes()).hexdigest()
    assert json.loads(run(binary, "--verbose", "inspect", fixture))["frames"] == expected
    assert hashlib.sha256(fixture.read_bytes()).hexdigest() == before
    print(f"PASS inspect {name}: {expected} frames and input unchanged", flush=True)

for first in (0, 27, 53):
    check_splice(master, donor, first, 3, work / f"resolve-{first}.mov")
    print(f"PASS Resolve splice at {first}: exact picture, PCM and timecode packets", flush=True)

check_splice(synthetic_master, one_frame, 72, 1, work / "one-frame-replacement.mov")
check_splice(one_frame, synthetic_master, 0, 1, work / "fixed-size-output.mov")
print("PASS fixed-size video as both donor and master", flush=True)

check_splice(master, cross_donor, 20, 3, work / "resolve-cross-encoder.mov")
print("PASS FFmpeg ProRes patch into Resolve master", flush=True)

picture = work / "picture-only.mov"
run("ffmpeg", "-n", "-nostdin", "-v", "error", "-i", cross_donor, "-map", "0:v:0",
    "-c", "copy", "-write_tmcd", "0", "-movflags", "+write_colr",
    "-movie_timescale", "24000", "-use_editlist", "0", picture)
assert packet_hashes(picture, "v:0") == packet_hashes(cross_donor, "v:0")
assert packet_hashes(picture, "a:0") == packet_hashes(picture, "d:0") == []
description = json.loads(run(binary, "--verbose", "inspect", picture))
assert description["pcm_frames"] == description["timecode_timescale"] == 0
check_splice(master, picture, 20, 3, work / "picture-only-patched.mov")
assert (work / "picture-only-patched.mov").read_bytes() == (work / "resolve-cross-encoder.mov").read_bytes()
print("PASS picture-only donor keeps the master PCM and timecode", flush=True)

oversized = work / "oversized-metadata.mov"
metadata_size = 256 * 1024 * 1024 + 1
with oversized.open("xb") as stream:
    stream.write(struct.pack(">I4s", metadata_size, b"moov"))
    stream.seek(metadata_size - 1)
    stream.write(b"\0")
refused = subprocess.run([binary, "inspect", oversized], capture_output=True, timeout=30)
assert refused.returncode and b"metadata size limit" in refused.stderr, refused.stderr
print("PASS metadata above the byte limit refused before reading the atom", flush=True)

# A separate input inode allows a different frame range of the fixture to
# serve as donor. That exercises both sample descriptions and decoder paths.
for name, original in (
    ("videotoolbox", videotoolbox),
    ("8k", large),
    ("vertical", checks["hq-vertical"]),
):
    patch = work / f"{name}-source.mov"
    shutil.copyfile(original, patch)
    check_splice(original, patch, 1, 1, work / f"{name}-patched.mov")
    print(f"PASS {name} splice: exact picture, PCM and timecode packets", flush=True)


# Resolve rounds sound up to the next movie clock tick and the movie duration down.
def durations(data):
    fields = {}
    for name, movie_offset in ((b"mvhd", 16), (b"tkhd", 20), (b"elst", 8)):
        at = data.find(b"moov")
        while (at := data.find(name, at + 1)) >= 0:
            assert data[at + 4] == 0
            fields.setdefault(name.decode(), []).append(at + 4 + movie_offset)
    return fields


def with_duration(name, source, positions, value):
    data = bytearray(source)
    for position in positions:
        struct.pack_into(">I", data, position, value)
    path = work / name
    path.write_bytes(data)
    return path


def refusal(*args):
    result = subprocess.run([str(arg) for arg in (binary, *args)], capture_output=True, timeout=30)
    assert result.returncode and not result.stdout, result
    return result.stderr.decode()


def headers(path):
    data = path.read_bytes()
    boxes = []
    for name, field in (("mvhd", 16), ("tkhd", 20), ("elst", 8)):
        for at in durations(data)[name]:
            start = at - field - 8
            boxes.append(data[start:start + struct.unpack_from(">I", data, start)[0]])
    return boxes


encoded = work / "rounding-encoded.mov"
run("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=30000/1001,trim=end_frame=60",
    "-f", "lavfi", "-i", "anoisesrc=r=48000:c=white:seed=4:d=3,aformat=channel_layouts=stereo,atrim=end_sample=96097",
    "-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le", "-c:a", "pcm_s24le",
    "-timecode", "01:00:00;00", "-movie_timescale", "24000", encoded)
source = encoded.read_bytes()
fields = durations(source)
assert len(fields["tkhd"]) == len(fields["elst"]) == 3 and len(fields["mvhd"]) == 1, fields
read = lambda position: struct.unpack_from(">I", source, position)[0]
assert [read(at) for at in fields["tkhd"]] == [48048, 48049, 48048], [read(at) for at in fields["tkhd"]]
rounded = with_duration("rounded.mov", source, fields["mvhd"], 48048)
rounded_donor = work / "rounded-donor.mov"
shutil.copyfile(rounded, rounded_donor)
for first in (0, 30, 57):
    check_splice(rounded, rounded_donor, first, 3, work / f"rounded-{first}.mov")
    assert headers(work / f"rounded-{first}.mov") == headers(rounded)

noise = work / "rounded-sound.wav"
run("ffmpeg", "-n", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
    "anoisesrc=r=48000:c=pink:seed=9:d=3,aformat=channel_layouts=stereo,atrim=end_sample=97", "-c:a", "pcm_s24le", noise)
sound_fixed = work / "rounded-sound.mov"
run(binary, "-i", rounded, "-audio", noise, "-map-a", "1.1-2=1.1-2", "-at-sample", "96000", sound_fixed)
pcm = lambda path: run("ffmpeg", "-nostdin", "-v", "error", "-ignore_editlist", "1", "-i", path,
                       "-map", "0:a:0", "-c", "copy", "-f", "s24le", "-")
assert len(pcm(rounded)) == 96097 * 6
assert pcm(sound_fixed) == pcm(rounded)[:96000 * 6] + noise.read_bytes()[-97 * 6:]
assert headers(sound_fixed) == headers(rounded)
for stream in ("v:0", "d:0"):
    assert packet_hashes(sound_fixed, stream) == packet_hashes(rounded, stream)
print("PASS sound rounded up by one movie tick: exact picture, last PCM sample and duration headers", flush=True)

base = rounded.read_bytes()
for index, name in enumerate(("picture", "sound", "timecode")):
    late = 48050 if name == "sound" else 48049
    path = with_duration(f"late-{name}.mov", base, (fields["tkhd"][index], fields["elst"][index]), late)
    reason = f"The {name} track runs past the end of the movie. Export the movie again so its tracks end together."
    assert refusal("describe", path).strip() == f"hotsplice: {reason}"
    repair = ("-i", path, "-patch", rounded_donor, "-at", "0", work / "never-written.mov")
    assert refusal(*repair).strip() == f"hotsplice: Hot/Splice can't use this master. {reason}"
    assert not (work / "never-written.mov").exists()
short = with_duration("short-sound.mov", base, (fields["tkhd"][1], fields["elst"][1]), 48047)
assert "The track header duration differs from its sample timing" in refusal("describe", short)
flags = bytearray(base)
flags[fields["tkhd"][0] - 17] |= 0x10
flagged = work / "reserved-flag.mov"
flagged.write_bytes(flags)
assert "Reason: unsupported track header. In your editing app, export" in refusal("describe", flagged)
assert "can't use this master. Reason: unsupported track header. In your editing app, export" in refusal(
    "-i", flagged, "-patch", rounded_donor, "-at", "0", work / "never-written.mov")
print("PASS later tracks, inconsistent sound and unsupported header flags refused with the reason", flush=True)
