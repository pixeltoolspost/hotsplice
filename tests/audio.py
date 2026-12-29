# SPDX-License-Identifier: GPL-3.0-only
"""Check audio patch outputs against independently generated PCM sample values."""
import json
from pathlib import Path
import struct
import subprocess
import sys

binary, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:4])
work.mkdir()
picture = fixtures / "picture-only/numeric.mov"
selected = set(sys.argv[4:])


def run(*args, succeeds=True, **options):
    completed = subprocess.run(args, capture_output=True, timeout=90, **options)
    assert (completed.returncode == 0) == succeeds, (args, completed.stdout, completed.stderr)
    return completed.stdout


def ffmpeg(*args):
    return run("ffmpeg", "-nostdin", "-v", "error", *args)


def samples(channels, frames, variant, fmt):
    values = []
    for frame in range(frames):
        for channel in range(channels):
            value = (variant * 7013 + frame * 81 + channel * 19) % 32001 - 16000
            if fmt.startswith("f"):
                order = "<" if fmt.endswith("le") else ">"
                values.append(struct.pack(order + "f", value / 32768))
            else:
                order = "little" if fmt.endswith("le") else "big"
                values.append(value.to_bytes(int(fmt[1:3]) // 8, order, signed=True))
    return values


def mux(name, values, fmt, channels, *, video=None, rate=48000, timecode=None):
    raw = work / f"{name}.{fmt}"
    raw.write_bytes(b"".join(values))
    output = work / f"{name}.mov"
    audio = ["-f", fmt, "-ar", str(rate), "-ac", str(channels), "-i", raw]
    video_args = ["-i", video] if video else []
    mapping = ["-map", "0:v:0", "-c:v", "copy", "-map", "1:a:0"] if video else ["-map", "0:a:0"]
    clock = ["-timecode", timecode] if timecode else ["-write_tmcd", "0"]
    ffmpeg(*video_args, *audio, *mapping, "-c:a", f"pcm_{fmt}", "-use_editlist", "0", *clock, output)
    return output


def track(path, fmt, index=0):
    return ffmpeg("-i", path, "-map", f"0:a:{index}", "-c:a", f"pcm_{fmt}", "-f", fmt, "pipe:1")


def packet_hashes(path, stream):
    return run("ffprobe", "-v", "error", "-select_streams", stream, "-show_packets",
               "-show_data_hash", "sha256", "-show_entries", "packet=pts,dts,duration,data_hash",
               "-of", "compact", path)


def check_patch(source, donor, output, fmt, expected, *args):
    receipt = json.loads(run(binary, "--json", "-i", source, "-audio", donor, *args, output))["result"]
    assert receipt["cut"] == "hard", receipt
    assert track(output, fmt) == b"".join(expected), output
    assert packet_hashes(source, "v:0") == packet_hashes(output, "v:0")
    assert source.stat().st_size == output.stat().st_size


formats = ("s16le", "s16be", "s24le", "s24be", "s32le", "s32be", "f32le", "f32be")
for channels in (1, 2, 3, 6, 8, 16, 32):
    for fmt in formats:
        name = f"{channels}-{fmt}"
        if selected and name not in selected:
            continue
        original = samples(channels, 125, 1, fmt)
        replacement = samples(channels, 125, 2, fmt)
        donor_fmt = fmt[:-2] + ("le" if fmt.endswith("be") else "be")
        source = mux(f"{name}-source", original, fmt, channels, video=picture)
        donor = mux(f"{name}-donor", samples(channels, 125, 2, donor_fmt), donor_fmt, channels)
        start, donor_start, length = 17, 3, 31
        first_channel = 6 if channels == 16 else channels - 1 if channels == 32 else 0
        channel_count = 2 if channels == 16 else 1 if channels == 32 else channels
        expected = original.copy()
        for frame in range(length):
            for channel in range(channel_count):
                expected[(start + frame) * channels + first_channel + channel] = replacement[(donor_start + frame) * channels + channel]
        targets = f"1.{first_channel + 1}-{first_channel + channel_count}"
        check_patch(source, donor, work / f"{name}-output.mov", fmt, expected, "-map-a", f"{targets}=1.1-{channel_count}",
                    "-at-sample", str(start), "-from-sample", str(donor_start), "-samples", str(length))
        if channels in (1, 2, 6) and fmt == "s24le":
            check_patch(source, donor, work / f"whole-{channels}.mov", fmt, replacement,
                        "-map-a", f"1.1-{channels}=1.1-{channels}")
        print(f"PASS {channels} channels {fmt} with byte-order conversion", flush=True)

fmt = "s24le"
original = samples(2, 8000, 1, fmt)
source = mux("fractional-source", original, fmt, 2, video=fixtures / "29.97-df/minute-1.mov")
wave = work / "donor.wav"
audio = b"".join(samples(2, 31, 2, fmt))
wave.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(audio)) + b"WAVEfmt " +
                 struct.pack("<IHHIIHH", 16, 1, 2, 48000, 288000, 6, 24) +
                 b"data" + struct.pack("<I", len(audio)) + audio)
replacement = samples(2, 31, 2, fmt)
expected = original.copy()
for frame in range(31):
    expected[(1602 + frame) * 2 + 1] = replacement[frame * 2]
check_patch(source, wave, work / "fractional-output.mov", fmt, expected, "-map-a", "1.2=1.1", "-at", "1")
for frame, first_sample in ((2, 3203), (3, 4805), (4, 6406)):
    placed = original.copy()
    for sample in range(31):
        placed[(first_sample + sample) * 2 + 1] = replacement[sample * 2]
    check_patch(source, wave, work / f"fractional-frame-{frame}.mov", fmt, placed,
                "-map-a", "1.2=1.1", "-at", str(frame))
extensible = work / "extensible.wav"
pcm_guid = bytes.fromhex("0100000000001000800000aa00389b71")
extension = struct.pack("<HHIIHHHHI", 0xfffe, 2, 48000, 288000, 6, 24, 22, 24, 3) + pcm_guid
extensible.write_bytes(b"RIFF" + struct.pack("<I", 20 + len(extension) + len(audio)) + b"WAVEfmt " +
                       struct.pack("<I", len(extension)) + extension + b"data" + struct.pack("<I", len(audio)) + audio)
check_patch(source, extensible, work / "extensible-output.mov", fmt, expected, "-map-a", "1.2=1.1", "-at", "1")
named_wave = work / "named.wav"
xml = (b"<BWFXML><TRACK_LIST>"
       b"<TRACK><INTERLEAVE_INDEX>2</INTERLEAVE_INDEX><NAME>Ambience</NAME></TRACK>"
       b"<TRACK><INTERLEAVE_INDEX>1</INTERLEAVE_INDEX><NAME>Dialogue</NAME></TRACK>"
       b"</TRACK_LIST></BWFXML>")
chunk = b"iXML" + struct.pack("<I", len(xml)) + xml + b"\x00" * (len(xml) % 2)
original_wave = wave.read_bytes()
named_wave.write_bytes(b"RIFF" + struct.pack("<I", len(original_wave) + len(chunk) - 8) +
                       b"WAVE" + chunk + original_wave[12:])
described = json.loads(run(binary, "--json", "describe", named_wave))["result"]
assert described["channel_names"] == ["Dialogue", "Ambience"], described
check_patch(source, named_wave, work / "named-output.mov", fmt, expected, "-map-a", "1.2=1.1", "-at", "1")
for mapping in ("1.3=1.1", "1.1=1.1,1.1=1.2", "1.1-2=1.1"):
    output = work / "refused.mov"
    run(binary, "-i", source, "-audio", wave, "-map-a", mapping, "-at-sample", "0", output, succeeds=False)
    assert not output.exists()
print("PASS fractional frame placement, WAVE input and invalid channel routes", flush=True)

fmt_chunk = b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, 48000, 288000, 6, 24)
for kind in (b"RF64", b"BW64"):
    path = work / f"donor-{kind.decode()}.wav"
    riff_size = 4 + 36 + len(fmt_chunk) + 8 + len(audio)
    path.write_bytes(kind + b"\xff" * 4 + b"WAVEds64" +
                     struct.pack("<IQQQI", 28, riff_size, len(audio), 31, 0) + fmt_chunk +
                     b"data" + b"\xff" * 4 + audio)
    check_patch(source, path, work / f"{kind.decode()}-output.mov", fmt, expected, "-map-a", "1.2=1.1", "-at", "1")

clocked = mux("short-clock-master", original, fmt, 2, video=picture, timecode="01:00:00:22")
movie = bytearray(clocked.read_bytes())
movie_scale = struct.unpack_from(">I", movie, movie.rindex(b"mvhd") + 16)[0]
clock_scale = struct.unpack_from(">I", movie, movie.rindex(b"mdhd") + 16)[0]
assert clock_scale % 24 == 0
for atom, offset, value in ((b"tkhd", 20, (movie_scale + 23) // 24),
                            (b"mdhd", 16, clock_scale // 24), (b"stts", 12, clock_scale // 24)):
    struct.pack_into(">I", movie, movie.rindex(atom) + 4 + offset, value)
clocked.write_bytes(movie)
clock_origin = (3600 * 24 + 22) * 2000
for name, start in (("inside", 25), ("outside", 2100)):
    bwf = work / f"bwf-{name}.wav"
    bext = b"bext" + struct.pack("<I", 346) + bytes(338) + struct.pack("<Q", clock_origin + start)
    wave_data = wave.read_bytes()
    bwf.write_bytes(b"RIFF" + struct.pack("<I", len(wave_data) + len(bext) - 8) + b"WAVE" + bext + wave_data[12:])
    target = work / f"bwf-{name}.mov"
    expected = original.copy()
    for frame in range(31):
        expected[(start + frame) * 2 + 1] = replacement[frame * 2]
    if name == "inside":
        check_patch(clocked, bwf, target, fmt, expected, "-map-a", "1.2=1.1", "-at", "bext")
    else:
        run(binary, "-i", clocked, "-audio", bwf, "-map-a", "1.2=1.1", "-at", "bext", target, succeeds=False)
        assert not target.exists()
        check_patch(clocked, bwf, target, fmt, expected, "-map-a", "1.2=1.1", "-at-sample", str(start))
    assert packet_hashes(clocked, "d:0") == packet_hashes(target, "d:0")
print("PASS RF64, BW64, and BWF placement with short linked-clock refusal", flush=True)

second = samples(2, 8000, 3, fmt)
second_donor = mux("second-track", second, fmt, 2)
multitrack = work / "multitrack.mov"
ffmpeg("-i", source, "-i", second_donor, "-map", "0:v:0", "-map", "0:a:0", "-map", "1:a:0",
       "-c", "copy", "-use_editlist", "0", "-write_tmcd", "0", multitrack)
target = work / "multitrack-output.mov"
expected_second = second.copy()
for frame in range(31):
    expected_second[(7 + frame) * 2] = replacement[frame * 2 + 1]
run(binary, "-i", multitrack, "-audio", wave, "-map-a", "2.1=1.2", "-at-sample", "7", target)
assert track(target, fmt, 0) == b"".join(original)
assert track(target, fmt, 1) == b"".join(expected_second)
assert packet_hashes(multitrack, "v:0") == packet_hashes(target, "v:0")
for mismatch, mismatch_fmt, rate in (("rate", fmt, 44100), ("depth", "s16le", 48000)):
    wrong = mux(f"wrong-{mismatch}", samples(2, 31, 2, mismatch_fmt), mismatch_fmt, 2, rate=rate)
    output = work / f"wrong-{mismatch}-output.mov"
    run(binary, "-i", multitrack, "-audio", wrong, "-map-a", "2.1=1.2", "-at-sample", "7", output, succeeds=False)
    assert not output.exists()
print("PASS multiple audio tracks, unchanged stem, and format refusals", flush=True)

for rate in (44100, 96000):
    master_at_rate = mux(f"rate-{rate}-master", original, fmt, 2, video=picture, rate=rate)
    donor_at_rate = mux(f"rate-{rate}-donor", replacement, fmt, 2, rate=rate)
    expected = original.copy()
    expected[6:6 + len(replacement)] = replacement
    check_patch(master_at_rate, donor_at_rate, work / f"rate-{rate}-output.mov", fmt, expected,
                "-map-a", "1.1-2=1.1-2", "-at-sample", "3")
    print(f"PASS {rate} Hz PCM", flush=True)

for track_count in (8, 16):
    source_many = work / f"{track_count}-tracks.mov"
    mapping = ["-map", "0:v:0"] + ["-map", "1:a:0"] * track_count
    ffmpeg("-i", picture, "-i", second_donor, *mapping, "-c", "copy",
           "-use_editlist", "0", "-write_tmcd", "0", source_many)
    output = work / f"{track_count}-tracks-output.mov"
    run(binary, "-i", source_many, "-audio", wave, "-map-a", f"{track_count}.1=1.2",
        "-at-sample", "7", output)
    assert track(output, fmt, track_count - 1) == b"".join(expected_second)
    assert packet_hashes(source_many, "v:0") == packet_hashes(output, "v:0")
    for index in range(track_count - 1):
        assert track(output, fmt, index) == b"".join(second), (track_count, index)
    print(f"PASS {track_count} audio tracks and untouched stems", flush=True)
