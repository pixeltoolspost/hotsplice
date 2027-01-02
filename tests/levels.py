# SPDX-License-Identifier: GPL-3.0-only
"""Compare fixes that carry the right tags and the wrong picture levels with ordinary corrections.

A fix rendered at the wrong data levels must stop before writing. A graded or repaired fix must not.
Pass --footage to repeat the pairs on real pictures.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import time

if os.name != "nt":
    import pty

STOP, PASS, NOTE = "stop", "pass", "note"
RGB = "format=gbrp12le,lutrgb=r='{0}':g='{0}':b='{0}',format=yuv422p10le"
BOX = "drawbox=x=iw/3:y=ih/3:w=iw*0.4:h=ih*0.4:color=0x906040:t=fill"
FULL, VIDEO = "scale=in_range=limited:out_range=full", "scale=in_range=full:out_range=limited"
# Name, filters on the replacement and the expected answer. Values are display-coded RGB.
PAIRS = [
    ("same picture encoded again", "null", PASS),
    ("object painted over", BOX, PASS),
    ("one third stop brighter", RGB.format("clip(val*1.10,0,maxval)"), PASS),
    ("one third stop darker", RGB.format("val*0.91"), PASS),
    ("contrast up 8%", RGB.format("clip((val-maxval*0.45)*1.08+maxval*0.45,0,maxval)"), PASS),
    ("gamma 1.1", RGB.format("pow(val/maxval,1/1.1)*maxval"), PASS),
    ("blacks lifted 2%", RGB.format("val*0.98+maxval*0.02"), PASS),
    ("saturation up 20%", "hue=s=1.2", PASS),
    ("desaturated", "hue=s=0", PASS),
    ("full levels", FULL, STOP),
    ("video levels twice", VIDEO, STOP),
    ("full levels with an object painted over", f"{BOX},{FULL}", STOP),
    ("video levels twice with an object painted over", f"{BOX},{VIDEO}", STOP),
    ("full levels with a small grade", RGB.format("pow(val/maxval,1/1.03)*maxval") + "," + FULL, STOP),
    ("flat log picture", RGB.format("(0.28+0.42*pow(val/maxval,0.6))*maxval"), STOP),
    ("two stops darker", RGB.format("val*0.56"), STOP),
]
ENCODERS = {
    "prores": ["-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le"],
    "prores4444": ["-c:v", "prores_ks", "-profile:v", "4", "-pix_fmt", "yuv444p10le"],
    "dnxhr": ["-c:v", "dnxhd", "-profile:v", "dnxhr_hq", "-pix_fmt", "yuv422p"],
    "dnxhr-hqx": ["-c:v", "dnxhd", "-profile:v", "dnxhr_hqx", "-pix_fmt", "yuv422p10le"],
    "mxf-prores": ["-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le"],
    "mxf-dnxhr": ["-c:v", "dnxhd", "-profile:v", "dnxhr_hq", "-pix_fmt", "yuv422p"],
    "cineform": ["-c:v", "cfhd", "-pix_fmt", "yuv422p10le"],
}


def run(*args):
    reply = subprocess.run(list(map(str, args)), capture_output=True, text=True, timeout=300)
    assert reply.returncode == 0, (args, reply.stderr[-2000:])


def encode(source, codec, path, look="null", start=0, frames=12):
    tags = ["-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709"]
    run("ffmpeg", "-nostdin", "-v", "error", "-y", *source, "-an", "-vf",
        f"trim=start_frame={start}:end_frame={start + frames},setpts=PTS-STARTPTS,format=yuv422p10le,"
        f"setparams=range=limited:colorspace=bt709:color_primaries=bt709:color_trc=bt709,{look},"
        "setparams=range=limited:colorspace=bt709:color_primaries=bt709:color_trc=bt709",
        *ENCODERS[codec], *tags, *(["-color_range", "tv"] if codec.startswith("mxf") else ["-movflags", "+write_colr"]),
        "-timecode", "01:00:00:00", path)


def cli(binary, *args):
    reply = subprocess.run([str(binary), "--json", *map(str, args)], capture_output=True, text=True, timeout=300)
    return reply.returncode, json.loads(reply.stdout)


def answer(binary, master, fix, output, at=2):
    """The answer in the preview, after checking that writing without approval gives the same one."""
    edit = ["-i", master, "-patch", fix, "-at", at]
    status, reply = cli(binary, *edit, "--dry-run", output)
    assert status == 0, reply
    preview = reply["result"]
    assert "levels_note_code" not in preview, preview
    status, reply = cli(binary, *edit, output)
    if "levels_warning" not in preview:
        assert status == 0 and output.exists(), reply
        output.unlink()
        return NOTE if "levels_note" in preview else PASS, preview.get("levels_note", "")
    warning = preview["levels_warning"]
    assert not preview["levels_accepted"] and all(part in warning for part in ("Your master: ", "Your fix: ", "To fix it: "))
    assert status == 3 and not output.exists() and reply["message"] == warning, reply
    assert reply["result"]["levels_warning"] == warning, reply
    status, reply = cli(binary, *edit, "--accept-levels", output)
    assert status == 0 and reply["result"]["levels_accepted"] and reply["result"]["levels_warning"] == warning, reply
    output.unlink()
    return STOP, warning


def pairs(options, name, source, codec, looks=PAIRS):
    work = options.work / f"{name}-{codec}"
    work.mkdir()
    suffix = ".mxf" if codec.startswith("mxf") else ".mov"
    master = work / f"master{suffix}"
    encode(source, codec, master, frames=16)
    wrong = []
    for number, (look, filters, expected) in enumerate(looks):
        fix = work / f"fix-{number}{suffix}"
        encode(source, codec, fix, filters, start=2, frames=8)
        found, text = answer(options.binary, master, fix, work / f"out-{number}{suffix}")
        if found != expected:
            wrong.append(f"{name} {codec} {look}: expected {expected}, got {found}. {text}")
        fix.unlink()
    return len(looks), wrong


def terminal(binary, args, answers):
    """Run the command in a terminal, giving one answer at each prompt."""
    child, fd = pty.fork()
    if not child:
        os.environ["TERM"] = "xterm"
        os.execv(binary, [str(binary), *map(str, args)])
    text, deadline = "", time.monotonic() + 60
    answers = list(answers)
    seen = 0
    while time.monotonic() < deadline:
        if select.select([fd], [], [], 0.2)[0]:
            try:
                data = os.read(fd, 65536)
            except OSError:
                break
            if not data:
                break
            text += data.decode(errors="replace").replace("\r", "")
        if answers and text[seen:].endswith("\n> "):
            seen = len(text)
            os.write(fd, (answers.pop(0) + "\n").encode())
    _, status = os.waitpid(child, 0)
    os.close(fd)
    return os.waitstatus_to_exitcode(status), text


def prompts(binary, good, fix, output):
    """A person at a terminal can accept the levels. Nobody else is asked."""
    question = "Keep them anyway? Type yes to accept."
    edit = ["-i", good, "-patch", fix, "-at", 2, output]
    for answer, written in (("no", False), ("", False), ("yes", True)):
        status, text = terminal(binary, edit, [answer])
        assert text.count(question) == 1 and "Your master: " in text and "To fix it: " in text, text
        assert (status == 0) == output.exists() == written, (status, text)
        output.unlink(missing_ok=True)
    status, text = terminal(binary, ["--json", *edit], [])
    assert status == 3 and question not in text and not output.exists(), text
    reply = subprocess.run(list(map(str, [binary, *edit])), capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL)
    assert reply.returncode == 1 and question not in reply.stderr and "--accept-levels" in reply.stderr, reply
    assert not output.exists()
    # Guided mode asks about the levels first and about writing second.
    files = [str(good), str(fix), "picture", "2f", str(output)]
    for answers, written in ((["no"], False), (["yes", "no"], False), (["yes", "yes"], True)):
        status, text = terminal(binary, [], files + answers)
        assert question in text and status == 0 and output.exists() == written, (answers, status, text)
        output.unlink(missing_ok=True)
    print("PASS terminal and guided answers", flush=True)


def agent(binary, work, good, fix, scene):
    """An agent gets the same text and has no way to accept it."""
    media = work / "media"
    media.mkdir()
    for name, source in (("master.mov", good), ("fix.mov", fix)):
        (media / name).write_bytes(source.read_bytes())
    encode(scene, "prores4444", media / "other.mov", frames=8)
    tool = Path(__file__).resolve().parents[1] / "agent/hotsplice_agent.py"
    command = [sys.executable, "-B", tool, "--root", media, "--state", work / "state", "--hotsplice", binary]
    for name, words in (("fix.mov", "An agent can't accept this."), ("other.mov", "Set the codec to ProRes 422 HQ.")):
        reply = subprocess.run(list(map(str, [*command, "--json", "plan", "--wait", "master.mov", name, 2, 4, 0, "out.mov"])),
                               capture_output=True, text=True, timeout=120)
        text = reply.stdout + reply.stderr
        assert reply.returncode and words in text and "approval_command" not in text, reply
        assert all(part in text for part in ("Your master: ", "Your fix: ", "To fix it: ")), reply
    refused = subprocess.run(list(map(str, [*command, "plan", "--accept-levels", "master.mov", "fix.mov", 2, 4, 0, "out.mov"])),
                             capture_output=True, text=True, timeout=120)
    assert refused.returncode and not (media / "out.mov").exists(), refused
    print("PASS an agent can't accept a levels change", flush=True)


def special(options, scene, other):
    """Cases where the replaced pictures can't be the reference."""
    work = options.work / "special"
    work.mkdir()
    binary, output = options.binary, work / "out.mov"
    good, flash, fix = work / "good.mov", work / "flash.mov", work / "fix.mov"
    encode(scene, "prores", good, frames=16)
    encode(scene, "prores", fix, start=2, frames=8)

    # The master is damaged and the fix matches the pictures around it.
    bright = "lutyuv=y='min(val+170,940)':enable='between(n,2,9)'"
    encode(scene, "prores", flash, bright, frames=16)
    assert answer(binary, flash, fix, output)[0] == NOTE
    encode(scene, "prores", flash, "drawbox=c=black:t=fill:enable='between(n,2,9)'", frames=16)
    assert answer(binary, flash, fix, output)[0] == PASS, "A picture replaces black"
    encode(scene, "prores", fix, FULL, start=2, frames=8)
    assert answer(binary, flash, fix, output)[0] == STOP, "A picture at full levels replaces black"

    # The replaced pictures can't be decoded. The ones beside them still show what belongs there.
    torn = work / "torn.mov"
    data = bytearray(good.read_bytes())
    at = 0
    for number in range(10):
        at = data.index(b"icpf", at) + 4
        if number >= 2:
            data[at + 200:at + 900] = b"\xff" * 700
    torn.write_bytes(data)
    assert answer(binary, torn, fix, output)[0] == STOP, "A picture at full levels replaces an undecodable one"
    clean = work / "clean.mov"
    encode(scene, "prores", clean, start=2, frames=8)
    result, text = answer(binary, torn, clean, output)
    assert result == NOTE and "can't be decoded" in text, (result, text)

    # Different shots can't be compared, except when the fix leaves the video range.
    encode(other, "prores", fix, frames=8)
    assert answer(binary, good, fix, output)[0] == NOTE

    # One wrong picture inside a longer fix.
    one = "lutyuv=y='clip((val-64)*1023/876,0,1023)':u='(val-512)*1023/896+512':v='(val-512)*1023/896+512':enable='eq(n,4)'"
    encode(scene, "prores", fix, one, start=2, frames=8)
    assert answer(binary, good, fix, output)[0] == STOP

    # A list reports the fix by frame and accepts the same flag. A batch has nobody to ask.
    encode(scene, "prores", fix, FULL, start=2, frames=8)
    fixes = work / "fixes.json"
    encode(scene, "prores", clean, frames=16)
    fixes.write_text(json.dumps([dict(kind="picture", donor=str(fix), first=2, end=4, donor_first=0),
                                 dict(kind="picture", donor=str(clean), first=8, end=9, donor_first=8)]))
    status, reply = cli(binary, "splice-many", good, fixes, output)
    assert status == 3 and reply["result"] and reply["result"]["levels_warning"].startswith("At frame 2: ") and not output.exists(), reply
    status, reply = cli(binary, "splice-many", "--accept-levels", good, fixes, output)
    assert status == 0 and reply["result"]["levels_accepted"], reply
    output.unlink()
    batch = work / "batch.json"
    batch.write_text(json.dumps([dict(master=str(good), patch=str(fix), at="2", output=str(output))]))
    status, reply = cli(binary, "batch", batch)
    assert status and not output.exists() and "full data levels" in json.dumps(reply), reply
    status, _ = cli(binary, "batch", "--accept-levels", batch)
    assert status == 2 and not output.exists()

    # A saved plan carries the warning beside it and stops at apply.
    status, reply = cli(binary, "plan", good, fix, 2, 10, 0)
    assert status == 0 and "Your fix: " in reply["message"] and "levels_warning" not in reply["plan_text"], reply
    plan = work / "fix.plan"
    plan.write_text(reply["plan_text"] + "\n")
    status, reply = cli(binary, "apply", plan, output)
    assert status == 3 and "levels_warning" in reply["result"] and not output.exists(), reply

    if os.name == "nt":
        print("NOT EXERCISED: levels prompts need a POSIX pseudo-terminal", flush=True)
    else:
        prompts(binary, good, fix, output)
    agent(binary, work, good, fix, scene)

    # Nothing passes without a decode.
    encode(scene, "prores", fix, start=2, frames=8)
    data = bytearray(fix.read_bytes())
    frame = data.index(b"icpf") + 4
    data[frame + 200:frame + 900] = b"\xff" * 700
    fix.write_bytes(data)
    status, reply = cli(binary, "-i", good, "-patch", fix, "-at", 2, "--dry-run", output)
    assert status == 3 and "can't decode frame 0 of the fix" in reply["message"], reply
    print("PASS damaged master, unrelated shot, one wrong picture, list, batch, plan and undecodable fix", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--footage", type=Path, nargs="*", default=[], help="Real Rec.709 movies to repeat the pairs with")
    options = parser.parse_args()
    options.binary, options.work = options.binary.resolve(), options.work.resolve()
    options.work.mkdir()
    size = "960x540"
    drawn = lambda size: ["-f", "lavfi", "-i", f"mandelbrot=s={size}:r=24:start_scale=0.4:end_scale=0.38:end_pts=60"]
    scene = drawn(size)
    other = ["-f", "lavfi", "-i", f"testsrc2=s={size}:r=24"]
    jobs = [("drawn", drawn("1920x1080") if codec in ("cineform", "mxf-prores", "mxf-dnxhr") else scene, codec) for codec in ENCODERS] + [(f"real{i}", ["-i", str(path)], "prores") for i, path in enumerate(options.footage)]
    with ThreadPoolExecutor(6) as pool:
        extra = pool.submit(special, options, scene, other)
        results = list(pool.map(lambda job: pairs(options, *job), jobs))
    wrong = [text for _, found in results for text in found]
    print(*wrong, sep="\n")
    assert not wrong, f"{len(wrong)} of {sum(count for count, _ in results)} pairs gave the wrong answer"
    extra.result()
    print(f"PASS {sum(count for count, _ in results)} pairs of levels, grades and repairs")
