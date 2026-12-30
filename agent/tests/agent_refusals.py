# SPDX-License-Identifier: GPL-3.0-only
"""Refusals keep the CLI's reason, bad output names fail before approval, and only a typed answer approves.

agent_refusals.py BINARY FIXTURES
"""
from contextlib import closing
import json
import os
from pathlib import Path
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time

binary, fixtures = (Path(value).resolve() for value in sys.argv[1:3])
entry = Path(__file__).resolve().parents[1] / "hotsplice_agent.py"
base = Path(tempfile.mkdtemp(prefix="hotsplice-refusals-")).resolve()
root, state = base / "media room", base / "state"
root.mkdir()
for name in ("master.mov", "donor.mov", "bad.mov"):
    shutil.copy(fixtures / name, root / name)
command = [sys.executable, "-I", str(entry), "--root", str(root), "--state", str(state), "--hotsplice", str(binary)]


def agent(*args, status=0):
    result = subprocess.run([*command, "--json", *args], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120)
    assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout or result.stderr)


def plan(donor="donor.mov", output="out.mov", status=0):
    return agent("plan", "master.mov", donor, "2", "5", "0", output, "--wait", status=status)


def approve(plan_id, reply=None, interrupt=False):
    """Answer the approval prompt in a real terminal. reply gets the code Hot/Splice shows."""
    import pty
    import re
    import select
    pid, terminal = pty.fork()
    if not pid:
        signal.signal(signal.SIGINT, signal.SIG_DFL)  # A background shell job starts with Ctrl+C ignored.
        os.execv(command[0], [*command, "approve", plan_id])
    shown, answered, deadline = b"", False, time.monotonic() + 60
    while time.monotonic() < deadline:
        if select.select([terminal], [], [], 0.1)[0]:
            try:
                data = os.read(terminal, 65536)
            except OSError:
                break
            if not data:
                break
            shown += data
        prompt = re.search(rb"Type (APPROVE [0-9A-F]{6}) to approve this plan\. $", shown)
        if prompt and not answered:
            answered = True
            if interrupt:
                time.sleep(0.5)  # Python misses an interrupt that lands just before it starts reading.
                os.kill(pid, signal.SIGINT)
            else:
                os.write(terminal, reply(prompt[1]))
    else:
        os.kill(pid, signal.SIGKILL)
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), shown.decode("utf-8", "replace")


try:
    refused = plan(donor="bad.mov", status=1)
    assert refused["cli_message"] in refused["message"], refused
    for output in ("out.mxf", "out.txt", "out", ".out.mov"):
        assert plan(output=output, status=1)["code"] == "destination_name", output
    assert plan(donor="missing.mov", status=1)["message"].startswith("'missing.mov' was not found."), "names the file"

    # --accept-levels exists only in the native CLI, for a person to use.
    result = subprocess.run([*command, "apply", "x", "--accept-levels"], capture_output=True, text=True, timeout=60)
    assert result.returncode == 2 and "--accept-levels" in result.stderr, result
    assert "--accept-levels" not in (entry.parent / "workflow.py").read_text(), "the agent must never pass this flag"

    if os.name != "nt":
        plan_id = plan()["plan_id"]
        for answer in (lambda code: b"yes\n", lambda code: b"\x04", lambda code: code.lower() + b"\n", lambda code: b"\n"):
            status, shown = approve(plan_id, answer)
            assert status == 1 and "left unapproved" in shown and "Traceback" not in shown, shown
        status, shown = approve(plan_id, interrupt=True)
        assert status == 1 and "left unapproved" in shown and "Traceback" not in shown, shown
        assert agent("apply", plan_id, status=1)["code"] == "approval_required"
        status, shown = approve(plan_id, lambda code: code + b"\n")
        assert status == 0 and "Approved for one apply." in shown, shown

        # A remounted drive gets a new device number. The approval must not survive that.
        with closing(sqlite3.connect(state / "workflow.sqlite3")) as db, db:
            folder, (device, inode) = json.loads(db.execute("SELECT scope FROM workspace").fetchone()[0])
            db.execute("UPDATE workspace SET scope=?", (json.dumps([folder, [device + 1, inode]]),))
        refused = agent("apply", plan_id, status=1)
        assert refused["code"] != "state_scope", refused
        assert not (root / "out.mov").exists()
        assert plan()["state"] == "approval_required", "the workspace works again after a remount"
    assert sorted(path.name for path in root.iterdir()) == ["bad.mov", "donor.mov", "master.mov"]
finally:
    shutil.rmtree(base)
print("PASS agent refusals keep their reasons and only a typed answer approves a plan")
