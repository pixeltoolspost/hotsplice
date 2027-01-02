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
import wave

from agent_mcp_terminal import confirm
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ENTRY = Path(__file__).resolve().parents[2] / "agent" / "hotsplice_agent.py"
BINARY, MASTER, DONOR, INCOMPATIBLE, DF, *QC_CLOCK = (Path(value).resolve() for value in sys.argv[1:])
# An MXF or MP4 pair runs the same picture workflow. An MP4 refuses a sound fix.
# An H.264 or H.265 pair needs every picture to be a keyframe, because the ranges here are short.
EXT = MASTER.suffix
if QC_CLOCK and len(QC_CLOCK) != 2:
    raise SystemExit("Supply both the inherited-timecode master and its picture donor.")


def sdk_is_error(result):
    # v1 exposes the wire name; v2 uses snake_case on the Python model.
    if hasattr(result, "is_error"):
        return result.is_error
    return result.isError


def approve(command, plan_id):
    confirm([*command, "approve", plan_id], rb"CLI +[^\r\n]+[\s\S]*?Type (APPROVE [A-Z0-9]+) to approve")


async def exercise(project, state):
    command = [sys.executable, str(ENTRY), "--root", str(project), "--state", str(state),
               "--hotsplice", str(BINARY)]
    for source, name in [(MASTER, f"master{EXT}"), (DONOR, f"donor{EXT}"),
                         (INCOMPATIBLE, f"bad{EXT}"), (DF, f"df{EXT}")]:
        shutil.copy2(source, project / name)
    outside = project.parent / f"outside{EXT}"
    shutil.copy2(MASTER, outside)

    parameters = StdioServerParameters(command=command[0], args=[*command[1:], "serve"])
    async with stdio_client(parameters) as (read, write):
        async with ClientSession(read, write) as session:
            await session.initialize()
            tools = {item.name for item in (await session.list_tools()).tools}
            assert tools == {"inspect", "describe", "check_donor", "timecode", "plan", "plan_many", "apply",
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
                        result = await session.call_tool("job_status", {"job_id": job_id})
                        job = json.loads(result.content[0].text)
                        # A loaded computer can keep the database busy. The reply says to wait and ask again.
                        busy = sdk_is_error(result) and job.get("code") == "state_busy"
                        assert busy or not sdk_is_error(result), job
                        if not busy and job["state"] in {"succeeded", "failed", "cancelled"}:
                            return job
                        await asyncio.sleep(0.05)

            def native(*args):
                result = subprocess.run([BINARY, "--json", *args], capture_output=True, check=False)
                return json.loads(result.stdout)

            picture = native("describe", project / f"master{EXT}")["result"]["picture"]
            can_decode = picture["codec"] not in ("H.264", "H.265")
            for name in ("inspect", "describe"):
                expected = native(name, project / f"master{EXT}")
                if "path" in expected["result"]:
                    expected["result"]["path"] = f"master{EXT}"
                assert await call(name, input=f"master{EXT}") == expected

            async def plan(**args):
                job = await terminal((await call("plan", **args))["job_id"])
                assert job["state"] == "succeeded", job
                return job["result"]
            assert await call("timecode", input=f"df{EXT}", label="01:02:59;20",
                              slate_offset=1) == native("timecode", project / f"df{EXT}", "01:02:59;20",
                                                       "--slate-offset", "1")
            assert (await call("check_donor", master=f"master{EXT}", donor=f"donor{EXT}"))["result"]["compatible"]
            mismatch = await call("check_donor", "picture_rate_mismatch", master=f"master{EXT}", donor=f"bad{EXT}")
            assert mismatch["result"]["render_settings"]
            await call("inspect", "invalid_path", input=f"../outside{EXT}")
            await call("inspect", "invalid_path", input=str(outside))
            if os.name != "nt":
                (project / f"link{EXT}").symlink_to(outside)
                await call("inspect", "invalid_path", input=f"link{EXT}")
                (project / "link-dir").symlink_to(project.parent, target_is_directory=True)
                await call("inspect", "invalid_path", input=f"link-dir/outside{EXT}")

            fields = dict(master=f"master{EXT}", donor=f"donor{EXT}", first=2, end=5, donor_first=2)
            started = time.monotonic()
            result = await plan(**fields, destination=f"corrected{EXT}")
            expected = native("plan", project / f"master{EXT}", project / f"donor{EXT}", "2", "5", "2")
            del expected["plan_text"]
            expected["result"]["master"]["path"] = f"master{EXT}"
            expected["result"]["donor"]["path"] = f"donor{EXT}"
            assert result["native"] == expected, result
            if EXT == ".mov":
                metadata = result["native"]["result"]["master_metadata"]
                assert "lens" in metadata and "color_range" in metadata["color"], metadata
            plan_id = result["plan_id"]
            await call("apply", "approval_required", plan_id=plan_id)
            await call("apply", "unknown_plan", plan_id="0" * 32)
            await call("apply", "invalid_arguments", plan_id=plan_id, approval="forged")
            await call("apply", "invalid_arguments", plan_id=plan_id, destination=f"other{EXT}")
            piped = subprocess.run([*command, "approve", plan_id], input="APPROVE\n",
                                   text=True, capture_output=True, timeout=10)
            assert piped.returncode != 0
            assert not (project / f"corrected{EXT}").exists()

            stale = (await plan(**fields, destination=f"stale{EXT}"))["plan_id"]
            approve(command, stale)
            original = project / f"donor{EXT}"
            donor_data = original.read_bytes()
            offset, size = 0, len(donor_data)
            while EXT != ".mxf" and offset < len(donor_data):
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
            assert not (project / f"stale{EXT}").exists()
            with original.open("r+b") as media:
                media.seek(offset)
                media.write(donor_data[offset:offset + 1])

            edited = (await plan(**fields, destination=f"edited{EXT}"))["plan_id"]
            approve(command, edited)
            with closing(sqlite3.connect(state / "workflow.sqlite3")) as db, db:
                db.execute("UPDATE plans SET body=replace(body, ?, ?) WHERE id=?",
                           (f"edited{EXT}", f"other{EXT}", edited))
            await call("apply", "plan_changed", plan_id=edited)
            assert not (project / f"other{EXT}").exists()

            occupied = (await plan(**fields, destination=f"occupied{EXT}"))["plan_id"]
            approve(command, occupied)
            (project / f"occupied{EXT}").write_bytes(b"existing file")
            job = await terminal((await call("apply", plan_id=occupied))["job_id"])
            assert job["state"] == "failed" and job["error"]["code"] == "destination_exists", job
            assert (project / f"occupied{EXT}").read_bytes() == b"existing file"

            approve(command, plan_id)
            job = await terminal((await call("apply", plan_id=plan_id))["job_id"])
            assert job["state"] == "succeeded", job
            notice = "Earlier QC results, such as photosensitivity or loudness tests, and any sidecar checksum no longer describe the new file."
            assert job["result"]["native"]["repair_notice"] == notice, job
            shown = subprocess.run([*command, "job-status", job["job_id"]], capture_output=True, timeout=30, check=True)
            assert shown.stdout.count(notice.encode()) == 1, shown
            await call("apply", "approval_used", plan_id=plan_id)
            job = await terminal((await call("verify", plan_id=plan_id))["job_id"])
            assert job["state"] == "succeeded" and job["result"]["destination"] == f"corrected{EXT}", job
            assert "repair_notice" not in job["result"]["native"], job
            print(f"Plan, safety controls, terminal approval, apply and verify took {time.monotonic() - started:.2f} s")

            # Only a named decoder is accepted, never a path that an agent chose.
            await call("plan", "invalid_arguments", **fields, destination=f"checked{EXT}", picture_check="/tmp/ffmpeg")
            job = await terminal((await call("plan", **fields, destination=f"checked{EXT}", picture_check="ffmpeg"))["job_id"])
            if can_decode:
                assert job["state"] == "failed" and "decodes this master's pictures itself" in job["error"]["message"], job
            else:
                assert job["result"]["picture_check"]["decoder"] == "FFmpeg", job
            if not can_decode:
                job = await terminal((await call("plan", **fields, destination=f"decoded{EXT}", full_decode=True))["job_id"])
                assert job["state"] == "failed" and "decoder" in job["error"]["message"], job
            cancel_id = (await plan(**fields, destination=f"cancelled{EXT}",
                                    full_decode=can_decode))["plan_id"]
            approve(command, cancel_id)
            job_id = (await call("apply", plan_id=cancel_id))["job_id"]
            cancellation = await call("cancel_job", job_id=job_id)
            assert cancellation["state"] in {"cancelling", "cancelled"}, cancellation
            job = await terminal(job_id)
            assert job["state"] == "cancelled", job
            assert not (project / f"cancelled{EXT}").exists()
            assert not list(project.glob(".hotsplice-*")), list(project.iterdir())
            assert original.read_bytes() == donor_data
            with wave.open(str(project / "dialogue.wav"), "wb") as audio:
                audio.setparams((1, 3, 48000, 256, "NONE", "not compressed"))
                audio.writeframes(b"\x01\x02\x03" * 256)
            fixes = project / "repairs.json"
            edits = [
                {"kind": "picture", "donor": f"donor{EXT}", "first": 2, "end": 5, "donor_first": 1 if can_decode else 2},
                {"kind": "audio", "donor": "dialogue.wav", "at_sample": 200, "donor_first": 0, "samples": 128, "map": "1.2=1.1"},
            ]
            request = dict(master=f"master{EXT}", fixes=fixes.name, destination=f"multi{EXT}")
            fixes.write_text(json.dumps([edits[0], edits[1] | {"donor": f"../outside{EXT}"}]))
            rejected = await terminal((await call("plan_many", **request))["job_id"])
            assert rejected["state"] == "failed" and rejected["error"]["code"] == "invalid_path", rejected
            fixes.write_text(json.dumps(edits))
            planned = await terminal((await call("plan_many", **request))["job_id"])
            if EXT == ".mp4":
                assert planned["state"] == "failed" and planned["error"]["code"] == "cli_refused", planned
                print("PASS a sound fix for an MP4 master is refused:", planned["error"]["message"])
                return
            assert planned["state"] == "succeeded", planned
            all_fixes = planned["result"]
            assert [edit["donor"]["path"] for edit in all_fixes["native"]["result"]["edits"]] == [
                f"donor{EXT}", "dialogue.wav"]
            approved_id = all_fixes["plan_id"]
            await call("apply", "approval_required", plan_id=approved_id)
            assert all_fixes["native"]["result"]["master_metadata"] == metadata
            confirm([*command, "approve", approved_id],
                    rb"Master metadata[\s\S]*Master color[\s\S]*Channel 2 from donor track 1 channel 1"
                    rb"[\s\S]*CLI +[^\r\n]+[\s\S]*Type (APPROVE [A-Z0-9]+) to approve")
            # Editing the editable list must never change what the saved plan applies.
            fixes.write_text(json.dumps([edits[0], edits[1] | {"at_sample": 400}]))
            for operation in ("apply", "verify"):
                completed = await terminal((await call(operation, plan_id=approved_id))["job_id"])
                assert completed["state"] == "succeeded", completed
                receipt = completed["result"]["native"]["result"]
                assert receipt["media_verified"] and receipt["edits"][1]["tracks"][0]["first_sample"] == 200, completed
            await call("apply", "approval_used", plan_id=approved_id)
            print("PASS one MCP terminal approval binds each picture/PCM edit and a single destination")

            if QC_CLOCK:
                for source, name in zip(QC_CLOCK, (f"clock-master{EXT}", f"clock-donor{EXT}"), strict=True):
                    shutil.copy2(source, project / name)
                fixes.write_text(json.dumps([edits[0] | {"donor": f"clock-donor{EXT}"}, edits[1]]))
                request = dict(master=f"clock-master{EXT}", fixes=fixes.name, destination=f"clock-result{EXT}")
                preview = await terminal((await call("plan_many", **request))["job_id"])
                assert preview["state"] == "succeeded", preview
                result = preview["result"]
                warning = "Master timecode does not match the picture clock."
                assert warning in result["native"]["result"]["master_timecode_warning"], result
                assert not (project / f"clock-result{EXT}").exists()
                confirm([*command, "approve", result["plan_id"]],
                        rb"Warning +[^\r\n]*Master timecode does not match the picture clock"
                        rb"[\s\S]*Type (APPROVE [A-Z0-9]+) to approve")
                completed = await terminal((await call("apply", plan_id=result["plan_id"]))["job_id"])
                assert completed["state"] == "succeeded", completed
                assert warning in completed["result"]["native"]["result"]["master_timecode_warning"], completed
                for arguments in (("describe", request["master"]), ("job-status", preview["job_id"])):
                    shown = subprocess.run([*command, *arguments], capture_output=True, text=True, timeout=30)
                    assert shown.returncode == 0 and f"Warning: {warning}" in shown.stdout, (arguments, shown.stdout, shown.stderr)
                print("PASS MCP returns the inherited master clock warning before approval and reports it after apply")

            def companion(*args):
                result = subprocess.run([*command, *args, "--json"], capture_output=True, timeout=30)
                assert result.returncode == 0, (args, result.stdout, result.stderr)
                return json.loads(result.stdout)

            assert companion("describe", f"master{EXT}") == native("describe", project / f"master{EXT}")
            started = time.monotonic()
            pending = companion("plan", f"master{EXT}", f"donor{EXT}", "2", "5", "2", f"cli{EXT}")["job_id"]
            settled = await terminal(pending)
            assert settled["state"] == "succeeded", settled
            plan_id = settled["result"]["plan_id"]
            approve(command, plan_id)
            for operation in ("apply", "verify"):
                job_id = companion(operation, plan_id)["job_id"]
                async with asyncio.timeout(30):
                    while (job := companion("job-status", job_id))["state"] in {"queued", "running"}:
                        await asyncio.sleep(0.05)
                assert job["state"] == "succeeded" and job["result"]["destination"] == f"cli{EXT}", job
            print(f"Standalone CLI plan, terminal approval, apply and verify took {time.monotonic() - started:.2f} s")


with tempfile.TemporaryDirectory(prefix="hotsplice-mcp-") as scratch:
    base = Path(scratch).resolve()
    (base / "project").mkdir()
    asyncio.run(exercise(base / "project", base / "state"))
print("PASS official MCP SDK, native JSON parity, approval, path, apply, verify and cancellation controls")
