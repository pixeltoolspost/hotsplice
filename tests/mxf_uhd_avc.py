# SPDX-License-Identifier: GPL-3.0-only
"""UHD AVC-Intra checks: BUILD NEW_WORK_DIRECTORY generated|real BMX_BIN [LOCAL_SAMPLES]."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

from mxf_broadcast import checksum, picture_partition_counts, report
from mxf_coded import altered, entry_place, index_entries, picture_places, pictures, seconds, shown, units
from mxf_d10 import guided
from mxf_reader import klvs, property_offset
from mxf_wide import BMX, CLI, GROUP, WORK, ok, outside_pictures, picture_fix, refused, wave

RATES = ("24000/1001", "25", "30000/1001", "50", "60000/1001")
COLORS = {"sdr": ("bt709", "bt709", "bt709"), "pq": ("bt2020", "smpte2084", "bt2020nc"),
          "hlg": ("bt2020", "arib-std-b67", "bt2020nc")}
CHECK = ("--picture-check", "ffmpeg")


def fixture(name, rate, color, avc_class, *, frames=4, fix=False, hdr_metadata=False):
    primaries, transfer, matrix = COLORS[color]
    media = WORK / f"{name}.mxf"
    pattern = f"testsrc2=s=3840x2160:r={rate}" + (",negate" if fix else "")
    source = (f"{pattern},format=yuv422p10le,setparams=range=limited:"
              f"color_primaries={primaries}:color_trc={transfer}:colorspace={matrix}")
    sound = wave(f"{name}.wav", 1, rate, frames)
    hdr = ("-mastering_display", "G(8500,39850)B(6550,2300)R(35400,14600)WP(15635,16450)L(10000000,50)",
           "-content_light", "1000,400") if hdr_metadata else ()
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", *hdr, "-i", source, "-i", sound,
       "-map", "0:v", "-map", "1:a", "-frames:v", frames, "-threads:v", 4, "-c:v", "libx264",
       "-avcintra-class", avc_class, "-pix_fmt", "yuv422p10le", "-c:a", "pcm_s24le",
       "-timecode", "01:00:00:00", "-f", "mxf", media)
    return media


def check_repair(name, master, fix, rate, first, end, donor_first, profile, *, direct=False, reopen=False):
    output = WORK / f"{name}-output.mxf"
    plan = WORK / f"{name}.plan.json"
    plan.write_bytes(ok(CLI, "plan", master, fix, first, end, donor_first))
    preview = json.loads(ok(CLI, "--json", "--dry-run", "apply", *CHECK, plan, output))["result"]
    assert preview["picture_check"]["status"] == "requested" and not output.exists(), preview

    args = ("-i", master, "-patch", fix, "-at", first, *CHECK) if direct else ("apply", *CHECK, plan)
    receipt = json.loads(ok(CLI, "--json", *args, output))["result"]
    data = master.read_bytes()
    before = pictures(data)
    donor = before if master == fix else pictures(fix.read_bytes())
    count = end - first
    expected = before[:first] + donor[donor_first:donor_first + count] + before[end:]
    assert pictures(output.read_bytes()) == expected and expected != before, name
    assert outside_pictures(output) == outside_pictures(master), name
    assert [entry[:3] for entry in index_entries(output.read_bytes())] == [entry[:3] for entry in index_entries(data)], name
    source_pictures = shown(master)
    fix_pictures = source_pictures if master == fix else shown(fix)
    wanted = source_pictures[:first] + fix_pictures[donor_first:donor_first + count] + source_pictures[end:]
    assert wanted != source_pictures and shown(output) == wanted, name
    for at in sorted({max(0, first - 1), first, end - 1, min(end, len(before) - 1)}):
        assert shown(output, at, 1, seconds(rate)) == wanted[at:at + 1], (name, "seek", at)
    picture = json.loads(ok(CLI, "--json", "inspect", output))["result"]["picture"]
    assert picture["codec"] == profile, picture
    assert receipt["picture_check"]["status"] == "checked" and receipt["picture_check"]["pictures"] == len(wanted), receipt
    if direct or reopen:
        ok(BMX / "mxf2raw", "--check-complete", "--check-end", output)
        verification = json.loads(ok(CLI, "--json", "verify", *CHECK, plan, output))["result"]
        assert verification["picture_check"]["pictures"] == len(wanted), verification
    print("PASS", name, profile, "coded bytes, decoded frames, seeks, and retained KLVs", flush=True)
    return plan, output


def set_property(name, source, kind, tag, value):
    def change(data):
        found = False
        for item in klvs(data):
            if item.key[8:15] != bytes.fromhex(f"0d0101010101{kind:02x}"):
                continue
            start = property_offset(data, item, tag)
            assert len(value) == int.from_bytes(data[start - 2:start], "big")
            data[start:start + len(value)] = value
            found = True
        assert found, name
    return altered(name, source, change)


def labelled_x1(name, source, frames):
    raw, wrapped = WORK / f"{name}.h264", WORK / f"{name}.mxf"
    ok("ffmpeg", "-nostdin", "-v", "error", "-i", source, "-map", "0:v", "-c", "copy", "-f", "h264", raw)
    ok(BMX / "raw2bmx", "-t", "as11op1a", "--spec-id", "as11-x1", "-f", "25", "-y", "01:00:00:00",
       "--part", "2", "-o", wrapped, "--transfer-ch", "st2084", "--coding-eq", "bt2020",
       "--color-prim", "bt2020", "--black-level", "64", "--white-level", "940", "--color-range", "897",
       "--avc_high_422_intra", raw, "--wave", wave(f"{name}.wav", 1, "25", frames))
    return wrapped


def decoder_failures(plan, output):
    result = subprocess.run([CLI, "apply", *CHECK, plan, output],
                            env=os.environ | {"PATH": ""}, capture_output=True, timeout=60)
    assert result.returncode == 2 and b"FFmpeg isn't on this computer's PATH" in result.stderr, result
    assert not output.exists() and not list(WORK.glob(".media-patch-*"))
    refused("There is no program at", "apply", "--picture-check", WORK / "does-not-exist", plan, output, output=output)
    if os.name == "nt":
        return  # The executable decoder doubles below are POSIX scripts.

    old = WORK / "old-ffmpeg"
    old.write_text("""#!/bin/sh
if [ "$1" = "-version" ]; then
    echo 'ffmpeg version 4.4'
    exit 0
fi
echo 'fd:: Protocol not found' >&2
exit 1
""")
    old.chmod(0o755)
    refused("FFmpeg couldn't decode the fix. It said: fd:: Protocol not found",
            "apply", "--picture-check", old, plan, output, output=output)

    # Let the probe and both input decodes succeed. Emit all the real output hashes
    # too, then fail so the publishing gate must honor the subprocess exit status.
    partial = WORK / "partial-ffmpeg"
    counter = shlex.quote(str(WORK / "full-decodes"))
    ffmpeg = shlex.quote(shutil.which("ffmpeg"))
    partial.write_text(f"""#!/bin/sh
case " $* " in
    *" -version "*|*" -frames:v 1 "*) exec {ffmpeg} "$@" ;;
esac
count=0
if [ -f {counter} ]; then read -r count < {counter}; fi
count=$((count+1))
echo "$count" > {counter}
{ffmpeg} "$@" || exit $?
if [ "$count" -eq 3 ]; then exit 23; fi
""")
    partial.chmod(0o755)
    refused("FFmpeg couldn't decode the new movie. It stopped with status 23",
            "apply", "--picture-check", partial, plan, output, output=output)
    assert (WORK / "full-decodes").read_text().strip() == "3"
    print("PASS UHD decoder absent, too old for fd input, and failing after candidate hashes", flush=True)


def approval_paths(master, fix, edits):
    if os.name != "nt":
        for label, decoder in (("cancelled", ""), ("checked", "ffmpeg")):
            guided(master, fix, WORK / f"uhd-guided-{label}.mxf", decoder, position="in 1 dur 1f source-in 0")
    agent = Path(__file__).resolve().parents[1] / "agent" / "hotsplice_agent.py"
    for label, args in (("single", ("plan", master.name, fix.name, 1, 2, 0)),
                        ("many", ("plan-many", master.name, edits.name))):
        target = WORK / f"uhd-companion-{label}.mxf"
        result = json.loads(ok(sys.executable, "-I", agent, "--root", WORK, "--state",
                              WORK.with_name(WORK.name + "-agent-state"), "--hotsplice", CLI,
                              "--json", *args, target.name, "--wait", *CHECK))
        assert result["plan_id"] and result["picture_check"]["decoder"] == "FFmpeg", result
        assert not target.exists()
    print("PASS UHD guided FFmpeg prompt where supported, plus single and multi-fix companion planning", flush=True)


def controls(master, fix, class480, plan, output):
    refused_output = WORK / "refused.mxf"
    decoder_failures(plan, refused_output)
    required = "require --picture-check ffmpeg"
    refused(required, "apply", plan, refused_output, output=refused_output)
    refused(required, "-i", master, "-patch", fix, "-at", 1, refused_output, output=refused_output)
    refused(required, "verify", plan, output)
    plan_sha = hashlib.sha256(plan.read_bytes()).hexdigest()
    output_sha = hashlib.sha256(output.read_bytes()).hexdigest()
    archive = ("verify", "--archive", plan_sha, output_sha)
    refused(required, *archive, plan, output)
    verified = report(*archive, *CHECK, plan, output)
    assert verified["archive_verification"]["output"]["sha256"] == output_sha, verified
    assert verified["picture_check"]["pictures"] == 4, verified
    checksum(output, verified)
    print("PASS UHD archive verification with the required FFmpeg picture check", flush=True)
    edits = WORK / "uhd-edits.json"
    edits.write_text(json.dumps([picture_fix(str(fix), 0, 1, 0), picture_fix(str(fix), 2, 3, 1)]))
    many_plan = WORK / "uhd-many.plan.json"
    many_plan.write_bytes(ok(CLI, "plan-many", master, edits))
    refused(required, "apply", many_plan, refused_output, output=refused_output)
    many_output = WORK / "uhd-many-output.mxf"
    receipt = json.loads(ok(CLI, "--json", "apply", *CHECK, many_plan, many_output))["result"]
    assert receipt["picture_check"]["status"] == "checked" and receipt["picture_check"]["pictures"] == 4, receipt
    approval_paths(master, fix, edits)
    refused("Your fix: AVC-Intra 480", "plan", master, class480, 1, 2, 0)

    for name, tag, code, why in (("primaries", 0x3219, 3, "colour primaries"), ("matrix", 0x321a, 2, "matrix coefficients"),
                                  ("transfer", 0x3210, 11, "transfer characteristics"), ("range", 0x3304, 0, "limited range"),
                                  ("class-label", 0x3201, 0x31, "class in the MXF disagrees")):
        data = fix.read_bytes()
        d = next(k for k in klvs(data) if k.key[8:15] == bytes.fromhex("0d010101010128"))
        start = property_offset(data, d, tag)
        size = int.from_bytes(data[start - 2:start], "big")
        value = bytearray(data[start:start + size])
        if size == 4:
            value[:] = code.to_bytes(4, "big")
        else:
            value[14 if tag == 0x3201 else 13] = code
        wrong = set_property(f"wrong-{name}", fix, 0x28, tag, value)
        refused(why, "plan", master, wrong, 1, 2, 0)

    wrong = set_property("wrong-level", fix, 0x6e, 0x8202, b"\x32")
    refused("UHD AVC level", "plan", master, wrong, 1, 2, 0)
    wrong = altered("wrong-index", master, lambda data: data.__setitem__(entry_place(data, 1) + 2, 0xc0))
    refused("index describes a picture wrongly", "plan", wrong, fix, 1, 2, 0)

    # Keep slice headers and every KLV length intact, but damage a slice after the part Hot/Splice parses.
    def damage(data):
        pic = picture_places(data)[1]
        body = data[pic.value:pic.end]
        begin, end = next((a, b) for a, b in units(body) if body[a] & 31 == 5)
        assert end > begin + 128
        data[pic.value + begin + 64:pic.value + end] = bytes(end - begin - 64)

    broken = altered("broken-slice", fix, damage)
    broken_plan = WORK / "broken.plan.json"
    broken_plan.write_bytes(ok(CLI, "plan", master, broken, 1, 2, 1))
    refused("FFmpeg couldn't decode the fix", "apply", *CHECK, broken_plan, refused_output, output=refused_output)
    print("PASS independent decoder gate, class, colour, range, level, index and damaged-slice controls", flush=True)


def generated_modes(avc_class, rate):
    # A full five-frame PCM cadence avoids a partial last audio packet in FFmpeg's MXF muxer.
    master_frames, fix_frames = (5, 5) if rate in ("30000/1001", "60000/1001") else (4, 2)
    for color in COLORS:
        name = f"{avc_class}-{rate.replace('/', '_')}-{color}"
        master = fixture(f"{name}-master", rate, color, avc_class, frames=master_frames)
        fix = fixture(f"{name}-fix", rate, color, avc_class, frames=fix_frames, fix=True)
        direct = (avc_class, rate, color) == (300, "25", "pq")
        plan, output = check_repair(name, master, fix, rate, 1, 3, 0, f"AVC-Intra {avc_class}", direct=direct)
        if direct:
            class480 = fixture("class480-control", rate, color, 480, frames=2, fix=True)
            controls(master, fix, class480, plan, output)
            x1_master = labelled_x1("x1-master", master, 4)
            x1_fix = labelled_x1("x1-fix", fix, 2)
            _, x1 = check_repair("x1-partition", x1_master, x1_fix, rate, 1, 3, 0, "AVC-Intra 300")
            assert b"AS-11 X1" in ok(CLI, "describe", x1)
            assert picture_partition_counts(x1_master) == picture_partition_counts(x1) == [2, 2]
            ok(BMX / "mxf2raw", "--check-complete", "--check-end", x1)


def mastering_display():
    master = fixture("mastering-master", "25", "pq", 300, hdr_metadata=True)
    fix = fixture("mastering-fix", "25", "pq", 300, fix=True, hdr_metadata=True)
    data = fix.read_bytes()
    assert bytes.fromhex("8303000400989680") in data, "fixture must carry mastering luminance in the descriptor"
    check_repair("mastering-display", master, fix, "25", 1, 3, 1, "AVC-Intra 300")
    wrong = set_property("wrong-mastering", fix, 0x28, 0x8303, (9_000_000).to_bytes(4, "big"))
    refused("mastering display metadata differs", "plan", master, wrong, 1, 2, 0)
    print("PASS mastering luminance mismatch", flush=True)


def generated():
    for avc_class in (300, 480):
        for rate in RATES:
            generated_modes(avc_class, rate)
    mastering_display()


def real():
    master = Path(sys.argv[5]) / "XAVC_001_4096P25@250MBPS.MXF"
    fix = WORK / "sony-fix.mxf"
    shutil.copyfile(master, fix)
    _, output = check_repair("sony", master, fix, "25", 12, 15, 22, "AVC-Intra (XAVC-I 250 Mb/s)", reopen=True)
    assert len(pictures(master.read_bytes())[12]) != len(pictures(output.read_bytes())[12])


if __name__ == "__main__":
    WORK.mkdir()
    {"generated": generated, "real": real}[GROUP]()
