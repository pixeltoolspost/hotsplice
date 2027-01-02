# SPDX-License-Identifier: GPL-3.0-only
"""H.264 and H.265 masters in MOV and MP4 get the same approval and refusals as any other master.

agent_h26x.py BINARY [--jobs N]
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import wave

from agent_mcp_terminal import confirm

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests"))
import h26x_splice as media

ENTRY = Path(__file__).resolve().parents[1] / "hotsplice_agent.py"


def exercise(binary, base, codec, kind):
    root, state = base / "media room", base / "state"
    root.mkdir(parents=True)
    master, fix = root / f"master.{kind}", root / f"fix.{kind}"
    media.encode(master, 72, sound="pcm_s24le" if kind == "mov" else "aac")
    media.encode(fix, 24, fix=True)
    command = [sys.executable, "-I", str(ENTRY), "--root", str(root), "--state", str(state), "--hotsplice", str(binary)]

    def agent(*args, status=0, env=None):
        result = subprocess.run([*command, "--json", *map(str, args)], capture_output=True, text=True,
                                stdin=subprocess.DEVNULL, timeout=120, env=os.environ | (env or {}))
        assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
        return json.loads(result.stdout or result.stderr)

    def plan(first, end, donor_first, output, *options, status=0, env=None):
        return agent("plan", master.name, fix.name, first, end, donor_first, output, "--wait", *options, status=status, env=env)

    def ended(job):
        deadline = time.monotonic() + 60
        while (done := agent("job-status", job))["state"] in ("queued", "running"):
            assert time.monotonic() < deadline, done
            time.sleep(0.05)
        return done

    def finish(operation, plan_id):
        done = ended(agent(operation, plan_id)["job_id"])
        assert done["state"] == "succeeded", done
        return done["result"]["native"]["result"]

    def review(plan_id, checker=None):
        """Approve in a real terminal. The text must say what this check covers, and what it can't."""
        picture = codec.encode() + rb"'?, " + (b"MP4" if kind == "mp4" else b"QuickTime MOV") + rb", 4:2:0, 8-bit"
        confirm([*command, "approve", plan_id],
                rb"Format +'?" + picture + rb"[\s\S]*Verify +Every coded picture, its order and its time\. "
                + (rb"Hot/Splice can't decode " + codec.encode() if not checker else checker.encode() +
                   rb" also decodes and compares every picture\.[\s\S]*Decoder +" + checker.encode() + rb" \S+") + rb"[\s\S]*Type (APPROVE [A-Z0-9]+) to approve")

    def run(plan_id, output, first, end, donor_first, checker=None):
        assert agent("apply", plan_id, status=1)["code"] == "approval_required"
        assert not (root / output).exists()
        review(plan_id, checker)
        for operation in ("apply", "verify"):
            receipt = finish(operation, plan_id)
            check = receipt["picture_check"]
            assert (check["status"], check.get("decoder")) == (("checked", checker) if checker else ("not_checked", None)), check
            assert "/" not in check.get("program", ""), "a path outside the media folder stays private"
            assert receipt["verification"] == "coded-pictures" and receipt["decoded_frames"] == 0, receipt
        media.check_output(master, fix, root / output, first, end, donor_first, ("software",))
        assert agent("apply", plan_id, status=1)["code"] == "approval_used"

    described = agent("describe", master.name)["result"]
    assert codec in json.dumps(described), described
    assert agent("check-donor", master.name, fix.name)["result"]["compatible"]

    wrong = "mov" if kind == "mp4" else "mp4"
    for name in (f"new.{wrong}", "new.mxf", "new.txt"):
        refused = plan(24, 36, 0, name, status=1)
        assert refused["code"] == "destination_name", refused
    refused = plan(20, 31, 0, f"new.{kind}", status=1)
    assert "The closest range that works is frames 12 through 35." in refused["message"], refused
    refused = plan(24, 36, 0, f"new.{kind}", "--full-decode", status=1)
    assert f"no {codec} decoder" in refused["message"], "a check that can't run is refused before anyone approves it"

    # A fix that fits no pair of cut points keeps the reason, so the user knows what to export.
    media.encode(root / f"short.{kind}", 10, fix=True)
    refused = agent("check-donor", master.name, f"short.{kind}", status=1)
    assert refused["code"] == "no_matching_cut_points" and "The closest range that works" in refused["message"], refused

    planned = plan(24, 36, 12, f"new.{kind}")
    assert f"no {codec} decoder" in planned["levels_note"], planned
    run(planned["plan_id"], f"new.{kind}", 24, 36, 12)

    names = {"ffmpeg": "FFmpeg"} | ({"apple": "Apple's decoder"} if sys.platform == "darwin" else {})
    for choice, name in names.items():
        checked = plan(24, 36, 12, f"{choice}.{kind}", "--picture-check", choice)
        assert checked["picture_check"]["decoder"] == name, checked
        run(checked["plan_id"], f"{choice}.{kind}", 24, 36, 12, name)

    # The plan holds one exact FFmpeg. A program inside the media folder is never used.
    tools = base / "tools"
    tools.mkdir()
    chosen = tools / "ffmpeg"
    chosen.write_text(f'#!/bin/sh\nexec "{shutil.which("ffmpeg")}" "$@"\n')
    chosen.chmod(0o755)
    planned = plan(24, 36, 12, f"swapped.{kind}", "--picture-check", "ffmpeg", env={"PATH": f"{tools}:/usr/bin:/bin"})
    review(planned["plan_id"], "FFmpeg")
    chosen.write_text(chosen.read_text() + "# changed\n")
    job = agent("apply", planned["plan_id"])["job_id"]
    assert ended(job)["error"]["code"] == "plan_changed" and not (root / f"swapped.{kind}").exists()

    fixes = [{"kind": "picture", "donor": fix.name, "first": 12, "end": 24, "donor_first": 0},
             {"kind": "picture", "donor": fix.name, "first": 48, "end": 60, "donor_first": 12}]
    recipe = root / "fixes.json"
    recipe.write_text(json.dumps(fixes))
    refused = agent("plan-many", master.name, recipe.name, f"many.{wrong}", "--wait", status=1)
    assert refused["code"] == "destination_name", refused
    with wave.open(str(root / "line.wav"), "wb") as audio:
        audio.setparams((1, 3, 48000, 4800, "NONE", "not compressed"))
        audio.writeframes(b"\x01\x02\x03" * 4800)
    sound = {"kind": "audio", "donor": "line.wav", "at_sample": 96000, "donor_first": 0, "samples": 4800, "map": "1.1=1.1"}
    recipe.write_text(json.dumps([*fixes, sound]))
    if kind == "mp4":
        refused = agent("plan-many", master.name, recipe.name, "many.mp4", "--wait", status=1)
        assert refused["code"] == "cli_refused", refused
        recipe.write_text(json.dumps(fixes))
    plan_id = agent("plan-many", master.name, recipe.name, f"many.{kind}", "--wait")["plan_id"]
    review(plan_id)
    for operation in ("apply", "verify"):
        finish(operation, plan_id)
    old, new, made = (media.shown(path) for path in (master, fix, root / f"many.{kind}"))
    expected = [new[index - 12] if 12 <= index < 24 else new[index - 36] if 48 <= index < 60 else old[index] for index in range(72)]
    assert [picture for _, picture in made] == [picture for _, picture in expected], "only the listed pictures changed"
    assert not list(root.glob(".hotsplice-*")), list(root.iterdir())
    return f"PASS {codec} {kind}: names, cut points, decode request, terminal approval, apply, verify, the picture check and a fix list"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="hotsplice-h26x-agent-") as scratch:
        for hevc in (False, True):
            media.HEVC = hevc
            with ThreadPoolExecutor(options.jobs) as pool:
                work = [pool.submit(exercise, options.binary.resolve(), Path(scratch).resolve() / f"{media.codec_name()}-{kind}",
                                    media.codec_name(), kind) for kind in ("mov", "mp4")]
                for item in work:
                    print(item.result(), flush=True)


if __name__ == "__main__":
    main()
