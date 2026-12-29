# SPDX-License-Identifier: GPL-3.0-only
"""Phase 3 edit-list, clock and fade controls with external PCM checks."""
from fractions import Fraction
import json
from pathlib import Path
import re
import struct
import subprocess
import sys

binary, evidence, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:5])
work.mkdir()
audit = evidence / "audit-2026-12-28/phase3-c9be72d"
phase = evidence / "format-expansion-plan-2026-12-28/phase-3/audio-final"
master = phase / "2-s16le-source.mov"


def command(*args, ok=True):
    result = subprocess.run(args, capture_output=True, timeout=60)
    assert (result.returncode == 0) == ok, (args, result.stdout, result.stderr)
    return result


def apply(name, target, donor, *args, ok=True):
    output = work / f"{name}.mov"
    result = command(binary, "--json", "-i", target, "-audio", donor, *args, output, ok=ok)
    assert output.exists() == ok
    return output, json.loads(result.stdout)


def pcm(path, raw=False):
    return command("ffmpeg", "-nostdin", "-v", "error", "-ignore_editlist", str(int(raw)),
                   "-i", path, "-map", "0:a:0", "-f", "s16le", "-").stdout


def hidden_donor():
    source = audit / "edits-local/edit1.mov"
    apply("hidden-last", master, source, "-at-sample", "0", "-from-sample", "86399", "-samples", "1", ok=False)
    apply("cross-hidden", master, source, "-at-sample", "0", "-from-sample", "47999", "-samples", "2", ok=False)
    for name, options in (("default-end", ()), ("explicit-end", ("-samples", "1"))):
        output, receipt = apply(name, master, source, "-at-sample", "0", "-from-sample", "47999", *options)
        assert receipt["result"]["edits"][0]["end_sample_exclusive"] == 1
        assert pcm(output) == struct.pack("<hh", 100, 101) + pcm(master)[4:]


def hidden_destination():
    before = work / "coarse-master.mov"
    source = audit / "edits-local/edit1.mov"
    command("ffmpeg", "-nostdin", "-v", "error", "-i", fixtures / "master.mov",
            "-ignore_editlist", "1", "-i", source, "-map", "0:v:0", "-map", "1:a:0",
            "-c", "copy", "-movie_timescale", "1", "-use_editlist", "1", "-write_tmcd", "0", before)
    data = bytearray(before.read_bytes())
    for box, offset in ((b"tkhd", 24), (b"elst", 12)):
        struct.pack_into(">I", data, data.rindex(box) + offset, 1)
    before.write_bytes(data)
    donor = phase / "2-s16le-donor.mov"
    apply("hidden-destination", before, donor, "-at-sample", "48000", "-samples", "1", ok=False)
    apply("cross-destination", before, donor, "-at-sample", "47999", "-samples", "2", ok=False)
    output, _ = apply("visible-destination", before, donor, "-at-sample", "47999", "-samples", "1")
    original = pcm(before, raw=True)
    offset = 47999 * 4
    assert pcm(output, raw=True) == original[:offset] + pcm(donor)[:4] + original[offset+4:]


def rounded_bwf():
    directory = audit / "layout-local"
    for duration in (41, 42, 64000):
        for sample in (1968, 1999):
            _, receipt = apply(f"bwf-{duration}-{sample}", directory / f"clock{duration}.mov",
                               directory / f"bwf{sample}-{duration}.wav", "-map-a", "1.2=1.1", "-at", "bext")
            assert receipt["result"]["edits"][0]["first_sample"] == sample
        apply(f"outside-clock-{duration}", directory / f"clock{duration}.mov",
              directory / f"bwf2000-{duration}.wav", "-map-a", "1.2=1.1", "-at", "bext", ok=False)


def channel_guidance():
    layout = audit / "layout-local"
    _, receipt = apply("layout-mismatch", layout / "source-113.mov", layout / "donor-114.mov", ok=False)
    message = receipt["message"]
    assert "L/R/C" in message and "C/L/R" in message, message
    assert "-map-a 1.1-2=1.2-3 -map-a 1.3=1.1" in message, message
    _, receipt = apply("unmapped-tracks", phase / "8-tracks.mov", layout / "donor-114.mov", ok=False)
    message = receipt["message"]
    assert all(f"Master track {i}:" in message for i in range(1, 9)), message
    assert "Donor track 1: C/L/R." in message and "Use -map-a" in message, message



def wave_presentation():
    source = (phase / "donor.wav").read_bytes()
    for tag, content in ((b"fact", struct.pack("<I", 1)), (b"plst", struct.pack("<I", 0))):
        chunk = tag + struct.pack("<I", len(content)) + content
        path = work / f"invalid-{tag.decode()}.wav"
        path.write_bytes(b"RIFF" + struct.pack("<I", len(source)+len(chunk)-8) + b"WAVE" + chunk + source[12:])
        apply(f"invalid-{tag.decode()}", phase / "fractional-source.mov", path,
              "-map-a", "1.2=1.1", "-at-sample", "0", ok=False)
    for kind in ("RF64", "BW64"):
        data = bytearray((phase / f"donor-{kind}.wav").read_bytes())
        struct.pack_into("<Q", data, 36, 1)
        path = work / f"invalid-count-{kind}.wav"
        path.write_bytes(data)
        apply(f"invalid-count-{kind}", phase / "fractional-source.mov", path,
              "-map-a", "1.2=1.1", "-at-sample", "0", ok=False)


def faded():
    donor = phase / "2-s16le-donor.mov"
    original = pcm(master)
    payload = pcm(donor)
    start, length, fade = 5, 11, 4
    options = ("-map-a", "1.2=1.1", "-at-sample", str(start), "-samples", str(length), "--fade", str(fade))
    dry_output = work / "fade-preview.mov"
    preview = command(binary, "--json", "audio", "-i", master, "-audio", donor,
                      *options, "--dry-run", dry_output)
    assert preview.returncode == 0 and not dry_output.exists(), preview.stderr
    before = json.loads(preview.stdout)["result"]
    output, receipt = apply("faded", master, donor, *options)
    assert "cancel each other" in before["fade_caution"]
    assert before["edits"] == receipt["result"]["edits"], (before,receipt)
    expected = bytearray(original)
    for index in range(length):
        weight = min(Fraction(index, fade-1), Fraction(length-1-index, fade-1), 1)
        at = (start + index) * 4 + 2
        a = struct.unpack_from("<h", original, at)[0]
        b = struct.unpack_from("<h", payload, index * 4)[0]
        struct.pack_into("<h", expected, at, round(a * (1-weight) + b * weight))
    assert pcm(output) == expected, receipt
    assert receipt["result"]["cut"] == "linear-fade", receipt
    assert receipt["result"]["edits"][0]["fade_windows"] == [
        {"first_sample": 5, "end_sample_exclusive": 9}, {"first_sample": 12, "end_sample_exclusive": 16}
    ]
    assert receipt["result"]["edits"][0]["processed_sample_words"] == 8
    edge, proof = apply("fade-at-edge", master, donor, "-map-a", "1.2=1.1", "-at-sample", "0",
                        "-samples", "11", "-xfade-samples", "3")
    expected = bytearray(original)
    for index in range(length):
        weight = min(Fraction(length-1-index, 2), 1)
        at = index * 4 + 2
        a = struct.unpack_from("<h", original, at)[0]
        b = struct.unpack_from("<h", payload, index * 4)[0]
        struct.pack_into("<h", expected, at, round(a * (1-weight) + b * weight))
    assert pcm(edge) == expected
    assert proof["result"]["edits"][0]["fade_windows"] == [{"first_sample": 8, "end_sample_exclusive": 11}]
    apply("overlap", master, donor, "-at-sample", "5", "-samples", "11", "--fade", "6", ok=False)
    apply("no-seam", master, donor, "--fade", "2", ok=False)

    source32 = phase / "2-s32le-source.mov"
    values = [(1 << 31)-1, -(1 << 31)] * 6
    body = struct.pack("<" + "i" * len(values), *values)
    wave32 = work / "full-scale.wav"
    wave32.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(body)) + b"WAVEfmt " +
                       struct.pack("<IHHIIHH", 16, 1, 1, 48000, 192000, 4, 32) +
                       b"data" + struct.pack("<I", len(body)) + body)
    mixed, _ = apply("full-scale", source32, wave32, "-map-a", "1.2=1.1", "-at-sample", "5", "--fade", "3")
    original32 = command("ffmpeg", "-v", "error", "-i", source32, "-map", "0:a:0", "-f", "s32le", "-").stdout
    mixed32 = command("ffmpeg", "-v", "error", "-i", mixed, "-map", "0:a:0", "-f", "s32le", "-").stdout
    expected32 = bytearray(original32)
    for index, donor32 in enumerate(values):
        weight = min(Fraction(index, 2), Fraction(len(values)-1-index, 2), 1)
        offset = (5 + index) * 8 + 4
        master32 = struct.unpack_from("<i", original32, offset)[0]
        struct.pack_into("<i", expected32, offset, round(master32 * (1-weight) + donor32 * weight))
    assert mixed32 == expected32


def meter_reference():
    reference = work / "reference-tone.mov"
    donor = work / "reference-donor.wav"
    command("ffmpeg", "-nostdin", "-v", "error", "-i", fixtures / "master.mov", "-f", "lavfi",
            "-i", "aevalsrc=0.10*sin(2*PI*1000*t)|0.08*sin(2*PI*880*t):s=48000:d=2:c=stereo",
            "-map", "0:v:0", "-map", "1:a:0", "-c:v", "copy", "-c:a", "pcm_s16le",
            "-t", "2", reference)
    command("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
            "sine=frequency=660:sample_rate=48000:duration=1", "-af", "volume=2",
            "-c:a", "pcm_s16le", donor)
    output, result = apply("metered", reference, donor, "-map-a", "1.2=1.1",
                           "-at-sample", "10001", "--fade", "480")
    metrics = result["result"]["edits"][0]["programme_levels"]
    for filename, key in ((reference, "master"), (output, "output")):
        ffmpeg = command("ffmpeg", "-nostdin", "-hide_banner", "-i", filename,
                         "-map", "0:a:0", "-af", "ebur128=peak=true", "-f", "null", "-")
        log = ffmpeg.stderr.decode()
        lufs = float(re.findall(r"I:\s+(-?[0-9.]+) LUFS", log)[-1])
        peak = float(re.findall(r"Peak:\s+(-?[0-9.]+) dBFS", log)[-1])
        actual = metrics[key]
        assert actual["loudness_status"] == "measured", actual
        assert abs(actual["integrated_lufs"] - lufs) <= 0.15, (actual, lufs)
        assert abs(max(ch["dbtp"] for ch in actual["true_peaks"]) - peak) <= 0.30, (actual, peak)
    assert metrics["delta_lu"] == metrics["output"]["integrated_lufs"] - metrics["master"]["integrated_lufs"]


for check in (hidden_donor, hidden_destination, rounded_bwf, channel_guidance, wave_presentation, faded, meter_reference):
    if len(sys.argv) == 5 or check.__name__ in sys.argv[5:]:
        check()
        print("PASS", check.__name__, flush=True)
