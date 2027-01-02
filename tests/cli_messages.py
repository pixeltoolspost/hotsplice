# SPDX-License-Identifier: GPL-3.0-only
"""CLI refusals say what to do, name the file, and leave every file alone.

cli_messages.py BINARY FIXTURES WORK
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

binary, fixtures, work = (Path(value).resolve() for value in sys.argv[1:4])
shutil.rmtree(work, ignore_errors=True)
work.mkdir(parents=True)
for name in ("master.mov", "donor.mov"):
    shutil.copy(fixtures / name, work / name)
shutil.copy(work / "donor.mov", work / "-dash.mov")
(work / "text.mov").write_text("not a movie" * 40)
(work / "taken.mov").write_text("keep me")
(work / "broken.json").write_text("{")
picture = {"kind": "picture", "donor": "donor.mov", "first": 2, "end": 5, "donor_first": 0}
(work / "negative.json").write_text(json.dumps([picture, {**picture, "first": -1}]))
(work / "jobs.json").write_text(json.dumps([{"master": "master.mov", "patch": "donor.mov", "at": "2", "output": "taken.mov"}]))


def run(*args, status=1, stdin=subprocess.DEVNULL):
    result = subprocess.run([binary, *args], cwd=work, capture_output=True, stdin=stdin, timeout=60)
    assert result.returncode == status, (args, result.returncode, result.stderr)
    # Windows ends each line with "\r\n".
    return tuple(text.decode().replace(os.linesep, "\n") for text in (result.stdout, result.stderr))


def says(text, *args, status=1):
    out, error = run(*args, status=status)
    assert text in error, (args, error)
    assert not any(ord(char) < 32 and char != "\n" for char in error), (args, error)
    return out, error


plan = run("plan", "master.mov", "donor.mov", "2", "5", "0", status=0)[0]
(work / "plan.json").write_text(plan)
(work / "edited.json").write_text(plan.replace('"end":5', '"end":6'))
before = {path.name: (path.stat().st_size, path.stat().st_mtime_ns) for path in work.iterdir()}

says("could not open gone.mov", "describe", "gone.mov")
says("could not open gone.mov", "plan", "gone.mov", "donor.mov", "2", "5", "0")
says("Choose a file, not a folder", "describe", ".")
says("make the end larger than the start", "plan", "master.mov", "donor.mov", "5", "2", "0")
says("isn't a fix list or plan", "plan-many", "master.mov", "broken.json")
says("Fix 2: Frame and sample numbers start at 0", "plan-many", "master.mov", "negative.json")
says("This plan was edited", "apply", "edited.json", "out.mov")
says("Couldn't read the donor as a compatible movie. Reason: ", "check-donor", "master.mov", "text.mov")
says("write it as ./-out.mov", "-i", "master.mov", "-patch", "donor.mov", "-at", "2", "-out.mov", status=2)
says("doesn't work with this command", "splice", "-i", "master.mov", "-patch", "donor.mov", "--fade", "4", "out.mov", status=2)
says("Put apply first", "--full-decode", "apply", "plan.json", "out.mov", status=2)
says("already exists", "apply", "plan.json", "taken.mov")
run("describe", "./-dash.mov", status=0)
run("describe", "-dash.mov", status=0)

out, error = says("Job 1 failed. 0 jobs finished before it.", "batch", "jobs.json")
assert not out, out
reply = json.loads(run("--json", "batch", "jobs.json", status=4)[0])
assert reply["result"]["failed_index"] == 0, reply

# A terminal must not act on control characters in a file name.
if os.name != "nt":
    says("could not open a?[2J.mov", "describe", "a\x1b[2J.mov")

# JSON stays valid when a message quotes bytes that aren't UTF-8.
if sys.platform.startswith("linux"):
    name = os.fsencode(work) + b"/bad\xff.mov"
    shutil.copy(work / "text.mov", name)
    json.loads(subprocess.run([binary, "--json", "describe", name], capture_output=True).stdout.decode("utf-8"))
    os.unlink(name)

after = {path.name: (path.stat().st_size, path.stat().st_mtime_ns) for path in work.iterdir()}
assert before == after, "A refused command changed a file."
print("PASS refusals explain the problem and change no files")
