# SPDX-License-Identifier: GPL-3.0-only
"""Independent audit regressions using the read-only audit fixtures."""
import json
from fractions import Fraction
from pathlib import Path
import resource
import shutil
import signal
import struct
import subprocess
import sys

binary, audit, fixtures, work = map(lambda arg: Path(arg).resolve(), sys.argv[1:5])
work.mkdir()
master = fixtures / "picture-only/numeric.mov"
donor = fixtures / "picture-only/donor.mov"


def command(*args, **options):
    return subprocess.run([binary, *args], capture_output=True, timeout=60, **options)


def pictures(path):
    result = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_packets",
                             "-show_data_hash", "sha256", "-show_entries", "packet=data_hash",
                             "-of", "json", path], capture_output=True, check=True, timeout=20)
    return [item["data_hash"] for item in json.loads(result.stdout)["packets"]]


def hidden_picture():
    source = audit / "donor-six-displayed.mov"
    patch, original = pictures(source), pictures(master)
    assert len(patch) == 6 and len(original) == 7
    for options, label in (([], "seam"), (["--full-decode"], "full")):
        output = work / f"visible-{label}.mov"
        result = command("-i", master, "-patch", source, "-at", "0", *options, output)
        if result.returncode:
            assert not output.exists(), result.stderr
        else:
            assert pictures(output) == patch + original[6:], label
    planned = command("plan", master, source, "0", "7", "0")
    assert planned.returncode, "A seven-picture plan must not include the donor's hidden tail."
    verified = command("verify", "--full-decode", audit / "six.plan", audit / "six-output.mov")
    assert verified.returncode, "Standalone verify must refuse the previously published wrong frame."


def clock_coverage():
    source = audit / "one-frame-clock.mov"
    compatible_donor = fixtures / "24/donor.mov"
    output = work / "clock-outside.mov"
    attempted = command("-i", source, "-patch", compatible_donor, "-at", "01:00:01:02", output)
    assert attempted.returncode and not output.exists(), attempted.stderr
    resolved = command("timecode", source, "01:00:01:02")
    assert resolved.returncode, resolved.stdout
    assert command("timecode", source, "01:00:00:22").returncode == 0
    assert command("timecode", source, "01:00:00:22", "--slate-offset", "1").returncode
    numeric = command("-i", source, "-patch", compatible_donor, "-at", "4", output)
    assert numeric.returncode == 0 and output.exists(), numeric.stderr


def rounded_edit():
    source = audit / "independent-5ed284f/identity-1000-333.mov"
    source_packets, donor_packets = pictures(source), pictures(master)
    assert len(source_packets) == 8 and len(donor_packets) == 7
    expected = source_packets[:2] + donor_packets[1:4] + source_packets[5:]
    plan = work / "rounded.plan"
    planned = command("plan", source, master, "2", "5", "1")
    assert planned.returncode == 0, planned.stderr
    plan.write_bytes(planned.stdout)
    for options, label in (([], "seam"), (["--full-decode"], "full")):
        output = work / f"rounded-{label}.mov"
        applied = command("apply", *options, plan, output)
        assert applied.returncode == 0, applied.stderr
        assert pictures(output) == expected, label
        verified = command("verify", *options, plan, output)
        assert verified.returncode == 0, verified.stderr


def restricted_umask():
    folder = work / "restrictive-umask"
    folder.mkdir()
    output = folder / "output.mov"
    result = command("-i", master, "-patch", donor, "-at", "0", output, umask=0o477)
    assert list(folder.iterdir()) == ([output] if result.returncode == 0 else []), result.stderr
    if result.returncode:
        assert b"staging directory" in result.stderr, result.stderr


def rounded_clock():
    for name, rate, label in (("24", Fraction(24), "clock"),
                              ("29.97-df", Fraction(30000, 1001), "minute-1"),
                              ("59.94-df", Fraction(60000, 1001), "minute-1"),
                              ("119.88-df", Fraction(120000, 1001), "minute-1")):
        source = fixtures / name / f"{label}.mov"
        replacement = fixtures / name / "donor.mov"
        original = pictures(source)
        expected = original[:4] + pictures(replacement)[:1] + original[5:]
        fps = round(rate)
        first_label = "01:00:00:22" if fps == 24 else f"00:00:59;{fps - 2:0{3 if fps >= 100 else 2}}"
        for count in (1, 7):
            exact = count * 1000 / rate
            lower = exact.numerator // exact.denominator
            upper = -(-exact.numerator // exact.denominator)
            for ticks in range(lower - 1, upper + 2):
                data = bytearray(source.read_bytes())
                mdhd = data.rindex(b"mdhd") + 4
                scale = struct.unpack_from(">I", data, mdhd + 12)[0]
                sample_ticks = count * scale / rate
                assert sample_ticks.denominator == 1
                for atom, offset, value in ((b"tkhd", 20, ticks), (b"mdhd", 16, int(sample_ticks)),
                                            (b"stts", 12, int(sample_ticks))):
                    struct.pack_into(">I", data, data.rindex(atom) + 4 + offset, value)
                track = data.rindex(b"trak") - 4
                track_size = struct.unpack_from(">I", data, track)[0]
                edit = data.find(b"elst", track, track + track_size)
                if edit >= 0:
                    struct.pack_into(">I", data, edit + 12, ticks)
                else:
                    movie = data.rindex(b"moov") - 4
                    movie_size = struct.unpack_from(">I", data, movie)[0]
                    assert movie > data.index(b"mdat") and movie + movie_size == len(data)
                    edits = struct.pack(">I4sI4sIIIII", 36, b"edts", 28, b"elst", 0, 1, ticks, 0, 65536)
                    data[track + track_size:track + track_size] = edits
                    struct.pack_into(">I", data, track, track_size + len(edits))
                    struct.pack_into(">I", data, movie, movie_size + len(edits))
                clip = work / f"clock-{name}-{count}-{ticks}.mov"
                clip.write_bytes(data)
                plan = clip.with_suffix(".plan")
                planned = command("plan", clip, replacement, "4", "5", "0")
                if ticks < lower or ticks > upper:
                    assert planned.returncode != 0, clip.name
                    continue
                assert planned.returncode == 0, (clip.name, planned.stderr)
                first = command("--json", "timecode", clip, first_label)
                assert first.returncode == 0 and json.loads(first.stdout)["result"]["frame"] == 0, first.stderr
                assert command("timecode", clip, first_label, "--slate-offset", str(count)).returncode != 0
                plan.write_bytes(planned.stdout)
                for options, mode in (([], "seam"), (["--full-decode"], "full")):
                    output = clip.with_suffix(f".{mode}.mov")
                    applied = command("apply", *options, plan, output)
                    assert applied.returncode == 0, (clip.name, mode, applied.stderr)
                    assert pictures(output) == expected, (clip.name, mode)
                    verified = command("verify", *options, plan, output)
                    assert verified.returncode == 0, (clip.name, mode, verified.stderr)


def extreme_clock():
    sources = audit / "independent-6db4847/extra"
    compatible = fixtures / "1/donor.mov"
    control = command("plan", sources / "long-613490000.mov", compatible, "4", "5", "0")
    assert control.returncode == 0, control.stderr
    refusal = command("plan", sources / "long-613500000.mov", compatible, "4", "5", "0")
    assert refusal.returncode and b"timecode duration" in refusal.stderr, refusal.stderr


def stdout_limit():
    def limit():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (128, 128))

    for option in ([], ["--json"]):
        location = work / ("limited-envelope.json" if option else "limited-plan.json")
        with location.open("xb") as output:
            run = subprocess.run([binary, *option, "plan", master, donor, "0", "1", "0"], stdout=output,
                                 stderr=subprocess.PIPE, timeout=15, preexec_fn=limit)
        assert run.returncode and location.stat().st_size == 128 and b"stdout" in run.stderr, run.stderr


def container_hdr():
    pq = audit / "container-pq.mov"
    data = bytearray(pq.read_bytes())
    color = data.index(b"colrnclc")
    assert data[color + 10:color + 12] == b"\x00\x10"
    data[color + 11] = 18
    hlg = work / "container-hlg.mov"
    hlg.write_bytes(data)
    for source, transfer in ((pq, 16), (hlg, 18)):
        result = json.loads(command("--json", "describe", source).stdout)["result"]
        assert result["picture"]["mov_color_transfer"] == transfer and result["has_hdr_signaling"], result


def native_flags():
    if sys.platform != "darwin":
        return
    source = work / "hidden-master.mov"
    shutil.copyfile(master, source)
    subprocess.run(["chflags", "hidden", source], check=True)
    flags = source.stat().st_flags
    assert flags & 0x8000
    output = work / "flagged-output.mov"
    plan = work / "flags.plan"
    plan.write_bytes(command("plan", source, donor, "0", "1", "0").stdout)
    applied = command("apply", plan, output)
    assert applied.returncode == 0, applied.stderr
    verified = command("--json", "verify", plan, output)
    receipt = json.loads(verified.stdout)["result"]
    assert (output.stat().st_flags == flags and receipt.get("file_attributes_verified")) or (
        receipt["media_verified"] and receipt["extended_attributes_verified"] and
        receipt["native_file_flags_verified"] is False and "file_attributes_verified" not in receipt
    ), receipt


def json_handoff():
    envelope = command("--json", "plan", master, donor, "0", "1", "0")
    value = json.loads(envelope.stdout)
    path = work / "extracted.plan"
    output = work / "extracted.mov"
    if "plan_text" in value:
        path.write_text(value["plan_text"] + "\n", encoding="utf-8")
    else:
        path.write_text(json.dumps(value["result"], separators=(",", ":")) + "\n", encoding="utf-8")
    result = command("apply", path, output)
    assert result.returncode == 0 and output.is_file(), result.stderr


for test in (hidden_picture, clock_coverage, rounded_edit, rounded_clock, restricted_umask, extreme_clock, stdout_limit,
             container_hdr, native_flags, json_handoff):
    if len(sys.argv)>5 and test.__name__ not in sys.argv[5:]:
        continue
    test()
    print(f"PASS {test.__name__}", flush=True)
