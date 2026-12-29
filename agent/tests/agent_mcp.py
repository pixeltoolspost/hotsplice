# SPDX-License-Identifier: GPL-3.0-only
"""Run with the official MCP Python SDK installed in a test environment."""
import asyncio
import json
import os
from pathlib import Path
import shutil
import sqlite3
from contextlib import closing
import struct
import subprocess
import sys
import tempfile
import time

from agent_mcp_terminal import confirm
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ENTRY = Path(__file__).resolve().parents[2] / "agent" / "hotsplice_agent.py"
BINARY, MASTER, DONOR, INCOMPATIBLE, DF = map(lambda value: Path(value).resolve(), sys.argv[1:])


def sdk_is_error(result):
    # v1 exposes the wire name; v2 uses snake_case on the Python model.
    if hasattr(result, "is_error"):
        return result.is_error
    return result.isError


def approve(command, plan_id):
    confirm([*command, "approve", plan_id], rb"Type (APPROVE [A-Z0-9]+) to approve")


async def exercise(project, state):
    command = [sys.executable, str(ENTRY), "--root", str(project), "--state", str(state),
               "--hotsplice", str(BINARY)]
    for source, name in [(MASTER, "master.mov"), (DONOR, "donor.mov"),
                         (INCOMPATIBLE, "bad.mov"), (DF, "df.mov")]:
        shutil.copy2(source, project / name)
    outside = project.parent / "outside.mov"
    shutil.copy2(MASTER, outside)

    parameters = StdioServerParameters(command=command[0], args=[*command[1:], "serve"])
    async with stdio_client(parameters) as (read, write):
        async with ClientSession(read, write) as session:
            await session.initialize()
            tools = {item.name for item in (await session.list_tools()).tools}
            assert tools == {"inspect", "describe", "check_donor", "timecode", "plan", "apply",
                             "verify", "job_status", "cancel_job"}, tools

            async def call(name, code=None, **arguments):
                result = await session.call_tool(name, arguments)
                data = json.loads(result.content[0].text)
                if code:
                    assert sdk_is_error(result) and data.get("code") == code, (name, data)
                else:
                    assert not sdk_is_error(result), (name, data)
                return data

            async def terminal(job_id):
                async with asyncio.timeout(45):
                    while True:
                        job = await call("job_status", job_id=job_id)
                        if job["state"] in {"succeeded", "failed", "cancelled"}:
                            return job
                        await asyncio.sleep(0.05)

            def native(*args):
                result = subprocess.run([BINARY, "--json", *args], capture_output=True, check=False)
                return json.loads(result.stdout)

            for name in ("inspect", "describe"):
                expected = native(name, project / "master.mov")
                if "path" in expected["result"]:
                    expected["result"]["path"] = "master.mov"
                assert await call(name, input="master.mov") == expected

            async def plan(**args):
                job = await terminal((await call("plan", **args))["job_id"])
                assert job["state"] == "succeeded", job
                return job["result"]
            assert await call("timecode", input="df.mov", label="01:02:59;20",
                              slate_offset=1) == native("timecode", project / "df.mov", "01:02:59;20",
                                                       "--slate-offset", "1")
            assert (await call("check_donor", master="master.mov", donor="donor.mov"))["result"]["compatible"]
            mismatch = await call("check_donor", "picture_rate_mismatch", master="master.mov", donor="bad.mov")
            assert mismatch["result"]["render_settings"]
            await call("inspect", "invalid_path", input="../outside.mov")
            await call("inspect", "invalid_path", input=str(outside))
            if os.name != "nt":
                (project / "link.mov").symlink_to(outside)
                await call("inspect", "invalid_path", input="link.mov")
                (project / "link-dir").symlink_to(project.parent, target_is_directory=True)
                await call("inspect", "invalid_path", input="link-dir/outside.mov")

            fields = dict(master="master.mov", donor="donor.mov", first=2, end=5, donor_first=2)
            started = time.monotonic()
            result = await plan(**fields, destination="corrected.mov")
            expected = native("plan", project / "master.mov", project / "donor.mov", "2", "5", "2")
            del expected["plan_text"]
            expected["result"]["master"]["path"] = "master.mov"
            expected["result"]["donor"]["path"] = "donor.mov"
            assert result["native"] == expected, result
            plan_id = result["plan_id"]
            await call("apply", "approval_required", plan_id=plan_id)
            await call("apply", "unknown_plan", plan_id="0" * 32)
            await call("apply", "invalid_arguments", plan_id=plan_id, approval="forged")
            await call("apply", "invalid_arguments", plan_id=plan_id, destination="other.mov")
            piped = subprocess.run([*command, "approve", plan_id], input="APPROVE\n",
                                   text=True, capture_output=True, timeout=10)
            assert piped.returncode != 0
            assert not (project / "corrected.mov").exists()

            stale = (await plan(**fields, destination="stale.mov"))["plan_id"]
            approve(command, stale)
            original = project / "donor.mov"
            donor_data = original.read_bytes()
            offset = 0
            while offset < len(donor_data):
                size, kind = struct.unpack_from(">I4s", donor_data, offset)
                assert size >= 8
                if kind == b"mdat":
                    break
                offset += size
            assert offset < len(donor_data), "fixture has no mdat"
            offset += size // 2
            with original.open("r+b") as media:
                media.seek(offset)
                media.write(bytes([donor_data[offset] ^ 1]))
            job = await terminal((await call("apply", plan_id=stale))["job_id"])
            assert job["state"] == "failed" and job["error"]["code"] == "input_changed", job
            assert not (project / "stale.mov").exists()
            with original.open("r+b") as media:
                media.seek(offset)
                media.write(donor_data[offset:offset + 1])

            edited = (await plan(**fields, destination="edited.mov"))["plan_id"]
            approve(command, edited)
            with closing(sqlite3.connect(state / "workflow.sqlite3")) as db, db:
                db.execute("UPDATE plans SET body=replace(body, 'edited.mov', 'other.mov') WHERE id=?", (edited,))
            await call("apply", "plan_changed", plan_id=edited)
            assert not (project / "other.mov").exists()

            occupied = (await plan(**fields, destination="occupied.mov"))["plan_id"]
            approve(command, occupied)
            (project / "occupied.mov").write_bytes(b"existing file")
            job = await terminal((await call("apply", plan_id=occupied))["job_id"])
            assert job["state"] == "failed" and job["error"]["code"] == "destination_exists", job
            assert (project / "occupied.mov").read_bytes() == b"existing file"

            approve(command, plan_id)
            job = await terminal((await call("apply", plan_id=plan_id))["job_id"])
            assert job["state"] == "succeeded", job
            await call("apply", "approval_used", plan_id=plan_id)
            job = await terminal((await call("verify", plan_id=plan_id))["job_id"])
            assert job["state"] == "succeeded" and job["result"]["destination"] == "corrected.mov", job
            print(f"Plan, safety controls, terminal approval, apply and verify took {time.monotonic() - started:.2f} s")

            cancel_id = (await plan(**fields, destination="cancelled.mov",
                                    full_decode=True))["plan_id"]
            approve(command, cancel_id)
            job_id = (await call("apply", plan_id=cancel_id))["job_id"]
            cancellation = await call("cancel_job", job_id=job_id)
            assert cancellation["state"] in {"cancelling", "cancelled"}, cancellation
            job = await terminal(job_id)
            assert job["state"] == "cancelled", job
            assert not (project / "cancelled.mov").exists()
            assert not list(project.glob(".hotsplice-*")), list(project.iterdir())
            assert original.read_bytes() == donor_data
            def companion(*args):
                result = subprocess.run([*command, *args, "--json"], capture_output=True, timeout=30)
                assert result.returncode == 0, (args, result.stdout, result.stderr)
                return json.loads(result.stdout)

            assert companion("describe", "master.mov") == native("describe", project / "master.mov")
            started = time.monotonic()
            pending = companion("plan", "master.mov", "donor.mov", "2", "5", "2", "cli.mov")["job_id"]
            settled = await terminal(pending)
            assert settled["state"] == "succeeded", settled
            plan_id = settled["result"]["plan_id"]
            approve(command, plan_id)
            for operation in ("apply", "verify"):
                job_id = companion(operation, plan_id)["job_id"]
                async with asyncio.timeout(30):
                    while (job := companion("job-status", job_id))["state"] in {"queued", "running"}:
                        await asyncio.sleep(0.05)
                assert job["state"] == "succeeded" and job["result"]["destination"] == "cli.mov", job
            print(f"Standalone CLI plan, terminal approval, apply and verify took {time.monotonic() - started:.2f} s")


with tempfile.TemporaryDirectory(prefix="hotsplice-mcp-") as scratch:
    base = Path(scratch).resolve()
    (base / "project").mkdir()
    asyncio.run(exercise(base / "project", base / "state"))
print("PASS official MCP SDK, native JSON parity, approval, path, apply, verify and cancellation controls")
