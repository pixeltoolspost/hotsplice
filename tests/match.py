# SPDX-License-Identifier: GPL-3.0-only
"""A fix that doesn't match says what the master has, what the fix has and what to change."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess

HQ = ["-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le"]
BASE = dict(size="960x540", rate="24000/1001", codec=HQ, tags=("bt709", "bt709", "bt709"), suffix=".mov", options=[])
RESET = "Then export the fix again."
# Name, changes to the fix, then the exact master, fix and steps lines. The master is BASE with its own changes.
CASES = [
    ("profile", {}, dict(codec=["-c:v", "prores_ks", "-profile:v", "2", "-pix_fmt", "yuv422p10le"]),
     "ProRes 422 HQ", "ProRes 422", "Set the codec to ProRes 422 HQ."),
    ("size", {}, dict(size="1280x720"), "960x540", "1280x720",
     "Set the resolution to 960x540."),
    ("pixel shape", {}, dict(options=["-vf", "setsar=4/3"]), "pixel aspect 1:1", "pixel aspect 4:3", "Match the master's pixel aspect ratio."),
    ("rate", {}, dict(rate="24"), "23.976 fps", "24 fps", "Set the frame rate to 23.976."),
    ("primaries", {}, dict(tags=("smpte432", "bt709", "bt709")), "color primaries Rec.709", "color primaries P3-D65",
     "Set the color primaries to Rec.709."),
    ("rec2020", {}, dict(tags=("bt2020", "smpte2084", "bt2020nc")),
     "color primaries Rec.709, transfer function Rec.709, color matrix Rec.709",
     "color primaries Rec.2020, transfer function PQ, color matrix Rec.2020",
     "Set the color primaries to Rec.709. Set the transfer function to Rec.709. Set the color matrix to Rec.709."),
    ("alpha", dict(codec=["-c:v", "prores_ks", "-profile:v", "4", "-pix_fmt", "yuva444p10le"]),
     dict(codec=["-c:v", "prores_ks", "-profile:v", "4", "-pix_fmt", "yuv444p10le"]),
     "an alpha channel", "no alpha channel", "Turn on Export Alpha."),
    ("dnx-type", dict(codec=["-c:v", "dnxhd", "-profile:v", "dnxhr_hq", "-pix_fmt", "yuv422p"]),
     dict(codec=["-c:v", "dnxhd", "-profile:v", "dnxhr_sq", "-pix_fmt", "yuv422p"]), "DNxHR HQ", "DNxHR SQ", "Set the codec to DNxHR HQ."),
    ("other-codec", {}, dict(codec=["-c:v", "dnxhd", "-profile:v", "dnxhr_hqx", "-pix_fmt", "yuv422p10le"]),
     "ProRes 422 HQ", "DNxHR HQX", "Set the codec to ProRes 422 HQ."),
    ("container", {}, dict(suffix=".mxf"), "QuickTime MOV", "MXF OP1a", "Set the file format to QuickTime MOV."),
    ("interlaced", {}, dict(options=["-vf", "setfield=tff", "-flags", "+ildct"]), "progressive", "interlaced, top field first",
     "Set the scan to progressive."),
]


def encode(path, look):
    primaries, transfer, matrix = look["tags"]
    filters = look["options"] or ["-vf", "null"]
    filters = [filters[0], f"{filters[1]},setparams=range=limited:color_primaries={primaries}:color_trc={transfer}:colorspace={matrix}", *filters[2:]]
    movie = path.with_suffix(look["suffix"])
    reply = subprocess.run(
        ["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=s={look['size']}:r={look['rate']}", "-frames:v", "4",
         *filters, *look["codec"], "-color_primaries", primaries, "-color_trc", transfer, "-colorspace", matrix,
         *(["-movflags", "+write_colr"] if look["suffix"] == ".mov" else []), "-timecode", "01:00:00:00", str(movie)],
        capture_output=True, text=True, timeout=120)
    assert reply.returncode == 0, reply.stderr
    return movie


def lines(text):
    return dict(line.split(": ", 1) for line in text.splitlines()[1:])


def case(binary, work, item):
    name, ours, theirs, master_line, fix_line, steps = item
    master, fix = encode(work / f"{name}-master", BASE | ours), encode(work / f"{name}-fix", BASE | ours | theirs)
    output = work / f"{name}-out{master.suffix}"
    replies = []
    for args in (["check-donor", master, fix], ["plan", master, fix, 1, 2, 0], ["-i", master, "-patch", fix, "-at", 0, output]):
        reply = subprocess.run([str(binary), "--json", *map(str, args)], capture_output=True, text=True, timeout=120)
        replies.append(json.loads(reply.stdout))
        assert reply.returncode == 3 and not output.exists(), replies[-1]
    message = replies[0]["message"]
    assert all(reply["message"] == message for reply in replies), replies
    assert replies[0]["result"]["reason"] == message and replies[0]["result"]["reason_code"].endswith("_mismatch")
    found = lines(message)
    want = {"Your master": master_line + ".", "Your fix": fix_line + ".", "To fix it": f"{steps} {RESET}"}
    return [] if {key: found.get(key) for key in want} == want and found["Export settings"].startswith("https://") else [f"{name}\n{message}"]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    options = parser.parse_args()
    options.work.mkdir()
    with ThreadPoolExecutor(5) as pool:
        wrong = [text for found in pool.map(lambda item: case(options.binary.resolve(), options.work.resolve(), item), CASES) for text in found]
    print(*wrong, sep="\n\n")
    assert not wrong, f"{len(wrong)} of {len(CASES)} messages are wrong"
    print(f"PASS {len(CASES)} mismatch messages")
