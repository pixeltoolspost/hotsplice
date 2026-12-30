# SPDX-License-Identifier: GPL-3.0-only
"""Generate controls with system FFmpeg 9.0.2 and exercise the MXF CLI."""

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys


@dataclass(frozen=True)
class Klv:
    key: bytes
    start: int
    value: int
    end: int


def klvs(data):
    pos = 0
    while pos < len(data):
        first = data[pos + 16]
        length = first & 127 if first & 128 else 0
        value = pos + 17 + length
        size = int.from_bytes(data[pos + 17:value], "big") if length else first
        yield Klv(data[pos:pos + 16], pos, value, value + size)
        pos = value + size
    assert pos == len(data)


def property_offset(data, klv, tag):
    pos = klv.value
    while pos < klv.end:
        key, length = struct.unpack_from(">HH", data, pos)
        if key == tag:
            return pos + 4
        pos += 4 + length
    raise AssertionError(hex(tag))


WRITE_BUILD = "--write-build" in sys.argv


def command(*args, error=None):
    proc = subprocess.run([str(arg) for arg in args], capture_output=True, text=True, timeout=60)
    assert "Sanitizer" not in proc.stderr and "runtime error:" not in proc.stderr, proc.stderr
    if error is None:
        assert proc.returncode == 0, (args, proc.stdout, proc.stderr)
    else:
        assert proc.returncode > 0 and error in proc.stdout + proc.stderr, (args, proc.stdout, proc.stderr)
    return proc.stdout


def encode(path, codec, rate, timecode, picture_only=True, atom=False):
    sound = [] if picture_only else ["-f", "lavfi", "-i", "sine=frequency=1000:sample_rate=48000",
                                     "-c:a", "pcm_s24le", "-shortest"]
    options = (["-c:v", "dnxhd", "-profile:v", "dnxhr_hq", "-pix_fmt", "yuv422p"] if codec == "dnx"
               else ["-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le"])
    source = (f"testsrc2=size=1920x1080:rate={rate},"
              "setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")
    command("ffmpeg", "-nostdin", "-n", "-v", "error", "-f", "lavfi", "-i", source,
            *sound, "-frames:v", "4", "-threads:v", "1", *options, "-color_primaries", "bt709",
            "-color_trc", "bt709", "-colorspace", "bt709", "-color_range", "tv", "-chroma_sample_location", "left",
            "-timecode", timecode, "-f", "mxf_opatom" if atom else "mxf", path)


def inspect(binary, path):
    return json.loads(command(binary, "--json", "inspect", path))["result"]


def positive(binary, path, codec, index, rate, start, drop):
    data = path.read_bytes()
    entries = list(klvs(data))
    whole = inspect(binary, path)
    report = whole.get("mxf", whole)
    assert ("mxf" in whole) == WRITE_BUILD
    assert report["container"] == "MXF" and report["operational_pattern"] == "OP1a", report
    assert report["random_index_pack"] and report["picture_layout_checked"] and report["splice_supported"] == WRITE_BUILD, report
    assert (report["frames"], report["width"], report["height"], report["index_mode"]) == (4, 1920, 1080, index)
    assert report["depth"] == (8 if codec == "dnx" else 10)
    if codec == "dnx":
        assert report["cid"] == 1272
    assert (report["edit_rate_numerator"], report["edit_rate_denominator"]) == rate
    assert report["timecode_start_frame"] == start and report["drop_frame"] == drop
    assert whole["sha256"] == hashlib.sha256(data).hexdigest()
    assert ("4 picture frames" if WRITE_BUILD else "4 picture edit units") in command(binary, "describe", path)
    packets = json.loads(command("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_packets",
                                 "-show_entries", "packet=pos,size,flags", "-of", "json", path))["packets"]
    picture = [item for item in entries if item.key[12:16] == bytes.fromhex("15010c00" if codec == "dnx" else "15011700")]
    assert len(packets) == len(picture) == report["frames"]
    for packet, item in zip(packets, picture):
        assert (int(packet["pos"]), int(packet["size"])) == (item.start, item.end - item.value)
        assert "K" in packet["flags"]
    command("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-threads", "1", "-i", path, "-map", "0:v:0", "-f", "null", "-")
    print(f"{path.name}: picture layout, {index} index, system timecode, independent demux and decode")
    return data, entries


def malformed(binary, directory, data, entries, prores, prores_entries):
    damaged = directory / "damaged.mxf"

    def change(name, source, at, replacement, error):
        assert source[at:at + len(replacement)] != replacement, name
        damaged.write_bytes(source[:at] + replacement + source[at + len(replacement):])
        command(binary, "--json", "inspect", damaged, error=error)
        print(name)

    def entry(records, tail):
        return next(item for item in records if item.key.endswith(bytes.fromhex(tail)))

    for cut in (16, 17, 20, entries[0].end - 1, len(data) - 1):
        damaged.write_bytes(data[:cut])
        command(binary, "--verbose", "describe", damaged, error="MXF")
    print("Five truncated inputs")
    change("indefinite BER", data, 16, b"\x80", "Invalid MXF BER length")
    change("oversize BER", data, 16, b"\x89", "Invalid MXF BER length")
    change("partition pointer", data, entries[0].value + 15, b"\x01", "MXF partition offsets")
    change("primer array count", data, entry(entries, "01050100").value, b"\xff", "Invalid MXF array")
    change("primer property UL", data, entry(entries, "01050100").value + 13, b"\x35", "primer mapping")
    descriptor = entry(entries, "01012800")
    change("picture window", data, property_offset(data, descriptor, 0x3205), b"\xff", "stored picture size disagrees")
    change("picture coding label", data, property_offset(data, descriptor, 0x3201) + 13, b"\x27",
           "disagrees with its descriptor")
    change("picture subsampling", data, property_offset(data, descriptor, 0x3302) + 3, b"\x01",
           "chroma subsampling disagrees")
    clip = entry(entries, "01011100")
    change("source UMID", data, property_offset(data, clip, 0x1101), b"\xff", "picture reference")
    system = next(item for item in reversed(entries) if item.key.endswith(bytes.fromhex("04010100")) and item.end-item.value == 57)
    change("late system item", data, system.value + 6, b"\x79", "system item continuity count disagrees")
    # A second clock that disagrees leaves the file readable, with a warning in either build.
    damaged.write_bytes(data[:system.value + 41] + b"\x79" + data[system.value + 42:])
    warning = "The MXF holds two timecodes and they disagree. Use a zero-based frame."
    assert inspect(binary, damaged)["master_timecode_warning"] == warning
    assert "Warning: " + warning in command(binary, "describe", damaged)
    print("conflicting system timecode")
    unit = next(item for item in reversed(entries) if item.key.endswith(bytes.fromhex("15010c00")))
    change("late DNx end marker", data, unit.end - 1, b"\x00", "end marker")
    index = entry(entries, "01100100")
    change("constant index stride", data, property_offset(data, index, 0x3f05), b"\xff", "constant index byte count")
    change("constant index duration", data, property_offset(data, index, 0x3f0d) + 7, b"\x03",
           "does not cover every picture")
    index = entry(prores_entries, "01100100")
    offsets = property_offset(prores, index, 0x3f0a)
    change("late variable index offset", prores, offsets + 8 + 3*15 + 3, b"\xff", "index offset disagrees")
    change("RIP offset", data, entries[-1].value + 11, b"\x01", "MXF RIP offset")
    damaged.unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("scratch", type=Path)
    parser.add_argument("--write-build", action="store_true", help="The binary was built with HOTSPLICE_MXF_WRITE")
    args = parser.parse_args()
    args.scratch.mkdir(exist_ok=False)
    dnx, prores, drop, sound, atom = (args.scratch / f"{name}.mxf" for name in ("dnx", "prores", "drop", "sound", "atom"))
    encode(dnx, "dnx", "25", "01:00:00:00")
    encode(prores, "prores", "25", "01:00:00:00")
    encode(drop, "dnx", "30000/1001", "00:00:59;29")
    encode(sound, "dnx", "25", "01:00:00:00", picture_only=False)
    encode(atom, "dnx", "25", "01:00:00:00", atom=True)
    dnx_data, dnx_klvs = positive(args.binary, dnx, "dnx", "constant", (25, 1), 90000, False)
    prores_data, prores_klvs = positive(args.binary, prores, "prores", "variable", (25, 1), 90000, False)
    positive(args.binary, drop, "dnx", "constant", (30000, 1001), 1799, True)
    report = inspect(args.binary, sound)
    report = report.get("mxf", report)
    assert report["picture_layout_checked"] and report["sound_tracks"] == 1 and report["splice_supported"] == WRITE_BUILD, report
    report = inspect(args.binary, atom)
    assert not report["picture_layout_checked"] and not report["splice_supported"], report
    assert "labels its clip-wrapped picture" in report["picture_layout_refusal"], report
    malformed(args.binary, args.scratch, dnx_data, dnx_klvs, prores_data, prores_klvs)
    output = args.scratch / "must-not-exist.mov"
    command(args.binary, "--verbose", "splice", "-i", dnx, "-patch", dnx, "-at", "1", output,
            error="alias" if args.write_build else "MXF is read-only")
    assert not output.exists()
    assert dnx.read_bytes() == dnx_data and prores.read_bytes() == prores_data
    for path in (dnx, prores, drop, sound, atom):
        path.unlink()
    args.scratch.rmdir()
    print("MXF reader controls passed")


if __name__ == "__main__":
    main()
