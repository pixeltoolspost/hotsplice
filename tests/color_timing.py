# SPDX-License-Identifier: GPL-3.0-only
"""Synthetic HDR, PCM and ProRes tag regressions. Run with Python 3.11+ and FFmpeg."""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def run(*args, status=0):
    result = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=120)
    assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
    return result.stdout + (result.stderr if not result.stdout else "")


def ffmpeg(*args):
    run("ffmpeg", "-nostdin", "-v", "error", "-n", *args)


def native(*args, status=0):
    reply = json.loads(run(cli, "--json", *args, status=status))
    assert reply["status"] == status, reply
    return reply


def verified_insert(master, donor, output):
    plan = output.with_suffix(".json")
    plan.write_text(native("plan", master, donor, 2, 4, 0)["plan_text"], encoding="utf-8")
    native("apply", "--full-decode", plan, output)
    assert native("verify", "--full-decode", plan, output)["result"]["media_verified"]


def transfer(path):
    return run("ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
               "stream=color_transfer", "-of", "csv=p=0", path).strip()


def hdr(root):
    inspections = []
    for label, trc, code, frames in [
        ("pq", "smpte2084", 16, 8), ("hlg", "arib-std-b67", 18, 2),
        ("sdr", "bt709", 1, 2), ("patch", "smpte2084", 16, 2),
    ]:
        path = root / f"{label}.mxf"
        primary, matrix = ("bt709", "bt709") if code == 1 else ("bt2020", "bt2020nc")
        graph = "testsrc2=s=1920x1080:r=24," + ("hflip," if label == "patch" else "")
        graph += f"setparams=range=limited:color_primaries={primary}:color_trc={trc}:colorspace={matrix}"
        ffmpeg("-f", "lavfi", "-i", graph, "-frames:v", frames, "-c:v", "dnxhd",
               "-profile:v", "dnxhr_hqx", "-pix_fmt", "yuv422p10le", "-threads:v", 2,
               "-color_primaries", primary, "-color_trc", trc, "-colorspace", matrix,
               "-color_range", "tv", "-chroma_sample_location", "left", "-timecode", "01:00:00:00", path)
        assert transfer(path) == trc, path
        media = native("inspect", path)["result"]
        inspections.append((label, code, media))
    native("check-donor", root / "pq.mxf", root / "hlg.mxf", status=3)
    output = root / "pq-fixed.mxf"
    verified_insert(root / "pq.mxf", root / "patch.mxf", output)
    assert transfer(output) == "smpte2084"
    assert [media["has_hdr_signaling"] for _, _, media in inspections] == [True, True, False, True], (
        [(label, media["has_hdr_signaling"]) for label, _, media in inspections])
    for _, code, media in inspections:
        assert media["mxf"]["picture_transfer_characteristic"] == code, media


def pcm(root):
    donor = root / "fix.wav"
    ffmpeg("-f", "lavfi", "-i", "sine=frequency=850:sample_rate=48000:d=0.1",
           "-ac", 2, "-c:a", "pcm_s24le", donor)
    for rate, boundary, next_boundary, clock, labels in [
        (30000, 3203, 4805, "00:00:59;28", ("00:00:59;29", "00:01:00;02", "00:01:00;03")),
        (24000, 4004, 6006, "01:00:00:00", ("01:00:00:01", "01:00:00:02", "01:00:00:03")),
        (60000, 1602, 2402, "01:00:00;00", ("01:00:00;01", "01:00:00;02", "01:00:00;03")),
    ]:
        master = root / f"{rate}.mov"
        ffmpeg("-f", "lavfi", "-i", f"testsrc2=s=640x360:r={rate}/1001:duration=0.4",
               "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo:d=0.4",
               "-c:v", "prores_ks", "-profile:v", 3, "-pix_fmt", "yuv422p10le", "-threads:v", 2,
               "-c:a", "pcm_s24le", "-movie_timescale", rate, "-use_editlist", 0, "-timecode", clock, master)
        frame_output = root / f"frame-{rate}.mov"
        sample_output = root / f"sample-{rate}.mov"

        def edit(flag, start, length, output, *options):
            return native(*options, "-i", master, "-audio", donor, flag, start,
                          "-samples", length, output)["result"]["edits"][0]

        def expect(result, first_sample, end_sample, first_label, last_label):
            actual = tuple(result[key] for key in
                           ("first_sample", "end_sample_exclusive", "first_timecode", "last_timecode"))
            assert actual == (first_sample, end_sample, first_label, last_label), (rate, actual)

        by_frame = edit("-at", 2, 100, frame_output)
        by_sample = edit("-at-sample", boundary, 100, sample_output)
        assert frame_output.read_bytes() == sample_output.read_bytes()
        for result in (by_frame, by_sample):
            expect(result, boundary, boundary + 100, labels[1], labels[1])
        preview = root / "preview.mov"
        for sample, label in [(boundary - 1, labels[0]), (boundary, labels[1]), (boundary + 1, labels[1]),
                              (next_boundary - 1, labels[1]), (next_boundary, labels[2])]:
            expect(edit("-at-sample", sample, 1, preview, "--dry-run"), sample, sample + 1, label, label)
        for flag, start in [("-at", 2), ("-at-sample", boundary)]:
            for end, last in [(next_boundary, labels[1]), (next_boundary + 1, labels[2])]:
                expect(edit(flag, start, end - boundary, preview, "--dry-run"), boundary, end, labels[1], last)
        assert not preview.exists()


def conflict(root):
    state = root / "agent"
    root = root / "media"
    root.mkdir()
    consistent = root / "consistent.mov"
    ffmpeg("-f", "lavfi", "-i", "testsrc2=s=640x360:r=24", "-frames:v", 8,
           "-vf", "setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709",
           "-c:v", "prores_ks", "-pix_fmt", "yuv422p10le", "-threads:v", 2,
           "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
           "-movflags", "+write_colr", "-timecode", "01:00:00:00", "-use_editlist", 0, consistent)
    master, donor, unspecified = (root / name for name in ("override-master.mov", "override-donor.mov", "unspecified.mov"))
    for path, primary, trc, matrix, count in [
        (master, "bt2020", "smpte2084", "bt2020nc", 8),
        (donor, "bt2020", "smpte2084", "bt2020nc", 2),
        (unspecified, "unknown", "unknown", "unknown", 2),
    ]:
        ffmpeg("-i", consistent, "-map", "0:v", "-c:v", "copy", "-frames:v", count,
               "-color_primaries", primary, "-color_trc", trc, "-colorspace", matrix,
               "-movflags", "+write_colr", "-timecode", "01:00:00:00", "-use_editlist", 0, path)
    media = native("describe", master)["result"]
    codes = media["master_metadata"]["color"]
    for source, expected in [("mov", (9, 16, 9)), ("bitstream", (1, 1, 1))]:
        assert tuple(codes[f"{source}_color_{field}"] for field in ("primaries", "transfer", "matrix")) == expected
    reply = native("check-donor", master, donor)
    assert reply["result"]["compatible"], reply
    verified_insert(master, donor, root / "override-fixed.mov")
    warnings = reply["result"].get("color_warnings", [])
    assert len(warnings) == 6, reply
    assert all(str(root) not in warning for warning in warnings), warnings
    assert media["color_warnings"] == [warning.removeprefix("Master ") for warning in warnings[:3]], media
    assert [warning.split()[0] for warning in warnings] == ["Master"] * 3 + ["Donor"] * 3, warnings

    def check_text(output):
        for path in (master, donor):
            for field, declared in [("color primaries", "Rec.2020"), ("transfer function", "PQ"),
                                    ("color matrix", "Rec.2020")]:
                assert any(path.name in line and field in line and declared in line and "Rec.709" in line
                           for line in output.splitlines()), output

    check_text("\n".join(warnings))
    check_text(run(cli, "check-donor", master, donor))
    companion = [sys.executable, Path(__file__).resolve().parents[1] / "agent" / "hotsplice_agent.py",
                 "--hotsplice", cli, "--root", root, "--state", state]
    check_text(run(*companion, "check-donor", master, donor))
    agent_reply = json.loads(run(*companion, "--json", "check-donor", master, donor))
    assert agent_reply["result"]["color_warnings"] == warnings, agent_reply
    media_warnings = media["color_warnings"]
    for command in ("inspect", "describe"):
        media_reply = json.loads(run(*companion, "--json", command, master))
        assert media_reply["result"]["color_warnings"] == media["color_warnings"], media_reply
        plain = run(*companion, command, master)
        assert all(warning in plain for warning in media_warnings), plain
    for path in (consistent, unspecified):
        media = native("describe", path)["result"]
        expected = 1 if path == consistent else 2
        assert media["master_metadata"]["color"]["mov_color_transfer"] == expected, media
        assert not media.get("color_warnings"), media
        assert "Warning:" not in run(cli, "describe", path)

    # A zero matrix declares identity in the MOV tag but nothing in the ProRes frame header.
    data = consistent.read_bytes()
    tagged = bytearray(data)
    offset = data.index(b"colrnclc") + 12
    tagged[offset:offset + 2] = b"\0\0"
    framed = bytearray(data)
    frame = data.find(b"icpf")
    while frame >= 0:
        framed[frame + 20] = 0
        frame = data.find(b"icpf", frame + 4)
    for name, patched, count in [("tag-zero.mov", tagged, 1), ("frame-zero.mov", framed, 0)]:
        path = root / name
        path.write_bytes(patched)
        media = native("describe", path)["result"]
        zeroed = "mov_color_matrix" if count else "bitstream_color_matrix"
        assert media["master_metadata"]["color"][zeroed] == 0, media
        assert len(media.get("color_warnings", [])) == count, media


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hotsplice", type=Path)
    parser.add_argument("groups", nargs="*", metavar="GROUP")
    options = parser.parse_args()
    cli = options.hotsplice.resolve()
    groups = {"hdr": hdr, "pcm": pcm, "conflict": conflict}
    if any(group not in groups for group in options.groups):
        parser.error("groups are hdr, pcm and conflict")
    for group in options.groups or groups:
        with tempfile.TemporaryDirectory(prefix=f"hotsplice-{group}-") as scratch:
            groups[group](Path(scratch))
        print(f"PASS {group}")
