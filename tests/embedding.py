# SPDX-License-Identifier: GPL-3.0-only
"""Run the installed CLI and both embedding examples against the frozen fixture."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

binary, c_example, fixtures, work, node = (Path(arg).resolve() for arg in sys.argv[1:])
ts = Path(__file__).resolve().parents[1] / "examples/splice.ts"
work.mkdir()
master, patch = (work / name for name in ("master Ú.mov", "patch.mov"))
shutil.copyfile(fixtures / "master.mov", master)
shutil.copyfile(fixtures / "donor.mov", patch)
reference = (fixtures / "acceptance-final/patched.mov").read_bytes()


def call(*args, code=0):
    process = subprocess.run(list(map(str, args)), capture_output=True, encoding="utf-8", timeout=120)
    assert process.returncode == code, (args, process.returncode, process.stderr, process.stdout)
    return process


def event_phases(stderr, job=0):
    events = [json.loads(line) for line in stderr.splitlines()]
    assert all(event["event"] == "progress" for event in events), stderr
    return [event["phase"] for event in events if event["job_index"] == job]


c_output, cancelled, ts_output = (work / name for name in ("c.mov", "cancelled.mov", "ts.mov"))
c = call(c_example, master, patch, 72, c_output)
assert json.loads(c.stdout)["decoded_frames"] == 26
assert json.loads(c.stdout)["credit"] == "Made with Hot/Splice"
assert [line for line in c.stderr.splitlines() if line.startswith("phase=")] == [
    f"phase={phase}" for phase in (1, 2, 3, 4, 5)]
cancel = call(c_example, master, patch, 72, cancelled, "--cancel", code=6)
assert "operation cancelled" in cancel.stderr and not cancelled.exists()
assert not list(work.glob(".media-patch-*.tmp"))
js = call(node, "--disable-warning=ExperimentalWarning", "--experimental-strip-types",
          ts, binary, master, patch, "01:00:03:00", ts_output)
assert json.loads(js.stdout)["status"] == 0
assert json.loads(js.stdout)["result"]["credit"] == "Made with Hot/Splice"
assert [line for line in js.stderr.splitlines() if line.startswith("phase=")] == [
    f"phase={phase} job=0" for phase in (1, 2, 3, 4, 5)]
assert c_output.read_bytes() == ts_output.read_bytes() == reference
print("PASS installed C ABI example, cancellation cleanup, and TypeScript spawn example")

plan = work / "plan.json"
plan_text = call(binary, "plan", master, patch, 72, 96, 0).stdout
plan.write_bytes(plan_text.rstrip("\n").encode("utf-8") + b"\r\n")
json_plan = call(binary, "--json", "plan", master, patch, 72, 96, 0)
assert json.loads(json_plan.stdout)["result"] == json.loads(plan_text)
assert json.loads(json_plan.stdout)["plan_text"] == plan_text.rstrip("\r\n")
assert event_phases(json_plan.stderr) == [1, 5]
verify = call(binary, "verify", "--json", "--full-decode", plan, ts_output)
assert json.loads(verify.stdout)["result"]["decoded_frames"] == 240
assert "credit" not in json.loads(verify.stdout)["result"]
assert event_phases(verify.stderr) == [1, 3, 5]
detailed = call(binary, "--json", "--progress", "verify", "--full-decode", plan, ts_output)
updates = [json.loads(line) for line in detailed.stderr.splitlines()]
percent = [event["percent"] for event in updates if event["phase"] == 3 and "percent" in event]
assert percent and percent[-1] == 100 and percent == sorted(percent)
assert updates[0]["phase"] == 1 and updates[-1]["phase"] == 5
for code, args in [
    (2, ("verify", "--unknown", plan, ts_output)),
    (2, ("apply", "--share-blocks", plan, cancelled)),
    (3, ("plan", master, patch, 72, 73, 99)),
    (4, ("apply", plan, ts_output)),
    (5, ("verify", plan, master)),
    (7, ("inspect", work / "missing.mov")),
]:
    failure = call(binary, "--json", *args, code=code)
    envelope = json.loads(failure.stdout)
    assert envelope["version"] == 1 and envelope["status"] == code and envelope["message"]
print("PASS structured JSON results, phase events and distinct errors")

batch, a, b = (work / name for name in ("batch.json", "a.mov", "b.mov"))
jobs = [{"master": str(master), "patch": str(patch), "at": "72", "output": str(path)}
        for path in (a, b)]
batch.write_text(json.dumps(jobs, ensure_ascii=False) + "\n",encoding="utf-8")
run = call(binary, "--json", "batch", batch)
assert json.loads(run.stdout)["result"]["completed"] == 2
assert event_phases(run.stderr, 0) == event_phases(run.stderr, 1) == [1, 2, 3, 4, 5]
assert a.read_bytes() == b.read_bytes() == reference
c = work / "third.mov"
jobs[0]["output"] = str(c)
jobs.append(dict(jobs[0], output=str(work / "unattempted.mov")))
batch.write_text(json.dumps(jobs, ensure_ascii=False),encoding="utf-8")
partial = call(binary, "--json", "batch", batch, code=4)
result = json.loads(partial.stdout)["result"]
assert result["completed"] == 1 and result["failed_index"] == 1
assert c.read_bytes() == b.read_bytes() == reference and not Path(jobs[2]["output"]).exists()
print("PASS sequential batch outputs and retained completed jobs on refusal")
